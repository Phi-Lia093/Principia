> 范围：第三方/系统依赖清单、平台差异、数据依赖（SPK/DDS/配置/存档）、测试套件地图与复现步骤；构建拓扑与工具链细节见 `docs/01-build-system.md`。
> 依据文件（行数）：`Makefile:1-232`、`Makefile.win:1-203`、`run_tests.bat:1-22`、`README.md:1-854`、`LICENSE:1-553`、`test/*.c`（8 个，共 3,345 行）、`src/core/{spk,config,physics,platform,pack,vfs}.c`、`src/render/{gl,gl_load,tex}.c`、`src/ui/ui.cpp:1-2558`、`third_party/*`（ImGui 1.91.8、cJSON 1.7.19、DejaVuSans 2.37）、`config/*.json`、`lang/*.lang`、`shaders/*`。
> 规模：10 个 SPK 内核（3.35 GiB）、33 个 DDS（253,065,592 B）、6 个 config JSON、2 个 lang 文件、6 个 shader；测试 = 8 个无 SDL 二进制 + 11 个游戏内 `--test-*` harness + 1 个 Python 静态检查。

# 02 · 依赖与测试

## 2.1 第三方/系统库存清单

项目自身许可是 **GPL-3.0**：`LICENSE:1-3` 为 "GNU GENERAL PUBLIC LICENSE Version 3, 29 June 2007"，全文 553 行；但 `src/`、`tools/` 里没有任何版权头/SPDX 标识，README 也未提许可证（已 grep 确认）——分发合规信息只在根 `LICENSE`。

| 库/资源 | 版本 | 来源 | 许可 | 更新/安全姿态 | 耦合面（谁包含/链接） |
|---|---|---|---|---|---|
| Dear ImGui（core） | 1.91.8（`imgui.h:1`、`imgui.h:31-32`，`IMGUI_VERSION_NUM=19180`） | vendored：`third_party/imgui/{imgui,imgui_draw,imgui_tables,imgui_widgets}.cpp` + `imgui_internal.h` + 3 个 `imstb_*` | MIT（`third_party/imgui/LICENSE.txt:1-3`，Copyright 2014-2025 Omar Cornut） | 无 pin/UPSTREAM 文件，只能从头文件读版本；升级=手工整包替换；仓内无 CVE 跟踪 | `src/ui/ui.cpp:22-25`；经 `IMGUI_OBJ` 只链入游戏（`Makefile:74-80`） |
| ImGui backend | 与 1.91.8 同期（无独立版本宏） | vendored：`backends/imgui_impl_sdl2.{h,cpp}`、`imgui_impl_sdlrenderer2.{h,cpp}` | MIT（同上） | backend 与 core 必须同版本（`IMGUI_CHECKVERSION` 只是运行期尺寸校验）；SDL_Renderer2 后端基于 SDL2 旧渲染 API | `src/ui/ui.cpp:24-25`；`Makefile:79-80` |
| cJSON | 1.7.19（`cJSON.h:82-84`：MAJOR 1/MINOR 7/PATCH 19） | vendored：`third_party/cJSON.{c,h}`（3,206+306 行） | MIT（版权与全文在 `cJSON.h:1-18`，Copyright 2009-2017 Dave Gamble and cJSON contributors） | 无 pin 文件；单独编译规则不带任何 `-I`（`Makefile:190-192`）；解析器处理**外部** JSON（存档/配置），是主要安全边界 | `src/core/config.c:12`、`challenge.c:8`、`save.c:8`、`test_save.c:12`；`CORE_OBJ` 内所有测试都链 |
| SDL2 | Linux 系统包；Windows 固定 2.32.10（`Makefile.win:6,28`） | 系统 `pkg-config sdl2` / MinGW devel 包 | zlib（上游；仓库不携带其许可证文本） | 不锁 Linux 版本；代码用到 `SDL_GL_GetDrawableSize`、`SDL_GL_GetProcAddress`、`SDL_CreateThread` 等；ImGui backend 在 `SDL_VERSION_ATLEAST(2,0,18)` 分支用 `preciseX/Y`（`imgui_impl_sdl2.cpp:358`），更老版本走退化分支 | `src/main/main.c:8`、`render/gl.h:4`、`render/gl_load.c:5`、`worker/predworker.h:4`、`ui/ui.h:4`、`ui/ui.cpp:18-19`、`core/hotkey.h:4` |
| SDL2_ttf | Linux 系统包；Windows 固定 2.24.0（`Makefile.win:7,29`） | 系统 `pkg-config SDL2_ttf` / MinGW devel 包 | zlib（上游） | 与 SDL2 版本弱耦合；字体渲染路径没有测试 | `src/main/main.c:9`、`render/render.h:4`、`render/gl.h:5` |
| OpenGL | 3.3 core（运行期要求） | 系统驱动（Mesa/NVIDIA/AMD） | 驱动自身 | 无软件回退；`main.c:2347-2368` 失败即退出；`make test` 的 harness 也要真 GL 3.3 | `src/render/gl.c:95-106`（`SDL_GL_CONTEXT_PROFILE_CORE` + 3.3 + depth24 + 4×MSAA 重试）、`render/gl.h`、`render/tex.h` |
| GL loader（Win 私有） | 项目内自写 | `src/render/gl_load.{h,c}`（99+93 行） | 随项目（GPL-3.0） | 仅 Windows：`opengl32.dll` 只有 GL 1.1，运行时加载 37 个 1.2+/3.x 入口（`gl_load.h:17-102`） | `render/gl.c:9`、`render/tex.c:7`、`render/gl_load.c`；Windows 链接 `gl_load.o` |
| liblzma / xz | Linux 系统 `-llzma`；Windows 从 xz 源码交叉构建静态库（`Makefile.win:9-12,53`） | 系统包 / `third_party/win/liblzma.a` | public domain（上游声明；仓库不携带文本） | Linux 不锁版本；Windows 需本地交叉编译，xz 版本未记录 | `src/core/pack.c:3`（PRAAR payload 压缩）；`mkpak` 链接（`Makefile:31,92`） |
| X11（Xlib） | Linux 系统 `-lX11`（`Makefile:110`） | 系统 | X11/MIT（上游） | 仅 Linux；Windows 侧相关代码被宏编译掉 | `src/main/main.c:11-12,2199-2201`（`XInitThreads`）、`src/ui/ui.cpp:33-38,805-848` |
| libm | glibc/libm | 系统 | LGPL/系统 | — | `-lm`（`Makefile:110,115` 等） |
| DejaVuSans.ttf | 2.37（TTF name 表内 "Version 2.37"），759,720 B | vendored：`third_party/fonts/DejaVuSans.ttf` | Bitstream Vera + DejaVu 变更置公有领域；**许可证文本只嵌在 TTF 内**（`DejaVuSans.ttf` name 表），仓库无独立 license 文件 | 无升级记录；Windows bundle 依赖此文件（`Makefile.win:186`），UI 面板字体列表首选它（`ui.cpp:230-239`） | `main.c:273-280`（HUD/字体探测）、`ui.cpp:230-239`、`Makefile.win:186` |
| Python 3 | 系统（仅测试） | 系统 | PSF | `tools/check_lang.py` 只用 `re/sys/pathlib`，无第三方包（`check_lang.py:17-19`） | `Makefile:216`（`make test` 最后一步） |

