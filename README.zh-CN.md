# UniXNU socrates

[English](README.md)

Redmi K60 Pro（`socrates`，骁龙 8 Gen 2）的 [UniXNU](https://github.com/UniXNU/UniXNU) 设备移植，基于 [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common)。

目标系统为 **iOS 27.0.1（`24A446`）**，采用 16 KiB CPU 页和 4 KiB GPU SMMU 页。

## 支持情况（iOS 27.0.1）

表中的实机结果来自本地开发版。公开源码已通过配置与打包预检，完整构建和实机复测待完成。

| 功能 | 状态 | 详情 |
| --- | --- | --- |
| 启动 | ✅ 已实测 | 已进入 iOS 主屏幕。 |
| GPU | 🟡 部分可用 | 已显示壁纸和液态玻璃，部分动画仍卡顿。公开配置关闭 DPU 直出。 |
| 内屏 | ✅ 已实测 | M11 OLED 背光、亮屏后调光及 120 Hz 刷新。 |
| 存储 | ✅ 已实测 | 原生 UFS 根卷可启动。并行读取默认关闭，待实机验证。 |
| 触控 | ✅ 已实测 | Goodix 触屏。 |
| USB-C | ✅ 已实测 | USB 2.0 设备模式可连接 Mac。公开构建的拔插重连和 USB 主机模式待验证。 |
| Wi-Fi | 🟡 部分可用 | 可手动连接，开机自动重连待修。 |
| 蓝牙 | ✅ 已实测 | 日常开发版蓝牙可用。 |
| 音频与麦克风 | ✅ 已实测 | E16G 已验证扬声器播放和麦克风录音。 |
| 振动 | ✅ 已实测 | E16IA 实测主屏幕长按图标和切换设置开关均有触感。 |
| 环境光 | 🧪 待实测 | 待验证传感器读数与自动亮度。 |
| 蜂窝网络 | 🟡 部分可用 | 开发版（E16NX–E16NY）已实测双卡 5G/4G 注册、信号显示及 IPA v5.5 移动数据上网；短信、IMS 与通话仍在开发中。 |
| 硬件视频解码 | 🚧 开发中 | 待核对 Socrates 的 VPU 固件输入。 |

## 构建

- 设备配置和构建入口见 [board.toml](board.toml) 与 [scripts/package.sh](scripts/package.sh)。指定目标时使用完整的 `ios-27.0.1-24A446`。
- 固件使用 [uefi-socrates](https://github.com/huoxk/uefi-socrates) 的 [`f4c67d3`](https://github.com/huoxk/uefi-socrates/tree/f4c67d3fe15f61e00888e546769baff7b56d90a3)。按 [UEFI 构建说明](https://github.com/huoxk/uefi-socrates/blob/f4c67d3fe15f61e00888e546769baff7b56d90a3/Building.md) 准备三个本地输入，再用 `--uefi` 或 `UNIXNU_UEFI` 指向检出目录。
- 依赖版本、本地输入、离线预检和 UFS 补丁见 [构建说明](BUILDING.md)。GitHub Actions 的 package 工作流目前执行预检。

## 移植记录

[porting.toml](porting.toml) 记录组件范围、证据和待验证事项。[UniXNU 设备目录](https://unixnu.com/zh/devices/) 用它生成设备页。

## 许可证

见 [LICENSE](LICENSE) 以及各源码文件和子模块的许可声明。
