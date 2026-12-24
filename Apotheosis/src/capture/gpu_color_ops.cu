#include "gpu_color_ops.h"

static __global__ void fast_crosshair_sparse_kernel(const unsigned char* image,size_t step,
    int rx,int ry,int width,int height,const crosshair::UnifiedBand* bands,int count,
    crosshair::UnifiedBox box,crosshair::FastSparseTile* output,bool templateMode){
    const int x=blockIdx.x*32+threadIdx.x,y=blockIdx.y*4+threadIdx.y;
    const int lane=threadIdx.y*32+threadIdx.x;
    auto& tile=output[blockIdx.y*gridDim.x+blockIdx.x];crosshair::FastCrosshairPixel hit{};
    if(x<width&&y<height){const auto* p=image+size_t(ry+y)*step+size_t(rx+x)*3;
        hit=crosshair::fastCrosshairPixel(p[0],p[1],p[2],bands,count,box);
        if(hit.color){int q=0,v=0,n=0;
            for(int dir=0;dir<4;++dir){int xx=x+(dir==0?-3:dir==1?3:0),yy=y+(dir==2?-3:dir==3?3:0);
                if(xx<0||yy<0||xx>=width||yy>=height)continue;
                const auto* around=image+size_t(ry+yy)*step+size_t(rx+xx)*3;
                const auto p2=crosshair::fastCrosshairPixel(around[0],around[1],around[2],bands,count,box);
                v+=p2.value;if((p2.color>>6)==(hit.color>>6))q+=(p2.color&63)*4;++n;}
            crosshair::FastSparsePixel result;result.index=y*width+x;result.pixel=hit;
            result.surroundQ=n?q/n:(hit.color&63)*4;result.surroundV=n?v/n:hit.value;
            if(templateMode&&(hit.color>>6)==3&&n&&v/n-hit.value<4)hit.color=0;else tile.points[lane]=result;}}
    const unsigned mask=__ballot_sync(0xffffffff,hit.color!=0);
    if(threadIdx.x==0)tile.occupied[threadIdx.y]=mask;
}
void launch_fast_crosshair_sparse(const unsigned char* image,size_t step,int x,int y,int width,int height,
    const crosshair::UnifiedBand* bands,int count,crosshair::UnifiedBox box,
    crosshair::FastSparseTile* output,bool templateMode,cudaStream_t stream){
    const dim3 block(32,4),grid((width+31)/32,(height+3)/4);
    fast_crosshair_sparse_kernel<<<grid,block,0,stream>>>(image,step,x,y,width,height,bands,count,box,output,templateMode);
}

static __global__ void fast_crosshair_mask_kernel(const unsigned char* image,size_t step,
    int rx,int ry,int width,int height,const crosshair::UnifiedBand* bands,int count,
    crosshair::UnifiedBox box,crosshair::FastCrosshairPixel* output) {
    const int x=blockIdx.x*blockDim.x+threadIdx.x,y=blockIdx.y*blockDim.y+threadIdx.y;
    if(x>=width||y>=height)return;
    const auto* p=image+size_t(ry+y)*step+size_t(rx+x)*3;
    output[y*width+x]=crosshair::fastCrosshairPixel(p[0],p[1],p[2],bands,count,box);
}
void launch_fast_crosshair_mask(const unsigned char* image,size_t step,int x,int y,int width,int height,
    const crosshair::UnifiedBand* bands,int count,crosshair::UnifiedBox box,
    crosshair::FastCrosshairPixel* output,cudaStream_t stream) {
    if(!image||!output||!bands||count<=0||width<=0||height<=0)return;
    const dim3 block(32,8),grid((width+31)/32,(height+7)/8);
    fast_crosshair_mask_kernel<<<grid,block,0,stream>>>(image,step,x,y,width,height,bands,count,box,output);
}
#include "crosshair/am_centroid.h"
#include "crosshair/centroid_cluster.h"
#include "crosshair/compact_reticle.h"

#include <cuda_runtime.h>

