#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <iphlpapi.h>

#include "l2_capture.h"
#include "l2_protocol.h"
#include "gpu_color_ops.h"
#include "gpu_jpeg_decoder.h"
#include "output_geometry.h"
#include "../mem/gpu_ready_event.h"
#include "../runtime/pipeline_timings.h"
#include "../runtime/sched_boost.h"

#include <cuda_runtime.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace l2_capture
{
namespace
{

struct pcap_if_t;
struct pcap_addr_t;

struct pcap_pkthdr
{
    struct timeval ts;
    uint32_t caplen;
    uint32_t len;
};

struct pcap_if_t
{
    pcap_if_t* next;
    char* name;
    char* description;
    pcap_addr_t* addresses;
    uint32_t flags;
};

struct bpf_program_t
{
    uint32_t bf_len;
    void* bf_insns;
};

struct pcap_stat_t
{
    unsigned int ps_recv;
    unsigned int ps_drop;
    unsigned int ps_ifdrop;
};

constexpr int kPcapErrBufSize = 256;

struct WpcapApi
{
    using fn_findalldevs = int (*)(pcap_if_t**, char*);
    using fn_freealldevs = void (*)(pcap_if_t*);
    using fn_open_live = void* (*)(const char*, int, int, int, char*);
    using fn_create = void* (*)(const char*, char*);
    using fn_set_snaplen = int (*)(void*, int);
    using fn_set_promisc = int (*)(void*, int);
    using fn_set_timeout = int (*)(void*, int);
    using fn_set_immediate = int (*)(void*, int);
    using fn_set_buffer_size = int (*)(void*, int);
    using fn_activate = int (*)(void*);
    using fn_setmintocopy = int (*)(void*, int);
    using fn_setbuff = int (*)(void*, int);
    using fn_compile = int (*)(void*, bpf_program_t*, const char*, int, uint32_t, void*);
    using fn_setfilter = int (*)(void*, bpf_program_t*);
    using fn_freecode = void (*)(bpf_program_t*);
    using fn_next_ex = int (*)(void*, pcap_pkthdr**, const unsigned char**);
    using fn_stats = int (*)(void*, pcap_stat_t*);
    using fn_close = void (*)(void*);
    using fn_geterr = char* (*)(void*);

    HMODULE module = nullptr;
    bool loaded = false;
    fn_findalldevs findalldevs = nullptr;
    fn_freealldevs freealldevs = nullptr;
    fn_open_live open_live = nullptr;
    fn_create create = nullptr;
    fn_set_snaplen set_snaplen = nullptr;
    fn_set_promisc set_promisc = nullptr;
    fn_set_timeout set_timeout = nullptr;
    fn_set_immediate set_immediate = nullptr;
    fn_set_buffer_size set_buffer_size = nullptr;
    fn_activate activate = nullptr;
    fn_setmintocopy setmintocopy = nullptr;
    fn_setbuff setbuff = nullptr;
    fn_compile compile = nullptr;
    fn_setfilter setfilter = nullptr;
    fn_freecode freecode = nullptr;
    fn_next_ex next_ex = nullptr;
    fn_stats stats = nullptr;
    fn_close close = nullptr;
    fn_geterr geterr = nullptr;

    static WpcapApi& instance()
    {
        static WpcapApi api;
        return api;
    }

    bool ensureLoaded(std::string& error)
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (loaded) return true;

        const char* candidates[] = {
            "C:\\Windows\\System32\\Npcap\\wpcap.dll",
            "C:\\Windows\\SysWOW64\\Npcap\\wpcap.dll",
            "wpcap.dll"
        };
        for (const char* path : candidates)
        {
            module = LoadLibraryA(path);
            if (module) break;
        }
        if (!module)
        {
            error = u8"未找到 Npcap (wpcap.dll)，请先安装 Npcap 并勾选 WinPcap API-compatible Mode";
            return false;
        }

        findalldevs = reinterpret_cast<fn_findalldevs>(GetProcAddress(module, "pcap_findalldevs"));
        freealldevs = reinterpret_cast<fn_freealldevs>(GetProcAddress(module, "pcap_freealldevs"));
        open_live = reinterpret_cast<fn_open_live>(GetProcAddress(module, "pcap_open_live"));
        create = reinterpret_cast<fn_create>(GetProcAddress(module, "pcap_create"));
        set_snaplen = reinterpret_cast<fn_set_snaplen>(GetProcAddress(module, "pcap_set_snaplen"));
        set_promisc = reinterpret_cast<fn_set_promisc>(GetProcAddress(module, "pcap_set_promisc"));
        set_timeout = reinterpret_cast<fn_set_timeout>(GetProcAddress(module, "pcap_set_timeout"));
        set_immediate = reinterpret_cast<fn_set_immediate>(GetProcAddress(module, "pcap_set_immediate_mode"));
        set_buffer_size = reinterpret_cast<fn_set_buffer_size>(GetProcAddress(module, "pcap_set_buffer_size"));
        activate = reinterpret_cast<fn_activate>(GetProcAddress(module, "pcap_activate"));
        setmintocopy = reinterpret_cast<fn_setmintocopy>(GetProcAddress(module, "pcap_setmintocopy"));
        setbuff = reinterpret_cast<fn_setbuff>(GetProcAddress(module, "pcap_setbuff"));
        compile = reinterpret_cast<fn_compile>(GetProcAddress(module, "pcap_compile"));
        setfilter = reinterpret_cast<fn_setfilter>(GetProcAddress(module, "pcap_setfilter"));
        freecode = reinterpret_cast<fn_freecode>(GetProcAddress(module, "pcap_freecode"));
        next_ex = reinterpret_cast<fn_next_ex>(GetProcAddress(module, "pcap_next_ex"));
        stats = reinterpret_cast<fn_stats>(GetProcAddress(module, "pcap_stats"));
        close = reinterpret_cast<fn_close>(GetProcAddress(module, "pcap_close"));
        geterr = reinterpret_cast<fn_geterr>(GetProcAddress(module, "pcap_geterr"));

        if (!findalldevs || !freealldevs || !open_live || !compile || !setfilter
            || !freecode || !next_ex || !close)
        {
            FreeLibrary(module);
            module = nullptr;
            error = u8"wpcap.dll 缺少必要的导出函数";
            return false;
        }
        loaded = true;
        return true;
    }

private:
    std::mutex mu_;
};

std::string WideToUtf8(const wchar_t* text)
{
    if (!text || !*text) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
    return out;
}

std::string ToLowerAscii(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string ExtractBraceGuidLower(const std::string& s)
{
    const size_t open = s.find('{');
    const size_t close = open != std::string::npos ? s.find('}', open) : std::string::npos;
    if (open == std::string::npos || close == std::string::npos || close <= open + 1)
        return {};
    return ToLowerAscii(s.substr(open, close - open + 1));
}

struct WindowsNicMeta
{
    std::string friendlyName;
    std::string description;
    std::string mac;
    std::string ipv4;
    bool linkUp = false;
    bool loopback = false;
    uint64_t linkSpeedBps = 0;
};

std::unordered_map<std::string, WindowsNicMeta> QueryWindowsAdapters()
{
    std::unordered_map<std::string, WindowsNicMeta> out;
    ULONG size = 64 * 1024;
    std::vector<uint8_t> buf(size);
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG rc = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, addrs, &size);
    if (rc == ERROR_BUFFER_OVERFLOW)
    {
        buf.resize(size);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        rc = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, addrs, &size);
    }
    if (rc != NO_ERROR) return out;

    for (IP_ADAPTER_ADDRESSES* a = addrs; a; a = a->Next)
    {
        if (!a->AdapterName) continue;
        WindowsNicMeta meta;
        meta.friendlyName = WideToUtf8(a->FriendlyName);
        meta.description = WideToUtf8(a->Description);
        meta.loopback = (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK);
        meta.linkUp = (a->OperStatus == IfOperStatusUp);
        meta.linkSpeedBps = a->TransmitLinkSpeed;

        if (a->PhysicalAddressLength == 6)
        {
            char mac[24]{};
            std::snprintf(mac, sizeof(mac), "%02X-%02X-%02X-%02X-%02X-%02X",
                          a->PhysicalAddress[0], a->PhysicalAddress[1], a->PhysicalAddress[2],
                          a->PhysicalAddress[3], a->PhysicalAddress[4], a->PhysicalAddress[5]);
            meta.mac = mac;
        }
        for (IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress; u; u = u->Next)
        {
            if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET)
            {
                auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
                char ip[32]{};
                InetNtopA(AF_INET, &sin->sin_addr, ip, sizeof(ip));
                meta.ipv4 = ip;
                break;
            }
        }
        std::string key = ToLowerAscii(a->AdapterName);
        if (!key.empty() && key.front() != '{')
            key = "{" + key + "}";
        out.emplace(std::move(key), std::move(meta));
    }
    return out;
}

