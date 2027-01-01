# ArmSmmu4K

ARM SMMU translation with 4 KiB pages.

Static table construction checks alias attributes in linear time for uniform
ranges. Mixed attributes retain pairwise conflict checks.
静态建表时，同属性区间只需线性检查属性；出现混合属性后继续逐对检查别名冲突。

used by the GPU and storage SMMU paths on sheng.

Build and interface details: [documentation](https://unixnu.com/reference/components). Component sources and dependencies: [catalog](https://unixnu.com/reference/components).