static __global__ void bgra_to_bgr_u8_kernel(
    const unsigned char* __restrict__ src, int srcStep,
    unsigned char* __restrict__ dst, int dstStep,
    int width, int height)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height) return;

    const unsigned char* sp = src + y * srcStep + x * 4;
    unsigned char* dp = dst + y * dstStep + x * 3;
    dp[0] = sp[0];
    dp[1] = sp[1];
    dp[2] = sp[2];
}

void launch_bgra_to_bgr_u8(
    const unsigned char* src, size_t srcStep,
    unsigned char* dst, size_t dstStep,
    int width, int height,
    cudaStream_t stream)
{
    if (!src || !dst || width <= 0 || height <= 0)
        return;
    const dim3 block(32, 8);
    const dim3 grid((width + block.x - 1) / block.x,
                    (height + block.y - 1) / block.y);
    bgra_to_bgr_u8_kernel<<<grid, block, 0, stream>>>(
        src, static_cast<int>(srcStep), dst, static_cast<int>(dstStep), width, height);
}

static __global__ void resize_bgr_u8_bilinear_kernel(
    const unsigned char* __restrict__ src, int srcStep, int srcW, int srcH,
    unsigned char* __restrict__ dst, int dstStep, int dstW, int dstH)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= dstW || y >= dstH) return;

    const float scaleX = static_cast<float>(srcW) / static_cast<float>(dstW);
    const float scaleY = static_cast<float>(srcH) / static_cast<float>(dstH);
    const float fx = (static_cast<float>(x) + 0.5f) * scaleX - 0.5f;
    const float fy = (static_cast<float>(y) + 0.5f) * scaleY - 0.5f;

    const int x0 = max(0, min(srcW - 1, static_cast<int>(floorf(fx))));
    const int y0 = max(0, min(srcH - 1, static_cast<int>(floorf(fy))));
    const int x1 = min(srcW - 1, x0 + 1);
    const int y1 = min(srcH - 1, y0 + 1);
    const float ax = fx - floorf(fx);
    const float ay = fy - floorf(fy);

    const float w00 = (1.0f - ax) * (1.0f - ay);
    const float w01 = ax * (1.0f - ay);
    const float w10 = (1.0f - ax) * ay;
    const float w11 = ax * ay;

    const unsigned char* p00 = src + y0 * srcStep + x0 * 3;
    const unsigned char* p01 = src + y0 * srcStep + x1 * 3;
    const unsigned char* p10 = src + y1 * srcStep + x0 * 3;
    const unsigned char* p11 = src + y1 * srcStep + x1 * 3;

    unsigned char* dp = dst + y * dstStep + x * 3;
    #pragma unroll
    for (int c = 0; c < 3; ++c)
    {
        const float v = p00[c] * w00 + p01[c] * w01 + p10[c] * w10 + p11[c] * w11;
        const int iv = max(0, min(255, static_cast<int>(v + 0.5f)));
        dp[c] = static_cast<unsigned char>(iv);
    }
}

void launch_resize_bgr_u8_bilinear(
    const unsigned char* src, size_t srcStep, int srcW, int srcH,
    unsigned char* dst, size_t dstStep, int dstW, int dstH,
    cudaStream_t stream)
{
    if (!src || !dst || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0)
        return;
    const dim3 block(32, 8);
    const dim3 grid((dstW + block.x - 1) / block.x,
                    (dstH + block.y - 1) / block.y);
    resize_bgr_u8_bilinear_kernel<<<grid, block, 0, stream>>>(
        src, static_cast<int>(srcStep), srcW, srcH,
        dst, static_cast<int>(dstStep), dstW, dstH);
}

