#include "crosshair_runtime.h"
#include "am_centroid.h"
#include "centroid_cluster.h"
#include "unified_color_cpu.h"
#include "max_deviation.h"
#include "runtime/inference_geometry.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <deque>
#include <cstring>
#include <mutex>
#include <optional>
#include <vector>

#include "config.h"
#include "laser_detector.h"
#include "runtime/config_snapshot.h"
#include "runtime/active_hotkey.h"
#include "runtime/crosshair_frequency.h"
#include "capture/gpu_color_ops.h"
#include "mem/gpu_image.h"
#include "detector/detection_buffer.h"
#include "fast_component_crosshair.h"
#include "detector/cuda_preprocess.h"
#include "runtime/pipeline_timings.h"
#include "nv12_search_regions.h"

#include <cuda_runtime.h>

extern DetectionBuffer detectionBuffer;

namespace crosshair_runtime
{

namespace
{

std::mutex g_mtx;
std::recursive_mutex g_processing_mutex; // Original algorithms share CPU/GPU workspaces.
thread_local bool g_isolated_search = false;
std::recursive_mutex& processing_mutex() {
    static thread_local std::recursive_mutex local;
    return g_isolated_search ? local : g_processing_mutex;
}
struct IsolatedSearch {
    bool previous = g_isolated_search;
    explicit IsolatedSearch(bool enabled) { g_isolated_search = enabled; }
    ~IsolatedSearch() { g_isolated_search = previous; }
};
std::mutex g_result_mutex, g_rate_mutex;
std::deque<runtime::FrameCrosshair> g_frame_results;
std::shared_ptr<const Config> g_search_config;
int g_search_hotkey = -1;
runtime::FrameContext g_last_capture{};
runtime::CrosshairFrequency g_frequency;
PivotSnapshot g_snap{};
PivotSnapshot g_static_ref{};

crosshair::CrosshairDetector  g_detector;
crosshair::LaserDetector g_laser_detector;

struct LaserSmoother {
    double x = 0.0, y = 0.0, dx = 0.0, dy = 0.0, last = -1.0;
    void reset() { last = -1.0; }
    cv::Point2f filter(cv::Point2f p, double t, double strength) {
        if (last < 0.0 || t - last > 0.15) {
            x = p.x; y = p.y; dx = dy = 0.0; last = t; return p;
        }
        const double dt = std::clamp(t - last, 1.0 / 1000.0, 0.1);
        last = t;
        const auto alpha = [dt](double cutoff) {
            return 1.0 / (1.0 + 1.0 / (2.0 * 3.14159265358979323846 * cutoff * dt));
        };
        const double da = alpha(1.0);
        dx += da * ((p.x - x) / dt - dx);
        dy += da * ((p.y - y) / dt - dy);
        const double cutoff = std::max(0.5, (1.0 - strength) * 8.0) + 0.04 * std::hypot(dx, dy);
        const double a = alpha(cutoff);
        x += a * (p.x - x); y += a * (p.y - y);
        return {static_cast<float>(x), static_cast<float>(y)};
    }
};
LaserSmoother g_laser_smoother;
std::mutex g_laser_mutex;
int g_laser_hotkey = -1;

// 与实验室共用同一个上限常量，避免两边各写一个数字。
constexpr int kMaxGpuBands = crosshair::kUnifiedMaxBands;

// Fifth algorithm: mapped pinned output removes the additional DMA submission.
// Scratch is retained per worker and does not allocate in steady-state.
struct FastGpuState {
    cudaStream_t stream=nullptr;cudaEvent_t done=nullptr,inputReady=nullptr;
    crosshair::UnifiedBand* deviceBands=nullptr;
    crosshair::FastSparseTile* device=nullptr;
    crosshair::FastSparseTile* host=nullptr;
    size_t capacity=0;
    std::array<crosshair::UnifiedBand,kMaxGpuBands> palette{};
    int paletteCount=-1;
    ~FastGpuState(){
        if(stream)cudaStreamSynchronize(stream);
        if(host)cudaFreeHost(host);if(deviceBands)cudaFree(deviceBands);
        if(done)cudaEventDestroy(done);if(inputReady)cudaEventDestroy(inputReady);if(stream)cudaStreamDestroy(stream);
    }
    bool ensure(size_t pixels){
        if(!stream&&cudaStreamCreateWithFlags(&stream,cudaStreamNonBlocking)!=cudaSuccess)return false;
        if(!done&&cudaEventCreateWithFlags(&done,cudaEventDisableTiming)!=cudaSuccess)return false;
        if(!inputReady&&cudaEventCreateWithFlags(&inputReady,cudaEventDisableTiming)!=cudaSuccess)return false;
        if(!deviceBands&&cudaMalloc(reinterpret_cast<void**>(&deviceBands),sizeof(palette))!=cudaSuccess)return false;
        if(pixels<=capacity)return true;
        crosshair::FastSparseTile* freshDevice=nullptr;crosshair::FastSparseTile* freshHost=nullptr;
        if(cudaHostAlloc(reinterpret_cast<void**>(&freshHost),pixels*sizeof(*device),cudaHostAllocMapped)!=cudaSuccess)return false;
        if(cudaHostGetDevicePointer(reinterpret_cast<void**>(&freshDevice),freshHost,0)!=cudaSuccess){cudaFreeHost(freshHost);return false;}
        cudaStreamSynchronize(stream);
        if(host)cudaFreeHost(host);
        device=freshDevice;host=freshHost;capacity=pixels;return true;
    }
};

PivotSnapshot process_fast_gpu(const GpuImage& frame,const CrosshairProfileConfig& cfg,int activeIdx){
    crosshair::CrosshairDetectorSettings settings;settings.enabled=true;settings.algorithm=cfg.crosshair_algorithm;settings.full_range=cfg.crosshair_full_range;
    settings.rect_w=cfg.crosshair_rect_w;settings.rect_h=cfg.crosshair_rect_h;
    settings.offset_y=cfg.crosshair_offset_y;settings.min_pixel_count=cfg.crosshair_min_pixel_count;
    settings.close_radius=cfg.crosshair_close_radius;
    settings.reticles=cfg.crosshair_reticles;
    const auto roi=crosshair::crosshair_search_roi({frame.cols(),frame.rows()},settings);
    PivotSnapshot out;out.active_hotkey=activeIdx;out.width=frame.cols();out.height=frame.rows();
    out.ts=frame.captureNs()>0?std::chrono::steady_clock::time_point(std::chrono::nanoseconds(frame.captureNs())):std::chrono::steady_clock::now();
    std::array<crosshair::UnifiedBand,kMaxGpuBands> bands{};int count=0;
    for(const auto& c:cfg.crosshair_colors)if(c.enabled&&count<kMaxGpuBands)
        bands[count++]={std::clamp(c.h_low,0,179),std::clamp(c.h_high,0,179),std::clamp(c.s_min,0,255),
            std::clamp(c.s_max,0,255),std::clamp(c.v_min,0,255),std::clamp(c.v_max,0,255),c.exact_hsv?0:1};
    if(!count||roi.area()<=0){return publish(out);}
    static thread_local FastGpuState state;
    const int tiles=((roi.width+31)/32)*((roi.height+3)/4);
    if(!state.ensure(size_t(tiles))){return publish(out);}
    auto status=cudaSuccess;
    if(frame.readyEvent())status=cudaStreamWaitEvent(state.stream,frame.readyEvent(),0);
    else {status=cudaEventRecord(state.inputReady,nullptr);
        if(status==cudaSuccess)status=cudaStreamWaitEvent(state.stream,state.inputReady,0);}
    const bool changed=state.paletteCount!=count||std::memcmp(state.palette.data(),bands.data(),sizeof(bands))!=0;
    if(status==cudaSuccess&&changed){
        state.palette=bands;
        status=cudaMemcpyAsync(state.deviceBands,state.palette.data(),sizeof(bands),cudaMemcpyHostToDevice,state.stream);
        state.paletteCount=status==cudaSuccess?count:-1;
    }
    if(status==cudaSuccess){
        launch_fast_crosshair_sparse(frame.data(),frame.step(),roi.x,roi.y,roi.width,roi.height,
            state.deviceBands,count,crosshair::unifiedBox(bands.data(),count),state.device,bool(settings.reticles),state.stream);
        status=cudaGetLastError();
    }
    if(status==cudaSuccess)status=cudaEventRecord(state.done,state.stream);
    if(status==cudaSuccess)status=cudaEventSynchronize(state.done);
    if(status!=cudaSuccess){cudaStreamSynchronize(state.stream);return publish(out);}
    auto& scratch=crosshair::fast_detail::scratch();auto& indices=scratch.active;
    for(int i:indices)if(size_t(i)<scratch.pixels.size())scratch.pixels[i]={};
    indices.clear();scratch.pixels.resize(roi.area());scratch.surroundQ.resize(roi.area());scratch.surroundV.resize(roi.area());
    for(int tile=0;tile<tiles;++tile)for(int warp=0;warp<4;++warp){unsigned bits=state.host[tile].occupied[warp];
        while(bits){const int lane=std::countr_zero(bits);const auto& p=state.host[tile].points[warp*32+lane];
            indices.push_back(p.index);scratch.pixels[p.index]=p.pixel;
            scratch.surroundQ[p.index]=p.surroundQ;scratch.surroundV[p.index]=p.surroundV;bits&=bits-1;}}
    if(const auto hit=crosshair::fastCrosshairFromPixels(scratch.pixels.data(),roi,{frame.cols(),frame.rows()},settings,&indices,true)){
        out.x=hit->x;out.y=hit->y;out.valid=true;
    }
    return publish(out);
}

struct GpuDetectorState
{
    cudaStream_t stream = nullptr;
    GpuHsvBand* device_bands = nullptr;
    int* device_result = nullptr;
    unsigned long long* device_key = nullptr;
    unsigned char* device_mask = nullptr;
    unsigned char* device_scratch = nullptr;
    int* device_labels = nullptr;
    crosshair::CentroidComponent* device_components = nullptr;
    int* host_result = nullptr;
    bool initialized = false;
    ~GpuDetectorState() {
        if(stream)cudaStreamSynchronize(stream);
        if(device_bands)cudaFree(device_bands);if(device_result)cudaFree(device_result);
        if(device_key)cudaFree(device_key);if(device_mask)cudaFree(device_mask);
        if(device_scratch)cudaFree(device_scratch);if(device_labels)cudaFree(device_labels);
        if(device_components)cudaFree(device_components);if(host_result)cudaFreeHost(host_result);
        if(stream)cudaStreamDestroy(stream);
    }

