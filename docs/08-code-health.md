# 08 · 代码健康度评估（量化）

> 注：本文量化的是**旧实现（v1）**；v2 以本文的优先级为输入，但采用更彻底的重置方案（见 [`12-reset-plan.md`](12-reset-plan.md) 与 [`13-decisions-log.md`](13-decisions-log.md)）。旧实现不会“逐步修”，而是“先录基线、再替换”。

> 范围：`src/`（25 个 `.c/.cpp` + 25 个 `.h`）、`test/`、`tools/`、构建与数据仓库习惯。
> 方法：本地脚本统计（行数/注释/判定点/全局变量/函数长度/包含扇入）+ GCC 16.2 全量重编 + 8 个 headless 测试实测 + 自建基准程序（`D:\toolchains\bench*.c`，不入库）。
> 说明：注释/判定点用正则近似统计，绝对误差约 ±5%；结论只依赖数量级与相对比较。

---

## 1. 规模基线

| 指标 | 数值 |
|---|---|
| 仓库 tracked 文件 | 107（`git ls-files`），1 个提交（`e336ed7 restore it`），无历史 |
| 自有源码 | 25 个 `.c/.cpp` = **20,958 行**；25 个头文件 = **2,808 行**；合计 **23,766 行** |
| 第三方源码 | ImGui 1.91.8（约 53k 行）+ cJSON 1.7.19（约 3.5k 行）+ 2 个 SDL backend |
| 测试代码 | 8 个文件 = **3,353 行**（测试/自有源码 ≈ 14%） |
| 工具脚本 | 6 个 Python（约 650 行）+ `mkpak.c`（140 行）+ 2 个 shell |
| 数据（工作副本，**未入库**） | `data/*.bsp` **3.35 GiB**；`assets/*.dds` **241 MiB**；`res*.dat` 不存在 |
| 编译器 | GCC 16.2（MSYS2 UCRT64），`-std=c99 -Wall -Wextra -O2 -g`：**0 warning**（全量重编实测） |

按 pack 拆分（仅 `.c/.cpp`，行数/判定点）：

| pack | 文件 | 行数 | 判定点（if/for/while/case） | 占自有代码 |
|---|---:|---:|---:|---:|
| `core/` | 18 | 9,105 | 1,616 | 43.4% |
| `main/` | 1 | **6,453** | **1,169** | 30.8% |
| `ui/` | 1 | 2,559 | 388 | 12.2% |
| `render/` | 4 | 2,553 | 324 | 12.2% |
| `worker/` | 1 | 288 | 39 | 1.4% |
| 合计 | 25 | **20,958** | **3,536** | 100% |

**第一印象**：这不是“全部代码都烂”的项目。`core/` 9,105 行分散在 18 个文件里，职责大致清楚；真正病态的是 **`main.c`（30.8% 的代码在 1 个文件、6 个屏幕、4 个状态机里）** 和 **`ui.cpp`（12.2% 在 1 个文件、6 个面板里）**。物理核心反而相对健康（见 §6 与 `10-integrator-decision.md`）。

---

## 2. 单体与函数粒度

### 2.1 最大的 10 个文件

| 文件 | 行数 | 注释行（近似） | 判定点 | 说明 |
|---|---:|---:|---:|---|
| `src/main/main.c` | 6,453 | 1,006（15.6%） | 1,169 | 游戏壳：菜单/发射/战役/设置/飞行/暂停/死亡/存档 UI/存档列表/开发 harness |
| `src/ui/ui.cpp` | 2,559 | 372（14.5%） | 388 | 6 个 ImGui 面板 + 自绘数值控件 + UI 线程 |
| `src/core/physics.c` | 2,301 | 375（16.3%） | 468 | 积分器 + 力模型 + 事件 + 机动 + 轨迹 |
| `src/render/render.c` | 1,403 | 227（16.2%） | 213 | HUD/标记/覆盖层/工具提示 |
| `src/core/prediction.c` | 852 | 147 | 168 | 预测/计划轨迹/燃烧线 |
| `src/render/gl.c` | 819 | 77 | 69 | GL 3.3 视口 |
| `src/core/save.c` | 746 | 30（4.0%） | 111 | 存档序列化（注释最稀薄） |
| `src/core/config.c` | 727 | 93 | 163 | 场景解析（147 个键之一处） |
| `src/core/pack.c` | 709 | 69 | 104 | PRAAR + LZMA + XOR + CRC |
| `src/core/challenge.c` | 571 | 27（4.7%） | 120 | 战役/触发器/进度 |

