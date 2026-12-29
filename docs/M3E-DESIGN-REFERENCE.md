# M3 / M3E 设计参考（本项目落地版）

> 面向 WinUI 3 / C++ 自绘 M3 组件。数值以 Material 3 Expressive 官方规范、
> Compose Material3 1.5 x 源码 token、material-web 交叉核验为准。
> 只记录可直接落地的参数，不抄概念解释。

## 1. 颜色角色（Monet TonalSpot）

| 角色 | Light tone | Dark tone |
|---|---:|---:|
| primary / on-primary | 40 / 100 | 80 / 20 |
| primary-container / on-primary-container | 90 / 30 | 30 / 90 |
| secondary / on-secondary | 40 / 100 | 80 / 20 |
| secondary-container / on-secondary-container | 90 / 30 | 30 / 90 |
| tertiary / on-tertiary | 40 / 100 | 80 / 20 |
| tertiary-container / on-tertiary-container | 90 / 30 | 30 / 90 |
| error / on-error | 40 / 100 | 80 / 20 |
| error-container / on-error-container | 90 / 30 | 30 / 90 |
| surface | 98 | 6 |
| on-surface | 10 | 90 |
| on-surface-variant | 30 | 80 |
| outline / outline-variant | 50 / 80 | 60 / 30 |
| surface-container-lowest → highest | 100/96/94/92/90 | 4/10/12/17/22 |

- TonalSpot：primary chroma 36，secondary 16，tertiary 24（hue+60），neutral 6，neutral-variant 8，error hue 25 / chroma 84。
- 层级用 surface-container 五级，不靠阴影；深色不用纯黑。
- 文字/图标用对应的 on-*；container 色不当文字色。
- 正文对比度 ≥ 4.5:1，大字/图标 ≥ 3:1。

## 2. Type scale（摘录）

| 角色 | Size/Line | Weight | Tracking |
|---|---|---:|---:|
| Title M | 16 / 24 | 500 | 0.2 |
| Title S | 14 / 20 | 500 | 0.1 |
| Body M | 14 / 20 | 400 | 0.2 |
| Body S | 12 / 16 | 400 | 0.4 |
| Label L | 14 / 20 | 500 | 0.1 |
| Label M | 12 / 16 | 500 | 0.5 |

- 30–40dp 控件：Label M / Label L。
- Emphasized 同字号同字高，只把字重加到 500/700；本项目标题保留 14–16 SemiBold（用户偏好）。

## 3. Shape scale

| Token | dp | 用法 |
|---|---:|---|
| none | 0 | 列表/分割 |
| xs | 4 | baseline 菜单、分段组内缝 |
| s | 8 | 小组件、菜单 item、卡片组内缘 |
| m | 12 | 卡片、未选中 chip |
| l | 16 | 卡片 |
| l-increased | 20 | 大面板/卡片（本项目面板） |
| xl | 28 | Dialog / Bottom sheet |
| full | 半高 | 胶囊、圆形、图标按钮 |

- 连接式按钮组：外缘 full、内缝 4–8、缝宽 2；不要每段 full。
- 本项目：底部按钮 36 高 → 外 R18、内 R4、缝 2。
- 卡片组：外缘 R20，内部相邻边 R8；1 张时四角 R20。

## 4. State layer / 命中 / Elevation

| 状态 | Opacity |
|---|---:|
| hover | 0.08 |
| focus | 0.10 |
| pressed | 0.10（material-web 旧 token 0.12，本项目用 0.12） |
| dragged | 0.16 |
| disabled 内容 | 0.38 |

- state layer 必须与控件外框完全同形状；同一时间只显示一层。
- 命中区：触控 ≥ 48，桌面精确指针 ≥ 40；视觉可以更小（本项目 36 视觉 / 40 命中）。
- Elevation：sheet 1、menu 3、dialog 6、拖拽 8。

## 5. Motion

### 曲线（tween fallback）

| Token | cubic-bezier |
|---|---|
| emphasized | (0.2, 0, 0, 1) |
| emphasized-decelerate | (0.05, 0.7, 0.1, 1) |
| emphasized-accelerate | (0.3, 0, 0.8, 0.15) |
| standard | (0.2, 0, 0, 1) |

### Spring（Compose MotionScheme 权威值）

| Scheme / 域 | ζ | k | Period | 约 95% 稳定 |
|---|---:|---:|---:|---:|
| expressive fast spatial | 0.6 | 800 | 0.222 s | ~236 ms |
| expressive default spatial | 0.8 | 380 | 0.322 s | ~256 ms |
| expressive slow spatial | 0.8 | 200 | 0.444 s | ~354 ms |
| standard fast spatial | 0.9 | 1400 | 0.168 s | ~119 ms |
| standard default spatial | 0.9 | 700 | 0.238 s | ~168 ms |
| effects fast | 1.0 | 3800 | 0.102 s | ~75 ms |
| effects default | 1.0 | 1600 | 0.157 s | ~115 ms |
| loading morph | 0.6 | 200 | 0.444 s | ~471 ms |

