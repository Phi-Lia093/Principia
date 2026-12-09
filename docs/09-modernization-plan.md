# 09 · 外围子系统现代化重构计划

> **⚠️ 已被取代（2026-12-09）**：项目所有者已确认采用更彻底的重置方案，权威计划见 [`12-reset-plan.md`](12-reset-plan.md)；本文保留为“渐进式改造”的历史备选与旧实现分析参考。两者的共同结论（C 核心保留、黄金基线、分层迁移）已被吸收进 D001/D007/D015。

> 范围：游戏壳（`main.c`）、UI（`ui.cpp`）、渲染（`render/gl/tex`）、数据/存档/配置、i18n、资源工具、构建与测试。
> 依据：`07-coupling-and-dataflow.md`（边界）、`08-code-health.md`（优先级）、`10-integrator-decision.md`（核心保留 C）。
> 目标：在**不破坏现有玩法与存档兼容**的前提下，把“30.8% 代码在一个文件、1 个 4,262 行函数”的结构，替换为可测试、可增量迁移、跨平台的现代架构。

---

## 1. 目标与非目标

### 目标

1. `main.c` 从 6,452 行降到“入口 + 装配”< 300 行；所有屏幕/控制器成为独立、可单测的模块。
2. UI 从“6 个独立 SDL 软件窗口 + 300 行共享 `UIState`”改为**单窗口 docking + 单向快照 + 命令队列**。
3. 数据层：单一 schema（serde/JSON Schema），存档/配置/进度统一；保留 PRAAR v1 读兼容。
4. 构建：Linux/Windows 双平台一条命令；CI（构建 + 测试 + 基准回归 + 格式/静态检查）；可复现 release。
5. 渲染：保留 GL 3.3 后端作为第一阶段，渲染接口抽象化，后续可替换 wgpu/SDL3 GPU。
6. i18n/热键：从自研 `T()`/`SDL_Keycode` 迁移到 Fluent + 自有 action 表，旧语言文件可自动转换。
7. 核心积分器保留 C（见 `10`），通过稳定 C ABI 被新外壳调用。

### 非目标（本计划不承诺）

- 不重写物理/数值内核（见 `10`）。
- 不新增玩法（联机、多船、地形、音频），除非作为独立项目。
- 不保证 Windows 原生 GL 3.3 的 headless e2e 测试；CI 的 e2e 仍以 Linux + Mesa 为主。
- 不迁移旧 `saves/*.json`（项目已明确不支持）。

---

## 2. 原则（决定所有取舍）

1. **Strangler Fig（绞杀者）**：新外壳与旧外壳可在同一 C 核心上并存，按屏幕/功能逐块替换，随时可回滚。
2. **行为冻结 + 差分验证**：迁移前录制黄金轨迹/存档/截图基线；新实现必须在容差内一致。
3. **先拆边界，再换语言**：P0/P1 先把 `main.c` 与 C 核心的边界切干净；语言迁移只发生在边界清楚之后。
4. **核心不动，外围大动**：`physics.c` 只做硬化（C11、去 SDL、修上限），不做功能重写。
5. **可测试性优先于代码美观**：每个新模块必须有 headless 测试；UI 面板逻辑与绘制分离。
6. **数据可迁移**：所有格式变更提供“读旧写新 + 迁移工具 + 回滚开关”。
7. **默认安全**：Rust 新代码禁用 `unsafe`（除 FFI 薄层），C 新代码启用 ASan/UBSan CI。

---

## 3. 目标架构

```mermaid
graph LR
  subgraph shell["principia-shell (Rust binary)"]
    APP[App/Session 状态机]
    SCR[屏幕: Title/World/Launch/Flight/Settings/Campaign]
    CTL[控制器: warp / burn / auto-burn / camera / input]
    CMD[Command/Event 通道]
    SAVEUI[存档/进度 UI]
  end
  subgraph ui["principia-ui (egui)"]
    DOCK[单窗口 docking + HUD overlay]
    PANELS[Firing/Frame/Orbit/Warp/ASS 面板]
  end
  subgraph render["principia-render"]
    RAPI[RenderBackend trait]
    GL33[GL 3.3 backend (阶段 1)]
    WGPU[wgpu backend (阶段 3)]
  end
  subgraph corelib["principia-core (C11 static lib, 保留)"]
    CORE[World/Integrator/Forces/Events]
    PRED[Prediction/Plan/Optimizer]
    SPK[SPK/Ephemeris]
    DATA[Config/Save codec]
  end
  subgraph data["principia-data (Rust)"]
    SCHEMA[serde schema + 版本/迁移]
    PACK[zstd/PRAAR 读写]
    ASSET[资源管线/确定性打包]
  end
  APP --> CMD --> CORE
  APP --> ui
  ui --> RAPI
  APP --> SCHEMA
  SCHEMA --> PACK
  CORE --> CORE
  RAPI --> GL33
  RAPI --> WGPU
  APP -->|FFI| corelib
```

