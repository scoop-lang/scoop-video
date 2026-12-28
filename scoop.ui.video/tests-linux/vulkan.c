// Standalone native test. Lavapipe has no VA decoder, so use Vulkan-generated
// R8 / RG8 inputs to exercise the production transfer, fences and image owners.
#define _GNU_SOURCE
#include <assert.h>
#include <vulkan/vulkan_core.h>

#include "../native/linux/vulkan.c"

static VkInstance instance;
static VkCommandPool pool;
static SVVulkan *vk;

static void setup(void) {
  VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                           .apiVersion = VK_API_VERSION_1_1};
  VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                               .pApplicationInfo = &app};
  assert(vkCreateInstance(&info, NULL, &instance) == VK_SUCCESS);
  vk = calloc(1, sizeof(*vk));
  assert(vk);
  atomic_init(&vk->references, 1);
  uint32_t count = 1;
  VkResult result = vkEnumeratePhysicalDevices(instance, &count, &vk->physical);
  assert((result == VK_SUCCESS || result == VK_INCOMPLETE) && count);
  vkGetPhysicalDeviceQueueFamilyProperties(vk->physical, &count, NULL);
  VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
  assert(families);
  vkGetPhysicalDeviceQueueFamilyProperties(vk->physical, &count, families);
  while (vk->family < count &&
         !(families[vk->family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
    ++vk->family;
  free(families);
  assert(vk->family < count);
  float priority = 1.0f;
  VkDeviceQueueCreateInfo queue = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = vk->family,
      .queueCount = 1,
      .pQueuePriorities = &priority};
  VkDeviceCreateInfo device = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                               .queueCreateInfoCount = 1,
                               .pQueueCreateInfos = &queue};
  assert(vkCreateDevice(vk->physical, &device, NULL, &vk->device) ==
         VK_SUCCESS);
  vkGetDeviceQueue(vk->device, vk->family, 0, &vk->queue);
  PFN_vkGetDeviceProcAddr get;
  assert(load_functions(vk, instance, &get));
  VkCommandPoolCreateInfo commands = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = vk->family};
  assert(vkCreateCommandPool(vk->device, &commands, NULL, &pool) == VK_SUCCESS);
}

static VkCommandBuffer start(void) {
  VkCommandBuffer cmd;
  VkCommandBufferAllocateInfo alloc = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .commandBufferCount = 1};
  assert(vkAllocateCommandBuffers(vk->device, &alloc, &cmd) == VK_SUCCESS);
  VkCommandBufferBeginInfo begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  assert(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
  return cmd;
}

static void finish(VkCommandBuffer cmd) {
  assert(vkEndCommandBuffer(cmd) == VK_SUCCESS);
  VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                         .commandBufferCount = 1,
                         .pCommandBuffers = &cmd};
  assert(vkQueueSubmit(vk->queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
  assert(vkQueueWaitIdle(vk->queue) == VK_SUCCESS);
}

static SVHardwareFrame *make_frame(void) {
  SVHardwareFrame *frame = calloc(1, sizeof(*frame));
  SVVkFrame *picture = calloc(1, sizeof(*picture));
  assert(frame && picture);
  atomic_init(&frame->references, 1);
  frame->width = 16;
  frame->height = 8;
  frame->vulkan = picture;
  picture->vk = vk;
  atomic_fetch_add(&vk->references, 1);
  VkCommandBuffer cmd = start();
  for (int i = 0; i < 2; ++i) {
    VkExtent3D extent = {16u >> i, 8u >> i, 1};
    picture->extent[i] = extent;
    assert(create_plane(vk, &picture->input[i], formats[i], extent, NULL));
    assert(create_plane(vk, &picture->output[i], formats[i], extent, NULL));
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = picture->input[i].image,
        .subresourceRange = color};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                         &barrier);
    VkClearColorValue clear = {
        .float32 = {(i ? 102.f : 63.f) / 255.f, 240.f / 255.f}};
    vkCmdClearColorImage(cmd, barrier.image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1,
                         &color);
    barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                         &barrier);
  }
  finish(cmd);
  return frame;
}

static void check_pixels(SVVkPlanes planes) {
  assert(planes.width == 16 && planes.height == 8);
  assert(planes.uvWidth == 8 && planes.uvHeight == 4);
  VkBuffer buffer;
  VkDeviceMemory memory;
  VkBufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                             .size = 192,
                             .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
  assert(vkCreateBuffer(vk->device, &info, NULL, &buffer) == VK_SUCCESS);
  VkMemoryRequirements requirements;
  vkGetBufferMemoryRequirements(vk->device, buffer, &requirements);
  VkMemoryAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                .allocationSize = requirements.size};
  uint32_t flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  for (; alloc.memoryTypeIndex < vk->memory.memoryTypeCount;
       ++alloc.memoryTypeIndex) {
    uint32_t index = alloc.memoryTypeIndex;
    if ((requirements.memoryTypeBits & (1u << index)) &&
        (vk->memory.memoryTypes[index].propertyFlags & flags) == flags)
      break;
  }
  assert(alloc.memoryTypeIndex < vk->memory.memoryTypeCount);
  assert(vkAllocateMemory(vk->device, &alloc, NULL, &memory) == VK_SUCCESS);
  assert(vkBindBufferMemory(vk->device, buffer, memory, 0) == VK_SUCCESS);
  VkCommandBuffer cmd = start();
  for (int i = 0; i < 2; ++i) {
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = i ? planes.uv : planes.y,
        .subresourceRange = color};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                         &barrier);
    VkBufferImageCopy copy = {
        .bufferOffset = i * 128,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {16u >> i, 8u >> i, 1}};
    vkCmdCopyImageToBuffer(cmd, barrier.image, barrier.newLayout, buffer, 1,
                           &copy);
  }
  VkMemoryBarrier read = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                          .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &read, 0, NULL, 0,
                       NULL);
  finish(cmd);
  uint8_t *bytes;
  assert(vkMapMemory(vk->device, memory, 0, 192, 0, (void **)&bytes) ==
         VK_SUCCESS);
  for (int i = 0; i < 192; ++i)
    assert(bytes[i] == (i < 128 ? 63 : i % 2 ? 240 : 102));
  vkUnmapMemory(vk->device, memory);
  vkDestroyBuffer(vk->device, buffer, NULL);
  vkFreeMemory(vk->device, memory, NULL);
}

int main(void) {
  setup();
  VkDevice device = vk->device;
  // No extensions enabled. Do not assume every Vulkan device supports DMA-BUF.
  assert(
      !sv_vulkan_open(instance, vk->physical, device, vk->queue, vk->family));
  SVHardwareFrame *dropped = make_frame();
  assert(sv_vulkan_bind(vk, dropped).y);
  sv_hardware_release(dropped); // No Skia owner, transfer may still be pending.
  SVHardwareFrame *frame = make_frame();
  SVVkPlanes planes = sv_vulkan_bind(vk, frame);
  assert(planes.y && planes.uv && !sv_vulkan_bind(vk, frame).y);
  planes.owner.retain(frame);
  planes.owner.retain(frame);
  sv_hardware_release(frame);
  sv_vulkan_close(vk);
  assert(!frame->vulkan->input[0].image && !frame->vulkan->input[1].image);
  check_pixels(planes);
  planes.owner.release(frame, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  planes.owner.release(frame, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  vkDestroyCommandPool(device, pool, NULL);
  vkDestroyDevice(device, NULL);
  vkDestroyInstance(instance, NULL);
  puts("Vulkan NV12 transfer and owner lifetime passed");
  return 0;
}
