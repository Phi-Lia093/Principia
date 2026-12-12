# 21 · A.S.S.、推力矢量、主引擎与 RCS 设计

> 日期：2026-12-12（按用户最终约束修订）。**v2 不做姿态动力学**：A.S.S. 不是姿态控制器，而是**推力矢量选择器**；切换方向立即改变主引擎推力方向，点火中切换也立即生效。**不做 navball**，方向控制只在 A.S.S. 面板内。**RCS 不用于姿态**，只做手动平移微调，方向永远是当前坐标系的 3 轴 6 向，不是船体姿态相对方向。
>
> 玩法循环见 [20](20-gameplay-loop.md)；实时轨迹/预测见 [22](22-realtime-trajectory-pipeline.md)；真 Principia 窗口 1:1 见 [18](18-ui-hud-principia-parity.md)。MechJeb 仅参考 A.S.S. 面板的交互/目标模式，**不采用其姿态控制律**。

---

## 1. 定位与边界

| 项 | v2 设计 |
|---|---|
| A.S.S. | 选择主引擎推力方向（PROGRADE/RETROGRADE/NORMAL±/RADIAL±/NODE/TARGET/ADVANCED）；点击即生效，**瞬间**把推力矢量指向该方向 |
| 姿态 | **不存在**（没有 q/ω/力矩/反作用轮/对齐时间/姿态误差） |
| navball | **不做**；方向按钮和当前矢量读数只在 A.S.S. 面板 |
| 主引擎 | 沿 A.S.S. 当前选中的推力方向加速；油门控制大小；有限燃烧 |
| RCS | 独立模式，只做**平移微调**，不改变姿态/推力方向；轴 = **当前导航 frame** 的 3 轴 6 向（默认 LOCAL ORBITAL） |
| 时间 | 主引擎点火期间 1×（实时物理）；RCS 微调只在 1×/暂停解除时生效（参考旧项目） |
| 燃料 | v2.0 恒定质量、无限燃料（与旧项目一致）；有限燃料 v2.1 |
| 节点 | 节点 Δv 方向可由 A.S.S. `NODE` 选择；AUTO BURN 自动切换方向/油门，但玩家可随时点其它方向立即覆盖 |

**关键手感**：A.S.S. 是"把引擎喷口瞬间转到这个方向"，不是"船慢慢转过去"。点火中玩家点 RETROGRADE，下一物理步推力就反向；预测/轨道立即反映新推力方向。

---

## 2. A.S.S. 面板

### 2.1 布局

```
┌ A.S.S. ──────────────────────────── × ┐
│ Mode: [MAIN ENGINE] [RCS]              │  ← 主引擎/RCS 模式（R 切换）
│                                        │
│  ORBITAL                               │
│             [ NORMAL+ ]                │
│   [RADIAL-] [ PROGRADE ] [ RADIAL+ ]   │  ← 点击即设置推力方向
│             [ NORMAL- ]                │
│             [ RETROGRADE ]             │
│                                        │
│  [ NODE ]  [ TARGET+ ]  [ TARGET- ]    │
│  [ ADVANCED: frame ▼  direction ▼ ]    │
│                                        │
│  Current thrust: PROGRADE              │
│  Vector (ECI): (+0.000, +0.707, +0.707)│
│  Main engine: 78%   [ OFF ] [ CLEAR ]  │
└────────────────────────────────────────┘
```

- **不做 navball**；面板内的方向按钮 + 当前推力矢量文本就是全部方向 UI。
- 点任一方向按钮 = 立即 `thrust_dir = 该方向单位矢量`；当前选中高亮。
- `OFF/CLEAR`：清除推力方向并关油门；主引擎不可点火（或点火无效）。
- `NODE`：取下一个未执行节点的 Δv 方向；节点方向实时解析；节点被删/执行后回退到上一个有效方向，并提示。
- `ADVANCED`：参考系（HCI/ECI/ECEF/MCI/MEO/SEL/…) + 本地方向（前/后/左/右/上/下）或自定义单位矢量；无姿态/roll 概念。
- **模式**：
  - `MAIN ENGINE`：主引擎可用；A.S.S. 控制推力方向；Z/X 油门；RCS 输入禁用。
  - `RCS`：主引擎禁用；WASD/Shift/Ctrl 平移微调；A.S.S. 方向按钮禁用/灰显（不改变 RCS 方向）。
  - `R` 切换模式（参考旧项目）；切换时自动关主引擎油门/清 RCS 输入，避免残留。