static __device__ __forceinline__ unsigned char clamp_byte(int v) {
    return (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static __global__ void nv12_to_bgr_u8_kernel(
    const unsigned char* __restrict__ y_plane, int yStep,
    const unsigned char* __restrict__ uv_plane, int uvStep,
    unsigned char* __restrict__ bgr, int bgrStep,
    int width, int height)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int yy = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || yy >= height) return;

    const int Y = (int)y_plane[yy * yStep + x];
    const int uvRow = yy >> 1;
    const int uvCol = (x >> 1) << 1;
    const int U = (int)uv_plane[uvRow * uvStep + uvCol]     - 128;
    const int V = (int)uv_plane[uvRow * uvStep + uvCol + 1] - 128;

    int R = (Y * 1024 +              1436 * V + 512) >> 10;
    int G = (Y * 1024 -  352 * U -    731 * V + 512) >> 10;
    int B = (Y * 1024 + 1815 * U              + 512) >> 10;

    unsigned char* dp = bgr + yy * bgrStep + x * 3;
    dp[0] = clamp_byte(B);
    dp[1] = clamp_byte(G);
    dp[2] = clamp_byte(R);
}

void launch_nv12_to_bgr_u8(
    const unsigned char* y, size_t yStep,
    const unsigned char* uv, size_t uvStep,
    unsigned char* bgr, size_t bgrStep,
    int width, int height,
    cudaStream_t stream)
{
    if (!y || !uv || !bgr || width <= 0 || height <= 0) return;
    const dim3 block(32, 8);
    const dim3 grid((width + block.x - 1) / block.x,
                    (height + block.y - 1) / block.y);
    nv12_to_bgr_u8_kernel<<<grid, block, 0, stream>>>(
        y,  (int)yStep,
        uv, (int)uvStep,
        bgr,(int)bgrStep,
        width, height);
}

static __global__ void nv12_to_bgr_color_kernel(
    const unsigned char* yPlane, size_t yStep, const unsigned char* uvPlane, size_t uvStep,
    unsigned char* bgr, size_t bgrStep, int width, int height, capture::Nv12ColorSpec color)
{
    const int x = blockIdx.x*blockDim.x+threadIdx.x, y = blockIdx.y*blockDim.y+threadIdx.y;
    if (x >= width || y >= height) return;
    const auto* uv = uvPlane+size_t(y/2)*uvStep+(x&~1);
    const auto pixel = capture::nv12ToBgr(yPlane[size_t(y)*yStep+x],uv[0],uv[1],color);
    auto* dst = bgr+size_t(y)*bgrStep+x*3;
    dst[0]=pixel.b; dst[1]=pixel.g; dst[2]=pixel.r;
}

void launch_nv12_to_bgr_color_u8(
    const unsigned char* y, size_t yStep, const unsigned char* uv, size_t uvStep,
    unsigned char* bgr, size_t bgrStep, int width, int height,
    capture::Nv12ColorSpec color, cudaStream_t stream)
{
    if (!y || !uv || !bgr || width <= 0 || height <= 0) return;
    const dim3 block(32,8), grid((width+31)/32,(height+7)/8);
    nv12_to_bgr_color_kernel<<<grid,block,0,stream>>>(y,yStep,uv,uvStep,bgr,bgrStep,width,height,color);
}

static __global__ void nv12_to_bgr_bt601_limited_kernel(
    const unsigned char* __restrict__ y_plane, int yStep,
    const unsigned char* __restrict__ uv_plane, int uvStep,
    unsigned char* __restrict__ bgr, int bgrStep,
    int width, int height)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int row = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || row >= height) return;

    const int yy = max(0, (int)y_plane[row * yStep + x] - 16);
    const int uvCol = (x >> 1) << 1;
    const int u = (int)uv_plane[(row >> 1) * uvStep + uvCol] - 128;
    const int v = (int)uv_plane[(row >> 1) * uvStep + uvCol + 1] - 128;
    unsigned char* dst = bgr + row * bgrStep + x * 3;
    dst[0] = clamp_byte((298 * yy + 516 * u + 128) >> 8);
    dst[1] = clamp_byte((298 * yy - 100 * u - 208 * v + 128) >> 8);
    dst[2] = clamp_byte((298 * yy + 409 * v + 128) >> 8);
}

