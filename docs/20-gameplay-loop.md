# 20 · 游戏玩法循环与 HUD/UI 交互设计

> 日期：2026-12-12。目标：把 v2 从"能看/能点节点"变成**可玩**的纯轨道力学游戏。权威参考：真 Principia（飞行计划/预测/参考系）+ MechJeb（Smart A.S.S./节点执行/时间加速）+ 旧游戏（已有操作手感）。具体算法见 [21 A.S.S./飞行模型](21-ass-attitude-flight.md) 与 [22 实时轨迹管线](22-realtime-trajectory-pipeline.md)；窗口 1:1 见 [18](18-ui-hud-principia-parity.md)。

---

## 1. 核心体验

> 玩家是一艘单船的飞行员/任务规划师：在真实星历与高精度摄动下，**规划一次机动 → 时间加速到点火窗口 → 用 A.S.S. 把船对准加速方向 → 实时点火/节流/关机 → 观察真实轨道变化 → 继续规划**。

- 没有地面发射段（v2 起点 LEO，D024）；没有大气飞行/着陆（可选后续）。
- 核心资源是**时间、Δv、姿态/推力方向**；燃料在 v2.0 简化为无限（与旧游戏一致，见 §7），引擎推力/质量恒定。
- 手动飞行与自动驾驶并存：玩家可以手动 A.S.S.+油门，也可以让节点执行器（AUTO BURN）完成整个点火；两者共用同一套物理。
- **实时物理**：点火期间引擎推力沿船体当前姿态方向，姿态由 A.S.S. 控制器实际转动（不是瞬时对齐）；预测与实机分离，实机才是真相。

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
        │ WARP/ALIGN   │               │
        │ 减速/对准    │               │
        └──────┬───────┘               │
               │ 到点火窗口             │
               ▼                       │
        ┌──────────────┐               │
        │   IGNITION   │               │
        │ 点火/爬升推力 │               │
        └──────┬───────┘               │
               │ Burn                  │
               ▼                       │
        ┌──────────────┐               │
        │    BURN      │               │
        │ 实时物理/油门 │               │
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

### 2.2 WARP / ALIGN

- "Warp to node" 以 **点火开始时刻 − 对齐提前量** 为目标（不是节点中心时刻）。
- 抵达后自动降到 1×；A.S.S. 自动选 `NODE` 目标（或玩家上次选择的方向），开始转向。
- 若未对齐，节点执行器等待/继续转；超过窗口则报"missed ignition"，玩家可手动重新对准或取消。
- 对齐期间不点火；HUD 显示 `ALIGNING`、角度误差、预计点火倒计时。

### 2.3 IGNITION / BURN

- 引擎点火是**有限燃烧**：节点时刻是燃烧中心；点火时刻 = 中心 − 半个燃烧时长（包含爬升补偿，见 docs/21 §5）。
- 推力沿船体 +Z（鼻锥）；A.S.S. 持续跟踪节点方向；船体偏离会改变实际推力方向。
- 油门：
  - 手动：`Z` 全油门、`X` 关机、`Shift/Ctrl` 微调；
  - AUTO BURN：按剩余 Δv/时间做节流（MechJeb `ThrustForDv`），最后 taper；
  - 玩家可随时接管（输入优先于自动驾驶）。
- HUD：点火倒计时、燃烧进度、剩余 Δv、当前油门/TWR、姿态误差、预计关机时刻、`CUTOFF` 提示。
- **燃烧期间禁止时间加速 >1×**（或物理加速 ≤2×，见 §8）；A.S.S. 不能在有轨 warp 下转向。

### 2.4 CUTOFF / POST-BURN

- 自动：dv_remaining ≤ 0.05 m/s 或到达关机时刻，油门 0，解除 A.S.S./节点执行器控制，清除节点（可配置保留）。
- 手动：玩家松油门/关机；节点不自动删除，玩家可核对。
- HUD 显示"实际 vs 计划"：Ap/Pe/Inc 差、到达时刻差、剩余 Δv。
- 玩家可以立即用当前状态建立新节点，或继续 warp。

### 2.5 盲点火（无节点）

- 玩家不做节点，直接在任意位置：
  1. A.S.S. 选择方向（PROGRADE/RETROGRADE/NORMAL±/RADIAL±/自定义惯性方向）；
  2. 油门点火；
  3. HUD 实时显示轨道变化/预测；
  4. 手动关机或设置 Δv 预算（可选）。
- 盲点火后仍可创建节点；不要求节点存在。
- 用途：紧急修正、试飞、演示、自由玩法。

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
- 节点编辑后**立即**重算该节点及之后的计划段（见 docs/22 §6），前面的段保留。

### 3.3 操作

