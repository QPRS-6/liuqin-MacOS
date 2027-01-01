# mac001 / 8 GiB 高地址扩容实验

普通和 init 镜像仍为 5118 + 768 = 5886 MiB。使用同一份已构建的
内核和 FAT payload，执行 `bash scripts/build-payload-variant-mac001.sh memory`
生成独立的 `shim-boot-liuqin-mac001-memory.img`。不传 `data-reset`。

设备的静态 DTB `/memory/reg` 是占位值，ABL 启动时才填入。两份
8 GiB 资料的高地址区长度不同，不能用 12 GiB 版的 HYP 布局推导。
只在首段起点为 `0x800000000`、主段为 `0x840000000+0x140000000`
且中间两段边界精确匹配时尝试以下扩展（右端不含）：

| 依据 | 第一段新增 | 第二段新增 | 全部接管时的 outside_pages | 合计 |
|---|---|---|---:|---:|
| document97 `liuqin-memory-sm8475.json` 的 `/memory` | `0x830000000..0x839700000` | `0x839d00000..0x83bb00000` | 60736 | 6067 MiB |
| liuqin `MemoryMapLib.c` 的 8G ABL 记录 | `0x830000000..0x83af00000` | `0x83b500000..0x83d300000` | 62272 | 6091 MiB |

两个扩展段独立排除 live FDT 的 memreserve、reserved-memory/reg、
DTB 和 ramdisk 占用；段间 6 MiB 空洞不接管。实际可用量以 XNU
`[memory] outside_pages`、`refused` 及 `sysctl -n hw.memsize` 为准。
若仍为 49152 页，可用 `ioreg -p IODeviceTree -n chosen -r -d 1 | grep liuqin-abl-banks`
查看运行时记录（小端 64 位 base/size，尾部补零）。未验证的试验镜像
不能代替普通镜像。需回归视频、音频、GPU、Wi-Fi、休眠和重启。

实机 `macmemory1.txt`：`outside_pages=60736 refused=0 page_bytes=16384`，
即 949 MiB outside 加 5118 MiB 主窗口，共 6067 MiB，比普通版多
181 MiB。机主反馈关于本机显示 5.92 GB。第 150 秒 GPU hangs=0、
UFS failures=0，VT 尚无输入，未覆盖视频 DMA 压力测试。

## memory-low / 第二轮（实验）

`liuqin-mac001-low-memory.patch` 在原有高地址 aperture 后紧凑追加两个
独立的 PTOV 映射，页索引、逆转换、位图和 pmap 对象大小同步扩展。
原映射仍有 4 GiB 跨度限制，低地址不参与其最小/最大物理地址计算。
仅 `memory-low` 变体带 `liuqin-low-runs`，且要求命中第一轮 6067 MiB
的两段高地址扩展。每个低地址候选区须被实际 ABL bank 完整覆盖，
排除 DTB、memreserve、reserved-memory/reg、initrd 和 shim 本体。
不使用 `0xe8800000..0xf1400000` 安全区及 `0xf8000000` 以上的音频区。

| 新接管区域（右端不含） | outside_pages（无拒绝） | 总 MiB |
|---|---:|---:|
| 无 | 60736 | 6067 |
| `0xe5700000..0xe8800000` | 63872 | 6116 |
| `0xf1400000..0xf8000000` | 67648 | 6175 |
| 两段 | 70784 | 6224 |

主机模拟已覆盖两段各自缺失、同时存在和同时缺失；按 16 KiB 页验证
PA/索引往返和空洞。实机 `macmemory2.txt` 确认 `outside_pages=70784
refused=0 page_bytes=16384`，两段共新增 157 MiB，总计 6224 MiB，
关于本机显示 6.08 GB。第 148 秒 GPU hangs=0、UFS failures=0；
VT 输入为零，未覆盖硬解与内存压力并发。

## memory-loader / 第三轮（实验）

