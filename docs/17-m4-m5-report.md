# 17 · M4/M5 验收报告（渲染 + HUD + 飞行/预测/节点）

> 日期：2026-12-11。里程碑：M4（3D 渲染 + HUD）与 M5（飞行 + 预测 + 节点），见 [12-reset-plan](12-reset-plan.md) §10。
> 结论：**M4/M5 通过**。真实 GL 3.3 渲染与 HUD 可用；飞行计划、居中有限燃烧、warp-to、后台预测、轨道/参考系面板和节点编辑已接通；预测与实机在 1 km 内一致（coast 221 m、plan 232 m、燃烧计划 515 m），M1 黄金 6/6 继续通过，`frames.csv` 16 行 bit-exact。
> 长期记录：后续里程碑不要删除本文，只在文末追加。

---

## 1. 交付物

| 区域 | 文件 | 说明 |
|---|---|---|
| 轨道数学 | `crates/astro/**` | 轨道要素/TNB/Frenet、HCI/ECI/ECEF/MCI/MEO/SEL1–5、Lagrange；27 测试 |
| 渲染器 | `crates/render/**` | glow GL 3.3：impostor 球、恒星、大气、土星环（程序化）、对数深度、颜色线轨迹/标记；30 测试 + 真实 GL smoke |
| 飞行/预测 | `crates/sim/src/{flight,prediction,frames}.rs` | 计划节点、精确 TNB、居中有限燃烧、warp-to、coast/plan 预测、后台 worker、参考系适配 |
| App/UI | `crates/app/src/game.rs`, `crates/ui/src/hud.rs` | InGame 3D 画布 + 透明 HUD、相机、计划面板、warp/pause、油门/跟随 |
| 截图 | `tests/golden/screenshots/m4_ingame.png`, `m5_burn.png` | 真实 GL 帧（地球 + 大气 + 轨迹 + HUD + 计划节点；m5 为烧后） |

## 2. 运行/复现

```bash
# 正常游戏（默认从 LEO 场景开始，warp-to 节点、Add node 编辑）
cargo run --release -p principia-app

# 截图/演示（真实窗口 + 3D + HUD；--demo-node 在 T+1800s 加一个 100 m/s 顺行节点）
cargo run --release -p principia-app -- --screenshot tests/golden/screenshots/m4_ingame.png --frames 30 --screen ingame --demo-node

# 参考系：--frame HCI|ECI|ECEF|MCI|MEO|SEL1..5
cargo run --release -p principia-app -- --screenshot D:/tmp/eci.png --frames 30 --screen ingame --frame ECI
```

游戏内：Add node → 选中节点编辑 Burn time / Δv T/N/B → Warp to node（自动 coast、居中有限燃烧、继续）；Space 暂停；Warp +/-；手动油门（顺行）。

## 3. 测试/验收结果

| 检查 | 结果 |
|---|---|
| `principia-astro` | 27/27（含 golden `03_node_burn/plan.json` 的 TNB 解析 ≤1e-6 m/s；`frames.csv` 无 ephem 子集 bit-exact） |
| `principia-render` | 33/33（新增轨迹几何回归：合成 1000 点 LEO 环、分隔/抽稀；+ 相机/投影/对数深度/场景/着色器）+ 真实 GL 3.3 smoke 无 GL 错误 |
| `principia-sim` frames | `frames.csv` 16 行 **bit-exact**（10 个 live 帧 + HCI/ECI/MCI 惯性地 trail） |
| M5 coast 一致性 | 2 天预测终点 vs live **220.8 m**；vs v1 golden trajectory **221.7 m** |
| M5 plan 一致性 | 2 天带 100 m/s 节点：预测终点 vs live **232 m**；解析 |dv|=100.000 |
| M5 有限燃烧 | `dv_used=304.138`（golden 304.14）；计划预测 vs live **515 m** |
| M5 TNB | `T=v̂` 误差 0；`|T×N|=1`；v1 弦速度顺行偏差 **2.52°**（D022，记录不复制） |
| 90 天预测 | 361 点保持在 **6780 km** 地球半径内（无逃逸/发散） |
| 预测 worker | 后台线程返回结果；UI “computing/ready” |
| app auto-warp | 计划节点自动 warp→燃烧完成，`dv_used=100.000` |
| M1 黄金回归 | 6/6 仍通过（D017 口径） |
| app 性能 | release 600 帧（含启动/90 天预测/3D/HUD）墙钟 **4.75 s ≈ 126 fps**（本机；非正式 GPU 基准） |

### 轨迹渲染修正（联调发现）

联调时发现 InGame 预测轨迹被画成一条跨屏长线：app 用“当前时刻”的 frame basis 变换了**所有**预测样本。HCI/ECI 是惯性的，90 天 LEO 预测在 HCI 中是地球公转的 2e11 m 弧；在 ECI 中若用 t0 的地球位置也会偏出。修正：

