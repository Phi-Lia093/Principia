> 范围：Principia 的 Linux 主构建、Windows 交叉构建、对象/依赖/链接拓扑、资源打包（PRAAR）与可复现性摩擦；依赖清单与测试矩阵见 `docs/02-dependencies-tests.md`。
> 依据文件（行数）：`Makefile:1-232`、`Makefile.win:1-203`、`run_tests.bat:1-22`、`.gitignore:1-30`、`src/core/build.h:1-41`、`tools/mkpak.c:1-139`、`tools/mkpak.sh:1-30`、`tools/mktex.sh:1-45`、`src/core/pack.h:1-141`、`README.md:1-854`；另核对 `src/main/main.c:6452`、`src/core/platform.c:210`、`src/core/spk.c:412`。
> 规模：本文覆盖 1 个主构建文件（232 行）+ 1 个交叉构建文件（203 行）+ 3 个打包脚本（214 行）；`src/` 共 25 个 C/C++ 编译单元，`test/` 8 个，`third_party/` 7 个，`tools/mkpak.c` 1 个，合计 41 个翻译单元。

# 01 · 构建系统

## 1.1 目标、产物与目录拓扑

仓库没有 CMake/Meson/configure，也没有 CI 配置（`.github/`、`.gitlab-ci.yml`、`appveyor.yml` 等均不存在，已用目录扫描确认）。构建入口只有两个 GNU make 文件和两个 shell 打包脚本：

| 入口 | 平台 | 作用 | 产物根 |
|---|---|---|---|
| `Makefile` | Linux 原生 | 默认 `all`，以及 `test`/`run`/`screenshot`/`pack`/`texpack`/`release`/`clean` | `build/` |
| `Makefile.win` | Linux → MinGW-w64 | 交叉编译 exe 与 Windows 测试 exe，以及 `dist`/`release`/`clean` | `build/win/`、`dist/win/` |
| `run_tests.bat` | Windows 原生 | 在 cmd 中顺序运行 `build\win\tests\*.exe`（不含 `--test-*` 游戏内测试） | 只读取产物 |
| `tools/mkpak.sh` | Linux | 生成 `res00.dat`（config+lang+shaders） | 仓库根 |
| `tools/mktex.sh` | Linux | 生成 `res01.dat`（DDS，XOR-only） | 仓库根 |

`Makefile` 的全部显式目标（recipe 见对应行）：

| 目标 | 依赖 | 行为 | 证据 |
|---|---|---|---|
| `all`（`.DEFAULT_GOAL`） | 8 个测试 exe + 游戏 | 缺省构建（dev） | `:41`、`:87` |
| `release` | 无（PHONY） | `clean` 后递归 `make`，注入 `-DPRINCIPIA_RELEASE` | `:51-54` |
| `$(BUILD)/mkpak` | `tools/mkpak.c`、`core/pack.o`、`core/platform.o` | 编译资源打包器 | `:90-92` |
| `pack` | `$(BUILD)/mkpak` | 调 `tools/mkpak.sh` 写 `./res00.dat` | `:94-96` |
| `texpack` | `$(BUILD)/mkpak` | 调 `tools/mktex.sh` 写 `./res01.dat` | `:98-103` |
| 8 个 `$(TESTDIR)/test_*` | 各自对象集 | 无 SDL 的测试可执行文件 | `:83-85`、`:112-155` |
| `$(BUILD)/principia` | 31/32 个对象 | 游戏二进制 | `:105-110` |
| `test` | `$(BINS) pack` | 顺序跑 8 个测试 + 11 个游戏内 harness + `check_lang.py` | `:195-216` |
| `run`/`screenshot` | `$(BUILD)/principia` | 运行 / 截图一帧 | `:218-222` |
| `clean` | 无 | `rm -rf build` | `:224-225` |
| `dist`（win） | `all` | 组装 `dist/win/` | `Makefile.win:180-188` |

目录约定（`Makefile:4-13`、`Makefile.win:31-34`）：

| 路径 | 内容 | 备注 |
|---|---|---|
| `build/objs/{core,render,ui,worker,main,test,third_party}/` | 目标文件，镜像 `src/` 的 pack 布局 | `mkpak` 不落 `.o`，直接编译链接 |
| `build/d/` | `-MMD` 生成的依赖文件，**扁平** | 假设对象 basename 全局唯一 |
| `build/tests/` | 8 个无 SDL 测试可执行文件 | `BINS` 的后半部分（`Makefile:83-85`） |
| `build/principia` | 游戏二进制 | 仅此二进制链接渲染/ImGui/线程 |
| `build/mkpak` | 资源打包器 | `make pack`/`texpack`/`test` 隐式构建 |
| `build/win/` | 交叉构建的独立对象树 | 与 Linux 对象互不污染（`Makefile.win:31-32`） |
| `dist/win/` | 自包含 Windows 包 | 由 `make -f Makefile.win dist` 组装 |

