#!/usr/bin/env python3
"""Unit tests for scripts/build_t2_usb_efis.py."""

from __future__ import annotations

import plistlib
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts"))

import build_t2_usb_efis  # noqa: E402
import test_cycle  # noqa: E402


def _make_fake_kext(parent: Path, name: str, version: str, *, has_executable: bool = True) -> Path:
    kext = parent / name
    contents = kext / "Contents"
    contents.mkdir(parents=True, exist_ok=True)
    stem = name.removesuffix(".kext")
    info = {
        "CFBundleIdentifier": f"org.t2tahoefixup.{stem}",
        "CFBundleName": stem,
        "CFBundleVersion": version,
        "CFBundleShortVersionString": version,
    }
    (contents / "Info.plist").write_bytes(plistlib.dumps(info))
    if has_executable:
        macos = contents / "MacOS"
        macos.mkdir(parents=True, exist_ok=True)
        (macos / stem).write_bytes(b"\xcf\xfa\xed\xfe" + b"\x00" * 60)
    return kext


def _make_zip_from_entries(zip_path: Path, entries: dict[str, bytes]) -> None:
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for arcname, data in entries.items():
            zf.writestr(arcname, data)


def _make_fake_bridgepatcher_payloads(root: Path) -> Path:
    payloads = root / "payloads"

    # OpenCore-RELEASE.zip
    _make_zip_from_entries(
        payloads / "OpenCore" / "OpenCore-RELEASE.zip",
        {
            "OpenCore-Build/EFI/OC/OpenCore.efi": b"MZOC",
            "OpenCore-Build/EFI/OC/Drivers/OpenRuntime.efi": b"MZOR",
            "OpenCore-Build/EFI/OC/Drivers/OpenCanopy.efi": b"MZCN",
            "OpenCore-Build/EFI/OC/Drivers/OpenLinuxBoot.efi": b"MZLB",
            "OpenCore-Build/EFI/OC/Drivers/ResetNvramEntry.efi": b"MZRN",
            "OpenCore-Build/EFI/OC/Drivers/OpenLegacyBoot.efi": b"MZUN",
            "OpenCore-Build/EFI/OC/Tools/OpenShell.efi": b"MZSH",
            "OpenCore-Build/System/Library/CoreServices/boot.efi": b"MZBT",
            "OpenCore-Build/.DS_Store": b"junk",
            "__MACOSX/OpenCore-Build/._OpenCore.efi": b"junk",
        },
    )

    # Drivers
    (payloads / "Drivers").mkdir(parents=True, exist_ok=True)
    (payloads / "Drivers" / "apfs_aligned.efi").write_bytes(b"MZAPFS")
    (payloads / "Drivers" / "diags.efi").write_bytes(b"MZDIAGS")

    # Resources.zip
    _make_zip_from_entries(
        payloads / "Resources" / "Resources.zip",
        {
            "Resources/Image/Acidanthera/GoldenGate/Apple.icns": b"icns",
            "Resources/.DS_Store": b"junk",
        },
    )

    # Lilu and EFICheckDisabler
    _make_zip_from_entries(
        payloads / "Kexts" / "Acidanthera" / "Lilu-v1.7.2-RELEASE.zip",
        {
            "Lilu.kext/Contents/Info.plist": plistlib.dumps({"CFBundleVersion": "1.7.2"}),
            "Lilu.kext/Contents/MacOS/Lilu": b"LILU",
        },
    )
    _make_zip_from_entries(
        payloads / "Kexts" / "Acidanthera" / "EFICheckDisabler.zip",
        {
            "EFICheckDisabler.kext/Contents/Info.plist": plistlib.dumps({"CFBundleVersion": "1.0.0"}),
        },
    )

    # Template config.plist
    template = {
        "#Revision": {},
        "ACPI": {"Add": [{"Path": "SSDT-CPBG.aml", "Enabled": False}], "Delete": [], "Patch": []},
        "Booter": {
            "Quirks": {
                "AvoidRuntimeDefrag": True,
                "DevirtualiseMmio": False,
                "EnableSafeModeSlide": True,
                "EnableWriteUnprotector": True,
                "ForceBooterSignature": True,
                "ProtectSecureBoot": True,
                "ProvideCustomSlide": False,
                "RebuildAppleMemoryMap": False,
                "SetupVirtualMap": True,
                "SyncRuntimePermissions": False,
            },
            "Patch": [
                {"Comment": "Skip Board ID check", "Enabled": False},
                {"Comment": "Patch SkipLogo", "Enabled": False},
                {"Comment": "Redirect T2 ARV root-hash manifest to x86legacyap", "Enabled": False},
            ],
        },
        "DeviceProperties": {"Add": {"PciRoot(0x0)": {"foo": b"bar"}}, "Delete": {}},
        "Kernel": {
            "Add": [
                {"BundlePath": "Lilu.kext", "PlistPath": "Contents/Info.plist", "ExecutablePath": "Contents/MacOS/Lilu", "MinKernel": "8.0.0", "Enabled": False},
                {"BundlePath": "WhateverGreen.kext", "PlistPath": "Contents/Info.plist", "ExecutablePath": "Contents/MacOS/WhateverGreen", "MinKernel": "", "Enabled": False},
                {"BundlePath": "T2TahoeFixup.kext", "PlistPath": "Contents/Info.plist", "ExecutablePath": "Contents/MacOS/T2TahoeFixup", "MinKernel": "25.0.0", "Enabled": False},
                {"BundlePath": "T2WLANInjector.kext", "PlistPath": "Contents/Info.plist", "ExecutablePath": "", "MinKernel": "25.0.0", "Enabled": False},
                {"BundlePath": "T2WLANHashstore.kext", "PlistPath": "Contents/Info.plist", "ExecutablePath": "Contents/MacOS/T2WLANHashstore", "MinKernel": "25.0.0", "Enabled": False},
                {"BundlePath": "EFICheckDisabler.kext", "PlistPath": "Contents/Info.plist", "ExecutablePath": "", "MinKernel": "", "Enabled": False},
            ],
            "Block": [{"Identifier": "com.apple.driver.AppleSSE", "Enabled": False}],
            "Force": [],
            "Patch": [{"Comment": "Unused", "Enabled": False}],
            "Quirks": {
                "CustomSMBIOSGuid": True,
                "DisableIoMapper": True,
                "DisableIoMapperMapping": True,
                "DisableLinkeditJettison": False,
                "PanicNoKextDump": False,
                "ProvideCurrentCpuInfo": False,
                "SetApfsTrimTimeout": 0,
            },
        },
        "Misc": {
            "Boot": {
                "HibernateMode": "Auto",
                "HibernateSkipsPicker": True,
                "LauncherOption": "Full",
                "LauncherPath": "Default",
                "ShowPicker": True,
                "Timeout": 5,
            },
            "Security": {
                "ApECID": 1,
                "DmgLoading": "Signed",
                "SecureBootModel": "Default",
                "Vault": "Optional",
            },
        },
        "NVRAM": {
            "Add": {},
            "Delete": {},
            "LegacyOverwrite": False,
            "LegacySchema": {},
            "WriteFlash": True,
        },
        "PlatformInfo": {
            "Automatic": True,
            "CustomMemory": True,
            "UpdateDataHub": True,
            "UpdateNVRAM": True,
            "UpdateSMBIOS": True,
            "UpdateSMBIOSMode": "Create",
            "UseRawUuidEncoding": True,
            "Generic": {
                "AdviseFeatures": True,
                "MLB": "TESTMLB",
                "MaxBIOSVersion": True,
                "ProcessorType": 0,
                "ROM": b"\x11\x22\x33\x44\x55\x66",
                "SpoofVendor": True,
                "SystemMemoryStatus": "Auto",
                "SystemProductName": "MacBookPro16,2",
                "SystemSerialNumber": "TESTSERIAL",
                "SystemUUID": "00000000-0000-0000-0000-000000000000",
            },
        },
        "UEFI": {
            "APFS": {"EnableJumpstart": True},
            "ProtocolOverrides": {"DataHub": True},
            "Drivers": [
                {"Path": "OpenRuntime.efi", "Enabled": False},
                {"Path": "OpenCanopy.efi", "Enabled": False},
                {"Path": "apfs_aligned.efi", "Enabled": False},
                {"Path": "OpenLinuxBoot.efi", "Enabled": False},
                {"Path": "OpenLegacyBoot.efi", "Enabled": False},
                {"Path": "ResetNvramEntry.efi", "Enabled": False},
            ],
        },
    }
    (payloads / "Config").mkdir(parents=True, exist_ok=True)
    (payloads / "Config" / "config.plist").write_bytes(plistlib.dumps(template))
    return payloads