- 默认 InGame 视口使用 **ECI**（有地球的场景）；
- history 记录样本时间；预测/历史/标记按**各自样本时刻**做 frame 变换（`principia_sim::frames::transform`）；
- 渲染器侧补充了合成 LEO 环的 headless 轨迹几何回归（renderer 本身无 bug，见 render-m4 报告）。

修正后轨迹为地球周围的闭合环（`m4_ingame.png`）；`m5_burn.png` 是 `--demo-node --demo-warp` 自动执行 100 m/s 节点后的状态（dv_used=100，Ap/Pe 抬升）。

![M4/M5 in-game](../tests/golden/screenshots/m4_ingame.png)
![M5 burn](../tests/golden/screenshots/m5_burn.png)

## 4. 功能对照

| M4 计划 | 状态 |
|---|---|
| 球体 impostor / 轨迹 / 大气 / 土星环 / 对数深度 | ✅（土星环为程序化 alpha 带，无 DDS） |
| 相机轨道/缩放/跟随 | ✅（鼠标拖拽/滚轮/Follow ship 勾选） |
| HUD 速度/Δv/高度/温度/Ap-Pe/AN-DN/节点标记 | ✅ 文本 + 画布节点/落点标记；Ap/Pe 画布标记未画 |
| 截图回归 | ⚠️ 真实 GL 基准图 + 手动对比，无自动像素门禁 |
| 60 fps @1280×800 | ✅ 本机 ~126 fps（含启动/预测开销） |

| M5 计划 | 状态 |
|---|---|
| warp 档位 / warp-to | ✅ 离散档位；无平滑过渡动画 |
| 节点插入/编辑/删除 | ✅ UI + 计划排序 |
| 居中燃烧 | ✅ 有限燃烧、warp-to 自动执行 |
| 预测 worker | ✅ 后台线程、90 天 600 s 采样 |
| 轨迹缓存滑窗 | ⚠️ history 4096 点上限；预测整段重算，未滑窗 |
| 参考系/Ap-Pe/AN-DN | ✅ 参考系变换 + 轨道要素 HUD |
| A.S.S./主引擎/RCS | ❌ M4/M5 未接物理；M5.7 实现（无姿态、RCS 平移） |
| 手动油门 + RCS | ⚠️ 油门顺行加速可用；RCS 开关未接物理 |
| 发射→LEO | ⚠️ 起点为 LEO；无地面发射上升段 |

## 5. 决策/偏差

- **D022**：v1 预测轨迹/节点轴来自抽稀轨迹的弦速度（2.52° 偏差），M5 用精确实时 TNB；v1 预测 CSV 内部不自洽，不作为逐行 oracle；用 live/golden trajectory/解析冲量验收。
- **D023**：astro 参考系 + 渲染栈；旋转系轨迹用当前 basis 近似；截图/性能基准。
- **D024**：LEO 起点、A.S.S./RCS、Ap/Pe 画布标记、滑窗缓存、warp 平滑、DDS 纹理、自动截图门禁等偏差/延后。

## 6. 已知限制

- InGame 起点是场景 LEO，没有发射台/上升段；无战役/多船（v2 决策）。
- RCS/姿态控制未接物理；手动油门仅沿顺行方向。
- 旋转参考系中历史/预测轨迹使用当前 frame basis（不是逐点历史 basis），适合视觉不适合精密测量。
- 预测为全段 90 天、600 s 采样；高 warp 时 UI 可能短暂显示旧预测（“computing”）。
- 土星环程序化、无 DDS 表面纹理；大气为视觉壳。
- Linux/macOS 窗口/GL 未在本机验证（CI 只编译）；截图回归为手动。

## 7. M6 交接

- 存档：多存档点/自动 `latest`/F5-F9；接入现有 Saves UI；预测/计划状态从存档恢复。
- 世界管理/打包：`xtask package`、release zip、资产/文档。
- 全功能 e2e + 手动清单（30 分钟飞行、存档往返、语言切换）。
- 可选的 M4/M5 增强：DDS 纹理、Ap/Pe 画布标记；RCS/A.S.S. 已在 M5.7 设计（docs/21），不再算可选增强。

---

## 8. 追加记录

## 9. 后续插入（2026-12-11）

- **M5.6 轨道/预测线平滑**（下一轮第一优先）：当前轨迹仍是 600 s 采样 + 原始折线；设计见 [docs/19](19-trail-smoothness.md)。已修复 frame 基底错配导致的跨屏长线（per-sample frame + 默认 ECI）。
- **M5.5 游戏内 UI/HUD 与真 Principia 1:1**：本轮完成对照设计 [docs/18](18-ui-hud-principia-parity.md)；实现分 a–f 子阶段，优先于 M6。
## 10. 玩法/实时管线设计追加（2026-12-12）

