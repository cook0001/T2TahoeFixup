#!/usr/bin/env python3
"""Build and validate per-model OpenCore USB Test EFI archives for all 10 dropped T2 Macs."""

from __future__ import annotations

import argparse
import hashlib
import os
import platform
import plistlib
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import zipfile
from dataclasses import dataclass
from pathlib import Path
from typing import Any

# Clean-room 32-byte BridgeVersion.bin floor payload (15.16.0.0):
# header 0x00000101, major 15, minor 16, build 0, plus 16 zero bytes.
# Keeps T2 SEP SKS (EP 7) unlocked after a fresh BridgeOSBootSessionUUID
# without tripping AppleFailedBootPolicy on any shipping T2 bridgeOS.
T2_BRIDGE_VERSION_BIN = struct.pack("<IIIIIIII", 0x00000101, 15, 16, 0, 0, 0, 0, 0)

APPLE_BOOT_NVRAM_GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
APPLE_SECURE_BOOT_GUID = "94B73556-2197-4702-82A8-3E1337DAFBFB"
OPENCORE_NVRAM_GUID = "4D1FDA02-38C7-4A6A-9CC6-4BCCA8B30102"

CSR_ALLOW_TAHOE_TESTING = b"\x03\x08\x00\x00"  # 0x0803

REQUIRED_BOOTER_PATCHES = (
    "Skip Board ID check",
    "Redirect T2 ARV root-hash manifest to x86legacyap",
)

REQUIRED_DRIVERS = (
    "OpenRuntime.efi",
    "OpenCanopy.efi",
    "apfs_aligned.efi",
    "OpenLinuxBoot.efi",
    "ResetNvramEntry.efi",
)

T2_NVRAM_DELETE_KEYS = (
    "boot-args",
    "csr-active-config",
    "amfi-allow-arguments",
    "BridgeOSHardwareModel",
    "boot-image",
    "boot-image-key",
    "boot-signature",
    "IOHibernateRTCVariables",
)

OPENCORE_NVRAM_SCRUB_KEYS = (
    "revcpu",
    "revcpuname",
    "revblock",
    "revpatch",
)

DROPPED_WIFI_MODELS = frozenset(
    {
        "MacBookAir8,1",
        "MacBookAir8,2",
        "MacBookAir9,1",
        "MacBookPro15,4",
        "MacBookPro16,3",
    }
)

PROVIDE_CURRENT_CPU_INFO_MODELS = frozenset(
    {
        "MacBookAir8,1",
        "MacBookAir8,2",
    }
)

DUAL_DP_MODELS = frozenset(
    {
        "iMacPro1,1",
    }
)

# Fixed ZIP timestamp (2025-01-01 00:00:00) for reproducible archive bytes.
FIXED_ZIP_DATE = (2025, 1, 1, 0, 0, 0)


@dataclass(frozen=True)
class T2ModelSpec:
    model: str
    board_id: str
    bridge_model: str
    ap_board_id: str
    needs_wifi_kexts: bool
    provide_current_cpu_info: bool
    dual_dp_chainload: bool

    @property
    def slug(self) -> str:
        # GitHub Releases rewrites commas in asset filenames to dots, so use dots
        # directly to keep local filenames, release URLs, and SHA256SUMS.txt aligned.
        return self.model.replace(",", ".")


DROPPED_T2_MODELS: tuple[T2ModelSpec, ...] = (
    T2ModelSpec("iMacPro1,1", "Mac-7BA5B2D9E42DDD94", "j137ap", "0x0A", False, False, True),
    T2ModelSpec("MacBookAir8,1", "Mac-827FAC58A8FDFA22", "j140kap", "0x17", True, True, False),
    T2ModelSpec("MacBookAir8,2", "Mac-226CB3C6A851A671", "j140aap", "0x37", True, True, False),
    T2ModelSpec("MacBookAir9,1", "Mac-0CFF9C7C2B63DF8D", "j230kap", "0x3F", True, False, False),
    T2ModelSpec("MacBookPro15,1", "Mac-937A206F2EE63C01", "j680ap", "0x0B", False, False, False),
    T2ModelSpec("MacBookPro15,2", "Mac-827FB448E656EC26", "j132ap", "0x0C", False, False, False),
    T2ModelSpec("MacBookPro15,3", "Mac-1E7E29AD0135F9BC", "j780ap", "0x07", False, False, False),
    T2ModelSpec("MacBookPro15,4", "Mac-53FDB3D8DB8CA971", "j213ap", "0x18", True, False, False),
    T2ModelSpec("MacBookPro16,3", "Mac-E7203C0F68AA0004", "j223ap", "0x3B", True, False, False),
    T2ModelSpec("Macmini8,1", "Mac-7BA5B2DFE22DDD8C", "j174ap", "0x0E", False, False, False),
)

DROPPED_T2_BY_MODEL: dict[str, T2ModelSpec] = {spec.model: spec for spec in DROPPED_T2_MODELS}


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest()


