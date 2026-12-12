# 18 · 游戏内 HUD/UI：真 Principia 对照与 v2 1:1 目标

> 日期：2026-12-11。本文件是本轮"理解原版游戏内 HUD/UI 并文档化"的交付物，也是下一阶段 **M5.5 游戏内 UI/HUD 1:1** 的实现依据。主界面、KSP 主菜单、安装/迁移对话框不在范围内。
>
> **权威顺序**（用户决定，D025）：**真 Principia KSP 模组 > 旧游戏（`D:\Principia` legacy）> 当前 v2**。若旧游戏与真 Principia 冲突，以真 Principia 为准；KSP 专属外壳（Unity IMGUI/ScenarioModule/工具栏/导航球贴图）必须抽象为 v2 的等价物，而不是逐行照搬。
>
> 参考源码：`https://github.com/mockingbirdnest/Principia`，本地 shallow clone 于 `D:\toolchains\Principia-reference`，commit **`6fbcaa9`**（"Merge pull request #4779..."）。旧游戏源码：`D:\Principia`（tag `legacy-final`）。两份源码均只读分析，未修改。
>
> 真 Principia 仓库不提供游戏内 UI 截图；本文的布局/控件/文案按 C# 源码与 `localization/en-us.cfg` 重建，精确像素外观仍建议后续在 KSP+mod 中截图对照（M5.5 验收时补齐）。
>
> 证据：[`docs/research/principia-ui-real-notes.md`](research/principia-ui-real-notes.md)（402 行，逐控件 path:line）与 [`docs/research/principia-ui-old-notes.md`](research/principia-ui-old-notes.md)（919 行，逐控件 path:line）；本文件做综合与目标设计，精确行号以两份 notes 为准。下文 `A:`=`ksp_plugin_adapter/`、`K:`=`ksp_plugin/`、`L:`=`ksp_plugin_adapter/localization/`。

---

## 1. 真 Principia 游戏内 UI 总览

### 1.1 技术形态

- 全部 UI 是 **Unity IMGUI (`OnGUI`)**：每个窗口一个 `GUILayout.Window`，克隆 KSP skin，单位 `25 px × UI_SCALE × UI_SCALE_APPS`（`A:window_renderer.cs:8-14`）。
- **非模态、可拖拽、自动尺寸**：内容变化时 `ScheduleShrink` 把 w/h 归零再在 Layout 重排；首次显示居中于 `(Screen.width-w)/2, Screen.height/3`；窗口至少 50 px 留在屏内；没有 resize 手柄、没有 dock/snap（`A:window_renderer.cs:142-248`）。
- **输入锁**：鼠标在窗口矩形内时锁 KSP 控制（`ALLBUTCAMERAS|CAMERACONTROLS & ~ALL_SHIP_CONTROLS`），阻止地图在窗口下平移/缩放；移出或隐藏即释放（`A:window_renderer.cs:115-127,296-300`）。
- **窗口 chrome**：`SupervisedWindowRenderer` 在右上画 `×`；每窗口 `show / must_centre / x / y` 存入 ScenarioNode（宽度高度不存）；Z-order=构造顺序，MainWindow 最后构造因此在最上（`A:window_renderer.cs:271-348`；`A:ksp_plugin_adapter.cs:371-384`）。
- **tooltip**：任何 `GUI.tooltip` 记录后 500 ms 以额外 `GUI.Window` 显示在光标旁，宽 8 u（`A:window_renderer.cs:192-223`）。
- **全局显隐**：KSP `onShowUI/onHideUI` + 4 个 KSC 设施 spawn/despawn 事件统一 gate；隐藏时清输入锁（`A:ksp_plugin_adapter.cs:925-944,1103-1110`）。

### 1.2 窗口清单（9 个）

| # | 标题 | 类/生命周期 | 何时显示 |
|---|---|---|---|
| W1 | **Principia** | `MainWindow`，单例，ScenarioModule 持久化 | 构造即显示；KSP 工具栏按钮切换；点击地图上的 manœuvre marker 也会打开 |
| W2 | **Flight plan** | `FlightPlanner`，单例，持有 burn editor 列表 | W1 的 "Flight plan..." 按钮 |
| W3 | **Orbit analysis**（动态描述） | `CurrentOrbitAnalyser` | W1 的 "Orbit analysis..." 按钮 |
| W4 | **Final orbit analysis…** | `PlannedOrbitAnalyser`，由 W2 持有/重建 | W2 每个 coast 行的 "Analyse final trajectory..." |
| W5 | **Plotting frame selection (...)** | `ReferenceFrameSelector<PlottingFrameParameters>`，单例 | W1 的 plotting frame 按钮 |
| W6 | **Manœuvring frame selection (...)** | `ReferenceFrameSelector<NavigationFrameParameters>`，每个 burn editor 一个 | W2 中每个 burn 的帧按钮 |
| W7/W8 | 安装/世界末日 `Dialog` | 模态、无 × | 加载错误等 |
| W9 | 存档迁移监视 | 模态、强制暂停 | 读入旧档迁移时 |

真 Principia **没有**全局快捷键；键盘只在 DifferentialSlider 文本框内（↑/↓ 调数位、Enter 提交、Esc 取消、滚轮调数位）。所有操作通过工具栏、窗口按钮、地图 marker 和 KSP 自身速度模式/时间加速完成。

---

## 2. 逐窗口布局（1:1 实现的精确顺序）

### 2.1 W1 MainWindow（`A:main_window.cs:184-321`）

从上到下：

1. **插件未启动警告**：`#Principia_MainWindow_PluginNotStarted` = "Plugin is not started"，橙色，仅 `!PluginRunning()`。
2. **新版本公告**：仅当当前日期超过 `next_release_date_`（2027-01-07）时显示多行 TextArea；文案 `#Principia_MainWindow_NewMoonAnnouncement[WithKspDeprecation]`。
3. **版本行**：`BeginVersion` → 去掉后 20 字符哈希 + "-" + platform，灰色 info。
4. **Max history length**：`DifferentialSlider`，标签 `#Principia_MainWindow_HistoryLength` = "Max history length"，范围 `[10,∞)` s，log 3→7，格式 `d h min`，默认 **7 天**（604800 s）。
5. **Target vessel 行**（有 `orbitTargeter` 且地图视图或有目标船时）：
   - 地图视图：toggle `#Principia_MainWindow_TargetVessel_Select` = "Select target vessel..."；
   - 有目标船：label `Target: <<1>>`、按钮 `Clear`（2 u）、`Switch to`（KSP 聚焦/切换）。
   - 行消失时窗口 shrink。