### 2.2 目标方向公式

中心体状态 `r`（相对中心体）、`v`；`r̂=r/|r|`、`v̂=v/|v|`、`ĥ=(r×v)/|r×v|`：

| 目标 | 单位矢量（HCI，实时解析） |
|---|---|
| PROGRADE | `+v̂` |
| RETROGRADE | `−v̂` |
| NORMAL+ | `+ĥ` |
| NORMAL− | `−ĥ` |
| RADIAL+ | `+r̂` |
| RADIAL− | `−r̂` |
| NODE | `normalize(Δv_node)`（节点 TNB 解析，实时） |
| TARGET+ | `normalize(r_target−r_ship)` |
| TARGET− | 反向 |
| ADVANCED | 选定 frame 的基向量/自定义矢量 |

退化保护：
- `|v|≈0`：PROGRADE/RETRO 回退到当前有效方向，并提示 "no prograde"；
- `r×v≈0`：NORMAL± 回退到参考系北极/上次法向；
- 节点 Δv≈0：NODE 回退到 PROGRADE；
- 所有方向单位化；零矢量不设置（保持旧方向）。

**参考系**：目标方向默认在当前导航 frame（HUD frame selector）中解析；节点方向用节点自己的 frame/TNB。切换 frame 后按钮标签/矢量读数随之更新。

### 2.3 即时性

- 无 slew/rate/torque；`thrust_dir` 在命令被 sim 线程消费后的下一子步生效（≤1 物理步，通常 ≤16 ms）。
- 点火中切换方向：立即改变 `pc_sim_set_thrust(dir, accel, dv_target)` 的 `dir`；C 内核下一步用新方向。
- A.S.S. `OFF` 时主引擎油门强制 0；重新选方向后油门可恢复（不自动满油门）。
- 切换方向不重置有限燃烧的已用 Δv/计划时长；AUTO BURN 会实时重算剩余方向/Δv（见 §4）。

---

## 3. 主引擎模型

- 引擎：最大推力 `T`（N），恒定质量 `m`（kg，v2.0），`a_max=T/m`。
- 油门 `u∈[0,1]`；推力加速度 `a = u·a_max·thrust_dir`；`thrust_dir` 是 HCI 单位矢量。
- 无限燃料/恒定质量；`dv_used` 累计 `∫a dt`。
- 发动机响应：v2.0 理想瞬时（不做 spool）；若后续需要，可加一阶响应，但**不引入姿态**。
- 过热/撞击事件沿用现有 C 内核。

### 3.1 手动点火

1. A.S.S. 选方向（点击/快捷键）。
2. Z 全油门 / X 关机 / Shift+Z、Ctrl+X 微调（或油门滑块）。
3. 实时积分，HUD 显示当前方向/油门/Δv used/轨道。
4. 点火中可直接点其它方向：推力矢量立即改变，轨道随之变化。

### 3.2 有限燃烧与节点执行

- 节点 `t_node` = 燃烧中心；全油门时长 `t_burn = |Δv|/a_max`；点火 `t_ign = t_node − t_burn/2`（恒定质量；不做 spool 补偿）。
- `Warp to node` 目标 = `t_ign`（无对齐提前量；可提前 1–3s 让玩家观察）。
- `Execute node`（AUTO BURN）：
  ```
  IDLE → WARP_TO_IGNITION → BURN → IDLE
  ```
  - 到 `t_ign` 自动把 A.S.S. 设为 NODE，油门按节流律爬升；
  - 燃烧中每 tick 用当前实际状态重新解析剩余 Δv 方向（不是缓存），更新 A.S.S. NODE 矢量；
  - 玩家点击其它方向立即覆盖 AUTO 的方向（并保持 AUTO 节流/关机逻辑？设计：玩家覆盖方向后，AUTO 继续按节点 Δv 预算节流，但方向用玩家选择；HUD 显示 `MANUAL VECTOR`）；
  - 关机：`dv_remaining ≤ 0.05 m/s` 或到达计划 cutoff；节点标记 executed；
  - 错过点火：warp 目标已过则立即进入 BURN 或标记 missed（可设置）。
