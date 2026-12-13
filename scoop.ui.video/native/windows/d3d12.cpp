#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d12.h>

#include <atomic>
#include <mutex>
#include <new>
#include <vector>

extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d12va.h>
}

#include "hardware.h"

namespace {

// One command list per submission; reused once the GPU has passed its fence.
struct Recorder {
  ID3D12CommandAllocator *allocator;
  ID3D12GraphicsCommandList *list;
  uint64_t done;
};

} // namespace

struct SVD3D12 {
  std::atomic<int> references{1};
  ID3D12Device *device = nullptr;
  ID3D12CommandQueue *queue = nullptr;
  AVBufferRef *hardware = nullptr;
  // Signalled on Skia's queue after each plane copy.
  ID3D12Fence *fence = nullptr;
  uint64_t submitted = 0;
  std::mutex lock;
  std::vector<Recorder> recorders;
};

struct SVHardwareFrame {
  std::atomic<int> references{1};
  AVFrame *source = nullptr;
  int32_t width = 0, height = 0;
  float chromaX = 0;
  // Set by the first bind; the copies are complete once fence reaches copied.
  SVD3D12 *d3d12 = nullptr;
  ID3D12Resource *planes[2] = {};
  uint64_t copied = 0;
};

typedef struct {
  void *payload;
  void (*retain)(void *);
  void (*release)(void *, uint32_t);
} SVImageOwner;

typedef struct {
  void *y, *uv;
  int32_t width, height, uvWidth, uvHeight;
  SVImageOwner owner;
  float chromaX;
} SVD3D12Planes;

template <typename T> static void release_com(T *&object) {
  if (object)
    object->Release();
  object = nullptr;
}

// Blocks until the GPU passes value; a null event makes the call synchronous.
static void wait_fence(ID3D12Fence *fence, uint64_t value) {
  if (fence->GetCompletedValue() < value)
    fence->SetEventOnCompletion(value, nullptr);
}

static void release_d3d12(SVD3D12 *d3d12) {
  if (d3d12->references.fetch_sub(1) != 1)
    return;
  if (d3d12->fence)
    wait_fence(d3d12->fence, d3d12->submitted);
  for (Recorder &recorder : d3d12->recorders) {
    release_com(recorder.list);
    release_com(recorder.allocator);
  }
  release_com(d3d12->fence);
  av_buffer_unref(&d3d12->hardware);
  release_com(d3d12->queue);
  release_com(d3d12->device);
  delete d3d12;
}

extern "C" {

// Decodes on Skia's device so the plane copies stay in video memory. Returns
// NULL when the device has no D3D12 video decode support.
SVD3D12 *sv_d3d12_open(void *adapter, void *device, void *queue) {
  (void)adapter;
  auto *d3d12 = new (std::nothrow) SVD3D12();
  if (!d3d12)
    return nullptr;
  d3d12->device = static_cast<ID3D12Device *>(device);
  d3d12->device->AddRef();
  d3d12->queue = static_cast<ID3D12CommandQueue *>(queue);
  d3d12->queue->AddRef();
  bool ready = SUCCEEDED(d3d12->device->CreateFence(
      0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&d3d12->fence)));
  if (ready) {
    d3d12->hardware = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D12VA);
    ready = d3d12->hardware != nullptr;
  }
  if (ready) {
    auto *context = reinterpret_cast<AVHWDeviceContext *>(d3d12->hardware->data);
    auto *hwctx = static_cast<AVD3D12VADeviceContext *>(context->hwctx);
    // The device context releases its own reference.
    d3d12->device->AddRef();
    hwctx->device = d3d12->device;
    ready = av_hwdevice_ctx_init(d3d12->hardware) >= 0;
  }
  if (!ready) {
    release_d3d12(d3d12);
    return nullptr;
  }
  return d3d12;
}

AVBufferRef *sv_d3d12_device(void *d3d12) {
  return av_buffer_ref(static_cast<SVD3D12 *>(d3d12)->hardware);
}

// Frames already bound keep the device alive until Skia releases them.
void sv_d3d12_close(SVD3D12 *d3d12) { release_d3d12(d3d12); }

SVHardwareFrame *sv_hardware_frame(AVFrame *source, float chromaX) {
  auto *frame = new (std::nothrow) SVHardwareFrame();
  if (!frame)
    return nullptr;
  frame->source = av_frame_clone(source);
  if (!frame->source) {
    delete frame;
    return nullptr;
  }
  frame->width = source->width;
  frame->height = source->height;
  frame->chromaX = chromaX;
  return frame;
}

void sv_hardware_release(SVHardwareFrame *frame) {
  if (!frame || frame->references.fetch_sub(1) != 1)
    return;
  if (SVD3D12 *d3d12 = frame->d3d12) {
    // The decoder may rewrite the picture once it returns to the pool.
    wait_fence(d3d12->fence, frame->copied);
    release_com(frame->planes[0]);
    release_com(frame->planes[1]);
    release_d3d12(d3d12);
  }
  av_frame_free(&frame->source);
  delete frame;
}

} // extern "C"

