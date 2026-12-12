# 12 · 重置版计划（v2 / Reset Plan）

> 状态：**已确认，作为 v2 重构的权威计划**。2026-12-09 由项目所有者确认。
> 取代关系：本文取代 `09-modernization-plan.md` 中的“渐进式改造”方向（09 保留为历史备选）；`00–11` 是**旧实现的事实分析**，继续作为参考，但其“保留旧壳/旧格式”的建议不再适用。
> 输入决策：2026-12-09 的四项确认（物理核心、窗口栈、存档历史、功能范围）+ 用户给定原则（删除旧包袱、纯文本、Rust+现代 C/C++、egui、glow、Fluent、单船、Win+Linux、物理正确与高效优先、无向后兼容）。
> 记录方式：所有长期决策同步写入 [`13-decisions-log.md`](13-decisions-log.md)；本文的里程碑状态也由该日志持续更新。

---

## 0. 决策摘要（一页）

| ID | 决策 | 结论 |
|---|---|---|
| D001 | 物理核心 | **C11 内核 + Rust 外壳**。复用已验证的 DOPRI5/力模型，重写为无 SDL/无 IO 的纯 C 内核，经 C ABI 被 Rust 调用 |
| D002 | 窗口/输入/UI | **彻底移除 SDL**：winit + glutin + glow + egui（egui_glow），单窗口、单线程 UI |
| D003 | 配置/存档 | **纯文本**：JSON 配置/状态、JSONL 历史、Fluent `.ftl`；存档 = 明文 zip（deflate/zlib），**无加密、无 XOR、无 LZMA** |
| D004 | 船 | **只做单船**；删除多船/多计划/多 ShipState 逻辑 |
| D005 | 战役 | **删除 campaign/challenge/progress**（未选入 v1） |
| D006 | 回退 | **删除星历回退**：内核缺失/超时 = 启动或运行时报错，不再降级为数值积分 |
| D007 | 构建 | **Cargo workspace**（`cc` crate 编译 C 内核；`cargo xtask` 做资源/打包）；不引入 CMake（除非未来加 C++） |
| D008 | i18n | **Fluent**（`fluent-bundle`/`fluent-templates`），语言文件名用 BCP-47（`en-US.ftl`、`ru-RU.ftl`） |
| D009 | 历史持久化 | **保留完整飞行历史**：每个存档点一个明文 `history.jsonl`，放进存档 zip（deflate 压缩，内容可读） |
| D010 | 开发设施 | 产品二进制**不含** `--test-*`/e2e 脚本；测试/基准改 `cargo test` / Criterion；e2e 作为 CI 外部程序 |
| D011 | 旧开关 | 删除 `PRINCIPIA_*` 环境变量、dev/release 双构建、几乎所有 CLI 开关、`settings.json` 之外的隐式回退 |
| D012 | 兼容性 | **不保证向后兼容**：旧 PRAAR 存档/旧 `.lang`/旧 CLI 全部不读；数据格式允许破坏式升级 |
| D013 | 渲染 | 保留 **GL 3.3 Core + glow**；CPU 侧 f64→f32 相机空间变换（与旧实现同思路），后续再考虑 GPU 变换 |
| D014 | 文档约定 | **长期决策/计划只落盘 `docs/`**；聊天上下文不作为长期记忆；每次会话结束前更新决策日志与里程碑状态 |

---

## 1. 目标、非目标、原则

### 目标

1. **物理优先**：正确性（能量/事件/星历精度可验证）与效率（单线程年度积分、预测延迟预算）高于代码风格。
2. **单船、单世界（每进程一个活动世界）**：状态小、克隆便宜、预测/存档/测试都简化。
3. **纯文本数据**：配置、存档状态、历史、语言、着色器全部是可直接阅读/编辑的文本；只有纹理/SPK 这类外部资产是二进制。
4. **跨平台**：Windows 10/11 + Linux（X11/Wayland），同一套 Rust 代码；CI 双平台。
5. **可测试**：物理内核有黄金轨迹 + 精度/性能门禁；UI/数据层有单元/集成测试；不再把测试脚本编进游戏。
6. **删除旧包袱**：PRAAR/XOR/LZMA、VFS 归档、SDL、ImGui、cJSON、6 窗口、多船、战役、回退分支、环境变量、dev/release 分裂——全部删除或重写。
7. **构建现代**：`cargo build/test/run/bench` 一条命令；C 内核由 `build.rs` 自动编译；CI 矩阵。

### 非目标（v2 首版不做）

- 联机、多船、多世界并行、地形、着陆、音频。
- 战役/关卡/评分/进度（D005）。
- 机动优化器（planopt）延后 v2.1；**AUTO BURN 在 M5.7 实现**。
- 旧存档/旧配置/旧语言文件兼容（D012）。
- macOS/移动端/Web（代码尽量不阻碍，但不在验收内）。
- 纹理/星历数据的分发方案（见 §12 风险）。

### 原则

1. **先基线后删除**：M0 用旧 C 实现录制黄金轨迹/存档/截图，之后才允许删旧代码。
2. **C 内核只做数值**：无文件、无字符串、无分配（step 内）、无回调嵌套；所有 I/O 在 Rust。
3. **Rust 层无 `unsafe`**（除 `core-sys` 的 FFI 薄层），错误用 `Result`，状态用 `enum`。
4. **数据即文本**：能用 JSON/JSONL/FTL 表达的，不引入自定义二进制。
5. **失败要响**：缺数据/配置错误 = 明确错误信息 + 退出/错误对话框；不静默降级。
6. **性能可回归**：CI 有基准门禁；性能回退 >20% 视为失败。

---

## 2. 删除清单（旧包袱）

| 类别 | 删除 | 替代 | 理由 |
|---|---|---|---|
| 容器/加密 | `pack.{c,h}`（PRAAR）、`histenc.{c,h}`、VFS 归档、LZMA/XOR/CRC、`res00/res01`、`mkpak`/`mktex` | 明文 JSON/JSONL + zip（deflate）；开发期松散文件 | 纯文本要求；无发布、无需混淆；PRAAR 无迁移路径 |
| UI | `ui.cpp`/`ui.h`（6 窗口 + UI 线程 + 软件渲染器）、ImGui  vendored + backends | egui 单窗口（egui_glow） | 单线程 UI 更简单、跨平台一致 |
| 游戏壳 | `main.c` 6,452 行、`--test-*`/e2e 脚本、dev/release `#if`、`PRINCIPIA_*` 环境变量、大部分 CLI 开关 | Rust `app` crate + 屏幕/控制器模块；`cargo test`/Criterion | 不可测、不可维护；测试设施不应进产品 |
| 渲染 | `render/*.c`、`gl.c` 的自绘 HUD 文字/`tex.c` 的 DDS 上传逻辑（重写） | Rust `render` crate（glow）+ egui 画 HUD | 保留 GL 3.3 思路，但换语言/单窗口 |
| 物理 | 多船 `n_ships/active_ship`、多计划 `PLAN_MAX_PLANS`、`has_state/anchor/rewind`、星历回退/`demote_uncovered`、`prediction_burn_line`/`plan_resolve_all`/`system_execute_maneuver` 等死 API、固定 `[64]` 数组 | 单船 C11 内核（§4） | 单船后状态仅 6+3 个 double；无回退可删掉大量分支 |
| 数据/配置 | cJSON（vendored）、旧 `fuel`/`mass_now` 双 schema、legacy flat/split bodies 兼容、`lang.c`/`T()`、`hotkey.c` 的 SDL keycode | serde JSON、Fluent、自有 `Key` enum | 单一 schema、单一来源 |
| 平台 | `platform.c`（mmap/shm/temp/spawn/restart）、F9 `_spawnl` 重启 | Rust `std::fs` + `memmap2`；F9 = 进程内重载 | 减少不可移植分支；无提权/临时目录 hack |
| 玩法 | campaign/challenge/progress（D005）、机动优化器（v2.1 再议） | — | 未选入 v1；代码量大、耦合重 |
| 构建 | `Makefile`、`Makefile.win`、`run_tests.bat` | Cargo workspace + xtask + CI | 现代构建；C 由 `cc` 编译 |
| 资产约定 | `res01.dat`/`textures/` 打包约定、`principia_ui.ini` | `assets/*.dds` 直接加载；无 ini | 简化 |