- 节流律（参考 MechJeb `ThrustForDv`，不做姿态）：
  ```
  a_max = T/m
  a_des = (dv_left − a_current·T_resp)/(τ_c + T_resp)
  u = clamp(a_des/a_max, 0.01, 1)
  τ_c = 0.5s（dv_left≤10 或低推力时 2s）
  ```
- 有限燃烧期间方向可随时改；剩余 Δv 预算按**投影到节点方向的已交付 Δv**计算，避免方向变化后重复计算。简化：AUTO BURN 用 `dv_left = |v_target−v_current|` 在每 tick 重算，或累计投影；实现时以测试稳定为准。
- 盲点火：无节点，玩家选方向+油门，手动关机；AUTO 不参与。

### 3.3 预测与点火

- 预测线在点火期间按**当前 thrust_dir + 油门**做短 horizon 预测（可选），长 horizon 标 stale；关机后 re-anchor（见 docs/22 §5.3）。
- 因为推力方向瞬间改变，点火中换方向后预测应立即反映新方向；worker 请求会合并/覆盖，不会积压。

---

## 4. RCS（平移微调）

### 4.1 语义

- RCS **不改变姿态/推力方向**；只施加平移加速度。
- RCS 模式与主引擎互斥：RCS 模式下主引擎油门强制 0；主引擎模式下 RCS 输入禁用。
- 加速度 `a_rcs = F_rcs/m`，按 6 个轴分别施加；多轴可同时（相反方向抵消）。
- v2.0 无限 RCS 工质；`dv_used` 可分别统计主引擎/RCS（HUD 显示）。
- RCS 只在 1× 或暂停解除时生效；高 warp 下清空输入（参考旧项目）。

### 4.2 坐标轴（关键）

**RCS 轴永远属于当前导航 frame，不是船体姿态。** 当前 frame 由 Frame selector 决定（默认 `LOCAL ORBITAL`，即旧项目的局部轨道系；切到 ECI/ECEF/HCI/MCI 等时轴随之切换）：

| 键 | 轴 | 当前 frame=LOCAL ORBITAL（默认） | 当前 frame=ECI/ECEF/… |
|---|---|---|---|
|---|---|---|---|
| W / S | +X / −X | +prograde / −prograde | frame +X / −X |
| D / A | +Y / −Y | +normal / −normal | frame +Y / −Y |
| Shift / Ctrl | +Z / −Z | +radial(out) / −radial(in) | frame +Z / −Z |

- 旧项目默认：W/S prograde/retrograde，A/D anti-normal/normal，Shift/Ctrl radial out/in；v2 默认保持一致。
- **没有单独的 RCS frame 设置**：RCS 轴 = 当前导航 frame；默认 LOCAL ORBITAL，Frame selector 切到 ECI/ECEF/HCI/MCI 时 RCS 轴自动跟随。**绝不使用船体姿态**。
- HUD 显示 RCS 轴标签（PRO/RET/N+/N−/R+/R− 或 X/Y/Z）和当前推力方向；不做导航球。
- 轴随当前轨道/ frame 实时更新（例如近地点后 prograde 方向变化），RCS 推力方向随轴即时更新。
- 相反键同时按：净命令 0，但两个方向指示灯可闪烁（旧项目行为）。

### 4.3 模式切换

- `R` 切换 MAIN ENGINE/RCS（旧项目）。
- 切到 RCS：主引擎油门 0、清空 RCS 键、A.S.S. 面板方向按钮灰显；保留最后 A.S.S. 方向（切回主引擎时恢复，但油门仍 0）。
- 切到主引擎：清空 RCS 键；A.S.S. 方向恢复/上次选择；油门需玩家重新给（安全）。
- 存档保存当前模式、A.S.S. 方向；RCS 轴由全局 frame 决定（随存档 frame）。不保存按键。

---

## 5. 操作/UI 汇总

| 操作 | 键/控件 |
|---|---|
| 切换 MAIN/RCS | R（或面板按钮） |
| 主引擎全油门/关机 | Z / X |
| 主引擎微调 | Shift+Z / Ctrl+X（或滑块） |
| A.S.S. 方向 | 面板按钮；快捷键 1=PRO,2=RETRO,3=NORMAL+,4=NORMAL−,5=RADIAL+,6=RADIAL−,7=NODE,0=OFF |
| RCS 平移 | W/S, A/D, Shift/Ctrl（按住） |
| 节点 warp/execute | Flight plan 按钮；`Warp to node` / `Execute node` |
| 暂停/warp | Space / `.` `,` |
| 模式/方向显示 | A.S.S. 面板内：当前方向、矢量、油门、RCS 轴标签；HUD 可显示文字摘要，但**无 navball** |

