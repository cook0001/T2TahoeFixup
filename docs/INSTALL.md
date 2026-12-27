# Installing T2TahoeFixup

This guide explains how to set up `T2TahoeFixup.kext` in a manual OpenCore EFI for Intel T2 Macs dropped from macOS Tahoe (Darwin 25).

If you want an automated setup that builds the full OpenCore EFI, companion `boot.efi` patches, NVRAM keys, and optional Wi-Fi firmware staging for you, use [BridgePatcher](https://github.com/bridgepatcher/BridgePatcher) (`4.0.0` or newer) instead of assembling `config.plist` by hand.

Related guides:

- [Per-Model USB Test and Recovery EFIs](USB_EFI.md): ready-to-copy USB OpenCore EFIs for testing or recovering an existing Tahoe installation across all 10 dropped T2 models.
- [Swapping and Updating Kexts](KEXT_SWAP.md): replacing `T2TahoeFixup.kext` or companion Wi-Fi kexts on an existing EFI, testing RC/CI builds, and recovering an unbootable Mac.
- [SSV-Safe Wi-Fi Setup](WIFI.md): restoring Broadcom Wi-Fi on the five dropped-Wi-Fi T2 models (`MacBookAir8,1`, `MacBookAir8,2`, `MacBookAir9,1`, `MacBookPro15,4`, `MacBookPro16,3`).
- [Hardware Testing Cycle & Baseline Protocol](../TESTING.md): running `Verify-T2TahoeFixup-Baseline.command` and filing hardware test reports.

## 1. Prerequisites

Before configuring OpenCore or installing macOS Tahoe, verify every item below on the target T2 Mac:

1. **Check model support:** Confirm your Mac is one of the 10 dropped Intel T2 models listed in [Supported Dropped T2 Models](../README.md#supported-dropped-t2-models). Genuine Tahoe-supported 2019–2020 T2 Macs (`MacBookPro16,1`, `MacBookPro16,2`, `MacBookPro16,4`, `iMac20,1`, `iMac20,2`, `MacPro7,1`) stay dormant unless `-t2tahoeforce` is passed.
2. **Set Startup Security Utility to No Security:**
   - Boot native macOS Recovery (`Command+R`, without OpenCore).
   - Open **Utilities -> Startup Security Utility**.
   - Set **Secure Boot** to **No Security** (`AppleSecureBootPolicy == 0x00`).
   - If testing from an external drive, also select **Allow booting from external or removable media**.
   - `AppleImage4` selects `__chip_cryptex1_boot_x86_void` only under `No Security`, and `T2TahoeFixup` intentionally keeps its scoped `AppleEFINVRAM` identity overrides disabled under Medium or Full Security.
3. **Update `bridgeOS` firmware first:** Make sure the T2 chip's `bridgeOS` is up to date (either via a stock macOS Sequoia/Sonoma Software Update before migrating, or via **DFU Revive** from a second Mac using a universal `bridgeOS` IPSW). A stale `bridgeOS` triggers pre-boot `AppleFailedBootPolicy` rejections or `BridgeAudioController` / `AppleUSBVHCI` ABI mismatches that no kext can bypass.
   > [!WARNING]
   > Use **DFU Revive**, not **DFU Restore**, when updating `bridgeOS`. **DFU Restore** erases the internal ANS2 SSD and effaceable storage keys, and triggers Activation Lock if Find My Mac is enabled.
4. **Use OpenCore `1.0.9` or newer:** Strict T2 UEFI firmwares (such as `iMacPro1,1`) enforce `CR0.WP = 1` on read-only DXE `.text` and page tables; OpenCore `1.0.9+` includes the required `CR0.WP` fixes.
5. **Start with an external USB EFI and test volume:** When setting up for the first time, place OpenCore on a FAT32 USB flash drive (`NVRAM -> WriteFlash = false`, `Misc -> Boot -> LauncherOption = Disabled`) and install macOS Tahoe onto a separate APFS volume or external SSD so your working macOS installation and flash NVRAM stay untouched.
6. **Boot the Tahoe installer from bootable install media:** `T2TahoeFixup.kext` uses `MinKernel = 25.0.0`, so it loads only on Darwin 25 (macOS Tahoe) and stays unloaded on Sequoia or Sonoma. Launching `Install macOS Tahoe.app` directly inside macOS Sequoia or Sonoma will report that macOS Tahoe is not compatible with this Mac. Create a bootable Tahoe USB installer (`createinstallmedia` or BridgePatcher) and boot it through OpenCore (`EFI Boot`).

## 2. Download and Verify Required Kexts

You need two core kexts (plus the two Wi-Fi kexts from [docs/WIFI.md](WIFI.md) if you have a `BCM4355` or `BCM4377b` model):

- **`Lilu.kext`** (`1.7.2` or newer) from [acidanthera/Lilu Releases](https://github.com/acidanthera/Lilu/releases/latest) (`Lilu-<version>-RELEASE.zip`).
- **`T2TahoeFixup.kext`** from [T2TahoeFixup Releases](https://github.com/cook0001/T2TahoeFixup/releases/latest): download `T2TahoeFixup-<version>-Release.zip` and `SHA256SUMS.txt` (use `Debug` only when capturing `-t2dbg` logs).

Verify the checksum and extract `T2TahoeFixup.kext` in Terminal:

```sh
cd ~/Downloads
grep 'T2TahoeFixup-.*-Release\.zip' SHA256SUMS.txt | shasum -a 256 -c -
mkdir -p t2fixup-install
unzip -q T2TahoeFixup-<version>-Release.zip -d t2fixup-install
```

Unzip your `Lilu-<version>-RELEASE.zip` archive into a separate temporary folder as well so you have `Lilu.kext` ready.

## 3. Mount the EFI Partition and Copy Kexts

Identify the target EFI System Partition (`EFI`, typically `diskXs1`) on the USB drive or internal disk that OpenCore boots from:

```sh
diskutil list
sudo diskutil mount /dev/diskXs1
```

If another EFI partition is already mounted, macOS mounts the second one at `/Volumes/EFI 1`. Confirm the active mount point with `mount | grep EFI` before copying.

Copy `Lilu.kext` and `T2TahoeFixup.kext` into `EFI/OC/Kexts/`:

```sh
mkdir -p /Volumes/EFI/EFI/OC/Kexts
cp -R /path/to/Lilu.kext /Volumes/EFI/EFI/OC/Kexts/
cp -R ~/Downloads/t2fixup-install/T2TahoeFixup.kext /Volumes/EFI/EFI/OC/Kexts/
```

Do not drag `.kext` bundles over existing versions in Finder (Finder can merge stale files inside bundle subdirectories). When replacing an existing kext, always remove the old bundle first (see [docs/KEXT_SWAP.md](KEXT_SWAP.md)).

## 4. Configure `EFI/OC/config.plist`

Edit `/Volumes/EFI/EFI/OC/config.plist` using a plain-text XML editor or [ProperTree](https://github.com/corpnewt/ProperTree), then validate the resulting plist with `plutil -lint`. Avoid OpenCore Configurator, which can silently rewrite keys across OpenCore schema versions.

### 4.1 Kernel Add (Kext Entries)

`Lilu.kext` must appear **before** `T2TahoeFixup.kext` in `Kernel -> Add`. Set `MinKernel` to `25.0.0` on `T2TahoeFixup.kext` so it loads only on macOS Tahoe (Darwin 25) and never interferes with booting Sequoia or Sonoma from the same OpenCore EFI:

```xml
<dict>
	<key>Arch</key>
	<string>Any</string>
	<key>BundlePath</key>
	<string>Lilu.kext</string>
	<key>Comment</key>
	<string>Patching Engine</string>
	<key>Enabled</key>
	<true/>
	<key>ExecutablePath</key>
	<string>Contents/MacOS/Lilu</string>
	<key>MaxKernel</key>
	<string></string>
	<key>MinKernel</key>
	<string>8.0.0</string>
	<key>PlistPath</key>
	<string>Contents/Info.plist</string>
</dict>
<dict>
	<key>Arch</key>
	<string>x86_64</string>
	<key>BundlePath</key>
	<string>T2TahoeFixup.kext</string>
	<key>Comment</key>
	<string>T2TahoeFixup</string>
	<key>Enabled</key>
	<true/>
	<key>ExecutablePath</key>
	<string>Contents/MacOS/T2TahoeFixup</string>
	<key>MaxKernel</key>
	<string></string>
	<key>MinKernel</key>
	<string>25.0.0</string>
	<key>PlistPath</key>
	<string>Contents/Info.plist</string>
</dict>
```

Do not enable these kexts alongside `T2TahoeFixup.kext` on a real T2 Mac:

- `SpoofVMM.kext`: superseded by `T2TahoeFixup`; loading both hooks the same sysctls.
- `RestrictEvents.kext` (for VMM spoofing): `T2TahoeFixup` handles selective `kern.hv_vmm_present` spoofing for installer and update daemons.
- `VirtualSMC.kext` or Hackintosh EC/SMC SSDTs: genuine T2 Macs run Apple's native SMC and T2 coprocessor.

If your Mac is one of the five dropped-Wi-Fi models (`BCM4355` or `BCM4377b`), add `T2WLANInjector.kext` and `T2WLANHashstore.kext` right after `T2TahoeFixup.kext` as described in [docs/WIFI.md](WIFI.md).

### 4.2 Booter Patch (Companion ARV Root-Hash Redirect)

`T2TahoeFixup` never bypasses `AppleImage4` trust evaluation. Because macOS Tahoe omits per-model `OS.dmg.root_hash.<model>ap.im4m` manifests for dropped T2 Macs, stock `boot.efi` fails root-hash lookup (`Err(0xE)`) and `apfs_vfsop_mount` panics with `Need authenticator (81)`.

Add this companion `Booter -> Patch` entry so `boot.efi` redirects its `SBGMFNS` lookup to `OS.dmg.root_hash.x86legacyap.im4m`, which `AppleImage4` validates natively under `AppleSecureBootPolicy == 0x00` (`No Security`):

```xml
<dict>
	<key>Arch</key>
	<string>x86_64</string>
	<key>Comment</key>
	<string>Redirect T2 ARV root-hash manifest to x86legacyap</string>
	<key>Count</key>
	<integer>1</integer>
	<key>Enabled</key>
	<true/>
	<key>Find</key>
	<data>TIny/1BISInHSIXAD4gAAAAASIM9AAAAAAAPhA==</data>
	<key>Identifier</key>
	<string>Apple</string>
	<key>Limit</key>
	<integer>0</integer>
	<key>Mask</key>
	<data>//////////////////8AAAAA////AAAAAP///w==</data>
	<key>Replace</key>
	<data>/EiLfCQgSLh4ODZsZWdhY0iruHlhcACrMf8PhA==</data>
	<key>ReplaceMask</key>
	<data></data>
	<key>Skip</key>
	<integer>0</integer>
</dict>
```

### 4.3 NVRAM Add and Delete

Configure Apple's boot NVRAM GUID (`7C436110-AB2A-4BBB-A880-FE41995C9F82`):

```xml
<key>Add</key>
<dict>
	<key>7C436110-AB2A-4BBB-A880-FE41995C9F82</key>
	<dict>
		<key>IAS_ENV_SKIP_ATTESTATION</key>
		<string>1</string>
		<key>boot-args</key>
		<string>-no_compat_check keepsyms=1</string>
		<key>csr-active-config</key>
		<data>AwgAAA==</data>
		<key>run-efi-updater</key>
		<string>No</string>
	</dict>
</dict>
<key>Delete</key>
<dict>
	<key>7C436110-AB2A-4BBB-A880-FE41995C9F82</key>
	<array>
		<string>BridgeOSHardwareModel</string>
		<string>boot-args</string>
		<string>csr-active-config</string>
	</array>
</dict>
```

Key notes for NVRAM:

- **`boot-args`:** `-no_compat_check keepsyms=1` is sufficient for steady-state use; `T2TahoeFixup` requires no kext-specific boot arguments by default. Avoid setting `debug=` without `DB_REBOOT_ALWAYS` (`0x100000`) when SIP allows untrusted kexts (halting on panic forces a hard power-off, which can wedge T2 `AppleKeyStore`), never set `aks-endpoint=0` on internal T2 ANS2 storage (breaks APFS volume key decryption), and omit `agdpmod=` when keeping authentic SMBIOS.
- **`IAS_ENV_SKIP_ATTESTATION = 1`** and **`run-efi-updater = No`:** Prevent macOS Tahoe installer attestation failures and the "29 minutes remaining" EFI-update error on dropped T2 Macs.
- **`csr-active-config` (`0x803` vs. `0x0`):**
  - `AwgAAA==` (`03080000` little-endian, `0x803`: `CSR_ALLOW_UNTRUSTED_KEXTS | CSR_ALLOW_UNRESTRICTED_FS | CSR_ALLOW_UNAUTHENTICATED_ROOT`) is needed when installing or updating macOS Tahoe so Stage 2 (`MSU: Starting prepare`) does not fail with `Error -81`.
  - `AAAAAA==` (`00000000`, `0x0`: SIP fully enabled) restores full `AppleCredentialManager` SEP trust (`Touch ID`, `Apple Pay`, and SEP Keychain ACLs) on a sealed Tahoe installation with no root patches. Switch back to `AwgAAA==` (`0x803`) temporarily before running a macOS Tahoe update if MSU requires it.
- **Never delete `94B73556-2197-4702-82A8-3E1337DAFBFB`:** Deleting or blocking the Apple Secure Boot GUID on a T2 Mac causes an immediate `panic: failed to read secure boot policy`.
- **Never write `BridgeOSHardwareModel` to NVRAM:** `4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14` is read-only on T2 UEFI, and `T2TahoeFixup` serves the target identity in memory without touching flash. Keeping `BridgeOSHardwareModel` in `NVRAM -> Delete -> 7C436110-...` scrubs stale keys left by older configs.

### 4.4 Required T2 OpenCore Invariants

Verify every setting below in `config.plist` before booting:

| Config Path | Required Value | Why |
|---|---|---|
| `Misc -> Security -> SecureBootModel` | `Disabled` | Real T2 `AppleImage4` reads `AppleSecureBootPolicy` directly; setting a model clobbers `HardwareModel`. |
| `Misc -> Security -> ApECID` | `0` | Prevents personalized APFS/Secure Boot mismatches under `No Security`. |
| `Misc -> Security -> DmgLoading` | `Any` | Required for loading unsigned or patched installer/recovery images via OpenCore. |
| `Kernel -> Quirks -> DisableIoMapper` | `false` | `SEPM`, `BCE`, `ADIO`, `ANS2`, and Broadcom PCIe Wi-Fi/BT set `IOPCIUseDeviceMapper = true` and require `AppleVTD`. |
| `Kernel -> Quirks -> DisableIoMapperMapping` | `false` | Patching `AppleVTD::addMemoryRange` breaks T2 `SEPM` DMA once the iGPU initializes, causing `AppleKeyStore` `sks timeout` panics. |
| `PlatformInfo -> UpdateSMBIOS` | `false` | Preserves authentic Mac SMBIOS and native `board-id` (`X86PlatformPlugin`, `AGPM`, `AppleGraphicsDevicePolicy`, `TopCaseV2`, `AppleMuxControl2`). |
| `PlatformInfo -> UpdateDataHub` | `false` | Keeps native Apple DataHub tables intact alongside `UpdateSMBIOS = false`. |
| `UEFI -> ProtocolOverrides -> DataHub` | `false` | OpenCore's replacement DataHub starts empty and omits `apple-coprocessor-version`, breaking T2 detection. |
| `NVRAM -> WriteFlash` | `false` (USB test) / `true` (internal) | Keep `false` on external test USB EFIs so internal NVRAM flash stays untouched. |
| `Misc -> Boot -> LauncherOption` | `Disabled` (USB test) | Avoids registering an external test USB OpenCore entry in Mac firmware boot variables. |

### 4.5 Optional Troubleshooting Boot Arguments

Normal boots need no `T2TahoeFixup` boot arguments. Only add flags from [Boot Arguments](../README.md#boot-arguments) when diagnosing a specific issue:

- `-t2dbg` (paired with the `Debug` kext): emit verbose `t2fixup` kernel logs.
- `-t2acmfallback`: opt in to software `AppleCredentialManager` fallback if a specific system cannot boot with native hardware SEP.
- `-t2spoofboard`: opt in to global `board-id` spoofing (disabled by default so native power management, GPU policy, and TopCase tables stay intact).
- `-t2off`: disable `T2TahoeFixup` completely without editing `Kernel -> Add`.

## 5. Validate, Unmount, and Boot

Check `config.plist` syntax before rebooting and unmount the EFI partition cleanly:

```sh
plutil -lint /Volumes/EFI/EFI/OC/config.plist
diskutil unmount /Volumes/EFI
```

If you have OpenCore's `ocvalidate` utility from the matching OpenCore release package, run `ocvalidate /Volumes/EFI/EFI/OC/config.plist` before unmounting as well.

Reboot, hold `Option` (`Alt`) at the chime/power-on, select **EFI Boot** for the drive containing your OpenCore EFI, and choose the macOS Tahoe installer or installed volume.

## 6. Post-Boot Verification

Once macOS Tahoe reaches the desktop, verify that `Lilu`, `T2TahoeFixup`, `AppleVTD`, and your APFS Sealed System Volume are healthy:

```sh
kmutil showloaded --list-only --bundle-identifier as.vit9696.Lilu
kmutil showloaded --list-only --bundle-identifier org.t2tahoefixup.T2TahoeFixup
ioreg -w0 -c AppleVTD | grep '<class AppleVTD,'
csrutil authenticated-root status
diskutil apfs list | grep -B 4 -A 4 'Snapshot Mount Point:[[:space:]]*/$'
```

Confirm:

- Both `as.vit9696.Lilu` and `org.t2tahoefixup.T2TahoeFixup` appear with the expected versions.
- `ioreg` returns `<class AppleVTD,` (confirming IOMMU/VT-d is active).
- `diskutil apfs list` shows `Snapshot Sealed: Yes` on the root `/` snapshot (never rely on `mount` alone for seal status).

For a complete read-only check of identity preservation, hardware SEP, NVRAM cleanliness, and process-scoped spoofing, run `Verify-T2TahoeFixup-Baseline.command` as described in [TESTING.md](../TESTING.md).

## 7. Common Install Issues

- **`Install macOS Tahoe.app` says "not compatible with this Mac" when opened in Sequoia or Sonoma:** Expected. `T2TahoeFixup.kext` has `MinKernel = 25.0.0` and does not load on Darwin 24 or earlier. Boot a macOS Tahoe USB installer through OpenCore (`EFI Boot`) instead.
- **Kernel panic at `apfs_vfsop_mount` with `Need authenticator (81)`:** Either Startup Security Utility is not set to **No Security**, or the `Redirect T2 ARV root-hash manifest to x86legacyap` `Booter -> Patch` entry is missing or disabled.
- **Immediate `panic: failed to read secure boot policy`:** Apple Secure Boot NVRAM GUID `94B73556-2197-4702-82A8-3E1337DAFBFB` was blocked or deleted in `config.plist`. Remove any `NVRAM -> Delete` or `Block` entries for that GUID.
- **Installer or Software Update fails at `MSU: Starting prepare` with `Error -81`:** `csr-active-config` does not include `0x800` (`CSR_ALLOW_UNAUTHENTICATED_ROOT`). Set `csr-active-config` to `AwgAAA==` (`0x803`) in `NVRAM -> Add` (and list `csr-active-config` under `NVRAM -> Delete`), reboot through OpenCore, and retry.
- **Installer errors near "29 minutes remaining":** Ensure `run-efi-updater` is set to `No` under `7C436110-AB2A-4BBB-A880-FE41995C9F82`.
- **`AppleKeyStore: sks timeout strike` panic:** Verify `DisableIoMapper = false` and `DisableIoMapperMapping = false`. If this occurred after a forced power-off, freeze, kernel panic, or empty battery, clear the wedged T2 Secure Enclave by booting native macOS Recovery (`Command+R`) and choosing **Apple menu -> Restart** (see [docs/KEXT_SWAP.md](KEXT_SWAP.md#recovering-from-applekeystore-sks-timeout-strike)).
- **No Wi-Fi on `MacBookAir8,1`, `MacBookAir8,2`, `MacBookAir9,1`, `MacBookPro15,4`, or `MacBookPro16,3`:** Tahoe removed PCI matching and firmware for `BCM4355` and `BCM4377b`. Follow [docs/WIFI.md](WIFI.md) to enable `T2WLANInjector.kext`, `T2WLANHashstore.kext`, and staged donor firmware under `/usr/local/share/firmware/wifi/`.