`SRC := src`，`PACKS := core render ui worker main`，头文件用扁平名（`#include "physics.h"`），靠每个 pack 一个 `-I` 解析（`Makefile:20-22`）。这决定了隐式规则必须按 pack 分别声明，也决定了链接时"哪些 .o 进哪个二进制"必须手写。

**对象分组**（`Makefile:56-81`）：

| 变量 | 数量 | 成员 |
|---|---|---|
| `CORE_OBJ` | 19 | `core/{physics,config,prediction,trail,spk,camera,frame,apsides,orbit,lang,planopt,save,challenge,pack,histenc,vfs,hotkey,platform}.o` + `third_party/cJSON.o` |
| `PRED_OBJ` | 1 | `worker/predworker.o`（SDL 线程，仅游戏） |
| `IMGUI_OBJ` | 6 | `imgui{,_draw,_tables,_widgets}.o` + `imgui_impl_sdl2.o` + `imgui_impl_sdlrenderer2.o` |
| `UI_OBJ` | 1 | `ui/ui.o`（C++，仅游戏） |
| 游戏私有 | 4（Linux）/5（Win） | `main/main.o`、`render/{render,gl,tex}.o`，Windows 另加 `render/gl_load.o` |

游戏二进制在 Linux 链接 31 个对象，Windows 32 个；`tex.o` 因为调用 GL 而只进游戏，测试一律不链接它（`Makefile:58-59`）。`test_apsides`/`test_spk`/`test_orbit` 使用**裁剪对象集**，其余测试复用整个 `CORE_OBJ`；`IMGUI_OBJ`/`UI_OBJ`/`PRED_OBJ` 只进游戏。

| 对象组 | 游戏 | test_physics | test_apsides | test_spk | test_real | test_orbit | test_save | test_challenge | test_hotkey |
|---|---|---|---|---|---|---|---|---|---|
| 游戏私有（main/render×3[/gl_load]） | ✔ | — | — | — | — | — | — | — | — |
| `UI_OBJ`+`PRED_OBJ`+`IMGUI_OBJ` | ✔ | — | — | — | — | — | — | — | — |
| `CORE_OBJ`（19） | ✔ | ✔ | 裁剪 8 | 裁剪 2 | ✔ | 裁剪 1 | ✔ | ✔ | ✔ |

（`build/mkpak` 不属于上表：它是 `tools/mkpak.c`+`pack.o`+`platform.o` 的独立链接目标。）

裁剪集：`test_apsides` = apsides/prediction/physics/spk/trail/orbit/cJSON/platform（`Makefile:118-122`）；`test_spk` = spk/platform（`Makefile:127-128`）；`test_orbit` = orbit（`Makefile:138`）。`test_physics` 与其余 4 个测试链接完整 `CORE_OBJ`，因此把 `save.o`/`challenge.o`/`pack.o`/`vfs.o` 也拖进二进制，靠 `-llzma` 解析 `pack.o` 的符号（`Makefile:113-115`、`:133-155`）。

## 1.2 变量与精确命令行

| 变量 | Linux（`Makefile`） | Windows 交叉（`Makefile.win`） |
|---|---|---|
| `CC`/`CXX` | `gcc`/`g++`（`:1-2`） | `x86_64-w64-mingw32-gcc/g++`（`:24-26`） |
| `CFLAGS` | `-std=c99 -Wall -Wextra -O2 -g -MMD -MP` + 7×`-I`（src、5 个 pack、third_party）+ `-DGL_GLEXT_PROTOTYPES`（`:24-25`） | 同上但**不带** `-DGL_GLEXT_PROTOTYPES`（`:40-45`） |
| `CXXFLAGS` | `-std=c++17 -Wall -Wextra -O2 -g -MMD -MP` + 7×`-I` + `-Ithird_party/imgui` + `-Ithird_party/imgui/backends`（`:26-27`） | 同左（`:46-47`） |
| SDL 标志 | `pkg-config --cflags sdl2 SDL2_ttf` / `--libs`（`:28-29`） | 手写 `-isystem $(SDLDIR)/include` 等（`:48-50`） |
| GL | `pkg-config --libs gl`（`:30`） | `-lopengl32`（`:52`） |
| LZMA | 硬编码 `-llzma`（`:31`），**不走 pkg-config** | 硬编码 `third_party/win/liblzma.a`（`:53`） |
| 数学库/X11 | `-lm -lX11`（`:110`） | `-lm`，无 X11（`:99`） |

