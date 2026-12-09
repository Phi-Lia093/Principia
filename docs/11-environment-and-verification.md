# 11 · 本机环境、构建验证与实测记录

> 目的：记录“在一台只有 git 的 Windows 机器上，从零到可构建、可测试、可跑完整游戏”的真实过程与结果，方便复现，也给后续 CI 提供已验证命令。
> 环境：Windows 10 19045 / AMD64；网络可用；工作区 `D:\Principia`。
> 注意：所有安装在仓库外（`D:\toolchains`），仓库内只新增 `docs/`，未改任何源码（`git status` 仅 `?? docs/`）。

---

## 1. 初始状态

| 工具 | 初始状态 |
|---|---|
| `git` | ✅ `C:\Program Files\Git\cmd\git.exe` |
| `pwsh` | ✅（DSH 自带） |
| `gcc` / `g++` / `make` / `pkg-config` | ❌ |
| `python` / `python3` | ❌ |
| `cmake` / `ninja` / `clang` / `rustc` / `cargo` / `zig` | ❌ |
| `cl` / `msbuild` / `winget` | ❌ |
| WSL | ❌（`wsl --list` 只有帮助信息，未安装发行版） |
| 7-Zip | ✅ `C:\Program Files\7-Zip\7z.exe` |
| 磁盘 | D: 约 700 GB 空闲；C: 约 54 GB 空闲 |

## 2. 安装了什么（MSYS2 UCRT64）

选择 MSYS2 而不是 WSL：无需管理员/重启，原生 Windows 路径，`gcc` 与 SDL2 包齐全。

| 步骤 | 命令/结果 |
|---|---|
| 下载 | `https://repo.msys2.org/distrib/x86_64/msys2-base-x86_64-20261120.tar.xz`（42.5 MB） |
| 解压 | Windows 自带 `tar` 不支持 xz（`Can't initialize filter; unable to run program "xz"`）→ 用 7-Zip 两步解压到 `D:\toolchains\msys64` |
| 初始化 | `pacman-key --init && pacman-key --populate msys2` |
| 升级 | `pacman -Syu --noconfirm`（升级了 pacman/filesystem） |
| 安装 | `pacman -S --noconfirm --needed make mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-pkgconf mingw-w64-ucrt-x86_64-SDL2 mingw-w64-ucrt-x86_64-SDL2_ttf mingw-w64-ucrt-x86_64-xz` |
| 占用 | `D:\toolchains\msys64` ≈ **1.35 GB** |

安装到的版本（实测）：

| 组件 | 版本 |
|---|---|
| GCC / g++ | **16.2.0**（Rev7, MSYS2） |
| GNU Make | 4.4.1 |
| pkgconf | 3.0.11 |
| SDL2 | `sdl2-compat 2.32.74`（pkg-config 报告 sdl2 = 2.32.74） |
| SDL2_ttf | 2.24.0 |
| liblzma / xz | 5.8.5（静态 `liblzma.a` + 动态 `liblzma-5.dll` 都在） |
| OpenGL 头 | `ucrt64/include/GL/gl.h`、`libopengl32.a` 随 mingw 工具链提供 |

> 说明：MSYS2 的 `SDL2` 包现在是 **sdl2-compat**（SDL3 之上的 SDL2 ABI 兼容层）。它提供了 `sdl2.pc` 与 SDL2 头文件，本项目编译/链接通过；但如果将来出现 SDL2 行为差异，优先怀疑这一层。

## 3. 构建与测试命令（已验证）

