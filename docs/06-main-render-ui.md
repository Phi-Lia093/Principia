> 范围：Principia 的"游戏壳"单文件 `src/main/main.c`（状态机、帧循环、输入、存档/VFS/平台调用、dev harness）+ 表现层（`src/render/*`、`src/ui/*`）。物理/预测内核内部、PRAAR 存档格式、SPK 读取由其他文档覆盖，本文只描述壳层如何使用它们。
> 对象文件：`src/main/main.c`、`src/render/{render.c,render.h,gl.c,gl.h,tex.c,gl_load.c,gl_load.h}`、`src/ui/{ui.cpp,ui.h}`；旁证 `src/worker/predworker.h`、`src/core/{camera.h,challenge.h,config.c}`、`Makefile`、`Makefile.win`、`README.md`。
> 行数（Get-Content 实际行数 / 字节 / 空行）：main.c 6452/333326/186；render.c 1402/67310/86；gl.c 818/33960/56；tex.c 228/8009/20；gl_load.c 101/4828/8；ui.cpp 2558/116019/154；ui.h 300/15767/37；render.h 54/2176/9；gl.h 171/7358/30；predworker.h 87/4308/11。

# 06 · 主循环、渲染与 UI（游戏壳解剖）

## 1. `main.c` 解剖

### 1.1 段落地图（行范围为实测；每个段落用 PowerShell 特征串 + `read` 定位）

| 行范围 | 内容 | 关键点 |
|---|---|---|
| 1–47 | include、`M_PI`、`TEARDOWN_TRACE` | 28 条 `#include`，其中 19 个项目子系统头（`src/main/main.c:15-33`）；`main.c` 是唯一同时拉进 physics/prediction/save/render/ui/vfs 的编译单元 |
| 49–121 | 叶子 helper：`body_index`、`set_throttle`、`adjust_throttle`、`engine_telemetry`、`apply_live` | `engine_telemetry` 直接读 `System`/`ShipState`/`FlightPlan`（`src/main/main.c:91-121`） |
| 123–147 | `wrap2pi_angle` + warp-to 目标时间的注释块 | 注释描述了 AN/DN 的参考平面（父体赤道） |
| 149–213 | `warp_to_engage_time`：Pe/Ap/AN/DN/node 的绝对 sim 时间 | 67 行，纯物理数学放在 main.c |
| 215–230 | `frame_matches`（配置帧名解析） | |
| 231–270 | `emit_body_rows`：把参考系槽位展平成 ImGui 树的 320 行 | 40 行 |
| 270–291 | `find_font`（`#if defined(_WIN32)` 内嵌字体路径分支，281–285） | |
| 291–322 | `hk_hit` / `hk_held`：可重绑定热键 + "默认键的第二绑定" | |
| 324–362 | `GameMode` 枚举 + `strip_config_ships` | 状态机定义在这里，不在头文件 |
| 364–449 | `default_rocket` 模板、`capture_default_rocket`、`launch_ship_orbit`、dev 的 `launch_ship_leo` | 直接 `realloc` `sys->bodies` / `sys->anchor` |
| 451–661 | 手写 2D UI 原语：`item_rect`、`fit_label`、`text_ink`、`draw_item`、`text_at`、`pick_fit_font` | 相当于在 main.c 里重造了一个 Immediate-mode 布局层 |
| 663–775 | 启动屏状态（文件级 static）+ 轨道根数/日期编辑 commit helper | `gen_*`、`camp_*`、`hk_capture` |
| 777–1037 | 屏幕绘制：标题、暂停菜单、存档点命名/选择对话框、死亡菜单 | |
| 1038–1286 | 挑战覆盖层：消息分页/结果/失败（`wrap_lines` 换行） | |
| 1288–1352 | 世界存档辅助：`WorldEntry`、`sanitize_id`、`world_archive_path`、`world_rename`、`list_savepoints` | |
| 1354–1762 | dev 测试 harness（`--test-*` 全在这一个 `#if` 里） | 409 行 |
| 1764–1802 | release 的 `g_test_*` 存根 + `test_mode`/`test_poll_event` 假实现 | 39 行，为让未加 `#if` 的测试驱动仍能编译 |
| 1804–1843 | `list_world_saves`（扫描 `saves/*.pwz`） | 栈上 `char names[128][300]` ≈ 38 KB |
| 1845–1916 | `death_reload_previous`、`prediction_cache_horizon`、`handle_body_select` | 后者是 2D 屏幕距离拾取 |
| 1918–2021 | 飞行计划优化器线程 `OptJob`（深拷贝 `System` + 独立 `SDL_Thread`） | |
| 2023–2140 | `sandbox_reset_world`、`sandbox_teardown` | teardown 23 个参数 |
| 2142–2190 | `write_save_file`（组装 `SaveContext`） | 13 个参数 |
| 2191–6451 | `main()` | **4262 行 = 全文 66%** |

### 1.2 静态全局变量（实测）

- 行首 `static` 且非函数签名的声明行 **92 行 → 107 个声明符 / 73 个不同名字**（PowerShell + 正则实测）：其中 `k_langs[]` 是 const 语言表（`src/main/main.c:674-677`），启动屏/世界身份/字体等 UI 状态 22 个（`59-60, 367, 566, 678-695`），dev 测试状态 **50 个**（`g_test_*` 49 + `g_logged_mode`，`1361-1430`），release 分支重复声明其中 **33 个**（`1774-1796`），另 `g_argv0`（`1846`）、`g_bench_req`（`1918`）。
- 函数内 `static` 另有 **17 处**（`277, 700, 1853, 2250, 2289, 3332, 3782, 4323-4324, 4597, 5694, 5753-5755, 5817, 6388-6389`），例如 `thr_tick/thr_acc`（油门按住重复）、`att_tick`（姿态时钟）、`bench_t0`。它们同样是跨帧可变状态，但作用域被藏进函数里，外部无法复位。
- 可变的"全局游戏状态"实际只有 4 个：`g_world_name[128]`、`g_world_id[128]`（`59-60`）、`default_rocket`（`367`）、`g_small_btn_font`（`566`）。其余 70 个全是 UI 编辑态与测试态。

### 1.3 函数统计与最长函数

用大括号配对扫描：顶层定义块 **108 个**，减掉 15 个非函数块（`enum`、`typedef struct`、静态数组初始化、`do{...}while(0)` 宏体）= **93 个函数**。`main()` 一个函数占 4262 行；其余 92 个函数平均 23 行，说明"逻辑集中"不发生在函数级，而发生在 `main()` 内部。

main.c 最长 20 个函数（起始行含紧邻注释块，误差 ≤ 12 行）：

| 行范围 | 行数 | 函数 | 用途 |
|---|---|---|---|
| 2190–6451 | 4262 | `main` | 初始化 + 8 个屏幕 + 帧循环 + 覆盖层 + 收尾 |
| 1653–1740 | 88 | `test_finish` | 每个 `--test-*` 的 PASS/FAIL 断言与退出码 |
| 2066–2140 | 75 | `sandbox_teardown` | 停 worker/优化器、隐藏面板、重建世界（23 参数） |
| 147–213 | 67 | `warp_to_engage_time` | 计算 warp-to 目标时刻 |
| 587–648 | 62 | `draw_item` | 列表项：面板底、hover 光、双行文字适配 |
| 377–434 | 58 | `launch_ship_orbit` | 六根数 → 船只入轨 |
| 1046–1096 | 51 | `wrap_lines` | 挑战消息按像素宽度折行 |
| 2140–2190 | 51 | `write_save_file` | SaveContext 填装 + `save_write` |
| 473–518 | 46 | `fit_label` | UTF-8 截断 + "…" |
| 1173–1218 | 46 | `draw_challenge_result` | 结果覆盖层（星级/时间/Δv） |
| 2021–2066 | 46 | `sandbox_reset_world` | 热重置：`system_free` + 重读 config + 重开 kernel |
| 1800–1843 | 44 | `list_world_saves` | 世界列表（读每个 `.pwz` 的 latest） |
| 518–560 | 43 | `text_ink` | 字形墨迹度量（让文字光学校中） |
| 231–270 | 40 | `emit_body_rows` | 参考系树展平 |
| 902–941 | 40 | `draw_savepoint_dialog` | 存档点名输入框 |
| 1114–1153 | 40 | `draw_challenge_message` | 分页消息覆盖层 |
| 1595–1631 | 37 | `test_drag_script` | 注入右键拖拽事件序列 |
| 87–121 | 35 | `engine_telemetry` | 面板遥测（推力/Isp/Δv/TWR/burn_state） |
| 1882–1916 | 35 | `handle_body_select` | 点击选/取消跟随天体 |
| 1972–2006 | 35 | `opt_job_take` | 采纳优化器结果并回收线程 |

### 1.4 `#if PRINCIPIA_DEV`：17 个块