- `Warp to node`：warp 到点火开始前（默认提前 10–30s，可设置）。
- `Execute node`：AUTO BURN（自动对准→点火→节流→关机）。
- `A.S.S. NODE`：只把 A.S.S. 对准节点方向，不自动点火（手动玩家用）。
- `Delete` / `Duplicate` / `Clear all`。
- 节点完成/取消后保留历史标记（可配置）。

---

## 4. A.S.S. 面板（详见 docs/21）

- 顶层：`OFF`、`KILL ROT`、`NODE`（自动对准下一个节点 Δv 方向）。
- 模式：`ORBITAL` / `NODE` / `TARGET` / `ADVANCED`。
- ORBITAL 3×3/罗盘按钮：
  ```
        NORMAL+
  RADIAL-  PROGRADE  RADIAL+
        NORMAL-
             RETROGRADE
  ```
- TARGET：朝目标天体/目标点，+/−。
- ADVANCED：参考系下拉 + 方向（顺行/逆行/法向/径向/自定义矢量）+ roll。
- 选项：`Force Roll` + 角度、`Smooth Control`（自定义角度平滑）、`Engage/Execute`。
- 状态：目标、误差角、角速度、可用力矩、`ALIGNED/SLEWING/OFF`、AUTO 状态。
- 快捷条常驻 HUD 底部：PROGRADE / RETROGRADE / NORMAL+ / NORMAL− / RADIAL+ / RADIAL− / NODE / KILLROT，点击即设目标并 engage。
- A.S.S. 是 v2 扩展（真 Principia 无），参考 MechJeb Smart A.S.S. 的布局/语义与旧游戏 7 方向。

---

## 5. 时间与控制

### 5.1 时间加速

- 档位：1×, 5×, 10×, 50×, 100×, 1000×, 10000×, 100000×（具体表可配）；暂停/继续。
- 规则：
  - **点火/对齐/RCS 机动期间 1×**（可允许物理加速 ≤2×）；
  - 有轨 warp 时姿态冻结，A.S.S. 不能转向；
  - warp-to 目标：节点点火时刻、近地点、远地点、AN/DN、指定 T+、目标天体接近；
  - warp 在目标前自动降到 1×；用户手动停止优先，不被自动驾驶重新拉高（MechJeb 的 stop latch 语义）。
- 显示：时间、日期、warp 倍数/目标、预计到达剩余时间。

### 5.2 键鼠/手柄（默认，可重绑定）

| 操作 | 键 |
|---|---|
| 暂停 | Space |
| warp +/− | `.` / `,` |
| 全油门/关机 | Z / X |
| 油门微调 | Shift / Ctrl + Z/X（或滑块） |
| A.S.S. 快捷目标 | 1…7（PRO/RET/N+/N-/R+/R-/NODE） |
| KILL ROT | 0 |
| 地图/轨道视图 | M |
| 面板 | F1 Main / F2 Flight plan / F3 A.S.S. / F4 Orbit / F5 Frame |
| 节点 | N 插入；Delete 删除；Warp to node 可绑 |

窗口内文本输入/滑块获得焦点时不触发全局键。

---

## 6. HUD 布局

```
┌─────────────────────────────────────────────────────────────────────┐
│ T+ 00:12:34  ×1000 → node  [PAUSED]  Frame: ECI   Target: Earth    │  顶栏
├──────────────┬───────────────────────────────────┬──────────────────┤
│ ORBIT        │                                   │ ENGINE           │
│ Ap/Pe/Inc    │          3D / MAP VIEW            │ Throttle 78%     │
│ e/period     │      trajectory + markers         │ TWR 0.42         │
│ Δv left      │                                   │ Mass 12.0 t      │
│ NODE 2 T−    │       [burn guidance overlay]     │ Δv used 120 m/s  │
│              │                                   │ A.S.S. NODE      │
│              │                                   │ err 0.8° SLEWING │
├──────────────┴───────────────────────────────────┴──────────────────┤
│   [navball]      [throttle][RCS][SAS]  PRO RET N+ N- R+ R- NODE   │  底栏
│                  [warp −][warp +]  [Warp to node] [Execute node]   │
└─────────────────────────────────────────────────────────────────────┘
```

