范围（scope）：模拟核心——数据模型与所有权、Dormand–Prince RK45 积分循环、力模型（N 体/星历混合/球谐/大气/推进/RCS/姿态）、前向预测、worker 线程、梯度优化器、数值质量与风险。
源码（sources）：`src/core/physics.c`(2300)、`physics.h`(603)、`prediction.c`(851)、`prediction.h`(111)、`planopt.c`(220)、`src/worker/predworker.c`(287)、`predworker.h`(87)；配置 `config/solar_system.json`、`config/static.json`、`config/bodies.json`。
约定（conventions）：SI 单位；时间为自 `epoch_jd`（默认 J2000）起算的 sim 秒，星历查询用 TDB = `(epoch_jd-2451545)*86400 + t`（`src/core/physics.c:675-677`）；位置/速度为日心惯性 HCI（约 ICRF）米/米每秒；未能核实处标 `待验证`。

# 04 · 模拟核心：自适应 RK45 N 体、力模型、预测与规划

## 1. 数据模型与所有权

| 类型 | 关键字段（单位） | 归属与生命周期 |
|---|---|---|
| `BodyDef` | `name[64]`、`parent[64]`（名字，非索引）、`mass`(kg)、`radius`(m)、`type`(PLANET/STAR/SHIP)、`gm`(m³/s²，0=用 G·mass)、`grav`(const `GravityModel*`)、`ephemeris`、`naif_id`、`has_state`、`thrust`(N)、`isp`(s)、`fuel_kg`(保留)、`atmo_density`(kg/m³)、`atmo_scale_h`(m)、`drag_cd`、`max_skin_temp`(K)、`torque`(N·m)、`rcs_thrust`(N) | 值类型，随 `Body` 拷贝；`grav` 指向程序级注册表（`src/core/config.c:15-23,45-56`），`BodyDef` 拷贝共享同一指针（`src/core/physics.h:91-93`） |
| `Body` | `def`、`pos`(m)、`vel`(m/s)、`mass`(kg，当前总质量) | `System.bodies[]` 由 `System` 以 `malloc/free` 拥有（`src/core/physics.c:83-89,1641-1660`） |
| `IntegratorConfig` | `rtol`、`atol_pos`(m)、`atol_vel`(m/s)、`h_initial`(s)、`h_max`(s，0=不限)、`max_steps`、`trail_dt_min`(s)、`trail_dt_pow`、`trail_cap_total`、`trail_cap_min`、`h_max_local`、`h_max_local_live` | 值类型，每个 `System` 内嵌一份（`src/core/physics.h:154-185`）；`system_init` 给默认值（`src/core/physics.c:60-69`），`config_load` 用 JSON 覆盖（`src/core/config.c:463-476`） |
| `Manoeuvre` | `burn_time`(s，居中燃烧中点)、`dv_tnb`(m/s，burn-plot Frenet 分量)、`firing_center`(天体索引，-1=HCI)、`executed`、`anomalous`、`dv`(解析后的 HCI 冲量)、`dv_axes[3]`(T/N/B，HCI) | 值类型，存在 `FlightPlan.m[]` 动态数组里（`src/core/physics.h:200-208`） |
| `FlightPlan` / `FlightPlans` | `m/cap/n`、`focus`、`final_time`、`coast_pe_r[n+1]`、`coast_inc[n+1]`、优化器字段；每船最多 `PLAN_MAX_PLANS=4` 个 plan，`selected` 为武装 plan | 节点数与 coast 缓存均动态增长（`src/core/physics.h:189-251`）；`plan_setup/free/ensure_cap/copy_into` 管理（`src/core/physics.c:179-258`） |
| `ShipState` | `body`(bodies 索引)、`plan_set`、`firing_center`、燃烧状态（`burning/burn_kind/burn_start/burn_start_mass/burn_duration/burn_target_dv/burn_dir/burn_result`）、`dv_used`、`skin_temp`、`crashed`、`throttle`、`burn_direction`、RCS（`rcs_mode/rcs_cmd/rcs_key[6]`）、姿态（`att_fwd/att_up/att_right/angvel/moi/torque_max`） | 每艘 `BODY_SHIP` 一个，`System.ships` 由 `system_setup_ships` 以 `calloc` 拥有（`src/core/physics.c:97-130`） |
| `System` | `G`、`bodies*`、`count`、`epoch_jd`、`const SpkSet *ephem`（不拥有）、`ephemeris_files[12][256]`、`icfg`、`sim_time`、`ships*`、`n_ships`、`active_ship`、`anchor*`、`anchor_time`、`work*`、`work_n` | `System` 拥有 `bodies/anchor/ships/work`（`system_free`，`src/core/physics.c:78-95`）；`ephem` 由调用方拥有并在用完后 `system_ephemeris_close`（`src/core/physics.h:325-359,392-399`；`src/main/main.c:2471-2476`） |

其他共享对象：`SpkSet` 是只读多 kernel 集，`SpkHint`（`{kern,seg}`）是每次积分栈上的查询缓存，头文件明确“不跨线程共享”（`src/core/spk.h:68-74`）。

不变量（重实现必须保持）：
1. 只有一个 `BODY_SHIP` 时 `active_ship==0`；`ShipState.body` 是 `bodies[]` 索引，`ships[]` 与 `BODY_SHIP` 出现顺序一一对应（`src/core/physics.c:104-128`）。
2. “星历体不是积分状态变量”：`body_is_state_variable()` 仅对 `!def.ephemeris` 返回真（`src/core/physics.c:785-788`）；状态向量 `y` 只含积分体（`src/core/physics.c:1212-1217`），星历体由 kernel 在评估时刻提供。
3. `anchor` 是不可变 t=0 快照（`src/core/config.c:698-702`；save 加载后等于加载时刻状态，`src/core/save.c:606-611`），只含 `Body`，不含 `ShipState`/plan 执行标志——见风险 7。
4. 计划节点列表无上限、已执行节点保留为历史；`plan_first_unexecuted()` 跳过 `executed` 与 `anomalous`（`src/core/physics.c:260-265`）。头文件声称“已执行节点构成时间有序前缀”（`src/core/physics.h:210-214`），但 `plan_insert_manoeuvre` 不强制时间有序（`src/core/physics.c:275-292`），实际执行按 `burn_time` 最小者（`src/core/physics.c:1696-1707`）——前缀只是 UI/生命周期约定，见风险 12。
5. coast 缓存恰有 n+1 项，`plan_analyze_coasts` 每轮先整体重置为 `-1`/`NaN` 再按“节点之间/首尾”切段（`src/core/physics.c:1994-2021`），长度 <1 s 的段跳过。
6. `Trail` 是“同一 index 对应同一 sim 时间”的对齐数组（抽稀用所有 trail 的 kept 掩码并集，`src/core/trail.h:32-44`；`src/core/trail.c:119-257`）；时间严格递增（`test/test_physics.c:529-532,939-944`；`test/test_real.c:172,205-211`）。
7. 保存/加载持久化 `sim_time`、`dv_used`、`skin_temp` 与整份 plan_set（`src/core/save.c:100,173-185,317-543`）。

## 2. 积分循环（Dormand–Prince RK45）

### 2.1 状态打包与工作缓冲

`System.work` 是每 `System` 独占的 scratch，布局 12 个 `m=6·nstate` 的 double 缓冲：`y, y5, y4, k1..k7, atol, yprev`，另有 16 个 double 余量（`src/core/physics.c:664-671,1236-1246`）。**它不是线程安全的**（`src/core/physics.h:356-357`），因此 worker/预测/优化器都先深拷贝出独立 `System` 并置 `work=NULL`（见 §5）。`atol[]` 按 3 个位置分量 `atol_pos`、3 个速度分量 `atol_vel` 初始化（`src/core/physics.c:1247-1250`）。

### 2.2 Butcher 表（代码里逐字硬编码，`src/core/physics.c:1302-1327`）

| stage i | c_i | a_ij（j<i） |
|---|---|---|
| 1 | 0 | — |
| 2 | 1/5 | 1/5 |
| 3 | 3/10 | 3/40, 9/40 |
| 4 | 4/5 | 44/45, −56/15, 32/9 |
| 5 | 8/9 | 19372/6561, −25360/2187, 64448/6561, −212/729 |
| 6 | 1 | 9017/3168, −355/33, 46732/5247, 49/176, −5103/18656 |
| 7 | 1 | 35/384, 0, 500/1113, 125/192, −2187/6784, 11/84, 0 |