**保留（不要误删）**：

- `data/*.bsp`（10 个 SPK 内核，3.35 GiB）与 `assets/*.dds`——它们是外部数据资产，不是“旧代码”。
- `test/*.c` 的**行为规范**（断言/场景/期望）——迁移到 Rust 测试，不保留 C 测试框架。
- 物理公式与系数（DOPRI5、球谐递归、大气/加热、事件二分、节点居中燃烧）——它们是资产，重写成干净 C。
- README 中的玩法规格（作为需求清单，不作为实现约束）。
- `config/*.json`、`lang/*`、`shaders/*` 的**数据内容**（迁移到新 schema/格式，不保留旧打包）。

---

## 3. 目标架构

### 3.1 Cargo workspace

```
D:\Principia
├─ Cargo.toml                 # [workspace] members = crates/*
├─ rust-toolchain.toml
├─ crates/
│  ├─ core-sys/               # C11 内核 + FFI（build.rs: cc；include/core.h；src/lib.rs 薄封装）
│  ├─ core/                   # 安全 Rust 包装：World/Sim/Ephemeris 描述、错误、克隆
│  ├─ ephem/                  # SPK/DAF 解析（memmap2）→ 段描述（供 C 求值）
│  ├─ astro/                  # 纯数学：vec3、Kepler、参考系、Lagrange、Ap/Pe/AN/DN
│  ├─ sim/                    # 编排：世界装载、预测 worker、机动/燃烧、trail、单船状态
│  ├─ data/                   # serde：scenario/bodies/settings；zip 存档；Fluent i18n
│  ├─ render/                 # glow：GL 3.3 管线、shader、DDS、球体 impostor、轨迹、大气
│  ├─ ui/                     # egui：屏幕、面板、HUD overlay、控件
│  ├─ app/                    # bin：winit/glutin 事件循环、状态机、控制器、CLI
│  └─ xtask/                  # bin：打包/校验/生成（cargo xtask）
├─ c/                         # C11 内核源码（被 core-sys 编译）
│  ├─ include/principia_core.h
│  └─ src/{world,ephem_eval,gravity,atmo,integrator,api}.c
├─ config/                    # 明文 JSON
├─ lang/                      # *.ftl
├─ shaders/                   # *.glsl（明文，运行时加载）
├─ assets/                    # DDS（二进制资产，gitignore/制品库）
├─ data/                      # SPK（二进制资产，gitignore/制品库）
├─ tests/                     # Rust 集成测试、黄金轨迹、基准数据
└─ docs/
```

### 3.2 crate 职责

| crate | 职责 | 关键依赖 | 备注 |
|---|---|---|---|
| `core-sys` | `extern "C"` 绑定、`build.rs` 编译 C11、`unsafe` 唯一允许处 | `cc` | C 侧无 IO/字符串/分配 |
| `core` | 安全 API：`World`/`Sim`/`Snapshot`，`Result`，生命周期绑定 mmap | `core-sys`, `thiserror` | `Sim` 可 `Clone`（单船，仅 6+3 double） |
| `ephem` | DAF/SPK 头部/摘要/TOC 解析，段→(NAIF, center, 时间范围, 求值参数) | `memmap2`, `thiserror` | 不做求值（热路径在 C） |
| `astro` | 轨道根数、参考系变换、Lagrange、Ap/Pe/AN/DN | 纯 Rust，无 GL | 可单测 |
| `sim` | 装载世界、调用 C、预测线程、机动/燃烧控制器、trail 采样 | `core`,`ephem`,`astro` | 单船 |
| `data` | 配置/设置/存档/历史/语言 | `serde`,`serde_json`,`zip`,`fluent-bundle` | 明文 |
| `render` | GL 上下文之外的渲染资源与绘制（context 由 app 持有） | `glow`,`bytemuck`,`ddsfile`? | GL 3.3 |
| `ui` | egui 屏幕/面板/HUD painter | `egui`,`egui_glow` | 主线程 |
| `app` | 窗口/事件/输入/状态机/CLI | `winit`,`glutin`,`glutin-winit`,`glow`,`egui-winit` | 唯一 bin |
| `xtask` | `package`、`validate`、`gen`、`bench-report` | `clap`,`zip` | 开发工具 |

### 3.3 运行时线程（从 4 条减到 2 条）

```
主线程：winit 事件 → app 状态机 → sim.step() → render(3D) → egui(UI/HUD) → swap
预测线程（1 条）：收到 Snapshot → Sim::clone → 积分 → Prediction（trails/impact/dv）→ channel
```

- **没有 UI 线程**：egui 与 winit 同线程，直接读 app 状态；不再有 `UIState` 共享协议。
- **没有优化器线程**：优化器删除（v2.1 再议）。
- **无共享可变状态**：预测线程拿 `Snapshot`（单船，复制成本极低），结果通过 `crossbeam-channel`/`ArcSwap` 回到主线程；取消用 `AtomicBool` + 生成号。
- **F9/切标题**：进程内重建 `Sim`（无 `_spawnl` 重启）。

### 3.4 FFI 边界规则

1. C 侧只有不透明句柄 + 纯数据结构；**不回调 Rust**（trail 采样除外，见 §4.2）。
2. 字符串只在 `create/load` 时以 UTF-8 传入；热路径只有索引与 double。
3. Rust 侧 `catch_unwind` 包住所有跨边界调用；C 侧不吞错误，返回 `pc_status`。
4. `errno`/`perror` 不用；错误码 + 固定长度消息缓冲。
5. C 内核编译为静态库，`-fvisibility=hidden`；只导出 `pc_*` 符号。
6. 内存所有权：Rust 持有 `Arc<Ephemeris>`（mmap），C `World` 只保存裸指针 + 长度；`World` 生命周期内 mmap 不释放（类型系统保证）。

---

## 4. C11 物理内核设计

### 4.1 范围（只做数值）