## 2.2 平台/系统依赖矩阵

| 能力 | Linux | Windows（交叉/原生） | 证据 |
|---|---|---|---|
| SDL2 / SDL2_ttf | 系统包，pkg-config 发现 | MinGW devel 包 + 运行时 DLL，`-isystem`/`-L` 手写路径 | `Makefile:28-29`、`Makefile.win:48-52` |
| OpenGL 3.3 core | `libGL` + `gl.pc`；`GL_GLEXT_PROTOTYPES` 直接链接 1.2+/3.x 符号 | `opengl32.dll` 只有 GL 1.1 → 不定义 `GL_GLEXT_PROTOTYPES`，用 `gl_load.c` 运行时加载 | `Makefile:25,30`、`Makefile.win:41-43`、`gl_load.h:6-15` |
| UI 线程模型 | 6 个无边框/置顶/透明面板窗口在**主线程创建**、UI 线程渲染；`XInitThreads()` 串行化 Xlib | 同一套面板窗口与 `SDL_CreateThread`（**未**被宏编译掉）；差异仅：无 ARGB 透明、无 `_NET_WM_STATE_ABOVE` 重写、字体回退到 `C:\Windows\Fonts` | `ui.cpp:2231-2289`、`main.c:2199-2201`、`ui.cpp:132-168,805-848,236-239` |
| 文件映射 | `mmap(MAP_PRIVATE)` + `open(O_RDWR)`（大端 SPK 需就地换序） | `CreateFileMappingA(PAGE_WRITECOPY)` + `MapViewOfFile(FILE_MAP_COPY)` | `platform.c:83-120`、`spk.c:42,156-173` |
| 进程重启 | `execl(argv0, argv0, "--load", path)`（替换进程） | `_spawnl(_P_NOWAIT, exe, exe, "--load", path)` + `_exit(0)`（父进程退出） | `platform.c:62-81` |
| 临时目录 | `/dev/shm/`（PRAAR payload 缓存；>4 MiB 才启用） | `%TEMP%`（缓存同样写入并 mmap 读取） | `platform.c:201-209`、`pack.c:355-442` |
| 存档/世界列表 | `opendir/readdir`，`saves/<id>.pwz` | `_findfirst/_findnext`，同一路径规则 | `platform.c:140-170`、`main.c:1804-1832` |
| 只读数据 | 不支持：`spk_open` 以可写方式映射全部内核（`O_RDWR`），只读安装目录会失败 | 同样用 `PAGE_WRITECOPY`，也需可写打开 | `spk.c:42`、`platform.c:105` |
| 线程 | SDL 线程：`predworker`（预测 worker）、`ui`（面板）、优化任务 | 同（`SDL_CreateThread` 在 `main.c:1971`、`predworker.c:140`、`ui.cpp:2289`） | `predworker.c:140`、`ui.cpp:2289` |
| 字体 | 首选捆绑 `third_party/fonts/DejaVuSans.ttf`，再系统 DejaVu/Ubuntu/Liberation | 捆绑字体 + `C:\Windows\Fonts\segoeui.ttf`/`arial.ttf` 回退 | `main.c:273-280`、`ui.cpp:230-239` |
| 平台相关代码位置 | 并非只有 `platform.c`：X11 在 `main.c`/`ui.cpp`，GL loader 在 `render/gl_load.*`，字体路径在 `main.c`/`ui.cpp` | — | 与 `README.md:74-81`"confined to one place"的说法不符 |

全部平台条件编译点（grep 统计，共 11 个位置，含构建侧 1 处）：