- WinUI：`DampingRatio = ζ`，`Period = 2π/√k`；或用固定 1/240 s 子步积分。
- 小控件按压/宽度让位：expressive fast spatial（0.6/800）。
- 颜色/透明度：effects（ζ=1.0），禁止过冲。
- 高频工具交互优先 standard，expressive 只给主操作。

### 驱动机制选型（规范外的设计决策）

**From M3:** 只提供 spring token 与运动编排原则，不规定用什么机制驱动。
**本项目决策:** 动效先选驱动机制，再选参数；曲线 / 弹簧 / 流体按场景择优，不设限。

| 驱动 | 效果 | 典型位置 |
|---|---|---|
| 指针速度注入初速度 | 甩动带速度、慢移就慢 | 页面切换、焦点切换 |
| 指针加速度做冲击力 | 快点击压得更扁 | 按钮按压 |
| 邻近磁力 | 一块液体高亮在行间滑动而不是每行各亮一个 | 设置列表 |
| 距离场衰减 | 离焦点越远的卡片 stiffness 越低，有质量感 | 设备聚焦让位 |
| 越界阻力 | 拖到边界外按衰减给阻力 | 滚动、拖拽排序 |
| 链式耦合 | 后一项弹簧跟随前一项，形成波纹 | 列表重排、菜单展开 |
| 能量接力 | 切换时继承当前位置与速度，不重置 | 设备卡切换 |
| 权重守恒 | 一组共享总宽，按重心分配 | footer 分段按钮 |
| 摩擦场 | 靠近指针减速、离开加速 | 名称跑马灯 |

- 几何连续变化默认弹簧；多元素共用一条归一化进度；位置轴可 ζ≈0.7，尺寸/描边 ζ=1.0。
- 实例：设备胶囊→焦点卡的液体展开（位置 380/0.72、尺寸 600/1.0、圆角 700/0.9，1/240 s 子步，逐帧写 Canvas 几何）。

## 6. 组件要点

### Connected button group / 分段胶囊
- 尺寸 XS 32 / S 40 / M 56 / L 96 / XL 136；本项目图标段 42×36。
- 外缘 full，内缝 4，缝宽 2；按下段宽 +10~15%，邻段等量缩，总宽不变。
- 释放：按压进度 > 0.75 后回弹，最长 1000 ms。
- 状态层按每段自己的圆角裁剪。
- 本项目：设置/更多一段一组；按下一段 42→52，另一段 42→32。

### Wavy progress
- 线性默认厚 4dp，thick 8dp；容器 10–14dp。
- 波长 40dp；振幅默认 3dp；振幅在 ≤10% 和 ≥95% 归零。
- 轨道与指示器间隙 4dp；波速约 1 波长/秒。
- 本项目：胶囊 6dp 高（2.0/2.2 线宽、振幅 1.3），矩形卡片 10dp 高（3.6/4.0、振幅 2.0）；未充段保持直线，中间留空隙（胶囊 6dp、矩形卡片 8dp，随线宽补偿）。

### Menus
- Baseline 容器 4dp；M3E 分段菜单 16dp、item 48、水平 16、选中 12dp 胶囊、组 gap 2、组内 padding 4。
- 打开：scale 0.8→1（fast spatial）+ alpha（fast effects）。
- 本项目菜单 12dp、item 分组圆角 8。

### Tooltip
- 反色：inverse-surface / inverse-on-surface；plain 4dp（本项目可 8）；padding 8×4；最大宽 200。

### Loading indicator
- 容器 48、图形 38；7 形状每 650ms 切换；形变 0.6/200；旋转 4666ms。

### Switch
- 轨道 52×32；handle 24/16，按下 28；只动 handle，不缩放轨道。

### Dialog / Sheet
- Dialog 280–560、28dp、surfaceContainerHigh、padding 24。
- Sheet 最大 640、顶部 28dp。

## 7. 常见误用

1. 到处用 full 圆角（大面板应 16–20/28）。
2. 连接组每段 full 或中缝塞 1dp 描边（应 2dp 缝 + 内角）。
3. state layer 做成矩形，不跟随胶囊/分段圆角。
4. Width 与 Scale 同时动画（双重加速、不跟手），二选一。
5. 颜色/透明度用欠阻尼弹簧（会闪）。
6. 按下缩放过大（36 控件别低于 0.94）。
7. 触控命中不足 40/48。
8. 百分比号到处出现（本项目只在托盘悬浮提示保留）。
9. 深色用 #000、浅色用 #FFF。
10. 波浪在 0%/100% 仍保留波峰。

## 8. 本项目当前决策