    bool ensure()
    {
        if (initialized) return true;
        if (cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking) != cudaSuccess)
            return false;
        if (cudaMalloc(reinterpret_cast<void**>(&device_bands),
                       sizeof(GpuHsvBand) * kMaxGpuBands) != cudaSuccess
            || cudaMalloc(reinterpret_cast<void**>(&device_result), sizeof(int) * 4) != cudaSuccess
            || cudaMalloc(reinterpret_cast<void**>(&device_key), sizeof(unsigned long long)) != cudaSuccess
            || cudaMalloc(reinterpret_cast<void**>(&device_mask), 512 * 512) != cudaSuccess
            || cudaMalloc(reinterpret_cast<void**>(&device_scratch), 512 * 512) != cudaSuccess
            || cudaMalloc(reinterpret_cast<void**>(&device_labels), 512 * 512 * sizeof(int)) != cudaSuccess
            || cudaMalloc(reinterpret_cast<void**>(&device_components), 512 * 512 * sizeof(crosshair::CentroidComponent)) != cudaSuccess
            || cudaMallocHost(reinterpret_cast<void**>(&host_result), sizeof(int) * 4) != cudaSuccess)
            return false;
        initialized = true;
        return true;
    }
};

GpuDetectorState& gpu_state()
{
    static thread_local GpuDetectorState state;
    return state;
}


}