```
c/src/
  world.c        # 世界/天体/球谐/大气表、参数校验
  ephem_eval.c   # DAF Chebyshev 求值（type 2/3，BIG-IEEE 字节序）、center 链求和
  gravity.c      # 点质量 + 球谐（归一化 Legendre 递归、30R/距离截断）
  atmo.c         # 指数大气阻力、加热平衡、温度状态
  integrator.c   # DOPRI5 自适应步、事件求根、trail 回调
  api.c          # pc_* 导出、错误映射
```

约 **2,500–3,200 行 C**（旧 `physics.c` 中与单船/无回退无关的部分删除后）。

### 4.2 API 草案（详见附录 A）

```c
typedef struct pc_world pc_world;
typedef struct pc_sim   pc_sim;

pc_world *pc_world_create(const pc_world_desc *d, pc_error *err);
void      pc_world_destroy(pc_world *w);

pc_sim   *pc_sim_create(const pc_world *w, pc_error *err);
pc_sim   *pc_sim_clone(const pc_sim *s);
void      pc_sim_destroy(pc_sim *s);

void      pc_sim_set_state(pc_sim *s, const pc_ship_state *st);
void      pc_sim_get_state(const pc_sim *s, pc_ship_state *out);
void      pc_sim_set_thrust(pc_sim *s, const double dir[3], double accel);
void      pc_sim_set_trail_sink(pc_sim *s, pc_trail_fn fn, void *user);

pc_status pc_sim_step(pc_sim *s, double t_to,
                      pc_event *events, int max_events, int *n_events,
                      pc_error *err);
```

- `pc_ship_state`：`t`、`pos[3]`、`vel[3]`、`skin_temp`、`dv_used`、`throttle`、`burn flags`。
- `pc_event`：`{type: IMPACT|OVERHEAT|BURN_END, t, body, pos[3]}`。
- `pc_world_desc`：天体数组（gm、radius、大气、球谐表、`ephem_recipe` 索引）+ 星历段数组 + integrator 配置。
- **单船**：状态向量固定 6 个 double；`derivs` 只有一个接收体，循环 33 个源，无多船数组、无 per-ship 循环。
- **无回退/无重绕**：`anchor`、`has_state`、`demote_uncovered`、`system_warp` 的向后分支全部删除。

### 4.3 事件与精度

- **事件求根**：对 `altitude(t) − radius` 与 `T(t) − T_max` 构造事件函数，在步内用 **Brent/二分 + Hermite 插值**求根；事件时刻误差目标 **< 0.1 s**，撞击位置误差 **< 10 m**。
- **能量/角动量监控**（debug/test only）：每 N 步计算二体能量并记录；超阈值时在测试中失败（不改变生产行为）。
- **步长**：保留 `h_max` + 局部 `0.02T` 上限 + 1 天上限；单船后 `h_max_local_live` 的“找 ship”逻辑简化为直接以 ship 为接收体。
- **可选 IAS15**：v2.1 评估（见 §15），v1 固定 DP5 + 严格测试。

### 4.4 精度/性能验收（v2 目标）

> 注：以下“目标”来自 M0 机器上的旧实现测量。M1 实测见 §10 与 `docs/13` D017：当前机器比 M0 慢约 1.57×（同机旧内核 1 年 LEO 6.03 s vs 新 5.2–6.0 s），因此性能按**同机 v1 归一化**验收；精度目标未变。

| 指标 | 目标 | 测试 |
|---|---|---|
| 星历求值 vs 内核 | < 1e-3 m（应接近 double 精度） | 对比 `de440s` 抽样点/旧 `test_spk` 检查点 |
| LEO 1 年相对能量漂移 | **< 5e-4**（旧实现 2.16e-4） | 2 体/带 J2 场景，`h_max=100` |
| LEO 1 年位置漂移 | < 2 km | 同一场景对照解析/高精度参考 |
| 撞击/过热事件时刻 | < 0.1 s；位置 < 10 m | 预设坠落/再入场景 |
| 计划燃烧 Δv 误差 | < 0.1 % 或 < 0.5 m/s | 居中燃烧测试 |
| 1 年 live 积分（单线程） | **< 5 s**（旧 3.9–7.4 s） | Criterion / CI bench |
| 90 天预测 | **< 1.5 s** | 同上 |
| 360 天预测缓存 | **< 6 s** | 同上 |
| 单帧渲染（1280×800，~1M trail 点） | < 16.6 ms（目标 GPU） | 手动/CI 截图基准 |
| 启动装载（页面缓存命中） | < 3 s | 手动 |

### 4.5 C 编码约束

- C11，**MSVC 2019+ 可编译的子集**（无 VLA、无 `_Generic`、无嵌套函数；避免依赖 GCC 扩展），以便 Windows CI 用 MSVC。
- 热路径无 `malloc`/`free`/`printf`/`errno`；所有缓冲在 `create` 时分配。
- 所有数组动态或 `assert(count <= cap)`；删除 64 硬上限。
- 浮点：`double`，`-O2`，**禁用 `-ffast-math`**；不用 FMA 假设（结果可复现）。
- 单元测试：Rust 集成测试 + 黄金轨迹；C 内部函数通过 `pc_*` 可观察行为验证。

---

## 5. 星历（SPK/DAF）

- Rust `ephem`：
  - `memmap2` 只读映射（**不再原地翻转大端**，避免 COW/大内存）。
  - 解析 DAF 头（`DAF/SPK`、record size、summary 格式）、SSB/center 链、type 2/3、时间范围。
  - 多内核按配置顺序，**每个天体在装载时解析出唯一求值配方**（段 + center 链），并校验时间覆盖包含场景 epoch。
  - 输出 `Vec<SegmentDesc>`：文件数据偏移、记录大小、系数数量、`t0/t1`、center 索引。
- C `ephem_eval.c`：
  - Chebyshev/Clenshaw 求值（BIG-IEEE 字节序按需转换），单位 km→m。
  - center 链求和（recipe 在 Rust 预计算，C 只按索引累加）。
  - 按 step 缓存位置/速度；RK stage 只刷新“对 ship 加速度有显著贡献”的源（保留旧实现的两级优化，但简化成单接收体阈值）。
- **无回退**：缺内核/超时 = `ephem` 装载错误（列出缺失 body/时间），游戏拒绝启动；运行中越界 = `pc_status` 错误，UI 报错并停止推进。
- 内核身份：装载时记录文件 SHA256/大小/mtime，写入存档 manifest；载入存档时校验不一致则明确报错（不静默）。

---

## 6. 数据格式（纯文本）

### 6.1 配置/设置（JSON）

| 文件 | 内容 | 写入方 |
|---|---|---|
| `config/scenario.json` | G、epoch、kernels 列表、integrator 参数、view 默认、单船定义 | 开发者/工具 |
| `config/bodies.json` | 33 天体：name/parent/naif/gm/radius/大气/球谐/颜色 | 工具生成/手改 |
| `config/settings.json` | 窗口、相机默认、UI 默认、语言、热键（action→键名） | 游戏（外部可改） |
| `lang/*.ftl` | Fluent 消息 | 翻译 |
| `shaders/*.glsl` | GLSL 源码 | 开发者 |