### 2.2 函数长度分布（实测）

| 文件 | 顶层函数数 | 最长函数 | 次长 |
|---|---:|---|---|
| `main.c` | ~93 | `main()` **4,261 行**（`main.c:2191-6451`，占文件 66%） | `test_finish` 86、`warp_to_engage_time` 65 |
| `ui.cpp` | ~55 | `ui_firing_panel` **406 行** | `NumWidget` 227、`ui_orbit_panel` 192 |
| `physics.c` | ~77 | `rk45_integrate` **399 行** | `system_integrate_plan` 196、`derivs` 175 |
| `prediction.c` | ~16 | `burn_line_integrate` 161 | `prediction_compute` 145 |
| `render.c` | ~29 | `render_frame` 220 | `emit_trail` 134 |

`main()` 之外，`main.c` 的 92 个函数平均 **约 23 行**——说明“单体”不是函数级，而是 **`main()` 内部内联了 8 个屏幕的渲染、输入和 6 套控制器**。这是“拆文件”能治、但“拆函数”治不了的结构问题。

---

## 3. 预处理与重复

| 指标 | 实测 | 评价 |
|---|---:|---|
| `main.c` 中 `PRINCIPIA_DEV` 门控块 | **17 块**（731 行，11.3%） | 可接受，但 harness 逻辑混在游戏循环里 |
| `main.c` 中未门控的测试驱动代码 | 约 423 行（`main.c:4177-4219`、`4356-4735`） | 只靠 `test_mode()` 恒假存根失效，release 仍编译 |
| dev/release 双份 `g_test_*` 声明 | dev 50 个名字 / release 33 个名字，共 107 个声明符 | `#if` 漂移的典型：加字段要改两处，漏一处编译失败/行为不同 |
| `phys_*`/`system_*` 头文件声明与实现 | `physics.h` 603 行、30+ 函数 | 上帝头，任何实现改动全项目重编 |
| 重复的“dev 测试态”复位逻辑 | `sandbox_teardown` 23 参数、11 个调用点（约 110 行样板） | 会话状态没有类型化，靠参数列表传递 |

**结论**：`#if` 本身不是问题，问题是 **测试 harness 与产品循环共享 `main()` 的局部变量和 4262 行控制流**。release 构建的“编译掉”是安全的（本次未构建 release，`docs/01` 已核实门控范围），但维护成本高。

---

## 4. 内存安全与鲁棒性（静态审查 + 实测）

| 问题 | 证据 | 严重度 | 说明 |
|---|---|---:|---|
| 64 体硬上限无检查 | `physics.c:790-795`、`1214`、`1648-1650`；13 处 `[64]` 栈数组 | **高** | `count>64` 会越界写栈；`system_integrate` 连 `nstate<64` 都没有 |
| 无积分体时误差范数 NaN | `physics.c:1346`（`sqrt(0/0)`），`err<=1` 永假 | 中 | “纯星历 + 无船”的 System 会空转 `max_steps=2e6` 次 |
| 存档写失败后解引用空指针 | 实测：`/tmp` 不可写时 `test_save` **Segmentation fault**（`11-environment`） | **高** | `save_read` 失败路径调用方未检查；库层错误契约不可靠 |
| 多处 `malloc/calloc` 未判 NULL | `prediction.c:266-267,299`、`physics.c:2049-2058`、`predworker.c:24-44` | 中 | OOM 时崩溃而非优雅失败 |
| `volatile` 跨线程取消标志 | `predworker.c:146-151`、`main.c` OptJob | 中 | C11 数据竞争；x86 实践可用 |
| 固定上限散落 | PRAAR 512 条目/63 字节名、重力模型 64、内核 12、战役 32 关/16 触发/4 动作/8 页、语言 191 字节、存档槽 320 | 中 | 超限时行为不一（截断/静默丢弃/拒绝），无统一错误模型 |
| 不安全字符串函数 | 仅 4 处 `strcat`（`main.c:1197-1198,3287-3289`），`starstr[16]` 最多 10 字节 | 低 | 当前安全，但无边界检查习惯 |
| 存档/配置 schema 无单一来源 | `docs/03` §10.6：`fuel` vs `fuel_kg`、`mass` vs `mass_now`；缺 `has_state`/球谐/`max_steps` | 中 | 改名/加字段易静默丢数据 |

