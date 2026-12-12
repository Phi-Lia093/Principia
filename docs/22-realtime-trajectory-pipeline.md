# 22 · 实时轨迹/预测管线（平滑 + 加速不卡顿）

> 日期：2026-12-12。目标：一次性解决 v1/v2 的两个核心问题——**轨迹线在任意缩放/frame 下不平滑**、**加速/点火期间轨道预测卡顿**。原则：真 Principia 能做到，是因为它把"传播"与"绘制"分离，并用 C¹ 误差有界曲线 + 屏幕空间自适应重采样 + 异步单槽预测 + 缓存/裁剪。完整证据见 [principia pipeline notes](research/principia-pipeline-notes.md)、[旧轨迹平滑设计](19-trail-smoothness.md)。

---

## 1. 结论先行

当前 v2 的做法是：

- 每 2 s 在后台**整段重算** 90 天预测（600 s 采样）；
- 渲染器把预测点当**原始折线**画，只做 1 px 抽稀；
- 点火/换 frame 时整段预测被替换；
- 历史点不带速度，没有 C¹ 插值。

这必然产生折角、长直线、替换跳变和 CPU 卡顿。**建议推翻当前预测/渲染数据流**，改为：

```
sim 线程（固定步长 + 事件）
   └─ 原子世界快照（ship/propulsion/bodies/time）
        ├─ 预测 worker（单槽输入/输出，≤50 Hz，预算式）
        │     └─ 分段 C¹ Hermite 轨迹（error-bounded，增量/缓存）
        └─ 渲染线程（每帧只做屏幕空间自适应重采样 + 上传）
              └─ 轨迹/预测/markers
```

四个关键点（缺一不可）：

1. **曲线**：所有轨迹是带位置/速度的 cubic Hermite（C¹），带误差界；不是折线点。
2. **采样**：渲染时按**屏幕空间角误差**自适应细分（≈1 arcmin 或 0.35 px），顶点数封顶。
3. **异步**：预测在 worker 上算，单槽覆盖、非阻塞取最新；旧结果继续画并裁剪到当前时间。
4. **预算/缓存**：积分步数、顶点数、预测范围有上限；计划编辑只重算受影响段；warp/点火不触发全量重算。

---

## 2. 真 Principia 的机制（可直接借鉴）

| 机制 | 真 Principia | v2 采用 |
|---|---|---|
| 天体轨迹 | 分段 Chebyshev/Newhall，35 min 步长，1 mm 拟合误差，degree 3–17 | 星历本来就是 SPK Chebyshev，保留；不重新积分 |
| 飞船/计划 | `DiscreteTrajectory` B-tree，节点存 `(t,pos,vel)` + cubic Hermite + 误差界；10 m 降采样 | 同样：`Trajectory` 分段 + Hermite 节点 + 误差界 |
| 绘制 | `PlotMethod4`：屏幕空间自适应步长，RMS 视差角 ≤1 arcmin，4 点 Gauss，`Δt *= 0.9√(tol/err)`，顶点上限 10k | 采用屏幕空间自适应细分；算法可简化但误差口径相同 |
| 预测线程 | 每船 `RecurringThread`，20 ms，单槽输入/输出；主线程不等待 | 单预测 worker，单槽请求/结果，≤50 Hz |
| 旧结果 | 新预测未到时复用旧曲线，并 `ForgetBefore(now)` 裁剪 | 同样；`PredictionFrame` 带 epoch，渲染裁剪 |
| 计划编辑 | 从被编辑 maneuver 往后重算，前缀复用 | 分段计划 + `generation`，只重算后缀 |
| warp | 无特殊分支：warp = 每帧更大 Δt；coast 用 10 s 固定步长 symplectic | 固定步长 sim 线程；warp 只改每帧游戏时间；预测不重算 |
| 预算 | 1000 ephemeris steps/请求；预测 max_steps 2^24；顶点 10k；部分结果允许 | 同样思想：步数/顶点/时间预算；部分结果可用 |

---

## 3. 数据模型

### 3.1 轨迹点/分段