| 位置 | 宏 | 内容 |
|---|---|---|
| `src/core/platform.c:1-209` | `_WIN32`/`!_WIN32` | POSIX 与 Win32 两套实现（文件/目录/进程/映射/临时目录） |
| `src/main/main.c:11-12` | `__unix__ && !_WIN32` | `#include <X11/Xlib.h>` |
| `src/main/main.c:281` | `_WIN32` | 字体回退路径（`C:\Windows\Fonts\...`） |
| `src/main/main.c:2199-2201` | `__unix__ && !_WIN32` | `XInitThreads()` |
| `src/render/gl_load.h:17-108` | `_WIN32` | Windows 函数指针宏；非 Windows 为空内联 `gl_load()` |
| `src/render/gl_load.c:3-100` | `_WIN32` | 运行时 GL 入口加载实现（非 Windows 编译成空文件） |
| `src/ui/ui.cpp:33-38` | `SDL_VIDEO_DRIVER_X11 && __unix__` | Xlib/XUtil 头 |
| `src/ui/ui.cpp:132-168` | 同上 | ARGB visual 透明（`SDL_HINT_VIDEO_X11_WINDOW_VISUALID`，失败自动退化为不透明） |
| `src/ui/ui.cpp:236-239` | `_WIN32` | ImGui 字体回退（`segoeui.ttf`/`arial.ttf`） |
| `src/ui/ui.cpp:805-848` | `SDL_VIDEO_DRIVER_X11 && __unix__` | `_NET_WM_STATE_ABOVE` 直写以保持面板置顶 |
| `Makefile` vs `Makefile.win` | 构建侧 | `-DGL_GLEXT_PROTOTYPES`、`-lX11`/`-lole32`、`-DSDL_MAIN_HANDLED`、`-mwindows` 的差异 |

## 2.3 数据依赖

**静态配置（打包进 `res00.dat`，缺失时回退松散文件）**（`tools/mkpak.sh:16-30`）：