std::string FormatLinkSpeed(uint64_t bps)
{
    if (bps == 0 || bps == UINT64_MAX) return {};
    char buf[32]{};
    if (bps >= 1000000000ULL)
        std::snprintf(buf, sizeof(buf), "%.1fGbps", static_cast<double>(bps) / 1e9);
    else if (bps >= 1000000ULL)
        std::snprintf(buf, sizeof(buf), "%.0fMbps", static_cast<double>(bps) / 1e6);
    return buf;
}

int64_t SteadyNowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

cv::Mat CenterCropOrResizeCpu(const cv::Mat& image, int outW, int outH)
{
    if (image.empty() || outW <= 0 || outH <= 0) return {};
    if (image.cols == outW && image.rows == outH)
        return image.clone();
    if (image.cols >= outW && image.rows >= outH)
    {
        const int left = (image.cols - outW) / 2;
        const int top = (image.rows - outH) / 2;
        return image(cv::Rect(left, top, outW, outH)).clone();
    }
    const int side = std::min(image.cols, image.rows);
    const cv::Rect square((image.cols - side) / 2, (image.rows - side) / 2, side, side);
    cv::Mat out;
    cv::resize(image(square), out, cv::Size(outW, outH), 0.0, 0.0, cv::INTER_LINEAR);
    return out;
}

