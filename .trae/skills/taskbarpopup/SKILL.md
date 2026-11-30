---
name: taskbarpopup
description: TaskbarPopup 项目开发指南，涵盖功能定位、架构、模块地图、构建调试和常见改动流程。当用户要求理解、修改、修复或扩展 TaskbarPopup 的 Windows 任务栏增强功能时使用。不用于其他项目或通用 Win32 问题。
---

# TaskbarPopup 开发指南

本 skill 面向 TaskbarPopup 仓库内的开发任务。完整项目说明见 [项目说明.md](../../../docs/项目说明.md)，用户侧功能见 [README.md](../../../README.md)。

## 项目速览

- Windows 10 / Windows 11 的任务栏增强工具，C++17 + Win32 + GDI+，单 exe、托盘常驻、无第三方运行时；实时玻璃背景需要 Win10 2004+。
- 两大核心能力：
  1. 前台窗口最大化或原生全屏时隐藏系统任务栏，让窗口铺满整块屏幕；
  2. 长按 `Win`（默认 1000 ms）或点击托盘图标，弹出液态玻璃风格的迷你任务栏。
- 迷你任务栏顶部的快捷方式有两种来源，由设置里的 `PinnedSource` 切换：系统任务栏固定应用（默认，读取 TaskBar 文件夹和 Taskband\Favorites）或自定义快捷方式（`Shortcuts`，`.lnk` / `.url` / `.exe` 完整路径，`|` 分隔）；相关逻辑在 `src/pinned.cpp`。
- 配置：`%APPDATA%\TaskbarPopup\settings.ini`（UTF-16 LE + BOM）。
- 诊断日志：`%APPDATA%\TaskbarPopup\debug.log`。
- 许可证 AGPL-3.0，新增依赖前先确认与单文件分发、静态链接兼容。

## 先读这些文件

按任务选择，不要一次读完整仓库：

| 任务 | 必读 |
| --- | --- |
| 全局类型、设置结构、模块接口、跨线程消息 | `src/common.h` |
| 入口、托盘、设置读写、开机自启 | `src/main.cpp` |
| 最大化 / 全屏隐藏任务栏 | `src/fullscreen.cpp`、`src/taskbar_anim.cpp`、`src/desktop_icons.cpp` |
| 长按 Win、快捷键钩子 | `src/hook.cpp` |
| 迷你任务栏布局与交互 | `src/popup.cpp` |
| 快捷方式来源（系统固定应用 / 自定义 `.lnk` / `.url` / `.exe`） | `src/pinned.cpp`、`src/settings_dialog.cpp` |
| 液态玻璃渲染 | `src/glass.cpp` |
| 设置窗口 | `src/settings_dialog.cpp` |
| 托盘隐藏图标 | `src/tray.cpp` |
| 界面翻译 | `src/lang.cpp` |

## 架构与线程规则

主线程只做窗口消息、托盘、计时器和 UI；耗时工作放后台线程，结果用 `PostMessage(WM_APP_*)` 回主线程。

| 执行体 | 职责 | 回主线程消息 |
| --- | --- | --- |
| 主线程 | 窗口消息、托盘、计时器、设置、UI | — |
| 钩子线程 | 长按 Win、组合键、鼠标键快捷键 | `WM_APP_LONGPRESS`、`WM_APP_WINTAP`、`WM_APP_HOTKEY` |
| 任务栏动画线程 | 滑出 / 滑回、自动隐藏开关 | `WM_APP_AUTOHIDE_ON`、`WM_APP_AUTOHIDE_OFF` |
| 桌面图标线程 | 保存 / 恢复桌面图标位置 | 共享状态 + 事件等待 |
| 玻璃截图线程池 | 截背景、模糊、折射预处理 | `WM_APP_SHOT` |
| 应用 / 托盘 / 亮度 / 无线 / 媒体 / 更新线程 | 各自后台查询 | `WM_APP_APPS`、`WM_APP_BRIGHTNESS`、`WM_APP_RADIOS`、`WM_APP_MEDIA`、`WM_APP_UPDATE` |

硬性规则：

- 后台线程不直接操作 `HWND`，也不共享 GDI+ 绘图对象；复制数据后 `PostMessage`。
- 共享可变状态用 `std::atomic` 或 `std::mutex` 保护。
- 新增后台线程必须提供 `*_Stop()`，并在 `Shutdown()` / `wWinMain` 退出路径中调用。
- 修改系统设置（例如自动隐藏任务栏）时必须记录“是否由本程序开启”，只还原自己改过的部分。
- 退出时的 `TerminateProcess` 是刻意保留的：后台线程可能仍持有全局对象，不能依赖静态析构。

## 构建

Windows + Visual Studio 2022：

```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

MSYS2 / MinGW-w64：

```powershell
cmake -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Linux 交叉编译：

```sh
sh build-mingw.sh
TARGET_ARCH=arm64 sh build-mingw.sh
```

版本号默认在 `src/version.h`，可用 `-DTP_VERSION=1.2.3` 或环境变量 `TP_VERSION=1.2.3` 覆盖。CI 见 `.github/workflows/build.yml`。

项目没有自动化测试；修改后必须在 Windows 上手工验证，至少覆盖：

- 启动、托盘图标、左键弹出 / 收起迷你任务栏；
- 长按 Win 弹出、短按 Win 打开开始菜单；
- 最大化隐藏任务栏、窗口铺满、还原后任务栏恢复；
- 桌面图标位置未被破坏；
- 设置即时生效且重启后保留；
- 中文 / English 界面切换；
- 退出后任务栏、桌面图标、自动隐藏状态恢复。

