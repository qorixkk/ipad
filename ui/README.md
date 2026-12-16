# PadBridge 桌面控制面板模块 (`ui/`)

控制面板已与串流核心直接整合为单一可执行文件 **`PadBridge.exe`**，无需额外进程通信或隐藏窗口。双击 `PadBridge.exe` 即可打开面板；如果已有实例在系统托盘中运行，再次启动会自动唤醒现有窗口。

## 交互说明

- **后台与托盘**：点击面板右上角 `×` 或选择「更多工具 → 隐藏到系统托盘」只会隐藏界面，后台串流继续运行且空闲不占用重绘开销。在托盘右键菜单或「更多工具」中选择「退出 PadBridge」才会断开连接并退出程序。
- **即时保存设置**：切换传输通道、显示模式、副屏位置、画质、壁纸同步或编辑 iPad 地址后，设置会立即保存到 `%APPDATA%\PadBridgeCpp\connection.json`；串流期间设置自动锁定，断开连接后可修改。
- **地址隐私保护**：iPad 地址默认遮挡中间号段，点击眼睛图标可临时查看明文，窗口失焦或最小化后自动恢复遮挡。
- **连接详情与环境诊断**：点击顶部右上角状态指示区（或「更多工具 → 连接详情…」）可查看接收端帧率上限、近 2 秒各阶段平均耗时、最大发帧间隔与瓶颈建议；「更多工具 → 环境诊断…」可一键检查本机编码器、显示器、虚拟副屏驱动与 Apple USB 服务。
- **虚拟副屏与壁纸**：选择「扩展屏幕」时，若尚未配置虚拟副屏驱动，可在「更多工具」点击「安装/修复虚拟副屏驱动…」（或直接点击「连接 iPad」按提示一键提权安装）。面板右下角可直接开关「壁纸同步」，并兼容 Wallpaper Engine 克隆与每屏独立布局。
- **Windows 10 / 11 兼容**：图标字体在 Windows 11 上优先使用 `Segoe Fluent Icons`，在 Windows 10 上自动回退至 `Segoe MDL2 Assets`。

## 预览与图标导出

`PadBridge.exe` 内置离线预览图与图标生成命令：

```powershell
# 读取当前状态快照生成一张 PadBridge-preview.png（自动遮挡 IP 地址）
.\PadBridge.exe --preview

# 串流期间连续采样约 24 秒实时曲线后导出 PadBridge-preview.png
.\PadBridge.exe --sample

# 从矢量绘制代码重新导出 256x256 图标到 ui\panel.ico
.\PadBridge.exe --export-icon
```

## 文件结构

| 文件 | 职责 |
| --- | --- |
| `ui.hpp` | GUI 主循环、预览渲染与图标导出的对外接口 |
| `host.hpp` | 面板视图模型，对接 `AppSettings`、`RuntimeStatus`、显示器列表与详情报告 |
| `art.hpp` | GDI+ 矢量插图、字体缓存（含 Win10 字体回退）与实时折线图绘制 |
| `panel.hpp` | 界面卡片布局、命中测试（Hit-Test）与状态渲染 |
| `ui.cpp` | Win32 窗口过程、系统托盘、弹出菜单、异步搜索与异步驱动安装 |
| `app.rc`、`panel.ico` | 应用程序图标与 PerMonitorV2 DPI 清单资源 |
