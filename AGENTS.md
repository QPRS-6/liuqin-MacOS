# AGENTS.md — liuqin macOS 27.3（mac001）交接说明

先读本文件和 `README.md`。本仓库是 **Xiaomi Pad 6 Pro（liuqin / SM8475 / Adreno 730）** 运行 **macOS 27.3（26C5035r）** 的 shim 启动路线；**只做 macOS**，与 iPadOS 的 `speaker257` / `speaker258` / `~/liuqin-unixnu` 无关，禁止为了本项目修改任何 iPadOS 或公共上游工作树。

## 1. 绝对约束（不可违反）

1. **存储安全**：只允许操作机主指定的 GPT 测试分区 `hfs`。**绝不读取、写入、格式化 Android `userdata`**；不刷 `boot`；不改 GPT；不生成刷机脚本。
2. **实机测试**：只使用 `fastboot boot <image>`（或机主明确要求重置 Data 时用 init 镜像）；`fastboot flash hfs ...` 只写在文档里由机主执行。禁止 `fastboot flash userdata`。
3. **备份**：覆盖/备份文件用 `cp -X` 或 `cp -Xn`；不删除共享目录 `/Volumes/share` 中其他文件；不修改旧日志；不运行额外 `shasum`/`sha256`、镜像回读或重复审计。
4. **命名**：镜像/源码统一 `mac001`（如 `shim-boot-liuqin-mac001.img`），不要用别的代号。
5. **启动参数**：总长 ≤ 1000 字节；新增内核开关优先放 `device/package/BootWatchdogPolicy.c` 的 `PE_builtin_boot_args`；用户态读取的开关必须放 `cmdline`。
6. **保留项**：`SHIM_QUIET=1`；视频调试阶段按机主要求传 `-v`，不传 `vc-text=1`；保留 `log=1`、`ethernet=1`、5886 MiB（8 GiB 模型）、横屏、GPU 写屏；GPU 最高 900 MHz、最低 220 MHz OPP 与 CPU/GPU 原生动态调频；desk109 的 CPU 交互升频；功耗偏好低功耗：小核后台/中断、中核前台，不接受轮询掩盖触摸。
7. **停止项**：不要再继续调 CPU/温度阈值（desk110 热阈值 +4°C 已取消并回退）。Edge 的 Skia Graphite 路径很慢，用户已通过关闭 Graphite 规避，不优先优化该路径，优先补全 NativeMetal 能力。
8. **真实性**：不能伪造成功/用关闭功能冒充修复；未实机验证的步骤必须明确标注“未验证”。发现错误先记录日志/证据再下结论。
9. **12G / 8G 分离**：8 GiB 是已验证基线，不要为了试 12 GiB 改默认 8 GiB 参数；12 GiB 必须单独分支/变体适配（见 `docs/12G-ADAPT.md`）。

## 2. 当前交付状态

- **8 GiB（已验证基线）**：可构建、启动到 macOS 桌面；Wi‑Fi/蓝牙、音频、触摸、显示、NativeMetal V2 已使用。
- **视频**：VPU2 + VideoToolbox AVC 硬解已实机使用（4K60 AVC 720 帧回归通过，Safari/OpenList、QuickTime、哔哩哔哩等场景正常）。HEVC Main/Main10 已通过 VideoToolbox 能力查询和 AVPlayer 打开验证，但实际 VPU 出帧路径、Main10/P010 输出尚未确认；硬件编码未接通。详见 `docs/VIDEO-mac001.md`。
- **内存**：默认/init 镜像保持 5886 MiB；实验性 `memory-*` 变体最高（`memory-mpss`）已实机达到 7164 MiB（关于本机 7 GB），但高内存压力下的视频并发、音频与休眠尚未回归。不要因此修改默认 8 GiB 参数。
- **当前 Metal 源码状态（video87）**：图标条纹仍未确认修复；已重新启用 Buffer/Texture 按大小档位复用和 Air 归档目录计数快速路径，非 EX root BO 的释放改为由 GPU completion fence 延迟处理，Apple 容器归档不再注册空目录。`device/board.toml` 保持 `gpu-dcvs-min=1`（220 MHz 空闲下限，已验证基线）。
- **USB OTG**：DWC3 Host 初始化与 xHCI 支持已合入，机主已确认可用（`usb=1`）。
- **快充**：`ShengChargeAuth` 已按 liuqin 协议重写；双电量计认证通过（`gauge-verified=3`）需要认证期间独占 PMIC GLINK XM 通道（desk129 修复）；对小米 90W USB‑A 特殊口 + 原装 A‑C 线，desk130 已实测 `adapter-verified=1`、`host-ready=1`、`adapter-id=0x7561`、`apdo-max/power-max=67`、`pd-verified=1`。81% 电量时 `fast-mode=0`、输入约 14W 属高电量收流；低电量实际 67W 还待验证。当前 `ChargePdMark` 只在真正 `real_type=PD_PPS(8)`、`SNK_Ready(31)` 且 PDO2 有效时才允许标准 PPS 放行。
- **分区**：GPT `hfs` 32 GiB（LBA `53343227..61731834`，4096 B）。根的 SHNGROOT 镜像和 Data overlay 都在 `hfs`；`ufsroot=hfs`、`data-persist=2`。**Android `userdata` 绝对不碰。**

