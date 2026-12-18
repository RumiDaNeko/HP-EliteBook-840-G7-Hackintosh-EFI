# HP EliteBook 840 G7 — OpenCore EFI (macOS Tahoe 26.7.4)

OpenCore **1.0.8** EFI for **HP EliteBook 840 G7** (Comet Lake-U) running **macOS Tahoe 26.7.4 (Build `25G429`)** with full Modern Standby Deep Idle sleep, fast ~2.2s wake, Intel AX201 Wi-Fi/AWDL/Continuity, Apple Watch Auto Unlock, and external HDMI output.

> **Important:** SMBIOS identifiers (`MLB`, `ROM`, `SystemSerialNumber`, `SystemUUID`) in `EFI/OC/config.plist` are **redacted**. Generate your own `MacBookPro16,2` values with [GenSMBIOS](https://github.com/corpnewt/GenSMBIOS) before booting.

## Hardware Specifications

| Component | Model |
| :--- | :--- |
| **Laptop** | HP EliteBook 840 G7 |
| **CPU** | Intel Core i7-10510U (Comet Lake-U 4C/8T, CPUID `0x8E`) |
| **iGPU** | Intel UHD Graphics 620 (`8086:9B41`, spoofed `3E9B`, `AAPL,ig-platform-id = 0x3EA50009`) |
| **Wi-Fi / BT** | Intel Wi-Fi 6 AX201 CNVi (`8086:02F0`) + Bluetooth 5 (`8087:0026`) |
| **Audio** | Realtek ALC285 (`layout-id = 21`) + Intel SST 4-mic DMIC (`TGLDmic.kext`) |
| **Input** | Synaptics I2C-HID Touchpad + PointStyk TrackPoint (`SYNA30B3`, `06cb:ce08`) + PS/2 Keyboard |
| **Storage** | SK hynix BC511 NVMe |
| **SMBIOS** | `MacBookPro16,2` |

## What Works

- **Graphics & Display:** Full QE/CI hardware acceleration, backlight + brightness keys, external HDMI monitor hotplug & wake (`igfxonln=1`).
- **Real Deep Idle Sleep (`S0ixStandby v0.10.9`):**
  - `IOPMDeepIdleSupported = Yes`, `PC10 = 96–99%`, `CC7 = 99%`, `XHCI`/`HDA`/`LPSS` gated.
  - Fast **~2.2 s wake** (blocked broken HP Titan Ridge `AppleThunderboltNHI` which caused 19 s wake stalls; both USB-C 3.1 ports remain working after sleep).
  - Lid-close sleep & automatic lid-open wake (`SSDT-LIDWAKE.aml`), plus PS/2 keyboard wake (`DeepIdleInputWake.kext`).
  - Patched `S0ixStandby.kext/Contents/Info.plist` with `"cpu-8e"` Cannon Point PMC map for 4-core Comet Lake-U blocker telemetry.
- **Intel AX201 Wi-Fi, Bluetooth & Apple Continuity:**
  - Custom [rumi-s-ForbiddenItlwm](https://github.com/RumiDaNeko/rumi-s-ForbiddenItlwm/tree/tahoe-25G429-all) build (`tahoe-25G429-all`) + `BTLEAdvFixup.kext` patched for macOS `25G429`.
  - **AirDrop, Universal Clipboard, Handoff, Instant Hotspot, Continuity Camera (60 fps)**, and fast **Apple Watch Auto Unlock** (including after Deep Idle sleep via `-itlawdlunassoc` + `-itlwmlidwake` + instant RSSI ranging gate).
- **Audio & Mic:** Speakers, headphone jack (`SimpleHDA` + `AppleALC`), and internal Intel DMIC array (`TGLDmic`).
- **Touchpad & TrackPoint:** Multi-touch gestures (`VoodooI2C` + `VoodooI2CHID`), plus optional TrackPoint + Touchpad cross-drag daemon in `Extras/PointStyk/pointstykd.c`.
- **USB:** Custom 15-port map (`USBToolBox` + `UTBMap`) exposing internal Intel Bluetooth on `HS10`.
- **Battery & Sensors:** Accurate battery percentage (`SMCBatteryManager` + `ECEnabler`) and ambient light sensor (`SMCLightSensor`).

## Known Limitations

- **Thunderbolt 3 PCIe tunneling:** Disabled via `AppleThunderboltNHI` block to eliminate 19 s sleep/wake hangs; USB-C 3.1 data/charging/DP-Alt ports continue working.
- **Fingerprint reader & TPM:** Not supported on macOS — disable both in HP BIOS (`F10`) for lower idle power and cleaner sleep.
- **AC DarkWakes:** On AC power at 100% battery, EC GPE `0x6E` (`SSDT-LIDWAKE.aml`) may occasionally trigger a brief DarkWake. On battery, clamshell sleep has 0 DarkWakes. Disable `SSDT-LIDWAKE.aml` if you prefer power-button/keyboard wake only.

## Recommended HP BIOS (`F10`) Settings

- **Disable:** Secure Boot, TPM Device, Fingerprint Device, Fast Boot, Wake on LAN, Wake on USB.
- **Enable:** UEFI Native (without CSM), Video Memory Size `64 MB` (or higher), Hyper-Threading, Virtualization Technology (if needed).

## Setup Instructions

1. Copy the `EFI/` folder to your EFI System Partition (ESP).
2. Open `EFI/OC/config.plist` and replace the redacted `PlatformInfo -> Generic` placeholders (`MLB`, `ROM`, `SystemSerialNumber`, `SystemUUID`) with freshly generated `MacBookPro16,2` values from GenSMBIOS.
3. Keep `boot-args` under **255 bytes** (XNU `BOOT_LINE_LENGTH` limit; current length is **233 bytes**).
4. Recommended `pmset` for Deep Idle without hibernation image:
   ```bash
   sudo pmset -a hibernatemode 0 standby 0 autopoweroff 0 powernap 0 proximitywake 0 tcpkeepalive 0
   ```

## Extras

- **`Extras/PointStyk/pointstykd.c`**: Userland HID + `CGEventTap` helper that enables HP EliteBook PointStyk TrackPoint movement, middle-button scrolling, and smooth window dragging when holding TrackPoint buttons while dragging on the Touchpad.
- **`Extras/KeyBindings/DefaultKeyBinding.dict`**: Copies to `~/Library/KeyBindings/` to make `Home`, `End`, `Page Up`, and `Page Down` behave like Windows/Linux.

## Credits

- [Acidanthera](https://github.com/acidanthera) (OpenCore, Lilu, VirtualSMC, WhateverGreen, AppleALC, VoodooPS2, etc.)
- [retropineaple/ForbiddenItlwm](https://github.com/retropineaple/ForbiddenItlwm) & [RumiDaNeko/rumi-s-ForbiddenItlwm](https://github.com/RumiDaNeko/rumi-s-ForbiddenItlwm)
- [labrouss/S0ixStandby](https://github.com/labrouss/S0ixStandby) & `DeepIdleInputWake`
- [VoodooI2C](https://github.com/VoodooI2C/VoodooI2C), [USBToolBox](https://github.com/USBToolBox/kext), `SimpleHDA`, `TGLDmic`
