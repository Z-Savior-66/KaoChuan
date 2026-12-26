#include <cuda_runtime.h>
#include <cuda_fp16.h>

#include "cuda_preprocess.h"
#include "runtime/inference_geometry.h"

// Match the selected capture conversion's quantised BGR before bilinear interpolation.
// Interpolating YUV first changes clipping and would alter model/color inputs.
static __device__ uchar3 nv12_bgr(const unsigned char* src, size_t step,
                                 int planeHeight, int x, int y, capture::Nv12ColorSpec color) {
    const auto* uv = src + size_t(planeHeight+y/2)*step + (x&~1);
    const auto p=capture::nv12ToBgr(src[size_t(y)*step+x],uv[0],uv[1],color);
    return make_uchar3(p.b,p.g,p.r);
}

static __global__ void nv12_pack_kernel(const unsigned char* src, size_t step,
    int planeHeight, int left, int top, int srcW, int srcH, __half* dst,
    int width, int height, int contentW, int contentH, int padX, int padY, capture::Nv12ColorSpec color) {
    const int x=blockIdx.x*blockDim.x+threadIdx.x, y=blockIdx.y*blockDim.y+threadIdx.y;
    if(x>=width||y>=height)return;
    const int hw=width*height, idx=y*width+x;
    if(srcW==width&&srcH==height&&padX==0&&padY==0){
        const auto p=nv12_bgr(src,step,planeHeight,left+x,top+y,color);
        constexpr float inv255=1.f/255.f;
        dst[idx]=__float2half(p.z*inv255);dst[hw+idx]=__float2half(p.y*inv255);
        dst[2*hw+idx]=__float2half(p.x*inv255);return;
    }
    if(x<padX||y<padY||x>=padX+contentW||y>=padY+contentH){
        dst[idx]=dst[hw+idx]=dst[2*hw+idx]=__float2half(114.f/255.f);return;
    }
    const float scaleX=float(srcW)/contentW,scaleY=float(srcH)/contentH;
    const float fx=fminf(srcW-1.f,fmaxf(0.f,(x-padX+.5f)*scaleX-.5f));
    const float fy=fminf(srcH-1.f,fmaxf(0.f,(y-padY+.5f)*scaleY-.5f));
    const int x0=int(floorf(fx)),y0=int(floorf(fy));
    const int x1=min(srcW-1,x0+1),y1=min(srcH-1,y0+1);
    const float ax=fx-floorf(fx),ay=fy-floorf(fy);
    const auto p00=nv12_bgr(src,step,planeHeight,left+x0,top+y0,color);
    const auto p01=nv12_bgr(src,step,planeHeight,left+x1,top+y0,color);
    const auto p10=nv12_bgr(src,step,planeHeight,left+x0,top+y1,color);
    const auto p11=nv12_bgr(src,step,planeHeight,left+x1,top+y1,color);
    const float w00=(1-ax)*(1-ay),w01=ax*(1-ay),w10=(1-ax)*ay,w11=ax*ay;
    constexpr float inv255=1.f/255.f;
    dst[idx]=__float2half((p00.z*w00+p01.z*w01+p10.z*w10+p11.z*w11)*inv255);
    dst[hw+idx]=__float2half((p00.y*w00+p01.y*w01+p10.y*w10+p11.y*w11)*inv255);
    dst[2*hw+idx]=__float2half((p00.x*w00+p01.x*w01+p10.x*w10+p11.x*w11)*inv255);
}
static __global__ void nv12_roi_kernel(const unsigned char* src,size_t step,int planeHeight,
    int left,int top,unsigned char* dst,size_t dstStep,int roiX,int roiY,int roiW,int roiH,capture::Nv12ColorSpec color) {
    const int dx=blockIdx.x*blockDim.x+threadIdx.x,dy=blockIdx.y*blockDim.y+threadIdx.y;
    if(dx>=roiW||dy>=roiH)return;
    const int x=roiX+dx,y=roiY+dy;
    const auto p=nv12_bgr(src,step,planeHeight,left+x,top+y,color);
    auto* q=dst+size_t(y)*dstStep+x*3;q[0]=p.x;q[1]=p.y;q[2]=p.z;
}
void launch_nv12_to_chw_rgb_f16(const GpuFrame& packed,int planeHeight,int left,int top,
    int sourceWidth,int sourceHeight,__half* dst,int width,int height,cudaStream_t stream,bool letterbox,bool limitedRange,
    capture::Nv12ColorMatrix matrix) {
    const dim3 block(16,16),grid((width+15)/16,(height+15)/16);
    const auto m=runtime::inputMapping(sourceWidth,sourceHeight,width,height,letterbox);
    nv12_pack_kernel<<<grid,block,0,stream>>>(packed.data,packed.step,planeHeight,left,top,
        sourceWidth,sourceHeight,dst,width,height,m.width,m.height,m.left,m.top,{limitedRange,matrix});
}
void launch_nv12_roi_to_bgr(const GpuFrame& packed,int planeHeight,int left,int top,
    const GpuFrame& dst,int roiX,int roiY,int roiW,int roiH,cudaStream_t stream,bool limitedRange,
    capture::Nv12ColorMatrix matrix) {
    if(roiW<=0||roiH<=0)return;
    const dim3 block(16,16),grid((roiW+15)/16,(roiH+15)/16);
    nv12_roi_kernel<<<grid,block,0,stream>>>(packed.data,packed.step,planeHeight,left,top,
        dst.data,dst.step,roiX,roiY,roiW,roiH,{limitedRange,matrix});
}

