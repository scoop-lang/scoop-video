#include "hardware.h"

#include <libavutil/hwcontext.h>
#include <stdlib.h>

// VA-API ordinarily exports R8 and GR88 as separate layers. A single NV12
// layer has both color planes, potentially with different backing objects.
static bool split_nv12(SVDrmLayer layers[2], const AVDRMFrameDescriptor *d) {
  if (!d || d->nb_objects < 1 || d->nb_objects > AV_DRM_MAX_PLANES)
    return false;
  bool combined = d->nb_layers == 1 && d->layers[0].format == SV_FORMAT_NV12 &&
                  d->layers[0].nb_planes == 2;
  if (!combined && !(d->nb_layers == 2 && d->layers[0].format == SV_FORMAT_R8 &&
                     d->layers[1].format == SV_FORMAT_GR88))
    return false;
  for (int i = 0; i < 2; ++i) {
    const AVDRMLayerDescriptor *layer = &d->layers[combined ? 0 : i];
    int count = combined ? 1 : layer->nb_planes;
    if (count < 1 || count > AV_DRM_MAX_PLANES)
      return false;
    const AVDRMPlaneDescriptor *planes = &layer->planes[combined ? i : 0];
    int index = planes[0].object_index;
    if (index < 0 || index >= d->nb_objects || d->objects[index].fd < 0)
      return false;
    const AVDRMObjectDescriptor *object = &d->objects[index];
    for (int p = 0; p < count; ++p) {
      if (planes[p].object_index != index || planes[p].pitch <= 0 ||
          planes[p].offset < 0 || (size_t)planes[p].offset >= object->size)
        return false;
    }
    layers[i] = (SVDrmLayer){object, count, planes};
  }
  return true;
}

SVHardwareFrame *sv_hardware_frame(AVFrame *source, float chromaX,
                                   const SVRenderNode *render) {
  SVHardwareFrame *frame = calloc(1, sizeof(*frame));
  if (!frame)
    return NULL;
  atomic_init(&frame->references, 1);
  frame->source = av_frame_clone(source);
  frame->exported = av_frame_alloc();
  if (!frame->source || !frame->exported)
    goto fail;
  frame->width = source->width;
  frame->height = source->height;
  frame->chromaX = chromaX;
  // With MAP_READ libavutil synchronizes the VA surface before exporting its
  // DMA-BUF. Keep both frames alive until the last GPU read has completed.
  frame->exported->format = AV_PIX_FMT_DRM_PRIME;
  if (av_hwframe_map(frame->exported, source, AV_HWFRAME_MAP_READ) < 0 ||
      !split_nv12(frame->layers,
                  (const AVDRMFrameDescriptor *)frame->exported->data[0]))
    goto fail;
  bool imported = render->vulkan ? sv_vulkan_prepare(render->vulkan, frame)
                                 : sv_gles_prepare(render->gles, frame);
  if (!imported)
    goto fail;
  return frame;
fail:
  sv_hardware_release(frame);
  return NULL;
}

static void retain_frame(void *payload) {
  atomic_fetch_add(&((SVHardwareFrame *)payload)->references, 1);
}

static void release_owner(void *payload, uint32_t state) {
  (void)state;
  sv_hardware_release(payload);
}

SVImageOwner sv_hardware_owner(SVHardwareFrame *frame) {
  return (SVImageOwner){frame, retain_frame, release_owner};
}

void sv_hardware_release(SVHardwareFrame *frame) {
  if (!frame || atomic_fetch_sub(&frame->references, 1) != 1)
    return;
  if (frame->gles)
    sv_gles_release(frame);
  if (frame->vulkan)
    sv_vulkan_release(frame->vulkan);
  av_frame_free(&frame->exported);
  av_frame_free(&frame->source);
  free(frame);
}
