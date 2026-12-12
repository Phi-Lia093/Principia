# 20 · 游戏玩法循环与 HUD/UI 交互设计

> 日期：2026-12-12（按用户最终约束修订）。目标：把 v2 从"能看/能点节点"变成**可玩**的纯轨道力学游戏。权威参考：真 Principia（飞行计划/预测/参考系）+ 旧项目（A.S.S./主引擎/RCS 手感）+ MechJeb（A.S.S. 面板交互）。具体实现见 [21 A.S.S./推力/主引擎/RCS](21-ass-attitude-flight.md) 与 [22 实时轨迹管线](22-realtime-trajectory-pipeline.md)；窗口 1:1 见 [18](18-ui-hud-principia-parity.md)。

---

## 1. 核心体验

> 玩家是一艘单船的飞行员/任务规划师：在真实星历与高精度摄动下，**规划一次机动 → 时间加速到点火窗口 → 在 A.S.S. 里选择推力方向 → 实时点火/节流/关机 → 观察真实轨道变化 → 继续规划**。

- 没有地面发射段（v2 起点 LEO，D024）；没有大气飞行/着陆。
- 核心资源是**时间、Δv、推力方向/油门**；v2.0 无姿态动力学、无限燃料（与旧项目一致）。
- **A.S.S. = 推力矢量开关**：点哪个方向，主引擎推力就瞬间指向哪个方向；点火中切换也立即生效。没有"船慢慢转过去"。
- **RCS = 手动平移微调**：独立模式，WASD/Shift/Ctrl 六向推进，方向对应当前坐标系，不是船体姿态。
- 手动飞行与 AUTO BURN 并存：AUTO 只是替玩家按节点设置方向/油门；玩家可以随时点其它 A.S.S. 方向覆盖。
- **实时物理**：点火期间引擎推力沿 A.S.S. 当前方向真实积分；预测与实机分离，实机才是真相。

---

## 2. 游戏循环状态机

```
        ┌──────────────┐
        │  PLAN/COAST  │◄──────────────┐
        │ 编辑节点/预测 │               │
        └──────┬───────┘               │
               │ Warp to node          │
               ▼                       │
        ┌──────────────┐               │
        │    WARP      │               │
        │ 减速到点火窗口│               │
        └──────┬───────┘               │
               │ 到点火时刻             │
               ▼                       │
        ┌──────────────┐               │
        │   IGNITION   │               │
        │ A.S.S. 方向/油门│              │
        └──────┬───────┘               │
               │ Burn                  │
               ▼                       │
        ┌──────────────┐               │
        │    BURN      │               │
        │ 实时物理/可切向│               │
        └──────┬───────┘               │
               │ Cutoff                │
               ▼                       │
        ┌──────────────┐               │
        │  POST-BURN   │───────────────┘
        │ 核对轨道/建节点│
        └──────────────┘
```

### 2.1 PLAN / COAST

玩家可以：

- 在轨道/地图视图观察当前轨道、预测轨迹、下一次节点；
- 在任意位置/时间插入节点（默认 T+1h，可在近地点/远地点/AN/DN 快速插入）；
- 编辑节点：时间、Δv 分量（顺行/法向/径向，或精确 T/N/B）、有限燃烧时长/点火时刻；
- 观察计划轨迹（plan）与当前实机预测（live）两条线；
- 删除/复制/重排节点；warp 到节点、近地点、远地点、AN/DN 或指定时间；
- 选择参考系（HCI/ECI/ECEF/MCI/MEO/SEL…）与目标天体。

**手感**：编辑节点后预测应在 1–2 帧内开始更新，但不得卡住渲染；旧预测线可短暂保留/淡出（见 docs/22）。

### 2.2 WARP

- `Warp to node` 目标 = **点火开始时刻**（可提前 1–3s 让玩家观察），不是节点中心时刻。
- 抵达后自动降到 1×；A.S.S. 自动设为 `NODE`（或保持玩家上次方向，设置可配）。
- 不需要"对准/等待姿态"；到点即可点火。HUD 显示 `T−` 倒计时、`IGNITE` 可用。
- 若 warp 目标已过：立即进入 READY 或标记 missed（可配置）。

### 2.3 IGNITION / BURN

- 节点是**有限燃烧**：节点时刻是燃烧中心；点火时刻 = 中心 − 半个燃烧时长。
- 主引擎推力方向 = A.S.S. 当前选中的方向（瞬时）；推力大小 = 油门 × 最大推力。
- **点火中切换方向**：玩家点 RETROGRADE/NORMAL 等，下一物理步推力方向即改变；轨道/预测随之变化。AUTO BURN 会显示 `MANUAL VECTOR` 但仍按剩余 Δv 节流/关机（可配置为直接取消 AUTO）。
- 油门：
  - 手动：`Z` 全油门、`X` 关机、`Shift/Ctrl` 微调（或滑块）；
  - AUTO BURN：按剩余 Δv/时间节流，最后 taper；
  - 玩家输入优先。