6. **Plotting frame 按钮**：`#Principia_ReferenceFrameSelector_ToggleButton` = "<<1>> selection (<<2>>)..."，如 "Plotting frame selection (Earth-Centred Inertial)..."。
7. **Declutter 行**：`Show:` + 两个 toggle `Unpinned markers`、`Unpinned celestials`；两者是**按 plotting frame 保存的集合**（每个 frame 各自记住隐藏状态），用 `frames_that_hide_unpinned_*_lie` 持久化。
8. **两个窗口按钮**：`Flight plan...`；`Orbit analysis...` / `Analysis: <<1>>...`（后者带一行轨道描述）。
9. **Prediction 行**：
   - `Prediction:` 标签；
   - `Tolerance:` 离散选择器，值 `{1 mm,1 cm,10 cm,1 m,10 m,100 m,1 km,10 km}`，默认 **1 cm**；
   - `Steps:` 离散选择器，`2^2 … 2^24`，显示 `0.0e0`，默认 **1024**；
   - 改变时把 **length tolerance 与 speed tolerance 都设为该值**、`max_steps` 设为该值，保持 `integrator_kind`；每帧从 C++ 读回并映射到最小的大于等于实际值的表项。
10. **KSP Features 可折叠节**：
    - toggle `Display patched conics (do not use for flight planning!)`（v2 无 KSP patched conics，KSP-only）；
    - 地图视图时：`Select target celestial...`、`Target: <<A:1>>`、`Clear`。
11. **Logging Settings 可折叠节**：Verbose 0–4、Log/stderr/Flush 三列、INFO/WARNING/ERROR/FATAL 阈值 toggles、`Record journal (starts on load)` + ON/OFF。KSP/工程调试专属，v2 **不移植**（可保留 debug 日志设置但不必 1:1）。

### 2.2 W2 FlightPlanner（`A:flight_planner.cs:82-568`）

状态在 **Layout 事件**刷新（保证 Layout/Repaint 元素一致）；布局顺序：

1. **Flight plan 标签页 A…J**：最多 **10** 个计划，按钮式 toggle，当前计划 lit。点击选择计划并重置 plan length/burn editors。无计划时按钮 `Create flight plan`；计划数 1..9 时 `+` 按钮；创建计划于 `CurrentTime()+3600 s`，初始质量=当前总质量。
2. 选中计划存在时：
   a. **Plan length** DifferentialSlider：标签 `Plan length`，范围 `[10,∞)`，log 0→7，格式为"距 plan start 的时长"，解析回绝对时间；改变 → `FlightPlanSetDesiredFinalTime`，重置 optimizer。
   b. **Deadline tickle**：C++ 报告 `is_deadline_exceeded` 变化时，重新提交 final time 以让计划重试。
   c. **Max. steps per segment**：`2^6 … 2^20`，格式整数；`min`/`−` / TextArea / `+`/`max`。
   d. **Tolerance**：`1 µm … 1000 km`（`1e-6…1e6` m），length/speed 同步调整。
   e. **Total Δv**：`Total Δv : <<1>> m/s`，Σ burn editor Δv，三位小数。
   f. **状态/警告块**：橙色多行，最大高度固定防抖动；见 §2.2.1。
   g. **计划操作**：
      - 0 个 maneuver：`Delete flight plan`；
      - 否则：`Rebase`（从当前实际状态重启，丢弃过去 maneuver，执行中拒绝）、`Duplicate`（最多 10 个）。
   h. **Optimization 节**（仅 plotting frame 中心是天体时）：
      - `Optimization parameters for <<1>> flyby`；
      - `Altitude`（m，默认 10000）与 `Inclination`（°，默认 0，带 On/Off toggle；Off 时不做倾角优化）；
      - 改变参数会重建 optimizer driver；C++ 指标 = 中心距离(权重1) + Δv(1e3) + 可选倾角(1e6)。
   i. **Upcoming/Ongoing maneuver**：
      - 未来：`Upcoming manœuvre #<<1>>:` + `Ignition <<1>>`（倒计时）；
      - 进行中：`Ongoing manœuvre #<<1>>:` + `Cutoff <<1>>`；
      - `Show on navball`（有 stock patched conic solver 时）；`Warp to manœuvre` → `TimeWarp.WarpTo(initial_time − 60)`；
      - 全部过去：橙色 `All manœuvres are in the past`。
   j. **从地图 marker 聚焦**：点击 marker 打开 W1+W2 并把对应 burn editor 最小化/展开。
   k. **每个 i 的 Coast 行 + Burn 行**：coast 行显示 `Coast for <<1>>` 或 `Coast in <<1>> for <<2>>`；`Add manœuvre` 插入新 burn（初始时刻 = 当前+60 或上一 burn end+60）。
   l. **Final coast**：最后一行 `Analyse final trajectory...`（打开 W4）。

编辑器语义（必须复刻）：maneuver 是常推力弧段，定义为 frame + initial time + T/N/B 或球坐标 Δv + actuator + thrust/Isp + inertially-fixed；burn 行可折叠；frame 默认 plotting frame（plotting frame 为 rotating-pulsating 时换成对应 rotating frame）；burn frame 与 plotting frame 不同时橙色警告；`t initial` 是从 time base 起的 coast 时长，time base 可切换为 plan start 或 previous maneuver end。

#### 2.2.1 状态/错误文案语法（`A:flight_planner.cs:804-911`）

橙色；由 C++ `absl::Status` 映射，含"原因 + 补救"语法：

