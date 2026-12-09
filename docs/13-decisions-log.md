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

- **日期**：2026-12-09
- **阶段**：**M0 已完成**；下一步 M1（C11 内核抽取）。
- **已完成**：
  - `docs/00–11`：旧实现的事实分析；`docs/12`：v2 权威计划；`docs/13`：本日志。
  - **M0 基线**：`git tag legacy-final`（指向 `e2f167b`，v1 代码与 `e336ed7` 相同）已创建。
  - **黄金数据**：`tests/golden/`（约 0.42 MB 明文）——6 个场景（LEO 30 天、偏心 30 天、节点燃烧 7 天、再入撞击、再入过热、日心 1 年）、参考系（HCI/ECI/ECEF/MCI/MEO/SEL1–5）、2 个 PRAAR 存档 + 语义状态 + 历史、2 个 2 天预测轨迹、2 张 GL 截图、旧 8 个测试的输出；JSON 全部可解析；存档 `save_write→save_read` 的 `dt/dpos/dvel = 0`。
  - **生成器**：`tests/golden/gen/golden_gen.c` + `build_and_run.sh`（legacy-only，M7 删除）；`metadata.json` 含 tag/commit/平台/编译器/config SHA256。
  - **Cargo workspace**：`Cargo.toml` + 10 个 crate 骨架（`core-sys/core/ephem/astro/sim/data/render/ui/app/xtask`）、`.cargo/config.toml`（`cargo xtask`）、`rust-toolchain.toml`、`.github/workflows/ci.yml`（Linux/Windows：fmt/clippy/test/build + golden JSON 校验）。
  - **本机验证**：Rust 1.100.1（MSYS2 UCRT64）；`cargo fmt --check`、`cargo clippy -D warnings`、`cargo test --workspace`、`cargo build --release`、`cargo run -p principia-app`、`cargo xtask` 全部通过。
  - **旧实现基准**（写入 `docs/11`）：8/8 测试通过；1 年 live 积分 ≈3.85 s；90 天预测 ≈1.0 s；LEO 1 年能量漂移 2.16e-4。
- **未开始**：M1（C11 内核抽取/单船 API/FFI 包装）、M2–M7。

## 4. 下一步（下个会话从这里开始，= M1）

1. 在 `crates/core-sys` 加 `build.rs`（`cc` crate）编译 `c/` 下的 C11 内核；`bindgen` 或手写 `pc_*` FFI。
2. 抽取 `ephem_eval/gravity/atmo/integrator/world/api`，单船状态固定 6+3 double；删除多船/回退/回绕分支。
3. Rust `core` 安全包装（`World`/`Sim`/`Snapshot`/`Result`），`core-sys` 之外禁止 `unsafe`。
4. 用 `tests/golden/` 的 6 个场景做第一批集成测试（先按 `README` 的 starting tolerance）。
5. 记录 M1 基准（1 年积分、90 天预测、事件时刻）并与旧值对比；更新本节。

---

## 5. 变更记录

| 日期 | 变更 |
|---|---|
| 2026-12-09 | 创建本文件；记录 D001–D015（重置版四项确认 + 用户原则 + 文档约定）。 |
| 2026-12-09 | **M0 完成**：tag `legacy-final`、`tests/golden/` 基线、Cargo workspace + CI、Rust 1.100.1 本地验证；新增 D016（基线冻结）。 |