- HUD：点火倒计时、燃烧进度、剩余 Δv、当前油门/TWR、A.S.S. 方向、预计关机时刻、`CUTOFF` 提示。
- **燃烧期间 1×**（实时物理）；不做姿态对齐，所以不需要为了转向而降 warp；但高 warp 下点火仍禁用。

### 2.4 CUTOFF / POST-BURN

- 自动：dv_remaining ≤ 0.05 m/s 或到达关机时刻，油门 0，解除 AUTO，清除/标记节点。
- 手动：玩家松油门/关机；节点不自动删除，玩家可核对。
- HUD 显示"实际 vs 计划"：Ap/Pe/Inc 差、剩余 Δv。
- 玩家可以立即用当前状态建立新节点，或继续 warp。

### 2.5 盲点火（无节点）

- 玩家不做节点，直接：
  1. A.S.S. 选方向（PROGRADE/RETROGRADE/NORMAL±/RADIAL±/TARGET/自定义）；
  2. 油门点火；
  3. HUD 实时显示轨道变化/预测；
  4. 手动关机或设置 Δv 预算（可选）。
- 盲点火后仍可创建节点；不要求节点存在。
- 用途：紧急修正、试飞、演示、自由玩法。

### 2.6 RCS 微调

- 主引擎/RCS 是互斥模式，`R` 切换（参考旧项目）。
- RCS 模式：主引擎关闭；W/S/A/D/Shift/Ctrl 六向平移推进，方向**永远对应当前导航 frame**（默认 LOCAL ORBITAL：W/S prograde/retrograde，A/D anti-normal/normal，Shift/Ctrl radial out/in；切到 ECI/ECEF 等时轴随之切换），**不是船体姿态**。
- RCS 用于小范围轨道修正、编队/接近（未来）、盲点火微调；不改变 A.S.S. 推力方向。
- 高 warp 下 RCS 输入清空；RCS 仅在 1×/暂停解除时生效。

---

## 3. 节点编辑器（Node Editor）

### 3.1 插入

- 地图/3D 视图中 `+` 在当前时间、近地点、远地点、AN、DN、指定 T+ 插入；
- 默认节点：T+1h（若在轨道上则取下一个近地点/远地点）、Δv=0；
- 节点有序列表（时间排序），选中一个高亮；地图 marker 可拖拽改时间（吸附到整秒/整分，可关）。

### 3.2 字段

| 字段 | 语义 | 单位/默认 |
|---|---|---|
| Burn time / T+ | 节点**中心**时刻（有限燃烧） | 秒/日期，默认当前+3600s |
| Δv Prograde | 顺行分量（KSP 习惯） | m/s，默认 0 |
| Δv Normal | 法向分量（+ 为 north） | m/s，默认 0 |
| Δv Radial | 径向分量（+ 为 outward） | m/s，默认 0 |
| 精确 T/N/B | 切换到 Principia 的切向/法向/副法向，显示换算 | m/s |
| Burn duration | 由 |Δv|、推力、质量估算的有限燃烧时长 | 自动，只读/可覆盖 |
| Ignition time | 中心 − duration/2 | 自动 |
| Finite burn | 有限燃烧/瞬时冲量 | 默认有限 |
| Reference frame | 节点显示/编辑所在 frame（默认 plotting frame） | ECI 等 |

- 输入用 DifferentialSlider（滚轮调数位/↑↓/Enter），越界橙色提示；拖动大范围。
- 显示实时 Δv 矢量、TNB 方向、预计关机轨道；"Snap to prograde/retrograde/normal/radial" 按钮。
- 节点编辑后**立即**重算该节点及之后的计划段（见 docs/22 §5.2），前面的段保留。

### 3.3 操作

- `Warp to node`：warp 到点火开始（可提前 1–3s）。
- `Execute node`：AUTO BURN（自动设 NODE 方向→点火→节流→关机）。
- `A.S.S. NODE`：只把 A.S.S. 设为节点方向，不自动点火（手动玩家用）。
- `Delete` / `Duplicate` / `Clear all`。
- 节点完成/取消后保留历史标记（可配置）。

---

## 4. A.S.S. 面板（详见 docs/21）

- **不设 navball**；A.S.S. 面板就是全部方向 UI。
- 模式：`MAIN ENGINE` / `RCS`（R 切换）。
- 主引擎模式：
  - 方向按钮（点击即设推力矢量）：
    ```
          NORMAL+
    RADIAL- PROGRADE RADIAL+
          NORMAL-
          RETROGRADE
    ```
  - 顶行：`NODE`、`TARGET+`、`TARGET−`、`OFF/CLEAR`；
  - `ADVANCED`：frame 下拉 + 方向/自定义矢量；
  - 当前方向/矢量读数、油门。
