# 外部依赖（mac001）

本仓库**不依赖、不引用 iPadOS 仓库**（`speaker257` / `speaker258` / `~/liuqin-unixnu`）。构建只需要本仓库源码 + 下面列出的主机工具 + Apple IPSW/设备固件。

## 1. 主机与验证环境

当前 8 GiB 镜像实际验证环境：

- 主机：macOS 26.7.3（x86_64 VM）
- Xcode 26.6（含 macOS SDK、iPhoneOS 26.5 SDK、`xcrun`、`clang/ld-classic/ar/codesign`）
- Python 3.12（系统/Framework Python 即可）
- Rust：`rustup` + `stable` 工具链（x86_64 验证；Apple Silicon 用对应的 `aarch64-apple-darwin` 工具链理论可用但未验证），带 `llvm-tools-preview`（提供真正的 `llvm-objcopy`）和 `rust-src`
- 当前镜像：macOS 27.3 **26C5035r**（XNU 12377.121.6 源码 + 本地 16 KiB CPU 页/补丁）

> `env.sh` 不再包含任何 `/Users/zrx`、`~/liuqin-unixnu`、`~/liuqin-metal` 路径；所有路径从脚本所在位置推导。

## 2. Homebrew 工具

推荐先安装 Homebrew（Apple Silicon `/opt/homebrew`，Intel `/usr/local`）：

```sh
brew install bison dtc cmake ninja mtools p7zip llvm lld glslang blacktop/tap/ipsw
```

| 工具 | 用途 | 备注 |
| --- | --- | --- |
| `bison >= 3.7` | Mesa IR3 parser | Xcode 自带 bison 太旧；`/opt/homebrew/opt/bison/bin` 需在 PATH（`env.sh` 已加入） |
| `dtc` | 设备树处理 | |
| `cmake`、`ninja` | Mesa / EDK II / 主机工具构建 | |
| `mtools` | 生成 FAT payload | |
| `7z` / `7zz`（p7zip） | 从 payload FAT 解出 `EFI/UniXNU/Payloads/*` | |
| `llvm` | `llvm-objcopy`、`clang` 等 | `env.sh` 还优先使用 rustup llvm-tools 的 `llvm-objcopy` |
| `lld` | shim 的 aarch64 ELF 链接（`ld.lld`） | `env.sh` 自动找 `ld.lld`；也可 `export LLD=/path/to/ld.lld` |
| `glslangValidator`（glslang） | Mesa Turnip 构建 | `tools/glslc` 只是兼容包装，调用 PATH 中的 `glslangValidator` |
| `spirv-val`（SPIRV-Tools） | 主机 shader/SPIR-V 校验 | 可 `brew install spirv-tools` 或自行构建 |
| `ipsw` | 读取/校验/解压 Apple IPSW | `blacktop/tap/ipsw`，或从 GitHub release 放 `~/.local/bin/ipsw`；`tools/ipsw` 不在 Git 中 |
| `unifdef`、`make` | XNU 构建 | Xcode command line tools 通常已带 |

检查脚本：

```sh
source ./env.sh
bash scripts/check-deps-mac001.sh
```

## 3. Apple IPSW

- 目标 profile：`core/UniXNU/profiles/os/macos-27.3-26C5035r/profile.toml`
- 构建号：**26C5035r**（macOS 27.3）
- 默认 URL 在 profile 的 `[ipsw] url` 中（Apple CDN `UniversalMac_27.3_26C5035r_Restore.ipsw`）。
- 由 `./unixnu ipsw info` / `./unixnu ipsw fetch` 按需下载并解压到 `core/UniXNU/out/ipsw/26C5035r/`；核验 profile 内的 SHA-256 固定值。**IPSW 及其解压内容不入库**。
- 生成的 `kernelcache.decompressed` 路径由 `env.sh` 的 `UNIXNU_KERNELCACHE` 指向。
- Apple trust caches / OS 镜像 / Data 模板都来自该 IPSW；`make-macos-data-seed.py` 需要 root（sudo）读取模板。

## 4. 源码依赖与本仓库内已包含的内容

这些源码**已经在本仓库工作树中**（不是构建时再依赖 iPadOS 仓库）：

| 组件 | 上游/基线 | 本仓库处理 |
| --- | --- | --- |
| `core/UniXNU` | `https://github.com/UniXNU/UniXNU.git` @ `8542980d02b4d2cc5c32ee3542de1760b2562aac` + 本地 16K/HFS/显示/工具补丁 | 以普通文件保存在 `core/UniXNU/`；子模块源码一并包含 |
| `device` | `https://github.com/ASGPIPO/UniXNU-liuqin-ipados27.git` @ `951291c`（`codex/liuqin-macos27-8g`）+ 本路线大量修改 | 以普通文件保存在 `device/` |
| `migration` | UniXNU 迁移期构建树（NativeMetal 脚本/配置） | 以普通文件保存在 `migration/`（不含 build/cache/docs 站点） |
| `migration/drivers/NativeMetal` | `https://github.com/UniXNU/NativeMetal.git` @ `9284f33` + 本地 A730/Ycbcr/VFT/归档等修改 | 源码保存在 `migration/drivers/NativeMetal/`（不含 target） |
| `core/ionetworking` | `IONetworkingFamily-188`（`bb910e2`） | ABI 输入，直接保存 |
| `core/mac-inputs` | UniXNU-sheng `d2e65cc` 的 macOS 27.3 ABI 输入 | 直接保存 |
| `shim/`、`shim-tools/` | 本路线实现 | 直接保存 |
| `firmware/liuqin-abl.dtb` | 从 stock boot.img 解出的 ABL DTB | 已复制进仓库，供 shim 打包使用 |