---

## 5. 文档—实现漂移（README 是“愿望”，不是规格）

| README 声称 | 实际 | 影响 |
|---|---|---|
| 默认过热致死温度 2000 K（`README.md:749`） | `SHIP_SKIN_TEMP_MAX_DEFAULT = 2e8 K`（`physics.h:36`），热平衡上限 ~4293 K → **默认世界永远过热不死** | 玩法机制失效 + 文档误导 |
| Firing 面板有 THROTTLE 滑块与 thrust/Isp/Δv/TWR/燃烧时间读数（`README.md:243-245`） | 无滑块；这些 telemetry 字段在 `ui.cpp` 只写不读，读数只在 HUD（`render.c:454-540`） | 文档过期/功能回退待确认 |
| “Windows 上面板/透明/置顶编译掉”（`README.md:80`） | `Makefile.win` 仍编译 `ui.cpp` 与 6 窗口代码，只是 X11 专属分支被 guard | 文档错误 |
| 预测“同一确定性轨迹、亚米级一致”（`README.md:844-851`） | 实机按帧切片、预测一次积完整段、`h_initial=60` 每次重启 → 只在容差内一致；无测试逐点断言 | 过度承诺 |
| `view` 段含 Lagrange primary pairs（`README.md:700`） | `config.c:490-508` 只解析 5 个键，L 点主天体由 parent 自动推导 | 文档错误 |
| `make` 只需 3 个 apt 包（`README.md:15`） | 还需 `liblzma-dev`、`libx11-dev`、`pkg-config`、`python3`（`docs/01` §1.7） | 新环境首次构建必踩 |
| `make pack` 只打 config+lang（`README.md:33`） | 实际含 6 个 shader（`docs/01` §1.6） | 轻微 |

**评价**：README 质量其实很高（854 行，功能描述详尽），但它是“产品意图文档”而非“实现规格”；代码与文档之间没有 CI 校验。这在遗留项目中很典型，也说明**文档只能作为行为线索，不能作为验收标准**。

---

## 6. 测试健康度

### 6.1 覆盖地图

| 模块 | 有直接测试？ | 测试文件/方式 | 备注 |
|---|---|---|---|
| 积分器/力模型/事件/机动/RCS/姿态 | ✅ 强 | `test_physics.c`（1,473 行，120+ 检查） | 本次实测 **ALL PASSED**，8.18 s |
| 星历读取/多内核 | ✅ | `test_spk.c` + `test_real.c` | `test_real` 实测 0.57 s，ALL PASSED |
| 存档/PRAAR/历史编码 | ✅ | `test_save.c` | 实测 0.08 s，ALL PASSED（需 `/tmp`） |
| 战役/触发器/进度 | ✅ | `test_challenge.c` | 实测 0.03 s，ALL PASSED（需 `/tmp`） |
| 轨道根数/参考系/Ap-Pe | ✅ | `test_orbit.c`、`test_apsides.c`、`test_physics.c` | 通过 |
| 热键/设置 round-trip | ✅ | `test_hotkey.c` | 通过（需 `/tmp`） |
| 渲染（`render/gl/tex`） | ❌ | 无 | 640 行/324 判定点无单测 |
| UI 面板（`ui.cpp`） | ❌ | 无 | 2,559 行无单测 |
| 主循环/屏幕状态机 | ❌ | 仅 11 个 `--test-*` e2e | 需要真 GL 3.3 + SDL offscreen + `/tmp` |
| worker 线程 | ❌ | 无 | 只被 e2e 间接覆盖 |
| VFS 缓存、lang、camera、platform | ❌ | 无 | 小模块，但平台层风险高 |

