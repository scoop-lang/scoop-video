#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

typedef struct {
  AVFormatContext *format;
  AVCodecContext *codec;
  AVPacket *packet;
  AVFrame *frame;
  struct SwsContext *scale;
  SwrContext *resample;
  AVChannelLayout input_layout;
  int input_rate, input_format;
  int stream, status;
  bool packet_ready, draining, audio;
  uint8_t *pixels;
  size_t pixel_capacity;
  float *pcm;
  size_t pcm_capacity;
  int64_t next_audio_frame, audio_end;
  char error[AV_ERROR_MAX_STRING_SIZE];
} SoftwareDecoder;

typedef struct {
  int32_t status, width, height;
  int64_t time;
  const uint8_t *pixels;
} SoftwareVideo;
typedef struct {
  int32_t status, count;
  int64_t time;
  const float *samples;
} SoftwareAudio;

static int fail(SoftwareDecoder *decoder, int status) {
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

void *sv_software_open(const char *path, bool audio) {
  SoftwareDecoder *decoder = calloc(1, sizeof(*decoder));
  if (!decoder)
    return NULL;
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
    if (decoder->format->streams[i]->codecpar->codec_type == type) {
      decoder->stream = (int)i;
      break;
    }
  if (decoder->stream < 0) {
    decoder->status = 1;
    return decoder;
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
  result = avcodec_open2(decoder->codec, codec, NULL);
  if (result < 0)
    goto error;
  decoder->packet = av_packet_alloc();
  decoder->frame = av_frame_alloc();
  if (!decoder->packet || !decoder->frame) {
    result = AVERROR(ENOMEM);
    goto error;
  }
  return decoder;
error:
  fail(decoder, result);
  return decoder;
}

int32_t sv_software_status(SoftwareDecoder *decoder) { return decoder->status; }
const char *sv_software_error(SoftwareDecoder *decoder) {
  return decoder->error;
}
double sv_software_duration(SoftwareDecoder *decoder) {
  return decoder->format && decoder->format->duration != AV_NOPTS_VALUE
             ? (double)decoder->format->duration / AV_TIME_BASE
             : -1;
}

int32_t sv_software_seek(SoftwareDecoder *decoder, int64_t nanoseconds) {
  if (decoder->status != 0)
    return decoder->status;
  int64_t target = av_rescale_q(nanoseconds, (AVRational){1, 1000000000},
                                (AVRational){1, AV_TIME_BASE});
  if (decoder->format->start_time != AV_NOPTS_VALUE)
    target += decoder->format->start_time;
  int result = avformat_seek_file(decoder->format, -1, INT64_MIN, target,
                                  target, AVSEEK_FLAG_BACKWARD);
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
  return 0;
}

static int next_frame(SoftwareDecoder *decoder) {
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

static int64_t frame_time(SoftwareDecoder *decoder) {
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

SoftwareVideo sv_software_video(SoftwareDecoder *decoder) {
  int result = next_frame(decoder);
  if (result <= 0)
    return (SoftwareVideo){.status = result};
  AVFrame *frame = decoder->frame;
  int64_t time = frame_time(decoder);
  if (time == AV_NOPTS_VALUE || frame->width <= 0 || frame->height <= 0 ||
      frame->width > INT_MAX / 4 ||
      (uint64_t)frame->width * frame->height > SIZE_MAX / 4)
    return (SoftwareVideo){.status = fail(decoder, AVERROR_INVALIDDATA)};
  size_t bytes = (size_t)frame->width * frame->height * 4;
  if (bytes > decoder->pixel_capacity) {
    uint8_t *pixels = av_realloc(decoder->pixels, bytes);
    if (!pixels)
      return (SoftwareVideo){.status = fail(decoder, AVERROR(ENOMEM))};
    decoder->pixels = pixels;
    decoder->pixel_capacity = bytes;
  }
  decoder->scale = sws_getCachedContext(
      decoder->scale, frame->width, frame->height, frame->format, frame->width,
      frame->height, AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
  if (!decoder->scale)
    return (SoftwareVideo){.status = fail(decoder, AVERROR(ENOMEM))};
  const int *coefficients = sws_getCoefficients(
      frame->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : SWS_CS_DEFAULT);
  sws_setColorspaceDetails(decoder->scale, coefficients,
                           frame->color_range == AVCOL_RANGE_JPEG, coefficients,
                           1, 0, 1 << 16, 1 << 16);
  uint8_t *output[] = {decoder->pixels, NULL, NULL, NULL};
  int strides[] = {frame->width * 4, 0, 0, 0};
  result = sws_scale(decoder->scale, (const uint8_t *const *)frame->data,
                     frame->linesize, 0, frame->height, output, strides);
  if (result != frame->height)
    return (SoftwareVideo){.status = fail(decoder, AVERROR_INVALIDDATA)};
  // The UI Image is tagged sRGB; convert SDR BT.709 transfer values once.
  if (frame->color_trc == AVCOL_TRC_BT709)
    for (size_t i = 0; i < bytes; i += 4)
      for (size_t channel = 0; channel < 3; ++channel) {
        double v = decoder->pixels[i + channel] / 255.0;
        double linear =
            v < 0.081 ? v / 4.5 : pow((v + 0.099) / 1.099, 1 / 0.45);
        double encoded = linear <= 0.0031308
                             ? 12.92 * linear
                             : 1.055 * pow(linear, 1 / 2.4) - 0.055;
        decoder->pixels[i + channel] =
            (uint8_t)lround(fmin(1, fmax(0, encoded)) * 255);
      }
  return (SoftwareVideo){1, frame->width, frame->height, time, decoder->pixels};
}

static int audio_space(SoftwareDecoder *decoder, int frames) {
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

// Drops encoder padding past the track's declared end.
static int audio_limit(SoftwareDecoder *decoder, int64_t start, int count) {
  if (decoder->audio_end < 0 || start + count <= decoder->audio_end)
    return count;
  return start < decoder->audio_end ? (int)(decoder->audio_end - start) : 0;
}

SoftwareAudio sv_software_audio(SoftwareDecoder *decoder) {
  for (;;) {
    int result = next_frame(decoder);
    if (result < 0)
      return (SoftwareAudio){.status = -1};
    if (result == 0) {
      if (!decoder->resample)
        return (SoftwareAudio){0};
      int room = swr_get_out_samples(decoder->resample, 0);
      if (audio_space(decoder, room) < 0)
        return (SoftwareAudio){.status = -1};
      uint8_t *output = (uint8_t *)decoder->pcm;
      int count = swr_convert(decoder->resample, &output, room, NULL, 0);
      if (count < 0)
        return (SoftwareAudio){.status = fail(decoder, count)};
      int64_t start = decoder->next_audio_frame;
      count = audio_limit(decoder, start, count);
      if (!count)
        return (SoftwareAudio){0};
      decoder->next_audio_frame += count;
      return (SoftwareAudio){1, count,
                             av_rescale_q(start, (AVRational){1, 48000},
                                          (AVRational){1, 1000000000}),
                             decoder->pcm};
    }
    AVFrame *frame = decoder->frame;
    int64_t time = frame_time(decoder);
    if (time == AV_NOPTS_VALUE || frame->sample_rate <= 0 ||
        frame->nb_samples < 0 || !av_channel_layout_check(&frame->ch_layout))
      return (SoftwareAudio){.status = fail(decoder, AVERROR_INVALIDDATA)};
    if (!decoder->resample || decoder->input_rate != frame->sample_rate ||
        decoder->input_format != frame->format ||
        av_channel_layout_compare(&decoder->input_layout, &frame->ch_layout)) {
      swr_free(&decoder->resample);
      av_channel_layout_uninit(&decoder->input_layout);
      AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
      result = swr_alloc_set_opts2(&decoder->resample, &stereo,
                                   AV_SAMPLE_FMT_FLT, 48000, &frame->ch_layout,
                                   frame->format, frame->sample_rate, 0, NULL);
      if (result < 0 || (result = swr_init(decoder->resample)) < 0)
        return (SoftwareAudio){.status = fail(decoder, result)};
      av_channel_layout_copy(&decoder->input_layout, &frame->ch_layout);
      decoder->input_rate = frame->sample_rate;
      decoder->input_format = frame->format;
    }
    int room = swr_get_out_samples(decoder->resample, frame->nb_samples);
    if (audio_space(decoder, room) < 0)
      return (SoftwareAudio){.status = -1};
    int64_t delay = swr_get_delay(decoder->resample, 48000);
    int64_t start = av_rescale_q(time, (AVRational){1, 1000000000},
                                 (AVRational){1, 48000}) -
                    delay;
    uint8_t *output = (uint8_t *)decoder->pcm;
    int count =
        swr_convert(decoder->resample, &output, room,
                    (const uint8_t **)frame->extended_data, frame->nb_samples);
    if (count < 0)
      return (SoftwareAudio){.status = fail(decoder, count)};
    count = audio_limit(decoder, start, count);
    if (!count)
      continue;
    decoder->next_audio_frame = start + count;
    return (SoftwareAudio){1, count,
                           av_rescale_q(start, (AVRational){1, 48000},
                                        (AVRational){1, 1000000000}),
                           decoder->pcm};
  }
}

void sv_software_close(SoftwareDecoder *decoder) {
  if (!decoder)
    return;
  sws_freeContext(decoder->scale);
  swr_free(&decoder->resample);
  av_channel_layout_uninit(&decoder->input_layout);
  av_free(decoder->pixels);
  av_free(decoder->pcm);
  av_frame_free(&decoder->frame);
  av_packet_free(&decoder->packet);
  avcodec_free_context(&decoder->codec);
  avformat_close_input(&decoder->format);
  free(decoder);
}
