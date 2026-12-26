# Socrates 蜂窝基带

Redmi K60 Pro 使用 SM8550 集成的 Snapdragon X70。现有音频代码的 `adsp-fw=modem:` 表示从固件分区读取 **ADSP** 文件。现有 MHI 启动代码由 Wi-Fi 调用。设备的 iOS 配置尚未接入蜂窝基带。

## 已整理的板级输入

`dts/socrates-mpss-reserved.dtsi` 从工作区原厂 DTS 提取 MPSS、modem DTB、IPA 固件、IPA GSI 与 DSM 的 `reg` 和 `no-map`。对照文件是 `work-16k/audio-fix3/socrates-reference.dts`，SHA-256 为 `e3e5bddae3d8df11afaa1a5cf4b8d35632a71ed6fc784705b5a38212718663f7`。原厂 MPSS 节点名字带 `89800000`，实际 `reg` 起点是 `8a800000`。原厂 RMTFS 节点给出 client ID 1 和 0x280000 字节大小，地址为 0，由运行时分配。

设备仓库的常规配置选择 `dts/socrates.dts` 生成 XNU ADT。ABL 用的 DTB 单独从 Socrates UEFI 取材。实际 16K E16G 临时启动镜像附带 Socrates FDT，离线解包确认五个基带 `no-map` 节点均存在。UEFI 的 PIL 保留区覆盖 MPSS、modem DTB、IPA 固件及 GSI。DSM 的 `0xd4d00000–0xd8000000` 在原 UEFI 静态内存表中是空缺。RamManagerDxe 可将未占用的 RAM 空缺补入常规内存，因此板级补丁 `uefi-socrates-mpss-dsm.patch` 将这 51 MiB 显式标记为保留内存。活跃的 XNU ADT 在启动时从 UEFI 内存图生成窗口外可用范围，E16M 已实测通过 DSM 交接检查。只读诊断仍未启用基带固件加载或 NV 访问。

Socrates 16K DEBUG UEFI 已编译并生成独立的 `boot-16k-mpss-dsm.img`。解包回读确认 DSM 的 UEFI 描述与随附 FDT 一致，五个既有 Qualcomm DXE 模块的内容和 APRIORI 对照通过。BootShim 和 FDT 与临时启动基线一致。此次全量重编译后，92 个 DXE 驱动的 GUID 集合一致，其中 49 个 PE 逐字节一致。E16M 已使用该临时 UEFI 进入桌面。

## DSM 内存交接

