> 范围：非物理核心服务模块（配置、星历读取、存档、归档、VFS、平台层、历史编码、参考系、拱点/节点、轨道根数、轨迹、相机、战役、i18n、热键）+ tools/ 数据生成流水线，逐模块给出职责/API/结构/生命周期/不变量/重实现注记。
> 源文件：src/core/{config,spk,save,pack,vfs,platform,histenc,frame,apsides,orbit,trail,camera,challenge,lang,hotkey}.{c,h}、src/render/tex.c、src/main/main.c（仅作调用方证据）；物理内核（physics.c/prediction.c/planopt.c）不在本文件范围。
> 行数：config 726、spk 412、save 745、pack 708、vfs 89、platform 210、histenc 116、frame 563、apsides 461、orbit 214、trail 261、camera 119、challenge 570、lang 410、hotkey 112。引用形如 `src/core/config.c:423`；推断/未验证项标 `待验证`。

# 05 · 核心服务（非物理）

## 0. 分层与调用关系（速览）

底层 `platform.c`（OS 调用）→ `pack.c`（PRAAR 容器）→ `vfs.c`（打包资源只读视图）→ `config.c`/`lang.c`/`challenge.c`（JSON/文本数据消费者）；`spk.c` 直接依赖 `platform.c` 的 mmap；`save.c` 依赖 `pack.c`+`histenc.c`+`config.c`（重力模型重挂）；`frame.c`/`apsides.c`/`orbit.c`/`trail.c`/`camera.c` 是渲染期几何服务，物理/预测数据始终在 HCI 世界坐标；`hotkey.c` 只提供键位表，`config.c` 通过它读写 settings.json。`platform.c` **没有**计时器 API（全表仅 11 个函数，`platform.h:11`–`platform.h:48`），时间基准由 SDL/main 负责。

## 1. config.c（726 行）— 场景与应用配置

**职责**：把 `config/*.json` 解析成 `System`（天体、G、历元、内核表、积分器配置）+ `ViewConfig`（视口/UI/输入）+ `Settings`（窗口/相机/轨迹预算/调试/语言/键位）；把球谐重力模型装进程序级注册表并按 body 名挂接。加载顺序：`settings_default` → `config/static.json`（VFS）→ 外部 `settings.json`（仅 language+keys）（`config.c:153`）。

**关键 API**
- `settings_default(Settings*)`：填内置默认（窗口 1280×800、相机 45°/0.6/0.95、轨迹 16384、预测 65536×7、UI 86400 s、18 个默认热键、`config/solar_system.json`），`config.c:130`。
- `settings_load(const char *path, Settings*)`：读 static.json（路径**硬编码**，`config.c:158`）再读外部 `path`；永远返回 true，缺文件不算错。
- `settings_save(path,s)`：只写 `{"language":…,"keys":{…}}`（18 个 `hk_json_name` 键，`config.c:242`），`fopen("wb")` 直写（非原子）。
- `config_load(path,System*,ViewConfig*)`：场景主入口（`config.c:423`）；解析 G/epoch/kernels/integrator/view/input/bodies/ship；成功后在 `System` 内拥有 bodies/anchor/ships，失败全量释放（`config.c:713`）。
- `gravity_models_attach(System*)`：按 `def.name` 把全局注册表指针重新写回每个 body（`config.c:45`），存档载入后调用。

**内部数据结构**：程序级 `g_gravity_models[64]`（`GravityModel`，含 `C[600]/S[600]`，`physics.h:66`）+ `g_gravity_names[64][64]`；模型本身只存在注册表，`BodyDef.grav` 里存**指针**，`System` 快照/anchor 拷贝共享同一模型（`config.c:15`–`config.c:23`）。

**所有权/生命周期**：注册表程序生命周期、永不释放；`sys->bodies`/`sys->anchor`/`sys->ships` 由 `config_load` 分配、`system_free` 释放；解析中途错误走 `fail:` 统一清理（`config.c:713`）。`Settings`/`ViewConfig` 由调用方栈上持有。

**错误处理**：全部 stderr 诊断 + bool 返回；`json_read_file` loud、`json_read_opt(...,false)` 静默用于可选 settings（`config.c:104`）；缺 `bodies` 数组、无 body、`ship` 被标为 ephemeris 等为硬错误（`config.c:392`、`config.c:623`）；`parent` 不存在、无 ship、谐波超表只告警（`config.c:687`、`config.c:682`、`config.c:337`）。

**耦合**：vfs/cJSON/physics（System/Body/GravityModel/system_init/system_setup_ships）、hotkey（默认键/JSON 键名）。`save.c` 反向依赖它的 `gravity_models_attach`。

**不变量/必须保留的行为**
- 解析是"未知键忽略 + 缺键取默认"：任何新键必须可选，旧配置永远能加载（README:763）。
- body 顺序即 `System.bodies[]` 顺序，`anchor` 是 t=0 的逐字节拷贝（`config.c:698`），保存/回退依赖这个索引一致性。
- `bodies` 为字符串时相对**配置文件目录**解析（`config.c:84`）；而 `kernels`/`ephemeris_file` 按 CWD 原样使用（`config.c:436`）——两套规则不可混。
- `kernels` 最多 12（`config.c:445`）；`n_ephemeris_files<=0` 时必须回填 `ephemeris_file` 作为唯一内核（`config.c:457`）。
- `gm` 覆盖 `G·mass`；`fuel>mass` 钳制；无 `rcs_thrust` 时派生 `max(0.25%·thrust,500)`——这些派生值在存档读侧被**重复实现**（`save.c:477`）。

