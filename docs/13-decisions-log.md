# 13 · 决策日志与当前状态（长期记忆）

> 用途：**本项目所有长期有效的决策都记录在这里**，不依赖聊天上下文。聊天/会话上下文会丢失，`docs/` 不会。
> 规则：**只追加，不删除**。变更决策 = 新增一条并注明“取代 Dxxx”；同时同步修改受影响的计划文档（当前是 [`12-reset-plan.md`](12-reset-plan.md)）。
> 起始：2026-12-09。维护者：接手者（含 AI agent）。

---

## 0. 工作约定（长期）

1. **先落盘，再执行**：任何跨会话有效的计划、决策、格式、验收标准，先写入 `docs/`；聊天里只做讨论。
2. **每次会话结束前**：更新本文件 §3 的“当前状态”和 §4 的“下一步”；新增/变更决策按 §1 模板追加。
3. **计划文档单一权威**：v2 的权威计划是 `12-reset-plan.md`；`00–11` 是旧实现分析（冻结，只勘误）。
4. **决策必须可追溯**：每条写清 背景/决策/后果/状态；不确定的写进 §2“未决/延后”，不要留在脑子里。
5. **代码改动前先看本文件**：避免与既有决策冲突；冲突时先更新决策再改代码。

---

## 1. 决策记录（ADR 风格）

### D001 · 物理核心：C11 内核 + Rust 外壳

- **日期**：2026-12-09
- **状态**：✅ 已采纳（项目所有者确认）
- **背景**：旧 `physics.c`（2,300 行）经过 120+ 断言验证，1 年 LEO 积分约 4 s；用 Rust 全量重写需要差分 oracle 与 3–4 人月验证，风险高。
- **决策**：保留并重写为 **无 SDL/无 IO/无字符串的 C11 单船内核**（DP5、球谐、大气、事件），经 C ABI 被 Rust 调用；Rust 负责编排/UI/IO。`core-sys` 是唯一允许 `unsafe` 的 crate。
- **后果**：物理精度/性能最有保障；需要 FFI + `cc` 构建 + MSVC C11 子集约束；星历求值仍在 C 热路径（Rust 解析 DAF、C 求值）。
- **替代方案（记录）**：Rust 全量重写 / Rust 编排 + C 最小内核 / C++20——均被否，理由见 `10-integrator-decision.md` 与 12 §0。

### D002 · 窗口/输入/UI：移除 SDL，winit + glutin + glow + egui

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **背景**：旧实现 = SDL2 主窗口 + 6 个独立 SDL 软件渲染窗口 + ImGui + 独立 UI 线程 + 300 行共享 `UIState`；跨 Windows 还有 X11 分支与 README 漂移。
- **决策**：删除 SDL/ImGui；单窗口、单线程 UI；`winit` 事件循环、`glutin` 创建 GL 3.3 Core、`glow` 绘制 3D、`egui_glow` 绘制 UI/HUD。
- **后果**：UI 与主循环同线程，`UIState` 消失；Windows/Linux 代码一致；需处理 egui 与自绘 3D 的 GL 状态隔离。

### D003 · 配置/存档：纯文本，拒绝二进制加密

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：配置 JSON、存档状态 JSON、历史 JSONL、语言 FTL、着色器 GLSL；**存档 = 明文 zip（deflate/zlib）**，仅压缩不加密；删除 PRAAR/XOR/LZMA/CRC/`.hist` 差分编码。发布包（未来）同用 zip。
- **后果**：可读、可 diff、可手改；体积略大（历史 JSONL 经 deflate 约旧 `.hist` 的 2–4 倍）；需要 `zip` crate 与原子写。
- **例外**：纹理（DDS）与 SPK 内核是二进制**数据资产**，不属于“配置/存档”。

### D004 · 单船

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：删除多船/多 ShipState/多 plan 逻辑；一个世界一艘船、一个活动世界。保留 `BODY_SHIP` 类型但不再有 per-ship 维度。
- **后果**：C 状态向量固定 6 个 double；预测克隆/存档/测试极大简化；`sim` 层不再需要 vessel 容器。

### D005 · 战役（campaign/challenge）删除

