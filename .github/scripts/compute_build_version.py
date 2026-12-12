#!/usr/bin/env python3
"""Compute XNU- and Lilu-valid T2TahoeFixup build versions and enforce PR version freeze."""

from __future__ import annotations

import argparse
import ctypes
import os
import plistlib
import re
import subprocess
import sys
from pathlib import Path

BASE_VERSION_RE = re.compile(r"^([0-9])\.([0-9])\.([0-9])$")
XNU_VERSION_RE = re.compile(
    r"^[0-9]\.[0-9]\.[0-9](?:(?:d|a|b|fc)(?:[1-9]|[1-9][0-9]|1[0-9]{2}|2[0-4][0-9]|25[0-5]))?$"
)
BUILD_TAG_RE = re.compile(r"^[A-Za-z0-9._-]{1,64}$")
STABLE_TAG_RE = re.compile(r"^v([0-9]\.[0-9]\.[0-9])$")
RC_TAG_RE = re.compile(r"^v([0-9]\.[0-9]\.[0-9])-rc\.([1-9][0-9]*)$")


def read_makefile_version(text: str) -> str:
    for line in text.splitlines():
        m = re.match(r"^VERSION\s*:=\s*(\S+)\s*$", line)
        if m:
            return m.group(1)
    raise ValueError("Could not find VERSION := ... in Makefile")


def parse_base_version(version: str) -> tuple[int, int, int]:
    m = BASE_VERSION_RE.match(version)
    if not m:
        raise ValueError(
            f"Base VERSION '{version}' must use single digits X.Y.Z (0-9) for Lilu parseModuleVersion compatibility"
        )
    return int(m.group(1)), int(m.group(2)), int(m.group(3))


def next_base_version(version: str) -> str:
    major, minor, patch = parse_base_version(version)
    if patch < 9:
        return f"{major}.{minor}.{patch + 1}"
    if minor < 9:
        return f"{major}.{minor + 1}.0"
    if major < 9:
        return f"{major + 1}.0.0"
    raise ValueError(f"Cannot increment single-digit base version '{version}'")


def validate_xnu_version(version: str) -> None:
    if not XNU_VERSION_RE.match(version):
        raise ValueError(f"Version '{version}' does not match XNU kext grammar X.Y.Z[{{d|a|b|fc}}1..255]")
    if sys.platform == "darwin":
        iokit = ctypes.CDLL("/System/Library/Frameworks/IOKit.framework/IOKit")
        iokit.OSKextParseVersionString.argtypes = [ctypes.c_char_p]
        iokit.OSKextParseVersionString.restype = ctypes.c_int64
        if iokit.OSKextParseVersionString(version.encode("ascii")) == -1:
            raise ValueError(f"macOS OSKextParseVersionString rejected '{version}'")


def validate_build_tag(tag: str) -> None:
    if not BUILD_TAG_RE.match(tag):
        raise ValueError(f"Build tag '{tag}' contains disallowed characters or invalid length")


def compute_build_metadata(
    base_version: str,
    *,
    event: str,
    short_sha: str,
    pr_number: int | None = None,
    is_release_pr: bool = False,
    exact_tag: str | None = None,
    commits_since_base: int = 0,
) -> dict[str, str]:
    parse_base_version(base_version)
    short_sha = short_sha.strip() or "unknown"
    nxt = next_base_version(base_version)

    if exact_tag:
        m_stable = STABLE_TAG_RE.match(exact_tag)
        if m_stable:
            tag_ver = m_stable.group(1)
            if tag_ver != base_version:
                raise ValueError(f"Stable tag '{exact_tag}' does not match Makefile VERSION '{base_version}'")
            build_version = base_version
            build_tag = exact_tag
            archive_tag = ""
        else:
            m_rc = RC_TAG_RE.match(exact_tag)
            if not m_rc:
                raise ValueError(f"Unsupported tag format '{exact_tag}' (expected vX.Y.Z or vX.Y.Z-rc.N)")
            rc_base, rc_num_str = m_rc.group(1), m_rc.group(2)
            rc_num = int(rc_num_str)
            if rc_num > 255:
                raise ValueError(f"RC number {rc_num} exceeds XNU max stage level 255")
            if rc_base not in (base_version, nxt):
                raise ValueError(
                    f"RC tag base '{rc_base}' must match Makefile VERSION '{base_version}' or next '{nxt}'"
                )
            build_version = f"{rc_base}fc{rc_num}"
            build_tag = f"rc{rc_num}-{short_sha}"
            archive_tag = build_tag
    elif event in ("pull_request", "pull_request_target"):
        if pr_number is None or pr_number < 1:
            raise ValueError("pull_request builds require a positive --pr-number")
        if is_release_pr:
            build_version = base_version
            build_tag = f"release-pr{pr_number}-{short_sha}"
            archive_tag = f"pr{pr_number}-{short_sha}"
        else:
            stage = ((pr_number - 1) % 255) + 1
            build_version = f"{nxt}d{stage}"
            build_tag = f"pr{pr_number}-{short_sha}"
            archive_tag = build_tag
    else:
        if commits_since_base <= 0:
            build_version = base_version
            build_tag = f"release-{short_sha}"
            archive_tag = ""
        else:
            stage = min(commits_since_base, 255)
            build_version = f"{nxt}b{stage}"
            build_tag = f"main-{short_sha}"
            archive_tag = build_tag

    validate_xnu_version(build_version)
    validate_build_tag(build_tag)
    if archive_tag:
        validate_build_tag(archive_tag)

    return {
        "BASE_VERSION": base_version,
        "BUILD_VERSION": build_version,
        "BUILD_TAG": build_tag,
        "ARCHIVE_TAG": archive_tag,
    }