- 失败：`computation failed with error <<1>> and message "<<2>>"`；
- `resource_exhausted`：`integrator reached the maximum number of steps <<1>>`，补救 `increasing 'Max. steps per segment' or avoiding collisions with a celestial`；
- `failed_precondition`：`integrator encountered a singularity (probably the centre of a celestial) <<1>>`，补救 `avoiding collisions with a celestial`；
- `invalid_argument`：`manœuvre #<<1>> would result in an infinite or indeterminate velocity`，补救 `adjusting the duration of manœuvre #<<1>>`；
- `out_of_range`：`manœuvre #<<1>> overlaps with <<2>> or <<3>>`（start/maneuver #k/end），补救 `adjusting the initial time or reducing the duration...` / `extending the flight plan or ...`；无 offender 时 `flight plan is too short` + `increasing the flight plan duration`；
- `deadline_exceeded`：`flight plan exceeds the period over which celestials were computed`，补救 `shortening the flight plan or waiting for a few moments`；
- `unavailable`：`flight plan cannot be rebased during scheduled manœuvre execution`，补救 `moving the manœuvre or waiting for it to finish`；
- 兜底 `changing the flight plan`；超时追加 `after <<1>>`；
- 最后 N 个 anomalous：`The last <<1>> manœuvres could not be drawn because the <<2>>; try <<3>><<4>>.`，其中 `<<4>>` = `or adjusting manœuvre #<<1>>` 或空。

### 2.3 W3/W4 OrbitAnalyser（`A:orbit_analyser.cs:217-391`）

从上到下：

1. **分析请求块**（W3；W4 不请求）：`Duration` DifferentialSlider（默认 7 天，范围 [10,∞)，log 0→7，`d h min`）+ 分析进度条；`Analysing orbit of <<1>>...`（W4 为 `Analysing final planned orbit ...`）；按钮文字带摘要 `Analysis: <<1>>...`。
2. **Graphs**（可折叠/图形按钮）：
   - 7 条时间序列：a(t)、e(t)、i(t)、Ω(t)、ω(t)、h_pe(t)、h_ap(t)；
   - 偏心矢量图 `Eccentricity vector`；
   - Лидов 参数图 `Лидов parameters`，`Show grid:` + 两个互斥 toggle `Min eccentricity, max inclination` / `Max eccentricity, min inclination`；
   - 图形由 C++ 产生像素缓冲；背景 XKCD Black，各曲线颜色固定。
3. **Analysis description**：`Orbit of <<1>> with respect to <<A:2>> over <<3>>:&#92;n<<4>>`，`<<4>>` = `<<1>> sidereal revolutions&#92;n<<2>> nodal revolutions ...&#92;n<<3>> anomalistic revolutions`（有 ground-track cycles 时插入 ` (<<1>> ground track cycles)`）；无 elements / 无 primary 时橙色警告（`could not determine elements; ...` / `<<1>> is not gravitationally bound ...`）。
4. **Lowest altitude**，下面是橙色 warning：`Collision within <<1>>` / `Collision risk after <<1>>` / `Reentry in <<1>>` / `Reentry`（按优先级）。
5. **Mean orbital elements** + 图形按钮；然后是 Periods：Sidereal/Nodal/Anomalistic period。
6. **轨道要素表**（每行 label 左、值右；带对应曲线）：
   - Semimajor axis：`1234.5±1.2 km`；
   - Eccentricity：`0.0012±0.0001`；
   - Inclination：`23.4°±0.1°` 或 `(precesses)`；
   - Longitude of ascending node：区间角度；
   - Nodal precession：`-1.23°/d`；
   - Argument of periapsis（按天体用 perigee/apogee/perihelion…）；
   - Mean periapsis/apoapsis altitude：区间长度（相对 primary 半径）。
7. **Ground track 块**：
   - `Recurrence: [νₒ; Dᴛₒ; Cᴛₒ]`，`Auto-detect`；
   - `Cycle: [revolutions =] [days]`，`Subcycle`、`Equatorial shift`、`Grid interval`（`12.3° (456.7 km)`）；
   - `Longitudes of equatorial crossings of rev. #` + `Ascending pass`/`Descending pass`，形如 `12.3°±0.1° (13.6 km)`；
   - `Mean local time of ascending/descending node`，`05ʰᵐ … ±…`。
8. 缺失值显示为 em dash `—`；W4 读取 `FlightPlanGetCoastAnalysis`，不请求分析；无计划时自动隐藏。

轨道描述分类器（C# 侧阈值）：circular `max e<0.01`；highly elliptical `min e>0.5`；equatorial `max i<5°` 或 `min i>175°`；polar `80°<i<100°`；retrograde `min i>90°`；synchronous 地面轨迹漂移/节点日 <0.1° 且 Cᴛₒ=1,νₒ=1；stationary（再 circular+equatorial）；semisynchronous（Cᴛₒ=1,νₒ=2）；sun-synchronous 节点太阳时漂移/圈 <0.001°。每天体有专门名词覆盖（heliocentric/lunar/geosynchronous、perihelion/aphelion、HCI/GSE 等）。

### 2.4 W5/W6 ReferenceFrameSelector（`A:reference_frame_selector.cs:573-703`）

