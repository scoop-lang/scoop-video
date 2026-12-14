#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include "ffmpeg_darwin.h"

#define TRACK_FUNCTIONS(X)                                                     \
  X(format, avformat_open_input)                                               \
  X(format, avformat_find_stream_info)                                         \
  X(format, avformat_seek_file)                                                \
  X(format, avformat_close_input)                                              \
  X(format, av_read_frame)                                                     \
  X(codec, av_packet_alloc)                                                    \
  X(codec, av_packet_free)                                                     \
  X(codec, av_packet_unref)                                                    \
  X(util, av_dict_get)                                                         \
  X(util, av_dict_set)                                                         \
  X(util, av_dict_free)                                                        \
  X(util, av_rescale_q)                                                        \
  X(util, av_strerror)

SV_FFMPEG_LOADER(SV_FORMAT_LIBRARIES, TRACK_FUNCTIONS)
#define avformat_open_input sv_avformat_open_input
#define avformat_find_stream_info sv_avformat_find_stream_info
#define avformat_seek_file sv_avformat_seek_file
#define avformat_close_input sv_avformat_close_input
#define av_read_frame sv_av_read_frame
#define av_packet_alloc sv_av_packet_alloc
#define av_packet_free sv_av_packet_free
#define av_packet_unref sv_av_packet_unref
#define av_dict_get sv_av_dict_get
#define av_dict_set sv_av_dict_set
#define av_dict_free sv_av_dict_free
#define av_rescale_q sv_av_rescale_q
#define av_strerror sv_av_strerror
#endif

typedef struct {
  AVFormatContext *format;
  AVPacket *packet;
  int clock_stream;
  char error[AV_ERROR_MAX_STRING_SIZE];
} Tracks;

typedef struct {
  int32_t codec, selected;
  const char *language, *title;
  const uint8_t *header;
  int32_t length;
} Track;

typedef struct {
  int32_t status, stream;
  int64_t start, duration;
  const uint8_t *data;
  int32_t length;
} Sample;

static int codec_id(const AVStream *stream) {
  if (stream->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE)
    return 0;
  switch (stream->codecpar->codec_id) {
  case AV_CODEC_ID_SUBRIP:
  case AV_CODEC_ID_SRT:
  case AV_CODEC_ID_TEXT:
    return 1;
  case AV_CODEC_ID_ASS:
  case AV_CODEC_ID_SSA:
    return 2;
  case AV_CODEC_ID_MOV_TEXT:
    return 3;
  default:
    return 0;
  }
}

bool sv_tracks_available(void) {
#ifdef __APPLE__
  return sv_available();
#else
  return true;
#endif
}

