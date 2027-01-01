# liuqin 视频 bring-up

## 4K AVC 实机回归（41–44）

每次冷启动后只跑一次 `sudo /private/var/ngpu/bin/movie-4k-mac001`。
第 41 版将 UHD 独立工作区从 4 增至 6 MiB，48 帧通过。第 42、43
版使用相同的 240 帧受控样片，均无坏帧和丢帧。下表耗时单位为 ms；
冷启动批次包含在 decode 内，每批首帧耗时也已计入 HFI，不能相加。

| 版本 | 帧/批 | checked FPS | decode | 冷启动批次 | HFI | 各批首帧之和 | Dbuf | IOSurface 复制 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 42 | 8 | 40.4 | 3845 | 663 | 3245 | 2136 | 481 | 1153 |
| 43 | 16 | 42.9 | 3509 | 789 | 2677 | 1072 | 500 | 1173 |

第 43 版测试结束后桌面失去响应，不能作为稳定基线。停在 scanout
5979/5979 时 GPU issued=retired=19126，UFS 读取仍增加，视频 job
从 4（空闲等待）转至 3（退出）。没有证据确认是内存耗尽或 GPU 挂起。
第 44 版回到每批 8 帧，新增 `[video desktop]`。在 PASS 后持续移动窗口
至少 45 秒，覆盖约 30 秒的固件空闲关闭；静止桌面没有提交本身不算卡死。
对照 swaps、unchanged_ms、stage、输入和 UFS 进度判断。

## 历史记录

`scripts/native-runtime-mac001.py --wireless` 打包固件；`LiuqinVideoProbe.cpp`
在独立线程等待 addon，读取并验证 MDT。首版实机 `macvideo.txt` 显示 AHB=0、
AXI0=0x80000110。第二版只读 apps SMMU 前 128 个以内的流匹配项，记录
`[video smmu]` 中两个 SID 的重叠数和最后一个匹配的 S2CR。`[video]`
记录 GCC 初值；`[video gcc]` 记录临时请求和恢复后的 AHB/AXI0。仅在
AHB 已开启且 AXI0 未复位时请求 AXI0。没有启动 PAS 或访问供电状态未知的 VPU。
BootLog `[video] mdt-stage=1` 等待，`-1` 查看 `err`，`2` 预期
`err=0 metadata=4924 span=7340032`。这不是解码成功标记。

## 8G 原机 ABL DTB

| 项目 | 值 |
|---|---|
| `/soc/qcom,vidc@aa00000` | Iris2，`0xaa00000+0xf0000`，SPI 174，PAS 9 |
| `/reserved-memory/video_region@85700000` | `0x85700000+0x700000`，no-map |
| Cape VideoCC | `0xaaf0000+0x10000`，iface GCC 0xb5，AXI GCC 0xb6 |
| venus_ns | SID 0x2180 mask 0x400，IOVA `[0x25800000,0xe0000000)` |
| venus_ns_pixel | SID 0x2187 mask 0x400，IOVA `[0x100000,0xe0000000)` |

按 Linux `drivers/clk/qcom/videocc-sm8450.c` 的 SM8475 配置核对 PLL0。
父域 MVS0C GDSCR/CBCR 为 0x804c/0x8064，子域 MVS0 为 0x809c/0x80b0。
未验证 rail、iface 和域状态前不能访问 VPU。两个 SID 不可当作同一条匹配；
映射时需要处理 16K CPU 页和 4K IOMMU 页。12G 需先核对实际 DTB。

## 第六版实机观测（mac001）

`macvideo6.txt`：AHB/XO/SLEEP 使能位只写不等待读回，电源域和核心时钟仍验证状态。
`[video cycle]` 为 `stage=7 err=0 restore-err=0`。上电序列中 MVS0C/MVS0 为
`0xf8226000`，两个时钟分支为 `0x221`（`CLK_OFF` 清零）。恢复后父/子域
分别为 `0x226001` / `0x58226001`，两个分支为 `0x80000220`。AHB/XO/SLEEP
请求前后均为 `0/1/1`，不能据此认定 AHB 使能位可读回。

## 用户态验证（第 20–25 版）

