# UniXNU socrates

[中文](README.zh-CN.md)

Redmi K60 Pro (`socrates`, Snapdragon 8 Gen 2) device port for [UniXNU](https://github.com/UniXNU/UniXNU), based on [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common).

Target OS is **iOS 27.0.1 (`24A446`)**, with 16 KiB CPU pages and 4 KiB GPU SMMU pages.

## Status (iOS 27.0.1)

Hardware observations below come from local development builds. The public source snapshot has passed configuration and packaging preflight. A full build and hardware retest are pending.

| Feature | Status | Details |
| --- | --- | --- |
| Boot | ✅ Tested | Reached the iOS Home Screen on the device. |
| GPU | ✅ Tested | Wallpaper, Liquid Glass, dynamic GPU/DDR/LLCC DVFS, 5 MB LLCC CPU slice, CA frame prime routing, L3 fast-raise, zero-copy scanout (96%–98%), and UBWC 4.0 (99.92%, 0 errors) are verified on device. Multi-layer DPU composition remains single-layer. |
| Internal display | ✅ Tested | M11 OLED 120 Hz refresh with DSI idle-valley polling, perceptual Gamma 2.0 manual/auto ramps, and wake restore. |
| Storage | ✅ Tested | Native UFS root booted. Experimental parallel reads are disabled by default and await hardware testing. |
| Touch | ✅ Tested | Goodix touchscreen. |
| USB-C | ✅ Tested | USB 2.0 device connection to a Mac. Reconnection from the public build and USB host mode remain unverified. |
| Wi-Fi | ✅ Tested | Manual connection and automatic reconnection to a saved Wi-Fi network after reboot worked on the test device. |
| Bluetooth | ✅ Tested | Bluetooth works on the development build. |
| Audio and microphone | ✅ Tested | Speaker playback and microphone recording work. |
| Rotation, proximity and Raise to Wake | ✅ Tested | Screen rotation, blanking during earpiece calls and pickup wake worked on development builds. |
| [CoreMotion](BUILDING.md#运动传感器) | ✅ Tested | Accelerometer, gyroscope, magnetometer and device motion callbacks work. Compass can show the native calibration prompt on cold start. Recalibrate as needed after reboot. |
| Haptics | ✅ Tested | Long-pressing Home Screen icons and toggling Settings switches produce haptic feedback. |
| Ambient light | ✅ Tested | Auto-brightness combines front and rear sensor readings. With auto-brightness turned off in Settings, the display returns to the last manual brightness level after reboot. See [per-device inputs and UI integration](BUILDING.md#环境光和自动亮度). |
| Cellular | ✅ Tested | Dual-SIM 5G/4G registration, IPA v5.5 mobile data, SMS, and call audio (earpiece, speakerphone toggle, microphone, post-call recording, DTMF keypad tones) work on development builds. SIM 1 VoNR, VoLTE (pure 4G call + data), volatile 5G/4G switching, and 4G signal bars are verified on device. Baseband reports SMS-over-IMS ready; SIM 2 IMS and calls remain untested. |
| Standby power | 🟡 Partial | iOS S3 deep sleep (`platform-sleep=1`) works: ADSP/AOP IPCC wakes are masked so only the modem, power key, mobile data and Wi-Fi wake the SoC (single sleeps of 70 s+ measured). Overnight drain is being re-measured. |
| Hardware video decode | ✅ Tested | Qualcomm Iris VPU (`QcomIris`) with `VideoToolbox` sandbox grant works on device: Safari web H.264 hardware decode plays smoothly with zero dropped frames (`451/452` frames, `dropped=0`) and native H.264 / HEVC (`hvc1`) / VP9 / AV1 capability reporting. |
| Thermal | ✅ Tested | PMK8550 ADC5 10-channel board thermistors (`xo_therm`, `skin_mc`), `xo-therm` 78/80 °C hysteresis, and DDR `mem_tsens` throttling policy are active on device. |

## Build

> The automated packaging workflow is still pending.

- Device profile and build entry point are [board.toml](board.toml) and [scripts/package.sh](scripts/package.sh). Use the full OS profile `ios-27.0.1-24A446` when specifying a target.
- Firmware source is [uefi-socrates](https://github.com/huoxk/uefi-socrates), pinned for this snapshot to [`f4c67d3`](https://github.com/huoxk/uefi-socrates/tree/f4c67d3fe15f61e00888e546769baff7b56d90a3). Its [build guide](https://github.com/huoxk/uefi-socrates/blob/f4c67d3fe15f61e00888e546769baff7b56d90a3/Building.md) lists the three local inputs. Pass the checkout path with `--uefi` or `UNIXNU_UEFI`.
- See the [build notes (中文)](BUILDING.md) for dependency revisions, local inputs, offline preflight, and the UFS patch. The GitHub Actions package workflow currently runs preflight.

## Porting record

[porting.toml](porting.toml) records component scope, evidence, and remaining validation. The [UniXNU device catalog](https://unixnu.com/devices/) generates device pages from these records.

## License

See [LICENSE](LICENSE) and the notices in individual files and submodules.
