# Scoop Video 的 IINA 风格桌面播放器

目标是让 `scoop run --example demo --release` 成为一个可以日常试播本地文件的示例。用户打开视频后能直接看画面，用鼠标、触控板和键盘控制播放，在同一窗口选片、切片和修改设置。保留 Scoop Video 名称和三平台入口。

## 参考与取舍

| 依据 | 观察 | 落到 demo |
| --- | --- | --- |
| [IINA 官网播放窗口](https://iina.io/img/screenshot.png) | 窗口标题显示文件名，底部悬浮面板的上排左侧是音量，中间是传输控制，右侧是工具，下排是左右时间与细轨道 | 去掉原 demo 常驻工具栏和左下角播放块。使用原生深色窗口、等比黑底视频、双排半透明面板及竖向进度指示 |
| [IINA 1.5 布局说明和截图](https://iina.io/blog/150-release/) | 边栏叠在画面上，布局可以在播放中调整，控制条有浮动和贴边位置 | 右侧播放列表和快捷设置互斥，面板打开时给控制条让出空间。提供位置、显隐、循环和窗口置顶设置 |
| [IINA 功能清单](https://github.com/iina/iina/wiki/Feature-List) | 控制条自动隐藏，列表支持拖入文件、追加与循环 | 多路径参数、系统多选、文件拖放共用一个播放队列。保留片尾手动重播 |
| [IINA 项目说明](https://github.com/iina/iina) 与 [Scoop 控制器](../scoop.ui.video/src/player.scoop) | IINA 使用 mpv，Scoop 已提供控制器、音画同步、视频呈现和原生窗口 | 使用 Scoop 和 AppKit 的公开接口，独立绘制图标和控件。解码、媒体格式和设备能力沿用现有后端 |

复刻范围是桌面本地视频的主窗口和常用交互。没有引入 IINA 的代码、图标或 mpv。网络流、插件、系统画中画、变速、音轨选择等另需后端或系统支持，不在界面放置无效按钮。设置和列表只保留到关闭窗口。

## 布局与行为

- 空窗口显示 Scoop Video 标志、打开文件入口、快捷键和拖放提示。选择器取消保持原状态。打开失败时显示原因，可重新选文件，也能切到队列中的其他项。
- 视频占满客户区，维持源比例。macOS 和 Windows 将画面延伸到窗口顶部。Linux 保留系统标题栏。控制条默认悬浮在下方，窄窗口缩短轨道，侧栏不足以并排时优先展示侧栏。按钮与滑块使用同一份绘制和命中几何。
- 拖动悬浮控制条顶部的手柄或空白处可移动整个面板。按下时确定交互目标，按钮和滑块优先。位移超过 3 个逻辑点时按指针相对起点的偏移移动，松开保存位置，取消时丢弃预览。拖动范围在标题栏下方、侧栏左边，四周留出 8 个逻辑点。相对位置随可用空间缩放，在本次会话内保留。顶部和底部停靠时不接受拖动。
- 播放中静置 2.5 秒后控制条淡出，200 ms 后完全隐藏，同时隐藏窗口内的鼠标光标。移动鼠标或使用播放快捷键会同时唤醒控制条和光标。悬停在控制条或扩展标题栏上、拖动、打开侧栏、暂停和片尾时保持可见。切换状态在画面上短暂反馈。点击右端时间切换总时长和剩余时长。
- 播放/暂停、前后跳转、静音和连续音量都操作当前控制器。时长未知时禁用时间轴。单击跳转，拖动先暂停、显示目标时间，停留 500 ms 后预览，释放后恢复原播放意图，取消则回到原位置。右端取片尾内的最后时刻，避免越过解码区间。
- 打开文件和拖入画面替换队列并从第一项播放，列表中的加号追加且不打断当前项。支持选择、移除和滚动。顺序播放到最后一项时停留，单曲循环重播，列表循环回到首项。失败时等待用户决定，避免坏文件造成循环重试。
- 快捷操作包括主修饰键 + O 打开、空格播放/暂停、左右跳转、上下调音量、M 静音、F 或双击画面全屏、P 列表、S 设置、Esc 优先关闭当前面板再退出全屏。

## macOS 扩展标题栏与延时隐藏

**可行。** 创建窗口时选择 `WindowFrame.System(WindowContentMode.Extended)` 和 `macOSTitlebar { transparent = true }`。Scoop Window 0.1.0 的 Darwin 后端分别映射到 AppKit 的 [fullSizeContentView](https://developer.apple.com/documentation/appkit/nswindow/stylemask-swift.struct/fullsizecontentview) 和 [titlebarAppearsTransparent](https://developer.apple.com/documentation/appkit/nswindow/titlebarappearstransparent)。窗口保留系统标题栏、阴影、缩放、最小化和全屏行为。

1. **画面和输入。** 视频从窗口原点绘制。按 `frameMetrics.contentLayout` 的实际顶部偏移给贴顶控制条、侧栏和提示让位。顶部注册 `WindowHitRole.Caption`，隐藏后仍可拖动。显示时叠加一层透明度逐渐降低的阴影，便于在亮画面上阅读标题。全屏时移除顶部留白，窗口按钮由系统管理。
2. **标题和红黄绿按钮。** [Scoop 平台适配](../scoop.ui.video/examples/demo/platform/darwin/titlebar.scoop) 通过 `setMacOSTitlebar` 切换 [titleVisibility](https://developer.apple.com/documentation/appkit/nswindow/titlevisibility-swift.property)，窗口名称始终保留当前文件名。Scoop 的 `WindowButtons` 控制按钮可用性。[demo 的 AppKit 桥接](../scoop.ui.video/examples/demo/native/darwin/titlebar.m) 在窗口线程短暂借用 `NSWindow`，用 [standardWindowButton](https://developer.apple.com/documentation/appkit/nswindow/standardwindowbutton(_:)) 取得三个按钮并设置 [isHidden](https://developer.apple.com/documentation/appkit/nsview/ishidden)。隐藏后按钮不接受点击。借用当次结束，不保存原生指针。
3. **触发时机。** 标题、按钮与控制条共用一个闲置计时。仅在成功呈现的帧中、显隐发生变化时更新原生窗口。控制条淡出结束时隐藏原生控件，唤醒时立即恢复。关闭「播放时自动隐藏控件」可让它们常驻。欢迎页、打开失败和片尾均保留标题栏控件。

## Windows 标题栏与窗口操作

Scoop Window 的 Windows 后端在 `System(Extended)` 模式下会优先保留系统标题栏按钮的命中区域。为保证按钮隐藏时点击原位置不会关闭窗口，demo 使用 `WindowFrame.Client`。视频从窗口原点绘制，左侧叠加文件名，右侧绘制最小化、最大化或还原、关闭按钮。系统窗口名称仍由 `setTitle` 设置。

[Windows 适配](../scoop.ui.video/examples/demo/platform/windows/titlebar.scoop) 在普通窗口四边通过 [DwmExtendFrameIntoClientArea](https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/nf-dwmapi-dwmextendframeintoclientarea) 各扩展一个物理像素，让 DWM 绘制原生投影。Windows 11 上通过 `WindowsCornerPreference.Round` 请求[系统圆角](https://learn.microsoft.com/en-us/windows/apps/desktop/modernize/ui/apply-rounded-corners)。最大化和全屏时清零扩展边距并请求直角，还原后重新应用。视频布局、标题栏命中区域和控件显隐都独立于这些效果。系统不支持时保留普通客户区，贴靠时的圆角由 Windows 决定。

[标题栏实现](../scoop.ui.video/examples/demo/src/windows.scoop) 使用逻辑坐标。绘制和窗口区域共用一份布局。Scoop 将 `WindowHitRole` 映射到 Win32 的 [WM_NCHITTEST](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-nchittest) 返回值，窗口拖动、按钮捕获和缩放沿用系统行为。悬停或按下按钮时保持显示。播放控件淡出后，标题和三个按钮的区域恢复为普通客户区。窗口四边和四角保留缩放区域，最大化时移除，进入全屏后移除全部标题栏区域。

## 实现边界

1. demo 持有路径队列、当前索引和稳定的 `VideoController`。换源或 macOS 自动切换到 FFmpeg 时更换控制器，沿用音量与静音。使用 `videoPlayer(controller) { showControls = false }` 挂载并处理片尾和错误。回调核对控制器身份，避免过期回调影响新片。
2. 最外层使用 Scoop UI 的 `Element`，先 `context.children()` 呈现视频，再在同一个 Canvas 合成控制条、侧栏和提示。现有 [VideoOverlay](../scoop.ui.video/src/overlays.scoop) 使用隔离的 `saveLayer`，无法直接读取上一层画面。这里对有限区域做背景模糊和深色着色，不回读视频像素，不创建第二个解码器。
3. 输入使用 Scoop 的窗口事件、拖动捕获、原生文件选择器和拖放。绘制与输入共用已呈现的几何。媒体位置在绘制时从控制器读取，不按视频帧重建组件树。超时和图形资源跟随组件释放。切片、取消、关闭窗口须终止待处理的预览。
4. 字幕解析和容器读取由三个[独立的格式库](../README.md#字幕弹幕和多个浮层)提供。demo 先列出内嵌文本轨，再按播放位置向前读 6 秒，剩 3 秒时补读，保留最近 8 秒及仍在显示的对白。跳出范围时取消旧批次并按索引重定位。选中的 `videoOverlay` 复用同一轨道对象，切轨和加载外挂字幕时保留播放进度。
5. demo 用音频时钟驱动播放。开始或跳转后音频先就绪时，最多等 1 秒让第一帧画面追上，期间保留预缓冲的音频。没有音轨时仍按墙钟推进。

## 验收

用 `scoop run --example demo --release -- "/path/to/movie.mp4"` 打开一段超过 5 秒的本地视频。将指针移到画面中央，静置 3 秒后再移到窗口顶端。仓库里的短测试片会在隐藏计时结束前进入片尾，适合检查自动切片和重播。

运行 `scoop test --example demo --release --frozen` 验证队列、拖动、闲置计时和点击区域。macOS 和 Windows 还会创建一个不显示在桌面上的原生窗口。macOS 检查系统按钮数量和客户区尺寸。Windows 检查实际窗口命中结果，命令及 FFmpeg 依赖见 [Windows 运行说明](../README.md#windows)。

Windows 原生窗口测试可通过 SSH 运行。实测 Windows 11 的 SSH 会话位于 Session 0，创建 D3D12 播放窗口时返回 `E_ACCESSDENIED`。验证视频和面板交互时应在已登录的桌面会话中运行。

| 场景 | 应观察到的结果 |
| --- | --- |
| 无参数启动、取消选择、错误路径、重新打开 | 有明确入口和失败原因，取消不清空，正常文件可以恢复 |
| 播放、悬停、静置、暂停、结束 | 窗口和全屏下，控制条完全淡出时光标一起隐藏。光标移出窗口可见，移回画面时控件重新出现。暂停和片尾保持可见 |
| macOS 窗口标题栏 | 播放时静置 3 秒仅剩视频，移回顶部或按播放快捷键时恢复标题和三个原生按钮。显隐期间画面尺寸不变，贴顶面板不遮挡标题。进入和退出全屏后仍可重复 |
| Windows 窗口标题栏 | 视频铺到上边缘。标题可拖动，按钮可操作，隐藏时原按钮区域不触发窗口操作，最大化和全屏时边缘不拦截点击 |
| Windows 11 窗口外观 | 在浅色背景上检查普通窗口的圆角和投影。最大化、全屏时四角铺满，分别还原后圆角和投影恢复。控制条隐藏时窗口外观不变 |
| 拖动悬浮面板 | 可从手柄和空白处横向、纵向、斜向拖动，边界处始终可见。拖动进度和音量不改变面板位置。打开播放列表会让位，关闭后返回原位 |
| 点击、快速拖动、停留、取消、拖到两端 | 目标时间有界，停留预览不会重复触发，释放或取消保留播放意图 |
| 多文件、追加、移除、片尾、循环 | 标题和选中项与实际播放一致，音量与静音跨文件保留，移除末项回到欢迎页 |
| 字幕、切轨和定位 | 同名字幕自动出现。暂停后按 `C` 选择内嵌轨，按 `J` 切轨、`V` 隐藏或恢复字幕。前后跳转后能立即看到对应时间的对白 |
| 缩放、全屏、侧栏、快捷键 | 画面不拉伸，时间与按钮不互相覆盖，侧栏和控制条没有点击穿透 |
| 回归 | demo 单元测试和实际窗口操作，原组件测试，格式检查和冻结依赖 release 构建 |