编译配方（每个 pack 一条，`Makefile:158-180`）：

```
$(CC) $(CFLAGS) $(SDL_CFLAGS) $(DEPFLAGS) -c -o build/objs/<pack>/<name>.o src/<pack>/<name>.c
```

**除 `cJSON.o` 外所有 C 对象都加 `SDL_CFLAGS`**（即使 `core/` 不调用 SDL 函数，只用到 `hotkey.h`/`gl.h` 里的 `SDLK_*` 常量）；`core/` 内没有任何 `SDL_*(` 调用（已 grep 确认），因此测试二进制不链接 SDL 也不会缺符号。

最终链接（逐字）：

```make
# 游戏（Linux）
$(CXX) $(CFLAGS) -o $@ $^ $(SDL_LIBS) $(GL_LIBS) $(LZMA_LIBS) -lm -lX11        # Makefile:110
# 测试（Linux）
$(CC) $(CFLAGS) -o $@ $^ $(LZMA_LIBS) -lm                                     # Makefile:115 等
# 游戏（Windows）
$(CXX) $(CFLAGS) -static-libgcc -static-libstdc++ -mwindows -o $@ $^ \
        $(SDL_LIBS) $(LZMA) -lm                                               # Makefile.win:98-99
```

- Linux 游戏用 `CXX` 是因为 ImGui 是 C++ 且需要 libstdc++；但传的是 `CFLAGS`（含 `-std=c99`，无 `-std=c++17`），g++ 会对 `-std=c99` 报"只对 C 有效"的警告——链接本身仍成功。
- Windows `SDL_LIBS` 顺序为 `-lmingw32 -lSDL2main -lSDL2 -lSDL2_ttf -lopengl32 -lole32`（`Makefile.win:51-52`），`-lmingw32`/`-lSDL2main` 必须在 `-lSDL2` 之前；`-mwindows` 去掉控制台窗口；`-static-libgcc/-static-libstdc++` 避免分发 MinGW 运行库，但 SDL2.dll/SDL2_ttf.dll 仍是动态依赖。
- `mkpak`：`$(CC) $(CFLAGS) -o build/mkpak tools/mkpak.c build/objs/core/pack.o build/objs/core/platform.o -llzma -lm`（`Makefile:90-92`）——`tools/mkpak.c` 不作为独立 `.o`，直接在同一命令行编译并链接，因此它**没有 `.d` 依赖文件**，`pack.h` 改动不会触发它重编。

`-lX11` 是真实需求：`src/main/main.c:11-12` 在 `__unix__ && !_WIN32` 下 `#include <X11/Xlib.h>`，并在 `main()` 开头调用 `XInitThreads()`（`main.c:2199-2201`）来串行化 UI 线程与游戏线程共用的 Xlib 连接。Windows 侧通过 `SDL_VIDEO_DRIVER_X11` 宏整体编译掉这段。

`GL_GLEXT_PROTOTYPES` 与运行时 GL 加载是**互斥的两套方案**：

- Linux 定义它，`GL/gl.h`+`glext.h` 提供 1.2+/3.x 原型，链接期由 `libGL` 解析；`gl_load()` 是空内联（`src/render/gl_load.h:104-108`）。
- Windows 故意不定义（`Makefile.win:41-43`），因为 `opengl32.dll` 只导出 GL 1.1；`src/render/gl_load.c` 在上下文创建后经 `SDL_GL_GetProcAddress` 填充 37 个函数指针，`gl_load.h:60-97` 用宏把调用重定向到指针，`glr_init()` 在创建上下文后调用 `gl_load()`（`src/render/gl.c:125-130`）。

## 1.3 依赖文件方案与隐式规则

`-MMD -MP` 写入 `-MF build/d/<basename>.d`（`Makefile:33-36`、`Makefile.win:59-60`），末尾 `-include $(wildcard $(DEPDIR)/*.d)`（`Makefile:229-232`）让头文件改动触发正确重编。方案成立的前提是"对象 basename 全局唯一"：`src/` 25 个、`test/` 8 个、`third_party/` 7 个、`tools/mkpak.c` 1 个，共 41 个翻译单元，经脚本核对**无同名冲突**；一旦引入 `core/util.c` 与 `render/util.c`，两者的 `.d` 会互相覆盖且不报错。

