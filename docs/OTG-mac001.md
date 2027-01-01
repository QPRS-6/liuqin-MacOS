# liuqin USB OTG Host

来源：机主提供的 `liuqin-macos27-otg-fix-patches.zip`，两个补丁已合入源码，
构建时无需再次应用。`device/board.toml` 使用 `usb=1`。

- `core/UniXNU/drivers/ArmDTPlatform/ArmDTPlatform.cpp`：电源管理注册沿
  provider 链寻找已注册的父设备，避免端口在枚举过程中提前挂起。
- `device/drivers/QcomDwc3/QcomDwc3.cpp`：SM8475 Host 初始化及 PHY 时序、
  xHCI Runtime 寄存器映射、三个中断源；辅助线程处理后两路事件。

## 本机验收

使用普通镜像启动，在终端用 `ioreg -p IOUSB -w0` 对比插拔前后的设备树。
分别测试键盘连续输入、鼠标移动、U 盘读取已有文件；弹出 U 盘后反复拔插
转接器，确认能重新枚举。最后拔掉转接器接充电器，检查角色切换与充电。
若失败，请记录外设、转接器、插拔时间和启动日志。附件作者的实测结果
不代替本仓库合并镜像的验证。