**重实现注记**
- `"view"` 只解析 5 个键（horizon/prediction_cache_mult/dv_increment/default_frame/warp_rates，`config.c:490`）；README 声称 view 里有"Lagrange primary pairs"（README:700）但代码无此键，L 点主天体对由 `frame.c` 按 parent 关系自动推得——文档与实现不一致，`待验证` 是否计划中。
- `ViewConfig.language` 字段存在但由**顶层** `"language"` 填充（`config.c:510`），`"view".language` 不会被读取。
- `integrator.max_steps` 可解析（`config.c:472`）但 `save_write` 不持久化，载入后回落到 `system_init` 的 2 000 000（`physics.c:65`）。

## 2. spk.c（412 行）— JPL SPK 只读星历

**职责**：mmap DAF/SPK 文件，解析 summary 段（type 2/3、J2000 frame），提供 NAIF id 在 TDB 秒（J2000 起）的 SI 位置/速度；支持一内核多历元段、center 链解析、多内核顺序查询与 O(1) hint 缓存。

**关键 API**（`spk.h:47`–`spk.h:83`）
- `spk_open(Spk*,path)`：mmap + 解析全部可用段；失败 stderr 并返回 0；`spk_close` 释放映射与数组（`spk.c:38`/`spk.c:177`）。
- `spk_state/spk_pos`：单内核查询，沿 center 链求和到 NAIF 0（`spk.c:247`、`spk.c:295`）。
- `spkset_open/close`：打开 n 个内核，打不开的跳过并告警（返回成功数，`spk.c:306`）。
- `spkset_state(...,SpkHint*)`：跨内核查询，hint 缓存上次 (kernel,segment)（`spk.c:345`）；`spkset_state_u` 无 hint 版本。
- `spkset_coverage`：返回某 body 在所有内核中的覆盖并集（`spk.c:398`）。
- `spk_has`/`spkset_has`：仅按 NAIF id 判断存在（`spk.c:189`）。

**内部数据结构**：`Spk` 是 AoS 拆成数组（`target/center/type/start/end/init/intlen/nrec/rsize/ncoef/recs` 各 `SPK_MAXSEG=8192`，`spk.c:82`），`recs[k]` 指向映射内记录 0；`SpkSet{k,n}`；`SpkHint{kern,seg}`。

**所有权/生命周期**：`Spk.map(map_len)` 拥有映射（可写 mmap，用于大端整文件翻转，`spk.c:42`）；数组 malloc 由 `spk_close` 释放。`SpkSet` 拥有 n 个 `Spk`。hint 由调用方栈上持有、**不跨线程共享**（`spk.h:70`）。

**错误处理**：全部"打开即诊断 + 跳过"，无异常路径；`state_of` 深度 >8 返回 false；段过滤掉非 2/3 型、非 J2000、跨界/过短段（`spk.c:121`）；`spk_state` 在无覆盖时返回 false，上层（physics）据此把 body 降级为数值积分（README:825）。

**耦合**：platform（mmap/unmap）、physics（`system_open_ephemeris` 打开 `s->ephemeris_files[]`，`physics.h:392`）、vec3。不依赖 pack/vfs（星历是独立大文件而非资源包）。

**不变量/必须保留的行为**
- 输出单位 SI（m、m/s），输入时间 TDB 秒（J2000）；内核原始单位 km、km/s，转换系数 1000（`spk.c:238`）。
- 只认 `frame==1`；type2 速度用 Chebyshev 导数 × `2/intlen`，type3 读后 3 分量（`spk.c:233`）。
- 同一 body 多段时"第一个覆盖 t 的段"胜出；**不能**取最新段或按数组末项（`spk.c:274`）。
- center 链递归到 NAIF 0（太阳系质心），且可跨内核（月球内核的 center 在 de440s 里，`spk.c:379`）。
- BIG-IEEE 内核必须在解析完元数据后整镜像 8 字节翻转，且只写 COW 映射、绝不改磁盘文件（`spk.c:156`）。

**重实现注记**
- 大端翻转会触碰整个文件的每一页 → 对 1 GB 级内核是内存/换页灾难；当前只有 Ceres/Vesta 是 BIG-IEEE 小文件，若换用大端大内核需改成"按需读+字节交换"。
- 无锁、无缓存复用：每次 `spkset_open` 全量解析 summary；进程内单例由 physics 持有。
- 段记录布局依赖 `rsize`（含 MID/RADIUS 两个字）；type2 的 `comp=3`、type3 的 `comp=6` 写死（`spk.c:132`）。

## 3. save.c（745 行）— PRAAR 世界存档

**职责**：把 `System`+`SaveContext` 序列化为 `<slot>.state`（JSON）+ `<slot>.hist`（差分二进制）两条 PRAAR 条目；读回时重建 System、重挂重力模型、解码历史、重设 anchor；提供 probe/list/rename。

**关键 API**（`save.h:76`–`save.h:103`）
- `save_write(sys,ctx,path)`：新鲜 salt + LZMA，文件存在走 `pack_update`（保留其他存档点），否则 `pack_write`（`save.c:249`）。
- `save_read(path,slot,sys,ctx)`：`slot=NULL`→`latest`；版本门、逐段默认值、单船限制、历史可选；失败返回 false。
- `save_probe(path,slot,…)`：轻量 meta（sim_time/ships/scenario/name），实际会完整打开归档解码（`save.c:620`）。
- `save_list_savepoints(path,out,cap)`：type=1 且 `*.state` 的条目，`latest` 优先、其余字典序（`save.c:662`）。
- `save_rename(from,to,name)`：改写每个 state 的 `meta.name`，其余条目字节搬运，写到 `to` 后删 `from`（`save.c:693`）。

**内部数据结构**：`SaveContext`（相机姿态、frame slot、预测指数、世界名/存档点名、战役上下文、`const Trail *history` / `Trail history_loaded`，`save.h:37`）；写侧 JSON 树是唯一序列化格式；条目名 `<slot>.state`/`<slot>.hist`，slot 清洗后截断 57 字符。