隐式规则按 pack 枚举（`Makefile:157-192`）：

| 规则 | 源 → 目标 | 编译器/标志 |
|---|---|---|
| `core/%.o`、`render/%.o`、`worker/%.o`、`main/%.o` | `src/<pack>/%.c` → `build/objs/<pack>/%.o` | `CC` + `CFLAGS` + `SDL_CFLAGS` + `DEPFLAGS` |
| `ui/ui.o` | `src/ui/ui.cpp`（显式依赖 `ui.h`） | `CXX` + `CXXFLAGS` + `SDL_CFLAGS` |
| `test/%.o` | `test/%.c` | `CC` + `CFLAGS` + `SDL_CFLAGS`（Windows 另加 `TEST_CFLAGS`） |
| `third_party/imgui_core_%.o` | `third_party/imgui/%.cpp` | `CXX` + `CXXFLAGS` + `SDL_CFLAGS` |
| `third_party/imgui_back_%.o` | `third_party/imgui/backends/%.cpp` | 同上 |
| `third_party/cJSON.o` | `third_party/cJSON.c` | `CC -std=c99 -O2 -MMD -MP`（**无 `-I`**） |

每条规则都 `mkdir -p $(dir $@) $(DEPDIR)`，因此不依赖任何预建目录；`build/` 被 `.gitignore:2` 排除，`make clean` 就是 `rm -rf build`（`Makefile:224-225`）。增量构建完全依赖 `.d`：例如改 `src/core/physics.h` 会重编所有包含它的对象；但改 `tools/mkpak.c` 依赖的 `src/core/pack.h` 不会自动重编 `mkpak`（见 §1.2）。命令行覆盖 `CFLAGS=...` 时是**整体替换**，所以 `make release` 必须把完整 `CFLAGS` 再拼一遍（`Makefile:48-54`），否则会丢掉 `-MMD -MP` 和 `-I`。

## 1.4 dev/release 分裂：到底编译掉了什么

开关在 `src/core/build.h:35-39`：`#ifdef PRINCIPIA_RELEASE` → `PRINCIPIA_DEV 0`，否则 `1`。`main.c` 有 17 处 `#if PRINCIPIA_DEV`，release 下被整体移除的有：

| 类别 | 具体内容 | 证据 |
|---|---|---|
| CLI 开关 | `--config`、`--settings`、`--screenshot`、`--save`、`--track`、`--zoom`、`--pitch`、`--yaw`、`--dist`、10 个 `--test-*` | `main.c:2218-2238` |
| 保留开关 | 仅 `--load`（存档选择/死亡重载的内部 handoff） | `main.c:2217`、`build.h:14-15` |
| 环境钩子 | `PRINCIPIA_DATA`、`PRINCIPIA_TEX`、`PRINCIPIA_LANG`、`PRINCIPIA_AUTOLAUNCH`、`PRINCIPIA_DEBUG`、`PRINCIPIA_BENCH`、`PRINCIPIA_WARP_RATE`、`PRINCIPIA_TEST_FULL_HORIZON`、`PRINCIPIA_DEBUG_TEARDOWN` | `main.c:39-46,2253-2255,2292-2293,2320-2322,2493-2494,2735-2739,2806-2810,2914` |
| 测试设施 | `g_test_*` 状态、脚本构造、SDL 事件打标/注入、`TEST-*` 判定与 `exit()` | `main.c:1288-1802` |
| 基准/调试 | 基准重绘循环、debug body/marker dump、test 专用短预测视界 | `main.c:1918,2320-2322,2906-2935,2938-2975` |

release 分支保留一组恒 false 的空壳状态与直通 `test_poll_event`，只为让主循环里未加门控的惰性块继续编译（`main.c:1764-1800`）；`src/core/` 的物理/存档/预测/VFS 代码没有 `PRINCIPIA_DEV` 门控，两种构建完全一致。

`make release` 的实现是"先 clean 再递归 make"（`Makefile:51-54`）：

```make
release:
	$(MAKE) clean
	$(MAKE) CFLAGS="$(CFLAGS) -DPRINCIPIA_RELEASE" CXXFLAGS="$(CXXFLAGS) -DPRINCIPIA_RELEASE"
```

