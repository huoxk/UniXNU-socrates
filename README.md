# UniXNU socrates

[中文](README.zh-CN.md)

Redmi K60 Pro (`socrates`, Snapdragon 8 Gen 2) device port for [UniXNU](https://github.com/UniXNU/UniXNU), based on [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common).

Target OS is **iOS 27.0.1 (`24A446`)**, with 16 KiB CPU pages and 4 KiB GPU SMMU pages.

## Status (iOS 27.0.1)

Hardware observations below come from local development builds. The public source snapshot has passed configuration and packaging preflight. A full build and hardware retest are pending.

| Feature | Status | Details |
| --- | --- | --- |
| Boot | ✅ Tested | Reached the iOS Home Screen on the device. |
| GPU | 🟡 Partial | Wallpaper and Liquid Glass rendered. Some animations still stutter. DPU direct scanout is disabled in the public configuration. |
| Internal display | ✅ Tested | M11 OLED backlight, brightness control after display wake, and 120 Hz refresh. |
| Storage | ✅ Tested | Native UFS root booted. Experimental parallel reads are disabled by default and await hardware testing. |
| Touch | ✅ Tested | Goodix touchscreen. |
| USB-C | ✅ Tested | USB 2.0 device connection to a Mac. Reconnection from the public build and USB host mode remain unverified. |
| Wi-Fi | 🟡 Partial | Manual association works. Automatic reconnect remains unresolved. |
| Bluetooth | ✅ Tested | Bluetooth works on the development build. |
| Audio and microphone | ✅ Tested | Speaker playback and microphone recording on E16G. |
| Haptics | 🟡 Partial | The shutdown menu vibrates. Home Screen long presses and ordinary switches did not produce perceptible feedback. |
| Ambient light | 🧪 Pending | Hardware validation is pending. |
| Cellular | 🟡 Partial | Dual-SIM 5G/4G registration, signal bars, and IPA v5.5 mobile data browsing work on the development build (E16NX–E16NY). SMS, IMS, and voice calls remain in development. |
| Hardware video decode | 🚧 In development | The Socrates VPU firmware input has not been pinned. |

## Build

- Device profile and build entry point are [board.toml](board.toml) and [scripts/package.sh](scripts/package.sh). Use the full OS profile `ios-27.0.1-24A446` when specifying a target.
- Firmware source is [uefi-socrates](https://github.com/huoxk/uefi-socrates), pinned for this snapshot to [`f4c67d3`](https://github.com/huoxk/uefi-socrates/tree/f4c67d3fe15f61e00888e546769baff7b56d90a3). Its [build guide](https://github.com/huoxk/uefi-socrates/blob/f4c67d3fe15f61e00888e546769baff7b56d90a3/Building.md) lists the three local inputs. Pass the checkout path with `--uefi` or `UNIXNU_UEFI`.
- See the [build notes (中文)](BUILDING.md) for dependency revisions, local inputs, offline preflight, and the UFS patch. The GitHub Actions package workflow currently runs preflight.

## Porting record

[porting.toml](porting.toml) records component scope, evidence, and remaining validation. The [UniXNU device catalog](https://unixnu.com/devices/) generates device pages from these records.

## License

See [LICENSE](LICENSE) and the notices in individual files and submodules.