PivotSnapshot read()
{
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_snap;
}

PivotSnapshot publish(PivotSnapshot snap)
{
    const auto cfg=runtime_config::read();
    if(snap.valid&&cfg&&colorCrosshairActiveFor(*cfg,snap.active_hotkey)){
        const auto& p=crosshairProfileFor(*cfg,snap.active_hotkey);
        const auto size=runtime::detectionSize(cfg->detection_resolution,cfg->adaptive_inference_size);
        if(!crosshair::withinMaxDeviation(snap.x,snap.y,snap.width>0?snap.width:size.width,snap.height>0?snap.height:size.height,
            p.crosshair_max_deviation_x_percent,p.crosshair_max_deviation_y_percent))snap.valid=false;
    }
    std::lock_guard<std::mutex> lk(g_mtx);
    if (snap.ts.time_since_epoch().count() && g_snap.ts.time_since_epoch().count() && snap.ts < g_snap.ts) return snap;
    g_snap = snap;
    return snap;
}

PivotSnapshot read_static_ref()
{
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_static_ref;
}

void publish_static_ref(const PivotSnapshot& ref)
{
    std::lock_guard<std::mutex> lk(g_mtx);
    g_static_ref = ref;
}

PivotSnapshot process_frame(const cv::Mat& bgrFrame, int64_t captured_ns, bool crosshair_only)
{
    std::lock_guard<std::recursive_mutex> processingLock(processing_mutex());
    if (bgrFrame.empty() || bgrFrame.type() != CV_8UC3)
    {
        publish(PivotSnapshot{});
        return {};
    }

    const int active_idx = runtime::g_active_hotkey_index.load();
    {
        std::lock_guard<std::mutex> lock(g_laser_mutex);
        if (g_laser_hotkey != active_idx) {
            g_laser_smoother.reset();
            g_laser_hotkey = active_idx;
        }
    }
    if (active_idx < 0)
    {
        publish(PivotSnapshot{});
        return {};
    }

    bool cross_enabled = false;
    bool laser_enabled = false;
    bool cross_has_color = false;
    bool laser_has_color = false;

    crosshair::CrosshairDetectorSettings cross_settings;
    crosshair::LaserDetectorSettings laser_settings;
    float laser_smooth = 0.0f;

    {
        const auto snapshot = runtime_config::read();
        const auto& cfg = *snapshot;
        if (active_idx >= static_cast<int>(cfg.hotkeys.size()))
        {
            publish(PivotSnapshot{});
            return {};
        }
        const auto& hk = cfg.hotkeys[active_idx];
        cross_enabled = colorCrosshairActiveFor(cfg, active_idx);
        if (crosshair_only && !cross_enabled) return {};
        laser_enabled = hk.laser_detect_enabled && !cross_enabled && !hk.class_crosshair_enabled;
        if (!cross_enabled && !laser_enabled)
        {
            publish(PivotSnapshot{});
            return {};
        }

        if (laser_enabled) {
            laser_settings.enabled = true;
            laser_settings.rect_w = cfg.laser_rect_w;
            laser_settings.rect_h = cfg.laser_rect_h;
            laser_settings.center_x = cfg.laser_center_x;
            laser_settings.center_y = cfg.laser_center_y;
            laser_settings.target_center_x = cfg.laser_target_center_x;
            laser_settings.target_center_y = cfg.laser_target_center_y;
            laser_settings.target_rect_w = cfg.laser_target_rect_w;
            laser_settings.target_rect_h = cfg.laser_target_rect_h;
            laser_settings.min_pixel_count = cfg.laser_min_pixel_count;
            laser_settings.close_radius = cfg.laser_close_radius;
            laser_settings.min_elongation = cfg.laser_min_elongation;
            laser_smooth = cfg.laser_smooth;
            for (const auto& c : cfg.laser_colors) {
                crosshair::CrosshairColorBand b;
                b.name = c.name; b.enabled = c.enabled;
                b.exact_hsv = c.exact_hsv;
                b.h_low = c.h_low; b.h_high = c.h_high;
                b.s_min = c.s_min; b.s_max = c.s_max;
                b.v_min = c.v_min; b.v_max = c.v_max;
                laser_has_color = laser_has_color || b.enabled;
                laser_settings.colors.push_back(std::move(b));
            }
        }

        cross_settings.enabled         = cross_enabled;
        const auto& profile=crosshairProfileFor(cfg,active_idx);
        cross_settings.algorithm = profile.crosshair_algorithm;
        cross_settings.full_range = profile.crosshair_full_range;
        cross_settings.rect_w          = profile.crosshair_rect_w;
        cross_settings.rect_h          = profile.crosshair_rect_h;
        cross_settings.offset_y        = profile.crosshair_offset_y;
        cross_settings.min_pixel_count = profile.crosshair_min_pixel_count;
        cross_settings.close_radius    = profile.crosshair_close_radius;
        cross_settings.reticles        = profile.crosshair_reticles;
        cross_settings.colors.reserve(profile.crosshair_colors.size());
        for (const auto& c : profile.crosshair_colors)
        {
            crosshair::CrosshairColorBand b;
            b.name = c.name; b.enabled = c.enabled;
            b.exact_hsv = c.exact_hsv;
            b.h_low = c.h_low; b.h_high = c.h_high;
            b.s_min = c.s_min; b.s_max = c.s_max;
            b.v_min = c.v_min; b.v_max = c.v_max;
            cross_has_color = cross_has_color || b.enabled;
            cross_settings.colors.push_back(std::move(b));
        }
    }

    // Only the legacy laser path depends on previous target visibility.
    if (laser_enabled) {
        std::lock_guard<std::mutex> lk(detectionBuffer.mutex);
        if (detectionBuffer.boxes.empty() || detectionBuffer.staleLocked()) {
            std::lock_guard<std::mutex> laserLock(g_laser_mutex);
            g_laser_smoother.reset();
            publish(PivotSnapshot{});
            return {};
        }
    }

    std::optional<cv::Point2f> hit;
    // 镭射路径同时取整条线段（枪口→激光点），预览要把这条线画出来。
    crosshair::LaserResult laserLine;
    if (cross_enabled && cross_has_color)
        hit = g_detector.detect(bgrFrame, cross_settings);
    else if (laser_enabled && laser_has_color) {
        laserLine = g_laser_detector.detectLine(bgrFrame, laser_settings);
        if (laserLine.found) hit = laserLine.tip;
    }

    {
        std::lock_guard<std::mutex> lock(g_laser_mutex);
        if (laser_enabled && hit && laser_smooth > 0.001f) {
            const double t = std::chrono::duration<double>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            *hit = g_laser_smoother.filter(*hit, t, laser_smooth);
        } else if (!laser_enabled || !hit) g_laser_smoother.reset();
    }

    PivotSnapshot snap;
    snap.active_hotkey = active_idx;
    snap.ts = captured_ns > 0 ? std::chrono::steady_clock::time_point(std::chrono::nanoseconds(captured_ns))
                              : std::chrono::steady_clock::now();
    snap.laser_valid = laserLine.found;
    snap.laser_muzzle = laserLine.muzzle;
    snap.laser_tip = laserLine.tip;
    snap.laser_visible_tip = laserLine.visible_tip;
    if (hit)
    {
        snap.x = static_cast<double>(hit->x);
        snap.y = static_cast<double>(hit->y);
        snap.valid = true;
    }
    snap.width=bgrFrame.cols;snap.height=bgrFrame.rows;
    return publish(snap);
}

