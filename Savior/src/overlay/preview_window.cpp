#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#include <winsock2.h>
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <opencv2/opencv.hpp>
#include <opencv2/highgui.hpp>

#include "Savior.h"
#include "capture.h"
#include "config/config.h"
#include "control/controller_contract.h"   // 预览叠加用: 状态码
#include "control/follow_compensator.h"
#include "crosshair/color_picker.h"
#include "crosshair/crosshair_detector.h"
#include "crosshair/crosshair_runtime.h"
#include "detection_buffer.h"
#include "i_detector.h"
#include "preview_window.h"
#include "runtime/active_hotkey.h"
#include "runtime/class_crosshair.h"
#include "runtime/inference_session.h"
#include "runtime/inference_geometry.h"
#include "runtime/aim_telemetry.h"
#include "runtime/latency_probe.h"

namespace
{
constexpr const char* kWindowName = "SaviorPreviewWindow";
constexpr const wchar_t* kWindowTitleW = L"预览窗口";

std::thread g_thread;
std::atomic<bool> g_run{ false };
HWND g_preview_hwnd = nullptr;
bool g_preview_positioned = false;

std::mutex g_clean_mutex;
cv::Mat    g_clean_frame;
int        g_pick_cursor_x = -1;
int        g_pick_cursor_y = -1;
bool       g_pick_cursor_inside = false;
bool       g_pick_locked = false;
int        g_pick_active_token = 0;
int        g_pick_selected_x = -1;
int        g_pick_selected_y = -1;
cv::Rect   g_pick_magnifier_grid;
int        g_pick_magnifier_cell = 0;
int        g_pick_magnifier_origin_x = 0;
int        g_pick_magnifier_origin_y = 0;
cv::Rect   g_display_content;
cv::Size g_view_source_size;

std::wstring utf8_to_wide(const std::string& text)
{
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

HWND resolve_preview_hwnd()
{
    if (g_preview_hwnd && IsWindow(g_preview_hwnd))
        return g_preview_hwnd;
    // OpenCV Win32 HighGUI 在当前预览线程内创建顶层窗口（类名 Main HighGUI class）。
    HWND found = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM lParam) -> BOOL {
        wchar_t cls[64]{};
        if (GetClassNameW(hwnd, cls, 64) > 0 && wcscmp(cls, L"Main HighGUI class") == 0) {
            *reinterpret_cast<HWND*>(lParam) = hwnd;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    if (!found) found = FindWindowA("Main HighGUI class", kWindowName);
    if (!found) found = FindWindowA(nullptr, kWindowName);
    if (found) g_preview_hwnd = found;
    return g_preview_hwnd;
}

void apply_preview_window_chrome(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd)) return;
    SetWindowTextW(hwnd, kWindowTitleW);
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
        using DwmSetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        if (auto fn = reinterpret_cast<DwmSetAttrFn>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
            BOOL dark = TRUE;
            fn(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
        }
        FreeLibrary(dwm);
    }
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void position_preview_window_top_left(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd)) return;
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return;
    const int winW = wr.right - wr.left;
    const int winH = wr.bottom - wr.top;
    if (winW <= 0 || winH <= 0) return;

    // 优先定位到当前进程主窗口所在显示器，避免多屏场景跳到其他屏幕。
    HWND anchor = hwnd;
    if (HWND fg = GetForegroundWindow()) {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid == GetCurrentProcessId() && fg != hwnd)
            anchor = fg;
    }
    HMONITOR mon = MonitorFromWindow(anchor, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    int leftInset = 0;
    int topInset = 0;
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
        using DwmGetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
        if (auto fn = reinterpret_cast<DwmGetAttrFn>(GetProcAddress(dwm, "DwmGetWindowAttribute"))) {
            RECT frame{};
            if (SUCCEEDED(fn(hwnd, 9 /*DWMWA_EXTENDED_FRAME_BOUNDS*/, &frame, sizeof(frame)))) {
                leftInset = std::max<int>(0, frame.left - wr.left);
                topInset = std::max<int>(0, frame.top - wr.top);
            }
        }
        FreeLibrary(dwm);
    }

    constexpr int kMargin = 12;
    const int x = mi.rcWork.left + kMargin - leftInset;
    const int y = mi.rcWork.top + kMargin - topInset;
    SetWindowPos(hwnd, nullptr, x, y, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    g_preview_positioned = true;
}

// Coordinates stay in capture pixels. Rasterize overlays only after scaling
// the background, so enlarging the window does not enlarge rasterized text.
struct PreviewCanvas
{
    cv::Mat image;
    int cols, rows;
    double scale;

    cv::Rect content;

    PreviewCanvas(cv::Size source, cv::Size display, cv::Scalar background)
        : image(display, CV_8UC3, cv::Scalar(0, 0, 0)), cols(source.width), rows(source.height),
          scale(std::min(double(display.width) / cols, double(display.height) / rows))
    {
        const cv::Size fitted(std::max(1, cvRound(cols * scale)), std::max(1, cvRound(rows * scale)));
        content = cv::Rect((display.width - fitted.width) / 2,
                           (display.height - fitted.height) / 2, fitted.width, fitted.height);
        image(content).setTo(background);
    }
    PreviewCanvas(const cv::Mat& source, cv::Size display)
        : PreviewCanvas(source.size(), display, cv::Scalar(0, 0, 0))
    {
        cv::Mat target = image(content);
        if (content.size() == source.size()) source.copyTo(target);
        else cv::resize(source, target, content.size(), 0, 0,
                        content.width < cols ? cv::INTER_AREA : cv::INTER_LINEAR);
    }

    bool empty() const { return image.empty(); }
    int type() const { return image.type(); }
    int length(int v) const { return std::max(1, cvRound(v * scale)); }
    int stroke(int v) const { return v < 0 ? v : length(v); }
    cv::Point point(cv::Point p) const { return {content.x + cvRound(p.x * scale), content.y + cvRound(p.y * scale)}; }
    cv::Rect rect(cv::Rect r) const {
        const auto a = point(r.tl()), b = point(r.br());
        return cv::Rect(a, b);
    }
};

namespace preview_draw {
void rectangle(PreviewCanvas& c, cv::Rect r, cv::Scalar color, int thickness, int type) {
    cv::rectangle(c.image, c.rect(r), color, c.stroke(thickness), type);
}
void line(PreviewCanvas& c, cv::Point a, cv::Point b, cv::Scalar color, int thickness, int type) {
    cv::line(c.image, c.point(a), c.point(b), color, c.stroke(thickness), type);
}
void circle(PreviewCanvas& c, cv::Point p, int radius, cv::Scalar color, int thickness, int type) {
    cv::circle(c.image, c.point(p), c.length(radius), color, c.stroke(thickness), type);
}
void ellipse(PreviewCanvas& c, cv::Point p, cv::Size axes, double angle,
             double start, double end, cv::Scalar color, int thickness, int type) {
    cv::ellipse(c.image, c.point(p), {c.length(axes.width), c.length(axes.height)},
                angle, start, end, color, c.stroke(thickness), type);
}
void drawMarker(PreviewCanvas& c, cv::Point p, cv::Scalar color, int marker,
                int size, int thickness, int type) {
    cv::drawMarker(c.image, c.point(p), color, marker, c.length(size), c.stroke(thickness), type);
}
}

// Live and replay overlays use exactly the rectangle used by target selection.
void draw_fov(PreviewCanvas& canvas, cv::Point center, double half_width,
              double half_height, cv::Scalar color)
{
    const int rx = std::max(1, static_cast<int>(std::lround(half_width)));
    const int ry = std::max(1, static_cast<int>(std::lround(half_height)));
    preview_draw::rectangle(canvas, {center.x - rx, center.y - ry, rx * 2, ry * 2},
                            color, 1, cv::LINE_AA);
}

cv::Size preview_display_size(cv::Size source, bool& initializeSize)
{
    if (initializeSize) {
        cv::resizeWindow(kWindowName, source.width, source.height);
        initializeSize = false;
        return source;
    }
    cv::Rect viewport;
    try { viewport = cv::getWindowImageRect(kWindowName); }
    catch (const cv::Exception&) { return source; }
    if (viewport.width <= 0 || viewport.height <= 0) return source;
    // Win32 HighGUI stretches the entire Mat to the client rectangle. Match
    // that rectangle exactly and letterbox inside the Mat to preserve aspect.
    const double limit = std::min(1.0, 4096.0 / std::max(viewport.width, viewport.height));
    return {std::max(1, cvRound(viewport.width * limit)),
            std::max(1, cvRound(viewport.height * limit))};
}

void show_preview(const PreviewCanvas& canvas)
{
    g_view_source_size = cv::Size(canvas.cols, canvas.rows);
    cv::imshow(kWindowName, canvas.image);
    cv::pollKey();
    if (HWND hwnd = resolve_preview_hwnd()) {
        SetWindowTextW(hwnd, kWindowTitleW);
        if (!g_preview_positioned)
            position_preview_window_top_left(hwnd);
    }
}

cv::Scalar bgr(int b, int g, int r) { return cv::Scalar(b, g, r); }

const char* followStateText(int state)
{
    using F = control::FollowCompensator;
    switch (state) {
    case F::Checking: return "检查";
    case F::Reversed: return "转向";
    case F::Stopped: return "停止";
    case F::Preset: return "预置";
    case F::Remembered: return "就绪";
    case F::Uncertain: return "未知";
    case F::Burst: return "突发";
    case F::ErrorLearning: return "误差学习";
    case F::ErrorHolding: return "误差保持";
    case F::ErrorUnwinding: return "误差衰减";
    case F::ErrorDisabled: return "关闭";
    case F::ErrorReversed: return "误差重置";
    default: return "学习";
    }
}