| 行 | 门控内容 |
|---|---|
| 39–47 | `TEARDOWN_TRACE` → release 变空宏 |
| 436–449 | `launch_ship_leo`（无头测试/自动发射路径） |
| 1354–1762 | 整个测试 harness（状态 + 脚本 + 断言），409 行 |
| 2207–2209 | `save_path_cli`（`--save`） |
| 2218–2238 | 除 `--load` 外的所有 CLI 解析（`--config/--settings/--screenshot/--save/--track/--zoom/--pitch/--yaw/--dist/--test-*`） |
| 2253–2255 | `PRINCIPIA_DATA` |
| 2292–2294 | `PRINCIPIA_TEX` |
| 2320–2322 | `PRINCIPIA_DEBUG` / `PRINCIPIA_BENCH` |
| 2332–2334 | `interactive` 判定中的 `save_path_cli` |
| 2493–2495 | `PRINCIPIA_LANG` |
| 2735–2760 | `PRINCIPIA_AUTOLAUNCH` 与 fire-save/drag/plan 的预发射 |
| 2806–2821 | `PRINCIPIA_WARP_RATE` / `bench_warp_rate` |
| 2906–2935 | 注入测试脚本 + 缩短预测 horizon |
| 2938–2975 | 帧首的测试记账（mode 日志、完成判定） |
| 4087–4100 | `--save` 一次性保存并退出 |
| 4222–4350 | death / rcs / campaign 的每帧驱动与断言 |
| 6378–6384 | `--screenshot` 截图后退出 |

另有 `#if defined(__unix__)` 2 处（X11：`11-13` 的 `XInitThreads`、`2199-2201`）与 `#if defined(_WIN32)` 1 处（`281-285`）。dev 门控总行数 ≈ **731 行（11.3%）**。

### 1.5 重复声明块（可测量的 `#if` 漂移）

1. **测试全局双份声明**：dev 块 50 个 `g_test_*`（`1361-1430`）与 release 块（`1774-1796`）重复声明 **33 个**同名变量；dev 独有的 17 个（`g_test_consumed/total/yaw0/…/g_logged_mode`）随 harness 一起消失。两份声明必须手工同步，否则 release 编译不过（release 块注释也承认这一点：`1766-1773`）。
2. **函数双份定义**：`test_mode`（`1373` 与 `1798`）、`test_poll_event`（`1752` 与 `1800`）。
3. **未加 `#if` 的测试驱动**：`4177-4219`（fire/reentry 面板注入）与 `4356-4735`（autoburn 四阶段 + plan 探针）在 release 里仍被编译，只靠"存根恒 false"失效 → 约 **423 行死代码**留在二进制里。
4. **事件转发逻辑两份**：菜单循环 `2995-3018` 与沙箱循环 `5083-5106` 几乎逐字相同（~24 行，5 个分支 + 键盘焦点判定）。
5. **六个 2D 屏各写一遍 rect+draw+hit**：`item_rect/draw_item/in_rect` 三元组在菜单、世界、挑战列表、发射屏、设置、载入屏重复出现；挑战结果/失败/消息另有 3 组 `*_rects` + `*_item_hit`（`1100,1158,1233,1218,1277`）。
6. **存档对话框逻辑两份**：键盘路径 `5137-5159` 与鼠标路径 `5535-5560` 都要组装 `world_archive_path` + `write_save_file`。

### 1.6 游戏状态机

`GameMode` 只有 8 个值（`334-343`）：`MODE_MENU`、`MODE_WORLD`（沙箱子菜单）、`MODE_CAMPAIGN`（关卡列表）、`MODE_LEVEL_SETUP`、`MODE_LOAD`（世界/存档点列表）、`MODE_LAUNCH`（建世界）、`MODE_SETTINGS`、`MODE_SANDBOX`。**暂停、存档对话框、死亡、挑战消息/结果/失败不是 mode**，而是 `main()` 里的布尔/结构体覆盖层，因此"屏幕"实际有 8 + 7 = 15 个。

转换（均在 `main()` 内联）：

- MENU → WORLD（`3206`）| CAMPAIGN（`3207`，仅配置加载成功）| SETTINGS（`3208`）| quit（`3209`）。
- WORLD → LAUNCH（`3253`，先重置 `gen_*` 默认值 `3226-3252`）| LOAD（`3261`）| MENU（`3269`）。
- CAMPAIGN → LEVEL_SETUP（`3303`，`campaign_editable` 从关卡默认值 seed `3298-3300`）| MENU（`3310`）。
- LEVEL_SETUP → SANDBOX（`3431`，`challenge_launch` 成功）| CAMPAIGN（`3442`）。
- LAUNCH → SANDBOX（`3895`，写 world 的 `latest` 存档点 `3889-3893`）| `sandbox_ready ? SANDBOX : launch_back`（`3907`）。
- LOAD：**不是转换**，点击存档点直接 `plat_restart(argv[0], "path@slot")` 换进程（`3547`、`5588`）；返回 → `sandbox_ready ? SANDBOX : WORLD`（`3604`）。
- SETTINGS → MENU（`4018`）。
- SANDBOX 的退出只有三条：pause→Title（`5498-5531`）、death→main menu（`5427-5441`）、挑战结果（`5376-5388`），全部走 `sandbox_teardown`。

**每个屏幕的状态住在哪**（这是可测试性的核心问题）：

| 状态 | 位置 |
|---|---|
| 当前 mode | `main()` 局部 `mode`（`2730`） |
| 暂停/存档对话框/存档点选择 | `main()` 局部 `pause_menu, sp_save_open, sp_load_open, sp_save_buf, sp_load_list[16][128]`（`2837-2845`） |
| 死亡覆盖层 | 局部 `game_over, game_over_crashed, game_over_body`（`2855-2857`） |
| 启动屏（名字/中心天体/六根数/日期/编辑焦点） | **文件级 static** `gen_*`（`678-695`），因为 commit helper 要用 |
| 挑战上下文 | 局部 `campaign, chstate, campaign_progress[], campaign_sel`（`2382-2388`）+ 文件级 `campaign_editable`（`693`） |
| 世界身份 | 文件级 `g_world_name/g_world_id`（`59-60`） |
| 载入屏（选中的世界、重命名/删除对话框） | 局部 `load_world_id, load_rename, load_rename_idx, load_del_idx, load_name_focus`（`2864-2868`） |
| 飞船模板 | 文件级 `default_rocket`（`367`） |
| 沙箱会话 | 局部 `pw, pred, live_history, ui, sandbox_ready, warp_idx, auto_burn_*, optjob`（`2764-2830`） |
| 面板 | `ui.cpp` 的 `show_main/show_firing/…` 静态布尔 + `UIState` 共享结构 |

启动屏状态是文件级 + 函数内 static 的混合体，因此 `sandbox_teardown` 无法完全复位它（见 §8.7、§8.10）。

## 2. 帧循环

### 2.1 菜单屏帧（`2977-4029`，`mode != MODE_SANDBOX`）

1. 取窗口尺寸、同步 `cam.winw/winh`（`2978-2980`）。
2. `test_poll_event` 抽事件（`2986`）：先按 `ui_has_window` 把面板窗口事件转发给 UI 线程并 `continue`（`2995-3018`），然后处理 QUIT/CLOSE、鼠标移动、左键（记录**按下点**用于命中测试 `3033-3035`）、KEYDOWN（按 mode 分派的文本编辑：热键重绑定 `3038-3048`、轨道根数 `3049-3060`、世界名 `3073-3084`、日期 `3085-3096`、重命名 `3097-3121`、通用 Back `3122-3127`）、TEXTINPUT（`3128-3174`）。测试模式下**每帧只消费一个脚本事件**（`3176-3179`）。
3. `refresh_mouse_from_os` 用 OS 光标位置纠正 hover（`3186`，注释解释了"没有 motion 事件也要正确"）。
4. `glr_begin_3d`（清屏 + 相机矩阵，`3191`），然后按 mode 画屏并就地命中测试：菜单 `3193-3211`、世界 `3212-3269`、挑战 `3270-3310`、关卡设置 `3311-3444`、载入 `3445-3605`、发射 `3606-3908`、设置 `3910-4019`。
5. `ui_sync_panel_windows` + `ui_wake`（`4023-4024`）、`glr_flush_2d`（`4025`）、`glr_swap`（`4026`）、`SDL_Delay(16)`（`4027`）——菜单屏**无条件每帧重绘**，不参与 on-demand 省电。

### 2.2 沙箱帧的精确顺序（`2937` 为 `while (!quit)` 起点）