| 文件 | 大小（B） | 作用 | 必需性 |
|---|---|---|---|
| `config/static.json` | 534 | 窗口/相机/轨迹上限/UI 默认/debug，`default_config` 指 `config/solar_system.json` | 可选：缺失时用内建默认（`settings_default` 已内置 `default_config="config/solar_system.json"`，`config.c:149-150`） |
| `config/solar_system.json` | 1,408 | 场景：G、epoch_jd、`ephemeris_file`、`kernels[]`、integrator/view/input、ship | 启动必需 |
| `config/bodies.json` | 64,956 | 33 个天体的合并列表：类型/parent/naif_id/质量/半径/颜色/大气/球谐/**J2000 初态** | 启动必需；**SPK 缺失时的积分回退靠它** |
| `config/planets.json` | 57,662 | 行星通用数据母本 | 生成 `bodies.json` 用；运行时若 `bodies.json` 已存在仅作兼容 |
| `config/moons.json` | 16,031 | 卫星/小行星母本 | 同上 |
| `config/campaign.json` | 4,690 | 战役关卡/星级/触发器 | 可选（缺失则 Campaign 菜单禁用，`main.c:2380-2396`） |
| `config/settings.json` | 运行期生成 | 外部 cwd 设置：语言 + 热键绑定 | 首次启动自动写（`main.c:2312-2319`）；`/settings.json` 被 gitignore |
| `lang/en_us.lang`、`lang/ru_ru.lang` | 9,348、7,942 | `key:message` 文本表；英语另有 `src/core/lang.c` 内建表兜底 | 可选：缺失回退内建英文（`lang.c` 内建表） |
| `shaders/*.vs/.fs` | 7,781（6 个） | GLSL 3.3 core 着色器：`color`/`sphere`/`tex` | **GL 初始化必需**（读不到则 shader 链接失败，`gl.c:77-89,132-135`） |

**SPK 星历内核**：由 `config/solar_system.json:5-16` 的 `kernels[]` 引用，路径是 cwd 相对的 `data/...`。所有内核都是 DAF/SPK，可 mmap，读取器支持 type 2/3 段、多段（按时间覆盖选段）、BIG-IEEE 文件（`src/core/spk.c:9-19,38-175`）。下表大小为本机实测，覆盖区间取自各文件 DAF 注释区（非源码行）：

| 内核 | 大小（B） | 覆盖（文件注释） | 提供天体（NAIF） | 来源/备注 |
|---|---|---|---|---|
| `data/de440s.bsp` | 32,726,016 | 1849-12-26 → 2150-01-22（"26-DEC-1849 / 22-JAN-2150"，DE440 integrated 25 June 2020） | Sun 10、Mercury 199、Venus 299、Earth 399、Moon 301、Mars 4、Jupiter 5、Saturn 6、Uranus 7、Neptune 8、Pluto 9 | JPL DE440s；README 给出下载 URL（`README.md:811-813`）并称 public domain |
| `data/mar099s.bsp` | 67,594,240 | SPKMERGE 2025-06-02；日志段 END_TIME 2049-12-31（部分段更短） | Phobos 401、Deimos 402 | JPL NAIF 卫星内核（SPKMERGE 生成）；仓库无 URL |
| `data/mar099.bsp` | 1,227,574,272 | SPKMERGE 2025-06-02；日志段 END_TIME 2600 | 同上 | **1.2 GB 的内核只作为 `mar099s` 覆盖不到时的后备**（列表顺序见 `solar_system.json:5-16`） |
| `data/jup365.bsp` | 1,136,581,632 | 1600-01-09 → 2200-01-09（Timespan 1997-01-16 → 2200-01-14 的分段） | Io 501、Europa 502、Ganymede 503、Callisto 504 | SPKMERGE 2021-03-14 |
| `data/sat441.bsp` | 661,592,064 | 段 END_TIME 2250-01-05 | Mimas 601、Enceladus 602、Tethys 603、Dione 604、Rhea 605、Titan 606、Iapetus 608 | SPKMERGE 2022-01-29 |
| `data/nep097.bsp` | 105,262,080 | 段 END_TIME 2399-12-30 | Triton 801 | SPKMERGE 2022-04-10 |
| `data/ura111l.bsp` | 230,649,856 | 段 END_TIME 2399-12-30 | Miranda 705、Ariel 701、Umbriel 702、Titania 703、Oberon 704 | SPKMERGE 2022-04-10 |
| `data/plu060.bsp` | 135,207,936 | 段 END_TIME 2199-12-29 | Charon 901 | SPKMERGE 2024-04-03 |
| `data/ceres_1900_2100.bsp` | 1,149,952 | 1900-01-01 → 2100-01-01 CT | Ceres 2000001 | Horizons SMB_SPK，2006 生成；文件内 Caltech 版权 + "informal file release…not for Category A" 限制 |
| `data/vesta_1900_2100.bsp` | 1,149,952 | 1900-01-01 → 2100-01-01 CT | Vesta 2000004 | 同上 |

合计 **3,599,488,000 B ≈ 3.35 GiB**。所有 `data/*` 被 `.gitignore:17` 排除（`git ls-files data` 为空），仓库没有任何校验和/下载清单；除 de440s 外的 9 个内核的获取地址**未在仓库中记录（待验证）**。`spk_open` 以可写模式映射（`spk.c:42` → `platform.c:105`），只读数据目录会直接失败；BIG-IEEE 的 Ceres/Vesta 会在 COW 映射上整文件换序（`spk.c:156-173`）。

**DDS 纹理**（`assets/` → `res01.dat`）：33 个文件、253,065,592 B；32 张 `*Color.dds`（分辨率/格式按 README 为 4096×2048、DXT1/DXT5 带完整 mip 链，`README.md:631-640`）+ 4,240 B 的 `SaturnRing.dds`；单文件大小 1,398,248 / 2,796,368 / 5,592,552 / 11,184,976 B 四档。`assets/` 被 `.gitignore:25` 排除且**没有来源/许可说明或获取途径**（待验证）。缺 `res01.dat` 可启动，只是天体用配置纯色；`make texpack` 是唯一生成途径，`make test` 不构建它。

**存档**：`saves/<id>.pwz`（每个世界一个 PRAAR archive，内含 `latest` 等 savepoint 的 state/history 条目，`pack.h:55-61`）；战役进度 `saves/progress.json`；外部 `settings.json`。均被 gitignore。

**SPK 缺失/越界语义**（决定"哪些数据是硬需求"）：

- 内核打开失败只告警并跳过，`spkset_open` 返回已打开数量，0 个内核也不算致命（`src/core/spk.c:306-322`、`spk.h:58-64`；`physics.c:753-756`）。
- 加载与每次 warp/预测前，`demote_uncovered()` 查询每个 ephemeris 天体在目标 TDB 时刻是否有内核状态；查不到就把 `def.ephemeris` 置 false，改用 `bodies.json` 里的 J2000 初态做数值积分，并**每体只告警一次**（`physics.c:699-726,1645-1647,2086-2089`）。
- 因而"缺内核仍能启动"，但 `test_real` 直接断言 11 个行星 + 22 个卫星的内核查询与 NAIF 值（`test_real.c:114-155`），缺任何一个内核都会失败。
- 内核正确性用 `spk_checks.inc` 的 13 个检查点校验（由 `tools/gen_spk_checkpoints.py` 用 jplephem 从 de440s 生成，`spk_checks.inc:1-4`、`README.md:841-842`），但仓库没有内核字节的校验和，无法确认某个下载源与检查点完全匹配。

**启动 vs 测试所需**：

| 场景 | 必需 | 可选/缺失后果 |
|---|---|---|
| 游戏启动（dev） | `res00.dat` **或** 松散 `config/`+`lang/`+`shaders/`；可写 cwd（写 `settings.json`、`saves/`） | 缺 `data/*.bsp` → 天体降级为数值积分并告警（`physics.c:699-726`），可玩但慢；缺 `res01.dat` → 纯色天体 |
| 游戏启动（release） | `res00.dat`（release 无 `--config`，默认路径来自 `config/static.json` 的 `default_config`，`main.c:2328`）或同样布局的松散文件 | 内核/纹理同 dev；无 CLI/env 覆盖手段 |
| `make test` | cwd=仓库根；`config/` 松散文件（测试二进制不挂 VFS，`config.c:112-121`）；`/tmp` 可写；SPK 内核数据；GL 3.3（游戏 harness）；Python 3 | `res00.dat` 由 `pack` 自动生成；`res01.dat` 若存在会被解码约 241 MiB 到 `/dev/shm`；`saves/` 由 Makefile 创建 |

## 2.4 测试套件地图

`make test` 的顺序是：8 个测试二进制 → 11 个游戏 harness → `check_lang.py`；任一失败即中止（无 `-k`、无 `continue`，`Makefile:195-216`）。测试二进制**不链接 SDL**（`core/` 无 SDL 调用，已 grep 确认），游戏 harness 则要求真 GL 3.3。

`make test` 逐条（共 21 条 recipe 行，`Makefile:196-216`）：

| # | 命令 |
|---|---|
| 1–8 | `build/tests/test_{physics,apsides,spk,real,orbit,save,challenge,hotkey}`（按此顺序） |
| 9 | `mkdir -p saves` |
| 10 | `SDL_VIDEODRIVER=offscreen build/principia --test-flow` |
| 11 | `SDL_VIDEODRIVER=offscreen build/principia --test-fire-save` |
| 12 | `SDL_VIDEODRIVER=offscreen build/principia --load /tmp/principia_fire_test.pwz@test --test-fire` |
| 13 | `SDL_VIDEODRIVER=offscreen build/principia --load /tmp/principia_fire_test.pwz@test --test-drag` |
| 14 | `SDL_VIDEODRIVER=offscreen build/principia --test-drag` |
| 15 | `SDL_VIDEODRIVER=offscreen build/principia --test-reentry` |
| 16 | `SDL_VIDEODRIVER=offscreen build/principia --test-plan` |
| 17 | `SDL_VIDEODRIVER=offscreen build/principia --test-death` |
| 18 | `SDL_VIDEODRIVER=offscreen build/principia --test-rcs` |
| 19 | `SDL_VIDEODRIVER=offscreen build/principia --test-autoburn` |
| 20 | `SDL_VIDEODRIVER=offscreen build/principia --test-campaign` |
| 21 | `python3 tools/check_lang.py` |

| 测试二进制 | 链接对象 | 验证内容 | 需要 SDL/显示 | 需要数据 | 写盘 | 成本 |
|---|---|---|---|---|---|---|
| `test_physics`（1,472 行） | `CORE_OBJ`(19) | RCS 局部轨道系推力/多轴/取消（`:92-200`）；姿态方向与 180° 翻转（`:210-327`）；帧内速度（`:333-379`）；J2 球谐与 RAAN 进动（`:386-475`）；有限/手动/无限燃烧与预测不污染实时状态（`:476-623`）；大气阻力/加热/烧毁/撞地（`:627-760`）；多节点计划（`:766-849`）；优化器（`:856-911`）；轨迹抽稀（`:916-963`）；地面截断（`:969-1034`）；2 体 1 年能量守恒（`:1084-1109`）；混合模式 1 年积分（`:1115-1124`）；脉冲机动（`:1126-1153`）；参考系/HCI/ECI/ORB/ECEF/Lagrange/时间到近点（`:1155-1456`） | 否 | `config/solar_system.json` + 全部 10 内核（缺则降级、极慢） | 否 | 重（含 2×1 年积分；自带计时 printf `:1115-1120`） |
| `test_apsides`（408 行） | 裁剪 8 | 相位锁定的 Ap/Pe 探测（`:33-93`）；圆轨道回退（`:98-163`）；AN/DN 节点（`:165-244`）；LEO 相对母体赤道节点（`:246-308`）；5 天预测的 Ap/Pe 半径/速度/时间/缓存（`:310-408`） | 否 | 否（全合成系统） | 否 | 中 |
| `test_spk`（84 行） | 裁剪 2 | DE440s 加载、Sun/Earth/Moon 存在、未知 NAIF 拒绝、13 个 `spk_checks.inc` 检查点（位置/速度相对误差 1e-9）、越界时间拒绝、Chebyshev 记录边界连续性（`:16-84`、`spk_checks.inc:1-21`） | 否 | **`data/de440s.bsp` 必需** | 否 | 轻 |
| `test_real`（440 行） | `CORE_OBJ` | 33 天体配置、11 行星+22 卫星的 NAIF 与父体层级、J2000 时刻 live 状态与内核一致（<1 m）、共享时间网格、8/30 天缓存语义、fire 重算、轨迹辅助、2 天 warp 后仍与内核一致、手动燃烧预测是 coast、缺内核时的 11 ephemeris/22 降级（`:58-440`） | 否 | **`config/solar_system.json` + 全部 10 内核必需** | 否 | 重 |
| `test_orbit`（153 行） | 裁剪 1 | 圆赤道/倾斜圆/椭圆近远点/双曲/退化输入的经典轨道根数（`:36-139`） | 否 | 否 | 否 | 轻 |
| `test_save`（367 行） | `CORE_OBJ` | 2 天 warp + 计划节点后保存/加载：天体 pos/vel/mass、sim_time、epoch、dv_used、skin_temp、相机/参考系/预测指数、飞行计划、5000 点历史精确往返、继续 warp 与"无存档孪生"确定性一致、篡改 payload 被 CRC 拒绝、未知 JSON 键前向兼容、40 节点计划超旧 16 上限（`:51-366`） | 否 | `config/` + 内核（配置含 ephemeris 时打开） | `/tmp/principia_test_save.pwz`、`/tmp/principia_big_plan.pwz` | 中重 |
| `test_challenge`（339 行） | `CORE_OBJ` | `orbit_state_from_elements` 往返（`:41-64`）；SOI 触发器（`:99-130`）；`challenge_launch` 轨道放置（`:134-192`）；轨道根数触发器 5% 容差（`:195-230`）；存档携带战役上下文（`:235-273`）；dv 触发/星级/进度持久化（`:276-324`） | 否 | `config/` 必需；内核缺失会降级（部分断言可能失准） | `/tmp/ch_save.pwz`、`/tmp/ch_progress.json` | 中 |
| `test_hotkey`（82 行） | `CORE_OBJ` | 每个动作有默认键、越界守卫、键名格式、次默认键契约、`settings.json` 绑定往返、JSON 字段名稳定（`:26-81`） | 否 | 否（`Settings` 默认值） | `/tmp/principia_hotkey_test.json` | 轻 |

游戏内 harness（由 `SDL_VIDEODRIVER=offscreen` 驱动，`Makefile:205-215`；全部在 `PRINCIPIA_DEV` 下，release 不可用）：

| harness | 脚本/动作 | 判定 | 额外前置 |
|---|---|---|---|
| `--test-flow` | 菜单→Sandbox→新建世界→LAUNCH→暂停→标题→Load World→选存档 | 最终 `MODE_LOAD` 且 `saves/` 里至少 1 个世界（`main.c:1730-1739`） | saves/、可写 cwd |
| `--test-fire-save` | 新建世界 + 插入一个节点，写 `/tmp/principia_fire_test.pwz` | 写档成功（`main.c:2883-2903`） | `/tmp` |
| `--load /tmp/...@test --test-fire` | 载入上一步存档，模拟 UI 把节点 +50 m/s | 节点值变化且 fire 预测重解析（`main.c:1681-1703`） | 上一步的 `/tmp` 文件 |
| `--load /tmp/...@test --test-drag` / `--test-drag` | 载入或新建后右键拖拽 | 相机 yaw/pitch 改变（`main.c:1704-1712`） | `/tmp`（带 load 时） |
| `--test-reentry` | 两次"新建世界→LAUNCH→暂停→标题"循环 | 第二次会话干净（1 ship、无幽灵节点）且节点编辑仍移动 fire 线（`main.c:1657-1680`） | — |
| `--test-plan` | 插节点→首帧 fire→再编辑；另测缓存脉冲过期、巨大 dv、第二次 fire、UI 视图 | `TEST-PLAN` 系列判定（`main.c:4593-4730`） | — |
| `--test-death` | LAUNCH→F5→x1000 warp 再入→死亡覆盖层→Exit | 死亡触发 + 回标题 + latest 存档存在（`main.c:1713-1729`） | saves/ |
| `--test-rcs` | 在冻结 warp 下按住 W | 模拟时间推进、RCS dv 记录、速度方向（`main.c:4308`） | — |
| `--test-autoburn` | 插节点→AUTO BURN→等待执行→检查第二节点不漂移 | burn 发生、x10 warp、无 phantom 节点（`main.c:4449-4557`） | — |
| `--test-campaign` | 菜单→Campaign→level 0→LAUNCH | level 0 完成并记星（`main.c:4318-4345`） | `config/campaign.json` |
| `check_lang.py` | 扫描 `src/**/*.c|cpp` 的 `T("key")`，与 `lang/en_us.lang` 和内建英文表比对 | 三方键集合一致；非英文语言缺键仅警告（`check_lang.py:1-16,51-80`） | Python 3 |

## 2.5 覆盖缺口、脆弱点与集成/单元划分

**真正缺测试的子系统**：`src/render/{gl,render,tex}.c`（1,402+818+228 行）没有断言测试，只在 harness 启动时被间接执行；`src/ui/ui.cpp`（2,558 行）没有任何 UI 断言，harness 只经由 `ui_poll`/模式判断间接触达；`src/main/main.c`（6,452 行）的游戏循环只靠 11 个 e2e harness，没有单元测试；`src/worker/predworker.c` 的线程/取消/缓存交接没有测试（`prediction.c` 本身被同步测试）；`src/core/vfs.c` 的挂载/`/dev/shm` 缓存路径没有测试（`pack.c` 仅通过存档读写与损坏检测间接覆盖）；`src/core/lang.c` 的查找/回退没有单元测试（只有 `check_lang.py` 的静态键一致性）；`src/core/camera.c`、`src/core/platform.c` 无测试；`histenc.c` 经存档历史间接覆盖。覆盖较好的：physics/prediction/orbit/apsides/save/challenge/hotkey/spk。

子系统 × 覆盖方式矩阵：

| 子系统 | 单元 | 集成 | e2e | 结论 |
|---|---|---|---|---|
| `core/physics.c`（2,300 行） | 强 | 强 | 间接 | 覆盖最好 |
| `core/prediction.c`（851 行） | 强 | 强 | 间接 | 覆盖好；worker 线程除外 |
| `core/{orbit,apsides,challenge,hotkey,planopt,trail,frame}.c` | 强 | 中 | 间接 | 覆盖好 |
| `core/{save,histenc,pack,config}.c` | 中 | 强 | 间接 | 存档读写/损坏/前向兼容有覆盖 |
| `core/spk.c` | 强（检查点） | 强 | — | 依赖 de440s 精确字节 |
| `core/{vfs,lang,platform,camera}.c` | 无 | 弱/无 | 间接 | **缺口** |
| `render/{gl,render,tex}.c` | 无 | 无 | 仅执行 | **缺口**（无像素/状态断言） |
| `ui/ui.cpp` | 无 | 无 | 弱 | **缺口**（面板线程不被断言） |
| `worker/predworker.c` | 无 | 无 | 间接 | **缺口**（线程生命周期） |
| `main/main.c` 主循环 | 无 | 无 | 强（11 harness） | 仅 e2e |

**单元 vs 集成/e2e**：

| 类型 | 测试 |
|---|---|
| 纯单元（合成对象、无 I/O） | `test_orbit`、`test_hotkey`、`test_apsides` 前 4 组、`test_physics` 的 RCS/姿态/J2/大气/抽稀/截断/帧内速度 |
| 组件级（真实模型 + 少量文件） | `test_spk`（单内核）、`test_physics` 的主体、`test_apsides` 的缓存节点 |
| 集成（加载真实 config/内核） | `test_physics` 的 1 年混合积分、`test_real`、`test_save`、`test_challenge` |
| e2e（真实 SDL/GL 主循环 + 注入事件） | 全部 11 个 `--test-*` |

**脆弱/环境相关点**：

1. `make test` 的 e2e 需要真 GL 3.3：`main.c:2347-2368` 无条件创建 GL 3.3 core 上下文、编译 3 个 shader；`SDL_VIDEODRIVER=offscreen` 能否提供 GL 依赖 SDL 版本/后端（offscreen 驱动 + EGL/Mesa，具体最低版本待验证）。无 GPU、容器无 EGL、纯软件 GL 缺 3.3 时会在第一个 harness 失败。
2. `/tmp` 硬编码：`test_save.c:96,343`、`test_hotkey.c:61`、`test_challenge.c:255,260,317,319`，以及 `main.c:2896`/`Makefile:207-208`。原生 Windows 上 `/tmp/...` 落到当前盘根 `\tmp`（通常不存在），`pack_write` 的 `fopen` 失败 → 这些测试/`--test-fire` 链大概率失败（**未实测，待验证**）；`run_tests.bat` 不跑游戏 harness，但会跑 `test_save`/`test_hotkey`/`test_challenge`。
3. 内核数据强依赖：`test_real` 断言 11+22 个天体的 NAIF/内核查询，缺任一内核或数据版本不符都会失败；`test_spk` 的 1e-9 相对容差绑定 `data/de440s.bsp` 的精确版本。
4. 状态未清理：`make test` 不删 `saves/`、`settings.json`、`/tmp` 残留；`--test-flow` 的"saves≥1"可能被历史存档"救活"；`--test-fire` 链依赖上一步写的 `/tmp/principia_fire_test.pwz`；重复运行与干净环境结果可能不同。
5. 帧计数式时序：`--test-fire` 需要编辑后 >20 帧（`main.c:2949-2950`）、reentry 需要 >30 帧（`:2951-2953`）、autoburn/death 有 warp 等待轮次；软件 GL 很慢时会拖长但不应失败，而事件队列丢事件（`:2960-2967` 已对 offscreen 丢 mouse-up 做容差）是已知风险。
6. `test_physics` 的 1 年积分在 CI 级别可能耗时数十秒到数分钟（源码自带 `clock()` 计时打印，`:1115-1120`）；具体耗时**未在本机实测（无工具链，待验证）**。
7. `make test` 若存在 `res01.dat`，游戏 harness 会解码 241 MiB payload 并写 `/dev/shm` 缓存（`pack.c:355-442`，阈值 4 MiB）；`/dev/shm` 很小（容器默认 64 MiB）时缓存失败会回退为每次重解码，只影响速度。
8. `settings.json` 持久化：测试读 cwd 的外部设置，用户改过语言/热键/UI 开关后可能影响 harness 的 UI 路由与帧数（首跑会生成该文件，`main.c:2312-2319`）。

## 2.6 复现命令

本机（`D:\Principia`，Windows）当前只有 git：实测 `git` 可用，`gcc/g++/make/pkg-config/python/sh/x86_64-w64-mingw32-gcc` 全部 **MISSING**（`curl` 存在、`tar` 为 Windows 自带），因此不能直接构建/测试；需要先装工具链。

**A. Linux / WSL2（推荐，README 主路径）**

```sh
sudo apt install build-essential pkg-config python3 \
     libsdl2-dev libsdl2-ttf-dev libgl-dev liblzma-dev libx11-dev
