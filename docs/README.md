# Principia 逆向理解与现代化文档集

> 一次性补齐的“项目记忆”：构建、依赖、数据格式、物理内核、外围子系统、耦合关系、代码健康度、现代化路线与核心积分器决策。
> 依据：源码逐行阅读 + include/符号图 + 8 个 headless 测试实跑 + 自建基准（Windows 10 / MSYS2 UCRT64 / GCC 16.2）。**未修改任何源码**。

> **当前方向（2026-12-09 起）**：项目已确认切换为**重置版 v2** —— **C11 物理内核 + Rust 外壳**、移除 SDL/ImGui/PRAAR、纯文本配置/存档（明文 zip）、winit+glutin+glow+egui、Fluent、只做单船。权威计划见 [12-reset-plan.md](12-reset-plan.md)，决策记录见 [13-decisions-log.md](13-decisions-log.md)。
> **当前进度（2026-12-12）**：**M0–M5 已完成**；**M5.6 实时轨迹/预测管线核心已实现**；**M5.5/M5.7 设计完成**；下一步 **M5.7 A.S.S./玩法**，随后 **M5.5 UI/HUD 1:1**，再 M6/M7。验收报告：[14 M1](14-m1-report.md)、[15 M2](15-m2-report.md)、[16 M3](16-m3-report.md)、[17 M4/M5](17-m4-m5-report.md)；设计：[18 UI](18-ui-hud-principia-parity.md)、[19 平滑](19-trail-smoothness.md)、[20 玩法](20-gameplay-loop.md)、[21 A.S.S.](21-ass-attitude-flight.md)、[22 实时管线](22-realtime-trajectory-pipeline.md)。
> `00–11` 是**旧实现的事实分析**（继续作为参考）；其中 `09` 的“渐进式改造”方向已被 `12` 取代。

---

## 一页结论（TL;DR）

1. **这是什么**：C99 + SDL2 + OpenGL 3.3 的 n-body 太空飞行游戏，真实太阳系（JPL SPK）+ 自适应 Dormand–Prince RK45，时间冻结/加速、无限预测、机动节点、战役、PRAAR 存档。详见 [00-overview.md](00-overview.md)。
2. **健康度**：核心数值代码是**资产**（2,300 行、0 warning、120+ 断言、1 年 LEO 积分约 4 s）；外壳与数据层是**负债**（`main.c` 6,452 行、`main()` 4,261 行 = 66%，`UIState` 300 行双向共享，6 个软件渲染窗口）。详见 [08-code-health.md](08-code-health.md)。
3. **核心积分器**：**保留 C**（升 C11、去 SDL、明确 ABI、修 64 体/OOM/NaN/事件精度），不因语言重写。实测 LEO 1 年能量漂移 2.16e-4（`h_max=100`）；现有测试的 5e-16 来自 1 AU“轨道”，代表性弱。详见 [10-integrator-decision.md](10-integrator-decision.md)。
4. **重置版 v2（已确认）**：C11 内核 + Rust 外壳；删除 SDL/ImGui/PRAAR/多船/战役/星历回退/环境变量；配置与存档纯文本（存档 = 明文 zip），i18n 用 Fluent；窗口用 winit+glutin+glow+egui。计划 M0–M7，插入 M5.5（UI 1:1）/M5.6（实时轨迹管线）/M5.7（A.S.S./玩法），约 25–35 人周。详见 [12-reset-plan.md](12-reset-plan.md) 与 [13-decisions-log.md](13-decisions-log.md)。
5. **最该先做的**：M0 用旧 C 实现录黄金轨迹 → 建 Cargo workspace + CI → 抽取单船 C11 内核。删除旧代码前必须先有基线。
6. **构建现状**：本机从“只有 git”安装 MSYS2 UCRT64 后，**8/8 headless 测试全过、完整游戏可在原生 Windows 编译链接**（strip 后 1.29 MiB）；GL 3.3 e2e 因 headless 无 EGL 未跑。详见 [11-environment-and-verification.md](11-environment-and-verification.md)。

---

## 文档导航