static void retain_frame(void *frame) {
  static_cast<SVHardwareFrame *>(frame)->references.fetch_add(1);
}

static void release_owner(void *frame, uint32_t state) {
  (void)state;
  sv_hardware_release(static_cast<SVHardwareFrame *>(frame));
}

static ID3D12Resource *create_plane(ID3D12Device *device, DXGI_FORMAT format,
                                    int width, int height) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = static_cast<UINT64>(width);
  desc.Height = static_cast<UINT>(height);
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  ID3D12Resource *resource = nullptr;
  if (FAILED(device->CreateCommittedResource(
          &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
          nullptr, IID_PPV_ARGS(&resource))))
    return nullptr;
  return resource;
}

static Recorder *next_recorder(SVD3D12 *d3d12) {
  const uint64_t completed = d3d12->fence->GetCompletedValue();
  for (Recorder &recorder : d3d12->recorders)
    if (recorder.done <= completed) {
      if (FAILED(recorder.allocator->Reset()) ||
          FAILED(recorder.list->Reset(recorder.allocator, nullptr)))
        return nullptr;
      return &recorder;
    }
  Recorder recorder = {};
  if (FAILED(d3d12->device->CreateCommandAllocator(
          D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&recorder.allocator))))
    return nullptr;
  if (FAILED(d3d12->device->CreateCommandList(
          0, D3D12_COMMAND_LIST_TYPE_DIRECT, recorder.allocator, nullptr,
          IID_PPV_ARGS(&recorder.list)))) {
    release_com(recorder.allocator);
    return nullptr;
  }
  d3d12->recorders.push_back(recorder);
  return &d3d12->recorders.back();
}

static UINT plane_subresource(const D3D12_RESOURCE_DESC &desc, UINT slice,
                              UINT plane) {
  return slice * desc.MipLevels + plane * desc.MipLevels * desc.DepthOrArraySize;
}

// Copies the luma and chroma planes into R8 / RG8 textures on Skia's queue,
// after the decoder's fence. Null textures report failure.
extern "C" SVD3D12Planes sv_d3d12_bind(SVD3D12 *d3d12, SVHardwareFrame *frame) {
  SVD3D12Planes result = {};
  if (frame->d3d12)
    return result;
  const auto *picture =
      reinterpret_cast<const AVD3D12VAFrame *>(frame->source->data[0]);
  if (!picture || !picture->texture)
    return result;
  const int widths[] = {frame->width, (frame->width + 1) / 2};
  const int heights[] = {frame->height, (frame->height + 1) / 2};
  const DXGI_FORMAT formats[] = {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8_UNORM};
  // The frame owns its textures from here; release frees them.
  d3d12->references.fetch_add(1);
  frame->d3d12 = d3d12;
  for (int i = 0; i < 2; ++i) {
    frame->planes[i] = create_plane(d3d12->device, formats[i], widths[i],
                                    heights[i]);
    if (!frame->planes[i])
      return result;
  }
  std::lock_guard<std::mutex> guard(d3d12->lock);
  Recorder *recorder = next_recorder(d3d12);
  if (!recorder)
    return result;
  const D3D12_RESOURCE_DESC source = picture->texture->GetDesc();
  D3D12_RESOURCE_BARRIER barriers[2] = {};
  for (int i = 0; i < 2; ++i) {
    D3D12_TEXTURE_COPY_LOCATION to = {};
    to.pResource = frame->planes[i];
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    to.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION from = {};
    from.pResource = picture->texture;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.SubresourceIndex = plane_subresource(
        source, static_cast<UINT>(picture->subresource_index), i);
    // Decoder surfaces are padded to the macroblock size; copy the picture.
    const D3D12_BOX box = {0, 0, 0, static_cast<UINT>(widths[i]),
                           static_cast<UINT>(heights[i]), 1};
    recorder->list->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
    barriers[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barriers[i].Transition.pResource = frame->planes[i];
    barriers[i].Transition.Subresource =
        D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barriers[i].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barriers[i].Transition.StateAfter =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  }
  recorder->list->ResourceBarrier(2, barriers);
  if (FAILED(recorder->list->Close()))
    return result;
  // The decoder signals its own fence once the picture is written.
  const AVD3D12VASyncContext &sync = picture->sync_ctx;
  if (sync.fence && FAILED(d3d12->queue->Wait(sync.fence, sync.fence_value)))
    return result;
  ID3D12CommandList *lists[] = {recorder->list};
  d3d12->queue->ExecuteCommandLists(1, lists);
  const uint64_t value = d3d12->submitted + 1;
  if (FAILED(d3d12->queue->Signal(d3d12->fence, value))) {
    // Only a removed device fails here; never reuse the submitted list.
    recorder->done = UINT64_MAX;
    return result;
  }
  d3d12->submitted = value;
  recorder->done = value;
  frame->copied = value;
  return {frame->planes[0],
          frame->planes[1],
          widths[0],
          heights[0],
          widths[1],
          heights[1],
          {frame, retain_frame, release_owner},
          frame->chromaX};
}