| # | 步骤 | 证据 |
|---|---|---|
| 1 | dev 测试记账（mode 日志、是否完成 → `test_finish`） | `2938-2975` |
| 2 | 首次进入沙箱的一次性初始化：`pred_worker_start`（或 `prediction_compute`）、`live_history` 分配、`--save`、`ui_start`、推送帧树/燃烧帧/天体表、`SDL_GL_MakeCurrent`、`SDL_SetWindowInputFocus` | `4032-4160` |
| 3 | `just_launched` → 相机对准新船 | `4161-4172` |
| 4 | dev 注入：fire-line、reentry、death、rcs、campaign、autoburn、plan 各阶段 | `4177-4735` |
| 5 | **`ui_poll` + 应用 UI 命令**（见 §2.2.1） | `4737-5075` |
| 6 | SDL 事件循环（见 §2.7） | `5077-5667` |
| 7 | 若本帧事件导致离开沙箱（Title/Load）→ `continue`，不跑本帧 sim/render | `5672-5676` |
| 8 | RCS 输入读取 + FIRE/RCS 模式边沿检测 | `5683-5745` |
| 9 | 油门按住重复（±5%/80 ms） | `5746-5792` |
| 10 | 手动点火启停 + 手动燃烧期间每帧 `pred_dirty` | `5794-5809` |
| 11 | 姿态更新（自带真实时钟，冻结时也能转） | `5816-5846` |
| 12 | 未锁定时把 burn-plot frame 跟随当前父体 | `5851-5858` |
| 13 | 计算本帧 warp 速率（含 warp-to 智能档位） | `5867-5901` |
| 14 | AUTO BURN 推进状态机 | `5906-5949` |
| 15 | 积分块：燃烧/RCS 的 warp 钳制、计划点火起点拦截、`system_integrate`、死亡检测、挑战触发、计划执行后 rebase、燃烧完成反馈、预测缓存预取判定 | `5950-6110` |
| 16 | `pred_worker_take`（非阻塞采纳）+ 测缓存计算耗时 | `6117-6129` |
| 17 | `pred_dirty`/`pred_fire_dirty` → `pred_worker_request` 或 `prediction_recompute_fire` | `6131-6176` |
| 18 | `bench`/覆盖层强制 `frame_changed` | `6178-6181` |
| 19 | `frame_changed` 时才：跟踪相机 → 推 UI 遥测/计划/优化器/warp 状态 → 构建 `HudState` → `prediction_set_window` → `render_frame` → 叠加覆盖层 → 截图/`glr_swap`/bench 统计 | `6183-6406` |
| 20 | 无变化且非测试 → `SDL_WaitEventTimeout(&wev, 50)` 并把事件压回队列 | `6407-6416` |
| 21 | warp 动画时 60 fps 限帧 `SDL_Delay(16-…)` | `6420-6426` |

#### 2.2.1 UI 命令应用块（`4737-5075`）

`ui_poll` 只在 `st->version` 变化时返回整份 `UIState` 快照（`ui.cpp:2367-2377`）。随后按固定次序：油门/燃烧方向采纳（`4739-4743`）→ 节点聚焦/插入/删除一次性命令（`4749-4777`）→ 选择"可编辑 focus 节点"（`4782-4791`）→ **编辑追踪与幽灵节点抑制**（`4792-4877`，含 warp 感知容差 `off_tol = 0.05 + warp_rate*0.3`，`4814-4815`）→ burn-plot frame（`4880-4887`）→ 优化器启停（`4891-4898`）→ warp 速率键转发（`4904-4912`）→ warp-to 请求（`4916-4937`）→ 预测 horizon 档位（`4938-4957`）→ AUTO BURN 武装（`4962-5004`）→ fire horizon/history/marker 开关（`5005-5016`）→ 帧选择（`5017-5022`）→ 轨道分析刷新（`5026-5066`）→ `ui_clear_commands`（`5067`）→ 再 `ui_poll` 一次让 HUD 显示刚产生的 feedback（`5069`）→ `ui_sync_panel_windows`/`ui_wake`（`5074`）。

### 2.3 空闲/按需渲染

`frame_changed` 初值 true（`2824`）；沙箱每帧只在"事件、warp、燃烧、RCS、姿态转动、预测落地、UI 命令"时置位。时间冻结且无输入时走 `SDL_WaitEventTimeout(50ms)` 阻塞（`6414-6415`），CPU ≈ 0（README 声称一致）。注意两个例外：**菜单屏永远 16 ms 轮询重绘**（`4027`），**warp 动画期间强制每帧渲染**（`6109` 在积分块内置 `frame_changed = true`）。`bench` 模式也强制每帧（`6178`）。

### 2.4 时间加速语义

- 档位：`warp_idx` 索引 `view.warp_rates[]`，配置为 `[0,1,10,…,1e7]` 共 9 档（`config/solar_system.json`，默认 9 档见 `src/core/config.c:486`）。`>`/`<`（可重绑定，含方向键第二绑定 `hk_alt_default`）只做 ±1 档（`5229-5241`）；面板焦点在面板窗口时由 UI 线程转发 `warp_rate_delta`（`ui.cpp:2055-2068` → `main.c:4904-4912`）。
- **warp-to**（`5886-5901`）：`remaining` 为负立即清零冻结（`5888-5892`）；否则 `q=1; while (q*1.5 < remaining && q<1e6) q*=10;` 取"约 1.5 真实秒覆盖剩余时间"的 10 次幂档；再 `while (q>1 && q*real_dt >= remaining) q/=10` 防过冲；若本帧会越过则 `t_end_override = warp_to_time` 精确落点（`5898-5899`），并由积分块截断 `t_end`（`5998-5999`）。上限 ×1e6 硬编码（`5895`）。
- **燃烧钳制**（`5963-5979`）：燃烧或 RCS 期间 `warp_rate` 至少 1.0、至多 `view.burn_warp_max`（默认 10.0，`src/core/config.c:520`）；同时把 **warp_idx 本身**钳到该档（`5972-5979`），避免燃烧结束后跳到燃烧中按下过的高档。
- **计划点火起点拦截**（`5980-5995`）：若本帧积分会跨过 `burn_time - t_burn/2`，把 `warp_rate` 压到 `(bstart - sim_time)/real_dt`，保证有限时长燃烧从头展开。
- 手动燃烧期间每帧 `pred_dirty`（`5808-5809`），预测线随实时状态重画；计划燃烧则用预计算 fire trail。

### 2.5 AUTO BURN 状态机

武装（`4962-5004`）：取第一个未执行、非 anomalous 的节点，`dv = |dv_tnb|`（`4971`，注释说明不能用 `dv`——worker 解析前它是 0）、`t_burn = system_burn_duration_centered`、`bstart = burn_time - t_burn/2`；`burn_direction = BURN_DIR_NODE`、`rcs_mode=false`、**`burn_result=0`**（`4984`，清除上一次的完成标志，否则新 burn 立刻被判定"已完成"）、油门 0；若 `bstart > sim_time` 则挂 `warp_to_active=WARP_TO_NODE`，否则直接 `warp_idx = t_burn>=15 ? 2 : 1`（×10 或 ×1）并进入 burning 相位。

推进（`5906-5949`）：相位 0 等 `sim_time >= auto_burn_start` → 相位 1，再清一次 `burn_result`，并按 burn 时长设档（`5918-5920`）；相位 1 中燃烧时油门置 1.0（**只为 HUD 显示**，计划燃烧不读油门，`5930`），warp 保持 ×10/×1；`burn_result==1 && !burning` 时解除武装、油门 0、`warp_idx=0`、`pred_dirty`（`5936-5946`）。注释里的"phase 2 = finished"（`2798`）与代码不符——代码只用 -1/0/1。

### 2.6 RCS / FIRE 模式与油门

- `R` 切换模式：在帧体做**边沿检测**（`5703-5724`），因此面板窗口持有键盘焦点时也能切；进入 RCS 时自动收油门（`5717`）。
- 六个轴 `W/S/A/D/Shift/Ctrl` 同时读事件计数的 `rcs_held[7]` 与 `SDL_GetKeyboardState`（`5704-5709`），写入 `ShipState.rcs_key[6]` 与 `rcs_cmd`（`5726-5737`）；相反键在 `rcs_cmd` 里净额抵消但两个灯都亮（README 行为）。RCS 仅在 `warp_idx<=1` 且未燃烧时生效（`5725`）。
- RCS 点亮即强制 `frame_changed` + `pred_dirty`（`5741-5744`），并由积分块把速率抬到 ≥1×（`5950-5966`），实现"warp 0 按住也能改变轨道"。
- 油门：`Z` 满/`X` 断（`5253-5267`，RCS 模式下禁用）、`Shift/Ctrl` ±5% 单击 + 按住每 80 ms 再 ±5%（`5746-5792`，用原始键态而非 SDL 重复）。写入经 `set_throttle`（`69-82`）同时更新船与 UI 副本（版本号自增，firing 面板滑块才能跟手）。

### 2.7 事件处理、相机、热键