- **顶栏**：任务时间/日期、warp 状态、暂停、当前 frame、目标、任务状态。
- **左栏**：轨道遥测（Ap/Pe/Inc/e/周期/中心体）、下一个节点倒计时、剩余 Δv；可折叠。
- **右栏**：引擎（油门/TWR/质量/Δv used/温度）、A.S.S. 目标/误差/状态、RCS。
- **底栏**：navball（姿态球）、油门、warp、A.S.S. 快捷按钮、warp-to/execute。
- **中央 overlay**（仅点火相关）：对齐准星、`ALIGN → IGNITE → BURN → CUTOFF`、倒计时、燃烧进度、剩余 Δv；不遮挡轨道。
- **地图视图**：轨迹线（history/prediction/plan coast/burn/target）、Ap/Pe/AN/DN/approach/impact markers、节点 trihedron、目标线。
- **节点 marker**：编号/Δv/时间；选中显示 TNB 轴；可拖拽改时间。
- **navball**：参考系标签；prograde/retrograde/normal±/radial±/node/target markers；roll 刻度；A.S.S. 目标高亮；姿态误差。
- 颜色沿用旧游戏 TNB 三色与 KSP/Principia 风格；单位排版按 docs/18 §4.4。

---

## 7. 飞行模型基线（v2.0）

为了在合理范围内实现"实时物理"，并保护 M1/M5 黄金回归：

| 项 | v2.0 基线 | 后续 |
|---|---|---|
| 平移状态 | C 内核 6 自由度 RK45（保留） | 同 |
| 姿态 | Rust 四元数 + 角速度 + 对角 MOI；A.S.S. 力矩 | 全张量/柔性 |
| 执行器 | 反作用轮（主）+ RCS 力矩（辅）；无 gimbal/多发动机 | 多发动机/差分油门 |
| 推力 | 沿船体 +Z，恒定最大推力，质量恒定 | 质量流/Isp/燃料 |
| 燃料 | 无限（v2.0；旧游戏同样） | v2.1 有限燃料 |
| 有限燃烧 | 有；中心时刻 + 持续时间/点火提前；燃烧期间实时积分 | 同 |
| 节点执行 | AUTO BURN 自动对准/点火/节流/关机 | 优化器/自动规划 |
| 时间加速 | 见 §5 | 物理加速细化 |

> 质量恒定是**有意的阶段性简化**，使 M1/M5 黄金轨迹与现有 C ABI 保持；它不改变"实时姿态+有限燃烧"的核心手感。引入燃料会作为 M5.7 之后的可选扩展，单独更新黄金。

---

## 8. 失败、边界与恢复

- **错过点火**：如果到 ignition+lead 仍未对齐，AUTO BURN 标记 missed；玩家可 `Retry alignment` 或取消；不静默重规划。
- **燃烧超调/不足**：自动关机在 0.05 m/s 容差；超调显示 Δv error；手动不强制。
- **坠毁/过热**：复用现有事件（impact/overheat）；暂停/结束。
- **warp 中用户操作**：降低 warp、暂停、编辑节点；预测服务取消旧请求。
- **存档**：保存时间、轨道状态、姿态、A.S.S. 模式/目标、当前燃烧阶段、节点/计划；读档恢复到一致状态；燃烧中存档需特殊处理（见 docs/21 §10）。
- **窗口/面板**：自由拖拽/持久化；HUD 可隐藏；截图用固定 UI。

---

## 9. 验收场景

1. **基础循环**：LEO → 建 100 m/s 顺行节点 → warp to node → A.S.S. NODE 对准 → 手动点火 → 关机；实际 Ap/Pe 与计划差 <1%。
2. **AUTO BURN**：同节点 `Execute node`，自动对准/点火/节流/关机，Δv 误差 <0.2 m/s，节点只执行一次。
3. **反向/法向**：RETROGRADE、NORMAL+ 目标；180° 翻转稳定，无振荡。
4. **盲点火**：不建节点，RADIAL+ 点火 5s，轨道变化符合预期，预测线实时更新。
5. **warp**：warp 到节点前自动减速，不越过点火；warp 中不点火；用户手动停止不被重新拉起。
6. **多节点**：连续两个节点，执行第一个后剩余计划保留，第二个仍可选/执行。
7. **frame**：切换 ECI/ECEF/HCI，轨迹/节点/ASS 方向一致；ECEF 下轨迹平滑。
8. **存档**：在 PLAN、WARP、BURN 各阶段存档/读档，状态一致。
9. **性能**：60 fps；点火/高速 warp 时无 >1 帧卡顿；预测线屏幕误差达标（docs/22）。

---

## 10. 与 UI 1:1 的关系

- 真 Principia 的 1:1 窗口（Main/Flight plan/Orbit analysis/Frame selector/Map markers）是基础（docs/18）。
- **A.S.S. 窗口、navball、burn guidance overlay、节点快捷条**是 v2 扩展（真 Principia 由 KSP 提供对应能力；纯游戏必须自建），设计参考 MechJeb + 旧游戏，见 docs/21。
- 飞行计划窗口的 burn editor 需增加"Execute node / A.S.S. NODE / Warp to node"入口；保持 Principia 的 T/N/B 语义（docs/18 §2.2/§2.3）。