const char* triggerReasonText(runtime::TriggerOverlayReason reason)
{
    using R = runtime::TriggerOverlayReason;
    switch (reason) {
    case R::Disabled: return "已关闭";
    case R::NoTarget: return "无扳机目标";
    case R::OutsideZone: return "未进入范围";
    case R::Ready: return "就绪";
    case R::ScopeWait: return "等待开镜";
    case R::FirstShotDelay: return "首枪延迟";
    case R::Cooldown: return "射击间隔";
    case R::AutoStopWait: return "急停未就绪";
    case R::SwitchBusy: return "切枪中";
    case R::DriverRejected: return "左键发送失败";
    case R::Pressed: return "已发送左键";
    case R::NoDriver: return "鼠标驱动不可用";
    }
    return "未知";
}

// 使用 Win32 GDI 渲染 UTF-8 中文文本，避免 OpenCV putText 不支持中文导致乱码。
void draw_text_gdi(cv::Mat& img, const std::string& text, cv::Point pt,
                   const cv::Scalar& fg, const cv::Scalar& bg,
                   bool centered, double scale, int basePx = 12,
                   int basePadX = 4, int basePadY = 1)
{
    if (img.empty() || img.type() != CV_8UC3 || text.empty())
        return;
    const std::wstring wtext = utf8_to_wide(text);
    if (wtext.empty())
        return;

    const int fontPx = std::clamp(cvRound(basePx * scale), 11, 36);
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return;

    HFONT font = CreateFontW(
        -fontPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;

    SIZE sz{};
    GetTextExtentPoint32W(dc, wtext.c_str(), static_cast<int>(wtext.size()), &sz);
    const int padX = std::max(2, cvRound(basePadX * scale));
    const int padY = std::max(1, cvRound(basePadY * scale));
    const int boxW = std::max(1, static_cast<int>(sz.cx) + padX * 2);
    const int boxH = std::max(1, static_cast<int>(sz.cy) + padY * 2);

    const int boxX = centered ? (pt.x - boxW / 2) : pt.x;
    const int boxY = centered ? (pt.y - boxH / 2) : (pt.y - boxH + std::max(1, cvRound(2.0 * scale)));

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = boxW;
    bmi.bmiHeader.biHeight = -boxH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && bits) {
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        const uint8_t bgB = static_cast<uint8_t>(std::clamp(cvRound(bg[0]), 0, 255));
        const uint8_t bgG = static_cast<uint8_t>(std::clamp(cvRound(bg[1]), 0, 255));
        const uint8_t bgR = static_cast<uint8_t>(std::clamp(cvRound(bg[2]), 0, 255));
        const uint32_t bgPx = static_cast<uint32_t>(bgB) | (static_cast<uint32_t>(bgG) << 8) |
                              (static_cast<uint32_t>(bgR) << 16);
        std::fill_n(static_cast<uint32_t*>(bits), static_cast<size_t>(boxW) * static_cast<size_t>(boxH), bgPx);

        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(std::clamp(cvRound(fg[2]), 0, 255),
                             std::clamp(cvRound(fg[1]), 0, 255),
                             std::clamp(cvRound(fg[0]), 0, 255)));
        TextOutW(dc, padX, padY, wtext.c_str(), static_cast<int>(wtext.size()));
        GdiFlush();

        const int x0 = std::max(0, boxX);
        const int y0 = std::max(0, boxY);
        const int x1 = std::min(img.cols, boxX + boxW);
        const int y1 = std::min(img.rows, boxY + boxH);
        const auto* srcBase = static_cast<const uint8_t*>(bits);
        for (int y = y0; y < y1; ++y) {
            const uint8_t* srcRow = srcBase + (static_cast<size_t>(y - boxY) * boxW + (x0 - boxX)) * 4;
            uint8_t* dstRow = img.ptr<uint8_t>(y) + static_cast<size_t>(x0) * 3;
            for (int x = x0; x < x1; ++x) {
                dstRow[0] = srcRow[0];
                dstRow[1] = srcRow[1];
                dstRow[2] = srcRow[2];
                srcRow += 4;
                dstRow += 3;
            }
        }
        SelectObject(dc, oldBmp);
        DeleteObject(bmp);
    }

    if (oldFont) SelectObject(dc, oldFont);
    if (font) DeleteObject(font);
    DeleteDC(dc);
}

void draw_text_with_bg(PreviewCanvas& canvas, const std::string& text, cv::Point org,
                       const cv::Scalar& fg, const cv::Scalar& bg)
{
    draw_text_gdi(canvas.image, text, canvas.point(org), fg, bg, false, canvas.scale, 12, 4, 1);
}

void draw_centered_text_with_bg(PreviewCanvas& canvas, const std::string& text,
                                const cv::Scalar& fg, const cv::Scalar& bg)
{
    const cv::Point center(canvas.content.x + canvas.content.width / 2,
                           canvas.content.y + canvas.content.height / 2);
    draw_text_gdi(canvas.image, text, center, fg, bg, true, canvas.scale, 16, 6, 3);
}

bool window_visible()
{
    try {
        return cv::getWindowProperty(kWindowName, cv::WND_PROP_VISIBLE) >= 1.0;
    } catch (...) {
        return false;
    }
}

void destroy_window_safe()
{
    try { cv::destroyWindow(kWindowName); } catch (...) {}
    try { cv::pollKey(); } catch (...) {}
    g_preview_hwnd = nullptr;
    g_preview_positioned = false;
}

struct PreviewConfigSnapshot
{
    bool   show_window = false;
    bool   show_preview_status_text = true;
    int    detection_resolution = 0;
    bool   adaptive_inference_size = false;
    int    crosshair_rect_w = 0;
    int    crosshair_rect_h = 0;
    int    crosshair_offset_y = 0;
    int    crosshair_algorithm = 0;
    std::shared_ptr<const crosshair::ReticleSelection> crosshair_reticles;
    int    crosshair_min_pixel_count = 0;
    int    crosshair_close_radius = 0;
    std::vector<crosshair::CrosshairColorBand> crosshair_colors;
    bool   any_color_enabled = false;
    bool   crosshair_hotkey_enabled = false;
    bool   class_crosshair_hotkey_enabled = false;
    bool   class_crosshair_color_enhance = false;
    int    class_crosshair_id = -1;
    double class_crosshair_offset_x = 0.0;
    double class_crosshair_offset_y = 0.0;
    double class_crosshair_min_conf = 0.0;
    int    class_crosshair_fov_w = 0;
    int    class_crosshair_fov_h = 0;
    double class_crosshair_max_dev_x = 50.0;
    double class_crosshair_max_dev_y = 50.0;
    float  confidence_threshold = 0.25f;
    bool   laser_hotkey_enabled = false;
    bool   laser_color_enabled = false;
    int    laser_rect_w = 0, laser_rect_h = 0;
    int    laser_center_x = 0, laser_center_y = 0;
    int    laser_target_center_x = 0, laser_target_center_y = 0;
    int    laser_target_rect_w = 0, laser_target_rect_h = 0;

    int    fov_base_x = 0;
    int    fov_base_y = 0;
    bool   dynamic_fov_enabled = false;
    bool   hotkey_active = false;
    bool   show_fps = false;
    bool show_deadzone=false,show_percent_deadzone=false;
    float  replay_playback_speed = 0.25f;
};

PreviewConfigSnapshot snapshot_config()
{
    PreviewConfigSnapshot s;
    std::lock_guard<std::recursive_mutex> lk(configMutex);
    s.show_window              = config.show_window;
    s.show_preview_status_text = config.show_preview_status_text;
    s.show_deadzone=config.show_deadzone;s.show_percent_deadzone=config.show_percent_deadzone;
    s.detection_resolution     = config.detection_resolution;
    s.adaptive_inference_size  = config.adaptive_inference_size;
    const int idx_active = runtime::g_active_hotkey_index.load();
    const int idx_edit = runtime::g_crosshair_edit_hotkey_index.load();
    const int idx = (idx_active >= 0 && idx_active < static_cast<int>(config.hotkeys.size()))
        ? idx_active
        : ((idx_edit >= 0 && idx_edit < static_cast<int>(config.hotkeys.size()))
            ? idx_edit
            : (config.hotkeys.empty() ? -1 : 0));
    const auto& colorProfile = crosshairProfileFor(config, idx);
    s.crosshair_rect_w         = colorProfile.crosshair_rect_w;
    s.crosshair_rect_h         = colorProfile.crosshair_rect_h;
    s.crosshair_offset_y       = colorProfile.crosshair_offset_y;
    s.crosshair_algorithm      = colorProfile.crosshair_algorithm;
    s.crosshair_min_pixel_count = colorProfile.crosshair_min_pixel_count;
    s.crosshair_close_radius   = colorProfile.crosshair_close_radius;
    s.crosshair_reticles       = colorProfile.crosshair_reticles;
    s.class_crosshair_id       = colorProfile.crosshair_class_id;
    s.class_crosshair_offset_x = colorProfile.crosshair_class_offset_x;
    s.class_crosshair_offset_y = colorProfile.crosshair_class_offset_y;
    s.class_crosshair_min_conf = colorProfile.crosshair_class_min_conf;
    s.class_crosshair_fov_w    = colorProfile.crosshair_class_fov_w;
    s.class_crosshair_fov_h    = colorProfile.crosshair_class_fov_h;
    s.class_crosshair_color_enhance = colorProfile.crosshair_class_color_enhance;
    s.class_crosshair_max_dev_x = colorProfile.crosshair_max_deviation_x_percent;
    s.class_crosshair_max_dev_y = colorProfile.crosshair_max_deviation_y_percent;
    s.confidence_threshold     = config.confidence_threshold;
    s.laser_rect_w = config.laser_rect_w;
    s.laser_rect_h = config.laser_rect_h;
    s.laser_center_x = config.laser_center_x;
    s.laser_center_y = config.laser_center_y;
    s.laser_target_center_x = config.laser_target_center_x;
    s.laser_target_center_y = config.laser_target_center_y;
    s.laser_target_rect_w = config.laser_target_rect_w;
    s.laser_target_rect_h = config.laser_target_rect_h;
    for (const auto& c : config.laser_colors)
        s.laser_color_enabled = s.laser_color_enabled || c.enabled;
    s.crosshair_colors.reserve(colorProfile.crosshair_colors.size());
    for (const auto& c : colorProfile.crosshair_colors)
    {
        crosshair::CrosshairColorBand b;
        b.name = c.name;
        b.enabled = c.enabled;
        b.exact_hsv = c.exact_hsv;
        b.h_low = c.h_low; b.h_high = c.h_high;
        b.s_min = c.s_min; b.s_max = c.s_max;
        b.v_min = c.v_min; b.v_max = c.v_max;
        s.any_color_enabled = s.any_color_enabled || b.enabled;
        s.crosshair_colors.push_back(std::move(b));
    }

    s.show_fps                     = config.show_fps;
    s.replay_playback_speed        = config.replay_playback_speed;

    s.hotkey_active = (idx_active >= 0);
    if (idx >= 0)
    {
        const auto& hk = config.hotkeys[idx];
        s.fov_base_x = hk.fovX;
        s.fov_base_y = hk.fovY;
        s.dynamic_fov_enabled = hk.dynamic_fov_enabled;
        s.crosshair_hotkey_enabled = hk.crosshair_detect_enabled;
        s.class_crosshair_hotkey_enabled = hk.class_crosshair_enabled;
        s.laser_hotkey_enabled = hk.laser_detect_enabled && !hk.crosshair_detect_enabled && !hk.class_crosshair_enabled;
    }
    return s;
}

