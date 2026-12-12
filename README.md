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
   - 与原版 `PadBridge` 驱动目录和 `\PadBridgeDisplayControl` 免提权计划任务兼容，连接时自动在主屏**左侧**或**右侧**挂载 iPad 原生分辨率（支持 60/90/120Hz）扩展副屏。手动断开、退出或自动重连失败后收回程序创建的副屏。
5. **触控手势 + Apple Pencil (`pv=3`) Windows Ink 压感支持**
   - 支持单指点击、拖拽、长按右键、双指平滑滚动，并升级支持 OpenDisplay `pv=3` 协议的 `pencil` 消息，通过 Windows `CreateSyntheticPointerDevice(PT_PEN)` 注入真实 1024 级压感与倾斜角。

6. **iPad 扩展屏跟随主屏壁纸**
   - 在 PadBridge 创建的虚拟屏上同步 Windows 图片背景或已运行的 Wallpaper Engine 壁纸。只调整 Windows 副屏，不更改 iPadOS 主屏、锁屏或电脑主屏。

---

## 快速使用

1. **iPad 端**：在 App Store 安装并打开免费的 **[OpenDisplay](https://apps.apple.com/app/id6780264891)**。
2. **电脑端**：双击运行 `release\PadBridge.exe`（本地自行编译后为 `build\PadBridge.exe`，可复制到任意位置运行）：
   - 若首次使用**扩展屏幕**模式，点击界面下方的 **“安装/修复虚拟副屏驱动”** 完成一次管理员授权安装。
   - 若使用 **USB 有线**连接，插上数据线并在 iPad 点击“信任此电脑”（需系统装有 Apple Mobile Device Support；仅用 Wi-Fi 则无需安装）。
   - 选择 **自动双通道** + **扩展屏幕**（或 **镜像电脑主屏**），点击 **“连接 iPad”** 即可。
   - 点击右上角 `×` 会最小化隐藏到右下角系统托盘，串流继续保持；右键托盘图标或点“退出程序”会安全断开并收回虚拟副屏。

---

## 扩展屏连接故障

Wi-Fi 建立 TCP 连接后，程序最多等待 5 秒接收完整的 OpenDisplay 握手。若显示「已连通，但 OpenDisplay 未回应握手」，请让 iPad 保持唤醒、应用在前台。若显示「无法连接 Wi-Fi 接收端」，请确认两台设备在同一可互访的网络，核对 iPad 上显示的地址。

Wi-Fi 发送队列满时，程序会先等待空位再采集下一帧，等待期间继续处理心跳和触控消息。网络拥堵时发送帧率可能暂时下降，已编码的参考帧仍按顺序发送。

Wi-Fi 串流中发生套接字错误或心跳超时，且已知接收端 ID 时，程序在约 0.2 秒后开始向原地址快速重连，核对设备 ID。重试期间暂时保留副屏和窗口位置，画面会暂停。约 10 秒内仍未恢复时收回副屏，继续正常自动重连。手动断开可提前结束等待。点击「详情」可查看本次会话的自动重连次数。状态文件中的 `reconnect_count` 统计已建立连接后触发的重连，不累计每一次拨号失败。

如果 Wi-Fi 已连通，却提示“启停虚拟显示设备失败”，先退出托盘里的旧版，再用新版打开 **环境诊断**。若显示“启停任务待修复”或脚本路径无效，点击新版的 **安装/修复虚拟副屏驱动**，授权一次后重连。旧版可能在修复时丢失 `Program Files` 路径的引号，导致 Windows 无法运行启停脚本。仅用 Wi-Fi 时无需安装 Apple USB 服务。

## 120 FPS 和接收端上限

断开连接后，在「画面设置」的帧率下拉框选择模式，再连接 iPad。两种选择都会随连接保存。

- **120 FPS** 会按屏幕刷新率和 H.264 解码上限自动协商。接收端只支持 60 FPS 时，发送目标为 60 FPS。旧版配置继续使用自动协商。
- **强制 120 FPS** 会忽略这两项帧率上限，请求以 120 Hz 创建自动扩展屏，并按 120 FPS 配置编码器、发送间隔和串流协议。镜像及借用的已有副屏保持原刷新率。接收端的宽高和每秒像素上限仍有效，传输分辨率可能降低。
- **60 Hz 的 iPad 屏幕最多每秒显示 60 帧**。强制模式可能造成重复帧、丢帧、延迟增加或画质下降。若画面卡顿或接收端断开，先断开电脑端连接，改选普通「60 FPS」再连接。
- 在「详情」查看源屏幕刷新率、接收端上报的屏幕和 H.264 上限。点击「退出程序」可完全退出旧版，点 × 只会隐藏窗口。

## 看懂发送帧率与耗时

- 顶部显示传输目标，**发送帧率**来自最近两秒电脑端发送记录，包含可能重复的画面。iPad 实际解码和显示的帧数可能更低。命令行 `status` 中的 `requested_fps`、`target_fps`、`actual_fps` 分别表示设置、目标和实测发送帧率。另可查看 `force_120`、`capture_refresh_hz`、`display_max_fps` 和 `h264_max_fps`，接收端未报告的上限显示为 `null`。
- 60 FPS 的每帧时间为 16.67 ms，90 FPS 为 11.11 ms，120 FPS 为 8.33 ms。目标达到 60 FPS 时，DXGI 用两个缓冲区让下一帧采集和当前帧编码并行，最多预取一帧。**排队与发送**使用独立发送线程，排队统计包含等待队列空位的时间。四列不能直接相加作为端到端延迟。
- 若采集或编码耗时较高，先降低分辨率再比较；若排队或发送耗时较高，尝试降低码率。自动码率为 USB 24 Mbps、Wi-Fi 10 Mbps。
- DXGI 复用桌面缓冲区，只有光标更新时只恢复并重绘光标区域。BGRA → NV12 颜色转换按处理器能力自动选择 AVX2、SSSE3 或标量实现。无需横向缩放且输出像素数达到 1080p 时，多核电脑可并行转换不同的行。编码器释放最后一个引用后才允许复用输入缓冲区。

## 同步主屏壁纸

- 先从托盘退出旧版，再启动新版本。关闭窗口（×）只会隐藏旧版。如果打开新版时提示旧版仍在运行，先选择托盘菜单「退出 PadBridge」，再点「重试」。选择 **扩展屏幕 · 自动创建和回收副屏**，默认勾选 **同步主屏壁纸**。如需关闭，在连接前取消勾选。设置随连接保存。镜像模式直接显示主屏；手选副屏或借用已经启用的虚拟屏时，不改壁纸。
- 串流期间由独立线程约每 3 秒检查一次；连接状态下可在复选框旁查看结果，或通过 `status` 的 `wallpaper_status` 查看。分辨率、宽高比不同，显示的裁剪区域可能不同。
- **Wallpaper Engine**：先启动 Wallpaper Engine，使用普通用户权限运行 PadBridge。支持托管屏幕识别、每屏独立壁纸，以及 `.pkg` 场景和常见本地视频、图片。按设备路径匹配显示器，通过 Wallpaper Engine 的命令行加载同一文件，不保证动画进度、音频或自定义参数一致。正常断开时，若副屏仍显示本次加载的文件且映射有效，会尝试恢复原选择。不要依赖此功能同步播放列表、应用类项目或跨屏布局。
- **Windows 静态图片**：无匹配的 Wallpaper Engine 选择时，读取主屏图片并仅给虚拟显示器设置同一文件。保留 Windows 的图片定位方式，不强制改动跨屏、幻灯片或纯色模式。Windows 可能记住此虚拟屏的图片。壁纸不可用时串流仍可继续。

## 命令行用法

以下示例使用本地编译目录；若使用已打包的版本，请将 `build` 换成 `release`。

```powershell
# 启动图形界面与托盘
.\build\PadBridge.exe

# 本机环境全面自检（显示器、硬件编码器、虚拟屏驱动、Apple USB 服务）
.\build\PadBridge.exe doctor

# 局域网 mDNS 搜索 iPad OpenDisplay
.\build\PadBridge.exe discover

# 前台启动双通道串流（USB 优先 + Wi-Fi 自动回退 + 120 FPS 扩展屏）
.\build\PadBridge.exe run --transport auto --display-mode extend --display-position right --fps 120

# 强制以 120 FPS 为发送目标。用 --fps 60 或 --fps 120 恢复自动协商
.\build\PadBridge.exe run --transport auto --display-mode extend --force-120

# 关闭自动扩展屏壁纸同步（开启用 on）
.\build\PadBridge.exe run --display-mode extend --monitor auto --sync-wallpaper off

# 运行内置端到端自动化回环自检
.\build\PadBridge.exe --self-test

# 用模拟的 60 Hz 接收端检查强制 120 FPS 配置，测量本机回环收帧速度
.\build\PadBridge.exe --self-test --force-120
```

## 本地重新编译

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
```

可选：在已配置 C++20 编译器和 Ninja 的终端中运行离线测试（颜色转换逐字节比对、帧率协商、状态显示、配置、壁纸映射与副屏任务参数，不改真实壁纸或计划任务）：

```powershell
cmake -S . -B build-tests -G Ninja -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-tests --target wallpaper_tests video_tests display_task_tests transport_tests
ctest --test-dir build-tests --output-on-failure
```
