# PadBridge C++ (Windows 10/11 原生单文件版)

基于 [LittleChen12/Pad_Bridge](https://github.com/LittleChen12/Pad_Bridge) 与 [OpenDisplay](https://apps.apple.com/app/id6780264891) 协议，使用 **现代 C++20 + 纯原生 Win32 API** 完全重写的低延迟 iPad 外接显示器桌面端。

编译产物为**单个无外部第三方 DLL 依赖的 `PadBridge.exe`**（内置原生 Win32 界面、系统托盘与完整命令行）。

---

## 核心特性

1. **USB (`usbmuxd`) + Wi-Fi (`mDNS` / TCP) 双通道与断线自动重连**
   - 新增 **`自动双通道 (Auto)`** 模式：优先走苹果数据线 `usbmuxd` (`127.0.0.1:27015` -> 端口 `9000`，默认 24 Mbps 极低延迟)；拔掉数据线后自动无缝回退至局域网 Wi-Fi（自动缓存上次握手 IP 或通过多网卡原生 `mDNS` 发现 `_opensidecar._tcp.local.`），断线后后台自动重连。
2. **原生 DXGI 桌面复制采集 + GDI 自动回退**
   - 优先使用 `IDXGIOutputDuplication` 采集桌面并合成真实 Windows 硬件光标（含 I-Beam 反色光标），跨显卡或特殊虚拟屏自动回退 `GDI`。
3. **Windows Media Foundation (MFT) 硬件优先零 B 帧 H.264 编码**
   - 自动探测并自检 NVIDIA NVENC / AMD AMF / Intel QSV 硬件 MFT 编码器（开启 `AVLowLatencyMode`、零 B 帧、支持 `15 ~ 120 FPS`），无硬编环境自动回退系统内置 H.264 MFT，无需捆绑庞大的 FFmpeg DLL。
4. **虚拟扩展屏自动启停 (`Virtual-Display-Driver` + Windows CCD 拓扑管理)**
   - 与原版 `PadBridge` 驱动目录和 `\PadBridgeDisplayControl` 免提权计划任务完全兼容，连接时自动在主屏**左侧**或**右侧**挂载 iPad 原生分辨率（支持 60/90/120Hz）扩展副屏，断线或退出自动停用收回，绝不残留幽灵屏幕。
5. **触控手势 + Apple Pencil (`pv=3`) Windows Ink 压感支持**
   - 支持单指点击、拖拽、长按右键、双指平滑滚动，并升级支持 OpenDisplay `pv=3` 协议的 `pencil` 消息，通过 Windows `CreateSyntheticPointerDevice(PT_PEN)` 注入真实 1024 级压感与倾斜角。

---

## 快速使用

1. **iPad 端**：在 App Store 安装并打开免费的 **[OpenDisplay](https://apps.apple.com/app/id6780264891)**。
2. **电脑端**：双击运行 `build\PadBridge.exe`（或复制到任意位置运行）：
   - 若首次使用**扩展屏幕**模式，点击界面下方的 **“安装/修复虚拟副屏驱动”** 完成一次管理员授权安装。
   - 若使用 **USB 有线**连接，插上数据线并在 iPad 点击“信任此电脑”（需系统装有 Apple Mobile Device Support；仅用 Wi-Fi 则无需安装）。
   - 选择 **自动双通道** + **扩展屏幕**（或 **镜像电脑主屏**），点击 **“连接 iPad”** 即可。
   - 点击右上角 `×` 会最小化隐藏到右下角系统托盘，串流继续保持；右键托盘图标或点“退出程序”会安全断开并收回虚拟副屏。

---

## 命令行用法

```powershell
# 启动图形界面与托盘
.\build\PadBridge.exe

# 本机环境全面自检（显示器、硬件编码器、虚拟屏驱动、Apple USB 服务）
.\build\PadBridge.exe doctor

# 局域网 mDNS 搜索 iPad OpenDisplay
.\build\PadBridge.exe discover

# 前台启动双通道串流（USB 优先 + Wi-Fi 自动回退 + 120 FPS 扩展屏）
.\build\PadBridge.exe run --transport auto --display-mode extend --display-position right --fps 120

# 运行内置端到端自动化回环自检
.\build\PadBridge.exe --self-test
```

## 本地重新编译

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
```
