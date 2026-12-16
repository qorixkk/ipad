# PadBridge | 把 iPad 用作 Windows 副屏

PadBridge 将 Windows 10/11 的桌面通过 Wi-Fi 或 USB 传到 iPad。你可以把窗口拖到 iPad 上单独使用，也可以镜像主屏，用手指或 Apple Pencil 操作电脑。

电脑端使用 C++20 和 Win32/GDI+ 编写，采用单进程集成控制面板、系统托盘与命令行。项目基于 [LittleChen12/Pad_Bridge](https://github.com/LittleChen12/Pad_Bridge)，iPad 端使用 [OpenDisplay](https://apps.apple.com/app/id6780264891) 接收画面。

[快速开始](#快速开始) · [画面设置](#画面设置) · [断线与卡顿](#断线与卡顿) · [命令行](#命令行) · [编译与自检](#编译与自检)

## 快速开始

从源码构建后，直接双击 `PadBridge.exe` 打开控制面板。点击右上角关闭按钮会将面板隐藏到系统托盘并保持后台串流；选择「更多工具」或右键托盘图标中的「退出 PadBridge」会断开连接并完全退出。详见[控制面板说明](ui/README.md)。

第一次使用，建议先选 **Wi-Fi 无线、iPad 原生、60 FPS、自动码率**。想先验证两台设备能否连通，可以选择「镜像电脑主屏」，无需安装虚拟副屏驱动。

1. 在 iPad 上安装并打开 **[OpenDisplay](https://apps.apple.com/app/id6780264891)**，允许访问本地网络。使用期间让 iPad 保持亮屏，应用留在前台。
2. 在电脑上双击 `PadBridge.exe`。如果只有源码，先按[编译与自检](#编译与自检)中的步骤生成可执行文件。
3. 让两台设备接入可以互相访问的同一局域网。在「传输通道」中选 **Wi-Fi 无线**，点击「搜索 iPad」。程序会填入第一台设备的地址，发现多台时请核对地址。
4. 在「显示模式」中选 **扩展屏幕**，再按 iPad 的摆放位置选择「主屏左侧」或「主屏右侧」。如果驱动未就绪，可在右下角「更多工具」点击「安装/修复虚拟副屏驱动…」（或直接点击「连接 iPad」按弹窗提示授权安装）。首次下载驱动需要联网。
5. 点击 **连接 iPad**。顶部显示「正在串流」后，把窗口拖过主屏对应一侧的边缘，即可移到 iPad 上。

搜索不到时，可以点击「iPad 地址」手动填写 IP，例如 `192.168.1.25` 或 `192.168.1.25:9000`（默认端口 `9000`）。地址默认遮挡中间数字，点击右侧眼睛图标可查看明文。地址留空时，程序先尝试上次成功连接的地址，再通过 mDNS 搜索；手动填写地址后，Wi-Fi 连接只尝试该地址。

### 选择传输通道

| 通道 | 连接方式 | 自动码率 |
| --- | --- | --- |
| Wi-Fi 无线 | 通过局域网连接，无需 Apple USB 服务 | 10 Mbps |
| USB 有线 | 用支持数据传输的线缆连接，在 iPad 上点「信任此电脑」 | 24 Mbps |
| 自动 · USB 优先 | 连接时先尝试 USB，未连上时再尝试 Wi-Fi。拔线后会重新连接，画面可能短暂停顿 | 按实际通道选择 |

使用 USB 需要电脑端的 Apple Mobile Device Support。点击「更多工具 → 环境诊断…」可以检查 Apple USB 服务、已连接的设备、显示器、虚拟副屏驱动和 H.264 编码器。

### 切换屏幕与退出

- **扩展屏幕**会自动创建和回收虚拟副屏。若只想显示电脑上已经启用的某块物理副屏，可在「显示模式」下拉菜单中选择「已有副屏」。
- **镜像电脑主屏**会显示和主屏相同的内容，保持电脑主屏分辨率。
- **修改设置**前先点「断开连接」。在面板中更改任意选项或地址都会立即自动保存。
- **关闭窗口**默认隐藏到系统托盘，串流继续。要完全退出，请在「更多工具」或系统托盘右键菜单中选择「退出 PadBridge」。

## 画面设置

| 设置 | 建议 |
| --- | --- |
| 分辨率 | 先选「iPad 原生」。采集或编码持续偏慢时，试用较低且接近屏幕宽高比的分辨率。 |
| 目标帧率 | 默认 **60 FPS**。电脑负载较高或网络拥堵时，可改选 **30 FPS**，减少每秒需要采集和编码的画面。 |
| 视频码率 | 「自动」按通道使用固定目标码率。Wi-Fi 发送或排队持续偏慢时，可以先试 6 Mbps，观察流畅度和清晰度的变化。 |

PadBridge 的发送目标最高为 **60 FPS**。如果 iPad 上报的屏幕刷新率或 H.264 解码上限更低，程序会自动降低发送目标。点击顶部状态徽标或「更多工具 → 连接详情…」可查看这两项上限和源屏幕刷新率。旧配置中高于 60 FPS 的设置会自动按 60 FPS 载入。

### 触控与壁纸

- 单指轻点对应左键，拖动可移动窗口，长按约 0.6 秒后松开对应右键。双指支持高精度平滑滚动。接收端提供 Apple Pencil 数据时，程序可通过 Windows Ink 传递压感和倾斜角。
- 「壁纸同步」默认开启（可在面板右下角直接点击切换），仅作用于 PadBridge 创建的虚拟副屏。镜像主屏、手选副屏和借用的已有虚拟屏不会单独设置壁纸。
- **两块屏幕独立使用、共用壁纸播放进度**时，PadBridge 选「扩展屏幕」，Wallpaper Engine 的显示器设置选「克隆单个壁纸」。克隆会影响 Wallpaper Engine 管理的所有显示器。PadBridge 检测到克隆布局时会保留现有播放，不再给副屏单独加载壁纸。iPad 的传输和解码仍会带来少量延迟。
- 如果希望每块屏幕都有独立的壁纸设置，使用 Wallpaper Engine 的每屏独立布局。先启动它，再以普通用户权限运行 PadBridge。程序约每 3 秒检查一次，优先跟随可识别的场景、视频或图片，也可同步 Windows 静态图片。分别播放同一文件时，裁剪和进度可能不同。

## 断线与卡顿

先点击顶部状态区域（或「更多工具 → 连接详情…」），查看 **本次会话自动重连次数** 和 **发送帧率**。重连次数增加说明会话曾经中断。若一直显示「正在串流」且重连次数没变，先检查采集、编码、排队和发送耗时。

| 现象 | 排查方法 |
| --- | --- |
| 搜索不到 iPad | 检查 OpenDisplay 的本地网络权限和路由器的设备隔离设置。也可以手动填写 iPad 当前的 IP 地址。 |
| 无法连接 Wi-Fi 接收端 | 核对地址和端口。换过网络后，清空旧地址并重新搜索。 |
| 已连通，但 OpenDisplay 未回应握手 | 电脑已建立 TCP 连接。普通 Wi-Fi 连接会等待最多 5 秒接收完整握手。确认 OpenDisplay 在前台，必要时重新打开应用。 |
| 底部提示虚拟副屏未就绪或启动失败 | 先试「镜像电脑主屏」。若镜像正常，在「更多工具」点击「安装/修复虚拟副屏驱动…」。 |
| 采集或编码耗时高 | 先降低分辨率，再查看「连接详情…」中的采集方式和编码器。可用 `encoder-test` 单独测试本机编码速度。 |
| 排队或发送耗时高 | 降低码率，或切到 USB 对比。即使两台设备距离很近，也要看实际排队时间和重连次数。 |

### 怎样判断帧率

「目标帧率」是协商上限，「发送帧率」显示电脑最近 2 秒的平均发送速度，可能包含重复画面。iPad 最终显示的帧数还取决于解码速度和屏幕刷新率。

以 60 FPS 为例，每帧预算约 **16.67 毫秒**。如果编码平均需要 25 毫秒，而排队和发送都不到 1 毫秒，应优先减轻电脑端的编码负担。采集、编码和发送可以并行，四项耗时相加无法得到触控到显示的总延迟。

### Wi-Fi 意外中断后会怎样

- 发送队列满时，程序先等空位再采集下一帧，等待期间继续处理心跳和触控消息。网络拥堵时，发送帧率可能暂时下降。
- 串流期间发生套接字错误，或超过 15 秒未收到接收端数据时，若已知原设备 ID，程序会在约 0.2 秒后向原地址快速重连。重试期间画面暂停，程序暂时保留副屏，尽量避免窗口移回主屏。
- 快速重连会核对设备 ID。约 10 秒内仍未恢复时，程序收回自己创建的副屏，继续常规自动重连。点击「断开连接」可以停止重试。

### 查看配置和日志

点击「更多工具 → 打开日志与配置目录」可直接打开日志文件夹，也可以用 PowerShell 查看最近的连接记录：

```powershell
Get-Content -LiteralPath "$env:LOCALAPPDATA\PadBridgeCpp\padbridge.log" -Encoding UTF8 -Tail 20
```

| 路径 | 内容 |
| --- | --- |
| `%APPDATA%\PadBridgeCpp\connection.json` | 保存的连接、显示和画面设置 |
| `%LOCALAPPDATA%\PadBridgeCpp\runtime\state.json` | 最近一次状态快照，包含帧率、耗时、重连次数和更新时间 |
| `%LOCALAPPDATA%\PadBridgeCpp\padbridge.log` | 连接、断开、重试原因和 Windows 套接字错误码 |

反馈问题时，建议附上断线时间、显示模式、分辨率和对应的日志片段。公开分享前请隐藏 IP 地址、设备名称和设备 ID。

## 命令行

在项目根目录打开 PowerShell：

```powershell
$app = '.\PadBridge.exe'
& $app --help | Out-Host
& $app status | ConvertFrom-Json |
    Select-Object state, active_link, requested_fps, target_fps, actual_fps, reconnect_count
```

`requested_fps`、`target_fps`、`actual_fps` 分别对应用户设置、协商后的目标和电脑实发帧率。`reconnect_count` 统计本次会话中断后触发的重连次数，同一次中断期间的多次拨号失败不会重复计数。运行 `& $app status | Out-Host` 可查看完整的 JSON 状态。

### 启动串流

`run` 会先读取已保存的设置，再应用命令行参数。请先停止界面中的串流，按需选择一条命令运行。将示例 IP 替换为 iPad 的实际地址，按 `Ctrl+C` 停止。

```powershell
# Wi-Fi 扩展屏，放在主屏左侧，使用原生分辨率和 60 FPS
& $app run --transport wifi --address 192.168.1.25 --display-mode extend --monitor auto --display-position left --resolution native --fps 60 --bitrate 0

# USB 镜像主屏，使用自动码率
& $app run --transport usb --display-mode mirror --resolution native --fps 60 --bitrate 0

# USB 优先，连接失败时尝试 Wi-Fi，关闭副屏壁纸同步
& $app run --transport auto --display-mode extend --monitor auto --fps 60 --sync-wallpaper off
```

- `--fps` 接受 15 到 60 之间的整数。要降低帧率，可以使用 `--fps 30`。
- `--bitrate 0` 使用自动码率，也可指定 1 到 50 之间的整数，单位为 Mbps。
- `--resolution` 接受 `native` 或横屏尺寸，如 `1920x1440`。宽度须为 8 的倍数，高度须为偶数，且满足 `320 ≤ 高 ≤ 宽 ≤ 3840`。
- `--monitor auto` 用于自动扩展屏。要指定已有副屏，可先用 `monitors` 查看名称，再传入 `--monitor '\\.\DISPLAY2'`。

### 常用命令

| 命令 | 用途 |
| --- | --- |
| `ui` | 打开桌面控制面板和系统托盘，直接运行 `PadBridge.exe` 效果相同 |
| `doctor` | 检查显示器、编码器、虚拟副屏驱动和 Apple USB 服务 |
| `discover` | 通过 mDNS 搜索局域网中的 OpenDisplay 接收端 |
| `monitors` | 列出活动显示器、分辨率、位置和刷新率 |
| `encoder-test` | 测试本机 H.264 编码器的初始化和 1080p 单帧编码耗时 |
| `install-display-driver --interactive` | 在管理员终端中安装或修复虚拟副屏驱动及启停任务 |
| `--preview` / `--sample` | 渲染当前状态快照（或采样 24 秒曲线）导出 `PadBridge-preview.png` |
| `--self-test` | 通过本机回环测试协议、双通道切换、画面采集与 H.264 编码，无需连接 iPad |

## 编译与自检

在 Windows 上准备 **CMake 3.20 或更高版本、Ninja 和支持 C++20 的编译器**（MinGW-w64 或 MSVC）。在项目根目录运行构建脚本：

```powershell
.\build.ps1
```

脚本会在 `build-desktop` 目录中编译 Release 版本，并将生成的单文件 `PadBridge.exe` 复制到项目根目录。随后可运行内置回环自检验证协议、采集与硬件编码流水线：

```powershell
.\PadBridge.exe --self-test
```

### 代码导览

程序优先使用 DXGI 采集桌面，初始化失败时自动回退 GDI。目标帧率达到 60 FPS 时，DXGI 可预取下一帧，让采集与编码并行。BGRA 转 NV12 时，程序会按处理器能力自动选择 AVX2、SSSE3 或标量实现。H.264 编码通过 Windows Media Foundation 完成，优先使用并缓存已验证的硬件编码器，失败后再回退软件编码器。

| 目录 | 职责 |
| --- | --- |
| `ui` | GDI+ 深色桌面控制面板、实时性能曲线、系统托盘与诊断交互 |
| `ipad/config`、`ipad/common` | 配置与运行时状态持久化、高精度定时器与编码转换 |
| `ipad/session`、`ipad/transport` | 串流会话控制、心跳、快速重连和单帧有界异步发送 |
| `ipad/mdns`、`ipad/usbmux`、`ipad/protocol` | 局域网 mDNS 发现、USB 通道和 OpenDisplay 协议 |
| `ipad/capture`、`ipad/encoder`、`ipad/annexb` | DXGI 采集、GDI 回退、SIMD NV12 转换和 H.264 编码封装 |
| `ipad/virtual_display`、`ipad/wallpaper`、`ipad/input` | 虚拟副屏拓扑与驱动管理、主屏壁纸同步和触控/Apple Pencil 输入 |