bool same_frame_crosshair_active()
{
    const int active_idx = runtime::g_active_hotkey_index.load();
    if (active_idx < 0) return false;
    const auto snapshot = runtime_config::read();
    if (!snapshot) return false;
    return colorCrosshairActiveFor(*snapshot, active_idx);
}

bool cpu_path_active()
{
    const int active_idx = runtime::g_active_hotkey_index.load();
    if (active_idx < 0) return false;
    const auto snapshot = runtime_config::read();
    if (!snapshot || active_idx >= static_cast<int>(snapshot->hotkeys.size())) return false;
    const auto& hk = snapshot->hotkeys[active_idx];
    return hk.laser_detect_enabled && !hk.crosshair_detect_enabled && !hk.class_crosshair_enabled;
}

PivotSnapshot process_gpu_frame(const GpuImage& frame)
{
    if (frame.empty() || frame.channels() != 3 || !same_frame_crosshair_active())
    {
        publish(PivotSnapshot{});
        return {};
    }

    const int active_idx = runtime::g_active_hotkey_index.load();
    const auto snapshot = runtime_config::read();
    if (active_idx < 0 || active_idx >= static_cast<int>(snapshot->hotkeys.size()))
    {
        publish(PivotSnapshot{});
        return {};
    }

    const auto& profile=crosshairProfileFor(*snapshot,active_idx);
    if(profile.crosshair_algorithm==4||profile.crosshair_reticles)return process_fast_gpu(frame,profile,active_idx);
    std::lock_guard<std::recursive_mutex> processingLock(processing_mutex());

    if (profile.crosshair_algorithm == 2 || profile.crosshair_algorithm == 3) {
        crosshair::CrosshairDetectorSettings settings;
        settings.enabled = true;
        settings.algorithm = profile.crosshair_algorithm;
        settings.full_range = profile.crosshair_full_range;
        settings.rect_w = profile.crosshair_rect_w;
        settings.rect_h = profile.crosshair_rect_h;
        settings.offset_y = profile.crosshair_offset_y;
        settings.min_pixel_count = profile.crosshair_min_pixel_count;
        settings.close_radius = profile.crosshair_close_radius;
        for (const auto& c : profile.crosshair_colors) {
            crosshair::CrosshairColorBand band;
            band.name = c.name; band.enabled = c.enabled; band.exact_hsv = c.exact_hsv;
            band.h_low = c.h_low; band.h_high = c.h_high;
            band.s_min = c.s_min; band.s_max = c.s_max;
            band.v_min = c.v_min; band.v_max = c.v_max;
            settings.colors.push_back(std::move(band));
        }
        const auto roi = crosshair::crosshair_search_roi({frame.cols(), frame.rows()}, settings);
        if (roi.width < 4 || roi.height < 4) { publish(PivotSnapshot{}); return {}; }
        auto& state = gpu_state();
        if (!state.ensure()) { publish(PivotSnapshot{}); return {}; }
        cv::Mat region(roi.height, roi.width, CV_8UC3);
        if ((frame.readyEvent() && cudaStreamWaitEvent(state.stream, frame.readyEvent(), 0) != cudaSuccess) ||
            cudaMemcpy2DAsync(region.data, region.step,
                frame.data() + static_cast<size_t>(roi.y) * frame.step() + roi.x * 3,
                frame.step(), static_cast<size_t>(roi.width) * 3, roi.height,
                cudaMemcpyDeviceToHost, state.stream) != cudaSuccess ||
            cudaStreamSynchronize(state.stream) != cudaSuccess) {
            publish(PivotSnapshot{}); return {};
        }
        PivotSnapshot out;
        out.active_hotkey = active_idx;
        out.ts = frame.captureNs() > 0 ? std::chrono::steady_clock::time_point(std::chrono::nanoseconds(frame.captureNs()))
                                      : std::chrono::steady_clock::now();
        if (const auto hit = g_detector.detect_region(region, {frame.cols(), frame.rows()}, settings)) {
            out.x = hit->x; out.y = hit->y; out.valid = true;
        }
        out.width=frame.cols();out.height=frame.rows();
        return publish(out);
    }

    std::vector<GpuHsvBand> bands;
    bands.reserve(std::min<size_t>(profile.crosshair_colors.size(), kMaxGpuBands));
    for (const auto& c : profile.crosshair_colors)
    {
        if (!c.enabled || bands.size() >= kMaxGpuBands) continue;
        bands.push_back(GpuHsvBand{
            std::clamp(c.h_low, 0, 179), std::clamp(c.h_high, 0, 179),
            std::clamp(c.s_min, 0, 255), std::clamp(c.s_max, 0, 255),
            std::clamp(c.v_min, 0, 255), std::clamp(c.v_max, 0, 255),
            c.exact_hsv ? 0 : 1 });
    }
    if (bands.empty())
    {
        publish(PivotSnapshot{});
        return {};
    }

    const auto roi = crosshair::reticleRoi(frame.cols(), frame.rows(), profile.crosshair_rect_w,
                                         profile.crosshair_rect_h, profile.crosshair_offset_y, profile.crosshair_full_range);
    if (roi.w < 4 || roi.h < 4) { publish(PivotSnapshot{}); return {}; }
    const int roi_w = roi.w, roi_h = roi.h, roi_x = roi.x, roi_y = roi.y;

    // Frame center is a ranking prior, not the reported coordinate. A detected
    // dot may move with the optic; never feed an earlier false hit back as a seed.
    const int reference_x = frame.cols() / 2;
    const int reference_y = frame.rows() / 2;

    auto& state = gpu_state();
    if (!state.ensure())
    {
        publish(PivotSnapshot{});
        return {};
    }
    if (frame.readyEvent())
        cudaStreamWaitEvent(state.stream, frame.readyEvent(), 0);
    if (cudaMemcpyAsync(state.device_bands, bands.data(),
                        bands.size() * sizeof(GpuHsvBand), cudaMemcpyHostToDevice,
                        state.stream) != cudaSuccess
        || cudaMemsetAsync(state.device_result, 0, sizeof(int) * 4, state.stream) != cudaSuccess
        || cudaMemsetAsync(state.device_key, 0, sizeof(unsigned long long), state.stream) != cudaSuccess)
    {
        publish(PivotSnapshot{});
        return {};
    }

    launch_crosshair_hsv_reduce_bgr_u8(
        frame.data(), frame.step(), frame.cols(), frame.rows(),
        roi_x, roi_y, roi_w, roi_h,
        crosshair::unifiedRoi(frame.cols(), frame.rows(), profile.crosshair_rect_w,
                              profile.crosshair_rect_h, profile.crosshair_offset_y),
        state.device_bands, static_cast<int>(bands.size()),
        state.device_result, state.device_key,
        state.device_mask, state.device_scratch,
        state.device_labels, state.device_components,
        std::clamp(profile.crosshair_close_radius, 0, 7),
        std::max(1, profile.crosshair_min_pixel_count),
        reference_x, reference_y, profile.crosshair_algorithm, state.stream, profile.crosshair_full_range);
    if (cudaGetLastError() != cudaSuccess
        || cudaMemcpyAsync(state.host_result, state.device_result, sizeof(int) * 4,
                           cudaMemcpyDeviceToHost, state.stream) != cudaSuccess
        || cudaStreamSynchronize(state.stream) != cudaSuccess)
    {
        publish(PivotSnapshot{});
        return {};
    }

    PivotSnapshot out;
    out.active_hotkey = active_idx;
    out.ts = frame.captureNs() > 0 ? std::chrono::steady_clock::time_point(std::chrono::nanoseconds(frame.captureNs()))
                                  : std::chrono::steady_clock::now();
    const int count = state.host_result[1];
    if (state.host_result[0] != 0 &&
        count >= std::max(4, profile.crosshair_min_pixel_count))
    {
        cv::Point2f hit(
            crosshair::unifiedCentroidX(state.host_result[2], count),
            crosshair::unifiedCentroidY(state.host_result[3], count));
        if (profile.crosshair_algorithm == 1) {
            hit.x = static_cast<float>(crosshair::amCentroidCoordinate(state.host_result[2], count));
            hit.y = static_cast<float>(crosshair::amCentroidCoordinate(state.host_result[3], count));
        }
        const auto accepted = profile.crosshair_full_range
            ? crosshair::unifiedRoi(frame.cols(),frame.rows(),profile.crosshair_rect_w,profile.crosshair_rect_h,profile.crosshair_offset_y)
            : roi;
        const float roi_left   = static_cast<float>(accepted.x);
        const float roi_top    = static_cast<float>(accepted.y);
        const float roi_right  = roi_left + static_cast<float>(accepted.w);
        const float roi_bottom = roi_top + static_cast<float>(accepted.h);
        if (hit.x >= roi_left && hit.x <= roi_right
            && hit.y >= roi_top && hit.y <= roi_bottom)
        {
            out.x = hit.x;
            out.y = hit.y;
            out.valid = true;
        }
    }
    out.width=frame.cols();out.height=frame.rows();
    return publish(out);
}