5 阶解 b：`35/384, 0, 500/1113, 125/192, -2187/6784, 11/84, 0`；4 阶解 b\*：`5179/57600, 0, 7571/16695, 393/640, -92097/339200, 187/2100, 1/40`（`src/core/physics.c:1319-1327`）。第 7 个 stage 的 k7 在 5 阶解 `y5` 处求导，因此下一步可直接复用（FSAL）：接受后 `memcpy(k1,k7)`（`src/core/physics.c:1553`），被拒时 k1（t,y 处导数）保持有效。

误差直接用 “b−b\*” 组合在每一步内计算，不做 `y5−y4` 相减以免 ~1e11 量级抵消（`src/core/physics.c:1329-1337`）：

```
e_i  = he · ( D1·k1 + D3·k3 + D4·k4 + D5·k5 + D6·k6 + D7·k7 )_i
sc_i = atol_i + rtol · |y5_i|
err  = sqrt( (1/m) · Σ (e_i/sc_i)² )           // 均方根范数
factor = 0.9 · err^(−1/5)   (err==0 → 5.0)     // 指数 −0.2
factor = clamp(factor, 0.2, 5.0)
err ≤ 1 接受：y←y5, t←t+he, h←he·factor；否则拒绝，仅 h←he·factor
```

对应 `src/core/physics.c:1338-1349`（误差/因子）与 `1351-1352,1554,1601-1604`（接受/拒绝更新）。每步 7 次 `derivs`（首步另有一次初始化，`1287`），误差指数 −1/5、安全因子 0.9、上下限 0.2/5 都是标准 DOPRI5 取值。

### 2.3 步长上限（h_max / h_max_local / h_max_local_live）

- 固定上限：`icfg.h_max`；配置为 100 s（`config/solar_system.json:23`）。0 表示不限制（`src/core/physics.c:64`）。README 解释：没有它 RK45 会把步长拉大到 LEO 周期的显著分数、截断误差持续抽走能量直到撞星（`README.md:685-690`）。
- 局部上限 `system_local_h_max(q)`：取离 q 最近的非 ship 天体的 μ，`T=2π√(d³/μ)`，`h=max(base, 0.02·T)`（约 50 步/圈），再封顶 86400 s；无天体时给 86400；`base = h_max>0 ? h_max : 100`（`src/core/physics.c:638-655`）。LEO 的 T≈5.5e3 s → 0.02T≈111 s ⇒ 局部上限略高于 100 s。
- `rk45_h_cap()`：只有 `h_max_local`（预测）或 `h_max_local_live`（实机）为真才启用；扫描状态向量找到 ship 的当前 y 位置并调用 `system_local_h_max`，否则返回固定 `h_max`（`src/core/physics.c:1195-1206`）。
- 预测路径：`integrate_into`/`system_integrate_plan` 把 `icfg.h_max` 设为 `system_prediction_h_max(src)`（= ship 当前局部上限）并置 `h_max_local=true`（`src/core/prediction.c:219-224`；`src/core/physics.c:2076-2077`）。实机由配置 `"h_max_local_live": true` 开启（`config/solar_system.json:24`），从而日心巡航可取 ~1 天步长。
- 上限在初值（`src/core/physics.c:1284-1286`）、接受后（`1554-1556`）、拒绝后（`1602-1603`）均被夹紧；每个子积分都以 `h = h_initial`（默认 60 s）重启（`1282-1283`）。

### 2.4 主循环、trail 记录与取消

`rk45_integrate`（`src/core/physics.c:1210-1608`）把 `[t0,t1]` 积完；`t+he > t1` 时截断 `he=t1-t`（`1299-1300`）；`cancel` 只在每步循环顶部检查（`1290-1291`），命中即返回当前 t（调用方随后写回 `y` 与 `sim_time`）。`max_steps` 默认 2,000,000 **每次调用**（`65`），超限打 stderr 并 break（`1292-1295`）。`t1<=t0` 直接返回 `t0`（`1252`）。

Trail 记录与自适应步长解耦（`src/core/physics.c:1511-1551`）：
- 记录积分起点；已记录到 `t0` 时跳过（分块/燃烧切分续写，`1256-1280`）。
- 记录判据 `t - last >= dt_t - 1e-12` 或 `t >= t1-1e-9`（最后一点必记）。`dt_t = trail_dt_min`（默认 100 s）；当 `el = t-t0 > 86400` 时 `dt_t *= (el/86400)^trail_dt_pow`（默认 0.85）；**任一 ship 正在燃烧时把 `dt_t` 夹到 2 s**，下限 1 s（`1519-1531`）。
- 达到 cap 前先 `trail_thin_adaptive` 抽稀再追加（`1533-1534`）；追加所有积分体（来自 y）与所有星历体（在 TDB 时刻重新查询 kernel，`1535-1549`），保证同一 index 同一时刻。
- 每体抽稀容差 `tau = max(50 m, 3e-4 · r_parent)`（`src/core/physics.c:994-1004`）。

`system_warp_chunked`（`src/core/physics.c:2234-2265`）是公开 API：若目标时间在过去，先从 `anchor` 恢复 bodies 并置 `sim_time=anchor_time`（`2238-2242`），删掉 trail 中 `t>=t0` 的点（`2243-2250`），然后按原始起止时间等分 **8 块**（chunk 边界不漂移，`2255-2259`）逐块 `system_integrate(..., apply_maneuver=true, ..., NULL)`（`2260`），块间调用 `yield_fn`，任一架船死亡即 break（`2262`）。`system_warp` 只是无 yield 的包装（`2230-2232`）。

### 2.5 机动事件定位（燃烧切分）

`apply_maneuver=true` 时 `system_integrate` 用外层状态机（`src/core/physics.c:1672-1774`）把燃烧窗口切成若干 `rk45_integrate` 子段：
1. 先完成任何正在跑的 scheduled burn（所有船中结束最早者），`bend=min(burn_start+duration, t_to)`（`1674-1695`）。
2. 在所有船的“首个未执行节点”里取 `burn_time` 最早者；超过 `t_to` 则停（`1696-1709`）。
3. 缓存冲量失效检测：若 `|dv|` 与 `|dv_tnb|` 相差 >1e-6，先 `resolve_manoeuvre_live` 重解析，保证按“当前 Δv 大小”点火（`1719-1729`）。
4. 有发动机且 |Δv|>1e-6：**居中有限燃烧**，`t_burn=|Δv|·m/T`，`bstart=bt−t_burn/2` 夹到 `t`，积到 bstart 后 `start_scheduled_burn`（`1746-1760`）；`start_scheduled_burn` 立即把节点标 `executed=true`（`1614-1626`），跨 warp chunk 不会二次点火。
5. 无发动机：积到 `bt` 后直接在 y 上加冲量（`1762-1773`）。
6. 节点循环结束后（`1775-1793`）再补完仍在跑的 scheduled burn，最后积到 `t_to`；任何时刻 `system_any_ship_dead` 为真就停（`1689,1757,1786,1791`）。

燃烧期间 `derivs` 对每艘 burning ship 施加 `a = thrust / burn_start_mass`（`src/core/physics.c:865-882`），每接受步把 `dv_used += (thrust/burn_start_mass)·he` 并对 RCS 记账（`1360-1392`）。`finish_burn` 置 `burn_result=1`、`burning=false`（`1631-1639`）。

### 2.6 死亡事件（撞击/过热）停机

每个接受步之后、对每艘未死船（`src/core/physics.c:1393-1510`）：
- 先用 `pcur/vcur` 刷新所有非状态体（星历体在**当前 t** 重新查 kernel 并写回 `s->bodies`，`1407-1426`），再做最近天体查询。
- **撞击**：若 `d < R_body + R_ship`，在 `[yprev, y]` 上对位置做线性插值二分 **14 次**（`1461-1469`），把**整个状态向量**按 `s_imp` 插值（`1472-1473`），`t=(t-he)+he·s_imp`，写回 ship 状态，`crashed=true`，`dead=true`（`1474-1480`）。
- **过热**：取最近天体 `alt=max(0,d-R)`、`H`、`rho=ρ0·e^{−alt/H}`、`v_rel=v_ship−v_body`、`q=0.5·rho·|v_rel|³`、`T_eq=T_start+Δ·q/(q+q_ref)`，用**精确指数松弛** `T ← T_eq + (T−T_eq)·e^{−he/τ}`（对任意 he 稳定），`T≥T_max` 时把 T 停在 T_max 并记死（`1489-1509`）。
- `dead` 置真后跳出，整个子积分结束（`1552`）；`system_integrate` 的各个阶段都检查 `system_any_ship_dead` 并提前收尾，最后 `sim_time` 写为**实际到达的 t**（`1804-1808`），因此活体状态停在死亡事件处，供 HUD/死亡菜单使用。