第 20 版实机解出单帧 NV12，第 21 版四帧像素与时间戳通过，第 22 版读回启动快照。
第 23 版再次初始化 PAS 时卡死，最后记录为 `stage=2`，未确定根因。第 24 版改为
按需启动，实机用户态提交四帧通过，后续 `0xe00002d5` 为单次限制。

第 25 版测试 `sudo /private/var/ngpu/bin/vpu-check-mac001 repeat`：连续打开三次
用户连接，每次创建独立的 HFI 会话，检查 4 帧，目标 `PASS sessions=3 frames=12`。
实验窗口限 8 个会话或空闲约 30 秒，到期关闭 PAS，重新测试需重启。观察
`[video job] sessions=3`、`[video avc] sid=3` 和最终 `[video pas] shutdown=1`。
第 25 版用户实机反馈三轮通过。

第 26 版引入 UniXNU/QcomIris 的 VtParavirt、VtWire、VtHost 和 IrisMedia 接口。
板端使用单会话四帧适配器，收到四帧后才提交 HFI，输出为紧密 NV12，再复制到 IOSurface。
运行 `sudo /private/var/ngpu/bin/vpu-check-mac001 vt`，要求硬件解码、四个 PTS 和两平面像素匹配。
需结合 `[video vt]`、`[video job]` 和 `[video seq]` 确认实际 VPU 路径。
仅适用当前 320×240 AVC 测试流，不支持通用播放或编码。

第 26–27 版实机 VPU 解码成功，首次 Dbuf 未获回复，客户端退出。第 28 版提前分配
像素缓冲池时捕获 `SIGKILL namespace=28 code=0x105`（PAC 认证失败）。
第 29 版改用 arm64 客户端及 CF 类型字典回调，实机 `VT hardware=1`，
`VT NV12 PASS status=0 mask=f`。`macvideo29.txt` 确认 VT `in=4 out=4 errors=0`，
VPU `match=f pts=f bad=0 y=65/76/88/100`，四次 Dbuf 均返回 IOSurface，
会话关闭、PAS shutdown 成功。arm64 通过后未执行 arm64e 对照，不能归因于单一改动。

## MP4 与性能（第 30–37 版）

第 30 版 24 帧通过；第 31 版 320×240 MP4 实机 120 帧通过。第 32–34 版
720p 调整双阶段解码、COMV 和超时，第 35 版 120 帧通过。第 36 版 Cape PLL0
切至 576 MHz，首末两批分别用时 132/131 ms，VT 120 进 120 出，无丢帧；
单批 HFI 耗时不代表端到端帧率。

第 37 版按首个解码请求分配并绑定 VPU 内存；固件存活期间不扩大已绑定的映射。
每次冷启动只测一种尺寸。`sudo /private/var/ngpu/bin/movie-1080p-mac001`
测试 96 帧，`sudo /private/var/ngpu/bin/movie-4k-mac001` 测试 48 帧。
两段样片均为 60 fps 时间戳，分别每 12 / 8 帧一个 IDR。`checked` 是从读取样本
到完成回调及像素检查的实测吞吐量，不是显示刷新率。当前仍只接受已知 SPS/PPS
和有限批次，尚未验证高分辨率实机播放、多路并行和持续 4K60。

## SMMU 诊断

第七版 `macvideo7.txt` 的 `err=28` 来自 attach 阶段。该版调查使用了真实
SMMU，但 attach 错把新分配的 RAM 传给 MMIO 适配器，未实际激活。第八版
映射 `0x15000000`，锁内复查 ID、全部有效流及两个带 `0x400` mask 的 SID。
检查 `[video route] id0=4c017e71`、`[video ctx] phase=5 active=1 err=0`。
激活后队列和页表保持 wired。这里验证的是寄存器读回，不代表固件已访问队列。

第八版实测 `phase=0 err=28`，最后检查的 bank 67 为 `281ce716/0/0`。
第九版选 bank 时检查 `SCTLR.M`，编程库写零后仍要求整个寄存器读回零。
`[video banks]` 的 reserved/ enabled/ config 掩码分别表示保留或在用、M 置位、
CBAR/CBA2R 不符合条件；本机 bit 0 至 6 对应 bank 73 至 67，选中后停止扫描。

## HFI 与验收