void render_overlays(PreviewCanvas& canvas, const PreviewConfigSnapshot& cfg)
{
    if (canvas.empty()) return;

    std::vector<cv::Rect> boxes;
    std::vector<cv::Rect2f> preciseBoxes;
    std::vector<int> classes;
    std::vector<float> confidences;
    int version = 0;
    {
        std::lock_guard<std::mutex> lk(detectionBuffer.mutex);
        boxes = detectionBuffer.boxes;
        preciseBoxes = detectionBuffer.precise_boxes;
        classes = detectionBuffer.classes;
        confidences = detectionBuffer.confidences;
        version = detectionBuffer.version;
    }

    std::optional<runtime::ClassCrosshairCandidate> classCrosshairHit;
    if (cfg.class_crosshair_hotkey_enabled && cfg.class_crosshair_id >= 0)
    {
        std::vector<control::Candidate> crossCandidates;
        for (size_t i = 0; i < boxes.size(); ++i)
        {
            const int cls = (i < classes.size()) ? classes[i] : -1;
            if (cls != cfg.class_crosshair_id) continue;
            const bool hasPrecise = i < preciseBoxes.size() && preciseBoxes[i].width > 0.f && preciseBoxes[i].height > 0.f;
            const cv::Rect2f pr = hasPrecise ? preciseBoxes[i]
                : cv::Rect2f(float(boxes[i].x), float(boxes[i].y), float(boxes[i].width), float(boxes[i].height));
            control::Candidate c;
            c.box = {pr.x, pr.y, pr.width, pr.height};
            c.classId = cls;
            c.confidence = i < confidences.size() ? double(confidences[i]) : 0.0;
            crossCandidates.push_back(c);
        }
        runtime::ClassCrosshairSettings cs;
        cs.classId = cfg.class_crosshair_id;
        cs.offsetX = cfg.class_crosshair_offset_x;
        cs.offsetY = cfg.class_crosshair_offset_y;
        cs.minConfidence = cfg.class_crosshair_min_conf;
        cs.fovWidth = cfg.class_crosshair_fov_w;
        cs.fovHeight = cfg.class_crosshair_fov_h;
        cs.maxDevXPercent = cfg.class_crosshair_max_dev_x;
        cs.maxDevYPercent = cfg.class_crosshair_max_dev_y;
        cs.colorEnhance = cfg.class_crosshair_color_enhance;
        classCrosshairHit = runtime::selectClassCrosshairCandidate(
            crossCandidates, cs, cfg.confidence_threshold, canvas.cols, canvas.rows);
    }

    const cv::Scalar boxColor = bgr(110, 220, 80);
    const cv::Scalar xhairBoxColor = bgr(255, 220, 40);
    const cv::Scalar textFg   = bgr(250, 245, 240);
    const cv::Scalar textBg   = bgr(0, 0, 0);

    for (size_t i = 0; i < boxes.size(); ++i)
    {
        const cv::Rect& r = boxes[i];
        const cv::Rect clipped = r & cv::Rect(0, 0, canvas.cols, canvas.rows);
        if (clipped.area() <= 0) continue;
        const int cls = (i < classes.size()) ? classes[i] : -1;
        const bool isCrossClass = cfg.class_crosshair_hotkey_enabled && cfg.class_crosshair_id >= 0 && cls == cfg.class_crosshair_id;
        preview_draw::rectangle(canvas, clipped, isCrossClass ? xhairBoxColor : boxColor, isCrossClass ? 2 : 1, cv::LINE_AA);

        char label[64];
        if (isCrossClass)
            std::snprintf(label, sizeof(label), "准星 #%d", cls);
        else
            std::snprintf(label, sizeof(label), "#%d", cls);
        draw_text_with_bg(canvas, label,
                          cv::Point(clipped.x, std::max(12, clipped.y)),
                          isCrossClass ? xhairBoxColor : textFg, textBg);
    }

    const runtime::AimOverlayState ov = runtime::readAimOverlay();
    const auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - ov.ts).count();
    const bool fresh = ov.ts.time_since_epoch().count() != 0 &&
                       age_ms >= 0 && age_ms <= runtime::kAimOverlayStaleMs;
    if (cfg.fov_base_x > 0 && cfg.fov_base_y > 0)
    {
        const cv::Point center = cfg.hotkey_active && fresh
            ? cv::Point(static_cast<int>(std::lround(ov.cross_x)), static_cast<int>(std::lround(ov.cross_y)))
            : (cfg.class_crosshair_hotkey_enabled && classCrosshairHit
                ? cv::Point(static_cast<int>(std::lround(classCrosshairHit->adjusted.x)),
                            static_cast<int>(std::lround(classCrosshairHit->adjusted.y)))
                : cv::Point(canvas.cols / 2, canvas.rows / 2));
        const cv::Scalar baseCol = bgr(60, 200, 255);
        draw_fov(canvas, center, cfg.fov_base_x * 0.5, cfg.fov_base_y * 0.5, baseCol);
    }

    // 跟踪器锁定的目标框和最终瞄点；上方绿框是检测器的原始输出。
    {
        if (fresh)
        {
            if (cfg.hotkey_active && ov.fov_radius_x > 0.0 && ov.fov_radius_y > 0.0) {
                draw_fov(canvas,
                    cv::Point(static_cast<int>(std::lround(ov.cross_x)), static_cast<int>(std::lround(ov.cross_y))),
                    ov.fov_radius_x, ov.fov_radius_y, bgr(255, 180, 80));
                if (ov.mask_x || ov.mask_y || ov.unlock_x || ov.unlock_y) {
                    draw_text_with_bg(canvas, std::string("屏蔽输入：") +
                        (ov.mask_x ? "X " : "") + (ov.mask_y ? "Y " : "") + " | 瞄准解锁：" +
                        (ov.unlock_x ? "X " : "") + (ov.unlock_y ? "Y" : ""),
                        cv::Point(6, 108), bgr(80, 180, 255), bgr(0, 0, 0));
                }
            }
            if(ov.engaged&&cfg.hotkey_active){
                const auto& dz=ov.deadzones;
                if(cfg.show_deadzone){
                    const cv::Point center(cvRound(dz.softCenter.x),cvRound(dz.softCenter.y));
                    const int rx=cvRound(dz.softRadius.x),ry=cvRound(dz.softRadius.y);
                    const auto color=bgr(120,210,255);
                    if(rx>0&&ry>0){preview_draw::ellipse(canvas,center,{rx,ry},0,0,360,color,1,cv::LINE_AA);
                        preview_draw::ellipse(canvas,center,{std::max(1,cvRound(rx*.2)),std::max(1,cvRound(ry*.2))},0,0,360,color,1,cv::LINE_AA);}
                    else if(rx>0)for(int sign:{-1,1})preview_draw::line(canvas,{center.x+sign*rx,0},{center.x+sign*rx,canvas.rows-1},color,1,cv::LINE_AA);
                    else if(ry>0)for(int sign:{-1,1})preview_draw::line(canvas,{0,center.y+sign*ry},{canvas.cols-1,center.y+sign*ry},color,1,cv::LINE_AA);
                    if(rx>0||ry>0)draw_text_with_bg(canvas,"像素死区",{center.x+rx+3,center.y},color,bgr(0,0,0));
                }
                if(cfg.show_percent_deadzone&&(dz.percentX||dz.percentY)){
                    const auto& z=dz.percentBounds;const cv::Rect rect(cvRound(z.x),cvRound(z.y),std::max(1,cvRound(z.w)),std::max(1,cvRound(z.h)));
                    const auto clipped=rect&cv::Rect(0,0,canvas.cols,canvas.rows);
                    if(clipped.area()>0){preview_draw::rectangle(canvas,clipped,bgr(180,120,255),1,cv::LINE_AA);
                        draw_text_with_bg(canvas,std::string("比例死区 ")+(dz.percentX?"X":"")+(dz.percentY?"Y":""),{clipped.x,clipped.y+12},bgr(180,120,255),bgr(0,0,0));}
                }
            }
            const auto verdict = static_cast<control::TrackLockState>(ov.verdict);
            cv::Scalar lockCol = bgr(90, 220, 90);
            const char* verdictText = "正常";
            switch (verdict)
            {
            case control::TrackLockState::Existing: lockCol = bgr(90, 220, 90);  verdictText = "跟踪中"; break;
            case control::TrackLockState::New:      lockCol = bgr(80, 190, 255); verdictText = "新目标"; break;
            }

            if (ov.engaged && ov.box.width > 0 && ov.box.height > 0)
            {
                const cv::Rect r(ov.box.x, ov.box.y, ov.box.width, ov.box.height);
                const cv::Rect clipped = r & cv::Rect(0, 0, canvas.cols, canvas.rows);
                if (clipped.area() > 0)
                {
                    // 跟踪框和瞄点。
                    preview_draw::rectangle(canvas, clipped, lockCol, 2, cv::LINE_AA);

                    char label[96];
                    std::snprintf(label, sizeof(label), "锁定 #%d ID=%d %s",
                                  ov.target_class_id, ov.target_id, verdictText);
                    draw_text_with_bg(canvas, label,
                                      cv::Point(clipped.x, std::max(12, clipped.y)),
                                      bgr(250, 245, 240), bgr(0, 0, 0));

                    // 青色十字是原瞄点，橙色圆是实际交给 PID 的预测/补偿瞄点。
                    const cv::Point aim(static_cast<int>(std::lround(ov.anchor_x)),
                                        static_cast<int>(std::lround(ov.anchor_y)));
                    const cv::Point base(static_cast<int>(std::lround(ov.base_anchor_x)),
                                         static_cast<int>(std::lround(ov.base_anchor_y)));
                    const double leadDx = ov.anchor_x - ov.base_anchor_x;
                    const double leadDy = ov.anchor_y - ov.base_anchor_y;
                    if (ov.follow_strength_x > 0.0 || ov.follow_strength_y > 0.0 ||
                        std::hypot(leadDx, leadDy) >= 1.0)
                    {
                        preview_draw::line(canvas, base, aim, bgr(255, 220, 0), 2, cv::LINE_AA);
                        preview_draw::drawMarker(canvas, base, bgr(255, 220, 0),
                                       cv::MARKER_CROSS, 10, 1, cv::LINE_AA);
                        if (cfg.show_preview_status_text && std::hypot(leadDx, leadDy) >= 1.5) {
                            char leadTxt[64];
                            std::snprintf(leadTxt, sizeof(leadTxt), "提前量 %+.1f,%+.1f", leadDx, leadDy);
                            draw_text_with_bg(canvas, leadTxt,
                                cv::Point(aim.x + 8, std::max(12, aim.y - 6)),
                                bgr(255, 220, 0), bgr(0, 0, 0));
                        }
                    }
                    preview_draw::circle(canvas, aim, 4, bgr(0, 140, 255), 2, cv::LINE_AA);
                }
            }

            if (ov.trigger_valid && ov.trigger_half_width > 0.0 && ov.trigger_half_height > 0.0)
            {
                const cv::Scalar zoneCol = ov.trigger_in_zone ? bgr(70, 235, 90) : bgr(255, 80, 220);
                const cv::Rect zone(
                    static_cast<int>(std::lround(ov.trigger_point_x - ov.trigger_half_width)),
                    static_cast<int>(std::lround(ov.trigger_point_y - ov.trigger_half_height)),
                    std::max(1, static_cast<int>(std::lround(2.0 * ov.trigger_half_width))),
                    std::max(1, static_cast<int>(std::lround(2.0 * ov.trigger_half_height))));
                const cv::Rect clipped = zone & cv::Rect(0, 0, canvas.cols, canvas.rows);
                const cv::Point trigPt(static_cast<int>(std::lround(ov.trigger_point_x)),
                                       static_cast<int>(std::lround(ov.trigger_point_y)));
                const cv::Point crossPt(static_cast<int>(std::lround(ov.cross_x)),
                                        static_cast<int>(std::lround(ov.cross_y)));
                if (clipped.area() > 0) {
                    preview_draw::rectangle(canvas, clipped, zoneCol, 2, cv::LINE_AA);
                    preview_draw::drawMarker(canvas, trigPt, zoneCol, cv::MARKER_CROSS, 12, 2, cv::LINE_AA);
                    if (!ov.trigger_in_zone) {
                        preview_draw::line(canvas, crossPt, trigPt, bgr(120, 140, 255), 1, cv::LINE_AA);
                    }
                    char triggerLabel[96];
                    std::snprintf(triggerLabel, sizeof(triggerLabel), "扳机 #%d  %.0fx%.0fpx",
                        ov.trigger_class_id, 2.0 * ov.trigger_half_width,
                        2.0 * ov.trigger_half_height);
                    draw_text_with_bg(canvas, triggerLabel,
                        cv::Point(clipped.x, std::max(12, clipped.y)),
                        zoneCol, bgr(0, 0, 0));
                }
                // This marker is the point used by TriggerTarget::contains().
                preview_draw::drawMarker(canvas, crossPt,
                    ov.trigger_in_zone ? bgr(70, 230, 70) : bgr(60, 80, 255),
                    cv::MARKER_TILTED_CROSS, 14, 2, cv::LINE_AA);
            }

            if (cfg.show_preview_status_text &&
                ov.trigger_reason != runtime::TriggerOverlayReason::Disabled)
            {
                char triggerStatus[192];
                if (ov.trigger_valid) {
                    std::snprintf(triggerStatus, sizeof(triggerStatus),
                        "扳机：%s | %s | dx=%+.1f dy=%+.1f px",
                        ov.trigger_in_zone ? "范围内" : "范围外",
                        triggerReasonText(ov.trigger_reason),
                        ov.trigger_point_x - ov.cross_x,
                        ov.trigger_point_y - ov.cross_y);
                } else {
                    std::snprintf(triggerStatus, sizeof(triggerStatus), "扳机：%s | %s",
                        ov.trigger_in_zone ? "范围内" : "范围外", triggerReasonText(ov.trigger_reason));
                }
                draw_text_with_bg(canvas, triggerStatus, cv::Point(6, canvas.rows - 12),
                    ov.trigger_in_zone ? bgr(70, 230, 70) : bgr(60, 80, 255), bgr(0, 0, 0));
            }

            // 状态行说明锁定身份和未输出原因。
            if (cfg.show_preview_status_text)
            {
                char line[240];
                if (ov.engaged)
                {
                    std::snprintf(line, sizeof(line), "误差速率(px/s) X/Y: %+.1f / %+.1f",
                                  ov.follow_motion_x, ov.follow_motion_y);
                    draw_text_with_bg(canvas, line, cv::Point(6, canvas.rows - 138),
                                      bgr(245, 245, 245), bgr(0, 0, 0));
                    std::snprintf(line, sizeof(line), "跟随状态 X/Y: %s / %s",
                                  followStateText(ov.follow_state_x), followStateText(ov.follow_state_y));
                    draw_text_with_bg(canvas, line, cv::Point(6, canvas.rows - 120),
                                      bgr(100, 255, 180), bgr(0, 0, 0));
                    std::snprintf(line, sizeof(line), "跟随模式：纯误差");
                    draw_text_with_bg(canvas, line, cv::Point(6, canvas.rows - 102),
                                      bgr(100, 255, 180), bgr(0, 0, 0));
                    std::snprintf(line, sizeof(line), "跟随增益 X/Y: %.1f / %.1f",
                                  ov.follow_strength_x, ov.follow_strength_y);
                    draw_text_with_bg(canvas, line, cv::Point(6, canvas.rows - 84),
                                      bgr(245, 245, 245), bgr(0, 0, 0));
                    std::snprintf(line, sizeof(line), "补偿偏移(px) X/Y: %+.1f / %+.1f",
                                  ov.anchor_x - ov.base_anchor_x,
                                  ov.anchor_y - ov.base_anchor_y);
                    draw_text_with_bg(canvas, line, cv::Point(6, canvas.rows - 66),
                                      bgr(0, 180, 255), bgr(0, 0, 0));
                    std::snprintf(line, sizeof(line), "基础误差(px) X/Y: %+.1f / %+.1f",
                                  ov.base_error_x, ov.base_error_y);
                    draw_text_with_bg(canvas, line, cv::Point(6, canvas.rows - 48),
                                      bgr(255, 220, 0), bgr(0, 0, 0));
                    std::snprintf(line, sizeof(line),
                                  "跟踪：%s | ID=%d #%d%s",
                                  verdictText, ov.target_id, ov.target_class_id,
                                  ov.scope_params ? " | 开镜参数" :
                                  ov.secondary_params ? " | 副参数" : " | 默认参数");
                }
                else
                {
                    using Idle = control::ControlOutput::IdleReason;
                    const char* why = "空闲";
                    switch (static_cast<Idle>(ov.idle_reason))
                    {
                    case Idle::NoCandidates:          why = "无候选目标"; break;
                    case Idle::StaleDetection:        why = "检测过期";   break;
                    case Idle::StaleCrosshair:        why = "准星过期";   break;
                    case Idle::BadDt:                 why = "帧间隔异常"; break;
                    case Idle::None:                  why = "空闲";       break;
                    }
                    std::snprintf(line, sizeof(line), "跟踪：未锁定 | %s%s",
                                  why, ov.scope_params ? " | 开镜参数" : "");
                }
                draw_text_with_bg(canvas, line, cv::Point(6, canvas.rows - 30),
                                  bgr(245, 245, 245), bgr(0, 0, 0));
            }
        }
    }

    if (cfg.class_crosshair_hotkey_enabled &&
        (cfg.class_crosshair_fov_w > 0 || cfg.class_crosshair_fov_h > 0))
    {
        const int fw = cfg.class_crosshair_fov_w > 0 ? cfg.class_crosshair_fov_w : canvas.cols;
        const int fh = cfg.class_crosshair_fov_h > 0 ? cfg.class_crosshair_fov_h : canvas.rows;
        const cv::Rect fovRect(canvas.cols / 2 - fw / 2, canvas.rows / 2 - fh / 2, fw, fh);
        const cv::Rect clipped = fovRect & cv::Rect(0, 0, canvas.cols, canvas.rows);
        if (clipped.area() > 0) {
            preview_draw::rectangle(canvas, clipped, bgr(255, 220, 40), 1, cv::LINE_AA);
            draw_text_with_bg(canvas, "准星范围",
                              cv::Point(clipped.x + 2, std::max(14, clipped.y + 14)),
                              bgr(255, 220, 40), bgr(0, 0, 0));
        }
    }
    if ((cfg.crosshair_hotkey_enabled || (cfg.class_crosshair_hotkey_enabled && cfg.class_crosshair_color_enhance)) &&
        cfg.crosshair_rect_w > 0 && cfg.crosshair_rect_h > 0)
    {
        crosshair::CrosshairDetectorSettings settings;
        settings.algorithm = cfg.crosshair_algorithm;
        settings.reticles = cfg.crosshair_reticles;
        settings.rect_w = cfg.crosshair_rect_w;
        settings.rect_h = cfg.crosshair_rect_h;
        settings.offset_y = cfg.crosshair_offset_y;
        const cv::Rect clipped = crosshair::crosshair_search_roi({canvas.cols, canvas.rows}, settings);
        if (clipped.area() > 0)
            preview_draw::rectangle(canvas, clipped, bgr(255, 190, 0), 1, cv::LINE_AA);
    }
    if (cfg.laser_hotkey_enabled) {
        const cv::Rect roi(cfg.laser_center_x - cfg.laser_rect_w / 2,
                           cfg.laser_center_y - cfg.laser_rect_h / 2,
                           cfg.laser_rect_w, cfg.laser_rect_h);
        const cv::Rect target(cfg.laser_target_center_x - cfg.laser_target_rect_w / 2,
                              cfg.laser_target_center_y - cfg.laser_target_rect_h / 2,
                              cfg.laser_target_rect_w, cfg.laser_target_rect_h);
        const cv::Rect bounds(0, 0, canvas.cols, canvas.rows);
        if ((roi & bounds).area() > 0)
            preview_draw::rectangle(canvas, roi & bounds, bgr(0, 150, 255), 1, cv::LINE_AA);
        if ((target & bounds).area() > 0)
            preview_draw::rectangle(canvas, target & bounds, bgr(255, 100, 230), 1, cv::LINE_AA);
        // 检测到的激光线：枪口→激光点，外加可见端点和激光点两个标记。
        // 以前这里只有两个矩形框，看不出它到底认到了哪条线。
        const auto laserSnap = crosshair_runtime::read();
        const auto laserAgeMs = laserSnap.ts.time_since_epoch().count() == 0 ? -1LL
            : std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - laserSnap.ts).count();
        if (laserSnap.laser_valid && laserSnap.active_hotkey >= 0 &&
            laserAgeMs >= 0 && laserAgeMs <= crosshair_runtime::kFreshnessMs) {
            const auto toPoint = [](const cv::Point2f& p) {
                return cv::Point(static_cast<int>(std::lround(p.x)),
                                 static_cast<int>(std::lround(p.y)));
            };
            preview_draw::line(canvas, toPoint(laserSnap.laser_muzzle),
                               toPoint(laserSnap.laser_tip), bgr(90, 255, 120), 1, cv::LINE_AA);
            preview_draw::circle(canvas, toPoint(laserSnap.laser_visible_tip), 2,
                                 bgr(90, 255, 120), -1, cv::LINE_AA);
            preview_draw::circle(canvas, toPoint(laserSnap.laser_tip), 3,
                                 bgr(60, 220, 90), 1, cv::LINE_AA);
        }
    }

    {
        const auto snap = crosshair_runtime::read();
        const auto ref  = crosshair_runtime::read_static_ref();
        const auto ref_age_ms = ref.valid
            ? std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - ref.ts).count()
            : -1;
        const bool ref_fresh = ref_age_ms >= 0 && ref_age_ms <= 250;
        const long long age_ms = snap.valid
            ? std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - snap.ts).count()
            : -1;

        if (cfg.show_preview_status_text)
        {
            char ref_text[48];
            if (ref_fresh)
                std::snprintf(ref_text, sizeof(ref_text), "参考 (%d,%d)",
                              static_cast<int>(std::lround(ref.x)),
                              static_cast<int>(std::lround(ref.y)));
            else
                std::snprintf(ref_text, sizeof(ref_text), "参考 -");

            char line[200];
            if (cfg.class_crosshair_hotkey_enabled)
            {
                const char* tag = cfg.class_crosshair_color_enhance ? "类别准星+找色" : "类别准星";
                if (cfg.class_crosshair_id < 0)
                {
                    std::snprintf(line, sizeof(line), "%s：关闭（未选择类别）", tag);
                }
                else if (cfg.hotkey_active && fresh)
                {
                    const char* state = ov.crosshair_source == 3 ? "融合"
                        : ov.crosshair_source == 4 ? "找色辅助"
                        : ov.crosshair_source == 1 ? "命中"
                        : ov.crosshair_source == 2 ? "保持" : "未命中（中心）";
                    std::snprintf(line, sizeof(line),
                                  "%s #%d：%s (%d,%d) 偏移(%+.1f,%+.1f)",
                                  tag, cfg.class_crosshair_id, state,
                                  static_cast<int>(std::lround(ov.cross_x)),
                                  static_cast<int>(std::lround(ov.cross_y)),
                                  cfg.class_crosshair_offset_x,
                                  cfg.class_crosshair_offset_y);
                }
                else if (classCrosshairHit)
                {
                    std::snprintf(line, sizeof(line),
                                  "%s #%d：命中 (%d,%d) 置信=%.2f 偏移(%+.1f,%+.1f)",
                                  tag, cfg.class_crosshair_id,
                                  static_cast<int>(std::lround(classCrosshairHit->adjusted.x)),
                                  static_cast<int>(std::lround(classCrosshairHit->adjusted.y)),
                                  classCrosshairHit->confidence,
                                  cfg.class_crosshair_offset_x,
                                  cfg.class_crosshair_offset_y);
                }
                else
                {
                    std::snprintf(line, sizeof(line), "%s #%d：未命中 | 偏移(%+.1f,%+.1f)",
                                  tag, cfg.class_crosshair_id,
                                  cfg.class_crosshair_offset_x,
                                  cfg.class_crosshair_offset_y);
                }
            }
            else
            {
                const bool using_laser = cfg.laser_hotkey_enabled;
                const char* mode = using_laser ? "镭射" : "准星";
                const bool palette_enabled = using_laser ? cfg.laser_color_enabled : cfg.any_color_enabled;
                if (!palette_enabled || (!cfg.crosshair_hotkey_enabled && !using_laser))
                {
                    std::snprintf(line, sizeof(line), "%s：关闭（热键/色板未开启）", mode);
                }
                else if (snap.valid)
                {
                    std::snprintf(line, sizeof(line),
                                  "%s：命中 (%d,%d) 延迟=%lldms%s | %s", mode,
                                  static_cast<int>(std::lround(snap.x)),
                                  static_cast<int>(std::lround(snap.y)),
                                  age_ms,
                                  (age_ms > crosshair_runtime::kFreshnessMs) ? " 过期" : "",
                                  ref_text);
                }
                else
                {
                    std::snprintf(line, sizeof(line), "%s：未命中 | %s", mode, ref_text);
                }
            }

            draw_text_with_bg(canvas, line, cv::Point(6, canvas.rows - 6),
                              bgr(245, 245, 245), bgr(0, 0, 0));
        }

        const cv::Scalar col = bgr(53, 225, 255); // Pineapple yellow (#FFE135).
        if (cfg.class_crosshair_hotkey_enabled)
        {
            // Show raw box center -> adjusted crosshair offset vector when offset is non-zero.
            if (classCrosshairHit)
            {
                const cv::Point rawPt(static_cast<int>(std::lround(classCrosshairHit->rawCenter.x)),
                                      static_cast<int>(std::lround(classCrosshairHit->rawCenter.y)));
                const cv::Point adjPt(static_cast<int>(std::lround(classCrosshairHit->adjusted.x)),
                                      static_cast<int>(std::lround(classCrosshairHit->adjusted.y)));
                if (std::hypot(classCrosshairHit->adjusted.x - classCrosshairHit->rawCenter.x,
                               classCrosshairHit->adjusted.y - classCrosshairHit->rawCenter.y) >= 0.5)
                {
                    preview_draw::circle(canvas, rawPt, 3, bgr(255, 220, 40), 1, cv::LINE_AA);
                    preview_draw::line(canvas, rawPt, adjPt, bgr(255, 220, 40), 1, cv::LINE_AA);
                }
            }
            // Show auxiliary color dot when color enhancement is enabled and hitting.
            if (cfg.class_crosshair_color_enhance && snap.valid)
            {
                const cv::Point cp(static_cast<int>(std::lround(snap.x)),
                                   static_cast<int>(std::lround(snap.y)));
                preview_draw::circle(canvas, cp, 4, bgr(120, 255, 160), 1, cv::LINE_AA);
            }
            const bool hasResolved = (cfg.hotkey_active && fresh && ov.crosshair_source != 0) || classCrosshairHit.has_value();
            if (hasResolved)
            {
                const cv::Point p = (cfg.hotkey_active && fresh && ov.crosshair_source != 0)
                    ? cv::Point(static_cast<int>(std::lround(ov.cross_x)), static_cast<int>(std::lround(ov.cross_y)))
                    : cv::Point(static_cast<int>(std::lround(classCrosshairHit->adjusted.x)),
                                static_cast<int>(std::lround(classCrosshairHit->adjusted.y)));
                preview_draw::drawMarker(canvas, p, bgr(0, 0, 0), cv::MARKER_CROSS, 16, 3, cv::LINE_AA);
                preview_draw::drawMarker(canvas, p, col, cv::MARKER_CROSS, 16, 1, cv::LINE_AA);
                preview_draw::circle(canvas, p, 3, col, -1, cv::LINE_AA);
            }
        }
        else if (snap.valid)
        {
            const cv::Point p(static_cast<int>(std::lround(snap.x)),
                              static_cast<int>(std::lround(snap.y)));
            preview_draw::drawMarker(canvas, p, bgr(0, 0, 0), cv::MARKER_CROSS, 12, 3, cv::LINE_AA);
            preview_draw::drawMarker(canvas, p, col, cv::MARKER_CROSS, 12, 1, cv::LINE_AA);
        }

        if (ref_fresh)
        {
            const cv::Point r(static_cast<int>(std::lround(ref.x)),
                              static_cast<int>(std::lround(ref.y)));
            preview_draw::rectangle(canvas, cv::Rect(r.x - 7, r.y - 7, 15, 15),
                          bgr(255, 120, 240), 1, cv::LINE_AA);
        }

        preview_draw::drawMarker(canvas, cv::Point(canvas.cols / 2, canvas.rows / 2),
                       bgr(0, 200, 255), cv::MARKER_TILTED_CROSS, 10, 1, cv::LINE_AA);
    }

    if (!cfg.show_fps)
        return;
    const auto timing = runtime::latency::snapshot();
    const float infer_ms = static_cast<float>(timing.engine_inference_ms);

    static int    s_last_version  = -1;
    static int    s_frames_seen   = 0;
    static auto   s_window_start  = std::chrono::steady_clock::now();
    static float  s_inference_fps = 0.0f;
    const auto now = std::chrono::steady_clock::now();
    if (version != s_last_version)
    {
        if (s_last_version >= 0)
            s_frames_seen += std::max(0, version - s_last_version);
        s_last_version = version;
    }
    const double elapsed_s =
        std::chrono::duration<double>(now - s_window_start).count();
    if (elapsed_s >= 0.5)
    {
        s_inference_fps = static_cast<float>(s_frames_seen / elapsed_s);
        s_frames_seen = 0;
        s_window_start = now;
    }

    float displayed_fps = s_inference_fps;
    if (displayed_fps <= 0.01f && infer_ms > 0.01f)
        displayed_fps = 1000.0f / infer_ms;

    char buf[96];
    std::snprintf(buf, sizeof(buf), "推理 %.1f FPS | 延迟 %.1f ms",
                  displayed_fps, infer_ms);
    draw_text_with_bg(canvas, buf, cv::Point(6, 16), bgr(245, 245, 245), bgr(0, 0, 0));

    int y = 34;
    const std::string latencyBlock = runtime::latency::formatLines(true);
    size_t pos = 0;
    while (pos < latencyBlock.size())
    {
        size_t end = latencyBlock.find('\n', pos);
        if (end == std::string::npos) end = latencyBlock.size();
        const std::string line = latencyBlock.substr(pos, end - pos);
        if (!line.empty()) {
            draw_text_with_bg(canvas, line, cv::Point(6, y),
                              bgr(120, 255, 160), bgr(0, 0, 0));
            y += 18;
        }
        pos = end + 1;
    }
}