class Receiver final : public IScreenCapture
{
public:
    Receiver(std::string deviceName, int outW, int outH, bool gpuDecode)
        : deviceName_(std::move(deviceName)),
          outW_(std::clamp(outW, 32, 2048)),
          outH_(std::clamp(outH, 32, 2048)),
          gpuDecode_(gpuDecode)
    {
        decodeThread_ = std::thread([this] { DecodeLoop(); });
        recvThread_ = std::thread([this] { ReceiveLoop(); });
    }

    ~Receiver() override
    {
        stopping_.store(true);
        decodeCv_.notify_all();
        frameCv_.notify_all();
        if (recvThread_.joinable()) recvThread_.join();
        if (decodeThread_.joinable()) decodeThread_.join();
    }

    cv::Mat GetNextFrameCpu() override
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (!hasCpuFrame_) return {};
        hasCpuFrame_ = false;
        deliveredNs_.store(cpuCaptureNs_);
        return std::move(cpuFrame_);
    }

    GpuImage GetNextFrameGpu() override
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (!hasGpuFrame_) return {};
        hasGpuFrame_ = false;
        deliveredNs_.store(gpuCaptureNs_);
        return std::move(gpuFrame_);
    }

    bool WaitFrame(int timeoutMs) override
    {
        std::unique_lock<std::mutex> lock(frameMutex_);
        return frameCv_.wait_for(lock, std::chrono::milliseconds(std::max(0, timeoutMs)),
                                 [this] { return stopping_.load() || hasGpuFrame_ || hasCpuFrame_; })
            && (hasGpuFrame_ || hasCpuFrame_);
    }

    bool SupportsEventWait() const override { return true; }
    bool HandlesTargetFps() const override { return true; }
    int GetSourceFpsEstimate() const override { return sourceFps_.load(); }
    int64_t GetLastFrameCaptureNs() const override { return deliveredNs_.load(); }
    int GetWireLostFps() const override { return wireLostFps_.load(); }
    int GetPartialLostFps() const override { return partialLostFps_.load(); }
    int GetPcapKernelDroppedFps() const override { return pcapKernelDroppedFps_.load(); }
    int GetPcapIfDroppedFps() const override { return pcapIfDroppedFps_.load(); }

    void SetOpticLumaArea(capture::OpticLumaArea area) override { opticLuma_.setArea(area); }
    capture::OpticLumaFrame TakeOpticLuma() override { return opticLuma_.take(); }