def safe_extract_zip(zip_path: Path, dest_dir: Path, *, strip_prefix: str = "") -> None:
    dest_resolved = dest_dir.resolve()
    with zipfile.ZipFile(zip_path) as zf:
        for info in zf.infolist():
            raw_name = info.filename.replace("\\", "/")
            if not raw_name or raw_name.startswith("__MACOSX/") or "/__MACOSX/" in raw_name:
                continue
            parts = [p for p in raw_name.split("/") if p not in ("", ".")]
            if not parts or ".." in parts:
                raise ValueError(f"Unsafe zip entry in {zip_path}: {info.filename!r}")
            if any(p == ".DS_Store" or p.startswith("._") for p in parts):
                continue
            if strip_prefix:
                if parts[0] != strip_prefix:
                    continue
                parts = parts[1:]
                if not parts:
                    continue
            # Refuse symlinks inside archives.
            mode = (info.external_attr >> 16) & 0o170000
            if mode == stat.S_IFLNK:
                raise ValueError(f"Symlink entry refused in {zip_path}: {info.filename!r}")
            target = (dest_resolved / Path(*parts)).resolve()
            if not target.is_relative_to(dest_resolved):
                raise ValueError(f"Zip entry escapes target directory: {info.filename!r}")
            if info.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with zf.open(info) as src, target.open("wb") as dst:
                    shutil.copyfileobj(src, dst)


def copy_clean_tree(src: Path, dst: Path) -> None:
    src = src.resolve()
    if src.is_symlink() or not src.is_dir():
        raise ValueError(f"Expected non-symlink directory: {src}")
    dst.mkdir(parents=True, exist_ok=True)
    for root, dirs, files in os.walk(src, followlinks=False):
        root_path = Path(root)
        rel_root = root_path.relative_to(src)
        dirs[:] = sorted(d for d in dirs if d != "__MACOSX")
        for d in dirs:
            d_src = root_path / d
            if d_src.is_symlink():
                raise ValueError(f"Refusing symlink directory in kext bundle: {d_src}")
            (dst / rel_root / d).mkdir(parents=True, exist_ok=True)
        for fname in sorted(files):
            if fname == ".DS_Store" or fname.startswith("._"):
                continue
            f_src = root_path / fname
            st = os.lstat(f_src)
            if stat.S_ISLNK(st.st_mode) or not stat.S_ISREG(st.st_mode):
                raise ValueError(f"Refusing non-regular file in kext bundle: {f_src}")
            f_dst = dst / rel_root / fname
            f_dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(f_src, f_dst)


def find_lilu_release_zip(payloads_dir: Path) -> Path:
    matches = sorted((payloads_dir / "Kexts" / "Acidanthera").glob("Lilu-v*-RELEASE.zip"))
    if len(matches) != 1:
        raise FileNotFoundError(
            f"Expected exactly one Lilu-v*-RELEASE.zip under {payloads_dir / 'Kexts' / 'Acidanthera'}, found: {matches}"
        )
    return matches[0]


def resolve_ocvalidate(payloads_dir: Path) -> Path | None:
    system = platform.system().lower()
    if system == "darwin":
        candidate = payloads_dir / "OpenCore" / "ocvalidate"
    elif system == "linux":
        candidate = payloads_dir / "OpenCore" / "ocvalidate.linux"
    else:
        return None
    if candidate.is_file():
        return candidate
    return None


def usb_efi_archive_name(version: str, spec: T2ModelSpec, variant: str, archive_tag: str = "") -> str:
    variant_label = "Debug" if variant.lower() == "debug" else "Release"
    stem = f"T2TahoeFixup-{version}-{archive_tag}" if archive_tag else f"T2TahoeFixup-{version}"
    return f"{stem}-USB-EFI-{spec.slug}-{variant_label}.zip"


