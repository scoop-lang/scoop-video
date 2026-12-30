# Scoop Video

**scoop.ui.video** 是 macOS、iOS、Linux 和 Windows 的 Scoop UI 视频组件。视频解码、音频解码、同步策略和浮层均有公开接口。macOS 和 iOS 默认通过 AVFoundation 取得 NV12 IOSurface 和音轨 PCM，通过 Canvas / Metal 显示画面；Linux 默认通过 FFmpeg 解码，VA-API 画面通过 DMA-BUF 交给 EGL / GLES 或 Vulkan；Windows 默认通过 FFmpeg D3D12VA 在呈现画面的 D3D12 设备上解码，NV12 平面在 GPU 上复制为纹理，在 Canvas / D3D12 上显示。各平台都通过 scoop.audio 输出音频，也可接入自己的硬件后端或 CPU 软件解码器。

系统视频后端的 GPU 路径面向本地、逐行、8-bit SDR、视频范围 BT.709；Linux 上其余画面由 libswscale 转成 RGBA 显示。软件示例用 FFmpeg 在 CPU 解码，libswscale / libswresample 提供 RGBA8 和 48 kHz 双声道 float32。测试覆盖 H.264、AAC 和 44.1 kHz 单声道 WAV。Demo 用三个独立的格式库读取字幕，通过组件的 overlay 显示。字幕解析、排版和选轨都留在组件之外。

![Windows 11 上的 Scoop Video 播放器，顶部显示文件名和窗口按钮，底部悬浮双排播放控制条](docs/images/demo-windows-11.png)

*Windows 11 实机截图。视频画面延伸到标题栏，悬浮控制条可在窗口内拖动。*

## 运行与依赖

