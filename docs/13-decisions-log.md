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

### D021 · M3 窗口/UI 外壳（egui 架构、设置与截图）

- **日期**：2026-12-11
- **状态**：✅ 已采纳（M3）
- **技术栈**：winit 0.30 + glutin 0.32 + glow 0.16 + egui 0.31（egui-winit/egui_glow）。er 0.38 需要更高 MSRV/API 变动，先固定在 0.31；M4 渲染器共用 `glow::Context`。
- **架构**：`principia-ui` 是 **纯模型 + Command**（`UiModel`/`Screen`/`Command`），不打开窗口、不做 I/O 到 sim；`principia-app` 持有窗口/GL/egui/sim，执行命令（加载 sim、保存设置、删除/重命名世界、退出）。这样 UI 逻辑可无头测试，M4/M5 可复用。
- **屏幕**：Title、NewWorld（场景摘要）、LoadWorld（世界列表）、Saves（存档点选择 + 世界改名/删除）、Settings（语言/热键重绑定）、InGame（M3 仅文本状态，渲染 M4）。原计划的 WorldMenu 合并进 LoadWorld；存档点改名/删除留 M6。
- **设置**：仍为外部 `config/v2/settings.json`；Save 按钮显式写盘并重载 i18n；语言切换立即生效但不写盘，直到 Save（M6 再考虑退出自动保存）。热键捕获用 winit 逻辑键名（`Key::Character` 大写、命名键映射）；真实动作在 M5。
- **截图基准**：app 的 `--screenshot PATH --frames N --screen title|new|load|settings|saves|ingame [--language CODE]` 创建真实窗口，egui 绘制后用 `glReadPixels` 读回并写 PNG；基准图存 `tests/golden/screenshots/m3_*.png`（2560×1600，2× DPI）。这是 M4 截图回归的入口。
- **unsafe 例外**：`principia-app` 的 GL context/surface 创建（glutin 的 unsafe API）是 v2 Rust shell 中除 core-sys/ephem mmap 之外的第三处；集中在 `crates/app/src/gl_setup.rs` 并带注释。
- **未做**：渲染/相机/轨迹（M4）、sim 推进/飞行（M5）、存档槽增量写（M6）、设置退出自动保存（M6）。

### D022 · M5 飞行/预测验收口径（v1 预测轨迹的弦速度缺陷）

- **日期**：2026-12-11
- **状态**：✅ 已采纳（M5）
- **背景**：v1 的节点 TNB 轴由**预测轨迹的弦速度/弦位置**解析（`trail_velocity_at` 用相邻样本差分），在 LEO 处相对精确顺行方向滞后约 **2.52°**；同一节点 `dv_tnb=[300,0,50]` 的解析 HCI 冲量与精确状态差约 **13.2 m/s**。v1 的 `03_node_burn` 轨迹正是用这个弦解析的缓存冲量烧出来的；v2 用实时精确 TNB（`frenet_basis` 的 T=v̂）更准确，因此**不再复制 v1 的 2.5° 误差**。
- **决策**：
  - M5 的节点解析/有限居中燃烧使用**实时精确 TNB**；M1 黄金 6 场景继续用 v1 缓存冲量做回归（已通过）。
  - v1 的 `predictions/*.csv` 由**抽稀轨迹插值**生成，与 v1 自身 live 轨迹在内部样本可差到 **~53 km**（plan 轨迹甚至到 1e9 m 级），不能作为逐行 oracle；M5 改为验证：
    1. 预测终点 vs 同一时刻 live 积分：coast **221 m**、plan **232 m**、燃烧计划 **515 m**（≤1 km 容差）；
    2. 预测终点 vs v1 golden **trajectory**（coast 222 m）；
    3. 计划节点解析：`|dv|` 精确 100.000/304.138 m/s，T 轴与 v̂ 完全一致；
    4. 90 天 coast 预测保持 6780 km 地球半径内（不逃逸、无发散）；
    5. 预测 worker 正常返回。
  - 预测采样间距对 90 天视界用 **600 s**（LEO 周期约 1.5 h；6 h 采样会产生轨迹混叠，渲染出错误直线）。
