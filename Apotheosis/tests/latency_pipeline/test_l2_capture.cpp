#include "capture/l2_protocol.h"
#include "capture/l2_capture.h"
#include "capture/gpu_jpeg_decoder.h"
#include "mem/gpu_image.h"

#include <cuda_runtime.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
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

std::vector<uint8_t> MakeEthernetPacket(
    uint16_t frameId,
    uint16_t fragIdx,
    uint16_t totalFrags,
    const uint8_t* payload,
    uint16_t payloadLen,
    bool withVlan = false,
    uint16_t vlanId = 100)
{
    const size_t ethHeader = withVlan ? 18 : 14;
    std::vector<uint8_t> pkt(ethHeader + 8 + payloadLen, 0);
    // Dst MAC, Src MAC
    for (int i = 0; i < 6; ++i) { pkt[i] = static_cast<uint8_t>(0x10 + i); pkt[6 + i] = static_cast<uint8_t>(0x20 + i); }
    if (withVlan)
    {
        pkt[12] = 0x81; pkt[13] = 0x00;
        pkt[14] = static_cast<uint8_t>((vlanId >> 8) & 0x0F);
        pkt[15] = static_cast<uint8_t>(vlanId & 0xFF);
        pkt[16] = 0x88; pkt[17] = 0xB5;
    }
    else
    {
        pkt[12] = 0x88; pkt[13] = 0xB5;
    }

    const uint32_t seq = (static_cast<uint32_t>(frameId) << 16) | fragIdx;
    uint8_t* h = pkt.data() + ethHeader;
    h[0] = static_cast<uint8_t>((seq >> 24) & 0xFF);
    h[1] = static_cast<uint8_t>((seq >> 16) & 0xFF);
    h[2] = static_cast<uint8_t>((seq >> 8) & 0xFF);
    h[3] = static_cast<uint8_t>(seq & 0xFF);
    h[4] = static_cast<uint8_t>((totalFrags >> 8) & 0xFF);
    h[5] = static_cast<uint8_t>(totalFrags & 0xFF);
    h[6] = static_cast<uint8_t>((payloadLen >> 8) & 0xFF);
    h[7] = static_cast<uint8_t>(payloadLen & 0xFF);
    std::memcpy(h + 8, payload, payloadLen);
    return pkt;
}

std::vector<std::vector<uint8_t>> FragmentJpeg(
    uint16_t frameId,
    const std::vector<uint8_t>& jpeg,
    bool withVlan = false)
{
    constexpr uint16_t kChunk = 1400;
    const uint16_t total = static_cast<uint16_t>((jpeg.size() + kChunk - 1) / kChunk);
    std::vector<std::vector<uint8_t>> pkts;
    pkts.reserve(total);
    for (uint16_t f = 0; f < total; ++f)
    {
        const size_t off = static_cast<size_t>(f) * kChunk;
        const uint16_t len = static_cast<uint16_t>(std::min<size_t>(kChunk, jpeg.size() - off));
        pkts.push_back(MakeEthernetPacket(frameId, f, total, jpeg.data() + off, len, withVlan));
    }
    return pkts;
}

std::vector<uint8_t> MakeTestJpeg(int width, int height)
{
    cv::Mat img(height, width, CV_8UC3);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            img.at<cv::Vec3b>(y, x) = cv::Vec3b(
                static_cast<uint8_t>(30 + (x * 190) / std::max(1, width)),
                static_cast<uint8_t>(25 + (y * 195) / std::max(1, height)),
                static_cast<uint8_t>(220 - ((x + y) * 180) / std::max(1, width + height)));
    cv::rectangle(img, cv::Rect(width / 2 - 40, height / 2 - 40, 80, 80), cv::Scalar(40, 220, 80), 3);
    std::vector<uint8_t> encoded;
    if (!cv::imencode(".jpg", img, encoded, {cv::IMWRITE_JPEG_QUALITY, 85}))
        throw std::runtime_error("cv::imencode failed");
    return encoded;
}