```rust
pub struct TrajectoryPoint {
    pub t: f64,          // 秒
    pub pos: [f64; 3],   // 惯性系 m（HCI/ICRF）
    pub vel: [f64; 3],   // m/s
    pub err: f64,        // 该节点 Hermite 的局部误差上界（m）
}

pub struct TrajectorySegment {
    pub points: Vec<TrajectoryPoint>, // 时间有序，至少 2 个
    pub t0: f64, pub t1: f64,
}

pub struct Trajectory {
    pub segments: Vec<TrajectorySegment>, // 可 Attach/Detach/Delete
    pub frame: FrameKind,                 // 生成时的显示/参考系（可选）
    pub generation: u64,
}
```

- 相邻点之间用 **cubic Hermite**：`p(s)=h00 p0+h10 Δt v0+h01 p1+h11 Δt v1`；C¹，端点切线一致。
- 点由 C 内核的积分步输出（每步 `pc_sim_step` 后记录 state）；点间距不必固定，按积分步长/降采样决定。
- **误差界**：用相邻点 Hermite 对真实轨迹的偏差估计；生成时可比较细分中点与 Hermite 中点的差；累计后决定是否降采样。v2 目标：预测/history 降采样容差 10 m（视觉无关），屏幕自适应保证外观。
- 帧/时间：轨迹存**惯性系**（HCI）；渲染时用 `frame_transform(sim, frame, t)` 按每个采样点时间转换（ECI/ECEF/…），与 M4/M5 修复一致。

### 3.2 快照/预测帧

```rust
pub struct WorldSnapshot {
    pub epoch: f64,
    pub state_id: u64,       // 每次物理状态/计划变化递增
    pub ship: ShipState,     // 含 pos/vel/propulsion(engine mode/thrust_dir/throttle/rcs)
    pub plan_generation: u64,
    pub bodies: Arc<[BodyState]>,
}

pub struct PredictionFrame {
    pub epoch: f64,
    pub state_id: u64,
    pub plan_generation: u64,
    pub coast: Arc<Trajectory>,
    pub plan_coast: Option<Arc<Trajectory>>,
    pub plan_burn: Option<Arc<Trajectory>>,
    pub markers: Vec<PredictionMarker>,
    pub impact: Option<ImpactPoint>,
    pub status: PredictionStatus, // Ready/Partial/Stale/Cancelled
    pub valid_until: f64,
}
```

- `PredictionFrame` 用 `Arc`，渲染线程只读；替换时旧帧在渲染完一帧后释放。
- `PredictionStatus::Stale` 时 UI 显示“预测更新中”，但仍画旧曲线（裁剪到 epoch 后）。

### 3.3 图层

| 图层 | 内容 | 来源 |
|---|---|---|
| history | 实际走过的轨迹（可窗口长度） | sim 历史（带 pos/vel） |
| coast | 当前状态 → horizon 的无动力预测 | 预测 worker |
| plan coast | 计划中各 coast 段 | 计划 worker / 增量 |
| plan burn | 计划中的有限燃烧段 | 计划 worker |
| markers | Ap/Pe/AN/DN/approach/impact/节点 | 预测/计划派生 |

---

## 4. 线程/调度

### 4.1 线程

```
UI/Render 线程
  ├─ 输入/命令 → sim 线程
  ├─ 读取 latest snapshot / prediction（Arc 交换，无锁）
  └─ 每帧屏幕采样 → 顶点 → GL

Sim 线程（固定步长）
  ├─ 跑 C 内核（平移 + 事件）
  ├─ 解析 A.S.S. 推力方向/主引擎/RCS（docs/21）；无姿态
  └─ 发布 WorldSnapshot（双缓冲/Arc）

Prediction worker（1 个）
  ├─ 单槽输入：最新 WorldSnapshot/计划/参数（覆盖旧请求）
  ├─ 单槽输出：最新 PredictionFrame（覆盖旧结果）
  └─ 预算式积分：每轮最多 N 步 / T ms，可被新请求取消

Plan worker（可选，或合并到 prediction worker）
  └─ 计划编辑后从受影响段往后重算
```

### 4.2 单槽/非阻塞（关键）