- **后果**：M5 的“预测/实机一致”由上述测试保证；若未来要逐点复现 v1 预测 CSV，应复刻弦速度缺陷，不建议。

### D023 · M4 参考系与渲染验收

- **日期**：2026-12-11
- **状态**：✅ 已采纳（M4）
- **内容**：
  - `principia-astro`（无依赖纯数学）实现轨道要素、TNB/Frenet、HCI/ECI/ECEF/MCI/MEO/SEL1–5 变换与拉格朗日点；`tests/golden/frames/frames.csv` 中 **16 行 bit-exact**（全部 live 行 + HCI/ECI/MCI 惯性地 trail 行；旋转/非惯性 trail 行按 v1 的 live basis 约定，未逐行复刻）。
  - app 渲染前用当前时刻的 frame basis 统一变换天体/飞船/轨迹/相机目标；旋转系下历史/预测点是“当前基”近似（M4 视觉用，非物理测量）。
  - `principia-render`：GL 3.3 impostor 球、恒星、大气壳、土星环（程序化 alpha 带，暂不用 DDS）、对数深度、颜色线轨迹/标记；f64 浮动原点。
  - 截图基准：`tests/golden/screenshots/m4_ingame.png`（真实 GL，HUD+地球+大气+轨迹）；M3 截图保留。
  - 性能：release 下 600 帧（含启动/90 天预测/3D/HUD）墙钟 4.75 s ≈ **126 fps**（本机，超过 60 fps 目标；非正式 GPU 基准）。
- **后果**：M4 视觉/HUD 可用；纹理、Ap/Pe 画布标记、逐像素截图回归留后续。

### D024 · M4/M5 相对计划的偏差

- **日期**：2026-12-11
- **状态**：✅ 已采纳（记录偏差）
- **内容**：
  1. **起点**：新世界从场景给定的 LEO 状态开始，**未实现从地面发射的上升段**（v1 的 launch 流程不复刻）；“发射到 LEO 机动端到端”以 LEO 起始 + 节点/燃烧/预测可用代替。
  2. **A.S.S./RCS**：RCS 开关/油门 UI 存在但 RCS 平移与姿态控制**未接入物理**；手动油门沿顺行方向加速（简化）。按 §15 的“低成本可砍”处理。
  3. **HUD**：Ap/Pe/AN/DN 为文本数值；画布上的 Ap/Pe 标记未画（节点/落点标记已画）。
  4. **轨迹缓存**：history 固定上限 4096 点；预测为整段 90 天（600 s 采样），未实现按窗口滑动的缓存重算。
  5. **warp**：离散档位，无平滑过渡动画；warp-to 在燃烧期间自动降为实时速度。
  6. **渲染纹理**：不使用 DDS；行星为纯色、土星环程序化；大气为视觉壳近似。
  7. **截图回归**：保留真实 GL 基准图与手动对比，未建逐像素/结构相似自动门禁。
  8. M5 预测 CSV 不作为逐行 oracle（见 D022）。

### D025 · 游戏内 UI/HUD 的权威参考：真 Principia

- **日期**：2026-12-11
- **状态**：✅ 已采纳（M5.5 设计依据）
- **决定**：游戏内 HUD/UI（主界面/设置除外）以**真实 Principia KSP 模组**为唯一权威；旧游戏与真 Principia 冲突时以真 Principia 为准。KSP 专属外壳（Unity IMGUI、ScenarioModule、工具栏、navball 贴图、patched conics、日志/journal）不逐行照搬，必须抽象为 v2 等价物（见 docs/18 §4.7）。
- **参考**：`https://github.com/mockingbirdnest/Principia`，本地 clone `D:\toolchains\Principia-reference` @ **`6fbcaa9`**；旧游戏 `D:\Principia` @ `legacy-final`。两份源码只读分析；逐控件笔记：`D:\toolchains\ui_real_notes.md`、`D:\toolchains\ui_old_notes.md`。
- **范围**：MainWindow、FlightPlanner、BurnEditor、Current/Planned OrbitAnalyser、ReferenceFrameSelector、地图/HUD 轨迹与 markers、窗口框架/交互；KSP 主菜单/设置/安装对话框不在此列。
- **后果**：v2 现有 6 个旧式面板/HUD 需要按 [docs/18](18-ui-hud-principia-parity.md) 重构为真 Principia 的 9 窗口体系（KSP 专属部分替换为等价物）。