## 3. 仓库结构与外部依赖

- `device/`：liuqin 设备树/内核驱动/用户态包（`board.toml`、`package/ShengBattery.cpp`、`ShengChargeAuth.*`、`LiqinTelemetry.cpp`、`package/LiuqinVideoProbe.cpp`、`VtHost.cpp`、`VtParavirt.cpp`、`drivers/ShengUfs/`、`drivers/LiuqinAdreno/` 等）。
- `core/UniXNU/`：固定核心 `8542980` + 本地修改及子模块源码（16K CPU 页、XnuPrelink、macOS 27.3 profile 等）。`.git` 已被移到外部 `refs/_nested_git_meta`，这里作为普通源码树提交。
- `migration/`：UniXNU 迁移期构建树（NativeMetal 构建脚本、profile、Mesa 补丁记录）；`migration/drivers/NativeMetal` 是当前工作版 NativeMetal V2 源码。
- `shim/`、`shim-tools/`：LIUQIN03 payload/shim loader、ADT/mkpayload_v3。
- `scripts/`：`build-all-mac001.sh`、`check-deps-mac001.sh`、`read-logs-mac001.sh`、`read-build-logs-mac001.sh`、`make-data-seed-mac001.sh`、`verify-hfs-mac001.py`、`make-hfs-simg-mac001.py`、`make-release-mac001.py`、`vpu-check-mac001.c`、`movie-mac001.m` 等。
- `docs/`：状态与构建文档，以及视频 `VIDEO-mac001.md`、内存 `MEMORY-mac001.md`、OTG `OTG-mac001.md` 和 12G 适配说明。
- `firmware/liuqin-abl.dtb`：ABL DTB（已从原 iPadOS 工作区复制进本仓库，不再依赖外部路径）。
- `env.sh`：可移植环境，所有路径从自身位置推导，不含 `/Users/zrx` 或 iPadOS 路径。
- 外部依赖的完整列表、版本与安装方法：**`docs/EXTERNAL-DEPS.md`**。首次构建前必须执行 `bash scripts/check-deps-mac001.sh`。

构建目录/大文件（`images/`、`logs/`、`core/UniXNU/out/`、`build/`、`migration/build/`、`migration/.cache/`、`refs/`、Mesa/DATA/IPSW/固件）已 `.gitignore`，不入库。

## 4. 构建与实机流程（8 GiB）

```sh
source ./env.sh
bash scripts/check-deps-mac001.sh
# 首次：按 docs/BUILD-mac001.md 生成 Data seed
bash scripts/make-data-seed-mac001.sh
bash scripts/build-all-mac001.sh
```

构建产物：

- `images/shim-boot-liuqin-mac001.img`：正常持久化
- `images/shim-boot-liuqin-mac001-hfs-init.img`：`data-reset=1`，首次初始化（会重置 `hfs` 内 Data）
- `images/hfs-root-liuqin-mac001.simg`：根镜像 sparse
- `releases/liuqin-mac001.tar.xz`：源码发布包

实机（只给机主命令，不写刷机脚本）：

```sh
fastboot getvar partition-size:hfs      # 期望 34359738368
fastboot flash hfs images/hfs-root-liuqin-mac001.simg
fastboot boot images/shim-boot-liuqin-mac001-hfs-init.img
fastboot boot images/shim-boot-liuqin-mac001.img
```

**改了内核或 `device/package`（含 `ShengBattery.cpp`/`LiqinTelemetry.cpp`）会改变 Legacy display archive 指纹，必须完整重跑内核构建并把 `desktop-addon.bin`/`owner-trust.bundle` 一起更新**。只改内核参数/设备包时可 `SKIP_METAL=1 bash scripts/build-all-mac001.sh`；改 NativeMetal 时必须重编 `migration/drivers/NativeMetal` 插件并重跑 `scripts/native-runtime-mac001.py --wireless`。

## 5. 12 GiB 机型（单独适配）