- `request(Put)` **覆盖**待处理请求；不排队，防止 warp/点火时积压。
- worker 每 20 ms 检查是否有新请求；有则算一个预算片；算完发布。
- 主线程 `take_latest()` 非阻塞；没有新结果就继续用旧的。
- 取消：`state_id/plan_generation` 变化时旧请求结果丢弃；worker 可在积分步之间检查取消标志。
- 禁止在 UI/渲染线程调用完整预测；禁止 `join` 预测线程。

### 4.3 预算

| 预算 | 建议值 |
|---|---|
| 预测 worker 唤醒 | 20 ms（≤50 Hz） |
| 单次预测积分步数 | 1000–5000 自适应步（可配；超出返回 partial） |
| 预测范围 | 默认 1–7 天（可见 horizon），飞行计划可 90 天；长范围用分段/降采样 |
| 渲染顶点/线 | 每线 ≤10 000（硬上限；超出截断并标 partial） |
| 屏幕角误差 | 1 arcmin 或 0.35 px，取更严 |
| 屏幕段长上限 | ≤12 px（超过强制再细分） |
| 最大细分深度 | 12（防止病态） |
| sim 每帧步数 | 有上限；warp 高时限制游戏时间/帧并显示 warp cap，不让渲染阻塞 |

---

## 5. 预测算法

### 5.1 当前状态预测（coast）

- 从 `WorldSnapshot` 的 ship state 克隆 C sim（已有 `clone_for_prediction`）。
- 以当前 engine 关闭/油门 0 积分为 coast；预测到 horizon 或碰撞。
- 每积分步记录 `(t,pos,vel)`；在追加时做**误差有界降采样**：
  - 比较新 Hermite 与上一段的累计误差；若 < 容差（10 m）则替换上一个点，否则追加。
  - 保留局部误差上界，供渲染决定采样。
- 预测段直接用 C 内核的步长；不要固定 600 s；在 LEO 下自适应步长自然更密。
- 记录到碰撞时刻（复用现有 impact 事件）；截断。

### 5.2 计划预测（分段）

- `FlightPlan` 由 coast/burn 交替段组成；每段是 `Trajectory`。
- 节点编辑：
  1. 找到被编辑节点所在的段 index k；
  2. 保留 `[0,k)` 段（前缀）；
  3. 从 k 开始重新积分（burn 段用理想 TNB/Δv，coast 段无动力）；
  4. 计划 generation +1；worker 单槽只算最新。
- 这样编辑第 n 个节点不会重算前面；也不会阻塞 UI。
- 计划 burn 段用**理想**方向/Δv（与实机分离）；实际执行偏差在 post-burn 比较。
- 计划与实机预测是两条线（颜色/线型不同，见 docs/18 §2.5）。

### 5.3 点火期间

- 点火期间实机状态连续变化，长 horizon 预测意义有限；策略：
  1. **短 horizon live 预测**（如 1–3 个轨道周期/到当前节点结束）以 10–20 Hz 异步更新，供玩家看“当前推力会把轨道带向哪”；
  2. 长 horizon / 计划预测保持旧值（标记 stale），直到 cutoff 后 re-anchor；
  3. 关机后立即请求新预测。
- 点火中切换 A.S.S. 推力方向/油门会改变短 horizon 预测；请求单槽覆盖，不排队；新结果未到前继续画旧线/淡出。
- 渲染对短 horizon 的新旧预测做**短交叉淡入**（100–150 ms）或按 epoch 对齐裁剪，避免跳变；如果新旧差异过大，优先画新线并让旧线淡出。
- 也可以选择点火期间只显示“计划线 + 实际 history”，不显示 live 长预测——这是简化选项；但短 horizon 预测更符合“实时物理”的反馈需求。

### 5.4 warp 期间

- warp 只让 sim 快速前进；**不重新积分预测**（除非跨越计划事件/点火/状态变化）。
- 已算好的未来曲线被复用，按当前时间裁剪 `ForgetBefore(now)`；渲染每帧只重采样。
- 预测 horizon 快用完时，worker 提前延长（在后台）；没及时完成就先画截断线，不阻塞。
- warp 改变 frame：轨迹点按样本时间做 frame 变换（已在 M4/M5 修复），不重算。
- 高 warp 下 sim 线程若跟不上：限制每帧游戏时间/显示“warp capped”，渲染不卡；不要在主线程补积分。