def build_config_plist(
    template_path: Path,
    spec: T2ModelSpec,
    *,
    version: str,
    tag: str,
    variant: str,
) -> dict[str, Any]:
    cfg: dict[str, Any] = plistlib.loads(template_path.read_bytes())
    variant_label = "Debug" if variant.lower() == "debug" else "Release"

    # Revision metadata (informational only; ignored by OpenCore at runtime).
    rev = cfg.setdefault("#Revision", {})
    rev["Build-Version"] = f"T2TahoeFixup {version} ({tag or variant_label})"
    rev["Build-Type"] = "T2TahoeFixup USB Test EFI"
    rev["OpenCore-Version"] = "1.0.9 - RELEASE"
    rev["Original-Model"] = spec.model

    # T2 Macs require zero ACPI tables/patches and zero DeviceProperties overrides.
    cfg["ACPI"]["Add"] = []
    cfg["ACPI"]["Delete"] = []
    cfg["ACPI"]["Patch"] = []
    cfg["DeviceProperties"]["Add"] = {}
    cfg["DeviceProperties"]["Delete"] = {}

    # Booter quirks: T2-safe defaults (ProtectSecureBoot=False, ForceBooterSignature=False).
    cfg["Booter"]["Quirks"].update(
        {
            "AvoidRuntimeDefrag": False,
            "DevirtualiseMmio": False,
            "EnableSafeModeSlide": False,
            "EnableWriteUnprotector": False,
            "ForceBooterSignature": False,
            "ProtectSecureBoot": False,
            "ProvideCustomSlide": False,
            "RebuildAppleMemoryMap": False,
            "SetupVirtualMap": False,
            "SyncRuntimePermissions": False,
        }
    )

    # Booter patches: keep only Skip Board ID check and ARV x86legacyap redirect.
    kept_booter_patches: list[dict[str, Any]] = []
    found_comments: set[str] = set()
    for patch in cfg["Booter"]["Patch"]:
        comment = patch.get("Comment")
        if comment in REQUIRED_BOOTER_PATCHES:
            entry = dict(patch)
            entry["Enabled"] = True
            kept_booter_patches.append(entry)
            found_comments.add(comment)
    missing_patches = set(REQUIRED_BOOTER_PATCHES) - found_comments
    if missing_patches:
        raise ValueError(f"Template config.plist missing required Booter->Patch entries: {sorted(missing_patches)}")
    cfg["Booter"]["Patch"] = kept_booter_patches

    # Kernel->Add: keep only required T2 kexts in strict load order (Lilu first).
    desired_kexts = ["Lilu.kext", "T2TahoeFixup.kext"]
    if spec.needs_wifi_kexts:
        desired_kexts.extend(["T2WLANInjector.kext", "T2WLANHashstore.kext"])
    desired_kexts.append("EFICheckDisabler.kext")

    kext_by_bundle = {entry.get("BundlePath"): entry for entry in cfg["Kernel"]["Add"]}
    kept_kexts: list[dict[str, Any]] = []
    for bundle in desired_kexts:
        if bundle not in kext_by_bundle:
            raise ValueError(f"Template config.plist missing Kernel->Add entry for {bundle}")
        entry = dict(kext_by_bundle[bundle])
        entry["Enabled"] = True
        kept_kexts.append(entry)
    cfg["Kernel"]["Add"] = kept_kexts
    cfg["Kernel"]["Block"] = []
    cfg["Kernel"]["Force"] = []
    cfg["Kernel"]["Patch"] = []

    # Kernel->Quirks: preserve AppleVTD IOMMU (DisableIoMapper/DisableIoMapperMapping=False).
    cfg["Kernel"]["Quirks"].update(
        {
            "CustomSMBIOSGuid": False,
            "DisableIoMapper": False,
            "DisableIoMapperMapping": False,
            "DisableLinkeditJettison": True,
            "PanicNoKextDump": True,
            "ProvideCurrentCpuInfo": spec.provide_current_cpu_info,
            "SetApfsTrimTimeout": -1,
        }
    )

    # Misc->Boot: USB-safe LauncherOption=Disabled and real-Mac HibernateMode=None.
    cfg["Misc"]["Boot"].update(
        {
            "HibernateMode": "None",
            "HibernateSkipsPicker": False,
            "LauncherOption": "Disabled",
            "LauncherPath": "\\boot.efi" if spec.dual_dp_chainload else "Default",
            "ShowPicker": True,
            "Timeout": 5,
        }
    )

    # Misc->Security: T2 real hardware invariants.
    cfg["Misc"]["Security"].update(
        {
            "ApECID": 0,
            "DmgLoading": "Any",
            "SecureBootModel": "Disabled",
            "Vault": "Optional",
        }
    )

    # NVRAM: WriteFlash=False so external USB testing never touches internal SPI flash.
    boot_args = "-no_compat_check keepsyms=1 -t2dbg" if variant.lower() == "debug" else "-no_compat_check keepsyms=1"
    cfg["NVRAM"]["WriteFlash"] = False
    cfg["NVRAM"]["Add"] = {
        "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14": {
            "DefaultBackgroundColor": b"\x00\x00\x00\x00",
        },
        APPLE_BOOT_NVRAM_GUID: {
            "IAS_ENV_SKIP_ATTESTATION": "1",
            "boot-args": boot_args,
            "csr-active-config": CSR_ALLOW_TAHOE_TESTING,
            "run-efi-updater": "No",
        },
    }
    cfg["NVRAM"]["Delete"] = {
        "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14": ["DefaultBackgroundColor"],
        OPENCORE_NVRAM_GUID: list(OPENCORE_NVRAM_SCRUB_KEYS),
        APPLE_BOOT_NVRAM_GUID: list(T2_NVRAM_DELETE_KEYS),
    }
    cfg["NVRAM"].pop("Block", None)

    # PlatformInfo: authentic native Mac SMBIOS pass-through, zero serials or UUIDs.
    cfg["PlatformInfo"].update(
        {
            "Automatic": False,
            "CustomMemory": False,
            "UpdateDataHub": False,
            "UpdateNVRAM": False,
            "UpdateSMBIOS": False,
            "UpdateSMBIOSMode": "Custom",
            "UseRawUuidEncoding": False,
        }
    )
    cfg["PlatformInfo"]["Generic"].update(
        {
            "AdviseFeatures": True,
            "MLB": "",
            "MaxBIOSVersion": True,
            "ProcessorType": 0,
            "ROM": b"",
            "SpoofVendor": True,
            "SystemMemoryStatus": "Auto",
            "SystemProductName": "",
            "SystemSerialNumber": "",
            "SystemUUID": "",
        }
    )

    # UEFI: keep native Apple DataHub, disable APFS Jumpstart (use apfs_aligned.efi), keep required drivers.
    cfg["UEFI"]["APFS"]["EnableJumpstart"] = False
    cfg["UEFI"]["ProtocolOverrides"]["DataHub"] = False
    driver_by_path = {entry.get("Path"): entry for entry in cfg["UEFI"]["Drivers"]}
    kept_drivers: list[dict[str, Any]] = []
    for drv_path in REQUIRED_DRIVERS:
        if drv_path not in driver_by_path:
            raise ValueError(f"Template config.plist missing UEFI->Drivers entry for {drv_path}")
        entry = dict(driver_by_path[drv_path])
        entry["Enabled"] = True
        kept_drivers.append(entry)
    cfg["UEFI"]["Drivers"] = kept_drivers

    return cfg