HUD 不再有 navball；底部只保留 throttle/warp/A.S.S. 快捷条（可点击设置方向）和 RCS 模式指示。A.S.S. 面板是方向控制的唯一完整 UI。

---

## 6. 数据/API 变更

### 6.1 C 内核

- 保持 6-DOF 平移；**无姿态字段**。
- 每子步：
  ```c
  pc_sim_set_thrust(thrust_dir, u*T/m, dv_target);
  pc_sim_step(t + substep, ...);
  ```
  `thrust_dir` 由 A.S.S. 解析；切换方向在下一子步生效。
- RCS：新增 `pc_sim_set_rcs(accel_local_frame_vector)`，或在 sim 层把 RCS 加速度合成到 `pc_sim_set_thrust` 外的额外加速度接口；推荐 C 内核新增 `pc_sim_set_aux_accel(vec3)`（RCS + 未来其他外力），每子步设置。
- 预测：按当前主引擎方向/油门或节点计划积分；不涉及姿态。

### 6.2 `crates/sim`

```rust
enum EngineMode { Main, Rcs }
enum AssTarget { Off, Prograde, Retrograde, NormalPlus, NormalMinus,
                 RadialPlus, RadialMinus, Node, Target, Advanced(FrameKind, V3) }
struct Propulsion {
    engine_mode: EngineMode,
    ass_target: AssTarget,
    thrust_dir: V3,        // HCI unit, set instantly
    throttle: f64,
    rcs_cmd: [f64; 6],     // 6 axes in the current navigation frame
    dv_main: f64, dv_rcs: f64,
}
fn resolve_ass_target(state, node, target, frame) -> Option<V3>;
fn rcs_basis(state, frame) -> [V3; 3];
```

- `FlightState` 增加 `propulsion`；无 q/ω/torque/MOI。
- `BurnExecutor` 状态机：`Idle → WarpToIgnition → Burn → Idle`；无 Alignment。
- 节点执行时 A.S.S. 目标 = Node；方向每 tick 重新解析；玩家覆盖时 `ass_target=Advanced/other`，HUD 标 MANUAL VECTOR。
- 存档保存 propulsion（模式/A.S.S. 方向/油门/RCS cmd）/节点执行阶段；RCS 轴由 frame 决定。

### 6.3 App/UI

- `Command`：`SetAssTarget`, `ToggleEngineMode`, `SetThrottle`, `SetRcsCmd`, `WarpToNode`, `ExecuteNode`, `AbortBurn`（RCS 轴只跟随当前 frame，无独立 frame 命令）。
- `GameState::advance`：解析 A.S.S. 方向 → 每子步 `pc_sim_set_thrust` + RCS aux accel → `pc_sim_step` → 更新 HUD/预测。
- 删除姿态/navball 相关计划和代码路径；A.S.S. 窗口显示方向/模式/油门/RCS 状态。
- HUD：文字 `A.S.S.: PROGRADE   thrust 78%`、`MODE: MAIN/RCS`、RCS 轴标签；无姿态球。

---

## 7. 测试/验收

| # | 测试 | 通过标准 |
|---|---|---|
| 1 | 目标方向公式 | PRO/RETRO/NORMAL±/RADIAL±/NODE/TARGET 单位矢量正确（<1e-9） |
| 2 | 即时切换 | 点火中切 RETROGRADE，下一物理步加速度反向；无过渡/延迟 |
| 3 | 主引擎/RCS 互斥 | 模式切换后引擎/ RCS 输入不串；油门清零 |
| 4 | RCS 轴 | 轴跟随当前轨道/frame，不随船体姿态（无姿态状态） |
| 5 | 6 向组合 | W/S/A/D/Shift/Ctrl 同时按，净加速度正确；相反抵消 |
| 6 | 有限燃烧 | 节点中心/点火/时长；Δv_used 与计划误差 <0.2 m/s |
| 7 | AUTO BURN | 自动方向/节流/关机；节点只执行一次；玩家可覆盖方向 |
| 8 | 盲点火 | 无节点可点火/关机，轨道变化符合推力矢量 |
| 9 | 预测 | 点火中换方向，短 horizon 预测在 ≤2 个 worker 周期内反映 |
| 10 | warp | 燃烧 1×；RCS 高 warp 清输入；warp to node 不越过点火 |
| 11 | 存档 | 模式/方向/燃烧阶段恢复；RCS 轴随 frame 恢复 |
| 12 | 回归 | M1/M5 黄金不变（无姿态路径） |

