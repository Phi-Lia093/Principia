> 范围：本仓库全部磁盘/数据格式（配置 JSON、语言表、着色器、PRAAR 资源包、JPL SPK 星历、世界存档、进度文件、DDS 纹理），含字节布局、限制、端序与版本/迁移行为。
> 源文件：src/core/{pack.h,spk.h,histenc.h,vfs.h,save.h,config.h,platform.h}、src/core/{pack.c,spk.c,histenc.c,vfs.c,save.c,config.c}、src/render/tex.c、src/main/main.c、tools/{mkpak.c,mkpak.sh,mktex.sh,check_lang.py}、config/*.json、lang/*.lang、README.md。
> 行数/基准：逐条引用形如 `src/core/pack.c:178` 的当前行号；未在源码/仓库内验证的结论标 `待验证`。尺寸为当前工作副本实测（`res*.dat`、`data/*`、`assets/*` 均被 .gitignore 忽略，属外部/构建产物）。

# 03 · 数据与资源格式

## 1. 格式总览

| 路径 | 生产者 | 消费者 | 编码/压缩 | 版本/前向兼容 | 规模（实测） |
|---|---|---|---|---|---|
| config/solar_system.json | 手写 / `tools/gen_scenario.py` | `config_load`（VFS） | UTF-8 JSON（cJSON） | 无 version；**未知键忽略、缺键默认**（README:763） | 1408 B，已入库 |
| config/bodies.json | `tools/gen_bodies.py` | `config_load`（`"bodies"` 字符串） | JSON | 同上 | 64 956 B，33 个 body，已入库 |
| config/planets.json, moons.json | `tools/gen_gravity_model.py` | `config_load`（旧式 `planets/moons`） | JSON | 同上 | 57 662 / 16 031 B，已入库 |
| config/campaign.json | 手写 | `challenge_load`（VFS） | JSON | 未知键忽略；未知 type 枚举=硬错误 | 4690 B，4 关，已入库 |
| config/static.json | 手写 | `settings_load`（VFS，路径硬编码） | JSON | 缺键默认 | 534 B，已入库 |
| config/settings.json（cwd，外部） | 首次运行 `settings_save` | `settings_load` | JSON | 未知键忽略；只含 language+keys | 外部、不入库 |
| lang/<code>.lang | 翻译者 | `lang_load`（VFS） | UTF-8 `key:message`，`#` 注释 | 缺键回退内置英文 | 290 / 180 键，17 290 B，已入库 |
| shaders/*.{vs,fs} | 手写 | GL 初始化（VFS） | UTF-8 GLSL | 无版本，编译失败即报错 | 6 文件 7781 B，已入库 |
| res00.dat | `tools/mkpak.sh` / `make pack` | `vfs_init`→`vfs_read` | PRAAR v1：LZMA(xz)+XOR | 容器 version=1，无迁移 | 原始 payload 170 352 B（LZMA 后 pack.c:440 约 32 KB）；未入库 |
| res01.dat | `tools/mktex.sh` / `make texpack` | `tex_init`→`pack_get` | PRAAR v1：仅 XOR（`--raw`） | 同上 | 33 个 DDS 共 253 065 592 B（≈241.3 MiB）；未入库 |
| data/*.bsp | JPL / 第三方 | `spk_open`（mmap） | DAF/SPK，段类型 2/3 | 无游戏侧版本 | 10 个共 3 599 488 000 B（≈3.43 GiB）；未入库 |
| saves/<id>.pwz | `save_write`/`save_rename` | `save_read`/`save_probe` | PRAAR v1：LZMA+XOR | 容器 v1 + `save_version=2` | 每世界一档；玩家数据 |
| saves/progress.json | `challenge_progress_save` | `challenge_progress_load` | JSON（非原子写） | 无版本；按关卡 id 匹配，值须为字符串 | 外部玩家数据 |
| assets/*.dds | 外部纹理源（`$TEXDIR`） | 仅 res01 打包输入 | DDS，DXT1/DXT5+全 mip | DX10 头不支持 | 33 文件 253 065 592 B，被忽略 |
| %TEMP%/principia-<hash>.cac | `pack_open_cached` | 下次进程 mmap | `PRCA` 头 + 未压缩 payload | 版本 1，key 绑定路径+payload CRC | 仅 >4 MiB 归档（res01） |

内核清单（`config/solar_system.json:5` 的数组顺序即查询顺序）：`de440s.bsp` 32 726 016、`mar099s.bsp` 67 594 240、`mar099.bsp` 1 227 574 272、`jup365.bsp` 1 136 581 632、`sat441.bsp` 661 592 064、`nep097.bsp` 105 262 080、`ura111l.bsp` 230 649 856、`plu060.bsp` 135 207 936、`ceres_1900_2100.bsp` 1 149 952、`vesta_1900_2100.bsp` 1 149 952。

## 2. 配置 JSON schema（键级）

所有配置经 VFS 读取：归档存在时用 `res00.dat` 内的条目，否则用磁盘松散文件（`config.c:110`）。

### 2.1 solar_system.json（解析 `config.c:423`）

| 键 | 类型 | 默认 | 说明/代码 |
|---|---|---|---|
| `G` | number | 6.6743e-11 | 引力常数（`config.c:429`） |
| `epoch_jd` | number | 2451545.0 | TDB 儒略日 = sim_time 0（`config.c:431`） |
| `ephemeris_file` | string | `data/de440s.bsp` | 主内核路径（CWD 相对）（`config.c:433`） |
| `kernels` | string[] | 无 | 有序多内核表，**最多 12**；首元素同时写回 `ephemeris_file`；缺省时用其单元素（`config.c:442`） |
| `integrator.rtol` / `atol_pos` / `atol_vel` | number | 1e-10 / 1.0 / 1e-3 | 相对容差、位置/速度绝对容差 |
| `integrator.h_initial` / `h_max` | number | 60 / 0 | 初始步长 / 步长硬上限（0=不限） |
| `integrator.max_steps` | number | 2 000 000 | 单次积分步数上限（**存档不持久化**，`config.c:472`） |
| `integrator.h_max_local_live` | bool | false | 按船本地轨道周期推 h_max |
| `integrator.trail_dt_min` / `trail_dt_pow` | number | 100 / 0.85 | trail 最小间隔（s）/ 长时标稀疏指数 |
| `view.horizon_seconds` | number | 90 天 | 预测显示窗口 |
| `view.prediction_cache_mult` | number | 4 | 预计算缓存倍数 |
| `view.dv_increment` | number | 10 | Δv 微调步长（m/s） |
| `view.default_frame` | string | ""(=HCI) | 初始参考系名 |
| `view.warp_rates` | number[] | 0,1,…,1e7 | 时间加速档位，**最多 16** |
| `input.orbit_invert_x` / `orbit_invert_y` | bool | true | 拖拽方向反向 |
| `input.orbit_sensitivity` / `wheel_zoom_factor` | number | 0.006 / 1.25 | 弧度每像素 / 每格缩放 |
| `input.burn_warp_max` | number | 10 | 有限点火时最大加速 |
| `language` | string | "" | 顶层键，选 `lang/<code>.lang`（`config.c:510`） |
| `ship_leo_altitude` | number | 400000 | 沙盒 LEO 生成高度（m） |
| `bodies` | string 或 array | 无 | 字符串=合并文件名（相对配置文件目录解析，`config.c:84`）；数组=旧式扁平表 |
| `planets`, `moons` | string | 无 | 旧式分文件（各自 `"bodies"` 数组） |
| `ship` / `ships` | object / array | 无 | 单船 / 多船（旧格式），二选一 |

### 2.2 bodies.json（33 条 = 11 行星 + 22 卫星/小行星；解析 `config.c:269`）

| 字段 | 类型 | 默认/规则 |
|---|---|---|
| `name` | string | "?"；截断到 64 字节（`physics.h:79`） |
| `parent` | string | ""；不存在只告警（`config.c:687`） |
| `type` | string | `star` / `ship` / 其它=`planet`（`config.c:76`） |
| `ephemeris` | bool | false；true 时由内核供状态，`pos/vel` 变为可选回退态 |
| `naif_id` | int | 0，内核查询用 |
| `mass`, `radius` | number | 0 / 1.0 |
| `color` | number[3] | 0.7,0.7,0.7 |
| `gm` | number | 0 = 用 `G·mass` 覆盖 |
| `ref_radius` | number | 缺省 = radius；谐波归一化半径 |
| `pole_ra_deg`, `pole_dec_deg`, `ref_angle_deg`, `ref_epoch_jd` | number | 自转轴（黄道系 RA/Dec，度）、参考时刻本初子午线相位 W0、参考 JD |
| `spin_deg_per_day` | number | 恒星日自转速率；0=不填 pole/spin，模型只有点质量项（`config.c:374`） |
| `n_harm` | int | ≥2 才启用球谐；系数数 `need=(nmax+1)(nmax+2)/2-3`，超 `GRAV_HARM_MAX_COEF=600` 只告警并**丢弃模型**（`config.c:337`、`physics.h:66`） |
| `harmonics` | number[] | `[C,S,C,S,…]` 交错，三角序 `n(n+1)/2+m-3`（n≥2） |
| `atmo_density`, `atmo_scale_h` | number | 0=无大气（kg/m³、m） |
| `thrust`, `isp`, `fuel` | number | 单级发动机；`fuel>mass` 钳到 mass（`config.c:295`） |
| `torque`, `rcs_thrust` | number | 反作用轮 / RCS 推力；无 rcs 且有主发时派生 `max(0.25%·thrust,500)`（`config.c:306`） |
| `drag_cd`, `max_skin_temp` | number | 0=默认（再入模型） |
| `pos`, `vel` | number[3] | J2000 ICRS，m / m/s；ephemeris 体缺省时由内核供 |

### 2.3 campaign.json（`challenge_load`，`challenge.c:80`；上限 32 关/16 触发/4 动作/8 页）

| 键 | 类型 | 说明 |
|---|---|---|
| `unlock_sequential` | bool | 默认 false；core 只解析，顺序解锁由 UI 强制（`main.c:3278`） |
| `levels[].id` | string | 进度文件按 id 索引 |
| `levels[].title`, `desc`, `config`, `center`, `fail_on_death` | string/bool | `title/desc` 可 `key:<lang key>`；`config` 默认 solar_system.json；`center` 默认 Earth；`fail_on_death` 默认 true |
| `levels[].elements[]` | `{el, value, editable, step}` | `el∈{a,e,inc,raan,argp,nu}`；角度在 JSON 是**度**，载入转弧度 |
| `levels[].triggers[].type` | enum | `soi` / `orbit` / `time` / `dv` / `alt` |
| `levels[].triggers[].body` | string | SOI 目标体 / 根数判定中心 |
| `levels[].triggers[].target` | number | time(s) / dv(m/s) / alt(m) 阈值 |
| `levels[].triggers[].once` | bool | 默认 true |
| `levels[].triggers[].elements{}` | `{a/e/inc/raan/argp/nu: [value, tol]}` | 相对容差；角度度制 |
| `levels[].triggers[].actions[].type` | enum | `message` / `complete` / `fail` / `feedback` |
| `actions[].pages[]` / `actions[].text` | string[] / string | message 分页（≤8 页）/ feedback 提示（≤160 字节） |
| `levels[].rating.stars[]` | `{time, dv}` ≤3 项 | 由好到差；两项预算同时满足才得该档 |

校验：`a>0`、`0≤e<1` 否则整档加载失败（`challenge.c:121`）；未知 trigger/action 类型或无 action 的 trigger 是硬错误（`challenge.c:148`、`challenge.c:213`）。

### 2.4 static.json（`config.c:162`–`config.c:213`）

| 分区 | 键 | 默认 |
|---|---|---|
| 根 | `default_config` | `config/solar_system.json` |
| `window` | `title`, `width`, `height` | "Principia", 1280, 800 |
| `camera` | `fovy_deg`, `yaw`, `pitch`, `dist_min`, `dist_max` | 45, 0.6, 0.95, 500, 1e16 |
| `trails` | `history_cap`, `prediction_cap_total`, `prediction_cap_min` | 16384, 65536×7, 8192 |
| `ui` | `history_seconds`, `fire_predict_seconds`, `show_orbit_labels` | 86400, 86400, true |
| `debug` | `verbose`, `bench`, `warp_rate` | false, false, 0 |

### 2.5 settings.json（外部，工作目录）

只含 `language`（字符串，""=内置英文）与 `keys`（18 个热键动作名 → SDL_Keycode 整数，名单 `hotkey.c:28`；加载仅接受 `valueint > 0`，`config.c:223`）；首次运行生成（`main.c:2313`）。优先级：dev CLI > `PRINCIPIA_*` 环境变量（dev）> settings.json（仅语言）> static.json > 内置默认（README:616；`config.h:11`）。缺 static.json 不报错，全部落内置默认（`config.c:159`）。

## 3. PRAAR v1 归档（res00.dat / res01.dat / saves/*.pwz）

规范来源 `src/core/pack.h:8`，实现 `src/core/pack.c`。所有字段**小端序锁定**（手写 rd/wr，`pack.c:15`），与主机端序无关。

### 3.1 96 字节明文头（`pack.h:27`，写 `pack.c:181`，读 `pack.c:201`）

| 偏移 | 类型 | 含义 |
|---|---|---|
| 0 | 8 B | magic `"PRAAR\x01\x00\x00"`（`pack.h:50`） |
| 8 | u32 | version，必须 == 1（`pack.c:206`） |
| 12 | u32 | flags：bit0=`PACK_F_XOR`(1)，bit1=`PACK_F_LZMA`(2) |
| 16 | u32 | n_entries（≤512，`pack.c:216`）；20 处另有 u32 reserved |
| 24 / 32 | u64 | payload_orig_len（未压缩）/ payload_stored_len（LZMA+XOR 后在盘） |
| 40 | u32 | toc_len |
| 44 | u32 | salt（keystream nonce） |
| 48 / 52 | u32 | crc32_toc（TOC 字节）/ crc32_payload（**存盘态**字节） |
| 56 | u32 | header_crc = crc32(头[0,56)) |
| 60 | 36 B | reserved 全 0（**不在** header_crc 覆盖内） |

### 3.2 TOC 记录（`pack.h:42`，写 `pack.c:228`，读 `pack.c:243`）

`u8 name_len(0..63) | name | u8 type | u8 flags | u16 reserved | u32 ref | u64 offset | u64 len | u32 crc32`，单条长度 `29+name_len`（`pack.c:224`）。`type`：1=STATE、2=HISTORY、3=MANIFEST、4=RESOURCE（`pack.h:56`）；写端 flags/reserved 置 0、`ref` 恒 `UINT32_MAX`，读端忽略三者但仍占位（`pack.c:235`、`pack.c:251`）；`offset`/`len` 均指**未压缩** payload；`crc32` 为未压缩字节（与头级 CRC 独立）。

### 3.3 payload 编码与校验

1. 所有 entry 未压缩字节按 TOC 顺序拼接。
2. 若 `compress && 原长>0`：`lzma_easy_buffer_encode(preset=6, LZMA_CHECK_CRC32)`，即 **xz 容器**（`pack.c:138`）；空 payload 时**不设** LZMA 位。
3. 对整段按 8 字节小端字 XOR：keystream = **xoshiro256\*\***，状态由 `splitmix64(seed ^ 0x6a09e667f3bcc909)` 生成 4 字（`pack.c:92`），`seed = build_key ^ salt`；`build_key` = FNV-1a64(固定串 `"Principia/AR/v1  <keystream>  0x9d2c.7a1f;e8b4"`) 再混入 `PACK_VERSION`（`pack.c:80`）。这是防手改混淆、**不是密码学**（`pack.h:22`）。
4. salt 每次写随机：`time ^ clock<<5 ^ pid<<17`，为 0 时用 `0xDEADBEEF`（`pack.c:128`）。
5. 三个头级 CRC（见 3.1）+ 每 entry 的未压缩 CRC；校验流程：magic/version/header_crc → `n≤512` 且 `96+toc_len+stored==文件长` → `toc_len≤1 MiB` → TOC 恰好消费完 → crc32_payload → 解 XOR/LZMA（要求输入全消费、输出长度**精确等于** orig，`pack.c:166`、`pack.c:574`）→ 逐条 `offset+len≤payload_len` 与 per-entry CRC（`pack.c:590`）。任一步失败即 `memset` 归档并返回 false，绝不返回半成品。

### 3.4 写入 / 更新 / 缓存

- **原子写**：写 `<path>.tmp` → `fflush`+`fclose` → `plat_rename_replace`（Win32 `MoveFileExA` / POSIX `rename`，`pack.c:264`、`platform.c:132`）。
- **`pack_update`**（`pack.c:663`）：旧档必须先能完整打开（否则**不覆盖**），按名替换/删除（`data==NULL` 表示删除），其余条目字节原样搬运，整体重写。
- **共享内存 payload 缓存**（仅 `pack_open_cached`，仅 `orig > 4 MiB`，`pack.c:441`）：`%TEMP%`（Win）/`/dev/shm/`（Linux）下 `principia-%016llx.cac`，内容 = `u32 magic 0x41435250("PRCA") | u32 version=1 | u64 payload_len | 未压缩且已校验的 payload`（`pack.c:371`）；key = FNV-1a64(路径) 混 crc32_payload（`pack.c:375`）。命中时 mmap 直接当 payload，跳过读+XOR+LZMA 与 per-entry CRC；损坏缓存静默回退完整解码（`pack.c:524`）。res00 因 <4 MiB 永不缓存；res01 首次解码约 1.2 s（`pack.c:358`）。

### 3.5 硬限制

| 限制 | 值 | 依据 |
|---|---|---|
| 条目名长度 | ≤ 63 字节 | `PACK_NAME_MAX`（`pack.h:52`） |
| 条目数 | ≤ 512 | `PACK_ENTRIES_MAX`（`pack.h:53`） |
| TOC 长度 | ≤ 1 MiB | `pack.c:473` |
| 未压缩 payload | ≤ 2 GiB（LZMA 路径） | `pack.c:574` |
| 解压内存上限 | 2 GiB | `pack.c:159` |
| 存档点 slot 名 | ≤ 57 字符（63−6，留给 `.state/.hist`） | `save.c:17` |

## 4. res00.dat / res01.dat 与 VFS

- **res00.dat**（14 条 RESOURCE，条目名 == 源路径）：`tools/mkpak.sh:16` 打包 `config/{solar_system,bodies,planets,moons,campaign,static}.json`、`lang/{en_us,ru_ru}.lang`、`shaders/{color,sphere,tex}.{vs,fs}`；`config/settings.json` 被**故意排除**。`mkpak.c:46` 支持 `--raw` 与 `--name-prefix`，写完重新 `pack_open` 自检并打印 entry 数/payload 字节/flags。
- **res01.dat**（33 条，条目名 `textures/<basename>.dds`）：`tools/mktex.sh:35` 遍历 `$TEXDIR`（默认 `./assets`，回退 `./textures`、`~/4096`）的 `*.dds`，跳过已被 `EarthColor.dds` 取代的 `EarthSurface.dds`，用 `--raw` **仅 XOR、不 LZMA**（DDS 已是 DXT 压缩）。33 条 = 32 张天体图 + `SaturnRing.dds`。
- **VFS 查找顺序**（`vfs.c:33`）：① 归档已挂载 → `pack_find(path)` 按**精确路径串**查（线性扫描，`pack.c:636`）；② 未命中 → `fopen(path)`；③ 返回 malloc 的 `len+1` 缓冲并在末尾补 NUL（`vfs.c:46`），调用方 free；④ 归档缺失/损坏不致命，启动继续用松散文件（`vfs.h:14`）；`vfs_file_exists` 两处都查（`vfs.c:82`）。
- 挂载路径（启动一次性）：dev `PRINCIPIA_DATA` → `<exe目录>/res00.dat` → `./res00.dat`（`main.c:2247`）；纹理 `PRINCIPIA_TEX` → exe 目录 → `./res01.dat`（`main.c:2287`）。**VFS 只读**：`saves/`、`progress.json`、`settings.json` 永远走磁盘（`vfs.h:6`）。纹理不走 VFS：`tex.c` 自己 `pack_open_cached`，归档未打开时把 entry 串当磁盘路径读（dev 回退，`tex.c:108`）。

## 5. saves/<world-id>.pwz（世界存档）

### 5.1 命名与条目

- 世界 id：显示名经 `sanitize_id` → 小写、空格→`_`、保留 `a-z0-9-_.`、其余（含 UTF-8 尾字节）丢弃、空→`world`（`main.c:1308`）；路径 `saves/<sid>.pwz`（`main.c:1327`）。CLI 支持 `--load <path>@<savepoint>`（`main.c:2404`）。
- 存档点 slot：同规则清洗（`save.c:35`），空→`latest`，截断到 57 字符（`save.c:17`）。每个存档点 = **一对**条目：`<slot>.state`（type=1，JSON）与 `<slot>.hist`（type=2，二进制；无历史时不写，更新时用 `data=NULL` blob 删旧条目，`save.c:246`）。
- 写流程（`save.c:82`）：构造 JSON → `hist_encode` → 文件存在则 `pack_update`（保留其他存档点）否则 `pack_write`；salt 随机、`compress=true`（`save.c:249`）。一个 `.pwz` = 一个 PRAAR，内含多对 `.state/.hist`。

### 5.2 `.state` JSON（`save_version = 2`，`save.h:33`）

| 位置 | 键 |
|---|---|
| 根 | `save_version` |
| `meta` | `scenario`, `name`, `savepoint`, `epoch_jd`, `sim_time` |
| `system` | `G`, `active_ship`, `ephemeris_file`, `kernels[]`(≤12), `integrator`, `bodies[]`, `ships[]` |
| `system.integrator` | `rtol, atol_pos, atol_vel, h_initial, h_max, h_max_local_live, trail_dt_min, trail_dt_pow, trail_cap_total, trail_cap_min` |
| `system.bodies[]` | `name, type, parent, mass, radius, gm, color[3], thrust, isp, fuel_kg, atmo_density, atmo_scale_h, drag_cd, max_skin_temp, torque, rcs_thrust, ephemeris, naif_id, pos[3], vel[3], mass_now` |
| `system.ships[]` | `body`（body 名）, `firing_center, throttle, rcs_mode, burn_direction, dv_used, skin_temp, att_fwd[3], att_up[3], angvel[3], torque_max, plan_set` |
| `system.ships[].plan_set` | `selected`, `plans[{final_time, focus, manoeuvres[{burn_time, dv_tnb[3], firing_center, executed}]}]` |
| `view` | `frame_slot, firing_frame_slot, pred_exp, body_pred_exp, history_seconds, fire_predict_seconds` |
| `challenge` | `level, level_start_time, level_start_dv, editable[6]` |
| `camera` | `yaw, pitch, dist, focus[3], track_body` |

注意：存档 body **没有** `has_state`、`fuel`、`mass`（改用 `fuel_kg`/`mass_now`），也**不含**球谐模型——它与配置 JSON 是同名不同键的两套 schema。

### 5.3 读取策略（`save_read`，`save.c:361`）

1. `save_version > 2` 直接拒绝（`save.c:382`）；缺 `save_version` 视作 1。
2. 未知键忽略（cJSON 按名取键）；缺键用 `read_num/read_bool/read_int/read_string/read_vec3` 默认值（`save.c:265`）。
3. 旧版 `saves/*.json` 世界存档**不支持**（`save.h:30`、README:468）。
4. body 列表必需且非空（成功条件 `sys->count > 0`，`save.c:613`）；`parent` 只读字符串，不再与配置核对。
5. 球谐模型不入档，按 body 名从 config 全局表重挂（`save.c:487`、`config.c:45`）；多船存档只恢复第一艘并告警（`save.c:492`），`plan_set.n≥1`、`selected` 钳制（`save.c:540`），`att_fwd` 近零时用速度重建姿态（`save.c:520`）。
6. 历史条目可选：`hist_decode` 失败只告警（`save.c:599`）。载入状态即新 anchor（`anchor_time=sim_time`），回退只回到存档点（`save.c:606`）。

### 5.4 探测 / 列表 / 改名 / 进度

- `save_probe`（`save.c:620`）取 meta（sim_time、船数、scenario、world name）；实现上会**完整解码整个 payload**（`save.c:345`）。
- `save_list_savepoints`（`save.c:662`）：type==1 且后缀 `.state`，去后缀；`latest` 优先、其余字典序（冒泡 O(n²)）。
- `save_rename`（`save.c:693`）：重写每个 `.state` 的 `meta.name`，其余条目原样搬运，写到目标后 `remove(from)`（跨文件非原子）。
- `saves/progress.json`：`{"levels":{ "<level id>": "<stars 十进制字符串>" }}`；**值是字符串**，load 侧 `atoi`（`challenge.c:527`/`challenge.c:549`）；无 version、`fopen("w")` 非原子写（`challenge.c:560`）。

## 6. 历史轨迹 `.hist`（`histenc.h:10`）

| 偏移 | 内容 |
|---|---|
| 0 | u32 `version = 1`（`histenc.c:6`） |
| 4 | u32 `n`（点数，0=空） |
| 8 | f64 `t0, x0, y0, z0`（点 0 绝对值，仅 n>0） |
| 8+32 | f64 `dt[i]=t[i]-t[i-1]`（i=1..n-1，整列） |
| 随后 | `dx[i]`、`dy[i]`、`dz[i]` 各一整列（共 4 列，列式而非按点交错） |
| 总长 | 恰为 `8 + 32n`（`histenc.c:44`） |

解码校验 version、`n ≤ 2^28`、长度足够（`histenc.c:83`），并置 `Trail.unbounded=true`（`histenc.c:90`）。列式顺序是为让 LZMA 吃到相邻差分的高位重复（归档单流压缩，跨存档点也共享字节）。**内部无校验和**——损坏检测依赖 PRAAR per-entry CRC。文件头注释断言差分"在 IEEE-754 中精确、解码逐位一致"（`histenc.h:24`），但代码对 double 做浮点减法，见 §10 第 8 条。

## 7. JPL SPK/DAF 星历（`data/*.bsp`）

`src/core/spk.c` 只读解析，mmap 整个文件。常量：记录 1024 B（`spk.c:10`），段上限 8192（`spk.c:11`），summary 每个 40 B（`spk.c:81`），summary 记录链最多 64 跳（`spk.c:103`）。

| 结构 | 内容 |
|---|---|
| 文件记录 +0 / +8 / +12 / +76 / +88 | `"DAF/"`；`ND=2`/`NI=6`（其它 shape 拒绝）；forward summary 记录号（0=拒绝）；架构标记 `"LTL-IEEE"`/`"BIG-IEEE"`（`spk.c:56`、`spk.c:69`、`spk.c:74`、`spk.c:61`） |
| summary 记录 | +0 下一记录号（f64）；+16 summary 数（f64，上限 25，`spk.c:108`） |
| 单个 summary（40 B，自 +24） | `start f64 | end f64 | target u32 | center u32 | frame u32 | type u32 | start_word u32 | end_word u32`（`spk.c:112`） |
| 段尾 4 个 double（`(end_word-1)*8-24…`） | `init`（首记录历元）、`intlen`（记录时长，s）、`rsize`（记录 DP 字数，含 MID/RADIUS）、`nrec`（记录数）（`spk.c:125`） |
| 段体（自 `(start_word-1)*8`） | `[MID, RADIUS, coeffs…]`；每分量 `ncoef=(rsize-2)/comp`，type2 `comp=3`、type3 `comp=6`（`spk.c:132`） |

- 过滤：只接受 `type ∈ {2,3}` 且 `frame == 1`（J2000）（`spk.c:122`）；`start_word ≥ 1`、`end_word*8 ≤ 文件长`、`end_word ≥ start_word+4`（`spk.c:123`）。
- 求值：Chebyshev 用 Clenshaw（`spk.c:196`）；type2 速度 = 归一化自变量导数 × `2/intlen`（`spk.c:233`）；type3 直接读后 3 分量。内核单位 km、km/s，输出乘 1000 转 m、m/s（`spk.c:238`）。
- 端序：BIG-IEEE 内核在元数据解析完后把整个映射镜像按 8 字节原地翻转（COW，磁盘文件不变），代价 O(文件大小)（`spk.c:156`）。
- 多段/多内核：同一 body 可多历元段，扫描所有段、**第一个覆盖 t 的段胜出**（`spk.c:274`）；center 链递归到 NAIF 0，深度 >8 失败（`spk.c:250`），可**跨内核**（月球 center 在 de440s，`spk.c:379`）；`SpkHint` 缓存上次 (kernel, segment)（`spk.h:71`）；`spkset_open` 跳过打不开的内核并告警（`spk.c:312`）；`spkset_coverage` 返回并集区间（`spk.c:398`）；内核数上限 12（`config.c:445`）。
- 覆盖期：由各内核 summary 决定，游戏不写死；de440s 官方覆盖 1849–2150（`待验证`：仓库内无断言，`spk_checks.inc` 只核 3 个时刻）。

## 8. DDS 纹理（res01 的源格式）

### 8.1 头与像素格式（`tex.c:74`）

magic `"DDS "`（4 B）+ 124 B 头，像素数据在偏移 128。字段：+12 height（u32）、+16 width（u32）、+28 mip count（0 视作 1）、+84 fourcc。fourcc 只接受 `DXT1`（8 B / 4×4 block）与 `DXT5`（16 B / 4×4 block）；`DX10` 及其它 → 返回 NULL、整图放弃。

### 8.2 实测样本

| 文件 | 尺寸 | 格式 | mip 数 | 字节 |
|---|---|---|---|---|
| EarthColor.dds | 4096×2048 | DXT5 | 13 | 11 184 976（恰为全链） |
| PhobosColor.dds | 2048×1024 | DXT1 | 12 | 1 398 248 |
| VestaColor.dds | 2048×1024 | DXT5 | 12 | 2 796 368 |
| SaturnRing.dds | 512×4 | DXT5 | 10 | 4 240 |

全部 DDS 合计 253 065 592 B；单文件范围 4 240–11 184 976 B。

### 8.3 loader 行为

- 上传前按 mip 几何和校验"声明 mip 链长度 ≤ 剩余字节"（`tex.c:138`），不符整图放弃（回退纯色，不崩溃）。
- 内部格式 `GL_COMPRESSED_RGBA_S3TC_DXT1/DXT5_EXT`，需 S3TC 扩展；mip>1 用三线性 + 可选各向异性（上限 8）；GL 纹理缓存 48 条（`tex.c:14`）。
- 命名约定 `textures/<Body>Color.dds`；Sun 无贴图、Moon 特判 `MoonColor.dds`、Earth 特判 `EarthColor.dds`（`tex.c:206`）。

## 9. 语言表 `lang/<code>.lang`

- 格式：每行 `key:message`，`#` 注释，行内空白修剪；分隔符是**第一个**冒号（文本可含冒号）（`lang.c:352`–`lang.c:382`）。
- 限制：512 条、键 ≤63、文本 ≤191 字节，超出**静默截断**（`lang.c:373`）；语言代码由文件名推出（`lang.c:390`）。
- 回退：内置英文表（290 条，`lang.c:16`）；`T()` 永不返回 NULL，未知键返回 key 本身（`lang.c:402`）。`lang/en_us.lang` 是权威键表（290 条），`ru_ru.lang` 当前 180 条（缺失键回退英文）；`tools/check_lang.py` 强制 `en_us.lang` 与内置表键集合一致、源码用到的键都存在。

## 10. 兼容性风险清单

1. **PRAAR 版本门是硬等于 1**（`pack.c:206`）：任何布局改动都应保持 version=1 并只往 `reserved`（字节 60–95，不在 header_crc 覆盖内）扩展；否则新旧版本互相拒绝，且**没有迁移路径**。
2. **CRC 覆盖范围必须逐字节复刻**：header_crc=crc32([0,56))、crc32_toc=CRC(TOC)、crc32_payload=CRC(存盘态 LZMA+XOR 字节)、per-entry CRC=CRC(未压缩字节)。改任一压缩/混淆层都会让旧档全部"损坏"。
3. **XOR keystream 依赖固定串与算法**：build_key 的 FNV 输入串、`PACK_VERSION` 混入方式、splitmix64/xoshiro256\*\* 常量、按 8 B 小端字异或——改变任一都会解出乱码；salt 在头里，不必保密但必须原样使用。
4. **LZMA 必须是 xz 容器**（`lzma_easy_buffer_encode` + `LZMA_CHECK_CRC32`），不是 raw LZMA1/alone；解码须校验"输入恰好消费完、输出长度恰为 orig"（`pack.c:166`）。
5. **条目名上限 63 → 存档点名静默截断到 57**（`save.c:17`）：两个长名可能截断后同名而互相覆盖；重实现必须保留同样截断点，否则读不到旧档。
6. **JSON 键名在配置与存档间不一致**：配置用 `fuel`/`mass`，存档用 `fuel_kg`/`mass_now`（`config.c:293` vs `save.c:146`、`save.c:485`）；存档 body 不含 `has_state`/球谐模型；球谐模型靠 body 名精确重挂（`config.c:45`）。改名会静默丢参数。
7. **`save_version` 单向门**：>2 拒绝，<2 缺键取默认（历史条目缺失即无历史）；legacy `saves/*.json` 明确不支持。重实现若放宽版本判断会读到不可信数据。
8. **`.hist` 的"无损"是近似**：差分是浮点减法，绝对值远大于增量时会舍入；`t[i]` 由 `t[i-1]+dt` 重建，误差可累积（`histenc.c:59`、`histenc.c:107`）。测试只覆盖可精确表示的整数轨迹且容差 1e-9（`test/test_save.c:108`）。要逐位一致需改整数/定点差分——**这会破坏现有档**，属必须保留行为的取舍。
9. **DAF 大端内核会被整文件原地 8 字节翻转**（`spk.c:163`）：依赖 mmap 可写 + 主机小端；重实现若直接读文件会得到乱码系数。同一 body 的多历元段、跨内核 center 链、type2 速度=导数、单位 km→m 都必须照搬，否则位置差 1000 倍或时间轴错位。
10. **VFS 是"精确路径串"查找**：条目名就是 `config/...`/`lang/...`/`shaders/...`；改打包清单或大小写会让 release 版读不到（dev 版因磁盘回退不报错，问题被掩盖）。`config/static.json` 路径在代码里硬编码（`config.c:158`）。
11. **progress.json 值必须是字符串**：改成 JSON number 会让 load 的 `cJSON_IsString` 判断跳过、进度静默清零（`challenge.c:536`）。
12. **DDS 只接受 `DXT1/DXT5` 且 mip 链长度必须自洽**（`tex.c:87`、`tex.c:148`）；DX10 头、非全 mip 链、改了 `textures/<Body>Color.dds` 命名约定都会导致贴图缺失（回退纯色，不崩溃）。
13. **安全可改的部分**：JSON 配置/语言/战役的**增删键**（未知键忽略、缺键默认）、新增语言文件、松散文件模式、`settings.json` 新增键；`res00`/`res01` 用官方 `mkpak` 重新生成也可换代（内容变、容器不变）。
