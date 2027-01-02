# Socrates 显示、调频与内存频率遥测开发模块

本地开发用的内核构建片段与宿主机测试，目标为 Redmi K60 Pro (`socrates`, SM8550, iOS 27.0.1 24A446, 16 KiB 页)。

## 依赖准备

运行 `python3 prepare.py <UniXNU-fuxi> <GopFramebuffer> <QcomDsiDcsDisplay>`（参数为包含指定提交的本地 Git 仓库），校验通过后写入 `upstream/`。

## 包含模块

- **显示 VBlank 与 GPU 截止提频**（`vblank.py`、`deadline.inc`、`devfreq.inc`、`gpu_stats.py`、`perf.py`）：监听内屏 `INTF1 TEAR RD_PTR` 硬件中断并向 GPU 帧等待截止回调提供硬件时间戳（支持 3 个刷新周期内复用）。
- **逐核 WALT、线程需求与 EPSS 回读**（`cpu_dcvs.py`、`sched_walt.py`、`task.inc`、`epss.inc`、`memlat.inc`）：基于 `UniXNU-fuxi` (`a2ae5f28`) 逐核五窗口需求与线程级 WALT 需求驱动 CPU 与 L3 调频，保留本机温控、Turbo 准入与供电保护；通过 `0x3c4` 只读采样 EPSS 周期计数。
- **DDR 与 LLCC 独立 BCM 动态投票**（`memory.inc`、`memory-loop.inc`）：亮屏普通模式下按 CPU 需求分别向 `MC0`（DDR）和 `SH0`（LLCC）独立投票，升档立即提交、降档 40 ms 滞后，沿用本机共享 TCS、IPA 及渲染高档覆盖。
- **DDR 驻留与 MEMNOC / SHUB 实频回读**（`mem-read.inc`、`ddr-sync.inc`、`ddr-owner.inc`、`shub-plan.inc`、`telemetry.py`）：
  - 启动 45 秒后只读采样 AOP DDR 驻留表（按 `0x0c3f0000 | offset` 映射），亮屏第 20 次采样起通过共享 QMP 邮箱发送 `{class: ddr, action: freqsync}` 刷新固件统计（实机观测到 `1555 / 1708 / 2092 / 2736 / 3187 / 3686 / 4224 MHz` 驻留正增量，可算区间加权平均）。
  - 通过 GCC 选择器 `0xf7`（同平台 UEFI `GetSHUBFreq` 测点）只读测量 MEMNOC/SHUB 互连时钟（实机测得 `466.5～1066 MHz`），测后恢复调试寄存器。
  - 从 SMEM 全局分区条目 `603` 偏移 `0x1a8` 只读解析 8 档 SHUB 频表（跳过第 0 档 `0 kHz`，启用档位 `150 / 300 / 466.5 / 600 / 806 / 933 / 1066 MHz`，`shub_status = 4`），与设备树 `llcc-freq-table` 及 GCC `0xf7` 实测 100% 命中。
  - **结论边界**：GCC `0xf7` 测点为 MEMNOC/SHUB 互连时钟；AOP 表中除 DDR 外的 9 条未分类记录（`mr_other_rows`）时间增量均为 `0`，不将其标注为独立 LLCC 阵列驻留计数。

## USB 采集与宿主机测试

配对后连接 Mac，亮屏运行：

```sh
python3 read-perf.py
python3 read-perf.py --json -n 60 > live.jsonl
python3 summarize-memory.py live.jsonl
```

宿主机单元测试：

```sh
bash test-ddr.sh
for t in test-mem-read.py run-tests.py test-memory.py test-clock-replay.py test_vblank.py; do
  python3 "$t"
done
```
