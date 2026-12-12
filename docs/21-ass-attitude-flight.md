# 21 · A.S.S.、姿态、引擎与点火执行设计

> 日期：2026-12-12。目标：为 v2 的"实时点火"提供一套可实现、可测试的姿态/控制/点火方案。参考：MechJeb2 Smart A.S.S. / AttitudeController / NodeExecutor（commit `2863190`）与旧游戏 A.S.S./姿态代码；完整证据见 [research notes](research/mechjeb-ass-notes.md)、[旧姿态审计](research/old-attitude-notes.md)、[旧 UI](research/principia-ui-old-notes.md)。玩法循环见 [20](20-gameplay-loop.md)。

---

## 1. 定位

- 真 Principia 本身**不做姿态控制**，它依赖 KSP 的 SAS/RCS/引擎；A.S.S. 是旧游戏对 KSP SAS 的抽象，v2 要保留并参考 **MechJeb Smart A.S.S.** 的交互/算法。
- 目标不是复刻 KSP 部件/资源系统，而是给纯轨道游戏一套**可信的指向 + 力矩 + 推力**模型：
  - 玩家选方向（PROGRADE/RETROGRADE/NORMAL±/RADIAL±/NODE/自定义）；
  - 船实际转动（有角速度、力矩上限、超调/阻尼）；
  - 引擎推力沿船体鼻锥，有限燃烧期间真实改变轨道；
  - 自动节点执行器复用同一套姿态/节流控制。
- v2.0 基线：质量恒定、无限燃料（见 docs/20 §7）；姿态和推力方向是真实的，不瞬移。

---

## 2. A.S.S. 面板

### 2.1 布局（v2 版，参考 MechJeb SmartASSView）

```
┌ A.S.S. ─────────────────────────────── × ┐
│ [ OFF ] [ KILL ROT ] [ NODE ]             │  ← 顶行（NODE 自动取下一个节点方向）
│ Mode: [ORBITAL] [NODE] [TARGET] [ADV]     │  ← 模式页签
│                                           │
│ ORBITAL:                                  │
│              [ NORMAL+ ]                  │
│   [RADIAL-] [ PROGRADE ] [ RADIAL+ ]      │  ← 罗盘式网格，与 navball 方位一致
│              [ NORMAL- ]                  │
│              [ RETROGRADE ]               │
│  [x] Force Roll  [ 0.0 ] °                │
│                                           │
│ NODE:   [ NODE ] [ NODE RETRO ] [ PROGRADE ] … │
│ TARGET: [ TARGET+ ] [ TARGET- ]           │
│ ADV:    Reference [HCI ▼] Direction [PROGRADE ▼] │
│                                           │
│ Target: NODE  Error: 0.8°  ω: 0.02 rad/s  │
│ Torque: 82%  RCS: on   [ ALIGNED ]        │
│ [ EXECUTE ]  ← 仅 ADV/自定义角度需要；普通目标点击即 Engage
└───────────────────────────────────────────┘
```

- 与 MechJeb 一致：**选目标即 Engage**；`OFF` 释放控制；`KILL ROT` 目标=当前姿态、目标角速度 0；`NODE` = 下一个未执行节点的 Δv 方向。
- `AUTO` 状态：当节点执行器/其他自动驾驶占用姿态总线时，面板显示 `AUTO` 并禁止手动改目标（或玩家输入优先，按 docs/20 §2.3）。
- 目标按钮用 navball marker 图标/颜色；选中高亮。
- `Force Roll`：锁定 roll 角（默认关；方向目标默认保持当前 roll 并把 roll 角速度目标设为 0）。

### 2.2 模式/目标