namespace {
int64_t search_now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
// Caller holds the short result lock. No image processing occurs under it.
void sync_search_config(const std::shared_ptr<const Config>& cfg) {
    const int hotkey=runtime::g_active_hotkey_index.load();
    if(g_search_config==cfg&&g_search_hotkey==hotkey)return;
    g_frame_results.clear();g_last_capture={};g_search_config=cfg;g_search_hotkey=hotkey;
    std::lock_guard<std::mutex> rateLock(g_rate_mutex);
    g_frequency.resetSearch();
}
double target_hz(const Config& cfg) {
    const auto& p=crosshairProfileFor(cfg,runtime::g_active_hotkey_index.load());
    return g_frequency.targetHz(p.crosshair_frequency_enabled?p.crosshair_frequency_multiplier:1.0,
        p.crosshair_force_new_result,cfg.capture_fps);
}
const runtime::FrameCrosshair* exact_result(runtime::FrameContext frame) {
    if(!frame.sequence&&!frame.captured_ns)return nullptr;
    for(auto it=g_frame_results.rbegin();it!=g_frame_results.rend();++it)
        if(it->hotkey==g_search_hotkey&&it->sameFrame(frame))return &*it;
    return nullptr;
}
runtime::FrameCrosshair completed_result(runtime::FrameContext frame) {
    if(const auto* exact=exact_result(frame))return *exact;
    const runtime::FrameCrosshair* best=nullptr;
    for(const auto& result:g_frame_results)
        if(result.forDetection(frame,g_search_hotkey,frame.width,frame.height,3)&&
           (!best||result.frame.sequence>best->frame.sequence))best=&result;
    return best?*best:runtime::FrameCrosshair{};
}
runtime::FrameCrosshair search_image(const cv::Mat& cpu,const GpuImage& gpu,
    runtime::FrameContext frame,const std::shared_ptr<const Config>& cfg,int hotkey) {
    runtime::timing::Scope computeTime(runtime::timing::Step::ColorCompute,frame.captured_ns,frame.sequence);
    const auto started=search_now_ns();
    const auto pivot=!gpu.empty()?process_gpu_frame(gpu):process_frame(cpu,frame.captured_ns,true);
    runtime::FrameCrosshair result{frame,pivot.x,pivot.y,pivot.active_hotkey,pivot.valid};
    {
        std::lock_guard<std::mutex> lock(g_result_mutex);
        if(runtime_config::read()!=cfg||g_search_config!=cfg||g_search_hotkey!=hotkey||
            runtime::g_active_hotkey_index.load()!=hotkey)return {};
        g_frame_results.push_back(result);
        while(g_frame_results.size()>256)g_frame_results.pop_front();
    }
    std::lock_guard<std::mutex> rateLock(g_rate_mutex);
    g_frequency.searched(started,target_hz(*cfg));
    return result;
}
}