不变量（本节）：
- 一次 `rk45_integrate` 内 t 单调不减、绝不越过 t1；接受的 y 是 5 阶解，误差是 5 阶−4 阶。
- accepted 步长满足 `h ≤ rk45_h_cap(...)`；下次子积分从 `h_initial` 重新开始（这使分段/分块不改变 ODE 解，但改变步长序列，见风险 13）。
- trail 起点、每个网格点、终点写入同一自适应步序列；所有体共享时间网格；任何步行进都可能有死亡/燃烧事件，事件后状态被“停在”事件时刻。
- 节点执行以 `executed` 标志幂等（跨 chunk 不重复烧），取消标志只在 RK 步循环顶生效。

## 3. 力模型

`derivs(s, t, y, dydt, hints, stage, recv_tol)`（`src/core/physics.c:790-964`）是一次导数评估的全部内容：N 体点质量 + 球谐 + 发动机推力 + RCS + 大气阻力；每步调用 7 次。

### 3.1 点质量 N 体与源裁剪

对每个积分体 i（接收者）：

```
a_i = Σ_{j≠i, j 非 BODY_SHIP}  μ_j · (r_j − r_i) / |r_j − r_i|³
μ_j = (def.gm > 0) ? def.gm : G · def.mass        // gm 覆盖永远优先
```

（`src/core/physics.c:1027-1032` 定义 μ；`824-845` 计算。）只有积分体接收加速度；`BODY_SHIP` 作为源被跳过（`829`）——船感受一切、但不吸引任何东西（单船 sandbox 因此无船-船引力）。球谐项在同一个源循环内追加（`851-856`）。

源裁剪（`835-839`）：若 `μ_j/r² < rtol · a_max(接收者)` 则跳过该源及其球谐项；`a_max` 是上一接受步算出的“接收者主导加速度”（`1581-1585`），首步 `recv_tol=0` 即不裁剪（`1231-1235`）。`rtol=1e-10` 下这会把 Io/Titan 等从 LEO 内层循环里剔掉，而保留地球/月球/行星。

### 3.2 星历体混合模式与回退

- 每艘/每个积分体在 `y` 中；星历体不进入 `y`（`785-788`）。
- `derivs` 中星历源的取值：若该源的 `stage[i]` 为真则在**当前评估时刻 t** 查 kernel，否则复用 `s->bodies[i].pos/vel`（每接受步刷新一次）（`806-815`）。首步 `stage` 全真（`1229`）；每个接受步后按“该源位置在一个步长内的误差 `|v_j|·h_cap·μ_j/d³` 是否超过接收者 `rtol·a_max`”重分类 `stage`（`1557-1600`），从而把“每个 RK stage 全量 kernel 查询”削减到只对近/重的源。
- 实机状态：`refresh_ephemeris_at` 在积分开始/结束刷新所有星历体（`680-697,1253,1807`），并且**每个接受步**把最新 kernel 状态写回 `s->bodies`（`1407-1426`），保证最近天体查询、`h_max_local_live` 选天体、活体 trail 都不过期。
- 回退：`demote_uncovered` 在 kernel 打开时（`739-763`）、每次 `system_integrate` 开始时按 `t_to`（`1647`）、以及 plan 积分末尾（`2089`）检查；任何星历体在该 TDB 时刻无 kernel 覆盖 → 清 `def.ephemeris`、打一次性警告（“falling back to the n-body integrator”）、继续用当前/存档初始状态做积分（`707-726`）。`has_state` 只影响警告文案（`721-724`），回退总是从现有 pos/vel 继续。
- `system_ephemeris_open` 对缺失 kernel 的处理是“跳过并警告，仍返回 true”（`753-762`），与头文件“任一 kernel 打开失败返回 false”的说明不一致（`src/core/physics.h:392-396`），见风险 5。

### 3.3 球谐重力（`system_harmonic_at_center`）

`src/core/physics.c:1049-1187`。门控与旋转：`def.grav==NULL` 或 `nmax<2` 或 `ref_radius<=0` 返回 0；`ρ > 30·ref_radius` 直接 0（`1054-1065`）；身体固定系由极点 `pole` 与 `θ = w0 + spin·(t − ref_epoch_s)` 构造（`1067-1086`）；在体固系里 `x = c·bx + s·by, y = −s·bx + c·by, z = bz`。距离自适应截断：`ρ/R > 2` 时 `N ← min(N, max(2, ceil(9/log10(ρ/R))))`（`1105-1114`），N 另有上限 39。注意坐标系注释：代码/配置注释称 `pole` 是 “ecliptic frame”（`src/core/physics.h:59-65`；`src/core/config.c:358-361`），但 `config/bodies.json` 给地球 pole=(RA 0°, Dec 90°)、水星 (281.01°, 61.41°)，这组数值只在 **ICRF 赤道系**下成立（与 README 的 “坐标为 ICRF” 一致），“ecliptic”说法疑为陈旧（`待验证`，帧细节属 frame 文档）。

归一化 Legendre 递推（Vallado，堆栈 `P[40][40]`/`dP[40][40]`，无静态状态，故可并发）（`1115-1147`）：

```
P̄00=1；P̄10=√3·sinφ, P̄11=√3·cosφ（dP̄ 同式求导）
m==n   : P̄nn = √((2n+1)/(2n))·cosφ·P̄(n-1)(n-1)
m==n-1 : P̄n(n-1) = √(2n+1)·sinφ·P̄(n-1)(n-1)
else   : P̄nm = a·sinφ·P̄(n-1)m − b·P̄(n-2)m
a = √((2n−1)(2n+1)/((n−m)(n+m)))，b = √(((n+m−1)(n−m−1)(2n+1))/((n−m)(n+m)(2n−3)))
```

场求和与加速度（`1149-1186`，`q=R/ρ`，`V=C̄nm·cos(mλ)+S̄nm·sin(mλ)`，`W=−C̄nm·sin(mλ)+S̄nm·cos(mλ)`）：

```
sum_r   = Σ_{n=2..N} Σ_{m=0..n} (n+1)·q^n·P̄nm·V
sum_phi = Σ q^n·dP̄nm·V
sum_lam = Σ (m>0) m·q^n·P̄nm·W/cosφ
a_r = −(μ/ρ²)·sum_r ； a_φ = (μ/ρ²)·sum_phi ； a_λ = (μ/ρ²)·sum_lam
a_x = a_r·cosφ·cosλ − a_φ·sinφ·cosλ − a_λ·sinλ
a_y = a_r·cosφ·sinλ − a_φ·sinφ·sinλ + a_λ·cosλ
a_z = a_r·sinφ + a_φ·cosφ
world = rx·w_x + ry·w_y + pole·a_z，其中 w_x = cosθ·a_x − sinθ·a_y，w_y = sinθ·a_x + cosθ·a_y
```

注意：`system_harmonic_at` 是便捷包装，用 `s->bodies[body].pos` 当中心（`1040-1042`，仅测试调用，`test/test_physics.c:424`）；而 `derivs`/burn-line 必须调用 `_at_center` 并显式传入**评估时刻**的源位置（`src/core/physics.c:851-856`；`src/core/prediction.c:482-483`；头文件 `src/core/physics.h:596-601` 解释：长 warp 中 `bodies[j].pos` 只在积分端点刷新，用错中心会发散）。测试用纯 C̄20 场校验赤道加速度 `−1.5·J2·μ·R²/r⁴` 相对误差 <1e-6，并用解析进动率校验 30 圈 RAAN 漂移 <5%（`test/test_physics.c:386-472`）。

### 3.4 大气阻力与加热