def render_readme(spec: T2ModelSpec, *, version: str, tag: str, variant: str) -> str:
    variant_label = "Debug (-t2dbg enabled)" if variant.lower() == "debug" else "Release"
    tag_label = tag or f"v{version}"
    copy_items = "`EFI`, `System`, `boot.efi`, and `BridgeVersion.bin`" if spec.dual_dp_chainload else "`EFI` and `System`"
    wifi_note = (
        "\n- Includes `T2WLANInjector.kext` and `T2WLANHashstore.kext` for SSV-safe Broadcom Wi-Fi "
        "(requires staged firmware blobs in `/usr/local/share/firmware/wifi/` per docs/WIFI.md)."
        if spec.needs_wifi_kexts
        else ""
    )
    cpu_note = (
        "\n- Enables `Kernel -> Quirks -> ProvideCurrentCpuInfo = true` for Amber Lake CPU topology."
        if spec.provide_current_cpu_info
        else ""
    )
    dp_note = (
        "\n- Includes the `iMacPro1,1` 5K Dual-DisplayPort `diags.efi` (`boot.efi`) chainloader."
        if spec.dual_dp_chainload
        else ""
    )

    return (
        f"T2TahoeFixup {version} ({tag_label}) - USB Test EFI for {spec.model}\n"
        f"======================================================================\n\n"
        f"Target model:    {spec.model} ({spec.board_id} / {spec.bridge_model}, ApBoardID {spec.ap_board_id})\n"
        f"Kext variant:    {variant_label}\n"
        f"USB safety:      NVRAM->WriteFlash=false, Misc->Boot->LauncherOption=Disabled\n"
        f"SMBIOS:          Authentic pass-through (UpdateSMBIOS=false, zero serials/MLB/ROM/UUID)\n"
        f"{wifi_note}{cpu_note}{dp_note}\n\n"
        f"IMPORTANT - READ BEFORE USING\n"
        f"-----------------------------\n"
        f"1. This archive is for USB testing and USB recovery on an EXISTING macOS Tahoe\n"
        f"   installation. Do NOT use a pre-built EFI for a first-time macOS Tahoe install\n"
        f"   without first verifying bridgeOS firmware (>= 22P) and Startup Security Utility\n"
        f"   (No Security + Allow booting from external or removable media).\n"
        f"2. Booting this EFI from a USB flash drive does NOT modify your internal EFI\n"
        f"   partition or write persistent NVRAM flash.\n"
        f"3. Keep your working internal EFI intact so you can remove the USB drive and\n"
        f"   boot back to your previous EFI at any time.\n\n"
        f"HOW TO USE ON A USB FLASH DRIVE\n"
        f"-------------------------------\n"
        f"1. Format a USB flash drive as MS-DOS (FAT) / FAT32 with GUID Partition Map.\n"
        f"2. Copy {copy_items} from this folder directly to the ROOT of the USB flash drive\n"
        f"   (or to the USB drive's EFI partition).\n"
        f"3. Eject the USB drive cleanly, plug it into your {spec.model}, power on while\n"
        f"   holding Option (Alt), select 'EFI Boot' for the USB drive, and boot Tahoe.\n\n"
        f"VERIFY AND FILE A TEST REPORT\n"
        f"-----------------------------\n"
        f"After booting macOS Tahoe from this USB EFI, run the read-only baseline check:\n\n"
        f"  curl -fsSLO https://github.com/cook0001/T2TahoeFixup/releases/download/{tag_label}/Verify-T2TahoeFixup-Baseline.command\n"
        f"  curl -fsSLO https://github.com/cook0001/T2TahoeFixup/releases/download/{tag_label}/SHA256SUMS.txt\n"
        f"  grep Verify-T2TahoeFixup-Baseline.command SHA256SUMS.txt | shasum -a 256 -c -\n"
        f"  zsh ./Verify-T2TahoeFixup-Baseline.command --tag {tag_label}\n\n"
        f"Paste the output block into a Hardware Test Report issue at:\n"
        f"  https://github.com/cook0001/T2TahoeFixup/issues/new?template=hardware_test_report.yml\n\n"
        f"RECOVERY NOTE (AppleKeyStore: sks timeout strike)\n"
        f"-------------------------------------------------\n"
        f"If an unclean shutdown or kernel panic wedges the T2 Secure Enclave:\n"
        f"  1. Boot native macOS Recovery (Command+R, without OpenCore).\n"
        f"  2. Choose Apple menu -> Restart (do not run 'nvram -c').\n"
        f"  3. Boot macOS Tahoe again through OpenCore.\n"
    )


