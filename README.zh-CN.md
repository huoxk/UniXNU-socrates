# UniXNU socrates

[English](README.md)

Redmi K60 Pro（`socrates`，骁龙 8 Gen 2）的 [UniXNU](https://github.com/UniXNU/UniXNU) 设备移植，基于 [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common)。

目标系统为 **iOS 27.0.1（`24A446`）**，采用 16 KiB CPU 页和 4 KiB GPU SMMU 页。

## 支持情况（iOS 27.0.1）

表中的实机结果来自本地开发版。公开源码已通过配置与打包预检，完整构建和实机复测待完成。

| 功能 | 状态 | 详情 |
| --- | --- | --- |
| 启动 | ✅ 已实测 | 已进入 iOS 主屏幕。 |
| GPU | ✅ 已实测 | 支持壁纸与液态玻璃；实机已验证 GPU/DDR/LLCC 动态调频、5 MB LLCC CPU 切片、CA 应用帧直上超大核、L3 同步抬频、零拷贝直出（96%–98%）及 UBWC 4.0（99.92%，0 错误）。DPU 多层合成目前仍为单层。 |
| 内屏 | ✅ 已实测 | M11 OLED 120 Hz 刷新、DSI 空闲窗口轮询、人眼感知 Gamma 2.0 手动/自动平滑调光及唤醒恢复。 |
| 存储 | ✅ 已实测 | 原生 UFS 根卷可启动。并行读取默认关闭，待实机验证。 |
| 触控 | ✅ 已实测 | Goodix 触屏。 |
| USB-C | ✅ 已实测 | USB 2.0 设备模式可连接 Mac。公开构建的拔插重连和 USB 主机模式待验证。 |
| Wi-Fi | ✅ 已实测 | 支持手动连接，实测重启后可自动重连已保存的 Wi-Fi 网络。 |
| 蓝牙 | ✅ 已实测 | 日常开发版蓝牙可用。 |
| 音频与麦克风 | ✅ 已实测 | 支持扬声器播放和麦克风录音。 |
| 旋转、距离感应与抬起唤醒 | ✅ 已实测 | 开发版可自动旋转、听筒通话遮挡熄屏、移开亮屏和抬起唤醒。 |
| [CoreMotion](BUILDING.md#运动传感器) | ✅ 已实测 | 支持加速度、角速度、磁场和融合姿态回调。系统指南针可在冷启动时显示原生校准提示，重启后按需重新校准。 |
| 振动 | ✅ 已实测 | 长按主屏幕图标和切换设置开关时有触感反馈。 |
| 环境光 | ✅ 已实测 | 自动亮度结合前后光感读数，支持在系统设置中开关。关闭自动亮度后，重启可恢复上次手动设定的实际背光亮度。构建时需准备[本机配置和界面组件](BUILDING.md#环境光和自动亮度)。 |
| 蜂窝网络 | ✅ 已实测 | 已实测双卡 5G/4G 注册、IPA v5.5 移动数据上网、短信与通话音频（听筒、免提切换、麦克风、挂断后录音、通话按键音 DTMF）。SIM 1 已实测 VoNR、VoLTE（纯 4G 通话同时上网）、纯内存态 5G/4G 切换与 4G 信号格显示；基带上层确认支持 SMS-over-IMS，SIM 2 的 IMS 与通话待验证。 |
| 待机功耗 | 🟡 部分可用 | iOS S3 深度休眠（`platform-sleep=1`）已可用：休眠期间屏蔽 ADSP/AOP 的 IPCC 唤醒，仅基带、电源键、移动数据和 Wi-Fi 可唤醒（实测单次连续休眠 70 秒以上）。过夜掉电待复测。 |
| 硬件视频解码 | ✅ 已实测 | Qualcomm Iris VPU（`QcomIris`）与 `VideoToolbox` 沙盒放行已实机验证：Safari 网页 H.264 硬解连续出帧零丢帧（`451/452` 帧，`dropped=0`），原生上报 H.264 / HEVC（`hvc1`）/ VP9 / AV1 解码能力。 |
| 温控 | ✅ 已实测 | 已移植 PMK8550 ADC5 10 通道板载热敏（`xo_therm`、`skin_mc`）、`xo-therm` 78/80 °C 迟滞与 DDR `mem_tsens` 温控策略并实机验证。 |

## 构建

> 目前自动化打包流程尚未整理

- 设备配置和构建入口见 [board.toml](board.toml) 与 [scripts/package.sh](scripts/package.sh)。指定目标时使用完整的 `ios-27.0.1-24A446`。
- 固件使用 [uefi-socrates](https://github.com/huoxk/uefi-socrates) 的 [`f4c67d3`](https://github.com/huoxk/uefi-socrates/tree/f4c67d3fe15f61e00888e546769baff7b56d90a3)。按 [UEFI 构建说明](https://github.com/huoxk/uefi-socrates/blob/f4c67d3fe15f61e00888e546769baff7b56d90a3/Building.md) 准备三个本地输入，再用 `--uefi` 或 `UNIXNU_UEFI` 指向检出目录。
- 依赖版本、本地输入、离线预检和 UFS 补丁见 [构建说明](BUILDING.md)。GitHub Actions 的 package 工作流目前执行预检。

## 移植记录

[porting.toml](porting.toml) 记录组件范围、证据和待验证事项。[UniXNU 设备目录](https://unixnu.com/zh/devices/) 用它生成设备页。

## 许可证

见 [LICENSE](LICENSE) 以及各源码文件和子模块的许可声明。