| # | 文档 | 内容 | 适合谁 |
|---|---|---|---|
| 00 | [项目总览](00-overview.md) | 是什么、数字画像、模块地图、运行时架构、12 条不变量、Top 10 问题 | 所有人（先读） |
| 01 | [构建系统](01-build-system.md) | Linux/Windows 构建、对象/链接拓扑、dev/release、资源打包、可复现性 | 构建/发布 |
| 02 | [依赖与测试](02-dependencies-tests.md) | 第三方/系统/数据依赖、测试地图、覆盖缺口、复现命令 | 新环境/CI |
| 03 | [数据与资源格式](03-data-formats.md) | 配置 JSON、PRAAR 字节布局、SPK/DAF、存档/历史、DDS、语言表、兼容风险 | 数据/存档 |
| 04 | [模拟核心](04-core-physics.md) | 数据模型、DOPRI5、力模型、事件、预测、worker、优化器、数值质量 | 物理/数值 |
| 05 | [核心服务](05-core-services.md) | config/spk/save/pack/vfs/platform/frame/apsides/orbit/trail/camera/challenge/lang/hotkey + tools | 核心维护 |
| 06 | [主循环/渲染/UI](06-main-render-ui.md) | `main.c` 解剖、帧循环、warp/burn 状态机、GL/HUD、ImGui 6 窗口、harness | 壳层/UI |
| 07 | [耦合与数据流](07-coupling-and-dataflow.md) | include 图、所有权、4 条线程、4 条关键耦合链、可剪边界 | 架构师（重构前必读） |
| 08 | [代码健康度](08-code-health.md) | 量化指标、函数粒度、内存安全、文档漂移、覆盖地图、记分卡、优先级 | 技术负责人 |
| 09 | [现代化重构计划](09-modernization-plan.md) | 目标架构、语言选型、7 阶段路线、兼容策略、风险、工作量、验收 | 决策/规划 |
| 10 | [核心积分器决策](10-integrator-decision.md) | 分层决策、实测性能/精度、选项矩阵、C 硬化清单、Rust 重写条件 | 技术决策 |
| 11 | [本机验证记录](11-environment-and-verification.md) | 安装了什麼、命令、测试/构建/基准原始结果、未验证项、复现清单 | 复现/CI |
| 12 | [**重置版计划**](12-reset-plan.md) | **v2 权威计划**：决策摘要、删除清单、C11 内核/FFI、纯文本数据、winit+glow+egui、M0–M7、验收与风险 | 所有人（按此执行） |
| 13 | [决策日志](13-decisions-log.md) | D001–D030、未决项、当前状态、下次会话起点、文档约定 | 长期维护/接手 |
| 14 | [M1 验收报告](14-m1-report.md) | C11 内核 + FFI 的交付物、复现命令、黄金/性能实测、偏差与 M2 交接 | 阶段验收 |
| 15 | [M2 验收报告](15-m2-report.md) | v2 schema/存档/Fluent/`sim` 装载的交付物、基准、测试与 M3 交接 | 阶段验收 |
| 16 | [M3 验收报告](16-m3-report.md) | 窗口/UI 骨架、设置/热键/语言、世界管理、真实 GL 截图基准与 M4 交接 | 阶段验收 |
| 17 | [M4/M5 验收报告](17-m4-m5-report.md) | 3D 渲染/HUD、astro 参考系、飞行/预测/节点、性能与 M6 交接 | 阶段验收 |
| 18 | [游戏内 UI/HUD 真 Principia 对照](18-ui-hud-principia-parity.md) | 9 窗口/控件/文案/单位/交互、旧 vs 真 vs v2 差距、v2 1:1 目标与 M5.5 子阶段 | UI 设计依据 |
| 19 | [轨道/预测线平滑（早期分析）](19-trail-smoothness.md) | 长直线/折角根因、自适应 Hermite 方案、验收阈值；由 22 扩展 | 渲染分析 |
| 20 | [游戏玩法循环与 HUD](20-gameplay-loop.md) | PLAN→WARP→ALIGN→BURN→CUTOFF、节点编辑、盲点火、控制/时间规则、HUD 布局 | 玩法设计 |
| 21 | [A.S.S./推力/点火设计](21-ass-attitude-flight.md) | MechJeb/旧项目对照、A.S.S. 面板/目标公式、瞬时推力矢量、主引擎/RCS、有限燃烧、AUTO BURN、测试（无姿态/navball） | 飞行设计 |
| 22 | [实时轨迹/预测管线](22-realtime-trajectory-pipeline.md) | C¹ Hermite + 屏幕空间重采样 + 异步单槽 + 缓存/裁剪 + 计划增量 + warp/点火 | 渲染/架构 |

### 推荐阅读路径