### D026 · 插入 M5.5（UI/HUD 1:1）、M5.6（轨迹/预测管线）与 M5.7（A.S.S./玩法）

- **日期**：2026-12-11
- **状态**：✅ 已采纳
- **决定**：在 M5 与原 M6 之间插入两个里程碑：
  - **M5.6 实时轨迹/预测管线**：用户明确“下一轮再做”，作为下一轮第一优先；详见 [docs/19](19-trail-smoothness.md)（早期）与 [docs/22](22-realtime-trajectory-pipeline.md)（最终）。
  - **M5.7 飞行模型/A.S.S./玩法循环**：节点→warp→A.S.S.→实时点火→轨道调整；详见 [docs/20](20-gameplay-loop.md)、[docs/21](21-ass-attitude-flight.md)。
  - **M5.5 游戏内 UI/HUD 1:1**：本轮完成设计文档，下一阶段按 a–f 子阶段实现；详见 [docs/18](18-ui-hud-principia-parity.md)。
- **理由**：当前 v2 已经“像可玩的”，但 HUD/UI 风格与真 Principia 差距大（缺 node editor 配置、prediction length、orbit element compute 等）；轨迹长直线/折角影响可玩性。两者优先于存档/打包。
- **保留的 v2 差异**：warp-to PE/AP/AN/DN/NODE、A.S.S.、AUTO BURN、HUD 遥测可作为 v2 extension 保留，但不混入 1:1 窗口。

### D027 · 轨迹/预测管线验收（下一轮实现；由 D029/docs22 扩展）

- **日期**：2026-12-11
- **状态**：✅ 已采纳；验收口径由 D029/docs/22 扩展
- **要求**：任意 frame/缩放/轨迹长度下，屏幕空间弦高 ≤0.35 px、无 >12 px 长段、C1 连续；不得有可见精度切换；性能不回归。
- **原因**：当前预测 600 s 采样 + renderer 原始折线（无 Catmull-Rom/Hermite）导致 LEO 每圈 ~9 点；旧游戏 renderer 曾用 Catmull-Rom 细分（`src/render/render.c:144-287`），v2 移植时缺失。
- **方案**：sim 自适应采样（按中心体角速率/曲率，history 带速度）+ renderer 屏幕空间自适应 cubic Hermite + 细分后抽稀；per-sample frame 变换（已在 M4/M5 修复）。
- **后果**：具体算法、测试与备选见 [docs/19](19-trail-smoothness.md)。

### D028 · 玩法循环与飞行模型基线

