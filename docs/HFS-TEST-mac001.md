# mac001 HFS 实机测试说明（只写 `hfs`，绝不碰 `userdata`）

## 安全边界

- 目标 GPT 分区：**`hfs`**，LUN 0 LBA `53343227..61731834`，32 GiB（4096 B LBA）。**这是 8 GiB 测试机的分区布局；其它机器/12 GiB 机型必须重新确认自己的 `hfs` LBA。**
- **Android 使用的 `userdata` 分区完全不读取、不写入、不格式化。** 本仓库不提供 `fastboot flash userdata` 命令或镜像。
- 平板 GPT、`boot` / `boot_a` / `boot_b` 均不修改；只通过 `fastboot boot` 临时进入 macOS，重启后仍进入 Android。
- `hfs` 上原有的 iPadOS SHNGROOT 内容会被 macOS 根镜像替换；这是 `hfs` 测试分区，不是 Android `userdata`。

## 主机侧布局

```text
hfs (32 GiB, GPT partition "hfs")
┌──────────────────────────────────────────────────────────────────┐
│ LBA 53343227        SHNGROOT v1 manifest (4 KiB)                 │
│ +1 MiB              OS / SystemOS / App 只读窗口                  │
│ 根镜像终点 LBA 57607419 (16.27 GiB)                               │
│                         ... 保留未用间隙 ...                      │
│ 尾部                Data overlay 窗口（SHNGDATA，data-persist=2）  │
│ 最后 1 GiB          尾部保留（log 不写根镜像之外的内容）            │
└──────────────────────────────────────────────────────────────────┘
```

- 根分区由启动参数 `ufsroot=hfs` 选择；`ShengUfs` 只在该分区内读写。
- 持久化 Data 以 14 GiB Data seed 为不可变基础；修改页由 `data-persist=2` 写入 `hfs` 尾部 overlay。
- 首次启动用带 `data-reset=1` 的 init 镜像初始化 overlay；之后用普通镜像。
- 所有 root policy 签名与根窗口摘要由内核构建阶段校验；不要重复审计/回读镜像。

## 镜像文件

| 文件 | 用途 |
| --- | --- |
| `images/hfs-root-liuqin-mac001.simg` | 写入 `hfs` 的 Android sparse 根镜像（逻辑约 16.27 GiB） |
| `images/shim-boot-liuqin-mac001-hfs-init.img` | 首次初始化 Data overlay（`data-reset=1`，会重置 `hfs` 内 Data） |
| `images/shim-boot-liuqin-mac001.img` | 正常持久化启动 |
| `releases/liuqin-mac001.tar.xz` | 源码/设备树/脚本/文档（不含 Apple 二进制、IPSW、Data seed、构建缓存） |

镜像大小/字节数以 `scripts/verify-hfs-mac001.py` 的实际输出为准，不在文档里写死。

## 实机命令（机主执行；仅 `hfs`）

```sh
# 可选只读检查（8G 测试机期望 34359738368）
fastboot getvar partition-size:hfs

# 1) 只写 hfs
fastboot flash hfs /Volumes/share/hfs-root-liuqin-mac001.simg

# 2) 首次初始化 hfs 尾部 Data overlay（会重置 hfs 内 Data）
fastboot boot /Volumes/share/shim-boot-liuqin-mac001-hfs-init.img

# 3) 初始化后正常持久化启动
fastboot boot /Volumes/share/shim-boot-liuqin-mac001.img
```

**严禁 `fastboot flash userdata`、严禁刷 `boot`、严禁改 GPT。**

## 预期屏幕/日志

- shim 屏幕：`PAYLOAD LIUQIN03 macOS 27.3`、`PHYSBASE 840000000`（8 GiB）、`VIRT fffffff004000000` 等。
- 视频调试镜像开启 XNU `-v`，保留 `SHIM_QUIET=1` 和 `log=1`，不传 `vc-text=1`。
- 启动后如果图形界面正常，应看到桌面、菜单栏；Wi‑Fi/蓝牙/音频/触摸/显示/NativeMetal 按已知状态工作。
- 如失败，保留屏幕最后内容并运行 `scripts/read-logs-mac001.sh` 抓日志。

## 当前验证状态（2027-01-01）

- [x] 16K XNU 内核、shim payload、SHNGROOT 根镜像、sparse、Data overlay、`fastboot flash hfs` + `fastboot boot` 全流程在 8 GiB 实机跑通。
- [x] Wi‑Fi、蓝牙、音频、触摸、显示、NativeMetal V2、GPU 写屏等已在该路线使用。
- [x] 双电量计认证 + 小米 90W UVDM 握手通过（desk129/130）；实际低电量 67W 功率仍待验证。
- [x] VPU2 + VideoToolbox AVC 硬解通过（4K60 AVC 720 帧；Safari/OpenList、QuickTime、哔哩哔哩实机使用）；HEVC Main/Main10 仅完成能力查询与打开验证，实际 VPU 出帧路径待确认。
- [x] USB OTG Host 由机主实机确认可用。
- [ ] 图标/玻璃层条纹（见 `README.md` 已知问题 1）。
- [ ] 电量计异常、Apple 互联、硬件编码与 HEVC 实际 VPU 出帧路径、微信提示无空间等（见 README 已知问题）。
- [ ] 实验内存变体完整回归（`memory-mpss` 已达 7164 MiB / 7 GB；高内存压力下的视频并发、音频、休眠待测）。
- [ ] 12 GiB 适配（见 `docs/12G-ADAPT.md`）。

## 常见问题

- **Data overlay 初始化失败/要重来**：可再次 `fastboot boot` init 镜像（会重置 `hfs` 内 Data），随后用普通镜像启动。
- **只改了内核/package 或 payload**：不需要重刷 `hfs` 根镜像（除非根镜像本身也变了），只重新 `fastboot boot` 新启动镜像。
- **换了别的目标分区**：按 `docs/BUILD-mac001.md` 的“分区目标与写入位置”同步修改 `board.toml`、`ufsroot`、校验脚本和刷机命令；绝不要刷 `userdata`。