以下命令从仓库根目录运行，建议安装[官网最新版 Scoop](https://scoop-lang.org/)。Windows 请用[一键构建脚本](#windows)，Linux 请先[安装系统开发包](#linux)。macOS 的应用包已包含 FFmpeg。从源码运行时，使用 FFmpeg 解码、读取内嵌字幕、运行完整测试和打包都需要[安装 FFmpeg 9](#macos)。

~~~sh
scoop run --example demo --release
scoop run --example demo --release -- scoop.ui.video/tests/data/video-audio.mp4
scoop run --example demo --release -- scoop.ui.video/tests/data/video.mp4 scoop.ui.video/tests/data/video-audio.mp4
~~~

Demo 采用 IINA 风格的双排浮动控制条。可多选、拖入或从命令行传入本地文件。按 `P` 打开播放列表，`C` 打开字幕面板，`S` 调整控制条位置、自动隐藏和循环模式。点击右端时间切换总时长与剩余时间，拖动进度条停留半秒可预览。

拖住悬浮面板顶部的短横条或面板空白处，可在窗口内自由移动。拖动时按 `Esc` 撤销。面板会避开标题栏和侧栏，切换全屏或缩放窗口后保持相对位置。选择顶部或底部停靠时，面板固定在对应边缘。

播放时静置 2.5 秒后控件开始淡出。macOS 和 Windows 的画面都延伸到标题栏下，文件名和窗口按钮随控制条隐藏。移动指针或操作播放快捷键即可恢复。暂停、片尾、操作控件和打开侧栏时保持显示。Linux 使用系统标题栏。

| 操作 | 快捷键 |
| --- | --- |
| 打开文件 | `⌘O` / `Ctrl+O` 或 `O` |
| 播放、暂停、重播 | 空格 |
| 字幕面板、显示或隐藏字幕、切换到下一轨 | `C`、`V`、`J` |
| 跳转 5 秒、切换上一项或下一项 | 左右方向键、`Shift` + 左右方向键 |
| 音量、静音 | 上下方向键或滚轮、`M` |
| 全屏、退出 | `F` 或双击画面，`Esc` 优先关闭侧栏再退出全屏 |

[交互设计与调研](docs/IINA-DEMO.md) · [Demo 源码](scoop.ui.video/examples/demo/src/main.scoop) · [打包 Demo](#打包-demo)

### 字幕

打开视频时，Demo 在后台查找同目录下的 UTF-8 字幕。比如 `film.mp4` 会匹配 `film.srt`、`film.zh-Hans.ass` 和 `film.en.ssa`。默认优先使用手动指定的文件，然后是同名字幕、带语言后缀的字幕，最后选择内嵌默认轨或第一条可用轨。可以把字幕直接拖到正在播放的窗口，或在字幕面板点「载入字幕…」。仅加载字幕会保留播放位置，字幕文件不会进入播放列表。

~~~sh
scoop run --example demo --release -- film.mp4 translations/zh.srt
~~~

支持 MP4 的 `mov_text`（tx3g）以及 MKV 中的 SubRip 和 ASS/SSA 文本轨。字幕面板显示轨道编号、格式和标题或语言。Demo 保留换行、重叠对白和常用 ASS 样式，包括对齐、主色、粗体、斜体与行首覆盖标签。复杂动画、矢量绘图、卡拉 OK 特效和内嵌字体尚未实现。暂不支持 SUB/IDX、WebVTT 和位图字幕。

打开大文件时，按 `C` 即可在读取轨道信息后选轨，无需等到整片扫描结束。Demo 按播放位置向前预读 6 秒，保留最近 8 秒的对白。跳出当前范围时，后台读者根据容器索引重新定位，暂停时填满当前范围就停止读取。

### macOS

~~~sh
brew install ffmpeg
scoop run --example demo --release -- film.mp4
scoop run --example demo --release -- --ffmpeg film.mp4
scoop run --example demo --release -- --system scoop.ui.video/tests/data/video.mp4
~~~

Demo 默认先用 AVFoundation。视频轨无法解码、首帧前发生错误或 1.5 秒仍未交付画面时，自动改用 FFmpeg 的 CPU 音视频解码器。FFmpeg 可用时，MKV 直接使用该后端。`--ffmpeg` 和 `--system` 只在首个参数位置生效，可分别固定软件后端和系统后端。

运行时优先从应用的 `Contents/Frameworks` 加载 FFmpeg 9，再尝试 Homebrew 的 `/opt/homebrew/opt/ffmpeg/lib`（Apple Silicon）或 `/usr/local/opt/ffmpeg/lib`（Intel）。[打包后的应用](#打包-demo)在没有 Homebrew 的 Mac 上也能使用 FFmpeg。从源码运行且没有安装 FFmpeg 时，AVFoundation 和外挂 SRT、ASS、SSA 仍可用。

### iOS 与模拟器

支持 ARM64 真机 `aarch64-apple-ios` 和 Apple Silicon 模拟器 `aarch64-apple-ios-sim`。用 Xcode 和 iOS 17.4 或更高的部署版本构建宿主。新建项目可用 `scoop-ios` 0.2.0 的默认配置。已有项目请核对 `ios/App.xcconfig` 中的 `IPHONEOS_DEPLOYMENT_TARGET`。

在应用中使用下方的 [VideoController 和 videoPlayer](#组件与控制器)。AVFoundation 提供视频帧和音轨，Metal 显示 NV12 画面。音频输出使用 `scoop.audio`，宿主管理 `AVAudioSession` 的类别和激活状态。iOS 构建不包含桌面 Demo 和 FFmpeg 后端。

在 macOS 上编译并链接组件与字幕库的测试程序可运行以下命令。

~~~sh
scoopup target add aarch64-apple-ios aarch64-apple-ios-sim --skip-docs
for target in aarch64-apple-ios aarch64-apple-ios-sim; do
  scoop test --target "$target" --ios-deployment-target 17.4 --release --no-run \
    -p scoop:scoop.ui.video -p scoop:scoop.video.srt -p scoop:scoop.video.ass
done
~~~

在已启动且支持 Metal 的模拟器上，下面的命令会运行组件测试，检查首帧、跳转后的画面和音轨解码。测试事件写入临时目录中的 `events.jsonl`。

~~~sh
events=$(mktemp -d)
SIMCTL_CHILD_SCOOP_TEST_RUN_DIR="$events" SIMCTL_CHILD_TMPDIR="$events" \
  xcrun simctl spawn booted "$PWD/target/aarch64-apple-ios-sim/release/scoop/scoop.ui.video/tests/scoop.ui.video"
~~~

### Linux

Linux GNU x86-64 和 ARM64 需要 FFmpeg、EGL / GLES、Vulkan 和 GTK 4 的开发包。仅安装 `ffmpeg` 命令行工具会缺少编译所需的头文件和链接库。以 CI 使用的 Ubuntu 26.04 为例，先安装依赖，再构建 Demo。

~~~sh
sudo apt-get update
sudo apt-get install -y build-essential pkg-config \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  libgtk-4-dev libadwaita-1-dev libdbusmenu-glib-dev libegl-dev libgles-dev libvulkan-dev \
  libfontconfig-dev libfreetype-dev libx11-dev libxkbcommon-dev
scoop build --example demo --release --locked
~~~

在 Wayland 桌面中运行示例，窗口主题跟随系统。远程测试时可在命令前指定当前用户已登录桌面的显示套接字，例如 `WAYLAND_DISPLAY=wayland-0`。

~~~sh
scoop run --example demo --release -- scoop.ui.video/tests/data/video-audio.mp4
~~~

播放时跟随 `scoop.surface` 选中的 GPU 和绘图后端。可用 `SCOOP_RENDERER=gles` 或 `SCOOP_RENDERER=vulkan` 单独验证。两条路径都在对应的 DRM render node 上打开 VA-API，通过 DMA-BUF 传递 NV12 帧。

- EGL / GLES 直接采样两个 EGLImage。
- Vulkan 在同一条图形队列上把两个平面复制到 R8 和 RG8 纹理，再由 Skia 采样。复制在 GPU 上完成。应用运行时按需加载 Vulkan。

缺少匹配的 VA-API 驱动、设备无法导入 DMA-BUF 或编码不受支持时保留软件路径。10-bit、4:4:4、全范围、隔行或其他矩阵的画面由 CPU 转换。

在支持 H.264 硬解和 DMA-BUF 导入的 Wayland 桌面上，可以分别验证两种后端。该测试要求窗口使用指定后端，播放至片尾，且每一帧都来自 VA-API。任何软件帧都会使测试失败。

~~~sh
for backend in gles vulkan; do
  SCOOP_RENDERER="$backend" \
    scoop test scoop.ui.video --release --ignored --filter VaapiWindowTest || exit 1
done
~~~

GNOME 锁屏或窗口不可见时合成器不会发送帧回调。无桌面环境运行窗口测试时，可额外安装 Weston 和 Mesa 软件渲染驱动。下面的命令在子 shell 中启动临时 Wayland 会话。

~~~sh
sudo apt-get install -y weston libgl1-mesa-dri mesa-vulkan-drivers
(
  XDG_RUNTIME_DIR=$(mktemp -d) || exit 1
  export XDG_RUNTIME_DIR
  export WAYLAND_DISPLAY=wayland-test GDK_BACKEND=wayland LIBGL_ALWAYS_SOFTWARE=1
  weston --backend=headless --renderer=gl --socket="$WAYLAND_DISPLAY" --idle-time=0 --refresh-rate=120000 &
  pid=$!
  trap 'kill "$pid" 2>/dev/null; wait "$pid" 2>/dev/null; rmdir "$XDG_RUNTIME_DIR"' EXIT
  for i in $(seq 1 100); do
    [ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ] && break
    sleep 0.1
  done
  [ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ] || exit 1
  scoop test --workspace --release
)
~~~

`--idle-time=0` 防止 Weston 空闲后停发帧回调。默认刷新率约 40 Hz，用于 60 fps 素材时需要提高。

### Windows

Windows x64 需要安装 Visual Studio 的「使用 C++ 的桌面开发」工作负载和 Windows SDK，并将 Scoop 语言工具链的 `sco.exe` 加入 `PATH`。在 PowerShell 5.1 或 7 中运行[构建脚本](scripts/build-windows.ps1)，无需预装 FFmpeg。

~~~powershell
.\scripts\build-windows.ps1
.\build\windows\VideoDemo.exe .\scoop.ui.video\tests\data\video-audio.mp4
~~~

脚本先检查环境变量 `FFMPEG_DIR` 和 Windows 包管理器 Scoop 的 `ffmpeg-shared\9.0.2` 安装目录。找不到可用版本时，脚本会下载与[仓库头文件](scoop.ui.video/third_party/ffmpeg/README.md)匹配的 [FFmpeg 9.0.2 共享构建](https://github.com/GyanD/codexffmpeg/releases/tag/9.0.2)，校验 SHA-256 后解压到 `build\deps`，后续构建复用缓存。

脚本只把五个 `.dll.a` 导入库放入 `build\windows\lib`，通过 `--library-path` 传给 `sco.exe`，避免与同名 `.lib` 冲突。运行播放器时，将 `VideoDemo.exe` 和同目录的五个 DLL 放在一起即可，无需修改系统 `PATH`。

~~~powershell
# 构建并运行 Demo 测试
.\scripts\build-windows.ps1 -Test

# 使用已解压的共享构建，目录下应有 bin\*.dll 和 lib\lib*.dll.a
.\scripts\build-windows.ps1 -FFmpegDir 'D:\SDKs\ffmpeg-9.0.2-full_build-shared'
~~~

`-UsePinnedFFmpeg` 跳过本机安装，使用与 CI 一致的下载包或缓存。`-Frozen` 只限制 Scoop 使用已缓存的锁定依赖，首次构建请省略该选项。

播放器用 Skia 的 `ID3D12Device` 创建 D3D12VA 解码设备。能由 NV12 着色器显示的画面在 Skia 的队列上等待解码 fence 后，把亮度和色度平面复制成 R8 / RG8 纹理再采样，画面不经过内存；其余画面（10-bit、4:4:4、全范围、隔行或其他矩阵）从 GPU 取回后由 libswscale 转成 RGBA。设备不支持视频解码时自动使用 CPU 解码。

### 打包 Demo

先用 `scoop install scoop:scoop-bundle:0.2.0` 安装打包工具，Windows 将命令中的 `scoop` 换成 `sco`。三个桌面平台共用 [Bundle.toml](scoop.ui.video/examples/demo/Bundle.toml)。在目标系统上准备好上面的构建依赖后，从仓库根目录运行对应命令。打包工具会构建 release 版本，并打印 `target/bundle/` 下的完整产物路径。

| 平台 | 打包命令 | 产物 |
| --- | --- | --- |
| macOS | `scripts/bundle-macos.sh --locked` | `Scoop Video.app` |
| Ubuntu 26.04 x86-64 | `scoop bundle scoop.ui.video/examples/demo --locked` | `video-demo_0.2.0-1_amd64.deb` |
| Ubuntu 26.04 ARM64 | `scoop bundle scoop.ui.video/examples/demo --locked` | `video-demo_0.2.0-1_arm64.deb` |
| Windows x64（PowerShell） | `.\scripts\build-windows.ps1 -Bundle` | `video-demo-0.2.0-x86_64.exe` |

- **macOS** [打包脚本](scripts/bundle-macos.sh)从 `brew --prefix ffmpeg` 或环境变量 `FFMPEG_DIR` 指定的安装目录取库。脚本在 `build/macos` 准备五个动态库的实体文件与随附的许可文件，再调用 `scoop bundle` 收集间接依赖、改写加载路径并生成适合本机测试的 ad-hoc 签名。请使用脚本完成准备和打包。
- **Ubuntu** 打包前额外运行 `sudo apt-get install -y patchelf dpkg imagemagick`。在产物目录用 `sudo apt install ./video-demo_0.2.0-1_amd64.deb` 安装，APT 会一并安装运行库。安装后可从应用菜单启动 Scoop Video，或运行 `video-demo`。其他发行版需按其 FFmpeg 等库的 ABI 调整 `bundle.linux.deb.depends`。
- **Windows** 脚本先链接 FFmpeg，再将播放器、五个 DLL 和共享构建提供的许可证与说明文件打进当前用户的 NSIS 安装包。脚本优先使用 `PATH` 中的 `makensis.exe`，缺少时下载 NSIS 3.13，校验 SHA-256 后缓存到 `build\deps`。普通构建无需 NSIS。

### 组件依赖

在应用的 `Cone.toml` 中按需添加依赖。视频组件会自动引入支持 iOS 的 `scoop.audio` 0.2.0。

~~~toml
[dependencies]
"scoop:scoop.ui.video" = "0.2.0"
"scoop:scoop.video.srt" = "0.2.0"
"scoop:scoop.video.ass" = "0.2.0"
# Desktop only, for embedded subtitles
"scoop:scoop.video.tracks" = "0.2.0"
~~~

## 组件与控制器

~~~scoop
import scoop.platform.fs.Path
import scoop.ui.*
import scoop.ui.video.*

class Movie(private val source: Path, scope: ComponentScope) : Component(scope) {
    public override fun render(): View = videoPlayer(source)
}
~~~

同一路径重新渲染保留播放位置，换路径从头播放。需要独立控件时保留 VideoController(source, autoPlay = false)，用 videoPlayer(controller) 挂载。同一控制器同一时刻只能挂载到一个视图，在 UI 线程操作。

时长已知且为正时，可点击内置进度条跳转。按住拖动时音频暂停，滑块跟随指针，停留 500 ms 即可在主画面预览。松开后立即从选定位置继续播放或保持原来的暂停状态。取消拖动会恢复原位置和播放状态。

| API | 行为 |
| --- | --- |
| play()、pause()、toggle() | 挂载前可设置播放意图；片尾 play() 从零重播 |
| seek(Duration) | 重定位两个解码器，清理旧帧；暂停时也能显示新预览。负位置报错，已知时长内做截断 |
| position、duration、progress、snapshot | 媒体时间、可选时长、0～1 进度及音画 / 等待状态快照 |
| droppedVideoFrames | 本次挂载期间播放器和异步解码器丢弃的视频帧数 |
| volume、muted | 0～1 的有限线性增益与显式静音；静音和无音轨不要求音频设备 |
| syncPolicy | 下一次播放更新使用自定义同步决策 |
| options 的 showControls、autoFocus | 内置控件与初始焦点 |
| options 的 onFrame、onEnded、onError | UI 线程回调。错误收到原因字符串，默认交给宿主处理 |

路径形式的 options 可更新音量、静音、同步和浮层；调用方持有控制器时直接设置控制器。解码器工厂在挂载时选择。

## 系统与自定义解码

控制器构造参数和路径形式的 options 提供 videoDecoder / audioDecoder 工厂，默认分别为 SystemVideoDecoder / SystemAudioDecoder。AVFoundation 根据系统能力选择视频解码实现；调用方可替换成自己的实现。

| 接口 | 责任 |
| --- | --- |
| VideoDecoder | UI 线程立即返回 Pending、Frame、Ended 或 Failed；处理目标时间、跳转序号和丢帧界限 |
| VideoFrame | 真实时间戳、尺寸、绘制和关闭；返回后所有权转给播放器 |
| ImageVideoFrame | 包装在呈现线程创建的普通 Image |
| RgbaVideoFrame | 后台交付 RGBA 字节，首次绘制时在 UI 创建图像；未呈现的帧可直接丢弃 |
| AudioDecoder | 查询音轨状态，按请求启动 / 停止，立即提供已有的 48 kHz 双声道 PCM |
| VideoReader / AudioReader | 可阻塞的读者，由 AsyncVideoDecoder / AsyncAudioDecoder 在专用线程执行 |

异步视频读者按 RGBA 帧大小和 96 MiB 的参考预算预读 2～12 帧。异步音频读者和 AVFoundation 音频读者以 2 秒 PCM 或 128 块为预读阈值。AVPlayer 的首选前向缓冲时长为 5 秒。慢解码返回 Pending，重定位时丢弃旧序号的结果。播放轮询和暂停不等待解码，异步 close 在锁外等待当前读取及清理。

[完整接口](scoop.ui.video/src/decoding.scoop) · [真实 FFmpeg 读者](scoop.ui.video/examples/software/src/readers.scoop) · [软件示例](scoop.ui.video/examples/software/README.md)

桌面应用可通过 `ffmpegAvailable()` 检查运行库，并用现有工厂显式选择软件解码。Linux 和 Windows 上默认的系统解码器仍优先使用 GPU。

~~~scoop
val player = VideoController(
    source,
    videoDecoder = { context -> ffmpegVideoDecoder(context) },
    audioDecoder = { path -> ffmpegAudioDecoder(path) }
)
~~~

## 同步策略

syncPolicy(PlaybackSyncContext) 返回 PlaybackSyncDecision。上下文含墙钟候选时间、音频消费时间、视频帧时间、时长、运行 / 等待状态和丢帧数；决策指定媒体位置、是否推进、视频丢帧界限、音频追赶界限和独立的 audioAdvancing。

- audioClockSync 默认跟随音频消费，欠载时保持媒体时间；静音 / 无音轨时使用单调时钟。
- wallClockSync 继续墙钟，丢弃迟到视频，让旧音频追赶。
- 自定义策略可暂停 PCM 消费并保留队列，让慢视频追上，也可独立控制音频和视频的推进。

设备输出队列容量为 250 ms。默认同步策略在启动或缓冲耗尽后等待约 100 ms 的 PCM，片尾剩余部分可直接播放。UI 仅用 tryWrite，短写保留余部。时间空隙补静音，重叠样本裁去，EOF 后按已知视频时长补尾。consumedFrames 是混音器取走的位置，设备与显示器仍有延迟。[音频合同](docs/audio.md) · [同步 API](scoop.ui.video/src/synchronization.scoop)

## 字幕、弹幕和多个浮层

下列 Cone 均可独立使用，无需依赖 `scoop.ui.video`。Registry 上的 SRT 和 ASS 解析器是纯 Scoop 库，无原生依赖，也不限制目标平台。读取内嵌字幕的 `scoop.video.tracks` 可直接从 Registry 安装，支持 macOS、Linux 和 Windows，运行时需有 FFmpeg。时间区间包含起点、不含终点。[Demo 加载与选轨](scoop.ui.video/examples/demo/src/subtitles.scoop) 和 [绘制](scoop.ui.video/examples/demo/src/captions.scoop) 展示了如何将格式数据关联到播放快照。

| 库 | 主要接口 |
| --- | --- |
| [scoop.video.srt](scoop.video.srt/src/srt.scoop) | `parseSrt(text)` 返回时间和原始文本，`srtPlainText(text)` 处理常见标签与转义 |
| [scoop.video.ass](scoop.video.ass/src/ass.scoop) | `parseAss(text)` 解析 ASS/SSA 脚本，`AssScript(header).packet(start, end, text)` 解析 MKV 对白包 |
| [scoop.video.tracks](scoop.video.tracks/src/tracks.scoop) | `SubtitleTrackReader(path)` 先提供轨道元数据和脚本头，支持 `seek` 和 `readUntil` 分批读取。用 `use` 关闭读者。需要完整字幕时可用 `readSubtitleTracks(path)`。两种读取均应放在后台线程 |

VideoPlayerOptions.overlays 是按顺序叠加的 VideoOverlay 列表。每层可为 Canvas 回调或普通 UI View，分别配置 opacity 和 BlendMode。VideoOverlayContext 提供控制器、媒体快照、视口和等比缩放后的视频矩形。

~~~scoop
import scoop.graphics.*

public fun decoratedPlayer(player: VideoController, subtitles: View): View =
    videoPlayer(player) {
        overlays.add(videoOverlay(
            { canvas, info ->
                val x = (info.snapshot.position.inWholeMilliseconds % 1000L).toDouble()
                canvas.drawRect(Rect(x, 24.0, 100.0, 20.0), Paint(Color.White))
            },
            opacity = 0.8
        ))
        overlays.add(videoOverlay(subtitles, opacity = 0.9))
    }
~~~

每层独立保存 / 恢复 Canvas 状态并裁剪到视口，普通 View 保留挂载、状态、输入和焦点语义。内置控件最后绘制。字幕 View 可通过 onFrame 更新状态；软件示例同时展示移动弹幕和 UI 字幕。[浮层 API](scoop.ui.video/src/overlays.scoop)

## 示例与验证

| 成员 | 用途 |
| --- | --- |
| scoop.ui.video | 组件、解码接口、系统后端、同步和浮层 |
| examples/demo | IINA 风格本地播放器、字幕、播放列表与快捷设置（macOS、Linux、Windows） |
| examples/ui | 4K60 采集、CSV 和单帧 Metal capture（macOS） |
| examples/software | FFmpeg CPU 音视频解码与可选同步策略（macOS、Linux、Windows） |

~~~sh
scoop build --workspace --release
scoop test --example demo --release --frozen
scoop test --workspace --release
scoop test --workspace --release --ignored
~~~

软件示例需要 FFmpeg 开发 SDK。Linux 使用系统开发包，命令不需要额外参数。macOS 还需要匹配 SDK 的最低部署版本；本机 SDK 的部分间接依赖要求 macOS 27.2，完整构建和软件测试使用：

~~~sh
scoop build --examples --release \
  --library-path /opt/homebrew/opt/ffmpeg/lib --macos-deployment-target 27.2
scoop test --example software --release \
  --library-path /opt/homebrew/opt/ffmpeg/lib --macos-deployment-target 27.2
scoop test --example software --release --ignored \
  --library-path /opt/homebrew/opt/ffmpeg/lib --macos-deployment-target 27.2
~~~

旧安装用户使用开发 scoop，并添加上文的 sysroot、scoopc 和 linker 参数。普通窗口测试使用独立进程，设备用例显式选择。用 `sh scripts/make-audio-clips.sh` 重建音频素材，用 `sh scripts/make-subtitle-clips.sh` 重建带字幕轨的 MP4 和 MKV 测试片。

2026-12-12 本机 macOS AArch64 release 验证覆盖系统音轨和 NV12、CPU 解码、慢解码、暂停 / 跳转 / 重播 / 换源、失步策略及多层混合，结果见[实现设计](docs/PLAYBACK-DESIGN.md)。原始日志保存在仓库外。

[UI 采集](docs/ui-trace.md) · [独立 Skia 基线](docs/skia-trace.md)

## CI 与 registry 发布

CI 和 Release 每次运行都从[官网发行索引](https://release.scoop-lang.org/latest.toml)读取一次最新版本，测试、打包和发布共用这一版 Scoop。CI 先用 `pm resolve` 根据当前工具链调整工作目录里的 `Cone.lock`，优先沿用兼容的依赖版本。随后用 `pm fetch --locked` 下载对应平台的原生库，再以 `--frozen` 构建和测试。

[CI](.github/workflows/ci.yml) 在 PR 和推送到 `main` 时运行。Linux x86-64 作业检查格式，在 Linux 和 Wasm GC 上运行 SRT 和 ASS 解析器测试。只改动这两个纯 Scoop 库、根 README 或 CI 工作流时，CI 只使用 Linux。涉及原生组件、公共构建输入或无法判断范围时，CI 在 Linux x86-64 和 ARM64、macOS ARM64 和 Windows x64 上验证原生组件与演示应用。

- Linux 用 headless Weston 和 Mesa 运行窗口播放、进度条交互、Vulkan 双平面复制及着色器测试。
- macOS 和 Windows 运行 FFmpeg 字幕轨道读取测试和不依赖 Metal 或 D3D12 设备的解码测试。Windows 还使用与仓库头文件匹配的 FFmpeg 9.0.2 运行软件解码测试。
- macOS 作业还交叉编译并链接 iOS 真机和模拟器的视频组件测试。模拟器播放测试在本机检查 AVFoundation 定位前后的 Metal 像素。
- 真实音频输出设备用例保留为本地 `--ignored` 测试。

CI 用 Scoop PM 为 `scoop.ui.video`、`scoop.video.srt`、`scoop.video.ass`、`scoop.video.tracks` 分别生成独立的候选源码包和索引，复用 `scoop-base-cones` 的脚本在本地模拟 S3 发布、重试和冲突。可以从 Actions 下载 `registry-candidate`。SRT 和 ASS 标签只使用 Linux 验证和打包。手动运行 [Release](.github/workflows/release.yml) 并输入形如 `scoop/scoop.ui.video/v0.2.0` 的标签，可为所选 Git ref 预演打包。预演不读取发布凭据，也不写入 R2。

正式发布前，在仓库 **Settings → Secrets and variables → Actions** 配置 secrets `R2_ACCESS_KEY_ID`、`R2_SECRET_ACCESS_KEY` 和 variables `R2_ENDPOINT_URL`、`R2_BUCKET_NAME`。空值或 `REPLACE_ME` 会阻止上传。

先将根 [Cone.toml](Cone.toml) 中的工作区版本和本地依赖版本一起更新，刷新 `Cone.lock` 并合入 `main`。在对应提交上推送与包版本一致的标签，例如发布 `0.2.0` 时运行以下命令。

~~~sh
for name in scoop.ui.video scoop.video.srt scoop.video.ass scoop.video.tracks; do
  tag="scoop/$name/v0.2.0"
  git tag "$tag" && git push origin "refs/tags/$tag" || exit 1
done
~~~

只有推送版本标签才会发布。Release 复用同一提交在 `main` 上通过的 push CI，未查到时重新运行完整测试。标签与实际包坐标一致且验证通过后，发布作业上传本次的候选包、写入版本详情、更新单包索引并同步 Registry 的 `packages.json` 搜索目录。发布工具保留手动部署的 `index.html`。同版本的相同内容可安全重试，内容冲突时停止发布。
