#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#include <winsock2.h>
#include <Windows.h>

#include "capture/auto_capture.h"
#include "capture/auto_capture_policy.h"
#include "capture/image_encoding.h"
#include "capture/image_format.h"
#include "capture/capture_destination.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <locale>
#include <mutex>
#include <string>
#include <vector>

#include <opencv2/opencv.hpp>

#include "config/config.h"
#include "detector/detection_buffer.h"
#include "keyboard/keyboard_listener.h"
#include "mem/gpu_image.h"
#include "runtime/frame_context.h"

extern std::atomic<bool> shouldExit;
extern Config config;
extern std::recursive_mutex configMutex;
extern DetectionBuffer detectionBuffer;

namespace AutoCapture
{

std::atomic<int>  g_saved_total{0};
std::atomic<int>  g_saved_session{0};
std::atomic<bool> g_force_held{false};
std::atomic<bool> g_running{false};

void reset_session_counter()
{
    g_saved_session.store(0);
}

namespace
{

struct SavedFrame
{
    runtime::FrameContext context;
    GpuImage gpu;
    cv::Mat cpu;
    std::string profile;
};

std::mutex frame_cache_mutex;
std::deque<SavedFrame> frame_cache;
constexpr size_t kMaxCachedFrames = 16;
constexpr size_t kMaxCachedBytes = 64ull * 1024 * 1024;
TriggerSamples trigger_samples;
std::atomic<int> trigger_class{-2}; // -2 released, -1 unknown, otherwise triggering class.

size_t frame_bytes(const SavedFrame& frame)
{
    return !frame.gpu.empty()
        ? frame.gpu.step() * static_cast<size_t>(frame.gpu.rows())
        : frame.cpu.total() * frame.cpu.elemSize();
}

void trim_frame_cache()
{
    size_t bytes = 0;
    for (const auto& frame : frame_cache) bytes += frame_bytes(frame);
    while (frame_cache.size() > kMaxCachedFrames ||
           (frame_cache.size() > 1 && bytes > kMaxCachedBytes))
    {
        bytes -= frame_bytes(frame_cache.front());
        frame_cache.pop_front();
    }
}

bool same_frame(const runtime::FrameContext& a, const runtime::FrameContext& b)
{
    if (a.sequence && b.sequence) return a.sequence == b.sequence;
    return a.captured_ns > 0 && a.captured_ns == b.captured_ns;
}

bool find_frame(runtime::FrameContext context, bool force, SavedFrame& out)
{
    std::lock_guard<std::mutex> lk(frame_cache_mutex);
    for (auto it = frame_cache.rbegin(); it != frame_cache.rend(); ++it)
        if (same_frame(it->context, context)) { out = *it; return true; }
    if (force && !frame_cache.empty()) { out = frame_cache.back(); return false; }
    return false;
}

struct CfgSnap
{
    bool  enabled = false;
    bool  trigger_only = false;
    bool aim_only = false;
    std::string format = "jpg";
    int quality = 92;
    bool  use_high = true;
    float high_conf = 0.85f;
    bool  use_low = false;
    float low_conf = 0.30f;
    float min_conf = 0.10f;
    float max_conf = 0.50f;
    bool  any_detection = false, on_detection = false;
    int   cooldown_ms = 200;
    std::vector<std::string> force_keys;
    bool force_all=false;
    std::string out_dir = "screenshots/auto";
    bool profile_subdir = true;
    bool date_subdir = true;
    bool  save_label = true;
    std::string profile;
    std::vector<int> excluded;
};

CfgSnap snapshot_cfg()
{
    CfgSnap s;
    std::lock_guard<std::recursive_mutex> lk(configMutex);
    s.enabled       = config.auto_capture_enabled;
    s.trigger_only  = config.auto_capture_trigger_only;
    s.aim_only = config.auto_capture_aim_only;
    s.format = imageFormat(config.auto_capture_format);
    s.quality = std::clamp(config.auto_capture_quality, 1, 100);
    s.use_high      = config.auto_capture_use_high;
    s.high_conf     = config.auto_capture_high_conf;
    s.use_low       = config.auto_capture_use_low;
    s.low_conf      = config.auto_capture_low_conf;
    s.min_conf      = config.auto_capture_min_conf;
    s.max_conf      = config.auto_capture_max_conf;
    s.on_detection = config.auto_capture_on_detection;
    s.any_detection = config.auto_capture_any_detection;
    s.cooldown_ms   = std::max(0, config.auto_capture_cooldown_ms);
    s.force_keys    = config.auto_capture_force_keys;
    s.force_all = config.auto_capture_force_all;
    s.out_dir       = config.auto_capture_output_dir.empty()
                          ? std::string("screenshots/auto")
                          : config.auto_capture_output_dir;
    s.save_label    = config.auto_capture_save_label;
    s.profile=config.configPath();s.excluded=config.auto_capture_excluded_classes;
    s.profile_subdir = config.auto_capture_profile_subdir;
    s.date_subdir = config.auto_capture_date_subdir;
    return s;
}

std::string make_filename_stem(std::chrono::system_clock::time_point now)
{
    using clock = std::chrono::system_clock;
    const std::time_t t = clock::to_time_t(now);
    std::tm tm{};
    localtime_s(&tm, &t);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()).count() % 1000;
    char buf[64];
    std::snprintf(buf, sizeof(buf),
                  "auto_%04d%02d%02d_%02d%02d%02d_%03lld",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec,
                  static_cast<long long>(ms));
    return buf;
}

bool write_yolo_label(const std::filesystem::path& path,
                      const std::vector<cv::Rect>& boxes,
                      const std::vector<int>& classes,
                      double frame_w, double frame_h)
{
    if (frame_w <= 0 || frame_h <= 0) return false;
    std::ofstream file(path, std::ios::trunc);
    if (!file) return false;
    file.imbue(std::locale::classic());
    file << std::fixed << std::setprecision(6);

    const size_t n = std::min(boxes.size(), classes.size());
    for (size_t i = 0; i < n; ++i)
    {
        const cv::Rect& b = boxes[i];
        if (b.width <= 0 || b.height <= 0) continue;
        const double xc = (b.x + b.width  * 0.5) / frame_w;
        const double yc = (b.y + b.height * 0.5) / frame_h;
        const double w  =  b.width  / frame_w;
        const double h  =  b.height / frame_h;
        file << classes[i] << ' ' << xc << ' ' << yc << ' ' << w << ' ' << h << '\n';
    }
    file.close();
    return !file.fail();
}

bool write_image(const std::filesystem::path& path, const cv::Mat& frame, const CfgSnap& cfg)
{
    const auto bytes = encodeImage(frame, cfg.format, cfg.quality);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    file.close();
    return !file.fail();
}

}

