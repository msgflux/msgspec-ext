import msgspec
import pytest

guard = pytest.importorskip("msgspec_ext.json_guard")
eligible = guard.eligible


def test_native_types_and_aliases():
    child = [None, True, 42, -0.5, "ascii"]
    assert eligible({"á": [child, child]}, 1, 10)
    for item in [float("nan"), float("inf"), b"bytes", (), {1: "a"}, object()]:
        assert not eligible([item], 1, 0)


def test_unicode_boundaries():
    for length in range(1, 6):
        assert eligible("á" * length, 2, 4) == (length not in range(2, 5))
        assert eligible("😀" * length, 1, 0)


def test_no_user_hooks():
    class Custom(dict):
        def items(self):
            raise AssertionError

    class Key(str):
        pass

    assert not eligible(Custom(), 1, 0)
    assert not eligible({Key("key"): 1}, 1, 0)
    assert not eligible(Key("s"), 1, 0)


def test_cycles_depth_and_shared_work_limit():
    root = []
    root.append({"cycle": root})
    assert not eligible(root, 1, 0)
    deep = shared = None
    for _ in range(65):
        deep = [deep]
    for _ in range(30):
        shared = [shared, shared]
    assert not eligible(deep, 1, 0)
    assert not eligible(shared, 1, 0)


def test_arguments():
    with pytest.raises(TypeError):
        eligible(1)
    with pytest.raises(OverflowError):
        eligible(1, 0, 1 << 100)


@pytest.mark.parametrize("key", ["", "item_id", 'a"b', "☃", "\\"])
@pytest.mark.parametrize("value", ["", '"', '\\"', "😀", "}[]", "a" * 65536])
def test_omit_string(key, value):
    encode = msgspec.json.encode
    member = {key: value}
    sibling = {"nested": [{key: value}, '","item_id":"test'], "z": 1}
    for payload in (
        member,
        member | sibling,
        sibling | member,
        {"x": 0} | member | sibling,
    ):
        buffer = bytearray(encode(payload))
        assert guard.omit_string(buffer, encode(key))
        assert buffer == encode({k: v for k, v in payload.items() if k != key})


def test_omit_declines_without_mutating():
    key = b'"id"'
    for payload in [{"id": 1}, {"other": {"id": "x"}}, {'prefix","id': "x"}, []]:
        buffer = bytearray(msgspec.json.encode(payload))
        assert not guard.omit_string(buffer, key)
        assert buffer == msgspec.json.encode(payload)
    buffer = bytearray(b'{"id":"x"}')
    with memoryview(buffer) as view:
        assert not guard.omit_string(buffer, key)
        assert view == b'{"id":"x"}'
    with pytest.raises(TypeError):
        guard.omit_string(bytes(buffer), key)


@pytest.mark.parametrize("tag", [0, 1, 127])
def test_tagged_map(tag):
    data = msgspec.msgpack.encode(
        [tag, {"values": [1.25, True, None, -128, 2**63], "nested": {"": "a" * 300}}]
    )
    assert guard.msgpack_map(data, tag)
    for end in range(len(data)):
        assert not guard.msgpack_map(data[:end], tag)
    assert not guard.msgpack_map(data + b"x", tag)
    for other in [tag + 1, -1, 128, 2**100, False]:
        assert not guard.msgpack_map(data, other)


@pytest.mark.parametrize(
    "value",
    [
        {"x": b"binary"},
        {1: "non-string key"},
        {"x": float("nan")},
        {"x": float("-inf")},
        {"x": msgspec.msgpack.Ext(1, b"abc")},
        {"nested": [{1: 0}]},
    ],
)
def test_map_fallback(value):
    assert not guard.msgpack_map(msgspec.msgpack.encode([1, value]), 1)


def test_invalid_frames():
    assert not guard.msgpack_map(bytearray(b"\x92\x01\x80"), 1)
    for payload in [
        b"\x90",
        b"\x81\xa1x\xc1",
        b"\x81\xa1x\xa1\xff",
        b"\x81\xa1x\xca\x7f\x80\x00\x00",
        b"\x81\xa1x" + b"\x91" * 40 + b"\xc0",
        b"\xdf" + b"\xff" * 4,
        b"\x81\xdb" + b"\xff" * 4,
    ]:
        assert not guard.msgpack_map(b"\x92\x01" + payload, 1)


def test_long_strings_and_containers():
    value = {str(i): list(range(256)) for i in range(17)}
    value["text"] = "a" * 65536
    assert guard.msgpack_map(msgspec.msgpack.encode([1, value]), 1)


def test_flat_copy_retains_only_immutable_leaves():
    values = [None, True, -0.0, float("nan"), 1 << 200, b"bytes", "🦉"]
    for source in (
        values,
        dict(zip(map(str, range(len(values))), values, strict=True)),
        {},
        [],
    ):
        copied = guard.copy_flat(source)
        assert type(copied) is type(source) and copied is not source
        assert list(copied) == list(source)
        assert all(
            copied[k] is source[k]
            for k in (source if isinstance(source, dict) else range(len(source)))
        )


def test_flat_copy_declines_mutable_and_custom_values_without_hooks():
    class Custom(dict):
        def items(self):
            raise AssertionError

    class Name(str):
        pass

    cycle = []
    cycle.append(cycle)
    for obj in (
        cycle,
        {1: "x"},
        (1,),
        Custom(),
        {Name("x"): 1},
        [Name("x")],
        {"x": []},
        [bytearray()],
        {"metadata": {}},
        object(),
    ):
        assert guard.copy_flat(obj) is None


def test_utf8_map_keys_and_values():
    text = "\0\x7f\x80\u07ff\u0800\ud7ff\ue000\uffff\U00010000\U0010ffff"
    data = msgspec.msgpack.encode([1, {"ação": [{"世界": text}, "🙂" * 17000]}])
    assert guard.msgpack_map(data, 1)


@pytest.mark.parametrize(
    "raw",
    [
        "80",
        "c080",
        "c1bf",
        "c2",
        "c27f",
        "e09fbf",
        "eda080",
        "edbfbf",
        "e180",
        "e18041",
        "f08fbfbf",
        "f4908080",
        "f5808080",
        "f09080",
        "f09080ff",
        "ff",
    ],
)
def test_invalid_utf8_in_keys_and_values(raw):
    data = bytes.fromhex(raw)
    field = bytes([0xA0 + len(data)]) + data
    prefix = b"\x92\x01\x81"
    assert not guard.msgpack_map(prefix + field + b"\xc0", 1)
    assert not guard.msgpack_map(prefix + b"\xa0" + field, 1)