static __global__ void pack_bgr_u8_to_chw_rgb_f16_kernel(
    const unsigned char* __restrict__ src,
    int srcStepBytes, int srcChannels,
    __half* __restrict__ dst, int width, int height)
{
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    const int hw = width * height;
    if (idx >= hw) return;

    const int y = idx / width;
    const int x = idx - y * width;
    const unsigned char* pixel = src + y * srcStepBytes + x * srcChannels;
    constexpr float kInv255 = 1.0f / 255.0f;
    if (srcChannels == 1)
    {
        const __half value = __float2half(pixel[0] * kInv255);
        dst[idx] = value;
        dst[hw + idx] = value;
        dst[2 * hw + idx] = value;
    }
    else
    {
        dst[idx] = __float2half(pixel[2] * kInv255);
        dst[hw + idx] = __float2half(pixel[1] * kInv255);
        dst[2 * hw + idx] = __float2half(pixel[0] * kInv255);
    }
}

static __global__ void resize_bgr_u8_to_chw_rgb_f16_kernel(
    const unsigned char* __restrict__ src,
    int srcStepBytes, int srcW, int srcH, int srcChannels,
    __half* __restrict__ dst, int width, int height,
    int contentW, int contentH, int left, int top)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height) return;
    const int hw = width * height;
    const int idx = y * width + x;
    if (x < left || x >= left+contentW || y < top || y >= top+contentH) {
        const __half value = __float2half(114.0f / 255.0f);
        dst[idx] = dst[hw+idx] = dst[2*hw+idx] = value;
        return;
    }

    const float scaleX = static_cast<float>(srcW) / contentW;
    const float scaleY = static_cast<float>(srcH) / contentH;
    const float fx = fmaxf(0.f, fminf(srcW-1.f, (x-left+0.5f)*scaleX-0.5f));
    const float fy = fmaxf(0.f, fminf(srcH-1.f, (y-top+0.5f)*scaleY-0.5f));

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

    const unsigned char* p00 = src + y0 * srcStepBytes + x0 * srcChannels;
    const unsigned char* p01 = src + y0 * srcStepBytes + x1 * srcChannels;
    const unsigned char* p10 = src + y1 * srcStepBytes + x0 * srcChannels;
    const unsigned char* p11 = src + y1 * srcStepBytes + x1 * srcChannels;

    constexpr float kInv255 = 1.0f / 255.0f;
    float r;
    float g;
    float b;
    if (srcChannels == 1)
    {
        const float v = (p00[0] * w00 + p01[0] * w01 + p10[0] * w10 + p11[0] * w11) * kInv255;
        r = v;
        g = v;
        b = v;
    }
    else
    {
        const float bv = (p00[0] * w00 + p01[0] * w01 + p10[0] * w10 + p11[0] * w11) * kInv255;
        const float gv = (p00[1] * w00 + p01[1] * w01 + p10[1] * w10 + p11[1] * w11) * kInv255;
        const float rv = (p00[2] * w00 + p01[2] * w01 + p10[2] * w10 + p11[2] * w11) * kInv255;
        r = rv;
        g = gv;
        b = bv;
    }

    dst[0 * hw + idx] = __float2half(r);
    dst[1 * hw + idx] = __float2half(g);
    dst[2 * hw + idx] = __float2half(b);
}

void launch_resize_bgr_u8_to_chw_rgb_f16(
    const GpuFrame& src,
    __half* dstChw,
    int width, int height,
    cudaStream_t stream, bool letterbox)
{
    if (src.empty()) return;
    if (src.cols == width && src.rows == height)
    {
        constexpr int kBlockSize = 256;
        const int pixelCount = width * height;
        pack_bgr_u8_to_chw_rgb_f16_kernel<<<(pixelCount + kBlockSize - 1) / kBlockSize,
                                               kBlockSize, 0, stream>>>(
            src.data, static_cast<int>(src.step), src.channels, dstChw, width, height);
        return;
    }
    const dim3 block(16, 16);
    const dim3 grid((width + block.x - 1) / block.x, (height + block.y - 1) / block.y);
    const auto m = runtime::inputMapping(src.cols, src.rows, width, height, letterbox);

    resize_bgr_u8_to_chw_rgb_f16_kernel<<<grid, block, 0, stream>>>(
        src.data, static_cast<int>(src.step),
        src.cols, src.rows, src.channels,
        dstChw, width, height, m.width, m.height, m.left, m.top
    );
}
