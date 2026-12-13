# FFmpeg CPU 解码示例

示例实现 VideoReader / AudioReader，选择普通 FFmpeg CPU decoder，不建立硬件设备上下文。视频经 libswscale 转成 RGBA8，RgbaVideoFrame 在 UI 创建图像；音频经 libswresample 转成 48 kHz 双声道 float32。AsyncVideoDecoder / AsyncAudioDecoder 提供后台读取和有界邮箱。

Linux 安装系统的 FFmpeg 开发包，在 Wayland 会话中直接运行 `scoop run --example software --release -- scoop.ui.video/tests/data/video-audio.mp4`。macOS 安装 FFmpeg 开发头与动态库。清单包含 Apple Silicon / Intel Homebrew 常见头文件目录，其他布局可调整 native.include。程序部署版本须覆盖 SDK 间接依赖，本机 Homebrew FFmpeg 9.1 使用 macOS 27.2。

从工作区根用包含本轮修正的工具链运行：

~~~sh
scoop run --example software --release \
  --library-path /opt/homebrew/opt/ffmpeg/lib --macos-deployment-target 27.2 \
  -- scoop.ui.video/tests/data/video-audio.mp4
scoop run --example software --release \
  --library-path /opt/homebrew/opt/ffmpeg/lib --macos-deployment-target 27.2 \
  -- scoop.ui.video/tests/data/video-audio.mp4 200 80 wall
~~~

后两个数值参数让每次视频 / 音频读取等待指定毫秒数。最后一个参数选同步：

| 参数 | 行为 |
| --- | --- |
| audio（默认） | 跟随音频消费，慢音频时保持媒体时间 |
| wall | 墙钟继续，允许丢弃旧视频及追赶音频 |
| video | 音频领先视频超过 150 ms 时暂停 PCM 消费，让视频追上 |

播放结束打印丢帧与音频等待次数并退出，同时展示移动弹幕和 UI 字幕。软件解码使用 CPU，Canvas / Metal 或 GLES 负责显示。开发命令、sysroot 和 linker 配置见[工作区 README](../../../README.md)。

~~~sh
scoop test --example software --release \
  --library-path /opt/homebrew/opt/ffmpeg/lib --macos-deployment-target 27.2
scoop test --example software --release --ignored \
  --library-path /opt/homebrew/opt/ffmpeg/lib --macos-deployment-target 27.2
~~~

常规测试包括实际 H.264 像素和时间、AAC 采样数与重播、单声道重采样、无音轨 / 打开失败及慢 CPU 视频窗口。显式设备测试覆盖慢音频等待、墙钟追赶和保留 PCM 队列的视频等待策略。
