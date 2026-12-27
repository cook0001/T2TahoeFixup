# Hardware Testing Cycle & Baseline Protocol

Each release candidate (`vX.Y.Z-rc.N` or `vX.Y.Z-test.N`) publishes a GitHub Prerelease containing `Release` and `Debug` kext archives, `Verify-T2TahoeFixup-Baseline.command`, `SHA256SUMS.txt`, and SLSA build provenance, along with a `Test Cycle: <tag>` tracking issue covering all 10 dropped Intel T2 models and native Tahoe T2 dormancy.

## Safety Prerequisites

- Test on an external USB volume or dedicated test partition with an external USB OpenCore EFI (`WriteFlash=False`, `LauncherOption=Disabled`) so your internal macOS volume and NVRAM remain untouched. For first-time manual OpenCore setup or SSV-safe Wi-Fi setup, see [docs/INSTALL.md](docs/INSTALL.md) and [docs/WIFI.md](docs/WIFI.md).
- Keep a known-working OpenCore EFI backup before swapping `T2TahoeFixup.kext` (see [docs/KEXT_SWAP.md](docs/KEXT_SWAP.md)).
- Keep macOS Startup Security Utility set to **No Security** (`AppleSecureBootPolicy == 0x00`) when testing installer, UpdateBrain, or Cryptex1 verification paths; `T2TahoeFixup` intentionally guards its NVRAM identity overrides off under Medium or Full Security.
- If an unclean shutdown (forced power-off, freeze, kernel panic, or empty battery) leaves the T2 Secure Enclave wedged (`AppleKeyStore: sks timeout strike` on the next boot), boot **native macOS Recovery** (`Command+R`, without OpenCore) and choose **Apple menu -> Restart** — no `nvram -c` or NVRAM reset is needed ([BridgePatcher #1096](https://github.com/bridgepatcher/BridgePatcher/issues/1096)).

## 1. Download and Verify an RC Build

Each RC prerelease publishes both raw kext archives (for swapping into an existing EFI) and ready-to-copy per-model USB Test EFI ZIPs (`T2TahoeFixup-<VERSION>-USB-EFI-<Model>-Debug.zip`, with dots in the model identifier such as `MacBookPro15.1` or `Macmini8.1`).

### Option A: Per-Model USB Test EFI (Existing Tahoe Installs Only)

Use this option to test an RC on an existing macOS Tahoe installation without touching your internal EFI partition or persistent NVRAM (`WriteFlash=false`, `LauncherOption=Disabled`, authentic SMBIOS pass-through, `Debug` kext + `-t2dbg`, validated with `ocvalidate`):

```sh
curl -fsSLO https://github.com/cook0001/T2TahoeFixup/releases/download/<TAG>/T2TahoeFixup-<VERSION>-USB-EFI-<Model>-Debug.zip
curl -fsSLO https://github.com/cook0001/T2TahoeFixup/releases/download/<TAG>/SHA256SUMS.txt
grep "T2TahoeFixup-<VERSION>-USB-EFI-<Model>-Debug.zip" SHA256SUMS.txt | shasum -a 256 -c -
```

Unzip the archive, copy `EFI` and `System` (plus `boot.efi` and `BridgeVersion.bin` on `iMacPro1,1`) onto the root of a FAT32 USB flash drive, then hold `Option` (`Alt`) at startup and choose `EFI Boot` for the USB drive. Do not use a pre-built USB EFI for a first-time Tahoe install without first verifying `bridgeOS >= 22P` and Startup Security Utility (`No Security` + external boot allowed). See [docs/USB_EFI.md](docs/USB_EFI.md) for the full 10-model archive table and step-by-step USB instructions.

### Option B: Swap Kexts in an Existing OpenCore EFI

Replace `<TAG>` and `<VERSION>` with the active test cycle tag (for example `v1.2.2-rc.1` / `1.2.2`):

```sh
curl -fsSLO https://github.com/cook0001/T2TahoeFixup/releases/download/<TAG>/T2TahoeFixup-<VERSION>-Release.zip
curl -fsSLO https://github.com/cook0001/T2TahoeFixup/releases/download/<TAG>/T2TahoeFixup-<VERSION>-Debug.zip
curl -fsSLO https://github.com/cook0001/T2TahoeFixup/releases/download/<TAG>/Verify-T2TahoeFixup-Baseline.command
curl -fsSLO https://github.com/cook0001/T2TahoeFixup/releases/download/<TAG>/SHA256SUMS.txt
shasum -a 256 -c --ignore-missing SHA256SUMS.txt
```

Install the `Debug` kext (with `-t2dbg` in `boot-args`) when testing a new RC so `t2fixup` initialization and hook logs are captured; use `Release` for steady-state verification. For step-by-step instructions on mounting the EFI partition, swapping `Debug`/`Release` bundles, toggling `-t2dbg`, and rolling back, see [docs/KEXT_SWAP.md](docs/KEXT_SWAP.md#3-testing-rc-prereleases-cipr-artifacts-and-debug-builds).

## 2. Run the On-Machine Baseline Script

After booting macOS Tahoe with the RC kext, run the read-only verifier in Terminal:

```sh
zsh ./Verify-T2TahoeFixup-Baseline.command --tag <TAG>
```

The script never writes to NVRAM or disk (unless `--out <path>` is passed) and never reads serial numbers, MLB, ROM, hardware UUIDs, or `ApECID`. It checks:

1. macOS/Darwin 25 version and real T2 hardware identity (`ApBoardID`, `HardwareModel`, `board-id`) independent of SMBIOS spoofing.
2. Loaded `T2TahoeFixup` and `Lilu` versions, active initialization on dropped T2 models, or dormancy on natively supported 2019-2020 T2 Macs.
3. Native `board-id` and `bridge-model` / `hw.target` preservation (without `-t2spoofboard` / `-t2spoofbridge`) and attachment of `X86PlatformPlugin`, `AppleGraphicsPowerManagement`, laptop `TopCase` drivers, and `AppleMuxControl2` on dual-GPU models.
4. Active hardware SEP and `AppleCredentialManager` (without `-t2acmfallback`).
5. Persistent NVRAM cleanliness (no unqualified `bridge-model` or `BridgeOSHardwareModel` keys leaked to flash).
6. Process-scoped spoof isolation (`kern.hv_vmm_present=0` and unspoofed `ApBoardID` in a normal shell).
7. `AppleSecureBootPolicy` state and any recent `BuildManifest.plist` or scoped NVRAM override logs.

## 3. Manual Interactive Checks

Alongside the automated script, verify and note any regressions in:

- Login password, Touch ID (where equipped), Keychain unlock, and FileVault unlock without `-t2acmfallback`.
- Sleep/wake, idle power and fan behavior, audio/microphone/Hey Siri (`AVFAudio`), laptop keyboard/trackpad, and GPU switching on dual-GPU models (`MacBookPro15,1`, `MacBookPro15,3`) without `-t2spoofboard` or `-t2spoofbridge`.
- Any opt-in fallback flag required (`-t2acmfallback`, `-t2spoofboard`, or `-t2spoofbridge`) if default boot or install fails; mark such reports `PASS with workaround`.
- Optional Stage 1 / Stage 2 external-volume Tahoe install or point-release update, checking Cryptex/Splat verification and `BuildManifest.plist` handling.

## 4. Collect Redacted Diagnostics (Recommended on Any Failure or Workaround)

Use [PatchCraft Diagnostics](https://github.com/cook0001/PatchCraft-Diagnostics/releases/latest) with `--redact-identifiers` before attaching bundles to a public GitHub issue.

Normal macOS Terminal:

```sh
curl -fsSLO https://github.com/cook0001/PatchCraft-Diagnostics/releases/latest/download/Collect-PatchCraft-Diagnostics.command
curl -fsSLO https://github.com/cook0001/PatchCraft-Diagnostics/releases/latest/download/SHA256SUMS.txt
grep Collect-PatchCraft-Diagnostics.command SHA256SUMS.txt | shasum -a 256 -c -
zsh ./Collect-PatchCraft-Diagnostics.command --redact-identifiers
```

macOS Recovery Terminal (writing onto a mounted USB drive `<DriveName>`):

```sh
cd /Volumes/<DriveName>
curl -fsSLO https://github.com/cook0001/PatchCraft-Diagnostics/releases/latest/download/Collect-PatchCraft-Diagnostics.command
curl -fsSLO https://github.com/cook0001/PatchCraft-Diagnostics/releases/latest/download/SHA256SUMS.txt
grep Collect-PatchCraft-Diagnostics.command SHA256SUMS.txt | shasum -a 256 -c -
zsh ./Collect-PatchCraft-Diagnostics.command --terminal --redact-identifiers --out /Volumes/<DriveName>
```

If Recovery has no networking, export `Collect-PatchCraft-Diagnostics.command` to a USB drive from the signed PatchCraft Diagnostics app (`Logs & Tools -> Export Collector Script for Recovery...`).

## 5. Submit Your Hardware Test Report & Release Promotion

Open a [Hardware Test Report](https://github.com/cook0001/T2TahoeFixup/issues/new?template=hardware_test_report.yml) issue and paste the complete `<!-- t2fixup-baseline:start --> ... <!-- t2fixup-baseline:end -->` output block.

- The matching `Test Cycle: <tag>` issue updates automatically (`Reported PASS`, `Reported PASS (workaround)`, or `FAIL`).
- After reviewing the baseline output and logs, a maintainer adds the `verified-report` label to promote a passing report to `Verified PASS`.
- Stable releases (`vX.Y.Z`) enforce a soft hardware gate requiring at least **5 distinct dropped T2 models** with `Verified PASS` (on matching kext version `X.Y.Z`) and **0 open `FAIL` reports** across that version's RC cycles. Maintainers can override the gate for urgent fixes via `workflow_dispatch` (`skip_test_gate=true`).
