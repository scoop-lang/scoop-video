#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
video="$root/scoop.ui.video/tests/data/video.mp4"
data="$root/scoop.video.tracks/tests/data"
mkdir -p "$data"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# Use the same text for SubRip and tx3g, including a style and a clear gap.
cat > "$tmp/test.srt" <<'SRT'
1
00:00:00,125 --> 00:00:00,500
<i>Hello</i>
字幕

2
00:00:00,750 --> 00:00:00,975
Second
SRT
cat > "$tmp/test.ass" <<'ASS'
[Script Info]
ScriptType: v4.00+
PlayResX: 320
PlayResY: 180
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding
Style: Main,Arial,26,&H0000FFFF,&HFF,&H0,&H0,-1,0,0,0,100,100,0,0,1,1,0,8,10,10,10,1
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 2,0:00:00.10,0:00:00.90,Main,,0,0,0,,{\an7}Hi, there\N世界
ASS

ffmpeg -v error -y -i "$video" -i "$tmp/test.srt" \
  -map 0:v -map 1 -c:v copy -c:s mov_text -metadata:s:s:0 language=zho \
  -fflags +bitexact "$data/timed.mp4"
ffmpeg -v error -y -i "$video" -i "$tmp/test.srt" -i "$tmp/test.ass" \
  -map 0:v -map 1 -map 2 -c copy -metadata:s:s:0 language=eng -metadata:s:s:1 title=中文 \
  -disposition:s:0 0 -disposition:s:1 default -fflags +bitexact "$data/timed.mkv"
