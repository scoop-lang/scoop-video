#pragma once

#include <libavutil/frame.h>
#include <libavutil/hwcontext_drm.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#define SV_FOURCC(a, b, c, d)                                                  \
  ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) |              \
   ((uint32_t)(d) << 24))
#define SV_FORMAT_R8 SV_FOURCC('R', '8', ' ', ' ')
#define SV_FORMAT_GR88 SV_FOURCC('G', 'R', '8', '8')
#define SV_FORMAT_NV12 SV_FOURCC('N', 'V', '1', '2')
#define SV_MODIFIER_INVALID ((1ULL << 56) - 1)

typedef struct SVGles SVGles;
typedef struct SVVulkan SVVulkan;
typedef struct SVVkFrame SVVkFrame;

// FFmpeg's worker borrows this until the reader is joined. Both backends
// decode on the DRM render node of the device which will sample the frame.
typedef struct {
  char path[256];
  SVGles *gles;
  SVVulkan *vulkan;
} SVRenderNode;

typedef struct {
  void *payload;
  void (*retain)(void *);
  void (*release)(void *, uint32_t);
} SVImageOwner;

// A color plane may have additional memory planes for a DRM modifier.
typedef struct {
  const AVDRMObjectDescriptor *object;
  int count;
  const AVDRMPlaneDescriptor *planes;
} SVDrmLayer;

typedef struct SVHardwareFrame {
  atomic_int references;
  AVFrame *source, *exported;
  int32_t width, height;
  float chromaX;
  SVDrmLayer layers[2];
  SVVkFrame *vulkan;
  SVGles *gles;
  void *images[2];
  uint32_t textures[2];
} SVHardwareFrame;

SVHardwareFrame *sv_hardware_frame(AVFrame *source, float chromaX,
                                   const SVRenderNode *render);
SVImageOwner sv_hardware_owner(SVHardwareFrame *frame);
void sv_hardware_release(SVHardwareFrame *frame);

bool sv_vulkan_prepare(SVVulkan *vk, SVHardwareFrame *frame);
void sv_vulkan_release(SVVkFrame *picture);
bool sv_gles_prepare(SVGles *gles, SVHardwareFrame *frame);
void sv_gles_release(SVHardwareFrame *frame);