**协议纠正：本机走 HFI Gen2。** 不要按 Iris2 / `vpu20_4v` 的名称推断为 Gen1。
[Ubuntu 设备项目的内核锁定文件](https://github.com/yzddmr6/xiaomipad-6pro-mainline/blob/24d5ccd89d46240e385611d8b81b07d96e849477/kernel/source.json)
指向 `yzddmr6/linux-sm8450-liuqin` 的 `liuqin-6.17` 分支。对应
[sm8450_data](https://github.com/yzddmr6/linux-sm8450-liuqin/blob/c25f056e0c20e7a9fd0632598909568005fdfc56/drivers/media/platform/qcom/iris/iris_platform_gen2.c)
使用 Gen2 命令和响应、`iris_vpu3_ops`、4 条 VPP 管线、`resume_without_payload=true`。
固件仍用本机 `vpu20_4v.mbn`。设备项目报告 V4L2 H.264 硬解，不代表编码已验证。
[QPRS-6 的 waipio-vidc.dtsi](https://github.com/QPRS-6/android_kernel_xiaomi_liuqin-6.6/blob/a0b69f03f7b74e22657ff67b9e6b23c28ff1b64a/arch/arm64/boot/dts/vendor/qcom/video/waipio-vidc.dtsi)
也匹配本机固件、SID 和寄存器预设。时钟应看同仓库 `drivers/clk/qcom/videocc-waipio.c` 的 Cape 分支。

`LiuqinHfi1.h` 的 `Session` 和 `init()` 是早期 Gen1 实验，不可提交给硬件。
当前探针只准备临时队列和页表。正式接入前须按 Gen2 复核队列布局和包长、
替换命令及响应处理。Gen2 一个队列项是带 header/packet 计数的字节流，队列索引
是字索引，写指针按包长递增，不是环形槽号。`iris_hfi_gen2_packet.c` 的
`SYS_INIT` 先填 `HFI_VIDEO_ARCH_LX`，再附 UBWC 参数；`sys_image_version`
是单独的请求。硬件门铃、中断和各资源接口尚未连接。
主机测试：

```sh
xcrun clang++ -std=c++17 -Wall -Werror -fsanitize=address,undefined device/package/tests/liuqin_hfi1.cpp -o migration/build/test-hfi1
migration/build/test-hfi1
```

后续依次验证电源及 SMMU、PAS 启动、SYS_INIT 回包、输入输出缓冲和
VideoToolbox 服务。`scripts/video-mac001.m` 默认模式允许系统选择编解码器；
`hw-encode` / `hw-decode` 各强制一侧硬件。必须在平板分别检查输出和
实际 VPU 帧完成记录，主机回环不能证明平板硬件能力。

## 第 45–60 版实测与限制

- 45–54：UHD 输出保留原始面，9 个固件槽轮换 24 个物理面；以
  `writeBytes` 写入 IOSurface，仍有一次像素复制。建表优化后约 1.76 ms。
- 55：受控 4K60 AVC 样片 720 帧全部通过，11.300 秒，平均 63.7 fps。
  这是解码吞吐，不能据此推断屏幕呈现帧率或任意网页码流兼容性。
- 56–57：QuickTime 首轮通过；解除累计 48 个任务限制，HFI 队列回绕后
  累计 161 个会话、2497 入/出。空闲 30 秒关机后再播失败。
- 58：空闲等待改用事件，保留 300 秒。未解决 PAS 关机后再次认证。
- 59：`macvideo59.txt` 中 UHD 首批 `rc=12`，分配阶段未完成，
  PAS 和 HFI 均未启动，VT 720 入、0 出。随后有 45 字节 AVC 配置，
  无对应成功解码记录。不能将绿屏归因于 VPU 输出的像素格式。
- 60（待实测）：提前保留 1114112 字节连续页表池。`[video setup]`
  的 `reserve` 是预留字节，`arena` 是按需申请字节，`step` 1/2/3/4
  分别表示开始页表分配、开始视频区分配、两者就绪、建表并验证完成。
  仅在队列尚未交付且 ENOMEM 时允许下一次请求重新冷启动。
  网页与 UHD 样片分开冷启动，首次申请后仍不能跨分辨率复用。

## 第 61–66 版：网页 AVC 和连续窗口

- 61–62：增加 VT 创建和启动诊断。OpenList 的一次请求为 1280×1024，
  原先在 `dsta` 返回 -12906。第 62 版 OTG 由机主确认可用。
- 64：按横竖屏长短边和对齐计算布局。实机该尺寸 `dsta=0`，但首帧
  462878 字节超过 128 KiB；181 入、0 出。65 版编译中止，未实测。
- 66：解码输入直接借用 VT 的 Annex B 数据，按实际切片总量扩容包，
  关闭 VT 会话时释放。单窗上限为宽×高×3，限制在 1–16 MiB；
  DMA 区在冷启动时按该预算映射，窗口内按 64 KiB 对齐分配各帧位置。
  只有所有输入地址归还、所有时间戳对应的输出齐全、命令已消费才换窗。
  视图输出须等 VT 重新交还捕获缓冲。这个版本不支持运行中更换 DMA 映射。
- 同一流换窗保留 HFI 会话和参考帧。短窗可由输入空闲触发，停滞时
  尝试 DRAIN，后续同流用 RESUME。对照 `[video flow]` 的 `sid`、
  `windows`、`continued`、`drains` 和 `[video vt]` 的 `in/out`。
  `windows` 记录进入窗口，不能单独证明解码成功。`[video job]` 的
  `sessions` 仍是完成的主机任务计数。跨窗参考、重排和暂停恢复待实测。

## 第 68 版：码流内参数和排空

第 66 版首帧在 NAL 筛选阶段被拒。原片 avcC 转 Annex B 为 26 字节，
IDR 则为 AUD、SPS、PPS、IDR，带内 SPS 为 32 字节而非容器的 14 字节。
初始化时选择完整带内参数组（44 字节），后续重复组按内容核对；
中途参数真正改变仍需重配。`tests/liuqin_avc_file.mm` 以 AVAssetReader
读取压缩样本，原片 6195 帧、106 个 IDR、517 窗、最大有效载荷 2126176
字节。此检查不执行 VPU 解码。

实机 `macvideo68.txt`：机主确认 Safari / OpenList 画面正常。命中带内
配置 `offset=32 bytes=44`，1280×1024 AVC 共 4705 入、4705 出、0 错误。
主播放 SID 2 连续 495 个窗口交付 4704 帧，另有首个单帧任务。
主播放 `decode_ms=29162 hfi_ms=28359`，`copy_ms=3314`，仍有像素复制。
启动后第 167–227 秒输出由 438 增至 4033，约 59.9 帧/秒，属 VT 交付速率。
本次未覆盖全片 6195 帧，也未触发停滞排空（`drains=0`）。

### 第 69–70 版：B 站灰屏与 VPU2 排空恢复

`macvideo682.txt` 的 1080p 流出现 245 窗、245 次停滞排空。第 69 版
接通解码顺序输出请求，记录 `order` 和画面 64 点亮度范围；在进入 HFI
之前关闭固件 vnode，并在关机通知时唤醒空闲线程。实机效果待确认。

第 70 版参考 [yudi 6d00bfc 的 VPU2 适配](https://github.com/a414339491-source/xiaomi-pad6max-macos/blob/6d00bfc/scripts/yudi_patches/video_venus.py)，
将所有 DRAIN 标志改成 3，跨窗等待 ACK 和 LAST 后仅向 BITSTREAM 发送
无载荷 RESUME。LAST 表示输出排空完成，不能据此推断 RAW 端口需要恢复。
`[video drain]` 按 SID 统计，sent 包含结束排空，ack 和 last 分别计数；
resumed 仅计排空后的恢复请求，input_resume_acks 还包含首次设置变更的
输入恢复确认。看门狗也抓取 SFR。若 drains 为零，本次播放不能验证
停滞恢复路径；需要对照画面、交付速率及固件错误，不能只看帧数。

实机 `macvideo70.txt`：机主反馈播放正常，VT 4638 入、4638 出、0 错误。
SID 1、2 分别交付 2805、1833 帧，均 `order=1 drains=0`。第 276–326 秒
交付 1500 帧（30 fps），末次采样亮度 33..255。此前逐帧排空现象消失；
此次未覆盖 DRAIN 后恢复。机主另行确认重启已不再卡壁纸。

### 第 71 版：跨会话换尺寸、减少一次 NV12 复制

取消首次尺寸相等检查，改为在 VT 协商及提交处核对实际映射容量。
旧会话 STOP 两端、收到 CLOSE 确认后，按下一条流的布局清理并发布数据区，
保留 HFI 环和 PAS。只支持串行重建会话，不是同一会话内的动态 PSC。
首条流不超过 1080p 像素数时申请 164 MiB（枚举该档最大 162.65625 MiB），
更大时申请 536 MiB；分配失败时按首条流所需容量重试。工作区仍为一次映射，
低档启动后超出容量的新流会在协商阶段被拒。没有改写活动 SMMU 页表。

除兼容旧诊断接口的 320×240 外，VT 改用借用的 Y/UV 视图；固件侧
9 个槽位配合最多 32 块原始面轮换，VT 归还前不能重用。仍然需要写入
IOSurface。主机 ASan/UBSan 覆盖 2782417 种尺寸及 12/16/24 帧窗口
各 500 轮复用；原片 6195 帧解析通过。实机待验证：同次启动先后播放
1080p、1280×1024、720p、1080p，再以 4K 开始新一轮切换，观察 SID、
输入输出、descriptor short、copy_ms 和实际画面。

跨平台参考：

- [FFmpeg AVC Annex B 转换](https://ffmpeg.org/doxygen/7.0/h264__mp4toannexb_8c_source.html)：
  容器参数与带内参数分开跟踪。
- [SM8550 IrisSession](https://github.com/UniXNU/QcomIris/blob/3944d594347d39c4723e6fb41ac37018483e13e5/src/IrisSession.c)：
  `HFI_CMD_DRAIN` 与 `HFI_BUF_FW_FLAG_LAST` / `HFI_INFO_HFI_FLAG_DRAIN_LAST`
  是两个端口的独立状态。恢复保留本机无载荷协议，不能照搬 VPU3 的载荷。
- [SM8750 piano](https://github.com/lenzhang/UniXNU-xiaomipad8pro)：
  参考 4K60 和 Main10 的回调、显示及软件回退验收。
- [SM8475 diting](https://github.com/royka1/diting-ubuntu/blob/main/docs/BRINGUP_STATUS.md)：
  对照 VPU2 固件差异、时钟和电源要求。
## 第 79–81 版：HEVC 可播放性查询

第 80 版 `compare-result-mac001-2.txt` 两种顺序下 HEVC 均为
`asset=0 track=0 decodable=0`，但 AVPlayerLayer 已就绪。`80.txt`
最后 798 入 798 出，另有两次打开忙；未知消息共 23 次，最后一条
`64636170` 为 `dcap`。仅在 `decs` 增加注册字段未能补全能力查询。
本机 VideoToolbox 的 `dcap` 请求用 SInt32 `,cod`，回复读取 `,dca`
属性列表。第 81 版在会话创建前独立应答 HEVC Main/Main10，新增
`[video dcap]` 计数。主机请求/回复往返及缺失 codec 测试通过；
第 81 版实机用户确认可以打开。`compare-result-mac001-3.txt` 两轮均恢复
Main/Main10 能力；三段 HEVC 与 H.264 对照全部 `asset=1 track=1 decodable=1`
且 `display=1`。播放后另建的 8 次默认 VT 会话有 5 次 `hw=1`，其余
3 次属性查询返回 -12900，不能据此判定此前 AVPlayer 的实际解码路径。

## 第 77–78 版：P010 行宽单位

`76.txt` 已通过 START 和 10-bit PSC。第 77 版按已提交的 DMA 地址匹配
RAW 槽，检查偏移与有效载荷范围。`77.txt` 首个返回为 slot=0、offset=0、
PTS=1，报告 50135040 字节，超过槽长 25165824，reject=3，未交付。
报告值恰为 `7680 × (2176 + 1088) × 2`。第 78 版按 QcomIris 的
dst_width 给 HFI 两个平面传对齐后的采样点数（3840），DMA 与 VT 使用
字节行宽（7680）。预期 25067520 字节；需实机核对返回值与连续出帧。

## 第 76 版：跨尺寸工作区与 Main10 参考面

合并未交付的第 75 版。按 QcomIris `iris_yuv_buffer_size_qc10c` 分开计算
10-bit 压缩参考面和线性 P010 输出面，独立提交长度及地址。HEVC BIN
宽高按 16 对齐，大图内部 scratch 每块 8 MiB。RAW 接受精确长度或
末尾补齐至 4 KiB，仍核对 DMA 地址、上限与时间戳。

首次 VT 启动在 PAS 前尝试 640 MiB，内存不足才退回分档和精确布局；
`[video alloc] total=671088640` 表示可跨档串行切换。小流首播会比
之前 208 MiB 档占用更多内存。主机枚举 2782417 种尺寸，Main10 最大
659423232 字节；H.264 6195 帧、HEVC 720 帧窗口规划通过。实机待测。

## 第 75 版：HEVC COMV 修正（构建中止，合入 76）

`74.txt` 首个 3840×2160 Main10 请求通过 hvcC 检查，但 START port 1
报 `Attach fail reason 7`，固件计算 `0x375f000`，分配 `0x2a00000`。
此时尚无 PSC 和 RAW 输出，随后 PAS 已关闭。按 Linux Iris
`hfi_buffer_comv_h265d` 的 16×16 块公式分别计算 HEVC 和 AVC 布局，
HEVC 8/10-bit 共用 COMV 规则；3840×2160 七张图加尾部余量后对齐至
56 MiB。主机 2782417 种尺寸的 Main10 最大布局为 723910656 字节，
低于 704 MiB 上限。需实机核对 PSC、P010 回传与 VT 交付。

## 第 74 版：Main10 / P010 实验

Main10 4:2:0 的两路位深都必须是 10。Gen2 DECODE_HEVC、深度
`0xa000a`、线性 P010（3），字节行宽按 256 对齐，Y 行数按 32 对齐。
P010 每窗最多 4 帧，9 个固件输出槽加 3 个替换面。320×240 使用旧
诊断接口的紧凑 NV12 存储，尚不接受 P010。输出 x420/xf20 时保留
16 位容器，相同行距可直接分平面写入。`[video codec]` 记录请求位深、
固件上报位深、行宽，需结合 `[video raw]` 和 `VT hevc=1 p010=1` 核实。

首次启动按面积预留 208/704 MiB，分配不足按实际布局重试。小档启动后
仍无法在线增长到 UHD。仅在旧会话空闲且无在途帧时让位；新会话最多
额外等 120 ms 处理关闭交叠，不是并行 HFI。测试先开 2160p Main10，
再开 1080p Main10、Main 8-bit 和 AVC。主机两段 Main10 各 180 帧、
Main 8-bit 360 帧及 H.264 6195 帧通过解析和窗口规划，实机待验证。

## 第 73 版：HEVC 首次实机输出

`73.txt`：SID 1 的 PSC 为 640×360，min-out=9，`VT hevc=1` 到第
1090 窗仍为 rc=0。销毁时 1091 入、1090 出、1 待处理。未见 1080p
HEVC 的 PSC，不能据此确认 360 帧测试片已走硬解。4K hvc1 两次均为
profile=2、depth=10/10，格式检查返回 -12910。1080p avc1 在 HEVC
仍运行时请求打开，单一 occupied 锁返回 EBUSY (16)，VT 返回 -12911。

## 第 72 版：HEVC Main 8-bit 解码实验

沿用第六轮 7 GB 内存布局。VT 发布 `hvc1`，接受 `hvc1` / `hev1` 的
Main 8-bit 4:2:0 配置。批次携带独立 codec 标记，HEVC 使用 Gen2
DECODE_HEVC=3 和含 TIER 的八项 PSC，首窗检查 VPS/SPS/PPS 与随机访问帧。
继续使用 NV12 输出；Main10、硬编码、多路并发尚未接通。

主机 VideoToolbox 生成 12 帧 HEVC，驱动 Annex B 解析及截断输入测试通过；
原 H.264 文件 6195 帧、517 窗回归通过。实机请先用 QuickTime 播放
HEVC Main 8-bit，再切 H.264，核对 `VT window hevc=1`、VT 帧数和 HFI 返回。
主机编解码结果不能证明平板 VPU 已输出。