- **日期**：2026-12-09
- **状态**：✅ 已采纳（v1 未选入功能范围）
- **决策**：删除 `challenge.c/h`、`campaign.json`、`progress.json`、关卡/触发器/评分/解锁逻辑及其 UI。
- **后果**：少约 570 行 + 一套 UI/存档；若未来要做，作为独立新功能重写，不复用旧代码。

### D006 · 删除星历回退

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：删除 `demote_uncovered`/`has_state`/“缺内核降级为数值积分”路径；内核缺失/时间越界 = 启动或运行时报错（明确列出缺什么）。
- **理由**：这是游戏，数据不全会导致体验不可信；回退分支是旧 `physics.c` 复杂度的主要来源之一。
- **后果**：C 内核可删除大量分支；发布/测试必须带齐 10 个内核（`xtask validate` 负责）。

### D007 · 构建：Cargo workspace（+ `cc`），不引入 CMake

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：仓库根 `Cargo.toml` workspace；`core-sys/build.rs` 用 `cc` crate 编译 C11；`cargo xtask` 做打包/校验/生成；CI 矩阵 Linux+Windows。CMake 仅在将来引入 C++ 时再评估。
- **后果**：`cargo build/test/run/bench` 一条链路；需保证 MSVC C11 兼容；shader/资产由 xtask 处理。

### D008 · i18n：Fluent

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：`fluent-bundle`/`fluent-templates`；`lang/en-US.ftl`、`lang/ru-RU.ftl`（BCP-47）；缺 key 回退 en-US 并 warn；`cargo xtask validate` 校验 key 完整性。
- **后果**：替换自研 `T()`/`lang.c`；现有 `en_us.lang`/`ru_ru.lang` 迁移为 FTL（一次性脚本）。

### D009 · 存档保留完整飞行历史（明文 JSONL，zip 内）

- **日期**：2026-12-09
- **状态**：✅ 已采纳（项目所有者选择）
- **决策**：每个存档点包含 `state.json` + `history.jsonl`（每行 `[t,x,y,z]`）；完整无界历史；zip deflate；加载流式解析。
- **后果**：保留旧功能；长任务存档可能较大（压测 10 万点）；后续可加“历史压缩/关闭历史”选项，但默认保留。

### D010 · 开发/测试设施移出产品二进制

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：删除 `--test-*`、脚本注入、benchmark 环境变量、dev/release `#if` 分裂；测试 = `cargo test` + `cargo bench` + `--selftest`（headless 自检）；e2e 作为 CI 外部程序。
- **后果**：产品二进制干净；测试可并行/隔离；不再有 `g_test_*` 全局态。

### D011 · 删除旧开关与隐式回退

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：删除全部 `PRINCIPIA_*` 环境变量、大部分 CLI 开关（仅保留 `--data-dir/--config/--screenshot/--selftest`）、cwd/归档/磁盘多层资源回退、旧配置兼容分支、F9 进程重启（改进程内重载）。
- **后果**：行为更可预测；错误更直接（缺文件就报错）；文档/README 需重写。

### D012 · 不保证向后兼容

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：旧 PRAAR 存档、旧 `.lang`、旧 CLI、旧 `res*.dat` 一律不读；数据格式允许破坏式升级（带 `format_version`，不匹配即报错）。
- **后果**：删除全部迁移代码；发布前无历史包袱。

### D013 · 渲染：保留 GL 3.3 + glow；CPU 相机空间变换

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：GL 3.3 Core；`glow` 调用；继续 CPU f64 视图基 → 相机空间 f32（避免 1e11 m 的 f32 精度问题）；球体 impostor/轨迹/大气环/对数深度保留；文字全部 egui。
- **后果**：渲染迁移风险低（shader 可复用）；后续再评估 GPU 变换/实例化；DDS 直接上传。

### D014 · 文档优先的长期记忆

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：计划/决策/格式/验收只写入 `docs/`；本文件为权威决策日志；每次会话更新 §3/§4。
- **后果**：本文件将成为接手者的第一入口。

### D015 · v1 功能范围

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：v1 必须保留：沙箱飞行（单船）、机动节点、预测、时间 warp/warp-to、世界管理/多存档点、参考系/轨道分析/Ap-Pe/AN-DN、完整 HUD 视觉、设置（Fluent+热键）、headless 测试/基准。RCS/手动油门默认保留（低成本）；**AUTO BURN、机动优化器、IAS15 延后 v2.1**；战役删除。
- **后果**：范围可控；`planopt.c` 直接删除；`main.c` 的 AUTO BURN 状态机不迁移。