它把完整 CFLAGS 覆盖后递归，因此所有对象（包括 `mkpak` 的 `pack.o`）都带 `-DPRINCIPIA_RELEASE`；`pack.c` 不包含 `build.h`，故该宏对打包器无行为影响。Windows 的 `release` 同构（`Makefile.win:195-199`）。注意 release **不改变** `-O2 -g`、不加 `-DNDEBUG`、不 strip（Linux），所以 release 二进制仍带调试信息；整体体积差**未实测（待验证）**，能确定的只是 dev-only 代码段消失。

## 1.5 Windows 交叉编译

`Makefile.win` 是一套独立规则，不 include `Makefile`。一次性准备（文件头 `Makefile.win:1-22`）：

| 步骤 | 命令/动作 | 落盘位置 |
|---|---|---|
| 1 | `sudo apt install gcc-mingw-w64-x86-64 g++-mingw-w64-x86-64`（注释标注 13.2） | 系统工具链 |
| 2 | `curl -L -O .../release-2.32.10/SDL2-devel-2.32.10-mingw.tar.gz` | `third_party/win/` |
| 3 | `curl -L -O .../release-2.24.0/SDL2_ttf-devel-2.24.0-mingw.tar.gz` | `third_party/win/` |
| 4 | `tar xzf SDL2-devel-2.32.10-mingw.tar.gz && tar xzf SDL2_ttf-devel-2.24.0-mingw.tar.gz` | 解出 `SDL2-2.32.10/x86_64-w64-mingw32/` 与 `SDL2_ttf-2.24.0/...` |
| 5 | xz 源码：`./configure --host=x86_64-w64-mingw32 --enable-static --disable-shared && make && cp src/liblzma/.libs/liblzma.a ../liblzma.a && cp -r src/liblzma/api/lzma* ../include/` | `third_party/win/liblzma.a`、`third_party/win/include/lzma*.h` |

目录布局被硬编码（`Makefile.win:27-29`、`:51-53`）：`third_party/win/SDL2-2.32.10/x86_64-w64-mingw32/{include,lib,bin}`、`third_party/win/SDL2_ttf-2.24.0/x86_64-w64-mingw32/...`、`third_party/win/{include/lzma*.h,liblzma.a}`。这整棵 `third_party/win/` 被 `.gitignore:28-29` 排除，仓库里不存在（已确认），因此交叉构建**必须联网下载**，且 xz 静态库需要本地先交叉编译。

与 Linux 的差异：

| 差异 | Windows 交叉 | 原因/证据 |
|---|---|---|
| SDL 头路径 | `-isystem` 而非 `-I` | 避免 `-Wall -Wextra` 报第三方告警（`Makefile.win:40`） |
| 依赖发现 | 无 `pkg-config` | 手写 `SDLDIR`/`TTFDIR`/`LZMA` |
| GL | 无 `-DGL_GLEXT_PROTOTYPES`，加 `render/gl_load.o` | `opengl32.dll` 只有 GL 1.1（`gl_load.h:6-15`） |
| X11 | 无 `-lX11`，加 `-lole32` | X11 代码被宏编译掉；`-lole32` 在源码中无 COM 调用，**必要性待验证** |
| 测试 | 对象加 `-DSDL_MAIN_HANDLED`（`TEST_CFLAGS`） | 测试自带 `main()` 且不链接 SDL2main，需阻止 `main`→`SDL_main` 改名（`:55-57`） |
| 对象树 | `build/win/` | 与 Linux 对象互不污染（`:31-32`） |

`dist`（`Makefile.win:176-188`）组装 `dist/win/`：`principia.exe` + `SDL2.dll` + `SDL2_ttf.dll`（用 `$(CROSS)-strip` 瘦身）+ 可选 `res00.dat`/`res01.dat`（`-cp ... || true`，缺失时**静默跳过**）+ `third_party/fonts/DejaVuSans.ttf` + `README.md`/`LICENSE`。它**不会**带上 `data/*.bsp`、`config/`、`lang/`、`shaders/`：静态配置在 `res00.dat` 里，但 10 个 SPK 内核（共约 3.35 GiB，见 02 文档）不在包内，运行时只能走"从 J2000 状态数值积分"的回退路径。`res00.dat`/`res01.dat` 必须先在 Linux 上用 `make pack`/`make texpack` 生成——`Makefile.win` 没有 `pack`/`texpack` 目标（已核对全部 203 行）。