# README:15 只列了后三个 SDL/GL 包；-llzma(Makefile:31) 与 -lX11(Makefile:110) 需要上面两项
git clone <repo> && cd Principia
# 数据：data/de440s.bsp 从 README:812-813 的 URL 获取；其余 9 个内核来源未记录（待验证）
make -j"$(nproc)"          # 产物 build/principia + build/tests/*
make pack                  # 可选：生成 res00.dat（config+lang+shaders，LZMA+XOR）
make texpack               # 可选：assets/ 存在时生成 res01.dat（XOR-only，约 241 MiB）
make test                  # 需 /tmp、GL 3.3、data 内核、python3；会生成 res00.dat/saves/settings.json
```

`make test` 的逐条命令即 `Makefile:196-216`：8 个 `build/tests/test_*`，然后 11 个 `SDL_VIDEODRIVER=offscreen build/principia --test-*`（含 `/tmp/principia_fire_test.pwz` 链），最后 `python3 tools/check_lang.py`。

成功标志（用于快速判断失败点）：

| 层 | 正常输出 |
|---|---|
| 8 个测试二进制 | 各自末行 `ALL TESTS PASSED` / `test_real: ALL PASSED` / `orbit: all checks passed` / `apsides: all checks passed` / `TEST-HOTKEY PASS` / `test_spk: ALL PASSED`（`test_physics.c:1470`、`test_real.c:437`、`test_orbit.c:151`、`test_apsides.c:403`、`test_hotkey.c:78`、`test_spk.c:81`、`test_save.c:365`、`test_challenge.c:337`） |
| 游戏 harness | stderr 出现 `TEST-<NAME> PASS (...)`（`main.c:1672,1698,1708,1723,1736,4308,4336,4449,4593,4729`）；非 0 退出即失败 |
| 语言检查 | `check_lang: OK`（`check_lang.py:79`） |
| `make` 本身 | 任一 recipe 非 0 即中止，因此最后一条 `check_lang: OK` 出现才算整条 `make test` 通过 |

**B. Windows 交叉构建（在 Linux 上）**

```sh
sudo apt install gcc-mingw-w64-x86-64 g++-mingw-w64-x86-64
cd third_party/win
curl -L -O https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-devel-2.32.10-mingw.tar.gz
curl -L -O https://github.com/libsdl-org/SDL_ttf/releases/download/release-2.24.0/SDL2_ttf-devel-2.24.0-mingw.tar.gz
tar xzf SDL2-devel-2.32.10-mingw.tar.gz && tar xzf SDL2_ttf-devel-2.24.0-mingw.tar.gz
# liblzma：xz 源码 ./configure --host=x86_64-w64-mingw32 --enable-static --disable-shared
#           make && cp src/liblzma/.libs/liblzma.a ../liblzma.a && cp -r src/liblzma/api/lzma* ../include/
cd ../..
make -f Makefile.win -j"$(nproc)"     # build/win/principia.exe + build/win/tests/*.exe
make pack && make texpack             # dist 需要的 res00/res01 只能在 Linux 生成
make -f Makefile.win dist             # dist/win/（exe+DLL+字体+文档+res*.dat，不含 data/*.bsp）
```

拷贝到 Windows 后从仓库根运行 `run_tests.bat`（只跑 8 个 `.exe`，需要 `config/`、`data/` 在 cwd 下；`/tmp` 见 §2.5）。

**C. Windows 原生（MSYS2 UCRT64，未经仓库脚本验证）**

```sh
pacman -S --needed git make mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-pkgconf \
       mingw-w64-ucrt-x86_64-SDL2 mingw-w64-ucrt-x86_64-SDL2_ttf mingw-w64-ucrt-x86_64-xz