def render_third_party_notices() -> str:
    return (
        "Third-Party Notices\n"
        "===================\n\n"
        "This USB Test EFI packages open-source components from:\n\n"
        "- T2TahoeFixup, T2WLANInjector, T2WLANHashstore (BSD-3-Clause)\n"
        "  https://github.com/cook0001/T2TahoeFixup\n"
        "- OpenCorePkg, OpenCanopy, OpenRuntime, OpenLinuxBoot, ResetNvramEntry (BSD-3-Clause)\n"
        "  https://github.com/acidanthera/OpenCorePkg\n"
        "- Lilu (BSD-3-Clause)\n"
        "  https://github.com/acidanthera/Lilu\n"
        "- EFICheckDisabler and OpenCore payload resources (BSD-3-Clause)\n"
        "  Dortania OpenCore Legacy Patcher / BridgePatcher contributors\n"
        "  https://github.com/bridgepatcher/BridgePatcher\n"
    )


def write_deterministic_zip(source_dir: Path, top_folder_name: str, zip_path: Path) -> None:
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for path in sorted(source_dir.rglob("*")):
            if path.is_dir():
                continue
            rel = path.relative_to(source_dir).as_posix()
            arcname = f"{top_folder_name}/{rel}"
            zi = zipfile.ZipInfo(arcname, date_time=FIXED_ZIP_DATE)
            zi.compress_type = zipfile.ZIP_DEFLATED
            mode = os.lstat(path).st_mode & 0o777
            zi.external_attr = (stat.S_IFREG | mode) << 16
            zf.writestr(zi, path.read_bytes())


