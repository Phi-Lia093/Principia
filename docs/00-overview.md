# 00 · 项目总览

> 范围：D:\Principia 全仓库（107 个 tracked 文件、1 个提交 `e336ed7 restore it`、无开发日志）。
> 目的：给“第一次接手的人”一张地图：这是什么、由什么组成、怎么跑起来、钱（复杂度/风险）花在哪。
> 详细证据见各专题文档；本文只做索引与全局判断。

---

## 1. 这是什么

一个 **n-body 太空飞行游戏**：C99 + SDL2 + OpenGL 3.3，真实太阳系（JPL SPK 星历 + 数值积分），自适应 Dormand–Prince RK45；时间默认冻结，按 `>` 逐档加速（×1、×10、…、×1e7）；永远显示预测的未来轨道；包含沙箱、战役、存档/读档、机动节点、AUTO BURN、RCS、参考系、轨道分析、Ap/Pe/AN/DN 标记、大气再入与过热/撞击死亡。

关键事实（都已在代码中核实）：

- **物理坐标**：始终在 HCI（太阳系质心惯性，JPL ICRF）中积分；渲染才做帧变换。
- **现实数据**：11 颗行星走 DE440s 内核；22 颗卫星/小行星走 9 个附加 SPK 内核；每颗天体同时带 J2000 初始状态，内核缺失/超时自动回退为数值积分（`physics.c:739-763`）。
- **不是 patched conics**：全 Newton 引力，含球谐非球形引力（J2…）、指数大气阻力/加热、有限推力燃烧。
- **时间**：只前进；没有倒带（`system_warp` 的 rewind 分支无生产调用者）。
- **单船**：数据模型支持多船，`main` 只维护一艘。
- **数据驱动**：场景/天体/战役/静态设置/语言/着色器全部来自 `config/`、`lang/`、`shaders/`，打包进 `res00.dat`；纹理进 `res01.dat`。

## 2. 数字画像

| 项 | 数值 |
|---|---|
| 语言 | C99（核心/渲染/壳）+ C++17（Dear ImGui 及 `ui.cpp`） |
| 自有源码 | 25 个 `.c/.cpp`（20,958 行）+ 25 个头文件（2,808 行）≈ **23.8k 行** |
| 最大文件 | `src/main/main.c` **6,452 行 / 325 KB**；其中 `main()` **4,261 行**（占文件 66%） |
| 第二/第三 | `ui.cpp` 2,558 行；`physics.c` 2,300 行 |
| 测试 | 8 个 headless C 测试（3,353 行）；11 个 `--test-*` 编译进游戏二进制的 e2e |
| 第三方 | SDL2/SDL2_ttf、OpenGL 3.3、liblzma、cJSON 1.7.19、Dear ImGui 1.91.8、DejaVuSans |
| 资产（工作副本，**未入库**） | SPK 内核 **3.35 GiB**；DDS 纹理 **241 MiB**；`res00/res01.dat` 不在此副本中 |
| 构建 | GNU make（Linux）+ Makefile.win（Linux→Windows 交叉）；无 CMake/CI |
| 平台 | Linux 为开发主平台；Windows 交叉编译；原生 Windows 构建在本次工作中已验证（见 `11`） |

## 3. 模块地图

| pack | 文件/行数 | 职责 | 详述 |
|---|---|---|---|
| `core/` | 18 文件 / 9,105 行 | 物理/积分、预测、优化器、星历、配置、存档、PRAAR、VFS、参考系、Ap/Pe、轨道根数、trail、相机、战役、i18n、热键、平台层 | `03` `04` `05` |
| `render/` | 4 文件 / 2,553 行 | GL 3.3 视口、HUD/标记/覆盖层、DDS 纹理、GL 入口加载 | `06` |
| `ui/` | 1 文件 / 2,558 行 | 6 个独立 ImGui 面板窗口（独立 UI 线程、软件渲染器） | `06` |
| `worker/` | 1 文件 / 288 行 | 后台预测线程（快照进、三缓冲结果出） | `04` `07` |
| `main/` | 1 文件 / 6,452 行 | 入口、8 个屏幕/模式、输入、warp/燃烧/AUTO BURN 控制器、存档 UI、e2e harness | `06` |
| `test/` | 8 文件 / 3,353 行 | 无 SDL 的单元/集成测试 | `02` |
| `tools/` | 6 Python + `mkpak.c` | 数据生成（bodies/gravity/scenario/checkpoints）、资源打包 | `02` `03` |
| `config/`、`lang/`、`shaders/` | 6 JSON + 2 lang + 6 GLSL | 静态数据源，打包进 `res00.dat` | `03` |
| `data/`、`assets/` | 10 个 SPK、33 个 DDS | 星历与纹理（gitignore） | `02` `03` |

## 4. 运行时架构（4 条线程）

```
主线程 (SDL + GL)  ── 事件/输入 → 控制器 → system_integrate → 预测请求 → render_frame
      │ 共享 UIState(mutex)                │
      ▼                                     ▼
UI 线程 (SDL_Thread)               预测线程 (SDL_Thread)
6 个独立窗口 + 软件渲染器           深拷贝快照 → prediction_compute → 三缓冲结果
      ▲                                     │
      └──── 事件转发 ───────────────────────┘
                              优化线程 (按需 SDL_Thread)：深拷贝 + plan_optimize + 进度/取消
```

无共享可变世界状态：预测/优化都走“深拷贝快照 → 结果拷贝回主线程”；唯一的双向共享是 300 行的 `UIState`。详见 `07`。