def test_unique_strings():
    rows = [{"x": 1, "id": "ação"}, {"id": "世界"}, {"id": "a\0b"}]
    assert guard.unique_strings([], "id")
    assert guard.unique_strings(rows, "id")
    assert guard.unique_strings([{"名": "a"}, {"名": "b"}], "名")
    assert not guard.unique_strings([*rows, {"id": "ação".encode().decode()}], "id")
    for row in [{}, None, {"id": None}, {"id": ""}, {"id": 1}, {"id": []}]:
        assert not guard.unique_strings([*rows, row], "id")
    assert not guard.unique_strings(tuple(rows), "id")
    assert not guard.unique_strings(rows, b"id")
    with pytest.raises(TypeError):
        guard.unique_strings(rows)


def test_unique_strings_does_not_call_custom_methods():
    class Key(str):
        __hash__ = str.__hash__

        def __eq__(self, other):
            raise AssertionError

    class Row(dict):
        def get(self, *_args):
            raise AssertionError

    assert not guard.unique_strings([{Key("id"): "a"}], "id")
    assert not guard.unique_strings([{"id": Key("a")}], "id")
    assert not guard.unique_strings([Row(id="a")], "id")
    assert guard.distinct_strings([{Key("id"): "a"}], "id") is None
    assert guard.distinct_strings([{"id": Key("a")}], "id") is None
    assert guard.distinct_strings([Row(id="a")], "id") is None


def test_distinct_strings_keeps_first_key_and_order():
    first = "olá\0世界"
    second = first.encode().decode()
    assert first is not second
    rows = [{"x": 1, "名": first}, {"名": "abc"}, {"名": second}]
    values = guard.distinct_strings(rows, "名")
    assert values == [first, "abc"]
    assert values[0] is first
    values.clear()
    assert rows[0]["名"] is first
    assert guard.distinct_strings([], "id") == []
    for row in [None, {}, {"名": None}, {"名": ""}, {"名": 1}, {"名": []}]:
        assert guard.distinct_strings([*rows, row], "名") is None
    assert guard.distinct_strings(tuple(rows), "名") is None
    assert guard.distinct_strings(rows, b"id") is None
    with pytest.raises(TypeError):
        guard.distinct_strings(rows)


def test_indexed_maps_validate_every_occurrence_and_report_first_gap():
    frame = msgspec.msgpack.encode([1, {"x": "ação"}])
    seen = []

    def validate(index, data):
        seen.append((index, data))
        return True

    def rows():
        yield 3, frame
        yield 0, frame
        yield 3, "legacy"
        assert seen == [(3, "legacy")]
        yield 4, frame[:-1]

    assert guard.validate_indexed_maps(rows(), 5, 1, validate) == 1
    assert seen == [(3, "legacy"), (4, frame[:-1])]
    assert guard.validate_indexed_maps([], 0, 1, validate) is None
    assert guard.validate_indexed_maps([], 1, 1, validate) == 0
    assert guard.validate_indexed_maps([(1, frame), (0, frame)], 2, 1, validate) is None


def test_indexed_maps_propagate_errors_without_reading_ahead():
    def fail(index, data):
        raise LookupError(index, data)

    def invalid():
        yield 0, b"bad"
        raise AssertionError("read past rejected row")

    def broken():
        yield 0, msgspec.msgpack.encode([1, {}])
        raise OSError("cursor failed")

    with pytest.raises(LookupError):
        guard.validate_indexed_maps(invalid(), 1, 1, fail)
    with pytest.raises(OSError, match="cursor failed"):
        guard.validate_indexed_maps(broken(), 1, 1, fail)
    for result in (False, None, 1):
        with pytest.raises(ValueError, match="True"):
            guard.validate_indexed_maps(
                invalid(), 1, 1, lambda *_args, value=result: value
            )


def test_indexed_maps_argument_checks():
    for bad in [None, (), (0,), (True, b""), ("0", b"")]:
        with pytest.raises(TypeError):
            guard.validate_indexed_maps([bad], 1, 1, bool)
    for index in [-1, 1, 2**100]:
        with pytest.raises((IndexError, OverflowError)):
            guard.validate_indexed_maps([(index, b"")], 1, 1, bool)
    for count, tag in [(-1, 1), (1, -1), (1, 128), (1, True), (1, 2**100)]:
        with pytest.raises(ValueError):
            guard.validate_indexed_maps([], count, tag, bool)
    with pytest.raises(OverflowError):
        guard.validate_indexed_maps([], 2**100, 1, bool)
    with pytest.raises(TypeError):
        guard.validate_indexed_maps([], 1, 1, None)


def test_capture_indexed_order_size_and_unicode():
    import sys

    records = [{"id": "ação"}, {"id": "雪😀"}]
    data = [msgspec.msgpack.encode([1, {"x": 1}]), '{"x":"á"}']
    rows = list(reversed(list(enumerate(data))))
    cost = sum(
        sys.getsizeof(x) + sys.getsizeof(r["id"]) + 96
        for x, r in zip(data, records, strict=True)
    )
    calls = []

    def check(i, payload):
        calls.append((i, payload))
        return True

    def capture(budget):
        return guard.capture_indexed_maps(rows, records, 1, check, "id", budget, 96)

    assert capture(cost + 1) == (
        None,
        1,
        [(data[0], "ação", True), (data[1], "雪😀", True)],
    )
    assert calls == [(1, data[1])]
    for budget in (0, 1, cost):
        assert capture(budget) == (None, 0, None)
    assert len(calls) == 4


def test_capture_gap_duplicates_and_errors():
    def capture(rows, records=({"id": "a"}, {"id": "b"}), budget=4096):
        def validate(_i, payload):
            if payload == "bad":
                raise RuntimeError("corrupt")
            return True

        return guard.capture_indexed_maps(rows, records, 1, validate, "id", budget, 8)

    assert capture([(1, "x")]) == (0, 0, None)
    assert capture([(0, "x"), (0, "x"), (1, "y")]) == (None, 0, None)
    for record in ({}, {"id": ""}, {"id": None}, 1):
        assert capture([(0, "x")], [record]) == (None, 0, None)
    for rows in ([(1, "bad")], [(0, "x"), (1, "bad")], [(0, "x"), (0, "bad")]):
        with pytest.raises(RuntimeError, match="corrupt"):
            capture(rows, budget=1)
    with pytest.raises(IndexError):
        capture([(2, "x")])
    with pytest.raises(ValueError):
        capture([], budget=-1)
    with pytest.raises(OverflowError):
        capture([], budget=2**100)


def test_capture_records_snapshot_and_size_error():
    records = [{"id": "a"}]

    def mutate(*_args):
        records.clear()
        return True

    class Invalid:
        def __sizeof__(self):
            raise RuntimeError("size")

    with pytest.raises(RuntimeError, match="size"):
        guard.capture_indexed_maps([(0, Invalid())], records, 1, mutate, "id", 1024, 0)