仅在 `derivs` 中作用于 ship（`src/core/physics.c:921-963`）：最近非 ship 天体 `nb`（按当前步位置与 `p[]`）；`alt=max(0,d−R)`；`H = atmo_scale_h>0 ? 之 : 8500`；`rho=ρ0·e^{−alt/H}`；`v_rel = v_ship − v_nb`；`Cd` 默认 0.4；`A=π·R_ship²`；质量取常数湿质量：

```
a_drag = −0.5·rho·Cd·A·|v_rel|·v_rel / m_ship
```

（`944-962`）。`atmo_density<=0` 的天体视为无大气。大气随天体平移、无风；天体为完美球体（`src/core/physics.h:119-129` 的模型注释）。

加热**不在 RK stage 内**，只在每个接受步之后（`1482-1509`，见 2.6）：对流热流 `q=0.5·rho·|v_rel|³` 驱动平衡温度，指数松弛、`T>=T_max` 死亡并停在 T_max。因此加热是单向耦合：不影响轨迹积分；阻力则每个 stage 都在 `derivs` 里生效。

### 3.5 推进：scheduled / manual / RCS

- `t_burn = |Δv|·m_wet/thrust`（质量恒定；`src/core/physics.c:405-431`，`system_burn_duration_centered` 与非居中实现相同）。
- **scheduled**：引擎船在节点处自动执行居中燃烧，方向固定为 `normalize(mn.dv)`（`1614-1626,1746-1760`）；每接受步 `dv_used += a·he`（`1360-1376`）。
- **manual**：`system_start_manual_burn` 置 `burn_kind=2`，`burn_dir=att_fwd`（`433-450`）；`derivs` 对 kind==2 使用**当前 `att_fwd`**（`874-876`），即推力方向随反应轮指向鼻子，而不是每步重算 Frenet（与 `physics.h:266-268` 的注释不符，见风险 6）。游戏循环在 `throttle>0 && !burning` 时启动、`throttle<=0` 时停止（`src/main/main.c:5794-5799`）；AUTO BURN 仍走 scheduled 节点燃烧，只是把 warp 保持在可见档（`src/main/main.c:5906-5940`）。
- **RCS**：`rcs_cmd` 各分量 ∈{−1,0,1}，世界方向 `w = v̂·cmd.x + ĥ·cmd.y + r̂·cmd.z`（局部轨道系，父天体；`src/core/physics.c:891-919`），`a = (rcs_thrust/m)·w`——**不归一化**，多轴同按即 √k 倍推力；`dv_used += (rcs_thrust/m)·he·|cmd|`（`1386-1391`），与实际 |w| 一致。

### 3.6 姿态 PD 控制器

`system_attitude_resolve`（`src/core/physics.c:513-551`）在“船当前父天体的局部轨道系”里解析 SAS 目标：`v̂/ĥ/r̂`，`NODE` 取下一未执行节点的 `normalize(dv)`；`firing_center` 只影响机动 Δv 的 T/N/B 表达，不影响 SAS 方向。`system_update_attitude`（`558-633`）：

```
τ=1.2 s, ω_max=0.6 rad/s
axis = normalize(att_fwd × target)，θ = atan2(|cross|, dot)   // 180° 反平行时取任意垂直轴、θ=π
ω_des = axis · θ/τ
torque = moi·(ω_des − angvel)，|torque| 截到 torque_max
angvel += (torque/moi)·dt；|angvel| 截到 ω_max
basis ← Rodrigues(angvel, dt·|angvel|)·basis，再正交归一
无目标/无轮：angvel *= exp(-dt/2)
```

`moi = max(1, 0.2·m·r²)`（`src/core/physics.c:497-499,564-569`）。**该控制器用真实时间 dt 更新**（`src/main/main.c:5837` 附近，`att_dt` 来自 SDL 性能计数器、上限 0.1 s），不是 sim 时间；它每帧驱动所有船（`562`）而非仅 active。

不变量（本节）：
- 引力源排除 ship；μ 永远 gm 优先；星历源的位置总是“评估时刻”的值（stage 分类保证近源新鲜）。
- 力模型是 HCI 坐标下的绝对牛顿引力 + 局部修正项（球谐/阻力），不存在旋转坐标系惯性力；帧变换只在显示层。
- 船的质量在整个燃烧期保持湿质量（`src/core/physics.c:873,1368-1376`；`test/test_physics.c:518-519,568-569`）。
- 燃烧方向：scheduled 固定、manual 跟鼻子、RCS 用局部轨道系；`dv_used` 是实际交付 Δv 的积分，与推进/姿态是否完成无关。
- 球谐模型限制在 30 R 内、按距离截断阶数；系数索引由 `GRAV_HARM_MAX_COEF` 保护（见风险 4）。

## 4. 预测子系统

### 4.1 API 与数据流

| API | 行 | 语义 |
|---|---|---|
| `prediction_compute(sys, horizon, body_horizon, fire_horizon, pred, cancel)` | `src/core/prediction.c:229-373` | 重算整份预测：无扰动 coast + 计划轨迹 + 标记/撞击点 |
| `prediction_recompute_fire(src, pred, fire_horizon, cancel)` | `375-447` | 只重算计划（post-burn）轨迹与解析后的冲量，复用旧 coast 缓存 |
| `prediction_burn_line(src, base, horizon, pred)` | `772-825` | 船-单体积分对 base 的行星轨迹做实时燃烧线（仅测试使用，见风险 6） |
| `prediction_set_window(pred, win_start, win_end)` | `827-851` | 把显示窗口夹到缓存 `[首个 trail 时间, 最长 trail 末时间]` |
| `trail_truncate_at_ground(src, trails, n, hit)` | `74-119` | 在所有 trail 同一 index 前缀内找首个地表接触并截断，回填 `TrailGroundHit` |
| `prediction_free` | `23-45` | 释放 unperturbed/perturbed/plan 标记数组 |

`Prediction` 持有：`unperturbed`（每体一条，coast）、`perturbed`（选中计划轨迹，可能 NULL）、对齐数组 `n`、`t_start/t_end/body_t_end`、`has_maneuver`、首个节点 `burn_time/dv/dv_axes/burn_pos`、全部未执行节点数组 `plan_t/plan_pos/plan_dv/plan_anomalous`、`impact/plan_impact`、全局递增 `id`、显示窗口 `win_start/win_end`（`src/core/prediction.h:24-62`）。

游戏循环的数据流（耦合点）：每帧 `system_integrate(&sys, sim_time, sim_time+warp_rate·real_dt, true, live_history, NULL)`（`src/main/main.c:5999-6000`）；预测由后台 worker 计算（§5）。显示长缓存 = 显示 horizon × `prediction_cache_mult`（`src/main/main.c:1875-1884`，配置 4.0）；每帧检查 `cend−wend` 的实时余量，小于 `3×cache_compute_s+0.5` 秒或已为负则置 `pred_dirty` 重新请求（`src/main/main.c:6085-6112`）；渲染窗口随 sim_time 滑动并由 `prediction_set_window` 夹紧（`src/main/main.c:6343-6350`）。纯机动参数变化（arm/Δv/时间/帧/fire horizon）走 `prediction_recompute_fire` 在游戏缓冲上即时刷新，再向 worker 请求一次显示 horizon 的快速重算（`src/main/main.c:6150-6163`）。

### 4.2 无扰动预测与计划预测

- `prediction_compute` 先把 `Prediction` 清空并递增 `id`（`229-233`）；计算 `end=sim_time+horizon`，若有未执行节点则 `plan_end=last_node+fire_horizon`，取更长者（`246-257`）；每体 cap = `max(cap_total/n, cap_min)`（`266-283`，默认 458752/8192，见 §7 表）。
- 无扰动：`integrate_into` 深拷 bodies/ships，**清空 burning、burn_kind、RCS 命令**并把 plan 指针清零（不共享动态数组），设 `h_max=system_prediction_h_max`、`h_max_local=true` 后调 `system_integrate(..., apply_maneuver=false, cancel)`（`186-227`）。因此预测展示的是“此刻轨道若不再点火”，手动燃烧期间也绝不外推“持续烧到没燃料”（`prediction.c:285-291` 注释；`test/test_real.c:356-390` 校验预测速度不增长）。随后 `trail_truncate_at_ground` 截到首个撞击点（`305-307`），若 `body_horizon>horizon` 再用 `extend_body_trails` 仅采样星历体把天体线延长（`152-184,308-314`），天体线可远长于船线且时间连续（`test/test_real.c:227-264`）。
- 计划：`system_integrate_plan(src, 0.0, fire_horizon, pred->perturbed, cancel)`（`317-326`），成功则截断地面并回填所有未执行节点的时间/位置/冲量/anomalous，首个节点写入 HUD 标记（`327-355`）；`applied<=0` 时释放 perturbed 并清 `has_maneuver`（`356-362`）。