**所有权/生命周期**：`save_read` 初始化并填充 `sys`（`system_init` 在入口，`save.c:364`），anchor 由它 malloc；`ctx->history_loaded` 由调用方 `trail_free`。写侧不取得任何所有权，`hist_encode` 的 buffer 用完即 free。

**错误处理**：状态 JSON 解析失败/无该存档点/版本过新均返回 false 并 stderr（`save.c:371`–`save.c:390`）；历史损坏只告警、不使整档失败（`save.c:599`）；写失败 stderr 返回 false。

**耦合**：pack（容器）、histenc（历史）、config（`gravity_models_attach`）、platform（文件存在/rename）、physics（System/ShipState/plan_*）、camera（SaveContext 含相机字段）。

**不变量/必须保留的行为**
- 一个存档点 = `.state`+`.hist` 成对；无历史时必须用 `data=NULL` 的 blob 删除旧 `.hist`，否则旧历史会残留（`save.c:246`）。
- 读侧"未知键忽略、缺键默认、version>2 拒绝"；`.state` 里的 body 列表非空是成功条件（`save.c:613`）。
- body 的球谐模型不序列化，靠**精确 body 名**从 config 注册表重挂；改名=丢模型（`save.c:487`）。
- 只恢复第一艘船，`plan_set.n≥1`、`selected` 钳制到合法范围（`save.c:540`）；`att_fwd` 近零时用速度重建姿态（`save.c:520`）。
- 载入状态即新 anchor（`sys->anchor_time=sim_time`），保证回退只回到存档点（`save.c:606`）。

**重实现注记**
- `save_probe` 会完整解码 payload（含 LZMA 解压），世界列表对每个 `.pwz` 都调一次——世界很多时是 O(世界数×解压) 开销；若要优化需引入不解压的索引区（当前格式没有）。
- 存档 JSON 与配置 JSON 键名不同（`fuel`/`mass` vs `fuel_kg`/`mass_now`），见 03 文档 §9。
- `save_rename` 用 `remove(from)` 而非原子替换跨文件移动，中途崩溃可能两头都不完整（`save.c:739`）。

## 4. pack.c（708 行）— PRAAR 读写 + 缓存

**职责**：实现 PRAAR v1 容器的写/读/更新、CRC32、xoshiro256\*\* XOR、LZMA(xz)、原子落盘、`%TEMP%` 共享内存 payload 缓存。

**关键 API**（`pack.h:98`–`pack.h:139`）
- `pck_crc32`：IEEE 802.3 多项式 0xEDB88320（`pack.c:51`）。
- `pack_write(path,blobs,n,salt,compress)`：名字唯一/非空/≤63 校验、拼接 payload、可选 LZMA、XOR、算 CRC、写 tmp+rename（`pack.c:285`）。
- `pack_open` / `pack_open_cached`：解析头/TOC、校验 CRC、解 XOR/LZMA、校验 entry 越界与 CRC；cached 版对 >4 MiB 归档启用 shm 缓存（`pack.c:613`/`pack.c:617`）。
- `pack_find/pack_get/pack_get_idx`：线性按名查找（存档点数量小，够用）（`pack.c:636`）。
- `pack_update`：读旧档→按名替换/删除→整档重写；旧档打不开则不覆盖（`pack.c:663`）。
- `pck_fresh_salt`：随机 salt（`pack.c:128`）。

**内部数据结构**：`PackArchive{version,flags,salt,n_entries,PackEntry entries[512],payload,payload_len,mmap_base,mmap_len}`；`PackEntry{name[64],type,ref,offset,len,crc32}`。`payload` 要么是 malloc（解码后），要么是缓存 mmap 视图（`pack.h:81`）。

**所有权/生命周期**：`pack_open` 成功后 payload 归 `PackArchive`，`pack_close` 统一释放（mmap 则 munmap）（`pack.c:621`）；`pack_update` 内部临时打开旧档后关闭。缓存文件进程间共享、只能由"完整校验后"写入。

**错误处理**：任何 magic/CRC/长度/越界不符都返回 false 并 memset 归档，绝不返回半成品；LZMA 解码要求输入全消费、输出长度精确匹配（`pack.c:166`、`pack.c:577`）；缓存损坏时静默回退到完整解码路径（`pack.c:524`）。

**耦合**：platform（`plat_rename_replace`/`plat_cache_dir`/`plat_map_file`/`plat_getpid`）、liblzma、写它的工具 `tools/mkpak.c`。

**不变量/必须保留的行为**
- 全字段小端；magic `"PRAAR\x01\x00\x00"`；version 必须 == 1（`pack.c:206`）。
- `96 + toc_len + payload_stored_len == 文件长度`；header_crc 覆盖头 [0,56)；TOC 条目顺序 = payload 拼接顺序。
- flags 位 0 恒置（payload 必 XOR）；空 payload 时**不设** LZMA 位（`pack.c:322`）。
- 写入原子：tmp + rename；`pack_update` 遇到损坏旧档必须放弃而不是覆盖（防数据丢失）。
- 名字 ≤63、条目 ≤512、toc_len ≤1 MiB、LZMA 原长 ≤2 GiB（`pack.c:574`）。

**重实现注记**
- 每进程只应有一个写者；没有文件锁（`pack.c:264` 只管单次写原子性）。
- 缓存 key 绑定"路径 + payload CRC"，重新打包会自然失效，无需清理旧 `.cac`。
- `PACK_T_MANIFEST`/`ref` 字段当前无消费者；写端把 `ref=UINT32_MAX`、flags/reserved 清零——重实现可忽略但**必须写相同的字节**以保持字节级一致。

## 5. vfs.c（89 行）— 打包资源只读视图

