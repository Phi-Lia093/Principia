# 07 · 耦合关系与数据流

> 注：本文分析的是**旧实现（v1）**；v2 重置版的目标架构与删除/替换方式见 [`12-reset-plan.md`](12-reset-plan.md)。本文的耦合事实（`main.c` 汇点、`UIState`、`System` 混合职责、线程边界）是 v2 设计的输入。

> 范围：整个 `src/` 的模块依赖、共享状态、线程边界与跨子系统数据流。
> 依据：本地 include 图（脚本提取）、`git ls-files`、各模块文档 03–06 的结论；行号均取自当前工作副本。
> 规模：25 个 `.c/.cpp`（20,958 行）+ 25 个头文件（2,808 行）+ 8 个测试（3,353 行）。

本文是重构前最重要的一篇：**模块可以按文件拆，耦合不能按文件拆**。下文把“谁依赖谁、谁拥有什么、哪些数据跨线程、哪些边界可以剪开”逐条列清。

---

## 1. 编译期依赖图（include 图）

按 pack 聚合后的实际依赖（`#include "..."`，不区分头文件/源文件边）：

```mermaid
graph TD
  subgraph main["main/（游戏壳，1 文件 6452 行）"]
    MAIN[main.c]
  end
  subgraph ui["ui/（Dear ImGui 面板线程）"]
    UI[ui.cpp]
  end
  subgraph render["render/（GL 3.3 视口 + HUD）"]
    RENDER[render.c]
    GL[gl.c]
    TEX[tex.c]
    GLLOAD[gl_load.c]
  end
  subgraph worker["worker/（预测线程）"]
    PREDW[predworker.c]
  end
  subgraph core["core/（18 文件 9105 行）"]
    PHYS[physics.c]
    PRED[prediction.c]
    PLANOPT[planopt.c]
    FRAME[frame.c]
    APS[apsides.c]
    ORBIT[orbit.c]
    TRAIL[trail.c]
    CAM[camera.c]
    CONFIG[config.c]
    SAVE[save.c]
    PACK[pack.c]
    VFS[vfs.c]
    SPK[spk.c]
    HIST[histenc.c]
    CHAL[challenge.c]
    LANG[lang.c]
    HOTKEY[hotkey.c]
    PLAT[platform.c]
  end
  MAIN --> UI
  MAIN --> RENDER
  MAIN --> GL
  MAIN --> TEX
  MAIN --> PREDW
  MAIN --> PHYS
  MAIN --> PRED
  MAIN --> PLANOPT
  MAIN --> FRAME
  MAIN --> APS
  MAIN --> ORBIT
  MAIN --> CAM
  MAIN --> CONFIG
  MAIN --> SAVE
  MAIN --> CHAL
  MAIN --> LANG
  MAIN --> VFS
  MAIN --> PLAT
  UI --> PHYS
  UI --> ORBIT
  UI --> LANG
  RENDER --> PHYS
  RENDER --> FRAME
  RENDER --> PRED
  RENDER --> APS
  RENDER --> ORBIT
  RENDER --> UI
  RENDER --> LANG
  RENDER --> TEX
  GL --> CAM
  GL --> VFS
  TEX --> PACK
  GLLOAD --> GLLOAD
  PREDW --> PHYS
  PREDW --> PRED
  PHYS --> ORBIT
  PHYS --> SPK
  PHYS --> TRAIL
  PRED --> PHYS
  PRED --> ORBIT
  PRED --> SPK
  PLANOPT --> PHYS
  FRAME --> PHYS
  FRAME --> TRAIL
  FRAME --> LANG
  APS --> PHYS
  APS --> PRED
  APS --> TRAIL
  TRAIL --> VEC3
  ORBIT --> VEC3
  CONFIG --> PHYS
  CONFIG --> HOTKEY
  CONFIG --> VFS
  CONFIG --> CJSON
  SAVE --> CONFIG
  SAVE --> CAM
  SAVE --> HIST
  SAVE --> PACK
  SAVE --> PLAT
  SAVE --> CJSON
  CHAL --> PHYS
  CHAL --> ORBIT
  CHAL --> LANG
  CHAL --> VFS
  CHAL --> CJSON
  PACK --> PLAT
  VFS --> PACK
  SPK --> PLAT
  LANG --> VFS
  HIST --> TRAIL
```

关键点：

