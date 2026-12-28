#include "hardware.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <GLES3/gl3.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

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
    uint32_t textures[2];
  } *garbage;
  SVRenderNode render;
};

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
  gles->render.gles = gles;
  gles->createImage =
      (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
  gles->destroyImage =
      (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
  gles->targetTexture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress(
      "glEGLImageTargetTexture2DOES");
  gles->modifiers =
      has_extension(extensions, "EGL_EXT_image_dma_buf_import_modifiers");
  if (pthread_mutex_init(&gles->lock, NULL) != 0) {
    free(gles);
    return NULL;
  }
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
    if (node && strlen(node) < sizeof(gles->render.path))
      strcpy(gles->render.path, node);
  }
  if (!gles->createImage || !gles->destroyImage || !gles->targetTexture ||
      !gles->render.path[0]) {
    release_gles(gles);
    return NULL;
  }
  return gles;
}

const SVRenderNode *sv_gles_render_node(SVGles *gles) { return &gles->render; }

// Deletes released textures; requires the context to be current.
void sv_gles_collect(SVGles *gles) {
  pthread_mutex_lock(&gles->lock);
  struct Garbage *garbage = gles->garbage;
  gles->garbage = NULL;
  pthread_mutex_unlock(&gles->lock);
  while (garbage) {
    struct Garbage *next = garbage->next;
    glDeleteTextures(2, garbage->textures);
    free(garbage);
    garbage = next;
  }
}

// Set closed before collecting so no callback can enqueue after the final
// collection. The caller drains Skia before closing with the context current.
void sv_gles_close(SVGles *gles) {
  pthread_mutex_lock(&gles->lock);
  gles->closed = true;
  pthread_mutex_unlock(&gles->lock);
  sv_gles_collect(gles);
  release_gles(gles);
}

void sv_gles_release(SVHardwareFrame *frame) {
  SVGles *gles = frame->gles;
  // EGL images do not require a current GL context. Texture names do.
  for (int i = 0; i < 2; ++i)
    if (frame->images[i])
      gles->destroyImage(gles->display, frame->images[i]);
  if (frame->textures[0] || frame->textures[1]) {
    struct Garbage *garbage = malloc(sizeof(*garbage));
    pthread_mutex_lock(&gles->lock);
    if (gles->closed || !garbage) {
      free(garbage);
    } else {
      memcpy(garbage->textures, frame->textures, sizeof(garbage->textures));
      garbage->next = gles->garbage;
      gles->garbage = garbage;
    }
    pthread_mutex_unlock(&gles->lock);
  }
  release_gles(gles);
}

static void *import_plane(SVGles *gles, const SVDrmLayer *layer,
                          uint32_t format, int width, int height) {
  const AVDRMObjectDescriptor *object = layer->object;
  bool explicitModifier =
      gles->modifiers && object->format_modifier != SV_MODIFIER_INVALID;
  // Compressed DRM modifiers may add auxiliary memory planes to R8 or GR88.
  if (layer->count > 4 || (layer->count > 1 && !explicitModifier))
    return NULL;
  static const EGLint keys[4][5] = {
#define KEYS(n)                                                                \
  {EGL_DMA_BUF_PLANE##n##_FD_EXT, EGL_DMA_BUF_PLANE##n##_OFFSET_EXT,           \
   EGL_DMA_BUF_PLANE##n##_PITCH_EXT, EGL_DMA_BUF_PLANE##n##_MODIFIER_LO_EXT,   \
   EGL_DMA_BUF_PLANE##n##_MODIFIER_HI_EXT}
      KEYS(0), KEYS(1), KEYS(2), KEYS(3)
#undef KEYS
  };
  EGLint attributes[6 + 4 * 10 + 1] = {
      EGL_WIDTH,     width, EGL_HEIGHT, height, EGL_LINUX_DRM_FOURCC_EXT,
      (EGLint)format};
  int n = 6;
  for (int i = 0; i < layer->count; ++i) {
    const AVDRMPlaneDescriptor *plane = &layer->planes[i];
    if (plane->offset > INT_MAX || plane->pitch > INT_MAX)
      return NULL;
    EGLint values[] = {object->fd, (EGLint)plane->offset, (EGLint)plane->pitch,
                       (EGLint)object->format_modifier,
                       (EGLint)(object->format_modifier >> 32)};
    for (int k = 0; k < (explicitModifier ? 5 : 3); ++k) {
      attributes[n++] = keys[i][k];
      attributes[n++] = values[k];
    }
  }
  attributes[n] = EGL_NONE;
  EGLImageKHR image = gles->createImage(
      gles->display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attributes);
  return image == EGL_NO_IMAGE_KHR ? NULL : image;
}

// DMA-BUF import uses EGL_NO_CONTEXT. Like Vulkan, check it on the reader
// thread so FFmpeg can still download driver layouts this GPU does not accept.
bool sv_gles_prepare(SVGles *gles, SVHardwareFrame *frame) {
  atomic_fetch_add(&gles->references, 1);
  frame->gles = gles;
  frame->images[0] = import_plane(gles, &frame->layers[0], SV_FORMAT_R8,
                                  frame->width, frame->height);
  frame->images[1] =
      import_plane(gles, &frame->layers[1], SV_FORMAT_GR88,
                   (frame->width + 1) / 2, (frame->height + 1) / 2);
  return frame->images[0] && frame->images[1];
}

// Wraps the luma and chroma planes as R8 / RG8 textures on the current
// context. Zero texture names report failure.
SVGlesPlanes sv_gles_bind(SVGles *gles, SVHardwareFrame *frame) {
  sv_gles_collect(gles);
  SVGlesPlanes result = {0};
  if (frame->gles != gles || frame->textures[0] || frame->textures[1])
    return result;
  for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i) {
  }
  glGenTextures(2, frame->textures);
  for (int i = 0; i < 2; ++i) {
    glBindTexture(GL_TEXTURE_2D, frame->textures[i]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gles->targetTexture(GL_TEXTURE_2D, frame->images[i]);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  if (!frame->textures[0] || !frame->textures[1] || glGetError() != GL_NO_ERROR)
    return result;
  return (SVGlesPlanes){frame->textures[0],
                        frame->textures[1],
                        frame->width,
                        frame->height,
                        (frame->width + 1) / 2,
                        (frame->height + 1) / 2,
                        sv_hardware_owner(frame),
                        frame->chromaX};
}