- 事件先按窗口 ID 分流给 UI 线程（`5083-5106`）；只有键盘事件额外要求"焦点面板可见"且非测试模式（`5101-5103`）。
- `FOCUS_LOST` 清空所有 held 轴（`5114-5119`）——防止 key-up 被面板吃掉后推进器卡死。
- 覆盖层优先级固定为：存档对话框 > 存档点选择 > 死亡/挑战 > 暂停（`5127-5179`、`5390-5620`）。死亡里 `Esc` = 载入上一次存档（`5200-5201`，走 `death_reload_previous` 重开进程 `1852-1873`），挑战中 `Esc` = Retry。
- 鼠标：滚轮 `cam_dolly`（`5323-5327`，因子 `wheel_zoom_factor` 默认 1.25）；右键按在 marker 上则 `render_pin_marker`，否则进入 orbit 拖拽（`5605-5618`）；拖拽按 `orbit_sensitivity`（默认 0.006）+ `orbit_invert_x/y` 调 `cam_orbit`（`5637-5642`）；左键 `handle_body_select`（`5602-5604` → `1886-1916`，屏幕距离 + 最小 14 px 半径，二次点击释放）。
- 热键是数据驱动的：`settings.keys[HK_*]` 可重绑定并写回 `settings.json`（`3045-3047`、`4011`），`hk_alt_default` 提供"默认未改时方向键也生效"（`303-322`）。

## 3. 耦合：main.c 与内核/存档/平台的直接接触点

### 3.1 直接读写 `System` / `ShipState` / `FlightPlan` / 预测 / 存档 / VFS / 平台

| 类别 | 调用点（证据） |
|---|---|
| 重排/重建 `sys->bodies`、`sys->anchor`、`sys->count` | `strip_config_ships` `349-362`；`launch_ship_orbit` `403-427`；`sandbox_reset_world` `2032-2066` |
| 直接改船只状态 | `sys.epoch_jd = jd_from_calendar`（`3874`）、`system_set_attitude`（`419`）、`system_setup_ships`（`361,417`）、`ash->throttle/burn_direction/rcs_mode/rcs_key/rcs_cmd/burn_result/firing_center`（`4741-4742, 4985-4986, 5260, 5715, 5726-5737`）、`ash->firing_center` 自动跟随父体（`5851-5858`）、测试里直接改 `sys.bodies[dsi].vel`（`4241`） |
| 积分与姿态 | `system_integrate`（`6000`，另测试里 `4623,4648`）、`system_update_attitude`（`5837`）、`system_start_manual_burn`/`system_stop_manual_burn`（`5796-5799`）、`system_ship_dead`（`6006`） |
| FlightPlan 镜像 | `plan_insert_manoeuvre`（`4764, 4864`）、`plan_remove_manoeuvre`（`4773`）、`plan_first_unexecuted`（`4750, 4787, 5965`）、`plan_count_unexecuted`（`5996,6062`）、直接改 `pl->m[focus].dv_tnb/burn_time/firing_center/anomalous`（`4851-4855`）、`plan_analyze_coasts`（`6279`） |
| 预测 | `PredWorker` 六接口（`4040-4042, 4664-4666, 6118, 6147-6161, 6431`）、`prediction_set_window`（`6347`）、`prediction_recompute_fire`（`6159,6171`）、`prediction_compute`（`4044,6166`） |
| 存档 | `save_read`（`2409`）、`save_write`（经 `write_save_file` 9 处）、`save_probe`（`1859,1823,3536`）、`save_list_savepoints`（`1351,3530`）、`challenge_progress_load/save`（`2395,6043`） |
| VFS | `vfs_init`（`2272-2277`）、`vfs_file_exists`（`2315`）；shader/tex 经 vfs/pack 在 gl.c/tex.c 内部 |
| 平台 | `plat_exe_dir`（`2265,2299`）、`plat_restart`（`1872,3547,5309,5588`）、`plat_mkdir`（`3886,5144,5284`）、`plat_list_dir`（`1810`）、`plat_file_readable`（`2275,2307,4334`） |
| 挑战 | `challenge_load/start/check/launch/modal_*/progress_*`（`2393-2439, 3426-3429, 5204-5211, 6036-6047`） |

### 3.2 具体全局状态依赖与危害

- `g_world_name`/`g_world_id`（`59-60`）被存档对话框（`5143`）、死亡重载（`1856`）、F5/F9（`5283-5309`）、暂停菜单 Title（`5503-5511`）、面板选择器（`5459`）共 5 组逻辑读取；`write_save_file` 甚至把它当作参数一路传递（`2152-2174`）。后果：任何"修改世界名"路径都必须同时改这两者（`world_rename` `1331-1345` 手工重打 archive），且不能让它们为空的窗口期存在。
- `gen_*` 启动屏状态是文件级 static，但 `gen_el_commit` 依赖 `gen_cc/gen_el_min_a`（`682-683`）——**每次画发射屏时**才刷新（`3634-3635`）。若在未画发射屏时调用 commit（理论路径：菜单事件顺序变化），会用到上一世界的 clamp。
- `g_test_*` 散布在 `main()` 的 20 余处；`g_logged_mode`（`1430`）只服务于 `test_log_mode`。
- 函数内 static 的时钟 `thr_tick/att_tick/bench_t0`（`5753-5755,5817,6388-6389`）在 teardown 时不复位，只被"首帧 dt=0"的 `==0` 判断掩盖一次。

### 3.3 重复逻辑与"上帝函数"

- `sandbox_teardown` **11 个调用点**（`2075` 定义，调用 `5187,5217,5350,5366,5378,5398,5411,5429,5474,5514,5576`），每个调用点展开 **23 个实参**、约 10 行；合计 ≈ 110 行纯样板。参数里还包含 `const Frame *slots`（只用于重置到 `slots[0]`）、`bool rcs_held[7]`、`const Settings *settings`——说明它其实是"整段 main 上下文的析构器"。
- `write_save_file` 15 参数、8 个调用点（`2892,3889,4092,5145,5286,5299,5506,5546`），每次都要重排同样的 `(frame_slot, n_firing, firing_center_of, pred_exp, body_pred_exp, history_window, fire_horizon, …)`。
- `set_throttle` 10 处、`ui_feedback` 19 处（含 T() key 硬编码）。
- 上帝函数热点：`main`（4262 行、40+ 个局部变量、7 个覆盖层标记、11 次 teardown 调用）；`ui_firing_panel`（409 行）；`NumWidget`（229 行，含自绘六键微分滑块 + 数字位拖拽 + 文本编辑弹层）；`draw_apsides`（~176 行）；`emit_trail`（134 行）；`glr_flush_3d`（124 行）。

### 3.4 为什么这阻碍模块化/可测试性

1. **状态归属不清**：mode 在栈上、启动屏在文件 static、UI 在共享结构、存档身份在全局——任何"从头开始"的重置都必须手工枚举（`sandbox_reset_world` + `sandbox_teardown` + 12 个调用点的前置 memset），漏一个就是跨会话脏状态（§8.10 就是实例）。
2. **唯一入口 `main()` 无法单测**：93 个函数里 92 个是静态链接内部函数，全部测试只能通过 `#if PRINCIPIA_DEV` 的脚本事件注入从 `main()` 驱动（`tests/` 里没有 main.c 的单元测试）。
3. **UI↔游戏只有一个巨型结构 + 版本号**：`UIState` 同时是命令队列、遥测快照、面板可见性、轨道分析结果；`ui_poll` 返回整份拷贝，语义只能靠"哪些字段是 one-shot"的注释维持。
4. **两套 UI 技术栈并存**：菜单/发射/暂停/死亡用 main.c 手写 GL 2D 布局，飞行面板用 ImGui 独立窗口线程（§5）——`draw_item/fit_label/text_ink` 相当于把 ImGui 的度量/居中重写了一遍。

## 4. 渲染层

### 4.1 `render.c`（1402 行）职责

- **Trail（3D 线带）**：`emit_trail`（`154-287`）。把 `Trail`（frame 空间）逐点 CPU 变换到相机空间，按 1 px 阈值抽稀、跨 `t_min` 时插值出起点（`208-219`）、段的屏幕长度 > 8 px 时用 Catmull-Rom 细分（最多 24 段，`262-274`）、背后点断带（`252-256`）、点数 > 60000 时 stride 翻倍（`159-160`）。三种颜色：history 绿、无扰预测粉、燃烧后预测白（`22-24`）。窗口由 `pred->win_start/win_end` 与调用方传入的 `t_min/t_max` 决定。
- **CPU 遮挡**：`build_occluders`（`308-325`）+ `occluded`（`330-342`），**只用于屏幕空间元素**（天体标签、Ap/Pe/AN/DN、机动点、撞击点），3D 本身交给 GPU 深度缓冲（注释 `290-295`）。
- **机动节点标记**：`draw_maneuver`（`352-408`），编号圆环、首个节点画 16 px 定长 TNB 三轴 + 箭头、anomalous 变暗红。
- **HUD**：`draw_hud_engine_block`（`454-540`：累计 Δv、推力 kN、蒙皮温度三色 + ≥80% 时 250 ms 闪烁 OVERHEAT、垂直油门柱 + 百分比、FIRE/RCS 双药丸）；`draw_hud_orbit_block`（`544+`：Ap/Pe/inc 与 xCI/xCxF 速度）；`draw_clock`（`591-624`：T+ 时钟 + 日历日期 + warp 倍率）；`draw_rcs_gizmo`（`624-695`：局部轨道系三轴 + 1 Hz 红灯）。
- **Ap/Pe/AN/DN**：`draw_apsides`（`940-1115`）调用 `apsides_get`/`nodes_get`（缓存扫描在 core，属物理线），投影后去重（12 px 内同 kind 合并 `971-979`）、hover 命中框 70×32 px（`1043-1048`）、tooltip + **右键固定**（`g_pin_active/g_pin_kind/g_pin_idx` `762-773`，`1083-1086`）。
- **撞击点 X**：`draw_impact_marker`（`820-843`），只在 body-fixed 帧绘制（在 xCI 里地面会滑动）。
- **球体 billboard 尺寸**：`billboard_size`（`1115-1180`），按切线锥精确覆盖投影椭圆。
- **`render_frame`（`1182-1401`）顺序**：相机快照 → `FrameData` → occluders → 无扰 trail（所有天体）→ 撞击 X → 燃烧 trail（另一份 FrameData）→ 历史 trail（仅飞船）→ 天体 sphere impostor + 大气环 + 土星环 + 恒星 glow → `glr_flush_3d` → 2D：机动点、天体名（含 parent 间距剔除 `1377-1386`）、apsides/clock → `glr_flush_2d`。

