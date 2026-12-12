#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
data="$root/scoop.ui.video/tests/data"

# Keep the existing BT.709 H.264 frames and add independent stereo AAC tones.
ffmpeg -hide_banner -loglevel error -y -i "$data/video.mp4" \
  -f lavfi -i 'aevalsrc=0.04*sin(2*PI*220*t)|0.04*sin(2*PI*440*t):s=48000:d=1' \
  -map 0:v -map 1:a -c:v copy -c:a aac -b:a 96k -shortest \
  -map_metadata -1 "$data/video-audio.mp4"

# A short mono WAV exercises channel conversion and 44.1 -> 48 kHz resampling.
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i 'aevalsrc=0.25:s=44100:d=0.01' -c:a pcm_s16le \
  -fflags +bitexact -flags:a +bitexact -map_metadata -1 "$data/mono44100.wav"

software_data="$root/scoop.ui.video/examples/software/tests/data"
mkdir -p "$software_data"
cp "$data/video.mp4" "$data/video-audio.mp4" "$data/mono44100.wav" "$software_data/"