void launch_nv12_to_bgr_bt601_limited_u8(
    const unsigned char* y, size_t yStep,
    const unsigned char* uv, size_t uvStep,
    unsigned char* bgr, size_t bgrStep,
    int width, int height,
    cudaStream_t stream)
{
    if (!y || !uv || !bgr || width <= 0 || height <= 0) return;
    const dim3 block(32, 8);
    const dim3 grid((width + block.x - 1) / block.x,
                    (height + block.y - 1) / block.y);
    nv12_to_bgr_bt601_limited_kernel<<<grid, block, 0, stream>>>(
        y, (int)yStep, uv, (int)uvStep, bgr, (int)bgrStep, width, height);
}

static __global__ void yuv444_to_bgr_u8_kernel(
    const unsigned char* __restrict__ y_p,
    const unsigned char* __restrict__ u_p,
    const unsigned char* __restrict__ v_p,
    int stride,
    unsigned char* __restrict__ bgr, int bgrStep,
    int width, int height)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int yy = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || yy >= height) return;

    const int row = yy * stride + x;
    const int Y = (int)y_p[row];
    const int U = (int)u_p[row] - 128;
    const int V = (int)v_p[row] - 128;

    int R = (Y * 1024 +              1436 * V + 512) >> 10;
    int G = (Y * 1024 -  352 * U -    731 * V + 512) >> 10;
    int B = (Y * 1024 + 1815 * U              + 512) >> 10;

    unsigned char* dp = bgr + yy * bgrStep + x * 3;
    dp[0] = clamp_byte(B);
    dp[1] = clamp_byte(G);
    dp[2] = clamp_byte(R);
}

void launch_yuv444_to_bgr_u8(
    const unsigned char* y,
    const unsigned char* u,
    const unsigned char* v,
    size_t stride,
    unsigned char* bgr, size_t bgrStep,
    int width, int height,
    cudaStream_t stream)
{
    if (!y || !u || !v || !bgr || width <= 0 || height <= 0) return;
    const dim3 block(32, 8);
    const dim3 grid((width + block.x - 1) / block.x,
                    (height + block.y - 1) / block.y);
    yuv444_to_bgr_u8_kernel<<<grid, block, 0, stream>>>(
        y, u, v, (int)stride,
        bgr, (int)bgrStep,
        width, height);
}

static __global__ void circle_mask_bgr_u8_kernel(
    unsigned char* __restrict__ img, int step,
    int width, int height,
    int cx, int cy, int radius_sq)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height) return;
    const int dx = x - cx;
    const int dy = y - cy;
    if (dx * dx + dy * dy > radius_sq)
    {
        unsigned char* p = img + y * step + x * 3;
        p[0] = 0; p[1] = 0; p[2] = 0;
    }
}

void launch_circle_mask_bgr_u8(
    unsigned char* img, size_t step,
    int width, int height,
    cudaStream_t stream)
{
    if (!img || width <= 0 || height <= 0) return;
    const int cx = width / 2;
    const int cy = height / 2;
    const int r  = (width < height ? width : height) / 2;
    const int r2 = r * r;
    const dim3 block(32, 8);
    const dim3 grid((width + block.x - 1) / block.x,
                    (height + block.y - 1) / block.y);
    circle_mask_bgr_u8_kernel<<<grid, block, 0, stream>>>(
        img, (int)step, width, height, cx, cy, r2);
}

// algorithm 1（质心/AM 移植）的掩码：与 am_centroid.h 同一份判据。
static __global__ void crosshair_am_mask_kernel(
    const unsigned char* __restrict__ img, int step,
    int roi_x, int roi_y, int roi_w, int roi_h,
    const GpuHsvBand* __restrict__ bands, int band_count,
    unsigned char* __restrict__ mask)
{
    const int lx = blockIdx.x * blockDim.x + threadIdx.x;
    const int ly = blockIdx.y * blockDim.y + threadIdx.y;
    if (lx >= roi_w || ly >= roi_h) return;
    const unsigned char* p = img + static_cast<size_t>(roi_y + ly) * step
                                 + static_cast<size_t>(roi_x + lx) * 3;
    const auto hsv = crosshair::amHsv(p[0], p[1], p[2]);
    bool hit = false;
    for (int i = 0; i < band_count; ++i)
        if (crosshair::amHsvMatches(hsv, bands[i])) { hit = true; break; }
    mask[ly * roi_w + lx] = hit ? 1 : 0;
}