- Footer 左组：刷新圆胶囊 + 状态胶囊（`1/1 ｜ 本机电量`，1dp 细线），Secondary 容器色。
- Footer 右组：设置/更多连接式分段胶囊，Primary 容器色，每段 42 宽 × 36 高，外 R18 / 内 R4 / 缝 2；按压 +10 DIP 权重重排。
- 设置页：卡片与设备列表同样按组圆角（外 20/18、内 8，间距 4）；两个二选一控件是连接式分段，按压按列权重让位。
- 底部按压：宽度权重重排，弹簧 0.6/800，保持 220ms 后回弹；宽度与 Scale 分开，不写同一属性。

### 本项目命名的三个 M3E 手感

- **M3E Elastic Press（弹性挤压）**：按下 X 1.045 / Y 0.955，ζ=1.0、90ms（按下不过冲）；释放 ζ=0.55、240ms 过冲回弹；指针扫过时按速度额外叠加最多 3% 挤压。用于面板布局/电量背景分段、设置、更多、选项按钮。
- **M3E Weight Shift（权重让位）**：被按段 +10 DIP，同组其它段等量缩（保持总宽）；保持 220ms 后用 expressive fast spatial（0.6/800）回弹。动的是真实 Width/Column，不用 Scale 假装变宽。用于底部设置/更多组和设置页分段组。
- **M3E Shape Stretch（形状生长）**：选中段 10 圆角 → 胶囊（半径=高度/2），另一段胶囊 → 10，240ms emphasized 曲线；必须逐帧 `CompositionTarget::Rendering` 驱动，不能用 16ms 计时器（120Hz 屏会掉到 60fps）。
- **M3E Shape Press（形状按压）**：色块/图标按钮按下 R18/R22 → 8 方圆形 + X 1.05 / Y 0.94 挤压；逐帧 1/240s 子步 + fast spatial 0.6/800；释放 240ms 过冲回弹。

### 主题色色板

- 4×2 色块：按钮 56 DIP，内部 44 DIP 四象限配色圆（该 seed 的 primary / tertiary / secondary / surfaceContainerHighest 各占一格），间距 8–10，整组居中；hover 8% / pressed 12% state layer，形状与色块外框一致。
- 未选中为圆形（内容 R22）；选中 morph 成 R18 方圆形外框（内容 R10），选中瞬间 scale 0.94→1（ζ0.45 / 180ms）。用户明确不要 3 DIP primary 描边环，代码保留环结构但始终 `Opacity=0`。
- 形状 morph 逐帧 spring ζ0.6 / k380，`CompositionTarget::Rendering` + QPC + 1/240s 子步。
- 不使用勾选图标：形状变化已经表达选中；点击不重建色块，原地更新。
- 按压只做 X1.05 / Y0.94 挤压（按下 55ms、释放 ζ0.5 / 220ms），圆角 morph 专属选中态。

### 自定义主题色面板

- 内联子表面：`surfaceContainerHigh + Primary wash`、R16、padding 12；顶部 36 DIP 预览圆 + 十六进制值 + 36 DIP R18「应用」按钮。
- 色相条：28 DIP 高、R14 全圆角、水平彩虹渐变（12 个 stop，S 0.62 / V 0.78）；thumb 24 DIP 白色描边圆环，内部填当前色。拖动时 thumb 1.12 / 0.92 挤压，释放 ζ0.5 / 220ms；预览圆与 hex 实时更新，点「应用」后才收起并换色。
- 面板顺序：标题 → chips → 取色器 → 色块；取色器在 chips 下方展开，窄窗口底部也能完整可见。
- 展开 320ms 逐帧 Height + `RectangleGeometry` Clip；收起两段式：先 220ms 在原高度淡出 + 缩到 0.94（布局不动），再 180ms 在不可见状态收回 Height，下方卡片平滑让位。
- **不要操作 ScrollViewer 的 `ChangeView`**；收起时把焦点移到设置页标题栏的返回按钮（不在 ScrollViewer 内容里）；换色延后到收起结束再应用，避免主题重建和动画抢 UI 线程。
- ScrollViewer 会吞掉拖动中的 PointerMoved：拖动期间用 16ms 光标轮询 + 屏幕位移差分（`GetCursorPos` 差值 ÷ DPI scale，叠加按下时的本地 x）驱动 hue，并临时禁用 `VerticalScrollMode`。不要用 `TransformToVisual` 换算，隐藏宿主的 -32000 偏移会污染结果。
- 「应用」按钮是静态 XAML + ThemeResource，换色时必须命令式重涂 `PrimaryContainer / OnPrimaryContainer`。
- 「跟随系统 / 自定义」chip 用返回按钮同款果冻：按下 X 1.22 / Y 0.90，回摆 0.97 / 1.03，260ms 回到 1；按下即完整播放，松开不截断。

### DPI 调节