1. 标题行：`<<1>> (<<2>>) reference frame:`（全名+缩写；ru 用 navball 短名，en/fr/zh 用全名——这是真实的 per-locale 差异）。
2. 多行说明（4 u 高）：目标船帧 / 中心天体的 3 行固定说明（中心固定、赤道水平、是否旋转）；类型文案见 §4。
3. **天体树（左）+ 帧类型 toggle 网格（右）**：
   - 树行：展开 `−/`+`、天体名、pin 按钮（`Pin`）、focus 按钮（`Focus`，地图视图）；Target vessel 伪行缩进一层，标签 `Target: <<1>>`；
   - 网格按钮（2.25 u 列，lit=选中）：body-centred inertial、body-fixed surface、body-centred parent-direction，以及（仅 plotting frame selector）rotating-pulsating/Lagrange；maneuvering frame selector 只有前三种；目标帧 cell 只在目标行；
   - 名称/缩写：`<<1>>-Centred Inertial` / `<<2>>CI`、`<<1>>-Centred <<1>>-Fixed` / `<<2>>C<<2>>F`、`<<1>>–<<3>>–Orbit` / `<<2>><<4>>O`、`<<3>>–<<1>> Lagrange` / `<<4>><<2>>L`、`Target–<<1>>–Orbit` / `Tgt <<2>>O`；
   - tooltip：inertial "for perturbed Keplerian trajectories around <<A:2>>"；surface "for operations involving the surface...：landings, remote sensing, imaging, ground communications, etc."；parent-direction "for flybys of <<A:2>>, transfers to or from it."；Lagrange "for low-energy transfers or orbits about the ... Lagrange points."。
4. **Plottable time interval**（仅 plotting selector、无 target frame、地图视图、有 active vessel）：
   - `Plotting` 标签，两个 DifferentialSlider：
     - `Midpoint (MET)`（≥0，log 2→6，zero 按钮=clock，tooltip `Set to now.`，值=CurrentTime−launchTime）；
     - `Duration`（≥0，log 2→6，zero 按钮在 `∞` 与 `0` 间切换；∞=int max s）；
   - 通过 `VesselGet/Set/ClearPlottingFramePayload` 作用于 `[launchTime+mid−dur/2, launchTime+mid+dur/2]`，payload 按 plotting frame 键控；`(0,∞)` 清除。
5. 语义：`Centre()`（单天体帧才有，用于 apsides/impact）、`Primary()`（two-body 帧）、`FixesBody()`（隐藏被固定天体的轨迹）、`FrameParameters()`（parent-direction 时角色互换）。
6. 默认：body-centred inertial of home body；读档后 `UpdateMainBody` 重置（plotting frame **不跨存档持久化**）。

### 2.5 地图/HUD/on-map overlay

#### 2.5.1 轨迹线（`A:plotter.cs`，`A:ksp_plugin_adapter.cs:120-132`）

| 元素 | 默认颜色/线型 |
|---|---|
| vessel history（psychohistory） | XKCD Lime，Faded |
| vessel prediction | XKCD Fuchsia，Solid |
| flight-plan coast segments | XKCD PeriwinkleBlue，Dashed |
| flight-plan burn segments | XKCD Pink，Solid |
| target history（有可管理目标且非 target frame） | XKCD Goldenrod，Faded |
| target prediction | XKCD LightMauve，Solid |
| celestial past/future | 天体 stock orbitColor（Sun: SunshineYellow），past Faded / future Solid |
| equipotential surfaces | plotting frame primary 颜色，Solid |

- 可通过 `principia_draw_styles` 配置 `history/prediction/flight_plan/burn/target_history/target_prediction` 的 colour（HTML/XKCD 名）与 style（Solid/Dashed/Faded）。
- C++ 填充固定 10 000 顶点缓冲，每段一个 Unity Mesh，layer 9，additive；"Dashed"=`MeshTopology.Lines` 且 `vertex_count & ~1`；"Faded"=逐顶点 alpha 100%→20%。
- 预测/历史 t_max：预测到第一次地形碰撞，flight plan 到其碰撞时间；history_length 来自 W1。
- 天体轨迹：若父体已画且子体无法按像素分离（`ApR / min_camera_distance > 2 tan(angular_resolution)`）则跳过；equipotential 只画 plotting frame 的 `Primary()`。

#### 2.5.2 Manœuvre markers（`A:manœuvre_marker.cs`）

- 每个 maneuver 一个 pooled MonoBehaviour，在 scaled space 画 **Frenet trihedron**：灰色球（bulb）+ 三根圆柱箭头，方向为 plotting frame 下的 T/N/B；颜色 base LightGrey / tangent NeonYellow / normal AquaBlue / binormal PurplePink。
- 恒定视觉大小：`scale = distance(camera, marker) * 0.015 * InverseScaleFactor`；hover 放大 1.25、HSV value ×1.375。
- 悬浮/拖动/固定时显示 caption（TextMeshPro，140 pt，大致 300 px 宽）：`#Principia_MapNode_ManœuvreCaption` = `<b>Manœuvre #<<1>> </b>&#92;nΔv: <<2>> m/s&#92;n Duration: <<3>> s&#92;n <<4>`，`<<4>>`=`T` + (now−initial_time)，互动时亮绿 `(191,255,0)`，仅 pinned 时 α=0.6。
- **左键点击（未拖动）**：打开 W1+W2，聚焦该 burn editor。
- **左键拖动**：把鼠标位移投影到初始 plotted velocity 的屏幕方向，反推时间偏移并 `ReplaceBurn`（重新定时）；**右键** pin/unpin；hover/drag 时禁用 map node hover。
- 非地图视图/异常 maneuver 不显示；marker 重用会重置 hover/drag/pin。

#### 2.5.3 Map nodes（`A:map_node_pool.cs`）

- KSP `MapNode`（stock 形状），按 provenance `{vessel, Prediction|FlightPlan, ObjectType}` 池化，每种最多 **64**。
- 类型：periapsis/apoapsis/ascending/descending/approach（closest approach）/impact（patch transition）。
- 颜色：apsides=固定天体的 stock orbit node 颜色；单天体帧 nodes=Chartreuse；two-body 帧 nodes=primary 颜色；impacts=Orange；approaches=Chartreuse。
- Caption（源码见 notes）：首行 `<<source>> <<body>> Periapsis/Apoapsis:&#92;n<<alt>> m`、`<<source>> Ascending/Descending Node:&#92;n<<plane>>`、`<<source>> <<body>> Impact:&#92;n<<alt>> m`、`<<source>> Target Approach: <<distance>> m`；第二行 `T−…` + speed/out-of-plane velocity/apparent inclination。
- 点击：聚焦关联 map object / 目标选择模式；可见性由 W1 per-frame declutter 控制（`show_unpinned || pinned`）。

#### 2.5.4 参考系指示/Navball/速度显示

- KSP speed display 标题 = plotting frame `NavballName()`，值 = plugin velocity `<<1>> m/s`；目标船但非 target frame 时标题 "Target"。
- Navball 贴图按 frame 类型切换：body-fixed→surface、body-centred inertial→inertial、barycentric/rotating-pulsating→barycentric、parent-direction→body direction、target→target。
- KSP speed mode 与 frame 强制同步：target→Target；body-fixed→Surface；否则 Orbit。
- Navball 姿态来自 `plugin.NavballOrientation`；prograde/retrograde/radial/normal 向量来自 Principia Frenet，并覆盖 stock SAS 目标让自动驾驶按 Principia 系飞。
- 只保留一个 stock guidance node：第一个未来非异常 maneuver，方向旋入 stock Frenet 系，Δv=|Δv|；"Show on navball" 关闭/无未来 maneuver 时移除。
- 切换 plotting frame 时对相机 heading/pitch/roll 做连续化，roll 渐消，radial pulsation 用距离补偿（`A:planetarium_camera_adjuster.cs`）。

### 2.6 交互模型（真 Principia）