| 模式 | 目标 | 方向公式（参考系） |
|---|---|---|
| ORBITAL | PROGRADE | `+v̂`（相对中心体惯性速度） |
| ORBITAL | RETROGRADE | `−v̂` |
| ORBITAL | NORMAL+ | `+ĥ`，`h = r×v` |
| ORBITAL | NORMAL− | `−ĥ` |
| ORBITAL | RADIAL+ | `+r̂`（从中心体向外） |
| ORBITAL | RADIAL− | `−r̂` |
| NODE | NODE | 下一个节点的 **Δv 矢量方向**（实时解析 TNB，非缓存） |
| NODE | NODE RETRO | `−`节点方向（用于反向修正/展示） |
| TARGET | TARGET+ | `(r_target−r_ship)/|…|`（目标天体/点） |
| TARGET | TARGET− | 反向 |
| ADVANCED | 任意 | 参考系 `R` × 本地方向（前/后/左/右/上/下），或自定义 HCI 矢量 + 期望 up |
| KILLROT | — | 目标=当前姿态，ω_target=0 |

- 目标方向不能为零/退化时：
  - 速度≈0：PROGRADE 退回当前姿态或最近一次有效方向；
  - `r` 与 `v` 共线：NORMAL 用参考系北极/上次法向；
  - 节点 Δv≈0：退回 PROGRADE 并显示 "no node direction"。
- 参考系：默认中心体惯性（ECI）；节点方向用节点所在 frame 的实时 TNB；切换 frame 时目标重新计算。

### 2.3 姿态状态与时间步

- 状态：`q`（body→inertial，鼻锥 +Z）、`ω`（body 角速度，rad/s）、`I = diag(Ix,Iy,Iz)`、`τ_wheel`、`τ_rcs`、`ω_max`、`mode/target/roll`。
- v2 在 **Rust `sim::attitude`** 中积分姿态，C 内核保持 6-DOF 平移（D026/§9）；每帧/子步把当前鼻锥方向作为推力方向传给 `pc_sim_set_thrust`。
- 姿态积分：`q̇ = ½ q ⊗ [0, ω]`，`ω̇ = I⁻¹(τ − ω×(Iω))`；半隐式欧拉 + 归一化；子步 ≤5 ms（或 200–1000 Hz），warp>1 时冻结（见 §7）。

---

## 3. A.S.S. 控制律

采用 **BetterController** 的两级级联（删掉 MechJeb 的 4 套控制器，只保留默认律）：

### 3.1 误差

- 目标 `q_des`；当前 `q`。
- `q_err = q_des⁻¹ ⊗ q`（body 系），最短旋转；分解：
  - **鼻锥误差**：`φ = acos(d_z)`，轴 `a = normalize(−d_y, d_x, 0)`（体坐标），φ 为鼻锥到目标方向角；
  - **roll 误差**：`ψ = clampPi(2 atan2(q_err.z, q_err.w))`；
  - 误差向量 `e = (a_x φ, ψ, a_y φ)`（pitch, roll, yaw）。
- 大角度（>175°）冻结旋转轴，避免奇异。

### 3.2 速率目标（位置环）

```
α_max = τ_avail / I                       # 每轴最大角加速度
ω_max = max(α_max·T_stop, √(2α_max·θ_stop), π/T_flip)
        T_stop=2s, θ_stop=13.5°, T_flip=120s
φ_eff = Soften²·α_max/(2·Kp²)             # Soften=0.6, Kp=2.03

若 |e| > 2φ_eff:                          # 远距离：bang-bang 减速曲线
    ω_cmd = Soften·sign(e)·√(2α_max·(|e|−φ_eff))
否则:                                      # 近距离：位置 PID
    ω_cmd = PID_pos(e)   # Kp=2.03, Ti=1.97s, Td=0, 输出限幅 ±ω_max
ω_cmd = clamp(ω_cmd, ±ω_max)
```

- roll：`ω_cmd_roll *= rollWeight`，`rollWeight = clamp01((45°−φ_nose)/(45°−5°))`；roll 速率再限制为 `0.5·min(α_pitch,α_yaw)/max(noseRate,ε)`，避免 roll 抢 pitch/yaw。
- 近距离 PID 积分在误差快速变化/roll 未收敛时冻结（anti-windup）。

### 3.3 力矩（速度环）

```
ω̇_cmd = PID_vel(ω_cmd − ω)   # Kp=7.98, Ti=Td=0, 输出限幅 ±α_max
τ_cmd = I·ω̇_cmd
τ_cmd = clamp(τ_cmd, ±τ_avail)  # 逐轴；或按总力矩范数缩放
```

