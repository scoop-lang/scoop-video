#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hardware.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

// Resolve all calls at runtime so a GLES-only installation needs no Vulkan
// loader.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#define INSTANCE_FUNCTIONS(F)                                                  \
  F(EnumerateDeviceExtensionProperties)                                        \
  F(GetPhysicalDeviceProperties2)                                              \
  F(GetPhysicalDeviceFormatProperties2)                                        \
  F(GetPhysicalDeviceImageFormatProperties2)                                   \
  F(GetPhysicalDeviceMemoryProperties)
#define DEVICE_FUNCTIONS(F)                                                    \
  F(CreateImage)                                                               \
  F(GetImageMemoryRequirements)                                                \
  F(AllocateMemory)                                                            \
  F(BindImageMemory)                                                           \
  F(DestroyImage)                                                              \
  F(FreeMemory)                                                                \
  F(CreateCommandPool)                                                         \
  F(DestroyCommandPool)                                                        \
  F(AllocateCommandBuffers)                                                    \
  F(BeginCommandBuffer)                                                        \
  F(CmdPipelineBarrier)                                                        \
  F(CmdCopyImage)                                                              \
  F(EndCommandBuffer)                                                          \
  F(CreateFence)                                                               \
  F(DestroyFence)                                                              \
  F(GetFenceStatus)                                                            \
  F(WaitForFences)                                                             \
  F(QueueSubmit)

typedef struct {
  uint64_t modifier;
  int planes;
  VkExtent3D maxExtent;
} ImportSupport;

struct SVVulkan {
  SVRenderNode render;
  atomic_int references;
  void *loader;
  VkPhysicalDevice physical;
  VkDevice device;
  VkQueue queue;
  uint32_t family;
  VkPhysicalDeviceMemoryProperties memory;
  // The decoder's reader thread checks capability only on a layout change.
  ImportSupport support[2];
  // Only the UI thread submits and retires copies.
  SVHardwareFrame *pending;
#define DECLARE(name) PFN_vk##name name;
  INSTANCE_FUNCTIONS(DECLARE)
  DEVICE_FUNCTIONS(DECLARE)
  DECLARE(GetMemoryFdPropertiesKHR)
#undef DECLARE
};

typedef struct {
  VkImage image;
  VkDeviceMemory memory;
  uint32_t family;
} Plane;

struct SVVkFrame {
  SVVulkan *vk;
  VkExtent3D extent[2];
  Plane input[2], output[2];
  VkCommandPool pool;
  VkFence done;
  SVHardwareFrame *next;
};

typedef struct {
  void *y, *uv;
  int32_t width, height, uvWidth, uvHeight;
  SVImageOwner owner;
  float chromaX;
} SVVkPlanes;

static bool load_functions(SVVulkan *vk, VkInstance instance,
                           PFN_vkGetDeviceProcAddr *deviceProc) {
  vk->loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!vk->loader)
    return false;
  PFN_vkGetInstanceProcAddr get =
      (PFN_vkGetInstanceProcAddr)dlsym(vk->loader, "vkGetInstanceProcAddr");
  if (!get)
    return false;
  PFN_vkGetDeviceProcAddr device =
      (PFN_vkGetDeviceProcAddr)get(instance, "vkGetDeviceProcAddr");
  if (!device)
    return false;