在纯 Windows 上原生编译是可行的但需要覆盖变量：`build/` 布局、`-mwindows`、`-static-libgcc/stdc++`、`SDL_MAIN_HANDLED` 都能在 MSYS2 的 mingw-w64 工具链下成立；把 `CC/CXX` 设为 `gcc/g++`、`SDL_CFLAGS`/`SDL_LIBS` 指向 `/ucrt64`、`LZMA=-llzma`、`CROSS=strip` 用命令行覆盖即可，但仓库没有任何原生 Windows 构建脚本或文档，**待验证**。

## 1.6 资源生成与 VFS

`build/mkpak` 由 `tools/mkpak.c` + `pack.o` + `platform.o` + `-llzma -lm` 构成（`Makefile:90-92`），`make pack`/`texpack`/`test` 会按需构建它。两个 shell 脚本都 `cd "$(dirname "$0")/.."`，因此从任意目录调用都相对仓库根工作。

`res00.dat` 的固定内容（`tools/mkpak.sh:16-30`，共 **14 个条目**，条目名即原路径）：

| 类别 | 条目 | 用途 |
|---|---|---|
| 场景/世界 | `config/solar_system.json`、`config/bodies.json`、`config/planets.json`、`config/moons.json`、`config/campaign.json` | 场景、天体（含 J2000 状态/球谐）、战役 |
| 静态设置 | `config/static.json` | 窗口/相机/轨迹/UI/调试 |
| 国际化 | `lang/en_us.lang`、`lang/ru_ru.lang` | 文本表 |
| 着色器 | `shaders/color.vs/.fs`、`shaders/sphere.vs/.fs`、`shaders/tex.vs/.fs` | 6 个 GLSL 源 |

`config/settings.json` 被**故意排除**（`mkpak.sh:2-5`）：它是 cwd 下的外部用户设置（语言 + 热键），首次运行自动生成（`main.c:2312-2319`）。

`res01.dat` 的生成逻辑（`tools/mktex.sh:18-45`）：

| 环节 | 行为 |
|---|---|
| 源目录选择 | `$TEXDIR` > `./assets` > `./textures` > `$HOME/4096`；都没有则报错退出（`:18-30`） |
| 过滤 | 显式跳过 `EarthSurface.dds`（已被 `EarthColor.dds` 取代，`:33-42`） |
| 条目名 | `--name-prefix textures/` + 文件名，即 `textures/<Name>.dds`（`:45`），与 `tex.c` 的查表名一致 |
| 压缩 | `--raw`：**只 XOR 不 LZMA**（DDS 已 DXT 压缩，`:2-5`） |
| 当前规模 | `assets/` 33 个文件、253,065,592 B（32 张 `*Color.dds` + `SaturnRing.dds`），解码后 payload 约 241 MiB |

PRAAR 容器格式在 `src/core/pack.h:8-48`：

| 区段 | 内容 |
|---|---|
| 头（96 B 明文） | magic `PRAAR\x01\x00\x00`、version=1、flags（bit0 XOR 恒开、bit1 LZMA）、条目数、payload 原长/存储长、TOC CRC、payload CRC、header CRC |
| TOC（明文） | 每项：u8 名字长 + 名字 + 类型（`PACK_T_RESOURCE` 等）+ flags + offset + len + 逐条 CRC32；`PACK_ENTRIES_MAX=512`、名字上限 63（`pack.h:50-53`） |
| payload | 全部条目字节拼成**一个** LZMA 流（可选），再与 `xoshiro256**` keystream 异或；密钥 = build key ^ archive salt |

`pack.h:22-23` 明确说明 XOR 只是**反作弊/防手改的混淆，不是密码学**。salt 由 `pck_fresh_salt()` 每次写入随机生成（`pack.h:138-139`，pid/时间/计数器混合），因此 `res00.dat`/`res01.dat` **不是逐字节可复现**的构建产物；`mkpak` 写完会重新 `pack_open` 校验（`tools/mkpak.c:127-137`）。

运行时读取顺序（`src/core/vfs.c:33-80`）：

| 顺序 | 来源 | 失败后 |
|---|---|---|
| 1 | 已挂载 archive 中的同名条目 | 继续 |
| 2 | 磁盘松散文件 `fopen(path)`（`vfs.c:53-79`） | 返回 false |
| 挂载来源 | `PRINCIPIA_DATA`（dev）→ exe 同目录 `res00.dat` → cwd `res00.dat`（`main.c:2246-2285`） | 不致命，打印 "running with loose config files" |
| 纹理挂载 | `PRINCIPIA_TEX`（dev）→ exe 同目录 → cwd `res01.dat`（`main.c:2287-2309`） | 天体保留配置纯色 |
| DDS 松散回退 | `textures/<name>.dds`（`src/render/tex.c:108`、`:211-215`），**不是** `assets/` | 该天体无纹理 |