---

## 8. 陷阱

- **不要**给 A.S.S. 加 slew/rate/torque/对齐容差——用户明确瞬时。
- **不要**把 RCS 轴做成 body-relative；必须在当前轨道/frame 中；切换 frame 时轴同步。
- **不要**做 navball；方向 UI 只在 A.S.S. 面板。
- 主引擎/RCS 模式互斥，切换时清油门/键，避免"RCS 模式主引擎残留"。
- 节点 Δv 方向每 tick 重新解析；不要缓存到燃烧开始。
- 方向切换后 `dv_target`/AUTO 预算要处理，避免重复计算或方向反转后 dv_used 错误。
- 鼠标点击 A.S.S. 按钮时不要被键盘 RCS 键卡住；窗口焦点/按键释放要清。
- 高 warp 下 RCS 输入清空；主引擎燃烧固定 1×。

---

## 9. M5.7 实现记录（2026-12-12）

**已实现（核心可玩闭环）**：

- `crates/sim/src/steering.rs`：
  - `EngineMode { Main, Rcs }`、`AssTarget { Off, Prograde, Retrograde, Normal±, Radial±, Node, Target(i32), Custom(V3) }`、`RcsFrame { LocalOrbital, DisplayFrame }`；
  - `orbital_basis`（x=prograde, y=normal, z=radial）、`resolve_target`（实时 TNB/节点/目标）、`rcs_axes`（六轴，LOCAL 或当前导航 frame，绝不 body-relative）、`rcs_acceleration`；
  - 3 个集成测试：目标方向、节点方向、RCS 轴正交/坐标基准。
- `crates/sim/src/flight.rs`：新增 `Flight::auto_execute`；app 设为 false，节点不再自动执行，控制由 app 驱动（M5 测试仍默认 true）。
- `crates/app/src/game.rs`：
  - 主引擎推力 = A.S.S. 当前方向 × 油门；切换方向/油门下一物理步生效；点火中切换立即改推力方向；
  - `R` 切换 MAIN/RCS；RCS 只用平移六向，`F_rcs/m`，不改变推力方向；
  - `Warp to node` 目标 = 点火时刻（中心 − 半燃烧时长）；`Execute node` = AUTO BURN（warp→点火→节流→关机），节点执行一次；燃烧结束 re-anchor 预测；
  - 手动油门 Z/X/滑块、A.S.S. 快捷键 1–7/0；键盘 RCS W/S/D/A/Shift/Ctrl；
  - 新增手动 A.S.S./RCS 控制测试（推力方向瞬时切换、RCS 轴向）。
- `crates/ui`：
  - `AssTargetView`/`EngineModeView`、新命令、HUD 字段；
  - 浮动 **A.S.S.** 面板（MAIN/RCS、目标网格、OFF/CLEAR、Node、throttle、RCS 六向、AUTO 进度/倒计时、Execute node）；
  - 飞行计划增加 Execute node；HUD 显示 A.S.S. 当前方向/矢量、模式、AUTO 状态；
  - **无 navball**（用户要求）。
- 截图：`tests/golden/screenshots/m4_ingame.png`、`m5_burn.png`、`m57_burn.png`。

**实测**：全工作区 debug/release 测试、clippy 通过；`auto_warp_executes_a_plan_node` 通过（dv_used≈100.4，t≈T+1802.6）；manual A.S.S./RCS 测试通过。

**本轮仍缺（后续 M5.5/M6）**：

- M5.5 剩余：OrbitAnalyser intervals/graphs/recurrence、marker caption/declutter、per-window 位置持久化、完整 DifferentialSlider；Main/Flight plan/Orbit/Frame 浮动窗口已实现；
- A.S.S. `TARGET/ADVANCED` 模式只有 sim 支持，UI 尚未暴露；
- A.S.S./RCS 模式、油门/方向不随存档保存（M6）；
- AUTO BURN 的节流 taper 与中心时刻仍有 ~2 s 级偏差，未做 spool/质量流；
- 无 navball（设计如此，方向 UI 全在 A.S.S.）。