#define LOAD_INSTANCE(name)                                                    \
  vk->name = (PFN_vk##name)get(instance, "vk" #name);                          \
  if (!vk->name)                                                               \
    return false;
#define LOAD_DEVICE(name)                                                      \
  vk->name = (PFN_vk##name)device(vk->device, "vk" #name);                     \
  if (!vk->name)                                                               \
    return false;
  INSTANCE_FUNCTIONS(LOAD_INSTANCE)
  DEVICE_FUNCTIONS(LOAD_DEVICE)
#undef LOAD_INSTANCE
#undef LOAD_DEVICE
  *deviceProc = device;
  vk->GetPhysicalDeviceMemoryProperties(vk->physical, &vk->memory);
  return true;
}

static bool render_node(SVVulkan *vk) {
  uint32_t count = 0;
  if (vk->EnumerateDeviceExtensionProperties(vk->physical, NULL, &count,
                                             NULL) != VK_SUCCESS ||
      !count)
    return false;
  VkExtensionProperties *extensions = calloc(count, sizeof(*extensions));
  if (!extensions)
    return false;
  bool supported = false;
  if (vk->EnumerateDeviceExtensionProperties(vk->physical, NULL, &count,
                                             extensions) == VK_SUCCESS) {
    for (uint32_t i = 0; i < count; ++i)
      if (strcmp(extensions[i].extensionName,
                 VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME) == 0)
        supported = true;
  }
  free(extensions);
  if (!supported)
    return false;
  VkPhysicalDeviceDrmPropertiesEXT drm = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT};
  VkPhysicalDeviceProperties2 properties = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drm};
  vk->GetPhysicalDeviceProperties2(vk->physical, &properties);
  if (!drm.hasRender)
    return false;
  snprintf(vk->render.path, sizeof(vk->render.path), "/dev/dri/renderD%u",
           (unsigned)drm.renderMinor);
  struct stat node;
  return stat(vk->render.path, &node) == 0 && S_ISCHR(node.st_mode) &&
         major(node.st_rdev) == drm.renderMajor &&
         minor(node.st_rdev) == drm.renderMinor;
}

static void release_vulkan(SVVulkan *vk) {
  if (atomic_fetch_sub(&vk->references, 1) != 1)
    return;
  if (vk->loader)
    dlclose(vk->loader);
  free(vk);
}

SVVulkan *sv_vulkan_open(void *instance, void *physical, void *device,
                         void *queue, uint32_t family) {
  SVVulkan *vk = calloc(1, sizeof(*vk));
  if (!vk)
    return NULL;
  atomic_init(&vk->references, 1);
  vk->physical = physical;
  vk->device = device;
  vk->queue = queue;
  vk->family = family;
  vk->render.vulkan = vk;
  // scoop.graphics enables DMA-BUF, DRM modifiers and FOREIGN together for
  // window devices. A Vulkan offscreen device need not enable any of them.
  PFN_vkGetDeviceProcAddr get;
  if (load_functions(vk, instance, &get) &&
      get(device, "vkGetImageDrmFormatModifierPropertiesEXT")) {
    vk->GetMemoryFdPropertiesKHR = (PFN_vkGetMemoryFdPropertiesKHR)get(
        device, "vkGetMemoryFdPropertiesKHR");
    if (vk->GetMemoryFdPropertiesKHR && render_node(vk))
      return vk;
  }
  release_vulkan(vk);
  return NULL;
}

const SVRenderNode *sv_vulkan_render_node(SVVulkan *vk) { return &vk->render; }

static const VkExternalMemoryHandleTypeFlagBits dmaBuf =
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

