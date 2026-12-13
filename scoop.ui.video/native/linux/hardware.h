#pragma once

#include <libavutil/frame.h>
#include <stdatomic.h>
#include <stdint.h>

typedef struct SVGles SVGles;

// One VA-API picture exported as DRM PRIME. The worker creates it with one
// reference for its Scoop frame; Skia adds references while it samples the
// textures, which exist only after the UI thread binds the frame.
typedef struct {
  atomic_int references;
  AVFrame *source, *exported;
  int32_t width, height;
  float chromaX;
  SVGles *gles;
  void *images[2];
  uint32_t textures[2];
} SVHardwareFrame;

SVHardwareFrame *sv_hardware_frame(AVFrame *source, float chromaX);
void sv_hardware_release(SVHardwareFrame *frame);