def test_eligible_text_indices_only_collects_direct_fields():
    records = [
        {"body": "á"},
        {"body": "😃á"},
        {"nested": {"body": "long"}},
        [{"body": "long"}],
        "long",
        {"body": ["long"]},
        {"body": "long"},
    ]
    payload = {"other": records, "items": records}
    assert guard.eligible_text_indices(payload, "items", "body", 2) == (1, 6)
    assert guard.eligible_text_indices(payload, "absent", "body", 1) == ()
    assert guard.eligible_text_indices(payload, "items", "body", 5) == ()


def test_eligible_text_indices_bounds_and_validation():
    match = {"body": "x"}
    payload = {"items": [match] * 64}
    scan = guard.eligible_text_indices
    assert scan(payload, "items", "body", 1) == tuple(range(64))
    payload["items"].append(match)
    assert scan(payload, "items", "body", 1) is None
    for invalid in (object(), float("nan"), (1,), {1: "x"}, [None] * 65536):
        assert scan({"items": [match], "tail": invalid}, "items", "body", 1) is None
    cycle = {}
    cycle["items"] = [cycle]
    assert scan(cycle, "items", "body", 1) is None
    assert scan([], "items", "body", 1) is None
    with pytest.raises(ValueError):
        scan({}, "items", "body", -1)
    with pytest.raises(TypeError):
        scan({}, "items", None, 1)


@pytest.mark.parametrize(
    "text", ["", "a\x00b", "x" * 4096], ids=["empty", "nul", "long"]
)
def test_ascii_buffer_read_only(text):
    exported = guard.ascii_buffer(text)
    with memoryview(exported) as view:
        assert view.readonly
        assert view.tobytes() == text.encode()
        with pytest.raises(TypeError):
            view[:] = text.encode()
    with pytest.raises(TypeError):
        type(exported)()


def test_ascii_buffer_owns_text_until_last_view_released():
    import sys

    text = "".join(["prefix", "suffix"] * 100)
    before = sys.getrefcount(text)
    exported = guard.ascii_buffer(text)
    assert sys.getrefcount(text) == before + 1
    first = memoryview(exported)
    second = first[1:]
    del exported
    first.release()
    assert sys.getrefcount(text) == before + 1
    assert second == text.encode()[1:]
    second.release()
    assert sys.getrefcount(text) == before


def test_ascii_buffer_declines_non_ascii_and_subclasses():
    class Text(str):
        def encode(self):
            raise AssertionError

    for value in (Text("hello"), "á", "😀", "\ud800", b"x", None):
        assert guard.ascii_buffer(value) is None


@pytest.mark.parametrize(
    "text",
    [
        "",
        "".join(map(chr, range(128))),
        "áäÿ",
        "Ā中\u07ff\u0800\u2028\u2029\uffff",
        '😀\U0010ffff\\\n\x00"𐀀',
    ],
)
def test_json_string_size_matches_encoding(text):
    for start in range(len(text) + 1):
        for stop in (start, len(text)):
            expected = msgspec.json.encode(text[start:stop])
            assert guard.json_string_size(text, start, stop) == len(expected) - 2


def test_json_string_size_rejects_invalid_ranges_and_surrogates():
    for start, stop in [(-1, 1), (1, 0), (0, 4)]:
        with pytest.raises(ValueError):
            guard.json_string_size("abc", start, stop)
    with pytest.raises(TypeError):
        guard.json_string_size(b"hello", 0, 1)
    assert guard.json_string_size("a\ud800b", 0, 3) is None
    assert guard.json_string_size("a\ud800b", 2, 3) == 1


@pytest.mark.parametrize(
    "text",
    [
        "",
        "".join(map(chr, range(128))) * 17,
        "\x00" * 10922,
        "a" * 65536,
        ("a" * 15 + '"\\\b\f\n\r\t') * 321,
    ],
    ids=["empty", "ascii", "expansion", "literal", "short-escapes"],
)
def test_escape_ascii_ranges_match_json_encoder(text):
    for start in range(min(32, len(text)) + 1):
        for length in (0, 1, 15, 16, 17, 31, 32, 33, len(text)):
            stop = min(start + length, len(text))
            expected = msgspec.json.encode(text[start:stop])[1:-1]
            assert guard.escape_ascii(text, start, stop) == expected


def test_escape_ascii_declines_unicode_and_checks_bounds():
    assert guard.escape_ascii("abcá", 0, 3) is None
    assert guard.escape_ascii("\ud800", 0, 1) is None
    for start, stop in [(-1, 1), (1, 0), (0, 4)]:
        with pytest.raises(ValueError):
            guard.escape_ascii("abc", start, stop)
    with pytest.raises(TypeError):
        guard.escape_ascii(b"hello", 0, 1)


@pytest.mark.parametrize("width", [1, 2, 3, 4, 5, 6, 15, 16, 20, 21, 22, 31, 64, 65536])
def test_json_ascii_blocks_exact_boundaries(width):
    parts = (
        b"[",
        "".join(map(chr, range(128))) * 3,
        b",",
        "a" * 67 + '\x00"\\\n',
        b",",
        "",
        b"]",
        b"",
    )
    expected = b"".join(
        x if isinstance(x, bytes) else msgspec.json.encode(x) for x in parts
    )
    blocks = guard.json_ascii_blocks(parts, width)
    assert iter(blocks) is blocks
    assert list(blocks) == [
        expected[i : i + width] for i in range(0, len(expected), width)
    ]
    assert list(blocks) == []


def test_json_ascii_blocks_owns_parts_and_never_mutates_yielded_bytes():
    import sys

    parts = (b"raw", "a" * 65533 + "\x00" + "b" * 65536)
    refs = sys.getrefcount(parts)
    blocks = guard.json_ascii_blocks(parts, 65536)
    assert sys.getrefcount(parts) == refs + 1
    first = next(blocks)
    assert b"".join(blocks).endswith(b'b"')
    del blocks
    assert sys.getrefcount(parts) == refs
    assert first == b'raw"' + b"a" * 65532
    assert b"".join(guard.json_ascii_blocks((b"\xff\x00",), 1)) == b"\xff\x00"


def test_json_ascii_blocks_edge_cases():
    assert list(guard.json_ascii_blocks((), 1)) == []
    assert list(guard.json_ascii_blocks((b"", b""), 2)) == []
    with pytest.raises(ValueError):
        guard.json_ascii_blocks((), 0)
    with pytest.raises(TypeError):
        guard.json_ascii_blocks((b"", bytearray()), 4)
    with pytest.raises(TypeError):
        guard.json_ascii_blocks([], 2)
    with pytest.raises(TypeError):
        type(guard.json_ascii_blocks((), 1))()
    for text in ("á", "\ud800"):
        with pytest.raises(TypeError):
            guard.json_ascii_blocks((text,), 1)


