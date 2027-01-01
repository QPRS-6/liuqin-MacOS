# liuqin macOS 27.3（mac001）状态

更新时间：2027-01-01

## 目标与约束

- 设备：Xiaomi Pad 6 Pro（liuqin，SM8475，Adreno 730）
- **8 GiB 基线已验证**；12 GiB 为独立适配分支，未验证（见 `docs/12G-ADAPT.md`）
- 系统：macOS 27.3（26C5035r），XNU 12377.121.6 + 本地补丁；16 KiB CPU 页 / 4 KiB GPU SMMU
- 启动：shim 直接拉起 XNU（LIUQIN03），只 `fastboot boot`，不刷 `boot`，不改 GPT
- **存储：只写 GPT 分区 `hfs`（32 GiB，LBA `53343227..61731834`，8G 测试机）。Android `userdata` 绝对不碰。**

## 已验证（8 GiB）

- 根镜像 `hfs` 刷写 + init/普通 shim 启动 + Data overlay 持久化
- Wi‑Fi、蓝牙、音频（4 扬/耳机）、触摸、显示/背光、GPU 写屏
- NativeMetal V2（A730 IJ_LINEAR、PSO 芯片号、VFT/函数指针、Apple 归档兼容、YCbCr GPU CSC 等）
- CPU/GPU 动态调频（GPU 220–900 MHz；desk109 CPU 交互升频）
- VPU2 + VideoToolbox AVC 硬解：4K60 AVC 样片 720 帧回归通过；Safari/OpenList、QuickTime、哔哩哔哩等实机播放场景已使用
- USB OTG Host：DWC3 Host 初始化与 xHCI 已合入，机主实机确认可用（视频第 62 版）
- 充电认证：双电量计 HMAC（`gauge-verified=3`，需认证期间独占 XM 通道）+ 小米 90W 头 UVDM 握手（`adapter-id=0x7561`、`apdo-max/power-max=67`、`pd-verified=1`）。低电量实际 67W 功率待验证；81% 时 `fast-mode=0` 为高电量收流。

## 部分验证与实验

- **HEVC**：VideoToolbox 已提供 Main/Main10 可解码能力，AVPlayer 可打开并识别 HEVC 与 H.264 对照样本（`asset=1 track=1 decodable=1 display=1`）；实际 VPU 出帧路径、Main10/P010 输出尚未确认，硬件编码未接通，详见 `docs/VIDEO-mac001.md`。
- **内存扩展**：默认/init 镜像仍为 5886 MiB；实验 `memory-*` 变体中 `memory-mpss` 实机达到 7164 MiB（关于本机显示 7 GB），386 秒稳定性检查通过，但高内存压力下的硬解、音频和休眠恢复尚未回归。详见 `docs/MEMORY-mac001.md`。

## 当前工作树状态（video87）

- 图标/玻璃层条纹仍未确认修复（见已知问题 1）。
- Metal：已重新启用 Buffer/Texture 按大小档位复用和 Air 归档目录计数快速路径；非 EX root BO 释放改为由 GPU completion fence 延迟处理；Apple 容器归档不再注册空目录。`gpu-dcvs-min=1`（220 MHz 空闲下限）保持。
- 视频诊断：`device/board.toml` 默认带 `-v`，仍不传 `vc-text=1`；`SHIM_QUIET=1`、`log=1`、`ethernet=1` 等基线保留。
- 充电认证（desk129/130）及其他内核/设备包修改保留。

## 已知问题（未解决）

1. 固定系统图标/玻璃层横向条纹（菜单栏电池/Wi‑Fi、通知图标、桌面小组件小图标、System Settings 的 Weather）：截屏可见，点一下/重绘暂时恢复，过会再出现。已排除 desk131–136 的回退组合、`/tmp/nm_disable_ws_apple4`，GPU 空闲下限 220 也只是相关性待验证；video87 重新启用了按大小档位复用/延迟释放等优化，是否影响该问题尚无结论。下一步见 `AGENTS.md` §6（Settings 进程试 `NATIVE_METAL_DISABLE_UBWC` 等）。
2. 电量计不正常。
3. Apple 互联（AirDrop/接力/Continuity）不可用：缺 AWDL 数据面与蓝牙 LE advertising/Continuity。
4. 视频边界：AVC 硬解已可用；HEVC Main/Main10 仅完成能力查询/打开验证，实际 VPU 出帧路径、Main10/P010 与多路并发未确认；硬件编码未接通。
5. 微信提示无空间。
6. Safari/Finder 缩放为 WebKit/AppKit CPU 软件光栅化限制。
7. Edge Skia Graphite/Dawn 慢，已用关闭 Graphite 规避。
8. 睡眠后 Wi‑Fi 不发包（旧报告，未确认）。
9. 默认/init 镜像仍为 5886 MiB；实验 `memory-*` 变体最高已到 7164 MiB（显示 7 GB），高内存压力、视频并发、音频和休眠未回归，不能替代默认基线。
10. 12 GiB 未适配/未验证。

## 关键产物与路径

- `shim-boot-liuqin-mac001.img`：正常持久化启动
- `shim-boot-liuqin-mac001-hfs-init.img`：首次初始化（`data-reset=1`）
- `hfs-root-liuqin-mac001.simg`：根镜像 sparse
- `liuqin-mac001.tar.xz`：源码发布包
- `/Volumes/share/`：机主共享目录（只放当前镜像/tar，不删除其他旧文件）

## 测试命令（机主执行，仅 hfs）

```sh
fastboot getvar partition-size:hfs
fastboot flash hfs /Volumes/share/hfs-root-liuqin-mac001.simg
fastboot boot /Volumes/share/shim-boot-liuqin-mac001-hfs-init.img
fastboot boot /Volumes/share/shim-boot-liuqin-mac001.img
```

日志：设备端 `bash scripts/read-logs-mac001.sh --full`；主机端 `bash scripts/read-build-logs-mac001.sh errors`。
