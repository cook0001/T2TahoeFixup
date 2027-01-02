# T2TahoeFixup

Open-source Lilu kernel extension supporting Intel T2 Macs dropped from macOS Tahoe (Darwin 25).

Model matrix, builds, and troubleshooting: [t2oclp.patchcraft.dev/t2-tahoe-guide.html](https://t2oclp.patchcraft.dev/t2-tahoe-guide.html)

> [!WARNING]
> **Do not install the Safari 27.2 update on macOS Tahoe if your EFI still uses `T2TahoeFixup 1.1.8` (bundled in `BridgePatcher 4.0.0 beta 1` / `4.0.0.2001000` and `4.0.0 beta 2` / `4.0.0.2002000`).**
> Safari 27.2 (`Safari27.2TahoeAuto.pkg`) stages a down-level Safari Cryptex (`volume_type 4`) whose `BORD` check fails on the next reboot (`BORD: 13` / `ignite() returned 80`) under `1.1.8` and `1.1.7`. Pause automatic updates until you update `T2TahoeFixup.kext` to [`v1.1.9`](https://github.com/cook0001/T2TahoeFixup/releases/tag/v1.1.9) or newer. Systems already hitting `ignite() returned 80` can be recovered without wiping by following [Swapping and Updating Kexts](docs/KEXT_SWAP.md#5-recovering-an-unbootable-mac).

## Guides

- [Per-Model USB Test and Recovery EFIs](docs/USB_EFI.md): ready-to-copy, `ocvalidate`-verified USB OpenCore EFIs for all 10 dropped T2 models (existing macOS Tahoe installs only; leaves internal EFI and NVRAM untouched).
- [Installing T2TahoeFixup](docs/INSTALL.md): manual OpenCore EFI setup, companion `boot.efi` ARV patch, NVRAM/SIP configuration, and required T2 invariants (or use [BridgePatcher](https://github.com/bridgepatcher/BridgePatcher) for automated EFI creation).
- [Swapping and Updating Kexts](docs/KEXT_SWAP.md): updating `T2TahoeFixup.kext` and companion Wi-Fi kexts on an existing EFI, testing RC/CI `Debug` builds, migrating from `1.0.x`/`SpoofVMM`, emergency recovery, and rollback.
- [SSV-Safe Wi-Fi Setup](docs/WIFI.md): enabling `T2WLANInjector.kext`, `T2WLANHashstore.kext`, and staged donor firmware on the five dropped-Wi-Fi T2 models.
- [Hardware Testing Cycle & Baseline Protocol](TESTING.md): RC prerelease testing, `Verify-T2TahoeFixup-Baseline.command`, and submitting hardware test reports.

## Scope

When a dropped T2 Mac boots or installs macOS Tahoe, `T2TahoeFixup` performs six roles:

1. Preserves native hardware SEP/credential handling by default, with an opt-in software fallback (`-t2acmfallback`) in `AppleCredentialManager` if a specific T2 system requires decoupling from SEP power management.
2. Preserves the Mac's native `board-id`, `bridge-model`, `BridgeOSHardwareModel`, and `target-type` across IODeviceTree and IOService by default without writing to persistent NVRAM flash (`IODeviceTree:/options`), selecting a matched native Tahoe T2 sibling target per dropped Mac (`MacBookPro16,1` / `j152fap` for `15,1` and `15,3`; `iMac20,2` / `j185fap` for `iMacPro1,1`; `iMac20,1` / `j185ap` for `Macmini8,1`; `MacBookPro16,2` / `j214kap` for 13-inch MBP/MBA models). Opt in to legacy global IODeviceTree/IOService mutation via `-t2spoofbridge` or `-t2spoofboard`.
3. Spoofs `kern.hv_vmm_present=1`, `hw.model`, `hw.product`, and `hw.target` selectively for macOS installer, update, Bootability, Ramrod, and Cryptex daemons using the matched sibling target, returns the matched target on `hw.target` for PID 1 early-boot Cryptex mounting, and returns the matched model on `hw.model` and `hw.product` for Seeding's `betaenrollmentagent` and `betaenrollmentd` daemons (so System Settings -> Software Update shows Beta Updates without global SMBIOS spoofing), while excluding bridgeOS/EFI firmware updaters, T2 host communication daemons (`remoted`, `eoshostd`), normal runtime audio/Siri services, and shells.
4. Returns the active target's `ApBoardID`, `HardwareModel` (under Apple Secure Boot GUID `94B73556-2197-4702-82A8-3E1337DAFBFB`), and `BridgeOSHardwareModel` (under Apple Vendor GUID `4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14`) on in-memory `AppleEFINVRAM` (and `IODTNVRAM` fallback) reads strictly when `AppleSecureBootPolicy == 0x00` (`No Security`) and only for MSU, installer, Bootability, and Cryptex verification processes (excluding firmware/bridgeOS updaters, `kernel_task`, and diagnostics) so Apple-signed Cryptex1/Splat global tickets (`apticket.<target>.im4m`), `AMAuthInstallBundle` lookups, and MobileAsset/Bootability target lookups resolve consistently.
5. Aliases dropped board-ID and bridge-model manifest paths at the VFS layer and dynamically clones all `BuildManifest.plist` identity variants with each dropped model's real `ApBoardID`, `DeviceClass`, `Ap,Target`, and `Ap,TargetType` (falling back to a shadow manifest when the source volume is read-only, while skipping hash-verified OTA source manifests under `softwareupdate.*/source/` and `AssetsV2/.../AssetData/`).
6. Redirects read-only `wifiFirmwareLoader` lookups for dropped `BCM4355` (`C-4355__*`) and `BCM4377b` (`C-4377__*`) firmware paths from `/usr/share/firmware/wifi/` to SSV-safe `/usr/local/share/firmware/wifi/` (permitted by Apple's stock `wifiFirmwareLoader` sandbox profile) so Wi-Fi firmware can load without modifying the sealed system volume, and on those five dropped-Wi-Fi T2 models guards `AppleBCMWLANCoreMac` dynamic UCM Bluetooth-coexistence profile ioctls (`btc_profile` / `btc_profile_active`) with `kIOReturnUnsupported` so older donor firmware does not trigger a `BCME_BADLEN` watchdog reset.

`AppleImage4` trust evaluation and signature/digest checks are never bypassed; `_img4_firmware_execute` is only observed read-only to thread-scope `ApBoardID` for non-relaxed x86 Cryptex1 descriptors (`__img4_chip_cryptex1_boot_x86` / `__img4_chip_cryptex1_generic_x86`) when `AppleSecureBootPolicy == 0x00`, while sealed ARV root-hash authentication remains handled in boot configuration.

## Supported Dropped T2 Models

- `MacBookPro15,1` (`Mac-937A206F2EE63C01` / `j680ap`) — hardware-verified (internal SSD, native `BCM4364` Wi-Fi & Polaris dual-GPU Metal)
- `MacBookPro15,2` (`Mac-827FB448E656EC26` / `j132ap`) — hardware-verified (separate APFS volume, native `BCM4364` Wi-Fi & Iris Plus 655)
- `MacBookPro15,3` (`Mac-1E7E29AD0135F9BC` / `j780ap`) — untested on Tahoe (`BCM4364` Wi-Fi & Vega 16/20 awaiting hardware report)
- `MacBookPro15,4` (`Mac-53FDB3D8DB8CA971` / `j213ap`) — hardware-verified (`BCM4377b` SSV-safe Wi-Fi + BT)
- `MacBookPro16,3` (`Mac-E7203C0F68AA0004` / `j223ap`) — hardware-verified desktop boot (`BCM4377b` SSV-safe Wi-Fi awaiting `16,3` Wi-Fi report)
- `iMacPro1,1` (`Mac-7BA5B2D9E42DDD94` / `j137ap`) — hardware-verified (5K Radeon Pro Vega 56 Metal 3, `BCM4364B2` Wi-Fi, 10GbE, FileVault, sealed SSV)
- `MacBookAir8,1` (`Mac-827FAC58A8FDFA22` / `j140kap`) — hardware-verified desktop boot (`BCM4355` SSV-safe Wi-Fi)
- `MacBookAir8,2` (`Mac-226CB3C6A851A671` / `j140aap`) — hardware-verified (internal SSD + EFI, `BCM4355` SSV-safe Wi-Fi, BT coex, sleep/wake)
- `MacBookAir9,1` (`Mac-0CFF9C7C2B63DF8D` / `j230kap`) — hardware-verified (desktop boot & `BCM4377b` SSV-safe Wi-Fi)
- `Macmini8,1` (`Mac-7BA5B2DFE22DDD8C` / `j174ap`) — hardware-verified (internal SSD + EFI, native `BCM4364` Wi-Fi & UHD 630)

Genuine natively supported T2 Macs running their own board IDs remain dormant unless forced.

## Swapping Kext Files in an Existing OpenCore EFI

To update `T2TahoeFixup.kext` or the companion Wi-Fi kexts (`T2WLANInjector.kext`, `T2WLANHashstore.kext`) on an existing BridgePatcher or OpenCore EFI without rebuilding the full EFI, follow [docs/KEXT_SWAP.md](docs/KEXT_SWAP.md).

That guide covers SHA-256 verification, mounting the active EFI partition, clean `rm -rf` / `cp -R` replacement, testing RC and CI `Debug` builds with `-t2dbg`, migrating from `1.0.x` or `SpoofVMM.kext`, [recovering an unbootable Mac](docs/KEXT_SWAP.md#5-recovering-an-unbootable-mac) (for example `ignite() returned 80` after Safari 27.2 on `1.1.8`), rolling back, and [clearing a wedged T2 Secure Enclave (`AppleKeyStore: sks timeout strike`)](docs/KEXT_SWAP.md#recovering-from-applekeystore-sks-timeout-strike) via native macOS Recovery restart.

For first-time manual OpenCore configuration, see [docs/INSTALL.md](docs/INSTALL.md).

## Boot Arguments

- `-t2tahoefixupoff` / `-t2off`: Disable the kext.
- `-t2tahoefixupdbg` / `-t2dbg`: Enable verbose diagnostic logging.
- `-t2tahoefixupbeta` / `-t2beta`: Allow loading on unsupported/beta OS configurations via Lilu.
- `-t2tahoeforce`: Force active mode even if native model checks match.
- `-t2tahoedormant`: Keep all hooks (ACM fallback, sysctl, IOKit identity, and VFS) dormant.
- `-t2acmfallback`: Opt in to software SEP/credential fallback hooks in `AppleCredentialManager` (disabled by default so real T2 hardware SEP remains active).
- `-t2noacmfix`: Force `AppleCredentialManager` hooks off (overrides `-t2acmfallback`).
- `-t2spoofboard`: Opt in to globally overwriting `board-id` in IODeviceTree/IOService (disabled by default so `X86PlatformPlugin`, `AGPM`, `TopCaseV2`, and `AppleMuxControl2` keep native chassis tables).
- `-t2spoofbridge`: Opt in to globally overwriting `bridge-model`, `BridgeOSHardwareModel`, `target-type`, and `DeviceClass` in IODeviceTree/IOService (disabled by default so native `hw.target`, `AVFAudio` acoustic profiles, and T2 host daemons see real hardware while installer/update/Cryptex processes still receive the matched Tahoe target).
- `-t2noapboardfix`: Disable the process-scoped `AppleEFINVRAM` / `IODTNVRAM` `ApBoardID` and `HardwareModel` overrides for MSU/Cryptex verification.
- `-t2novfs`: Disable VFS manifest aliasing and `BuildManifest.plist` patching.
- `-t2nobtcoexfix`: Disable the `AppleBCMWLANCoreMac` UCM Bluetooth-coexistence (`btc_profile`) guard on dropped-Wi-Fi T2 models.
- `t2tahoe-bridge=<model>`: Override the active target bridge model (auto-selected per dropped T2 Mac by default; `j152fap`, `j160ap`, `j185ap`, `j185fap`, `j214ap`, `j214kap`, `j215ap`, and `x86legacyap` / `0xF0` are supported and update the matched model/board ID unless `t2tahoe-board=` is also set).
- `t2tahoe-board=<board-id>`: Override the active target board ID (auto-selected per dropped T2 Mac by default).

## Companion SSV-Safe Wi-Fi Kexts (`wifi/`)

Status: `BCM4355` (`pci14e4,43dc`, `C-4355__s-C1`: `MacBookAir8,1`, `MacBookAir8,2`) is hardware-verified on `MacBookAir8,2` running macOS Tahoe 26.7.3 (Wi-Fi, Bluetooth coexistence, and sleep/wake with SSV intact). `BCM4377b` (`pci14e4,4488`, `C-4377__s-B3`: `MacBookPro15,4`, `MacBookPro16,3`, `MacBookAir9,1`) is hardware-verified on `MacBookAir9,1` (macOS Tahoe 26.7.3) and `MacBookPro15,4` ([BridgePatcher #519](https://github.com/orgs/bridgepatcher/discussions/519)) with donor firmware from macOS Sequoia `15.7.7` (`24G720`, `wifi/manifests/c-4377-s-b3.json`; tracking issue: https://github.com/bridgepatcher/BridgePatcher/issues/1020). BridgePatcher `4.0.0 beta 8` and newer (`Stage T2 Wi-Fi Firmware` -> `Fetch from Apple (~60 MB)` / `Choose Installer...`, [BridgePatcher #1107](https://github.com/bridgepatcher/BridgePatcher/pull/1107)) can fetch or extract and verify these firmware sets automatically without modifying `/System`.

For the five dropped T2 models whose Broadcom PCI IDs and firmware were removed in macOS Tahoe (`BCM4355` `pci14e4,43dc`: `MacBookAir8,1`, `MacBookAir8,2`; `BCM4377b` `pci14e4,4488`: `MacBookPro15,4`, `MacBookPro16,3`, `MacBookAir9,1`), `wifi/` provides:

- `T2WLANInjector.kext`: Codeless `Info.plist` injector restoring `pci14e4,43dc` and `pci14e4,4488` matching on stock `AppleBCMWLANBusInterfacePCIeMac.kext`.
- `T2WLANHashstore.kext`: Clean-room `IOImageLoaderHashstore` subclass preserving Apple's SHA-256 verification on `/usr/local/share/firmware/wifi/` without redistributing proprietary firmware binaries. `wifi/T2WLANHashstore/hashstore_table.inc` currently includes the verified `C-4355__s-C1` SHA-256 manifests for macOS 12 Monterey `9.30.464.0.32.5.67` (`wifi/manifests/c-4355-s-c1.json`) and macOS 14 Sonoma `9.30.503.0.32.5.87` (`14.6.1` `23G93` / `14.8.3` `23J220` / `14.8.9` `23J631`, `wifi/manifests/c-4355-s-c1-sonoma-14.6.1.json`), plus the macOS 15 Sequoia `15.7.7` (`24G720`) `C-4377__s-B3` manifest (`wifi/manifests/c-4377-s-b3.json`) covering `fiji`, `formosa`, and `tahiti`; regenerate from local Monterey/Sonoma/Sequoia `C-4355__s-*` and `C-4377__s-*` firmware directories or one or more verified JSON digest manifests (repeatable `--from-json` / `--firmware-dir`, automatically partitioned across up to four non-overlapping `IOImageLoaderHashstore` personality sets when multiple OS builds ship different hashes for the same path) using `wifi/scripts/generate_hashstore_table.py`.

See [docs/WIFI.md](docs/WIFI.md) for full `config.plist` entries, donor firmware staging, verification, and custom hashstore rebuild instructions.

## Building

Requires Xcode command line tools (`clang++`, `strip`, `zip`) plus `MacKernelSDK` and the `Lilu` debug SDK (fetched into the repository root by `make deps`):

```sh
make deps && make test && make all && make test-wifi
```

Outputs `Release`, `Debug`, and `wifi` kext bundles and zip archives under `build/`.

## Versioning and Test Builds

`Makefile` (`VERSION`) and `Info.plist` hold the latest released `X.Y.Z` version (single digits per component for Lilu's `parseModuleVersion`). Feature and fix PRs leave those files unchanged so PRs can be merged individually or folded together without version conflicts; CI enforces this unless a PR carries the `release` label.

At build time, `.github/scripts/compute_build_version.py` computes an XNU-valid kext version (`OSKextParseVersionString`) and build tag (`T2TahoeFixupBuild` in `Info.plist` and the startup kernel log):

- **Pull requests:** `<next>d<N>` (e.g. `1.1.8d4` for PR #4 while `main` is `1.1.7`, rolling `1.1.9` to `1.2.0d<N>`) with archive `T2TahoeFixup-<ver>-pr<N>-<sha>-{Release,Debug}.zip`.
- **Unreleased `main` commits (solo or folded merges before tagging):** `<next>b<commits>` (e.g. `1.1.8b2`), sorting strictly above PR `d` builds and below the final release.
- **Release candidate tags (`vX.Y.Z-rc.N`):** `X.Y.Zfc<N>`.
- **Final releases (`vX.Y.Z` / release-bump commit):** `X.Y.Z` (e.g. `1.1.8`), bumped once in `Makefile` and `Info.plist`. BridgePatcher `main` tracks final `X.Y.Z` releases, while `d`/`b`/`fc` bundles can be used for manual EFI testing or draft PRs.

To reproduce a test build locally:

```sh
make all BUILD_VERSION=1.1.8d4 BUILD_TAG=pr4-local ARCHIVE_TAG=pr4-local
```

## Hardware Testing Cycle

See [TESTING.md](TESTING.md) for the RC prerelease testing protocol, the read-only `Verify-T2TahoeFixup-Baseline.command` verification script, and how to submit a `Hardware Test Report` issue.

## Credits and Attribution

- **Matteo Iaccarino (`@matteoiacca`)**: Original creator and author of `T2TahoeFixup` (`1.0.x`), including the initial dropped-T2 Lilu hooking design, boot arguments, and `org.t2tahoefixup.T2TahoeFixup` bundle specification.
- **Daniel Cook (`@cook0001`)**: `1.1.x` open-source implementation, `BuildManifest.plist` identity-cloning engine, `AppleEFINVRAM` and native SEP/`board-id` handling, and companion SSV-safe Wi-Fi kexts (`T2WLANInjector.kext` and `T2WLANHashstore.kext`).
- **Yan Zhaltkevich (`@yan-zhaltkevich`)**: Manifest parser unit tests and Stage 2 audit.

## Support

Support T2 macOS bring-up work on [GitHub Sponsors](https://github.com/sponsors/cook0001) or [Ko-fi](https://ko-fi.com/patchcraft).
