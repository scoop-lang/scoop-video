# FFmpeg headers

Public headers of libavcodec, libavformat, libavutil, libswscale and libswresample from FFmpeg 9.0.2 ([946fcce07b](https://github.com/FFmpeg/FFmpeg/commit/946fcce07b)), copied unchanged from the gyan.dev shared Windows build. FFmpeg's headers are licensed under the LGPL 2.1 or later.

Windows and macOS builds of the video decoder and subtitle demuxer use these headers. Linux builds use the distribution's development packages. The runtime library majors must match the headers (avcodec 63, avformat 63, avutil 61, swscale 10 and swresample 7).

On macOS the loader looks for the versioned dylibs in the app's Frameworks directory and the architecture's Homebrew ffmpeg prefix. AVFoundation and external text subtitles remain usable without FFmpeg.
