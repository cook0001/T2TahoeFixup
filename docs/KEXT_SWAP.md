# Swapping and Updating Kexts

This guide covers replacing `T2TahoeFixup.kext` and its companion Wi-Fi kexts (`T2WLANInjector.kext`, `T2WLANHashstore.kext`) inside an existing BridgePatcher or OpenCore EFI without rebuilding the entire EFI.

Related guides:

- [Per-Model USB Test and Recovery EFIs](USB_EFI.md): boot an RC test or recovery OpenCore EFI directly from a FAT32 USB flash drive without editing your internal EFI partition.
- [Installing T2TahoeFixup](INSTALL.md): first-time OpenCore EFI setup, `config.plist` XML snippets, and T2 invariants.
- [SSV-Safe Wi-Fi Setup](WIFI.md): initial setup and donor firmware staging for dropped-Wi-Fi T2 models.
- [Hardware Testing Cycle & Baseline Protocol](../TESTING.md): RC test protocol and baseline verification.

## Before You Start

Follow three rules on every kext swap:

1. **Back up outside `EFI/OC/Kexts/`:** Copy your working `.kext` bundle to `~/Desktop` or an external USB drive. Never leave a renamed backup bundle (such as `T2TahoeFixup.kext.bak`) inside `EFI/OC/Kexts/`.
2. **Delete before copying (`rm -rf`, then `cp -R`):** Never drag a new `.kext` over an existing one in Finder. Finder can merge subdirectories, leave stale binaries behind, or create `._*` AppleDouble files.
3. **Confirm which EFI partition you boot from:** If you have both an internal SSD OpenCore EFI and an external USB OpenCore EFI, verify which `diskXs1` partition OpenCore actually loads from before replacing files.

No `config.plist` edits are needed when updating `T2TahoeFixup.kext` across `1.1.x` and `1.2.x` releases: `BundlePath` (`T2TahoeFixup.kext`), `PlistPath` (`Contents/Info.plist`), and `ExecutablePath` (`Contents/MacOS/T2TahoeFixup`) are unchanged.

## 1. Updating `T2TahoeFixup.kext` from a GitHub Release

### Step 1: Download, verify, and extract