**职责**：进程内单例挂载 `res00.dat`，提供"先归档、再磁盘"的读取与原语；只读，绝无写入路径。

**关键 API**（`vfs.h:16`–`vfs.h:32`）：`vfs_init(dat_path)`（失败不致命，返回 false 后全部走磁盘）、`vfs_shutdown`、`vfs_read(path,&buf,&len)`（返回 malloc + 尾部 NUL）、`vfs_file_exists`、`vfs_entry_count`。

**内部数据结构**：`static PackArchive g_arch; static bool g_open;`。

**所有权/生命周期**：`*out` 缓冲区归调用方 free；归档在 `vfs_shutdown` 前常驻。

**错误处理**：归档缺失/损坏 → 磁盘回退；两者都缺 → false + `*out=NULL`。

**耦合**：pack；被 config/lang/challenge/shader 加载共享。纹理**不走 VFS**（`res01` 由 `tex.c` 自己 `pack_open_cached`）。

**不变量/必须保留的行为**
- 条目名 == 源文件相对路径（`config/...`、`lang/...`、`shaders/...`）精确匹配，不做大小写/分隔符归一。
- 返回的缓冲区必须以 NUL 收尾（cJSON 与 GLSL 编译器都依赖）。
- 只读；`saves/`、`progress.json`、`settings.json` 永远落磁盘（`vfs.h:6`）。

**重实现注记**：单线程假设（无锁）；`vfs_init` 对已挂载直接返回 true，路径变更需先 shutdown（`vfs.c:12`）。

## 6. platform.c（210 行）— 唯一 OS 相关层

**职责**：文件存在/可读、mkdir、pid、进程重启、整文件 mmap、原子 rename、目录列举、exe 目录、缓存目录。**无计时器/线程/网络 API**（`platform.h` 全表核对）。

**关键 API**：`plat_file_exists/readable`（access/_access）、`plat_mkdir`（EEXIST 视为成功）、`plat_getpid`、`plat_restart(argv0,path)`（POSIX `execl` 替换进程；Windows 用 `GetModuleFileNameA` 解析真实 exe 后 `_spawnl(_P_NOWAIT)` + `_exit(0)`，`platform.c:62`）、`plat_map_file(path,&len,writable)`（Windows `PAGE_WRITECOPY`+`FILE_MAP_COPY`；POSIX `mmap(MAP_PRIVATE)`，`platform.c:83`）、`plat_unmap`、`plat_rename_replace`（`MoveFileExA(MOVEFILE_REPLACE_EXISTING)`/`rename`）、`plat_list_dir(dir,out[][300],cap)`、`plat_exe_dir`（`/proc/self/exe` / `GetModuleFileNameA`，带尾分隔符）、`plat_cache_dir`（`/dev/shm/` / `%TEMP%`）。

**所有权/生命周期**：映射由调用方 `plat_unmap(p,len)`；目录输出写入调用方数组（`char[300]`）。

**错误处理**：全部返回 NULL/false/负值，不抛错；Windows 映射句柄在取得 view 后立即 CloseHandle（view 保持存活）。

**耦合**：被 pack/spk/save/main 调用；是唯一 `#if defined(_WIN32)` 模块，其余代码无平台宏（`platform.h:7`）。

**不变量/必须保留的行为**
- mmap 必须**私有/写时复制**：SPK 大端翻转依赖它，任何实现都不能写回磁盘（`platform.h:27`）。
- `plat_restart` 语义是"带 `--load <path>` 重新起进程"：POSIX 不返回，Windows 父进程立即退出（`platform.c:62`）。
- 原子替换必须覆盖已存在目标（rename 语义），这是 pack/save 原子性的基石。

**重实现注记**
- POSIX 的 `plat_list_dir` **不过滤目录**（`platform.c:161`），Windows 分支过滤 `_A_SUBDIR`；`saves/` 扫描依赖调用方的 `.pwz` 后缀过滤，行为在 Windows 上更严格——重实现应补齐过滤。
- 缓存目录在 Linux 是 `/dev/shm/`（RAM），Windows 是磁盘上的 `%TEMP%`——后者不保证"断电清空"。

## 7. histenc.c（116 行）— 历史轨迹差分编码

**职责**：`Trail`（时间 + 世界位置）→ 列式一阶差分二进制；解码回 `Trail`。

**关键 API**：`hist_encode(tr,&out,&len)`（`histenc.c:37`）、`hist_decode(data,len,tr)`（`histenc.c:78`，内部 `trail_init`，调用方 `trail_free`）。

**内部数据结构**：无状态；格式 u32 version=1、u32 n、f64 锚点 t0/x0/y0/z0，然后 4 列各 n-1 个 f64（dt/dx/dy/dz）。

**所有权/生命周期**：encode 输出 malloc 归调用方（save.c 用完 free）；decode 初始化目标 `Trail`（`unbounded=true`，`histenc.c:90`）。

**错误处理**：版本不符、n>2^28、长度不足 → false，不触碰输出（`histenc.c:80`）；损坏检测实际依赖外层 PRAAR CRC（本层无校验和）。

**耦合**：trail、save（唯一调用方）、pack（压缩/CRC 外壳）。

**不变量/必须保留的行为**
- 布局固定：锚点 4 个 f64 后**按列**（t、x、y、z 各自连续）而非按点交错——这是 LZMA 压缩率与既有档兼容的关键（`histenc.c:57`）。
- 长度恰为 `8+32n`；n=0 时只有 8 字节头（`histenc.c:44`）。
- 小端 IEEE-754 双精度；序列化按位写入，禁止用 `%f` 文本格式。
- 列式差分必须保持"逐点累加"解码顺序，索引 k 的时间/位置与其余 trail 数组索引对齐（frame/apsides 依赖）。