### 6.2 测试质量问题

1. **POSIX 路径硬编码**：`test_hotkey/test_save/test_challenge` 硬编码 `/tmp/...`。在原生 Windows（MinGW 程序不做 MSYS 路径翻译）上：3 个测试失败，其中 `test_save` **段错误**。本次实测确认（见 `11-environment`）。
2. **“能量守恒”测试偏弱**：`test_physics.c:1057-1076` 的 2 体测试放在 **1 AU 圆轨道**上，1 年只走完约 0.2% 周期（周期约 580 年），所以能量漂移 5.12e-16 几乎是机器精度，**不能代表游戏实际 LEO 工况**。本次自建基准在 LEO 400 km、`h_max=100 s` 下实测 1 年相对轨道能量漂移 **2.16e-4**；不设步长上限时 **2.23e-3**（详见 `10`）。
3. **e2e 测试编译进产品二进制**：11 个 `--test-*` 用 SDL 事件注入驱动真实游戏循环，依赖 `saves/`、`/tmp`、帧计数、GL 3.3；脆弱但价值高。它们没有独立测试进程的隔离，任一残留状态会污染后续。
4. **无 sanitizer/CI**：没有 ASan/UBSan/valgrind 记录，没有 CI 配置（目录扫描确认），没有覆盖率统计。固定数组越界、OOM 路径、并发竞争都只能靠人工审查。
5. **测试通过 ≠ 规格正确**：例如 `test_real` 的“22 个月亮走内核”断言在 stderr 缓冲顺序上容易误读；`test_physics` 的 2 体能量测试给错了安全感。

---

## 7. 构建/资产/发布健康度

| 维度 | 现状 | 评价 |
|---|---|---|
| 构建系统 | 手写 GNU make（232+203 行），无 CMake/Meson | 可在 Linux/MSYS2 工作，但无依赖发现抽象、无 CI、无安装规则 |
| 依赖固定 | 仅 `Makefile.win` 固定 SDL2 2.32.10 / SDL2_ttf 2.24.0；ImGui/cJSON 无版本 pin 文件（只能读头文件） | 不可复现 |
| 资源可复现 | PRAAR salt 随机；release 不 strip、无版本号；`res*.dat` 不入库 | `make pack` 每次产物不同 |
| 数据完整性 | 3.35 GiB SPK 内核 + 241 MiB DDS 全部 gitignore；除 `de440s` 外下载地址/校验和未记录；Ceres/Vesta 带 Caltech 版权 | 仓库 clone 后无法运行真实场景 |
| 二进制资产史 | 1 个提交、无历史；`data/`、`assets/` 未入库（好事） | 无历史成本，但也无考古依据 |
| 许可证 | GPL-3.0（`LICENSE`），但 `src/` 无版权头/SPDX；字体/纹理/内核来源许可未集中记录 | 合规风险（尤其 DDS/内核） |
| 平台 | Linux 为开发主平台，Windows 靠 Linux 交叉编译；原生 Windows 构建未验证 | `platform.c` 已隔离，但 `main.c/ui.cpp` 有 X11 残留 |

---

## 8. 实测验证记录（2026-12-09，MSYS2 UCRT64 / GCC 16.2）