- RCS 模式：显示 6 轴标签（W/S/A/D/Shift/Ctrl 对应轴），主引擎禁用，A.S.S. 方向按钮灰显。
- 点击方向 = 立即设 `thrust_dir`；点火中亦可；无对齐/角速度/误差。
- A.S.S. 快捷条常驻 HUD 底部（PRO/RETRO/NORMAL±/RADIAL±/NODE），点击等价于面板按钮；**不是 navball**。

---

## 5. 时间与控制

### 5.1 时间加速

- 档位：1×, 5×, 10×, 50×, 100×, 1000×, 10000×, 100000×（可配）；暂停/继续。
- 规则：
  - **主引擎点火期间 1×**（实时物理）；不需要姿态对齐；
  - 有轨 warp 时主引擎/RCS 不点火；warp-to 节点在点火前自动降 1×；
  - warp-to 目标：节点点火时刻、近地点、远地点、AN/DN、指定 T+、目标天体接近；
  - 用户手动停止优先，AUTO 不重新拉起。
- 显示：时间、日期、warp 倍数/目标、预计到达剩余时间。

### 5.2 键鼠（默认，可重绑定）

| 操作 | 键 |
|---|---|
| 暂停 | Space |
| warp +/− | `.` / `,` |
| 切换 MAIN/RCS | R |
| 主引擎全油门/关机 | Z / X |
| 主引擎微调 | Shift+Z / Ctrl+X |
| A.S.S. 方向 | 1=PRO, 2=RETRO, 3=NORMAL+, 4=NORMAL−, 5=RADIAL+, 6=RADIAL−, 7=NODE, 0=OFF |
| RCS 平移 | W/S/A/D + Shift/Ctrl（按住） |
| 地图/轨道视图 | M |
| 面板 | F1 Main / F2 Flight plan / F3 A.S.S. / F4 Orbit / F5 Frame |
| 节点 | N 插入；Delete 删除 |

窗口内文本输入/滑块获得焦点时不触发全局键；RCS 键在窗口焦点下仍可用（读物理键盘状态）或按设置。

---

## 6. HUD 布局

```
┌─────────────────────────────────────────────────────────────────────┐
│ T+ 00:12:34  ×1000 → node  [PAUSED]  Frame: ECI  Target: Earth     │  顶栏
├──────────────┬───────────────────────────────────┬──────────────────┤
│ ORBIT        │                                   │ ENGINE           │
│ Ap/Pe/Inc    │          3D / MAP VIEW            │ Mode: MAIN       │
│ e/period     │      trajectory + markers         │ Thrust 78%       │
│ Δv left      │                                   │ TWR 0.42         │
│ NODE 2 T−    │       [burn guidance overlay]     │ Δv used 120 m/s  │
│              │                                   │ A.S.S.: PROGRADE │
│              │                                   │ vec (ECI) …      │
│              │                                   │ [RCS axes if RCS]│
├──────────────┴───────────────────────────────────┴──────────────────┤
│ [MODE MAIN/RCS] [throttle]   PRO RET N+ N− R+ R− NODE   [warp −/+]  │  底栏
│ [Warp to node] [Execute node]  A.S.S. direction buttons (no navball)│
└─────────────────────────────────────────────────────────────────────┘
```

- **顶栏**：任务时间/日期、warp 状态、暂停、当前 frame、目标、任务状态。
- **左栏**：轨道遥测（Ap/Pe/Inc/e/周期/中心体）、下一个节点倒计时、剩余 Δv；可折叠。
- **右栏**：引擎模式/油门/TWR/质量/Δv used/温度、A.S.S. 当前方向/矢量（文字/数值）、RCS 轴状态。
- **底栏**：模式指示、油门、warp、A.S.S. 快捷方向按钮、warp-to/execute；**无 navball**。
- **中央 overlay**（仅点火相关）：`IGNITE → BURN → CUTOFF`、倒计时、燃烧进度、剩余 Δv；方向切换不高亮动画（瞬时）。
- **地图视图**：轨迹线（history/prediction/plan coast/burn/target）、Ap/Pe/AN/DN/approach/impact markers、节点 trihedron、目标线。
- **节点 marker**：编号/Δv/时间；选中显示 TNB 轴；可拖拽改时间。
- 颜色沿用旧项目 TNB 三色与 KSP/Principia 风格；单位排版按 docs/18 §4.4。

---

## 7. 飞行模型基线（v2.0）