规则：
- serde `deny_unknown_fields`（配置写错立刻报错；设置文件可 `serde(default)` 宽松）。
- 每个文件带 `"format_version": 2`；版本不匹配 = 明确错误（不做迁移，D012）。
- 路径解析：`--data-dir`（默认 exe 所在目录；开发时为仓库根）。**不再有 cwd/归档/磁盘多层回退**。

### 6.2 存档（明文 zip）

一个世界 = `saves/<world-id>.pwz`（ZIP，deflate，无加密）：

```
manifest.json                       # format_version, world_id, name, created, app_version,
                                    # kernel_fingerprints[], config_hash
savepoints/<slot>/state.json        # sim_time、ship 状态、plan、dv_used、camera、frame、语言无关
savepoints/<slot>/history.jsonl     # 每行 [t, x, y, z]（f64），按时间升序
```

- `state.json` **不存天体状态**：非 ship 天体全部来自星历，装载时按 `sim_time` 重新求值（D006 的直接收益）。
- `history.jsonl` 保留完整历史（D009）；zip deflate 压缩后体积约为旧 `.hist` 的 2–4 倍，可接受；加载时流式解析。
- 存档列表：只读 zip 中央目录 + `manifest.json`；改名/删除 = 重写/删除 zip（先写临时文件再 rename，原子性保留）。
- `latest` 自动存档：创建世界时、切标题/退出时写入。
- 无 CRC 自研、无 XOR、无 LZMA；zip 自带 CRC32。

### 6.3 发布包（可选，未来）

- 开发期：松散文件，直接运行。
- 发布期：`cargo xtask package` 生成 zip（deflate）：`principia` + `config/` + `lang/` + `shaders/` + 可选 `assets/`。
- SPK 内核（3.35 GiB）**不放进发布包**：单独下载/安装脚本 + SHA256 manifest（见 §12 风险）。
- **不加密、不混淆**；如果未来需要“防手滑”，只做 zip + manifest 校验，不做二进制加密。

---

## 7. 窗口、渲染、UI

### 7.1 窗口/上下文

- `winit` 事件循环 + `glutin` 创建 **GL 3.3 Core** 上下文（Windows WGL / Linux GLX/EGL），`glow` 调用 GL。
- `egui-winit` 接输入，`egui_glow` 渲染 UI；3D 由 `render` crate 用同一 GL 上下文绘制。
- 单窗口、单线程；高 DPI 由 winit/egui 处理。
- 移除：6 个无边框窗口、X11 透明/置顶、软件渲染器、UI 线程、`ui.ini`。

### 7.2 3D 管线（保留视觉目标）

- 相机：轨道相机；每帧 CPU 计算 f64 视图基，把世界坐标转到 **相机空间 f32**（与旧实现同思路，避免 1e11 量级的 f32 精度问题）。
- 球体 impostor：billboard + 解析求交片元着色器；按投影椭圆精确尺寸。
- 轨迹：线带/线段 + 深度测试；动态 VBO；按窗口滑动；抽稀策略保留（Douglas–Peucker 在 Rust）。
- 大气环、太阳 glow、土星环、对数深度缓冲、深度遮挡：全部保留（shader 从旧实现迁移并清理）。
- 文字：**全部交给 egui**（HUD/标签/菜单）；删除自绘 TTF 文字管线。
- 纹理：`assets/*.dds`（DXT1/DXT5）直接用 `glCompressedTexImage2D` 上传；Rust 侧写小 DDS 头解析（或 `ddsfile` crate）；删除 `res01` 打包。
- 截图：`--screenshot <path>`（dev CLI）走 `glReadPixels` → PNG（`png` crate），用于 CI 视觉回归。

### 7.3 UI（egui）

- 屏幕：`Title`、`WorldMenu`、`WorldSaves`、`Launch`、`Settings`、`Flight`。
- 面板（docking/浮动）：Firing（节点/Δv/时间/AUTO BURN 预留）、Frame、Orbit、Warp、A.S.S.、设置/热键。
- HUD：egui painter 绘制屏幕空间文本/条/标记；3D 锚点由 Rust 投影后交给 egui。
- 状态：`App` 持有全部状态；egui 帧内只读 + 产生 `Action` 枚举（`WarpUp`、`InsertNode`、`SaveSlot`…），由 `App` 在帧末统一执行。**没有 `UIState` 双向共享**。
- 字体：egui 默认拉丁 + 捆绑 `DejaVuSans.ttf`（覆盖 Cyrillic）；Fluent 语言包可扩展。
- 主题/样式：`egui::Style` 统一，删除旧 ImGui 自绘控件（`NumWidget` 等逻辑迁为 egui 控件）。

---

## 8. 单船简化（D004）

### 8.1 删除的多船逻辑

- `System.n_ships` / `active_ship` / `ships[]` / 按船扫描的所有循环。
- `FlightPlans`（4 个 plan）→ 单 `FlightPlan`；`plan_set_copy_into`、`plan_selected_sh` 等。
- 预测/优化/燃烧/存档中的 per-ship 维度。
- `BODY_SHIP` 仍保留为唯一 ship 体（索引固定），但不再有“多船顺序”语义。

### 8.2 新状态模型

```rust
struct ShipState {
    t: f64,
    pos: [f64; 3], vel: [f64; 3],
    skin_temp: f64,
    dv_used: f64,
    throttle: f64,
    burning: BurnKind,     // None | Manual | Scheduled { dir, target_dv, end_t }
}
struct Plan { nodes: Vec<Node>, focus: Option<usize> }  // nodes 可增长
```

- 预测 = `Sim::clone()`（6 个 double + 小 plan），无深拷贝树。
- 存档只序列化 ship + time + plan + camera + frame；天体状态由星历重建。
- 参考系/Ap-Pe/轨道分析在 `astro` 中按需计算（不再依赖旧 `frame.c` 的全局状态）。

---

## 9. 构建、CI、工具

### 9.1 构建

- `cargo build --release`：`core-sys/build.rs` 用 `cc` 编译 C11（`-O2 -std=c11 -Wall -Wextra`；MSVC 对应 `/O2`）。
- `cargo run`：开发运行（默认 `--data-dir .`）。
- `cargo test`：Rust 单元/集成测试（含 C 内核）。
- `cargo bench`：Criterion（物理/预测/渲染 CPU 部分）。
- `cargo xtask package`：生成 zip；`cargo xtask validate`：配置/内核/资产校验；`cargo xtask gen`：生成 `bodies.json` 等（Python 生成器迁为 Rust 子命令或保留脚本）。
- 不再有 CMake/Make；C 编译由 `cc` 管理（满足“可选现代构建系统”）。

### 9.2 CI（GitHub Actions）

| 任务 | Linux | Windows |
|---|---|---|
| fmt/clippy | ✅ | ✅ |
| `cargo test`（物理/数据/astro） | ✅ | ✅ |
| C 内核测试 | ✅ | ✅ |
| release 构建 | ✅ | ✅ |
| 渲染冒烟/截图 | `xvfb-run` + Mesa llvmpipe（或 EGL surfaceless） | 编译通过；渲染手动 |
| `cargo bench` 门禁 | ✅（相对基线 >20% 失败） | 可选 |
| `cargo xtask package` | ✅ | ✅ |

