# 14 · M1 验收报告（C11 内核 + Rust FFI）

> 日期：2026-12-11。里程碑：M1（[12-reset-plan](12-reset-plan.md) §10）。
> 结论：**M1 通过**。v2 的单船 C11 内核与 Rust 包装可复现 v1 黄金基线（在 D017 定义的口径内），精度/性能达标；偏离项记录在 D017/D018。
> 本文是长期记录：命令、产物、实测数字、遗留问题。后续里程碑不要删除，只在文末追加。

---

## 1. 交付物

| 区域 | 文件 | 说明 |
|---|---|---|
| C ABI | `c/include/principia_core.h` | `pc_*` 不透明句柄 + `#[repr(C)]` 数据；ABI v1 |
| C 内核 | `c/src/{world,ephem_eval,gravity,atmo,integrator,api}.c` | 单船 DOPRI5；星历求值；球谐；大气/加热；事件；约 1.6k 行 |
| C 编译单元 | `c/src/unity.c` | 单 TU 编译（跨模块内联）；源文件仍是各模块 |
| FFI | `crates/core-sys` | 手写 `#[repr(C)]` + safe handles；唯一 `unsafe` crate（`build.rs` 用 `cc`） |
| 安全包装 | `crates/core` | `World`/`Sim`，`Arc<World>` 生命周期，`CoreError` |
| 星历 | `crates/ephem` | DAF/SPK 解析、只读 mmap、`PcEphemSeg`/`PcNaifMap` 生成、Rust 校验求值；5 个测试 |
| 黄金测试 | `crates/sim/tests/golden_m1.rs` + `tests/support/`（M1 时位于 `crates/core/tests`，M2 随 v2 loader 迁移） | 6 个场景、事件/能量/性能断言 |
| 基线 | `tests/golden/`（M0） | 冻结的 v1 数据；对比政策见其 README |

M1 未改动 legacy `src/`、`Makefile*`、`test/`（只读参考）。`crates/sim`/`data`/`render`/`ui`/`app`/`xtask` 仍是 M0 骨架。

## 2. 如何复现

```bash
# 前置：MSYS2 UCRT64（或 Linux 的 gcc/pkg-config），data/*.bsp + config/ 存在
cargo fmt --all --check
cargo clippy --workspace --all-targets -- -D warnings

# 黄金对比（含事件/能量；无数据时自动 skip）
cargo test --release -p principia-core --test golden_m1 -- --nocapture

# 全工作区（debug；计时测试自动跳过）
cargo test --workspace --all-targets

# 星历解析器单测
cargo test -p principia-ephem -- --nocapture

# 性能（release；计时只在 release 断言）
cargo test --release -p principia-core --test golden_m1 m1_timing_baseline -- --nocapture
```

## 3. 黄金对比结果（release，2026-12-11）

| 场景 | 采样位置误差 | 速度误差 | 事件/备注 |
|---|---:|---:|---|
| 01_leo_coast（30 d） | 199.723 m | 2.260e-1 m/s | 自适应步长序列的舍入差异（1.3e-9 × |r|） |
| 02_eccentric（30 d） | 0.000 m | 0 | 逐位一致 |
| 03_node_burn（7 d） | 82.507 m | 8.996e-2 m/s | 交付 Δv 与 v1 差 < 0.5 m/s |
| 04_reentry_crash | 4 行 0.003 m | 4.4e-5 m/s | 撞击落点 |altitude| < 10 m；事件时间 214.78 s（v1 218.15 s，v1 本身偏晚 3.36 s） |
| 05_reentry_overheat | 1 行 0 | 0 | 过热 t=10.804942 s，与 v1 完全一致 |
| 06_heliocentric（1 y） | 0.000 m | 0 | 逐位一致 |

其他：

- 1 年 LEO 相对轨道能量漂移：**1.618e-4**（目标 <5e-4；v1 同机基准 2.16e-4）。
- 星历：33/33 天体在 J2000 与 golden 逐位一致（10 kernels / 1271 segments / 57 naif maps）。
- 存档、参考系、预测的 golden 数据尚未被 M1 消费（分别属 M2/M4/M5）。

## 4. A/B 诊断（为什么不是逐位一致）

同进程 A/B：把 v1 `System`+`SpkSet` 直接转成 v2 世界描述，两个内核用**相同固定 60 s 步长**逐步对比：

- 第 1 步速度差 ~5e-10 m/s（位置差低于 1.5e11 m 的 ulp）；
- 14 天（2 万步）后：**1.384 m / 1.573e-3 m/s**；
- 无系统性偏差，纯浮点舍入。

但 golden 测试走的是**自适应步长**：末位差异会改变某一步的 accept/reject，随后步序列分叉，局部截断误差随机游走，30 天可达 ~200 m。这不是物理错误，而是 v1 步长控制器的不连续性；D017 因此采用物理量级容差。

## 5. 性能

机器状态：当前比 M0 时慢约 1.57×（同一台机器，旧的 v1 `test_physics.exe` 现在 1 年 LEO 积分 **6.03 s**，M0 记录为 3.85 s）。

| 负载 | M1 实测（release） | 同机 v1 | 结论 |
|---|---:|---:|---|
| 1 年 LEO live | 5.2–6.0 s | 6.03 s | 持平/略快 |
| 90 天预测 | 1.37–1.46 s | ~1.0 s（M0 机器） | 同机归一化后持平 |
| 1 年日心 | 0.009 s | — | 1 天局部步长上限生效 |

优化点（已做）：ephem 系数读取对 little-endian 走原生 `memcpy` 快路径（BIG-IEEE 才走字节拼装），把 1 年 LEO 从 ~6.9 s 降到 ~4–6 s；C unity TU 便于跨模块内联。

## 6. 偏差与限制

1. **事件容差**：D017 —— v1 撞击处理把船停在地表以下 ~446 m、时间晚 ~3.4 s；v2 求根到真实表面，故撞击时间与 v1 差 5 s 内通过，落点严格 |alt|≤10 m。
2. **ephem 提前**：D018 —— `crates/ephem` 在 M1 落地；M2 只补 v2 数据层。
3. **unsafe 例外**：`memmap2::Mmap::map` 是 unsafe fn，在 `ephem` 私有函数中有一处 `#[allow(unsafe_code)]`；其余 crate `deny(unsafe_code)`。
4. **测试数据依赖**：黄金/性能测试在缺少 `data/*.bsp` 时 skip（CI 无数据）；CI 仍会编译 C 内核与全部 Rust 代码。
5. **未消费的 golden**：参考系、预测、存档语义数据留给 M2/M4/M5。
6. **线程**：`World` 已声明 `Send+Sync`（C world 不可变），`Sim` 可 `Send`；M5 的预测 worker 可直接使用 `clone_state()`。目前没有实际多线程测试。
7. **事件精度目标**：M5 若需要毫秒级撞击时刻，应建立独立的高精度参考；不要回退到 v1 行为。

## 7. M2 交接

- 用 `principia-data` 取代 `crates/core/tests/support` 的 legacy 配置解析（现支持 `config/v2/` + golden CSV + scenario JSON）——**M2 已完成**，见 [15](15-m2-report.md)。
- 把 `Ephemeris::load` 的世界装载从测试支持提升为 `sim` 的正式入口；校验内核覆盖/缺文件（D006）。
- 存档 v2：只存 sim_time/ship/plan/camera/frame；天体由星历重建；zip + JSONL 历史。
- Fluent 迁移；`xtask validate`（配置/内核/语言）。
- 更新 [13](13-decisions-log.md) 状态与本节。