def test_string_identity_mask_matches_positions_without_equality():
    text = "🌍" * 100
    other = text.encode().decode()
    assert other == text and other is not text
    targets = (text, other, text)
    assert guard.string_identity_mask([{other: [text]}, text], targets) == 5
    assert guard.string_identity_mask(other, targets) == 2
    assert guard.string_identity_mask(text, (text,) * 64) == (1 << 64) - 1
    assert guard.string_identity_mask(text, ()) == 0


def test_string_identity_mask_does_not_call_user_hooks():
    class Custom(list):
        def __iter__(self):
            raise AssertionError

    class Text(str):
        __hash__ = None

        def __eq__(self, other):
            raise AssertionError

    text = "target"
    assert (
        guard.string_identity_mask([Custom([text]), Text(text), (text,)], (text,)) == 0
    )
    assert guard.string_identity_mask(text, (Text(text),)) is None
    assert guard.string_identity_mask(text, Custom([text])) is None


def test_string_identity_mask_declines_incomplete_walks():
    text = "target"
    cycle = [text]
    cycle.append(cycle)
    assert guard.string_identity_mask(cycle, (text,)) is None
    assert guard.string_identity_mask([text] * 65536, (text,)) is None
    assert guard.string_identity_mask(text, (text,) * 65) is None
    deep = [text]
    for _ in range(64):
        deep = [deep]
    assert guard.string_identity_mask(deep, (text,)) is None
    with pytest.raises(TypeError):
        guard.string_identity_mask(text)


def test_project_map_prefix_orders_fields_skips_and_stops():
    project = guard.project_map_prefix
    rules = {
        "keep": (("value", "kind"), ("extra",), ("id",)),
        "skip": ((), ("state",), ()),
    }
    item = {"kind": "keep", "id": "ação", "value": ""}
    rows = [{"kind": "skip"}, item, item, {"kind": "skip", "state": None}, item]
    consumed, result = project(rows, "kind", rules)
    assert consumed == 3
    assert result == [{"value": "", "kind": "keep"}] * 2
    assert list(result[0]) == ["value", "kind"]
    result[0]["value"] = "changed"
    assert result[1]["value"] == item["value"] == ""
    for bad in (
        None,
        {},
        {"kind": "other"},
        dict(item, extra=None),
        dict(item, id=""),
        dict(item, value=[]),
        {"kind": "keep", "id": "x"},
    ):
        assert project([item, bad, item], "kind", rules) == (1, [result[1]])
    assert project([], "kind", rules) == (0, [])


def test_project_map_prefix_rejects_hooks_and_invalid_rules():
    class Key(str):
        __hash__ = str.__hash__

        def __eq__(self, other):
            raise AssertionError

    project = guard.project_map_prefix
    rules = {"keep": (("value",), (), ())}
    for row in (
        {Key("kind"): "keep"},
        {"kind": Key("keep")},
        {"kind": "keep", "value": Key("x")},
    ):
        assert project([row], "kind", rules) == (0, [])
    for bad in (
        {Key("keep"): ((), (), ())},
        {"keep": ()},
        {"keep": ([], (), ())},
        {"keep": ((1,), (), ())},
    ):
        with pytest.raises(TypeError):
            project([], "kind", bad)
    with pytest.raises(TypeError):
        project((), "kind", rules)


@pytest.mark.parametrize("width", [1, 2, 3, 4, 5, 6, 15, 16, 20, 21, 22, 64, 65536])
def test_json_utf8_blocks_exact_boundaries(width):
    import json

    parts = [b"["]
    for suffix in ["x", "á", "中", "😄"]:
        if len(parts) > 1:
            parts.append(b",")
        parts.append("".join("a" * i + suffix + '\n"\\\x00' for i in range(33)))
    parts.extend([b",", "", b"]"])
    expected = b"".join(
        part if type(part) is bytes else json.dumps(part, ensure_ascii=False).encode()
        for part in parts
    )
    it = guard.json_utf8_blocks(tuple(parts), width)
    parts.clear()
    assert list(it) == [expected[i : i + width] for i in range(0, len(expected), width)]


@pytest.mark.parametrize("surrogate", ["\ud800", "\udfff"])
def test_json_utf8_blocks_reject_surrogates_lazily(surrogate):
    it = guard.json_utf8_blocks((b"123", "a" * 31 + surrogate + "b" * 32), 3)
    assert next(it) == b"123"
    with pytest.raises(UnicodeEncodeError) as exc:
        list(it)
    assert exc.value.start == 31
    assert list(it) == []
    with pytest.raises(TypeError):
        guard.json_utf8_blocks((bytearray(),), 3)


def test_json_text_parts_roundtrip_retains_only_shared_strings():
    import json

    text = "ação🌍" * 200
    short = 'x\n\\\x00"中' * 20
    child = {"value": text, "escaped": short, "flags": [True, False, None]}
    rows = [child, child, {text: "key"}]
    expected = json.dumps(rows, ensure_ascii=False, separators=(",", ":")).encode()
    parts = guard.json_text_parts(rows, 512, 3)
    child.clear()
    rows.clear()
    assert sum(part is text for part in parts) == 3
    assert all(type(p) is bytes or p is text for p in parts)
    assert b"".join(guard.json_utf8_blocks(parts, 37)) == expected


def test_json_text_parts_inline_vector_boundaries():
    import json

    for special in ('"', "\\", "\x00", "á", "中", "🌍"):
        for n in range(33):
            text = "a" * n + special + "b" * (32 - n)
            rows = [{text: text}]
            expected = json.dumps(
                rows, ensure_ascii=False, separators=(",", ":")
            ).encode()
            assert b"".join(guard.json_text_parts(rows, 512, 2)) == expected
    assert guard.json_text_parts("a" * 15 + "\ud800" + "b" * 16, 512, 1) is None


def test_json_text_parts_rollover_and_bounds():
    import json

    rows = ["\x00" * 511, "a" * 511, "á" * 511, "中" * 511, "🌍" * 511] * 40
    parts = guard.json_text_parts(rows, 512, 1)
    assert len(parts) > 1
    assert all(type(p) is bytes and 0 < len(p) <= 65536 for p in parts)
    assert (
        b"".join(parts)
        == json.dumps(rows, ensure_ascii=False, separators=(",", ":")).encode()
    )
    assert guard.json_text_parts([""], 1, 0) is None
    assert guard.json_text_parts([None] * 65536, 512, 64) is None
    assert guard.json_text_parts("x", 1, 0) == ("x",)
    for args in [(0, 1), (10923, 1), (512, -1), (512, 65)]:
        with pytest.raises(ValueError):
            guard.json_text_parts(rows, *args)


