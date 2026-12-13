#include "hardware.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <GLES3/gl3.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define SV_FOURCC(a, b, c, d)                                                  \
  ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) |              \
   ((uint32_t)(d) << 24))
#define SV_FORMAT_R8 SV_FOURCC('R', '8', ' ', ' ')
#define SV_FORMAT_GR88 SV_FOURCC('G', 'R', '8', '8')
#define SV_MODIFIER_INVALID ((1ULL << 56) - 1)

// The display and texture deletion queue shared by one decoder's frames.
struct SVGles {
  atomic_int references;
  EGLDisplay display;
  PFNEGLCREATEIMAGEKHRPROC createImage;
  PFNEGLDESTROYIMAGEKHRPROC destroyImage;
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC targetTexture;
  bool modifiers;
  pthread_mutex_t lock;
  bool closed;
  // Released frames whose textures await the UI thread's current context.
  struct Garbage {
    struct Garbage *next;
    void *images[2];
    uint32_t textures[2];
  } *garbage;
  char node[256];
};

typedef struct {
  void *payload;
  void (*retain)(void *);
  void (*release)(void *, uint32_t);
} SVImageOwner;

typedef struct {
  uint32_t y, uv;
  int32_t width, height, uvWidth, uvHeight;
  SVImageOwner owner;
  float chromaX;
} SVGlesPlanes;

static bool has_extension(const char *list, const char *name) {
  size_t length = strlen(name);
  for (const char *p = list; p && (p = strstr(p, name)); p += length)
    if ((p == list || p[-1] == ' ') && (p[length] == ' ' || !p[length]))
      return true;
  return false;
}

static void release_gles(SVGles *gles) {
  if (atomic_fetch_sub(&gles->references, 1) != 1)
    return;
  pthread_mutex_destroy(&gles->lock);
  free(gles);
}

