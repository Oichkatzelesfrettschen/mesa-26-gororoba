import importlib.util
import os
import sys

_test_dir = os.path.dirname(__file__)
_format_dir = os.path.normpath(os.path.join(_test_dir, "../../../util/format"))
_module_path = os.path.join(_test_dir, "terascale_formats.py")
_original_sys_path = list(sys.path)
try:
    sys.path.insert(0, _format_dir)
    _module_spec = importlib.util.spec_from_file_location(
        "terascale_formats_under_test", _module_path
    )
    assert _module_spec is not None
    assert _module_spec.loader is not None
    _terascale_formats = importlib.util.module_from_spec(_module_spec)
    _module_spec.loader.exec_module(_terascale_formats)
finally:
    sys.path[:] = _original_sys_path

NumberTypeInfo = _terascale_formats.NumberTypeInfo


def test_number_type_info_is_equal_ignoring_sign_none():
    info = NumberTypeInfo("UNORM", "SNORM")
    assert info.is_equal_ignoring_sign(None) is False


def test_number_type_info_is_equal_ignoring_sign_same():
    info = NumberTypeInfo("UNORM", "SNORM")
    assert info.is_equal_ignoring_sign("UNORM") is True


def test_number_type_info_is_equal_ignoring_sign_opposite():
    info = NumberTypeInfo("UNORM", "SNORM")
    assert info.is_equal_ignoring_sign("SNORM") is True


def test_number_type_info_is_equal_ignoring_sign_different():
    info = NumberTypeInfo("UNORM", "SNORM")
    assert info.is_equal_ignoring_sign("UINT") is False


def test_number_type_info_is_equal_ignoring_sign_no_opposite():
    info = NumberTypeInfo("FLOAT")
    assert info.is_equal_ignoring_sign("FLOAT") is True
    assert info.is_equal_ignoring_sign("UNORM") is False


def test_each_table_slot_has_one_entry():
    formats = _terascale_formats.u_format_parse.parse(
        os.path.join(_format_dir, "u_format.yaml")
    )
    host_order = [fmt.name for fmt in _terascale_formats.table_formats(formats, False)]
    fixed_le = [fmt.name for fmt in _terascale_formats.table_formats(formats, True)]
    assert fixed_le
    # A little-endian host resolves each fixed name to its host-order slot.
    assert len(host_order) == len({name.removesuffix("_LE") for name in host_order})
    assert {name.removesuffix("_LE") for name in fixed_le} <= set(host_order)
    # A big-endian host owns one slot per name across both sections.
    assert len(host_order + fixed_le) == len(formats)


def test_generated_table_defines_the_endian_macro(capsys, monkeypatch):
    # An undefined macro reads as zero in #if and drops the section in silence.
    monkeypatch.setattr(
        sys, "argv", [_module_path, os.path.join(_format_dir, "u_format.yaml")]
    )
    _terascale_formats.main()
    lines = capsys.readouterr().out.splitlines()
    assert lines.index('#include "util/u_endian.h"') < lines.index(
        "#if UTIL_ARCH_BIG_ENDIAN"
    )


if __name__ == "__main__":
    import pytest

    raise SystemExit(pytest.main([__file__]))