def _git(repo_root: Path, *args: str) -> str:
    res = subprocess.run(
        ["/usr/bin/git", "-C", str(repo_root), *args],
        check=True,
        capture_output=True,
        text=True,
    )
    return res.stdout.strip()


def detect_exact_tag(repo_root: Path) -> str | None:
    res = subprocess.run(
        ["/usr/bin/git", "-C", str(repo_root), "describe", "--tags", "--exact-match", "--match", "v*", "HEAD"],
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        return None
    return res.stdout.strip() or None


def count_commits_since_version_base(repo_root: Path, base_version: str) -> int:
    tag_name = f"v{base_version}"
    tag_check = subprocess.run(
        ["/usr/bin/git", "-C", str(repo_root), "rev-parse", "--verify", "--quiet", f"refs/tags/{tag_name}"],
        capture_output=True,
        text=True,
    )
    if tag_check.returncode == 0:
        return int(_git(repo_root, "rev-list", "--count", f"refs/tags/{tag_name}..HEAD"))

    commits = _git(repo_root, "log", "--format=%H", "--", "Makefile").splitlines()
    anchor = None
    for sha in commits:
        mk = _git(repo_root, "show", f"{sha}:Makefile")
        if read_makefile_version(mk) == base_version:
            anchor = sha
        else:
            break
    if not anchor:
        return 0
    return int(_git(repo_root, "rev-list", "--count", f"{anchor}..HEAD"))


def check_pr_version_freeze(repo_root: Path, base_ref: str) -> list[str]:
    errors: list[str] = []
    head_mk = read_makefile_version((repo_root / "Makefile").read_text(encoding="utf-8"))
    base_mk = read_makefile_version(_git(repo_root, "show", f"{base_ref}:Makefile"))
    if head_mk != base_mk:
        errors.append(
            f"Makefile VERSION changed from '{base_mk}' to '{head_mk}'. "
            "Leave VERSION unchanged in feature/fix PRs (CI injects test versions automatically), "
            "or add the 'release' label for an intentional release bump."
        )

    head_plist = plistlib.loads((repo_root / "Info.plist").read_bytes())
    base_plist_raw = subprocess.run(
        ["/usr/bin/git", "-C", str(repo_root), "show", f"{base_ref}:Info.plist"],
        check=True,
        capture_output=True,
    ).stdout
    base_plist = plistlib.loads(base_plist_raw)
    for key in ("CFBundleShortVersionString", "CFBundleVersion"):
        if head_plist.get(key) != base_plist.get(key):
            errors.append(
                f"Info.plist {key} changed from '{base_plist.get(key)}' to '{head_plist.get(key)}'. "
                "Leave Info.plist versions unchanged in non-release PRs."
            )
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=Path("."))
    parser.add_argument("--event", default=os.environ.get("GITHUB_EVENT_NAME", "local"))
    parser.add_argument("--pr-number", type=int, default=None)
    parser.add_argument("--release-pr", action="store_true")
    parser.add_argument("--base-ref", default=None, help="Git ref to enforce PR version freeze against")
    parser.add_argument("--head-sha", default=None, help="Commit SHA to record in BUILD_TAG (defaults to HEAD)")
    parser.add_argument("--github-env", type=Path, default=None)
    args = parser.parse_args()

    repo_root = args.repo_root.resolve()
    base_version = read_makefile_version((repo_root / "Makefile").read_text(encoding="utf-8"))

    # Also verify tracked Info.plist stays synchronized with Makefile VERSION
    root_plist = plistlib.loads((repo_root / "Info.plist").read_bytes())
    for key in ("CFBundleShortVersionString", "CFBundleVersion"):
        if root_plist.get(key) != base_version:
            print(
                f"::error::Info.plist {key} ({root_plist.get(key)}) does not match Makefile VERSION ({base_version})",
                file=sys.stderr,
            )
            return 1

    if args.base_ref and args.event in ("pull_request", "pull_request_target") and not args.release_pr:
        freeze_errors = check_pr_version_freeze(repo_root, args.base_ref)
        if freeze_errors:
            for err in freeze_errors:
                print(f"::error::{err}", file=sys.stderr)
            return 1

    if args.head_sha and args.head_sha.strip():
        short_sha = args.head_sha.strip()[:7]
    else:
        short_sha = _git(repo_root, "rev-parse", "--short=7", "HEAD")
    exact_tag = detect_exact_tag(repo_root)
    commits_since_base = 0
    if exact_tag is None and args.event not in ("pull_request", "pull_request_target"):
        commits_since_base = count_commits_since_version_base(repo_root, base_version)

    meta = compute_build_metadata(
        base_version,
        event=args.event,
        short_sha=short_sha,
        pr_number=args.pr_number,
        is_release_pr=args.release_pr,
        exact_tag=exact_tag,
        commits_since_base=commits_since_base,
    )

    if args.github_env:
        with args.github_env.open("a", encoding="utf-8") as fh:
            for k, v in meta.items():
                fh.write(f"{k}={v}\n")

    for k, v in meta.items():
        print(f"{k}={v}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