### 4.2 `gl.c`（818 行）

- GL 3.3 core + 24 位深度 + 4×MSAA（失败则退无 MSAA 重建上下文，`95-121`）；`SDL_GL_SetSwapInterval(1)`（`123`）。
- 三个 program（color / sphere / tex）、3 VAO、3 VBO（`132-197`）；单一动态 VBO 流式上传（`glr_flush_3d` `444-447`）；`cpu3` 预算 `GLR_MAX_VERTS = 1<<20`（≈28 MB）、2D 8192/4096 顶点、命令数 4096（`gl.h:18-19`、`gl.c:192-198`）。
- **对数深度**：`GLR_FAR = 1e17`，`fcoef = 2/log2(1+FAR)`，顶点着色器把 `p.z = clamp(log2(1+w)*fcoef-1,-1,1)*w`（`gl.c:281`、`shaders/color.vs`、`shaders/sphere.vs`），保证 1 m…1e17 m 不 z-fight。
- **球体 impostor**：billboard 四边形 + 片元射线求交（`glr_sphere` `308-340`，着色器 `shaders/sphere.fs` 6.4 KB）；球面纹理用 `texmat[9]`（相机→体固 3×3）做等距柱状映射，mip 由着色器按 seam-safe 梯度逐像素求（`gl.h:46-57`）。
- **绘制趟次**（`glr_flush_3d` `442-565`）：① 不透明球体写深度；② 大气环（glow 2）/行星环（glow 3）射线壳，不写深度；③ trail 线带（不写深度，画在环之后，"任何东西都不遮挡轨道线"）；④ 恒星加性 glow（`GL_ONE`）。这一顺序是 README"大气环画在轨道线下面"的实现。
- **trail 用 `GL_LINE_STRIP`**（`glr_line3_range` `298-306`）。
- **2D**：正交矩阵 px→NDC（y 向下，`283-291`）；`glr_text` 把 TTF 表面转纹理四边形（`642-684`），`premultiply` 修正文字边缘（`628-642`）。
- **截图**：`glr_screenshot`（`759-818`）读回后缓冲写 BMP。

### 4.3 `tex.c` / `gl_load.c`

- `tex.c`：`res01.dat` 用 `pack_open_cached` 打开（`64-68`）；DDS 头解析（magic + 124 字节头，DXT1=8B/块、DXT5=16B/块、DX10 直接拒绝，`74-94`）；校验 mip 链总长不越界（`139-149`）；逐 mip `glCompressedTexImage2D`（`168-178`）；S3TC 扩展用 `glGetStringi` 检测（core profile 下 `glGetString(GL_EXTENSIONS)` 返回 NULL，`29-44`）；各向异性 ≤8×（`179-191`）；缓存 48 条（`14`）；天体名→`textures/<Name>Color.dds`，Moon 特例（`206-218`）；缺 `res01.dat` 时回退磁盘文件并复用静态 `hold` 缓冲（`108-128`）。
- `gl_load.c`：**仅 Windows 有意义**——`#if defined(_WIN32)` 内定义 **37 个**函数指针并用 `SDL_GL_GetProcAddress` 逐个取（`8-96`）；头文件在 Windows 把 `gl*` 调用宏重定向到 `pfn_gl*`（`gl_load.h:60-97`），非 Windows 提供 `static inline int gl_load(void){return 1;}`（`gl_load.h:104-107`）。所以 `gl_load.c` 在 Linux 编译为空单元（101 行里 97 行在 `#if` 内）。

### 4.4 `render.h` 与 main 的数据契约

`render.h` 的渲染契约只有三块：`Renderer{font,winw,winh}`、`HudState{...}`、`RenderOut{marker_rects[256], marker_kinds, marker_idxs, tooltip_visible}`（`render.h:12-39`）。main 每帧构建 `HudState`（`6334-6340`），渲染后消费 `RenderOut` 做 marker 悬停/右键固定（`5612-5649`）。**契约里已有 3 个死字段**：`HudState.selected`、`HudState.dv_increment`、`HudState.ui` 在 render.c 中读取次数为 0（实测 `grep 'hud->selected'` 等），main 却仍在填（`6335-6337`）。此外 `render.h` 里没有暴露"当前 hover 的 marker 索引"，main 只能用主线程侧的矩形反查。

### 4.5 线程交互

- **主线程**：唯一持有 GL 上下文、SDL 事件队列、`System`/`Prediction` 写权的线程；`render_frame` 只在此线程发生（`6351`）。
- **预测线程** `predworker`：main 只调用 `start/request/take/pred/flush/stop`（`predworker.h:55-85`）；`pred_worker_take` 非阻塞（`6118`），`flush` 只在 `--test-plan` 探针里用（`4664`）。三重缓冲由 worker 内部保证渲染缓冲不被写（`predworker.h:41-49`）。
- **UI 线程**：只画 ImGui + `SDL_Renderer`（软件），不碰 GL、不碰 sim；通过 `UIState` + 事件环与主线程通信（§5）。
- **优化器线程**：`OptJob` 深拷贝 `System`（`1945-1972`），`opt_job_take` 在 `SDL_WaitThread` 后回收（`1995-2004`）。
- 交叉风险：`tex_load` 在 `render_frame` 里首次触发纹理上传（`render.c:1312`），依赖主线程上下文 current——`ui_start` 创建 6 个面板软件渲染器后必须重绑 GL 上下文（`main.c:4153-4155` 的注释正是这个坑）。

### 4.6 性能敏感路径与分配模式

- `emit_trail` 每调用一次做 **3 次 malloc**（`kp/kc/ks`，`176-178`）并 3 次 free（`284-286`）。调用次数 = 无扰预测（≤`pred->n` 个天体）+ 燃烧预测（同样）+ 历史（1）≈ 2×34+1 = **~69 次/帧**，即 ~200 次 malloc/frame、12k 次/s。这是最明显的分配抖动来源，且完全可以用每线程 arena 消除。
- `main()` 每帧为计划节点列表再 malloc 3 个数组（`6231-6233`）+ `free`（`6297-6299`）；`ui_firing_panel` 每帧同样 malloc 3 个（`ui.cpp:1373-1375`）。三处都是"每帧重新分配同一份数据"。
- `ui_poll` 命中时整份 `UIState` 赋值（含 `frame_rows[320]`、`firing_names[64][40]`、`body_names[64][40]` ≈ 30 KB），并复制 `node_times/node_dv_mag/node_anomalous` 指针（`ui.cpp:2371`）。
- 渲染的主要成本在 CPU：~百万顶点级 trail 变换（`GLR_MAX_VERTS` 1<<20）+ 双重与 `sqrt`。优化点已在：显示窗口二分（`trail_lower_bound/upper_bound` `162-163`）、1 px 抽稀（`231-233`）、stride 降采样、`billboard_size` 精确裁剪。
- `MAX_PROJ 917504`（`render.c:43`）定义后**从未被引用**（死常量），实际剩余预算来自 `GLR_MAX_VERTS`。

## 5. UI 层（`ui.cpp` / `ui.h`）

### 5.1 Dear ImGui 集成（实测后端）

`#include "imgui_impl_sdl2.h"` + `#include "imgui_impl_sdlrenderer2.h"`（`ui.cpp:24-25`）；每个面板 `ImGui_ImplSDL2_InitForSDLRenderer(win, renderer)` + `ImGui_ImplSDLRenderer2_Init(renderer)`（`ui.cpp:2161-2162`）；渲染器用 `SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE)`（`ui.cpp:2270`）。Makefile 的 `IMGUI_OBJ` 只包含 core + `imgui_impl_sdl2` + `imgui_impl_sdlrenderer2`（`Makefile:74-80`），**没有 OpenGL 后端**。结论：游戏视口是 GL 3.3 自绘，面板是 **SDL 2D 软件渲染 + ImGui**，两套 GPU/CPU 路径并存，且面板是**独立 OS 窗口**而非视口内叠加。