物理目标形态（与 `10` 一致）：

- `principia-core`：C11，**无 SDL/无文件/无 UI**；不透明句柄 `pcore_world` / `pcore_integrator`；所有 I/O 由 Rust 侧完成（内核文件路径、JSON 文本由外层读入后传给 C）。
- FFI 薄层：`cbindgen` 生成头；`extern "C"` + `catch_unwind`（Rust 侧）；C 侧不回调 Rust（单向调用，事件用数组返回），避免重入。
- 线程：Rust 用 `std::thread` + `mpsc`/`crossbeam`；预测 worker 与优化 worker 改成“请求/结果”通道；取消用 `AtomicBool`。
- 渲染：`RenderBackend` trait（`begin_frame/submit_trail/submit_sphere/text/end`），阶段 1 用 `glow`（OpenGL 3.3）或直接保留现有 C GL 代码经 FFI；阶段 3 切 `wgpu`。
- UI：单窗口 egui docking；HUD 仍可在 3D 视口上叠加（egui painter 或保留 C HUD 一阶段）。

> 注：如果团队不想同时引入 Rust 与 egui，可用“**C++20 + SDL3 + ImGui docking**”作为备选（见 §4.1 的决策表），架构不变，只是语言不同。

---

## 4. 语言/技术选型（按子系统）

| 子系统 | 现状 | 推荐 | 备选 | 理由 |
|---|---|---|---|---|
| 数值内核/力模型 | C99 | **保留 C11** | C++17 | 见 `10`；性能与验证资产 |
| 预测/计划/优化编排 | C | **Rust** | C++20 | 状态机多、性能不敏感、类型系统收益大 |
| 游戏壳/状态机/控制器 | C（`main.c`） | **Rust** | C++20 | `enum`+`match` 表达 8 个模式与覆盖层；可单测 |
| UI 面板 | C++ ImGui 1.91（6 窗口） | **egui（Rust）** | ImGui docking（C++/Rust bindings） | 单窗口/docking/跨平台/无 C++ 依赖；可测试 |
| 3D 渲染 | C + GL 3.3 | **阶段 1 保留 GL（glow 或 C 经 FFI）；阶段 3 wgpu** | SDL3 GPU | 降低首期风险；wgpu 为 Web/未来平台 |
| 配置/存档/进度 | cJSON + 手写 | **serde + serde_json/postcard + zstd** | protobuf/flatbuffers | schema 单一、迁移容易、错误处理类型化 |
| 资源归档 | 自研 PRAAR + LZMA + XOR | **保留 PRAAR v1 读；新写 zstd 容器（PRAAR v2）** | 直接 zstd tar | 兼容旧档；去混淆层（可选签名） |
| i18n | 自研 `T()` + `.lang` | **Fluent（Rust）** | gettext | 复数/变量/占位符/工具链；可自动转换旧 key |
| 热键 | `SDL_Keycode` 直存 | **自有 `Action` enum + 物理键码映射** | winit 键码 | 去 SDL 依赖、可重绑定/可测试 |
| 资源工具 | Python + C `mkpak` | **Rust 工具 + 保留 Python 生成器** | Python 全量 | 打包/校验/确定性；生成器已有价值 |
| 构建 | Make | **Cargo workspace + CMake/Meson（C 核心）** | 纯 CMake | 平台/依赖/CI 友好 |
| 测试 | 8 个 C 测试 + 11 e2e | **cargo test（新）+ CTest（旧）+ 黄金轨迹** | 保持 Make | 分层/隔离/并行 |
| 基准 | 无 | **criterion（Rust）+ 自建 C bench** | Google Benchmark | 精度/性能回归门禁 |

### 4.1 如果只能用一种语言：Rust vs C++