- **`main.c` 是唯一把所有东西连起来的文件**：它 include 了 21 个项目头文件（`docs/06` §3）。任何模块 API 变化都会波及 `main.c`；`main.c` 也反向被 `render.c` 依赖（`render.h` 暴露 `UIState`/`HudState` 数据契约）。
- **`physics.h` 是“上帝头文件”**（603 行，14 个文件包含它）：同时承载域模型（`Body/BodyDef/ShipState/System/FlightPlan`）、积分器配置、力模型、机动、死亡判定、姿态、步骤上限策略。它把 `spk.h`、`trail.h`、`vec3.h` 一并拉进所有使用者。
- **`core` 实际并不“纯净”**：`config.h → hotkey.h → <SDL2/SDL.h>`（`src/core/hotkey.h:4`），因此所有包含 `config.h` 的核模块都传递依赖 SDL。后果：headless 测试在 MinGW 上必须加 `-DSDL_MAIN_HANDLED`（否则 `main` 被宏改成 `SDL_main`，链接去找 `WinMain`），本次 Windows 实测确认了这一点（见 `11-environment-and-verification.md`）。
- **平台相关代码被隔离得不错**：`platform.c` 是唯一直接碰 OS API 的核文件（`windows.h` / `unistd.h` / `sys/mman.h`，`platform.c:13-24`）；`spk.c`、`pack.c`、`save.c` 只经 `platform.h` 访问文件。但 shell 层（`main.c:11`、`ui.cpp:33`）仍有 X11 `#if`，且 `ui.cpp` 的线程化面板只在 X11 下成立（Windows 下窗口/线程代码仍在，但 README 的“Windows 编译掉”说法不成立，见 `docs/06` §5）。
- 依赖图本身是 **DAG**（没有头文件循环包含），这是好消息：裁剪边界不需要先解循环。

### 1.1 头文件扇入（fan-in，被多少文件包含）

| 头文件 | 扇入 | 说明 |
|---|---:|---|
| `physics.h` | 14 | 全项目域模型 + 积分器 API，最大耦合源 |
| `orbit.h` | 7 | 被 physics/prediction/render/ui 使用 |
| `vec3.h` | 7 | 纯值类型，无害 |
| `trail.h` | 6 | 被 physics/prediction/frame/apsides/histenc 使用 |
| `vfs.h` / `lang.h` | 6 / 6 | 资源与 i18n，被 shell/render/challenge 使用 |
| `camera.h` | 5 | 被 save.h 包含（存档相机状态） |
| `platform.h` | 5 | 只被 IO 模块包含，边界干净 |
| `prediction.h` | 5 | main/render/apsides/worker 使用 |
| `pack.h` | 4 | pack/vfs/tex/save |
| `ui.h` | 3 | main/render/ui.cpp |

---

## 2. 运行期所有权与共享状态

### 2.1 核心对象所有权

| 对象 | 所有者 | 生命周期 | 谁能写 | 备注 |
|---|---|---|---|---|
| `System`（含 `bodies[]`, `ships[]`, `plan_set`, `anchor`, `work`, `ephem`） | `main()` 栈上的 `sys` | 整个应用；`sandbox_reset_world` 时 `system_free` + 重建 | 主线程写；预测/优化线程只写**自己的深拷贝** | `work` 是积分 scratch，**禁止跨线程共享**（`physics.h:356`） |
| `SpkSet`（mmap 的 10 个内核） | `main()` 的 `spk` | 启动时打开、退出关闭 | 只读（`const SpkSet *` 传给 System） | 大端内核会在 mmap 上原地翻转 8 字节（`spk.c:163`） |
| `PredWorker` | `main()` 的 `predworker` | 会话内 | 主线程请求/取结果；worker 写 `pred[work]` | 三缓冲 + 深拷贝快照，见 §4.3 |
| `OptJob` | `main()` 栈（按需 `SDL_CreateThread`） | 一次优化任务 | 优化线程写自己的 `System` 深拷贝 | `main.c:1928-2007` |
| `UIState` | `main()` 的 `ui` | 会话内 | 主线程与 UI 线程**双方**在 `st->mutex` 下读写 | 300 行共享结构 + `version` 计数，见 §4.4 |
| `GLRenderer` | `main()` 的 `glr` | 窗口生命周期 | 主线程 | 含 GL 对象、VBO、字体 |
| `Renderer`（render.c 状态） | `main()` 的 `r` | 会话内 | 主线程 | HUD/标记的帧间缓存 |
| `Camera` | `main()` 的 `cam` | 会话内 | 主线程 | 存档会序列化 |
| 全局重力模型注册表 | `config.c` 文件级 static（`config.c:20`，64 上限） | 进程 | 主线程 `config_load` | `BodyDef.grav` 指向它的元素 |