**重实现注记**：头注释的"逐位无损"（`histenc.h:24`）在浮点减法下不是严格成立（见 03 文档 §9）；若要真正 bit-exact，应改整数/定点差分并升 version——代价是旧档不兼容。

## 8. frame.c（563 行）— 参考系与变换

**职责**：把 HCI 世界坐标变换到 5 类渲染参考系：HCI、xCI（体心惯性）、xCxF（体固联）、xCO（轨道面）、L1–L5（会合/Lagrange）；提供 frame 名称（本地化）、父体解析、船相对中心的速度。

**关键 API**（`frame.h:71`–`frame.h:167`）
- `frame_find_parent(sys,body)`：配置 `parent` 优先，否则取"质量 ≥ 10×"的最近天体（`frame.c:76`）。
- `frame_data_init(fd,frame,sys,src_trails)`：预计算旋转基/中心当前位置/L 点缓存；失败返回 false（调用方回退 HCI）（`frame.c:257`）。
- `frame_apply`（当前时刻）、`frame_apply_trail`（内联、按 trail 索引，`frame.h:104`）、`frame_apply_time`（任意时刻，用于点火标记，`frame.c:385`）。
- `frame_name`：按 kind 生成 `ECI`/`ECEF`/`MEO`/`EML1` 等名（体名首字母），文本全部走 `T()`（`frame.c:436`）。
- `frame_center_body`、`frame_ship_speeds`（xCI 与 xCxF 速度，含解析旋转项，`frame.c:534`）。

**内部数据结构**：`Frame{kind,center_body,focus_body,primary1,primary2,lpoint}`；`FrameData{frame,valid,mu,x_frac,parent,rx/ry/rz,spin_omega,th0,center_cur,parent_cur,lcur_*,cache_src,cache_n,lpos/lx/ly/lz}`（`frame.h:38`）。

**所有权/生命周期**：`frame_data_init` malloc 的 L 点缓存（`lpos/lx/ly/lz`）由 `frame_data_free` 释放（`frame.c:331`）；`FrameData` 引用 `src_trails` 但不拥有。

**错误处理**：无法构建（如 ORBITAL 无 parent）返回 false，上层回退 HCI；体索引越界时各函数返回恒等变换/0；`body_spin_omega` 依次尝试重力模型 `spin` → 硬编码自转表 → 同步自转（`frame.c:29`）。

**耦合**：physics（System/body pos/vel、`system_find_parent`）、trail（按索引对齐）、lang（T()）、gravity model（pole/spin）。

**不变量/必须保留的行为**
- 物理与预测数据**永远**在 HCI；frame 只是投影前的坐标变换，绝不改世界状态。
- trail 变换按索引 k 取同一下标，要求所有 trail 共享同一时间网格与计数（`trail.h:31`–`trail.h:39`）。
- xCxF 的旋转角 `th = th0 + ω·t`，且 `th0` 在 frame_ship_speeds 中必须用与渲染相同的公式（`gf->w0 - gf->spin*gf->ref_epoch_s`，`frame.c:550`），否则 HUD 与画面不一致。
- L1–L3 用受限三体共线方程牛顿求解（cbrt 初值 + 32 次迭代 + 区间钳制，`frame.c:153`）；L4/L5 用等边三角形；`mu=m2/(m1+m2)`，x 轴指向另一主天体。
- 中心 trail 不覆盖某点时，退回该中心"当前位置"而不是原始 HCI 点（`frame.h:52`），否则 trail 会飞出视野。

**重实现注记**：L 点缓存 key 是 `(frame, src_trails 指针, cache_n)`（`frame.c:236`）——预测数组重建后指针变才会重算；若重实现复用数组内存会读到脏缓存。参考系树在 UI 层按 parent 关系构建，frame.c 只提供单帧数据。

## 9. apsides.c（461 行）— Ap/Pe 与 AN/DN 标记

**职责**：沿预测 trail 扫描"中心到船距离"的局部极值（Ap/Pe）与相对母天体赤道面的符号变化（AN/DN），用相邻三点抛物线拟合作亚步长精化；含"全局最近/最远接近"补充；结果单例缓存。

**关键 API**（`apsides.h:58`、`apsides.h:108`）：`apsides_get(sys,pred,ship,center)`、`nodes_get(sys,pred,ship,center)`——返回指向单例缓存的指针，键为 `(center, trail 数组指针, pred->id, win_start)`，下次不同键调用即失效（`apsides.c:435`、`apsides.c:417`）。

**内部数据结构**：`Apsides`（每类最多 64 个：pos/t/r/speed/src）、`OrbitNodes`（每类 64 个：pos/t/angle/vn/src）；单例 `g_cache`（`apsides.c` 文件级）。

**所有权/生命周期**：返回指针不得跨预测重建持有（`apsides.h:56` 明示）；无内部堆分配（除临时）。

**错误处理**：无 pred/无 ship/非法 center 返回 NULL；trail 太短（<3 点）不产生标记；能量 >= 0（双曲）不做 osculating 回退（`apsides.c:384`）。

**耦合**：physics（System、`system_body_mu`）、prediction（Trail 数组、win_start/win_end、perturbed/unperturbed）、orbit（invariant 提示）、trail（`trail_position_at`/`trail_interp`）。

**不变量/必须保留的行为**
- 只在显示窗口 `[win_start, win_end]` 内扫描（不把长预测缓存外的拱点漏进画面，`apsides.c:65`）。
- 极值门限 = `100·max(atol, rtol·r)`（`apsides.c:95`），沿用积分器容差，重实现不能改成固定阈值。
- 每类预留 2 个槽给全程最近/最远接近；规划路径（perturbed）先扫且限 6 个，保证不挤掉当前轨道（`apsides.c:84`、`apsides.c:450`）。
- Ap/Pe 的 `src` 记录来自 0=当前轨道/1=规划路径，投影时必须用对应数组。
- AN/DN 参考面 = **船所绕母天体**的赤道面（与体固联自转轴一致），太阳则用黄道（`apsides.h:61`）；节点由相邻两点符号变化线性插值。