// A driver may expose a modifier for display but not support transfer reads
// from imported memory. Check both the memory plane count and the exact usage.
static bool query_import(SVVulkan *vk, VkFormat format, const SVDrmLayer *layer,
                         ImportSupport *support) {
  uint64_t modifier = layer->object->format_modifier;
  if (modifier == SV_MODIFIER_INVALID)
    return false;
  VkDrmFormatModifierPropertiesListEXT list = {
      .sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
  VkFormatProperties2 properties = {
      .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &list};
  vk->GetPhysicalDeviceFormatProperties2(vk->physical, format, &properties);
  if (!list.drmFormatModifierCount)
    return false;
  list.pDrmFormatModifierProperties = calloc(
      list.drmFormatModifierCount, sizeof(VkDrmFormatModifierPropertiesEXT));
  if (!list.pDrmFormatModifierProperties)
    return false;
  vk->GetPhysicalDeviceFormatProperties2(vk->physical, format, &properties);
  bool found = false;
  for (uint32_t i = 0; i < list.drmFormatModifierCount; ++i) {
    VkDrmFormatModifierPropertiesEXT p = list.pDrmFormatModifierProperties[i];
    if (p.drmFormatModifier == modifier &&
        p.drmFormatModifierPlaneCount == (uint32_t)layer->count &&
        (p.drmFormatModifierTilingFeatures &
         VK_FORMAT_FEATURE_TRANSFER_SRC_BIT))
      found = true;
  }
  free(list.pDrmFormatModifierProperties);
  if (!found)
    return false;
  VkPhysicalDeviceImageDrmFormatModifierInfoEXT drm = {
      .sType =
          VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT,
      .drmFormatModifier = modifier,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
  VkPhysicalDeviceExternalImageFormatInfo external = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
      .pNext = &drm,
      .handleType = dmaBuf};
  VkPhysicalDeviceImageFormatInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .pNext = &external,
      .format = format,
      .type = VK_IMAGE_TYPE_2D,
      .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
  VkExternalImageFormatProperties imported = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
  VkImageFormatProperties2 result = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &imported};
  if (vk->GetPhysicalDeviceImageFormatProperties2(vk->physical, &info,
                                                  &result) != VK_SUCCESS ||
      !(imported.externalMemoryProperties.externalMemoryFeatures &
        VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT))
    return false;
  *support = (ImportSupport){modifier, layer->count,
                             result.imageFormatProperties.maxExtent};
  return true;
}

static uint32_t memory_type(SVVulkan *vk, uint32_t bits) {
  uint32_t index = UINT32_MAX;
  for (uint32_t i = 0; i < vk->memory.memoryTypeCount; ++i) {
    VkMemoryPropertyFlags flags = vk->memory.memoryTypes[i].propertyFlags;
    if (!(bits & (1u << i)) ||
        (flags & (VK_MEMORY_PROPERTY_PROTECTED_BIT |
                  VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)))
      continue;
    if (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
      return i;
    index = i;
  }
  return index;
}

// Import a VA plane or create an optimal-tiling, same-device texture suitable
// for GpuDevice.importImage. The DRM and Ganesh tilings cannot be interchanged.
static bool create_plane(SVVulkan *vk, Plane *plane, VkFormat format,
                         VkExtent3D extent, const SVDrmLayer *layer) {
  plane->family = layer ? VK_QUEUE_FAMILY_FOREIGN_EXT : vk->family;
  VkImageCreateInfo image = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = format,
                             .extent = extent,
                             .mipLevels = 1,
                             .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                      VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                      VK_IMAGE_USAGE_SAMPLED_BIT,
                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
  VkSubresourceLayout layouts[AV_DRM_MAX_PLANES] = {0};
  VkImageDrmFormatModifierExplicitCreateInfoEXT drm = {
      .sType =
          VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
      .pPlaneLayouts = layouts};
  VkExternalMemoryImageCreateInfo external = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
      .pNext = &drm,
      .handleTypes = dmaBuf};
  if (layer) {
    ImportSupport *support = &vk->support[format == VK_FORMAT_R8_UNORM ? 0 : 1];
    if ((support->modifier != layer->object->format_modifier ||
         support->planes != layer->count) &&
        !query_import(vk, format, layer, support))
      return false;
    if (extent.width > support->maxExtent.width ||
        extent.height > support->maxExtent.height)
      return false;
    for (int i = 0; i < layer->count; ++i) {
      layouts[i].offset = layer->planes[i].offset;
      layouts[i].rowPitch = layer->planes[i].pitch;
    }
    drm.drmFormatModifier = layer->object->format_modifier;
    drm.drmFormatModifierPlaneCount = layer->count;
    image.pNext = &external;
    image.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
    image.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  }
  VkImage handle;
  if (vk->CreateImage(vk->device, &image, NULL, &handle) != VK_SUCCESS)
    return false;
  plane->image = handle;
  VkMemoryRequirements requirements;
  vk->GetImageMemoryRequirements(vk->device, plane->image, &requirements);
  VkMemoryDedicatedAllocateInfo dedicated = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
      .image = plane->image};
  VkMemoryAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                .pNext = &dedicated,
                                .allocationSize = requirements.size};
  VkImportMemoryFdInfoKHR fd = {.sType =
                                    VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
                                .handleType = dmaBuf,
                                .fd = -1};
  if (layer) {
    const AVDRMObjectDescriptor *object = layer->object;
    VkMemoryFdPropertiesKHR props = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    if (object->size < requirements.size ||
        vk->GetMemoryFdPropertiesKHR(vk->device, dmaBuf, object->fd, &props) !=
            VK_SUCCESS)
      return false;
    requirements.memoryTypeBits &= props.memoryTypeBits;
    alloc.allocationSize = object->size;
    dedicated.pNext = &fd;
  }
  alloc.memoryTypeIndex = memory_type(vk, requirements.memoryTypeBits);
  if (alloc.memoryTypeIndex == UINT32_MAX)
    return false;
  // FFmpeg owns the exported FD. Vulkan consumes our duplicate on success only.
  if (layer && (fd.fd = fcntl(layer->object->fd, F_DUPFD_CLOEXEC, 0)) < 0)
    return false;
  VkDeviceMemory memory;
  if (vk->AllocateMemory(vk->device, &alloc, NULL, &memory) != VK_SUCCESS) {
    if (fd.fd >= 0)
      close(fd.fd);
    return false;
  }
  plane->memory = memory;
  return vk->BindImageMemory(vk->device, plane->image, plane->memory, 0) ==
         VK_SUCCESS;
}