def test_json_text_parts_declines_unsupported_without_hooks():
    class Custom(str):
        def __str__(self):
            raise AssertionError

    cycle = []
    cycle.append(cycle)
    for bad in [
        1,
        0.5,
        b"",
        (),
        object(),
        {1: "x"},
        {Custom("x"): True},
        Custom("a"),
        "\ud800",
        cycle,
    ]:
        assert guard.json_text_parts(["s" * 512, bad], 512, 64) is None


@pytest.mark.parametrize("suffix", ["", "á", "中", "🌍"])
def test_json_size_vector_lanes_and_tails(suffix):
    import json

    text = "".join(map(chr, range(256))) + suffix * 48 + "end"
    for start in range(16):
        for trim in range(16):
            stop = len(text) - trim
            encoded = json.dumps(text[start:stop], ensure_ascii=False).encode()
            assert guard.json_string_size(text, start, stop) == len(encoded) - 2
    for lane in range(16):
        text = "x" * lane + "\ud800" + "a" * 32 + suffix
        assert guard.json_string_size(text, 0, 32) is None
        assert guard.json_string_size(text, lane + 1, lane + 17) == 16


@pytest.mark.parametrize("budget", [1, 4096, 262144])
def test_json_size_step_matches_stream(budget):
    parts = (b"[", "", b",", 'a🌍中\n"\\á\0' * 20000, b"]")
    index = offset = size = 0
    while index < len(parts):
        i, j, count = guard.json_size_step(parts, index, offset, budget)
        assert (i, j) > (index, offset)
        index, offset = i, j
        size += count
    assert size == sum(map(len, guard.json_utf8_blocks(parts, 65536)))
    assert guard.json_size_step(parts, index, offset, budget) == (len(parts), 0, 0)


def test_json_size_step_bounds_and_validation():
    assert guard.json_size_step((b"",) * 5000, 0, 0, 1) == (4096, 0, 0)
    assert guard.json_size_step(("x" * 12000 + "\ud800",), 0, 0, 20000) is None
    for cursor in [(-1, 0), (3, 0), (0, 1), (1, -1), (1, 2), (2, 1)]:
        with pytest.raises(ValueError):
            guard.json_size_step((b"", "ab"), *cursor, 1)
    with pytest.raises(ValueError):
        guard.json_size_step((), 0, 0, 0)
    with pytest.raises(TypeError):
        guard.json_size_step((1,), 0, 0, 1)
    with pytest.raises(TypeError):
        guard.json_size_step([], 0, 0, 1)


@pytest.mark.parametrize("marker", ["\x00", "ÿ", "\u7fff", "\u8000", "\uffff", "🌍"])
def test_wide_size_counts_ascii_escapes_and_saturated_lanes(marker):
    import json

    for lane in range(16):
        text = ("\n\t" * 8 + "a" * lane + marker + '"' * (15 - lane)) * 3 + "中"
        expected = len(json.dumps(text, ensure_ascii=False).encode())
        assert guard.json_string_size(text, 0, len(text)) == expected - 2
        assert guard.json_size_step((text,), 0, 0, 4096) == (1, 0, expected)


def test_chatml_groups_calls_and_detaches_containers():
    message = {"type": "message", "role": "assistant", "content": "Olá"}
    call = {"type": "function_call", "name": "read", "call_id": "a", "arguments": "{}"}
    rows = [
        {"type": "turn"},
        message,
        {"type": "reasoning", "text": "private"},
        dict(message, visibility="commentary"),
        {"type": "model_configuration"},
        call,
        dict(call, call_id="b"),
        {"type": "function_call_output", "call_id": "a", "output": "🌍"},
    ]
    expected = [
        {"role": "assistant", "content": "Olá"},
        {
            "role": "assistant",
            "tool_calls": [
                {
                    "id": key,
                    "type": "function",
                    "function": {"name": "read", "arguments": "{}"},
                }
                for key in ("a", "b")
            ],
            "content": "Olá",
        },
        {"role": "tool", "tool_call_id": "a", "content": "🌍"},
    ]
    result = guard.project_chatml(rows)
    assert msgspec.json.encode(result) == msgspec.json.encode(expected)
    result[1]["tool_calls"][0]["function"].clear()
    assert guard.project_chatml(rows) == expected
    rows.clear()
    assert result[-1] == expected[-1]


def test_chatml_declines_unsupported_rows_without_hooks():
    class Key(str):
        def __eq__(self, other):
            pytest.fail("unexpected comparison")

        __hash__ = str.__hash__

    message = {"type": "message", "role": "user", "content": "hello"}
    call = {"type": "function_call", "name": "read", "call_id": "a", "arguments": "{}"}
    for row in (
        {Key("type"): "message"},
        dict(message, content=[]),
        dict(message, content=Key("text")),
        dict(message, visibility="other"),
        dict(message, phase="commentary"),
        dict(call, provider_state={}),
        dict(call, arguments=""),
        dict(call, call_id=None),
        {"type": "function_call_output", "output": {}, "call_id": "a"},
        {"type": "unknown"},
        None,
    ):
        assert guard.project_chatml([message, call, row]) is None
        assert guard.chatml_json_parts([message, call, row], 512) is None
    commentary = dict(message, role="assistant", visibility="commentary")
    assert guard.project_chatml([call, commentary, call]) is None
    assert guard.project_chatml([]) == []
    with pytest.raises(TypeError):
        guard.project_chatml(())


def test_size_cache_cursor_identity_and_interleaved_readers():
    cache = guard.json_size_cache()
    text = 'a"\n🌍' * 15000
    row = {"type": "message", "role": "assistant", "content": text}
    guard.project_chatml([row], cache)
    parts = (b"[", text, b",", text, b"]")

    def walk(budget):
        i = j = 0
        while i < len(parts):
            step = guard.json_size_step(parts, i, j, budget, cache)
            assert step == guard.json_size_step(parts, i, j, budget)
            i, j, count = step
            yield count

    a = walk(4096)
    b = walk(30000)
    total = sum(map(len, guard.json_utf8_blocks(parts, 65536)))
    first = next(a)
    assert sum(b) == total
    assert first + sum(a) == total
    for budget in [1, 65536, total, total + 1]:
        assert sum(walk(budget)) == total
    many = (b"",) * 4095 + (text,)
    assert guard.json_size_step(many, 0, 0, total, cache) == guard.json_size_step(
        many, 0, 0, total
    )
    bad = text + "\ud800"
    guard.project_chatml([dict(row, content=bad)], cache)
    assert guard.json_size_step((bad,), 0, 0, total, cache) is None
    assert guard.json_size_step((bad,), 0, 0, total, cache) is None