bool capture_frequency_active() {
    const auto cfg=runtime_config::read();
    const auto& p=crosshairProfileFor(*cfg,runtime::g_active_hotkey_index.load());
    return (!p.crosshair_force_new_result||p.crosshair_frequency_enabled)&&same_frame_crosshair_active();
}
bool capture_search_due() {
    if(!capture_frequency_active())return false;
    std::unique_lock<std::recursive_mutex> work(processing_mutex(),std::try_to_lock);
    if(!work.owns_lock())return false;
    const auto cfg=runtime_config::read();
    {
        std::lock_guard<std::mutex> lock(g_result_mutex);
        if(g_search_config!=cfg||g_search_hotkey!=runtime::g_active_hotkey_index.load())return true;
    }
    std::lock_guard<std::mutex> rateLock(g_rate_mutex);
    return g_frequency.due(search_now_ns(),target_hz(*cfg));
}
void reset_frame_search() {
    std::lock_guard<std::recursive_mutex> work(processing_mutex());
    std::lock_guard<std::mutex> lock(g_result_mutex);
    g_frame_results.clear();g_search_config.reset();g_search_hotkey=-1;g_last_capture={};
    std::lock_guard<std::mutex> rateLock(g_rate_mutex);g_frequency={};
}
void process_capture_frame(const cv::Mat& cpu,const GpuImage& gpu,runtime::FrameContext frame) {
    std::lock_guard<std::recursive_mutex> work(processing_mutex());
    const auto cfg=runtime_config::read();
    if(!capture_frequency_active())return;
    int hotkey;
    {
        std::lock_guard<std::mutex> lock(g_result_mutex);sync_search_config(cfg);hotkey=g_search_hotkey;
        if((frame.sequence&&g_last_capture.sequence&&frame.sequence<=g_last_capture.sequence)||
           (frame.captured_ns&&g_last_capture.captured_ns&&frame.captured_ns<=g_last_capture.captured_ns))return;
        g_last_capture=frame;
        if(exact_result(frame))return;
    }
    {
        std::lock_guard<std::mutex> rateLock(g_rate_mutex);
        if(!g_frequency.due(search_now_ns(),target_hz(*cfg)))return;
    }
    search_image(cpu,gpu,frame,cfg,hotkey);
}
runtime::FrameCrosshair for_inference_frame(const cv::Mat& cpu,const GpuImage& gpu,runtime::FrameContext frame) {
    {
        std::lock_guard<std::mutex> rateLock(g_rate_mutex);g_frequency.noteInference(search_now_ns());
    }
    const auto cfg=runtime_config::read();
    if(!same_frame_crosshair_active())return {};
    int hotkey;
    {
        std::lock_guard<std::mutex> lock(g_result_mutex);sync_search_config(cfg);hotkey=g_search_hotkey;
        // OFF reads completed metadata only; it never executes or waits for a search.
        if(!crosshairProfileFor(*cfg,hotkey).crosshair_force_new_result)return completed_result(frame);
    }
    std::lock_guard<std::recursive_mutex> work(processing_mutex());
    {
        std::lock_guard<std::mutex> lock(g_result_mutex);sync_search_config(cfg);hotkey=g_search_hotkey;
        if(const auto* exact=exact_result(frame))return *exact;
    }
    return search_image(cpu,gpu,frame,cfg,hotkey);
}