private:
    void PublishJpeg(std::vector<uint8_t>& jpeg, int64_t captureNs)
    {
        std::lock_guard<std::mutex> lock(decodeMutex_);
        pendingJpeg_.swap(jpeg);
        pendingJpegNs_ = captureNs;
        hasPendingJpeg_ = true;
        decodeCv_.notify_one();
    }

    void* OpenPcapHandle(WpcapApi& api, std::string& openError, bool& immediateMode)
    {
        immediateMode = false;
        char err[kPcapErrBufSize]{};
        void* pcap = nullptr;
        if (api.create && api.activate)
        {
            void* p = api.create(deviceName_.c_str(), err);
            if (p)
            {
                if (api.set_snaplen) api.set_snaplen(p, 65536);
                if (api.set_promisc) api.set_promisc(p, 1);
                if (api.set_timeout) api.set_timeout(p, 1);
                if (api.set_immediate) immediateMode = (api.set_immediate(p, 1) == 0);
                if (api.set_buffer_size) api.set_buffer_size(p, 16 * 1024 * 1024);
                const int act = api.activate(p);
                if (act >= 0)
                {
                    pcap = p;
                }
                else
                {
                    openError = api.geterr ? api.geterr(p) : "pcap_activate failed";
                    api.close(p);
                }
            }
            else
            {
                openError = err;
            }
        }
        if (!pcap)
        {
            err[0] = '\0';
            pcap = api.open_live(deviceName_.c_str(), 65536, 1, 1, err);
            if (!pcap && openError.empty())
                openError = err;
        }
        if (!pcap)
            return nullptr;

        if (api.setmintocopy && immediateMode) api.setmintocopy(pcap, 0);
        if (api.setbuff) api.setbuff(pcap, 16 * 1024 * 1024);

        bpf_program_t prog{};
        if (api.compile(pcap, &prog, "(ether proto 0x88b5) or (vlan and ether proto 0x88b5)",
                        1, 0xFFFFFFFFu, nullptr) != 0)
        {
            openError = api.geterr ? api.geterr(pcap) : "pcap_compile failed";
            api.close(pcap);
            return nullptr;
        }
        const int setRc = api.setfilter(pcap, &prog);
        api.freecode(&prog);
        if (setRc != 0)
        {
            openError = api.geterr ? api.geterr(pcap) : "pcap_setfilter failed";
            api.close(pcap);
            return nullptr;
        }
        return pcap;
    }

    void ReceiveLoop()
    {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        sched_boost::LiveThreadBoost threadBoost;
        threadBoost.update(true, "Games");

        auto& api = WpcapApi::instance();
        auto lastErrorLog = std::chrono::steady_clock::time_point{};
        std::vector<uint8_t> assembled;
        assembled.reserve(128 * 1024);

        while (!stopping_.load())
        {
            if (deviceName_.empty())
            {
                const auto now = std::chrono::steady_clock::now();
                if (now - lastErrorLog >= std::chrono::seconds(5))
                {
                    std::cerr << "[L2] No capture adapter selected." << std::endl;
                    lastErrorLog = now;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }

            std::string err;
            if (!api.ensureLoaded(err))
            {
                const auto now = std::chrono::steady_clock::now();
                if (now - lastErrorLog >= std::chrono::seconds(5))
                {
                    std::cerr << "[L2] " << err << std::endl;
                    lastErrorLog = now;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1000));
                continue;
            }

            bool immediate = false;
            void* pcap = OpenPcapHandle(api, err, immediate);
            if (!pcap)
            {
                const auto now = std::chrono::steady_clock::now();
                if (now - lastErrorLog >= std::chrono::seconds(5))
                {
                    std::cerr << "[L2] Failed to open adapter " << deviceName_
                              << ": " << err << std::endl;
                    lastErrorLog = now;
                }
                sourceFps_.store(0);
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }

            std::cout << "[L2] Listening on " << deviceName_
                      << " (EtherType=0x88B5, immediate=" << (immediate ? "yes" : "no") << ")"
                      << std::endl;

            detail::FrameReassembler reassembler;
            uint64_t prevCompleted = 0;
            uint64_t prevWireLost = 0;
            uint64_t prevPartialLost = 0;
            unsigned int prevKernelDrop = 0;
            unsigned int prevIfDrop = 0;
            bool havePcapStat = false;
            auto statsTimer = std::chrono::steady_clock::now();

            while (!stopping_.load())
            {
                pcap_pkthdr* hdr = nullptr;
                const unsigned char* data = nullptr;
                const int rc = api.next_ex(pcap, &hdr, &data);
                const int64_t nowNs = SteadyNowNs();

                if (rc == 1 && hdr && data && hdr->caplen > 0)
                {
                    if (reassembler.push(data, hdr->caplen, nowNs, assembled))
                        PublishJpeg(assembled, nowNs);
                }
                else if (rc == 0)
                {
                    reassembler.flushStale(nowNs);
                }
                else if (rc < 0)
                {
                    std::cerr << "[L2] Capture loop read error: "
                              << (api.geterr ? api.geterr(pcap) : "unknown") << std::endl;
                    break;
                }

                const auto now = std::chrono::steady_clock::now();
                const double elapsed = std::chrono::duration<double>(now - statsTimer).count();
                if (elapsed >= 1.0)
                {
                    const auto st = reassembler.stats();
                    sourceFps_.store(static_cast<int>((st.completedFrames - prevCompleted) / elapsed + 0.5));
                    wireLostFps_.store(static_cast<int>((st.wireLostFragments - prevWireLost) / elapsed + 0.5));
                    partialLostFps_.store(static_cast<int>((st.partialLostFrames - prevPartialLost) / elapsed + 0.5));
                    prevCompleted = st.completedFrames;
                    prevWireLost = st.wireLostFragments;
                    prevPartialLost = st.partialLostFrames;

                    if (api.stats)
                    {
                        pcap_stat_t pst{};
                        if (api.stats(pcap, &pst) == 0)
                        {
                            if (havePcapStat)
                            {
                                pcapKernelDroppedFps_.store(static_cast<int>(
                                    (pst.ps_drop - prevKernelDrop) / elapsed + 0.5));
                                pcapIfDroppedFps_.store(static_cast<int>(
                                    (pst.ps_ifdrop - prevIfDrop) / elapsed + 0.5));
                            }
                            prevKernelDrop = pst.ps_drop;
                            prevIfDrop = pst.ps_ifdrop;
                            havePcapStat = true;
                        }
                    }
                    statsTimer = now;
                }
            }

            api.close(pcap);
            sourceFps_.store(0);
            wireLostFps_.store(0);
            partialLostFps_.store(0);
            pcapKernelDroppedFps_.store(0);
            pcapIfDroppedFps_.store(0);
            if (!stopping_.load())
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }

    void DecodeLoop()
    {
        sched_boost::LiveThreadBoost threadBoost;
        threadBoost.update(true, "Games");

        std::unique_ptr<capture::GpuJpegDecoder> gpuDecoder;
        cudaStream_t stream = nullptr;
        constexpr size_t kGpuSlots = 8;
        std::array<GpuImage, kGpuSlots> gpuSlots;
        GpuImage scratchFull;
        GpuReadyEventPool<kGpuSlots> readyEvents;
        size_t nextGpuSlot = 0;
        uint8_t* pinnedJpeg = nullptr;
        size_t pinnedCapacity = 0;
        bool gpuReady = false;

        if (gpuDecode_)
        {
            gpuDecoder = std::make_unique<capture::GpuJpegDecoder>();
            if (gpuDecoder->init()
                && cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking) == cudaSuccess)
            {
                bool slotsOk = true;
                for (auto& slot : gpuSlots)
                    if (!slot.create(outH_, outW_, 3)) { slotsOk = false; break; }
                if (slotsOk)
                    gpuReady = true;
            }
            if (!gpuReady)
            {
                std::cerr << "[L2] GPU JPEG decoder unavailable; falling back to CPU decode."
                          << std::endl;
                if (stream) { cudaStreamDestroy(stream); stream = nullptr; }
                gpuDecoder.reset();
            }
        }

        std::vector<uint8_t> jpeg;
        while (!stopping_.load())
        {
            int64_t captureNs = 0;
            {
                std::unique_lock<std::mutex> lock(decodeMutex_);
                decodeCv_.wait(lock, [this] { return stopping_.load() || hasPendingJpeg_; });
                if (stopping_.load()) break;
                jpeg.swap(pendingJpeg_);
                captureNs = pendingJpegNs_;
                hasPendingJpeg_ = false;
            }
            if (jpeg.empty()) continue;

            runtime::timing::Scope decodeTime(runtime::timing::Step::CaptureConvertSubmit, captureNs);

            if (gpuReady)
            {
                if (pinnedCapacity < jpeg.size())
                {
                    if (pinnedJpeg) cudaFreeHost(pinnedJpeg);
                    pinnedJpeg = nullptr;
                    pinnedCapacity = 0;
                    const size_t want = std::max<size_t>(jpeg.size(), 256 * 1024);
                    if (cudaHostAlloc(reinterpret_cast<void**>(&pinnedJpeg), want, cudaHostAllocDefault) == cudaSuccess)
                        pinnedCapacity = want;
                }
                const uint8_t* decodeSrc = jpeg.data();
                if (pinnedJpeg && pinnedCapacity >= jpeg.size())
                {
                    std::memcpy(pinnedJpeg, jpeg.data(), jpeg.size());
                    decodeSrc = pinnedJpeg;
                }

                GpuImage& slot = gpuSlots[nextGpuSlot++ % kGpuSlots];
                slot.setReadyEvent({});
                bool ok = gpuDecoder->decodeCropped(decodeSrc, jpeg.size(), outW_, outH_, slot, stream);
                if (ok && (slot.cols() != outW_ || slot.rows() != outH_))
                {
                    // Incoming JPEG is smaller than target output: decode full and resize cleanly.
                    if (gpuDecoder->decode(decodeSrc, jpeg.size(), scratchFull, stream))
                    {
                        const int sq = std::min(scratchFull.cols(), scratchFull.rows());
                        const GpuImage center = scratchFull.subRect(
                            (scratchFull.cols() - sq) / 2,
                            (scratchFull.rows() - sq) / 2, sq, sq);
                        if (slot.create(outH_, outW_, 3))
                        {
                            launch_resize_bgr_u8_bilinear(
                                center.data(), center.step(), center.cols(), center.rows(),
                                slot.data(), slot.step(), outW_, outH_, stream);
                            ok = (cudaGetLastError() == cudaSuccess);
                        }
                        else ok = false;
                    }
                    else ok = false;
                }
                else if (!ok)
                {
                    // Fallback to full decode + crop/resize when ROI decoder rejects unusual JPEG markers.
                    if (gpuDecoder->decode(decodeSrc, jpeg.size(), scratchFull, stream))
                    {
                        const auto r = capture::outputRegion(
                            scratchFull.cols(), scratchFull.rows(), outW_, outH_, true);
                        const GpuImage roi = scratchFull.subRect(r.left, r.top, r.width, r.height);
                        if (slot.create(outH_, outW_, 3))
                        {
                            if (roi.cols() == outW_ && roi.rows() == outH_)
                            {
                                ok = (cudaMemcpy2DAsync(
                                    slot.data(), slot.step(), roi.data(), roi.step(),
                                    static_cast<size_t>(outW_) * 3, outH_,
                                    cudaMemcpyDeviceToDevice, stream) == cudaSuccess);
                            }
                            else
                            {
                                launch_resize_bgr_u8_bilinear(
                                    roi.data(), roi.step(), roi.cols(), roi.rows(),
                                    slot.data(), slot.step(), outW_, outH_, stream);
                                ok = (cudaGetLastError() == cudaSuccess);
                            }
                        }
                    }
                }

                if (ok)
                {
                    auto ev = readyEvents.record(stream);
                    if (ev || cudaStreamSynchronize(stream) == cudaSuccess)
                    {
                        GpuImage out = slot;
                        out.setReadyEvent(std::move(ev));
                        out.setCaptureNs(captureNs);
                        {
                            std::lock_guard<std::mutex> lock(frameMutex_);
                            gpuFrame_ = std::move(out);
                            gpuCaptureNs_ = captureNs;
                            hasGpuFrame_ = true;
                        }
                        frameCv_.notify_one();
                        continue;
                    }
                }
            }

            // CPU decode path (explicitly requested or GPU decode fallback).
            cv::Mat raw(1, static_cast<int>(jpeg.size()), CV_8UC1, jpeg.data());
            cv::Mat decoded = cv::imdecode(raw, cv::IMREAD_COLOR);
            if (decoded.empty()) continue;
            opticLuma_.offer(decoded, captureNs);
            cv::Mat cropped = CenterCropOrResizeCpu(decoded, outW_, outH_);
            if (cropped.empty()) continue;
            {
                std::lock_guard<std::mutex> lock(frameMutex_);
                cpuFrame_ = std::move(cropped);
                cpuCaptureNs_ = captureNs;
                hasCpuFrame_ = true;
            }
            frameCv_.notify_one();
        }

        if (stream) cudaStreamSynchronize(stream);
        if (pinnedJpeg) cudaFreeHost(pinnedJpeg);
        if (stream) cudaStreamDestroy(stream);
    }

    std::string deviceName_;
    int outW_ = 320;
    int outH_ = 320;
    bool gpuDecode_ = true;

    std::atomic<bool> stopping_{false};
    std::atomic<int> sourceFps_{0};
    std::atomic<int> wireLostFps_{0};
    std::atomic<int> partialLostFps_{0};
    std::atomic<int> pcapKernelDroppedFps_{0};
    std::atomic<int> pcapIfDroppedFps_{0};
    std::atomic<int64_t> deliveredNs_{0};

    std::mutex decodeMutex_;
    std::condition_variable decodeCv_;
    std::vector<uint8_t> pendingJpeg_;
    int64_t pendingJpegNs_ = 0;
    bool hasPendingJpeg_ = false;

    std::mutex frameMutex_;
    std::condition_variable frameCv_;
    GpuImage gpuFrame_;
    int64_t gpuCaptureNs_ = 0;
    bool hasGpuFrame_ = false;
    cv::Mat cpuFrame_;
    int64_t cpuCaptureNs_ = 0;
    bool hasCpuFrame_ = false;

    capture::OpticLumaTap opticLuma_;
    std::thread decodeThread_;
    std::thread recvThread_;
};

} // namespace