### 5.2 面板清单（6 个，固定尺寸，创建即定死）

| idx | 面板 | 尺寸 | 内容 | 证据 |
|---|---|---|---|---|
| 0 | MAIN | 496×258 | PRED/BODY PRED 档位 ±、HISTORY `NumWidget`、orbit label 开关、5 个打开按钮 | `ui.cpp:102-121, 949-1071` |
| 1 | FIRING | 436×720 | 节点 pills（可滚动子窗口）、INSERT/DELETE、AUTO BURN、burn offset、Δv T/N/B、fire predict、burn-plot frame 弹层、优化器（目标天体 combo / PE·INC 模式 / 目标值 / 进度条 / GO·CANCEL）、反馈行 | `ui.cpp:1331-1739` |
| 2 | FRAME | 368×516 | 参考系树（可折叠，+/- 按钮，当前帧祖先强制展开） | `ui.cpp:1917-2010` |
| 3 | ORBIT | 380×600 | 经典根数只读表 + REFRESH + AUTO（2 s 周期灰条） | `ui.cpp:1138-1331` |
| 4 | A.S.S. | 392×300 | 7 个方向 flip 按钮 + 当前方向文字 | `ui.cpp:1749-1818` |
| 5 | WARP | 360×212 | 目标 combo（PE/AP/AN/DN/NODE）+ Warp To/Cancel + 状态行 | `ui.cpp:1823-1912` |

窗口位置硬编码 `px[]/py[] = {40,40,480,820,40,880}/{40,470,40,40,320,40}`（`ui.cpp:2254-2255`），全部 `BORDERLESS|ALWAYS_ON_TOP|SKIP_TASKBAR`（`2259-2262`）。

### 5.3 `ui.h` API 面（主线程调用）

生命周期 `ui_start/ui_stop/ui_request_stop`；轮询 `ui_poll(st, &last_seen, &out)`；游戏侧反馈 `ui_feedback`；一次性命令清理 `ui_clear_commands`；面板 `ui_request_panel/ui_sync_panel_windows/ui_wake`；一次性推送 `ui_set_frames/ui_set_firing_frames/ui_set_bodies/ui_set_warp_keys`；每帧遥测 `ui_update_telemetry/ui_update_plan/ui_update_warp_state`；事件路由 `ui_has_window/ui_forward_event`；故障标志 `extern bool g_ui_hung`（`ui.h:219-294`）。**没有回调注册机制**——`ui.h:44` 明确"the game polls with ui_poll(); it never installs callbacks"。

`UIState`（`ui.h:80-212`）一个结构塞了 5 类东西：UI→game 命令（burn_offset/dv/focus_node_request/node_insert/node_delete/warp_rate_delta/frame_request/pred_exp_delta/opt_*/auto_burn_request/throttle/burn_direction）、game→UI 遥测（sim_time/engine*/burn_state/skin_temp/warp_*）、面板可见性 `panel_want[6]`、一次性静态列表（`frame_rows[320]`、`firing_names[64][40]`、`body_names[64][40]`）、orbit 分析快照。

### 5.4 README 的 "threaded SDL panels" 核实

- **线程是真的**：`SDL_CreateThread(ui_thread_main,"ui",&g_uarg)`（`ui.cpp:2289`），线程用 `SDL_CondWaitTimeout(16 或 500 ms)` 等条件（`2186`），主线程通过 128 槽事件环转发（`ui.cpp:127-130, 2348-2358`）。没可见面板时 500 ms 背景节拍，有可见面板且 sim 在走时 ~60 fps（`697-713, 2104-2111`）。
- **README 说"threaded SDL panels / transparency / always-on-top 由 `SDL_VIDEO_DRIVER_X11 && __unix__` 守卫、Windows 上编译掉"——不准确**：`ui.cpp` 在 `Makefile.win` 里照样编译（`Makefile.win:93-96,156-158`），Windows 二进制包含 ImGui 面板。只有三块是 X11 专属：ARGB 透明视觉（`ui.cpp:137-169`）、`_NET_WM_STATE_ABOVE` 重申（`810-848`）、以及 `main.c` 的 `XInitThreads`（`2199-2201`）。换句话说 Windows 上"多线程面板"仍存在，只是没有真透明/置顶重申。
- **README"Threaded control panels (ImGui): maneuver, frames, orbit"只列 3 个**，实际 6 个（`README.md:520` vs `ui.cpp:74-76`）。
- **README 说 Firing 面板有 THROTTLE 滑块并显示 thrust/Isp/质量/累计 Δv/TWR/预计燃烧时间**：实测 `ui.cpp` 中 `throttle/thrust/isp/dv_used/twr/fuel_kg/dry_mass/burn_duration` 只在 `ui_update_telemetry` 里被**写入**（`ui.cpp:2390-2419`），全文件 0 处读取/显示，也没有 `SliderFloat` 油门（唯一的 `SliderFloat` 在 `NumWidget` 内部 `ui.cpp:554`）。这些读数只出现在 HUD（`render.c:454-540`）。README 此段与代码不符。

### 5.5 状态归属、响应性与阻塞点

- 归属：面板可见性由 UI 线程的 `show_*` 静态布尔 + `UIState.panel_want[]` 双份表示，OS 窗口的显隐**必须回到主线程**执行（`ui_sync_panel_windows`，`ui.cpp:850-880`）；节点编辑值归属分裂（game 推 `focus_dv/focus_offset`，UI 持临时编辑值），于是需要 §2.2.1 的"编辑追踪 + off_tol 容差 + 幽灵节点抑制"来打补丁。
- 阻塞点 1：`ui_stop` 有 2.5 s 有界 join，失败则 **泄漏整个 UI** 并置 `g_ui_hung`，主线程随后 `ui_enabled=false` 面板化运行（`ui.cpp:2296-2337`；`main.c:5437-5438`）。
- 阻塞点 2：`ui_sync_panel_windows` 里的 `SDL_ShowWindow/SDL_RaiseWindow/XChangeProperty` 全在主线程，面板切换时可能卡一帧（X11）。
- 阻塞点 3：`ui_forward_event` 环满即**静默丢事件**（`ui.cpp:2352-2355`）。快速拖拽时可能丢失 motion。
- 数据竞争 1：`ui_firing_panel` 在锁外读 `st->sim_time`（`ui.cpp:1449`），与主线程写并发（x86 上 double 撕裂概率低但属 UB）。
- 数据竞争 2：`ui_poll` 整体结构体赋值会把 `node_times/node_dv_mag/node_anomalous` 指针一起拷给 main 的 `ui_snap`（`ui.cpp:2371`），若之后 UI 线程 `realloc` 这些数组（`ui.cpp:2430-2441`），快照里就是悬垂指针——目前 main 没读这些字段，属潜在雷。
- 帧率：`render_all_panels` 每个可见面板都有 8 ms 门限（`2104-2111`），6 个面板可见 + sim 运行时是 6 次 ImGui 帧 + 6 次软件 `SDL_RenderPresent`，纯 CPU。

## 6. Dev/test harness

### 6.1 CLI 开关（全部在 `#if PRINCIPIA_DEV` 内解析，`2218-2238`）

`--config`、`--settings`、`--screenshot`、`--save`、`--track`、`--zoom`、`--pitch`、`--yaw`、`--dist`；测试：`--test-flow`、`--test-drag`、`--test-fire`、`--test-fire-save`、`--test-reentry`、`--test-plan`、`--test-death`、`--test-rcs`、`--test-autoburn`、`--test-campaign`。唯一 release 保留的是 `--load`（`2217`，进程内 handoff）。

### 6.2 脚本化 SDL 事件注入

`test_push_event`（`1437-1440`）+ `test_click`（`1442-1469`，合成 MOTION/DOWN/UP 三步）+ `test_key`（`1471-1484`）+ `test_key_hold`（`1488-1495`，只推 DOWN 或 UP 以模拟按住跨帧）+ `test_text`（`1506-1512`）。所有脚本事件用未使用的 `which`/`scancode` 字段打 `TEST_MARKER 0x7E5711`（`1435`），因为 UI 线程会不断往队列里塞唤醒事件，"队列空"不能当完成信号（注释 `1431-1434`）。测试时**每帧只消费一个脚本事件**（`2987-2988`、`3176-3179`、`5664-5666`），保证每次点击的命中测试只用当次坐标（`2987` 注释）。坐标是**1280×800 窗口的硬编码像素**（`1497-1537`：菜单 640,289 / 世界 640,363 / LAUNCH 640,582 / 暂停 Save 640,317 / Title 640,503 …）。断言在各脚本的逐帧驱动里（如 autoburn 的 4 阶段 `4392-4553`、plan 探针 `4572-4735`），最终 `test_finish` 打印 PASS/FAIL 并 `exit(0/1)`（`1653-1740`）。