## 5. 启动到飞行的主线

1. `main()` 解析 CLI/env（dev 构建）→ 挂载 `res00.dat`（VFS）。
2. `settings_load`（外部 `settings.json`：语言 + 热键）→ 打开 GL 3.3 窗口。
3. `config_load("config/solar_system.json")` → `System`（bodies + ship + integrator/view config）。
4. 打开 SPK 内核集（10 个，mmap）→ 刷新 J2000 星历 → 建立参考系树/燃烧帧列表。
5. 主菜单（沙箱/战役/设置/退出）→ 创建世界/发射屏/读档 → 沙箱会话。
6. 沙箱：启动预测 worker + UI 线程；每帧 输入→姿态→warp 决策→积分→事件→预测→UIState→渲染。
7. 存档：PRAAR 世界归档（每存档点 `.state` JSON + `.hist` 差分轨迹，LZMA+XOR+CRC）。
8. 退出/死亡/切回标题：保存 `latest`、拆线程/窗口、回主菜单或 `_spawnl` 重启进程（F9 路径）。

## 6. 必须知道的 12 个不变量（重实现时先抄这些）

1. 物理在 **HCI** 中；单位 SI（m、m/s、s、kg、rad）；时间 `sim_time` 从 `epoch_jd` 起算；SPK 用 TDB。
2. **星历体不是状态变量**：不进 RK 状态向量，按 RK stage 的新鲜度分级查询内核（`physics.c:811-814,1557-1600`）。
3. **只有 ship 被积** 的默认混合模式；内核缺失才回退（并 `fprintf` 一次警告）。
4. 积分器：DOPRI5、`sc=atol+rtol|y|`、`h=0.9·he·err^(−0.2)` 夹 [0.2,5]、FSAL、`h_max` 固定 + `0.02T` 局部上限 + 1 天上限（`physics.c:1195-1206,1279-1356`）。
5. 机动节点是**居中有限燃烧**：燃烧中点对准节点时刻；节点开始即标 `executed`（跨 warp chunk 幂等）；无发动机则瞬间冲量。
6. **预测与实机共用同一积分器**；预测在副本上跑，只回写“解析后的冲量 + coast 分析”，不推进实机。
7. 预测缓存 = `horizon × prediction_cache_mult`（默认 4），显示窗口在缓存内滑动；worker 三缓冲。
8. trail 与积分步**解耦**：自适应记录网格 + 达上限时 Douglas–Peucker 抽稀；全天体共享时间网格（帧/Ap-Pe 依赖它）。
9. 死亡事件**停机在事件时刻**：撞击 14 次二分到表面；过热把温度停在极限值；`sim_time` = 实际到达时间。
10. 存档 = PRAAR 容器 + 每存档点 `.state`(JSON, `save_version=2`) + `.hist`(差分)；读侧忽略未知键/缺省默认/拒绝未来版本；球谐模型按 body 名重挂。
11. 资源 = `res00.dat`（config/lang/shaders，LZMA+XOR）+ `res01.dat`（DDS，仅 XOR）；VFS 先归档后磁盘。
12. dev/release 由 `PRINCIPIA_DEV` 切换；release 编译掉全部 CLI/env/`--test-*`/bench（`build.h`）。

## 7. 已知最重要的问题（Top 10，详见 `08`）

1. `main()` 4,261 行，8 个屏幕、6 套控制器、11 个 e2e harness 内联 → 不可测、难改。
2. `UIState` 300 行双向共享协议 + 6 个独立软件渲染窗口 → UI 层最脆弱。
3. `physics.h` 上帝头 + `System` 混合“世界状态/scratch/星历/anchor” → 不可安全复制/序列化。
4. `core` 经 `hotkey.h` 传递依赖 SDL → headless/可移植性受损（MinGW 上测试需 `-DSDL_MAIN_HANDLED`）。
5. 64 体硬上限无检查（13 处 `[64]` 栈数组）→ >64 体越界写栈。
6. 默认过热死亡不可达（`2e8 K` vs 平衡上限 ~4,293 K，README 却称 2000 K）。
7. 存档写失败路径可段错误（本次在无 `/tmp` 的 Windows 上复现）。
8. 测试硬编码 `/tmp`；3 个测试在原生 Windows 失败/崩溃。
9. 资源 3.35 GiB 未入库、来源/许可/校验和缺失；PRAAR salt 随机 → 构建不可复现。
10. README 与实现多处漂移（THROTTLE 滑块、Windows 面板、确定性声明、view 键、依赖清单）。

## 8. 结论（给决策者）

- **核心数值代码是资产**：2,300 行、0 warning、120+ 断言、性能足够（1 年 LEO 积分约 4 s），不值得为语言重写。
- **外壳/UI/数据层是负债**：30.8% 代码在 1 个文件、1 个 4,261 行函数；UI 是 6 窗口 + 300 行共享结构。
- **推荐路线**：保留 C 核心（升 C11 + 明确 ABI + 硬化），用 Rust + egui/serde/zstd 重写外壳、UI、数据层与工具；分阶段 strangler 迁移，黄金轨迹/存档/截图做差分验证。
- **最重要的数值升级不是换语言**：事件求根、能量/角动量监控、可选 IAS15，才是长期精度问题的正解。

详细论证见 `10-integrator-decision.md`；**v2 的权威执行计划已切换为 [`12-reset-plan.md`](12-reset-plan.md)**（本节的“渐进式”建议由它取代，`09` 保留为历史备选）。
