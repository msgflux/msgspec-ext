import pytest

eligible = pytest.importorskip("msgspec_ext.json_guard").eligible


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