`system_integrate_plan`（`src/core/physics.c:2032-2227`）在**独立工作 `System sc`** 上运行：深拷 bodies 与 ships + 深拷 plan_set，清空正在进行的燃烧（`2042-2079`）；`end=max(sim_time+horizon, last_node+fire_horizon)`，kernel 不覆盖时在工作副本上 `demote_uncovered`（`2081-2089`）；然后按节点循环（`2119-2190`）：有引擎且 |Δv|>1e-6 → 居中有限燃烧（`bstart=bt−t_burn/2`；若已过则立即以**完整时长**烧；从轨迹解析 TNB，轨迹覆盖不到时回退 live 解析；`2124-2171`）；无引擎 → 积到 bt 后瞬时针量（`2172-2188`）；海岸到达失败（`t_reach < bstart−1s`）则把该节点及之后全部标 `anomalous`（`2142-2149`）。最后积到 end，写回 `dv/dv_axes/anomalous` 与 `coast_pe_r/coast_inc` 到调用方 live plan（`2191-2221`）——**只回写这些，不回写 executed 标志**（live 拥有）。

机动量解析：`resolve_manoeuvre_from_trail`（`1856-1895`）用 trail 的位置/弦速度与 trail 引力算 Frenet 三轴（`T=normalize(v)`，`N=normalize(a−(a·T)T)`，`B=T×N`；`src/core/orbit.c:190-214`），`firing_center` 为 -1 或其自身无父时退回船当前父天体（`1863-1871`）；`dv = T·dv_tnb.x + N·dv_tnb.y + B·dv_tnb.z`。`resolve_manoeuvre_live`（`1899-1928`）是同一几何用 live bodies 的版本，作为无预测时的回退（`src/core/physics.c:1728`）。`plan_resolve_all`（`1930-1936`）是公开批量入口，但 src/ 内没有生产调用者，实际解析发生在 `system_integrate_plan` 内部——见风险 7。

海岸分析：`plan_analyze_coasts`（`1986-2022`）对每段 `[a,b]` 用 `trail_periapsis_radius` 取最小中心距并做三点抛物线拟合求亚步近地点半径（`1943-1984`），段起点 +0.01 s 处用 `orbit_elements` 求倾角（`1999-2020`）。它只依赖 trail 的位置，故同一份 plan trail 既能给面板读数也能给优化器目标（`src/main/main.c:6277-6283`）。

### 4.3 显示缓存、窗口与抽稀预算

- 缓存长度 = `horizon × cache_mult`（默认 4，`src/main/main.c:1875-1884`；`config/solar_system.json:43`）。worker 在窗口接近缓存末端前完成新缓存，渲染只画 `[sim_time, sim_time+max(pred,body_pred)]` 子区间，二分查找 → 投影成本与缓存长度无关（`README.md:844-851`）。
- 每体 trail 预算是硬上限：`cap_total` 默认 `65536×7=458752`，`cap_min` 默认 8192，`cap=cap_total/count` 再夹到 ≥cap_min（`src/core/prediction.c:275-283`；`src/core/physics.h:167-174`；运行时由 `config/static.json:15-19` 覆盖，`src/main/main.c:2044-2045,2464-2465`）。34 体配置下每体 13492 点；`Prediction` 有 2 组 trail，worker 保留 3 份，按 `Trail`≈32 B/点估算约 90 MB 量级（`待验证`，按 `vec3+double` 计）。
- 达到 cap 时用 Douglas-Peucker：每体容差 `tau[b]`，keep 掩码取**所有体简化结果的并集**再加最近/最早各 `min(4096, cap/4, n/4)` 个样本；软目标是 `cap−cap/4`，最多 8 轮把 τ×4 放大；仍超则退化为隔点、再退化为端点（`src/core/trail.c:137-257`）。索引对齐因此始终成立（`src/core/trail.h:32-40`；`test/test_physics.c:913-963`）。

不变量（本节）：
- 预测与实机共用同一 `system_integrate`/`derivs`/RK45 代码与同一组 `icfg`（仅 h 上限来源不同），这是“计划在预测处执行”的实现基础。
- 预测永远从“当前实机状态”出发、绝不外推正在进行的燃烧/RCS；计划线例外，它显式模拟计划节点的居中燃烧。
- trail 数组对齐（同一 index=同一 sim 时间）；地面截断只截共享前缀，不打乱时间网格。
- `prediction_recompute_fire` 复用 unperturbed 缓存做 Frenet 解析，且每次清空旧 perturbed 再积（`412`），避免追加造成时间非单调（`test/test_real.c:294-305`）。
- 缓存/窗口/抽稀只影响显示与度量，不反馈进物理状态（`test/test_physics.c:585-598` 校验预测不改 live 质量/dv_used）。

## 5. Worker 与线程

`PredWorker`（`src/worker/predworker.h:28-53`）协议：
- `pred_worker_start` 同步算一次初始预测（`src/worker/predworker.c:100-141`），然后建线程。
- `pred_worker_request`（非阻塞，持锁）把 live `System` 深拷进 `w->snap`：bodies 按需 realloc+memcpy、ships 逐船 `plan_set_copy_into` 深拷动态数组；`snap.work=NULL`、`snap.anchor=NULL`（`172-229`）。快照拷贝在锁内完成，避免与请求重入竞争。
- worker 主循环（`6-98`）：条件变量等待 `want`；持锁再深拷一份 bodies/ships（**包括 plan 数组**，因为解锁后计算期间请求可能 free 快照里的数组，`14-46`）；选择“既不是 game 也不是 ready”的第三个 `Prediction` 缓冲作为 `work`（三缓冲，`50-54`）；**解锁后** `prediction_compute(&snap,...)`（`57-59`）；完成后再上锁发布 `ready`、把解析后的 plan 状态复制回 `w->snap`（`63-85`）。
- `pred_worker_flush` 等待 `want||busy` 清零（`231-236`）；`pred_worker_take` 非阻塞地采纳 `ready`：切换 `game`、必要时把快照里解析好的 `dv/dv_axes/coast_*` 复制进 live plan（仅当 active ship 仍是同一艘、节点数取 min；**executed 标志不复制**）（`238-280`）；`pred_worker_pred` 返回稳定指针（`282-287`）。
- `pred_worker_stop` 置 `cancel` 后 join（`143-170`）；`cancel` 使在途 `rk45_integrate` 尽快返回（`src/core/physics.c:1291`）。

共享/拷贝边界：
- **只读共享**：`SpkSet`（mmap 文件，`SpkHint` 明确不跨线程，`src/core/spk.h:68-74`）、`GravityModel` 注册表（`src/core/config.c:15-23`）。
- **必须独占**：`System.work` scratch（`src/core/physics.h:356-357`）——快照置 NULL，工作副本各自 `ensure_work`；`System.ships[].plan_set` 动态数组——快照/工作副本/优化器都深拷；`Prediction` 缓冲——三缓冲保证 worker 只写 game/ready 之外的第三个。
- 游戏线程会对 `pred_worker_pred()` 返回的 game 缓冲调用 `prediction_recompute_fire`（`src/main/main.c:6157-6160`），而 worker 只写 work 缓冲，二者不重叠。

优化器作业线程（`OptJob`，`src/main/main.c:1920-2035`）：在游戏线程上深拷 `System`（bodies + ships + plan 数组，`work=NULL`）后开 `SDL_Thread` 跑 `plan_optimize`（`1938-1943`）；`cancel`/`done`/`progress`/`success` 为 `volatile`，UI 轮询进度（`6305-6314`），完成时 `opt_job_take` join 并把优化后的 `dv_tnb/burn_time` 写回 live plan（仅当节点仍未执行且参数变化，`1976-2005`）；拆场/取消时 `opt_job_cancel_join`（`2008-2035`）。

不变量（本节）：
- 任何跨线程传递的对象都要么深拷（bodies/ships/plan/Prediction），要么只读（SpkSet/grav 表）；`System` 的 scratch 与动态数组绝不共享。
- 后台计算永不修改 live `System`；解析结果/优化结果只在游戏线程的 take 阶段写回 live。
- 三缓冲下渲染指针在“下一次 request/take 之前”稳定；worker 只写不属于 game/ready 的缓冲。