`darwinboot-socrates-dsm-handoff.patch` 基于 DarwinBoot `28bf7aead2e1aa5db8433c58db5d3c9bad8bc71d`。它在最后一轮 EFI 内存图完成后写入 `/chosen/socrates-mpss-dsm`，要求 `0xd4d00000 + 0x03300000` 全部为保留内存，并位于 XNU 启动窗口之外。未满足条件时属性保持为零。设备配置提供 16 字节的零占位，内核只接受完整、精确匹配的地址和长度。只读启动的 `[mpss-ro]` 中 `dsm=1` 表示通过内存图检查，`dsm=-1` 表示未确认。这项检查是板级 DSM 归属转交的前置条件。内核用标准 Qualcomm SCM memory assignment 为这一固定区间转交读写归属，确认 PAS 停机后才尝试收回。终止于 SCM interrupted 时保留请求缓冲，等待平台复位。主机测试逐字节检查正向与回收请求、物理缓冲对齐和范围。参数布局参考 [Linux Qualcomm SCM](https://github.com/torvalds/linux/blob/master/drivers/firmware/qcom/qcom_scm.c)。

## 16 KiB 实机诊断

E16M 在日常版上使用 `mpss-ro=1`，可进桌面。实机 DSM 交接通过，三份固件头和布局检查通过。启动采样能查到 SMEM 478 和 479，分别为 32 和 16384 字节。未取得 435、428 和 480。没有尝试加载基带或访问 NV。

E16N 使用 `mpss-start=1`，本地编译定义 `SOCRATES_MPSS_CONTROL_ONLY`，不编入 IPA 固件启动和 DMA。首轮只验证 MPSS、RMTFS 和服务发现。设备可能自行注册网络，不主动发起拨号或移动数据会话。E16N 实机在第 2 秒记录 dsm=1、nv=4、step=5、err=-12。IOKit 分配或准备共享缓冲区失败，尚未转交内存或启动 PAS。按以下顺序读持久日志。

- `[mpss-step]` 记录最后执行的步骤。1 检查 DSM，2–3 打开 DTB 和 modem，4 读 NV 内存副本，5 准备共享缓冲，6–7 转交 RMTFS 和 DSM，8 分配 SMP2P，9 解析 cmd-db，10 请求电压，11 通知 AOP，12 申请 IPA 时钟，13 初始化 PAS 及设置内存，14 加载各段，15 认证并启动。pas 为 38 或 4，scm 为最近已记录调用返回值的低 32 位。若 PAS 请求持续中断，保留缓冲和依赖至复位。
- `[mpss]` 中 st=6 等待 ready，7 等待 GLINK/QRTR，8 收到 HELLO，9 失败。failed 指失败阶段。shutdown 非零时未确认安全停机。
- `[mpss-link]` 的 glink 为收发消息计数。services 十六进制掩码从低到高依次是 WDS、DMS、NAS、UIM、WMS 和 IPA。E16R 及之前 remote 达到 32 项时表可能已满，不能凭缺失的位断定服务未发布。HELLO 和服务出现都不能证明已识别 SIM 或已注册网络。
- `[rmtfs]` 中 nv 为已完成读取的分区数，reg 为本地服务已登记，req、err、drop 分别统计请求、错误和发送拒绝。仅操作易失副本。

## E16O 实机结果与 E16P 对照

E16O 的 37 个日志槽覆盖启动至第 72 秒，写入错误为 0。从第 2 秒开始，36 个采样都保留同一个失败状态。step=13、pas=38、scm=ffcfffbb/0、st=9、err=-1、failed=4。modem_dtb 不可重定位，未执行 MEM_SETUP，失败点是 INIT_IMAGE。err=-1 为本地返回值。E16O 只记录 x0 和 x1 的低 32 位，未记录元数据地址。尚未启动 PAS 4，无法判断 SIM 或网络注册。

[pdx234 参考代码](https://github.com/Makima779/UniXNU-pdx234-public/blob/1f5c15e0b22613edcfc46c97f343fe2a60a00827/drivers/modem/AdspProbe.cpp#L391-L420) 记载 nx789j 将元数据放在 4 GiB 以上时遇到相同错误。Socrates 的 E16O 日志没有实际物理地址，无法反推出当时的分配结果。E16P 在 RMTFS 之后单独保留 128 KiB，分成两个启动期间只写一次的 64 KiB 槽。驱动先验证低地址区间并与 GPU 和 RMTFS 隔离，将原始元数据写入后解除映射，沿用原厂 PAS 调用。ADSP 保留原分配方式。

- 每张镜像一行 `[mpss-pas]`，记录 id、物理地址 pa、字节数 bytes、最后命令 cmd 和完整返回值 x0、x1。cmd=0 尚未提交，1 初始化，2 设置内存，5 认证启动。命令成功须 x0 和 x1 均为 0。
- 预期 PAS 38 使用 0xd1280000，PAS 4 使用 0xd1290000。主机使用本机原厂 ELF 头和合成分片回放，分别选择 .b02 与 .b31，元数据长度为 4044 和 6364 字节。此回放只验证分片选择和边界。16 KiB 增量构建、内存排除与打包检查通过，E16P 实测结果如下。

E16P 可进桌面。第 2 秒 PAS 38 和 4 均在预期地址完成 cmd=5，x0/x1 为 0/0。MPSS 已 ready，收到 QRTR HELLO，remote=2，RMTFS 两次请求均未报错。第 4 秒 SMP2P slave=0x107 触发 fatal，状态从 8 转为 9，err=-5。此时 RMTFS 累计三次请求，一次错误，drop=0。至第 72 秒未观察到六项关注的服务。日志没有记录第三个请求的类型、失败分支或 MPSS 崩溃原因，无法据此确定因果关系。

## E16Q 实机候选

E16P 在第 2 秒收到 HELLO，第 4 秒发现 fatal，同时第三次 RMTFS 请求报错。此前未记录命令号。E16Q 保留 PAS 低地址方案和原有启停流程，继续只操作内存中的 NV 副本。此轮不加载 IPA 数据通道。

- 兼容同一会话、同一端口的另一个已打开文件复用仍有效的缓冲区。文件已有申请时不扩大范围，关闭或换会话后撤销。同步标志缺省时按未强制同步处理，显式非法值继续拒绝。保留物理地址、扇区、总字节数和完整向量的检查。这些差异是对照假设，尚未证明是 E16P 的原因。参考 [Fuxi RMTFS](https://github.com/Kerfand/UniXNU-fuxi/blob/955f349b920785043e7c0a9b52f61880ba10a635/package/gnss/fuxi_rmtfs.h#L228-L305) 与 [RMTFS 共享内存](https://github.com/linux-msm/rmtfs/blob/master/sharedmem.c)。
- `[mpss-fs]` 留存前四次请求、首次出错或丢回复、首次触发兼容行为的请求。seq 是请求序号，msg 为 1 打开、2 关闭、3 向量读写、4 分配、5 查询错误。file 从 1 开始，0 表示未匹配。why 是解析或执行结果，drop 是回包失败标志，reuse 和 nosync 表示复用或省略同步标志。只记字段长度和传输参数，不转储请求或 NV 内容。
- `[mpss-fatal]` 在停机前读取全局 SMEM 421，smem421 为首行长度、0 表示空或负数表示查找错误。只保留首行最多 127 个可打印字符，遮盖连续七位及以上数字，未主动查询设备标识。该字段可能为空或残留，需要结合请求记录判断。
- 主机回放、越界、跨端口、撤销、错误路径与 16 KiB 增量打包通过。实机结果见下文。

### E16Q 实机结果

52 个日志槽覆盖 0–102 秒，写入错误 0。第 2 秒已收到 QRTR HELLO，PAS 38 和 4 均成功。第 4 秒记录前两次 OPEN 成功，第三次为文件 1 的 ALLOC_BUFF，因 `handle-port` 被拒绝。SMEM 421 同时报告 `rmts_api.c:1196:get_buffer on RMTS returned failure 1 6`。此时还没有发生向量读写，未触发窗口复用或缺省同步标志。端口检查发生在解析申请大小之前，win=0 不能说明请求了零字节。合成请求中只改变来源端口即可复现拒绝。下一轮应核对同一 MPSS 节点及会话内跨端口的句柄使用，并保留失效句柄和范围检查。

## E16R 跨端口缓冲区申请

E16Q 实机在两次 OPEN 后，第三次 ALLOC_BUFF 因来源端口与 OPEN 不同被拒绝。E16R 将句柄和窗口绑定到已完成 HELLO 的 MPSS 节点和当前链路会话。端口用于路由回复与诊断。重复打开同一文件沿用现有句柄。收到 BYE、断链或节点变化后，下一次有效请求先撤销原会话的句柄与分配。跨会话不重用句柄编号。保留分区边界、窗口长度、整组向量校验和仅内存写入。

主机合成回放采用 E16Q 的命令顺序，端口号和分配长度为测试值。第三次请求返回 `msg=4 file=1 why=ok drop=0 xport=1`，回复发往新端口。异节点、旧句柄和越界请求均被拒绝。ASan、UBSan、16 KiB 增量编译与镜像校验通过。

### E16R 实机结果

155 个快照覆盖到第 310 秒，写入错误为 0。第 2 秒到最后一次采样共 154 次记录到 `st=8 err=0 failed=0`，未见 MPSS 致命错误。第 4 秒已完成 6 次 RMTFS 请求，无错误和丢回复。第三次跨端口申请成功，窗口为 2,621,440 字节，第四次跨端口读取 1 个扇区成功。E16Q 的第三次请求被拒问题在本次启动中已解决。

第 14 秒起 148 次快照均为 `glink=115/86 remote=32 services=3c`，可见 NAS、UIM、WMS、IPA。收发计数未继续增长，尚无后续主动查询确认响应。QRTR 远端表容量为 32。主机合成测试依次通告 34 个端点，排在最后的 WDS 和 DMS 未被收录，bad 和 unrouted 均为零。实机没有记录溢出计数，无法确定这两个服务是否曾经通告。下一轮应扩大 MPSS 的服务表，记录溢出与服务变化，并用只读查询验证响应。未验证 SIM、网络注册或数据连接。

## E16S 服务发现和只读查询

E16S 使用 `mpss-start=2`，在 E16R 的控制通道上添加两项状态查询。`mpss-start=1` 保留原流程。QRTR 远端表从 32 扩为 128，所有持有该结构的模块须一同重编，包括音频的 ShengQrtr。客户端口 0x4003、0x4004 只收回复，不发布为服务。只选择当前 HELLO 节点的端点，优先低实例。每个端点最多尝试 8 次，正常间隔 10 秒，4 秒超时。断链或端点改变后重新发现。核对端口、节点、会话、消息类型、消息号和事务号后，按长度解析结果。没有读取 SIM 文件、发送 PIN、设置工作模式、拨号或启动数据连接。

- `[mpss-table]` 记录表容量、累计加入、移除和满表丢弃次数。结合 `[mpss-link]` 判断 WDS、DMS 是否被收录。没有收到服务公告也可能有其他原因。
- `[mpss-uim]` 使用 [UIM Get Card Status](https://github.com/linux-mobile-broadband/libqmi/blob/main/data/qmi-service-uim.json) 0x002f，记录卡槽数和前两张卡的原始状态。跳过应用标识和 PIN 信息。
- `[mpss-nas]` 使用 [NAS Get Serving System](https://github.com/linux-mobile-broadband/libqmi/blob/main/data/qmi-service-nas.json) 0x0024，只记录注册状态、CS/PS 附着状态和第一个无线接口类型，不保存运营商或位置。
- 两条状态行的 st 值分别为 0 未发现、1 等待、2 成功解析、3 QMI 错误、4 超时、5 格式错误、6 入队失败。仅 st=2 时解读状态字段，255 表示未取得值。tx、rx、timeout、skip、busy 分别是当前端点入队、匹配回复、超时、不匹配及入队失败次数。err 为 QMI 错误码。看最后有效样本与变化过程，不根据服务出现推断注册结果。

E16S 已通过主机合成报文和 ASan/UBSan 测试，包含表溢出、迟到回复、双卡、截断、服务重连与超时。16 KiB 增量构建和打包检查通过。

### E16S 实机结果

60 个快照覆盖至第 118 秒，无写入错误或 MPSS fatal。第 14 秒已记录 47 个远端端点，第 24 秒增至 48 个，未溢出。服务位图 0x3f 包含 WDS、DMS、NAS、UIM、WMS 和 IPA。RMTFS 处理 6 次请求，零错误和丢回复。

UIM 和 NAS 各 8 次请求均收到匹配回复，末次新回复记录在第 82 秒，此后的快照沿用最后结果。第 14 秒 UIM 为 0/2，第 24 秒起为 1/2，表示第一个卡槽检测到卡，第二个卡槽报错。未记录卡错误原因、应用状态或主订阅选择。NAS 首次返回错误 74（信息暂不可用），后 7 次均为 reg=0、cs=2、ps=2、radio=0，未注册且未附着。下一轮优先只读检查 DMS 工作模式、卡错误码、USIM 应用就绪状态及主订阅映射。未验证移动数据或通话。

## E16T 单卡与工作模式诊断

E16S 测试只插了一张卡。第二个卡槽报错不能单独解释网络未注册。E16T 继续使用控制通道和 `mpss-start=2`，保留 UIM 与 NAS 轮询，增加 DMS 只读查询。RMTFS 和三个客户端口合计用满 4 个本地端口，未启用 IPA 数据路径。后续接入 IPA 客户端前需要预留额外端口。日常版启动项与设备树保持 E16S 的设置。

- `[mpss-dms]` 使用 0x4006 发送 [DMS Get Operating Mode](https://github.com/linux-mobile-broadband/libqmi/blob/main/data/qmi-service-dms.json#L447-L475) 0x002d。st=2 时，mode 0 表示在线、1 低功耗、3 离线、6 持久低功耗、7 仅模式低功耗。reason 为十六进制离线原因，10000 表示未取得或不适用。restricted 为硬件限制标志，255 表示未返回。未发送工作模式设置命令。
- `[mpss-sim]` 与同一快照的 `[mpss-uim]` 配合使用，仅在 UIM st=2 时解读。cause 为卡状态为错误时的原因，apps 为应用数，usim 为首个 USIM 应用状态，均按两个逻辑槽顺序显示，255 表示未取得或不适用。gw 是主、次 GW 订阅的[原始索引](https://github.com/linux-mobile-broadband/libqmi/blob/main/src/qmicli/qmicli-uim.c#L1447-L1469)，高字节槽号、低字节应用号，均从 0 起，ffff 表示未指定。primary 显示主 GW 选中应用的类型和状态，2/7 表示 [USIM 就绪](https://github.com/linux-mobile-broadband/libqmi/blob/main/src/libqmi-glib/qmi-enums-uim.h#L273-L303)。不记录 AID、PIN 或个人标识。以 NAS 实际回复判定网络注册。

主机合成测试覆盖单卡、第二槽多应用、主订阅未指定、模式切换样本、可选字段缺失、重复和截断报文、会话更新。ASan/UBSan 和 16 KiB 增量构建验证通过。

### E16T 实机结果

单卡测试共 46 个快照，覆盖 0 至 90 秒，写入错误为零，未见 MPSS 致命错误。第 14 秒发现 48 个远端端点，服务掩码 0x3f。UIM、DMS、NAS 各 8 次请求均有匹配回复，无超时。第 14 秒 DMS 报 mode=5，NAS 返回 74。第 24 至 82 秒的 7 轮查询均为 mode=3（离线），reg=0、cs=2、ps=2，未注册且未附着。reason=10000 和 restricted=255 均为字段未返回时的占位值，无法判断离线原因或硬件限制。第 82 秒以后沿用最后一次结果。

第一个卡槽检测到 1 个 USIM 应用，状态为 1（已检测，未就绪），gw=ffff/ffff 表明主次 GW 会话均未建立。第二槽未插卡，cause=3 表示无 ATR 响应。下一步核对单卡 GW 会话的建立条件及工作模式切换顺序，分别回读 UIM、DMS 和 NAS 状态，避免将控制通道可用等同于蜂窝网络在线。

## E16U 单卡上线与主订阅验证

仅 `mpss-start=3` 启用主动试验。1 保留原控制流程，2 保留只读查询。参考 [pdx234 的 cellSimWait](https://github.com/Makima779/UniXNU-pdx234-public/blob/1f5c15e0b22613edcfc46c97f343fe2a60a00827/drivers/modem/AdspProbe.cpp#L1737-L1756) 与 [QMI 请求格式](https://github.com/Makima779/UniXNU-pdx234-public/blob/1f5c15e0b22613edcfc46c97f343fe2a60a00827/drivers/modem/ModemHlos.inc#L2255-L2263)。本次保留 E16T 的控制通道配置，未引入该参考实现的 IPA 初始化。此配置会主动请求开启蜂窝无线电，可能触发运营商自动注册。无 PIN 操作、强制选网、拨号、数据会话或 NV 分区回写。

1. 只采用同一会话内最近 4 秒的三项有效查询。要求 RMTFS 已加载 4 个文件、已注册、有请求且无错误和丢包，QRTR 表未溢出，第一槽为唯一有卡槽，主次 GW 均未指定。连续两轮离线且无明确的离线原因或硬件限制后，尝试一次 DMS 0x002e ONLINE。不会把低功耗或关机中当成离线。
2. 从首次有效的在线回读起留出至少 20 秒。若仍无订阅且第一槽有唯一的 DETECTED USIM 和有效长度的 AID，尝试一次 UIM 0x0038 激活主 GW。应用选择信息只用于内存中的请求，不输出到诊断日志。有过主订阅或注册成功后不再干预。更换会话或检测到端点变更后停用主动操作。
3. 每项查询最多尝试 14 次，正常间隔 10 秒。两条主动请求都不进入软件重试队列。拒绝、超时或忙时不重发。用 GET 回读判断实际结果，依次核对 DMS mode=0、UIM 主订阅及 primary=2/7、NAS reg=1。注册成功也不能证明数据或语音可用。

`[mpss-trial]` 的 online 和 bind 分别显示请求状态与 QMI 错误码。0 未尝试，1 等待，2 收到成功回复，3 QMI 拒绝，4 超时，5 无效或会话失效，6 发送忙。seen 为累计十六进制位图，1 在线、2 主 GW 已指定、4 主 USIM 就绪、8 已注册。当前状态仍需看同一快照中 st=2 的各项查询。gate 表示最近完整一轮的决策，0 等待、1 链路或存储异常、2 卡状态不符、3 模式受限或不适用、4 等待第二次离线、5 已尝试上线、6 等待自动绑定、7 已有映射或注册、8 无合适的应用选择信息、9 已尝试激活、10 会话或端点变化、11 剩余回读次数不足。

主机 ASan/UBSan 合成测试覆盖上线、主订阅请求内容、回读分离、自动绑定、双卡、锁卡、受限模式、无 AID、超时、拒绝、GLINK 背压和会话中断。

### E16U 实机结果

单卡实机记录 116 秒，共 59 个快照，写入错误为零。测试镜像含 `build-tag=E16U mpss-start=3`。第 24 秒进入 gate=4，第 34 秒出现 gate=5、online=3/52、bind=0/0，说明主动请求已得到 QMI 拒绝。第 44 至 92 秒的有效回读仍为 DMS mode=3、NAS reg=0。主次 GW 均未指定，第一槽 USIM 已检测但未就绪。未达到激活主订阅的前置条件。

第 102 秒 UIM 仍应答，同轮 DMS 和 NAS 随后超时。第 112 秒发出的三项查询均超时。末帧 HELLO 仍为 1，远端端点 49 个，RMTFS 请求 7 次，无错误和丢包，未见 MPSS fatal。超时后字段为占位值，不能据此判定拔卡或基带崩溃。

后续可参考 QcomSdx70Baseband 的 `owner/XiguaMpssBoot.cpp` 中 `radio_trial`，仅对明确返回的错误 52 等待 5 秒后校验存储和工作模式，满足条件时再试，总计最多 3 次。E16U 只尝试了 1 次。错误 52 的具体触发原因尚未确定。

## E16V 单卡 IPA 冷启动试验

E16U 已发现服务 0x31，但该构建没有编入 IPA 固件启动及 QMI 握手。错误 52 是否和此差异有关尚待实机验证。参考版本固定为 [pdx234 1f5c15e0](https://github.com/Makima779/UniXNU-pdx234-public/tree/1f5c15e0b22613edcfc46c97f343fe2a60a00827)。其[默认启动入口](https://github.com/Makima779/UniXNU-pdx234-public/blob/1f5c15e0b22613edcfc46c97f343fe2a60a00827/drivers/power/PdxPowerControl.cpp#L58-L73) 进入 CommCenter 桥接流程，另有可选 cellSimWait。两条路径共用[基带固件之前的 IPA 准备](https://github.com/Makima779/UniXNU-pdx234-public/blob/1f5c15e0b22613edcfc46c97f343fe2a60a00827/drivers/modem/AdspProbe.cpp#L1217)。Socrates 只借鉴这一阶段和 [IPA QMI 时序及字段](https://github.com/Makima779/UniXNU-pdx234-public/blob/1f5c15e0b22613edcfc46c97f343fe2a60a00827/drivers/modem/ModemHlos.inc#L1766-L1817)。沿用本机 SMMU 隔离、原厂固件和单卡逻辑。

本机参数 `mpss-start=4` 选择独立诊断流程，包含 IPA，无需另加 `mpss-ipa=1`。定义 SOCRATES_MPSS_CONTROL_ONLY 的构建拒绝模式 4。模式 1–3 沿用之前的选择逻辑。模式 4 的范围如下。

1. 低地址 0xd12a0000 起 3 MiB 由 ADT 明确保留并从 GPU 池排除。仅当 DarwinBoot 报告整段空闲、保留项精确匹配且不与内核窗口重叠时使用。前 64 KiB 给 PAS 15 元数据，随后 16 KiB 放页表，剩余部分仅映射 GSI 实际使用的缓冲页。固件仍在原厂 0x9b090000 区域。
2. step=16 在 MPSS 的 PAS 38/4 之前加载 IPA、配置本机 SMMU 和 GSI、提交两批本地表。启动时已有 GSI 或准备失败则终止本轮基带启动。此模式只启动命令通道，保留映射到平台复位。提交成功后按本机 DT 的 0xb000 大小在 AP/MPSS 分区尝试新建 SMEM 497，留出两条 GLINK FIFO 和额外空间。仅新建成功才附加 TLV 0x25，已有项目保持原样。启动 MPSS 前置位 SMP2P 时钟有效和已启用。
3. 注册本地 0x31/0x101 服务，独立客户端使用 0x4007。收到对端 0x20 注册且发现 0x31/0x201 后才发送一次 0x21。成功回复及 0x35 到齐后通知 0x22。对端变更、断线、拒绝、超时或 SMMU 故障均阻断后续上线请求。收到其他请求仅记录最后一个消息号，未移植 0x23 数据通道协商。
4. 保留 UIM、NAS 和 DMS 查询。仅握手完成、RMTFS 健康、单卡有效且连续两次新鲜查询处于离线状态时，允许一次 DMS SET ONLINE。可能自动注册运营商网络。禁止主动绑定主订阅、拨号或建立数据会话。RMTFS 只修改 RAM 副本。

日志按 `[mpss-pas] id=15`、`[ipa]`、`[ipa smmu]`、`[mpss-ipa]`、`[mpss-trial]`、`[mpss-dms]`、`[mpss-nas]` 顺序排查。peer、reg、init、ack、uc、ind 分别表示发现指定实例、注册、发送初始化、初始化成功、收到驱动就绪、发出完成通知。fail 为 1 会话失效或端点表溢出，2 对端变更，3 超时，4 被拒绝，5 上下文异常，6 DMA 故障。err 为 IPA QMI 错误码。smem 为 1 尚未尝试，0 新分配，-5 已存在，-6 空间不足。握手与注册分别以 ind=1 和有效 NAS reg=1 判断，工作模式以有效 DMS mode=0 判断。

主机已验证双端口路由、同一会话内 RMTFS 和 IPA 共存、GLINK 背压、错误结果、超时断线、禁止绑定、共享区保护及低地址边界。用模拟地址对照固定版本编码器，178 和 189 字节的 INIT_DRIVER 以及非零 SRAM 偏移样本逐字节相同。原厂三份 b00 结合模拟哈希段通过元数据回放。16 KiB arm64e iOS 27.0.1 24A446 增量镜像已做本地打包校验。硬件启动、握手、无线电状态和注册均待实测。

### E16MA–E16MG 实机结果（5G NR 驻网里程碑）

`E16MA`–`E16MG` 依次定位并修复了 IPA 冷启动、GSI 门铃、QRTR 流控、过滤规则确认、TFTP 大文件读取与 DMS 状态机问题，在实机上完成 5G NR 驻网验证（`E16MG-1509d542`，167 秒，84 槽，`write_errors=0`）：

- **E16MA**：APPS SMMU 仅路由 `SID 0x4a0`（排除 `0x4a2`），补齐 `0x146a8000 + 0x2000` OCIMEM 与 SMEM 497 映射，页表池扩至 64 KiB。实机定位 GSI EE0 默认 `CNTXT_INTSET=0`（MSI）导致的越界写入故障（`fsr=2 far=3dd1d3768 syn=5a0010`）。
- **E16MB**：在 `socrates_gsi_allocate` 屏蔽 EE0 中断并设置 `0x25220=1`（IRQ 模式），SMMU 故障清零（`fsr=0 far=0 syn=0 gfsr=0/0`），`rings=1 endpoints=1 global=1 tables=1`。
- **E16MC**：GSI 64 位门铃先写高 32 位 `0` 再写低 32 位，`CMD_TX` 通道 `channel_qos` 补上 `USE_DB_ENG`（`1 << 10`），清零 `ev_context + 0x24..0x34`。实机达成 `submit=1` 与完整 QMI `0x31` 握手（`peer=1 reg=1 init=1 ack=1 uc=1 ind=1 fail=0 other=23`）。
- **E16MD**：修复 `QcomQrtr.c` 的 `QCOM_QRTR_RESUME_TX` 方向与负载（由本机 `dst_port` 发往 `(src_node, src_port)`，负载携带 `{local_node, dst_port}`），消除 10 包后超时；在 `SocratesIpaDma.c` 补充 `0x23` 后自动发送 `0x24` (`FILTER_INSTALLED_NOTIF_REQ`)，实机 `filt=1/1/0`、`tx=18 rx=18 timeout=0`、`UIM 0x0038` 主订阅激活（`bind=2/0 usim=7 primary=2/7`）。
- **E16ME**：增加纯 RAM TFTP 覆写层、`seek` 选项与路径日志，排除 `mode=3 → LOW_POWER(1)` 过渡路径（错误 `60`），确认缺失的 MCFG/RF 请求。
- **E16MF**：修复重复 `WRQ` 截断并将只读固件单文件上限从 `512 KiB` 放宽到 `4 MiB`；同步接入只读保护与按需共享的 `DHMS (0x34)`/`SSREQ (0x35)`（实机 `dhms=0/0 ssreq=0`）。基带经 TFTP 完整拉取大体积配置（`glink=3053/3024`、`res=262`），进入 `DMS mode=5`、`NAS reg=2`、`remote=50`。
- **E16MG**：在 `mpss-start=4` 状态机中支持 `mode=5 → LPM(1) → ONLINE(0)`。实机 `t=74s` 达成并稳定维持至 `t=167s`：
  - `[mpss-dms] mode=0`（`online=2/0`）
  - `[mpss-sim] usim=7/255 gw=0000/ffff primary=2/7`（`bind=2/0`）
  - `[mpss-nas] reg=1 cs=2 ps=1 radio=12`（已注册、PS 附着、**5G NR**）
  - `[mpss-trial] healthy=1 gate=7 seen=f`
  - `[ipa smmu] rc=1 bank=7 fsr=0 far=0 syn=0 gfsr=0/0 submit=1`
  - `[rmtfs] nv=4 reg=1 req=7 err=0 drop=0`（严格只读 UFS）

## MPSS 控制传输

`package/SocratesMpssLink.c` 接收 MPSS owner 交付的 AP↔MPSS SMEM 分区，沿项目 478–480 的两个 FIFO 经 GLINK `IPCRTR` 建立 QRTR 会话。模块校验 FIFO 位置和大小，支持 modem 晚于 AP 发布接收 FIFO，按序重试背压中的待发帧，断链时丢弃上一会话的队列并撤回远端服务。SMEM 申请、IPCC 门铃、PAS 启动和时钟投票由 owner 提供。SMEM 项目、FIFO 大小及初始接收意图参考已固定的 Xigua MPSS 实现。

主机测试使用两个 GLINK 端点和同一 SMEM 缓冲，验证 QRTR HELLO、服务发现、QMI 请求发送、背压和断链。现有 ADSP 和 QRTR 主机测试也通过。16K 构建已链接此模块。只读诊断入口继续只读取 SMEM。启用 MPSS owner 时，状态机会在 modem ready 后接入此模块。当前复用的 QRTR 发送上限为 480 字节 QMI 载荷，接入 RMTFS、IPA 和 CommCenter 前需分别核对其报文容量和服务数。

## MPSS 启动状态机

`SocratesMpssBoot.c` 在检查两份固件布局及既有 SMP2P 状态后，依次调用板级准备、SMP2P 申请、供电及 PAS 38（DTB）、PAS 4（modem）。收到 `slave-kernel` ready 后接入 `SocratesMpssLink`，收到 QRTR HELLO 后进入在线状态。测试覆盖 SMP2P fatal、两段超时以及 PAS 逆序清理。若 modem shutdown 失败，保留其依赖的 DTB 和板级资源。阶段常量和顺序取自已固定的 Xigua 实现。

`SocratesMpssOwner.inc` 将状态机接入现有 ADSP owner，复用只读固件加载、SMEM 硬件锁、IPCC 和标准 PAS 调用。持久日志的 `[mpss]` 行记录阶段、错误、清理结果和 SMP2P 状态。可选启动入口 `mpss-start=1` 要求 DSM 保留区交接通过。供电阶段通过 cmd-db 解析 `cx.lvl` 与 `mss.lvl`，检查原厂 DT 最低等级，并采用 Xigua 的最高支持等级策略。它复用 ADSP owner 的 TCS 1 和 AOSS QMP，等待 RPMh 完成并发送 modem load-state。

原厂 DTS 将 IPA 核心时钟指向 Kalama RPMh 控制器的索引 12。MPSS owner 通过 cmd-db 查找 BCM 资源 `IP0`，按其中的单位编码 120 MHz 的 active-only 投票，等待 RSC 完成后才启动 PAS。若启动失败且已确认停机，owner 尝试撤销 AOP modem load-state、释放自己的 IPA 时钟请求，并收回 DSM。共享 ARC 投票保持不变。主机测试覆盖 BCM 编码、释放与无效输入，相关目标文件通过 16 KiB 内核编译。IPA 时钟通过投票与 IPA/GSI 数据端点可用分别验收。[SM8550 时钟驱动](https://github.com/torvalds/linux/blob/master/drivers/clk/qcom/clk-rpmh.c) · [IPA 5.5 核心时钟](https://github.com/torvalds/linux/blob/master/drivers/net/ipa/data/ipa_data-v5.5.c)

## IPA/GSI 固件启动

启用 `mpss-start=1 mpss-ipa=1` 时，MPSS 的 QRTR 上线后，板级代码请求 AOSS 保留 IPA 寄存器并读取 GSI 启用位。如果 GSI 已启用，沿用当前状态。否则，从原厂 modem FAT 读取 `ipa_fws`，检查其加载段全部位于 `0x9b090000 + 0xa000`，经 PAS 15 加载和认证后等待 GSI 启用位。实机 IPA 节点的 memory-regions 句柄 0x2ce 指向 ipa_gsi_region@9b090000。固件头回放的 4 KiB 对齐跨度为 0x9000。另一个 0x9b080000 区域继续保留。IPA PAS 一旦尝试，保留固件描述符、时钟和 AOSS 请求至平台复位。此阶段只读取 GSI 状态寄存器，未配置数据通道。

MPSS 发出 IPA SMP2P 时钟查询时，AP 根据已经确认的 RPMh 请求回复时钟状态。时钟有效位、时钟开启位和入站 setup-ready 位分别处理。持久日志新增 `[ipa]`，记录固件阶段、错误码、GSI 启用前后值和入站 SMP2P。主机测试覆盖时钟开关应答和仅收到 setup-ready 时不应答。冷启动协商见 E16V，RMNET 尚未接入。[同板 WoA 固件启动](https://github.com/Huajidows/WoA-socrates/blob/c1216e8cff8b4f78c22af1edaad7efb0efee3231/drivers/SocratesModem/resident/SocratesModemDrv.c) · [Linux IPA 固件加载](https://github.com/torvalds/linux/blob/master/drivers/net/ipa/ipa_main.c) · [Linux IPA SMP2P](https://github.com/torvalds/linux/blob/master/drivers/net/ipa/ipa_smp2p.c)

### GSI DMA 内存

GSI 固件就绪后，现有可选路径分配两块独立的物理连续内存，分别用于四个 GSI 通道的 TRE、事件和数据缓冲，以及 SMMU 页表。XNU 按 16 KiB 分配。IPA 的 4 KiB 设备页表仅映射 DMA 分配区，权限为读写且禁止执行。环采用同板 WoA 记录的非合并 WAN 端点。主机测试逐页检查页表，验证环对齐、环间布局无重叠、越界完成指针和表页不可映射。`[ipa]` 的 `dma` 字段记录准备结果和映射页数。驱动在 GSI 资源检查通过后为 IPA stream 0x4a0/0x4a2 安装独立的 APPS SMMU 上下文。它复用板级锁、空闲 bank/ASID 分配和寄存器回读检查。96 个 bank 的故障 SPI 已逐项对照原厂 DTS。`[ipa smmu]` 记录状态、bank 和故障位。只有撤销 stream 绑定、确认禁用上下文并完成 TLB 同步后才释放 DMA 内存。GSI 通道与事件环分配完成后仍保持停止状态，当前未提交 DMA。页表构建使用本地 ArmSmmu4K 版本 `caa70b01196ddc4c19f464076478aece48e1e389`。[Socrates GSI 通道参考](https://github.com/Huajidows/WoA-socrates/blob/c1216e8cff8b4f78c22af1edaad7efb0efee3231/drivers/SocratesModem/resident/socrates_ipa.h) · [SM8550 IPA stream](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/sm8550.dtsi)

### GSI 通道与互连

GSI 固件启用后读取 AP 的通道数、事件环数与分配状态。配置计划核对四条 Socrates 通道是否空闲，并从空闲事件环中跳过 MHI 的 10–16 号。若资源不足或目标通道已被占用，保留原有分配并在 `[ipa]` 的 `plan` 字段记录错误。主机测试覆盖忙通道、事件环不足、MHI 保留范围和 v5 上下文字段。SMMU 上下文就绪后，驱动按计划分配四组 GSI 事件环和通道，写入并回读配置。持久日志在 `[ipa smmu]` 的 `rings` 字段记录结果。部分失败时按逆序清理，命令超时且硬件所有权未确认时保留 DMA 和 SMMU 资源至平台复位。主机模拟覆盖已占用、部分失败和超时。当前未发出通道启动命令或写入 doorbell。

四组 GSI 通道分配成功后，驱动访问原厂 DTS 的 IPA 配置窗口（`ipa-base + 0x140000`），核对 `FLAVOR_0` 中的端点范围，再配置同板 WoA 使用的 AP 命令 TX 14、LAN RX 17、WAN TX 2 与 WAN RX 24。命令端点指向 LAN RX，WAN 端点配置 QMAPv5 和内联校验和。驱动保存原寄存器字段、逐项回读，释放 GSI 通道后逆序恢复。恢复失败时保留时钟和 DMA 资源以便重试。日志 `[ipa smmu]` 新增 `endpoints`，成功为 1。主机模拟验证 AP 写入范围、不可用端点、部分写入失败和恢复重试。此阶段通道保持停止。[同板 WoA 端点布局](https://github.com/Huajidows/WoA-socrates/blob/c1216e8cff8b4f78c22af1edaad7efb0efee3231/drivers/SocratesModem/resident/socrates_ipa.h) · [Linux IPA v5.5 寄存器](https://github.com/torvalds/linux/blob/master/drivers/net/ipa/reg/ipa_reg-v5.5.c)

通道分配后、端点配置前，IPA 全局阶段设置 QSB、Qtime 与 SM8550 资源组。写入条件为本次启动了 IPA 且尚未收到基带的 setup-ready。若 GSI 原已启用或基带已报告 setup-ready，则只核对现值，发现差异时停止数据面初始化。对写入的配置逐项回读，清理时在 GSI 和端点释放后逆序恢复。Qtime 先关闭分频器再调整周期，恢复时同样保持这一顺序。日志 `[ipa smmu]` 的 `global` 为 1 时表示已写入，为 2 时表示现有配置匹配，负值表示失败。此阶段只配置全局寄存器。[Linux IPA 初始化](https://github.com/torvalds/linux/blob/master/drivers/net/ipa/ipa_main.c) · [SM8550 资源组](https://github.com/torvalds/linux/blob/master/drivers/net/ipa/data/ipa_data-v5.5.c)

本地表初始化的两批命令已接入 DMA 准备。通过 `SHARED_MEM_SIZE` 校验本地目标范围后，第一批准备表头和清零上下文的命令，第二批准备 IPv4/IPv6 路由、过滤和过滤表尾部清零命令。命令载荷、清零源、初始规则表和 TRE 都在独立 IPA IOVA 区内，板级代码写回缓存。日志 `[ipa smmu]` 中 `tables=1` 表示 12 条命令已准备。主机测试逐条核对地址、长度、操作码和批次边界。启动路径随后只启动 AP 命令通道，依次提交两批命令。第一批完成后写入本地包处理上下文，再提交第二批。每批校验事件环写指针、末尾 TRE 地址、通道号和 EOT。日志 `submit=1` 表示两批均完成。模拟覆盖正常完成、错误事件、批次超时和启动超时。提交后 IPA 可能继续引用 DMA 规则页，因此即使 GSI 成功停止也会保留 DMA 映射和时钟至平台复位。SRAM canary 仍待接入，QMI 协商见 E16V。[Linux IPA 即时命令](https://github.com/torvalds/linux/blob/master/drivers/net/ipa/ipa_cmd.c) · [同板 WoA 初始化顺序](https://github.com/Huajidows/WoA-socrates/blob/c1216e8cff8b4f78c22af1edaad7efb0efee3231/drivers/SocratesModem/resident/socrates_ipa.h)

在原有的后置 IPA 模式下，两批本地表命令完成后，驱动启动 LAN 和 WAN 接收通道，分别投递 16 和 240 个 8 KiB 缓冲区。轮询校验事件环写指针、完成 TRE、通道号和报文长度，通过后回收并补投缓冲区。异常停止轮询并进入 GSI 清理。持久日志 `[ipa rx]` 记录状态和两路接收计数。主机模拟覆盖两条环多次回绕，验证无效指针及错误通道不会推进 doorbell。WAN 接收回调已按 QMAP/QMAPv5 拆包，校验 IPv4/IPv6 长度并累计 IP 包和格式错误。WAN 发送通道和完成轮询已启动，发送函数可封装 QMAPv5 并投递，队列满时返回忙。主机测试覆盖发送队列满、回收后的回绕和截断 QMAP 帧。当前尚无网络栈调用发送函数。[GSI 环与 doorbell](https://github.com/torvalds/linux/blob/master/drivers/net/ipa/gsi.c) · [同板 WoA 接收路径](https://github.com/Huajidows/WoA-socrates/blob/c1216e8cff8b4f78c22af1edaad7efb0efee3231/drivers/SocratesModem/resident/socrates_ipa.h)

对照 SM8550 拓扑，IPA 到 DDR 路径经过 `SN3`、`SN0`、`SH1`、`SH0`、`MC0` 和 `ACV`，AP 到 IPA 配置路径涉及 `SH1` 和 `CN0`。设备已有 CPU 内存投票器写入 `SH0`、`MC0` 和 `ACV`。现由 CPU 调频器统一提交这三个资源。IPA 生效时，`SH0` 和 `MC0` 的平均与峰值分别取 CPU 投票和 IPA 所需下限的较大值，`ACV` 保持开启。应用要等 TCS 确认，撤销后恢复 CPU 独立投票。主机测试覆盖 CPU 升降档、释放和延迟完成。`SN3`、`SN0`、`SH1`、`CN0` 已经通过 ADSP owner 的 TCS 1 接入。驱动按 cmd-db 的 VCD 分组提交，并在访问 GSI 前等待完成。IPA 提前失败时撤回 `SN3`，`SN0` 恢复最低 keepalive，保留 `SH1`、`CN0` 的共享配置路径。此路径只提交 RPMh active 请求，未验证休眠后恢复。[IPA v5.5 带宽输入](https://github.com/torvalds/linux/blob/master/drivers/net/ipa/data/ipa_data-v5.5.c) · [SM8550 互连拓扑](https://android.googlesource.com/kernel/common/+/refs/tags/android16-6.12-2025-09_r1/drivers/interconnect/qcom/sm8550.c) · [GSI v5 寄存器定义](https://github.com/torvalds/linux/blob/master/drivers/net/ipa/reg/gsi_reg-v5.0.c)

## RMTFS 共享内存

E16O 实机可进桌面，已通过 RMTFS、DSM 共享和电源时钟准备。RMTFS IOVEC 使用 32 位物理地址。针对 E16N 的低地址连续分配失败，设备 ADT 将 0xd1000000 起的 2.5 MiB 标为保留，GPU 池排除同一段。音频与显示的排除范围向上取整到 16 KiB 边界。此变更不使用 UEFI 可能已交给其他 VM 的 MPSS_EFS 区域。

驱动同时校验 DarwinBoot 的窗口外空闲表、板级保留表和 XNU 的物理起点。step=5 时 -2 表示缺少表，-34 表示范围校验未通过，-12 表示映射失败。只有完整匹配才映射。它在 PAS 启动前清零缓冲区，并通过 Qualcomm SCM 授予 AP 与 modem MSA 读写权限。已确认停机后，只有成功撤销共享权限才清空并解除映射，预留范围继续与 GPU 隔离。SCM 会话未确认完成时保留控制描述符和共享缓冲区。主机测试覆盖共享、回收、地址宽度和范围校验。这一步已通过 16 KiB 目标编译。[Qualcomm RMTFS 共享内存驱动](https://github.com/torvalds/linux/blob/master/drivers/soc/qcom/rmtfs_mem.c) · [RMTFS 报文定义](https://github.com/linux-msm/rmtfs/blob/master/qmi_rmtfs.h)

Socrates 在发布 QRTR HELLO 服务列表前注册 RMTFS QMI 14。启动时通过现有 UFS 只读接口读取 `modemst1`、`modemst2`、`fsg` 和 `fsc`。基带写入只更新本次启动的内存副本。服务使用 512 字节协议扇区，检查完整 IOVEC 后才传输，按 QRTR 节点和链路会话管理句柄并在断链后失效。持久日志的 `[rmtfs]` 行统计已读分区数、服务注册、请求、错误及回包失败。主机测试使用合成 NV 内容，覆盖读回、内存写入、越界请求及换会话后的旧句柄。服务、启动回调和持久日志均通过 arm64e 16 KiB 目标文件编译。四个分区在 E16N 均读取完成，基带发出的请求仍待实测。[SM8550 WoA Socrates RMTFS 参考](https://github.com/Huajidows/WoA-socrates/blob/c1216e8cff8b4f78c22af1edaad7efb0efee3231/drivers/SocratesModem/src/radio_rmtfs.h)

## 两条验收路径

1. **基带与移动数据** 从 Qualcomm 固件按原有验证流程启动 MPSS，验证 SMP2P 和 QRTR/QMI 服务发现，再用本机 SIM 检查 UIM、NAS 注册和移动数据。K60 Pro 的 Windows 参考可用来核对 SoC 的时钟、地址、RMTFS 生命周期及 IPA/GSI。首轮诊断仅读取设备状态，NV 访问使用只读来源和易失工作区。
2. **通话** iOS 27.0.1（24A446）优先参考 UniXNU 的 QcomSdx70Baseband 及其 xigua 集成。分别验证 SIM 对应的 IMS 注册、普通电话的拨出与接听、双方听到声音以及挂断后恢复媒体音频。WoA 资料用于数据路径。可上网与 AP-IMS 控制路径存在均不足以证明语音可用。

## 参考

- [UniXNU 基带适配](https://unixnu.com/zh/porting/baseband)
- [UniXNU QcomSdx70Baseband](https://github.com/UniXNU/QcomSdx70Baseband/tree/d9af5fa67daa0610aaed5bac454368c83d170ce0)
- [Xigua 对应设备集成](https://github.com/breezeczz/unixnu-xigua/tree/4f4f083a2cd264c439ff4043e82aeb847ab0107b/kernel/modem)
- [SM8550-WoA-Modem](https://github.com/Huajidows/SM8550-WoA-Modem/tree/e5291315a225b862bdd454626367e13975a163a9)
- [UniXNU_marble](https://github.com/ad1095445/UniXNU_marble/tree/29784c995c5f9e50110e3edcddcf8863d2592d8f) 作为移植结构参考。本次未从其公开树中识别出可直接用于 Socrates 的通话实现。

## 只读固件清点

启动参数 `mpss-ro=1` 在 ADSP 正常启动后，沿 ADSP 线程上已有的只读 FAT 接口打开并解析 `modem_dtb`、`modem` 和 `ipa_fws`。探针按原厂 DTS 的三个保留区检查加载段的位置、文件边界及段间重叠。持久日志的 `[mpss-ro]` 行记录各文件的错误码及 KiB。状态 2 表示三项均通过解析和布局检查，-1 表示至少一项失败。布局错误用 `2000 - QcomMdtError` 编码。固件签名验证与加载由标准固件启动流程处理。

同一行的 `smem` 是 AP↔MPSS 共享内存分区查询结果，`items` 按位 0–4 对应项目 435、428、478、479 和 480。有效的入站 SMP2P 布局会额外记录 `slave-kernel` 状态字，`slave=ffffffff` 表示未取得该状态字。这些字段仅反映已有的共享内存，固件清点结果独立记录。

可运行 `python3.12 scripts/check-socrates-baseband-inputs.py PATH_TO_QCOM_SDX70 --headers PATH_TO_XIGUA/kernel` 检查已固定版本的直接头文件和 GPU 内存排除范围。当前公开的 X70 和 xigua 快照缺少 MPSS owner 使用的一组头文件与实现，包含 `XiguaModemLoad.h`、`XiguaModemServices.h` 和 IPA 相关实现。上游 C/C++ 协议测试通过，MPSS owner 仍需补齐依赖才能链接。此检查只验证源码是否存在，完整集成还需编译和链接。

固件读取器保留既有 `.b00` 入口。当编号头文件不存在时尝试 `.mdt`，从元数据文件读取头部及可定位的哈希段，其他段仍按编号读取。FAT16 和 FAT32 原有回归均通过，新增测试检查紧接头部和按文件偏移存放的元数据、截断和外置加载段。

## CommCenter 桥接与排查进展（E16MH–E16NG）

- `E16MH` / `E16MI`：接入 `QcomSdx70Baseband/commcenter/coachz_baseband.cpp` 与 `package/SocratesBasebandBridge.cpp`，`BootWatchdogPolicy.c` 在 `mpss-start >= 4` 时不再禁用 `com.apple.CommCenter`；修复 `OSMetaClass::preModLoad` 使用 `g_kernel_kmod_info.name`（`"__kernel__"`）；清理 `BootLog.c` `__DATA_CONST` 属性并通过 `-Wl,-rename_section,__DATA_CONST,__sdt_cstring,__TEXT,__cstring` 释放空间，16 KiB `lineage27=518/518` 通过。
- `E16MO`：`mpss-bb en=1 cfg=1 srv=52/0`，`mpss-cc pub=22/22 dt=1 stage=3 bb=0`，手机状态栏显示「搜索…」。
- `E16MP`：**突破**。仅对蜂窝进程返回 `kern.hv_vmm_present=0`（不改全局 `/defaults/vmm-present`），`CommCenter` 立即打开 `AppleBaseband` 6 次、配置 `pdp_ip0..3` 并调用 `AppleIPAppender sel=15`，状态栏由「搜索…」变为「无服务」。
- `E16MQ`：`AppleBaseband` 调用序列记录为 `sel 3/15/23/1(0)/22(3/0/1)/15×4/3`，全部返回 `0`；`BasebandRadioType` 未命中仅来自 `symptomsd-diag`。
- `E16MR`：单变量将 `/product/baseband-chipset` 与 `BasebandRadioType` 切为 `mav22`/`Mav22`，行为与 `mav24` 一致。
- `E16MS` / `E16MV`：完整回放 `CommCenter` 前 24 次匹配字典，确认 `AppleBaseband`、`AppleBasebandPCIPDPManager`、`AppleIPAppender`、`IONameMatch=baseband` 全部命中，未发起 `AppleBasebandPCIControl` / `ACIPC` 匹配。
- `E16NA`：`vfs_lookup.c` 追踪确认 `CommCenter`/`abm-helper` 访问 `Baseband`/`bbfw`/`bbfs`/`Mav2` 为 `n=0`，尚未进入读固件阶段。
- `E16NB`：对齐 `unixnu-xigua` 与 `pdx234` 发布布局（`AppleBaseband` 挂 `IOResources`，无 `BasebandRadioType`/`ChipID`/`PCIDriverIsUp`，单一 `AppleBasebandPCIControl` 与 `AppleBasebandPCIInterface`），行为不变。
- `E16NC` / `E16ND`：`E16ND` 补全 `abm-helper` 后 `[mpss-vmm] sys=2`、`abm-helper` 打开 `AppleBaseband` 3 次（`bb=9`、`ctl=16`、`sel=15×3/3`）；清理 `poll()` 抖动使 `bootstage` 干净单次 `0→3`。
- `E16NE`：扩展 `kern.hv_vmm_present=0` 至 `CommCenter`、`abm-helper`、`CommCenterRootHelper`、`CommCenterMobileHelper`、`BBUpdater`（`sys=4`，`vmm=128`）；`MobileGestaltHelper` / `mobileactivationd` 等保持 `1`。
- `E16NF`：验证隐藏 `MobileGestaltHelper` 无变化，后续不纳入过滤列表。
- `E16NG`：试发布 `CommCenter`-only `ApplePPM` 后 `CommCenter` 未打开它，且 `peakpowermanagerd`/`wifid` 触发拒绝，锁屏弹出原生「蜂窝网络问题」提示；后续撤除 `ApplePPM`。
- 静态定位：从 `24A446` `dyld_shared_cache_arm64e.71` / `.symbols` 确认 `BootControllerLegacy::bootModem` → `CPMSModule::evaluateBrickMode_sync(PowerBudget)` → `BasebandTransport::openPCI_sync()` 与 `Baseband Firmware Path Not Found` 报错链。

## Preboot BBFW 部署与双卡控制面贯通（E16NH–E16NQ）

- `E16NH` / `E16NI`：撤除 `ApplePPM`，将首次 `bb-alive` 移至 `ctl_n >= 14`，并定位到此前 `vfs_lookup.c` 探针误放在 `cnp->cn_pnbuf = NULL` 释放之后。
- `E16NJ`：**关键定位**。将 `vfs_lookup.c` 只读探针前移至 `HASBUF` 释放之前，立即捕获 `CommCenter` 与 `mobileactivationd` 在 `/private/preboot/<boot-manifest-hash>/...` 命中 `ENOENT (e=2)` 后加载 `BasebandServicesNotification.bundle`。
- `E16NK`：**全链路贯通**。编译并签名 `arm64e` 守护进程 `qcom-cellular`（基于 `QcomSdx70Baseband/userspace/QcomCellularAgent.mm` 与 `QcomBbfwStage.h`），写入 `kernel.macho.gpuaddon`、`xpc/launchd.plist`（经本机 `libxpc` 解析与 `codesign --verify --strict` 校验）及 `kernel.macho.trustcache`，并将 `/product/baseband-chipset` 恢复为与系统盘 `/usr/standalone/update/Mav24.Release.bbfw` 一致的 `mav24`。实机首次打通 `pci=5`、`pbl=1`、`sah=1`、`qmux open=1/1 (in=327 out=394)`，「蜂窝网络问题」消失，「蜂窝数据」开关解锁并读出运营商。
- `E16NL`–`E16NO`：在 `package/SocratesBasebandBridge.cpp` 从 `QMI_UIM_GET_CARD_STATUS (0x2f)` 实时更新 `native_xigua_nas_routes`、`native_xigua_socket_cookie` 与 `native_xigua_confirmed_empty`；在 `package/SocratesMpssStatus.c` 将 SIM 未就绪期间的 UIM 轮询缩短至 1 秒；并解除 `MarbleNasBridge` 恢复订阅对 `native_xigua_carrier[3]` 的阻塞。实机实现真实 5G NR / LTE 信号与 `SYS_INFO` / `SIG_INFO` 转发（`reported=1`，`NR_RSRP=-72 dBm`）。
- `E16NP` / `E16NQ`：通过只读 `QMI_UIM 0x47 (Get Slot Status)` 回收冷启动未捕获的卡槽 `EF_ICCID`（仅内存使用、不落盘不记录）触发 `CBD_PROVISIONED`，并暂时关闭尚未接入 IPA/音频的 `data/wds/wan/packets/ims/voice` 开关以隔离控制面。`E16NQ` 实机稳定运行 **248 秒**（`slots=124`，`write_errors=0`），全程 `pbl=1`、`sah=1`、`qmux in=897 out=1519`、`dropped 0/0`、`mpss st=8 err=0`、`ipa fsr=0`、`rmtfs err=0`；双卡 `usim=7/7` 均读出运营商，卡一显示 5G/4G 与本机号码，卡二亮出 3 格真实信号。下一步接入 IPA v5.5 WAN 数据面与 `pdp_ip0` 上网。