- 档位行是 M3E 分段胶囊：34 DIP 高、间距 6；**静息（未选中）R17 全圆角胶囊，点击选中的那段形变成 R10 圆角矩形**（用户 2026-11-18 明确要求这个方向，和 Material 默认相反）；切换时旧选中 R10→17、新选中 R17→10，用 `AnimateSegmentShape` 240ms 连续 morph。横向滚动条是浮层，档位 Grid 底部必须留 12 DIP，否则滚动条会压住数字。面板布局、电量背景两个分段控件同向：选中段 R10，未选中段全胶囊。
- 自定义 DPI 是 40 DIP 自适应 M3E 滑杆（**无应用按钮**）：轨道 10 / R5，手柄 3×28（按下 2×28），**手柄两侧各留 5 DIP 空隙**（已完成/未完成轨道都不穿过手柄，短滑杆也能看清），末端停止点 3 / 距末端 5；激活轨道与手柄 `primary`，未激活轨道 `secondaryContainer`。数值用右侧 13px 标签，不显示滑杆内气泡。位置轴用 ζ0.55 / stiffness 450 弹簧（MechControl `SetRatioTarget` 的第四参数是 stiffness，不是周期），拖动时手柄带跟随和过冲；松手后 350ms 自动写入，连续拖动只写最终值；松手时手柄 Scale 0.7/0.92 → 1 弹簧（ζ0.55 / 220ms）做回弹，按下重置 Scale 防止中断留残影。拖动期间必须挂起设置页/DPI 区的快照重建，并在按下时停掉上一次的自动应用计时器，否则会闪回设备旧 DPI。写入未确认的 2.5 秒内也要挂起 DPI 重建，当前值先乐观更新，避免被旧快照打回。
- 右侧数值是全圆角胶囊（54×28 / R14，`surfaceContainerHighest`），hover 叠 8% `onSurface` 高光，按下 12%；点击后宽度/圆角走弹簧形变成 72×28 / R10 的输入胶囊（宽度 ζ0.6/500 允许轻微过冲，圆角 ζ1.0/800），并叠一次 0.94/0.96→1 的 scale pop。编辑态显示 `PlaceholderText="输入"`，光标必须可见。WinUI TextBox 默认模板的 `ContentElement` 是 stretch，`VerticalContentAlignment` 实际不生效，文字/光标会贴顶；28 高、FontSize 13 时用 `Padding="0,6,0,0"` 把内容压到垂直中线，`TextAlignment="Center"` 保证水平居中。**不要用 Opacity=0 或占位层隐藏 TextBox**，会拿不到输入焦点。关键坑：MyFinder 的 Flyout 弹窗带 `WS_EX_NOACTIVATE`，只在 XAML 里 Focus 时键盘事件仍留在原前台软件（录屏里数字打进了终端）。**不要清 `WS_EX_NOACTIVATE`**：清掉会触发 light-dismiss，面板直接被关掉；也不要改用 `WH_KEYBOARD_LL` 全局钩子 + 自绘文本，本机钩子安装成功但收不到任何按键。正确做法是保留 NOACTIVATE、继续用真实 TextBox：进入编辑先 `SetForegroundWindow(m_hwnd)` 把宿主窗口抢回前台，再 `Focus()` TextBox；下一个调度回合再 `SetForegroundWindow(m_hwnd)` + `::SetFocus(FindFlyoutPopupWindow())` + 再 Focus 一次。实测真实按键（`keybd_event`）输入 600/1000 并 Enter 能写回设备。显示后立即 Focus，再在下一个调度回合补一次 Focus。输入变化时实时校验：合法时提示切换为「Enter 或点外部应用」，非法时显示范围/步进提示，旧错误不会残留。Enter 或点击胶囊外都会应用合法值；只有空输入点外部才取消。面板被托盘/外部点击关闭时，也会提交合法值，非法或空值才丢弃。Escape 直接取消。排查日志记录原始文本、解析值和拒绝原因；`DebugLog` 超过 512 KB 自动删除重建。胶囊所在列固定 72 DIP、胶囊居中，宽度 morph 不会触发整行重排；形变用 `CompositionTarget::Rendering` 逐帧弹簧。写入响应或快照到达时，如果滑杆/胶囊弹簧还在跑或写入未确认，先挂起重建并 400ms 后对账，保证动画完整播完。点击外部必须用 Root 级 PointerPressed 区分是否点在胶囊内，取消时同时隐藏输入框和焦点，不能留下闪烁光标。只有引擎给出连续可写范围（`custom`）时才显示；范围/步进放在下方 12px 说明：「400–4000 · 步进 100 · 松开自动应用」。拖动时临时禁用设置页垂直滚动，松开恢复；按下只收窄手柄，不加圆形 hover 底。
- 校验在客户端先做一次（范围、步进），写入仍由引擎重新校验身份、当前值和范围；失败只更新 hint，不隐藏 DPI 卡。
- DPI 读取是瞬时证据：身份刷新或 0x2201 超时时保留上一次成功值（`canSet=false`），只有明确 `dpi_not_supported` 才清空；设置页在 DPI 证据变化时只局部重建 DPI 区，不重建整页。
- 已接入协议：罗技 0x2201（M650 L 实测 400–4000 步进 100，自定义 1200 写入/读回/恢复通过）；迈从 0x12 0x67 读配置、0x12 0x57 回写当前档位（K7 Ultra 待实机验证）；雷柏 0x888/0x898 档位、0xBA 输出报文 + GET_REPORT(Input)（VT3 V2 待实机验证）。后两者在设备不在场时不会产生 DPI 证据，也不发送任何写入。