**重实现注记**：`osculating_fallback`（`apsides.c:373`）在 trail 扫不到极值时用二体根数补一个 Pe/Ap，保证单调接近段也有标记；"最近/最远接近"就是该全局极值项，不是独立 API。

## 10. orbit.c（214 行）— 二体轨道根数

**职责**：相对状态 (r,v) + mu → 经典根数及导出量；反向由根数生成状态；任意真近点角的时间；Frenet T/N/B 三轴。

**关键 API**：`orbit_elements(r,v,mu,out)`（`orbit.c:17`）、`orbit_state_from_elements(...)`（`orbit.c:161`）、`orbit_time_to_anomaly(el,nu_target)`（`orbit.c:127`）、`frenet_basis(r,v,a,out[3])`（`orbit.c:190`）。

**内部数据结构**：`OrbitElements`（a/e/inc/raan/argp/u/nu/E/M/r_p/r_a/period/h/energy/v_mag/v_r/v_t/gamma/t_pe/t_ap，`orbit.h:27`）。

**错误处理**：退化输入置 `valid=false` 或按约定填 NaN/0：近圆 `e<1e-4` → argp/nu=NaN、用纬度幅角 `u`；赤道 → raan=0；e≥1 → a≤0、r_a=-1、period=0、E/M/t_pe/t_ap=NaN（`orbit.h:16`）。`orbit_state_from_elements` 对 mu≤0、a≤0、e≥1 返回 false。

**耦合**：challenge（`orbit_matches` 用根数判关卡）、apsides（回退）、main/UI（Orbit 面板）；纯函数、无全局状态。

**不变量/必须保留的行为**：参考面 = HCI 的 xy 平面、+z 极；角度弧度；正/逆向与奇异情形约定必须与调用方（挑战判定 `challenge.c:367` 用 `el.u`）一致。`ORBIT_E_NEAR_ZERO=1e-4` 是阈值契约。

**重实现注记**：挑战关卡的角度容差是**循环距离**（`challenge.c:374`），根数层不做归一化，重实现需在同一层保持弧度 [0,2π)。

## 11. trail.c（261 行）— 轨迹缓冲与抽稀

**职责**：带时间的点序列（p/t 平行数组）；有界（预测，cap 硬上限）与无界（船历史，按需增长）；Douglas-Peucker 曲率感知抽稀，保持多 body 索引对齐；时间二分查找、插值、裁剪。

**关键 API**（`trail.h:22`–`trail.h:55`）：`trail_init/push/append/ensure/clear/free`、`trail_thin_adaptive(trails,n,tau)`、`trail_lower_bound/upper_bound`、`trail_position_at`、`trail_trim_older_than`。

**内部数据结构**：`Trail{vec3 *p; double *t; int count,cap; bool unbounded}`。

**所有权/生命周期**：p/t 由 Trail 拥有；`unbounded` 的历史轨迹在保存时整条进入 `.hist`（渲染只用窗口）。

**错误处理**：OOM 时 `dp_simplify` 保留全部点（`trail.c:152`）；`trail_thin_adaptive` 分配失败直接放弃抽稀（不破坏数据）。

**耦合**：prediction/physics 写入；frame/apsides 读取；histenc/save 序列化。

**不变量/必须保留的行为**
- 时间网格严格递增（二分查找前提，`trail.h:45`）。
- 抽稀掩码是所有 body Douglas-Peucker 结果的**并集** + 首尾各 tail 点（`TRAIL_THIN_TAIL=4096`，`trail.c:137`、`trail.c:206`），因此索引 k 在所有数组里仍是同一 sim 时间。
- 最多 8 轮放大 tau（×4）逼近软目标 `cap-cap/4`；仍超 cap 则退化为隔点保留（`trail.c:202`、`trail.c:221`）。
- 无界历史只裁显示窗口以外（`trail_trim_older_than`），不能丢数据，否则存档历史变短。

**重实现注记**：抽稀必须整体作用于"数组组"而非单条 Trail，否则 frame/apsides 的索引对齐被破坏——这是最容易被忽略的契约。

## 12. camera.c（119 行）— 轨道相机与投影

**职责**：球面轨道相机（focus + yaw/pitch/dist，Z 向上），CPU 透视投影/反投影/屏幕半径；俯仰全 360° 环绕并归一化。

**关键 API**：`cam_eye`、`cam_basis`（right/up/forward，退化时换参考轴，`camera.c:13`）、`cam_project(w,&depth)`（depth≤1e-6 时返回 (-1e9,-1e9) 并标记在背后）、`cam_project_radius`、`cam_ray`（点击拾取）、`cam_orbit`（pitch 卷绕到 [-π,π]）、`cam_dolly`（clamp dist_min/max）、`cam_look`、`cam_fit`（按系统包围球取距离）。

**数据结构**：`Camera{fx,fy,fz,yaw,pitch,dist,fovy_deg,dist_min,dist_max,track_body,winw,winh}`。

**错误处理**：无失败路径；焦点跟随由 main 处理。

**耦合**：physics（cam_fit 用 body 位置）、vec3；被 render/HUD 使用。存档只存 yaw/pitch/dist/focus/track（save.c 相机段）。

**不变量/必须保留的行为**：focal = `(winh/2)/tan(fovy/2)`；屏幕 y 向下（`s.y = winh/2 - yv/zv*focal`）；投影必须与 `cam_ray` 严格互逆（点击拾取/拖拽依赖）。

**重实现注记**：纯 CPU 无矩阵，若换 GPU 矩阵管线需保持同样的深度符号与 y 翻转约定，否则所有 HUD 命中测试偏移。