// Algorithm 0 uses the same dot-first, shape-fallback classifier as the CPU path.
// All image work stays on the GPU; only the validated winning sums return.
static __global__ void unified_box_kernel(const GpuHsvBand* __restrict__ bands, int band_count,
    crosshair::UnifiedBox* __restrict__ out, int* __restrict__ hip_cross,
    int* __restrict__ dark_enabled, int* __restrict__ white_enabled,
    const unsigned char* __restrict__ img, int step, int width, int height, int reference_x, int reference_y)
{
    *out = crosshair::reticleColorBox(bands, band_count);
    *hip_cross = crosshair::reticleHipCrossPresent(img, step, width, height, reference_x, reference_y) ? 1 : 0;
    *dark_enabled = crosshair::reticleDarkEnabled(bands, band_count) ? 1 : 0;
    *white_enabled = crosshair::reticleWhiteEnabled(bands, band_count) ? 1 : 0;
}

static __global__ void unified_mask_kernel(
    const unsigned char* __restrict__ img, int step, int width, int height,
    int roi_x, int roi_y, int roi_w, int roi_h,
    crosshair::UnifiedRoi dot_roi,
    const GpuHsvBand* __restrict__ bands, int band_count,
    const crosshair::UnifiedBox* __restrict__ box,
    const int* __restrict__ hip_cross,
    const int* __restrict__ dark_enabled,
    unsigned char* __restrict__ mask, bool full_range)
{
    const int lx = blockIdx.x * blockDim.x + threadIdx.x;
    const int ly = blockIdx.y * blockDim.y + threadIdx.y;
    if (lx >= roi_w || ly >= roi_h) return;
    if (*hip_cross) { mask[ly * roi_w + lx] = 0; return; }
    const unsigned char* p = img + static_cast<size_t>(roi_y + ly) * step
                                 + static_cast<size_t>(roi_x + lx) * 3;
    const bool color = crosshair::reticleColorMatchBgr(bands, band_count, *box, p[0], p[1], p[2]);
    const bool dark = *dark_enabled && crosshair::reticleDarkInTrackingArea(roi_x + lx, roi_y + ly, width, height, full_range) &&
        crosshair::reticleDarkStroke(img, step,
        width, height, roi_x + lx, roi_y + ly);
    const bool soft = crosshair::reticleSoftInTrackingArea(roi_x + lx, roi_y + ly, width, height, full_range) &&
        crosshair::reticleSoftColorMatchBgr(bands, band_count, p[0], p[1], p[2]);
    const bool dot = color && (full_range || crosshair::reticleDotSeedArea(roi_x + lx, roi_y + ly, dot_roi));
    mask[ly * roi_w + lx] = static_cast<unsigned char>((color ? 1 : 0) | (dark ? 2 : 0) |
        (soft ? 4 : 0) | (dot ? 8 : 0));
}

