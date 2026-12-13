# 视频音轨与 Scoop 音频输出

scoop.audio 提供默认设备、PCM 有界队列、混音及消费进度，scoop.ui.video 提供压缩音轨解码、播放编排和同步。默认音频解码器使用 AVFoundation，也可通过 AudioDecoderFactory 接入自己的 AudioDecoder，或用 AsyncAudioDecoder 承接阻塞的 AudioReader。

## 音轨、PCM 与生命周期

- 默认读取第一条音轨，输出 48 kHz 双声道交错 float32。无音轨与查询中分别为 Missing / Pending，实际解码错误为 Failed。
- 播放用 AudioOutput / AudioStream。系统视频播放器保持静音，并在媒体就绪时禁用其音轨。无音轨或显式静音不打开 scoop.audio 输出设备。
- 队列容量为 100 ms。UI 只用 tryWrite，保留短写余部，不等待解码或队列空间；异步读者最多保留一个 PCM 块。
- PCM 时间空隙补静音，重叠部分裁去，已知视频时长下补足音轨尾段。块必须包含完整立体声帧且时间向前。
- volume 是 0～1 的有限线性增益，作用于后续提交的样本。muted 关闭流与输出，取消静音从当前媒体位置继续。
- 用户暂停冻结媒体位置并丢弃未消费 PCM；继续、跳转和重播重新定位读者。策略的 audioAdvancing = false 使用流的暂停 / 恢复，保留队列及读者。
- 换源、卸载和失败释放输出与解码器。异步关闭等待当前有限读取结束及后台收尾，迟到结果不交付给旧播放。

## 失步与慢解码

PlaybackSyncDecision 控制媒体时间、推进、视频丢帧界限、音频追赶和音频消费。audioAdvancing 默认等于 advancing，也可独立设置。

audioClockSync 跟随 consumedFrames，欠载时保持媒体时间。wallClockSync 保持墙钟并丢弃过时数据。自定义策略可保留音频队列，让慢视频追上，或继续视频同时暂停音频。音频追赶关闭旧流并从新的位置提交，保留正在工作的读者，避免每次欠载都重新打开解码器。

consumedFrames 是混音器已取走的位置，设备缓冲与显示器还有延迟。这里的合同是媒体时间与有界供样，应用可在自己的策略中补偿已知延迟。

## 依赖与验收

根清单 override 指向 ../scoop-base-cones/src/scoop.audio。本轮为 PCM 流增加保留队列的 pause() / resume()，沿用 miniaudio 节点控制，没有增加输出后端或通用资源框架。

release 用例验证双声道 AAC、44.1 → 48 kHz、时间范围重读、关闭与重播。离线混音验证短写、暂停时不消费及其他声部继续。真实设备和 FFmpeg 窗口验证音频时钟、墙钟追赶及自定义视频等待策略。原始日志保存在仓库外。