依赖（Linux）：`libgl1-mesa-dev libx11-dev libwayland-dev libxkbcommon-dev libegl1-mesa-dev xvfb`（winit/glutin 需要）；不再需要 SDL/liblzma/X11 应用层。

### 9.3 CLI（最小）

```
principia [--data-dir DIR] [--config FILE] [--screenshot PNG] [--selftest]
```

- `--selftest`：headless 物理/星历/存档自检（CI 用），不进入产品菜单。
- 删除：`--test-*`、`--save`、`--load`、`--track/--zoom/--pitch/--yaw/--dist`、`PRINCIPIA_*` 全部。
- 开发期调试开关用 **配置文件**（`config/settings.json` 的 `debug` 节）而非环境变量；仅保留 `RUST_LOG` 这类标准日志变量。

---

## 10. 里程碑（M0–M7）

> 估算：1 名熟悉该代码库的工程师；人周。每阶段有明确退出标准，未达标不进入下一阶段。

### M0 · 基线与工位（1–2 周）✅ 完成（2026-12-09）

- 用旧 C 实现录制**黄金轨迹**（不同轨道/机动/再入/参考系）、存档样例、截图（`tests/golden/`，明文 CSV/JSON）。
- 打 tag `legacy-final`；旧 `src/` 只读参考。
- 建立 Cargo workspace 骨架、CI（fmt/clippy/test/build）、决策日志模板。
- 记录当前基准数字（旧实现 1 年 ≈ 3.85 s、90 天预测 ≈ 1.0 s 等）。
- **退出**：CI 可跑空 workspace + 黄金数据入库；旧树 tag 存在。

**M0 实际产物**：
- `git tag legacy-final`（指向 `e2f167b`，v1 代码与 `e336ed7` 相同）。
- `tests/golden/`：6 个场景（2 个轨道、1 个节点燃烧、2 个再入、1 个日心）、参考系变换、2 个存档往返、2 个预测轨迹、2 张截图、旧测试套件输出；共 ~0.42 MB 明文；生成器 `gen/golden_gen.c` + `gen/build_and_run.sh` 保留（仅 legacy 可构建，M7 删除）。
- Cargo workspace：10 个 crate 骨架（`core-sys/core/ephem/astro/sim/data/render/ui/app/xtask`），`cargo fmt/clippy/test/build` 本地通过（Linux/Windows CI 配置就绪）。
- 详细记录见 [`13-decisions-log.md`](13-decisions-log.md) §3 与 [`tests/golden/README.md`](../tests/golden/README.md)。

### M1 · C11 内核（3–4 周）✅ 完成（2026-12-11）

- 抽出 `ephem_eval/gravity/atmo/integrator/world/api`；单船；无回退；动态数组；事件求根。
- Rust `core-sys`/`core` 包装 + 集成测试；黄金轨迹对比（相对误差 <1e-9，事件 <1e-3 s）。
- 精度/性能达标（§4.4）。
- **退出**：`cargo test -p core` 全绿；黄金对比通过；基准达标。

**M1 实际产物**：
- `c/include/principia_core.h` + `c/src/{world,ephem_eval,gravity,atmo,integrator,api}.c`（+ unity.c），约 1.6k 行 C11；单船、无 I/O/字符串/SDL、无星历回退。
- `crates/core-sys`（手写 `#[repr(C)]` ABI + safe handles，唯一 `unsafe` crate）、`crates/core`（`World`/`Sim`）、`crates/ephem`（DAF/SPK 解析 + mmap；5 个测试）。
- `crates/sim/tests/golden_m1.rs`（M1 时在 `crates/core/tests`，M2 随 v2 loader 迁移）：6 场景全部通过；02/06 逐位一致，01/03 在 200 m/0.23 m/s 内（自适应步长序列的舍入敏感性），04 落点在地表、05 过热时刻与 v1 完全一致；1 年 LEO 能量漂移 1.62e-4。
- 性能（release，同机 v1 归一化）：1 年 LEO 5.2–6.0 s（v1 同机 6.03 s）、90 天预测 1.37–1.46 s、1 年日心 0.009 s。
- **偏差与验收口径**：见 D017（事件容差、v1 事件插值缺陷）与 D018（ephem 提前、手写 FFI、mmap unsafe 例外、unity TU）。§4.4 的“<5 s / <1.5 s”是 M0 机器上的目标；当前机器慢约 1.57×，按同机 v1 归一化为持平。

### M2 · 星历 + 数据层（2–3 周）✅ 完成（2026-12-11）

- `ephem` 解析 10 个内核；C 求值与旧 `test_spk` 检查点一致；多内核/center 链/大端。
- `data`：scenario/bodies/settings serde；zip 存档 + JSONL 历史读写；Fluent 加载/回退 en-US。
- `xtask validate`：配置/内核/资产/语言校验。
- **退出**：装载真实太阳系、存档往返、历史往返、`test_real` 等价测试通过。

**M2 实际产物**：
- v2 schema + 生成器：`config/v2/{scenario,bodies,settings}.json` 由 `cargo xtask gen-config` 从旧配置生成；`lang/{en-US,ru-RU}.ftl` 由 `i18n-import` 生成（290/180 key，ru 缺省回退 en-US）。
- `principia-data`：serde 模型/校验、外部 settings、ZIP+JSONL 存档（原子写、slot 校验、版本检查）、Fluent；11 个单测 + 2 个存档集成测试。
- `xtask validate`：33 体/10 内核/1271 段覆盖、设置、语言 key 对账全部通过。
- `principia-sim`：`load()` + `LoadedScenario::into_simulation()` + `Simulation`（step/clone/thrust）；缺内核/覆盖不足报错（D006）。
- 测试迁移：黄金 6 场景改用 v2 loader（结果不变），新增真实太阳系 33/33 天体 J2000 逐位一致；`crates/sim/tests/{golden_m1,real_system,m2_baseline}.rs`。
- 基准（release）：装载 0.001 s、1 天步进 0.011 s、10k 历史存档 51 KB（写 8 ms/读 2 ms）、golden 存档 781 点 29 KB、100k 点 1.22 MB。
- 偏差/决策：D019（`config/v2` 迁移布局、serde_json `float_roundtrip`）、D020（存档 ZIP 结构）。

### M3 · 窗口/UI 骨架（3 周）✅ 完成（2026-12-11）

- winit + glutin + glow + egui 单窗口；Title/WorldMenu/WorldSaves/Launch/Settings 屏幕。
- 设置：语言切换（Fluent）、热键重绑定（自有 key 名）、持久化。
- 世界管理 UI：列表/改名/删除/保存点选择（不依赖 sim 也能跑通）。
- **退出**：无 sim 也能启动到各屏幕；设置往返；截图基准。