| 维度 | Rust | C++20 |
|---|---|---|
| 新代码安全性 | 强（默认） | 依赖纪律 |
| 与 C 核心 FFI | 好（`extern "C"`，无异常） | 好（但异常/ABI 需约束） |
| UI 生态 | egui（纯 Rust，单窗口） | ImGui docking（成熟，但 6 窗口改 1 窗口也要重写） |
| 渲染 | wgpu/glow | GL/Vulkan 库多 |
| 团队曲线 | 中 | 中高（模板/构建） |
| 构建 | Cargo 简单 | CMake/vcpkg 复杂 |
| 结论 | **推荐**（新代码占比高、FFI 薄） | 若团队已深度 C++，可选 |

---

## 5. 分阶段路线图

每个阶段都给出：**产出 / 退出标准 / 风险 / 回滚 / 估算**。估算按 1 名熟悉代码库的工程师计（人周）。

### P0 · 基线与安全网（2–3 周）

| 产出 | 细节 |
|---|---|
| 黄金基线 | 录制 200 条轨迹（不同场景/轨道/机动/再入）、50 个存档、20 张截图哈希；存为 CI 制品 |
| CI | GitHub Actions：Linux（gcc/clang）+ Windows（MSYS2/ucrt64）构建；`make test`；`-fsanitize=address,undefined` 的 core 测试；`clang-format`/`rustfmt` |
| 可复现构建 | CMake/Meson 包装现有 Make（阶段 1 也可保留 Make）；`SOURCE_DATE_EPOCH`、版本 stamp、确定性 PRAAR salt（可配置） |
| 测试修复 | 移除 `/tmp` 硬编码 → `std::filesystem::temp_directory_path`/`env::temp_dir`；缺失存档不再段错误（错误返回） |
| 基准门禁 | 把 `bench.c` 的 A/B/C/D/E/F 纳入 CI，记录基线，回归 >20% 失败 |

**退出标准**：CI 绿；release 可复现；`make test` 在 Linux/Windows 均通过；基准有数字基线。
**风险**：CI 的 GL 3.3 e2e 在无 GPU runner 上不可用 → e2e 用 `xvfb + Mesa`/llvmpipe 或延后到 P3。

### P1 · C 核心硬化 + 去 SDL + ABI（3–4 周）

| 产出 | 细节 |
|---|---|
| 去 SDL | `hotkey.h` 删除 `<SDL2/SDL.h>`，改自有 `pcore_key` 枚举；`config.h` 不再传递 SDL；内核/测试无需 SDL |
| 拆分 `physics.h` | 拆成 `world.h`/`integrator.h`/`forces.h`/`maneuver.h`/`events.h`；`System` → `WorldState` + `Workspace` |
| 修缺陷 | 64 体动态/断言；NaN 空转；OOM 检查；事件求根；存档错误契约 |
| C ABI | `principia_core.h`：不透明句柄 + 纯数据事件/结果；`cbindgen`；ABI 版本号 |
| 测试 | 收敛阶、能量/角动量监控、事件精度、黄金轨迹差分（C 自比） |
| 构建 | `CMakeLists.txt` 产出 `libprincipia_core.a`（Linux/Windows/可选 wasm） |

**退出标准**：核心库头文件不出现 SDL/文件/printf；64/65 体测试；C 测试全过；ABI 头可被一个最小 Rust/C 程序调用。
**风险**：`System` 重构牵动 `main.c` 全部；因此本阶段只改“类型与函数签名”，`main.c` 用薄适配层保持可编译。

### P2 · 外壳拆分（先 C，后 Rust）（4–6 周）

**P2a（C，2–3 周）**：把 `main.c` 机械拆成：

```
src/app/main.c           入口/装配/主循环（<300 行）
src/app/session.c        会话生命周期、sandbox_reset/teardown（无 23 参数，改 Session 结构）
src/app/screen_title.c   主菜单/世界菜单/设置
src/app/screen_launch.c  创建世界/发射屏/战役设置
src/app/control_warp.c   warp 档位/warp-to/燃烧期钳制
src/app/control_burn.c   手动/计划/AUTO BURN/RCS 状态机
src/app/overlay.c        暂停/死亡/战役消息/结果
src/app/save_ui.c        存档/读档/世界列表/改名/删除
src/app/harness.c        --test-* 全部移出产品路径（dev-only target）
```

**退出标准**：`main.c` < 300 行；每个 screen/controller 有 headless 单测（喂事件、断言状态）；e2e 全过；截图/轨迹基线一致。