| 输入 | 效果 |
|---|---|
| KSP 工具栏按钮 | 显隐 W1；按钮状态与窗口状态每帧同步 |
| 鼠标在窗口内 | 锁 KSP 控制，防止地图操作穿透 |
| 窗口 × / 标题栏拖 | 隐藏 / 拖动 |
| Select target vessel/celestial toggle（仅地图） | 下一次左键点 vessel/celestial 设为 KSP 目标 |
| 左键点普通 map node | 聚焦相机；selection 模式下设目标 |
| 左键点 Principia node（apsis/node/impact/approach） | 聚焦关联对象 |
| maneuver marker hover / drag / click / right-click | 高亮+caption / 重定时 / 打开编辑器 / pin |
| DifferentialSlider | 滚轮调数位、↑/↓、Enter 文本编辑、Esc 取消；hover digit 有滚动指示图 |
| KSP speed mode 按钮 | 切换参考系 |
| KSP SAS | RSAS 覆盖为 Principia Frenet |
| 无全局热键 | 全部窗口按钮/地图交互 |

---

## 3. 旧游戏当前 UI（v1 事实）

旧游戏不是 KSP mod，而是 SDL2 + OpenGL + **6 个独立无边框 ImGui 窗口**（独立 UI 线程）+ GL/TTF HUD。控件/文案已由 [`docs/research/principia-ui-old-notes.md`](research/principia-ui-old-notes.md) 逐项记录，摘要：

| 面板 | 主要控件 | 与真 Principia 的对应/差距 |
|---|---|---|
| MAIN `Principia` 496×258 | SHIP/BODY PRED ±（2^n 秒）、SHIP HISTORY、ORBIT LABELS、5 个面板按钮 | 对应 W1 的 history/prediction/按钮，但缺 tolerance/steps、target vessel/celestial、declutter、KSP Features/logging、窗口 chrome |
| FIRING `Maneuver` 436×720 | 节点药丸、INSERT/DELETE、AUTO BURN、BURN OFFSET、T/N/B、FIRE PREDICT、Burn-plot frame 选择、optimizer（Pe/Inc）、反馈 | 对应 W2+W3 的混合；缺多计划 A–J、plan length、每计划步长/容差、per-maneuver frame/actuator/spherical/TNB/time base/±1 revolution、rebase/duplicate、状态语法、upcoming/ongoing、navball/warp 按钮 |
| FRAME `Frame` 368×516 | 参考系树（+/- 折叠，当前祖先展开） | 对应 W5 的树；缺 per-frame 描述/tooltip、pin/focus、目标帧、Lagrange/rotating-pulsating、plottable interval |
| ORBIT `Orbit analysis` 380×600 | body/centre 组合框、REFRESH、AUTO 2s、classical elements 表 | 对应 W3 但简化：缺 intervals、periods、nodal precession、graphs、recurrence/ground track、warnings、async progress |
| A.S.S. 392×300 | 7 个方向按钮、Steering 状态 | KSP-only 旧设计；真 Principia 无对应窗口（RSAS 由 KSP 提供） |
| WARP 360×212 | warp-to PE/AP/AN/DN/NODE、Go/Cancel、ETA/rate | 真 Principia 只有 "Warp to manœuvre"（KSP TimeWarp）；旧游戏作为 v2 差异化保留 |
| HUD（render.c） | T+ 时钟/日期/×warp；Ap/Pe/Inc + xCI/xCxF 速度；Δv/thrust/temp/throttle；RCS 3 轴 gizmo；FIRE/RCS 模式；body labels；Ap/Pe/AN/DN markers；node rings + 第一节点 TNB；IMPACT X | 真 Principia 的轨迹线/marker 语义更丰富；HUD 文本/时钟/RCS gizmo 是旧游戏/KSP 风格，需要按"纯轨道游戏"重设计 |

旧游戏值得保留/迁移的：per-frame 轨迹平滑（Catmull-Rom，见 §5）、Ap/Pe/AN/DN hover/pin tooltip、节点 marker 数字/TNB、轨迹颜色角色、HUD 的轨道读数、warp-to、A.S.S./AUTO BURN 等 v2 差异化功能。

---

## 4. 1:1 目标设计（纯轨道游戏，真 Principia 语义）

> 本设计不是照搬 KSP 控件皮肤，而是把真 Principia 的**窗口/控件语义、布局顺序、单位/排版、交互**映射到 v2 的 winit+egui。允许且要求删除 KSP 专属部分（patched conics、FAR、KSP speed mode、navball 贴图、ScenarioModule、logging/journal），但每项删除都要填入 v2 的等价物（见 §4.7）。

### 4.1 窗口框架（v2）

- egui 窗口：可拖拽、自动尺寸（内容变化时立即 fit）、首次显示居中于屏幕 1/3 高、至少 50 px 留屏内、右上 `×`、每窗口 `show/pos` 随存档保存；tooltip 500 ms 延迟、8 em 宽；窗口内鼠标事件不穿透到 3D 视图。
- Z-order：FlightPlan → OrbitAnalyser → FrameSelector → MainWindow（MainWindow 最上；maneuvering frame selector 后创建最上）。可用 egui `Window` 的 order 或手动。
- 主题：沿用旧游戏 KSP 风格调色板（`#363737` 底、`#A3A3A3` info 灰、`#F97306` warning 橙、`#9FFEB0` lit 绿；TNB 三色 `#CFFF04/#02D8E9/#E03FD8`），字体需含 Greek Δ/°、Cyrillic、′″、∞、NBSP；字号按 UI scale 缩放。
- 键盘：无全局热键（与真 Principia 一致）；DifferentialSlider 的滚轮/↑↓/Enter/Esc 行为必须复刻；v2 已设置的全局热键（warp/暂停）保留为游戏控制，不占用窗口输入。

### 4.2 窗口集合（v2 版）