| 项目 | 结果 |
|---|---|
| 全量重编（core+tests，`-Wall -Wextra`） | **0 warning** |
| 8 个 headless 测试 | **8/8 PASS**（需先创建 `D:\tmp` 使 `/tmp` 可写） |
| `test_physics` | ALL PASSED，8.18 s（含 1 年 mixed 积分 3.85 s） |
| `test_real` / `test_apsides` / `test_orbit` / `test_spk` | ALL PASSED（0.57 / 0.04 / 0.04 / 0.02 s） |
| `test_save` / `test_challenge` / `test_hotkey` | PASS（0.08 / 0.03 / 0.06 s） |
| 失败模式复现 | 无 `/tmp` 时：`test_hotkey` 2 失败、`test_challenge` 10 失败、`test_save` **segfault** |
| 1 年 mixed 积分（仅 ship 被积、内核开） | 3.9–7.4 s（3 次重复，含机器负载波动；首次 3.85 s） |
| 90 天预测 / 360 天缓存 | 1.0–1.9 s / 4.0–7.4 s |
| 关闭球谐后的 1 年积分 | 约为开启时的 48–60% 耗时（即球谐占约 40–52%） |
| LEO 2 体 1 年能量漂移 | `h_max=100`：2.16e-4；`h_max=600` 或 0：2.23e-3 |
| 全 N 体积分（无内核、点质量）3 天 | 0.06 s；22 卫星回退模式 1 天 0.20 s |

---

## 9. 健康度记分卡

| 维度 | 等级 | 依据 |
|---|---|---|
| 数值正确性 | **A−** | 120+ 物理检查全过；能量漂移可解释；碰撞/加热事件停机正确 |
| 模块化 | **D** | `main()` 4,262 行；`physics.h` 上帝头；`UIState` 双向共享 |
| 可测试性 | **C+** | 核心有 3.3k 行测试；渲染/UI/主循环无单测；测试硬编码 `/tmp` |
| 内存安全 | **C−** | 64 体越界、OOM 未判、存档失败段错误 |
| 并发 | **C** | 快照/三缓冲设计好；`volatile` cancel 与手写 UI 锁是风险 |
| 构建/发布 | **D+** | 可用但不可复现、无 CI、无版本注入 |
| 可移植性 | **C** | `platform.c` 隔离好；core 经 `hotkey.h` 依赖 SDL；X11 残留 |
| 文档 | **C−** | README 详尽但多处漂移；无 ADR/设计文档（本目录是首次补齐） |
| 性能 | **B** | 单线程 1 年 LEO 积分 ~4 s、预测 ~1–2 s；渲染按需；无 GPU 计算 |
| 数据兼容 | **B** | 存档 forward/backward 兼容设计好；但 PRAAR 无迁移路径、`.hist` 非真正无损 |

**一句话结论**：**核心数值代码是资产，外壳与数据层是负债**。现代化应该“围着核心换壳”，而不是“推倒重来”；唯一值得重写核心的理由是长期精度/多船扩展，而不是代码语言本身。

## 10. 修复优先级（给 09 的输入）

| 优先级 | 事项 | 理由 |
|---|---|---|
| P0 | 拆 `main.c`：会话状态机 + 屏幕模块 + 控制器（warp/burn/auto-burn/pause/save） | 30.8% 代码、66% 的 `main()`；一切重构的前置 |
| P0 | 核心去 SDL（自有 keycode enum） | headless/可移植/可测试的基础 |
| P0 | 建立 CI + Linux/Windows 双平台构建 + `/tmp` 修复 + ASan/UBSan | 防止重构中回归；本次已复现平台差异 |
| P1 | `UIState` 改单向快照 + 命令队列；UI 单窗口（docking） | 消除 300 行共享协议 |
| P1 | 64 体上限、OOM、存档失败路径、球谐容量边界 | 真实崩溃/越界风险 |
| P1 | 配置/存档单一 schema + 迁移工具 | 消除三套表示 |
| P2 | 文档与实现对齐（2000 K、THROTTLE、Windows 面板、确定性声明） | 维护者认知成本 |
| P2 | 资源产物入库策略/制品库 + 版本 stamp + 确定性打包 | 可复现发布 |