### 高刷屏切页性能

- 页面高度动画每帧会做一次整页布局 + `SetWindowPos`，亚克力窗口重设很贵；`CompositionTarget::Rendering` 在 300Hz 屏上会回调 300 次/秒。用户明确否决 60Hz 封顶（“60hz太卡了”），高度动画必须保持刷新率，不能靠降帧换性能。
- 切页保留原始的逐帧窗口高度长高（`AnimateRootHeight` + `SetWindowPos`，easeOutBack）。用户明确选择这一版；60Hz 封顶和“一次性换高 + 淡入淡出”都被否决。窗口级亚克力的尺寸无法由 GPU 插值，若要同时保留长高和 300Hz，只能改成固定窗口 + 自绘亚克力（CompositionBackdropBrush + clip），目前不做。
- 环/波浪的 8ms 计时器和 `timeBeginPeriod(1)` 不能和切页高度动画同时跑；`ShowDeviceDetail` / `ShowDevicePage` 的 `StartRingAnimation` 放到高度动画完成回调里，切页开始时先 `FinishRingAnimation`。
- 设置页预热从面板打开后 80ms 延后到 900ms，并在环形动画、切页动画、设置页已打开时跳过重试。
- 同一个手势会被胶囊和卡片根的 `Tapped` 各触发一次；`ShowDeviceDetail` 必须对“同一设备已在详情页”直接返回，否则会重建两次并把环动画提前到切页期间。
- 诊断日志：`%TEMP%\mfb-open.log` 的 `nav done ... applies=N maxGap=Xms maxTick=Xms`；`maxTick` 是单次回调耗时。若保持刷新率仍明显掉帧，下一步改为固定窗口尺寸 + 内容裁切/位移，彻底去掉动画期间的 HWND 重设。

### 托盘与轮询

- 2.4G 外设的厂商电量读取是主动 HID 事务（例如 Lofree：`START → 0xAA 在线 → 0x1A 电量 → END`），会打断键盘/鼠标的休眠计时。面板收起后停止高频轮询，托盘与 tooltip 沿用最后一次读数；打开面板时立即 `RequestPoll(true)` 刷新。
- **Lofree 有线模式**：有线 PID `0x0024` 的 HID collection 用 63 字节帧发 `0x1A` 可读到电量（实测 HYZEN67 62）；`0xAA` 在线检查在有线模式下恒为 0，必须跳过而不是当成离线。有线读数复用接收器 key `lofree:0025`，历史不分叉；`charging=true/chargingKnown=true`，保持在线并 5 分钟补查。**只要有线 PID 存在，即使本次有线读取失败回退接收器，也必须强制 charging=true**——否则数据源切换会让通知边沿抖动、反复弹“正在充电”。通知侧还要求持续未充电 ≥2 分钟才重新武装。
- **耳机无音频时不轮询**：用户要求空闲不唤醒耳机。无音频时 `PollHeadsets` 直接返回，不按时间查询。充电提示依赖四条一次性/热路径：① 有音频时 1 分钟轮询（充电中 5 分钟）；② 音频刚停止 3 秒后补查一次，此时耳机通常还醒着；③ 默认音频端点名称/形式变化；④ `WM_DEVICECHANGE` USB 设备增删（3 秒去抖）。插线是否产生系统事件由硬件决定。通知侧设备从完整快照消失时清掉充电边沿，重新插上仍会提醒。充电中的键盘/鼠标保持在线并每 5 分钟补查（非耳机，插线时需追踪进度）。
- 离线/休眠设备不做变暗或「离线」标记：托盘图标和 tooltip 只保留最后一次读到的电量，避免把“收起后无法感知休眠”的局限暴露成错误状态。不再为“实时性”恢复后台轮询。
- 2.4G 设备清理必须在**每次快照**检查在线 PnP 实例（`topology.present_instances()`，cfgmgr32 present-only，5 秒缓存），不能依赖全量拓扑轮——日常轮询走 `RequestPollDevice`，全量轮几乎不触发，会导致拔掉的接收器设备长期残留。休眠设备接收器仍在，不删除；接收器消失 5 分钟后从列表和历史删除。
- **M3E 图标（2026-11-18 最终版）**：应用图标确定为 **M3 baseline 紫 `#6750A4` 平底 squircle + 白色 45° 斜向上胶囊 + 紫色波浪条镂空**；不使用绿色，也不加正极凸起。用户先后否决绿色波浪、绿色竖电池和带正极的“奶瓶”造型，明确要「胶囊型，中间是波浪条」：胶囊本体是全圆角 pill（720×380、R190），中间挖一条 30 粗、振幅 60 的双周期波浪，旋转 45° 后波浪沿胶囊长轴走；16px 下仍能读出胶囊与波浪。托盘设备图标从线稿改为实心圆角剪影（鼠标、耳机、键盘、手柄、电池），滚轮槽/键位/方向键等细节用 `CompositingModeSourceCopy` 挖成透明，保留托盘真实底色。充电标记最终改为**右上角实心 `LevelColor` 圆点**（直径 6/32、位置 24.2,1.6），不再画圆环和闪电：矮任务栏缩到 10–16px 时圆环与闪电都不可读，圆点是唯一能辨认的形态；所有设备类型共用同一绘制入口。底部电量条同步加粗为 12% 高的全圆胶囊（16px 下 2px、32px 下 4px），轨道透明度 25%（alpha 64），让电量色更突出；未知电量仍用三颗圆点。所有坐标仍限制在 0–20 画布内。键盘剪影的三个键位圆心必须落在 6/10/14，与键体中心 10、空格条中心 10 同轴，禁止整体偏移。
- **未知电量托盘图标**：查询失败（`percent < 0`）时不画整条空轨道——16px 下那条横线会像把设备图标“砍断一半”。保留完整实心设备轮廓，下方画三颗圆点（直径 `max(1.4, size×0.10)`、间距 `2.05×直径`、OnSurfaceVariant），表达“尚未读到电量”。已知电量仍用实心轮廓 + 底部电量条。
- **无设备 / 未知设备类型的兜底图标**：实心圆角电池（20 单位画布内 `1.5–19`，含右侧正极），内部挖一条圆角波浪，方便在 16px 下区分电池本体；不再画三颗点或超宽轮廓。旧兜底图形最右到 `x=25`，超出画布，16px 下右半边被裁掉，用户看到的就是“设备被砍成一半”。