---

### D016 · 黄金基线冻结

- **日期**：2026-12-09
- **状态**：✅ 已采纳
- **决策**：`tests/golden/` 数据以 v1（tag `legacy-final`）为准**冻结**，M1 起不再重新生成；v2 只能按 `tests/golden/README.md` 的容差对比。若发现基线本身错误，先在日志里记录原因再替换。
- **后果**：旧生成器 `tests/golden/gen/` 仅作溯源保留、随旧树在 M7 删除；基线是明文（CSV/JSON）可长期审查。

### D017 · M1 golden parity metric（含 v1 事件处理缺陷）

- **日期**：2026-12-11
- **状态**：✅ 已采纳（M1 验收口径）
- **背景**：v2 与 v1 使用相同 DOPRI5/容差，但自适应步长控制器是**不连续**的：末位浮点差异（A/B 固定 60 s 步长下 14 天仅 1.4 m / 1.6 mm/s）足以改变步序列，进而在数周尺度上产生米级轨迹差异。追求逐位一致会强迫复制 v1 的缺陷。
- **决策**：M1 逐步对比采用物理量级容差：
  - 采样位置 ≤ 1 km、速度 ≤ 1 m/s（≤1 年）；02/06 实测逐位一致；
  - 撞击：类型正确、**事件点距表面 |altitude| ≤ 10 m**、时间与 v1 差 ≤ 5 s；
  - 过热：类型正确、时间与 v1 差 ≤ 2 s（M1 实测与 v1 完全一致）；
  - 计划燃烧：交付 Δv 与 v1 差 ≤ 0.5 m/s；
  - 1 年 LEO 相对轨道能量漂移 < 5e-4（M1 实测 1.62e-4）。
- **为什么撞击时间放宽到 5 s**：v1 的撞击处理用“步末天体位置 + 线性插值”并把船停在**地表以下约 446 m**处（golden `events.json` 的 pos 即如此）；v2 用求根器与事件时刻天体位置，找到真实表面穿越，因此比 v1 **早**约 3.4 s。v1 的撞击时间是错误的一侧，不能用它做严格 oracle；v2 改为验证“落点在地表”。
- **后果**：`tests/golden/README.md` 记录该政策；M5 若需要更严格的事件精度，应建立独立的高精度参考（而不是回归 v1 行为）。

### D018 · M1 实际实现范围（相对计划的偏差）

- **日期**：2026-12-11
- **状态**：✅ 已采纳（记录偏差）
- **内容**：
  1. **SPK/DAF Rust 解析器（`crates/ephem`）提前到 M1**：没有它无法用黄金数据验证 C 内核；M2 只保留其扩展（v2 数据层）。
  2. **FFI 手写（未用 bindgen）**：避免额外工具链依赖；`crates/core-sys` 的 `#[repr(C)]` 与 `c/include/principia_core.h` 手工同步，ABI 版本 1。
  3. **`memmap2::Mmap::map` 是 unsafe fn**：在 `ephem` 的私有 `map_read_only` 中有一处带注释的 `#[allow(unsafe_code)]` 例外；其余 crate 仍 `deny(unsafe_code)`。这是 M1 唯一超出“只有 core-sys 可 unsafe”的地方，M2 若包装进 core-sys 可消除。
  4. C 内核用 **unity TU**（`c/src/unity.c` include 各模块）编译，便于跨模块内联；源文件仍是各模块。
  5. 轨迹采样比较用 **release** 做性能验收；`cargo test` 调试构建跳过计时（C 内核 -O0）。
- **后果**：M1 交付的 C ABI、ephem 解析、单船积分器、黄金测试可直接作为 M2+ 的基础。

### D019 · v2 数据布局与迁移策略（config/v2 + Fluent）

