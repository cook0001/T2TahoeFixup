# SSV-Safe Wi-Fi Setup for Dropped T2 Models

macOS Tahoe (Darwin 25) removed Broadcom PCI matching and firmware for the `BCM4355` and `BCM4377b` Wi-Fi cards shipped in five dropped Intel T2 Macs. This guide explains how to restore native Wi-Fi on those models without modifying `/System` or breaking the APFS Sealed System Volume (SSV).

Related guides:

- [Installing T2TahoeFixup](INSTALL.md): base OpenCore EFI setup, `Lilu.kext`, `T2TahoeFixup.kext`, and T2 invariants.
- [Swapping and Updating Kexts](KEXT_SWAP.md): updating `T2WLANInjector.kext` and `T2WLANHashstore.kext` on an existing EFI.

## 1. Affected Models

| Model | Board ID / Bridge | Wi-Fi Chip | PCI Match | Firmware Subdir | Status |
|---|---|---|---|---|---|
| `MacBookAir8,1` | `Mac-827FAC58A8FDFA22` / `j140kap` | `BCM4355` | `pci14e4,43dc` | `C-4355__s-C1` | Hardware-verified (desktop boot & SSV-safe Wi-Fi) |
| `MacBookAir8,2` | `Mac-226CB3C6A851A671` / `j140aap` | `BCM4355` | `pci14e4,43dc` | `C-4355__s-C1` | Hardware-verified (Wi-Fi, BT coex, sleep/wake, sealed SSV) |
| `MacBookPro15,4` | `Mac-53FDB3D8DB8CA971` / `j213ap` | `BCM4377b` | `pci14e4,4488` | `C-4377__s-B3` | Hardware-verified (SSV-safe Wi-Fi + BT) |
| `MacBookPro16,3` | `Mac-E7203C0F68AA0004` / `j223ap` | `BCM4377b` | `pci14e4,4488` | `C-4377__s-B3` | Desktop boot verified (`16,3` Wi-Fi report pending) |
| `MacBookAir9,1` | `Mac-0CFF9C7C2B63DF8D` / `j230kap` | `BCM4377b` | `pci14e4,4488` | `C-4377__s-B3` | Hardware-verified (desktop boot & SSV-safe Wi-Fi) |

The other five dropped T2 models (`MacBookPro15,1`, `MacBookPro15,2`, `MacBookPro15,3`, `iMacPro1,1`, `Macmini8,1`) use `BCM4364` / `BCM4364B2`, which still ships natively in macOS Tahoe. Do not install `T2WLANInjector.kext`, `T2WLANHashstore.kext`, or donor firmware on those models.

## 2. How SSV-Safe Wi-Fi Loading Works

Three components cooperate so `/System` stays untouched and APFS SSV stays sealed:

1. **`T2WLANInjector.kext`:** Codeless `Info.plist` injector restoring `pci14e4,43dc` and `pci14e4,4488` matching on stock `AppleBCMWLANBusInterfacePCIeMac.kext` with `IOPCIUseDeviceMapper = true`.
2. **`T2WLANHashstore.kext`:** Clean-room `IOImageLoaderHashstore` subclass registering verified SHA-256 firmware digests for `com.apple.driver.AppleBCMWLANCore` across up to four non-overlapping personality sets, preserving Apple's firmware integrity checks without redistributing proprietary firmware binaries.
3. **`T2TahoeFixup.kext`:** Redirects read-only `wifiFirmwareLoader` lookups for `C-4355__*` and `C-4377__*` from `/usr/share/firmware/wifi/` to `/usr/local/share/firmware/wifi/` (permitted by Apple's stock `wifiFirmwareLoader` sandbox profile) and guards `AppleBCMWLANCoreMac` dynamic UCM Bluetooth-coexistence profile ioctls (`btc_profile` / `btc_profile_active`) with `kIOReturnUnsupported` so donor firmware does not trigger `BCME_BADLEN` watchdog resets.

## 3. Add Companion Wi-Fi Kexts to OpenCore

Complete [docs/INSTALL.md](INSTALL.md) first so `Lilu.kext`, `T2TahoeFixup.kext`, and `Kernel -> Quirks -> DisableIoMapper = false` are already in place. (Broadcom PCIe Wi-Fi requires `AppleVTD` / IOMMU via `IOPCIUseDeviceMapper = true`.)

### Step 1: Download, verify, and extract

Download `T2WLANInjector-<version>.zip`, `T2WLANHashstore-<version>-Release.zip`, and `SHA256SUMS.txt` from [Releases](https://github.com/cook0001/T2TahoeFixup/releases/latest):

```sh
cd ~/Downloads
grep 'T2WLAN.*\.zip' SHA256SUMS.txt | shasum -a 256 -c -
rm -rf t2wifi-install && mkdir -p t2wifi-install
unzip -q T2WLANInjector-<version>.zip -d t2wifi-install
unzip -q T2WLANHashstore-<version>-Release.zip -d t2wifi-install
```

### Step 2: Copy kexts into `EFI/OC/Kexts/`

Mount the EFI partition OpenCore boots from (`diskutil list`, then `sudo diskutil mount /dev/diskXs1`; check `mount | grep EFI` in case it mounted at `/Volumes/EFI 1`) and copy both bundles:

```sh
cp -R ~/Downloads/t2wifi-install/T2WLANInjector.kext /Volumes/EFI/EFI/OC/Kexts/
cp -R ~/Downloads/t2wifi-install/T2WLANHashstore.kext /Volumes/EFI/EFI/OC/Kexts/
```

### Step 3: Add `Kernel -> Add` entries to `EFI/OC/config.plist`

Place both entries after `Lilu.kext` and `T2TahoeFixup.kext` in `Kernel -> Add` using a plain-text XML editor or [ProperTree](https://github.com/corpnewt/ProperTree) (avoid OpenCore Configurator). Leave `ExecutablePath` empty for `T2WLANInjector.kext` (it is codeless), and set `MinKernel` to `25.0.0` on both so they remain unloaded when booting Sequoia or Sonoma:

```xml
<dict>
	<key>Arch</key>
	<string>x86_64</string>
	<key>BundlePath</key>
	<string>T2WLANInjector.kext</string>
	<key>Comment</key>
	<string>T2WLANInjector (SSV-safe dropped T2 Broadcom PCI matching)</string>
	<key>Enabled</key>
	<true/>
	<key>ExecutablePath</key>
	<string></string>
	<key>MaxKernel</key>
	<string></string>
	<key>MinKernel</key>
	<string>25.0.0</string>
	<key>PlistPath</key>
	<string>Contents/Info.plist</string>
</dict>
<dict>
	<key>Arch</key>
	<string>x86_64</string>
	<key>BundlePath</key>
	<string>T2WLANHashstore.kext</string>
	<key>Comment</key>
	<string>T2WLANHashstore (IOImageLoaderHashstore for dropped T2 Wi-Fi)</string>
	<key>Enabled</key>
	<true/>
	<key>ExecutablePath</key>
	<string>Contents/MacOS/T2WLANHashstore</string>
	<key>MaxKernel</key>
	<string></string>
	<key>MinKernel</key>
	<string>25.0.0</string>
	<key>PlistPath</key>
	<string>Contents/Info.plist</string>
</dict>
```

Validate `config.plist` and unmount the EFI partition:

```sh
plutil -lint /Volumes/EFI/EFI/OC/config.plist
diskutil unmount /Volumes/EFI
```

## 4. Stage Donor Wi-Fi Firmware

`T2TahoeFixup` never redistributes proprietary Apple/Broadcom firmware binaries. You must stage verified user-owned donor firmware into `/usr/local/share/firmware/wifi/<subdir>/`.

The prebuilt `T2WLANHashstore.kext` release includes SHA-256 manifests for:

- **`C-4355__s-C1` (`BCM4355`):**
  - macOS 12 Monterey (`9.30.464.0.32.5.67`, 35 files): [wifi/manifests/c-4355-s-c1.json](../wifi/manifests/c-4355-s-c1.json)
  - macOS 14 Sonoma (`9.30.503.0.32.5.87`; `14.6.1` `23G93`, `14.8.3` `23J220`, `14.8.9` `23J631`, 35 files): [wifi/manifests/c-4355-s-c1-sonoma-14.6.1.json](../wifi/manifests/c-4355-s-c1-sonoma-14.6.1.json)
- **`C-4377__s-B3` (`BCM4377b`):**
  - macOS 15 Sequoia `15.7.7` (`24G720`, 255 files covering `fiji`, `formosa`, and `tahiti`): [wifi/manifests/c-4377-s-b3.json](../wifi/manifests/c-4377-s-b3.json)

Choose one of the three staging paths below.

### Method A: Automated staging with BridgePatcher (Recommended)

[BridgePatcher](https://github.com/bridgepatcher/BridgePatcher) `4.0.0 beta 8` and newer automates fetching, extracting, verifying, and staging firmware onto the writable Data volume without touching `/System`:

1. Open BridgePatcher and select **Stage T2 Wi-Fi Firmware**.
2. Choose either:
   - **Fetch from Apple (~60 MB):** performs partial HTTP Range reads of only the required firmware slices from Apple's official update CDN and verifies every file's size and SHA-256 digest.
   - **Choose Installer...:** extracts and verifies the firmware from a local Apple macOS installer (`.app`, `.pkg`, `.dmg`) or pre-Tahoe volume.
3. Reboot through OpenCore into macOS Tahoe and verify Wi-Fi in [Section 5](#5-verification).

### Method B: Manual copy and verification from a local pre-Tahoe macOS volume

If you have a compatible Monterey, Sonoma, or Sequoia macOS volume mounted on the Mac, you can copy its chip directory directly and verify every SHA-256 digest against `wifi/manifests/*.json`.

Set `<ChipDir>` to `C-4355__s-C1` (for `BCM4355`) or `C-4377__s-B3` (for `BCM4377b`), and choose the right target root:

- **Running inside macOS Tahoe:** `/usr/local/share/firmware/wifi` (firmlinked to the writable Data volume).
- **Running from Sequoia or Sonoma targeting a mounted Tahoe volume:** `/Volumes/<TahoeName> - Data/usr/local/share/firmware/wifi`. Do **not** target `/Volumes/<TahoeName>` directly, because that mount is the read-only sealed System volume.

Copy the firmware directory with `-RL` so in-tree symlinks are materialized as regular files, and set clean ownership and permissions:

```sh
TARGET_WIFI="/usr/local/share/firmware/wifi"
DONOR_WIFI="/Volumes/<DonorVolume>/usr/share/firmware/wifi"
CHIP_DIR="<ChipDir>"

sudo mkdir -p "$TARGET_WIFI"
sudo rm -rf "$TARGET_WIFI/$CHIP_DIR"
sudo cp -RL "$DONOR_WIFI/$CHIP_DIR" "$TARGET_WIFI/"
sudo chown -R root:wheel "$TARGET_WIFI/$CHIP_DIR"
sudo chmod -R a+rX,go-w "$TARGET_WIFI/$CHIP_DIR"
```

Verify every file's SHA-256 against the matching JSON manifest using built-in macOS `awk` and `shasum` (no Xcode Command Line Tools required). Download the matching manifest JSON from this repository if you do not have a local checkout:

```sh
MANIFEST="wifi/manifests/c-4355-s-c1-sonoma-14.6.1.json"  # or c-4355-s-c1.json / c-4377-s-b3.json
awk -F'"' '/"relpath"/{p=$4} /"sha256"/{print $4 "  " p}' "$MANIFEST" \
  | (cd "$TARGET_WIFI" && shasum -a 256 -c -)
```

Every file should print `OK`. If `shasum` reports mismatches, your donor volume is from a different macOS build than the prebuilt manifest; either use Method A to fetch the verified revision from Apple, or build a custom `T2WLANHashstore.kext` with Method C.

### Method C (Advanced): Adding a custom donor OS revision

If your local Monterey, Sonoma, or Sequoia build ships different firmware digests than the prebuilt manifests, you can regenerate `wifi/T2WLANHashstore/hashstore_table.inc` locally and rebuild `T2WLANHashstore.kext`. This requires Xcode Command Line Tools (`clang++`, `python3`, `zip`) and a local checkout of `T2TahoeFixup`.

1. Export a pure SHA-256 JSON manifest from your donor macOS volume (no proprietary binaries are copied or committed):

```sh
python3 wifi/scripts/generate_hashstore_table.py \
  --firmware-dir "/Volumes/<DonorVolume>/usr/share/firmware/wifi" \
  --prefix C-4355__ \
  --json-manifest /tmp/custom-wifi-manifest.json
```

Use `--prefix C-4377__` for `BCM4377b` models.

2. Regenerate `wifi/T2WLANHashstore/hashstore_table.inc` by combining the repository's existing JSON manifests with your new manifest (`generate_hashstore_table.py` automatically packs conflicting path revisions across up to four non-overlapping `IOImageLoaderHashstore` personality sets):

```sh
python3 wifi/scripts/generate_hashstore_table.py \
  --from-json wifi/manifests/c-4355-s-c1.json \
  --from-json wifi/manifests/c-4355-s-c1-sonoma-14.6.1.json \
  --from-json wifi/manifests/c-4377-s-b3.json \
  --from-json /tmp/custom-wifi-manifest.json \
  --output wifi/T2WLANHashstore/hashstore_table.inc
```

3. Fetch build dependencies, build the Wi-Fi kexts, and verify the `IOImageLoaderHashstore` ABI:

```sh
make deps && make test-wifi
```

4. Install `build/wifi/T2WLANHashstore.kext` into `/Volumes/EFI/EFI/OC/Kexts/` following [docs/KEXT_SWAP.md](KEXT_SWAP.md#2-swapping-companion-wi-fi-kexts). Never commit proprietary firmware payloads (`.trx`, `.bin`, `.clmb`, `.nvram`, firmware `.txt`) to git.

## 5. Verification

Reboot through OpenCore into macOS Tahoe and verify the kexts, IOKit attachment, firmware load, and APFS SSV seal status:

```sh
kmutil showloaded --list-only --bundle-identifier org.t2tahoefixup.T2TahoeFixup
kmutil showloaded --list-only --bundle-identifier org.t2tahoefixup.T2WLANHashstore
ioreg -w0 -c AppleBCMWLANBusInterfacePCIe | grep -E '<class AppleBCMWLANBusInterfacePCIe,|IONameMatched'
ioreg -w0 -c T2WLANHashstore | grep '<class T2WLANHashstore,'
csrutil authenticated-root status
diskutil apfs list | grep -B 4 -A 4 'Snapshot Mount Point:[[:space:]]*/$'
```

Check `wifiFirmwareLoader` and `t2fixup` logs from the current boot:

```sh
log show --last 10m --predicate 'process == "wifiFirmwareLoader" OR eventMessage CONTAINS "T2WLAN" OR eventMessage CONTAINS "t2fixup"'
```

Confirm:

- `org.t2tahoefixup.T2TahoeFixup` and `org.t2tahoefixup.T2WLANHashstore` are loaded.
- `AppleBCMWLANBusInterfacePCIe` matches `pci14e4,43dc` or `pci14e4,4488` and `T2WLANHashstore` attaches under `IOImageLoader`.
- `diskutil apfs list` still reports `Snapshot Sealed: Yes` on `/`.
- Wi-Fi connects normally, Bluetooth works concurrently with Wi-Fi traffic, and the Mac reconnects after sleep/wake.

## 6. Troubleshooting

- **No Wi-Fi interface appears at all:** Confirm `T2WLANInjector.kext` is enabled in `Kernel -> Add` with `ExecutablePath` left empty (`<string></string>`), `MinKernel` set to `25.0.0`, and `Kernel -> Quirks -> DisableIoMapper = false` (`AppleVTD` must be attached).
- **PCI device matches, but firmware fails to load (`IOImageLoader` verification failure):**
  - Re-run the `shasum -a 256 -c` manifest check in [Method B](#method-b-manual-copy-and-verification-from-a-local-pre-tahoe-macos-volume).
  - Verify the files live under `/usr/local/share/firmware/wifi/<ChipDir>/` on the writable Data volume, are regular files (copied with `cp -RL`, no dangling symlinks), are owned by `root:wheel`, and are world-readable (`a+rX`).
  - Verify `T2TahoeFixup.kext` is active (not disabled with `-t2off`, `-t2tahoedormant`, or `-t2novfs`), otherwise `wifiFirmwareLoader` lookups are not redirected from `/usr/share/firmware/wifi/`.
  - If your donor firmware comes from a different macOS build than the bundled manifests, switch to a verified revision via Method A or rebuild `T2WLANHashstore.kext` via Method C.
- **Wi-Fi resets or drops when Bluetooth is active (`BCME_BADLEN`):** `T2TahoeFixup` guards `AppleBCMWLANCoreMac` `btc_profile` ioctls automatically on these five models. Confirm `-t2nobtcoexfix` is **not** set in `boot-args`.
- **Updating Wi-Fi kexts on a new release:** Follow [docs/KEXT_SWAP.md](KEXT_SWAP.md#2-swapping-companion-wi-fi-kexts).