着色器同样经 VFS 以 `shaders/color.vs` 等路径读取（`src/render/gl.c:26-30`、`:77-89`），没有任何 shader 内嵌进二进制。

`.gitignore` 的后果（`.gitignore:1-30`）：

| 被忽略 | 影响 |
|---|---|
| `build/`、`*.o`、`*.d` | 无构建产物入库，符合预期 |
| `res00.dat`、`res01.dat` | 资源产物需本地生成，不能直接分发/校验 |
| `data/*` | 3.35 GiB SPK 内核不入库 → 无版本、无校验、无获取清单 |
| `assets/`、`textures/` | 253 MB DDS 源不入库 → `res01.dat` 无法从仓库复现 |
| `saves/`、`/settings.json` | 运行期状态不入库（settings.json 仅根目录一条规则） |
| `third_party/win/`、`dist/` | 交叉工具链与发布包不入库 |

仓库本身（107 个 tracked 文件、1 个提交、`.git` 约 1.5 MB）**不含任何大二进制**；代价是 `git clone` 后 `make` 能过，但 `make test` 与真实太阳系玩法需要另外准备数据（见 02 文档）。

## 1.7 可复现性与摩擦

| 方面 | 现状（证据） | 影响 | 现代替代（仅陈述） |
|---|---|---|---|
| 构建系统 | 手写 GNU make，无 CMake/Meson/Bazel，无 CI（目录扫描） | 无矩阵构建、无缓存、无跨机一致性 | CMake + Presets 或 Meson，CI 矩阵 |
| 依赖发现 | Linux 强依赖 `pkg-config sdl2 SDL2_ttf gl`；LZMA 却硬编码 `-llzma`（`Makefile:28-31`） | 缺 `pkg-config`/`*.pc` 直接解析失败；`-llzma` 需手工保证 | `pkg-config`/`find_package`/vcpkg/conan |
| 版本固定 | 系统包不锁版本；仅 `Makefile.win:28-29` 固定 SDL2 2.32.10、SDL2_ttf 2.24.0；ImGui/cJSON 无 pin 文件，版本只能读头文件（ImGui 1.91.8、cJSON 1.7.19） | 第三方升级不可复现；ImGui 头与 backend 必须同版本 | lockfile/子模块/包管理器 |
| README 与实现 | `README.md:15` 只装 `libsdl2-dev libsdl2-ttf-dev libgl-dev`，但 Makefile 需要 `-llzma`、`-lX11`；`README.md:33` 说 pack 只打 `config/+lang/`（实际含 `shaders/`）；`README.md:34` 说 texpack 源是 `~/4096`（实际 `assets/` 优先）；`README.md:55-58`/`build.h:24-27` 称"唯一外部文件是 settings.json"（实际还有 `data/*.bsp` 与 `saves/`） | 照 README 在干净 Debian 上大概率链接失败（缺 `liblzma-dev`；X11 头可能由 `libsdl2-dev` 传递带入，待验证） | 依赖清单文档化 + CI 验证 |
| 交叉构建 | 必须在 Linux 上先产出 `res00/res01`，且需联网下载 MinGW 版 SDL devel 包（`Makefile.win:1-22`） | 无法离线/无法在 Windows 上闭环 | 容器镜像固化工具链 + 资源产物入库/制品库 |
| 平台假设 | 路径相对 cwd（`config/...`、`data/...`、`saves/`）；`make test` 用 `/tmp`；`spk` 以 `O_RDWR` 映射内核（`src/core/platform.c:105`、`src/core/spk.c:42`） | 只读安装目录、非仓库根 cwd、无 `/tmp` 环境会失败 | 资源目录参数化 + 只读映射（仅大端文件复制到临时文件再换序） |
| 链接器 | 游戏用 `$(CXX) $(CFLAGS)`（`Makefile:110`） | `-std=c99` 传给 g++ 产生警告；未用 `CXXFLAGS` | 显式 `LDFLAGS`/`LDLIBS` |
| 可复现构建 | PRAAR salt 随机（`pack.h:138-139`）；release 不 strip、无版本号注入；`-g` 保留 | `res*.dat` 每次不同，二进制未标记版本 | `SOURCE_DATE_EPOCH`、确定性 salt、版本 stamp |
| 依赖文件 | 扁平 `build/d/`，未做 basename 冲突检测（`Makefile:33-36`） | 新增同名源文件会静默丢依赖 | 镜像目录结构或 `-MF $(@D)/$*.d` |
| mkpak 依赖 | `tools/mkpak.c` 直接进链接命令，无 `.d`（`Makefile:90-92`） | 改 `pack.h` 后 `mkpak` 不重编，可能用旧 ABI | 单独编译成 `.o` |
| 内存/地址空间 | 10 个内核内存映射（最大单文件 1.23 GB，`data/mar099.bsp`）；`res01` 解码后 241 MiB 进 `/dev/shm` 缓存（`pack.c:355-442`） | 32 位地址空间不足以容纳；受限 `/dev/shm` 时缓存失效 | 按需映射/分块解码 |