**M3 实际产物**：
- `principia-ui`：纯 `UiModel`（导航、设置草稿、世界/存档列表、重绑定状态）+ `Command` + egui 屏幕（Title/NewWorld/LoadWorld/Saves/Settings/InGame）；6 个模型/无头绘制测试。
- `principia-app`：winit 0.30 + glutin 0.32 + glow 0.16 + egui 0.31 单窗口外壳；GL 3.3 context；egui 绘制；`--screenshot/--frames/--screen/--language` 截图/冒烟模式；设置 Save 持久化到 `config/v2/settings.json`；语言切换即时重载 Fluent；热键捕获（winit 逻辑键）。
- 数据层：世界 `rename_world`/`delete_world`/`world_summary` + 测试；Fluent 新增 44 个 M3 key（en/ru）。
- 截图基准：`tests/golden/screenshots/m3_{title,new,load,settings,settings_ru,ingame}.png`（真实 GL 帧，2560×1600 @2× DPI）。
- 基准：release 启动 + 5 帧 + PNG 捕获 **0.21–0.24 s**（本机，Windows GL）。
- 偏差：M3 计划中的 WorldMenu 合并进 LoadWorld；存档点重命名/删除留 M6；设置不做退出自动保存（Save 按钮显式保存）。见 D021。

### M4 · 3D 渲染 + HUD（4 周）✅ 完成（2026-12-11）

- 球体 impostor、轨迹、大气环、土星环、对数深度、相机（轨道/缩放/跟随）。
- HUD：速度/Δv/高度/温度/Ap-Pe 标记/节点标记；egui overlay。
- 截图回归（与 M0 基准图对比允许的视觉差异）。
- **退出**：视觉目标达成；60 fps @1280×800（目标 GPU）。

**M4 实际产物**：
- `principia-astro`：轨道要素、TNB/Frenet、HCI/ECI/ECEF/MCI/MEO/SEL1–5、拉格朗日；27 测试；`frames.csv` 16 行 bit-exact。
- `principia-render`：glow GL 3.3 impostor 球/恒星/大气/土星环（程序化）/对数深度/轨迹/标记；30 测试 + 真实 GL smoke。
- app：InGame 3D 画布 + 透明 egui HUD；相机轨道/缩放/跟随；真实天体/大气/轨迹；帧切换。
- 截图基准 `tests/golden/screenshots/m4_ingame.png`；实测 600 帧 release（含启动/90 天预测）4.75 s ≈ 126 fps。
- 偏差：无 DDS 纹理、Ap/Pe 画布标记未画（HUD 文本有）、截图回归手动（D023/D024）。

### M5 · 飞行 + 预测 + 节点（4–5 周）✅ 完成（2026-12-11）

- 单船飞行循环：warp 档位/过渡、warp-to、节点插入/编辑/删除、居中燃烧、预测 worker、轨迹缓存滑窗。
- 参考系/轨道分析/Ap-Pe/AN-DN 面板；A.S.S. 推力矢量（M5.7）。
- 手动油门 + RCS 平移（M5.7；无姿态动力学）。
- **退出**：从发射到 LEO 机动端到端可用；预测/实机一致（容差内）；黄金场景回归。

**M5 实际产物**：
- `sim::flight`：计划节点增删改/排序/选中、实时精确 TNB、居中有限燃烧、warp-to、手动油门；`sim::prediction`：coast/plan、节点标记、落点、后台 worker（90 天 600 s 采样）。
- UI：飞行计划面板、warp/pause、油门/跟随、HUD（时间/速度/高度/温度/Δv/Ap/Pe/AN/DN/预测/落点）。
- 测试：M5 一致性 6 个（coast/plan 终点 ≤232 m vs live、燃烧 515 m、TNB 精确、worker、90 天有界）；app auto-warp 燃烧；M1 黄金 6/6；frames 16 行 exact。
- 偏差：起点为 LEO（无地面发射段）；RCS/A.S.S. 未接物理；warp 无平滑过渡；预测整段非滑窗；D022/D024。

### M5.5 · 游戏内 UI/HUD 与真 Principia 1:1（新增；设计完成 2026-12-11）

- **权威**：以真 Principia KSP 模组（`6fbcaa9`）为准；KSP 专属外壳抽象为 v2 等价物。完整设计见 [18-ui-hud-principia-parity.md](18-ui-hud-principia-parity.md)。
- **范围**：MainWindow、FlightPlanner（多计划 A–J、plan length、每计划 max steps/tolerance、状态语法、rebase/duplicate、upcoming/ongoing、warp-to）、BurnEditor（frame/actuator/Cartesian↔Spherical TNB/time base/±nodal revolution/optimize）、OrbitAnalyser（intervals/periods/nodal precession/graphs/recurrence/ground track/warnings/final trajectory）、ReferenceFrameSelector（树/pin/focus/target frame/plottable interval）、地图/HUD 轨迹样式与 markers（apsis/node/impact/approach、maneuver trihedron、declutter、caption）、DifferentialSlider/排版/单位/i18n。A.S.S. 推力矢量/RCS/burn overlay 是 v2 扩展，见 M5.7 与 docs/20/21；**不做 navball**。
- **子阶段**：a 窗口框架+Main；b FlightPlan/BurnEditor；c OrbitAnalyser；d FrameSelector；e 地图/HUD markers；f 排版/本地化/交互打磨。
- **实现顺序**：数据/玩法（M5.7）先打通，再统一接入 1:1 窗口；Main/Frame 可在 M5.6 后并行。
- **退出**：窗口/控件/文案/单位/交互按验收清单与截图对齐真 Principia；KSP 专属项有明确 v2 等价物；端到端（新建计划→编辑→warp→执行→分析→切帧→存档恢复）通过；保留 v2 差异化（warp-to、A.S.S.、AUTO BURN、HUD 遥测）但置于 extension 区。

### M5.6 · 实时轨迹/预测管线（新增；**核心完成 2026-12-12**）

- **目标**：同时解决 (a) 任意 frame/缩放/长度下轨迹线平滑、(b) 加速/点火期间预测更新不卡顿、不跳变。设计以 [22-realtime-trajectory-pipeline.md](22-realtime-trajectory-pipeline.md) 为准，[19](19-trail-smoothness.md) 为早期分析。
- **已实现**：屏幕空间自适应 Catmull-Rom 细分（12 px 段长 / 0.35 px 弦高）、12° 自适应预测采样、单槽 worker（新请求覆盖旧请求）、旧预测复用/裁剪、4 ms warp 帧预算 + backlog、CLI `--camera-dist/--warp-index`；详见 docs/22 §13。
- **剩余 polish**：带速度 Hermite（严格误差界）、计划增量重算、独立 sim 线程、点火短 horizon live 预测、持久 VBO。
- **退出（核心）**：粗轨道 12 点/圈屏幕段 ≤18 px；最高 warp 600 帧 ~86 fps 无 >1 帧 hitch；M4/M5 回归/黄金通过。

### M5.7 · 飞行模型、A.S.S. 与玩法循环（新增；核心完成 2026-12-12）