void on_mouse(int event, int x, int y, int  , void*  )
{
    const int pickToken = crosshair::ArmedToken();
    if (pickToken != g_pick_active_token) {
        g_pick_active_token = pickToken;
        g_pick_locked = false;
        g_pick_cursor_inside = false;
        g_pick_magnifier_grid = {};
        g_pick_magnifier_cell = 0;
    }
    if (event == cv::EVENT_LBUTTONDBLCLK && !crosshair::IsColorPickArmed() &&
        g_view_source_size.width > 0 && g_view_source_size.height > 0) {
        cv::resizeWindow(kWindowName, g_view_source_size.width, g_view_source_size.height);
        return;
    }
    if (event == cv::EVENT_RBUTTONDOWN && crosshair::IsColorPickArmed()) {
        crosshair::CancelColorPick();
        return;
    }
    int sourceX = -1;
    int sourceY = -1;
    bool overMagnifier = false;
    {
        std::lock_guard<std::mutex> lk(g_clean_mutex);
        if (g_clean_frame.empty() || g_display_content.width <= 0 || g_display_content.height <= 0) {
            g_pick_cursor_inside = false;
            return;
        }
        overMagnifier = crosshair::IsColorPickArmed() &&
            g_pick_magnifier_cell > 0 &&
            g_pick_magnifier_grid.contains(cv::Point(x, y));
        if (overMagnifier) {
            const int cellX = (x - g_pick_magnifier_grid.x) / g_pick_magnifier_cell;
            const int cellY = (y - g_pick_magnifier_grid.y) / g_pick_magnifier_cell;
            sourceX = std::clamp(g_pick_magnifier_origin_x + cellX, 0, g_clean_frame.cols - 1);
            sourceY = std::clamp(g_pick_magnifier_origin_y + cellY, 0, g_clean_frame.rows - 1);
        } else {
            sourceX = cvFloor(double(x - g_display_content.x) * g_clean_frame.cols / g_display_content.width);
            sourceY = cvFloor(double(y - g_display_content.y) * g_clean_frame.rows / g_display_content.height);
        }
        if (sourceX < 0 || sourceY < 0 ||
            sourceX >= g_clean_frame.cols || sourceY >= g_clean_frame.rows) {
            g_pick_cursor_inside = false;
            return;
        }
    }
    if (event == cv::EVENT_MOUSEMOVE)
    {
        if (!overMagnifier && !g_pick_locked) {
            g_pick_cursor_x = sourceX;
            g_pick_cursor_y = sourceY;
        }
        if (overMagnifier || !g_pick_locked) {
            g_pick_selected_x = sourceX;
            g_pick_selected_y = sourceY;
        }
        g_pick_cursor_inside = true;
        return;
    }

    if (!crosshair::IsColorPickArmed())
        return;

    if (event == cv::EVENT_RBUTTONDOWN)
    {
        crosshair::CancelColorPick();
        return;
    }

    if (event == cv::EVENT_LBUTTONDOWN)
    {
        if (!overMagnifier) {
            g_pick_cursor_x = sourceX;
            g_pick_cursor_y = sourceY;
            g_pick_selected_x = sourceX;
            g_pick_selected_y = sourceY;
            g_pick_cursor_inside = true;
            g_pick_locked = true;
            return;
        }
        if (!g_pick_locked) return;
        g_pick_selected_x = sourceX;
        g_pick_selected_y = sourceY;
        cv::Mat clean;
        {
            std::lock_guard<std::mutex> lk(g_clean_mutex);
            if (!g_clean_frame.empty()) g_clean_frame.copyTo(clean);
        }
        int h = 0, s = 0, v = 0;
        if (crosshair::SampleRegionHSV(clean, sourceX, sourceY, 0, h, s, v))
            crosshair::SubmitPickedColor(h, s, v);
    }
}

