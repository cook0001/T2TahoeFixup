#!/usr/bin/env python3
"""Unit tests for .github/scripts/compute_build_version.py."""

from __future__ import annotations

import ctypes
import importlib.util
import plistlib
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SCRIPT_PATH = REPO_ROOT / ".github" / "scripts" / "compute_build_version.py"
SPEC = importlib.util.spec_from_file_location("compute_build_version", SCRIPT_PATH)
assert SPEC and SPEC.loader
cbv = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(cbv)


class TestBuildVersion(unittest.TestCase):
    def test_next_base_version_rolls_single_digits_for_lilu(self) -> None:
        self.assertEqual(cbv.next_base_version("1.1.7"), "1.1.8")
        self.assertEqual(cbv.next_base_version("1.1.9"), "1.2.0")
        self.assertEqual(cbv.next_base_version("1.9.9"), "2.0.0")
        with self.assertRaises(ValueError):
            cbv.parse_base_version("1.1.10")

    def test_pr_build_metadata_and_stage_wrap(self) -> None:
        m = cbv.compute_build_metadata("1.1.7", event="pull_request", short_sha="8102e82", pr_number=4)
        self.assertEqual(m["BUILD_VERSION"], "1.1.8d4")
        self.assertEqual(m["BUILD_TAG"], "pr4-8102e82")
        self.assertEqual(m["ARCHIVE_TAG"], "pr4-8102e82")

        m255 = cbv.compute_build_metadata("1.1.7", event="pull_request", short_sha="abcdef1", pr_number=255)
        self.assertEqual(m255["BUILD_VERSION"], "1.1.8d255")

        m256 = cbv.compute_build_metadata("1.1.7", event="pull_request", short_sha="abcdef1", pr_number=256)
        self.assertEqual(m256["BUILD_VERSION"], "1.1.8d1")
        self.assertEqual(m256["BUILD_TAG"], "pr256-abcdef1")

    def test_release_pr_uses_bumped_base_version(self) -> None:
        m = cbv.compute_build_metadata(
            "1.1.8", event="pull_request", short_sha="1234567", pr_number=10, is_release_pr=True
        )
        self.assertEqual(m["BUILD_VERSION"], "1.1.8")
        self.assertEqual(m["BUILD_TAG"], "release-pr10-1234567")
        self.assertEqual(m["ARCHIVE_TAG"], "pr10-1234567")

    def test_main_unreleased_and_release_builds(self) -> None:
        rel = cbv.compute_build_metadata("1.1.8", event="push", short_sha="deadbee", commits_since_base=0)
        self.assertEqual(rel["BUILD_VERSION"], "1.1.8")
        self.assertEqual(rel["ARCHIVE_TAG"], "")

        beta = cbv.compute_build_metadata("1.1.7", event="push", short_sha="3c026d3", commits_since_base=2)
        self.assertEqual(beta["BUILD_VERSION"], "1.1.8b2")
        self.assertEqual(beta["BUILD_TAG"], "main-3c026d3")
        self.assertEqual(beta["ARCHIVE_TAG"], "main-3c026d3")

        capped = cbv.compute_build_metadata("1.1.7", event="push", short_sha="3c026d3", commits_since_base=400)
        self.assertEqual(capped["BUILD_VERSION"], "1.1.8b255")

    def test_stable_and_rc_tags(self) -> None:
        stable = cbv.compute_build_metadata("1.1.8", event="push", short_sha="aaaaaaa", exact_tag="v1.1.8")
        self.assertEqual(stable["BUILD_VERSION"], "1.1.8")
        self.assertEqual(stable["BUILD_TAG"], "v1.1.8")
        self.assertEqual(stable["ARCHIVE_TAG"], "")

        rc = cbv.compute_build_metadata("1.1.7", event="push", short_sha="bbbbbbb", exact_tag="v1.1.8-rc.2")
        self.assertEqual(rc["BUILD_VERSION"], "1.1.8fc2")
        self.assertEqual(rc["BUILD_TAG"], "rc2-bbbbbbb")
        self.assertEqual(rc["ARCHIVE_TAG"], "rc2-bbbbbbb")

        with self.assertRaises(ValueError):
            cbv.compute_build_metadata("1.1.7", event="push", short_sha="ccccccc", exact_tag="v1.1.8")

    @unittest.skipUnless(sys.platform == "darwin", "macOS IOKit OSKextParseVersionString check")
    def test_xnu_monotonic_version_ordering(self) -> None:
        iokit = ctypes.CDLL("/System/Library/Frameworks/IOKit.framework/IOKit")
        iokit.OSKextParseVersionString.argtypes = [ctypes.c_char_p]
        iokit.OSKextParseVersionString.restype = ctypes.c_int64

        ordered = [b"1.0.13", b"1.1.7", b"1.1.8d4", b"1.1.8b1", b"1.1.8b2", b"1.1.8fc1", b"1.1.8"]
        parsed = [iokit.OSKextParseVersionString(v) for v in ordered]
        for raw, val in zip(ordered, parsed):
            self.assertNotEqual(val, -1, f"OSKextParseVersionString rejected {raw!r}")
        for prev, curr in zip(parsed, parsed[1:]):
            self.assertLess(prev, curr)

    def test_pr_version_freeze_and_commit_count_in_temp_repo(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td)
            git = lambda *a: subprocess.run(["/usr/bin/git", "-C", str(repo), *a], check=True, capture_output=True)
            git("init", "-b", "main")
            git("config", "user.name", "Test")
            git("config", "user.email", "test@example.com")

            (repo / "Makefile").write_text("VERSION := 1.1.7\n", encoding="utf-8")
            with (repo / "Info.plist").open("wb") as fh:
                plistlib.dump({"CFBundleShortVersionString": "1.1.7", "CFBundleVersion": "1.1.7"}, fh)
            git("add", "Makefile", "Info.plist")
            git("commit", "-m", "Release 1.1.7")
            self.assertEqual(cbv.count_commits_since_version_base(repo, "1.1.7"), 0)

            # Unrelated Makefile edit keeping VERSION := 1.1.7 still anchors on Release 1.1.7
            (repo / "Makefile").write_text("VERSION := 1.1.7\nEXTRA := 1\n", encoding="utf-8")
            git("add", "Makefile")
            git("commit", "-m", "Add Makefile target")
            self.assertEqual(cbv.count_commits_since_version_base(repo, "1.1.7"), 1)
            self.assertEqual(cbv.check_pr_version_freeze(repo, "HEAD~1"), [])

            # Accidental bump fails freeze check
            (repo / "Makefile").write_text("VERSION := 1.1.8\nEXTRA := 1\n", encoding="utf-8")
            with (repo / "Info.plist").open("wb") as fh:
                plistlib.dump({"CFBundleShortVersionString": "1.1.8", "CFBundleVersion": "1.1.8"}, fh)
            errs = cbv.check_pr_version_freeze(repo, "HEAD")
            self.assertEqual(len(errs), 3)


if __name__ == "__main__":
    unittest.main()
