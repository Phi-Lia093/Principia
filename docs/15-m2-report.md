# 15 · M2 验收报告（数据层 + 存档 + i18n + sim 装载）

> 日期：2026-12-11。里程碑：M2（[12-reset-plan](12-reset-plan.md) §10）。
> 结论：**M2 通过**。v2 数据 schema、明文 ZIP 存档 + JSONL 历史、Fluent、`xtask` 校验和 `sim` 世界装载均落地；黄金 6 场景迁移到 v2 loader 后结果不变，真实太阳系 33/33 天体与 golden 逐位一致。
> 长期记录：后续里程碑不要删除本文，只在文末追加。

---

## 1. 交付物

| 区域 | 文件 | 说明 |
|---|---|---|
| v2 配置（生成物） | `config/v2/{scenario,bodies,settings}.json` | `format_version: 2`；`kernels`/`bodies` 相对 data root；33 体/10 内核 |
| 语言包（生成物） | `lang/en-US.ftl`, `lang/ru-RU.ftl` | 290 / 180 key；ru 缺省回退 en-US |
| 数据层 | `crates/data/src/{config,save,i18n,error}.rs` | serde 模型/校验、ZIP 存档、JSONL 历史、Fluent；`float_roundtrip` |
| 转换/校验 | `crates/xtask/src/main.rs` | `gen-config` / `i18n-import` / `validate` |
| 装载层 | `crates/sim/src/lib.rs` | `load()`、D006 覆盖校验、`LoadedScenario`、`Simulation` |
| 测试 | `crates/data/tests/save_golden.rs`, `crates/sim/tests/{golden_m1,real_system,m2_baseline}.rs` | 存档/历史逐位、黄金迁移、真实太阳系、基准 |

M2 未改变 legacy `src/`/`Makefile*`/`test/`；`config/` 旧文件保留为迁移源/考古证据（D019）。M1 的内核/FFI 未改动。

## 2. 如何复现

```bash
# 重新生成 v2 配置/语言包（幂等；需要旧 config/ 与 lang/*.lang）
cargo xtask gen-config config config/v2
cargo xtask i18n-import lang

# 校验配置/星历覆盖/设置/语言
cargo xtask validate

# 数据层 + 装载层测试（无 data/*.bsp 时 sim 测试 skip）
cargo test -p principia-data
cargo test -p principia-sim
cargo test --release -p principia-sim m2_baseline -- --nocapture

# 全工作区
cargo fmt --all --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace --all-targets
cargo build --release --workspace
```

## 3. 基准（release，当前机器）

| 指标 | 实测 |
|---|---|
| 世界装载（scenario+bodies+10 kernels+1271 段） | **0.001 s** |
| 构建 C 世界（描述符 + 球谐） | < 1 ms |
| 1 天步进（默认场景） | 0.011 s |
| 存档：golden（781 历史点） | **29,261 B** |
| 存档：10k 历史点 | 51,398 B；写 0.008 s / 读 0.002 s |
| 存档：100k 历史点 | 1,220,306 B |
| 1 年 LEO / 90 天预测（M1 基准复测） | 3.802 s / 0.916 s |

存档为 deflate ZIP，实际压缩率取决于历史轨迹熵；`history.jsonl` 是明文可读的 `[t,x,y,z]`。

## 4. 测试结果

- `principia-data`：11 个单测（schema/版本/热键/存档/浮点往返）+ 2 个集成测试（golden 语义状态/历史逐位；100k 历史点）。
- `principia-ephem`：5/5（M1）。
- `principia-sim`：黄金 6 场景全部通过（结果与 M1 相同：02/06 逐位、01 199.7 m/0.226 m/s、03 82.5 m/0.090 m/s、04 落点在地表、05 过热一致）；`real_system` 33/33 天体 J2000 与 golden 逐位一致，34 体可步进；`m2_baseline` 打印上述基准。
- `xtask validate`：33/33 覆盖、290/180 key 对账、18 热键动作、设置合法。
- fmt/clippy（-D warnings）/debug+release 全部通过。

## 5. 决策与偏差

1. **数据布局**（D019）：v2 配置放 `config/v2/`，旧 `config/` 保留到 M7；语言 FTL 与旧 `.lang` 并存到 M3/M7；生成器幂等，禁止手改生成物后再转换。
2. **`serde_json float_roundtrip`**：M2 发现未启用时 `132359942688.09077` 解析会低 1 ulp，导致存档 JSONL/配置不能逐位往返；已启用并保留回归测试 `save::float_probe`。
3. **存档格式**（D020）：ZIP 内 `manifest.json` + 每槽 `state.json`/`history.jsonl`；只存 sim_time/ship/plan/camera/frame，不存天体；内核记录路径+字节数（完整 SHA256 留 M6 决定）；原子写 + slot 白名单。
4. **迁移测试**：M1 黄金测试从 `crates/core/tests` 移到 `crates/sim/tests`（core 不再需要 dev-deps），因为装载世界需要 data+ephem+sim。
5. **未消费的 golden**：参考系（M4）、预测轨迹（M5）尚未接入；M2 只用存档语义/历史与初始天体状态。

## 6. 已知限制

- 存档槽位更新目前是“整档重写”；M6 做 UI 时再考虑按槽位增量写。
- 世界/存档没有内核完整性哈希（只有路径+大小）；M6 打包时决定 SHA256 manifest。
- `settings.json` 的外部覆盖路径当前固定为 `<data-root>/config/v2/settings.json`；M3 接入 CLI/用户目录时再定（D011）。
- Fluent 消息仍是 M1 时代的 `%s` 占位；M3 迁移 UI 时再决定是否改为 Fluent 变量/参数。
- `sim` 的预测 worker/计划/轨迹仍是 M5；当前 `clone_for_prediction()` 已可用。

## 7. M3 交接

- winit+glutin+glow+egui 外壳；窗口/标题读 `Settings`。
- `Settings.hotkeys`（`HOTKEY_ACTIONS`）映射到 winit；设置持久化。
- `I18n::text()` 替换旧 `T()`；en-US/ru-RU 切换。
- 用 `principia-sim` 装载真实世界显示状态（渲染留给 M4）。
- 更新 [13](13-decisions-log.md) §3/§4 与本文末尾。