`memory-loader` 将 `liuqin-low-runs` 从 32 字节扩展至 48 字节。第三段
仅在前两段均通过 shim 检查时启用。在本机 `MemoryMapLib.c` 标为 Kernel
的 `[0xa8000000,0xb8000000)` 内按 2 MiB 分块，排除 shim 和各核栈、
DTB、initrd，取最大连续段，再检查 FDT 固定保留区和 memreserve；
若相交则整段放弃。XNU 独立核对边界和对齐。显示缓冲区从
`0xb8000000` 开始，OEM VM、MTE Reserved 不在本轮范围内。
主机模拟已覆盖保留冲突和 ramdisk 分割，129 种长度的 PA/索引往返
通过。若前两段仍全部接管，新增长度为 `(outside_pages-70784)/64` MiB，
理论上限 87168 页、6480 MiB；实际以本机日志为准。

实机 `macmemory3.txt`：76032 页，拒绝 0，新增 82 MiB，总计 6306 MiB，
机主确认显示 6.16 GB。

## memory-source / 第四轮

复制完所有 LIUQIN03 段和启动参数后，允许加载区候选覆盖已消费的
ramdisk 源数据，仍避开 shim、FDT 和固件保留。`macmemory4.txt` 实测
81536 页，拒绝 0，总计 6392 MiB，比第三轮多 86 MiB。加载区共接管
168 MiB，剩余 88 MiB 的分布需要结合 `/chosen` 核对。第 93 秒 GPU
hangs=0、UFS failures=0，VT 无输入。

## memory-split / memory-android（第五轮）

`memory-split` 在加载区中选择两段互不重叠的连续区，分别排除 shim、
FDT 和固件保留区。`memory-android` 另允许第五段位于
`[0xc0000000,0xd5c00000)`，仍跳过 initrd。该段在机主 Android
`iomem` 中属于 System RAM，且未列出子保留项，但 UEFI 内存表把它
列为 MTE Reserved。`0xd5c00000..0xe0000000`
有 Android 子保留记录，不参与测试。另保留 MPSS 和 OEM VM。

`python3 scripts/android-memory-mac001.py iomem meminfo` 统计 Android
记录，MemTotal 7703832 KiB，CMA 484 MiB 不再额外相加。主机 DTB
模拟及 XNU 页索引正反转换的 32 种组合已通过。实机比较两版
`[memory]`，总 MiB 为 `5118 + outside_pages / 64`。需要定位各段时，
使用 `ioreg -p IODeviceTree -n chosen -r -d 1 | grep -E 'liuqin-(boot-source|low-runs)'`。
boot-source 为起止地址，low-runs 为连续的起点、长度对，均小端 64 位。

实机 `macmemory5.txt`：109056 页、拒绝 0，合计 5118 + 1704 = 6822 MiB，
机主确认显示 6.66 GB。比第四轮增加 430 MiB，距理论上限差 6 MiB；
仅凭总数无法确定未接管区的具体地址。第 500 秒 GPU hangs=0、
UFS failures=0；VT 无输入，仍需验证硬解及高内存压力下的稳定性。

## memory-gaps / memory-mpss（第六轮）

低地址上限扩为 8 段，非 MTE 内核 PTOV 表容量从 8 增至 12 项，
静态区域保持原有对齐余量。`memory-gaps` 新增 `[0xa4000000,0xa6000000)`
和 `[0xbac00000,0xbb000000)` 两处候选，分别为 32 和 4 MiB。第一段
介于 Demura 与 DBI 之间，第二段位于显示保留区与 OEM VM 之间。

`memory-mpss` 另外检查 `[0x8bc00000,0x9ee00000)`。必须在实际 ABL
设备树中找到唯一同名、同范围且明确 `status="disabled"` 的 MPSS 节点，
仍排除其他重叠保留、shim、启动载荷和设备树本体。随仓 DTB 的节点
未明确禁用，若 ABL 未改变则不会接管这 306 MiB。两版均按实际授权计算。
以第五轮为基准，新增 36 MiB 时预计 111360 页、6858 MiB；再增加
306 MiB 时为 130944 页、7164 MiB。主机已验证 256 种页索引组合及
MPSS 默认保留、禁用、与其他节点重叠三种情形。

实机 `macmemory6.txt`：`outside_pages=130944 refused=0 page_bytes=16384`，
即 5118 + 2046 = 7164 MiB，比第五轮增加 342 MiB，机主确认显示 7 GB。
第 386 秒 GPU hangs=0、switch_timeouts=0，UFS failures=0；VT 输入为零。
尚未验证高内存压力下的硬解、音频及休眠恢复。