def test_size_cache_lifetime_and_collisions():
    import sys

    text = "message" * 1000
    records = [{"type": "message", "role": "user", "content": text}]
    before = sys.getrefcount(text)
    cache = guard.json_size_cache()
    guard.project_chatml(records, cache)
    assert sys.getrefcount(text) == before + 1
    external = text + "external"
    count = sys.getrefcount(external)
    guard.json_size_step((external,), 0, 0, 65536, cache)
    assert sys.getrefcount(external) == count
    del cache
    assert sys.getrefcount(text) == before

    cache = guard.json_size_cache()
    strings = tuple(str(i) + '"' * (512 + i) for i in range(1200))
    for value in strings:
        guard.project_chatml([dict(records[0], content=value)], cache)
        guard.json_size_step((value,), 0, 0, 65536, cache)
    assert guard.json_size_step(strings, 0, 0, 1 << 24, cache) == guard.json_size_step(
        strings, 0, 0, 1 << 24
    )
    with pytest.raises(TypeError):
        guard.project_chatml([], object())
    with pytest.raises(TypeError):
        guard.json_size_step((), 0, 0, 1, object())


def test_size_cache_partial_offsets_and_maximum_expansion():
    cache = guard.json_size_cache()
    text = "\0" * 32768 + "end"
    guard.project_chatml([{"type": "message", "role": "user", "content": text}], cache)
    for offset in (1, 0, 10921, 10922, 10923, 0, 21844, 0):
        args = ((text,), 0, offset, 1)
        assert guard.json_size_step(*args, cache) == guard.json_size_step(*args)


def test_chatml_json_parts_preserve_grouping_and_key_order():
    from itertools import product

    message = {"type": "message", "role": "assistant", "content": 'Olá "🌍"'}
    rows = [
        message,
        dict(message, visibility="commentary"),
        {"type": "function_call", "call_id": "a", "name": "read", "arguments": "{}"},
        {"type": "function_call_output", "call_id": "a", "output": "x" * 13},
        {"type": "reasoning"},
    ]
    for seq in product(rows, repeat=4):
        projected = guard.project_chatml(list(seq))
        parts = guard.chatml_json_parts(list(seq), 13)
        if projected is None:
            assert parts is None
        else:
            assert parts == guard.json_text_parts(projected, 13, 64)
    assert guard.chatml_json_parts([], 512) == (b"[]",)


def test_chatml_json_parts_lifetime_rollover_and_size():
    text = '🌍"\n' * 4096
    row = {"type": "message", "role": "user", "content": "x" * 500}
    records = [row] * 400 + [dict(row, content=text)]
    expected = msgspec.json.encode(guard.project_chatml(records))
    cache = guard.json_size_cache()
    parts = guard.chatml_json_parts(records, 512, cache)
    records.clear()
    row.clear()
    assert parts[-2] is text
    assert (
        b"".join(msgspec.json.encode(p) if type(p) is str else p for p in parts)
        == expected
    )
    index = offset = total = 0
    while index < len(parts):
        index, offset, size = guard.json_size_step(parts, index, offset, 4096, cache)
        total += size
    assert total == len(expected)


def test_chatml_json_parts_bounds():
    for minimum in (0, 12, 10923):
        with pytest.raises(ValueError):
            guard.chatml_json_parts([], minimum)
    for args in (([],), ((), 512), ([], True), ([], 512, object())):
        with pytest.raises(TypeError):
            guard.chatml_json_parts(*args)
    assert guard.chatml_json_parts([{"type": "turn"}] * 65537, 512) is None
    row = {"type": "message", "role": "user", "content": "\ud800"}
    assert guard.chatml_json_parts([row], 512) is None


@pytest.mark.parametrize("width", [111, 112, 113, 127, 128, 129, 65536])
def test_ascii_mask_dense_escapes_and_buffer_edges(width):
    import json

    for count in (31, 32, 33, 63, 64, 65, 256):
        for unit in ("\x00", '\n"\\\x0b\t', "abcdefghijklmno\r", "0123456789abcdef"):
            text = (unit * count)[:count]
            expected = json.dumps(text, ensure_ascii=False).encode()
            assert guard.escape_ascii(text, 0, count) == expected[1:-1]
            for pad in (0, 1, 15, 16):
                data = b" " * pad + expected
                assert list(guard.json_utf8_blocks((b" " * pad, text), width)) == [
                    data[i : i + width] for i in range(0, len(data), width)
                ]


@pytest.mark.parametrize("marker", ["ÿ", "中", "\u8000", "\uffff", "🌍", "\U0010ffff"])
def test_wide_block_lanes_and_scalar_tail(marker):
    import json

    for lane in range(16):
        text = ("a" * lane + marker + '"\\\n\x00' + "b" * (15 - lane)) * 5
        expected = json.dumps(text, ensure_ascii=False).encode()
        for width in (20, 21, 22, 31, 32, 63, 128, 65536):
            assert list(guard.json_utf8_blocks((text,), width)) == [
                expected[i : i + width] for i in range(0, len(expected), width)
            ]


@pytest.mark.parametrize("marker", ["中", "🌍"])
def test_wide_vector_reports_original_surrogate_index(marker):
    for lane in range(16):
        text = marker + "a" * lane + "\ud800" + "b" * 32
        blocks = guard.json_utf8_blocks((b"p" * 64, text), 64)
        assert next(blocks) == b"p" * 64
        with pytest.raises(UnicodeEncodeError) as exc:
            next(blocks)
        assert exc.value.start == lane + 1
        assert list(blocks) == []


def test_pending_records_preserve_order_identity_and_resume_boundary():
    rules = {"begin": True, "end": False}

    def scan(rows, start=0):
        return guard.pending_records(rows, start, "tag", "key", "id", rules)

    rows = [
        {"tag": "end", "key": "absent"},
        {"tag": "begin", "id": "星"},
        {"tag": "end", "key": "", "id": "星"},
        {"tag": "begin", "key": "a"},
        {"tag": "begin", "key": "b"},
        {"tag": "begin", "key": "a"},
        {"tag": "note"},
    ]
    through, pending = scan(rows)
    assert through == 3
    assert list(pending) == ["a", "b"]
    assert pending["a"] is rows[5]
    assert pending["b"] is rows[4]
    rows.extend([{"tag": "end", "key": "a"}, {"tag": "begin", "key": "a"}])
    assert list(scan(rows, through)[1]) == ["b", "a"]
    rows.extend([{"tag": "end", "key": key} for key in ("b", "a")])
    assert scan(rows, through) == (len(rows), {})
    assert scan(rows, len(rows)) == (len(rows), {})