class TestBuildT2UsbEfis(unittest.TestCase):
    def test_model_list_matches_test_cycle_dropped_models(self) -> None:
        self.assertEqual(len(build_t2_usb_efis.DROPPED_T2_MODELS), 10)
        builder_models = {
            (m.model, m.board_id, m.bridge_model, m.ap_board_id)
            for m in build_t2_usb_efis.DROPPED_T2_MODELS
        }
        cycle_models = set(test_cycle.DROPPED_MODELS)
        self.assertEqual(builder_models, cycle_models)

    def test_build_all_ten_models_debug_and_release(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            payloads = _make_fake_bridgepatcher_payloads(root / "bp")
            kexts_src = root / "built"
            t2fixup = _make_fake_kext(kexts_src, "T2TahoeFixup.kext", "1.2.2")
            wlan_inj = _make_fake_kext(kexts_src, "T2WLANInjector.kext", "1.2.2", has_executable=False)
            wlan_hash = _make_fake_kext(kexts_src, "T2WLANHashstore.kext", "1.2.2")

            out_debug = root / "out_debug"
            for spec in build_t2_usb_efis.DROPPED_T2_MODELS:
                zip_path = build_t2_usb_efis.build_model_usb_efi(
                    spec,
                    payloads_dir=payloads,
                    t2fixup_kext=t2fixup,
                    t2wlan_injector_kext=wlan_inj,
                    t2wlan_hashstore_kext=wlan_hash,
                    out_dir=out_debug,
                    version="1.2.2",
                    tag="v1.2.2-rc.1",
                    variant="debug",
                    ocvalidate_bin=None,
                )
                self.assertTrue(zip_path.is_file())
                self.assertNotIn(",", zip_path.name)
                with zipfile.ZipFile(zip_path) as zf:
                    prefix = f"T2TahoeFixup-USB-EFI-{spec.slug}/"
                    readme = zf.read(f"{prefix}README.txt").decode("utf-8")
                    self.assertIn(spec.model, readme)
                    self.assertIn("EXISTING macOS Tahoe", readme)
                    self.assertIn("v1.2.2-rc.1", readme)
                    cfg = plistlib.loads(zf.read(f"{prefix}EFI/OC/config.plist"))
                    self.assertEqual(cfg["Kernel"]["Quirks"]["ProvideCurrentCpuInfo"], spec.model in ("MacBookAir8,1", "MacBookAir8,2"))
                    self.assertEqual(cfg["Misc"]["Boot"]["LauncherPath"], "\\boot.efi" if spec.model == "iMacPro1,1" else "Default")
                    self.assertIn("-t2dbg", cfg["NVRAM"]["Add"][build_t2_usb_efis.APPLE_BOOT_NVRAM_GUID]["boot-args"].split())

            # Release variant omits -t2dbg and is byte-for-byte deterministic across runs.
            spec = build_t2_usb_efis.DROPPED_T2_BY_MODEL["Macmini8,1"]
            z1 = build_t2_usb_efis.build_model_usb_efi(
                spec,
                payloads_dir=payloads,
                t2fixup_kext=t2fixup,
                t2wlan_injector_kext=wlan_inj,
                t2wlan_hashstore_kext=wlan_hash,
                out_dir=root / "rel1",
                version="1.2.2",
                tag="v1.2.2",
                variant="release",
                ocvalidate_bin=None,
            )
            z2 = build_t2_usb_efis.build_model_usb_efi(
                spec,
                payloads_dir=payloads,
                t2fixup_kext=t2fixup,
                t2wlan_injector_kext=wlan_inj,
                t2wlan_hashstore_kext=wlan_hash,
                out_dir=root / "rel2",
                version="1.2.2",
                tag="v1.2.2",
                variant="release",
                ocvalidate_bin=None,
            )
            self.assertEqual(z1.read_bytes(), z2.read_bytes())

    def test_refuses_zip_slip_and_symlinks(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            evil_zip = root / "evil.zip"
            _make_zip_from_entries(evil_zip, {"../escape.txt": b"nope"})
            with self.assertRaises(ValueError):
                build_t2_usb_efis.safe_extract_zip(evil_zip, root / "dest")

            src_dir = root / "kext"
            src_dir.mkdir()
            (src_dir / "link").symlink_to("/etc/passwd")
            with self.assertRaises(ValueError):
                build_t2_usb_efis.copy_clean_tree(src_dir, root / "out")

    def test_merge_checksum_lines_preserves_existing_and_replaces_updated(self) -> None:
        existing = (
            "1111  T2TahoeFixup-1.2.2-Release.zip\n"
            "2222  T2TahoeFixup-1.2.2-Debug.zip\n"
            "3333  T2TahoeFixup-1.2.2-USB-EFI-Macmini8.1-Debug.zip\n"
        )
        merged = build_t2_usb_efis.merge_checksum_lines(
            existing,
            [
                "AAAA  T2TahoeFixup-1.2.2-USB-EFI-Macmini8.1-Debug.zip",
                "BBBB  T2TahoeFixup-1.2.2-USB-EFI-iMacPro1.1-Debug.zip",
            ],
        )
        self.assertEqual(
            merged,
            "1111  T2TahoeFixup-1.2.2-Release.zip\n"
            "2222  T2TahoeFixup-1.2.2-Debug.zip\n"
            "aaaa  T2TahoeFixup-1.2.2-USB-EFI-Macmini8.1-Debug.zip\n"
            "bbbb  T2TahoeFixup-1.2.2-USB-EFI-iMacPro1.1-Debug.zip\n",
        )


if __name__ == "__main__":
    unittest.main()
