#!/usr/bin/env python3
"""verify_kdk_symbols.py: verify all T2TahoeFixup hooked symbols, VFS DWARF ABI, and IOImageLoader ABI against a macOS KDK.

Automatically extracts every KernelPatcher::RouteRequest(), patcher.solveSymbol(), and
routeWlanSymbol() symbol from src/*.cpp, verifies each symbol exists in the x86_64 slice
of its matching KDK kernel/kext Mach-O binary, verifies XNU struct nameidata /
componentname / vnode_attr DWARF layouts against T2NameiData and PaddedVnodeAttr, and
verifies IOImageLoaderHashstore's requestImageLoad (+0x860) and requestImageVerify (+0x868)
vtable slots directly in the KDK's IOImageLoader.kext. Optionally runs
wifi/scripts/verify_hashstore_abi.py when built Wi-Fi kexts are present.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import struct
import subprocess
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent

KDK_BINARY_MAP = {
    "kernel": "System/Library/Kernels/kernel",
    "AppleEFINVRAM": "System/Library/Extensions/AppleEFIRuntime.kext/Contents/PlugIns/AppleEFINVRAM.kext/Contents/MacOS/AppleEFINVRAM",
    "AppleCredentialManager": "System/Library/Extensions/AppleCredentialManager.kext/Contents/MacOS/AppleCredentialManager",
    "AppleBCMWLANCoreMac": "System/Library/Extensions/AppleBCMWLANCoreMac.kext/Contents/MacOS/AppleBCMWLANCoreMac",
    "AppleImage4": "System/Library/Extensions/AppleImage4.kext/Contents/MacOS/AppleImage4",
    "IOImageLoader": "System/Library/Extensions/IOImageLoader.kext/Contents/MacOS/IOImageLoader",
}

EXPECTED_IOL_VTABLE = {
    0x860: "__ZN22IOImageLoaderDatastore16requestImageLoadEP12OSDictionaryj",
    0x868: "__ZN22IOImageLoaderDatastore18requestImageVerifyEP12OSDictionaryj",
}

EXPECTED_NAMEIDATA_OFFSETS = {
    "ni_dirp": 0x00,
    "ni_segflg": 0x08,
    "ni_op": 0x0C,
    "ni_usedvp": 0x20,
    "ni_vp": 0x28,
    "ni_dvp": 0x30,
    "ni_cnd": 0x150,
    "ni_flag": 0x190,
}

EXPECTED_NAMEIDATA_ATFD_OFFSET = 0x198

EXPECTED_COMPONENTNAME_OFFSETS = {
    "cn_nameiop": 0x00,
    "cn_flags": 0x04,
    "cn_context": 0x08,
}

MAX_VNODE_ATTR_SIZE = 512

KERNEL_DWARF_REL = "System/Library/Kernels/kernel.dSYM/Contents/Resources/DWARF/kernel"


def _strip_comments(text: str) -> str:
    out, i, n = [], 0, len(text)
    while i < n:
        if text[i] == '"':
            end = i + 1
            while end < n and text[end] != '"':
                end += 2 if text[end] == "\\" else 1
            out.append(text[i : end + 1])
            i = end + 1
        elif text.startswith("//", i):
            end = text.find("\n", i)
            i = n if end < 0 else end
        elif text.startswith("/*", i):
            end = text.find("*/", i + 2)
            i = n if end < 0 else end + 2
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


def classify_symbol_target(symbol: str) -> str:
    if "AppleEFINVRAM" in symbol:
        return "AppleEFINVRAM"
    if "AppleCredentialManager" in symbol or "ACMKernelUtils" in symbol:
        return "AppleCredentialManager"
    if "AppleBCMWLAN" in symbol:
        return "AppleBCMWLANCoreMac"
    if symbol.startswith(("_img4_", "__img4_")):
        return "AppleImage4"
    return "kernel"


def extract_hooked_symbols(src_dir: pathlib.Path) -> dict[str, list[str]]:
    by_target: dict[str, set[str]] = {}
    patterns = (
        re.compile(r'RouteRequest\s+\w+\s*\(\s*"([^"]+)"'),
        re.compile(r'solveSymbol\s*\([^,]+,\s*"([^"]+)"\s*\)'),
        re.compile(r'routeWlanSymbol\s*\([^,]+,[^,]+,[^,]+,[^,]+,\s*"([^"]+)"'),
    )
    for path in sorted(src_dir.glob("*.cpp")):
        clean = _strip_comments(path.read_text(encoding="utf-8"))
        for pat in patterns:
            for sym in pat.findall(clean):
                by_target.setdefault(classify_symbol_target(sym), set()).add(sym)
    return {target: sorted(syms) for target, syms in sorted(by_target.items())}


def _read_defined_symbols(bin_path: pathlib.Path) -> tuple[dict[str, int], dict[int, str]]:
    out = subprocess.check_output(["/usr/bin/nm", "-arch", "x86_64", str(bin_path)], text=True)
    syms: dict[str, int] = {}
    addr_to_sym: dict[int, str] = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1] != "U":
            try:
                va = int(parts[0], 16)
            except ValueError:
                continue
            syms[parts[2]] = va
            addr_to_sym[va] = parts[2]
    return syms, addr_to_sym


def _extract_x86_64_slice(raw: bytes) -> bytes:
    if len(raw) >= 8 and struct.unpack(">I", raw[:4])[0] == 0xCAFEBABE:
        nfat = struct.unpack(">I", raw[4:8])[0]
        for i in range(nfat):
            cputype, _, off, size, _ = struct.unpack(">IIIII", raw[8 + i * 20 : 28 + i * 20])
            if cputype == 0x01000007:
                return raw[off : off + size]
        raise RuntimeError("No x86_64 slice in fat Mach-O")
    return raw


def check_ioimageloader_vtable(iol_bin: pathlib.Path) -> list[str]:
    errors: list[str] = []
    syms, addr_to_sym = _read_defined_symbols(iol_bin)
    vt_sym = "__ZTV22IOImageLoaderHashstore"
    if vt_sym not in syms:
        return [f"Missing {vt_sym} in {iol_bin}"]
    vt_va = syms[vt_sym]

    data = _extract_x86_64_slice(iol_bin.read_bytes())
    ncmds = struct.unpack("<I", data[16:20])[0]
    segs: list[tuple[int, int, int]] = []
    pos = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack("<II", data[pos : pos + 8])
        if cmd == 0x19:
            _, vmaddr, vmsize, fileoff, _ = struct.unpack("<16sQQQQ", data[pos + 8 : pos + 56])
            segs.append((vmaddr, vmsize, fileoff))
        pos += cmdsize

    def vm2off(va: int) -> int:
        for vm, vs, fo in segs:
            if vm <= va < vm + vs:
                return fo + (va - vm)
        raise RuntimeError(f"Virtual address {hex(va)} not mapped in {iol_bin}")

    for offset, expected_sym in sorted(EXPECTED_IOL_VTABLE.items()):
        target_va = struct.unpack("<Q", data[vm2off(vt_va + offset) : vm2off(vt_va + offset) + 8])[0]
        actual_sym = addr_to_sym.get(target_va, hex(target_va))
        if actual_sym != expected_sym:
            errors.append(f"{vt_sym}+{hex(offset)} shifted: got {actual_sym}, expected {expected_sym}")
        else:
            print(f"  [OK] {vt_sym}+{hex(offset)} = {actual_sym}")
    return errors


_DWARF_TAG_RE = re.compile(r"^0x[0-9a-fA-F]+:\s+(DW_TAG_\w+|NULL)\b")
_DWARF_NAME_RE = re.compile(r'DW_AT_name\s+\("([^"]+)"\)')
_DWARF_SIZE_RE = re.compile(r"DW_AT_byte_size\s+\((0x[0-9a-fA-F]+|\d+)\)")
_DWARF_LOC_RE = re.compile(r"DW_AT_data_member_location\s+\((0x[0-9a-fA-F]+|\d+)\)")


def parse_dwarf_struct(dwarf_text: str, struct_name: str) -> tuple[int, dict[str, int]] | None:
    """Return (byte_size, {member_name: offset}) for the first complete struct definition."""
    in_struct = False
    in_member = False
    matched_name = False
    byte_size: int | None = None
    members: dict[str, int] = {}
    cur_member: str | None = None
    cur_offset: int | None = None

    def flush_member() -> None:
        nonlocal cur_member, cur_offset
        if cur_member is not None and cur_offset is not None:
            members[cur_member] = cur_offset
        cur_member = None
        cur_offset = None

    for line in dwarf_text.splitlines():
        m_tag = _DWARF_TAG_RE.match(line)
        if m_tag:
            tag = m_tag.group(1)
            if in_struct:
                flush_member()
                if tag == "DW_TAG_member":
                    in_member = True
                    continue
                if matched_name and byte_size is not None:
                    return byte_size, members
                in_struct = False
                in_member = False
                matched_name = False
                byte_size = None
                members = {}
            if tag == "DW_TAG_structure_type":
                in_struct = True
                in_member = False
                matched_name = False
                byte_size = None
                members = {}
            continue

        if not in_struct:
            continue

        if not in_member:
            m_name = _DWARF_NAME_RE.search(line)
            if m_name:
                if m_name.group(1) == struct_name:
                    matched_name = True
                else:
                    in_struct = False
                continue
            m_size = _DWARF_SIZE_RE.search(line)
            if m_size:
                byte_size = int(m_size.group(1), 0)
                continue
        elif matched_name and byte_size is not None:
            m_name = _DWARF_NAME_RE.search(line)
            if m_name:
                cur_member = m_name.group(1)
                continue
            m_loc = _DWARF_LOC_RE.search(line)
            if m_loc:
                cur_offset = int(m_loc.group(1), 0)
                continue

    if in_struct:
        flush_member()
        if matched_name and byte_size is not None:
            return byte_size, members
    return None


def verify_vfs_dwarf_layouts(
    nameidata: tuple[int, dict[str, int]] | None,
    componentname: tuple[int, dict[str, int]] | None,
    vnode_attr: tuple[int, dict[str, int]] | None,
) -> list[str]:
    errors: list[str] = []

    if nameidata is None:
        errors.append("Missing DWARF definition for struct nameidata")
    else:
        nd_size, nd_members = nameidata
        for field, expected in EXPECTED_NAMEIDATA_OFFSETS.items():
            actual = nd_members.get(field)
            if actual != expected:
                actual_str = hex(actual) if actual is not None else "missing"
                errors.append(f"struct nameidata::{field} shifted: got {actual_str}, expected {hex(expected)}")
        if "ni_atfd" in nd_members:
            if nd_members["ni_atfd"] != EXPECTED_NAMEIDATA_ATFD_OFFSET:
                errors.append(
                    f"struct nameidata::ni_atfd shifted: got {hex(nd_members['ni_atfd'])}, "
                    f"expected {hex(EXPECTED_NAMEIDATA_ATFD_OFFSET)}"
                )
        elif nd_size > EXPECTED_NAMEIDATA_ATFD_OFFSET:
            errors.append(
                f"struct nameidata grew to {nd_size} bytes without expected ni_atfd at "
                f"{hex(EXPECTED_NAMEIDATA_ATFD_OFFSET)}"
            )
        elif nd_size < EXPECTED_NAMEIDATA_ATFD_OFFSET:
            errors.append(f"struct nameidata unexpectedly small: {nd_size} bytes")

    if componentname is None:
        errors.append("Missing DWARF definition for struct componentname")
    else:
        _, cn_members = componentname
        for field, expected in EXPECTED_COMPONENTNAME_OFFSETS.items():
            actual = cn_members.get(field)
            if actual != expected:
                actual_str = hex(actual) if actual is not None else "missing"
                errors.append(f"struct componentname::{field} shifted: got {actual_str}, expected {hex(expected)}")

    if vnode_attr is None:
        errors.append("Missing DWARF definition for struct vnode_attr")
    else:
        va_size, _ = vnode_attr
        if va_size > MAX_VNODE_ATTR_SIZE:
            errors.append(f"struct vnode_attr grew to {va_size} bytes (exceeds PaddedVnodeAttr {MAX_VNODE_ATTR_SIZE})")

    return errors


def check_kernel_vfs_abi(kdk: pathlib.Path) -> list[str]:
    dwarf_bin = kdk / KERNEL_DWARF_REL
    if not dwarf_bin.is_file():
        return [f"Missing kernel DWARF binary: {dwarf_bin}"]

    def dump(struct_name: str) -> tuple[int, dict[str, int]] | None:
        out = subprocess.check_output(
            ["/usr/bin/dwarfdump", "--arch=x86_64", f"--name={struct_name}", "--show-children", str(dwarf_bin)],
            text=True,
        )
        return parse_dwarf_struct(out, struct_name)

    nd = dump("nameidata")
    cn = dump("componentname")
    va = dump("vnode_attr")
    errors = verify_vfs_dwarf_layouts(nd, cn, va)
    if not errors and nd is not None and va is not None:
        atfd_note = (
            f"ni_atfd={hex(nd[1]['ni_atfd'])}"
            if "ni_atfd" in nd[1]
            else "no ni_atfd (pre-26.4)"
        )
        print(f"  [OK] kernel VFS DWARF ABI: nameidata={nd[0]}B ({atfd_note}), vnode_attr={va[0]}B")
    return errors


def discover_latest_kdk() -> pathlib.Path | None:
    kdk_root = pathlib.Path("/Library/Developer/KDKs")
    if not kdk_root.is_dir():
        return None
    kdks = sorted(p for p in kdk_root.glob("KDK_*.kdk") if p.is_dir())
    return kdks[-1] if kdks else None


def verify_against_kdk(src_dir: pathlib.Path, kdk: pathlib.Path) -> list[str]:
    errors: list[str] = []
    by_target = extract_hooked_symbols(src_dir)
    if not by_target:
        return [f"No hooked symbols extracted from {src_dir}"]

    for target, expected_syms in by_target.items():
        rel = KDK_BINARY_MAP.get(target)
        if not rel:
            errors.append(f"Unknown KDK target mapping for {target}")
            continue
        bin_path = kdk / rel
        if not bin_path.is_file():
            errors.append(f"Missing KDK binary for {target}: {bin_path}")
            continue
        syms, _ = _read_defined_symbols(bin_path)
        missing = [s for s in expected_syms if s not in syms]
        if missing:
            for sym in missing:
                errors.append(f"{target}: missing symbol {sym}")
        else:
            print(f"  [OK] {target}: {len(expected_syms)}/{len(expected_syms)} hooked symbols resolved")

    iol_bin = kdk / KDK_BINARY_MAP["IOImageLoader"]
    if iol_bin.is_file():
        errors.extend(check_ioimageloader_vtable(iol_bin))
    else:
        errors.append(f"Missing IOImageLoader KDK binary: {iol_bin}")

    errors.extend(check_kernel_vfs_abi(kdk))

    return errors


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--kdk", type=pathlib.Path, help="Path to KDK_*.kdk (defaults to newest under /Library/Developer/KDKs)")
    ap.add_argument("--src", type=pathlib.Path, default=REPO_ROOT / "src", help="Path to T2TahoeFixup src/ directory")
    ap.add_argument("--hashstore-kext", type=pathlib.Path, help="Optional built T2WLANHashstore.kext for import check")
    ap.add_argument("--injector-kext", type=pathlib.Path, help="Optional built T2WLANInjector.kext for plist check")
    args = ap.parse_args()

    kdk = args.kdk or discover_latest_kdk()
    if not kdk or not kdk.is_dir():
        print("No KDK found under /Library/Developer/KDKs (pass --kdk PATH)", file=sys.stderr)
        return 2

    print(f"Verifying {args.src} against {kdk.name}:")
    errors = verify_against_kdk(args.src.resolve(), kdk.resolve())

    if args.hashstore_kext and args.injector_kext and args.hashstore_kext.exists() and args.injector_kext.exists():
        abi_script = REPO_ROOT / "wifi" / "scripts" / "verify_hashstore_abi.py"
        iol_bin = kdk / KDK_BINARY_MAP["IOImageLoader"]
        proc = subprocess.run(
            [
                sys.executable,
                str(abi_script),
                "--hashstore-kext", str(args.hashstore_kext),
                "--injector-kext", str(args.injector_kext),
                "--ioimageloader-bin", str(iol_bin),
            ],
            text=True,
        )
        if proc.returncode != 0:
            errors.append("verify_hashstore_abi.py failed")

    if errors:
        for err in errors:
            print(f"  [FAIL] {err}", file=sys.stderr)
        return 1

    print("All KDK symbol and ABI checks passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