**结论**：核心数据的所有权是清晰的（主线程独占 + worker 深拷贝），这是重构时最宝贵的资产。问题不在“所有权乱”，而在 **`System` 同时是“世界状态”和“计算上下文”**（`work` scratch、`ephem` 指针、`anchor`、`sim_time`），导致同一类型无法被安全地共享/复制/序列化而不带一堆例外。

### 2.2 文件级可变全局状态

| 位置 | 数量（约） | 内容 | 风险 |
|---|---:|---|---|
| `main.c` | 92 个 `static` 数据声明（含 50 个 `g_test_*` 测试态） | 世界名/ID、发射屏 `gen_*`、战役编辑态、热键捕获、测试脚本态 | 会话切换时靠手工复位；`test_*` 在 dev/release 各声明一份 |
| `ui.cpp` | 26 个文件级 static | 6 个 `SDL_Window/Renderer/ImGuiContext`、线程、事件互斥量、面板拖动状态、显示标志 | UI 线程生命周期与窗口状态跨会话残留 |
| `render.c` | 5 个 static | 字体/纹理缓存等 | 低 |
| `config.c` | 3 个 static | 重力模型表（64 上限） | 进程级单例，测试间互相污染 |
| `lang.c` | 5 个 static | 语言表缓存 | 低 |
| `pack.c` | 2 个 static | 打开归档的缓存/映射 | 进程级，多实例不支持 |

**“会话边界”在代码里没有类型化的表达**：world/session/UI/sim 的生命周期只靠函数调用顺序和一个 23 参数的 `sandbox_teardown(...)` 维持（`docs/06` §1.6）。这是单体重构的核心目标之一。

### 2.3 线程模型（4 条线程）

```
主线程 (SDL/GL)                  UI 线程 (SDL)                预测线程 (SDL)            优化线程 (按需)
----------------------------------------------------------------------------------------------
SDL_Init/GL 窗口                6 个独立 SDL 窗口             等待 cv 请求                深拷贝 System
事件循环/输入                   软件渲染器 (SDL_RENDERER_      深拷贝快照 -> 积分          plan_optimize 循环
积分/预测请求/存档              SOFTWARE)                     -> 三缓冲 Prediction        进度/取消
渲染 (GL 3.3)                   ImGui 6 个 context            解析机动冲量                结束后主线程 adopt
                                                                                                                                
共享: UIState(mutex)            共享: UIState(mutex)          共享: 无 (快照/结果拷贝)    共享: 无 (深拷贝)
```

| 跨线程数据 | 同步方式 | 问题（潜在） |
|---|---|---|
| `UIState`（约 50 个字段 + 动态数组） | 每字段 `SDL_LockMutex(st->mutex)`，`version` 计数 | 手写锁容易漏；双方都写同一结构（双向 mirror） |
| `PredWorker.cancel` | `volatile bool`，锁外轮询 | C11 数据竞争（x86 实践可用），见 `04` 风险 14 |
| `OptJob.cancel/progress/done` | `volatile` 轮询 | 同上 |
| `System` 快照 | `pred_worker_request` 在锁内深拷贝 | 快照分配未检查 OOM（`predworker.c:24-44`） |
| SDL 事件 | `g_ev_mutex` 队列转发给 UI 线程 | 面板窗口事件与主窗口事件的优先级/焦点逻辑复杂（`main.c:5079-5120`） |

**结论**：线程边界相对克制（预测/优化都是“快照进、结果出”），但 **UIState 是一个 300 行的共享内存协议**；把它替换成“命令队列 + 每帧快照”是 UI 重写的关键，也是可以直接先做的一步。

---

## 3. 每帧数据流（沙箱模式）

`main()` 内的沙箱循环（`main.c:4031-6449`，约 2400 行）顺序如下（由 `docs/06` §2.2 实测整理）：