# 在仓库根用 MSYS2 shell 覆盖 Makefile.win 的硬编码路径（示例，待验证）：
make -f Makefile.win CC=gcc CXX=g++ LZMA=-llzma \
  SDL_CFLAGS="-isystem /ucrt64/include/SDL2 -isystem /ucrt64/include" \
  SDL_LIBS="-lmingw32 -lSDL2main -lSDL2 -lSDL2_ttf -lopengl32 -lole32"
```

原生路径缺 `build/win` 的环境变量适配与 `/tmp` 处理；`dist` 目标里的 `$(CROSS)-strip` 在原生工具链下不可用（需要另行改写），`tools/mkpak.sh` 需要 `sh`（MSYS2 提供），而 `make` 的 `pack` 目标在 `Makefile.win` 中不存在，资源仍推荐在 Linux/WSL 生成。

**D. 完全无工具链的机器（本机现状）**

| 目标 | 安装 | 备注 |
|---|---|---|
| Linux 构建 + 全部测试 | WSL2 Ubuntu/Debian + §A 的 apt 列表 | 唯一能跑 `make test` 的路径 |
| Windows 交叉构建 | §B 的 apt 列表 + SDL MinGW devel 包 + xz 交叉编译 | 仍需 Linux |
| 仅 Windows 原生 exe/tests | MSYS2 UCRT64 + §C 包 | 8 个测试可跑；`--test-*`/打包仍建议 WSL |
| 数据 | 3.35 GiB SPK 内核 + 253 MB DDS | 只有 de440s 有仓库内记录的 URL；其余待验证 |

## 2.7 风险与可疑点

1. **无 CI、无依赖锁**：除两个 Makefile 外无任何自动化构建/测试配置；ImGui/cJSON 无 pin 文件（版本只能从 `imgui.h:31`、`cJSON.h:82-84` 读），Linux 的 SDL2/lzma 版本不受控。升级只能手工整包替换。
2. **第三方为固定 vendored 快照**：ImGui 1.91.8 与 cJSON 1.7.19 无升级记录、无安全公告跟踪；`imgui_impl_sdlrenderer2` 属于 ImGui 的 SDL2 渲染后端（其长期维护性相对 SDL3/新渲染 API 存疑，待验证）。cJSON 直接解析外部存档/配置，是主要输入面。
3. **README 与实现漂移**（会影响复现）：`README.md:15` 的 apt 列表缺 `liblzma-dev`（`-llzma`）与 `libX11` 头；`README.md:33` 的 pack 描述漏了 shaders；`README.md:34` 的 texpack 源目录与 `mktex.sh` 优先级不符；`README.md:55-58`/`build.h:24-27` 称"唯一外部文件是 settings.json"，实际还有 3.35 GiB 的 `data/*.bsp` 和 `saves/`；`README.md:74-81` 称平台代码"confined to `platform.c`"，实际 X11/GL loader/字体路径散落在 `main.c`、`ui.cpp`、`render/gl_load.*`；`README.md:80-81` 把"线程化面板"归入 X11-only，但面板窗口与 `SDL_CreateThread` 在 Windows 也会编译（只有透明/置顶属性重写是 X11-only，`ui.cpp:2231-2289` vs `805-848`）。
4. **数据不入库且缺来源**：`data/*`、`assets/` 被 gitignore，仓库无校验和、无下载清单；README 只给出 de440s 一个 URL。`git clone` 后"能编译"不等于"能测试/能玩"。反向地，`.git` 仅约 1.5 MB，**不存在**大二进制进入 git 历史的问题（107 个 tracked 文件、1 个提交）。
5. **数据许可**：`ceres_1900_2100.bsp`/`vesta_1900_2100.bsp` 文件内带 "Copyright (2004), California Institute of Technology" 与 "informal file release…not for Category A" 声明；de440s 被 README 称为 public domain，但仓库没有 NOTICE/来源文件。DDS 纹理无作者/许可信息（待验证），再分发 `res01.dat` 有版权风险。
6. **字体许可**：`third_party/fonts/DejaVuSans.ttf` 没有独立 license 文件，Bitstream Vera 许可文本只嵌在 TTF name 表；`dist` 把字体单独分发（`Makefile.win:186`），依赖该内嵌文本满足署名要求。
7. **Windows 测试不可靠**：`run_tests.bat` 的测试含硬编码 `/tmp` 路径（POSIX 语义），原生 Windows 上 `test_save`/`test_hotkey`/`test_challenge` 很可能失败；`run_tests.bat` 也不跑 11 个游戏 harness，与 Linux `make test` 覆盖不对等（未实测）。
8. **`make test` 非幂等/环境敏感**：依赖 cwd、`/tmp`、`saves/` 残留、`settings.json`、真 GL 3.3 + offscreen/EGL、3.35 GiB 内核；e2e harness 用帧计数与事件队列，慢机器/丢事件会带来偶发失败。
9. **数据只读不友好**：SPK 以 `O_RDWR`/`PAGE_WRITECOPY` 映射（`platform.c:105`、`spk.c:42`），把仓库装到只读目录（如 Nix store、容器只读层）直接失败；`/dev/shm` 缓存还会额外占 241 MiB（`res01.dat` 存在时）。
10. **安全/混淆定位**：PRAAR 的 XOR 只是混淆（`pack.h:22-23`），不能防篡改/防作弊升级；存档 CRC 只做损坏检测。`-lole32` 无源码依据、`$(CXX) $(CFLAGS)` 链接会报 `-std=c99` 警告、`mkpak` 无 `.d` 依赖、release 不 strip 也无版本号——均为低风险工程债。
11. **测试覆盖缺口**：渲染（`gl.c`/`render.c`/`tex.c`）、UI（`ui.cpp`）、主循环、预测 worker 线程、VFS 缓存、语言查找、相机、平台层均无单元测试；上述模块的任何回归只能靠 e2e harness 或人工发现。