> 历史上的 `refs/`（上游参考 clone、`refs/_nested_git_meta`）只在旧工作区保留用于对照，已被 `.gitignore` 排除，**构建不需要**。

### 4.1 UniXNU feeds（`unixnu fetch` 自动拉取，不入库）

`core/UniXNU/feeds.toml` 固定了以下外部源（Apple OSS / edk2 等），由 `./unixnu fetch` 拉到 `core/UniXNU/out/feeds/`：

- `apple-oss-distributions/xnu`（`xnu-10063.141.1` 及 DriverKit/TrustCache 标签）
- `libplatform`、`libdispatch`、`AvailabilityVersions`、`libpthread`、`IOStorageFamily`
- `microsoft/mu_basecore`（edk2，含子模块）
- `corecrypto-2023`（ONLYA fork）
- 以及设备 `feeds.toml` 中额外的 QcaBluetooth / IOHIDFamily 等（以 `core/UniXNU/feeds.toml`、`device/feeds.toml` 和 `core/UniXNU/unixnu.lock` 为准）

如果网络受限，可预先准备好这些源并放到 `core/UniXNU/out/feeds/`，或使用 `unixnu.local.toml` 的 `local = "DIR"` 指向本地镜像。

## 5. Mesa / NativeMetal 编译器依赖

`scripts/build-all-mac001.sh` 调用 `migration/scripts/build-native-metal-plugin.py`。该脚本会在 `migration/.cache/` 自动完成：

- 读取 **`migration/scripts/data/adreno-compiler-inputs.json`**（固定 Mesa 源与补丁）
  - Mesa commit：`85fda3b36405bcaea8bffc64aa4f2651dc90770d`
  - 仓库：`https://gitlab.freedesktop.org/mesa/mesa`（备用镜像 `chromium.googlesource.com/...`）
  - 39 个 `migration/patches/mesa*` 补丁按固定顺序校验/应用
- `git fetch --depth=1` 到 `migration/.cache/mesa-work`，创建 `migration/.cache/mesa-venv`，按 `migration/scripts/requirements-adreno-compiler.txt` 安装 Meson/Mako/PyYAML 等 Python 包
- 生成 arm64e 的 `build/mesa-tu-macos27` 与 x86_64 宿主 `build/mesa-compiler-host` 静态库（Mesa 编译器/IR3 归档）
- 产物目录在 `.gitignore` 中：`migration/.cache/`、`migration/build/`

如果只想复用已有 Mesa 缓存，可把 `migration/.cache/mesa-work`、对应 build 目录放在原始路径；首次联网构建后不要删除它们。

## 6. 设备/运行时固件（非 Apple）

- ADSP/GPU/WCN6855 等专有固件来自**设备自身固件分区**（`AdspProbe` 运行时从 `modem:` 读取），或参考 `device/proprietary-files.txt` / `device/firmware/`。
- Wi‑Fi 运行时额外需要 WCN6855 固件（`amss.bin`、`amss20.bin`、`board-2.bin`、`m3.bin`、`regdb.bin`、`bdwlan.elf`、`bdwlang.elf` 等），来源为设备固件/Android 固件分区；`native-runtime-mac001.py --wireless` 会从 `migration/build` 下的现成缓存读取，**不随仓库分发**。具体路径见该脚本（`amss.bin`、`vendor-qca6490/*` 等）。
- 这些文件受原始厂商许可约束，请自行从自己的设备/Restore 包准备，不要提交到 GitHub。

## 7. 明确不包含在 Git 中的内容

- Apple IPSW / kernelcache / trust cache / OS 镜像
- 14 GiB Data seed（`core/UniXNU/build/ram-data-14g.dbr`）
- `core/UniXNU/out/`、`core/UniXNU/build/`、`migration/build/`、`migration/.cache/`
- `images/`、`logs/`、`releases/`、`shim/out/`
- `tools/ipsw` 等大二进制、`refs/` 参考 clone
- 设备专有固件与 Wi‑Fi 固件（见上）

## 8. 与 iPadOS 仓库的隔离

- 本仓库没有 `speaker257` / `speaker258` 引用；`env.sh`、`scripts/`、`docs/` 均不包含 iPadOS 路径。
- 原工作区 `~/liuqin-unixnu` 仅用于历史上提取 DTB 和工具；现在 DTB 已复制到 `firmware/liuqin-abl.dtb`，工具请按上面 Homebrew/Rust 安装。
- 不要为了本仓库修改任何 iPadOS/公共上游工作树；所有改动就地保存在本仓库并提交。

## liuqin Iris2 视频固件（本地输入）

在 Android 开启 USB 调试后运行 `python3 scripts/extract-vpu-mac001.py adb -o device/.cache/firmware`。
当前打包器需要完整 `vpu20_4v.mbn`，分段文件仅供核对。固件不提交。
`native-runtime-mac001.py --wireless` 在该文件存在时用 `QcomMdt.c` 检查
ELF、元数据和 7 MiB 保留区布局，再放入 `firmware/qcom/sm8475/liuqin/`。
这只完成固件准备，不表示 PAS 已启动或 VideoToolbox 已使用硬件。