```
[1] test_poll_event / SDL_PollEvent（dev 脚本事件注入）
      -> 菜单/覆盖层路由；面板事件转发 UI 线程
[2] 输入状态：暂停菜单、死亡/战役覆盖层、RCS/FIRE、热键、鼠标
[3] 面板请求 one-shot：帧切换、warp-to、AUTO BURN、节点编辑、优化器、轨道刷新
[4] 手动油门/RCS -> system_start_manual_burn / 更新 rcs_cmd
[5] system_update_attitude(dt)            // 反应轮 PD，改 att_fwd
[6] 保持 burn-plot 帧（除非用户锁定）
[7] 时间 warp 决策：速率档位/过渡、warp-to、AUTO BURN 状态机、燃烧期钳制
[8] system_integrate(t, t+dt, apply_maneuver=true, history_trails, cancel)
      -> 事件：撞击/过热停机、节点燃烧切分
[9] 死亡检查 -> 覆盖层；战役 trigger 评估；燃烧完成反馈
[10] 历史 trail 追加/裁剪（unbounded，保存时编码）
[11] 预测缓存管理：滑动窗口、耗尽预取、请求 worker、take 结果
[12] 把 System/ShipState/FlightPlan/优化进度写入 UIState（mutex）
[13] render_frame(...)                    // GL 视口 + HUD + 标记 + overlay
[14] 空闲时 SDL_WaitEventTimeout（按需渲染），否则限帧 ~60 fps
```

关键耦合事实：

1. **时间推进只有一条路径**：`system_integrate` 同时承担“实时步进”“warp”“执行节点燃烧”“死亡停机”“trail 记录”。没有独立的 `step()` 概念。
2. **预测不是纯函数**：`prediction_compute` 会写回 `src->plan_set` 的已解析冲量与 coast 分析；worker 再把 `resolved_dv` 拷回主线程（`predworker.c:49`）。即“查询预测”有副作用。
3. **UIState 是双向的**：主线程每帧写 telemetry/节点列表；UI 线程写请求位（`warp_rate_delta`、`node_insert`、`opt_request`…），主线程消费 one-shot 后清零。任何一侧漏清 -> 请求重复执行；任何一侧漏写 -> 面板显示旧值。
4. **渲染读取的是同一份 `System`**（`render_frame` 传 `const System *`），没有双缓冲世界状态；因此渲染与积分在同一线程串行，UI 线程只能看 `UIState` 快照。
5. **存档发生在主线程**，会编码 `System` + 历史 trail + 相机 + 预测窗口参数；`save_read` 之后 `gravity_models_attach` 按 body 名重新挂接模型（`save.c:461`）。

---

## 4. 四条关键耦合链（重构时必须逐条处理）

### 4.1 物理内核 ↔ 世界模型

```
main.c ──(读写)──> System{bodies, ships, plan_set, sim_time, icfg}
   │                    ▲
   │                    │ 同一份数据被
   ├── system_integrate │ 积分 / 预测(深拷贝) / 存档(序列化) / 渲染(只读) / 战役判定 / 轨道分析
   └── system_warp*     │
```

`System` 是“世界状态 + 运行上下文 + 便利 API 的集合体”。`physics.h` 的 603 行里，真正属于“世界数据”的约 260 行（`BodyDef/Body/ShipState/FlightPlan/System/IntegratorConfig`），其余是 30+ 个自由函数声明。重实现时建议拆成：

- `WorldState`（纯数据、可序列化、可拷贝、无指针/无 scratch）；
- `Integrator`（持有 scratch、指向只读 WorldState 的视图）；
- `Simulation`（事件、燃烧、trail、预测的编排层）。

### 4.2 存档 ↔ 配置（隐式 schema 分叉）

`save.c` 手写 JSON，而 `config.c` 也手写 JSON 解析同一批实体，但键名不同（`fuel`/`mass` vs `fuel_kg`/`mass_now`，`docs/03` §10.6、`docs/05` 风险 2），且存档不保存 `has_state`、球谐模型、`icfg.max_steps`。`save_read` 之后需要 `gravity_models_attach` 按名字回挂。**没有单一的 schema 定义**——这是“同一实体三套表示（config JSON / save JSON / 内存 struct）”的典型遗留问题。

### 4.3 预测 worker 的快照协议

```
main: pred_worker_request(w, sys, horizons...)   // 锁内深拷贝 bodies+ships(含 plan 深拷贝)
worker: 等 cv -> prediction_compute(&w->snap, ...) -> 写 pred[work], resolved_dv
main:   pred_worker_take(w, sys)                  // 非阻塞；把 resolved_dv 写回 sys->plan
        pred_worker_flush(w)                      // 燃烧前等待解析结果
```

契约：**worker 绝不读 `sys` 的可变部分；主线程绝不读 `pred[work]`**。三缓冲是 `pred[3]`（`predworker.h:41-48`），渲染用的 `pred[game]` 与计算用的 `pred[work]` 永不同槽。这个设计是可靠的，但实现依赖手工拷贝；`System` 的 `work/eph/em/anchor` 指针在快照中必须置空/单独处理（`predworker.c`）。