Download `T2TahoeFixup-<version>-Release.zip` and `SHA256SUMS.txt` from [Releases](https://github.com/cook0001/T2TahoeFixup/releases/latest) (use `Debug` only when capturing `-t2dbg` logs):

```sh
cd ~/Downloads
grep 'T2TahoeFixup-.*-Release\.zip' SHA256SUMS.txt | shasum -a 256 -c -
rm -rf t2fixup-update && mkdir -p t2fixup-update
unzip -q T2TahoeFixup-<version>-Release.zip -d t2fixup-update
```

### Step 2: Identify and mount the active EFI partition

List disks and mount the `EFI` partition (`diskXs1`) that holds your active OpenCore EFI:

```sh
diskutil list
sudo diskutil mount /dev/diskXs1
mount | grep EFI
```

If another EFI partition is already mounted, macOS mounts the second one at `/Volumes/EFI 1`. Adjust `/Volumes/EFI` in the commands below if `mount | grep EFI` reports a different mount path. Confirm `/Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext` exists before proceeding.

### Step 3: Back up and replace the bundle

```sh
rm -rf ~/Desktop/T2TahoeFixup-backup.kext
cp -R /Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext ~/Desktop/T2TahoeFixup-backup.kext
rm -rf /Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext
cp -R ~/Downloads/t2fixup-update/T2TahoeFixup.kext /Volumes/EFI/EFI/OC/Kexts/
```

### Step 4: Verify the version on disk and unmount

```sh
plutil -extract CFBundleVersion raw /Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext/Contents/Info.plist
plutil -extract T2TahoeFixupBuild raw /Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext/Contents/Info.plist
diskutil unmount /Volumes/EFI
```

### Step 5: Reboot and confirm the loaded kext

Reboot through OpenCore and check the running version:

```sh
kmutil showloaded --list-only --bundle-identifier org.t2tahoefixup.T2TahoeFixup
```

## 2. Swapping Companion Wi-Fi Kexts

This applies only to the five dropped-Wi-Fi T2 models (`MacBookAir8,1`, `MacBookAir8,2`, `MacBookAir9,1`, `MacBookPro15,4`, `MacBookPro16,3`) whose EFI already enables `T2WLANInjector.kext` and `T2WLANHashstore.kext`. If you are adding them for the first time, follow [docs/WIFI.md](WIFI.md) instead so `config.plist` entries and `/usr/local/share/firmware/wifi/` donor files are set up as well.

Download `T2WLANInjector-<version>.zip`, `T2WLANHashstore-<version>-Release.zip`, and `SHA256SUMS.txt` from [Releases](https://github.com/cook0001/T2TahoeFixup/releases/latest), verify checksums, and extract:

```sh
cd ~/Downloads
grep 'T2WLAN.*\.zip' SHA256SUMS.txt | shasum -a 256 -c -
rm -rf t2wifi-update && mkdir -p t2wifi-update
unzip -q T2WLANInjector-<version>.zip -d t2wifi-update
unzip -q T2WLANHashstore-<version>-Release.zip -d t2wifi-update
```

With the active EFI mounted at `/Volumes/EFI`, back up both bundles outside `EFI/OC/Kexts/` and replace them cleanly:

```sh
rm -rf ~/Desktop/T2WLANInjector-backup.kext ~/Desktop/T2WLANHashstore-backup.kext
cp -R /Volumes/EFI/EFI/OC/Kexts/T2WLANInjector.kext ~/Desktop/T2WLANInjector-backup.kext
cp -R /Volumes/EFI/EFI/OC/Kexts/T2WLANHashstore.kext ~/Desktop/T2WLANHashstore-backup.kext

rm -rf /Volumes/EFI/EFI/OC/Kexts/T2WLANInjector.kext /Volumes/EFI/EFI/OC/Kexts/T2WLANHashstore.kext
cp -R ~/Downloads/t2wifi-update/T2WLANInjector.kext /Volumes/EFI/EFI/OC/Kexts/
cp -R ~/Downloads/t2wifi-update/T2WLANHashstore.kext /Volumes/EFI/EFI/OC/Kexts/

plutil -extract CFBundleVersion raw /Volumes/EFI/EFI/OC/Kexts/T2WLANInjector.kext/Contents/Info.plist
plutil -extract CFBundleVersion raw /Volumes/EFI/EFI/OC/Kexts/T2WLANHashstore.kext/Contents/Info.plist
diskutil unmount /Volumes/EFI
```

After rebooting through OpenCore, confirm `T2WLANHashstore` is loaded:

```sh
kmutil showloaded --list-only --bundle-identifier org.t2tahoefixup.T2WLANHashstore
```

`T2WLANInjector.kext` is codeless (no Mach-O executable), so it does not appear in `kmutil showloaded`; see [docs/WIFI.md](WIFI.md#5-verification) to check PCI matching and firmware loading in `ioreg`.

## 3. Testing RC Prereleases, CI/PR Artifacts, and `Debug` Builds

### Extracting RC vs. GitHub Actions CI/PR artifacts

- **Release candidates (`vX.Y.Z-rc.N`):** Download directly from [Releases](https://github.com/cook0001/T2TahoeFixup/releases) alongside `SHA256SUMS.txt`, verify checksums, and extract as in Section 1. Their `CFBundleVersion` uses `X.Y.Zfc<N>` (for example `1.2.1fc1`).
- **GitHub Actions PR/CI artifacts:** GitHub Actions wraps downloadable artifacts in an outer `.zip` archive. Unzip the outer artifact first, then unzip the inner `T2TahoeFixup-<ver>-pr<N>-<sha>-Release.zip` (or `-Debug.zip`) to get `T2TahoeFixup.kext`:

```sh
cd ~/Downloads
rm -rf t2fixup-ci && mkdir -p t2fixup-ci/outer t2fixup-ci/kext
unzip -q <downloaded-artifact>.zip -d t2fixup-ci/outer
unzip -q t2fixup-ci/outer/T2TahoeFixup-*-Debug.zip -d t2fixup-ci/kext
```

### Switching between `Release` and `Debug` (and toggling `-t2dbg`)

Use the `Debug` kext paired with `-t2dbg` in `boot-args` when testing a new RC or capturing failure logs (see [TESTING.md](../TESTING.md)). Switch back to `Release` and remove `-t2dbg` once testing is complete.

With your EFI partition mounted at `/Volumes/EFI`, inspect current `boot-args`:

```sh
/usr/libexec/PlistBuddy -c "Print :NVRAM:Add:7C436110-AB2A-4BBB-A880-FE41995C9F82:boot-args" \
  /Volumes/EFI/EFI/OC/config.plist
```

Add `-t2dbg` (preserving your existing flags, shown here with `-no_compat_check keepsyms=1`):

```sh
/usr/libexec/PlistBuddy -c 'Set :NVRAM:Add:7C436110-AB2A-4BBB-A880-FE41995C9F82:boot-args "-no_compat_check keepsyms=1 -t2dbg"' \
  /Volumes/EFI/EFI/OC/config.plist
plutil -lint /Volumes/EFI/EFI/OC/config.plist
```

To return to steady-state use, swap back to the `Release` kext bundle and remove `-t2dbg` with the same `PlistBuddy` command (or edit the `boot-args` string in [ProperTree](https://github.com/corpnewt/ProperTree); avoid OpenCore Configurator). Make sure `boot-args` is also listed under `NVRAM -> Delete -> 7C436110-AB2A-4BBB-A880-FE41995C9F82` so OpenCore replaces any previously cached `boot-args` value on reboot.

After booting the `Debug` kext with `-t2dbg`, confirm `t2fixup` diagnostic logs appear:

```sh
log show --last 10m --predicate 'eventMessage CONTAINS "t2fixup"'
```

## 4. Migrating from Legacy `1.0.x` or `SpoofVMM.kext`

If your OpenCore EFI still carries closed-source `T2TahoeFixup 1.0.x` (such as `1.0.26`) or the older `SpoofVMM.kext`, clean up these leftover items when swapping to `1.2.x`:

1. **Remove `SpoofVMM.kext`:** Delete `EFI/OC/Kexts/SpoofVMM.kext` and remove (or set `Enabled` to `false` on) its `Kernel -> Add` entry so it cannot hook the same sysctls as `T2TahoeFixup`.
2. **Remove the `1.0.26` `AppleImage4` kernel patch:** If your `config.plist` has a `Kernel -> Patch` entry targeting `org.t2tahoefixup.T2TahoeFixup` (`Disable broken AppleImage4 hooks in T2TahoeFixup 1.0.26`), disable or delete it.
3. **Verify `T2TahoeFixup.kext` in `Kernel -> Add`:** Confirm `Lilu.kext` (`1.7.2+`) appears before `T2TahoeFixup.kext`, `Arch` is `x86_64`, `MinKernel` is `25.0.0`, `ExecutablePath` is `Contents/MacOS/T2TahoeFixup`, and `PlistPath` is `Contents/Info.plist`.
4. **Scrub legacy NVRAM keys and boot-args:**
   - Remove legacy `SpoofVMM` boot-args (such as `-spoofvmmbid`) from `NVRAM -> Add -> 7C436110-AB2A-4BBB-A880-FE41995C9F82 -> boot-args`.
   - Remove `agdpmod=` if `PlatformInfo -> UpdateSMBIOS` is `false` (authentic SMBIOS uses native `AppleGraphicsDevicePolicy` tables).
   - Remove any `BridgeOSHardwareModel` entry from `NVRAM -> Add` and keep `BridgeOSHardwareModel` listed under `NVRAM -> Delete -> 7C436110-AB2A-4BBB-A880-FE41995C9F82`.
   - Confirm `94B73556-2197-4702-82A8-3E1337DAFBFB` is never listed under `NVRAM -> Delete` or `Block`.
5. **Confirm companion T2 settings:** Verify `Redirect T2 ARV root-hash manifest to x86legacyap` is enabled under `Booter -> Patch` and that `SecureBootModel = Disabled`, `DisableIoMapper = false`, and `DisableIoMapperMapping = false` (see [docs/INSTALL.md](INSTALL.md#42-booter-patch-companion-arv-root-hash-redirect)).
6. **Validate and unmount:** Run `plutil -lint /Volumes/EFI/EFI/OC/config.plist` before unmounting `/Volumes/EFI`.

## 5. Recovering an Unbootable Mac

If macOS Tahoe panics during boot (for example, `BORD: 13` / `ignite() returned 80` after installing Safari 27.2 on `T2TahoeFixup 1.1.8` or `1.1.7`, or a broken test build), you can either boot a [per-model USB Recovery EFI](USB_EFI.md) from a FAT32 USB flash drive to reach macOS immediately, or replace `T2TahoeFixup.kext` on your existing EFI without erasing your Mac.

### Option A: From a second macOS volume on the same Mac (Sequoia or Sonoma)

1. Restart and hold `Option` (`Alt`), then boot your stock macOS Sequoia or Sonoma volume directly (without OpenCore).
2. Follow [Section 1](#1-updating-t2tahoefixupkext-from-a-github-release) to mount the EFI partition holding OpenCore, replace `EFI/OC/Kexts/T2TahoeFixup.kext` with `v1.1.9` or newer (or your backup), verify `CFBundleVersion`, and unmount.
3. Reboot through OpenCore into macOS Tahoe.

### Option B: From another Mac (external USB/SSD OpenCore EFI)

1. Connect the external USB drive or SSD containing your OpenCore EFI to another Mac.
2. Follow [Section 1](#1-updating-t2tahoefixupkext-from-a-github-release) on that Mac, making sure you mount the external drive's `EFI` partition (`diskXs1`) rather than the host Mac's internal EFI.
3. Unmount `/Volumes/EFI`, reconnect the drive to your T2 Mac, and boot through OpenCore.

### Option C: From macOS Recovery Terminal (internal SSD EFI, no second volume)

1. On another computer, download and extract the known-good `T2TahoeFixup.kext` onto a FAT32, ExFAT, or APFS USB drive (for example at the root of the drive so it appears at `/Volumes/<USBName>/T2TahoeFixup.kext`). Alternatively, if Recovery has internet access, you can download and unzip it onto a mounted USB drive inside Recovery Terminal with `curl -fsSLO`.
2. Plug the USB drive into the T2 Mac, boot **native macOS Recovery** (`Command+R`, without OpenCore), and open **Utilities -> Terminal**.
3. Locate both your internal disk's `EFI` partition (`diskXs1`) and your USB volume name:

```sh
diskutil list
ls /Volumes
```

4. Mount the internal EFI partition (Recovery Terminal already runs as `root`, so omit `sudo`):

```sh
diskutil mount /dev/diskXs1
mount | grep EFI
```

5. Back up the failing bundle onto your USB drive, replace it cleanly, verify the version, and unmount:

```sh
cp -R /Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext "/Volumes/<USBName>/T2TahoeFixup-broken.kext"
rm -rf /Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext
cp -R "/Volumes/<USBName>/T2TahoeFixup.kext" /Volumes/EFI/EFI/OC/Kexts/
plutil -extract CFBundleVersion raw /Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext/Contents/Info.plist
diskutil unmount /Volumes/EFI
```

6. Quit Terminal, choose **Apple menu -> Restart**, hold `Option` (`Alt`), and boot macOS Tahoe through OpenCore.

## 6. Rolling Back to a Backup

If a new release or test build introduces a regression, restore your saved backup from `~/Desktop` (or your USB drive if running from Recovery Terminal):

```sh
sudo diskutil mount /dev/diskXs1
rm -rf /Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext
cp -R ~/Desktop/T2TahoeFixup-backup.kext /Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext
plutil -extract CFBundleVersion raw /Volumes/EFI/EFI/OC/Kexts/T2TahoeFixup.kext/Contents/Info.plist
diskutil unmount /Volumes/EFI
```

If you added `-t2dbg` while testing a `Debug` build, remove `-t2dbg` from `boot-args` before unmounting, then reboot through OpenCore.

## Recovering from `AppleKeyStore: sks timeout strike`

If a T2 Mac powers off uncleanly (forced power-off, freeze, kernel panic, or empty battery), the T2 Secure Enclave can stay wedged and the next Tahoe boot may panic with `AppleKeyStore: sks timeout strike`.

1. Boot **native macOS Recovery** (`Command+R`, without OpenCore).
2. Choose **Apple menu -> Restart** once Recovery finishes loading.
3. Boot macOS Tahoe normally through OpenCore.

You do **not** need to run `nvram -c` or reset NVRAM (`Option+Command+P+R`), so Wi-Fi, audio, and boot preferences remain intact ([BridgePatcher #1096](https://github.com/bridgepatcher/BridgePatcher/issues/1096)). OpenCore's own **Reset NVRAM** and **Shut Down** entries do **not** clear this wedged state. Only fall back to running `nvram -c` in Recovery Terminal if booting native Recovery and restarting does not clear the panic.

## Collecting Logs on Failure

If a swap or test build still fails to boot or causes regressions, collect a redacted diagnostic bundle with [PatchCraft Diagnostics](https://github.com/cook0001/PatchCraft-Diagnostics/releases/latest) (`--redact-identifiers`) from normal macOS or Recovery Terminal as documented in [TESTING.md](../TESTING.md#4-collect-redacted-diagnostics-recommended-on-any-failure-or-workaround).