| v2 窗口 | 对应 | 必需内容 |
|---|---|---|
| **Principia**（Main） | W1 | history 长度；predict tolerance/steps；target vessel/celestial 选择；per-frame declutter；plotting frame 按钮；Flight plan / Orbit analysis 按钮；v2 的存档/设置按钮可放这里（KSP 的日志节不移植） |
| **Flight plan** | W2 | A–J 多计划 tabs；plan length；per-plan max steps/tolerance；total Δv；状态/补救语法；Rebase/Duplicate/Delete；optimizer（若有）；upcoming/ongoing；warp to maneuver；coast/burn 行 |
| **Maneuver editor**（可嵌入 Flight plan 的 burn 行） | W2 + W3 | T/N/B 或 spherical；per-maneuver frame 按钮；actuator（Engines/RCS/Instant）；inertially fixed；t initial/time base；±1 nodal revolution；Δv/duration；Optimize；Delete |
| **Orbit analysis** | W3 | duration；progress；mean element intervals；periods；apsis altitudes；nodal precession；graphs；recurrence；ground track；warnings；final-trajectory 变体 |
| **Reference frame selection** | W5/W6 | 天体树 + pin/focus；4/3 帧类型；名称/缩写/描述/tooltip；目标帧；plottable interval（plotting 专用） |
| **Map/HUD** | §2.5 | 轨迹线角色颜色/线型；Ap/Pe/AN/DN/approach/impact markers + caption；maneuver trihedron markers（拖拽重定时/pin/打开编辑器）；per-frame declutter；frame 指示 + 速度显示 |

v2 差异化保留（不删除）：warp-to PE/AP/AN/DN/NODE（真 Principia 只有 warp-to-maneuver）、A.S.S. 推力矢量面板（无姿态动力学）、AUTO BURN（可作为 Flight plan 的"执行"）、HUD 的 Δv/thrust/temp/throttle、挑战/战役 overlay（若保留）。

### 4.3 逐窗口 v2 布局（简化但保序）

**Main**：
```
[版本/平台 info]
Max history length  [differential slider] 
Target vessel: [Select...] [name] [Clear] [Switch to]
Target celestial: [Select...] [name] [Clear]
Plotting frame: [Plotting frame selection (ECI)...]
Declutter: Show: [ ] Unpinned markers  [ ] Unpinned celestials
[Flight plan...] [Orbit analysis...]
Prediction: Tolerance [1 cm ▼]  Steps [1.0e3 ▼]
```
（v2 可把存档/设置按钮放底部；KSP Features/Logging 不显示。）

**Flight plan**：
```
[A][B][C] ... [+] [Create flight plan]
Plan length [differential]
Max steps per segment [−] [4096] [+]
Tolerance [1 cm ▼]
Total Δv : 324.138 m/s
[status/warning block, orange]
[Rebase] [Duplicate] / [Delete flight plan]
Optimization parameters for Earth flyby  (if applicable)
  Altitude [10000] m   Inclination [0]° [On]
Upcoming manœuvre #3:  Ignition T−01:23:45   [ ] Show on navball [Warp to manœuvre]
--- Coast for 01:23:45 ---
[Manœuvre #1 (300.000 m/s) ▼]
  Cartesian/Spherical TNB | Inertially fixed
  Δv tangent/normal/binormal [differential]
  Δv/duration readout
  t initial [differential]  Time base: Start of flight plan / End of manœuvre #k
  [−1 nodal revolution] [+1 nodal revolution]
  Manoeuvring frame: [Earth–Sun–Orbit...]   (frame selector window)
  [Optimize] [Delete]
--- Coast for ... ---
[Add manœuvre]
--- final coast --- [Analyse final trajectory...]
```
**Orbit analysis**：按 §2.3 顺序（Duration、graphs、description、lowest altitude、mean elements、periods、element table、ground track、recurrence）。
**Frame selector**：按 §2.4（标题/描述、树+网格、plottable interval）。
**Map/HUD**：按 §2.5（轨迹样式、markers/caption、declutter、frame 指示）。

### 4.4 排版/单位规则（必须复刻）

- NBSP 在数字与单位之间；U+2212 负号；`°′″` 角度、`∞`、em dash `—` 表示缺失；apostrophe 千位分组；figure space 前导零。
- 时间：`d h min s`；plan length/t initial 显示秒，history/mission duration/coast 不显示秒；IAU 风格 `ᵈʰᵐˢ` 用于 burn t initial/revolution 按钮。
- 距离：≤1e9 m 用 km，更大用 AU；速度 ≥1 km/s 用 km/s；角度度；ap/pe 显示高度（相对 primary 半径）而不是半径。
- 容差名称 `1 µm…1000 km`；步数 `2^6…2^20`（plan）与 `2^2…2^24`（prediction），显示 `0.0e0`。
- Δv 标签三位小数；数字输入字段用 DifferentialSlider（固定小数位、滚轮/↑↓/Enter、越界橙色提示、拖动对数速率）。
- 窗口标题/描述/工具提示全部走 Fluent；per-body 名/缩写/描述需要数据层字段（不是硬编码）。

### 4.5 交互规则

- 地图 marker：hover 高亮+500ms caption；左键拖 maneuver marker 重定时；左键点击打开编辑器；右键 pin；hover marker 时禁用 node hover。
- Map node：点击聚焦；selection 模式下一次点击设 target；per-frame declutter；pin 覆盖隐藏。
- 窗口内鼠标不穿透；无全局热键；窗口 × 保存隐藏状态。
- 切换 plotting frame 时所有轨迹/marker/apsis/页面读数一起变；相机姿态连续化（v2 已做部分）。

### 4.6 需要的后端/数据扩展（v2）

| 功能 | 当前 v2 | 需要新增 |
|---|---|---|
| 多 flight plan A–J | `sim::flight::Plan` 单计划 | `FlightPlans(Vec<Plan>, selected)`；create/select/duplicate/rebase/delete |
| plan length/自适应步长 | 全局 horizon | 每计划 desired final time + max steps/tolerance；积分器接受 per-plan 参数 |
| per-maneuver frame/actuator/spherical | TNB 单组 | Burn 增加 frame id/actuator/inertially_fixed/spherical 字段；TNB↔球坐标转换 |
| orbit analysis intervals/graphs | `astro::elements` 单点 | 区间元素、periods、nodal precession、classification、recurrence、ground-track、graphs 数据；后台分析 worker |
| frame selector 元数据 | `frame_kind` 基础 | per-body 名称/缩写/描述/tooltip、reference plane、target frame、plottable interval |
| marker captions | 简单 marker | apsis/node/impact/approach 的 source/alt/speed/vN/inclination/plane/T− caption；per-provenance cap |
| declutter | 无 | per-frame hide sets（markers/celestials） |
| maneuver marker 交互 | 只画 ring | trihedron + drag retime + pin + click-to-edit + hover caption |
| 轨迹样式 | 3 色 line | role 颜色/线型（solid/dashed/faded）、target/celestial、configurable draw styles |
| 方向/速度显示 | HUD 速度文本 | A.S.S. 面板内文字/数值方向 + 速度读数；**不做 navball** |
| 排版/本地化 | Fluent 基础 | NBSP/负号/角度/∞/em dash；per-body 名词；en/ru 对齐 |