### 4.4 UI 线程 ↔ 主线程的 `UIState`

300 行结构体（`ui.h:80-300`）里一半是 telemetry（主→UI），一半是请求（UI→主）。所有字段在 `st->mutex` 下访问，`version` 由 UI 线程递增以触发重绘。这是**最脆弱的边界**：

- 字段只增不减（历史遗留），没有 schema/版本；
- 动态数组（`node_times/node_dv_mag/node_anomalous`）在主线程 `realloc`，UI 线程读取，靠锁 + `node_cap` 维持；
- 面板窗口 6 个、固定尺寸、独立软件渲染器（`ui.cpp:76-114`），窗口位置/可见性由主线程 `ui_sync_panel_windows` 驱动，删除/关闭事件又要回流；
- `ui.h` 同时被 `render.c` 包含（HUD 依赖 `UIState` 的字段）。

---

## 5. 可剪开的边界（给重构的输入）

按“依赖数 × 变更频率 × 测试可覆盖性”排序，建议的切割顺序：

| 优先级 | 边界 | 现状 | 目标 |
|---|---|---|---|
| P0 | `core` 去 SDL | `hotkey.h` 拉 SDL 进 config/physics 使用者 | 自有 keycode enum；SDL 映射放 shell |
| P0 | `main.c` 的“会话控制器” | 4262 行 `main()` 内联 | `Session` 状态机 + 每屏一个 screen 模块 + 可测试的 `Command` 层 |
| P1 | `UIState` mirror | 300 行双向共享结构 + 手写锁 | 每帧单向 snapshot（主→UI）+ 命令队列（UI→主） |
| P1 | 物理/世界模型拆分 | `physics.h` 上帝头 + `System` 混合职责 | `WorldState` / `Integrator` / `Simulation` 三层 |
| P2 | 存档/配置 schema | 手写 cJSON × 2 套键名 | 单一 schema（serde/JSON Schema），读写共用 |
| P2 | 渲染数据契约 | `render.h` 依赖 `UIState`/`Prediction`/`System` | `FrameInput` 只读视图（世界快照 + 帧参数） |
| P3 | PRAAR/VFS | 自研归档 + XOR + LZMA | 保留读兼容，写入换 zstd/显式容器 |
| P3 | i18n/热键 | 自研 `T()` + SDL_Keycode | Fluent/gettext + 自有 action 表 |

## 6. 数据流总图（会话级）

```mermaid
sequenceDiagram
  participant Shell as main (GL 线程)
  participant Core as physics/prediction
  participant Worker as predworker
  participant UI as ui.cpp (UI 线程)
  participant Disk as config/data/saves
  Disk->>Shell: config JSON + SPK 内核 + res00/res01
  Shell->>Core: config_load -> System
  Shell->>Worker: 启动 + 首次 prediction（同步）
  loop 每帧
    UI->>Shell: UIState 请求（warp/节点/优化/帧）
    Shell->>Core: system_update_attitude + system_integrate
    Shell->>Worker: 需要时 request(快照)
    Worker->>Core: prediction_compute(快照)
    Core-->>Worker: trails + resolve_dv
    Worker-->>Shell: take() -> resolved_dv / 新预测
    Shell->>UI: 写 UIState telemetry
    Shell->>Shell: render_frame
  end
  Shell->>Disk: save_write (PRAAR: state JSON + hist)
  Disk->>Shell: save_read -> gravity_models_attach
```

## 7. 结论（给 09/10 的输入）

1. **依赖是有向无环的**，切割不需要先解环；但 `main.c` 是唯一的“汇”，必须先拆。
2. **所有权是清晰的**，这是隐藏资产；重写应保留“主线程独占 + 快照/结果”的模式，而不是改成共享可变状态。
3. **三处真正的坏味道**：`main()` 内联一切（4262 行）、`UIState` 双向共享协议、`System` 混合职责 + `physics.h` 上帝头。
4. **跨线程只靠 `volatile` 的两处 cancel 与 UIState 手写锁**是并发风险的集中点；建议用语言级通道/原子量替代（Rust 的 `mpsc`/`AtomicBool` 或 C11 atomics）。
5. **物理内核本身的接口面不大**（`system_*` 20 余个函数），可以被 C ABI 包住而不暴露 `System` 的内部指针；这是“保留 C 核心 + 重写外围”的前提。