static __global__ void unified_key_kernel(
    const unsigned char* __restrict__ img, int step, int frame_w, int frame_h,
    const unsigned char* __restrict__ mask,
    int roi_w, int roi_h, int roi_x, int roi_y,
    int reference_x, int reference_y, int min_pixels,
    const int* __restrict__ hip_cross,
    const int* __restrict__ dark_enabled, const int* __restrict__ white_enabled,
    unsigned long long* __restrict__ candidate_key, crosshair::UnifiedRoi search_roi, bool full_range)
{
    const int lx = blockIdx.x * blockDim.x + threadIdx.x;
    const int ly = blockIdx.y * blockDim.y + threadIdx.y;
    if (lx >= roi_w || ly >= roi_h || *hip_cross) return;
    if (full_range && !crosshair::reticleSearchContains(roi_x+lx,roi_y+ly,search_roi)) return;
    // Shared candidate code also culls unreachable seeds before core scans.
    if (mask[ly * roi_w + lx] & 8) {
        auto candidate = crosshair::compactReticleCandidate(mask, roi_w, roi_h, img, step,
            roi_x, roi_y, lx, ly, reference_x, reference_y, min_pixels, false, nullptr, full_range);
        if (full_range && !crosshair::reticleCandidateInRoi(candidate,roi_x,roi_y,search_roi)) candidate = {};
        if (!candidate.key) candidate = crosshair::compactReticleCandidate(mask, roi_w, roi_h, img, step,
            roi_x, roi_y, lx, ly, reference_x, reference_y, min_pixels, true, nullptr, full_range);
        if (candidate.key && (!full_range || crosshair::reticleCandidateInRoi(candidate,roi_x,roi_y,search_roi))) atomicMax(candidate_key, candidate.key);
    }
    auto shape = crosshair::shapedReticleCandidate(mask, roi_w, roi_h,
        roi_x, roi_y, lx, ly, reference_x, reference_y, min_pixels, 1, false, full_range);
    if (shape.key) atomicMax(candidate_key, shape.key);
    shape = crosshair::shapedReticleCandidate(mask, roi_w, roi_h,
        roi_x, roi_y, lx, ly, reference_x, reference_y, min_pixels, 4, false, full_range);
    if (shape.key) atomicMax(candidate_key, shape.key);
    const auto largeRing = crosshair::largeRingCandidate(mask, roi_w, roi_h, lx, ly,
        roi_x, roi_y, reference_x, reference_y, min_pixels, 1, full_range);
    if (largeRing.key) atomicMax(candidate_key, largeRing.key);
    if (*dark_enabled) {
        shape = crosshair::shapedReticleCandidate(mask, roi_w, roi_h,
            roi_x, roi_y, lx, ly, reference_x, reference_y, min_pixels, 2, false, full_range);
        if (shape.key) atomicMax(candidate_key, shape.key);
    }
    if (*white_enabled) {
        const auto white = crosshair::longWhiteReticleCandidate(img,step,
            frame_w, frame_h, roi_x,roi_y,roi_w,lx,ly,
            reference_x,reference_y,min_pixels, full_range);
        if (white.key) atomicMax(candidate_key, white.key);
    }
    if (*dark_enabled) {
        const auto black = crosshair::longBlackReticleCandidate(img,step,
            frame_w, frame_h, roi_x,roi_y,roi_w,lx,ly,
            reference_x,reference_y,min_pixels, full_range);
        if (black.key) atomicMax(candidate_key, black.key);
    }
}