- 输出到执行器：反作用轮 + RCS 力矩；按可用容量比例分配/逐轴饱和：
  `τ_wheel = clamp(τ_cmd, ±τ_wheel_max)`，剩余由 RCS 补（若 RCS 姿态开启）。
- 平滑：一阶低通 `τ_smoothed += 0.1(τ_cmd−τ_smoothed)`（Torque smoothing），避免抖动。
- 死区：误差 <0.02° 且 |ω|<0.001 rad/s 时 `ALIGNED`，τ=0。
- 初始参数可用 MechJeb 默认；v2 UI 只暴露 `Max slew rate`、`Torque limit`（高级设置），不暴露 20 个 PID 参数。

### 3.4 无/弱力矩与饱和

- `τ_avail` 按轴计算；某轴为 0 时该轴不输出，其他轴继续；HUD 警告 "NO TORQUE"。
- 饱和时控制器仍稳定：积分冻结/抗饱和；不产生 NaN。
- 180° 反向：使用冻结轴/最短旋转，禁止除零；测试必须覆盖。

### 3.5 姿态执行器（v2.0）

- 反作用轮：`τ_wheel = (τwx,τwy,τwz)`，持续力矩，无燃料（或简化电量无限）。
- RCS：`τ_rcs` 作为补充力矩；同时可提供平移（v2.1 再细化）；RCS 开启时 A.S.S. 可用全部力矩。
- 无 gimbal/差分油门；单引擎。
- 与旧游戏不同：**RCS 产生姿态力矩**（旧游戏 RCS 只平移），这是为了 A.S.S. 手感；RCS 点火期间仍作用于姿态。

---

## 4. 引擎与燃料基线

- 引擎：`max_thrust T`（N），`mass m`（kg），`a_max=T/m`；推力沿 body +Z；油门 `u∈[0,1]`。
- v2.0 质量恒定、无限燃料：`a = u·a_max`；有限燃烧时长 `t_burn = |Δv|/a_max`（全油门）。
- 可选（v2.1，不在本轮）：`mdot = T/(Isp·g0)`，`m(t)=m0−∫mdot u dt`，`Δv=ve ln(m0/m1)`；C 内核需要 mass 更新/推力回调；会改变 M1/M5 黄金，单独里程碑。
- 引擎响应：一阶爬升 `u_eff` 时间常数 0.1–0.3s（可配），用于点火提前量；v2.0 可先理想瞬时，保留接口。
- 过热/撞击沿用现有事件。

---

## 5. 有限燃烧与节点执行

### 5.1 时间定义

- 节点 `t_node` = **燃烧中心时刻**。
- 全油门燃烧时长 `t_burn = |Δv|/a_max`（质量恒定时；若未来质量变化，按 MechJeb 的"烧掉前半 Δv 的时间"计算 `t_half`，不是简单 `t_burn/2`）。
- 点火时刻 `t_ign = t_node − t_half`，其中 v2.0 `t_half=t_burn/2 + t_spool`；AUTO BURN 的 warp 目标是 `t_ign − lead`（默认 lead=10–30s，玩家可配）。
- 燃烧期间实际 Δv 通过积分 `a dt`（或 C 内核 `dv_used`）累计；Δv 剩余 = 计划矢量 − 已交付矢量（方向投影）。

### 5.2 自动节点执行状态机

```
IDLE
  → (Execute node) INITIAL_WARP      // warp 到 t_ign − InitialLead(600s) 或直接到 lead
  → ALIGNING                         // 1×，A.S.S. NODE，检查对准/角速度
  → WARPING (可选)                   // 已对准且 autowarp，warp 到 t_ign − lead
  → LEAD                             // 1×，最后对准/检查
  → BURN                             // 点火、节流、实时积分
  → IDLE                             // cutoff，解除控制，标记节点执行
```