### 6.3 环境钩子（`PRINCIPIA_*`）

`PRINCIPIA_DATA`（`2254`）、`PRINCIPIA_TEX`（`2293`）、`PRINCIPIA_DEBUG`（`2321`）、`PRINCIPIA_BENCH`（`2322`）、`PRINCIPIA_LANG`（`2494`）、`PRINCIPIA_AUTOLAUNCH`（`2739`，跳过菜单直接 LEO 发射）、`PRINCIPIA_WARP_RATE`（`2810`，选最近档）、`PRINCIPIA_TEST_FULL_HORIZON`（`2914`，不缩短测试 horizon）、`PRINCIPIA_DEBUG_TEARDOWN`（`43`）。另 `SDL_VIDEODRIVER=offscreen` 由测试脚本传入（README/`run_tests.bat`），`--test-fire-save` 固定写 `/tmp/principia_fire_test.pwz`（`2896`）。

### 6.4 benchmark 与 screenshot 模式

- bench：`settings.bench || PRINCIPIA_BENCH`（`2322`）→ `interactive=false`（`2334`）→ 直接进沙箱；每帧强制 `frame_changed`（`6178`）测真实渲染成本；满 180 帧打印 `fps + pred-requests + window`（`6387-6404`）；常与 `PRINCIPIA_WARP_RATE=1e6` 组合。
- screenshot：`ui_enabled=false`（`2684`）→ 同步 `prediction_compute` 一次（`4044-4046`）→ 渲染一帧后 `glr_screenshot` + `quit`（`6379-6383`，dev-only）。

### 6.5 体积代价与重写需保留项

测试相关代码 ≈ **1000+ 行**（dev 门控 731 + release 存根 39 + 未门控驱动 423 + 散落注入 ~100）≈ main.c 的 15%。重写必须保留的**外部契约**：10 个 `--test-*` 的 PASS/FAIL 文本与退出码、脚本事件的"每帧一事件"节流与被标记事件、1280×800 下的命中坐标（或同步改脚本）、`PRINCIPIA_*` 全部变量名、`--load path@slot` handoff、`saves/progress.json` 与 `saves/<id>.pwz` 布局、200 ms `SDL_Delay` 后 `plat_restart` 的换进程语义（`1871,5308,5587`）。

## 7. 汇总表

### 7.1 ui.cpp 最长 20 个函数

| 行范围 | 行数 | 函数 | 用途 |
|---|---|---|---|
| 1331–1739 | 409 | `ui_firing_panel` | 机动编辑器 + AUTO BURN + 优化器 |
| 411–639 | 229 | `NumWidget` | KSP 风格数字滑块（按位拖拽/滚轮/文本编辑/对数滑条） |
| 1138–1331 | 194 | `ui_orbit_panel` | 轨道根数只读表 + REFRESH/AUTO |
| 944–1071 | 128 | `ui_main_panel` | 预测档位/历史/标记开关/面板入口 |
| 1818–1912 | 95 | `ui_warp_panel` | warp-to 目标与状态 |
| 1912–1995 | 84 | `ui_frame_panel` | 参考系树 |
| 1739–1818 | 80 | `ui_ass_panel` | 7 个朝向按钮 |
| 2150–2227 | 78 | `ui_thread_main` | UI 线程主循环 |
| 2072–2139 | 68 | `render_all_panels` | 每面板渲染节奏 |
| 2227–2294 | 68 | `ui_start` | 建窗/建渲染器/起线程（主线程） |
| 169–228 | 60 | `setup_style` | ImGui 配色/间距 |
| 2016–2072 | 57 | `dispatch_event` | 事件按窗口路由到 6 个 ImGui 上下文 |
| 747–801 | 55 | `panel_header` | 自绘标题栏 + 拖拽移动 OS 窗口 + 关闭 |
| 801–848 | 48 | `assert_panel_on_top` | X11 `_NET_WM_STATE_ABOVE` 重申 |
| 2294–2337 | 44 | `ui_stop` | 有界 join / 泄漏降级 |
| 904–944 | 41 | `fit_to_width` | UTF-8 单行截断 "…" |
| 130–169 | 40 | `maybe_enable_x11_transparency` | 请求 32 位 ARGB visual |
| 262–301 | 40 | `PillButton` | 自绘药丸按钮 |
| 228–262 | 35 | `setup_fonts` | 字体/字形范围 |
| 2420–2454 | 35 | `ui_update_plan` | 计划节点数组推送（含 realloc 增长） |

### 7.2 全局变量分类清单

| 类别 | 变量（main.c） | 备注 |
|---|---|---|
| 世界身份 | `g_world_name[128]`, `g_world_id[128]`, `g_argv0` | 存档/重载/重命名都依赖 |
| 启动屏 UI | `gen_name`, `gen_center`, `gen_el[6]`, `gen_name_focus`, `gen_cc`, `gen_el_min_a`, `gen_el_focus`, `gen_el_buf[64]`, `gen_date_y/m/d`, `gen_date_focus`, `gen_date_buf[16]`, `camp_el_focus`, `camp_el_buf[64]`, `campaign_editable[6]`, `hk_capture`, `k_langs[]`(const) | 15 个可变 + 1 表 |
| 渲染资源 | `g_small_btn_font` | TTF 句柄 |
| 飞船模板 | `default_rocket` | `BodyDef` 整份拷贝 |
| dev 测试 | 50 个 `g_test_*` + `g_logged_mode` | release 重复声明 33 个 |
| bench | `g_bench_req` | |
| 函数内 static | `thr_tick/thr_acc/thr_sh_prev/thr_ct_prev`, `att_tick`, `rcs_r_prev`, `camp_frames`, `camp_advanced`, `exe_dat[512]`, `exe_tex[512]`, `pathbuf[320]`, `bench_frames/bench_t0`, `dm[12]`, `ts[4]`, `el_names[6]`, `el_keys[6]`, `paths[]` | 17 处 |
| render.c | `COL_TRAIL_*`(const), `g_pin_active/g_pin_kind/g_pin_idx` | 固定 marker 全局 |
| ui.cpp | `g_thread`, `g_ui_exited`, `g_ui_wins[6]`, `g_ui_rens[6]`, `g_ctx[6]`, `g_ev_mutex/g_ev_cond/g_ev_ring[128]/g_ev_head/tail`, `g_ui_st`, `g_panel_drag[6]`, `g_frame_expanded[64]`, `g_last_render/g_last_event/g_shown[6]`, `g_uarg`, `g_numstates[16]`, `g_focus_num`, `show_main/show_firing/show_frame/show_orbit/show_ass/show_warp`, `auto_refresh`, `PANEL_SIZE[]`(const) | ~27 个 |
| tex.c | `g_tex_arch`, `g_tex_open`, `g_cache[48]`, `g_cache_n`, `g_s3tc_known` | 模块级单例 |

### 7.3 main.c 内部调用关系（"谁调用谁"汇总）

- `main()` → 屏幕绘制组（`draw_screen_title/draw_item/draw_date_box/draw_pause_menu/draw_savepoint_*/draw_death_menu/draw_challenge_*`）→ 命中测试组（`in_rect/item_rect/back_rect/*_item_hit/*_rects`）。
- `main()` → 会话组：`sandbox_teardown`(12 处) → { `pred_worker_stop`, `opt_job_cancel_join`, `ui_sync_panel_windows`, `sandbox_reset_world` → { `system_free`, `config_load`, `capture_default_rocket`, `strip_config_ships`, `system_ephemeris_close/open`, `system_refresh_ephemeris` } }。
- `main()` → 存档组：`write_save_file`(9 处) → `save_write`；`list_world_saves` → `plat_list_dir` + `save_probe` + `save_list_savepoints`；`death_reload_previous` → `plat_restart`。
- `main()` → 仿真组：`system_integrate / system_update_attitude / system_start_manual_burn / system_stop_manual_burn / system_ship_dead / system_active_ship(_c) / system_ship_index / system_find_parent / system_gravity_at / system_burn_duration(_centered) / system_set_attitude / system_setup_ships`；`plan_*` 系列（`plan_selected(_c)/plan_first_unexecuted/plan_count_unexecuted/plan_insert_manoeuvre/plan_remove_manoeuvre/plan_analyze_coasts`）；`challenge_*` 系列（`challenge_load/start/check/launch/modal_*/progress_*`）。
- `main()` → 预测组：`pred_worker_start/request/take/pred/flush/stop`、`prediction_compute/recompute_fire/set_window`、`prediction_cache_horizon`。
- `main()` → 表现组：`render_frame`（→ `glr_cam_build, frame_data_init, build_occluders, emit_trail, glr_sphere/atmo/ring/glow, draw_maneuver, draw_clock, draw_apsides, glr_flush_3d/2d`）、`glr_begin_3d/swap/screenshot`、`ui_*` 17 个 API。
- UI 线程：`ui_thread_main` → `render_all_panels` → `consume_panel_toggles` + 6 个 `ui_*_panel`；`dispatch_event` → `ImGui_ImplSDL2_ProcessEvent`（+ warp 键转发）。

