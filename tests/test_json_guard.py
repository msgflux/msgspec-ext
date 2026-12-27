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
