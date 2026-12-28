#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SCOOP_TARGET_OS_LINUX
#include <pthread.h>

#include "../linux/hardware.h"

// VA-API pictures, decoded on the render node that presents them.
#define SV_HARDWARE_FORMAT AV_PIX_FMT_VAAPI
#elif defined(__APPLE__)
#include "decoder_darwin.h"

typedef void SVHardwareFrame;
#else
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "../windows/hardware.h"

// D3D12VA pictures, decoded on the device that presents them.
#define SV_HARDWARE_FORMAT AV_PIX_FMT_D3D12
#endif

typedef struct {
  AVFormatContext *format;
  AVCodecContext *codec;
  AVPacket *packet;
  AVFrame *frame;
  struct SwsContext *scale;
  SwrContext *resample;
  AVChannelLayout input_layout;
  int input_rate, input_format;
  int stream, seek_stream, status;
  bool packet_ready, draining, audio;
  uint8_t *pixels;
  size_t pixel_capacity;
  float *pcm;
  size_t pcm_capacity;
  // 48 kHz output frames: the expected next start and the first one kept.
  int64_t next_audio_frame, audio_floor;
  bool audio_cursor;
  int64_t audio_start, audio_end;
  int64_t video_floor;
  // Gather contiguous output to amortize transfers to the PCM queue.
  float *gathered, *block;
  size_t gathered_capacity, block_capacity;
  int gathered_count, deferred;
  int64_t gathered_start;
  bool has_deferred;
  // Hardware device for the presenting GPU, and a download target for
  // pictures the NV12 shader cannot present.
  AVBufferRef *hardware;
#ifdef SCOOP_TARGET_OS_LINUX
  const SVRenderNode *render;
#endif
  AVFrame *download;
  char error[AV_ERROR_MAX_STRING_SIZE];
} FfmpegDecoder;

// Status 1 carries RGBA pixels, 2 a hardware frame owned by the caller.
typedef struct {
  int32_t status, width, height;
  int64_t time;
  const uint8_t *pixels;
  SVHardwareFrame *hardware;
} FfmpegVideo;
typedef struct {
  int32_t status, count;
  int64_t frame;
  const float *samples;
} FfmpegAudio;

static int fail(FfmpegDecoder *decoder, int status) {
  decoder->status = -1;
  av_strerror(status, decoder->error, sizeof(decoder->error));
  return -1;
}

// Prefer the ordinary CPU implementation, excluding hardware and hybrid codecs.
static const AVCodec *software_codec(enum AVCodecID id) {
  void *iterator = NULL;
  const AVCodec *codec;
  while ((codec = av_codec_iterate(&iterator)))
    if (av_codec_is_decoder(codec) && codec->id == id &&
        !(codec->capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID)))
      return codec;
  return NULL;
}

bool sv_ffmpeg_available(void) {
#ifdef __APPLE__
  return sv_available();
#else
  return true;
#endif
}