void draw_pick_overlay(PreviewCanvas& canvas)
{
    if (canvas.empty() || canvas.type() != CV_8UC3) return;
    if (!crosshair::IsColorPickArmed()) {
        std::lock_guard<std::mutex> lk(g_clean_mutex);
        g_pick_active_token = 0;
        g_pick_locked = false;
        g_pick_magnifier_grid = {};
        g_pick_magnifier_cell = 0;
        return;
    }

    if (g_pick_active_token != crosshair::ArmedToken()) {
        g_pick_active_token = crosshair::ArmedToken();
        g_pick_locked = false;
        g_pick_cursor_inside = false;
        g_pick_magnifier_grid = {};
        g_pick_magnifier_cell = 0;
    }

    draw_text_with_bg(canvas, "取色：左键点击画面锁定，右键取消",
                      cv::Point(6, canvas.rows - 8), bgr(245, 245, 245), bgr(0, 0, 0));

    if (!g_pick_cursor_inside) {
        std::lock_guard<std::mutex> lk(g_clean_mutex);
        g_pick_magnifier_grid = {};
        g_pick_magnifier_cell = 0;
        return;
    }

    const int cx = g_pick_cursor_x;
    const int cy = g_pick_cursor_y;
    preview_draw::rectangle(canvas, cv::Rect(cx, cy, 1, 1), bgr(0, 220, 255), 1, cv::LINE_8);

    constexpr int kPixels = 11;
    constexpr int kHalf = kPixels / 2;
    const int cell = std::clamp((std::min(canvas.image.cols, canvas.image.rows) - 48) / kPixels, 6, 16);
    const int gridSize = cell * kPixels;
    const cv::Rect grid(canvas.image.cols - gridSize - 8, 24, gridSize, gridSize);
    if (grid.x < 2 || grid.y + grid.height + 20 >= canvas.image.rows) return;

    cv::Mat pixels(kPixels, kPixels, CV_8UC3);
    {
        std::lock_guard<std::mutex> lk(g_clean_mutex);
        if (g_clean_frame.empty() || cx < 0 || cy < 0 ||
            cx >= g_clean_frame.cols || cy >= g_clean_frame.rows) return;
        for (int py = 0; py < kPixels; ++py) {
            const int sy = std::clamp(cy + py - kHalf, 0, g_clean_frame.rows - 1);
            for (int px = 0; px < kPixels; ++px) {
                const int sx = std::clamp(cx + px - kHalf, 0, g_clean_frame.cols - 1);
                pixels.at<cv::Vec3b>(py, px) = g_clean_frame.at<cv::Vec3b>(sy, sx);
            }
        }
        g_pick_magnifier_grid = grid;
        g_pick_magnifier_cell = cell;
        g_pick_magnifier_origin_x = cx - kHalf;
        g_pick_magnifier_origin_y = cy - kHalf;
    }

    cv::Mat gridView = canvas.image(grid);
    cv::resize(pixels, gridView, grid.size(), 0, 0, cv::INTER_NEAREST);
    for (int i = 1; i < kPixels; ++i) {
        cv::line(canvas.image, {grid.x + i * cell, grid.y},
                 {grid.x + i * cell, grid.y + gridSize}, bgr(75, 75, 75), 1);
        cv::line(canvas.image, {grid.x, grid.y + i * cell},
                 {grid.x + gridSize, grid.y + i * cell}, bgr(75, 75, 75), 1);
    }
    cv::rectangle(canvas.image, grid, bgr(255, 255, 255), 2);
    const int selectedX = g_pick_selected_x - (cx - kHalf);
    const int selectedY = g_pick_selected_y - (cy - kHalf);
    if (selectedX >= 0 && selectedX < kPixels && selectedY >= 0 && selectedY < kPixels) {
        const cv::Rect selected(grid.x + selectedX * cell, grid.y + selectedY * cell, cell, cell);
        cv::rectangle(canvas.image, selected, bgr(0, 220, 255), 2);
    }
    draw_text_gdi(canvas.image, "11×11 像素取色", {grid.x, grid.y - 5},
                  bgr(245, 245, 245), bgr(0, 0, 0), false, 1.0, 12, 4, 1);
    draw_text_gdi(canvas.image, g_pick_locked ? "点击方格采样颜色" : "点击画面锁定放大镜",
                  {grid.x, grid.y + gridSize + 15},
                  bgr(245, 245, 245), bgr(0, 0, 0), false, 1.0, 12, 4, 1);
}