**P2b（Rust，2–3 周）**：用 Rust 重写 `app/`，通过 C ABI 调核心；保留 C 版作为 `--legacy` 一个周期。逐屏切换（title → launch → flight），每屏用截图/事件脚本对比。
**风险**：FFI 生命周期/线程；用 `Arc<CoreWorld>` + 单一所有者规避。**回滚**：feature flag 切回 C 外壳。

### P3 · UI 与渲染（4–6 周）

| 产出 | 细节 |
|---|---|
| 单窗口 UI | egui docking；6 个面板变 dock 面板；HUD overlay；`UIState` 退役 |
| 快照协议 | `UiSnapshot`（每帧由主线程构建，只读）+ `UiCommand` 队列（UI→主线程）；无锁/通道 |
| 渲染抽象 | `RenderBackend` trait；GL 3.3 后端先接；把 `emit_trail` 的每帧 3 次 malloc 改为持久缓冲；文字图集缓存 |
| wgpu（可选） | 仅在 P3 末评估；要求 60 fps@1280×800、~90 万 trail 点、GL 3.3 同等视觉 |

**退出标准**：单窗口；面板可 dock/缩放；UI 帧不阻塞主线程；截图基线一致；`ui.cpp`/`UIState` 删除。
**风险**：egui 与自绘 HUD 的融合；旧 GL 代码的 FFI 成本 → 可先保留 C HUD 一阶段。

### P4 · 数据层与工具（3–4 周）

| 产出 | 细节 |
|---|---|
| 单一 schema | Rust `serde` 定义 `Scenario/Bodies/Ship/IntegratorConfig/SaveState/Campaign/Progress/Settings`；生成 JSON Schema；读写共用 |
| 存档 v2 | 读 PRAAR v1（兼容）；写 zstd 容器 + JSON/postcard；原子写；CRC/哈希；迁移工具 `principia-migrate` |
| 资源管线 | `principia-pack`（Rust）：确定性 zstd、内容哈希、清单（manifest）、可选签名；`assets/`/`data/` 用 manifest 校验 |
| i18n | 旧 `.lang` 自动转 Fluent；`check_lang` 升级为 CI 校验（key 完整/占位符一致） |
| 工具 | `gen_*` Python 保留；新增 Rust 校验器（内核覆盖时间、NAIF id、质量/半径合理性） |

**退出标准**：v1 存档全部可读；v2 往返一致；配置/存档键名统一；CI 校验资源 manifest。
**风险**：`.hist` 的“无损”其实是浮点差分；v2 是否改整数差分需要产品决策（会破坏旧档逐位一致，但旧档仍可读）。

### P5 · 数值升级（可选，2–6 周）

- 事件求根（撞地/过热/节点）→ 精度与稳定性；
- 可选 IAS15 后端（长期精度）；
- 多船/并行预测（`rayon`，按船/按预测任务）；
- GPU 批量预测（仅当多船/多世界）。

**退出标准**：与 DP5 基线在容差内一致；性能不退化；新增数值测试。

### P6 · 收尾（1–2 周）

- 删除 C 外壳/旧 UI/旧数据层（保留一个 release 的 `--legacy`）；
- 文档重写（本 docs/ 更新为“现状 + 目标”两套）；
- 发布流程（版本号、CHANGELOG、制品、签名）。

---

## 6. 兼容与迁移策略（必须写进每个 PR 的 checklist）

1. **存档**：读 v1（PRAAR）+ 写 v2；`save_version` 门保持“拒绝未来版本”；迁移工具支持批量；旧档回归测试集。
2. **配置**：新增键可忽略、缺失键取默认（保持现有契约）；提供 `config-schema.json` 与校验 CLI；破坏性变更走 major 版本 + 迁移脚本。
3. **行为**：黄金轨迹（位置 <1e-6 相对 / 事件 <1e-3 s）、存档往返、截图哈希、i18n key 集合、热键默认值。
4. **双跑**：P2b/P3 期间 CI 同时跑 C 版与 Rust 版，对同一脚本输入比较状态；差异即失败。
5. **回滚**：每个阶段一个 feature flag（构建期或运行期）；发布分支保留上一个稳定版。

### 6.1 必须冻结的行为（迁移验收清单）