所有脚本放在仓库外 `D:\toolchains\`，避免污染仓库：

```bash
# 统一入口：登录 shell + MSYSTEM 才会把 /ucrt64/bin 放进 PATH
export MSYSTEM=UCRT64
bash -lc 'bash /d/toolchains/build_tests.sh'   # 编译 8 个 headless 测试
bash -lc 'bash /d/toolchains/run_tests.sh'     # 运行并计时
bash -lc 'bash /d/toolchains/build_game.sh'    # 原生 Windows 构建完整游戏（见 §4）
bash -lc 'bash /d/toolchains/bench.sh'         # 核心性能/精度基准（见 §5）
```

### 3.1 必须的两处适配（暴露了仓库的真实问题）

1. **`-DSDL_MAIN_HANDLED`**：Linux `Makefile` 的测试规则没有这个宏（`Makefile.win:57` 有）。原因是 `src/core/hotkey.h:4` 无条件 `#include <SDL2/SDL.h>`，而 `config.h` 又包含 `hotkey.h`，于是**所有核心/测试文件都看到 SDL 的 `#define main SDL_main`**；MinGW 下测试的 `main` 变成 `SDL_main`，链接器转而找 `WinMain`，报：
   `crtexewin.c: undefined reference to 'WinMain'`。
   解法：`SDL_CFLAGS="$(pkg-config --cflags sdl2 SDL2_ttf) -DSDL_MAIN_HANDLED"`。**这是“core 不该依赖 SDL”的直接证据**（见 `07`、`09` P1）。
2. **`/tmp` 不存在**：`test_hotkey/test_save/test_challenge` 硬编码 `/tmp/...`。MinGW 程序**不做 MSYS 路径翻译**，所以 `/tmp` 被当成“当前盘根目录下的 tmp”（即 `D:\tmp`）。创建 `D:\tmp` 后三个测试全过；不创建时 `test_save` 会 **Segmentation fault**（写存档失败后继续读，错误契约不严——见 `08` §4）。

## 4. 构建结果

### 4.1 headless 测试（8 个）

```
gcc -std=c99 -Wall -Wextra -O2 -g -Isrc ... -DSDL_MAIN_HANDLED
→ 0 warning（自有代码全量重编；ImGui 不在测试目标内）
```

### 4.2 完整游戏（原生 Windows，**已验证可编译可链接**）

`build_game.sh` 用与 `Makefile.win` 等效的方式编译 32 个对象（不定义 `GL_GLEXT_PROTOTYPES`，走 `gl_load` 运行时加载），链接：

```
g++ -o build/game/principia.exe <32 objs> \
    -static-libgcc -static-libstdc++ -mwindows \
    -lmingw32 -lSDL2main -lSDL2 -lSDL2_ttf -lopengl32 -lole32 -llzma -lm
```

结果：

| 项 | 结果 |
|---|---|
| 编译/链接 | ✅ 成功（`GAME_BUILD_OK`） |
| 体积（含 `-g`） | 7,271,504 B（6.9 MiB） |
| 体积（`strip` 后） | **1,353,728 B（1.29 MiB）** |
| 运行期依赖 DLL | `SDL2.dll`、`SDL2_ttf.dll`、`liblzma-5.dll`、`libwinpthread-1.dll`、`OPENGL32.dll`、`KERNEL32/SHELL32/USER32` 等 |
| warning | 自有代码 **0**；第三方 ImGui 1.91.8 在 GCC 16 `-Wall -Wextra` 下有 **7 条** `-Warray-bounds` 误报（`imgui.cpp` 的 `MouseDown[5]` 等；`Makefile.win` 用 `-isystem` 抑制，属第三方噪音） |
| headless 运行 | 可启动到 GL 初始化：VFS 回退到松散文件、写出 `settings.json`；随后 `CreateWindow: Could not load EGL library`（Windows 的 `offscreen` 驱动无 EGL），**属环境限制，非代码缺陷** |

> 结论：**“SDL2 + GL 3.3 的完整游戏可在原生 Windows 上构建”已从“未验证”变为“已验证”。** 但 headless e2e（`--test-*`）仍需要真正的 GL 上下文；Windows CI 需要桌面会话或 ANGLE/软件 GL，Linux CI 用 `xvfb + Mesa llvmpipe` 更现实。

## 5. 测试结果（2026-12-09，MSYS2 UCRT64）