def verify_usb_efi_zip(
    zip_path: Path,
    spec: T2ModelSpec,
    *,
    expected_version: str,
    variant: str,
    ocvalidate_bin: Path | None,
) -> None:
    prefix = f"T2TahoeFixup-USB-EFI-{spec.slug}/"
    with zipfile.ZipFile(zip_path) as zf:
        names = set(zf.namelist())
        if not names:
            raise AssertionError(f"{zip_path.name}: empty archive")
        for name in names:
            if not name.startswith(prefix):
                raise AssertionError(f"{zip_path.name}: unexpected top-level entry {name!r}")
            if name.endswith(".DS_Store") or "/__MACOSX/" in name or "/._" in name:
                raise AssertionError(f"{zip_path.name}: stray macOS metadata {name!r}")

        config_bytes = zf.read(f"{prefix}EFI/OC/config.plist")
        cfg = plistlib.loads(config_bytes)

        # Verify BridgeVersion.bin files
        bv_paths = [
            f"{prefix}EFI/OC/BridgeVersion.bin",
            f"{prefix}System/Library/CoreServices/BridgeVersion.bin",
        ]
        if spec.dual_dp_chainload:
            bv_paths.append(f"{prefix}BridgeVersion.bin")
        for bv in bv_paths:
            if zf.read(bv) != T2_BRIDGE_VERSION_BIN:
                raise AssertionError(f"{zip_path.name}: {bv} payload mismatch")

        # Verify dual-DP vs standard boot.efi layout
        if spec.dual_dp_chainload:
            for req in (
                f"{prefix}boot.efi",
                f"{prefix}System/Library/CoreServices/.diagnostics/Drivers/HardwareDrivers/Product.efi",
            ):
                if req not in names:
                    raise AssertionError(f"{zip_path.name}: missing dual-DP file {req}")
            if f"{prefix}System/Library/CoreServices/boot.efi" in names:
                raise AssertionError(f"{zip_path.name}: dual-DP model must not keep CoreServices/boot.efi")
        else:
            if f"{prefix}System/Library/CoreServices/boot.efi" not in names:
                raise AssertionError(f"{zip_path.name}: missing System/Library/CoreServices/boot.efi")
            if f"{prefix}boot.efi" in names:
                raise AssertionError(f"{zip_path.name}: non-dual-DP model must not stage root boot.efi")

        # Verify T2TahoeFixup.kext version matches build version
        t2_plist = plistlib.loads(zf.read(f"{prefix}EFI/OC/Kexts/T2TahoeFixup.kext/Contents/Info.plist"))
        if t2_plist.get("CFBundleVersion") != expected_version:
            raise AssertionError(
                f"{zip_path.name}: T2TahoeFixup CFBundleVersion={t2_plist.get('CFBundleVersion')!r} != {expected_version!r}"
            )

        # Verify every enabled Kernel->Add kext exists in the archive
        enabled_kexts = [k["BundlePath"] for k in cfg["Kernel"]["Add"] if k.get("Enabled")]
        expected_kexts = ["Lilu.kext", "T2TahoeFixup.kext"]
        if spec.needs_wifi_kexts:
            expected_kexts.extend(["T2WLANInjector.kext", "T2WLANHashstore.kext"])
        expected_kexts.append("EFICheckDisabler.kext")
        if enabled_kexts != expected_kexts:
            raise AssertionError(f"{zip_path.name}: kexts {enabled_kexts} != {expected_kexts}")

        for k in cfg["Kernel"]["Add"]:
            plist_member = f"{prefix}EFI/OC/Kexts/{k['BundlePath']}/{k['PlistPath']}"
            if plist_member not in names:
                raise AssertionError(f"{zip_path.name}: missing kext plist {plist_member}")
            if k.get("ExecutablePath"):
                exe_member = f"{prefix}EFI/OC/Kexts/{k['BundlePath']}/{k['ExecutablePath']}"
                if exe_member not in names:
                    raise AssertionError(f"{zip_path.name}: missing kext executable {exe_member}")

        # Verify every enabled UEFI->Drivers entry exists in the archive
        enabled_drivers = [d["Path"] for d in cfg["UEFI"]["Drivers"] if d.get("Enabled")]
        if tuple(enabled_drivers) != REQUIRED_DRIVERS:
            raise AssertionError(f"{zip_path.name}: drivers {enabled_drivers} != {list(REQUIRED_DRIVERS)}")
        for drv in enabled_drivers:
            drv_member = f"{prefix}EFI/OC/Drivers/{drv}"
            if drv_member not in names:
                raise AssertionError(f"{zip_path.name}: missing driver {drv_member}")

        # Verify strict T2 & USB-safety invariants
        if cfg["Misc"]["Security"]["SecureBootModel"] != "Disabled":
            raise AssertionError(f"{zip_path.name}: SecureBootModel must be Disabled")
        if cfg["Misc"]["Security"]["ApECID"] != 0 or cfg["Misc"]["Security"]["DmgLoading"] != "Any":
            raise AssertionError(f"{zip_path.name}: invalid ApECID or DmgLoading")
        if cfg["PlatformInfo"]["Automatic"] is not False or cfg["PlatformInfo"]["UpdateSMBIOS"] is not False:
            raise AssertionError(f"{zip_path.name}: PlatformInfo must preserve authentic SMBIOS")
        gen = cfg["PlatformInfo"]["Generic"]
        for field in ("SystemProductName", "SystemSerialNumber", "MLB", "SystemUUID"):
            if gen.get(field) != "":
                raise AssertionError(f"{zip_path.name}: PlatformInfo.Generic.{field} must be empty")
        if gen.get("ROM") != b"":
            raise AssertionError(f"{zip_path.name}: PlatformInfo.Generic.ROM must be empty")
        if cfg["Kernel"]["Quirks"]["DisableIoMapper"] is not False or cfg["Kernel"]["Quirks"]["DisableIoMapperMapping"] is not False:
            raise AssertionError(f"{zip_path.name}: AppleVTD quirks must stay False on T2")
        if cfg["Kernel"]["Quirks"]["ProvideCurrentCpuInfo"] is not spec.provide_current_cpu_info:
            raise AssertionError(f"{zip_path.name}: ProvideCurrentCpuInfo mismatch for {spec.model}")
        if cfg["NVRAM"]["WriteFlash"] is not False:
            raise AssertionError(f"{zip_path.name}: NVRAM.WriteFlash must be False for USB EFI")
        if cfg["Misc"]["Boot"]["LauncherOption"] != "Disabled":
            raise AssertionError(f"{zip_path.name}: Misc.Boot.LauncherOption must be Disabled for USB EFI")
        if cfg["Misc"]["Boot"]["HibernateMode"] != "None":
            raise AssertionError(f"{zip_path.name}: Misc.Boot.HibernateMode must be None")
        if cfg["UEFI"]["ProtocolOverrides"]["DataHub"] is not False:
            raise AssertionError(f"{zip_path.name}: UEFI.ProtocolOverrides.DataHub must be False")
        if cfg["UEFI"]["APFS"]["EnableJumpstart"] is not False:
            raise AssertionError(f"{zip_path.name}: UEFI.APFS.EnableJumpstart must be False")
        for section in ("Add", "Delete", "Block"):
            if APPLE_SECURE_BOOT_GUID in cfg["NVRAM"].get(section, {}):
                raise AssertionError(f"{zip_path.name}: NVRAM.{section} must never touch {APPLE_SECURE_BOOT_GUID}")
        boot_args_tokens = cfg["NVRAM"]["Add"][APPLE_BOOT_NVRAM_GUID]["boot-args"].split()
        if variant.lower() == "debug":
            if "-t2dbg" not in boot_args_tokens:
                raise AssertionError(f"{zip_path.name}: Debug USB EFI missing -t2dbg")
        else:
            if "-t2dbg" in boot_args_tokens:
                raise AssertionError(f"{zip_path.name}: Release USB EFI must not include -t2dbg")

        # Validate config.plist with ocvalidate when available. Copy the binary
        # to a private temp file and set +x so read-only / 0644 payload checkouts
        # work without mutating --bridgepatcher.
        if ocvalidate_bin is not None:
            with tempfile.TemporaryDirectory(prefix="t2-ocvalidate-") as td:
                td_path = Path(td)
                ocv_copy = td_path / ocvalidate_bin.name
                shutil.copy2(ocvalidate_bin, ocv_copy)
                ocv_copy.chmod(0o755)
                plist_tmp = td_path / "config.plist"
                plist_tmp.write_bytes(config_bytes)
                proc = subprocess.run(
                    [str(ocv_copy), str(plist_tmp)],
                    capture_output=True,
                    text=True,
                    check=False,
                    timeout=60,
                )
                if proc.returncode != 0:
                    raise AssertionError(
                        f"{zip_path.name}: ocvalidate failed (exit {proc.returncode}):\n"
                        f"{proc.stdout}\n{proc.stderr}"
                    )