- **目标**：实现 [20 玩法循环](20-gameplay-loop.md) + [21 A.S.S./推力/点火](21-ass-attitude-flight.md)：节点编辑→warp→A.S.S. 选推力方向→实时有限点火→真实轨道变化→继续规划；支持盲点火、AUTO BURN、手动油门/RCS；**无姿态动力学、无 navball**。
- **飞行模型**：**无姿态动力学**；C 内核 6-DOF 平移；A.S.S. 只选推力矢量（瞬时切换，点火中也可）；推力沿当前 A.S.S. 方向；恒定质量/无限燃料（v2.0）；有限燃烧居中、点火/关机、节流律；主引擎/RCS 互斥模式，RCS 六向平移（当前坐标系，非船体姿态）；A.S.S. 面板 + burn overlay + HUD 快捷条；**不做 navball**。
- **已实现（核心，2026-12-12）**：`sim::steering`（目标/主引擎/RCS 轴）、`Flight.auto_execute=false`、app 手动/AUTO BURN、A.S.S. 浮动面板、Execute node、键盘控制；测试/clippy 通过。
- **剩余**：M5.5 其余窗口、A.S.S. TARGET/ADVANCED UI、控制状态存档；AUTO BURN 精度/有限燃料 v2.1。

### M6 · 存档/世界管理/打包（2–3 周）☐

- 世界多存档点、改名/删除、`latest` 自动存档、F5/F9（进程内重载）。
- 历史 zip 往返（大历史压测）；损坏/版本不匹配错误路径。
- `cargo xtask package`；Win/Linux release zip；文档更新。
- **退出**：全功能 e2e（Rust 集成测试 + 手动）；CI 绿；发布包可运行。

### M7 · 删除旧代码/收尾（1 周）☐

- 删除旧 `src/`、Makefile、旧文档中已失效的命令；更新 `docs/00`（从“旧实现分析”改为“v2 现状”）。
- tag `v2.0`；CHANGELOG；LICENSE/第三方清单。
- **退出**：仓库只含 v2；`cargo build/test/run` 从干净 clone 可用（数据另备）。

**总估算：18–25 人周**（不含 v2.1 的优化器/IAS15/有限燃料）。**新增工作**：M5.5 UI/HUD 1:1（3–4 周）、M5.6 实时轨迹/预测管线（2–3 周）、M5.7 飞行模型/A.S.S./玩法循环（2–3 周），插入 M5 与 M6 之间；总计约 **25–35 人周**。

---

## 11. 测试与验收体系

1. **物理**：Rust 集成测试调用 C 内核；黄金轨迹（位置/速度/能量/事件时刻）；收敛阶测试（步长减半误差 ~2^5）；事件精度；球谐/大气/燃烧专项。
2. **星历**：与 `de440s` 抽样点、旧 `test_spk` 检查点对比；10 内核覆盖；大端/多段/center 链。
3. **数据**：serde schema 往返；zip 存档读写；历史大文件（10 万点）压测；损坏/版本/缺失字段错误路径；Fluent key 完整性。
4. **UI**：屏幕状态机单元测试（无 GL）；egui 快照测试（可选）；热键映射。**M5.5**：真 Principia 逐窗口控件/文案/单位验收清单 + 截图。**M5.6**：屏幕空间弦高/段长/多缩放/多 frame 几何回归；异步预测/高 warp/点火无帧 hitch；计划增量重算。**M5.7**：A.S.S. 目标矢量/瞬时切换/主引擎-RCS 互斥/6 向 RCS/节点执行/手动/盲点火/存档中燃烧。
5. **渲染**：截图回归（Linux `xvfb` + llvmpipe）；不追求跨 GPU 像素级一致，用结构相似/人工抽检。
6. **基准**：Criterion + `critcmp` 基线；PR 门禁 >20% 回退失败。
7. **CI**：Linux/Windows 矩阵；`cargo fmt/clippy -D warnings/test/build`；发布包构建。
8. **验收**：§4.4 指标 + 手动清单（Win/Linux 各跑 30 分钟真实飞行 + 存档/读档 + 语言切换）。

---

## 12. 风险与缓解

| # | 风险 | 概率 | 影响 | 缓解 |
|---|---|---|---|---|
| R1 | C/Rust FFI 生命周期错误（mmap 释放后 C 仍用） | 中 | 高 | `World` 持有 `Arc<Ephemeris>`；`Sim` 借 `World` 生命周期；Miri/ASan CI |
| R2 | C11 在 MSVC 上兼容性 | 中 | 中 | 编码子集约束；Windows CI 用 MSVC 验证；必要时 `clang-cl` |
| R3 | egui + glow + 自绘 3D 的 GL 状态冲突 | 中 | 中 | 渲染阶段显式 save/restore GL 状态；先做最小 triangle 冒烟 |
| R4 | 星历/DAF 重写出错 | 中 | 高 | 复用旧 `test_spk` 检查点 + `de440s` 抽样；先只支持用到的 type 2/3 |
| R5 | 完整历史 JSONL 过大 | 中 | 中 | deflate；压测 10 万点；必要时改为可选“压缩历史/关闭历史” |
| R6 | 删除回退后，数据缺失导致“不能玩” | 高 | 中 | 明确错误信息 + `xtask validate`；数据用 manifest/安装脚本 |
| R7 | 单船简化遗漏旧行为（预测/燃烧/参考系） | 中 | 中 | 黄金轨迹 + 场景清单逐项验收 |
| R8 | 范围蔓延（AUTO BURN/优化器/战役） | 中 | 高 | AUTO BURN 归 M5.7；优化器/战役明确 v2.1/删除 |
| R9 | 纹理/内核数据许可与分发 | 中 | 高 | 资产清单（来源/许可/SHA256）；内核单独下载 |
| R10 | Linux 渲染 CI 无 GPU | 高 | 低 | llvmpipe + 截图回归；性能基准仅在本地/专用 runner |

---

## 13. 旧 → 新功能映射

| 旧功能 | v2 处理 | 里程碑 |
|---|---|---|
| 沙箱飞行、单船 | 保留，单船模型 | M5 |
| 机动节点 / 计划 | 保留（单 plan，可增长） | M5 |
| 预测（长缓存/滑窗/worker） | 保留（Rust 编排 + C 内核） | M5 |
| 时间 warp 档位 / warp-to | 保留 | M5 |
| 主引擎 / A.S.S. 推力矢量 / RCS 平移 | **M5.7 核心**（无姿态动力学） | M5.7 |
| AUTO BURN | **M5.7 核心** | M5.7 |
| 机动优化器（planopt） | **删除**（v2.1 再议） | — |
| 战役/关卡/评分/进度 | **删除** | — |
| 世界管理（多世界/多存档点/改名/删除） | 保留（zip 存档） | M3/M6 |
| 完整飞行历史 | 保留为 `history.jsonl`（zip 内） | M2/M6 |
| 参考系（HCI/xCI/xCO/xCxF/Lagrange） | 保留（Rust `astro`） | M4/M5 |
| 轨道分析 / Ap-Pe / AN-DN 标记 | 保留 | M4/M5 |
| HUD / 大气环 / 球体 / 轨迹视觉 | 保留（egui + glow） | M4 |
| 设置：语言 + 热键 | 保留（Fluent + 自有 Key） | M3 |
| 开发测试/基准 | `cargo test`/`cargo bench`/`xtask` | M0–M2 |
| `--test-*` e2e / 环境变量 / dev-release 分裂 | 删除 | M0 |
| 多船 / 多 plan / 回退积分 / PRAAR / SDL / ImGui | 删除 | M1–M3 |

