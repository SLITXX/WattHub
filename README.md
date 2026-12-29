# Watt Hub · WinUI 3 重制版

把 [myfinder-device-battery](https://github.com/wushuai0802/myfinder-device-battery) 的悬浮面板界面，用 **WinUI 3 + C++/WinRT** 重做成微软 Fluent / 亚克力风格。

原程序是 C# WinForms + GDI+ 手绘界面；本工程保留原项目的 Python 设备读取引擎，只重写 UI 外壳。

## 截图

| 主面板 | 设备详情 |
|---|---|
| ![主面板](docs/screenshots/panel.png) | ![设备详情](docs/screenshots/detail.png) |

<img src="docs/screenshots/settings.png" width="360" alt="设置" />

## 已实现

- 无边框亚克力浮窗（`DesktopAcrylicBackdrop` + DWM 圆角）
- Fluent 卡片布局、Segoe Fluent Icons、系统主题 / 强调色
- 设备电量环形进度（数字在圆环内、靠右对齐），打开面板时圆环从 0 动画到目标电量；统一配色（低电量变红）
- 音频输出切换（扬声器 / 耳机）、麦克风静音
- 系统音量滑杆（Core Audio）
- 托盘图标规则：电量数字 / 设备线稿+电量条两种样式；单图标可选“当前鼠标 / 最低电量 / 指定设备”；多图标最多 4 个并可勾选设备
- 设置页可调整设备顺序，面板与托盘同步
- 动态托盘图标：4 倍超采样，颜色分档（<20% 红、<50% 黄、其余绿）
- 托盘交互：左键开关面板，右键菜单（打开 / 刷新 / 退出）
- **输入活动驱动轮询**：键盘/鼠标只在有输入时查询；停止输入 60 秒标记未连接并停止查询。面板收起时同样生效，设置页/详情页打开时也继续查询。设备显示未连接时，连续输入也会每 3 秒补查一次，移动鼠标几秒内即可恢复已连接；在线设备仍保持“输入停 1 秒、最多 20 秒一次”的低干扰节奏。托盘 tooltip 会随查询更新，离线但保留上次读数的设备显示「睡眠或关闭」，从未读到的设备显示「未连接」。
- **Lofree 有线模式**：键盘插线充电时读取有线 PID `0x0024` 的 63 字节帧电量（有线模式下 0xAA 在线检查恒为 0，必须跳过，0x1A 电量仍正常回答），复用接收器设备 key，历史不断裂；有线状态标记为充电中并保持在线。只要检测到有线 PID 存在，即使本次读不到有线电量、回退到接收器，也强制按“充电中”上报，避免充电状态在数据源之间抖动导致反复弹窗。
- **通用适配兜底**：VIA/QMK 键盘（`FF60:0061`，channel 0/value 7）与首批 Compx ODM 鼠标（`25A7:FA7C/FA7B`、`3537:2106`、`35BB:D3FB/D013/D017/D011`）按只读模板读取；通用 provider 只在该物理设备没有专用读数时运行，失败负缓存、5 分钟节流；Compx 先被动监听 120 ms，命中推送就不发查询。未实机验证的型号不自动探测。
- **耳机 / 充电设备轮询**：有音频时 1 分钟查一次（充电中 5 分钟），音频恢复时立即补查；没有音频时**不做定时轮询**。另外三条一次性查询：音频刚停止 3 秒后补查一次（设备通常还醒着）、默认音频端点变化、`WM_DEVICECHANGE` USB 设备增删；插线是否产生系统事件由硬件决定。扬声器播放不算耳机活动。鼠标/键盘充电中保持在线并每 5 分钟补查一次。设备从完整快照消失时清掉通知边沿，重新插上仍会提示。打开面板不自动查询硬件，手动刷新/托盘刷新/详情刷新才强制查询；刷新后有 90 秒宽限期，设备被唤醒并返回数据即显示已连接。设备历史持久化到 `%LOCALAPPDATA%\MyFinderBatteryWinUI\device-history.json`；休眠设备因接收器仍在而保留为未连接，2.4G 接收器从系统消失连续超过 5 分钟后会从设备列表和历史中删除（每次快照都会枚举在线 PnP 实例，不依赖手动刷新）
- **切页动画**：保留原始的逐帧窗口高度长高（easeOutBack），不做帧率封顶；面板背景是窗口级亚克力，GPU 无法插值其尺寸。重复导航做幂等保护，避免详情页被重建两次
- 面板失焦自动收起、托盘位置定位
- 音量卡片可折叠（点击标题栏）
- 设置页：托盘模式（单图标 / 每设备一个，最多 4 个）、勾选显示设备、DPI 档位与自定义数值调节（罗技 0x2201；迈从 0x12 0x67/0x57；雷柏 0x888/0x898，后两者待实机验证）
- DPI 自定义输入：点击数值胶囊进入真实 TextBox 编辑，宿主窗口抢前台 + Flyout popup 显式焦点；输入实时校验，Enter 或点击胶囊外应用合法值，空输入点外部才取消，面板关闭时提交合法值，Escape 取消
- M3E 图标：应用图标为 M3 标准紫 `#6750A4` 平底 squircle + 白色 45° 斜向上胶囊 + 紫色波浪条镂空；托盘设备图标为实心圆角剪影，键位/滚轮等细节透明镂空，充电为右上角实心电量色圆点，底部电量条为 12% 高胶囊（轨道 25% 透明度）
- **充电指示**：设备在线且正在充电时，设备图标徽章边缘叠一圈同轮廓主色亮细线（1.5 DIP、贴在徽章边缘、静止不旋转），圆 / 圆角方 / 花瓣 / 菱形各自跟随；胶囊与矩形两种面板布局都生效
- **电量历史与预估**：每设备记录 7 天、最多 640 点；设备在线即记录，电量不变时每 20 分钟心跳，离线不写。详情页提供 24 小时 / 7 天曲线（数据不足窗口时按真实区间自适应铺满）、充电区间、连续插值的悬停读数（图表因新采样点重建时仍按上次光标位置保持显示），以及预计可用、耗电速度、上次充电
- **低电量通知**：Windows Action Center toast，默认 20、范围 5–50；跨阈值只提醒一次，充电中不提醒，回升 5 点后重新武装。设置页有全局开关和阈值，详情页可对单设备覆盖；点击通知会打开面板并进入对应设备详情
- 聚焦设备卡直接显示「预计可用 X」；充电中或历史不足 2 点时省略
- 提醒卡额外提供 `充电提醒 / 充满提醒` 两枚 chip：同一充电会话只发一次「正在充电」，达到 100 时再发一次「已充满」；充电状态短暂抖动（例如 Lofree 在有线/接收器数据源之间切换）不会重复弹。只有持续断开 2 分钟以上才视为新一次充电。充电会话不会因为设备短暂不在某次快照里而被重置；只有真正读到一次 `charging=false` 才会结束会话。进程启动后第一次看到某设备只记录状态、不发提示，因此重启应用或安装更新不会因为“本来就在充电”再弹一次。
- 显示名统一为 **Watt Hub**：toast、托盘提示、悬停窗口和安装快捷方式使用新名字，内部 exe/安装路径保持 `MyFinderBattery` 以保留历史数据
- **Windows toast 依赖**：自包含部署需要 `Microsoft.WindowsAppRuntime.Insights.Resource.dll`；`build.ps1` 从系统 `SystemApps\Microsoft.WindowsAppRuntime.CBS*` 复制，缺失或管理员启动时自动回退到托盘气泡
- 历史文件：`%LOCALAPPDATA%\Programs\MyFinderBatteryWinUI\battery-history.json`，安装/打包脚本会保留，不随程序覆盖删除
- 单实例：重复启动会唤起已运行的面板

## 架构

```
MyFinderBattery.exe (C++/WinRT + WinUI 3)
 ├─ EngineClient   ── stdin/stdout JSON ──> engine/runtime/python.exe engine/server.py
 ├─ AudioController ── Windows Core Audio (IAudioEndpointVolume / IPolicyConfig)
 ├─ TrayIcon        ── Shell_NotifyIcon + 隐藏消息窗口
 └─ MainWindow      ── Flyout 面板（亚克力 + 圆角 + 自动 light-dismiss）
```

电量读取完全复用原工程的 `engine/`（引擎 v1.3.9，45 个 provider，含雷柏 VT 系列被动上报协议，JSON schema 2），UI 只负责展示和交互。

引擎目录查找顺序：

1. 环境变量 `MYFINDER_ENGINE`
2. `MyFinderBattery.exe` 同级的 `engine\`
3. 上一级的 `engine\`
4. `%LOCALAPPDATA%\Programs\MyFinderDeviceBattery\engine`

构建脚本默认从 `vendor\engine-1.3.9`（或环境变量 `MYFINDER_ENGINE_SOURCE`）复制引擎到输出目录，因此发行时只需连同 `engine\` 一起分发。

本地对引擎的改动：
- `providers\logitech.py` 的 DPI 白名单加入 Bolt 接收器 `0xC548` + `Signature M650 L`。实测该型号具备 HID++ `0x2201`：单传感器、400–4000 步进 100，自定义 1200 写入/读回/恢复均通过。DPI 瞬时读取失败时保留上一次成功值，不再整卡消失。
- `providers\mchose.py` 增加 K7 Ultra（3837:1001）DPI：`0x12 0x67` 读 6 档配置，`0x12 0x57` 整块回写切换当前档；协议来自 OpenMouse / mchose-linux，待 K7 Ultra 实机验证。
- `providers\rapoo.py` 增加 VT3 V2（24AE:1462）DPI：`FF00:000E` / 输出报文 `0xBA` / GET_REPORT(Input)，档位 `0x888`、当前档 `0x898`；协议来自 OpenMouse，待 VT3 V2 实机验证。
- 新增 `providers\sony_inzone.py`：Sony INZONE USB 接收器电量，支持 `054C:0FA8`（H9 II）、`0EBF`（H5）、`0EC2`（Buds）。查询走 `FF04:0001` HID collection、report ID `2`（64 字节），协议取自上游 `v1.3.11-beta.15`。本机 H9 II 实测 79–80%，与耳机当前电量一致。
- 新增 `providers\coolermaster.py`：Cooler Master MM712 / MM731（2516:01B7/0169/0167），`FF0A` 厂商集合发送 `00 46 81 00`，回复 `47 81`，电量在 byte 10、充电在 byte 11。协议取自 Battery Hub 引用的 syntactical-spice/coolermaster-usb-protocol，MM712 有上游实机记录；本机无设备，未实机验证。
- 新增 `providers\via_qmk.py`：VIA/QMK 键盘 `FF60:0061` raw HID 自定义电量，channel 0 / value 7，33 字节只读请求；回复必须严格匹配 `08 00 07` 且电量 1–100。失败按路径负缓存 10 分钟；引擎对这类 provider 常规节流 5 分钟。
- 新增 `providers\generic_odm.py`：Compx 17 字节只读模板，首批精确 PID：`25A7:FA7C/FA7B`、`3537:2106`、`35BB:D3FB/D013/D017/D011`。先被动监听 120 ms，命中合法帧就不写；未命中才发 `08 04` + `0x55` 减和校验的查询。通用 provider 只在该物理设备没有专用 provider 读数时运行，并做 5 分钟节流；`suppress_generic_overlap` 防止同一设备出现两张卡。
- 上述两个协议参考 Octans（GPL-3.0-only，https://github.com/s0ng1v/Octans）的 `prototable.h` / `family_request.c` 重写为 Python，保留出处说明。

升级上游引擎时需要重新应用这些改动。

## 构建

前置：

- Visual Studio 2022 Build Tools
  - C++ 生成工具（v143）
  - C++ (v143) 通用 Windows 平台生成工具（WinUI 3 的 XAML 编译器依赖）
    - Build Tools 里的组件 ID 是 `Microsoft.VisualStudio.ComponentGroup.UWP.VC.BuildTools` 和 `Microsoft.VisualStudio.ComponentGroup.UWP.BuildTools`（不带 `.BuildTools` 的组件 ID 在 Build Tools 中不存在）
  - Windows 11 SDK 10.0.26100
- Windows App SDK 2.4（NuGet 自动还原；系统需安装 Windows App Runtime 2.4）
- CMake 可选

```powershell
cd <工程目录>
.\build.ps1
```

输出：`x64\Release\MyFinderBattery\MyFinderBattery.exe`

## 运行

```powershell
.\run.ps1          # 只启动托盘，面板默认隐藏
.\run.ps1 -Show    # 启动后直接显示面板
```

命令行参数：

| 参数 | 作用 |
|---|---|
| `--show` | 启动后显示面板 |
| `--no-dismiss` | 关闭失焦自动隐藏（调试用） |
| `--detail` | 启动后自动打开历史点最多的设备详情（调试用） |
| `--test-notify` | 启动 2.5 秒后发一条测试低电量通知（调试用） |

## 安装与开机自启

```powershell
.\install.ps1
```

复制到 `%LOCALAPPDATA%\Programs\MyFinderBatteryWinUI`，创建「启动」文件夹和开始菜单快捷方式，并启动程序（默认只驻留托盘）。

原程序的「MyFinder 设备电量」自启快捷方式已被重命名为 `*.lnk.disabled`；要恢复原自启，把该文件改回 `.lnk` 即可。

单实例已实现；重复启动只会唤起已有实例的面板。

## 尚未移植

- 隐藏/排序设备、改名
- 程序内反馈、更新检查
- 鼠标回报率等其余高级功能
- MSIX 打包与自启安装器

## 许可

原项目为 **AGPL-3.0-only**。本工程复用了其设备读取引擎与协议实现，作为衍生作品同样需要遵循 AGPL-3.0-only 发布。