// Requires the display's context to be current, as during GpuDevice.withNative.
SVGles *sv_gles_open(void *display) {
  const char *extensions = eglQueryString(display, EGL_EXTENSIONS);
  const char *gl = (const char *)glGetString(GL_EXTENSIONS);
  if (!has_extension(extensions, "EGL_EXT_image_dma_buf_import") ||
      !has_extension(gl, "GL_OES_EGL_image"))
    return NULL;
  SVGles *gles = calloc(1, sizeof(*gles));
  if (!gles)
    return NULL;
  atomic_init(&gles->references, 1);
  gles->display = display;
  gles->createImage =
      (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
  gles->destroyImage =
      (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
  gles->targetTexture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress(
      "glEGLImageTargetTexture2DOES");
  gles->modifiers =
      has_extension(extensions, "EGL_EXT_image_dma_buf_import_modifiers");
  pthread_mutex_init(&gles->lock, NULL);
  // Decode on the GPU that presents, so its buffer layouts can be imported.
  PFNEGLQUERYDISPLAYATTRIBEXTPROC queryDisplay =
      (PFNEGLQUERYDISPLAYATTRIBEXTPROC)eglGetProcAddress(
          "eglQueryDisplayAttribEXT");
  PFNEGLQUERYDEVICESTRINGEXTPROC queryDevice =
      (PFNEGLQUERYDEVICESTRINGEXTPROC)eglGetProcAddress(
          "eglQueryDeviceStringEXT");
  EGLAttrib device = 0;
  if (queryDisplay && queryDevice &&
      queryDisplay(display, EGL_DEVICE_EXT, &device) && device) {
    const char *node =
        queryDevice((EGLDeviceEXT)device, EGL_DRM_RENDER_NODE_FILE_EXT);
    if (node && strlen(node) < sizeof(gles->node))
      strcpy(gles->node, node);
  }
  if (!gles->createImage || !gles->destroyImage || !gles->targetTexture ||
      !gles->node[0]) {
    release_gles(gles);
    return NULL;
  }
  return gles;
}

const char *sv_gles_render_node(SVGles *gles) { return gles->node; }

// Deletes released textures; requires the context to be current.
void sv_gles_collect(SVGles *gles) {
  pthread_mutex_lock(&gles->lock);
  struct Garbage *garbage = gles->garbage;
  gles->garbage = NULL;
  pthread_mutex_unlock(&gles->lock);
  while (garbage) {
    struct Garbage *next = garbage->next;
    glDeleteTextures(2, garbage->textures);
    for (int i = 0; i < 2; ++i)
      if (garbage->images[i])
        gles->destroyImage(gles->display, garbage->images[i]);
    free(garbage);
    garbage = next;
  }
}

// Collects with the context current; frames Skia still holds afterwards can
// only free their EGL images, so callers drain the device first.
void sv_gles_close(SVGles *gles) {
  sv_gles_collect(gles);
  pthread_mutex_lock(&gles->lock);
  gles->closed = true;
  pthread_mutex_unlock(&gles->lock);
  release_gles(gles);
}

SVHardwareFrame *sv_hardware_frame(AVFrame *source, float chromaX) {
  SVHardwareFrame *frame = calloc(1, sizeof(*frame));
  if (!frame)
    return NULL;
  frame->exported = av_frame_alloc();
  if (!frame->exported) {
    free(frame);
    return NULL;
  }
  frame->exported->format = AV_PIX_FMT_DRM_PRIME;
  if (av_hwframe_map(frame->exported, source, AV_HWFRAME_MAP_READ) < 0) {
    av_frame_free(&frame->exported);
    free(frame);
    return NULL;
  }
  frame->source = av_frame_clone(source);
  atomic_init(&frame->references, 1);
  frame->width = source->width;
  frame->height = source->height;
  frame->chromaX = chromaX;
  return frame;
}

static void retain_frame(void *frame) {
  atomic_fetch_add(&((SVHardwareFrame *)frame)->references, 1);
}

void sv_hardware_release(SVHardwareFrame *frame) {
  if (!frame || atomic_fetch_sub(&frame->references, 1) != 1)
    return;
  // Implicit dma-buf fences order the decoder's reuse after GL sampling.
  av_frame_free(&frame->exported);
  av_frame_free(&frame->source);
  SVGles *gles = frame->gles;
  if (gles) {
    struct Garbage *garbage = malloc(sizeof(*garbage));
    pthread_mutex_lock(&gles->lock);
    if (gles->closed || !garbage) {
      // No current context remains to delete the two texture names.
      for (int i = 0; i < 2; ++i)
        if (frame->images[i])
          gles->destroyImage(gles->display, frame->images[i]);
      free(garbage);
    } else {
      memcpy(garbage->images, frame->images, sizeof(garbage->images));
      memcpy(garbage->textures, frame->textures, sizeof(garbage->textures));
      garbage->next = gles->garbage;
      gles->garbage = garbage;
    }
    pthread_mutex_unlock(&gles->lock);
    release_gles(gles);
  }
  free(frame);
}

static void release_owner(void *frame, uint32_t state) {
  (void)state;
  sv_hardware_release(frame);
}

typedef struct {
  int object;
  ptrdiff_t offset, pitch;
} Plane;

static void *import_plane(SVGles *gles, const AVDRMFrameDescriptor *d,
                          Plane plane, uint32_t format, int width, int height) {
  const AVDRMObjectDescriptor *object = &d->objects[plane.object];
  EGLint attributes[] = {EGL_WIDTH,
                         width,
                         EGL_HEIGHT,
                         height,
                         EGL_LINUX_DRM_FOURCC_EXT,
                         (EGLint)format,
                         EGL_DMA_BUF_PLANE0_FD_EXT,
                         object->fd,
                         EGL_DMA_BUF_PLANE0_OFFSET_EXT,
                         (EGLint)plane.offset,
                         EGL_DMA_BUF_PLANE0_PITCH_EXT,
                         (EGLint)plane.pitch,
                         EGL_NONE,
                         0,
                         EGL_NONE,
                         0,
                         EGL_NONE};
  if (gles->modifiers && object->format_modifier != SV_MODIFIER_INVALID) {
    attributes[12] = EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT;
    attributes[13] = (EGLint)(object->format_modifier & 0xffffffffu);
    attributes[14] = EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT;
    attributes[15] = (EGLint)(object->format_modifier >> 32);
  }
  EGLImageKHR image = gles->createImage(
      gles->display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attributes);
  return image == EGL_NO_IMAGE_KHR ? NULL : image;
}

// Wraps the luma and chroma planes as R8 / RG8 textures on the current
// context. Zero texture names report failure.
SVGlesPlanes sv_gles_bind(SVGles *gles, SVHardwareFrame *frame) {
  sv_gles_collect(gles);
  SVGlesPlanes result = {0};
  const AVDRMFrameDescriptor *d =
      (const AVDRMFrameDescriptor *)frame->exported->data[0];
  Plane planes[2];
  int count = 0;
  for (int l = 0; l < d->nb_layers; ++l)
    for (int p = 0; p < d->layers[l].nb_planes && count < 3; ++p, ++count)
      if (count < 2)
        planes[count] = (Plane){d->layers[l].planes[p].object_index,
                                d->layers[l].planes[p].offset,
                                d->layers[l].planes[p].pitch};
  if (count != 2 || frame->gles)
    return result;
  for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i) {
  }
  int widths[] = {frame->width, (frame->width + 1) / 2};
  int heights[] = {frame->height, (frame->height + 1) / 2};
  uint32_t formats[] = {SV_FORMAT_R8, SV_FORMAT_GR88};
  for (int i = 0; i < 2; ++i)
    frame->images[i] =
        import_plane(gles, d, planes[i], formats[i], widths[i], heights[i]);
  glGenTextures(2, frame->textures);
  for (int i = 0; i < 2 && frame->images[i]; ++i) {
    glBindTexture(GL_TEXTURE_2D, frame->textures[i]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gles->targetTexture(GL_TEXTURE_2D, frame->images[i]);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  // The frame owns its GL objects from here; release queues their deletion.
  atomic_fetch_add(&gles->references, 1);
  frame->gles = gles;
  if (!frame->images[0] || !frame->images[1] || glGetError() != GL_NO_ERROR)
    return result;
  return (SVGlesPlanes){frame->textures[0],
                        frame->textures[1],
                        widths[0],
                        heights[0],
                        widths[1],
                        heights[1],
                        {frame, retain_frame, release_owner},
                        frame->chromaX};
}