Tracks *sv_tracks_open(const char *path) {
  if (!sv_tracks_available())
    return NULL;
  Tracks *input = calloc(1, sizeof(*input));
  if (!input)
    return NULL;
  AVDictionary *options = NULL;
  int status = av_dict_set(&options, "protocol_whitelist", "file", 0);
  if (status >= 0)
    status = av_dict_set(&options, "format_whitelist", "mov,matroska", 0);
  if (status >= 0)
    status = avformat_open_input(&input->format, path, NULL, &options);
  av_dict_free(&options);
  if (status >= 0)
    status = avformat_find_stream_info(input->format, NULL);
  if (status >= 0 && !(input->packet = av_packet_alloc()))
    status = AVERROR(ENOMEM);
  input->clock_stream = -1;
  if (status >= 0) {
    for (unsigned i = 0; i < input->format->nb_streams; ++i) {
      AVStream *s = input->format->streams[i];
      if (s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
          !(s->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
        input->clock_stream = (int)i;
        break;
      }
      if (s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && input->clock_stream < 0)
        input->clock_stream = (int)i;
    }
  }
  if (status < 0)
    av_strerror(status, input->error, sizeof(input->error));
  return input;
}

const char *sv_tracks_error(Tracks *input) {
  return input->error[0] ? input->error : NULL;
}

int32_t sv_tracks_count(Tracks *input) {
  return (int32_t)input->format->nb_streams;
}

static const char *metadata(AVStream *stream, const char *key) {
  const AVDictionaryEntry *entry = av_dict_get(stream->metadata, key, NULL, 0);
  return entry ? entry->value : "";
}

Track sv_tracks_info(Tracks *input, int32_t index) {
  AVStream *stream = input->format->streams[index];
  int codec = codec_id(stream);
  if (!codec)
    return (Track){0};
  return (Track){codec,
                 !!(stream->disposition & AV_DISPOSITION_DEFAULT),
                 metadata(stream, "language"),
                 metadata(stream, "title"),
                 codec == 2 ? stream->codecpar->extradata : NULL,
                 codec == 2 ? stream->codecpar->extradata_size : 0};
}

void sv_tracks_seek(Tracks *input, int64_t position) {
  AVFormatContext *format = input->format;
  if (format->start_time != AV_NOPTS_VALUE)
    position = av_sat_add64(position, format->start_time);
  int stream = input->clock_stream;
  if (stream >= 0)
    position = av_rescale_q(position, AV_TIME_BASE_Q,
                            format->streams[stream]->time_base);
  av_packet_unref(input->packet);
  int result = avformat_seek_file(format, stream, INT64_MIN, position, position,
                                  AVSEEK_FLAG_BACKWARD);
  if (result < 0)
    av_strerror(result, input->error, sizeof(input->error));
}

// Borrow the packet until the next read. Keep the clock stream enabled:
// discarding it inside the demuxer can block a single read for minutes
// of subtitle-free video, making cancellation and seeks unresponsive.
Sample sv_tracks_read(Tracks *input, int64_t until) {
  AVPacket *p = input->packet;
  AVFormatContext *format = input->format;
  for (int i = 0; i < 64; ++i) {
    av_packet_unref(p);
    int result = av_read_frame(format, p);
    if (result == AVERROR_EOF)
      return (Sample){0};
    if (result < 0) {
      av_strerror(result, input->error, sizeof(input->error));
      return (Sample){.status = -1};
    }
    AVStream *stream = format->streams[p->stream_index];
    if (p->stream_index == input->clock_stream && until != INT64_MAX) {
      // The first reordered pictures can have PTS far ahead of the
      // interleaved subtitles and no DTS yet.
      int64_t stamp = p->dts;
      if (stamp == AV_NOPTS_VALUE && !stream->codecpar->video_delay)
        stamp = p->pts;
      if (stamp != AV_NOPTS_VALUE) {
        int64_t time = av_rescale_q(stamp, stream->time_base, AV_TIME_BASE_Q);
        if (format->start_time != AV_NOPTS_VALUE)
          time = av_sat_sub64(time, format->start_time);
        if (time >= until)
          return (Sample){.status = 3};
      }
    }
    int codec = codec_id(stream);
    if (!codec || p->pts == AV_NOPTS_VALUE || p->duration <= 0)
      continue;
    const uint8_t *data = p->data;
    int length = p->size;
    if (codec == 3) {
      // tx3g starts with a big-endian text length. Do not return trailing
      // style boxes or zero-length clear samples as subtitle text.
      if (length < 2)
        continue;
      length = (data[0] << 8) | data[1];
      if (length > p->size - 2)
        continue;
      data += 2;
    }
    if (length <= 0)
      continue;
    int64_t start = av_rescale_q(p->pts, stream->time_base, AV_TIME_BASE_Q);
    if (format->start_time != AV_NOPTS_VALUE)
      start = av_sat_sub64(start, format->start_time);
    int64_t duration =
        av_rescale_q(p->duration, stream->time_base, AV_TIME_BASE_Q);
    if (duration <= 0 || start > INT64_MAX - duration)
      continue;
    return (Sample){1, p->stream_index, start, duration, data, length};
  }
  return (Sample){.status = 2};
}

void sv_tracks_close(Tracks *input) {
  av_packet_free(&input->packet);
  avformat_close_input(&input->format);
  free(input);
}