## 6. 优化器（planopt.c）

`plan_optimize(sys, node, kind, target, center, cancel, progress)`（`src/core/planopt.c:94-219`）在深拷的 `System ws` 上用坐标下降（注释称 steepest descent）改一个节点的参数：

- 变量：`x = (Δt, ΔT, ΔN, ΔB)` 相对节点原值；实际只优化两个归一化变量 `y=(Δt/300 s, Δv/50 m/s)`——`kind=0`（近地点高度目标）驱动 T 分量，`kind=1`（倾角目标）驱动 N 分量（`src/core/planopt.c:73-92`）。时间被夹在相邻节点 ±1 s 之间（首节点下界 −1e300）（`61-72`）。
- 目标：`f = (achieved−target)²/S + λ·‖y‖²`，`S=max(初次指标,1)`、`λ=1e-4`；`achieved` = 节点后那段 coast 的 `coast_pe_r`（m）或 `coast_inc`（rad），由重新积分计划（`system_integrate_plan(ws, 86400 s, 30 天)`）后 `plan_analyze_coasts` 得到（`16-17,35-56`）。指标无效（`<=0` 或 NaN）返回 `INFINITY`。
- 梯度：中心差分，归一化步长 `h=0.05`（=15 s / 2.5 m/s），`∂f/∂y_p ≈ (f+ − f−)/(2h·S) + 2λy_p`；`|∇|<1e-6` 视为收敛（`167-177`）。
- 线搜索：沿 `−∇/|∇|`，步长 1 起、失败对半最多 14 次，只接受严格下降；最多 60 次迭代（`PLANOPT_ITER_MAX`，`179-197`）。
- 取消：`cancel` 在迭代条件里检查（`164`），且传入 `system_integrate_plan` 的每个 RK 步都会检查，因此取消延迟 ≤ 一次积分步。进度 `progress=(iter+1)/60`，结束时置 1（`165,198`）。
- 回写：仅当至少一次改进时，把时间（夹到相邻节点之间）与“驱动分量”写回 live plan；其余分量/节点不动（`202-213`）。

不变量：优化只改一个节点的 burn_time 与一个 T/N 分量；目标来自计划轨迹的 coast 度量而非解析公式；每次指标评估都是完整重新积分，故不受缓存状态影响；进度单调 0→1。

## 7. 数值质量、容差与已知取舍

配置（`config/solar_system.json` 覆盖 `system_init` 默认值，`src/core/config.c:463-476`）：

| 参数 | 值 | 来源/含义 |
|---|---|---|
| `G` | 6.6743e-11 m³/(kg·s²) | `solar_system.json:2`（`system_init` 默认 6.67430e-11，`physics.c:58`） |
| `epoch_jd` | 2451545.0（J2000） | `solar_system.json:3`；sim→TDB：`physics.c:675-677` |
| `rtol` | 1e-10 | 相对容差 |
| `atol_pos` / `atol_vel` | 1 m / 1e-3 m/s | 每分量绝对容差 |
| `h_initial` / `h_max` | 60 s / 100 s | 初始步长 / 固定步长上限 |
| `h_max_local_live` | true | 实机也按船局部周期 0.02T 重导 h 上限（≤86400 s） |
| `max_steps` | 2000000（JSON 未写，默认） | 每次 `rk45_integrate` 调用的步数上限 |
| `trail_dt_min` / `trail_dt_pow` | 100 s / 0.85 | trail 网格：每 100 s 一点，>1 天后按 `(el/86400)^0.85` 放大 |
| `trail_cap_total` / `trail_cap_min` | 458752 / 8192 | `config/static.json:15-19`（默认 `65536*7`/8192，`physics.c:68-69`） |
| `view.horizon_seconds` | 7776000 s（90 天）→ UI 取 2^23≈8388608 s | `solar_system.json:29`；`main.c:2696-2703` |
| `prediction_cache_mult` | 4.0 | 缓存 = 显示 horizon ×4（约 388 天）；`solar_system.json:43` |
| `ui.fire_predict_seconds` | 86400 s | `config/static.json`（UI 默认 fire horizon） |
| `ui.history_seconds` / `history_cap` | 86400 s / 16384 点 | 活体历史 trail（`main.c:4063-4067`） |
| `ship_leo_altitude` | 400000 m | `solar_system.json:17` |

容差含义：`sc_i = atol + rtol·|y5_i|`。LEO（r≈6.77e6 m）处位置容差 ≈1+6.8e-4 m、速度容差 ≈1.0008e-3 m/s；1 AU 处位置容差 ≈1+1.5e1 m（rtol 主导，约 16 m），速度容差 ≈1e-3+3e-6 m/s。即误差控制的是**日心绝对状态**，近地相对轨道的高精度靠误差相消（这也是为什么所有帧/相对量在显示层用大数相减得到）。双精度在 1 AU 的 ulp≈3e-5 m，不构成瓶颈。

项目自测的精度断言（重实现应保持同量级）：

| 断言 | 阈值 | 证据 |
|---|---|---|
| 2 体 1 AU 圆轨道积分 1 年能量相对漂移 | <1e-7 | `test/test_physics.c:1084-1108` |
| 混合模式 1 年后船仍束缚于地球 | <0.01 AU | `test/test_physics.c:1111-1124` |
| 瞬时冲量在节点处恰好加 100 m/s | <1e-3 | `test/test_physics.c:1149-1151` |
| J2 加速度 vs 解析 `−1.5J2μR²/r⁴` | 相对 <1e-6 | `test/test_physics.c:419-431` |
| J2 30 圈 RAAN 进动 vs 解析率 | 相对 <5% | `test/test_physics.c:434-472` |
| 撞击停机点到地表距离 | 距 R+2 m <100 m | `test/test_physics.c:746-752` |
| 计划燃烧后的活体终点 vs 计划轨迹 | <10 km | `test/test_physics.c:834-838` |
| 优化后 coast 近地点 vs 目标 | 相对 <3% | `test/test_physics.c:899-908` |
| 星历体 trail 点 vs kernel 直接查询（2 天） | <1e-6 m | `test/test_real.c:175-186` |
| 活体位置 vs kernel（epoch / 2 天 warp 后） | <1.0 m | `test/test_real.c:126-132,330-333` |
| LEO 半径 | 6.771e6±2e5 m | `test/test_real.c:189-191` |
| 文档：`h_max=100` 使 LEO 稳定 | “~1 km drift per year” | `README.md:685-690` |
| 文档：活体与缓存轨迹一致 | “sub-metre agreement at the trail points” | `README.md:844-851`（属容差级声明，未在测试中逐点断言，`待验证`） |

已知取舍：
1. **单级自适应 RK45、非辛**：没有能量/角动量守恒的结构性质，长期漂移靠小 `h_max` 抑制（`README.md:685-690`）。1 年 2 体积分 <1e-7 是唯一硬能量断言（`test/test_physics.c:1103-1107`）。
2. **事件精度受步长限制**：撞击用线性位置插值 + 14 次二分（`physics.c:1461-1473`），星历体位置在一步内视为不变（`1459`）；过热只在接受步后评估（`1482-1509`）；预测线地面截断再容差 1 m（`prediction.c:100-101`）。
3. **星历体是“规定轨迹”**：混合模式下总能量不是守恒量，测试因此不检查混合系统能量（`test/test_physics.c:1084-1087` 注释）。
4. **抽稀/网格是显示保证**：DP 容差保证任一保留点距真实轨迹 ≤tau，但 trail 时间间隔本身是数字化的（`trail.c:119-257`）。
5. **性能近似**：源裁剪（`physics.c:835-839`）、stage 星历查询分级（`1557-1600`）、球谐 30R 门控与距离截断（`1065,1105-1114`）、预测局部 h 上限（`638-655`）都以“远低于积分容差”为依据，是最坏情况下的误差预算来源。
6. **浮点与坐标系**：物理与预测全部在 HCI 双精度下进行，xCI/xCO/xCxF/L 点等帧只是显示层的纯坐标变换（`src/core/frame.h:12-18`），不向物理引入旋转系惯性力；代价是 1 AU 量级的大数坐标（1.5e11 m）上做相对轨道时有效位减少，需依赖显示层“先相减后投影”与 rtol 缩放（见 §7 容差讨论）。