def build_model_usb_efi(
    spec: T2ModelSpec,
    *,
    payloads_dir: Path,
    t2fixup_kext: Path,
    t2wlan_injector_kext: Path,
    t2wlan_hashstore_kext: Path,
    out_dir: Path,
    version: str,
    tag: str,
    variant: str,
    archive_tag: str = "",
    ocvalidate_bin: Path | None = None,
) -> Path:
    oc_zip = payloads_dir / "OpenCore" / "OpenCore-RELEASE.zip"
    config_template = payloads_dir / "Config" / "config.plist"
    apfs_driver = payloads_dir / "Drivers" / "apfs_aligned.efi"
    diags_driver = payloads_dir / "Drivers" / "diags.efi"
    resources_zip = payloads_dir / "Resources" / "Resources.zip"
    lilu_zip = find_lilu_release_zip(payloads_dir)
    efi_disabler_zip = payloads_dir / "Kexts" / "Acidanthera" / "EFICheckDisabler.zip"

    for req in (oc_zip, config_template, apfs_driver, resources_zip, lilu_zip, efi_disabler_zip):
        if not req.is_file():
            raise FileNotFoundError(f"Missing BridgePatcher payload file: {req}")
    if spec.dual_dp_chainload and not diags_driver.is_file():
        raise FileNotFoundError(f"Missing dual-DP diags.efi payload: {diags_driver}")

    archive_name = usb_efi_archive_name(version, spec, variant, archive_tag)
    zip_path = out_dir / archive_name
    top_folder = f"T2TahoeFixup-USB-EFI-{spec.slug}"

    with tempfile.TemporaryDirectory(prefix=f"t2-usb-efi-{spec.slug}-") as td:
        stage = Path(td)
        safe_extract_zip(oc_zip, stage, strip_prefix="OpenCore-Build")

        oc_dir = stage / "EFI" / "OC"
        drivers_dir = oc_dir / "Drivers"
        kexts_dir = oc_dir / "Kexts"
        kexts_dir.mkdir(parents=True, exist_ok=True)

        # Drivers: keep only required T2 drivers plus apfs_aligned.efi.
        shutil.copy2(apfs_driver, drivers_dir / "apfs_aligned.efi")
        for existing_drv in list(drivers_dir.iterdir()):
            if existing_drv.name not in REQUIRED_DRIVERS:
                if existing_drv.is_dir():
                    shutil.rmtree(existing_drv)
                else:
                    existing_drv.unlink()

        # OpenCanopy Resources.
        safe_extract_zip(resources_zip, oc_dir)

        # Kexts: Lilu, freshly built T2TahoeFixup (+ Wi-Fi kexts on dropped-Wi-Fi models), EFICheckDisabler.
        safe_extract_zip(lilu_zip, kexts_dir)
        safe_extract_zip(efi_disabler_zip, kexts_dir)
        copy_clean_tree(t2fixup_kext, kexts_dir / "T2TahoeFixup.kext")
        if spec.needs_wifi_kexts:
            copy_clean_tree(t2wlan_injector_kext, kexts_dir / "T2WLANInjector.kext")
            copy_clean_tree(t2wlan_hashstore_kext, kexts_dir / "T2WLANHashstore.kext")

        # Dual-DP 5K iMacPro1,1 chainloader layout.
        if spec.dual_dp_chainload:
            diag_dir = stage / "System" / "Library" / "CoreServices" / ".diagnostics" / "Drivers" / "HardwareDrivers"
            diag_dir.mkdir(parents=True, exist_ok=True)
            shutil.move(str(stage / "System" / "Library" / "CoreServices" / "boot.efi"), str(diag_dir / "Product.efi"))
            shutil.copy2(diags_driver, stage / "boot.efi")

        # Clean-room BridgeVersion.bin next to every staged EFI entry binary.
        bv_targets = [
            oc_dir / "BridgeVersion.bin",
            stage / "System" / "Library" / "CoreServices" / "BridgeVersion.bin",
        ]
        if spec.dual_dp_chainload:
            bv_targets.append(stage / "BridgeVersion.bin")
        for bv in bv_targets:
            bv.parent.mkdir(parents=True, exist_ok=True)
            bv.write_bytes(T2_BRIDGE_VERSION_BIN)

        # Config.plist
        cfg = build_config_plist(config_template, spec, version=version, tag=tag, variant=variant)
        (oc_dir / "config.plist").write_bytes(plistlib.dumps(cfg, sort_keys=True))

        # Documentation and notices
        (stage / "README.txt").write_text(
            render_readme(spec, version=version, tag=tag, variant=variant),
            encoding="utf-8",
        )
        (stage / "THIRD-PARTY-NOTICES.txt").write_text(
            render_third_party_notices(),
            encoding="utf-8",
        )

        write_deterministic_zip(stage, top_folder, zip_path)

    verify_usb_efi_zip(
        zip_path,
        spec,
        expected_version=version,
        variant=variant,
        ocvalidate_bin=ocvalidate_bin,
    )
    return zip_path


