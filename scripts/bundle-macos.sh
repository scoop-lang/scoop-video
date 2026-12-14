#!/bin/sh
set -eu

cd "$(dirname "$0")/.."
prefix=${FFMPEG_DIR:-$(brew --prefix ffmpeg)}
stage=build/macos
mkdir -p "$stage/ffmpeg-notices"

# Homebrew's major-version names are symlinks. Give scoop-bundle real
# Mach-O files so it can relocate and sign their entire dependency graph.
for lib in avformat.63 avcodec.63 avutil.61 swresample.7 swscale.10; do
    name="lib$lib.dylib"
    if [ ! -f "$prefix/lib/$name" ]; then
        echo "Missing $prefix/lib/$name. Install FFmpeg 9 or set FFMPEG_DIR." >&2
        exit 1
    fi
    install -m 755 "$prefix/lib/$name" "$stage/$name"
done
for notice in "$prefix"/LICENSE* "$prefix"/COPYING*; do
    if [ -f "$notice" ]; then
        install -m 644 "$notice" "$stage/ffmpeg-notices/"
    fi
done

exec scoop bundle scoop.ui.video/examples/demo "$@"