void draw_color_lab_preview(PreviewCanvas& canvas)
{
    const auto bands = crosshair::ColorLabPreviewBands();
    if (bands.empty() || canvas.empty() || canvas.type() != CV_8UC3) return;
    cv::Mat background = canvas.image(canvas.content);
    cv::Mat hsv, combined = cv::Mat::zeros(background.size(), CV_8UC1);
    cv::cvtColor(background, hsv, cv::COLOR_BGR2HSV);
    for (const auto& band : bands) {
        cv::Mat match;
        cv::inRange(hsv, cv::Scalar(band.h_low, band.s_min, band.v_min),
                    cv::Scalar(band.h_high, band.s_max, band.v_max), match);
        cv::bitwise_or(combined, match, combined);
    }
    cv::Mat highlighted = background.clone();
    highlighted.setTo(bgr(45, 220, 70), combined);
    cv::addWeighted(background, 0.55, highlighted, 0.45, 0, background);
    draw_text_with_bg(canvas, "颜色调试：绿色为命中像素", {6, canvas.rows - 28},
                      bgr(120, 255, 140), bgr(0, 0, 0));
}

void render_replay_frame(PreviewCanvas& canvas,
                         const std::vector<runtime::ReplayFrame>& frames,
                         size_t frame_index,
                         float playback_speed,
                         cv::Size base_fov,
                         bool show_status_text)
{
    if (canvas.empty() || frames.empty()) return;
    frame_index = std::min(frame_index, frames.size() - 1);
    const auto& frame = frames[frame_index];
    if (frame.fov_radius_x > 0.0 && frame.fov_radius_y > 0.0) {
        draw_fov(canvas,
            cv::Point(static_cast<int>(std::lround(frame.cross_x)), static_cast<int>(std::lround(frame.cross_y))),
            frame.fov_radius_x, frame.fov_radius_y, bgr(255, 180, 80));
    }
    if (frame.mask_x || frame.mask_y || frame.unlock_x || frame.unlock_y) {
        draw_text_with_bg(canvas, std::string("屏蔽输入：") +
            (frame.mask_x ? "X " : "") + (frame.mask_y ? "Y " : "") + " | 瞄准解锁：" +
            (frame.unlock_x ? "X " : "") + (frame.unlock_y ? "Y" : ""),
            cv::Point(6, 108), bgr(80, 180, 255), bgr(0, 0, 0));
    }

    // Draw raw detections first so the selected track remains visible on top.
    for (int pass = 0; pass < 2; ++pass)
    for (size_t i = 0; i < frame.boxes.size(); ++i)
    {
        const int track_id = i < frame.track_ids.size() ? frame.track_ids[i] : -1;
        const bool locked = track_id >= 0 && track_id == frame.locked_track_id;
        if (locked != (pass == 1)) continue;
        const cv::Rect clipped = frame.boxes[i] & cv::Rect(0, 0, canvas.cols, canvas.rows);
        if (clipped.area() <= 0) continue;
        const cv::Scalar color = locked ? bgr(70, 90, 255) : bgr(110, 220, 80);
        preview_draw::rectangle(canvas, clipped, color, locked ? 3 : 1, cv::LINE_AA);
        const int cls = i < frame.class_ids.size() ? frame.class_ids[i] : -1;
        char label[64];
        std::snprintf(label, sizeof(label), locked ? "锁定 #%d" : "#%d", cls);
        draw_text_with_bg(canvas, label, cv::Point(clipped.x, std::max(12, clipped.y)),
                          bgr(250, 245, 240), bgr(0, 0, 0));
    }

    const size_t first = frame_index > 90 ? frame_index - 90 : 0;
    for (size_t i = first + 1; i <= frame_index; ++i)
    {
        if (frames[i].locked_track_id < 0 ||
            frames[i].locked_track_id != frames[i - 1].locked_track_id)
            continue;
        preview_draw::line(canvas,
                 cv::Point(static_cast<int>(std::lround(frames[i - 1].pivot_x)),
                           static_cast<int>(std::lround(frames[i - 1].pivot_y))),
                 cv::Point(static_cast<int>(std::lround(frames[i].pivot_x)),
                           static_cast<int>(std::lround(frames[i].pivot_y))),
                 bgr(0, 140, 255), 2, cv::LINE_AA);
    }
    const cv::Point cross(static_cast<int>(std::lround(frame.cross_x)),
                          static_cast<int>(std::lround(frame.cross_y)));
    preview_draw::drawMarker(canvas, cross, bgr(255, 255, 255), cv::MARKER_CROSS,
                   12, 1, cv::LINE_AA);
    if (frame.locked_track_id >= 0)
    {
        const cv::Point p(static_cast<int>(std::lround(frame.pivot_x)),
                          static_cast<int>(std::lround(frame.pivot_y)));
        preview_draw::line(canvas, cross, p, bgr(100, 130, 180), 1, cv::LINE_AA);
        const cv::Point base(static_cast<int>(std::lround(frame.base_anchor_x)),
                             static_cast<int>(std::lround(frame.base_anchor_y)));
        if (frame.follow_strength_x > 0.0 || frame.follow_strength_y > 0.0)
        {
            preview_draw::line(canvas, base, p, bgr(255, 220, 0), 1, cv::LINE_AA);
            preview_draw::drawMarker(canvas, base, bgr(255, 220, 0),
                           cv::MARKER_CROSS, 10, 1, cv::LINE_AA);
        }
        preview_draw::circle(canvas, p, 5, bgr(0, 0, 0), 3, cv::LINE_AA);
        preview_draw::circle(canvas, p, 5, bgr(0, 140, 255), 2, cv::LINE_AA);
    }

    char banner[128];
    std::snprintf(banner, sizeof(banner), "回放 %.2fx | %zu / %zu",
                  playback_speed, frame_index + 1, frames.size());
    draw_text_with_bg(canvas, banner, cv::Point(6, 18),
                      bgr(245, 245, 245), bgr(0, 0, 0));
    char diagnostics[160];
    std::snprintf(diagnostics, sizeof(diagnostics), "PID 误差 %+.1f/%+.1f  输出 %d/%d",
                  frame.error_x, frame.error_y, frame.requested_dx, frame.requested_dy);
    draw_text_with_bg(canvas, diagnostics, cv::Point(6, 36),
                      bgr(245, 245, 245), bgr(0, 0, 0));
    std::snprintf(diagnostics, sizeof(diagnostics), "已发(上帧) %d/%d  ID %d",
                  frame.mouse_dx, frame.mouse_dy, frame.locked_track_id);
    draw_text_with_bg(canvas, diagnostics, cv::Point(6, 54),
                      bgr(245, 245, 245), bgr(0, 0, 0));
    std::snprintf(diagnostics, sizeof(diagnostics), "D 原始 %+.2f/%+.2f",
                  frame.derivative_raw_x, frame.derivative_raw_y);
    draw_text_with_bg(canvas, diagnostics, cv::Point(6, 72),
                      bgr(245, 245, 245), bgr(0, 0, 0));
    std::snprintf(diagnostics, sizeof(diagnostics), "参数：%s%s",
                  frame.scope_params ? "开镜" : frame.secondary_params ? "副参数" : "默认",
                  frame.locked_track_id < 0 ? " | 无目标" : "");
    draw_text_with_bg(canvas, diagnostics, cv::Point(6, 90),
                      bgr(245, 245, 245), bgr(0, 0, 0));
    if (show_status_text && frame.locked_track_id >= 0)
    {
        // All values come from this recorded frame, never the live overlay or
        // current settings (which may have changed since recording).
        const bool errorOnly = frame.follow_state_x >= control::FollowCompensator::ErrorLearning;
        std::snprintf(diagnostics, sizeof(diagnostics), errorOnly
                      ? "误差速率(px/s) X/Y: %+.1f / %+.1f"
                      : "估计运动 X/Y: %+.1f / %+.1f",
                      frame.follow_motion_x, frame.follow_motion_y);
        draw_text_with_bg(canvas, diagnostics, cv::Point(6, canvas.rows - 138),
                          bgr(245, 245, 245), bgr(0, 0, 0));
        std::snprintf(diagnostics, sizeof(diagnostics), "跟随状态 X/Y: %s / %s",
                      followStateText(frame.follow_state_x), followStateText(frame.follow_state_y));
        draw_text_with_bg(canvas, diagnostics, cv::Point(6, canvas.rows - 120),
                          bgr(100, 255, 180), bgr(0, 0, 0));
        std::snprintf(diagnostics, sizeof(diagnostics), errorOnly
                      ? "跟随模式：纯误差" : "预置(px) X/Y: %+.1f / %+.1f",
                      frame.follow_preset_x, frame.follow_preset_y);
        draw_text_with_bg(canvas, diagnostics, cv::Point(6, canvas.rows - 102),
                          bgr(100, 255, 180), bgr(0, 0, 0));
        std::snprintf(diagnostics, sizeof(diagnostics), "跟随增益 X/Y: %.1f / %.1f",
                      frame.follow_strength_x, frame.follow_strength_y);
        draw_text_with_bg(canvas, diagnostics, cv::Point(6, canvas.rows - 84),
                          bgr(245, 245, 245), bgr(0, 0, 0));
        std::snprintf(diagnostics, sizeof(diagnostics), "补偿偏移(px) X/Y: %+.1f / %+.1f",
                      frame.pivot_x - frame.base_anchor_x,
                      frame.pivot_y - frame.base_anchor_y);
        draw_text_with_bg(canvas, diagnostics, cv::Point(6, canvas.rows - 66),
                          bgr(0, 180, 255), bgr(0, 0, 0));
        std::snprintf(diagnostics, sizeof(diagnostics), "基础误差(px) X/Y: %+.1f / %+.1f",
                      frame.base_anchor_x - frame.cross_x,
                      frame.base_anchor_y - frame.cross_y);
        draw_text_with_bg(canvas, diagnostics, cv::Point(6, canvas.rows - 48),
                          bgr(255, 220, 0), bgr(0, 0, 0));
    }
}