- DOPRI5 系数、`sc = atol + rtol|y|`、`h = 0.9·he·err^(−0.2)`、FSAL；
- `h_max` / `h_max_local` 的语义（含 0.02T、1 天上限）；
- 节点居中燃烧（中点对齐、开始即 `executed`、跨 chunk 幂等）；
- 预测缓存/滑动窗口/`prediction_cache_mult`；
- 8 种参考系与 L1–L5 定义；Ap/Pe/AN/DN 规则；
- 战役 trigger/action/rating 语义；
- 存档键名与 `save_version=2` 兼容；
- 语言 key 集合与英文回退；
- 默认热键表。

---

## 7. 风险登记表

| # | 风险 | 概率 | 影响 | 缓解 |
|---|---|---|---|---|
| R1 | Big-bang 迁移导致长期不可用 | 中 | 高 | Strangler + 双跑 + feature flag |
| R2 | FFI 生命周期/panic 跨边界 UB | 中 | 高 | 句柄所有权单一（Rust 持有，C 不回调）；`catch_unwind`；Miri/ASan |
| R3 | UI 重写范围失控（6 窗口→docking 的交互逻辑） | 高 | 中 | 先冻结交互脚本（e2e），逐屏迁移；HUD 可暂留 C |
| R4 | 渲染迁移视觉回归 | 中 | 中 | 截图哈希 + 人工抽检；GL 后端先保留 |
| R5 | 数值/存档兼容破坏 | 低 | 高 | 黄金基线 + 版本门 + 迁移工具 |
| R6 | 数据/纹理/内核许可不明 | 中 | 高 | P0 建立资产清单（来源/许可/哈希）；不合法资产替换 |
| R7 | wgpu/egui 在老旧 GPU/驱动上不可用 | 中 | 中 | 保留 GL 后端；检测回退 |
| R8 | 团队不熟 Rust 导致进度下滑 | 中 | 中 | 先用 C 完成 P0–P2a；Rust 只进新代码；配对/评审 |
| R9 | 性能回归（预测/渲染） | 中 | 中 | CI 基准门禁（>20% 失败） |
| R10 | 资源数据（3.35 GiB）无法从仓库重建 | 高 | 高 | 制品库 + manifest + 校验；生成器文档化 |

---

## 8. 工作量与里程碑（估算）

| 阶段 | 内容 | 人周 | 关键依赖 |
|---|---|---:|---|
| P0 | 基线/CI/修复测试 | 2–3 | — |
| P1 | C 核心硬化/去 SDL/ABI | 3–4 | P0 |
| P2a | C 外壳拆分 | 2–3 | P1 |
| P2b | Rust 外壳 | 2–3 | P2a + ABI |
| P3 | UI + 渲染抽象 | 4–6 | P2 |
| P4 | 数据/存档/工具 | 3–4 | P1/P2 |
| P5 | 数值升级（可选） | 2–6 | P1 |
| P6 | 收尾/删除旧代码 | 1–2 | P2–P4 |
| **合计** | 到“现代外壳 + 现代数据层” | **17–24 人周** | 不含 P5 |

**最小可行第一步（建议立刻做）**：P0 + P1 的“去 SDL + 64/OOM/错误契约修复 + CI”。它不改变任何用户可见行为，却能让后续所有工作在一个安全网里进行。

---

## 9. 验收标准（Definition of Done）

1. 构建：Linux / Windows 单命令成功；CI 绿；release 可复现（同 commit 同产物哈希）。
2. 测试：8 个旧 C 测试 + 新单元/集成测试全过；黄金轨迹/截图/存档回归通过；ASan/UBSan 干净。
3. 结构：`main.c` < 300 行；无 4,000 行函数；`physics.h` 拆分；`UIState` 删除；core 不依赖 SDL/文件。
4. 兼容：v1 存档可读、v2 往返一致；配置/语言/热键兼容；行为冻结清单全部通过。
5. 性能：1 年 LEO live 积分 ≤ 基线 ×1.2；90 天预测 ≤ 2 s；渲染 60 fps@1280×800（同基线 GPU）。
6. 运维：资源 manifest 校验；版本号/CHANGELOG；崩溃/日志有最小可诊断信息。

---

## 10. 与其它文档的关系

- 现状与证据：`01`（构建）、`02`（依赖/测试）、`03`（格式）、`04`（物理）、`05`（服务）、`06`（壳/渲染/UI）、`07`（耦合）、`08`（健康度）。
- 核心决策：`10`（积分器保留 C 的理由与重写条件）。
- 本机验证：`11`（环境、构建命令、实测结果）。