**12 GiB 未验证。** 不要复用 8 GiB 的 `owned_memory_size=0x13fe00000`、`phys_base=0x840000000`、`--liuqin-8g`、`window_end=0x97ff00000` 或 `verify-hfs-mac001.py` 的 5886 MiB 断言。

完整步骤与 12 GiB 候选内存布局见 **`docs/12G-ADAPT.md`**。接手时要点：

1. 建独立分支/变体（如 `12g-wip` 或 `RAM_VARIANT=12g`），保持 8 GiB 基线不动。
2. 从 12 GiB 实机确认内存拆分（上游 iPadOS 记录：高 DRAM `0x800000000..0xA80000000`；Low 768 MiB；HYP 256 MiB；Outside 2686 MiB；Guard 2 MiB；Main 6 GiB + 384 MiB UEFI headroom）以及 `hfs` 的真实 GPT LBA；不要照抄 8G LBA。
3. 修改：`device/board.toml`（owned_memory_size、hfs LBA、ufsroot）、`shim-tools/mkpayload_v3.py`（新增 `--liuqin-12g`，不要改 `--liuqin-8g` 语义）、`scripts/build-payload-variant-mac001.sh`（12G DRAM 参数/outside 多段）、`scripts/verify-hfs-mac001.py`（12G 断言）、文档。
4. 检查 `core/UniXNU` 的 XNU outside-memory adoption 是否支持多段 `darwinboot-memory-outside`（8G 只用 1 段；12G 需要 768+2686 MiB 两段）；不足则移植验证。
5. 主机 verify 通过后，12G 实机只操作确认过的 `hfs` 分区；用 `scripts/read-logs-mac001.sh` 抓日志，验证无 SMMU/page fault、可用内存约 9.37 GiB（目标值，以实测为准）、持久化正常、8G 不受影响。

## 6. 当前已知 Bug（接手优先看）

1. **固定系统图标/玻璃层横向条纹（未解决）**
   - 现象：刚开机或运行中，菜单栏电池/Wi‑Fi、通知图标、桌面小组件小图标、System Settings 的 Weather 图标出现横向条纹；`screencapture` 截屏可见；深色模式无效；点一下电池/刷新重绘暂时恢复，过一会再次出现；固定这几个元素。
   - 已排除：desk131 关 Texture 按大小复用、desk132 YCbCr CSC 首次等待、desk133/134 归档快速路径与 YCbCr 回退、desk135/136 回退到 desk117/116（仍花）；`/tmp/nm_disable_ws_apple4` 关闭 WindowServer Apple4 路径（未消失）；GPU 状态查得空闲 220 MHz（desk137 将 `gpu-dcvs-min` 改 2 只是诊断，尚未回归，后已回退为 1）。
   - 未完成的关键测试：在 Settings 进程禁用 UBWC 看 Weather 图标是否恢复：
     ```sh
     launchctl setenv NATIVE_METAL_DISABLE_UBWC 1
     killall "System Settings" 2>/dev/null
     open -a "System Settings"
     # 观察后：launchctl unsetenv NATIVE_METAL_DISABLE_UBWC
     ```
     还可在 Settings 试 `NATIVE_METAL_DISABLE_TILED_MIPS=1`、`NATIVE_METAL_DISABLE_ASTC=1`、`NATIVE_METAL_DISABLE_MULTI_DRAW=1`，或用 `NATIVE_METAL_ICON_DIAG=1` 打日志（见 `NativeAdrenoMetalV2.mm` 的 icondiag）。
   - 重点怀疑：desk111–115 的 binary archive/function pointers/VFT 静态表（32 location 全部填同一组 linkedFuncs，可能对动态 VFT 顺序不对）、UBWC/纹理布局、IOSurface 缓存同步、旧 air cache（Data 重置会清 `/private/var/tmp/NativeAdrenoMetal.cache`）；不要在没有证据时继续盲改 CPU/GPU 频率。
