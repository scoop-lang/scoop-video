#pragma once

#include <stdint.h>

typedef struct {
  int32_t count;
  int64_t frame;
} SVAudioBlock;

void *sv_audio_open(const char *path);
void sv_audio_close(void *ref);
int32_t sv_audio_status(void *ref);
const char *sv_audio_error(void *ref);
void sv_audio_start(void *ref, int64_t frame);
void sv_audio_stop(void *ref);
SVAudioBlock sv_audio_read(void *ref, float *samples, int32_t capacity);
