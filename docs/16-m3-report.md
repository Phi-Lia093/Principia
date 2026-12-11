# 16 · M3 验收报告（窗口/UI 骨架 + 设置/i18n/世界管理）

> 日期：2026-12-11。里程碑：M3（[12-reset-plan](12-reset-plan.md) §10）。
> 结论：**M3 通过**。winit/glutin/glow/egui 单窗口可运行；6 个屏幕、设置/热键/语言、世界列表/改名/删除/存档点选择可用；真实 GL 截图基准已生成。渲染器/HUD 留 M4。
> 长期记录：后续里程碑不要删除本文，只在文末追加。

---

## 1. 交付物

| 区域 | 文件 | 说明 |
|---|---|---|
| UI 模型/屏幕 | `crates/ui/src/{model,draw,tests}.rs` | `UiModel`/`Screen`/`Command`；Title/NewWorld/LoadWorld/Saves/Settings/InGame；无头可测 |
| App 外壳 | `crates/app/src/{main,app,gl_setup}.rs` | winit 0.30 + glutin 0.32 + glow 0.16 + egui 0.31；GL 3.3；输入/设置/截图 CLI |
| 世界管理 | `crates/data/src/save.rs` | `world_summary`/`rename_world`/`delete_world` + 测试；UI 删除/改名/存档点选择 |
| 文案 | `lang/{en-US,ru-RU}.ftl` | +44 个 M3 key（两种语言）；缺失 key 回退 en-US |
| 截图基准 | `tests/golden/screenshots/m3_*.png` | 6 张真实 GL 帧（2560×1600，2× DPI） |

## 2. 运行/复现

```bash
# 正常窗口（需要可用 GL 3.3 与桌面会话）
cargo run --release -p principia-app

# 指定数据根/场景
cargo run --release -p principia-app -- --data-dir . --scenario config/v2/scenario.json

# 截图/冒烟（真实窗口 + egui + glReadPixels）
cargo run --release -p principia-app -- --screenshot tests/golden/screenshots/m3_title.png --frames 5 --screen title
cargo run --release -p principia-app -- --screenshot tests/golden/screenshots/m3_settings.png --frames 5 --screen settings
cargo run --release -p principia-app -- --screenshot tests/golden/screenshots/m3_settings_ru.png --frames 5 --screen settings --language ru-RU
cargo run --release -p principia-app -- --screenshot tests/golden/screenshots/m3_ingame.png --frames 5 --screen ingame
```

`--screen` 也用于 staging：`title|new|load|settings|saves|ingame`。

截图（实际 GL 帧，2× DPI）：

![M3 title](../tests/golden/screenshots/m3_title.png)
![M3 settings (en)](../tests/golden/screenshots/m3_settings.png)
![M3 settings (ru)](../tests/golden/screenshots/m3_settings_ru.png)

## 3. 屏幕与交互

- **Title**：New World / Load World / Settings / Quit。
- **New World**：显示场景名/体数/内核数，Start 构建 `principia-sim` 世界进入 InGame，Back 返回。
- **Load World**：列出 `<data-root>/saves/*.pwz`；选择/双击打开 Saves；无存档时显示空状态。
- **Saves**：存档点选择 + Load；世界改名（文本 + Apply）、删除；Back 返回 LoadWorld。
- **Settings**：语言下拉（en-US/ru-RU）即时重载 Fluent；18 个热键动作的 Primary/Secondary 重绑定（点击后按键捕获）；Save 写 `config/v2/settings.json`，Back 丢弃草稿。
- **InGame**：M3 阶段显示世界名/体数/时间（真实太阳系可加载）；3D 渲染与 HUD 是 M4。
- **Esc**：返回上一屏（重绑定状态下取消捕获）；窗口关闭退出。

## 4. 验证

| 检查 | 结果 |
|---|---|
| `principia-ui` 测试 | 6/6（UI key 完整性、导航/回退、世界列表/存档点、重绑定、语言、全屏无头绘制） |
| `principia-app` 测试 | 2/2（热键名映射、存档状态转换） |
| 数据层 | 世界 summary/rename/delete + 原 M2 存档测试全部通过 |
| 真实窗口 | 本机 Windows GL 3.3 可创建窗口/context，截图成功；`--screen ingame` 加载 34 体世界 |
| 截图 | 6 张 M3 基准图，放大后文字/布局正常（ru Cyrillic 正常） |
| fmt/clippy/test | 全工作区 fmt、clippy `-D warnings`、debug/release 测试、release 构建通过 |

**启动基准**（release，Windows，本机）：`--screenshot --frames 5` 从进程启动到写 PNG **0.21–0.24 s**（3 次）。M3 不设 FPS 目标；M4 记录渲染帧时间。

## 5. 决策/偏差

1. **UI 架构**（D021）：纯 `UiModel` + `Command`，app 执行副作用；屏幕/交互可无头测试，M4/M5 复用。
2. **egui 栈锁定**：winit 0.30/glutin 0.32/glow 0.16/egui 0.31（egui 0.38 API/MSRV 变动大，M4 再评估）。
3. **屏幕合并**：计划中的 WorldMenu 合并进 LoadWorld；存档点重命名/删除留 M6。
4. **设置持久化**：Save 按钮显式写盘；语言切换即时但未自动写盘；退出自动保存留 M6（D011 外部设置路径仍为 `config/v2/settings.json`）。
5. **unsafe**：app 的 GL context/surface 创建使用 glutin unsafe API，集中在 `gl_setup.rs`（D021 记录；不影响其他 crate 的 `deny(unsafe_code)`）。
6. **截图**：使用真实窗口 + `glReadPixels`，不是软件 mock；截图分辨率受系统 DPI 影响（本机 2×）。

## 6. 已知限制

- InGame 无 3D 渲染/相机/轨迹（M4）；无 sim 时间推进（M5）。
- LoadWorld 只列 `<data-root>/saves`；仓库不附带 v2 存档，默认空列表（M6 世界管理完成）。
- 设置 UI 只覆盖语言/热键/窗口标题尺寸读取；窗口尺寸修改/分辨率切换未做。
- ru 的 M3 key 已翻译；legacy `.lang` 中剩余字符串仍以 FTL 为准（M7 删除旧文件）。
- Linux/macOS 窗口未在本机验证（CI 只编译）；GL 失败时 app 返回错误并退出（无软件回退，D006 精神）。

## 7. M4 交接

- `principia-render` 接管 InGame 画布，复用 app 的 `glow::Context` 与 egui painter。
- 相机/参考系消费 `tests/golden/frames/`；HUD 用 egui overlay。
- 用 `--screenshot` 做视觉回归（v1 `default.png`/`earth_zoom.png` + M3 基准）。
- 保持 M3 UI/设置/i18n 行为不变；更新 [13](13-decisions-log.md) §3/§4 与本文末尾。