def test_pending_records_decline_without_running_hooks():
    class Key(str):
        __hash__ = str.__hash__

        def __eq__(self, other):
            raise AssertionError

        def __bool__(self):
            raise AssertionError

    class Row(dict):
        def get(self, *_args):
            raise AssertionError

    for row in [
        Row(),
        {Key("tag"): "begin"},
        {"key": Key("a")},
        {"key": 0, "id": "a"},
        {"key": "a", "tag": Key("begin")},
    ]:
        assert (
            guard.pending_records([row], 0, "tag", "key", "id", {"begin": True}) is None
        )


def test_pending_records_reject_invalid_boundaries_and_rules():
    for start in (-1, 1):
        with pytest.raises(ValueError):
            guard.pending_records([], start, "tag", "key", "id", {})
    with pytest.raises(TypeError):
        guard.pending_records([], 0, "tag", "key", "id", {"begin": 1})


def test_plain_tree_leaf_types_and_aliases():
    leaf = b"shared"
    assert (
        guard.is_plain_tree(
            [{"a": [leaf, None, True, 1 << 200, float("nan"), float("inf")]}, leaf]
        )
        is True
    )
    rows = [{"nested": [i]} for i in range(2048)]
    assert guard.is_plain_tree(rows) is True
    rows[-1]["nested"] = rows[0]["nested"]
    assert guard.is_plain_tree(rows) is False
    loop = []
    loop.append({"self": loop})
    assert guard.is_plain_tree(loop) is False


def test_plain_tree_declines_custom_types_without_hooks():
    class Custom(list):
        def __iter__(self):
            raise AssertionError

    class Key(str):
        pass

    for value in (Custom(), {Key("key"): 1}, {1: 2}, (), bytearray(), object()):
        assert guard.is_plain_tree([value]) is False


def test_plain_tree_limits_are_inconclusive():
    value = None
    for _ in range(64):
        value = [value]
    assert guard.is_plain_tree(value) is True
    assert guard.is_plain_tree([value]) is None
    assert guard.is_plain_tree([None] * 65535) is True
    assert guard.is_plain_tree([None] * 65536) is None


def test_copy_plain_tree_copies_containers_and_shares_leaves():
    leaf_string = "shared text"
    leaf_bytes = b"bytes"
    leaf_int = 1 << 200
    source = {
        "text": leaf_string,
        "nested": [leaf_bytes, leaf_int, None, True, float("nan")],
        "map": {"a": [1, 2]},
    }
    copied = guard.copy_plain_tree(source)
    assert copied == source
    assert copied is not source
    assert copied["text"] is leaf_string
    assert copied["nested"] is not source["nested"]
    assert copied["nested"][0] is leaf_bytes
    assert copied["nested"][1] is leaf_int
    assert copied["map"] is not source["map"]
    assert copied["map"]["a"] is not source["map"]["a"]
    copied["nested"].append("new")
    copied["map"]["a"].append(3)
    assert len(source["nested"]) == 5
    assert source["map"]["a"] == [1, 2]
    assert guard.copy_plain_tree(leaf_string) is leaf_string


def test_copy_plain_tree_declines_aliases_hooks_and_limits():
    class Custom(list):
        def __iter__(self):
            raise AssertionError

    class Key(str):
        pass

    child = [1]
    assert guard.copy_plain_tree([child, child]) is None
    loop = []
    loop.append(loop)
    assert guard.copy_plain_tree(loop) is None
    assert guard.copy_plain_tree({"k": Custom()}) is None
    assert guard.copy_plain_tree({Key("k"): 1}) is None
    assert guard.copy_plain_tree({1: 2}) is None
    assert guard.copy_plain_tree((1, 2)) is None
    deep = None
    for _ in range(65):
        deep = [deep]
    assert guard.copy_plain_tree(deep) is None


def test_same_plain_tree_structure_order_and_identity():
    source = {"a": [1, "x", {"b": None}], "c": [2, 3]}
    copied = guard.copy_plain_tree(source)
    assert guard.same_plain_tree(source, copied) is True
    assert guard.same_plain_tree(source, {**source, "c": source["c"]}) is True
    assert guard.same_plain_tree({"a": 1, "b": 2}, {"b": 2, "a": 1}) is False
    assert guard.same_plain_tree([1], [True]) is False
    assert guard.same_plain_tree([10**20], [int("100000000000000000000")]) is False
    assert guard.same_plain_tree(["same"], ["same"]) is True  # interned literal
    text = "".join(["not", "interned"])
    other = "".join(["not", "interned"])
    if text is not other:
        assert guard.same_plain_tree([text], [other]) is False
    assert guard.same_plain_tree([child := [1]], [child]) is True
    assert guard.same_plain_tree((1,), (1,)) is False


@pytest.mark.parametrize("leaf", ["text", 1])
def test_same_plain_tree_charges_repeated_dict_values_at_budget_boundary(leaf):
    # Root + 255 * (one dict + 256 leaves) = 65,536 visited values.
    row = {str(i): leaf for i in range(256)}
    rows = [row] * 255
    assert guard.same_plain_tree(rows, rows)
    rows.append(leaf)
    assert not guard.same_plain_tree(rows, rows)


def test_same_plain_tree_bounds_shared_reference_traversal():
    shared = [1]
    for _ in range(23):
        shared = [shared, shared]
    assert guard.same_plain_tree(shared, shared) is False


def test_json_tree_size_matches_msgspec_for_supported_values():
    values = [
        None,
        True,
        False,
        0,
        -1,
        1 << 62,
        -(1 << 63),
        (1 << 63) - 1,
        "",
        "ascii",
        'quote" slash\\ newline\n tab\t nul\x00',
        "unicode: olá 世界 🌍",
        [1, "a", None, True, {"k": "v"}],
        {"a": [1, 2], "世界": {'quote"': ["\n", -5]}},
        {"": [], "nested": {"x": [[]]}},
    ]
    for value in values:
        expected = len(msgspec.json.encode(value))
        assert guard.json_tree_size(value) == expected, value
    shared = ["shared"]
    assert guard.json_tree_size([shared, shared]) == len(
        msgspec.json.encode([shared, shared])
    )


def test_json_tree_size_declines_unsupported_values_and_cycles():
    class Custom(list):
        pass

    cycle = []
    cycle.append(cycle)
    deep = None
    for _ in range(64):
        deep = [deep]
    for value in [
        1.5,
        float("nan"),
        b"bytes",
        (1, 2),
        {1: "int key"},
        {"bad": object()},
        {"bad": Custom()},
        {"bad": 1 << 100},
        "\ud800",
        cycle,
        [deep],
    ]:
        if value is deep:
            continue
        assert guard.json_tree_size(value) is None, value