// Re-evaluate the unique winner. No centroid is emitted without a valid key,
// and no racing thread can overwrite statistics belonging to another key.
static __global__ void unified_centroid_kernel(
    const unsigned char* __restrict__ img, int step, int frame_w, int frame_h,
    const unsigned char* __restrict__ mask,
    int roi_w, int roi_h, int roi_x, int roi_y, int reference_x, int reference_y, int min_pixels,
    const int* __restrict__ dark_enabled, const int* __restrict__ white_enabled,
    const unsigned long long* __restrict__ candidate_key, int* __restrict__ result, bool full_range)
{
    result[0] = result[1] = result[2] = result[3] = 0;
    if (!*candidate_key) return;
    const unsigned int index = 0xffffffffu - static_cast<unsigned int>(*candidate_key);
    if (index >= static_cast<unsigned int>(roi_w * roi_h)) return;
    crosshair::ReticleCandidate candidate;
    if (*candidate_key & (1ull << 58)) {
        if (*white_enabled) candidate = crosshair::longWhiteReticleCandidate(img,step,
            frame_w, frame_h, roi_x,roi_y,roi_w,
            index % roi_w, index / roi_w, reference_x, reference_y, min_pixels, full_range);
    } else if (*candidate_key & (1ull << 57)) {
        if (*dark_enabled) candidate = crosshair::longBlackReticleCandidate(img,step,
            frame_w, frame_h, roi_x,roi_y,roi_w,
            index % roi_w, index / roi_w, reference_x, reference_y, min_pixels, full_range);
    } else if (*candidate_key & (1ull << 56)) {
        candidate = crosshair::shapedReticleCandidate(mask, roi_w, roi_h,
            roi_x, roi_y, index % roi_w, index / roi_w, reference_x, reference_y, min_pixels, 1, false, full_range);
    } else if (*candidate_key & (1ull << 60)) {
        candidate = crosshair::largeRingCandidate(mask, roi_w, roi_h,
            index % roi_w, index / roi_w, roi_x, roi_y, reference_x, reference_y, min_pixels, 1, full_range);
    } else if (*candidate_key & (1ull << 59)) {
        candidate = crosshair::shapedReticleCandidate(mask, roi_w, roi_h,
            roi_x, roi_y, index % roi_w, index / roi_w, reference_x, reference_y, min_pixels, 1, false, full_range);
    } else if (*candidate_key & ((1ull << 63) | (1ull << 62))) {
        const bool relaxed = (*candidate_key & (1ull << 63)) == 0;
        candidate = crosshair::compactReticleCandidate(mask, roi_w, roi_h, img, step,
            roi_x, roi_y, index % roi_w, index / roi_w, reference_x, reference_y, min_pixels, relaxed, nullptr, full_range);
    } else {
        candidate = crosshair::shapedReticleCandidate(mask, roi_w, roi_h,
            roi_x, roi_y, index % roi_w, index / roi_w, reference_x, reference_y, min_pixels, 1, false, full_range);
        if (candidate.key != *candidate_key)
            candidate = crosshair::shapedReticleCandidate(mask, roi_w, roi_h,
                roi_x, roi_y, index % roi_w, index / roi_w, reference_x, reference_y, min_pixels, 4, false, full_range);
        if (candidate.key != *candidate_key && *dark_enabled)
            candidate = crosshair::shapedReticleCandidate(mask, roi_w, roi_h,
                roi_x, roi_y, index % roi_w, index / roi_w, reference_x, reference_y, min_pixels, 2, false, full_range);
    }
    if (!candidate.key || candidate.key != *candidate_key) return;
    result[0] = 1;
    result[1] = candidate.count;
    result[2] = candidate.sumX + roi_x * candidate.count;
    result[3] = candidate.sumY + roi_y * candidate.count;
}

static __global__ void centroid_init(const unsigned char* mask, int n, int* labels,
    crosshair::CentroidComponent* components) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i>=n)return;
    labels[i]=mask[i]?i:-1;
    components[i]=crosshair::CentroidComponent{};
}
static __device__ int centroid_root_atomic(int* labels,int i) {
    int next;
    while((next=atomicAdd(labels+i,0))!=i)i=next;
    return i;
}
static __device__ void centroid_union(int* labels,int a,int b) {
    for (;;) {
        a=centroid_root_atomic(labels,a); b=centroid_root_atomic(labels,b);
        if(a==b)return;
        const int hi=max(a,b),lo=min(a,b);
        if(atomicCAS(labels+hi,hi,lo)==hi)return;
    }
}
static __global__ void centroid_connect(const unsigned char* mask,int w,int h,int* labels) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i>=w*h || !mask[i])return;
    const int x=i%w,y=i/w;
    if(x && mask[i-1])centroid_union(labels,i,i-1);
    if(y) for(int dx=-1;dx<=1;++dx)
        if(x+dx>=0 && x+dx<w && mask[i-w+dx])centroid_union(labels,i,i-w+dx);
}
static __global__ void centroid_stats(const unsigned char* mask,int w,int h,
    const int* labels,crosshair::CentroidComponent* components) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i>=w*h || !mask[i])return;
    int root=i; while(labels[root]!=root)root=labels[root];
    auto* c=components+root; const int x=i%w,y=i/w;
    atomicAdd(&c->count,1); atomicAdd(&c->sumX,x); atomicAdd(&c->sumY,y);
    atomicMin(&c->left,x); atomicMax(&c->right,x);
    atomicMin(&c->top,y); atomicMax(&c->bottom,y);
}
static __global__ void centroid_select(int w,int h,int reference_x,int reference_y,
    const crosshair::CentroidComponent* components,unsigned long long* key) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i>=w*h || !crosshair::centroidComponentValid(components[i],w,h))return;
    atomicMax(key,crosshair::centroidComponentKey(components[i],i,reference_x,reference_y));
}
static __global__ void centroid_selected_sum(int rx,int ry,int w,int h,
    const crosshair::CentroidComponent* components,const unsigned long long* key,int* result) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i>=w*h || !*key)return;
    const unsigned int seed=0xffffffffu-static_cast<unsigned int>(*key);
    if(seed>=static_cast<unsigned int>(w*h))return;
    const auto c=components[i];
    if(i!=seed && !crosshair::centroidSameCluster(c,components[seed],w,h))return;
    atomicAdd(result+1,c.count);
    atomicAdd(result+2,c.sumX+rx*c.count); atomicAdd(result+3,c.sumY+ry*c.count);
}
static __global__ void centroid_validate(int* result,int min_pixels) {
    if(result[1]<max(2,min_pixels))result[1]=result[2]=result[3]=0;
}