void preview_loop()
{
    bool window_open = false;
    bool initializeSize = true;
    bool replay_was_active = false;
    unsigned int replay_request_seen = 0;
    std::vector<runtime::ReplayFrame> replay_frames;
    size_t replay_index = 0;
    auto replay_next_tick = std::chrono::steady_clock::now();

    while (g_run.load())
    {
        const PreviewConfigSnapshot cfg = snapshot_config();

        if (!cfg.show_window)
        {
            if (window_open)
            {
                destroy_window_safe();
                window_open = false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }

        if (window_open && !window_visible())
        {
            // 用户手动关闭了预览窗口（点击窗口关闭按钮），同步关闭预览开关，避免重新弹出。
            destroy_window_safe();
            window_open = false;
            {
                std::lock_guard<std::recursive_mutex> lk(configMutex);
                config.show_window = false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }

        if (!window_open)
        {
            destroy_window_safe();
            try {
                cv::namedWindow(kWindowName, cv::WINDOW_NORMAL | cv::WINDOW_KEEPRATIO);
                cv::setWindowProperty(kWindowName, cv::WND_PROP_TOPMOST, 0);
                cv::setMouseCallback(kWindowName, on_mouse, nullptr);
                g_pick_cursor_inside = false;
                initializeSize = true;
                g_preview_hwnd = nullptr;
                g_preview_positioned = false;
                if (HWND hwnd = resolve_preview_hwnd())
                    apply_preview_window_chrome(hwnd);
                window_open = true;
            } catch (...) {
                window_open = false;
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                continue;
            }
        }

        bool replay_active = g_replay_playback_active.load();
        const unsigned int replay_request = g_replay_playback_request.load();
        if (replay_active && (!replay_was_active || replay_request != replay_request_seen))
        {
            replay_request_seen = replay_request;
            replay_frames = runtime::ReplayBuffer::instance().snapshot();
            replay_index = 0;
            g_replay_playback_frame.store(0);
            g_replay_playback_total.store(static_cast<int>(replay_frames.size()));
            if (replay_frames.empty())
            {
                replay_active = false;
                g_replay_playback_active.store(false);
            }
            else
            {
                const auto now = std::chrono::steady_clock::now();
                replay_next_tick = now + std::chrono::milliseconds(250);
                if (replay_frames.size() > 1)
                {
                    const float speed = std::clamp(cfg.replay_playback_speed, 0.05f, 2.0f);
                    const auto delta = std::chrono::duration_cast<std::chrono::microseconds>(
                        replay_frames[1].ts - replay_frames[0].ts);
                    replay_next_tick = now + std::chrono::microseconds(
                        std::clamp<long long>(static_cast<long long>(delta.count() / speed),
                                              1000, 500000));
                }
            }
        }
        replay_was_active = replay_active;
        if (!replay_active && !replay_frames.empty())
        {
            replay_frames.clear();
            g_replay_playback_total.store(0);
        }

        if (replay_active && !replay_frames.empty())
        {
            const float speed = std::clamp(cfg.replay_playback_speed, 0.05f, 2.0f);
            const auto now = std::chrono::steady_clock::now();
            while (replay_index + 1 < replay_frames.size() && now >= replay_next_tick)
            {
                ++replay_index;
                if (replay_index + 1 < replay_frames.size())
                {
                    const auto delta = std::chrono::duration_cast<std::chrono::microseconds>(
                        replay_frames[replay_index + 1].ts - replay_frames[replay_index].ts);
                    replay_next_tick += std::chrono::microseconds(
                        std::clamp<long long>(static_cast<long long>(delta.count() / speed),
                                              1000, 500000));
                }
                else
                    replay_next_tick = now + std::chrono::milliseconds(250);
            }
            g_replay_playback_frame.store(static_cast<int>(replay_index));

            const int dr = std::max(64, replay_frames[replay_index].resolution);
            const int dh = replay_frames[replay_index].height > 0 ? replay_frames[replay_index].height : dr;
            const cv::Size source(dr, dh);
            PreviewCanvas replayCanvas(source, preview_display_size(source, initializeSize), cv::Scalar(18, 20, 24));
            {
                std::lock_guard<std::mutex> lk(g_clean_mutex);
                g_clean_frame.release();
                g_display_content = {};
                g_pick_cursor_inside = false;
            }
            render_replay_frame(replayCanvas, replay_frames, replay_index, speed,
                                cv::Size(cfg.fov_base_x, cfg.fov_base_y),
                                cfg.show_preview_status_text);
            show_preview(replayCanvas);

            if (replay_index + 1 >= replay_frames.size() && now >= replay_next_tick)
            {
                g_replay_playback_active.store(false);
                replay_was_active = false;
                replay_frames.clear();
                g_replay_playback_total.store(0);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }

        const auto loopStart = std::chrono::steady_clock::now();
        cv::Mat frameCopy;
        uint64_t seenVersion = 0;
        {
            std::lock_guard<std::mutex> lk(frameMutex);
            seenVersion = latestFrameVersion.load(std::memory_order_acquire);
            if (!latestFrame.empty()) latestFrame.copyTo(frameCopy);
        }

        if (frameCopy.empty())
        {
            const int dr = std::max(64, cfg.detection_resolution);
            const cv::Size source(dr, runtime::detectionSize(dr,cfg.adaptive_inference_size).height);
            PreviewCanvas placeholder(source, preview_display_size(source, initializeSize), cv::Scalar(20, 20, 20));
            {
                std::lock_guard<std::mutex> lk(g_clean_mutex);
                g_clean_frame.release();
                g_display_content = {};
            }
            draw_centered_text_with_bg(placeholder, "等待采集画面...",
                                       bgr(220, 220, 220), bgr(20, 20, 20));
            show_preview(placeholder);
        }
        else
        {
            PreviewCanvas canvas(frameCopy, preview_display_size(frameCopy.size(), initializeSize));
            {
                std::lock_guard<std::mutex> lk(g_clean_mutex);
                g_clean_frame = frameCopy;
                g_display_content = canvas.content;
            }
            draw_color_lab_preview(canvas);
            render_overlays(canvas, cfg);
            draw_pick_overlay(canvas);
            show_preview(canvas);
        }

        const auto nextCadence = loopStart + std::chrono::milliseconds(8);
        const auto now = std::chrono::steady_clock::now();
        if (now < nextCadence)
            std::this_thread::sleep_until(nextCadence);
        if (!g_run.load()) break;
        {
            std::unique_lock<std::mutex> lk(frameMutex);
            frameCV.wait_for(lk, std::chrono::milliseconds(16), [&] {
                return !g_run.load() || g_replay_playback_active.load()
                    || latestFrameVersion.load(std::memory_order_acquire) != seenVersion;
            });
        }
    }

    if (window_open)
        destroy_window_safe();
}
}

void PreviewWindow_Start()
{
    if (g_run.exchange(true))
        return;
    g_thread = std::thread(preview_loop);
}

void PreviewWindow_Stop()
{
    if (!g_run.exchange(false))
        return;
    frameCV.notify_all();
    if (g_thread.joinable())
        g_thread.join();
}