**常见失败模式**（症状 → 原因 → 处置）：

| 症状 | 原因 | 处置 |
|---|---|---|
| `Package sdl2 was not found in the pkg-config search path` | 缺 `libsdl2-dev`/`pkg-config`（`Makefile:28`） | 按 02 文档装齐 |
| `cannot find -llzma` | 缺 `liblzma-dev`（`Makefile:31`） | `apt install liblzma-dev` |
| `X11/Xlib.h: No such file` | 缺 `libx11-dev`（`main.c:12`） | `apt install libx11-dev` |
| `mkpak: cannot read config/...` | 不是从仓库根运行脚本（脚本已 `cd`，但需文件存在） | 在完整仓库中运行 |
| `mktex: no texture source dir` | 无 `assets/`/`textures/`/`TEXDIR`（`mktex.sh:27-29`） | 提供纹理目录 |
| 测试在 `spk: cannot open data/...` 后失败 | 缺 SPK 内核或 cwd 非仓库根（`spk.c:44`） | 准备 `data/*.bsp` 并在根目录运行 |
| `GL: renderer init failed (OpenGL 3.3 required)` | 无 GL 3.3 / offscreen 驱动不可用（`main.c:2365-2368`） | 装 Mesa 并确认 GL 3.3 |
| `make test` 中途停在某个 harness | 任一命令失败即中止（无 `-k`） | 单独重跑该 harness 看 `TEST-*` 行 |

`make test` 的构建前置与运行前置并不相同：构建侧只需 `$(BINS) pack`（即 config/lang/shaders 与 LZMA），运行侧还需要 `data/de440s.bsp` 等 10 个内核、可用的 GL 3.3 上下文（`SDL_VIDEODRIVER=offscreen` 下经 SDL 的 offscreen/EGL 路径，`main.c:2339-2368` 无条件创建 GL 3.3 core 上下文并编译 shader）、可写 `/tmp`、以及 Python 3（`tools/check_lang.py`）。`run_tests.bat` 只跑 8 个无 SDL 测试，**不跑** 11 个 `--test-*` 游戏内测试（与 Linux `make test` 覆盖不对等）。

## 1.8 构建矩阵

| 产物 | 构建方式 | 编译/链接器 | 关键库 | 源对象 | 备注 |
|---|---|---|---|---|---|
| `build/principia` | `make` | gcc + g++ 链接 | SDL2/SDL2_ttf/GL/lzma/X11/m | 31 | 需要 GL 3.3 运行环境 |
| `build/principia`（release） | `make release` | 同上 + `-DPRINCIPIA_RELEASE` | 同上 | 31 | dev 面全部移除 |
| `build/tests/*`（8 个） | `make` | gcc | lzma/m（无 SDL/GL） | 2–20 | 需 config/ 与内核数据 |
| `build/mkpak` | `make pack/texpack/test` | gcc | lzma/m | 3 | 产出 `res00/res01.dat` |
| `build/win/principia.exe` | `make -f Makefile.win` | mingw gcc + g++ | SDL2(dll)/SDL2_ttf(dll)/opengl32/lzma.a/ole32 | 32 | 需先准备 `third_party/win/` |
| `build/win/tests/*.exe`（8 个） | `make -f Makefile.win` | mingw gcc | lzma.a/m | 2–20 | `-DSDL_MAIN_HANDLED` |
| `dist/win/` | `make -f Makefile.win dist` | 复制 + strip | 同上 | — | 不含 `data/*.bsp`，资源需 Linux 预生成 |