static const VkFormat formats[2] = {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM};

// Only device operations on the reader thread. Prepare the real import here,
// while FFmpeg can still download a frame with an unsupported driver layout.
bool sv_vulkan_prepare(SVVulkan *vk, SVHardwareFrame *frame) {
  SVVkFrame *picture = calloc(1, sizeof(*picture));
  if (!picture)
    return false;
  frame->vulkan = picture;
  picture->vk = vk;
  atomic_fetch_add(&vk->references, 1);
  picture->extent[0] = (VkExtent3D){frame->width, frame->height, 1};
  picture->extent[1] =
      (VkExtent3D){(frame->width + 1) / 2, (frame->height + 1) / 2, 1};
  for (int i = 0; i < 2; ++i)
    if (!create_plane(vk, &picture->input[i], formats[i], picture->extent[i],
                      &frame->layers[i]) ||
        !create_plane(vk, &picture->output[i], formats[i], picture->extent[i],
                      NULL))
      return false;
  return true;
}

static void release_input(SVVkFrame *picture) {
  SVVulkan *vk = picture->vk;
  vk->DestroyFence(vk->device, picture->done, NULL);
  vk->DestroyCommandPool(vk->device, picture->pool, NULL);
  for (int i = 0; i < 2; ++i) {
    vk->DestroyImage(vk->device, picture->input[i].image, NULL);
    vk->FreeMemory(vk->device, picture->input[i].memory, NULL);
    picture->input[i] = (Plane){0};
  }
  picture->pool = VK_NULL_HANDLE;
  picture->done = VK_NULL_HANDLE;
}

void sv_vulkan_release(SVVkFrame *picture) {
  SVVulkan *vk = picture->vk;
  if (picture->input[0].image)
    release_input(picture);
  for (int i = 0; i < 2; ++i) {
    vk->DestroyImage(vk->device, picture->output[i].image, NULL);
    vk->FreeMemory(vk->device, picture->output[i].memory, NULL);
  }
  free(picture);
  release_vulkan(vk);
}

static const VkImageSubresourceRange color = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1,
                                              0, 1};