### 电量历史与提醒（2026-12-03）

- 详情页顺序：Hero → 电量历史 → 设备信息 → 提醒 → 立即刷新 → DPI；历史卡放在 Hero 后，先看趋势再看参数。
- 历史卡：R16、SurfaceContainerHigh、padding 12；顶部 14 SemiBold 标题 + 右侧 `24 小时 / 7 天` 分段：外层 36 高胶囊轨道（SurfaceContainerHighest、R18、Padding 3），内部 PrimaryContainer 指示器 30 高 / 始终全胶囊 R15；X 用 ζ0.62 / k520 弹簧且不钳制，允许可见过冲；移动中按速度把宽度最多拉长 10 DIP，圆角保持 R15，停下精确回到槽宽。按钮背景透明；图表高 148，0/50/100 网格 + 时间刻度，面积用 Primary alpha 46→0 渐变，线宽 1.6，充电区间用 SecondaryContainer 38% 色带；轴标签和刻度必须设 `Canvas.ZIndex=10`，否则会被面积渐变压暗。少于 2 点只显示「正在积累数据」，不画假线。
- 历史统计三列：预计可用 / 耗电速度 / 上次充电；数字 13 SemiBold，标签 11 OnSurfaceVariant；电量不变也保留 20 分钟心跳点，耗电速度过滤充电区间、>15 点上升和 >72 小时间隔。
- 采样：设备在线即记录，缓存快照也写心跳（不再要求 `Fresh`）；离线不写，避免休眠后补假直线。上限 640 点，覆盖 7 天 × 20 分钟。
- 曲线：数据不足 24 小时 / 7 天窗口时，横轴按真实数据起点自适应（最少 1 小时）铺满画布；曲线用 Fritsch–Carlson 单调三次插值，保留单调性、不过冲；悬停按光标时间在相邻点之间线性插值，十字线连续跟随，不吸附离散点；图表因新采样点或尺寸变化重建时，按上次光标 x 恢复十字线与读数，鼠标未离开就持续显示。指针处理器只注册一次，重建只替换悬停回调，避免处理器叠加。
- 提醒卡：R16，标题 14 SemiBold；「低电量阈值」行右侧是 `跟随设置 / 自定义` 分段的**整条胶囊轨道**：轨道 `SurfaceContainerHighest`、高 36、R18、Padding 3，内部 PrimaryContainer 指示器 30 高 / 始终全胶囊 R15；X 用 ζ0.62 / k520 弹簧且不钳制，移动中按速度最宽拉伸 10 DIP，圆角保持 R15，停下回到槽宽；按钮背景恒透明，文字选中 OnPrimaryContainer、未选中 OnSurfaceVariant，MfChipStyle 提供 8%/12% state layer。切换「自定义」后显示步进器。
- 步进器：外层同样是一条 36 高胶囊轨道（Padding 3、R18），内部 `− / 数值 / +`；减号与加号是 30×30 透明圆钮，数值是 46×30 PrimaryContainer 胶囊（R15、OnPrimaryContainer、13 SemiBold）。点 +/− 时数字沿方向 ±6 DIP 滚入（160ms emphasized + 透明度 0.35→1），数值胶囊同时 1→1.06/0.94→1 脉冲 200ms；所有起点写在关键帧里，连点先 StopAnimation 再从布局位置重启。
- 单设备阈值 5–50、步进 5；写入历史文件走后台合并落盘，不阻塞点击。
- 设置页「提醒」卡放在托盘图标之后、开机自启之前：M3 开关 + 触发阈值步进 + 两枚 32 高 chip `充电提醒 / 充满提醒`。开关完全复用设置页已有的正确开关：handle 尺寸立即切 16/24，仅 X 用 90ms emphasized 位移，轨道保留 M3E 外轨道：关闭态 `BorderThickness=2 + Outline`，打开态 `BorderBrush=Primary` 与填充同色；thumb 周围不再额外画线，check 用同一套 220ms 缩放/旋转；禁止额外的宽度弹簧或横向 scale，状态文字显示 `开 · 20`。chip 未选中是全胶囊 R16，点击选中后 240ms 连续 morph 成 R8 圆角矩形，取消选中反向；选中用 secondaryContainer + 勾，未选中 surfaceContainerHighest。chip 行是两列 `*` Grid，按下时被按列 +10%、另一列 -20%，保持总宽，松开立即弹簧回 1.0/1.0，不保持扩张。
- 聚焦设备卡在名称下方显示「预计可用 X」；充电中或历史不足 2 点时省略，不占位。
- 产品显示名统一为 **Watt Hub**（toast、托盘提示、悬停窗口、快捷方式）；内部 exe/工程名仍为 MyFinderBattery，避免迁移安装路径和历史数据。旧 `WattHub.lnk` / `MyFinder Battery.lnk` 在安装或切换开机自启时自动清理，避免双启动。
- 通知：优先 Windows App SDK `AppNotificationManager`（Action Center，带应用名/图标）；`Register` 或 `Show` 失败、管理员启动时回退 `Shell_NotifyIcon` 气泡。低电量按设备边沿触发，充电中不发，回升 5 点后重新武装；通知正文带预计剩余时间，点击通知打开面板并进入对应设备详情（参数里带公开设备 id）。
- 充电通知按“会话”而不是按每次采样：同一充电会话只发一次「正在充电」；充电状态在数据源之间短暂抖动（Lofree 有线/接收器切换）不重复；只有持续未充电 ≥2 分钟才重新武装。充电中到达 100 时补一次「已充满」；拔下时若 ≥95 且会话内没发过，也补一次。**充电会话不能被“设备不在某次快照里”重置**：`RetainDevices` 只清理低电状态（`m_wasLow`），不清理充电会话；会话只由一次真实的 `charging=false` 样本结束。**进程启动后的第一次观察只记录状态不发提示**（`m_chargingSeeded`）：应用重启/安装更新时，正在充电的设备不会重复弹。启动方式改为普通权限的 Startup 快捷方式后走 Action Center toast，不再回退托盘气泡。
- 离线文案：有上次读数显示「睡眠或关闭」，从未读到才显示「未连接」；托盘 tooltip 同步，并追加该设备的预计可用时间。