void submit_frame(const GpuImage& frame, runtime::FrameContext context)
{
    if (frame.empty()) return;
    std::string profile;{std::lock_guard lock(configMutex);profile=config.configPath();}
    std::lock_guard<std::mutex> lk(frame_cache_mutex);
    const auto old = std::find_if(frame_cache.begin(), frame_cache.end(),
        [&](const SavedFrame& entry) { return same_frame(entry.context, context); });
    if (old != frame_cache.end()) frame_cache.erase(old);
    frame_cache.push_back({context, frame, {}, profile});
    trim_frame_cache();
}

void submit_frame(const cv::Mat& frame, runtime::FrameContext context)
{
    if (frame.empty()) return;
    cv::Mat copy = frame.clone();
    std::string profile;{std::lock_guard lock(configMutex);profile=config.configPath();}
    std::lock_guard<std::mutex> lk(frame_cache_mutex);
    const auto old = std::find_if(frame_cache.begin(), frame_cache.end(),
        [&](const SavedFrame& entry) { return same_frame(entry.context, context); });
    if (old != frame_cache.end()) frame_cache.erase(old);
    frame_cache.push_back({context, {}, std::move(copy), profile});
    trim_frame_cache();
}

void clear_frames()
{
    trigger_samples.clear();
    std::lock_guard<std::mutex> lk(frame_cache_mutex);
    frame_cache.clear();
}