### 7.4 逐文件规模

| 文件 | 行 | 空行 | 字节 | 角色 |
|---|---|---|---|---|
| src/main/main.c | 6452 | 186 | 333326 | 壳 + 状态机 + 全部菜单 UI + dev harness（93 函数） |
| src/render/render.c | 1402 | 86 | 67310 | trail/标记/HUD/遮挡（28 函数） |
| src/render/gl.c | 818 | 56 | 33960 | GL 3.3 渲染器（25 函数） |
| src/render/tex.c | 228 | 20 | 8009 | DDS 解析 + 上传（8 函数） |
| src/render/gl_load.c | 101 | 8 | 4828 | Windows GL 入口点加载（1 函数 + 宏） |
| src/render/render.h | 54 | 9 | 2176 | `Renderer/HudState/RenderOut` 契约 |
| src/render/gl.h | 171 | 30 | 7358 | 顶点格式/命令队列/GL 句柄 |
| src/render/gl_load.h | 111 | 12 | 4922 | 37 个函数指针 + 宏重定向 |
| src/ui/ui.cpp | 2558 | 154 | 116019 | 6 个 ImGui 面板 + UI 线程（55 函数） |
| src/ui/ui.h | 300 | 37 | 15767 | `UIState` + 17 个 C API |
| src/worker/predworker.c | 287 | 14 | 12446 | （仅引用）预测线程 |
| src/worker/predworker.h | 87 | 11 | 4308 | （仅引用）`PredWorker` 三重缓冲 |

## 8. 风险与可疑点

1. **固定槽位数组 vs 可变天体数**：`bci_slot[64]/orb_slot[64]/fixed_slot[64]/lp_slot[64][5]` 以 `i < sys.count` 索引（`src/main/main.c:2533-2556`），`sys.count` 来自配置且无上限检查；同段 `slots[MAX_FRAME_SLOTS=320]` 的 `slots[n_slots++]` 在 HCI 与 `fixed_slot` 处**不带边界判断**（`2539,2550-2551`）。当前 33 个非船天体 + 船（`config/bodies.json` 实测 33 条）用掉约 **261/320** 槽，余量 ≈ 59 槽（约 7 个天体）；`bci_slot` 等用掉 34/64。`centers[32]`（`3613`）则已经**截断**：33 个非船天体只有前 32 个能出现在发射屏的中心天体选择器里（最后一个 Charon 选不到，`待验证` 是否是有意为之）。
2. **UI 读 `st->sim_time` 无锁**（`ui.cpp:1449`，`fabs` 与减法的两次读取可能撕裂）；同一函数还在锁外读 `st->n_body_names/body_names/opt_target_body`（`1570-1573`）。注释声称"NEVER touches the sim"，但 `UIState` 本身没有原子/快照语义。
3. **`ui_poll` 整体结构体拷贝**（`ui.cpp:2371`）把动态数组指针一并交给游戏线程，而 UI 线程可能随后 `realloc` 它们（`2430-2441`）→ 悬垂指针留给未来使用者；此外每次版本变化拷贝 ~30 KB。
4. **死契约字段**：`HudState.selected / dv_increment / ui` 在 render.c 中读取次数为 0（§4.4）；`MAX_PROJ`（`render.c:43`）从未使用；`HudState.ui` 的注释还写着"HUD 显示 UI feedback"。README/接口注释已与实现脱节。
5. **README 与实现不符（面板侧）**：Firing 面板没有 THROTTLE 滑块、不显示 thrust/Isp/质量/Δv/TWR/预计燃烧时间（`ui.cpp` 内这些字段只写不读，`ui.cpp:2390-2419`）；"threaded SDL panels 在 Windows 编译掉"不成立（`Makefile.win:93-96,156`）；README 的 How-it-works 只列 3 个面板（实际 6 个）。任何重写/文档都应以此为准。
6. **`#if` 漂移**：33 个 `g_test_*` 双份声明 + 2 个函数双份定义 + **423 行未门控测试驱动**（`4177-4219`、`4356-4735`）只靠恒假存根失效——release 二进制里既有死代码，又有"忘记同步声明就编译不过"的维护陷阱。注释 `1766-1773` 自己承认这个设计是妥协。
7. **AUTO BURN 武装状态不在 teardown 复位**：`auto_burn_armed/auto_burn_phase/auto_burn_start/auto_burn_dv` 是 `main()` 局部（`2800-2804`），`sandbox_teardown`（`2075-2140`）没有参数复位它们（只复位 warp_idx/frame/cam/gen_last_*）。若在 AUTO BURN 途中选 Title Screen，再进入新会话：`auto_burn_armed` 仍为 true 而 `ash` 已换新 → 相位 0 的 `sim_time >= auto_burn_start` 判定用旧世界的绝对时间；更直接的是 `5794` 的 `!auto_burn_armed` 让**手动油门永久失效**，直到某次 AUTO BURN 完成把 armed 清掉（`5936`）——而相位 1 永远不会到达。`待验证`（需实际运行时复现），但代码路径成立。
8. **多份"测试模式"清单不一致**：逐事件节流的集合是 `{active,drag,fire,reentry,plan}`（`3176-3179`、`5664-5666`），帧首记账集合是 `{active,drag,fire,reentry,plan,death,rcs,autoburn,campaign}`（`2944-2946`），`SDL_WaitEventTimeout` 的排除集合又是 `{active,drag,fire,reentry,plan,rcs,autoburn}`（`6407-6409`）——少了 `death/fire_save/campaign`。于是 `--test-death`、`--test-campaign` 在无变化帧会白等 50 ms（`待验证`：只影响测试时长，不影响判定）。
9. **`engine_telemetry` 的"fuel"是假的**：`*fuel = mass - dry`（`107`），注释已说明推进剂无限；但 `ui.h` 仍把它命名为 `fuel_kg` 并声称是"full tank capacity"，未来做有限燃料时这里会误导。
10. **潜在重复触发/双份渲染路径**：菜单屏每帧强制重绘（`4027`）而沙箱是 on-demand，两套循环让"渲染第几帧"的语义不一致；`bench` 又强制 `frame_changed`（`6178`）——三个开关都会改变 `frame_changed` 生命周期，`6183` 的 `if` 体一旦提前 `continue`（`5675`）就会留下 `frame_changed=true` 跨帧，属容易引入"卡住重绘"的区域。
11. **栈占用**：`list_world_saves` 栈上 `char names[128][300]`（38.4 KB，`1809`）+ `WorldEntry[16]`；`main()` 自身栈帧含 `slots[320]`（≈13 KB）、`ui_rows[320]`（≈19 KB）、`firing_names[64][40]` 等。菜单循环每帧都调用 `list_world_saves`，在窄栈线程（若将来把 main 逻辑搬进线程）会立刻爆栈。
12. **`g_pin_*` 跨世界残留**：右键固定的 marker `(kind, idx)` 是 render.c 的全局（`762-763`），`sandbox_teardown`/载入新世界时不清除；`draw_apsides` 用 `m[i].idx == g_pin_idx` 匹配（`1086`），若新世界同 kind 的 idx 恰好在范围内，会"继承"一个来自旧世界的固定 tooltip（`待验证`：表现上是 tooltip 自己出现）。
13. **`strcat` 拼星级**：`char starstr[16]` + 3×3 字节星星 + NUL（`3284-3290`）刚好 10 字节，无溢出；但 `campaign_progress[i]` 若 >3 会多拼（`campaign_progress` 来自 `stars` 计算，`challenge.h` 里 `stars` 无上限断言）——`待验证`，当前评级逻辑上限 3。
14. **`--load` 之外没有"不换进程"的载入路径**：F5/F9、暂停 Load、死亡 Load previous 全部 `plat_restart`（`1872,5309,5588`），意味着 200 ms `SDL_Delay` + 重新初始化 kernel/VFS/GL/ImGui。这是"看起来像 bug 的架构债"：任何状态复位遗漏都被进程重启掩盖，而不是被修掉（反过来说，进程重启是目前唯一可靠的复位手段）。`待验证`：`plat_restart` 失败（无 argv[0]）时游戏停在原地，`death_reload_previous` 静默 return（`1869`）。
15. **测试坐标与内容耦合**：`--test-*` 的点击坐标按 1280x800 手算，且依赖菜单项数量：主菜单在 `campaign_loaded` 为真时是 4 项（`3195`），`test_build_script` 的 (640,289) 只对 4 项布局命中（3 项布局首项在 y 297..355，见 `1497-1537` 注释）；`--test-campaign` 的 (640,316) 又依赖 `config/campaign.json` 恰有 4 关（4x46+3x10 的居中布局，`3274-3293`）。改动关卡数或 campaign 加载失败时，测试会点空而不是报错。