## 13. challenge.c（570 行）— 战役

**职责**：解析 `campaign.json`；把关卡船放到指定中心的 Kepler 轨道；运行触发-动作状态机；评星；读写 `saves/progress.json`。

**关键 API**（`challenge.h:106`–`challenge.h:151`）：`challenge_load/free`、`challenge_launch`（删除已有船、按根数放置唯一船、重建 anchor）、`challenge_start`、`challenge_check`（每帧一次）、`challenge_stars`、`challenge_msg_text`/`modal_*`、`challenge_progress_load/save`、`challenge_resolve_text`（`"key:x"`→`T(x)`）。

**内部数据结构**：`ChallengeCampaign{unlock_sequential,n_levels,levels[32]}`、`ChallengeLevel`、`ChallengeTrigger`（6 个根数目标 + 动作数组 + 消息页字符串所有权）、`ChallengeState`（active/level/start_time/start_dv/editable/complete/failed/used_time/dv/stars/模态队列）。上限：32 关、16 触发、4 动作、8 页、16 条消息队列（`challenge.h:17`）。

**所有权/生命周期**：`msg_pages` 是 malloc 字符串，`challenge_free` 释放；`challenge_launch` realloc `sys->bodies`/anchor；`ChallengeState` 由调用方持有（main 的 `chstate`）。

**错误处理**：JSON 解析失败、缺 `levels`、坏根数、未知类型、无动作 → 加载失败（硬错误，`challenge.c:83`）；放置轨道与中心半径相交、中心不存在 → `challenge_launch` false（`challenge.c:289`）。

**耦合**：vfs/cJSON、orbit（放置与判定）、physics（ShipState、dv_used、radar_alt、`system_find_parent`）、lang（T()）、main（UI/锁关/进度持久化）。

**不变量/必须保留的行为**
- 触发 `once` 命中后置 `fired`，不再触发；`challenge_check` 在 complete/failed 后停止（`challenge.c:435`）。
- 根数判定的容差是**相对**的（`tol·|target|`，tol≤0 视为 1e-3；角度取循环最短差，`challenge.c:383`）。
- `complete` 时锁存 used_time/used_dv 并立即算星；`fail` 不再算星；`feedback` 动作由 UI 层弹 toast（`challenge.c:426`）。
- 评星：从最好档开始，time 与 dv 同时满足才得该档（`challenge.c:469`）。
- 进度按关卡 **id**（不是下标）匹配，值为十进制字符串（`challenge.c:527`）。
- `challenge_launch` 必须清空配置里的 `parent`（SOI 动态判定，否则 soi 触发永不命中，`challenge.c:318`）。

**重实现注记**：`unlock_sequential` 在 core 层只被解析，顺序解锁由 main 强制（`main.c:3278`）；`progress.json` 写非原子（`challenge.c:560`），崩溃可能留下半截文件（load 会失败并从零开始）。

## 14. lang.c（410 行）— i18n

**职责**：内置英文表（290 键，`lang.c:16`）+ 外部 `lang/<code>.lang` 覆盖；`T(key)` 查询，缺键/缺文件回退英文并返回 key 本身。

**关键 API**：`lang_load(path)`（失败只告警、保留英文）、`lang_code()`、`T(key)`。

**内部数据结构**：`g_keys[512][64]`、`g_texts[512][192]`、`g_code[16]`；内置 `en_us[]` 静态表。

**所有权/生命周期**：加载一次、之后只读（`lang.h:16` 明确无锁要求）；`lang_load` 可重复调用（清表重读）。

**错误处理**：文件打不开/无条目 → stderr + 保持内置英文；无冒号/空 key/空文本的行跳过；键/文本超长静默截断（`lang.c:373`）。

**耦合**：vfs（读文件）、全部 UI/模块（`T()`）、challenge（`key:` 前缀解析）、check_lang.py（构建期一致性校验）。

**不变量/必须保留的行为**
- 语言代码由文件名推出（`lang/<code>.lang`，`lang.c:390`）。
- `T()` 永不返回 NULL；未知键返回 key 字符串本身（缺失也不会崩）。
- 格式：每行 `key:message`，`#` 注释，行内空白修剪；分隔符是**第一个**冒号（文本可含冒号）。
- 上限 512 条、键 ≤63、文本 ≤191；超出静默截断——翻译文件必须遵守。
- 内置英文表与 `lang/en_us.lang` 的键集合必须一致（`tools/check_lang.py` 强制，`make test` 的一部分）。

**重实现注记**：文本按字节存储、不支持运行时换行/转义；`lbl_warp` 等含 `%s` 由调用方 `snprintf`，翻译必须保留占位符顺序。

## 15. hotkey.c（112 行）— 热键表

**职责**：18 个动作的默认键 + 次默认键、settings.json 键名、语言键名、键码显示名；不链接 SDL，仅常量表。

**关键 API**：`hk_default/hk_alt_default/hk_json_name/hk_lang_name/hk_key_name`。

**数据结构**：`k_def[HK_COUNT]{def,alt}`、`k_json[]`、`k_lang[]`、`k_names[]`（约 50 个特殊键）。

**错误处理**：越界返回 0/"?"；未知键码返回静态缓冲（"Key%d" 或可打印 ASCII）。

**耦合**：config（settings.json 读写）、main（事件匹配/设置界面）、SDL_Keycode 常量。

**不变量/必须保留的行为**：动作枚举顺序 = `k_json`/`k_lang`/`k_def` 数组顺序（新增动作必须同步三处）；次默认键仅在绑定仍是默认时才生效（`hotkey.h:9`）；`hk_key_name` 返回静态缓冲，调用方不得持有/重入。