runtime::FrameCrosshair for_inference_frame_isolated(const cv::Mat& cpu,const GpuImage& gpu,
    runtime::FrameContext frame) {
    IsolatedSearch isolated(true);
    return for_inference_frame(cpu,gpu,frame);
}
runtime::FrameCrosshair for_inference_nv12(const GpuImage& packed,
    const capture::RawNv12Frame& layout,runtime::FrameContext frame,bool isolated) {
    IsolatedSearch guard(isolated);
    if(packed.empty()||layout.empty()||!same_frame_crosshair_active())return {};
    const auto cfg=runtime_config::read();
    const int hotkey=runtime::g_active_hotkey_index.load();
    if(hotkey<0||size_t(hotkey)>=cfg->hotkeys.size())return {};
    const auto& p=crosshairProfileFor(*cfg,hotkey);
    crosshair::CrosshairDetectorSettings settings;
    settings.algorithm=p.crosshair_algorithm;settings.full_range=p.crosshair_full_range;
    settings.rect_w=p.crosshair_rect_w;settings.rect_h=p.crosshair_rect_h;
    settings.offset_y=p.crosshair_offset_y;settings.reticles=p.crosshair_reticles;
    auto roi=crosshair::crosshair_search_roi({frame.width,frame.height},settings);
    if(p.crosshair_algorithm<2&&!p.crosshair_reticles){
        const auto r=crosshair::reticleRoi(frame.width,frame.height,p.crosshair_rect_w,
            p.crosshair_rect_h,p.crosshair_offset_y,p.crosshair_full_range);
        roi={r.x,r.y,r.w,r.h};
    }
    std::array<crosshair::UnifiedBand,kMaxGpuBands> palette{};int paletteCount=0;
    for(const auto& c:p.crosshair_colors)if(c.enabled&&paletteCount<kMaxGpuBands)
        palette[paletteCount++]={std::clamp(c.h_low,0,179),std::clamp(c.h_high,0,179),
            std::clamp(c.s_min,0,255),std::clamp(c.s_max,0,255),std::clamp(c.v_min,0,255),
            std::clamp(c.v_max,0,255),c.exact_hsv?0:1};
    const auto regions=crosshair::nv12SearchRegions(frame.width,frame.height,
        {roi.x,roi.y,roi.width,roi.height},p.crosshair_algorithm<2&&!p.crosshair_reticles,
        palette.data(),paletteCount);
    struct RoiState {
        GpuImage image;cudaStream_t stream=nullptr;
        ~RoiState(){if(stream){cudaStreamSynchronize(stream);cudaStreamDestroy(stream);}}
    };
    static thread_local RoiState state;
    if(!state.stream&&cudaStreamCreateWithFlags(&state.stream,cudaStreamNonBlocking)!=cudaSuccess)
        throw std::runtime_error("NV12 color stream creation failed");
    if(!state.image.create(frame.height,frame.width,3))
        throw std::runtime_error("NV12 color workspace allocation failed");
    if(packed.readyEvent()&&cudaStreamWaitEvent(state.stream,packed.readyEvent(),0)!=cudaSuccess)
        throw std::runtime_error("NV12 color input wait failed");
    runtime::timing::Scope convertTime(runtime::timing::Step::ColorConvert,frame.captured_ns,frame.sequence);
    for(const auto& region:regions)if(region.w>0&&region.h>0)
        launch_nv12_roi_to_bgr(packed.view(),layout.height,layout.left,layout.top,
            state.image.view(),region.x,region.y,region.w,region.h,state.stream,layout.limitedRange,layout.colorMatrix);
    if(cudaGetLastError()!=cudaSuccess||cudaStreamSynchronize(state.stream)!=cudaSuccess)
        throw std::runtime_error("NV12 color conversion failed");
    convertTime.finish();
    state.image.setCaptureNs(frame.captured_ns);
    // Conversion is complete; downstream streams may safely read this canvas.
    state.image.setReadyEvent({});
    auto result=for_inference_frame({},state.image,frame);
    return runtime_config::read()==cfg&&runtime::g_active_hotkey_index.load()==hotkey?result:
        runtime::FrameCrosshair{};
}

}