void notify_trigger(runtime::FrameContext context, std::vector<control::Candidate> detections, int firingClass)
{
    trigger_samples.push({context, std::move(detections), firingClass});
    detectionBuffer.cv.notify_all();
}

void set_trigger_active(bool active, int firingClass)
{
    trigger_class.store(active?firingClass:-2);
}

void auto_capture_thread()
{
    g_running.store(true);
    g_saved_session.store(0);

    int last_version = -1;
    auto last_save_ts = std::chrono::steady_clock::time_point::min();
    uint64_t file_sequence = 0;
    std::deque<runtime::FrameContext> savedContexts;
    std::string last_error;
    auto report_error = [&](const std::string& error) {
        if (error != last_error)
            std::cerr << "[AutoCapture] " << error << std::endl;
        last_error = error;
    };

    while (!shouldExit.load())
    {
        bool fresh = false;
        std::vector<cv::Rect> boxes;
        std::vector<int> classes;
        std::vector<float> confidences;
        runtime::FrameContext detection_context;
        std::optional<TriggerSample> shot;
        {
            std::unique_lock<std::mutex> lk(detectionBuffer.mutex);
            detectionBuffer.cv.wait_for(lk, std::chrono::milliseconds(50),
                [&] { return detectionBuffer.version > last_version
                              || trigger_samples.pending()
                              || shouldExit.load(); });
            if (shouldExit.load()) break;
            shot = trigger_samples.pop();
            if (!shot && detectionBuffer.version > last_version)
            {
                last_version = detectionBuffer.version;
                fresh = true;
                boxes = detectionBuffer.boxes;
                classes = detectionBuffer.classes;
                confidences = detectionBuffer.confidences;
                detection_context = detectionBuffer.frame_context;
            }
        }

        const CfgSnap cfg = snapshot_cfg();
        if (!cfg.enabled)
        {
            g_force_held.store(false);
            clear_frames();
            continue;
        }

        const bool keysHeld=cfg.force_all?isAllKeysPressed(cfg.force_keys):isAnyKeyPressed(cfg.force_keys);
        const bool force_held = keysHeld
                                && !cfg.force_keys.empty();
        g_force_held.store(force_held);
        bool confirmed_trigger = false;
        int firing_class=-1;
        if (cfg.trigger_only) {
            if (shot) {
                fresh = true;
                confirmed_trigger = true; detection_context = shot->context;firing_class=shot->firingClass;
                boxes.clear(); classes.clear(); confidences.clear();
                for (const auto& c : shot->detections) {
                    boxes.emplace_back(int(std::round(c.box.x)), int(std::round(c.box.y)),
                                       int(std::round(c.box.w)), int(std::round(c.box.h)));
                    classes.push_back(c.classId); confidences.push_back(float(c.confidence));
                }
            } else {firing_class=trigger_class.load();confirmed_trigger=fresh&&firing_class!=-2;}
        } else trigger_samples.clear();
        if (std::find(cfg.excluded.begin(), cfg.excluded.end(), firing_class) != cfg.excluded.end())
            confirmed_trigger = false;
        if(!cfg.excluded.empty()){
            size_t write=0;
            for(size_t i=0;i<std::min(boxes.size(),classes.size());++i){
                if(std::find(cfg.excluded.begin(),cfg.excluded.end(),classes[i])!=cfg.excluded.end())continue;
                boxes[write]=boxes[i];classes[write]=classes[i];
                if(write>=confidences.size())confidences.resize(write+1,0.f);
                confidences[write]=i<confidences.size()?confidences[i]:0.f;++write;
            }
            boxes.resize(write);classes.resize(write);confidences.resize(write);
            if (boxes.empty()) confirmed_trigger = false;
        }
        const Policy policy{cfg.enabled, cfg.trigger_only, cfg.any_detection,
                            cfg.use_high, cfg.use_low, cfg.high_conf, cfg.low_conf,
                            cfg.aim_only, cfg.on_detection, cfg.min_conf, cfg.max_conf};
        if (!cfg.aim_only && !policy.accepts(fresh, force_held, confirmed_trigger, boxes.size(), confidences)) continue;

        const auto now = std::chrono::steady_clock::now();
        if (last_save_ts != std::chrono::steady_clock::time_point::min()
            && now - last_save_ts < std::chrono::milliseconds(cfg.cooldown_ms))
        {
            continue;
        }

        SavedFrame source;
        const bool matched = find_frame(detection_context, force_held || cfg.aim_only, source);
        if ((!matched && !force_held && !(cfg.aim_only && source.context.aimActive)) ||
            (source.cpu.empty() && source.gpu.empty())) continue;
        if (std::any_of(savedContexts.begin(), savedContexts.end(),
                [&](const auto& saved) { return same_frame(source.context, saved); })) continue;
        // Never file a queued frame from the previous scheme under the new one.
        if(source.profile!=cfg.profile)continue;
        if (!policy.accepts(fresh, force_held, confirmed_trigger, boxes.size(), confidences, source.context.aimActive)) continue;
        if (!matched) { boxes.clear(); classes.clear(); }

        cv::Mat frame;
        std::filesystem::path img_path;
        std::filesystem::path lbl_path;
        std::error_code ec;
        bool image_written = false;
        {
            try
            {
                if (!source.gpu.empty()) source.gpu.download(frame);
                else frame = source.cpu;
                if (frame.empty()) continue;

                // Use one wall-clock sample for both folder and filename, including midnight rollover.
                const auto savedAt = std::chrono::system_clock::now();
                const auto out_dir = captureDirectory(cfg.out_dir, cfg.profile, cfg.profile_subdir,
                    cfg.date_subdir, std::chrono::system_clock::to_time_t(savedAt));
                std::filesystem::create_directories(out_dir, ec);
                if (ec) { report_error("create directory failed: " + ec.message()); continue; }

                const std::string stem = make_filename_stem(savedAt) + "_" +
                    std::to_string(++file_sequence);
                img_path = out_dir / (stem + "." + cfg.format);
                lbl_path = out_dir / (stem + ".txt");
                image_written = write_image(img_path, frame, cfg);
                if (!image_written)
                {
                    std::filesystem::remove(img_path, ec);
                    report_error("image write failed: " + img_path.string());
                    continue;
                }
                if (cfg.save_label && !write_yolo_label(lbl_path, boxes, classes,
                        static_cast<double>(frame.cols), static_cast<double>(frame.rows)))
                {
                    std::filesystem::remove(img_path, ec);
                    std::filesystem::remove(lbl_path, ec);
                    report_error("label write failed: " + lbl_path.string());
                    continue;
                }
            }
            catch (const std::exception& e)
            {
                if (image_written) std::filesystem::remove(img_path, ec);
                if (cfg.save_label && !lbl_path.empty()) std::filesystem::remove(lbl_path, ec);
                report_error(std::string("save failed: ") + e.what());
                continue;
            }
            catch (...)
            {
                if (image_written) std::filesystem::remove(img_path, ec);
                if (cfg.save_label && !lbl_path.empty()) std::filesystem::remove(lbl_path, ec);
                report_error("save failed: unknown error");
                continue;
            }
        }

        last_save_ts = now;
        savedContexts.push_back(source.context);
        if (savedContexts.size() > kMaxCachedFrames * 2) savedContexts.pop_front();
        last_error.clear();
        g_saved_total.fetch_add(1);
        g_saved_session.fetch_add(1);
    }

    g_running.store(false);
    g_force_held.store(false);
}

}