| 项 | v2.0 基线 | 后续 |
|---|---|---|
| 平移状态 | C 内核 6 自由度 RK45（保留） | 同 |
| 姿态 | **不存在**；无 q/ω/力矩/反作用轮 | 不做（用户明确） |
| 主引擎 | 推力沿 A.S.S. 当前方向；`a=u·T/m`；油门 | 有限燃料/Isp |
| A.S.S. | 推力矢量选择器；点击/快捷键瞬时切换 | 更多目标模式 |
| RCS | 平移微调（当前坐标系 3 轴 6 向）；不改变姿态 | 平移/对接辅助 |
| 燃料 | 无限（v2.0；旧项目同样） | v2.1 有限燃料 |
| 有限燃烧 | 有；中心时刻 + 持续时间/点火提前；实时积分 | 同 |
| 节点执行 | AUTO BURN 自动设 NODE 方向/油门/关机 | 优化器 |
| navball | **不做**；方向 UI 只在 A.S.S. 面板 | — |

---

## 8. 失败、边界与恢复

- **错过点火**：warp 目标已过则立即进入 READY 或标记 missed（可设置）；AUTO 不静默重规划。
- **燃烧超调/不足**：自动关机在 0.05 m/s 容差；超调显示 Δv error；手动不强制。
- **坠毁/过热**：复用现有事件（impact/overheat）；暂停/结束。
- **warp 中用户操作**：降低 warp、暂停、编辑节点；预测服务取消旧请求。
- **存档**：保存时间、轨道状态、A.S.S. 方向/目标、主引擎/RCS 模式、当前 frame、当前燃烧阶段、节点/计划；读档恢复一致；燃烧中存档需特殊处理。
- **窗口/面板**：自由拖拽/持久化；HUD 可隐藏；截图用固定 UI。

---

## 9. 验收场景

1. **基础循环**：LEO → 建 100 m/s 顺行节点 → warp to node → A.S.S. NODE → 手动点火 → 关机；实际 Ap/Pe 与计划差 <1%。
2. **AUTO BURN**：同节点 `Execute node`，自动设方向/点火/节流/关机，Δv 误差 <0.2 m/s，节点只执行一次。
3. **瞬时切换**：燃烧中点 RETROGRADE，下一物理步推力反向；轨道/预测立即变化。
4. **盲点火**：不建节点，RADIAL+ 点火 5s，轨道变化符合预期，预测线实时更新。
5. **RCS**：RCS 模式下 W/A/Shift 平移，轴对应局部轨道系；不改变 A.S.S. 方向；主引擎不可用。
6. **多节点**：连续两个节点，执行第一个后剩余计划保留，第二个仍可选/执行。
7. **frame**：切换 ECI/ECEF/HCI，轨迹/节点/A.S.S. 方向/RCS 轴一致；ECEF 下轨迹平滑。
8. **存档**：PLAN、WARP、BURN、RCS 各阶段存档/读档，状态一致。
9. **性能**：60 fps；点火/高速 warp 时无 >1 帧卡顿；预测线屏幕误差达标（docs/22）。

---

## 10. 与 UI 1:1 的关系

- 真 Principia 的 1:1 窗口（Main/Flight plan/Orbit analysis/Frame selector/Map markers）是基础（docs/18）。
- **A.S.S. 面板、方向快捷条、点火 HUD**是 v2 扩展（真 Principia 由 KSP 提供对应能力；纯游戏必须自建），参考旧项目/MechJeb 的交互，见 docs/21；**没有 navball**。
- 飞行计划窗口的 burn editor 增加 `Execute node / A.S.S. NODE / Warp to node` 入口；保持 Principia 的 T/N/B 语义。

---

## 11. M5.7 实现状态（2026-12-12）

- 已可玩：A.S.S. 选推力方向（瞬时、点火中可切）、主引擎油门、RCS 六向平移、`Warp to node`、`Execute node`（AUTO BURN）、节点 dv_used/轨道变化、A.S.S. 浮动面板。
- 默认键盘：R 切换 MAIN/RCS；Z/X 油门；1–7/0 A.S.S.；W/S/D/A/Shift/Ctrl RCS（当前坐标系；默认局部轨道系：W/S 顺行/逆行，D/A 法向/反法向，Shift/Ctrl 径向出/入）。
- 燃烧以 1× 实时运行；`Warp to node` 目标是点火开始时刻；AUTO BURN 结束自动 re-anchor 预测。
- M5.5 核心窗口已接入：Main/Flight plan/A.S.S./Orbit analysis/Reference frame（可开合/拖动）；尚未完成：OrbitAnalyser intervals/graphs、marker caption/declutter、窗口位置持久化、TARGET/ADVANCED A.S.S. UI、控制状态存档（M6）。