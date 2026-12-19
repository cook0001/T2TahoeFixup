## Summary & Root Cause

Describe the problem being solved, the underlying root cause, and what this PR changes.

## Invariants & Safety Impact

List which subsystems and repository invariants this change touches (for example: `AppleSecureBootPolicy` fail-closed gate, opt-in `AppleCredentialManager` fallback, read-only NVRAM boundary, `_namei` / `BuildManifest.plist` scoping, kernel stack frame size or struct ABI offsets, `T2WLANHashstore` ABI, or BridgePatcher sync) and explain how those invariants remain intact.

## Verification

Check every command you ran locally and summarize the real output:

- [ ] `make test`
- [ ] `python3 -W error -m unittest discover -s tests -v`
- [ ] `python3 scripts/check_panic_risks.py --root .`
- [ ] `python3 .github/scripts/check_agent_policy.py --root .`
- [ ] `make all && make test-wifi` (macOS)
- [ ] `make analyze` (macOS)
- [ ] `make verify` (macOS)
- [ ] `make verify-kdk` (macOS with Tahoe KDK installed)
- [ ] `zsh -n scripts/Verify-T2TahoeFixup-Baseline.command` (if shell scripts were touched)
- [ ] `actionlint` / `zizmor` (if `.github/` was touched)

**Not verified locally:** (Explicitly state what could not be verified, such as macOS kext builds on Linux, missing Tahoe KDK, or untested real T2 hardware.)

**Hardware testing (if applicable):** If claiming verification on a real Intel T2 Mac, paste the complete `Verify-T2TahoeFixup-Baseline.command` output per `TESTING.md` (with zero personal or hardware identifiers).

## AI Assistance Disclosure

State honestly whether an AI coding agent was used to draft, analyze, or modify any part of this PR. If yes, note which parts it assisted with and confirm that you reviewed and understand every changed line.

## Pre-Merge Checklist

- [ ] `VERSION` in `Makefile` and `CFBundleVersion` / `CFBundleShortVersionString` in `Info.plist` (and `wifi/` plists) are unchanged (unless this is a maintainer-labeled `release` PR).
- [ ] `AGENTS.md`, `CLAUDE.md`, `.github/copilot-instructions.md`, and `.github/CODEOWNERS` are intact.
- [ ] No proprietary Apple/Broadcom Wi-Fi firmware binaries are included.
- [ ] Unit or regression tests under `tests/` were added or updated for behavioral changes.