**重实现注记**：settings.json 只存 SDL_Keycode 整数，跨 SDL 大版本/平台（scancode 与 keycode）不可移植——换平台需保留同样的 keycode 语义或做映射。

## 16. tools/ 数据生成流水线

| 脚本 | 消费 | 产出 | 是否入库 | 依赖/缺口 |
|---|---|---|---|---|
| `gen_bodies.py` | `config/planets.json`、`config/moons.json`、上游 `sol_initial_state_jd_2451545_000000000.proto.txt` | `config/bodies.json`（合并 + J2000 pos/vel） | 是 | proto 文**不在仓库**，默认路径 `~/ref/astronomy/...`（`gen_bodies.py:33`）；缺失即无法复现 |
| `gen_gravity_model.py` | KSP/RSS 风格 `sol_gravity_model.cfg`（未入库） | 原地重写 `planets.json`/`moons.json` 的 gm/pole/spin/`n_harm`/`harmonics` | 是（产物） | 上游 cfg 不在仓库；j/j2 归一化转换在脚本内 |
| `gen_scenario.py` | `data/de440s.bsp` + 卫星内核 + `jplephem` | `config/solar_system.json` + `bodies.json`（`--refit-moons` 时重写 `moons.json`） | 是 | `jplephem` pip 依赖、内核文件不入库 |
| `gen_initial_state.py` | 无（内置常数） | 旧式扁平 `bodies` 数组玩具场景 | 否（已 DEPRECATED，会覆盖真配置） | 仅参考 |
| `gen_spk_checkpoints.py` | `data/de440s.bsp` + `jplephem` | `src/core/spk_checks.inc`（13 组参考态，km、km/day） | 是 | 同上；改动需重跑否则 test_spk 校验值过时 |
| `check_lang.py` | `src/**/*.c`、`lang/en_us.lang`、`lang.c` 内置表 | 无（退出码） | 是 | 需 Python3；`make test` 调用 |
| `mkpak.c` / `mkpak.sh` | `config/`、`lang/`、`shaders/` | `res00.dat`（LZMA+XOR） | 否（.gitignore） | 需 liblzma；`make pack` |
| `mktex.sh` | `$TEXDIR`/`./assets`/`./textures`/`~/4096` 的 `*.dds` | `res01.dat`（仅 XOR） | 否 | 贴图源不在仓库（`assets/` 被忽略） |

**可复现性缺口**：两个上游数据文件（初始状态 proto、重力模型 cfg）与全部 SPK 内核、DDS 贴图都不在仓库；`jplephem` 只是 dev 依赖、未锁定版本；`res00/res01` 是构建产物。**结论**：`config/*.json` 可读取/校验，但从零重建需要外部数据源，`待验证` 上游文件的具体版本（proto 文件名只锁到 JD 2451545.0）。

## 17. 风险与可疑点（按优先级）

1. **`.hist` 号称逐位无损但实现是浮点差分**（`histenc.h:24` vs `histenc.c:59`、`histenc.c:107`）：绝对值大、增量小时解码 `t[i]=t[i-1]+dt` 会累积 ULP 误差；测试只用可精确表示的整数点且容差 1e-9（`test/test_save.c:108`）。若下游（预测轨迹对齐、逐帧一致性）对时间网格严格敏感，这是潜在缺陷，`待验证` 长会话（>1e6 点）是否会漂移。
2. **配置与存档键名分叉**：`fuel`/`mass` vs `fuel_kg`/`mass_now`（`config.c:293` vs `save.c:146`），以及存档不存 `has_state`、重力模型、`icfg.max_steps`——读回后 `max_steps` 回落到 2e6（`physics.c:65`），若配置里改过该值则**存档后行为静默改变**；重实现时须按文档分场景（配置/存档）选键，是否 bug `待验证`（可能刻意容忍）。
3. **README 与实现的 view 键不一致**：README:700 声称 `view` 含 "Lagrange primary pairs"，但 `config.c:490`–`config.c:508` 只解析 5 个键，L 点主天体由 parent 自动推导。文档需修正或实现需补齐。
4. **`save_probe` 全量解压**（`save.c:620`→`save.c:345`）：世界列表每项都解码整个 payload，世界/存档点多时启动明显变慢；格式没有轻量索引区。
5. **`save_rename` 跨文件非原子**（`save.c:739`）：写新档后 `remove(from)`，崩溃窗口内可能两份都不完整；`challenge_progress_save` 同样非原子（`challenge.c:560`）。
6. **大端 SPK 整文件翻转的内存代价**（`spk.c:163`）：COW 触页会复制整个内核；当前仅小文件（Ceres/Vesta）使用，但换内核集时可能 OOM/颠簸。
7. **`plat_list_dir` POSIX 不过滤目录**（`platform.c:161`）：与 Windows 分支语义不一致，`saves/` 扫描依赖后缀过滤兜底；重实现需统一。
8. **重载 save 后 `parent` 不校验**（`save.c:461` 只读字符串）：若配置改名/删除天体，frame 树与 SOI 判定会按名字匹配失败，行为可能静默退化。
9. **`config_load` 两套路径解析规则**（`config.c:84` 相对配置目录 vs `config.c:436` CWD 相对）：移动 exe/工作目录后内核找不到，诊断只在 `spk_open` 里打印。
10. **全局重力模型表 64 上限**（`config.c:20`）：第 65 个带谐波的天体静默失去模型（`gravity_model_register` 返回 NULL，`config.c:344` 有分支但没有告警）。
11. **`pack.c` 无写锁**（`pack.c:264`）：两个进程同时保存同一世界会互相覆盖；游戏假设单实例。
12. **`lang` 静默截断**（`lang.c:373`）：超长译文被截到 191 字节，可能截断 UTF-8 多字节序列 → 渲染乱码；`check_lang.py` 不检查长度。