- **日期**：2026-12-12
- **状态**：✅ 已采纳并核心实现（M5.7，2026-12-12；见 [docs/21 §9](21-ass-attitude-flight.md)）
- **循环**：PLAN（建/改节点、看预测）→ WARP（warp to node，到点火窗口）→ IGNITION/BURN（A.S.S. 选推力方向、实时有限燃烧、节流）→ CUTOFF（核对轨道）→ 继续规划；支持无节点盲点火。
- **节点**：中心时刻 + 有限燃烧时长/点火时刻；Prograde/Normal/Radial 与精确 T/N/B 双视图；可拖拽/增删/复制；`Warp to node`、`Execute node`（AUTO BURN）、`A.S.S. NODE`。
- **飞行模型 v2.0（用户最终确认）**：**无姿态动力学**；C 内核保持 6-DOF 平移；A.S.S. 只选择推力矢量，切换瞬时生效，点火中也可立即改变；推力沿当前 A.S.S. 方向；恒定质量/无限燃料；有限燃烧居中；主引擎/RCS 互斥（R 切换），RCS 只做当前坐标系 3 轴 6 向平移微调（非船体姿态）；**不做 navball**；燃烧 1×。
- **A.S.S.**：v2 扩展，参考 MechJeb Smart A.S.S. 的**面板交互/目标模式**（不采用姿态控制律）+ 旧项目 7 方向；目标 PRO/ RETRO/ NORMAL±/ RADIAL±/ NODE/ TARGET/ ADV；详见 [docs/21](21-ass-attitude-flight.md)。
- **后果**：v2 的"可玩性"从节点/预测提升为完整飞行循环；M1/M5 黄金路径不变（无姿态状态）。

### D029 · 实时轨迹/预测管线（推翻旧的全量重算）

- **日期**：2026-12-12
- **状态**：✅ 已采纳并**核心实现**（2026-12-12；设计见 [docs/22](22-realtime-trajectory-pipeline.md)，实现记录 §13）
- **决定**：放弃"每 2 s 在后台整段重算 90 天 + 原始折线绘制"的旧方案，改为：
  - sim 线程固定步 + 双缓冲快照；
  - 预测 worker 单槽输入/输出、≤50 Hz、预算式、可取消；
  - 轨迹用 C¹ cubic Hermite（位置+速度，误差有界）分段存储；
  - 渲染每帧只做屏幕空间自适应重采样（角误差 ≈1 arcmin / 0.35 px，顶点 ≤10k）；
  - 新预测未就绪时复用旧曲线并裁剪到当前时间；
  - 计划编辑只重算受影响后缀；warp 不重算预测；点火期间短 horizon 异步更新。
- **依据**：真 Principia 的 `DiscreteTrajectory` + `PlotMethod4` + `RecurringThread` 单槽 + 预算/缓存机制（见 [pipeline notes](research/principia-pipeline-notes.md)）；旧 v2 的卡顿/折角根因见 [docs/19](19-trail-smoothness.md)。
- **后果**：同时解决轨迹平滑与加速卡顿；实现成本高于"只加 Catmull-Rom"，但避免后续返工。

### D030 · A.S.S. 参考与保留（推力矢量，不是姿态）

- **日期**：2026-12-12
- **状态**：✅ 已采纳并核心实现（M5.7，2026-12-12；A.S.S. 推力矢量/RCS 平移已接入）
- **决定**：真 Principia 不负责任姿态控制；v2 自建 A.S.S.，但它只是**推力矢量选择器**：点击/快捷键把主引擎推力方向瞬间设为目标方向，无 q/ω/力矩/对齐/误差；点火中切换也立即生效。参考 **MechJeb Smart A.S.S.** 的面板布局/目标模式（删掉其姿态控制律/4 套控制器）和旧项目 7 方向。
- **RCS（用户最终约束）**：RCS 不改变姿态，只做手动平移微调；WASD+Shift/Ctrl 六向，轴**永远等于当前导航 frame**（默认局部轨道系 prograde/normal/radial；切到 ECI/ECEF 等时轴随之切换），**不是船体姿态**；主引擎/RCS 互斥模式。
- **navball（用户最终约束）**：**不做**；方向按钮/当前矢量读数只在 A.S.S. 面板内。
- **后果**：A.S.S./AUTO BURN/RCS/手动油门进入 M5.7 必修；武器/多船等仍不在范围。

---

## 2. 未决 / 延后项