def test_chatml_observer_flags_match_records_and_parts():
    records = [
        {"type": "turn"},
        {"type": "message", "role": "user", "content": "hello", "item_id": "u1"},
        {
            "type": "message",
            "role": "assistant",
            "content": "Checking.",
            "visibility": "commentary",
            "item_id": "a1",
        },
        {
            "type": "function_call",
            "call_id": "c1",
            "name": "lookup",
            "arguments": '{"q":1}',
            "item_id": "f1",
        },
        {"type": "function_call_output", "call_id": "c1", "output": "ok"},
        {"type": "message", "role": "assistant", "content": "Done.", "item_id": "a2"},
        {
            "type": "message",
            "role": "assistant",
            "content": "Note.",
            "phase": "commentary",
            "item_id": "a3",
        },
    ]
    projected = guard.project_chatml(records, None, True, True)
    assert projected == [
        {"role": "user", "content": "hello"},
        {
            "role": "assistant",
            "tool_calls": [
                {
                    "id": "c1",
                    "type": "function",
                    "function": {"name": "lookup", "arguments": '{"q":1}'},
                }
            ],
            "content": "Checking.",
            "phase": "commentary",
            "message_id": "a1",
        },
        {"role": "tool", "tool_call_id": "c1", "content": "ok"},
        {"role": "assistant", "content": "Done.", "message_id": "a2"},
        {
            "role": "assistant",
            "content": "Note.",
            "phase": "commentary",
            "message_id": "a3",
        },
    ]
    # Commentary immediately after a completed tool group stays separate.
    separate = [
        {"type": "function_call", "call_id": "c1", "name": "f", "arguments": "{}"},
        {"type": "function_call_output", "call_id": "c1", "output": "ok"},
        {
            "type": "message",
            "role": "assistant",
            "content": "Checking.",
            "visibility": "commentary",
            "item_id": "a1",
        },
        {"type": "message", "role": "assistant", "content": "Done.", "item_id": "a2"},
    ]
    expected = guard.project_chatml(separate, None, True, True)
    parts = guard.chatml_json_parts(separate, 512, None, True, True)
    assert parts is not None
    assert b"".join(guard.json_utf8_blocks(parts, 4096)) == msgspec.json.encode(
        expected
    )
    assert guard.project_chatml(separate) != expected
    assert guard.project_chatml(separate, None, True, False) != expected
    assert guard.project_chatml(separate, None, False, True) != expected


def test_chatml_observer_flags_validate_and_decline():
    base = [{"type": "message", "role": "assistant", "content": "hi", "item_id": "a1"}]
    assert guard.project_chatml(base, None, False, True) == [
        {"role": "assistant", "content": "hi", "message_id": "a1"}
    ]
    assert guard.project_chatml(base, None, True, True) == [
        {"role": "assistant", "content": "hi", "message_id": "a1"}
    ]
    assert guard.project_chatml(
        [{"type": "message", "role": "user", "content": "hi", "item_id": "u1"}],
        None,
        True,
        True,
    ) == [{"role": "user", "content": "hi"}]
    assert (
        guard.project_chatml(
            [{"type": "message", "role": "assistant", "content": "hi", "item_id": 1}],
            None,
            False,
            True,
        )
        is None
    )
    assert (
        guard.project_chatml(
            [
                {
                    "type": "message",
                    "role": "assistant",
                    "content": "hi",
                    "phase": "commentary",
                }
            ],
            None,
            False,
            True,
        )
        is None
    )
    assert (
        guard.project_chatml(
            [
                {
                    "type": "message",
                    "role": "assistant",
                    "content": "hi",
                    "phase": "other",
                }
            ],
            None,
            True,
            False,
        )
        is None
    )
    for bad in [0, 1, None, "yes"]:
        with pytest.raises(TypeError):
            guard.project_chatml(base, None, bad)
        with pytest.raises(TypeError):
            guard.chatml_json_parts(base, 512, None, bad)


@pytest.mark.parametrize(
    "alphabet",
    [
        'abc\x00\x0b\n"\\',
        'abcéÿ\x1f\t"\\',
        'aé\u07ff\u0800中\u8000\uffff\x00\x0b\n"\\',
        "日\u07ff\u0800\ud7ff\ue000\uffff",
    ],
)
def test_json_size_long_strings_at_vector_boundaries(alphabet):
    text = (alphabet * 400)[:1024]
    for start in (0, 1, 15, 16, 31, 32, 63):
        for length in (255, 256, 257, 287, 288, 289, 513):
            stop = start + length
            assert guard.json_string_size(text, start, stop) == (
                len(msgspec.json.encode(text[start:stop])) - 2
            )


def test_json_size_long_bmp_surrogates():
    text = "日" * 311 + "\ud800" + "é" * 320
    assert guard.json_string_size(text, 0, len(text)) is None
    for start, stop in ((0, 311), (312, len(text))):
        assert guard.json_string_size(text, start, stop) == (
            len(msgspec.json.encode(text[start:stop])) - 2
        )


@pytest.mark.parametrize("marker", ['"', "\\", "\x00", "é", "中", "\uffff", "🌍"])
def test_utf8_blocks_single_special_in_wide_vector(marker):
    for lane in range(16):
        # Force both wide string representations even for ASCII escapes.
        prefix = "a" * lane + marker + "b" * (15 - lane)
        for suffix in ("中", "🌍"):
            text = prefix * 16 + suffix
            encoded = msgspec.json.encode(text)
            for width in (21, 22, 31, 32, 65):
                assert list(guard.json_utf8_blocks((text,), width)) == [
                    encoded[i : i + width] for i in range(0, len(encoded), width)
                ]


def test_utf8_blocks_reports_sparse_surrogate_after_prior_block():
    blocks = guard.json_utf8_blocks((b"x" * 64, "a" * 17 + "\ud800" + "b" * 64), 64)
    assert next(blocks) == b"x" * 64
    with pytest.raises(UnicodeEncodeError):
        next(blocks)


@pytest.mark.parametrize("unit", ["abc", '\x00\x0b\n\t"\\', "x" * 31 + "\n"])
def test_long_ascii_upload_across_vector_and_output_boundaries(unit):
    text = unit * 701
    expected = msgspec.json.encode(text)
    for width in (223, 224, 255, 256, 257, 511, 512, 513, 65536):
        for pad in (0, 1, 31):
            prefix = b"x" * pad
            combined = prefix + expected
            assert list(guard.json_utf8_blocks((prefix, text), width)) == [
                combined[i : i + width] for i in range(0, len(combined), width)
            ]
    for start in (0, 1, 31, 32, 63):
        assert (
            guard.escape_ascii(text, start, len(text) - 1)
            == msgspec.json.encode(text[start:-1])[1:-1]
        )
