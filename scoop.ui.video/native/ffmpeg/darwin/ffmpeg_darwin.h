// Resolve versioned libraries once, keeping them open for the process lifetime.
// Each consumer declares only the functions it needs. No FFmpeg linkage is
// required for an AVFoundation-only deployment.
#pragma once

#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>

#define SV_STRING_VALUE(n) #n
#define SV_STRING(n) SV_STRING_VALUE(n)
#define SV_DYLIB(lib, major) "lib" #lib "." SV_STRING(major) ".dylib"

static void *sv_open_dylib(const char *name) {
  const char *paths[] = {
      "@executable_path/../Frameworks/",
#if defined(__arm64__)
      "/opt/homebrew/opt/ffmpeg/lib/",
#else
      "/usr/local/opt/ffmpeg/lib/",
#endif
  };
  for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
    char path[256];
    snprintf(path, sizeof(path), "%s%s", paths[i], name);
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
    if (handle)
      return handle;
  }
  return NULL;
}

#define SV_DECLARE(lib, name) static __typeof__(&name) sv_##name;
#define SV_RESOLVE(lib, name)                                                  \
  if (!lib || !(sv_##name = dlsym(lib, #name)))                                \
    return;

#define SV_FFMPEG_LOADER(libraries, functions)                                 \
  functions(SV_DECLARE) static bool sv_loaded;                                 \
  static void sv_load(void) {                                                  \
    libraries functions(SV_RESOLVE) sv_loaded = true;                          \
  }                                                                            \
  static bool sv_available(void) {                                             \
    static pthread_once_t once = PTHREAD_ONCE_INIT;                            \
    pthread_once(&once, sv_load);                                              \
    return sv_loaded;                                                          \
  }

#define SV_FORMAT_LIBRARIES                                                    \
  void *format = sv_open_dylib(SV_DYLIB(avformat, LIBAVFORMAT_VERSION_MAJOR)); \
  void *codec = sv_open_dylib(SV_DYLIB(avcodec, LIBAVCODEC_VERSION_MAJOR));    \
  void *util = sv_open_dylib(SV_DYLIB(avutil, LIBAVUTIL_VERSION_MAJOR));