std::vector<AdapterInfo> EnumerateAdapters(std::string& error)
{
    error.clear();
    std::vector<AdapterInfo> result;

    auto& api = WpcapApi::instance();
    if (!api.ensureLoaded(error))
        return result;

    pcap_if_t* all = nullptr;
    char err[kPcapErrBufSize]{};
    if (api.findalldevs(&all, err) != 0)
    {
        error = std::string(u8"Npcap 枚举网卡失败：") + err;
        return result;
    }

    const auto winMeta = QueryWindowsAdapters();
    for (pcap_if_t* d = all; d; d = d->next)
    {
        if (!d->name || !*d->name) continue;
        const std::string guid = ExtractBraceGuidLower(d->name);
        auto it = !guid.empty() ? winMeta.find(guid) : winMeta.end();
        if (it != winMeta.end() && it->second.loopback)
            continue;

        AdapterInfo info;
        info.deviceName = d->name;
        info.description = d->description ? d->description : "";
        if (it != winMeta.end())
        {
            info.friendlyName = it->second.friendlyName;
            if (info.description.empty()) info.description = it->second.description;
            info.mac = it->second.mac;
            info.ipv4 = it->second.ipv4;
            info.linkUp = it->second.linkUp;
            info.linkSpeedBps = it->second.linkSpeedBps;
        }

        const std::string title = !info.friendlyName.empty() ? info.friendlyName
            : (!info.description.empty() ? info.description : info.deviceName);
        info.label = title;
        if (!info.mac.empty()) info.label += " | MAC " + info.mac;
        info.label += info.linkUp ? u8" | 已连接" : u8" | 未连接";
        const std::string speed = FormatLinkSpeed(info.linkSpeedBps);
        if (!speed.empty()) info.label += " " + speed;
        if (!info.ipv4.empty()) info.label += " | " + info.ipv4;
        result.push_back(std::move(info));
    }
    api.freealldevs(all);

    std::stable_sort(result.begin(), result.end(), [](const AdapterInfo& a, const AdapterInfo& b) {
        if (a.linkUp != b.linkUp) return a.linkUp > b.linkUp;
        return a.label < b.label;
    });
    return result;
}

std::unique_ptr<IScreenCapture> Create(const std::string& deviceName,
                                       int outputSide,
                                       int outputHeight,
                                       bool gpuDecode)
{
    return std::make_unique<Receiver>(deviceName, outputSide, outputHeight, gpuDecode);
}

} // namespace l2_capture