| 测试 | 结果 | 耗时 | 依赖 |
|---|---|---:|---|
| `test_hotkey` | PASS | 0.06 s | `/tmp` |
| `test_orbit` | PASS | 0.04 s | 无 |
| `test_spk` | PASS | 0.02 s | `data/de440s.bsp` |
| `test_apsides` | PASS | 0.04 s | 无 |
| `test_physics` | **ALL PASSED（120+ 检查）** | **8.18 s** | `config/` + `data/` |
| `test_save` | PASS | 0.08 s | `config/` + `/tmp` |
| `test_real` | PASS | 0.57 s | `config/` + 10 个 SPK 内核 |
| `test_challenge` | PASS | 0.03 s | `config/` + `/tmp` |

`test_physics` 中与性能/精度直接相关的原始输出：

```
2-body 1-year energy drift: 5.120e-16          ← 1 AU “轨道”，周期约 580 年，代表性弱（见 10）
1-year mixed integration took 3.85s            ← 仅 ship 被积 + 33 星历源
ship-Earth distance after 1 year: 6.755e+06 m
```

`test_real` 的关键输出：11 个行星 live-vs-kernel 误差 0.000 m；Earth trail vs kernel <1e-6 m；mixed warp 到 2 天正确；回退模式 11 ephemeris + 22 integrated 符合预期。

## 6. 基准结果（单线程，`-O2`，GCC 16.2）

基准程序：`D:\toolchains\bench.c`、`bench2.c`（不入库，只链接已构建核心对象）。原始输出摘要：

| 负载 | 实测 |
|---|---|
| **A** 1 年 live 混合（ship 被积，内核开） | **3.85 s**（首次）；重复 3 次 **4.0 / 5.8 / 7.4 s**（机器负载波动） |
| **A** LEO 相对轨道能量漂移（1 年） | **2.884e-4**（受第三体摄动，非纯积分误差） |
| **B** `prediction_compute(90 天)` | **1.00 s**（首次）；重复 1.0 / 1.7 / 1.9 s；5822 点 |
| **B** `prediction_compute(360 天缓存)` | 3.96 s；重复 4.0 / 4.9 / 7.4 s |
| **C** 同 A 但关闭球谐 | 1.89 s（首轮）；重复为 A 的 **48–60%** → 球谐约占 **40–52%** |
| **D** 全 N 体（34 体，点质量，无内核）**3 天** | **0.03–0.06 s** |
| **D2** 回退模式（行星走内核 + 22 卫星被积 + 球谐）**1 天** | **0.20 s**（1 年约 73 s，降级模式可接受） |
| **E** `rtol` 扫描 30 天 LEO（1e-6/1e-8/1e-10/1e-12） | 0.29–0.63 s；最终位置差 1.2 km / 16 m / 302 m / 0 → rtol<1e-8 不再改善轨迹 |
| **F** 孤立 2 体 LEO 1 年能量漂移 | `h_max=100`：**2.161e-4**；`h_max=600`：**2.231e-3**；`h_max=0`：**2.231e-3** |
| 病态用例 | 全 34 体 + 全球谐、1 天：**378 s 仍未走完**（2e6 步上限在 8,546 s 处耗尽）→ 回退/多体模式的鲁棒性风险（见 `08`、`10`） |

**解读**：性能不是重写核心的理由（每年 4 s vs 玩家数小时）；精度瓶颈是 `h_max` 与球谐成本，而不是语言；`test_physics` 的 5e-16 能量数字并不代表游戏工况。

## 7. 复现清单（从零到“能改代码”）

### 7.1 推荐：MSYS2 UCRT64（本机已验证）

```powershell
# 1) 安装 MSYS2（任一方式）到 D:\toolchains\msys64
#    官方安装器 或 解压 msys2-base-x86_64-<date>.tar.xz（Windows tar 不支持 xz，用 7-Zip）
# 2) 确保 D:\tmp 存在（测试的 /tmp 映射）
New-Item -ItemType Directory -Force D:\tmp
# 3) 安装依赖
D:\toolchains\msys64\usr\bin\bash.exe -lc "pacman -Syu --noconfirm; pacman -S --needed --noconfirm make mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-pkgconf mingw-w64-ucrt-x86_64-SDL2 mingw-w64-ucrt-x86_64-SDL2_ttf mingw-w64-ucrt-x86_64-xz"
# 4) 构建测试（注意 -DSDL_MAIN_HANDLED 与 MSYSTEM）
#    见 §3 的脚本
```