### 4.7 KSP 专属项 → v2 等价物

| KSP 项 | v2 处理 |
|---|---|
| KSP 工具栏 | HUD 顶栏 **Principia** 按钮（主窗口） |
| KSP navball/速度模式 | **不做 navball**；A.S.S. 面板的推力方向按钮 + 当前矢量/速度文本代替（M5.7，docs/21） |
| KSP time warp "Warp to manœuvre" | v2 已有 warp-to node；保留并接到 Flight plan |
| KSP patched conics / FAR | 不移植 |
| ScenarioModule 持久化 | v2 JSON 存档字段（窗口 show/pos、UI 设置） |
| 日志/Journal | v2 可保留 debug 日志，不做 UI |
| KSP 目标/地图选择 | v2 自绘 target 选择/聚焦 |

### 4.8 v2 扩展：A.S.S. 推力矢量、RCS、点火 HUD

真 Principia 没有 A.S.S. 面板/实时推力矢量/引擎点火 UI——这些由 KSP 提供。纯轨道游戏必须自建，且它们是**核心玩法**（docs/20/21），不属于"1:1 窗口"但必须与 1:1 窗口共存：

| 组件 | 设计 | 归属 |
|---|---|---|
| A.S.S. 窗口 | 推力矢量选择器：PRO/RETRO/NORMAL±/RADIAL±/NODE/TARGET/ADVANCED + OFF/CLEAR；当前方向/矢量/油门读数；**无姿态/角速度/对齐**；参考 MechJeb 面板交互 + 旧项目 7 方向 | M5.7（docs/21） |
| 点火 HUD | `IGNITE → BURN → CUTOFF`、倒计时、燃烧进度、剩余 Δv、油门/TWR、当前 A.S.S. 方向；无 ALIGN/姿态误差 | M5.7（docs/20 §6） |
| 主引擎/RCS | 主引擎油门/AUTO BURN；RCS 六向平移微调（当前坐标系，非船体姿态）；两者互斥模式 | M5.7（docs/21） |
| 节点执行 | `Warp to node`、`Execute node`、`A.S.S. NODE` 按钮接入 Flight plan/Burn editor | M5.7 |
| 节点快捷条 | 底栏 PRO/RETRO/NORMAL±/RADIAL±/NODE/OFF，一键设 A.S.S. 推力方向 | M5.7 |

- 这些扩展不改变真 Principia 1:1 窗口的布局/文案；放在 HUD/扩展面板区域。
- A.S.S. 参考 MechJeb 的 UI 语义（选目标即生效、OFF/CLEAR 清方向、NODE 取下一节点方向），但**不采用其姿态控制律**；方向瞬时切换。

---

## 5. 与当前 v2 的差距矩阵（实现优先级）

| # | 真 Principia 能力 | v2 当前 | 优先级 | 归属 |
|---|---|---|---|---|
| 1 | 多计划 A–J + duplicate/rebase/delete | 单计划 | P0 | M5.5a |
| 2 | plan length + per-plan max steps/tolerance + 状态/补救语法 | 无 | P0 | M5.5a |
| 3 | 每 maneuver frame/actuator/spherical/time base/±revolution/optimize | 仅 T/N/B | P0 | M5.5b |
| 4 | 完整 OrbitAnalyser（intervals/graphs/recurrence/ground track/warnings） | 基础元素表 | P1 | M5.5c |
| 5 | FrameSelector 完整（描述/pin/focus/target/plottable interval） | 部分 frame tree | P1 | M5.5d |
| 6 | 轨迹样式（history/prediction/plan coast/burn 颜色线型） | 3 色实线 | P0 | M5.6（平滑+样式） |
| 7 | map marker captions（apsis/node/impact/approach + source/速度/倾角） | 简单 marker | P1 | M5.5e |
| 8 | maneuver trihedron markers + drag/pin/open editor | 数字 ring + 首节点 TNB | P1 | M5.5e |
| 9 | per-frame declutter/pin | 无 | P2 | M5.5e |
| 10 | 窗口 chrome/持久化/500ms tooltip/输入锁 | M3 简化窗口/无持久化 | P2 | M5.5a |
| 11 | 排版/单位/per-body 名词 | Fluent 基础 | P1 | M5.5f |
| 12 | 窗口内 DifferentialSlider 数字编辑 | drag value | P1 | M5.5f |
| 13 | A.S.S. 推力矢量/目标模式 | 无（当前 prograde-only 油门） | P0 | M5.7（docs/21） |
| 14 | 瞬时方向切换（点火中） | 无 | P0 | M5.7 |
| 15 | 实时有限点火/节流/关机/AUTO BURN | 固定方向/无姿态 | P0 | M5.7（docs/21） |
| 16 | RCS 六向平移微调（当前坐标系） | 无物理 RCS | P1 | M5.7 |
| 17 | 节点执行（warp→ignition→burn→cutoff） | 只有测试用自动 warp | P0 | M5.7（docs/20/21） |
| 17 | 轨迹/预测平滑 + 无卡顿 | 600 s 折线 + 整段重算 | P0 | M5.6（docs/22） |

---

## 6. 任务插入与阶段计划

### M5.5 · 游戏内 UI/HUD 与真 Principia 1:1（新增）

**目标**：v2 的游戏内 UI 在窗口、控件、文案、单位、交互上对齐真 Principia（KSP 专属部分按 §4.7 抽象），并保留 v2 差异化功能。**本轮完成本设计文档；实现分 6 个可验收子阶段。**