- **日期**：2026-12-11
- **状态**：✅ 已采纳（M2）
- **背景**：旧 `config/*.json` 仍被冻结的 golden 生成器/旧测试引用（D016），不能在 v2 数据层落地时直接覆盖；v2 又需要稳定的 schema 与路径约定。
- **决策**：
  - v2 配置放在 **`config/v2/{scenario,bodies,settings}.json`**；`kernels`/`bodies` 路径相对 **data root**（仓库根/安装目录），场景路径相对 data root 传入。M7 删除旧实现/旧配置后，可整体移到 `config/`（不再改变格式）。
  - 旧 `config/*.json` 只作为 **迁移源/考古证据**保留；v2 文件由 `cargo xtask gen-config` 生成，禁止手改生成物后再跑转换（会覆盖）。
  - 语言文件：`lang/en-US.ftl` / `lang/ru-RU.ftl` 与旧 `*.lang` 并存；`cargo xtask i18n-import` 从旧文件生成，之后以 FTL 为准；M3 迁移 UI 字符串、M7 删除 `.lang`。
  - 数据 JSON 反序列化必须启用 `serde_json` 的 **`float_roundtrip`** 特性：M2 实测未启用时 `132359942688.09077` 会被解析成低 1 ulp 的 double，破坏存档/轨迹的逐位往返（已修复并保留回归测试 `save::float_probe`）。
- **后果**：M2 的 golden 测试通过 v2 loader 读取配置；旧配置不再参与 v2 运行。

### D020 · 存档格式 v2（明文 ZIP + 语义状态 + JSONL 历史）

- **日期**：2026-12-11
- **状态**：✅ 已采纳（M2）
- **格式**：标准 ZIP（deflate），无加密/混淆（D003）：
  ```
  <world>.pwz
    manifest.json
    savepoints/<slot>/state.json
    savepoints/<slot>/history.jsonl   # 每行 [t,x,y,z]
  ```
  `state.json` 只存 `format_version, sim_time, ship{pos,vel,skin_temp,dv_used}, plan[], camera, frame, history_seconds, fire_predict_seconds`；**不存天体状态**，加载时由 SPK 重建（D006）。
- **manifest**：world_id/name/created_unix/app_version/scenario/kernels[{path,bytes}]/savepoints。内核当前记录**路径+大小**；完整 SHA256 在 M6 打包/校验阶段决定是否加入（对 3.3 GB 内核每次启动哈希太慢）。
- **写入**：临时文件 + rename 原子替换；slot 仅允许 `[A-Za-z0-9_-]`（≤48 字符），拒绝路径穿越；版本不匹配报错。
- **验收**：golden `world_a.state.json` + `world_a.history.csv` 的语义状态/781 个历史点逐位往返；100k 历史点往返（1.22 MB）；损坏/版本错误有测试。
- **后果**：M6 的存档 UI/自动存档可直接用 `write_world/read_savepoint/list_worlds`；按槽位增量更新（不重写全档）留到 M6。

---

## 2. 未决 / 延后项

| 项 | 结论 | 触发/负责人 |
|---|---|---|
| IAS15 或辛积分器 | 延后 v2.1，先 DP5 + 严格测试 | 出现长期/高精度需求 |
| AUTO BURN | 延后 v2.1 | v2 核心飞行稳定后 |
| 机动优化器 | 延后 v2.1（旧 `planopt` 不复用） | 玩法明确后 |
| RCS | v1 保留（低成本）；若拖期砍到 v2.1 | M5 进度 |
| 发布包是否含纹理/SPK | 纹理倾向打包；SPK 单独下载 + SHA256 manifest | 资产许可确认后 |
| 资产许可（DDS/字体/内核） | **未确认**，M0 建清单 | 发布前必须解决 |
| 旧 `data/*.bsp` 的 10 个内核来源/校验 | 仅 de440s 有公开 URL | M2 前补齐 |
| 渲染 CI 硬件 | Linux llvmpipe + 截图；Windows 仅编译 | M4 |
| 性能基准基线机器 | 暂用本机（AMD64/Windows） | M0 记录、CI 相对比较 |

---

## 3. 当前状态（每次会话更新）