def merge_checksum_lines(existing_text: str, new_lines: list[str]) -> str:
    """Merge new '<sha256>  <name>' lines into existing SHA256SUMS.txt text without duplicates."""
    new_by_name: dict[str, str] = {}
    new_order: list[str] = []
    for raw in new_lines:
        line = raw.strip()
        if not line:
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            raise ValueError(f"Malformed checksum line: {raw!r}")
        digest, name = parts[0].lower(), parts[1].strip()
        if name not in new_by_name:
            new_order.append(name)
        new_by_name[name] = f"{digest}  {name}"

    merged: list[str] = []
    emitted: set[str] = set()
    for raw in existing_text.splitlines():
        line = raw.strip()
        if not line:
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            merged.append(line)
            continue
        name = parts[1].strip()
        if name in new_by_name:
            if name not in emitted:
                merged.append(new_by_name[name])
                emitted.add(name)
        else:
            if name not in emitted:
                merged.append(f"{parts[0].lower()}  {name}")
                emitted.add(name)

    for name in new_order:
        if name not in emitted:
            merged.append(new_by_name[name])
            emitted.add(name)

    return "\n".join(merged) + ("\n" if merged else "")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bridgepatcher", type=Path, required=True, help="Path to BridgePatcher checkout (for payloads/)")
    parser.add_argument("--t2fixup-kext", type=Path, required=True, help="Path to built T2TahoeFixup.kext")
    parser.add_argument("--t2wlan-injector-kext", type=Path, required=True, help="Path to built T2WLANInjector.kext")
    parser.add_argument("--t2wlan-hashstore-kext", type=Path, required=True, help="Path to built T2WLANHashstore.kext")
    parser.add_argument("--out-dir", type=Path, required=True, help="Directory to write USB EFI zip archives")
    parser.add_argument("--version", required=True, help="T2TahoeFixup CFBundleVersion (e.g. 1.2.2)")
    parser.add_argument("--tag", default="", help="Git/release tag (e.g. v1.2.2-rc.1)")
    parser.add_argument("--variant", choices=("debug", "release"), default="debug", help="Kext/boot-args variant")
    parser.add_argument("--archive-tag", default="", help="Optional archive stem suffix")
    parser.add_argument("--models", nargs="*", default=None, help="Subset of dropped T2 models (default: all 10)")
    parser.add_argument("--skip-ocvalidate", action="store_true", help="Skip ocvalidate even if present")
    parser.add_argument("--checksums-out", type=Path, default=None, help="Write SHA256 lines for built archives")
    parser.add_argument(
        "--merge-checksums",
        type=Path,
        default=None,
        help="Optional existing SHA256SUMS.txt to preserve and merge with the built USB EFI checksums",
    )
    args = parser.parse_args()

    payloads_dir = args.bridgepatcher / "payloads"
    if not payloads_dir.is_dir():
        print(f"ERROR: BridgePatcher payloads directory not found: {payloads_dir}", file=sys.stderr)
        return 2

    if args.models:
        unknown = [m for m in args.models if m not in DROPPED_T2_BY_MODEL]
        if unknown:
            print(f"ERROR: Unsupported or non-dropped T2 model(s): {unknown}", file=sys.stderr)
            return 2
        selected = [DROPPED_T2_BY_MODEL[m] for m in args.models]
    else:
        selected = list(DROPPED_T2_MODELS)

    ocvalidate_bin = None if args.skip_ocvalidate else resolve_ocvalidate(payloads_dir)
    if not args.skip_ocvalidate and ocvalidate_bin is None:
        print(f"ERROR: ocvalidate binary not found for platform {platform.system()}", file=sys.stderr)
        return 2

    args.out_dir.mkdir(parents=True, exist_ok=True)
    checksum_lines: list[str] = []
    for spec in selected:
        zip_path = build_model_usb_efi(
            spec,
            payloads_dir=payloads_dir,
            t2fixup_kext=args.t2fixup_kext,
            t2wlan_injector_kext=args.t2wlan_injector_kext,
            t2wlan_hashstore_kext=args.t2wlan_hashstore_kext,
            out_dir=args.out_dir,
            version=args.version,
            tag=args.tag,
            variant=args.variant,
            archive_tag=args.archive_tag,
            ocvalidate_bin=ocvalidate_bin,
        )
        digest = sha256_file(zip_path)
        checksum_lines.append(f"{digest}  {zip_path.name}")
        print(f"OK: {zip_path.name} ({zip_path.stat().st_size:,} B, sha256={digest[:12]}...)")

    if args.checksums_out is not None:
        args.checksums_out.parent.mkdir(parents=True, exist_ok=True)
        existing_text = (
            args.merge_checksums.read_text(encoding="utf-8")
            if (args.merge_checksums is not None and args.merge_checksums.is_file())
            else ""
        )
        args.checksums_out.write_text(merge_checksum_lines(existing_text, checksum_lines), encoding="utf-8")
        print(f"Wrote {args.checksums_out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