void launch_crosshair_hsv_reduce_bgr_u8(
    const unsigned char* img, size_t step,
    int width, int height,
    int roi_x, int roi_y, int roi_w, int roi_h,
    crosshair::UnifiedRoi dot_roi,
    const GpuHsvBand* bands, int band_count,
    int* result, unsigned long long* candidate_key,
    unsigned char* mask, unsigned char* scratch,
    int* component_labels, crosshair::CentroidComponent* components,
    int close_radius, int min_pixels, int reference_x, int reference_y, int algorithm,
    cudaStream_t stream, bool full_range)
{
    if (!img || !bands || !result || !candidate_key || !mask || !scratch
        || width <= 0 || height <= 0
        || roi_w <= 0 || roi_h <= 0 || band_count <= 0
        || roi_x < 0 || roi_y < 0 || roi_w > 512 || roi_h > 512
        || roi_x + roi_w > width || roi_y + roi_h > height)
        return;
    close_radius = max(0, min(close_radius, 7));
    min_pixels = max(1, min_pixels);
    band_count = min(band_count, crosshair::kUnifiedMaxBands);
    const dim3 block(16, 16);
    const dim3 grid((roi_w + block.x - 1) / block.x,
                    (roi_h + block.y - 1) / block.y);
    crosshair::UnifiedBox* device_box = reinterpret_cast<crosshair::UnifiedBox*>(scratch);
    int* hip_cross = reinterpret_cast<int*>(scratch + sizeof(crosshair::UnifiedBox));
    int* dark_enabled = hip_cross + 1;
    int* white_enabled = dark_enabled + 1;
    // AM keeps its centroid arithmetic at the caller, but shares geometry
    // and HSV with algorithm 0: no unvalidated connected-component shortcut.
    unified_box_kernel<<<1, 1, 0, stream>>>(bands, band_count, device_box, hip_cross, dark_enabled, white_enabled,
        img, static_cast<int>(step), width, height, reference_x, reference_y);
    unified_mask_kernel<<<grid, block, 0, stream>>>(
        img, static_cast<int>(step), width, height, roi_x, roi_y, roi_w, roi_h, dot_roi,
        bands, band_count, device_box, hip_cross, dark_enabled, mask, full_range);
    unified_key_kernel<<<grid, block, 0, stream>>>(
        img, static_cast<int>(step), width, height, mask, roi_w, roi_h, roi_x, roi_y,
        reference_x, reference_y, min_pixels, hip_cross, dark_enabled, white_enabled, candidate_key, dot_roi, full_range);
    unified_centroid_kernel<<<1, 1, 0, stream>>>(
        img, static_cast<int>(step), width, height, mask, roi_w, roi_h, roi_x, roi_y,
        reference_x, reference_y, min_pixels, dark_enabled, white_enabled, candidate_key, result, full_range);
}
