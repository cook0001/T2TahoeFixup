# Per-Model USB Test and Recovery EFIs

Each `T2TahoeFixup` release and release candidate publishes ready-to-copy OpenCore USB EFI archives for all 10 dropped Intel T2 Mac models, built in CI by `scripts/build_t2_usb_efis.py`, validated with OpenCore `ocvalidate`, listed in `SHA256SUMS.txt`, and attested with GitHub build provenance.

Use these archives to test an RC build or recover an **existing** macOS Tahoe installation from a FAT32 USB flash drive without modifying your internal EFI partition or persistent SPI NVRAM.

## Safety Boundaries

- **Existing macOS Tahoe installs only:** Do not use a pre-built USB EFI for a first-time macOS Tahoe installation without first verifying that `bridgeOS` firmware is up to date (`>= 22P`) and that Startup Security Utility in native macOS Recovery (`Command+R`) is set to **No Security** with **Allow booting from external or removable media** enabled. For automated first-time setup and pre-flight verification, use [BridgePatcher](https://github.com/bridgepatcher/BridgePatcher).
- **Dropped Intel T2 Macs only:** Pre-built EFIs are never published for non-T2 Macs or natively supported 2019–2020 T2 Macs (`MacBookPro16,1`, `MacBookPro16,2`, `MacBookPro16,4`, `iMac20,1`, `iMac20,2`, `MacPro7,1`).
- **USB-isolated configuration:** Every archive sets `NVRAM -> WriteFlash = false` and `Misc -> Boot -> LauncherOption = Disabled`, keeping internal flash NVRAM and Mac firmware boot entries untouched.
- **Authentic SMBIOS pass-through:** Every archive sets `PlatformInfo -> UpdateSMBIOS = false` and `Automatic = false` with empty serial, MLB, ROM, and UUID fields so your Mac keeps its factory identity, power management, graphics policies, and hardware SEP intact.

## Supported Models and Profiles

GitHub Releases rewrites commas in asset filenames to dots, so archive filenames use dots in the model identifier (for example `MacBookPro15.1` for `MacBookPro15,1`).

RC prereleases (`vX.Y.Z-rc.N`) package the `Debug` build of `T2TahoeFixup.kext` with `-t2dbg` in `boot-args` (`...-Debug.zip`). Stable releases (`vX.Y.Z`) package the `Release` build without `-t2dbg` (`...-Release.zip`).

| Model | Archive Filename Pattern | Extra Model-Specific Components |
| --- | --- | --- |
| `iMacPro1,1` | `T2TahoeFixup-<ver>-USB-EFI-iMacPro1.1-<Variant>.zip` | 5K dual-DisplayPort `diags.efi` (`boot.efi` + `Product.efi`) chainloader |
| `MacBookAir8,1` | `T2TahoeFixup-<ver>-USB-EFI-MacBookAir8.1-<Variant>.zip` | `T2WLANInjector.kext`, `T2WLANHashstore.kext`, `ProvideCurrentCpuInfo=true` |
| `MacBookAir8,2` | `T2TahoeFixup-<ver>-USB-EFI-MacBookAir8.2-<Variant>.zip` | `T2WLANInjector.kext`, `T2WLANHashstore.kext`, `ProvideCurrentCpuInfo=true` |
| `MacBookAir9,1` | `T2TahoeFixup-<ver>-USB-EFI-MacBookAir9.1-<Variant>.zip` | `T2WLANInjector.kext`, `T2WLANHashstore.kext` |
| `MacBookPro15,1` | `T2TahoeFixup-<ver>-USB-EFI-MacBookPro15.1-<Variant>.zip` | Standard T2 profile |
| `MacBookPro15,2` | `T2TahoeFixup-<ver>-USB-EFI-MacBookPro15.2-<Variant>.zip` | Standard T2 profile |
| `MacBookPro15,3` | `T2TahoeFixup-<ver>-USB-EFI-MacBookPro15.3-<Variant>.zip` | Standard T2 profile |
| `MacBookPro15,4` | `T2TahoeFixup-<ver>-USB-EFI-MacBookPro15.4-<Variant>.zip` | `T2WLANInjector.kext`, `T2WLANHashstore.kext` |
| `MacBookPro16,3` | `T2TahoeFixup-<ver>-USB-EFI-MacBookPro16.3-<Variant>.zip` | `T2WLANInjector.kext`, `T2WLANHashstore.kext` |
| `Macmini8,1` | `T2TahoeFixup-<ver>-USB-EFI-Macmini8.1-<Variant>.zip` | Standard T2 profile |

Every archive includes OpenCore `1.0.9`, `Lilu.kext`, `T2TahoeFixup.kext` (`MinKernel 25.0.0`), `EFICheckDisabler.kext`, `apfs_aligned.efi`, `OpenRuntime.efi`, `OpenCanopy.efi`, `OpenLinuxBoot.efi`, `ResetNvramEntry.efi`, the companion ARV root-hash `Booter -> Patch`, and clean-room `BridgeVersion.bin` (`15.16.0.0`) next to each staged EFI entry binary.

Dropped-Wi-Fi models (`MacBookAir8,1`, `MacBookAir8,2`, `MacBookAir9,1`, `MacBookPro15,4`, `MacBookPro16,3`) still require staged donor firmware blobs in `/usr/local/share/firmware/wifi/` on the macOS volume; see [docs/WIFI.md](WIFI.md).

## 1. Download and Verify

Replace `<TAG>`, `<VERSION>`, `<Model>`, and `<Variant>` (`Debug` for RCs, `Release` for stable releases), for example `v1.2.2-rc.1`, `1.2.2`, `MacBookPro15.1`, `Debug`:

```sh
cd ~/Downloads
curl -fsSLO https://github.com/cook0001/T2TahoeFixup/releases/download/<TAG>/T2TahoeFixup-<VERSION>-USB-EFI-<Model>-<Variant>.zip
curl -fsSLO https://github.com/cook0001/T2TahoeFixup/releases/download/<TAG>/SHA256SUMS.txt
grep "T2TahoeFixup-<VERSION>-USB-EFI-<Model>-<Variant>.zip" SHA256SUMS.txt | shasum -a 256 -c -
```

## 2. Copy to a FAT32 USB Flash Drive

1. Format a USB flash drive in Disk Utility as **MS-DOS (FAT)** with **GUID Partition Map** (for example named `T2EFI`).
2. Extract the downloaded ZIP archive. It unpacks into a single folder named `T2TahoeFixup-USB-EFI-<Model>/`.
3. Copy the boot folders directly to the root of the USB drive (or onto the USB drive's EFI partition):
   - **All models except `iMacPro1,1`:** copy `EFI` and `System` to the root of the USB drive.
   - **`iMacPro1,1`:** copy `EFI`, `System`, `boot.efi`, and `BridgeVersion.bin` to the root of the USB drive so the 5K dual-DisplayPort chainloader runs.
4. Eject the USB drive cleanly.

If copying from Terminal onto a USB drive mounted at `/Volumes/T2EFI`:

```sh
rm -rf /Volumes/T2EFI/EFI /Volumes/T2EFI/System /Volumes/T2EFI/boot.efi /Volumes/T2EFI/BridgeVersion.bin
cp -R ~/Downloads/T2TahoeFixup-USB-EFI-<Model>/EFI /Volumes/T2EFI/
cp -R ~/Downloads/T2TahoeFixup-USB-EFI-<Model>/System /Volumes/T2EFI/
```

On `iMacPro1,1`, also copy the root chainloader files:

```sh
cp ~/Downloads/T2TahoeFixup-USB-EFI-iMacPro1.1/boot.efi /Volumes/T2EFI/
cp ~/Downloads/T2TahoeFixup-USB-EFI-iMacPro1.1/BridgeVersion.bin /Volumes/T2EFI/
```

## 3. Boot and Verify

1. Plug the USB drive into the target T2 Mac, power on while holding `Option` (`Alt`), and select **EFI Boot** for the USB drive.
2. Select your macOS Tahoe volume in the OpenCore boot picker.
3. After reaching the desktop, run `Verify-T2TahoeFixup-Baseline.command` per [TESTING.md](../TESTING.md#2-run-the-on-machine-baseline-script) and submit a [Hardware Test Report](https://github.com/cook0001/T2TahoeFixup/issues/new?template=hardware_test_report.yml).

To return to your normal setup, shut down or restart, remove the USB drive, and boot your internal EFI normally.

## 4. Recovering from an Unclean Shutdown (`sks timeout strike`)

If a test build panics or the Mac powers off uncleanly and the next boot panics with `AppleKeyStore: sks timeout strike`:

1. Boot **native macOS Recovery** (`Command+R`, without OpenCore).
2. Choose **Apple menu -> Restart** once Recovery finishes loading (do not run `nvram -c`).
3. Hold `Option` (`Alt`) and boot macOS Tahoe through your working OpenCore EFI.

See [docs/KEXT_SWAP.md](KEXT_SWAP.md#5-recovering-an-unbootable-mac) if you also need to replace a broken kext on your internal EFI partition.