- **日期**：2026-12-11
- **阶段**：**M2 已完成**；下一步 M3（winit/egui 窗口外壳 + 输入/设置 + i18n 接线）。
- **已完成（M2）**：
  - **v2 数据层 `principia-data`**：`Scenario`/`Bodies`/`Settings` serde schema（version=2、路径相对 data root、密集校验）；JSON 读写用 `float_roundtrip`；`Settings` 外部文件缺省/保存；18 个可重绑定热键动作。
  - **存档 v2**：ZIP + `manifest.json` + `savepoints/<slot>/{state.json,history.jsonl}`；原子里程碑写；slot 校验；版本错误；`list_worlds`/`read_savepoint`。golden 语义状态/历史逐位往返（781 点，29 KB）；100k 点 1.22 MB。
  - **Fluent i18n**：`en-US.ftl`（290 key）/`ru-RU.ftl`（180 key，缺省回退 en-US）；缺失语言/消息回退；key 对账（legacy 转换无丢失）。
  - **`xtask`**：`gen-config`（旧 config → `config/v2`）、`i18n-import`（`.lang` → `.ftl`）、`validate`（配置/星历覆盖/设置/语言）。
  - **`principia-sim` 装载层**：`load()`（scenario+bodies+10 kernels，D006 覆盖校验）→ `LoadedScenario::into_simulation()`（C 描述符构建）；`Simulation` 提供 state/time/step/thrust/prediction-clone；missing kernel/coverage 报错。
  - **测试迁移**：黄金 6 场景从 `crates/core/tests` 迁到 `crates/sim/tests/golden_m1.rs`，改用 v2 loader 后结果不变（01 199.7 m/0.226 m/s、02/06 逐位、03 82.5 m/0.090 m/s、04 落点在地表、05 过热一致）；新增 `real_system`（33/33 天体 J2000 与 golden 逐位一致，模拟器 34 体可步进）。
  - **M2 基准**（release，当前机器）：世界装载 **0.001 s**（33 体/10 内核/1271 段）；构建 <1 ms；1 天步进 0.011 s；10k 历史存档 51,398 B（写 8 ms/读 2 ms）；1 年 LEO 3.802 s、90 天预测 0.916 s。
  - **工程**：fmt/clippy（-D warnings）/debug+release 全工作区测试/release 构建/`cargo xtask validate`/app smoke 全部通过。
- **未开始**：M3–M7。`render`/`ui`/`app` 仍是骨架；参考系/预测/存档 golden 的参考系/预测部分留 M4/M5。

## 4. 下一步（下个会话从这里开始，= M3）

1. **窗口外壳**：winit + glutin + glow + egui（D001）；`app` 主循环；窗口尺寸/标题来自 `Settings`，关闭时保存 settings。
2. **输入/设置**：把 `Settings.hotkeys`（`HOTKEY_ACTIONS` 的 primary/secondary）映射到 winit 键；实现暂停/时间倍率/面板开关等 UI 动作；设置文件读写往返。
3. **i18n 接线**：`data::I18n` 的 `text()` 包装替换旧 `T()`；语言切换（en-US/ru-RU）即时生效；缺失 key 警告。
4. **基础画布**：egui 菜单（开始/设置/退出）+ 空场景；用 `principia-sim` 装载真实世界并显示体数/时间（渲染器仍 M4，可先画简单 egui 文本）。
5. **验收**：窗口可开/关、设置持久化、语言切换、加载真实太阳系不崩溃；`cargo test`/clippy/fmt/CI 绿。
6. 记录 M3 基准（启动到首帧、egui UI 帧时间）并更新本节。

---

## 5. 变更记录

| 日期 | 变更 |
|---|---|
| 2026-12-09 | 创建本文件；记录 D001–D015（重置版四项确认 + 用户原则 + 文档约定）。 |
| 2026-12-09 | **M0 完成**：tag `legacy-final`、`tests/golden/` 基线、Cargo workspace + CI、Rust 1.100.1 本地验证；新增 D016（基线冻结）。 |
| 2026-12-11 | **M1 完成**：C11 单船内核 + cbindgen-free FFI + `ephem`/`core` 包装 + 黄金对比/计时/能量测试全绿；新增 D017（黄金口径与 v1 事件缺陷）、D018（M1 偏差记录）。 |
| 2026-12-11 | **M2 完成**：v2 数据 schema、ZIP 存档 + JSONL 历史、Fluent、`xtask gen-config/i18n-import/validate`、`sim` 装载层；黄金测试迁到 sim 并通过；新增 D019（数据布局/float_roundtrip）、D020（存档格式）。 |