---

## 6. 渲染：屏幕空间自适应采样

### 6.1 目标

- 任意缩放/任意 frame 下，折线看起来就是曲线：
  - 屏幕弦高（曲线相对弦的偏差）≤ **0.35 px**；
  - 相邻顶点屏幕距离 ≤ **12 px**；
  - 切向连续（Hermite 共享速度）；
  - 顶点数 ≤10k/线。

### 6.2 算法（v2 简化版 PlotMethod4）

对每段 Hermite：

```
sample(t0), sample(t1) → 屏幕点 p0,p1
若屏幕距离 > MAX_SEG_PX 或 中点偏差 > MAX_CHORD_PX:
    t_mid = (t0+t1)/2
    计算 Hermite 中点 p(t_mid) 与弦中点 (p0+p1)/2 的屏幕距离 d
    若 d > tol 或 |p1-p0| > MAX_SEG_PX:
        递归 [t0,t_mid], [t_mid,t1]
    否则接受 [t0,t1]
否则接受
```

- `sample(t)`：Hermite 位置 → 当前 frame 变换（按 t）→ 相机相对 f64→f32 → 投影；
- 递归深度上限 12；每线顶点上限 10k，超出截断并标记；
- 接受后按 1 px 合并共线点（抽稀），减少顶点；
- 结果上传到 **持久 VBO**；只有轨迹版本/frame/camera 变化才重采样；避免每帧重新分配。
- 相机/缩放变化：重采样是 CPU 轻量操作（曲线求值 + 投影），不需要重新传播。

### 6.3 与 frame 变换

- 轨迹点是 HCI；采样时用 `frame_transform` 在 **t** 时刻变换到显示 frame；ECI/ECEF 下每个采样点的 frame basis 不同（旋转），因此必须在采样点时间求 transform。
- 为性能缓存 `FrameBasis(t)` 按段/采样点；旋转 frame 可用线性/四元数插值近似，但误差必须低于像素阈值。
- 对 HCI 这类惯性 frame，轨迹是长弧（物理正确），不应强行“绕地球”；UI 默认 ECI/ECEF（docs/18）。

---

## 7. 模拟线程与 warp

### 7.1 固定步长/事件

- Sim 线程循环：
  ```
  while running:
    now = clock
    dt_wall = now - last
    game_dt = dt_wall * warp_rate
    subdivide game_dt into ≤ max_substep (e.g. 0.05–1 s)
    for each substep:
      resolve_ass_target()                 # A.S.S. 瞬时方向 / 节点方向；RCS 轴
      pc_sim_set_thrust(thrust_dir, throttle*T/m)
      pc_sim_set_aux_accel(rcs_accel)      # RCS 平移微调
      pc_sim_step(t + substep)             # C 内核
    publish snapshot
  ```
- 点火/低空：warp 强制 1×；coast 可用高 warp。点火中切换 A.S.S. 方向不需要降 warp（本来就在 1×），下一子步生效。
- 高 warp 的 game_dt 很大：coast 用固定步长（10 s 量级）的积分器；C 内核当前自适应 RK45，可在 warp 时用 `h_max`/固定步长模式降低开销（实现时加 `pc_sim_step_fixed` 或在 cfg 限定 h_max）。
- 事件（impact/overheat/dv reached）在 substep 内处理；导致状态改变时立即发布快照并通知预测 re-anchor。

### 7.2 双缓冲/原子

- `ArcSwap<WorldSnapshot>` 或 `Mutex<Arc<...>>`；渲染每帧取最新。
- 预测 worker 只读快照；C sim clone 独立，互不阻塞。
- UI 命令走通道，sim 线程消费；不要在 UI 线程改物理状态。

### 7.3 帧预算

- 渲染/UI 目标 16.6 ms；sim/prediction 不在渲染线程。
- 预测 worker 单次 ≤5–10 ms CPU（预算片），可跨多轮完成；每轮发布 partial。
- 顶点生成 ≤2–3 ms；GL 上传用 buffer orphaning/持久映射（实现时按 renderer 能力）。
- 任何不确定成本（首次预测、计划编辑）都不允许阻塞 UI。