void TestProtocolAndReassembly()
{
    using namespace l2_capture::detail;
    const auto jpeg = MakeTestJpeg(640, 640);
    Require(jpeg.size() > 10000 && jpeg[0] == 0xFF && jpeg[1] == 0xD8, "invalid test jpeg");

    FrameReassembler reasm;
    std::vector<uint8_t> out;
    int64_t t = 1000000000LL;

    // 1. Standard Ethernet II frame
    {
        const auto pkts = FragmentJpeg(1, jpeg, false);
        bool done = false;
        for (size_t i = 0; i < pkts.size(); ++i)
        {
            const bool res = reasm.push(pkts[i].data(), pkts[i].size(), t += 15000, out);
            if (i + 1 < pkts.size()) Require(!res, "completed early");
            else done = res;
        }
        Require(done && out == jpeg, "standard Ethernet II reassembly mismatch");
    }

    // 2. 802.1Q VLAN tagged frame
    {
        const auto pkts = FragmentJpeg(2, jpeg, true);
        bool done = false;
        for (const auto& p : pkts)
            done = reasm.push(p.data(), p.size(), t += 15000, out);
        Require(done && out == jpeg, "VLAN tagged reassembly mismatch");
    }

    // 3. Out-of-order fragments
    {
        auto pkts = FragmentJpeg(3, jpeg, false);
        std::reverse(pkts.begin(), pkts.end());
        bool done = false;
        for (const auto& p : pkts)
            done = reasm.push(p.data(), p.size(), t += 15000, out);
        Require(done && out == jpeg, "out-of-order reassembly mismatch");
    }

    // 4. Duplicate burst (burst-l2 = 2) must emit frame once and count duplicate fragments
    {
        const auto pkts = FragmentJpeg(4, jpeg, false);
        int completed = 0;
        for (const auto& p : pkts)
            if (reasm.push(p.data(), p.size(), t += 10000, out)) ++completed;
        for (const auto& p : pkts)
            if (reasm.push(p.data(), p.size(), t += 10000, out)) ++completed;
        Require(completed == 1 && out == jpeg, "duplicate burst emitted twice");
        Require(reasm.stats().duplicateFragments == pkts.size(), "duplicate count mismatch");
    }

    // 5. Dropped fragment -> incomplete frame retired when next frame arrives
    {
        const auto pkts5 = FragmentJpeg(5, jpeg, false);
        for (size_t i = 0; i + 1 < pkts5.size(); ++i) // drop last fragment
            Require(!reasm.push(pkts5[i].data(), pkts5[i].size(), t += 15000, out), "incomplete emitted");

        const auto pkts6 = FragmentJpeg(6, jpeg, false);
        bool done6 = false;
        for (const auto& p : pkts6)
            done6 = reasm.push(p.data(), p.size(), t += 15000, out);
        Require(done6 && out == jpeg, "frame 6 after drop failed");
        const auto st = reasm.stats();
        Require(st.partialLostFrames == 1 && st.wireLostFragments == 1, "loss stats mismatch");
    }

    // 6. 16-bit frameId wraparound: 65534 -> 65535 -> 0 -> 1 (after idle reset from frame 6)
    t += 300000000LL;
    for (uint16_t fid : {uint16_t(65534), uint16_t(65535), uint16_t(0), uint16_t(1)})
    {
        const auto pkts = FragmentJpeg(fid, jpeg, false);
        bool done = false;
        for (const auto& p : pkts)
            done = reasm.push(p.data(), p.size(), t += 15000, out);
        Require(done && out == jpeg, "16-bit wraparound failed");
    }

    // 7. Non-0x88B5 / truncated / invalid header safely ignored
    {
        std::vector<uint8_t> bad = MakeEthernetPacket(99, 0, 1, jpeg.data(), 100);
        bad[12] = 0x08; bad[13] = 0x00; // IPv4
        Require(!reasm.push(bad.data(), bad.size(), t += 10000, out), "non-0x88B5 accepted");
        Require(!reasm.push(bad.data(), 10, t += 10000, out), "truncated accepted");
    }

    std::puts("[PASS] TestProtocolAndReassembly");
}

void TestGpuJpegDecodePipeline()
{
    int devCount = 0;
    if (cudaGetDeviceCount(&devCount) != cudaSuccess || devCount <= 0)
    {
        std::puts("[SKIP] No CUDA GPU present");
        return;
    }

    const auto jpeg = MakeTestJpeg(640, 640);
    std::vector<uint8_t> reassembled;
    l2_capture::detail::FrameReassembler reasm;
    int64_t t = 1000000000LL;
    for (const auto& p : FragmentJpeg(10, jpeg, false))
        reasm.push(p.data(), p.size(), t += 10000, reassembled);
    Require(reassembled == jpeg, "GPU test reassembly mismatch");

    capture::GpuJpegDecoder decoder;
    Require(decoder.init(), "GpuJpegDecoder::init failed");
    cudaStream_t stream = nullptr;
    Require(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking) == cudaSuccess, "stream create failed");

    GpuImage gpuOut;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 30; ++i)
    {
        Require(decoder.decodeCropped(reassembled.data(), reassembled.size(), 320, 320, gpuOut, stream),
                "decodeCropped failed");
        Require(cudaStreamSynchronize(stream) == cudaSuccess, "sync failed");
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double avgMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / 30.0;

    Require(gpuOut.cols() == 320 && gpuOut.rows() == 320 && gpuOut.channels() == 3,
            "decoded ROI shape mismatch");

    cv::Mat gpuBgr;
    gpuOut.download(gpuBgr);
    cv::Mat cpuFull = cv::imdecode(cv::Mat(1, static_cast<int>(reassembled.size()), CV_8UC1, reassembled.data()),
                                   cv::IMREAD_COLOR);
    cv::Mat cpuCrop = cpuFull(cv::Rect((640 - 320) / 2, (640 - 320) / 2, 320, 320));
    cv::Mat diff;
    cv::absdiff(gpuBgr, cpuCrop, diff);
    const cv::Scalar meanDiff = cv::mean(diff);
    const double avgDiff = (meanDiff[0] + meanDiff[1] + meanDiff[2]) / 3.0;
    Require(avgDiff < 2.5, "nvJPEG decoded output diverged from CPU decode");
    std::printf("[PASS] nvJPEG ROI decode (640x640 -> 320x320): avg %.3f ms/frame, mean abs diff=%.3f\n",
                avgMs, avgDiff);

    cudaStreamDestroy(stream);
}

void TestAdapterEnumeration()
{
    std::string err;
    const auto adapters = l2_capture::EnumerateAdapters(err);
    std::printf("[INFO] EnumerateAdapters: count=%zu err=\"%s\"\n", adapters.size(), err.c_str());
    for (const auto& a : adapters)
        std::printf("  - %s (%s)\n", a.label.c_str(), a.deviceName.c_str());
    std::puts("[PASS] TestAdapterEnumeration");
}
} // namespace

int main()
{
    try
    {
        TestProtocolAndReassembly();
        TestGpuJpegDecodePipeline();
        TestAdapterEnumeration();
        std::puts("ALL L2 CAPTURE CHECKS PASSED");
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