## 8. 函数清单与常量/配置表

### 8.1 `src/core/physics.c`（2300 行）

| 行 | 函数/组 | 一行职责 |
|---|---|---|
| 19-54 | `jd_from_calendar` / `calendar_from_jd` | Gregorian↔JD（Fliegel/Meeus），HUD 日历与任务起始日期 |
| 56-95 | `system_init` / `system_free` | 默认 G/icfg/kernel 路径；释放 bodies/anchor/ships/work/plans |
| 97-149 | `system_setup_ships`、`system_active_ship*`、`system_ship_index` | 从 BODY_SHIP 建 ShipState，映射 body↔ship |
| 155-175 | `plan_selected*` | 活动船的选中 plan 访问器 |
| 179-313 | `plan_setup/free/ensure_cap/copy_into`、`plan_set_*`、`plan_first/count_unexecuted`、`plan_insert/remove/clear` | 无上限节点数组 + coast 缓存的增删改查 |
| 319-431 | 发动机 accessor、`system_ship_dead`、`system_atmo_density_at`、`system_ship_radar_alt`、`burn_duration*` | 引擎读数、死亡判定、大气密度/雷达高度、`t=Δv·m/T` |
| 433-458 | `system_start/stop_manual_burn` | 手动燃烧开始（方向取 `att_fwd`）/节流阀切断停止 |
| 465-467,513-551 | `system_local_gravity`、`system_attitude_resolve` | 局部重力、SAS 目标方向（局部轨道系 / NODE） |
| 475-501,558-633 | `attitude_basis`、`system_set_attitude`、`system_update_attitude` | 姿态基、初始姿态与 moi、PD 反应轮 + Rodrigues 旋转 |
| 638-662 | `system_local_h_max`、`system_prediction_h_max` | 0.02T 步长上限（≤86400 s） |
| 664-671 | `ensure_work` | 延迟分配 12×6·count scratch（非线程安全） |
| 675-768 | `sim_to_tdb`、`refresh_ephemeris_at`、`demote_uncovered`、`system_refresh_ephemeris`、`system_ephemeris_open/close` | 时间基准、kernel 刷新、缺覆盖回退、多 kernel 集生命周期 |
| 785-788 | `body_is_state_variable` | 星历体不是 RK 状态变量 |
| 790-964 | `derivs` | 全部力项（点质量/球谐/推力/RCS/阻力） |
| 973-1004 | `system_find_parent`、`trail_tolerances` | 配置父体或“≥10 倍质量且最近”规则；每体抽稀容差 |
| 1009-1032 | `gravity_at`、`system_gravity_at`、`system_body_mu` | HUD/手动燃烧用引力；gm 优先的 μ |
| 1040-1187 | `system_harmonic_at`、`system_harmonic_at_center` | 球谐场（体固旋转、Legendre 递推、近/远场截断） |
| 1195-1206 | `rk45_h_cap` | 固定 h_max 或由 ship 局部轨道重导 |
| 1210-1608 | `rk45_integrate` | DOPRI5 自适应主循环 + trail + 燃烧记账 + 撞击/过热停机 |
| 1614-1639 | `start_scheduled_burn`、`finish_burn` | 节点燃烧开始（立即标 executed）/完成（burn_result=1） |
| 1641-1809 | `system_integrate` | 实机/预测共用入口：节点状态机、燃烧窗口、死亡提前收尾、写回 sim_time |
| 1817-1850 | `trail_velocity_at`、`trail_gravity_at` | 弦速度、基于 trail 的引力（机动解析用） |
| 1856-1936 | `resolve_manoeuvre_from_trail`、`resolve_manoeuvre_live`、`plan_resolve_all` | TNB→HCI 冲量解析；live 回退；批量入口（src 内未用） |
| 1943-2022 | `trail_periapsis_radius`、`plan_analyze_coasts` | 抛物线拟合近地点；每段 coast 的 r_p/倾角缓存 |
| 2032-2227 | `system_integrate_plan` | 在独立工作 System 上积完整计划（居中燃烧），回写 dv/axes/coast 分析 |
| 2230-2265 | `system_warp`、`system_warp_chunked` | 8 段分块积分 + yield + 回溯 anchor（生产代码未调用） |
| 2268-2299 | `system_execute_maneuver` | 立即/有限燃烧执行 API（生产代码未调用） |

### 8.2 `src/core/prediction.c`（851 行）

| 行 | 函数 | 一行职责 |
|---|---|---|
| 14-45 | `pred_bump_generation`、`prediction_free` | 预测代次 `id`；释放所有 trail 与节点数组 |
| 48-59 | `pred_plan_ensure` | 预测内节点标记数组扩容 |
| 74-119 | `trail_truncate_at_ground` | 首个地表接触截断 + 世界系撞击点 |
| 123-139 | `trail_interp` | trail 时间二分 + 线性插值 |
| 152-184 | `extend_body_trails` | 仅星历体的廉价 BODY PRED 延长（同自适应网格） |
| 186-227 | `integrate_into` | 预测工作副本：清燃烧/RCS、脱离 plan、局部 h 上限、调 `system_integrate` |
| 229-373 | `prediction_compute` | 全量预测（coast + 计划 + 标记 + 撞击点） |
| 375-447 | `prediction_recompute_fire` | 仅重算计划轨迹与冲量（机动编辑即时反馈） |
| 464-583 | `burn_gravity`、`burn_line_dir`、`burn_clamp_ground` | 基于 base trail 的船引力、燃烧方向、地面夹紧 |
| 585-745 | `burn_line_integrate` | 船-单体积分 DOPRI5（内联同一组常数，最多 1e6 步） |
| 749-763 | `burn_trail_tolerances` | burn-line trail 抽稀容差 |
| 772-825 | `prediction_burn_line` | 实时燃烧线：换入新的单船预测（仅测试调用） |
| 827-851 | `prediction_set_window` | 显示窗口夹到缓存边界 |

### 8.3 常量（`physics.h` 与内部 `#define`）

| 常量 | 值 | 位置/含义 |
|---|---|---|
| `G0` | 9.80665 m/s² | `physics.h:25`（标准重力，保留） |
| `SHIP_SKIN_TEMP_START` | 293.15 K | `physics.h:35` |
| `SHIP_SKIN_TEMP_MAX_DEFAULT` | 2.0e8 K | `physics.h:36`（**与 README 的 2000 K 不符**，见风险 1） |
| `HEAT_EQ_MAX_DELTA` / `HEAT_FLUX_REF` / `HEAT_TAU` | 4000 K / 1e7 / 30 s | `physics.h:37-39` |
| `ATMO_SCALE_H_DEFAULT` / `DRAG_CD_DEFAULT` | 8500 m / 0.4 | `physics.h:40-41` |
| `GRAV_HARM_MAX_COEF` | 600 | `physics.h:66`（表容量，见风险 4） |
| `PLAN_MAX_PLANS` | 4 | `physics.h:191` |
| DOPRI5 系数 | 见 §2.2 | `physics.c:1302-1337`；burn-line 内联复制（`prediction.c:672-715`） |
| 误差指数/安全因子/上下限 | −0.2 / 0.9 / [0.2,5] | `physics.c:1347-1349` |
| 姿态 `TAU` / `MAX_RATE` | 1.2 s / 0.6 rad/s | `physics.c:560-561` |
| 抽稀 `tau_abs` / `tau_rel` | 50 m / 3e-4 | `physics.c:995-996`；burn-line 版 `prediction.c:750-751` |
| impact 二分次数 | 14 | `physics.c:1462` |
| warp 分块数 | 8 | `physics.c:2253` |
| burn-line `max_steps` | 1e6 | `prediction.c:602` |
| DP 保留尾部样本 `TRAIL_THIN_TAIL` | 4096 | `trail.c:137`（实际再受 cap/4、n/4 夹紧，`trail.c:195-198`） |
| 优化器 | 60 迭代 / 30 天 metric horizon / 300 s / 50 m/s 归一化 / λ=1e-4 / h=0.05 / 14 次减半 | `planopt.c:16-17,78-79,160-162,179-196` |
| worker Prediction 缓冲数 | 3 | `predworker.h:45` |

## 风险与可疑点（按严重度粗排）