### 7.2 Linux / WSL2（项目原生的开发路径）

```bash
sudo apt install build-essential pkg-config python3 \
  libsdl2-dev libsdl2-ttf-dev libgl-dev liblzma-dev libx11-dev \
  libgl1-mesa-dri xvfb
make
make test        # 需要 data/de440s.bsp 等内核 + config/，并在仓库根运行
```

注意：README 的 `apt install libsdl2-dev libsdl2-ttf-dev libgl-dev` **不够**；`-llzma` 需要 `liblzma-dev`，`-lX11` 需要 `libx11-dev`（`docs/01` §1.7）。`res00/res01.dat` 需 `make pack` / `make texpack` 生成（`assets/` 已被 gitignore）。

### 7.3 数据与资产

- `data/` 10 个 SPK 内核（3.35 GiB）：`de440s.bsp` 可从 README 的 JPL URL 获取；其余 9 个来源未记录（`docs/02`、`docs/03` 标注）。没有它们，`test_real` 会走回退路径、真实太阳系玩法退化。
- `assets/` 33 个 DDS（241 MiB）：来源/许可未记录，无纹理时天体使用纯色。
- 本仓库工作副本已带这些文件，但**不在 git 里**；换机/CI 需制品库。

## 8. 未验证项（明确标注）

| 项 | 状态 |
|---|---|
| 原生 Windows 上跑通 GL 3.3 游戏 / 11 个 `--test-*` e2e | ❌ 未验证（headless 无 EGL；需桌面会话/ANGLE） |
| Linux 上 `make test`（含 GL offscreen e2e） | ❌ 未验证（本机无 Linux/WSL） |
| `make release`（`-DPRINCIPIA_RELEASE`）行为/体积 | ❌ 未验证 |
| `make pack` / `make texpack` 产物（需 `assets/`） | ❌ 未在本机执行 |
| Python 数据生成器（`tools/gen_*.py`） | ❌ 未验证（`python3` 未用于生成） |
| SPK 内核时间覆盖（除 J2000 与 2 天外） | ⚠️ `待验证`（`docs/03` 已标） |
| 32 位 / macOS / 大端平台 | ❌ 未验证 |
| 长时间运行的内存/句柄稳定性 | ⚠️ 未测 |

## 9. 本机产物与清理

| 路径 | 内容 | 是否入库 |
|---|---|---|
| `D:\toolchains\msys64` | MSYS2 + 工具链（1.35 GB） | 否（仓库外） |
| `D:\toolchains\bench*.c/.sh`、`build_*.sh`、`run_tests.sh`、`*_results.txt` | 验证脚本与原始数据 | 否（仓库外） |
| `D:\Principia\build\`（26 MB） | `build/msys`（测试目标）、`build/game`（游戏 exe）、`build/warn` 等 | 否（`.gitignore` 的 `build/`） |
| `D:\Principia\settings.json` | 运行游戏时自动生成（语言/热键） | 否（`.gitignore`） |
| `D:\Principia\docs\` | 本文档集 | **是**（唯一新增） |
| `D:\tmp` | 测试的 `/tmp` 映射 | 否 |

## 10. 给维护者的建议（环境相关）

1. 把 `-DSDL_MAIN_HANDLED`（或去 SDL 化）写进 Linux `Makefile` 的测试规则，否则 MinGW/原生 Windows 测试不可用。
2. 测试临时目录改用系统 API（`temp_directory_path` / `env::temp_dir`），不要硬编码 `/tmp`。
3. 在 CI 里加 Linux（gcc/clang）+ Windows（MSYS2）双构建；e2e 用 `xvfb`/Mesa。
4. 把 `build_game.sh` 的链接方式（`gl_load` + `SDL2main` + `liblzma.dll`）固化成 `Makefile.win` 的原生分支或 CMake 预设。
5. 资源/内核进制品库（带 SHA256 清单），避免“clone 后不可运行”。