| 项 | 结论 | 触发/负责人 |
|---|---|---|
| IAS15 或辛积分器 | 延后 v2.1，先 DP5 + 严格测试 | 出现长期/高精度需求 |
| AUTO BURN | **改为 M5.7 核心**（D028），不再延后 | 飞行模型稳定后 |
| 机动优化器 | 延后 v2.1（旧 `planopt` 不复用） | 玩法明确后 |
| RCS 平移 | **M5.7 核心**（D030）；六向平移微调，不做姿态力矩 | M5.7 |
| 有限燃料/Isp/质量流 | 延后 v2.1；v2.0 恒定质量/无限燃料 | 需要资源玩法时 |
| 多船/目标船/对接 | 延后 v2.1；v2 单船 | 玩法扩展 |
| 发布包是否含纹理/SPK | 纹理倾向打包；SPK 单独下载 + SHA256 manifest | 资产许可确认后 |
| 资产许可（DDS/字体/内核） | **未确认**，M0 建清单 | 发布前必须解决 |
| 旧 `data/*.bsp` 的 10 个内核来源/校验 | 仅 de440s 有公开 URL | M2 前补齐 |
| 渲染 CI 硬件 | Linux llvmpipe + 截图；Windows 仅编译 | M4 |
| 性能基准基线机器 | 暂用本机（AMD64/Windows） | M0 记录、CI 相对比较 |

---

## 3. 当前状态（每次会话更新）

- **日期**：2026-12-12
- **阶段**：**M0–M6 前核心已完成**；M5.6 实时轨迹管线、M5.7 A.S.S./主引擎/RCS/节点执行核心、M5.5 的 A.S.S. 面板已实现；下一步 **M5.5 其余窗口 / M6**。
- **已完成（M4/M5）**：见 [docs/17](17-m4-m5-report.md)：astro/渲染/HUD、飞行计划/居中燃烧/预测 worker/节点；预测↔live ≤515 m；~126 fps；M1 黄金通过。
- **本轮（2026-12-12）新增**：
  - clone MechJeb2 @ `2863190`；真 Principia @ `6fbcaa9`。
  - [20 玩法循环](20-gameplay-loop.md)：PLAN→WARP→IGNITION→BURN→CUTOFF 循环、节点编辑、盲点火、A.S.S. 推力矢量、主引擎/RCS、控制/时间规则、HUD 布局（无 navball）。
  - [21 A.S.S./飞行模型](21-ass-attitude-flight.md)：A.S.S. 推力矢量/目标公式、瞬时切换、主引擎有限燃烧、AUTO BURN、RCS 六向平移、测试（无姿态动力学/navball）。
  - [22 实时轨迹/预测管线](22-realtime-trajectory-pipeline.md)：C¹ Hermite + 屏幕空间自适应重采样 + 异步单槽 + 缓存/裁剪 + 计划增量 + warp/点火；推翻旧全量重算。
  - 计划插入 M5.6（实时管线，核心已实现）/M5.7（A.S.S./玩法）；D028–D030。
  - 研究笔记持久化：`docs/research/{mechjeb-ass,principia-pipeline,old-attitude,principia-ui-real,principia-ui-old}-notes.md`。
- **M5.6 实现（2026-12-12）**：屏幕空间自适应 Catmull-Rom 细分、12° 自适应预测采样、单槽 worker、旧预测复用/裁剪、4 ms warp 帧预算/backlog、CLI staging；全工作区测试/clippy 绿；详见 docs/22 §13。剩余：带速度 Hermite、计划增量、独立 sim 线程、点火短 horizon、持久 VBO。
- **M5.7 核心（2026-12-12）**：`sim::steering` + `Flight.auto_execute` + app 主引擎/RCS/AUTO BURN + A.S.S. 浮动面板 + Execute node + 控制测试；详见 docs/21 §9。
- **M5.5 核心窗口（2026-12-12）**：Main/Flight plan/A.S.S./Orbit analysis/Frame 浮动窗口，节点编辑（T/N/B、burn time、duration/ignition）、history/prediction 设置、orbit elements；剩余 graphs/marker/持久化。
- **未开始**：M5.5 剩余 polish、M6、M7。

## 4. 下一步（下个会话从这里开始）