---

## 8. 为什么这能解决"加速时预测变化不平滑/卡顿"

| 问题 | 旧 v2 | 新设计 |
|---|---|---|
| 每 2 s 全量重算 90 天 | CPU 峰值、GC/分配、替换跳变 | 缓存曲线 + 单槽 + 预算；warp 不重算 |
| 预测点只有 600 s | 折线 | 误差有界 Hermite + 屏幕自适应细分 |
| 旧预测被整段替换 | 线跳变 | 旧结果复用/裁剪 + 短淡入；新结果就绪再换 |
| 点火时状态每帧变 | 预测不断失效/重算 | 短 horizon 异步更新；长 horizon 标 stale；关后 re-anchor |
| 换 frame/缩放 | 重算整条 | 只做屏幕重采样；frame 变换逐点 |
| 主线程等待 | 卡顿 | 禁止阻塞；非阻塞 `take_latest` |

---

## 9. 实现阶段（建议）

1. **曲线层**（M5.6a）：`Trajectory`/Hermite/降采样/误差界；C 内核步输出记录；单元测试（直线/圆/椭圆/双曲）。
2. **屏幕采样**（M5.6b）：自适应细分 + 顶点上限 + frame 变换 + 相机投影；无头几何测试（弦高 ≤0.35 px、段长 ≤12 px）。
3. **异步预测 worker**（M5.6c）：单槽、预算、取消、旧结果复用/裁剪；测试 warp/点火/编辑。
4. **计划增量**（M5.6d）：分段/前缀复用/编辑只重算后缀；测试 10 节点计划。
5. **sim 线程/warp**（M5.6e）：固定步/双缓冲/事件；高 warp 压测。
6. **app 接线**（M5.6f）：替换现有 prediction worker/renderer trail；HUD 状态；截图/性能基准。
7. 与 M5.7（A.S.S./点火）联调：点火期间的 live 预测和 re-anchor。

---

## 10. 测试/性能门槛

| 测试 | 门槛 |
|---|---|
| 合成圆/椭圆/双曲曲线屏幕采样 | 弦高 ≤0.35 px；段长 ≤12 px；无 >0.5 px 折角 |
| 多缩放 1e5…1e17 m | 同上；无可见切换 |
| 多 frame ECI/ECEF/MCI/SEL | 轨迹误差 ≤1 px；C¹ 连续 |
| 90 天 LEO 预测 | 首帧/后续更新 <10 ms worker 片；不阻塞 UI |
| warp 1…1e5 | 无 >1 帧 hitch；预测线稳定；裁剪正确 |
| 点火 10 分钟 | 短 horizon 预测 ≤20 Hz；UI 60 fps；无 NaN |
| 计划 10 节点编辑 | 只重算后缀；UI 不卡 |
| 顶点上限 | 每线 ≤10k；超限截断标记 |
| 回归 | M4/M5 截图/几何测试；黄金轨迹不受影响 |

---

## 11. 与 docs/19 的关系

- [docs/19](19-trail-smoothness.md) 是最初的"屏幕空间 Hermite + 自适应采样"设计；本文件扩展为完整**实时管线**（异步/缓存/计划增量/warp/点火），是 M5.6 的最终依据。
- docs/19 中"采样 600 s/每圈 9 点"的根因仍有效；新方案不再依赖固定采样，改用 C 内核积分步 + 误差有界降采样。
- 之前已修复的 frame 基底错配（每样本 frame 变换、默认 ECI）继续有效；新管线继续按样本时间变换。

---

## 12. 风险/简化

- **工作量大**：曲线/采样/worker/计划增量/线程化。可先做 M5.6a–c（曲线 + 采样 + coast 预测），再做计划增量/warp 优化。
- **锁/数据竞争**：用 `Arc` + 单槽 channel/原子交换，避免在渲染线程加锁。
- **确定性**：预测是只读副本；不影响 sim；黄金测试不受影响。
- **精度**：Hermite 降采样容差 10 m 对屏幕可能过大（近景）；渲染误差由屏幕自适应补齐，必要时把预测容差降到 1 m/局部加密。
- **frame 变换成本**：ECEF 每个采样点求 basis；缓存/插值；如果成为瓶颈，先在惯性 frame 生成曲线，再逐点变换。
- **高 warp sim 线程**：C 内核固定步长模式可能需要实现；若短期不做，限制 max warp 避免卡顿。