2. **电量计异常**：当前存在电量计读数/状态不正常；结合 `ShengBattery.cpp`、`ShengChargeAuth.c`、`LiqinTelemetry.cpp` 与 `ioreg -c AppleSmartBattery`/`LiqinTelemetry` 日志排查。注意认证期间必须独占 XM 通道，不能重新引入电池属性轮询插入 verify_digest SET/GET 窗口。
3. **Apple 互联（AirDrop / 接力 / Continuity）**：缺 `awdl0` 数据面与蓝牙 LE advertising。参考 `https://github.com/tianang051-art/WCN6855-macOS` 不能直接用在 liuqin（OpenCore/Lilu、`IO80211Family`、macOS 26.7 25G 构建校验、本路线用自定义 `LiuqinWifi` + `ShengEthernet` 伪装 IO80211）。计划：移植上游 sheng 的 `WifiAwdl.cpp/.h/WifiAwdlCore.h` + Ath12kWifi 新 `nw_wifi_awdl_*` ABI，启用 `awdl=1`；蓝牙侧补 LE advertising/Continuity（参考 `-qcaadv`/`-btlfxboardid`/`-btlfxlemask`）。
4. **视频编解码边界**：AVC 硬解已在实机使用；HEVC Main/Main10 仅完成 VideoToolbox 能力查询和打开验证，实际 VPU 出帧路径、Main10/P010 输出与多路并发尚未确认；硬件编码未接通。详见 `docs/VIDEO-mac001.md`。
5. **微信提示无空间**：排查 Data seed/overlay 容量、HFS 分区容量上报、APFS 可用空间/磁盘检查（不要用改小镜像或删除其他分区数据来“解决”）。
6. **Safari/Finder 缩放慢**：WebKit/AppKit CPU 软件光栅化（`CA::OGL::SW`/CoreText），不是 Metal 驱动问题，暂不优先。
7. **Edge Skia Graphite 慢**：用户已关 Graphite 走 ANGLE Metal Ganesh；不优先优化 Graphite/Dawn。
8. **睡眠后 Wi‑Fi 不发包**：旧报告未确认，待复现与日志。
9. **默认内存上限**：默认/init 镜像仍为 5886 MiB，不能把实验 `memory-*` 变体当作默认基线；`memory-mpss` 已实机达到 7164 MiB（显示 7 GB），但高内存压力、视频并发、音频与休眠尚未回归。
10. **12 GiB 未验证**：见上。

## 7. 诊断命令与脚本

设备端（macOS Terminal；可用 SSH `ssh unixnu@<ip> 'bash -s' < scripts/read-logs-mac001.sh`）：

```sh
bash scripts/read-logs-mac001.sh --full -o /Volumes/share/mac001-logs.txt
ioreg -c LiqinTelemetry -r -l -w0 | grep '"charger-' | sort
ioreg -c AppleSmartBattery -r -l -w0 | grep -E 'ExternalConnected|IsCharging|CurrentCapacity|Amperage|InstantAmperage|Voltage|AdapterDetails|PowerTelemetryData'
```

主机端构建日志：

```sh
bash scripts/read-build-logs-mac001.sh list
bash scripts/read-build-logs-mac001.sh errors
bash scripts/read-build-logs-mac001.sh tail logs/build-kernel.log
```

关键代码位置：

- 内核参数/内存/ADT：`device/board.toml`、`device/package/BootWatchdogPolicy.c`、`shim-tools/mkpayload_v3.py`、`scripts/build-payload-variant-mac001.sh`、`scripts/verify-hfs-mac001.py`
- HFS/根分区：`device/drivers/ShengUfs/RootLayout.h`、`NativeUfs.cpp`、`core/UniXNU/scripts/unixnu/userdata.py`、`scripts/make-hfs-simg-mac001.py`
- 充电/电量：`device/package/ShengChargeAuth.c/.h`、`ShengBattery.cpp`、`LiqinTelemetry.cpp`、`device/drivers/LiuqinAdreno/PongAdrenoPlatform.cpp`
- GPU/NativeMetal：`migration/drivers/NativeMetal/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm`、`cpp/pm4-a740/src/sysmem_3d.cpp`、`emitter.cpp`、`rust/native-metal-v2-ffi/src/lib.rs`
- 视频：`device/package/LiuqinVideoProbe.cpp`、`LiuqinVideoService.cpp`、`VtHost.cpp`、`VtParavirt.cpp`、`IrisMedia.h`、`VtWire.h`；说明 `docs/VIDEO-mac001.md`；诊断脚本 `scripts/vpu-check-mac001.c`、`movie-mac001.m`、`check-hevc-mac001.m`
- 无线：`device/package/ShengEthernet.cpp`/`WifiNet.cpp`/`LiuqinWifi`、蓝牙包
- shim：`shim/loader.c`、`shim-tools/mkpayload_v3.py`、`scripts/pack-shim-mac001.sh`

## 8. 交接检查清单

- [ ] `source ./env.sh && bash scripts/check-deps-mac001.sh` 通过（或明确记录缺失项）
- [ ] 修改后 `bash scripts/build-all-mac001.sh` 完整构建，`ALL HOST CHECKS PASS`
- [ ] 产物只操作 `hfs`，不提供刷机脚本，不碰 `userdata`
- [ ] 实机结果带日志/截图证据；未验证项不写成已验证
- [ ] 新 bug 更新 `README.md` 与 `docs/STATUS.md`