// hardware is the presenter's device: a VA-API render node on Linux, an
// SVD3D12 on Windows, or NULL to decode on the CPU.
void *sv_ffmpeg_open(const char *path, bool audio, void *hardware) {
  FfmpegDecoder *decoder = calloc(1, sizeof(*decoder));
  if (!decoder)
    return NULL;
  if (!sv_ffmpeg_available()) {
    decoder->status = -1;
    snprintf(decoder->error, sizeof(decoder->error),
             "FFmpeg 9 unavailable (brew install ffmpeg)");
    return decoder;
  }
  decoder->audio = audio;
  decoder->input_format = -1;
  int result = avformat_open_input(&decoder->format, path, NULL, NULL);
  if (result < 0)
    goto error;
  result = avformat_find_stream_info(decoder->format, NULL);
  if (result < 0)
    goto error;
  decoder->stream = -1;
  enum AVMediaType type = audio ? AVMEDIA_TYPE_AUDIO : AVMEDIA_TYPE_VIDEO;
  for (unsigned i = 0; i < decoder->format->nb_streams; ++i)
    if (decoder->format->streams[i]->codecpar->codec_type == type &&
        !(decoder->format->streams[i]->disposition &
          AV_DISPOSITION_ATTACHED_PIC)) {
      decoder->stream = (int)i;
      break;
    }
  if (decoder->stream < 0) {
    decoder->status = 1;
    return decoder;
  }
  decoder->seek_stream = decoder->stream;
  // Matroska Cues often only index video. Seeking an unindexed audio track
  // can make the demuxer scan gigabytes from the beginning on a network share.
  // Land on an indexed keyframe, then decode and trim audio to the exact target.
  if (audio && strstr(decoder->format->iformat->name, "matroska")) {
    for (unsigned i = 0; i < decoder->format->nb_streams; ++i) {
      AVStream *candidate = decoder->format->streams[i];
      if (candidate->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
          !(candidate->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
        decoder->seek_stream = (int)i;
        break;
      }
    }
  }
  AVStream *stream = decoder->format->streams[decoder->stream];
  decoder->audio_end = -1;
  if (stream->duration != AV_NOPTS_VALUE) {
    int64_t end = stream->duration;
    if (stream->start_time != AV_NOPTS_VALUE)
      end += stream->start_time;
    decoder->audio_end =
        av_rescale_q(end, stream->time_base, (AVRational){1, 48000});
    if (decoder->format->start_time != AV_NOPTS_VALUE)
      decoder->audio_end -=
          av_rescale_q(decoder->format->start_time,
                       (AVRational){1, AV_TIME_BASE}, (AVRational){1, 48000});
  }
  AVCodecParameters *parameters = stream->codecpar;
  const AVCodec *codec = software_codec(parameters->codec_id);
  if (!codec) {
    result = AVERROR_DECODER_NOT_FOUND;
    goto error;
  }
  decoder->codec = avcodec_alloc_context3(codec);
  if (!decoder->codec) {
    result = AVERROR(ENOMEM);
    goto error;
  }
  result = avcodec_parameters_to_context(decoder->codec, parameters);
  if (result < 0)
    goto error;
  decoder->codec->thread_count = 0;
  // Without a usable device, FFmpeg's format negotiation keeps the CPU codec.
#ifdef __APPLE__
  (void)hardware;
  const bool accelerated = false;
#else
  bool accelerated = false;
  if (hardware && !audio) {
#ifdef SCOOP_TARGET_OS_LINUX
    decoder->render = hardware;
    accelerated =
        av_hwdevice_ctx_create(&decoder->hardware, AV_HWDEVICE_TYPE_VAAPI,
                               decoder->render->path, NULL, 0) >= 0;
#else
    decoder->hardware = sv_d3d12_device(hardware);
    accelerated = decoder->hardware != NULL;
#endif
  }
  if (accelerated) {
    decoder->codec->hw_device_ctx = av_buffer_ref(decoder->hardware);
    // Allow the 12-frame read-ahead queue plus presentation and in-flight frames.
    decoder->codec->extra_hw_frames = 18;
    decoder->codec->thread_count = 1;
  }
#endif
  result = avcodec_open2(decoder->codec, codec, NULL);
  if (result < 0)
    goto error;
  decoder->packet = av_packet_alloc();
  decoder->frame = av_frame_alloc();
  if (accelerated)
    decoder->download = av_frame_alloc();
  if (!decoder->packet || !decoder->frame || (accelerated && !decoder->download)) {
    result = AVERROR(ENOMEM);
    goto error;
  }
  return decoder;
error:
  fail(decoder, result);
  return decoder;
}

int32_t sv_ffmpeg_status(FfmpegDecoder *decoder) { return decoder->status; }
const char *sv_ffmpeg_error(FfmpegDecoder *decoder) { return decoder->error; }
double sv_ffmpeg_duration(FfmpegDecoder *decoder) {
  return decoder->format && decoder->format->duration != AV_NOPTS_VALUE
             ? (double)decoder->format->duration / AV_TIME_BASE
             : -1;
}

int32_t sv_ffmpeg_seek(FfmpegDecoder *decoder, int64_t nanoseconds) {
  if (decoder->status != 0)
    return decoder->status;
  AVStream *stream = decoder->format->streams[decoder->seek_stream];
  int64_t target =
      av_rescale_q(nanoseconds, (AVRational){1, 1000000000}, stream->time_base);
  if (decoder->format->start_time != AV_NOPTS_VALUE)
    target += av_rescale_q(decoder->format->start_time,
                           (AVRational){1, AV_TIME_BASE}, stream->time_base);
  // Audio codecs overlap neighbouring frames; decode some earlier packets and
  // trim them, so the first kept samples match an uninterrupted decode.
  if (decoder->audio)
    target -= av_rescale_q(100, (AVRational){1, 1000}, stream->time_base);
  int result = avformat_seek_file(decoder->format, decoder->seek_stream, INT64_MIN,
                                  target, target, AVSEEK_FLAG_BACKWARD);
  if (result < 0)
    return fail(decoder, result);
  avcodec_flush_buffers(decoder->codec);
  av_packet_unref(decoder->packet);
  av_frame_unref(decoder->frame);
  decoder->packet_ready = false;
  decoder->draining = false;
  swr_free(&decoder->resample);
  av_channel_layout_uninit(&decoder->input_layout);
  decoder->input_format = -1;
  decoder->next_audio_frame = av_rescale_q(
      nanoseconds, (AVRational){1, 1000000000}, (AVRational){1, 48000});
  decoder->audio_floor = decoder->next_audio_frame;
  decoder->video_floor = nanoseconds;
  decoder->gathered_count = 0;
  decoder->has_deferred = false;
  decoder->audio_cursor = false;
  return 0;
}

static int next_frame(FfmpegDecoder *decoder) {
  if (decoder->status != 0)
    return decoder->status < 0 ? -1 : 0;
  av_frame_unref(decoder->frame);
  for (;;) {
    int result = avcodec_receive_frame(decoder->codec, decoder->frame);
    if (result == 0)
      return 1;
    if (result == AVERROR_EOF)
      return 0;
    if (result != AVERROR(EAGAIN))
      return fail(decoder, result);
    if (decoder->draining)
      return 0;
    if (!decoder->packet_ready) {
      do {
        av_packet_unref(decoder->packet);
        result = av_read_frame(decoder->format, decoder->packet);
      } while (result >= 0 && decoder->packet->stream_index != decoder->stream);
      if (result == AVERROR_EOF) {
        result = avcodec_send_packet(decoder->codec, NULL);
        if (result < 0 && result != AVERROR_EOF)
          return fail(decoder, result);
        decoder->draining = true;
        continue;
      }
      if (result < 0)
        return fail(decoder, result);
      decoder->packet_ready = true;
    }
    result = avcodec_send_packet(decoder->codec, decoder->packet);
    if (result == AVERROR(EAGAIN))
      continue;
    if (result < 0)
      return fail(decoder, result);
    decoder->packet_ready = false;
  }
}

static int64_t frame_time(FfmpegDecoder *decoder) {
  int64_t timestamp = decoder->frame->best_effort_timestamp;
  if (timestamp == AV_NOPTS_VALUE)
    return AV_NOPTS_VALUE;
  int64_t time = av_rescale_q(
      timestamp, decoder->format->streams[decoder->stream]->time_base,
      (AVRational){1, 1000000000});
  if (decoder->format->start_time != AV_NOPTS_VALUE)
    time -=
        av_rescale_q(decoder->format->start_time, (AVRational){1, AV_TIME_BASE},
                     (AVRational){1, 1000000000});
  return time;
}

static uint8_t srgb_table[256];

static void fill_srgb_table(void) {
  for (int i = 0; i < 256; ++i) {
    double v = i / 255.0;
    double linear = v < 0.081 ? v / 4.5 : pow((v + 0.099) / 1.099, 1 / 0.45);
    double encoded = linear <= 0.0031308 ? 12.92 * linear
                                         : 1.055 * pow(linear, 1 / 2.4) - 0.055;
    srgb_table[i] = (uint8_t)lround(fmin(1, fmax(0, encoded)) * 255);
  }
}

#if defined(SCOOP_TARGET_OS_LINUX) || defined(__APPLE__)
static pthread_once_t srgb_once = PTHREAD_ONCE_INIT;

static const uint8_t *bt709_to_srgb(void) {
  pthread_once(&srgb_once, fill_srgb_table);
  return srgb_table;
}
#else
static INIT_ONCE srgb_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK fill_srgb_once(PINIT_ONCE once, PVOID parameter,
                                    PVOID *context) {
  (void)once;
  (void)parameter;
  (void)context;
  fill_srgb_table();
  return TRUE;
}

static const uint8_t *bt709_to_srgb(void) {
  InitOnceExecuteOnce(&srgb_once, fill_srgb_once, NULL, NULL);
  return srgb_table;
}
#endif

// Nanoseconds the current frame stays on screen, from its own duration or the
// stream's frame rate.
static int64_t frame_span(FfmpegDecoder *decoder) {
  AVStream *stream = decoder->format->streams[decoder->stream];
  if (decoder->frame->duration > 0)
    return av_rescale_q(decoder->frame->duration, stream->time_base,
                        (AVRational){1, 1000000000});
  AVRational rate = av_guess_frame_rate(decoder->format, stream, NULL);
  return rate.num > 0 && rate.den > 0
             ? av_rescale_q(1, av_inv_q(rate), (AVRational){1, 1000000000})
             : 0;
}

// Both paths share these interpretations: an untagged matrix is BT.709 for HD,
// and SDR BT.601 and BT.709 share one transfer curve.
static bool bt709_matrix(const AVFrame *frame) {
  return frame->colorspace == AVCOL_SPC_BT709 ||
         (frame->colorspace == AVCOL_SPC_UNSPECIFIED && frame->height >= 720);
}
static bool bt709_transfer(const AVFrame *frame) {
  return frame->color_trc == AVCOL_TRC_BT709 ||
         frame->color_trc == AVCOL_TRC_SMPTE170M ||
         frame->color_trc == AVCOL_TRC_UNSPECIFIED;
}

#ifndef __APPLE__
// The NV12 shader handles progressive 8-bit video-range BT.709 4:2:0.
static bool presentable(const AVFrame *frame, float *chromaX) {
  const AVHWFramesContext *frames =
      (const AVHWFramesContext *)frame->hw_frames_ctx->data;
  if (frames->sw_format != AV_PIX_FMT_NV12 || !bt709_matrix(frame) ||
      !bt709_transfer(frame) || frame->color_range == AVCOL_RANGE_JPEG ||
      (frame->flags & AV_FRAME_FLAG_INTERLACED))
    return false;
  if (frame->chroma_location == AVCHROMA_LOC_LEFT ||
      frame->chroma_location == AVCHROMA_LOC_UNSPECIFIED)
    *chromaX = 0.25f;
  else if (frame->chroma_location == AVCHROMA_LOC_CENTER)
    *chromaX = 0.0f;
  else
    return false;
  return true;
}

#endif

FfmpegVideo sv_ffmpeg_video(FfmpegDecoder *decoder) {
  int result;
  int64_t time;
  // Seeking lands on an earlier keyframe; present the frame covering the
  // target, as an exact system seek does.
  do {
    result = next_frame(decoder);
    if (result <= 0)
      return (FfmpegVideo){.status = result};
    time = frame_time(decoder);
  } while (time != AV_NOPTS_VALUE &&
           time + frame_span(decoder) <= decoder->video_floor);
  AVFrame *frame = decoder->frame;
#ifndef __APPLE__
  if (time != AV_NOPTS_VALUE && frame->format == SV_HARDWARE_FORMAT) {
    float chromaX;
    if (presentable(frame, &chromaX)) {
#ifdef SCOOP_TARGET_OS_LINUX
      SVHardwareFrame *hardware =
          sv_hardware_frame(frame, chromaX, decoder->render);
#else
      SVHardwareFrame *hardware = sv_hardware_frame(frame, chromaX);
#endif
      if (hardware)
        return (FfmpegVideo){2,    frame->width, frame->height,
                             time, NULL,         hardware};
    }
    av_frame_unref(decoder->download);
    result = av_hwframe_transfer_data(decoder->download, frame, 0);
    if (result < 0 ||
        (result = av_frame_copy_props(decoder->download, frame)) < 0)
      return (FfmpegVideo){.status = fail(decoder, result)};
    frame = decoder->download;
  }
#endif
  if (time == AV_NOPTS_VALUE || frame->width <= 0 || frame->height <= 0 ||
      frame->width > INT_MAX / 4 ||
      (uint64_t)frame->width * frame->height > SIZE_MAX / 4)
    return (FfmpegVideo){.status = fail(decoder, AVERROR_INVALIDDATA)};
  size_t bytes = (size_t)frame->width * frame->height * 4;
  if (bytes > decoder->pixel_capacity) {
    uint8_t *pixels = av_realloc(decoder->pixels, bytes);
    if (!pixels)
      return (FfmpegVideo){.status = fail(decoder, AVERROR(ENOMEM))};
    decoder->pixels = pixels;
    decoder->pixel_capacity = bytes;
  }
  decoder->scale = sws_getCachedContext(
      decoder->scale, frame->width, frame->height, frame->format, frame->width,
      frame->height, AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
  if (!decoder->scale)
    return (FfmpegVideo){.status = fail(decoder, AVERROR(ENOMEM))};
  const int *coefficients =
      sws_getCoefficients(bt709_matrix(frame) ? SWS_CS_ITU709 : SWS_CS_DEFAULT);
  sws_setColorspaceDetails(decoder->scale, coefficients,
                           frame->color_range == AVCOL_RANGE_JPEG, coefficients,
                           1, 0, 1 << 16, 1 << 16);
  uint8_t *output[] = {decoder->pixels, NULL, NULL, NULL};
  int strides[] = {frame->width * 4, 0, 0, 0};
  result = sws_scale(decoder->scale, (const uint8_t *const *)frame->data,
                     frame->linesize, 0, frame->height, output, strides);
  if (result != frame->height)
    return (FfmpegVideo){.status = fail(decoder, AVERROR_INVALIDDATA)};
  // The UI Image is tagged sRGB; convert SDR BT.709 transfer values once.
  if (bt709_transfer(frame)) {
    const uint8_t *table = bt709_to_srgb();
    for (size_t i = 0; i < bytes; i += 4) {
      decoder->pixels[i] = table[decoder->pixels[i]];
      decoder->pixels[i + 1] = table[decoder->pixels[i + 1]];
      decoder->pixels[i + 2] = table[decoder->pixels[i + 2]];
    }
  }
  return (FfmpegVideo){1,    frame->width,    frame->height,
                       time, decoder->pixels, NULL};
}

static int audio_space(FfmpegDecoder *decoder, int frames) {
  if (frames < 0 || (uint64_t)frames > SIZE_MAX / (2 * sizeof(float)))
    return fail(decoder, AVERROR_INVALIDDATA);
  size_t bytes = (size_t)frames * 2 * sizeof(float);
  if (bytes > decoder->pcm_capacity) {
    float *samples = av_realloc(decoder->pcm, bytes);
    if (!samples)
      return fail(decoder, AVERROR(ENOMEM));
    decoder->pcm = samples;
    decoder->pcm_capacity = bytes;
  }
  return 0;
}

// Keeps blocks contiguous across timestamp rounding and drops output before
// the requested position, since seeking lands on an earlier packet.
static bool audio_block(FfmpegDecoder *decoder, int64_t start, int *count) {
  if (decoder->audio_cursor && llabs(start - decoder->next_audio_frame) <= 48)
    start = decoder->next_audio_frame;
  decoder->audio_cursor = true;
  decoder->next_audio_frame = start + *count;
  // Drop encoder padding past the track's declared end.
  if (decoder->audio_end >= 0 && start + *count > decoder->audio_end)
    *count = start < decoder->audio_end ? (int)(decoder->audio_end - start) : 0;
  if (*count <= 0 || start + *count <= decoder->audio_floor)
    return false;
  if (start < decoder->audio_floor) {
    int skip = (int)(decoder->audio_floor - start);
    *count -= skip;
    memmove(decoder->pcm, decoder->pcm + (size_t)skip * 2,
            (size_t)*count * 2 * sizeof(float));
    start = decoder->audio_floor;
  }
  decoder->audio_start = start;
  return true;
}

static FfmpegAudio audio_once(FfmpegDecoder *decoder) {
  for (;;) {
    int result = next_frame(decoder);
    if (result < 0)
      return (FfmpegAudio){.status = -1};
    if (result == 0) {
      if (!decoder->resample)
        return (FfmpegAudio){0};
      int room = swr_get_out_samples(decoder->resample, 0);
      if (audio_space(decoder, room) < 0)
        return (FfmpegAudio){.status = -1};
      uint8_t *output = (uint8_t *)decoder->pcm;
      int count = swr_convert(decoder->resample, &output, room, NULL, 0);
      if (count < 0)
        return (FfmpegAudio){.status = fail(decoder, count)};
      if (!count)
        return (FfmpegAudio){0};
      if (!audio_block(decoder, decoder->next_audio_frame, &count))
        continue;
      return (FfmpegAudio){1, count, decoder->audio_start, decoder->pcm};
    }
    AVFrame *frame = decoder->frame;
    int64_t time = frame_time(decoder);
    if (time == AV_NOPTS_VALUE || frame->sample_rate <= 0 ||
        frame->nb_samples < 0 || !av_channel_layout_check(&frame->ch_layout))
      return (FfmpegAudio){.status = fail(decoder, AVERROR_INVALIDDATA)};
    if (!decoder->resample || decoder->input_rate != frame->sample_rate ||
        decoder->input_format != frame->format ||
        av_channel_layout_compare(&decoder->input_layout, &frame->ch_layout)) {
      swr_free(&decoder->resample);
      av_channel_layout_uninit(&decoder->input_layout);
      AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
      result = swr_alloc_set_opts2(&decoder->resample, &stereo,
                                   AV_SAMPLE_FMT_FLT, 48000, &frame->ch_layout,
                                   frame->format, frame->sample_rate, 0, NULL);
      // Copy mono to both channels at full level, as the macOS backend does;
      // libswresample otherwise mixes a lone centre channel at -3 dB.
      static const double duplicate[] = {1.0, 1.0};
      if (result >= 0 && frame->ch_layout.nb_channels == 1)
        result = swr_set_matrix(decoder->resample, duplicate, 1);
      if (result < 0 || (result = swr_init(decoder->resample)) < 0)
        return (FfmpegAudio){.status = fail(decoder, result)};
      av_channel_layout_copy(&decoder->input_layout, &frame->ch_layout);
      decoder->input_rate = frame->sample_rate;
      decoder->input_format = frame->format;
    }
    int room = swr_get_out_samples(decoder->resample, frame->nb_samples);
    if (audio_space(decoder, room) < 0)
      return (FfmpegAudio){.status = -1};
    int64_t delay = swr_get_delay(decoder->resample, 48000);
    int64_t start = av_rescale_q(time, (AVRational){1, 1000000000},
                                 (AVRational){1, 48000}) -
                    delay;
    uint8_t *output = (uint8_t *)decoder->pcm;
    int count =
        swr_convert(decoder->resample, &output, room,
                    (const uint8_t **)frame->extended_data, frame->nb_samples);
    if (count < 0)
      return (FfmpegAudio){.status = fail(decoder, count)};
    if (!count || !audio_block(decoder, start, &count))
      continue;
    return (FfmpegAudio){1, count, decoder->audio_start, decoder->pcm};
  }
}

enum { GATHERED_FRAMES = 4096 };

static int reserve(FfmpegDecoder *decoder, float **samples, size_t *capacity,
                   int frames) {
  size_t bytes = (size_t)frames * 2 * sizeof(float);
  if (bytes <= *capacity)
    return 0;
  float *grown = av_realloc(*samples, bytes);
  if (!grown)
    return fail(decoder, AVERROR(ENOMEM));
  *samples = grown;
  *capacity = bytes;
  return 0;
}

static FfmpegAudio emit_gathered(FfmpegDecoder *decoder) {
  int count = decoder->gathered_count;
  if (reserve(decoder, &decoder->block, &decoder->block_capacity, count) < 0)
    return (FfmpegAudio){.status = -1};
  memcpy(decoder->block, decoder->gathered, (size_t)count * 2 * sizeof(float));
  decoder->gathered_count = 0;
  return (FfmpegAudio){1, count, decoder->gathered_start, decoder->block};
}

FfmpegAudio sv_ffmpeg_audio(FfmpegDecoder *decoder) {
  while (decoder->gathered_count < GATHERED_FRAMES && !decoder->has_deferred) {
    FfmpegAudio next = audio_once(decoder);
    if (next.status <= 0) {
      decoder->has_deferred = true;
      decoder->deferred = next.status;
      break;
    }
    if (decoder->gathered_count &&
        next.frame != decoder->gathered_start + decoder->gathered_count) {
      // A timeline gap or overlap: return what is gathered and start anew.
      FfmpegAudio result = emit_gathered(decoder);
      if (result.status < 0)
        return result;
      decoder->gathered_start = next.frame;
      if (reserve(decoder, &decoder->gathered, &decoder->gathered_capacity,
                  next.count) < 0)
        return (FfmpegAudio){.status = -1};
      memcpy(decoder->gathered, next.samples,
             (size_t)next.count * 2 * sizeof(float));
      decoder->gathered_count = next.count;
      return result;
    }
    if (!decoder->gathered_count)
      decoder->gathered_start = next.frame;
    if (reserve(decoder, &decoder->gathered, &decoder->gathered_capacity,
                decoder->gathered_count + next.count) < 0)
      return (FfmpegAudio){.status = -1};
    memcpy(decoder->gathered + (size_t)decoder->gathered_count * 2,
           next.samples, (size_t)next.count * 2 * sizeof(float));
    decoder->gathered_count += next.count;
  }
  if (decoder->gathered_count)
    return emit_gathered(decoder);
  decoder->has_deferred = false;
  return (FfmpegAudio){.status = decoder->deferred};
}

void sv_ffmpeg_close(FfmpegDecoder *decoder) {
  if (!decoder)
    return;
  if (!sv_ffmpeg_available()) {
    free(decoder);
    return;
  }
  sws_freeContext(decoder->scale);
  swr_free(&decoder->resample);
  av_channel_layout_uninit(&decoder->input_layout);
  av_free(decoder->pixels);
  av_free(decoder->pcm);
  av_free(decoder->gathered);
  av_free(decoder->block);
  av_frame_free(&decoder->frame);
  av_packet_free(&decoder->packet);
  avcodec_free_context(&decoder->codec);
  av_frame_free(&decoder->download);
#ifndef __APPLE__
  av_buffer_unref(&decoder->hardware);
#endif
  avformat_close_input(&decoder->format);
  free(decoder);
}

// Copy the last PCM block into Scoop-owned storage.
void sv_ffmpeg_copy_samples(FfmpegDecoder *decoder, float *target,
                            int64_t count) {
  memcpy(target, decoder->block, (size_t)count * sizeof(float));
}