## 常见任务流程

### 理解某个功能

1. 在 `src/common.h` 搜索对应结构体和接口声明。
2. 用接口名找到实现文件，先读文件顶部注释，项目注释通常解释了设计动机。
3. 涉及跨线程时，检查对应的 `WM_APP_*` 消息和 `ApplySettings()` / `*_Configure()`。

### 添加设置项

1. `src/common.h` 的 `Settings` 加字段和默认值。
2. `src/main.cpp` 的 `LoadSettings()` / `SaveSettings()` 加 `[General]` 键。
3. `src/settings_dialog.cpp` 加控件并绑定 `g_settings`。
4. 影响运行时行为时，在 `ApplySettings()` 调用对应模块的配置函数。
5. 新增界面文字用 `Tr(L"...")` 包裹，并在 `src/lang.cpp` 补英文。
6. 影响迷你任务栏外观时，同步 `PopupLook` 与预览逻辑。

### 添加迷你任务栏模块

1. `Module` 枚举在 `kModuleCount` 前新增，并同步默认顺序数组。
2. `src/main.cpp` 的 `kModuleKeys` 加键名，保持旧配置可解析。
3. `ModuleSet` 加显示开关与默认值，更新 `ModuleSetText()` / `ParseModuleSetText()`。
4. `src/popup.cpp` 中补布局测量、绘制、命中测试、交互和自由布局 `FreeBox` 计算。
5. 设置窗口补开关与中英文。
6. 验证顺序布局、自由布局、底部 / 左侧 / 右侧 / 三边模式。

### 修改快捷方式来源

- 设置字段是 `Settings::pinnedSource`（`kPinnedSourceSystem` / `kPinnedSourceCustom`），配置文件键是 `[General] PinnedSource`。
- 系统任务栏模式：`pinned.cpp` 的 `LoadSystemPinned`，读 TaskBar 文件夹的 `.lnk` 和 `Taskband\Favorites` 里的 AUMID。
- 自定义模式：`LoadCustomPinned`，读 `Settings::shortcuts`；`popup.cpp` 的 `BuildTiles` 在自定义模式下只保留这些快捷方式，不追加没添加的已打开窗口，并在末尾加一个 `addShortcut` 格子。
- 迷你任务栏直接增删：`Pinned_BrowseShortcuts` / `Pinned_AddShortcuts` / `Pinned_RemoveShortcut`（`pinned.cpp`，会保存并清缓存）；加号格子走 `ActivateIndex`，右键移除菜单是 `kCmdRemoveShortcut`。
- 设置页的“来源”分段按钮对应 `kSegPinnedSource`；切换后要 `Pinned_ClearCache()` 并 `Popup_Refresh()`。

### 修改隐藏任务栏逻辑

- 入口是 `src/fullscreen.cpp` 的 `Fullscreen_Check()`。
- 先理解 `Stretched`、`Before`、`Hidden`、`Attempt` 四个状态结构。
- 每条“打开自动隐藏”路径都要有配对的“关闭自动隐藏”，并处理资源管理器重启、屏幕变化、崩溃和强制结束。
- 重点回归：单屏 / 多屏、最大化 / 原生全屏 / 还原 / 最小化、Edge / Chrome、桌面图标恢复。

### 修改玻璃外观

- 渲染入口：`src/glass.cpp` 的 `Glass::Capture`、`Prepare`、`Render`。
- 面板布局、配色、动画：`src/popup.cpp`。
- 设置窗口与迷你任务栏共用材质逻辑。
- 调试动画时用 `-DTP_ANIM_SCALE=10` 放慢 10 倍。
- 修改截图、模糊、折射时注意缓存和尺寸变化判断，避免每帧重复计算。

## 代码约定

- 使用 Unicode 宽字符 API，保持 Per-Monitor V2 DPI 感知，坐标按物理像素。
- 注释以中文为主；界面文字写中文，通过 `Tr()` / `TrF()` 翻译。
- 不引入新的第三方运行时依赖；保持单 exe、静态链接。
- 不新增编译警告（MSVC `/W4`，MinGW `-Wall -Wextra`）。
- 改动尽量局限在相关模块，不做无关重构。
- 提交前确认没有修改只读的 `docs/demo` 资源。

## 已知陷阱

- 系统“自动隐藏任务栏”是全局设置，会影响所有显示器；Edge / Chrome 必须依赖它。
- 工作区变化会让桌面重新排列图标，隐藏任务栏前后必须保存和恢复图标位置。
- 管理员权限程序 / 游戏不会把按键交给普通权限钩子，需要以管理员身份运行。
- 托盘图标依赖 UI 自动化和未公开注册表结构，容易受系统版本影响。
- 任务栏被隐藏时 UI 自动化看不到托盘按钮，需要临时露出任务栏的兜底路径。
- 托盘图标、任务栏动画等线程必须能安全退出，否则进程会残留。
- 设置文件必须保持 UTF-16 BOM，避免中文程序名被写成 `?`。

## 完成前检查

- 构建通过，且没有新增警告。
- 受影响的 Windows 手工场景已验证。
- 新增设置项能持久化、能即时生效。
- 新增界面文字有英文翻译。
- 若改动任务栏隐藏或托盘逻辑，额外验证异常退出后的恢复路径。
- 如行为或配置发生变化，同步更新 `docs/项目说明.md` 和 `README.md`（必要时 `README.en.md`）。