- **M5.5a（骨架/主窗口）**：窗口框架（拖拽/自动尺寸/×/持久化/tooltip/输入锁），Main 窗口（history/prediction tolerance+steps/target vessel/celestial/per-frame declutter/按钮），多计划 tabs/create/delete。
- **M5.5b（FlightPlan/BurnEditor）**：plan length、per-plan steps/tolerance、状态/补救语法、Total Δv、Rebase/Duplicate、upcoming/ongoing、warp-to、每 maneuver frame/actuator/Cartesian↔Spherical TNB/time base/±revolution/optimize。
- **M5.5c（OrbitAnalyser）**：duration/async progress、mean intervals、periods/nodal precession/apsis altitudes、graphs（a/e/i/Ω/ω/hpe/hap、eccentricity vector、Lidov）、recurrence/ground track/node solar times/warnings、final-trajectory 分析。
- **M5.5d（FrameSelector）**：树+pin/focus、4 种 frame（plotting）/3 种（navigation）、per-body 名称/缩写/描述/tooltip、target frame、plottable interval。
- **M5.5e（地图/HUD markers）**：轨迹角色样式；apsis/node/impact/approach markers + caption；maneuver trihedron + drag/pin/click；per-frame declutter；frame 指示/速度显示。
- **M5.5f（排版/本地化/交互打磨）**：DifferentialSlider、NBSP/负号/角度/∞/em dash、per-body 名词、Fluent en/ru 全覆盖、窗口持久化截图回归。

**实现状态（2026-12-12）**：浮动窗口体系已接入：Main、Flight plan、A.S.S.、Orbit analysis、Reference frame 均可开合/拖动；A.S.S./引擎/RCS/Execute node 已接入（M5.7）。仍待：OrbitAnalyser 的 intervals/graphs/recurrence、marker caption/declutter、per-window 位置持久化、完整 DifferentialSlider/排版。

**退出**：所有窗口/控件/文案/单位/交互在验收清单与截图中对齐真 Principia；KSP 专属项有 §4.7 等价物；e2e（新建计划→编辑→warp→执行→分析→切帧→存档恢复）通过。

### M5.6 · 实时轨迹/预测管线（新增；**下一轮第一优先**）

**要求**："无论多大/多小都要平滑、用户无感；不允许出现地球直径尺度的长直线拼接"；加速/点火期间预测不卡顿、不跳变。**最终设计见 [docs/22](22-realtime-trajectory-pipeline.md)**（[docs/19](19-trail-smoothness.md) 是早期分析）。核心：C¹ Hermite 误差有界曲线 + 屏幕空间自适应重采样 + 异步单槽预测 + 缓存/裁剪 + 计划增量；不再整段重算 90 天。

**退出**：屏幕弦高 ≤0.35 px、段长 ≤12 px；多缩放/多 frame/高 warp/点火无 >1 帧 hitch；M4/M5 回归。

### M5.7 · 飞行模型/A.S.S./玩法循环（新增）

**目标**：实现 [docs/20](20-gameplay-loop.md) 的 PLAN→WARP→IGNITION→BURN→CUTOFF 循环与 [docs/21](21-ass-attitude-flight.md) 的 A.S.S. 推力矢量/主引擎/RCS/有限燃烧/AUTO BURN；节点编辑→warp to node→A.S.S. 方向→实时点火→真实轨道变化→继续规划；支持盲点火。**无姿态动力学、无 navball。**
**退出**：docs/21 §7 测试通过；基础循环/AUTO BURN/手动/盲点火/RCS 可玩；瞬时方向切换正确；M1/M5 黄金不变；存档中燃烧可恢复。

### 优先级

1. **下一轮先做 M5.6 实时管线**（平滑 + 不卡顿，用户明确下一轮）。
2. 随后 **M5.7 A.S.S./玩法**（玩法核心；依赖 M5.6 的实时循环）。
3. 再做 **M5.5 UI/HUD 1:1**（窗口/文案/单位；A.S.S. 扩展在 M5.7 已存在时接入）。
4. 完成后再进入原 M6（存档/打包）。

---

## 7. 待确认/开放问题

1. **A.S.S./AUTO BURN/RCS/HUD 遥测**：**已决定保留为 v2 核心玩法**（D030），设计见 docs/21；放在 v2 extension 区域，不混入真 Principia 1:1 窗口。
2. **导航球**：**不做 navball**（用户明确）；方向/矢量读数放在 A.S.S. 面板内，HUD 只显示文字摘要。
3. **OrbitAnalyser 的间隙 (intervals)/Lidov/ground-track** 需要较强数值分析（区间元素、重力场、地形/大气）；实现成本高，是否 M5.5c 全做或先做核心（a/e/i/Ω/ω、apsis altitude、period、nodal precession、graphs）？建议分 M5.5c1 核心 / c2 recurrence+groundtrack。
4. **目标船/多船**：v2 已决定单船；真 Principia 的 target vessel/approach markers 在单船下无意义。保留 target **celestial**，删除 target vessel/approach，或留作 v2.1 多船。
5. **窗口布局**：真 Principia 窗口自由浮动；v2 是否固定 HUD 布局（更适合手柄/小屏）或允许自由拖拽？建议自由拖拽+持久化，但提供 reset layout。
6. **i18n**：真 Principia 的语法占位（`<<A:1>>`、`<<nom:3>>`）比 Fluent 复杂；v2 先做 en/ru 的固定短语+per-body 名词，不实现完整 Lingoona 语法。

---

## 8. 参考源码索引

- 真 Principia：`D:\toolchains\Principia-reference` @ `6fbcaa9`
  - 窗口框架 `ksp_plugin_adapter/window_renderer.cs`
  - Main `ksp_plugin_adapter/main_window.cs`
  - Flight plan `ksp_plugin_adapter/flight_planner.cs`
  - Burn editor `ksp_plugin_adapter/burn_editor.cs`
  - Orbit analyser `ksp_plugin_adapter/orbit_analyser.cs`
  - Frame selector `ksp_plugin_adapter/reference_frame_selector.cs`
  - Maneuver marker `ksp_plugin_adapter/manœuvre_marker.cs`
  - Map nodes `ksp_plugin_adapter/map_node_pool.cs`
  - Trajectory plotter `ksp_plugin_adapter/plotter.cs`, `gl_lines.cs`
  - Adapter wiring `ksp_plugin_adapter/ksp_plugin_adapter.cs`
  - 字符串 `ksp_plugin_adapter/localization/en-us.cfg`（243 个 `#Principia_` key）
  - 详细 notes：[`docs/research/principia-ui-real-notes.md`](research/principia-ui-real-notes.md)
- 旧游戏：`D:\Principia`
  - UI `src/ui/ui.cpp`, `src/ui/ui.h`
  - HUD/overlay `src/render/render.c`
  - 主循环/交互 `src/main/main.c`
  - 字符串 `lang/en_us.lang`
  - 详细 notes：[`docs/research/principia-ui-old-notes.md`](research/principia-ui-old-notes.md)