### 深浅色模式

- 主题色卡片内「深色模式」开关：轨道 52×32、handle 24、行程 20；深色 = Primary / OnPrimary，浅色 = SurfaceContainerHighest + Outline。状态文字显示「跟随系统 · 深色/浅色」或「深色/浅色」。
- 持久化 `themeMode`：空 = 跟随系统，`dark` / `light` = 手动固定。启动时必须在第一帧前设置 `RootGrid.RequestedTheme`。
- 切换链：`RequestedTheme` → `ApplyToResourcesWithSeed` → `RefreshMaterialVisuals`（重建设备卡、设置页托盘行/DPI、托盘图标）。
- **Flyout 亚克力底色不能只跟系统主题**：手动切浅色时用 `UpdateFlyoutTint()` 命令式重设（深 #4D000000 / 浅 #5CFFFFFF），否则浅色内容会配深色缝隙。
- 托盘图标渲染器必须接收应用主题（`SetTrayDarkMode`），不能用系统 `SystemUsesLightTheme` 缓存。
- 状态文字是开关外的说明，不放轨内；开关用 Button 承载（Grid+Tapped 在设置页里不可聚焦、键盘不可达）。

### 矩形磁贴 / 拼图布局

- 「全宽胶囊」改为「矩形」，`panelLayout=full`：1 台全宽 316×160；2 台两张 154×160 并排；3 台上排两张 + 下方 316×84 全宽长横条；4 台以上 2×2 网格，单卡高 160。
- 3 台：上排两张 154×160，第三台做成 316×84 全宽横向长条放在下方；长条内水平排图标、名称+波浪、电量徽章。
- 矩形卡圆角外 20 / 内 8：2 台左卡 `{20,8,8,20}`、右卡 `{8,20,20,8}`；3 台上排左 `{20,8,8,8}`、右 `{8,20,8,8}`、横条 `{8,8,20,20}`；2×2 网格只有最外圈四角 20；1 台四角 20。
- 不显示「已连接/未连接」chip；卡片本体用中性 `ThemeCardBrush`，和双列胶囊一致，颜色交给图标和电量徽章。
- 电量数字与设备图标同处卡片顶部一行、右对齐，放在 64（紧凑）/92 DIP 的花瓣或圆形底板中（跟随「电量背景」设置），数字 32/48、不带 `%`；底板 PrimaryContainer，低电 ErrorContainer；花瓣振幅 `min(2.4, 1.1*size/30)`，`UpdateWavePath` 基准半径减去振幅，防止顶部花瓣被裁。
- 每张卡各自一条 M3E 线性波浪电量条，矩形卡加粗：高 10、轨道 4.0、活动 4.5、振幅 2.2；波长 30（紧凑）/38（宽卡）；轨道 SecondaryContainer、活动段 `MakeRingBrush`。
- 所有线性波浪条统一带 M3 stop dot：电量 >90% 但未满时，在整条轨道右端画圆点（直径 `min(4, 轨道粗细 × 0.6)`、活动色、Opacity 0.8），用 ζ0.6 / k420 弹簧从 0 液态放大出现，满格/普通电量不显示；活动段末端禁止圆点。轨道粗细按高度映射：6→2、10→4、14→6。
- **stop dot 必须与轨道末端圆帽同心**：圆点圆心落在圆帽圆心，轨道在圆点出现时提前 `轨道粗细/2` 收尾（`UpdateLinearWavePath` 的 `endInset` 参数）。圆点到圆弧、上边界、下边界的间隙统一为 `(轨道粗细 − 圆点直径)/2`，整个圆点完整落在条内，不能贴右边缘或溢出。设备大卡、紧凑卡、焦点条、打开动画四处必须一致。
- stop dot 的 scale 必须区分两种时机：打开动画运行中（`m_ringPeriodActive`）由 `TickRingAnimation` 驱动；面板已打开、电量刷新重建卡片时，`SizeChanged` 里必须立刻把 scale 写成最终 1/0。否则新卡片的圆点一直停在 scale 0，表现为圆点“有时候突然消失”。
- 设备图标放大到 32/36，完全复用双列胶囊映射：键盘 PrimaryContainer 圆角方、耳机 TertiaryContainer 花瓣、手柄 SecondaryContainer 菱形、鼠标 SecondaryContainer 圆形；低电 ErrorContainer；花瓣振幅按 `badgeSize/26` 缩放。
- 充电指示：设备在线且 `charging=true` 时，图标徽章边缘叠一圈同轮廓亮细线（尺寸 = `badgeSize`、Primary、1.5 DIP、静止不旋转）；圆 / 圆角方 / 花瓣 / 菱形逐形状跟随，花瓣环振幅与徽章一致。线必须贴在徽章边缘，单线，禁止外扩留缝做成双环。低电量时环仍用 Primary，徽章保留 ErrorContainer。胶囊双列、胶囊全宽、矩形卡、底部横条四处都接入。 耳机字形 `E7F6` 的墨迹在字形框内偏下约 1 DIP，32/36 徽章内必须给 FontIcon 加 `TranslateTransform Y=-1` 上提，否则视觉上不居中；其它设备字形不需要。
- 矩形模式不做 hover 液态放大，点击进详情；Path 几何作为命中层，内容 `IsHitTestVisible=false`；保留 0.985 按压缩放 + 8%/12% state layer。
- 矩形/拼图更高，切换布局后必须同步原生 Flyout 高度，否则内容会被旧窗口高度裁掉。
- 矩形卡片：R20/R8 分组圆角；48 图标徽章按设备类型换形（圆/圆角方/7 瓣花/方圆形）；右侧 58 实色徽章 + 26 号数字；波浪 10dp。
- 胶囊卡片：右侧 30 实色徽章 + 12 号数字。
- 电量数字不上百分比号；托盘悬浮提示保留 `%`。

## 9. 来源

- https://m3.material.io/
- https://m3.material.io/blog/building-with-m3-expressive
- https://m3.material.io/styles/motion/overview/how-it-works
- https://m3.material.io/styles/motion/overview/specs
- https://m3.material.io/styles/shape/shape-morph
- https://m3.material.io/components/button-groups/overview
- https://m3.material.io/components/split-button/overview
- https://m3.material.io/components/progress-indicators/overview
- https://m3.material.io/components/loading-indicator/overview
- https://m3.material.io/components/menus/overview
- https://m3.material.io/foundations/interaction/states/state-layers
- Compose: `MotionScheme.kt`、`ExpressiveMotionTokens.kt`、`ButtonGroup.kt`、`WavyProgressIndicator.kt`
- https://github.com/material-components/material-web
- https://github.com/material-foundation/material-color-utilities
