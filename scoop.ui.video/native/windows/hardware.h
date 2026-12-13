#pragma once

#include <libavutil/buffer.h>
#include <libavutil/frame.h>

#ifdef __cplusplus
extern "C" {
#endif

// The presenter's D3D12 device and copy queue, shared by its frames.
typedef struct SVD3D12 SVD3D12;

// One D3D12VA picture. The worker creates it with one reference for its Scoop
// frame; Skia adds references while it samples the plane copies, which exist
// only after the UI thread binds the frame.
typedef struct SVHardwareFrame SVHardwareFrame;

// A new reference to the presenter's D3D12VA device for one decoder.
AVBufferRef *sv_d3d12_device(void *d3d12);

SVHardwareFrame *sv_hardware_frame(AVFrame *source, float chromaX);
void sv_hardware_release(SVHardwareFrame *frame);

#ifdef __cplusplus
}
#endif
