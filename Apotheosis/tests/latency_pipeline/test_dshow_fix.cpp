#include "capture/dshow_helpers.h"
#include "capture/gpu_color_ops.h"
#include "mem/gpu_image.h"
#include "mem/gpu_ready_event.h"

#include <cuda_runtime.h>
#include <opencv2/imgproc.hpp>
#include <opencv2/core.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace
{
void Require(bool cond, const char* msg)
{
    if (!cond) throw std::runtime_error(msg);
}

void TestSelectCapabilityCandidates()
{
    using namespace dshow::detail;
    // Slot 0 supports only 30/60fps; Slot 1 supports up to 240fps; Slot 2 is VideoInfo2 240fps.
    std::vector<CapabilityCandidate> cands{
        {0, 166666, 333333, 333333, true},
        {1, 41666, 166666, 41667, true},
        {2, 41666, 166666, 41667, false},
    };
    const auto for240 = SelectCapabilityCandidates(cands, 240);
    Require(for240.size() == 3, "expected 3 candidates");
    Require(for240[0].index == 1 && for240[0].coversTargetFps, "240fps must pick slot 1 first");
    Require(for240[1].index == 2 && for240[1].coversTargetFps, "VideoInfo2 240fps should rank second");
    Require(for240[2].index == 0 && !for240[2].coversTargetFps, "60fps-only slot must rank last");

    const auto for60 = SelectCapabilityCandidates(cands, 60);
    Require(for60[0].index == 0 || for60[0].index == 1, "60fps covered by slot 0 or 1");
    Require(for60[0].coversTargetFps, "60fps should be marked covered");

    // Fallback when target exceeds all slots: pick highest achievable fps (smallest interval).
    const auto for360 = SelectCapabilityCandidates(cands, 360);
    Require(for360[0].index == 1 && !for360[0].coversTargetFps, "360fps should pick closest slot 1");
    std::puts("[PASS] TestSelectCapabilityCandidates");
}

void TestCopyRawCenterRoi()
{
    using namespace dshow::detail;

    // 1. RGB32 bottom-up 1920x1080 (with padded stride) -> 320x320 upright
    {
        const int w = 1920, h = 1080, side = 320;
        const int stride = w * 4 + 64; // non-zero padding
        cv::Mat upright(h, w, CV_8UC4);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                upright.at<cv::Vec4b>(y, x) = cv::Vec4b(
                    static_cast<uint8_t>((x * 3 + y) & 0xFF),
                    static_cast<uint8_t>((x + y * 5) & 0xFF),
                    static_cast<uint8_t>((x ^ y) & 0xFF),
                    255);

        cv::Mat flipped;
        cv::flip(upright, flipped, 0);
        std::vector<uint8_t> raw(static_cast<size_t>(stride) * h, 0xAA);
        for (int y = 0; y < h; ++y)
            std::memcpy(raw.data() + static_cast<size_t>(y) * stride, flipped.ptr(y), w * 4);

        const auto layout = MakeRawCropLayout(RawFormat::Rgb32, w, h, stride, side, true);
        Require(layout.crop == 320 && layout.left == 800 && layout.top == 380, "RGB32 crop geometry mismatch");

        std::vector<uint8_t> dst;
        Require(CopyRawCenterRoi(layout, raw.data(), raw.size(), dst), "RGB32 bottom-up copy failed");
        Require(dst.size() == layout.packedBytes, "RGB32 packedBytes mismatch");

        const cv::Mat expected = upright(cv::Rect(layout.left, layout.top, layout.crop, layout.crop)).clone();
        const cv::Mat actual(layout.crop, layout.crop, CV_8UC4, dst.data());
        Require(std::memcmp(expected.data, actual.data, dst.size()) == 0, "RGB32 bottom-up pixel mismatch");

        // Truncated buffer must be rejected cleanly.
        Require(!CopyRawCenterRoi(layout, raw.data(), raw.size() - 100, dst), "truncated RGB32 must fail");
    }

    // 2. RGB24 top-down and bottom-up 640x480 -> 480x480 with DWORD-aligned padded stride
    for (bool bottomUp : {false, true})
    {
        const int w = 641, h = 480, side = 480;
        const int stride = ((w * 3) + 3) & ~3; // 1924 (odd width -> padding)
        cv::Mat upright(h, w, CV_8UC3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                upright.at<cv::Vec3b>(y, x) = cv::Vec3b(
                    static_cast<uint8_t>((x + y) & 0xFF),
                    static_cast<uint8_t>((x * 7) & 0xFF),
                    static_cast<uint8_t>((y * 11) & 0xFF));

        cv::Mat srcMat;
        if (bottomUp) cv::flip(upright, srcMat, 0);
        else srcMat = upright;
        std::vector<uint8_t> raw(static_cast<size_t>(stride) * h, 0x55);
        for (int y = 0; y < h; ++y)
            std::memcpy(raw.data() + static_cast<size_t>(y) * stride, srcMat.ptr(y), w * 3);

        const auto layout = MakeRawCropLayout(RawFormat::Rgb24, w, h, stride, side, bottomUp);
        std::vector<uint8_t> dst;
        Require(CopyRawCenterRoi(layout, raw.data(), raw.size(), dst), "RGB24 copy failed");
        const cv::Mat expected = upright(cv::Rect(layout.left, layout.top, layout.crop, layout.crop)).clone();
        Require(std::memcmp(expected.data, dst.data(), dst.size()) == 0, "RGB24 pixel mismatch");
    }

    // 3. YUY2 even-aligned crop 640x480 -> 320x320
    {
        const int w = 640, h = 480, side = 320;
        const int stride = w * 2;
        std::vector<uint8_t> raw(static_cast<size_t>(stride) * h);
        for (size_t i = 0; i < raw.size(); ++i) raw[i] = static_cast<uint8_t>(i * 13 + 7);
        const auto layout = MakeRawCropLayout(RawFormat::Yuy2, w, h, stride, side, false);
        Require((layout.left & 1) == 0 && (layout.crop & 1) == 0, "YUY2 even alignment failed");
        std::vector<uint8_t> dst;
        Require(CopyRawCenterRoi(layout, raw.data(), raw.size(), dst), "YUY2 copy failed");
        for (int r = 0; r < layout.crop; ++r)
        {
            const uint8_t* expRow = raw.data() + static_cast<size_t>(layout.top + r) * stride + layout.left * 2;
            const uint8_t* actRow = dst.data() + static_cast<size_t>(r) * layout.crop * 2;
            Require(std::memcmp(expRow, actRow, layout.crop * 2) == 0, "YUY2 pixel mismatch");
        }
    }

    // 4. NV12 Y + UV plane crop 640x480 -> 320x320
    {
        const int w = 640, h = 480, side = 320, stride = 640;
        std::vector<uint8_t> raw(static_cast<size_t>(stride) * (h + h / 2));
        for (size_t i = 0; i < raw.size(); ++i) raw[i] = static_cast<uint8_t>((i * 31) & 0xFF);
        const auto layout = MakeRawCropLayout(RawFormat::Nv12, w, h, stride, side, false);
        std::vector<uint8_t> dst;
        Require(CopyRawCenterRoi(layout, raw.data(), raw.size(), dst), "NV12 copy failed");
        for (int r = 0; r < layout.crop; ++r)
        {
            const uint8_t* expY = raw.data() + static_cast<size_t>(layout.top + r) * stride + layout.left;
            const uint8_t* actY = dst.data() + static_cast<size_t>(r) * layout.crop;
            Require(std::memcmp(expY, actY, layout.crop) == 0, "NV12 Y mismatch");
        }
        const size_t uvSrcBase = static_cast<size_t>(h) * stride;
        const size_t uvDstBase = static_cast<size_t>(layout.crop) * layout.crop;
        for (int r = 0; r < layout.crop / 2; ++r)
        {
            const uint8_t* expUv = raw.data() + uvSrcBase + static_cast<size_t>(layout.top / 2 + r) * stride + layout.left;
            const uint8_t* actUv = dst.data() + uvDstBase + static_cast<size_t>(r) * layout.crop;
            Require(std::memcmp(expUv, actUv, layout.crop) == 0, "NV12 UV mismatch");
        }
    }
    std::puts("[PASS] TestCopyRawCenterRoi");
}

void TestFramePacer()
{
    using namespace dshow::detail;
    FramePacer pacer;

    // 60fps source targeting 60fps with +/-1.5ms jitter: ZERO drops!
    int64_t t = 1000000000LL;
    const int64_t period60 = 16666667LL;
    int accepted = 0;
    for (int i = 0; i < 120; ++i)
    {
        const int64_t jitter = (i % 3 == 0) ? -1200000LL : (i % 3 == 1 ? 1200000LL : 0LL);
        if (pacer.allow(60, 60, t + jitter)) ++accepted;
        t += period60;
    }
    Require(accepted == 120, "60fps matching source must not drop frames on jitter");

    // 240fps source throttled to 60fps: must deliver steady ~60fps (59..61 out of 240 frames)
    pacer.reset();
    t = 1000000000LL;
    const int64_t period240 = 4166667LL;
    accepted = 0;
    for (int i = 0; i < 240; ++i)
    {
        const int64_t jitter = (i % 2 == 0) ? -400000LL : 400000LL;
        if (pacer.allow(60, 240, t + jitter)) ++accepted;
        t += period240;
    }
    Require(accepted >= 59 && accepted <= 61, "240->60 throttling should yield ~60fps");
    std::puts("[PASS] TestFramePacer");
}

void TestCudaRgbAndNv12Pipelines()
{
    int devCount = 0;
    if (cudaGetDeviceCount(&devCount) != cudaSuccess || devCount <= 0)
    {
        std::puts("[SKIP] No CUDA GPU present");
        return;
    }

    cudaStream_t stream = nullptr;
    Require(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking) == cudaSuccess, "stream create failed");
    GpuReadyEventPool<8> events;

    // 1. RGB32 bottom-up 1920x1080 -> 320x320 via CopyRawCenterRoi + pinned upload + launch_bgra_to_bgr_u8
    {
        const int w = 1920, h = 1080, side = 320, stride = w * 4;
        cv::Mat upright(h, w, CV_8UC4);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                upright.at<cv::Vec4b>(y, x) = cv::Vec4b(
                    static_cast<uint8_t>((x * 5 + y) & 0xFF),
                    static_cast<uint8_t>((x + y * 3) & 0xFF),
                    static_cast<uint8_t>((x * 2 ^ y) & 0xFF),
                    255);
        cv::Mat flipped;
        cv::flip(upright, flipped, 0);

        const auto layout = dshow::detail::MakeRawCropLayout(
            dshow::detail::RawFormat::Rgb32, w, h, stride, side, true);
        std::vector<uint8_t> cropped;
        Require(dshow::detail::CopyRawCenterRoi(layout, flipped.data, flipped.total() * 4, cropped),
                "GPU test RGB32 ROI copy failed");

        unsigned char* pinned = nullptr;
        Require(cudaHostAlloc(reinterpret_cast<void**>(&pinned), layout.packedBytes, cudaHostAllocDefault) == cudaSuccess,
                "cudaHostAlloc failed");

        GpuImage staging, output;
        Require(staging.create(side, side, 4) && output.create(side, side, 3), "GpuImage create failed");

        // Warm up once, then benchmark 60 frames
        const auto t0 = std::chrono::steady_clock::now();
        for (int iter = 0; iter < 60; ++iter)
        {
            std::memcpy(pinned, cropped.data(), layout.packedBytes);
            Require(staging.upload(pinned, side, side, 4, static_cast<size_t>(side) * 4, stream), "upload failed");
            launch_bgra_to_bgr_u8(staging.data(), staging.step(), output.data(), output.step(), side, side, stream);
            auto ev = events.record(stream);
            Require(ev != nullptr, "event record failed");
            output.setReadyEvent(std::move(ev));
            Require(cudaStreamSynchronize(stream) == cudaSuccess, "sync failed");
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double avgMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / 60.0;

        cv::Mat gpuBgr;
        output.download(gpuBgr);
        cv::Mat cpuBgr;
        cv::cvtColor(upright(cv::Rect(layout.left, layout.top, side, side)), cpuBgr, cv::COLOR_BGRA2BGR);
        Require(gpuBgr.size() == cpuBgr.size() && gpuBgr.type() == cpuBgr.type(), "RGB32 GPU shape mismatch");
        Require(std::memcmp(gpuBgr.data, cpuBgr.data, cpuBgr.total() * 3) == 0, "RGB32 GPU pixel mismatch");
        std::printf("[PASS] RGB32 GPU pipeline (1920x1080 bottom-up -> 320x320): avg %.3f ms/frame, exact match\n", avgMs);
        cudaFreeHost(pinned);
    }

    // 2. RGB32 640x480 -> resize to 640x640 (crop=480 != side=640)
    {
        const int w = 640, h = 480, side = 640, stride = w * 4;
        const auto layout = dshow::detail::MakeRawCropLayout(
            dshow::detail::RawFormat::Rgb32, w, h, stride, side, true);
        Require(layout.crop == 480, "expected 480 crop");
        cv::Mat upright(h, w, CV_8UC4, cv::Scalar(10, 80, 200, 255));
        cv::Mat flipped;
        cv::flip(upright, flipped, 0);
        std::vector<uint8_t> cropped;
        Require(dshow::detail::CopyRawCenterRoi(layout, flipped.data, flipped.total() * 4, cropped),
                "RGB32 640x480 ROI copy failed");

        unsigned char* pinned = nullptr;
        Require(cudaHostAlloc(reinterpret_cast<void**>(&pinned), layout.packedBytes, cudaHostAllocDefault) == cudaSuccess,
                "cudaHostAlloc resize failed");
        std::memcpy(pinned, cropped.data(), layout.packedBytes);
        GpuImage staging, full, output;
        Require(staging.create(480, 480, 4) && full.create(480, 480, 3) && output.create(640, 640, 3), "create failed");
        Require(staging.upload(pinned, 480, 480, 4, 480 * 4, stream), "upload failed");
        launch_bgra_to_bgr_u8(staging.data(), staging.step(), full.data(), full.step(), 480, 480, stream);
        launch_resize_bgr_u8_bilinear(full.data(), full.step(), 480, 480, output.data(), output.step(), 640, 640, stream);
        Require(cudaStreamSynchronize(stream) == cudaSuccess, "resize sync failed");
        cv::Mat gpuBgr;
        output.download(gpuBgr);
        Require(gpuBgr.cols == 640 && gpuBgr.rows == 640, "resize dims mismatch");
        const cv::Vec3b centerPx = gpuBgr.at<cv::Vec3b>(320, 320);
        Require(centerPx == cv::Vec3b(10, 80, 200), "resize pixel value mismatch");
        std::puts("[PASS] RGB32 GPU resize pipeline (640x480 -> 480x480 -> 640x640)");
        cudaFreeHost(pinned);
    }

    // 3. NV12 640x480 -> resize to 640x640 (tests generalized GPU path when crop != side)
    {
        const int crop = 480, side = 640;
        std::vector<uint8_t> nv12(static_cast<size_t>(crop) * (crop + crop / 2), 128);
        std::memset(nv12.data(), 126, static_cast<size_t>(crop) * crop); // Y=126, U=128, V=128 -> gray
        GpuImage staging, full, output;
        Require(staging.create(crop + crop / 2, crop, 1) && full.create(crop, crop, 3) && output.create(side, side, 3),
                "NV12 resize create failed");
        Require(staging.upload(nv12.data(), crop + crop / 2, crop, 1, crop, stream), "NV12 upload failed");
        launch_nv12_to_bgr_bt601_limited_u8(
            staging.data(), staging.step(),
            staging.data() + static_cast<size_t>(crop) * staging.step(),
            staging.step(), full.data(), full.step(), crop, crop, stream);
        launch_resize_bgr_u8_bilinear(full.data(), full.step(), crop, crop, output.data(), output.step(), side, side, stream);
        Require(cudaStreamSynchronize(stream) == cudaSuccess, "NV12 resize sync failed");
        cv::Mat gpuBgr;
        output.download(gpuBgr);
        Require(gpuBgr.cols == 640 && gpuBgr.rows == 640, "NV12 resize dims mismatch");
        const cv::Vec3b centerPx = gpuBgr.at<cv::Vec3b>(320, 320);
        Require(std::abs(centerPx[0] - 128) <= 2 && centerPx[0] == centerPx[1] && centerPx[1] == centerPx[2],
                "NV12 resize color mismatch");
        std::puts("[PASS] NV12 GPU resize pipeline (640x480 -> 480x480 -> 640x640)");
    }

    cudaStreamDestroy(stream);
}
} // namespace

int main()
{
    try
    {
        TestSelectCapabilityCandidates();
        TestCopyRawCenterRoi();
        TestFramePacer();
        TestCudaRgbAndNv12Pipelines();
        std::puts("ALL DSHOW FIX CHECKS PASSED");
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