// The mapped VA surface is already synchronized for reading. Acquire it from
// its owner in GENERAL (UNDEFINED would discard the decoded contents), then
// return it in GENERAL before releasing it back to FFmpeg's VA surface pool.
static void record_copy(SVVkFrame *picture, VkCommandBuffer cmd) {
  SVVulkan *vk = picture->vk;
  VkImageMemoryBarrier before[4], after[4];
  for (int i = 0; i < 2; ++i) {
    before[i] = (VkImageMemoryBarrier){
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = picture->input[i].family,
        .dstQueueFamilyIndex = vk->family,
        .image = picture->input[i].image,
        .subresourceRange = color};
    before[i + 2] = (VkImageMemoryBarrier){
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = picture->output[i].image,
        .subresourceRange = color};
    after[i] = (VkImageMemoryBarrier){
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = vk->family,
        .dstQueueFamilyIndex = picture->input[i].family,
        .image = picture->input[i].image,
        .subresourceRange = color};
    after[i + 2] = (VkImageMemoryBarrier){
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = picture->output[i].image,
        .subresourceRange = color};
  }
  vk->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 4,
                         before);
  for (int i = 0; i < 2; ++i) {
    VkImageSubresourceLayers sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkImageCopy copy = {.srcSubresource = sub,
                        .dstSubresource = sub,
                        .extent = picture->extent[i]};
    vk->CmdCopyImage(cmd, picture->input[i].image,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     picture->output[i].image,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
  }
  vk->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                         NULL, 4, after);
}

// Keep a reference through the copy even if the user closes the VideoFrame or
// importImage fails before Skia takes ownership. Never wait in owner callbacks.
static void collect(SVVulkan *vk, bool drain) {
  SVHardwareFrame **link = &vk->pending;
  while (*link) {
    SVHardwareFrame *frame = *link;
    SVVkFrame *picture = frame->vulkan;
    if (drain)
      vk->WaitForFences(vk->device, 1, &picture->done, VK_TRUE, UINT64_MAX);
    else if (vk->GetFenceStatus(vk->device, picture->done) == VK_NOT_READY) {
      link = &picture->next;
      continue;
    }
    *link = picture->next;
    // The display may retain an output image long after the copy finishes.
    // Give VA its surface back without waiting for the shader to disappear.
    release_input(picture);
    av_frame_free(&frame->exported);
    av_frame_free(&frame->source);
    sv_hardware_release(frame);
  }
}

// Called only inside GpuDevice.withNative on the canvas's graphics queue.
// Its next Skia submission samples after our transfer and layout barriers.
SVVkPlanes sv_vulkan_bind(SVVulkan *vk, SVHardwareFrame *frame) {
  collect(vk, false);
  SVVkFrame *picture = frame->vulkan;
  SVVkPlanes failure = {0};
  if (!picture || picture->vk != vk || !picture->input[0].image ||
      picture->pool)
    return failure;
  VkCommandPoolCreateInfo pool = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
      .queueFamilyIndex = vk->family};
  VkCommandPool commandPool;
  if (vk->CreateCommandPool(vk->device, &pool, NULL, &commandPool) !=
      VK_SUCCESS)
    return failure;
  picture->pool = commandPool;
  VkCommandBufferAllocateInfo alloc = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = picture->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1};
  VkCommandBuffer cmd;
  VkCommandBufferBeginInfo begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  if (vk->AllocateCommandBuffers(vk->device, &alloc, &cmd) != VK_SUCCESS ||
      vk->BeginCommandBuffer(cmd, &begin) != VK_SUCCESS)
    return failure;
  record_copy(picture, cmd);
  VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                         .commandBufferCount = 1,
                         .pCommandBuffers = &cmd};
  VkFence done;
  if (vk->EndCommandBuffer(cmd) != VK_SUCCESS ||
      vk->CreateFence(vk->device, &fence, NULL, &done) != VK_SUCCESS)
    return failure;
  picture->done = done;
  if (vk->QueueSubmit(vk->queue, 1, &submit, done) != VK_SUCCESS)
    return failure;
  SVImageOwner owner = sv_hardware_owner(frame);
  owner.retain(frame);
  picture->next = vk->pending;
  vk->pending = frame;
  return (SVVkPlanes){picture->output[0].image,
                      picture->output[1].image,
                      frame->width,
                      frame->height,
                      picture->extent[1].width,
                      picture->extent[1].height,
                      owner,
                      frame->chromaX};
}

void sv_vulkan_close(SVVulkan *vk) {
  collect(vk, true);
  release_vulkan(vk);
}
