"""Unit tests for scripts/verify_kdk_symbols.py."""

import importlib.util
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SCRIPT = REPO / "scripts" / "verify_kdk_symbols.py"

spec = importlib.util.spec_from_file_location("verify_kdk_symbols", SCRIPT)
verifier = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verifier)


class VerifyKdkSymbolsTest(unittest.TestCase):
    def test_extracts_all_current_hooked_symbols(self):
        by_target = verifier.extract_hooked_symbols(REPO / "src")
        self.assertIn("kernel", by_target)
        self.assertIn("_namei", by_target["kernel"])
        self.assertIn("_sysctl__children", by_target["kernel"])
        self.assertIn("_vfs_context_kernel", by_target["kernel"])
        self.assertIn("_vnode_getfromfd", by_target["kernel"])
        self.assertIn("__ZNK9IODTNVRAM27copyPropertyWithGUIDAndNameEPKhPKc", by_target["kernel"])
        self.assertIn("__ZNK13AppleEFINVRAM12copyPropertyEPK8OSSymbolb", by_target["AppleEFINVRAM"])
        self.assertIn("__ZN14ACMKernelUtils16getEOSDeviceTypeEv", by_target["AppleCredentialManager"])
        self.assertEqual(len(by_target["AppleBCMWLANCoreMac"]), 4)

    def test_extracts_image4_symbols_and_ignores_comments(self):
        with tempfile.TemporaryDirectory() as td:
            src = Path(td)
            (src / "sample.cpp").write_text(
                '// patcher.solveSymbol(index, "__img4_comment_only");\n'
                'patcher.solveSymbol(index, "__img4_chip_cryptex1_boot_x86");\n'
                'KernelPatcher::RouteRequest req("_img4_firmware_execute", fn, orig);\n',
                encoding="utf-8",
            )
            by_target = verifier.extract_hooked_symbols(src)
            self.assertEqual(
                by_target,
                {"AppleImage4": ["__img4_chip_cryptex1_boot_x86", "_img4_firmware_execute"]},
            )

    def test_parses_dwarf_struct_skipping_forward_declarations(self):
        sample = """\
0x00000010: DW_TAG_structure_type
              DW_AT_name\t("nameidata")
              DW_AT_declaration\t(true)

0x00000020: DW_TAG_structure_type
              DW_AT_name\t("nameidata")
              DW_AT_byte_size\t(0x01a0)

0x00000028:   DW_TAG_member
                DW_AT_name\t("ni_dirp")
                DW_AT_data_member_location\t(0x00)

0x00000030:   DW_TAG_member
                DW_AT_name\t("ni_dvp")
                DW_AT_data_member_location\t(0x30)

0x00000038:   DW_TAG_member
                DW_AT_name\t("ni_atfd")
                DW_AT_data_member_location\t(0x0198)

0x00000040:   NULL
"""
        parsed = verifier.parse_dwarf_struct(sample, "nameidata")
        self.assertEqual(parsed, (0x1A0, {"ni_dirp": 0x00, "ni_dvp": 0x30, "ni_atfd": 0x198}))

    def test_verify_vfs_dwarf_layouts_accepts_26_0_and_26_4_and_catches_drift(self):
        base_nd = dict(verifier.EXPECTED_NAMEIDATA_OFFSETS)
        cn = (0x40, dict(verifier.EXPECTED_COMPONENTNAME_OFFSETS))
        va = (456, {})

        # Tahoe 26.0-26.3.2 (408 bytes, no ni_atfd)
        self.assertEqual(verifier.verify_vfs_dwarf_layouts((0x198, dict(base_nd)), cn, va), [])

        # Tahoe 26.4+ (416 bytes, ni_atfd at +0x198)
        nd_264 = dict(base_nd, ni_atfd=0x198)
        self.assertEqual(verifier.verify_vfs_dwarf_layouts((0x1A0, nd_264), cn, va), [])

        # Shifted ni_dvp, shifted ni_atfd, shifted cn_context, and oversized vnode_attr must fail.
        bad_nd = dict(base_nd, ni_dvp=0x38, ni_atfd=0x19C)
        bad_cn = (0x40, dict(verifier.EXPECTED_COMPONENTNAME_OFFSETS, cn_context=0x10))
        bad_va = (520, {})
        errors = verifier.verify_vfs_dwarf_layouts((0x1A0, bad_nd), bad_cn, bad_va)
        self.assertTrue(any("ni_dvp" in e for e in errors))
        self.assertTrue(any("ni_atfd" in e for e in errors))
        self.assertTrue(any("cn_context" in e for e in errors))
        self.assertTrue(any("vnode_attr" in e for e in errors))


if __name__ == "__main__":
    unittest.main()