- 条件：
  - `ALIGNED`: 误差 <0.5–1°；
  - `settled`: |ω| < 0.001 rad/s（roll 可按设置忽略）；
  - 未对准到 `t_ign`：进入 `ALIGNING` 继续等/转；超过 `t_ign+max_late`（如 30s）标记 missed，不自动重规划。
  - warp 中不能转向：需要对准时自动降 1×。
- 自动节流（`ThrustForDv`）：
  ```
  a_max = T/m
  dv_spool = a_current·T_response
  a_des = (dv_left − dv_spool)/(τ_c + T_response)
  u = clamp(a_des/a_max, 0.01, 1)
  ```
  `τ_c=0.5s`（dv_left≤10 或低推力时 2s）；关机条件 `dv_left≤0.05 m/s` 或到达预测 cutoff。
- 手动模式：玩家按 Z/X/滑块；A.S.S. 目标可 `NODE`/PROGRADE 等；关机手动。
- 自动执行器不得使用"固定 HCI 方向"作弊：它必须通过 A.S.S. 指向并让真实姿态产生推力；实际偏差计入 Δv 误差。

### 5.3 节点执行与预测的关系

- 计划（plan）使用理想节点方向/Δv 生成预测；实机执行有姿态误差、节流误差，因此实际轨道与计划有偏差——这正是玩法。
- 执行器每 tick 用当前实际速度重新计算剩余 Δv 方向（实时 TNB），而不是缓存。
- 执行完成后节点标记 executed；可选保留/删除；计划后续段保留。

---

## 6. navball / HUD 姿态显示

- v2 自绘 navball（2D 投影球）：中心=鼻锥 +Z；显示：
  - 参考系标签（ECI/ECEF/HCI/节点 frame）；
  - PROGRADE/RETROGRADE/NORMAL±/RADIAL± 标记（绿/红/紫等）；
  - NODE 方向标记（金色）；
  - TARGET 标记；
  - A.S.S. 目标标记（高亮圈）；
  - roll 刻度、pitch 梯；
  - 误差弧（当前鼻锥到目标）。
- 投影：把单位方向 `d_world` 转到 body/屏幕：`screen = project(q⁻¹ d_world)`；背面点隐藏/变暗；与旧游戏 RCS gizmo 类似但升级为球。
- A.S.S. 快捷条与 navball 同色，点击设置目标。
- 燃烧 overlay：`ALIGNED` 后显示 `IGNITE`；`BURN` 显示剩余 Δv/进度；`CUTOFF` 闪烁。

---

## 7. 时间加速下的姿态

- **有轨 warp**（>1×）：姿态物理冻结；A.S.S. 保持/重新计算目标但不施力矩；不能转向；HUD 显示 `WARP: attitude frozen`。
- **物理 warp**（可选 ≤2×）：姿态积分继续；控制器用 `dt/0.02` 补偿增益；v2.0 建议燃烧/对齐只允许 1×，避免复杂度。
- warp-to 点火：在 `t_ign−lead` 停 1×；若目标时刻已过，标记 missed/立即进入 BURN（可配）。
- 用户手动停止 warp 优先；AUTO BURN 不强行重新拉起（参考 MechJeb `StoppedByOther`）。

---

## 8. 数据/API 变更（实现清单）

### 8.1 C 内核

- **不改变 6-DOF 状态**；新增/复用：
  - `pc_sim_set_thrust(dir, accel, dv_target)` 每控制子步调用；`dir = q·(0,0,1)`，`accel = u·T/m`。
  - 可选 `pc_sim_set_mass`/mass flow（v2.1，不在本轮）。
  - 预测仍用理想节点方向/Δv；姿态不进入 C 内核/预测，保持黄金回归。
- 若 C 内核 `pc_sim_step` 的步长大于姿态控制周期，拆成 ≤5–20ms 子步（live burn 1× 下单帧即可）。

### 8.2 `crates/sim`

