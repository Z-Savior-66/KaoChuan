#pragma once
#include <cuda_runtime.h>
#include <cuda_fp16.h>

#include "../mem/gpu_image.h"
#include "capture/nv12_color.h"

void launch_resize_bgr_u8_to_chw_rgb_f16(
    const GpuFrame& src,
    __half* dstChw,
    int width, int height,
    cudaStream_t stream,
    bool letterbox = false
);

void launch_nv12_to_chw_rgb_f16(const GpuFrame& packed, int planeHeight,
    int left, int top, int sourceWidth, int sourceHeight, __half* dst,
    int width, int height, cudaStream_t stream, bool letterbox = false, bool limitedRange = false,
    capture::Nv12ColorMatrix matrix = capture::Nv12ColorMatrix::Legacy);
void launch_nv12_roi_to_bgr(const GpuFrame& packed, int planeHeight,
    int left, int top, const GpuFrame& dst, int roiX, int roiY, int roiW, int roiH,
    cudaStream_t stream, bool limitedRange = false,
    capture::Nv12ColorMatrix matrix = capture::Nv12ColorMatrix::Legacy);