1. **默认过热死亡不可达**：`SHIP_SKIN_TEMP_MAX_DEFAULT=200000000.0`（`physics.h:36`），而平衡温度上限只有 `SHIP_SKIN_TEMP_START+HEAT_EQ_MAX_DELTA≈4293 K`（`physics.h:35-39`，`physics.c:1499-1509`），且 `system_ship_max_skin_temp` 在 `max_skin_temp==0` 时返回该默认值（`physics.c:347-351`）。出厂 `solar_system.json` 的 ship 未设 `max_skin_temp`（`config/solar_system.json:52-77`），所以默认世界里再入永远过热不死；`README.md:749-750` 却声称默认致死温度是 2000 K。头文件注释“`HEAT_EQ_MAX_DELTA` 必须大于最大可能的 `max_skin_temp`”也自相矛盾。
2. **64 体硬上限无任何检查**：`derivs` 用 `p[64]/vp[64]/state_of[64]/body_of[64]` 并按 `n=s->count` 索引（`physics.c:790-815`）；`system_integrate` 的 `body_of[64]` 无 `nstate<64` 保护（`physics.c:1648-1650`，对比 `rk45_integrate:1214-1216` 有保护）；`refresh_ephemeris_at`/`demote_uncovered` 先用 `i<count&&i<64` 初始化 hints 却再用 `i<count` 写 `hints[i]`（`physics.c:683-696,707-726`）；`prediction.c:161-181` 的 `hints[64]` 同理。当前 34 体安全，任何 >64 体的配置会越界写栈。
3. **无积分体时误差范数为 NaN**：`m=6·nstate`，若全部天体都是星历体（`nstate==0`），`err=sqrt(0/0)=NaN`（`physics.c:1346`），`err<=1` 永假 → 每个 trial 都被拒绝且 t 不前进，直至 `max_steps=2e6` 次空转后才退出（`physics.c:1292-1295,1351`）。当前 sandbox 总有 ship，故未触发，但“纯星历 + 无船”的 System 调 `system_integrate` 会卡住。
4. **球谐表容量与注释不符**：头文件称 600 项是“degree 34 三角容量”（`physics.h:66`），但 degree 34 需要 `(35·36/2)−3=627` 项；`config.c:334-340` 会拒绝 `n_harm=34`（`need>600`），却允许 33（592 项）。而 `system_harmonic_at_center` 允许 N 到 39（`physics.c:1096-1097`）并在索引 `idx>=600` 时**静默跳过**系数（`physics.c:1155-1158`）；若有绕过 loader 的 34-39 阶模型，高阶项会被悄悄丢弃。出厂最大为月球 30 阶（`config/bodies.json`），暂不触发。
5. **`system_ephemeris_open` 行为与头文件相反**：头文件称“任一 kernel 打开失败返回 false 且不挂载”（`physics.h:392-396`），实现总是返回 true、跳过缺失 kernel 并照常挂载 `s->ephem=out`（`physics.c:739-763`）。调用方若按头文件做失败处理会误判。
6. **陈旧注释/未接线 API**：(a) `physics.h:266-268` 说手动燃烧“每个接受步从 live Frenet 重指 burn_dir”，实际导数用 `att_fwd`（`physics.c:874-876`），`burn_dir` 只在开始设置（`448`）；(b) `prediction.h:91-98` 说 burn-line 每帧用于实机，但 `prediction_burn_line` 无生产调用者（仅 `test/test_physics.c:611`），实机走 worker 全量重算（`main.c:6136-6147`）；(c) `plan_resolve_all`（`physics.c:1930-1936`）、`system_warp/system_warp_chunked/system_execute_maneuver`（`2230-2299`）同样在 src/ 内无生产调用者。
7. **回溯（rewind）只回滚 `Body`**：`system_warp` 向过去走时 `memcpy(s->bodies, s->anchor)` 并置 `sim_time=anchor_time`（`physics.c:2238-2242`），但 `anchor` 不含 `ShipState`、计划 executed 标志、`dv_used`、`skin_temp`、`burning`；回溯后会留下未来已执行的节点与进行中的燃烧状态。当前无生产调用者（`system_warp` 仅被 `system_execute_maneuver` 内部调用，而二者都未被 main 调用），属于潜在陷阱。
8. **取消标志的边界**：`cancel` 只在 RK 步循环顶检查（`physics.c:1290-1291`）。`system_integrate` 的节点/燃烧外层循环（`1672-1794`）不检查 cancel：若以 `apply_maneuver=true` + cancel 进入且正处于 scheduled burn 窗口，内层 `rk45_integrate` 立即返回而 t 不前进，外层 `continue` 会反复进入同一分支——理论上可死循环。现有调用者要么传 NULL（`main.c:6000`、`physics.c:2260`）要么 `apply_maneuver=false`（`prediction.c:225`），故未触发。
9. **“executed 是时间前缀”可被破坏**：`plan_insert_manoeuvre` 不校验时间（`physics.c:275-292`），可以在已执行节点前插入更早的未执行节点；执行顺序按 `burn_time` 最小（`1696-1707`）尚可，但 `plan_analyze_coasts` 严格按列表顺序切 coast，遇到 `b−a<1 s` 直接跳过（`1999-2002`），此时面板/优化器读数会出现空洞。优化器的 `apply_deltas` 也假设列表时间有序（`planopt.c:61-72`）。
10. **确定性的真实含义**：实机按帧切片积分（`main.c:5999-6000`）、预测一次积完整段、`system_warp` 分 8 块，每个子积分都从 `h_initial=60 s` 重启（`physics.c:1282-1283`）并按 t1 截断末步（`1299-1300`），因此步长序列不同、解只在容差内一致，不保证逐位相同；README 的 “same deterministic trajectory / sub-metre”（`README.md:844-851`）是容差级声明（测试只直接断言星历体轨迹 vs kernel <1e-6 m，`test/test_real.c:175-186`，没有活体-vs-预测的逐点断言）。
11. **`y4` 是死代码写入**：4 阶解数组在 `physics.c:1324-1327` 被完整算出却从未读取（误差由 D 系数直接组合，`1338-1347`）。无正确性问题，但会误导“用 y5−y4 估计误差”的读者。
12. **RCS 记账与方向**：`rcs_cmd` 不归一化，多轴同按时实际加速度为 √k·F/m（`physics.c:891-919`），而 `dv_used` 用 `|cmd|=√k` 记录（`1386-1391`），二者一致；但头文件“each component ∈{−1,0,1}”容易被误读为单轴恒推力——多轴是设计行为，不是 bug。
13. **OOM 未检查**：`prediction_compute` 的 `calloc`/`malloc`（`prediction.c:266-267,299`）、`system_integrate_plan` 的 `malloc`（`physics.c:2049-2058`）、worker 快照分配（`predworker.c:24-44`）等多处未判 NULL；内存不足时会解引用空指针而非优雅失败。
14. **`predworker` 的 `volatile bool cancel` 在锁外读写**：`pred_worker_stop` 先置 `cancel=true` 再上锁（`predworker.c:146-151`），worker 在锁外轮询（`prediction.c` 的 `*cancel`）。C11 内存模型下这是数据竞争（x86 上实践可用），严格来说应以原子量或锁保护。
15. **极点参考系注释与数据矛盾**：`physics.h:59-65` 与 `config.c:358-361` 称 `pole` 为 “ecliptic frame”，但 `config/bodies.json` 的极点数值（地球 RA=0°/Dec=90°，水星 281.01°/61.41°）是 ICRF 赤道系值；README 也说世界坐标是 ICRF（`README.md:532-536`）。若把注释当真去生成数据会导致球谐场与自转相位错 23.4°，重实现时应以 ICRF/赤道系为准（`待验证`，与 frame/xCxF 一致性属 frame 文档）。

回答“重实现这个模拟核心时最需要照抄的东西”：DOPRI5 的系数与 FSAL、`sc=atol+rtol|y|` 的 RMS 范数与 `h=he·0.9·err^{-0.2}`、固定 `h_max` + 0.02T 局部上限的双层限步、星历体不进状态向量但按 stage 新鲜度分级查询、gm 优先、体固球谐的 30R/距离截断、事件停机（撞击二分 14 次 / 热平衡指数松弛）、机动居中燃烧切分（node 在开始即标 executed）、trail 与积分步解耦且全天体共享时间网格、预测/实机共用同一积分器、以及 System scratch 不得跨线程共享。