- 新 `attitude.rs`：
  ```rust
  struct Attitude { q: Quat, omega: V3, moi: V3, torque_wheel: V3,
                    torque_rcs: V3, max_rate: f64 }
  enum SasMode { Off, KillRot, Orbital(OrbitalTarget), Node, Target, Advanced }
  enum OrbitalTarget { Prograde, Retrograde, NormalPlus, NormalMinus, RadialPlus, RadialMinus }
  struct AttitudeTarget { q_des: Quat, frame: FrameKind, roll: Option<f64> }
  fn resolve_target(state, node, mode) -> Option<Quat>;
  fn step(att: &mut Attitude, target: &AttitudeTarget, dt: f64) -> AttitudeStatus;
  ```
- `engine.rs`：`EngineSpec { max_thrust, mass, min_throttle, response_tau }`；`BurnPlan`（节点→点火/时长/Δv）；`BurnExecutor` 状态机。
- `FlightState` 增加 `attitude`, `engine`, `sas`, `burn_phase`, `ignition_time`, `dv_left`；保存/恢复。
- 预测不使用 attitude；燃烧计划预测用理想方向；手动燃烧期间的 live 预测见 docs/22。
- `ShipVisual` 增加 `torque`, `moi`, `max_rate`, `engine`。

### 8.3 App/UI

- `GameState`：`attitude`, `sas_mode`, `auto_burn`, `burn_phase`, `navball`, `throttle`；`advance` 每帧：
  1. 读取命令（A.S.S./油门/节点执行）；
  2. 解算目标，`attitude.step(dt)`；
  3. `pc_sim_set_thrust(q·+Z, u·T/m, dv_target)`；
  4. `pc_sim_step`；
  5. 更新 navball/HUD/预测请求。
- `Command`：`SetSas(mode/target)`, `SetThrottle`, `ExecuteNode`, `AbortBurn`, `KillRot`, `WarpToNode`.
- 新窗口 `A.S.S.`；HUD 快捷条；burn overlay；节点编辑器按钮。
- `GameHud` 字段：姿态误差、角速度、力矩、燃烧阶段、倒计时、剩余 Δv。

---

## 9. 测试/验收

| # | 测试 | 通过标准 |
|---|---|---|
| 1 | 6 种轨道目标方向 | 单位向量正确，与 v/r/h 公式误差 <1e-9 |
| 2 | 180° 反向翻转 | 稳定、无奇异；时间符合 `ω_max`/力矩 |
| 3 | 力矩/速率上限 | ≤τ_max、≤ω_max；无 NaN |
| 4 | 无目标/无 RCS | 阻尼到静止，不振荡 |
| 5 | 节点执行 | 自动对准→点火→关机；Δv 误差 <0.2 m/s；节点只执行一次 |
| 6 | 有限燃烧居中 | 计划/实机终点差 <1 km；点火/关机时刻符合 |
| 7 | 手动点火 | 推力沿鼻锥；姿态变化影响轨道；A.S.S. 方向正确 |
| 8 | 盲点火 | 无节点也能点火/关机，轨道变化可预测 |
| 9 | warp 规则 | 不越过点火；warp 中不转向；用户停止优先 |
| 10 | 非对齐 | 错过点火有明确状态，不静默重规划 |
| 11 | 存档 | 各阶段读档一致（含姿态/燃烧阶段） |
| 12 | 回归 | M1/M5 黄金测试不变（姿态关闭的路径） |

---

## 10. 陷阱

- **轴顺序**：MechJeb 内部 `(pitch, roll, yaw)` 与 KSP `(pitch, yaw, roll)` 不同；v2 用显式 `(x,y,z)` 轴并文档化，不做隐式交换。
- **半燃烧时长 ≠ 燃烧时长/2**（质量变化时）；v2.0 恒定质量可简化，但公式保留。
- **节点时间语义**：中心时刻 vs 点火时刻；UI 必须标明（默认中心）。
- **warp 中姿态冻结**：不能在 warp 中假装转向；需要先降 1×。
- **预测/实机不同步**：计划是理想，实机有姿态/节流误差；不要用实机状态偷偷覆盖计划。
- **反作用轮/ RCS 无穷力矩**：必须限幅，否则 A.S.S. 瞬移。
- **roll 耦合**：方向目标默认 kill roll；force roll 时单独控制。
- **NaN/零向量**：所有 normalize/除法加保护。