- **v2 开发（现在从这里开始）**：[12](12-reset-plan.md) → [13](13-decisions-log.md) §3–§4 → [11](11-environment-and-verification.md)（环境）。
- **5 分钟**：本页 → [00](00-overview.md) §7–§8。
- **接手开发（1 天）**：[00](00-overview.md) → [11](11-environment-and-verification.md)（把环境跑起来）→ [07](07-coupling-and-dataflow.md)。
- **架构评审**：[00](00-overview.md) → [07](07-coupling-and-dataflow.md) → [08](08-code-health.md) → [09](09-modernization-plan.md) → [10](10-integrator-decision.md)。
- **碰数据/存档**：[03](03-data-formats.md) → [05](05-core-services.md)。
- **碰物理**：[04](04-core-physics.md) → [10](10-integrator-decision.md)。

---

## 文档方法与可信度

- **证据**：所有非显然结论都带 `path:line`；规模/性能为实测；无法核实的标 `待验证`。
- **统计口径**：行数/注释/判定点为脚本近似统计（误差约 ±5%）；不同工具的行数可能差 1–2 行（结尾换行）。
- **性能数字**：单线程、GCC 16.2 `-O2`、Windows 10/AMD64；3 次重复，绝对值为 3.9–7.4 s 波动，**按量级使用**。
- **本机验证边界**：headless 测试与完整 Windows 构建/链接已验证；GL 3.3 e2e、Linux `make test`、`make release`、`make pack/texpack`、Python 生成器未验证（见 [11](11-environment-and-verification.md) §8）。
- **未改动源码**：`git status` 仅 `?? docs/`；构建产物在 `build/`（gitignore），工具链在 `D:\toolchains`（仓库外）。

## 仓库速查（写文档时确认的目录事实）

```
Makefile / Makefile.win / run_tests.bat    构建与测试入口
src/core/      18 文件 9,105 行             物理、预测、星历、存档、配置、参考系、战役、i18n…
src/render/    4 文件 2,553 行             GL 3.3 视口、HUD、DDS
src/ui/        1 文件 2,558 行             6 个 ImGui 面板窗口（UI 线程 + 软件渲染器）
src/worker/    1 文件 288 行               预测线程
src/main/      1 文件 6,452 行             入口 + 8 个屏幕 + 6 套控制器 + 11 个 e2e harness
test/          8 文件 3,353 行             headless 测试（物理/星历/存档/战役/热键/轨道/参考系）
config/ lang/ shaders/                     静态数据 → res00.dat（打包后）
data/ assets/                              3.35 GiB SPK + 241 MiB DDS（gitignore，需制品库）
```

## 已知缺口 / 后续可做

1. **v2 下一步（M5.7 → M5.5 → M6）**：见 [13 决策日志](13-decisions-log.md) §4——M5.6 核心已实现（[22](22-realtime-trajectory-pipeline.md) §13）；下一步 A.S.S./玩法（[20](20-gameplay-loop.md)/[21](21-ass-attitude-flight.md)），再 UI/HUD 1:1（[18](18-ui-hud-principia-parity.md)），最后存档/打包。
2. **M3 已完成**：winit/glutin/glow/egui 外壳、6 屏幕、设置/热键/语言、世界管理；真实 GL 截图基准 `tests/golden/screenshots/m3_*.png`。
3. **M2 已完成**：v2 数据 schema、ZIP 存档 + JSONL 历史、Fluent、`xtask`、`sim` 装载；33/33 天体逐位一致。
4. **M1 已完成**：C11 单船内核 + Rust FFI；黄金 6/6、能量 1.62e-4、同机性能与 v1 持平（[14](14-m1-report.md)）。
5. **M4/M5 已完成**：3D 渲染/HUD、astro 参考系、飞行/预测/节点；真实 GL 截图、~126 fps（[17](17-m4-m5-report.md)）。
6. **M0 已完成**：tag `legacy-final`、`tests/golden/` 明文基线（0.42 MB）、Cargo workspace + CI；详见 [13](13-decisions-log.md) §3 与 [tests/golden/README.md](../tests/golden/README.md)。
7. 用真实 Linux（或 WSL2）跑一次旧实现 `make test`，验证 11 个 `--test-*` e2e 与 GL offscreen（仅旧实现分析用；v2 不保留这些 harness）。
8. 资源许可清单（DDS/字体/内核来源）与制品库校验和（当前仅 `de440s` 来源可考）——v2 发布前必须解决。