- **M5.6 实时轨迹/预测管线**：[docs/22](22-realtime-trajectory-pipeline.md)（推翻旧 600 s 全量重算；C¹ Hermite + 屏幕自适应 + 异步单槽 + 缓存/裁剪 + 计划增量）。
- **M5.7 A.S.S./飞行模型/玩法循环**：[docs/20](20-gameplay-loop.md)、[docs/21](21-ass-attitude-flight.md)（**瞬时推力矢量、无姿态动力学/navball** + 主引擎/RCS + 有限燃烧 + AUTO BURN + 盲点火）。
- 研究依据：`docs/research/principia-pipeline-notes.md`、`docs/research/mechjeb-ass-notes.md`、`docs/research/old-attitude-notes.md`。
## 11. M5.6 实时轨迹/预测管线（2026-12-12 实现）

- **轨迹平滑**：renderer 对轨迹做 C¹ Catmull-Rom + 屏幕空间自适应细分（12 px 段长/0.35 px 弦高），再 1 px 抽稀；新增粗轨道（12 点/圈）回归测试。
- **预测采样**：`sample_dt=0` 默认按中心体角速率约 12°/样本（LEO 实测最大 184.8 s，旧 600 s），显式 `sample_dt` 保留给测试。
- **异步单槽 worker**：新请求覆盖待处理请求，结果只保留最新；不再排队陈旧预测。
- **app**：去掉每 2 s 全量重算；旧预测复用/裁剪，整条过期仍保留旧曲线；预测将过期后台刷新；燃烧结束 re-anchor。
- **warp 帧预算**：每帧 ≤4 ms、≤64 个 ≤50 000 s 积分片，剩余进入 backlog；最高 warp 600 帧约 86 fps（含启动/预测）；极端 warp 暂停长预测刷新并把显示点抽稀到 ≤4096，无 >1 帧 hitch。
- **截图**：`tests/golden/screenshots/m56_zoom.png`（2e7 m ECI）。
- **剩余**：带速度 Hermite、计划增量、独立 sim 线程、点火短 horizon、持久 VBO（docs/22 §13）。
## 12. M5.7 A.S.S./主引擎/RCS（2026-12-12 实现）

- `sim::steering`：A.S.S. 目标（PRO/RETRO/NORMAL±/RADIAL±/NODE/TARGET/CUSTOM）、主引擎/RCS 模式、RCS 六轴（LOCAL ORBITAL 或当前导航 frame）、目标解析/加速度。
- `Flight.auto_execute`：app 关闭自动节点执行，改为玩家/AUTO BURN 显式控制。
- App：主引擎推力沿 A.S.S. 方向瞬时切换（点火中亦可）、手动油门、RCS 六向平移（W/S/D/A/Shift/Ctrl）、`Warp to node`、`Execute node`（AUTO BURN）、节点执行一次。
- UI：浮动 **A.S.S.** 面板（MAIN/RCS、目标网格、OFF/CLEAR、NODE、throttle、RCS 轴、AUTO 进度/倒计时、Execute node）；飞行计划增加 Execute node；HUD 显示方向/模式/AUTO；无 navball。
- 测试：`sim` steering 3 个；app 手动 A.S.S./RCS、AUTO BURN 测试；全工作区测试/clippy 绿。
- 截图：`m4_ingame.png`、`m5_burn.png`、`m57_burn.png`。
- 剩余：M5.5 其余窗口、A.S.S. TARGET/ADVANCED UI、控制状态存档（M6）、AUTO BURN 精度/有限燃料。
## 13. M5.5 核心窗口（2026-12-12 实现）

- 浮动窗口体系：Main / Flight plan / A.S.S. / Orbit analysis / Reference frame；顶部按钮开合，窗口可拖动/缩放/关闭；`--windows LIST` staging 便于截图。
- Main：history 点数、prediction horizon、frame、A.S.S. 目标摘要。
- Flight plan：节点列表、Add/Delete/Warp/Execute/A.S.S. NODE、节点时间、Δv T/N/B、燃烧时长/点火时刻、plan length。
- Orbit analysis：a/e/i/RAAN/argp/period/Ap/Pe/AN/DN 的 live osculating 表（intervals/graphs 后续）。
- Reference frame：HCI/ECI/ECEF/MCI/MEO/SEL1–5 选择 + RCS frame 选项/描述。
- A.S.S.：M5.7 面板保留。
- 截图：`m4_ingame.png`、`m5_burn.png`、`m57_burn.png`、`m55_orbit.png`。
- 剩余：OrbitAnalyser graphs/recurrence、marker caption/declutter、窗口位置持久化、DifferentialSlider、TARGET/ADVANCED UI。