1. **M5.5 polish**：
   - OrbitAnalyser intervals/graphs/recurrence（当前为 live osculating elements 表）；
   - 地图 marker caption/declutter/轨迹角色样式；
   - 窗口位置/显隐持久化、DifferentialSlider/排版；
   - A.S.S. TARGET/ADVANCED UI。
2. **M5.7 polish**：
   - A.S.S. TARGET/ADVANCED UI；
   - 控制状态（模式/方向/油门/RCS）随存档保存（M6）；
   - AUTO BURN 中心时刻/节流精度、有限燃料（v2.1）。
3. **M5.6 polish**：带速度 Hermite、计划增量、点火短 horizon、独立 sim 线程、持久 VBO。
4. 之后 M6（存档/世界管理/打包）、M7（清理/tag）。
5. 任何旧设计（固定 600 s 预测、原始折线、整段重算、纯 UI 油门）如与新设计冲突，以 docs/22/21 为准。

---

## 5. 变更记录

| 日期 | 变更 |
|---|---|
| 2026-12-09 | 创建本文件；记录 D001–D015（重置版四项确认 + 用户原则 + 文档约定）。 |
| 2026-12-09 | **M0 完成**：tag `legacy-final`、`tests/golden/` 基线、Cargo workspace + CI、Rust 1.100.1 本地验证；新增 D016（基线冻结）。 |
| 2026-12-11 | **M1 完成**：C11 单船内核 + cbindgen-free FFI + `ephem`/`core` 包装 + 黄金对比/计时/能量测试全绿；新增 D017（黄金口径与 v1 事件缺陷）、D018（M1 偏差记录）。 |
| 2026-12-11 | **M2 完成**：v2 数据 schema、ZIP 存档 + JSONL 历史、Fluent、`xtask gen-config/i18n-import/validate`、`sim` 装载层；黄金测试迁到 sim 并通过；新增 D019（数据布局/float_roundtrip）、D020（存档格式）。 |
| 2026-12-11 | **M3 完成**：winit/glutin/glow/egui 窗口外壳、6 屏幕、设置/热键/语言、世界管理、真实 GL 截图基准；新增 D021（UI 架构与截图入口）。 |
| 2026-12-11 | **M4/M5 完成**：astro 轨道/参考系、glow 3D 渲染 + HUD、飞行计划/居中燃烧/预测 worker/节点/预测 UI；真实 GL 截图与 168 fps 基准；新增 D022（预测验收）、D023（参考系）、D024（M4/M5 偏差）。 |
| 2026-12-11 | **UI/轨迹研究**：clone 真 Principia `6fbcaa9`，完成游戏内 UI/HUD 1:1 对照（docs/18）与轨迹平滑设计（docs/19）；插入 M5.5/M5.6；新增 D025（UI 权威）、D026（任务插入）、D027（平滑验收）。 |
| 2026-12-12 | **玩法/管线设计**：clone MechJeb2 `2863190`；分析真 Principia 预测管线、MechJeb A.S.S./姿态/节点执行、旧游戏姿态；新增 docs/20 玩法循环、docs/21 A.S.S./飞行模型、docs/22 实时轨迹管线；计划插入 M5.7；D028–D030。 |
| 2026-12-12 | **M5.6 核心实现**：屏幕空间自适应 Catmull-Rom 轨迹、12° 自适应预测采样、单槽预测 worker、旧预测复用/裁剪、4 ms warp 帧预算；新增 CLI staging；全工作区测试/clippy 绿；剩余项见 docs/22 §13。 |
| 2026-12-12 | **M5.7 核心实现**：A.S.S. 推力矢量（瞬时切换）、主引擎/RCS 互斥、六向平移、AUTO BURN、Warp/Execute node、A.S.S. 浮动面板；测试/clippy 绿。 |
| 2026-12-12 | **M5.5 核心窗口**：Main/Flight plan/A.S.S./Orbit analysis/Reference frame 浮动窗口，节点编辑/预测设置/轨道元素；剩余 graphs/marker/持久化。 |