---

## 13. M5.6 实现记录（2026-12-12）

**已实现（核心管线）**：

1. **轨迹平滑（renderer）**：`build_trail_geometry` 对每个连续的前方可视 strip 用 Catmull-Rom（C¹）插值，转换为 cubic Bézier 后按**屏幕空间**递归细分：
   - 弦长 > `TRAIL_MAX_SEGMENT_PX = 12 px` 或弦高（中点偏差）> `TRAIL_MAX_CHORD_PX = 0.35 px` 时继续细分；
   - 最大深度 10；细分后再按 1 px 抽稀；顶点/线数上限沿用；
   - camera-plane / NaN 仍会打断 strip；f64→camera-relative f32 保持不变。
   - 新增 12 点/圈的粗轨道回归测试：任何相邻输出段 ≤18 px，且顶点数大于输入点数（证明细分生效）。
2. **自适应预测采样（sim）**：默认 `sample_dt = 0`，按中心体角速率取约 **12°/样本**（LEO 实测最大间隔 **184.8 s**；旧固定 600 s ≈ 39°）。显式 `sample_dt` 仍可用于确定性测试。
3. **异步单槽 worker（sim）**：`PredictionWorker` 从"无界任务队列"改为 **单槽请求/单槽结果**：新请求覆盖待处理请求，结果只保留最新；worker 忙时不会积压旧预测。请求不再阻塞 UI。
4. **app 预测生命周期**：
   - 删除"每 2 s 全量重算 90 天"的定时器；只在计划/节流/燃烧结束/warp 到达/预测将过期时请求；
   - 新预测未就绪时继续画旧预测；过去样本裁剪，**整条都已过期时仍保留旧曲线**（coast 轨道形状仍有效），避免高 warp 时线消失；
   - 预测剩余 <10% 时后台刷新；HUD 显示 `computing`；
   - 燃烧结束自动 re-anchor。
5. **warp 帧预算（app）**：每帧最多约 **4 ms**、最多 64 个 ≤50 000 s 的积分片；未消化的游戏时间进入 `sim_backlog`，下一帧继续；事件/暂停清空 backlog。高 warp 下 warp 推进速度可能低于标称倍率，但渲染不 hitch。极端 warp（≥1e5×）不刷新长预测、把显示点抽稀到 ≤4096，避免 worker/变换拖慢渲染。
6. **CLI staging**：`--camera-dist METRES`、`--warp-index N` 用于截图/性能验证。

**实测**：
- `cargo test --workspace --all-targets` 全绿；clippy `-D warnings` 全绿。
- 90 天 LEO 自适应预测约 42k 点，app 启动+预测+截图约 7 s（release）。
- 最高 warp（1e7）600 帧墙钟 6.96 s（≈86 fps，含启动/预测）；无 >1 帧 hitch。极端 warp 下暂停预测刷新并把曲线抽稀到 ≤4096 个 CPU 变换点，保留旧曲线并显示 computing。
- 截图：`tests/golden/screenshots/m56_zoom.png`（2e7 m，ECI，平滑 LEO 环）。

**本轮未完成的 docs/22 完整目标（后续）**：

- 仍是 Catmull-Rom（positions）而非带速度的 Hermite；屏幕误差由 12° 采样 + 自适应细分保证，未实现按真实曲线误差的严格上界。
- 未实现**计划增量重算**：编辑节点后仍重算整条 plan；单槽 worker 保证不积压，但大计划编辑仍有一次全量成本。
- 未实现**独立 sim 线程**；warp 用主线程帧预算 + backlog。
- 未实现**点火期间的短 horizon live 预测**：燃烧中保留旧预测，结束后 re-anchor；M5.7 接入真实油门/方向时再补。
- 未做持久 VBO/几何缓存；每帧重建 CPU 顶点（已验证不是瓶颈）。