---

## 14. 文档与长期记忆约定

1. **计划/决策写进 `docs/`**：不依赖聊天上下文；每次会话结束前更新 [`13-decisions-log.md`](13-decisions-log.md) 的决策条目与里程碑状态。
2. **文档分层**：
   - `00–11`：旧实现的事实分析（冻结，不再维护，除勘误）；
   - `12`：v2 权威计划（本文）；
   - `13`：决策日志（append-only）+ 当前状态；
   - 未来：各 crate 的 `README.md` + `docs/` 设计文档（按需）。
3. **决策变更**：新增条目（不删旧条目），写清“取代 Dxxx”；影响计划的，同步改本文对应章节。
4. **每次里程碑**：更新 §10 复选框状态、基准数字、未决问题。

---

## 15. 未决/延后项（明确记录，避免遗忘）

| 项 | 结论 | 触发条件 |
|---|---|---|
| IAS15/更高精度积分器 | v2.1 评估 | 出现 >10 年任务或米级精度需求 |
| AUTO BURN | **M5.7 核心**（D028） | v2 核心飞行稳定后 |
| 机动优化器 | v2.1 | 有明确玩法需求 |
| RCS | **M5.7 核心**：六向平移微调，不做姿态 | M5.7 |
| 发布包是否含纹理 | 倾向含（PNG/DDS 资产 zip） | 资产许可确认后 |
| SPK 内核分发 | 单独下载 + SHA256 manifest | 发布前 |
| 音频/联机/多船 | 不做 | — |

---

## 附录 A · C API 草案（`c/include/principia_core.h`）

```c
#ifndef PRINCIPIA_CORE_H
#define PRINCIPIA_CORE_H
#include <stdint.h>

typedef struct pc_world pc_world;
typedef struct pc_sim   pc_sim;

typedef enum { PC_OK = 0, PC_ERR_ARG, PC_ERR_EPHEM, PC_ERR_STATE, PC_ERR_NOMEM } pc_status;

typedef struct { pc_status code; char msg[256]; } pc_error;

typedef enum { PC_BODY_PLANET, PC_BODY_STAR, PC_BODY_SHIP } pc_body_type;

typedef struct {
    int32_t id;            /* stable body index */
    pc_body_type type;
    double  gm;            /* m^3/s^2 */
    double  radius;        /* m */
    double  atmo_density;  /* kg/m^3 (0 = airless) */
    double  atmo_scale_h;  /* m */
    int32_t parent;        /* body index, -1 for root */
    int32_t harm;          /* gravity-model index, -1 none */
    int32_t ephem;         /* ephem recipe index, -1 none */
} pc_body;

typedef struct {
    double t;              /* sim seconds */
    double pos[3], vel[3]; /* m, m/s (HCI) */
    double skin_temp;      /* K */
    double dv_used;        /* m/s */
} pc_ship_state;

typedef enum { PC_EV_IMPACT, PC_EV_OVERHEAT, PC_EV_BURN_END } pc_event_type;
typedef struct { pc_event_type type; double t; int32_t body; double pos[3]; } pc_event;

typedef void (*pc_trail_fn)(void *user, double t, const double pos[3]);

/* world desc: bodies[], harm models[], ephem recipes[], integrator cfg */
const pc_world *pc_world_create(const pc_world_desc *d, pc_error *err);
void            pc_world_destroy(const pc_world *w);

pc_sim   *pc_sim_create(const pc_world *w, pc_error *err);
pc_sim   *pc_sim_clone(const pc_sim *s);
void      pc_sim_destroy(pc_sim *s);
void      pc_sim_set_state(pc_sim *s, const pc_ship_state *st);
void      pc_sim_get_state(const pc_sim *s, pc_ship_state *out);
void      pc_sim_set_thrust(pc_sim *s, const double dir[3], double accel);
void      pc_sim_set_trail_sink(pc_sim *s, pc_trail_fn fn, void *user);
pc_status pc_sim_step(pc_sim *s, double t_to, pc_event *ev, int cap,
                      int *n_ev, pc_error *err);
double    pc_sim_time(const pc_sim *s);
#endif
```

> 详细结构（球谐表、ephem 段、recipe）在实现 M1 时定稿并写入 `c/include/principia_core.h`；Rust 侧用 `bindgen` 或手写 `extern`。

## 附录 B · 里程碑状态（每次会话更新）

| 里程碑 | 状态 | 备注 |
|---|---|---|
| M0 基线/工位 | ✅ 完成 2026-12-09 | 黄金数据 0.42 MB、tag `legacy-final`、workspace + CI |
| M1 C11 内核 | ✅ 完成 2026-12-11 | 单船内核 + FFI + ephem/core 包装；黄金 6/6；能量 1.62e-4；同机性能与 v1 持平 |
| M2 星历/数据 | ✅ 完成 2026-12-11 | v2 schema + ZIP 存档 + Fluent + `xtask gen-config/i18n-import/validate` + `sim` 装载；黄金 6/6、真实太阳系 33/33 |
| M3 窗口/UI | ✅ 完成 2026-12-11 | winit/glutin/glow/egui 外壳 + 6 屏幕 + 设置/热键/语言 + 世界管理；真实 GL 截图基准 |
| M4 渲染/HUD | ✅ 完成 2026-12-11 | astro 参考系（frames 16 行 exact）、glow 渲染器、HUD、真实 GL 截图；~168 fps |
| M5 飞行/预测 | ✅ 完成 2026-12-11 | 计划节点/居中燃烧/warp-to/预测 worker/HUD；预测↔live ≤515 m；M1 黄金仍通过 |
| M5.5 UI/HUD 1:1 | ◐ 核心窗口完成 2026-12-12 | Main/Flight plan/A.S.S./Orbit analysis/Frame 浮动窗口；剩余 graphs/marker 详情/持久化 |
| M5.6 实时轨迹管线 | ◐ **核心完成 2026-12-12** | 屏幕自适应 Catmull-Rom、12° 采样、单槽 worker、4 ms warp 预算；剩余见 docs/22 §13 |
| M5.7 A.S.S./玩法 | ◐ 核心完成 2026-12-12 | A.S.S. 推力矢量、主引擎/RCS、AUTO BURN、Execute node、A.S.S. 面板；剩余见 docs/21 §9 |
| M6 存档/打包 | ☐ | |
| M7 旧代码删除 | ☐ | |

## 附录 C · 第一步（M0 的具体任务）— ✅ 已完成

1. `git tag legacy-final`；在 `tests/golden/` 生成并提交：5 个场景 ×（初始状态、采样轨迹 CSV、事件时刻）、2 个存档样例、2 张截图。
   → 实际做了 6 个场景 + 参考系 + 预测 + 旧测试输出，见 `tests/golden/README.md`。
2. 建立 `Cargo.toml` workspace + 空 crate；`cargo fmt/clippy/test` 通过；GitHub Actions 骨架。→ 已完成。
3. 把本文 §0 的 D001–D014 抄入 `13-decisions-log.md`。→ 已完成（D001–D016）。
4. 用旧 C 二进制生成基准数字写入 `13`。→ 已完成。
