#include "runtime/log_policy.h"
#include "mouse/janus_endpoint.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#include <winsock2.h>
#include <Windows.h>
#endif

#include "runtime/ballistic_playback.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "config.h"
#include "runtime/aimpoint_recoil.h"
#include "control/anchor.h"
#include "capture/image_format.h"
#include "macro/macro_config.h"
#define SI_NO_CONVERSION
#include "modules/SimpleIni.h"

namespace
{

std::string to_bool_str(bool v)
{
    return v ? "true" : "false";
}

std::string bucket_to_str(ClassBucket b)
{
    switch (b)
    {
    case ClassBucket::Filter: return "filter";
    case ClassBucket::Aim:    return "aim";
    case ClassBucket::Delete:
    default:                  return "delete";
    }
}

ClassBucket bucket_from_str(const std::string& s, ClassBucket fallback = ClassBucket::Delete)
{
    if (s == "filter" || s == "1") return ClassBucket::Filter;
    if (s == "aim"    || s == "2") return ClassBucket::Aim;
    if (s == "delete" || s == "0") return ClassBucket::Delete;
    return fallback;
}

void apply_default_hotkey(HotkeyProfile& hk)
{
    hk.name = "Aim";
    hk.group = u8"默认";
    hk.keys = { "RightMouseButton" };
    hk.aim_classes.clear();
}

std::string serialize_aim_classes(const std::vector<HotkeyAimClass>& classes)
{
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);
    for (size_t i = 0; i < classes.size(); ++i)
    {
        if (i) oss << ';';
        oss << classes[i].class_id
            << ':' << classes[i].y_offset
            << ':' << classes[i].y_offset_max
            << ':' << classes[i].min_conf
            << ':' << classes[i].x_offset
            << ':' << classes[i].x_offset_max
            << ':' << classes[i].offset_mode
            << ':' << classes[i].pixel_x_min << ':' << classes[i].pixel_x_max
            << ':' << classes[i].pixel_y_min << ':' << classes[i].pixel_y_max;
    }
    return oss.str();
}

std::vector<HotkeyAimClass> parse_aim_classes(const std::string& raw)
{
    std::vector<HotkeyAimClass> out;
    std::stringstream ss(raw);
    std::string tok;
    while (std::getline(ss, tok, ';'))
    {
        auto p1 = tok.find(':');
        if (p1 == std::string::npos) continue;
        try
        {
            HotkeyAimClass c;
            c.class_id = std::stoi(tok.substr(0, p1));
            std::vector<float> values;
            std::stringstream value_stream(tok.substr(p1 + 1));
            std::string value;
            while (std::getline(value_stream, value, ':'))
                values.push_back(std::stof(value));
            if (values.empty()) continue;

            c.y_offset = values[0];
            if (values.size() >= 3)
            {
                c.y_offset_max = values[1];
                c.min_conf = values[2];
                if (values.size() >= 5)
                {
                    c.x_offset = values[3];
                    c.x_offset_max = values[4];
                    if(values.size()>=10){
                        c.offset_mode=values[5]==1?1:0;
                        c.pixel_x_min=control::cleanAimPixelOffset(values[6]);c.pixel_x_max=control::cleanAimPixelOffset(values[7]);
                        c.pixel_y_min=control::cleanAimPixelOffset(values[8]);c.pixel_y_max=control::cleanAimPixelOffset(values[9]);
                    }
                }
            }
            else
            {
                c.y_offset_max = c.y_offset;
                c.min_conf = (values.size() == 2) ? values[1] : 0.0f;
            }
            c.y_offset = std::clamp(c.y_offset, -1.0f, 3.0f);
            c.y_offset_max = std::clamp(c.y_offset_max, -1.0f, 3.0f);
            if (c.y_offset > c.y_offset_max)
                std::swap(c.y_offset, c.y_offset_max);
            c.x_offset = std::clamp(c.x_offset, 0.0f, 1.0f);
            c.x_offset_max = std::clamp(c.x_offset_max, 0.0f, 1.0f);
            if (c.x_offset > c.x_offset_max)
                std::swap(c.x_offset, c.x_offset_max);
            c.min_conf = std::clamp(c.min_conf, 0.0f, 1.0f);
            out.push_back(c);
        }
        catch (...) {   }
    }
    return out;
}

std::string serialize_trigger_classes(const std::vector<TriggerAimClass>& classes)
{
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);
    for (size_t i = 0; i < classes.size(); ++i) {
        if (i) oss << ';';
        const auto& c = classes[i];
        oss << c.class_id << ':' << c.x_offset << ':' << c.y_offset
            << ':' << c.range_x_percent << ':' << c.range_y_percent;
    }
    return oss.str();
}

std::vector<TriggerAimClass> parse_trigger_classes(const std::string& raw)
{
    std::vector<TriggerAimClass> out;
    std::stringstream ss(raw);
    std::string token;
    while (std::getline(ss, token, ';')) {
        std::stringstream fields(token);
        std::string value;
        TriggerAimClass c;
        try {
            if (!std::getline(fields, value, ':')) continue;
            c.class_id = std::stoi(value);
            if (!std::getline(fields, value, ':')) continue;
            c.x_offset = std::stof(value);
            if (!std::getline(fields, value, ':')) continue;
            c.y_offset = std::stof(value);
            if (!std::getline(fields, value, ':')) continue;
            c.range_x_percent = std::stoi(value);
            if (!std::getline(fields, value, ':')) continue;
            c.range_y_percent = std::stoi(value);
            if (c.class_id < 0 || !std::isfinite(c.x_offset) || !std::isfinite(c.y_offset) ||
                std::any_of(out.begin(), out.end(), [&](const auto& existing) {
                    return existing.class_id == c.class_id;
                })) continue;
            c.x_offset = std::clamp(c.x_offset, 0.0f, 1.0f);
            c.y_offset = std::clamp(c.y_offset, 0.0f, 1.0f);
            c.range_x_percent = std::clamp(c.range_x_percent, 10, 1000);
            c.range_y_percent = std::clamp(c.range_y_percent, 10, 1000);
            out.push_back(c);
        } catch (...) {}
    }
    return out;
}

std::vector<control::Vec2> parse_recoil_curve(const std::string& raw)
{
    std::istringstream stream(raw);
    std::vector<control::Vec2> points;
    control::Vec2 p;
    while (points.size() < AimpointRecoilProfile::MaxPoints && stream >> p.x >> p.y) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || std::abs(p.x) > 1 || std::abs(p.y) > 1)
            return {};
        points.push_back(p);
    }
    if (points.size() < 2) points.clear();
    return points;
}

std::string serialize_recoil_curve(const std::vector<control::Vec2>& points)
{
    std::ostringstream stream;
    stream << std::fixed << std::setprecision(4);
    for (size_t i = 0; i < points.size(); ++i) {
        if (i) stream << ' ';
        stream << points[i].x << ' ' << points[i].y;
    }
    return stream.str();
}

// ── 自定义手绘曲线采样点 ─────────────────────────────────────────────────
// 格式: 逗号分隔的定点整数, 每个值 = round(y * 10000)，y ∈ [-1, 1]。
// ★ 为什么用定点整数而不是浮点文本:
//   32768 个点, 写成 "-0.1234" 是 8 字符/点 ≈ 256KB, 写成整数 "1234" 是 5 字符
//   ≈ 160KB, 且没有小数点解析开销。精度 1e-4 对"手绘路径"完全够 ——
//   曲线的 Y 是【横向偏移比例】, 1e-4 远小于一个像素在框上的比例。
// 存到 ini 时使用有起止标记的 SimpleIni 多行值。
std::string serialize_custom_samples(const std::vector<float>& samples)
{
    std::string out;
    out.reserve(samples.size() * 5);
    char buf[16];
    for (size_t i = 0; i < samples.size(); ++i)
    {
        if (i) out.push_back(',');
        const int v = static_cast<int>(std::lround(
            std::clamp(static_cast<double>(samples[i]), -1.0, 1.0) * 10000.0));
        std::snprintf(buf, sizeof(buf), "%d", v);
        out += buf;
    }
    return out;
}

std::vector<float> parse_custom_samples(const std::string& raw)
{
    std::vector<float> out;
    // ★ 预留: 手绘曲线的规范长度就是 kCustomSamples, 但这里不强制 ——
    //   读到的点数由文件决定, aim_path.h 会按 size() 插值。
    out.reserve(4096);
    size_t i = 0;
    const size_t n = raw.size();
    while (i < n)
    {
        // 跳过空白与分隔符 (SimpleIni 的多行值里可能有换行/空格)
        while (i < n && (raw[i] == ',' || raw[i] == ' ' || raw[i] == '\t' ||
                         raw[i] == '\r' || raw[i] == '\n'))
            ++i;
        if (i >= n) break;
        bool neg = false;
        if (raw[i] == '-') { neg = true; ++i; }
        else if (raw[i] == '+') { ++i; }
        long v = 0;
        bool any = false;
        while (i < n && raw[i] >= '0' && raw[i] <= '9')
        {
            v = v * 10 + (raw[i] - '0');
            if (v > 1000000) v = 1000000;   // 防溢出: 超范围的值反正会被夹到 ±1
            ++i;
            any = true;
        }
        if (!any) { ++i; continue; }        // 非法字符, 跳过
        double d = static_cast<double>(v) / 10000.0;
        if (neg) d = -d;
        out.push_back(static_cast<float>(std::clamp(d, -1.0, 1.0)));
    }
    return out;
}

// Older versions wrapped this one INI value using indentation alone. SimpleIni
// reads only the first line. Recover numeric continuation lines when they are
// still present; subsequent saves write a proper delimited multiline value.
std::unordered_map<std::string, std::string> legacy_custom_curves(
    const std::filesystem::path& path)
{
    std::unordered_map<std::string, std::string> curves;
    std::ifstream file(path);
    std::string line, section;
    bool collecting = false;
    const auto trim = [](const std::string& text) {
        const auto first = text.find_first_not_of(" \t\r\n");
        return first == std::string::npos ? std::string{} :
            text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    };
    const auto numeric = [](const std::string& text) {
        return !text.empty() && text.find_first_not_of("0123456789,+- \t\r") == std::string::npos;
    };
    while (std::getline(file, line)) {
        const std::string text = trim(line);
        if (text.size() >= 2 && text.front() == '[' && text.back() == ']') {
            section = trim(text.substr(1, text.size() - 2));
            collecting = false;
            continue;
        }
        const auto equals = text.find('=');
        if (equals != std::string::npos &&
            trim(text.substr(0, equals)) == "aim_path_custom_samples") {
            const std::string value = trim(text.substr(equals + 1));
            collecting = numeric(value);
            if (collecting) curves[section] = value;
            else curves.erase(section);
        } else if (collecting && !line.empty() &&
                   (line.front() == ' ' || line.front() == '\t') && numeric(text)) {
            curves[section] += "," + text;
        } else collecting = false;
    }
    return curves;
}

}

std::vector<std::string> Config::splitString(const std::string& str, char delimiter) const
{
    std::vector<std::string> tokens;
    std::stringstream ss(str);
    std::string item;
    while (std::getline(ss, item, delimiter))
    {
        while (!item.empty() && (item.front() == ' ' || item.front() == '\t'))
            item.erase(item.begin());
        while (!item.empty() && (item.back() == ' ' || item.back() == '\t'))
            item.pop_back();
        tokens.push_back(item);
    }
    return tokens;
}

std::string Config::joinStrings(const std::vector<std::string>& vec, const std::string& delimiter) const
{
    std::ostringstream oss;
    for (size_t i = 0; i < vec.size(); ++i)
    {
        if (i != 0) oss << delimiter;
        oss << vec[i];
    }
    return oss.str();
}

void Config::writeDefaultsInPlace()
{
    world = {};
    aimpoint_recoil_profiles.clear();
    ballistic_builtin_edits.clear();
    aimpoint_recoil_curve.clear();
    aimpoint_recoil_active_profile = 0;
    auto_capture_aim_only = false;auto_capture_format = "jpg";auto_capture_quality = 92;
    auto_capture_date_subdir = true;
    auto_flash_press_ms = 40;
    auto_flash_cooldown_ms = 250;
    auto_flash_confirmation_ms = 0;

    capture_device = "";
    capture_source = "device";
    capture_device_api = "mf";
    capture_stream_url.clear();
    capture_ndi_source.clear();
    capture_l2_device.clear();
    capture_dxgi_output.clear();
    capture_wgc_target.clear();
    capture_format = "";
    capture_width = 0;
    capture_height = 0;
    capture_fps = 0;
    capture_gpu_decode = true;
    capture_nv12_direct = true;
    crosshair_inference_overlap = true;
    detection_resolution = 320;
    adaptive_inference_size = false;
    circle_mask = false;

    backend = "TRT";
    ai_model = "sunxds_0.5.6.engine";
    confidence_threshold = 0.10f;
    nms_threshold = 0.50f;
    max_detections = kFixedMaxDetections;
    small_target_enabled = false;
    small_target_area_frac = 0.012f;
    small_target_confidence = 0.06f;
    fixed_input_size = false;
    engine_precision = "fp16";
    int8_calib_dir = "calib";
    int8_calib_images = 200;

    use_cuda_graph = true;
    // 自旋等待 GPU 事件会把 CPU 空转掉。实测 (spin_vs_block_bench, i5-4590 4 核,
    // 5ms 等待): 自旋 98% CPU/墙钟 -> 240fps 下约 1.2 个核; 阻塞 2% -> 0.03 个核。
    // 代价仅墙钟 +0.1ms/次。本机解码已占约 2 个核, 这 1.2 个核更值钱, 故默认关闭。
    use_spin_wait_sync = false;
    spin_wait_timeout_ms = 50;
    use_process_boost = false;
    use_mmcss = false;
    mmcss_task_name = "Games";
    gpuMemoryReserveMB = 2048;
    enableGpuExclusiveMode = true;

    cpuCoreReserveCount = 0;
    systemMemoryReserveMB = 0;

    screenshot_button = splitString("None");
    screenshot_delay = 500;

    class_filters.clear();

    hotkeys.clear();
    HotkeyProfile hk;
    apply_default_hotkey(hk);
    hotkeys.push_back(std::move(hk));
    active_hotkey_group = u8"\xe9\xbb\x98\xe8\xae\xa4";

    macro_enabled = false;
    macro_programs_enabled = false;
    lua_enabled=false;lua_stop_key="F12";lua_script.clear();lua_scripts.clear();lua_active_script.clear();
    macro_stop_key = "F12";
    macro_programs.clear();
    macro_script_path.clear();
    macro_primary_button_events = false;
}

bool Config::loadConfig(const std::string& filename)
{
    std::string target = filename.empty() ? "config.ini" : filename;
    std::error_code absEc;
    std::filesystem::path absPath = std::filesystem::absolute(std::filesystem::u8path(target), absEc);
    config_path = absEc ? target : absPath.u8string();

    if (!std::filesystem::exists(std::filesystem::u8path(target)))
    {
        std::cerr << "[Config] Config file does not exist, creating default config: " << target << std::endl;
        writeDefaultsInPlace();
        saveConfig(target);
        return true;
    }

    CSimpleIniA ini;
    ini.SetMultiLine(true);
    SI_Error rc = ini.LoadFile(std::filesystem::u8path(target).wstring().c_str());
    if (rc < 0)
    {
        std::cerr << "[Config] Error parsing INI file: " << target << std::endl;
        return false;
    }
    const auto legacyCurves = legacy_custom_curves(std::filesystem::u8path(target));

    auto get_string = [&](const char* section, const char* key, const std::string& defval) {
        const char* val = ini.GetValue(section, key, defval.c_str());
        return val ? std::string(val) : defval;
    };
    auto get_bool = [&](const char* section, const char* key, bool defval) {
        return ini.GetBoolValue(section, key, defval);
    };
    auto get_long = [&](const char* section, const char* key, long defval) {
        return static_cast<int>(ini.GetLongValue(section, key, defval));
    };
    auto get_double = [&](const char* section, const char* key, double defval) {
        return ini.GetDoubleValue(section, key, defval);
    };
    auto get_follow_strength = [&](const char* section, const char* key) {
        const double value = get_double(section, key, 0.0);
        return std::isfinite(value) ? static_cast<float>(std::clamp(value, 0.0, 50.0)) : 0.0f;
    };

    auto get_deadzone_percent = [&](const char* section, const char* key, const char* legacyKey) {
        const double value = get_double(section, key, get_double(section, legacyKey, 0.0));
        return std::isfinite(value) ? static_cast<float>(std::clamp(value, 0.0, 100.0)) : 0.0f;
    };

    auto get_motion_gain = [&](const char* section, const char* key, float fallback) {
        const double value = get_double(section, key, fallback);
        return std::isfinite(value) && value >= 0.02 && value <= 20.0
            ? static_cast<float>(value) : 0.91f;
    };
    auto get_motion_delay = [&](const char* section, const char* key, float fallback) {
        const double value = get_double(section, key, fallback);
        return std::isfinite(value) && value >= 0.0
            ? static_cast<float>(std::clamp(value, 0.0, 200.0)) : -1.0f;
    };

    capture_device = get_string("", "capture_device", "");
    capture_source = get_string("", "capture_source", "device");
    // Migrate the retired transport without reading its old credentials.
    if (capture_source == "secure") capture_source = "ndi";
    if (capture_source != "device" && capture_source != "udp" && capture_source != "tcp" &&
        capture_source != "ndi" && capture_source != "l2" &&
        capture_source != "dxgi" && capture_source != "wgc" && capture_source != "win32")
        capture_source = "device";
    capture_device_api = get_string("", "capture_device_api", "mf");
    if (capture_device_api != "mf" && capture_device_api != "dshow" && capture_device_api != "hws")
        capture_device_api = "mf";
    capture_stream_url = get_string("", "capture_stream_url", "");
    capture_ndi_source = get_string("", "capture_ndi_source", "");
    capture_l2_device = get_string("", "capture_l2_device", "");
    capture_dxgi_output = get_string("", "capture_dxgi_output", "");
    capture_wgc_target = get_string("", "capture_wgc_target", "");
    capture_format = get_string("", "capture_format", "");
    capture_width  = static_cast<int>(get_long("", "capture_width", 0));
    capture_height = static_cast<int>(get_long("", "capture_height", 0));
    capture_fps    = static_cast<int>(get_long("", "capture_fps", 0));
    if (capture_width  < 0) capture_width  = 0;
    if (capture_height < 0) capture_height = 0;
    if (capture_fps    < 0) capture_fps    = 0;
    capture_gpu_decode = get_bool("", "capture_gpu_decode", true);
    capture_nv12_direct = get_bool("", "capture_nv12_direct", true);
    crosshair_inference_overlap = get_bool("", "crosshair_inference_overlap", true);
    detection_resolution = std::clamp(static_cast<int>(get_long("", "detection_resolution", 320)), 32, 2048);
    adaptive_inference_size = get_bool("", "adaptive_inference_size", false);

    // Keep full rectangular capture/preview; old saved circle_mask values no
    // longer force black corners into the shared CPU/GPU image.
    circle_mask = false;

    input_method = get_string("", "input_method", "MAKCU");
    if (input_method != "MAKCU" && input_method != "MAKCUNEW" && input_method != "KMBOXNET" &&
        input_method != "FERRUM" && input_method != "DHZBOX_MINI" && input_method != "WINDOWS" &&
        input_method != "CAT" && input_method != "CPBOX" && input_method != "PNA" && input_method != "JANUS" &&
        input_method != "OLIVERBOX")
        input_method = "MAKCU";
    const auto finiteSetting = [&](const char* key, double fallback, double low, double high) {
        const double value = get_double("", key, fallback);
        return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
    };
    makcu_baudrate = get_long("", "makcu_baudrate", 115200);
    makcu_port = get_string("", "makcu_port", "COM0");
    makcu_new_baudrate = std::clamp(
        static_cast<int>(get_long("", "makcu_new_baudrate", 6000000)),
        1200, 6000000);
    makcu_new_port = get_string("", "makcu_new_port", "COM0");
    // 第二台(键盘): 默认空 = 未配置, 键盘动作回落到第一台。
    makcu_new_baudrate_kbd = std::clamp(
        static_cast<int>(get_long("", "makcu_new_baudrate_kbd", 6000000)),
        1200, 6000000);
    makcu_new_port_kbd = get_string("", "makcu_new_port_kbd", "");
    kmbox_net_ip = get_string("", "kmbox_net_ip", "192.168.2.88");
    kmbox_net_port = get_string("", "kmbox_net_port", "6234");
    ferrum_port = get_string("", "ferrum_port", "");
    ferrum_baudrate = std::clamp(static_cast<int>(get_long("", "ferrum_baudrate", 3000000)), 115200, 6000000);
    janus_ip = get_string("", "janus_ip", "192.168.7.2");
    janus_transport = mouse_driver::janusTransport(get_string("", "janus_transport", ""),
                                                 get_string("", "janus_ip", ""));
    janus_ip_port = std::clamp(static_cast<int>(get_long("", "janus_ip_port", 17890)), 1, 65535);
    janus_port = get_string("", "janus_port", "");
    janus_baudrate = std::clamp(static_cast<int>(get_long("", "janus_baudrate", 6000000)), 115200, 10000000);
    // Janus 板子侧参数：全部夹到固件接受的范围（固件自己也会夹，但界面上不该出现非法值）
    janus_pass_mode           = std::clamp(static_cast<int>(get_long("", "janus_pass_mode", 0)), 0, 3);
    // ★ 只允许 0/1：非法值一律当性能模式（夹取放在这里，界面与运行期都只看到合法值）
    janus_mode                = std::clamp(static_cast<int>(get_long("", "janus_mode", 0)), 0, 2);
    janus_gamepad_config = get_string("", "janus_gamepad_config", "");
    janus_mode_hotkey = get_long("", "janus_mode_hotkey", 0);if(janus_mode_hotkey<4 || janus_mode_hotkey>0xec)janus_mode_hotkey=0;
    janus_pause_aim_when_swapped = get_bool("", "janus_pause_aim_when_swapped", false);
    janus_rate                = std::clamp(static_cast<int>(get_long("", "janus_rate", 3)), 0, 3);
    janus_smooth              = std::clamp(static_cast<int>(get_long("", "janus_smooth", 0)), 0, 1);
    janus_smooth_steps        = std::clamp(static_cast<int>(get_long("", "janus_smooth_steps", 4)), 1, 16);
    janus_smooth_maxstep      = std::clamp(static_cast<int>(get_long("", "janus_smooth_maxstep", 8)), 1, 255);
    janus_identity_clone      = std::clamp(static_cast<int>(get_long("", "janus_identity_clone", 1)), 0, 1);
    janus_inject_timeout_ms   = std::clamp(static_cast<int>(get_long("", "janus_inject_timeout_ms", 500)), 0, 10000);
    janus_kbd_hold_ms         = std::clamp(static_cast<int>(get_long("", "janus_kbd_hold_ms", 2000)), 0, 60000);
    janus_apply_on_connect    = std::clamp(static_cast<int>(get_long("", "janus_apply_on_connect", 0)), 0, 1);
    janus_auto_reconnect = get_bool("", "janus_auto_reconnect", true);
    secondary_box.enabled = get_bool("", "secondary.enabled", false);
    secondary_box.method = get_string("", "secondary.method", "JANUS");
    secondary_box.port = get_string("", "secondary.port", "");
    secondary_box.baud = static_cast<int>(get_long("", "secondary.baud", 6000000));
    secondary_box.ip = get_string("", "secondary.ip", "192.168.2.88");
    secondary_box.udp_port = std::clamp(static_cast<int>(get_long("", "secondary.udp_port", 8888)),1,65535);
    secondary_box.uuid = get_string("", "secondary.uuid", "12345");
    secondary_box.monitor_port = std::clamp(static_cast<int>(get_long("", "secondary.monitor_port", 1234)),1,65535);
    secondary_box.key = static_cast<int>(get_long("", "secondary.key", 88));
    secondary_box.janus_ip = get_string("", "secondary.janus_ip", "192.168.7.2");
    secondary_box.janus_transport = mouse_driver::janusTransport(get_string("", "secondary.janus_transport", ""),
                                                 get_string("", "secondary.janus_ip", ""));
    secondary_box.janus_ip_port = std::clamp(static_cast<int>(get_long("", "secondary.janus_ip_port", 17890)), 1, 65535);
    secondary_box.janus_port = get_string("", "secondary.janus_port", "");
    secondary_box.janus_baudrate = std::clamp(static_cast<int>(get_long("", "secondary.janus_baudrate", 6000000)), 115200, 10000000);
    // Janus 板子侧参数：全部夹到固件接受的范围（固件自己也会夹，但界面上不该出现非法值）
    secondary_box.janus_pass_mode           = std::clamp(static_cast<int>(get_long("", "secondary.janus_pass_mode", 0)), 0, 3);
    // ★ 只允许 0/1：非法值一律当性能模式（夹取放在这里，界面与运行期都只看到合法值）
    secondary_box.janus_mode                = std::clamp(static_cast<int>(get_long("", "secondary.janus_mode", 0)), 0, 2);
    secondary_box.janus_gamepad_config = get_string("", "secondary.janus_gamepad_config", "");
    secondary_box.janus_mode_hotkey = get_long("", "secondary.janus_mode_hotkey", 0);if(secondary_box.janus_mode_hotkey<4 || secondary_box.janus_mode_hotkey>0xec)secondary_box.janus_mode_hotkey=0;
    secondary_box.janus_pause_aim_when_swapped = get_bool("", "secondary.janus_pause_aim_when_swapped", false);
    secondary_box.janus_rate                = std::clamp(static_cast<int>(get_long("", "secondary.janus_rate", 3)), 0, 3);
    secondary_box.janus_smooth              = std::clamp(static_cast<int>(get_long("", "secondary.janus_smooth", 0)), 0, 1);
    secondary_box.janus_smooth_steps        = std::clamp(static_cast<int>(get_long("", "secondary.janus_smooth_steps", 4)), 1, 16);
    secondary_box.janus_smooth_maxstep      = std::clamp(static_cast<int>(get_long("", "secondary.janus_smooth_maxstep", 8)), 1, 255);
    secondary_box.janus_identity_clone      = std::clamp(static_cast<int>(get_long("", "secondary.janus_identity_clone", 1)), 0, 1);
    secondary_box.janus_inject_timeout_ms   = std::clamp(static_cast<int>(get_long("", "secondary.janus_inject_timeout_ms", 500)), 0, 10000);
    secondary_box.janus_kbd_hold_ms         = std::clamp(static_cast<int>(get_long("", "secondary.janus_kbd_hold_ms", 2000)), 0, 60000);
    secondary_box.janus_apply_on_connect    = std::clamp(static_cast<int>(get_long("", "secondary.janus_apply_on_connect", 0)), 0, 1);

    cpbox_port = get_string("", "cpbox_port", "");
    pna_port = get_string("", "pna_port", "");
    // 官方只公开这六档; 不在档位里的值设备会回 ERR baud_unsupported, 所以这里就
    // 收敛到最近的合法值, 免得连上之后每条命令都失败。手改 ini 也不会留个坏值。
    {
        const int rates[] = { 115200, 500000, 1000000, 2000000, 4000000, 8000000 };
        const int requested = static_cast<int>(get_long("", "pna_baudrate", 115200));
        int best = rates[0];
        int bestDistance = requested > best ? requested - best : best - requested;
        for (int rate : rates)
        {
            const int distance = requested > rate ? requested - rate : rate - requested;
            if (distance < bestDistance) { best = rate; bestDistance = distance; }
        }
        pna_baudrate = best;
    }
    cat_ip = get_string("", "cat_ip", "192.168.7.1");
    cat_port = std::clamp(static_cast<int>(get_long("", "cat_port", 8888)), 1, 65535);
    cat_uuid = get_string("", "cat_uuid", "");
    cat_monitor_port = std::clamp(static_cast<int>(get_long("", "cat_monitor_port", 1234)), 1, 65535);
    dhzbox_ip = get_string("", "dhzbox_ip", "192.168.2.88");
    dhzbox_port = std::clamp(static_cast<int>(get_long("", "dhzbox_port", 8888)), 1, 65535);
    dhzbox_key = std::clamp(static_cast<int>(get_long("", "dhzbox_key", 88)), 0, 255);
    kmbox_net_uuid = get_string("", "kmbox_net_uuid", "");
    backend = "TRT";
    ai_model = get_string("", "ai_model", "sunxds_0.5.6.engine");
    confidence_threshold = static_cast<float>(get_double("", "confidence_threshold", 0.15));
    nms_threshold = static_cast<float>(get_double("", "nms_threshold", 0.50));
    max_detections = kFixedMaxDetections;
    small_target_enabled = get_bool("", "small_target_enabled", false);
    small_target_area_frac = static_cast<float>(get_double("", "small_target_area_frac", 0.012));
    small_target_confidence = static_cast<float>(get_double("", "small_target_confidence", 0.06));
    fixed_input_size = get_bool("", "fixed_input_size", false);
    engine_precision = get_string("", "engine_precision", "fp16");
    // 非法值不静默"替换成别的模式": 直接回落到 fp16, 并让上层能看出这是回落。
    if (engine_precision != "fp16" && engine_precision != "int8")
        engine_precision = "fp16";
    int8_calib_dir = get_string("", "int8_calib_dir", "calib");
    int8_calib_images = static_cast<int>(
        std::clamp<long>(get_long("", "int8_calib_images", 200), 1L, 2000L));

    use_cuda_graph = get_bool("", "use_cuda_graph", true);
    use_spin_wait_sync = get_bool("", "use_spin_wait_sync", false);
    spin_wait_timeout_ms = static_cast<int>(std::clamp<long>(get_long("", "spin_wait_timeout_ms", 50), 1L, 1000L));
    use_process_boost = get_bool("", "use_process_boost", false);
    use_mmcss = get_bool("", "use_mmcss", false);
    mmcss_task_name = get_string("", "mmcss_task_name", "Games");
    gpuMemoryReserveMB = get_long("", "gpuMemoryReserveMB", 2048);
    enableGpuExclusiveMode = get_bool("", "enableGpuExclusiveMode", true);

    cpuCoreReserveCount = get_long("", "cpuCoreReserveCount", 0);
    systemMemoryReserveMB = get_long("", "systemMemoryReserveMB", 0);

    show_window = get_bool("", "show_window", true);
    show_preview_status_text = get_bool("", "show_preview_status_text", true);
    show_deadzone=get_bool("","show_deadzone",false);show_percent_deadzone=get_bool("","show_percent_deadzone",false);
    show_fps = get_bool("", "show_fps", false);
    screenshot_button = splitString(get_string("", "screenshot_button", "None"));
    screenshot_delay = get_long("", "screenshot_delay", 500);
    verbose = get_bool("", "verbose", false);

    replay_record_enabled  = get_bool("", "replay_record_enabled", false);
    replay_seconds         = std::clamp(get_long("", "replay_seconds", 10), 1, 60);
    const float storedReplaySpeed = static_cast<float>(
        get_double("", "replay_playback_speed", 0.25));
    replay_playback_speed = std::isfinite(storedReplaySpeed) &&
        storedReplaySpeed > 0.0f
        ? std::clamp(storedReplaySpeed, 0.05f, 2.0f) : 0.25f;

    auto_capture_enabled    = get_bool("",   "auto_capture_enabled",    false);
    auto_capture_trigger_only = get_bool("", "auto_capture_trigger_only", false);
    auto_capture_aim_only = get_bool("", "auto_capture_aim_only", false);
    auto_capture_format = AutoCapture::imageFormat(get_string("", "auto_capture_format", "jpg"));
    auto_capture_quality = std::clamp(get_long("", "auto_capture_quality", 92), 1, 100);
    auto_capture_use_high   = get_bool("",   "auto_capture_use_high",   true);
    auto_capture_high_conf  = std::clamp(
        static_cast<float>(get_double("", "auto_capture_high_conf", 0.85)), 0.0f, 1.0f);
    auto_capture_use_low    = get_bool("",   "auto_capture_use_low",    false);
    auto_capture_low_conf   = std::clamp(
        static_cast<float>(get_double("", "auto_capture_low_conf", 0.30)), 0.0f, 1.0f);
    auto_capture_min_conf   = std::clamp(
        static_cast<float>(get_double("", "auto_capture_min_conf", 0.10)), 0.0f, 1.0f);
    auto_capture_max_conf   = std::clamp(
        static_cast<float>(get_double("", "auto_capture_max_conf", 0.50)), 0.0f, 1.0f);
    if (auto_capture_min_conf > auto_capture_max_conf)
        std::swap(auto_capture_min_conf, auto_capture_max_conf);
    auto_capture_any_detection   = get_bool("", "auto_capture_any_detection",   false);
    auto_capture_cooldown_ms = std::max(0,
        static_cast<int>(get_long("", "auto_capture_cooldown_ms", 200)));
    auto_capture_force_all = get_bool("", "auto_capture_force_all", false);
    auto_capture_on_detection = get_bool("", "auto_capture_on_detection",
        auto_capture_any_detection || (!auto_capture_trigger_only && !auto_capture_aim_only &&
        !auto_capture_force_all && (auto_capture_use_high || auto_capture_use_low)));
    if (get_string("", "auto_capture_any_detection", "").empty() ||
        (!auto_capture_on_detection && get_string("", "auto_capture_on_detection", "").empty()))
        auto_capture_any_detection = true;
    disk_logs_enabled = get_bool("", "disk_logs_enabled", false);
    optic_auto_enabled=get_bool("","optic_auto_enabled",true);
    optic_ads_key_enabled=get_bool("","optic_ads_key_enabled",false);
    optic_ads_key_toggle=get_bool("","optic_ads_key_toggle",false);
    optic_ads_key=get_string("","optic_ads_key","RightMouseButton");
    optic_zoom_listener_enabled=get_bool("","optic_zoom_listener_enabled",false);
    optic_zoom_key=get_string("","optic_zoom_key","");
    optic_zoom_reset_key=get_string("","optic_zoom_reset_key","");
    runtime::diskLogsEnabled.store(disk_logs_enabled);
    auto_capture_force_keys = splitString(
        get_string("", "auto_capture_force_keys", "X2MouseButton"));
    auto_capture_output_dir = get_string("", "auto_capture_output_dir",
                                         "screenshots/auto");
    auto_capture_save_label = get_bool("",   "auto_capture_save_label", true);
    auto_capture_profile_subdir=get_bool("","auto_capture_profile_subdir",true);
    auto_capture_date_subdir=get_bool("","auto_capture_date_subdir",true);
    auto_capture_excluded_classes.clear();
    for(const auto& value:splitString(get_string("","auto_capture_excluded_classes",""))){
        try{const int id=std::stoi(value);if(id>=0&&id<=65535&&std::find(auto_capture_excluded_classes.begin(),auto_capture_excluded_classes.end(),id)==auto_capture_excluded_classes.end())auto_capture_excluded_classes.push_back(id);}catch(...){}
    }
    auto_flash_enabled = get_bool("", "auto_flash_enabled", false);
    auto_flash_area_percent = finiteSetting("auto_flash_area_percent", 5.0, 0.1, 100.0);
    auto_flash_mode = std::clamp(get_long("", "auto_flash_mode", 0), 0, 1);
    auto_flash_distance_meters = finiteSetting("auto_flash_distance_meters",50.,.1,10000.);
    auto_flash_distance_rules = runtime::parseAutoFlashRules(get_string("", "auto_flash_distance_rules", ""),true);
    // 按类别单独设的阈值："0:5.0;1:8.0"。坏字段跳过，不会让整份配置作废。
    auto_flash_rules = runtime::parseAutoFlashRules(
        get_string("", "auto_flash_rules", ""));
    auto_flash_key = get_string("", "auto_flash_key", "");
    auto_flash_press_ms = std::clamp(get_long("", "auto_flash_press_ms", 40), 1, 10000);
    auto_flash_cooldown_ms = std::clamp(get_long("", "auto_flash_cooldown_ms", 250), 0, 60000);
    auto_flash_confirmation_ms = std::clamp(get_long("", "auto_flash_confirmation_ms", 0), 0, 5000);

    crosshair_algorithm = std::clamp(get_long("", "crosshair_algorithm", 0), 0, 4);
    crosshair_full_range = get_bool("", "crosshair_full_range", false);
    crosshair_template_enabled = get_bool("", "crosshair_template_enabled", false);
    crosshair_template_ids = get_string("", "crosshair_template_ids", "");
    crosshair_template_scale = finiteSetting("crosshair_template_scale", 1.0, .25, 3.0);
    crosshair_reticles.reset(); // Immutable templates are prepared when publishing runtime settings.
    crosshair_optimization_enabled = get_bool("", "crosshair_optimization_enabled", false);
    crosshair_activation_delay_ms = std::clamp(get_long("", "crosshair_activation_delay_ms", 0), 0, 5000);
    crosshair_force_new_result = get_bool("", "crosshair_force_new_result", true);
    crosshair_require_same_frame = get_bool("", "crosshair_require_same_frame", true);
    crosshair_cache_frames = std::clamp(get_long("", "crosshair_cache_frames", 3), 0, 120);
    crosshair_frequency_enabled = get_bool("", "crosshair_frequency_enabled", false);
    crosshair_frequency_multiplier = finiteSetting("crosshair_frequency_multiplier", 1.0, 0.1, 16.0);
    crosshair_rect_w           = std::clamp(get_long("", "crosshair_rect_w",  40), 4, 512);
    crosshair_rect_h           = std::clamp(get_long("", "crosshair_rect_h",  40), 4, 512);
    crosshair_offset_y         = std::clamp(get_long("", "crosshair_offset_y", 0), -2048, 2048);
    crosshair_max_deviation_x_percent=std::clamp(get_double("","crosshair_max_deviation_x_percent",50.),0.,50.);
    crosshair_max_deviation_y_percent=std::clamp(get_double("","crosshair_max_deviation_y_percent",50.),0.,50.);
    crosshair_min_pixel_count  = std::clamp(get_long("", "crosshair_min_pixel_count", 4), 1, 10000);
    crosshair_close_radius     = std::clamp(get_long("", "crosshair_close_radius",    1), 0, 7);
    crosshair_class_id         = std::clamp(get_long("", "crosshair_class_id", -1), -1, 65535);
    crosshair_class_offset_x   = finiteSetting("crosshair_class_offset_x", 0.0, -512.0, 512.0);
    crosshair_class_offset_y   = finiteSetting("crosshair_class_offset_y", 0.0, -512.0, 512.0);
    crosshair_class_min_conf   = finiteSetting("crosshair_class_min_conf", 0.0, 0.0, 1.0);
    crosshair_class_fov_w      = std::clamp(get_long("", "crosshair_class_fov_w", 0), 0, 4096);
    crosshair_class_fov_h      = std::clamp(get_long("", "crosshair_class_fov_h", 0), 0, 4096);
    crosshair_class_color_enhance = get_bool("", "crosshair_class_color_enhance", false);
    aimpoint_recoil_speed_px_s = finiteSetting("aimpoint_recoil_speed_px_s", 30.0, 0.0, 2000.0);
    aimpoint_recoil_max_px = finiteSetting("aimpoint_recoil_max_px", 60.0, 0.0, 2000.0);
    aimpoint_recoil_angle_deg = finiteSetting("aimpoint_recoil_angle_deg", 0.0, -180.0, 180.0);
    aimpoint_recoil_reset_on_target = get_bool("", "aimpoint_recoil_reset_on_target", false);
    const auto recoilKey = [&](const char* section, const char* key, bool allowOnlyHotkey = true) {
        const auto value = get_string(section, key, "LeftMouseButton");
        return (allowOnlyHotkey && value == "None") || !runtime::recoilInputKeys(value).empty()
            ? value : std::string("LeftMouseButton");
    };
    aimpoint_recoil_fire_key = recoilKey("", "aimpoint_recoil_fire_key");
    recoil_global_enabled = get_bool("", "recoil_global_enabled", false);
    recoil_require_aim_trigger = get_bool("", "recoil_require_aim_trigger", false);
    recoil_global_input = recoilKey("", "recoil_global_input");
    recoil_builtin_path = get_string("", "recoil_builtin_path", "");
    recoil_global_all_keys = get_bool("", "recoil_global_all_keys", true);
    aimpoint_recoil_curve = parse_recoil_curve(get_string("", "aimpoint_recoil_curve", ""));
    aimpoint_recoil_profiles.clear();
    ballistic_builtin_edits.clear();
    aimpoint_recoil_active_profile = 0;
    const int selectedRecoil = get_long("", "aimpoint_recoil_active_profile", 0);
    recoil_link_enabled = get_bool("", "recoil_link_enabled", false);
    recoil_link_master_active = get_bool("", "recoil_master_active", true);
    recoil_link_armed = get_bool("", "recoil_link_armed", true);
    recoil_link_paused = false;
    recoil_master_on = get_string("", "recoil_master_on", "");
    recoil_master_off = get_string("", "recoil_master_off", "");
    recoil_pause_keys = splitString(get_string("", "recoil_pause_keys", ""));
    const int recoilCount = std::clamp(get_long("", "aimpoint_recoil_profile_count", 0), 0, AimpointRecoilProfile::MaxProfiles);
    std::vector<int> recoilIndices(recoilCount + 1, 0);
    const auto ballisticId = [&](std::string id) {
        if (id.rfind("b:", 0) == 0 && id.size() > 2) return id;
        if (id.rfind("c:", 0) == 0) {
            std::istringstream index(id.substr(2));
            int row = 0;
            if (index >> row && index.eof() && row > 0 && row <= recoilCount && recoilIndices[row])
                return "c:" + std::to_string(recoilIndices[row]);
        }
        return std::string{};
    };
    const auto loadBallisticBinding = [&](const char* sec) {
        BallisticBinding binding;
        binding.allKeys = get_bool(sec, "all_keys", false);
        const auto trigger = get_string(sec, "trigger", "");
        if (trigger == "None" || !runtime::recoilInputKeys(trigger).empty()) binding.trigger = trigger;
        binding.link.enabled = get_bool(sec, "link_enabled", false);
        binding.link.on = splitString(get_string(sec, "on", ""));
        binding.link.off = splitString(get_string(sec, "off", ""));
        binding.link.toggle = splitString(get_string(sec, "toggle", ""));
        return binding;
    };
    const auto loadRecoil = [&](const char* sec) {
        AimpointRecoilProfile profile;
        profile.name = get_string(sec, "name", "");
        const auto number = [&](const char* key, double fallback, double low, double high) {
            const double value = get_double(sec, key, fallback);
            return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
        };
        profile.speed = number("speed", profile.speed, 0, 2000);
        profile.maximum = number("maximum", profile.maximum, 0, 2000);
        profile.angle = number("angle", profile.angle, -180, 180);
        profile.resetOnTarget = get_bool(sec, "reset_on_target", false);
        profile.fireKey = recoilKey(sec, "fire_key");
        profile.curve = parse_recoil_curve(get_string(sec, "curve", ""));
        profile.steps = runtime::ballistics::readSteps(get_string(sec,"ballistic_steps",""));
        profile.uniformTime = get_bool(sec, "uniform_time", false) && profile.curve.size() >= 2;
        return profile;
    };
    for (int i = 0; i < recoilCount; ++i) {
        const auto section = "aimpoint_recoil." + std::to_string(i + 1);
        const auto sec = section.c_str();
        auto profile = loadRecoil(sec);
        if (profile.name.empty()) continue;
        profile.link.enabled = get_bool(sec,"link_enabled",true);
        profile.link.on = splitString(get_string(sec,"link_on",""));
        profile.link.off = splitString(get_string(sec,"link_off",""));
        profile.link.toggle = splitString(get_string(sec,"link_toggle",""));
        aimpoint_recoil_profiles.push_back(std::move(profile));
        recoilIndices[i + 1] = static_cast<int>(aimpoint_recoil_profiles.size());
        if (i + 1 == selectedRecoil) aimpoint_recoil_active_profile = recoilIndices[i + 1];
    }
    const int builtinEdits = std::clamp(get_long("", "ballistic_builtin_edit_count", 0), 0, AimpointRecoilProfile::MaxProfiles);
    for (int i = 1; i <= builtinEdits; ++i) {
        const auto section = "ballistic_builtin_edit." + std::to_string(i);
        const char* sec = section.c_str();
        auto id = get_string(sec, "id", "");
        if (id.size() <= 2 || id.rfind("b:", 0) != 0) continue;
        AimpointRecoilProfile edit;
        edit.name = get_string(sec, "name", "");
        edit.steps = runtime::ballistics::readSteps(get_string(sec, "ballistic_steps", ""));
        if (!edit.name.empty() && !edit.steps.empty())
            ballistic_builtin_edits.try_emplace(std::move(id), std::move(edit));
    }
    ff_calibration_key = get_string("", "ff_calibration_key", "");
    if (ff_calibration_key == "None") ff_calibration_key.clear();
    const bool hasGlobalRecoilSpeed = ini.GetValue("", "aimpoint_recoil_speed_px_s", nullptr) != nullptr;
    const bool hasGlobalRecoilMaximum = ini.GetValue("", "aimpoint_recoil_max_px", nullptr) != nullptr;
    laser_rect_w = std::clamp(get_long("", "laser_rect_w", 160), 4, 4096);
    laser_rect_h = std::clamp(get_long("", "laser_rect_h", 240), 4, 4096);
    laser_center_x = std::clamp(get_long("", "laser_center_x", 160), 0, 8192);
    laser_center_y = std::clamp(get_long("", "laser_center_y", 200), 0, 8192);
    laser_target_center_x = std::clamp(get_long("", "laser_target_center_x", 160), 0, 8192);
    laser_target_center_y = std::clamp(get_long("", "laser_target_center_y", 160), 0, 8192);
    laser_target_rect_w = std::clamp(get_long("", "laser_target_rect_w", 60), 4, 4096);
    laser_target_rect_h = std::clamp(get_long("", "laser_target_rect_h", 60), 4, 4096);
    laser_min_pixel_count = std::clamp(get_long("", "laser_min_pixel_count", 10), 1, 10000);
    laser_close_radius = std::clamp(get_long("", "laser_close_radius", 1), 0, 9);
    laser_min_elongation = static_cast<float>(finiteSetting("laser_min_elongation", 3.0, 1.0, 30.0));
    laser_smooth = static_cast<float>(finiteSetting("laser_smooth", 0.5, 0.0, 1.0));

    crosshair_colors.clear();
    {
        CSimpleIniA::TNamesDepend sections;
        ini.GetAllSections(sections);
        std::vector<std::pair<int, std::string>> cc_sections;
        const std::string prefix = "crosshair_color.";
        for (const auto& s : sections)
        {
            std::string sname = s.pItem;
            if (sname.rfind(prefix, 0) != 0) continue;
            int idx = 0;
            try { idx = std::stoi(sname.substr(prefix.size())); }
            catch (...) { continue; }
            cc_sections.emplace_back(idx, std::move(sname));
        }
        std::sort(cc_sections.begin(), cc_sections.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& entry : cc_sections)
        {
            const char* sec = entry.second.c_str();
            CrosshairColorProfileConfig c;
            c.name    = get_string(sec, "name", "Color");
            c.enabled = get_bool(sec, "enabled", true);
            c.exact_hsv = get_bool(sec, "exact_hsv", false);
            c.h_low   = std::clamp(get_long(sec, "h_low",   0),   0, 179);
            c.h_high  = std::clamp(get_long(sec, "h_high",  10),  0, 179);
            c.s_min   = std::clamp(get_long(sec, "s_min",   120), 0, 255);
            c.s_max   = std::clamp(get_long(sec, "s_max",   255), 0, 255);
            c.v_min   = std::clamp(get_long(sec, "v_min",   120), 0, 255);
            c.v_max   = std::clamp(get_long(sec, "v_max",   255), 0, 255);
            crosshair_colors.push_back(std::move(c));
        }
        // Preserve an empty palette across reloads. Color detection only uses
        // the explicitly configured, enabled entries.
    }

    laser_colors.clear();
    {
        CSimpleIniA::TNamesDepend sections;
        ini.GetAllSections(sections);
        std::vector<std::pair<int, std::string>> entries;
        const std::string prefix = "laser_color.";
        for (const auto& s : sections) {
            const std::string section = s.pItem;
            if (section.rfind(prefix, 0) != 0) continue;
            try { entries.emplace_back(std::stoi(section.substr(prefix.size())), section); }
            catch (...) {}
        }
        std::sort(entries.begin(), entries.end());
        for (const auto& entry : entries) {
            const char* sec = entry.second.c_str();
            CrosshairColorProfileConfig c;
            c.name = get_string(sec, "name", "Laser");
            c.enabled = get_bool(sec, "enabled", true);
            c.exact_hsv = get_bool(sec, "exact_hsv", false);
            c.h_low = std::clamp(get_long(sec, "h_low", 0), 0, 179);
            c.h_high = std::clamp(get_long(sec, "h_high", 10), 0, 179);
            c.s_min = std::clamp(get_long(sec, "s_min", 120), 0, 255);
            c.s_max = std::clamp(get_long(sec, "s_max", 255), 0, 255);
            c.v_min = std::clamp(get_long(sec, "v_min", 120), 0, 255);
            c.v_max = std::clamp(get_long(sec, "v_max", 255), 0, 255);
            laser_colors.push_back(std::move(c));
        }
        if (laser_colors.empty()) {
            CrosshairColorProfileConfig low, high;
            low.name = "Laser-Red-Low"; low.h_low = 0; low.h_high = 10;
            high.name = "Laser-Red-High"; high.h_low = 160; high.h_high = 179;
            laser_colors.push_back(std::move(low));
            laser_colors.push_back(std::move(high));
        }
    }

    macro_enabled = get_bool("", "macro_enabled", false);
    macro_programs_enabled = get_bool("macro_editor", "enabled", false);
    lua_enabled=get_bool("lua_script","enabled",false);
    lua_stop_key=get_string("lua_script","stop_key","F12");
    lua_script=macros::decodeText(get_string("lua_script","source_hex",""));
    if(lua_script.size()>1024*1024){lua_script.clear();lua_enabled=false;}
    lua_scripts.clear();
    lua_active_script=get_string("lua_script","active_id","");
    const auto scriptCount=std::clamp<long>(get_long("lua_script","count",0),0,128);
    std::unordered_set<std::string> scriptIds;
    size_t scriptBytes=0;
    for(long i=0;i<scriptCount;++i){
        const auto sec="lua_script."+std::to_string(i);
        lua_scripts::ScriptEntry entry{get_string(sec.c_str(),"id",""),
            macros::decodeText(get_string(sec.c_str(),"name_hex","")),
            macros::decodeText(get_string(sec.c_str(),"source_hex",""))};
        if(entry.id.empty()||!scriptIds.insert(entry.id).second||entry.source.size()>1024*1024)continue;
        if(scriptBytes+entry.source.size()>32*1024*1024)continue;
        scriptBytes+=entry.source.size();if(entry.name.empty())entry.name="script_"+std::to_string(i+1);
        lua_scripts.push_back(std::move(entry));
    }
    if(lua_scripts.empty()&&!lua_script.empty()){
        lua_scripts.push_back({"legacy",u8"原有脚本",lua_script});lua_active_script="legacy";
    }
    if(!lua_scripts.empty()){
        if(!lua_scripts::selectedScript(lua_scripts,lua_active_script))lua_active_script=lua_scripts.front().id;
        lua_script=lua_scripts::selectedSource(lua_scripts,lua_active_script,lua_script);
    }
    macro_stop_key = get_string("macro_editor", "stop_key", "F12");
    macro_programs.clear();
    const int macroCount = std::clamp(get_long("macro_editor", "count", 0),0,macros::maxPrograms);
    std::unordered_set<std::string> macroIds;
    for(int i=0;i<macroCount;++i) {
        const std::string section="macro."+std::to_string(i);
        const char* s=section.c_str();
        macros::Program p;
        p.id=get_string(s,"id",section); p.name=get_string(s,"name",u8"新建宏");
        p.trigger=get_string(s,"trigger",""); p.enabled=get_bool(s,"enabled",false);
        p.blockTrigger=get_bool(s,"block_trigger",false);
        p.mode=static_cast<macros::Mode>(get_long(s,"mode",0));
        p.targetOnly=get_bool(s,"target_only",false);
        p.heightFilter=get_bool(s,"height_filter",false);
        p.minHeightPercent=get_long(s,"min_height_percent",0);
        p.maxHeightPercent=get_long(s,"max_height_percent",100);
        p.loopIntervalMs=get_long(s,"loop_interval_ms",20);
        std::istringstream ids(get_string(s,"classes",""));
        int classId; while(ids>>classId) if(classId>=0) p.classes.push_back(classId);
        const int options=std::clamp(get_long(s,"option_count",0),0,64);
        for(int j=0;j<options;++j) {
            const auto prefix="option."+std::to_string(j)+".";
            const auto key=macros::decodeText(get_string(s,(prefix+"key_hex").c_str(),"!"),get_string(s,(prefix+"key").c_str(),""));
            if(!key.empty())p.options[key]=macros::decodeText(get_string(s,(prefix+"value_hex").c_str(),"!"),get_string(s,(prefix+"value").c_str(),""));
        }
        const int conditions=std::clamp(get_long(s,"condition_count",0),0,macros::maxConditions);
        for(int j=0;j<conditions;++j) {
            const auto prefix="condition."+std::to_string(j)+".";
            macros::Condition c;
            c.metric=get_string(s,(prefix+"metric").c_str(),"target.exists");
            c.comparison=get_string(s,(prefix+"comparison").c_str(),"==");
            c.text=macros::decodeText(get_string(s,(prefix+"text_hex").c_str(),"!"),get_string(s,(prefix+"text").c_str(),""));
            c.value=get_double(s,(prefix+"value").c_str(),1);
            c.upper=get_double(s,(prefix+"upper").c_str(),1);
            c.classId=get_long(s,(prefix+"class").c_str(),-1);
            c.parent=get_long(s,(prefix+"parent").c_str(),-1);
            for(int k=0;k<4;++k)c.region[k]=get_long(s,(prefix+"region"+std::to_string(k)).c_str(),0);
            p.conditions.push_back(c);
        }
        const int count=std::clamp(get_long(s,"action_count",0),0,macros::maxActions);
        for(int j=0;j<count;++j) {
            const std::string prefix="action."+std::to_string(j)+".";
            macros::Action a;
            a.type=static_cast<macros::ActionType>(get_long(s,(prefix+"type").c_str(),0));
            a.key=get_string(s,(prefix+"key").c_str(),"Key1");
            a.a=get_long(s,(prefix+"a").c_str(),100); a.b=get_long(s,(prefix+"b").c_str(),100);
            a.c=get_long(s,(prefix+"c").c_str(),0); a.d=get_long(s,(prefix+"d").c_str(),0);
            a.value=get_double(s,(prefix+"value").c_str(),0); a.text=macros::decodeText(get_string(s,(prefix+"text_hex").c_str(),"!"),get_string(s,(prefix+"text").c_str(),""));
            p.actions.push_back(a);
        }
        macros::normalize(p);
        if(p.id.empty() || macroIds.count(p.id)) p.id=section;
        while(macroIds.count(p.id)) p.id+="_";
        macroIds.insert(p.id);
        macro_programs.push_back(std::move(p));
    }
    macro_script_path = get_string("", "macro_script_path", "");
    macro_primary_button_events = get_bool("", "macro_primary_button_events", false);

    class_filters.clear();
    {
        CSimpleIniA::TNamesDepend keys;
        ini.GetAllKeys("classes", keys);
        for (const auto& k : keys)
        {
            int class_id = 0;
            try { class_id = std::stoi(k.pItem); }
            catch (...) { continue; }

            std::string val = ini.GetValue("classes", k.pItem, "");
            auto parts = splitString(val, ',');
            ClassFilterState st;
            st.class_id = class_id;
            if (!parts.empty())
                st.bucket = bucket_from_str(parts[0]);
            if (parts.size() >= 2)
                st.class_name = parts[1];
            class_filters.push_back(st);
        }
        std::sort(class_filters.begin(), class_filters.end(),
            [](const ClassFilterState& a, const ClassFilterState& b) {
                return a.class_id < b.class_id;
            });
    }
    head_body_fusion_enabled = get_bool("head_body_fusion", "enabled", false);
    head_body_head_class_id = std::max(-1, static_cast<int>(get_long("head_body_fusion", "head_class_id", -1)));
    head_body_body_class_id = std::max(-1, static_cast<int>(get_long("head_body_fusion", "body_class_id", -1)));

    // 全局选靶与稳定器
    world = {};
    world.enabled = get_bool("world_model", "enabled", false);
    world.showScene = get_bool("world_model", "show_scene", true);
    world.mode = std::clamp(get_long("world_model", "mode", 0), 0, 1);
    world.depthModel = get_string("world_model", "depth_model", "models/depth/depth_anything_v2_small_dynamic.onnx");
    world.depthFps = std::clamp(get_long("world_model", "depth_fps", 15), 1, 120);
    world.depthWidth = control::depthDimension(get_long("world_model", "depth_width", 392));
    world.depthHeight = control::depthDimension(get_long("world_model", "depth_height", 392));
    auto worldFinite = [&](const char* key, double fallback, double low, double high) {
        const auto value = get_double("world_model", key, fallback);
        return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
    };
    world.horizontalFov = worldFinite("horizontal_fov", 60, 10, 150);
    world.scoreMargin = worldFinite("score_margin", .25, 0, 1);
    world.lostGraceMs = std::clamp(get_long("world_model", "lost_grace_ms", 260), 0, 1500);
    world.confirmMs = std::clamp(get_long("world_model", "confirm_ms", 240), 0, 2000);
    world.cooldownMs = std::clamp(get_long("world_model", "cooldown_ms", 500), 0, 3000);
    world.trainingHeadClass = std::clamp(get_long("world_model", "training_head_class", -1), -1, 100000);
    world.trainingBodyClass = std::clamp(get_long("world_model", "training_body_class", -1), -1, 100000);
    world.combatHeadClass = std::clamp(get_long("world_model", "combat_head_class", -1), -1, 100000);
    world.combatBodyClass = std::clamp(get_long("world_model", "combat_body_class", -1), -1, 100000);
    world.headBodyHeightRatio = worldFinite("head_body_height_ratio", .20, .05, .7);
    world.previewBank = std::clamp(get_long("world_model", "preview_bank", 0), 0, 2);
    world.inferVirtualPerson=get_bool("world_model","infer_virtual_person",false);
    world.smallTargetHeight=std::clamp(get_long("world_model","small_target_height",32),1,256);
    world.distanceAimEnabled=get_bool("world_model","distance_aim_enabled",false);
    world.distanceAimDisabledClasses.clear();
    for(const auto& value:splitString(get_string("world_model","distance_aim_disabled_classes",""))){
        try{const int id=std::stoi(value);if(id>=0&&id<=65535&&world.distanceAimForClass(id))world.distanceAimDisabledClasses.push_back(id);}catch(...){}
    }
    world.distanceAimThresholdM=worldFinite("distance_aim_threshold_m",20.,.1,10000.);
    for(int bank=0;bank<3;++bank){
        const auto nearKey="near_aim_y_"+std::to_string(bank),farKey="far_aim_y_"+std::to_string(bank);
        world.nearAimY[bank]=worldFinite(nearKey.c_str(),.5,-1.,3.);
        world.nearAimX[bank]=worldFinite(("near_aim_x_"+std::to_string(bank)).c_str(),.5,0.,1.);
        world.farAimY[bank]=worldFinite(farKey.c_str(),.5,-1.,3.);
        world.farAimX[bank]=worldFinite(("far_aim_x_"+std::to_string(bank)).c_str(),.5,0.,1.);
    }
    for (size_t i = 0; i < world.references.size(); ++i) {
        const auto section = "world_range." + std::to_string(i);
        auto& ref = world.references[i];
        ref.meters = get_double(section.c_str(), "meters", 200);
        ref.heightRatio = get_double(section.c_str(), "height_ratio", 0);
        ref.classId = std::max(-1, static_cast<int>(get_long(section.c_str(), "class_id", -1)));
        ref.context = get_string(section.c_str(), "context", "");
        const auto partRatio=[&](const char* name){const double v=get_double(section.c_str(),name,0);return std::isfinite(v)&&v>0&&v<=1?v:0.;};
        ref.headHeightRatio=partRatio("head_height_ratio");ref.bodyHeightRatio=partRatio("body_height_ratio");
        if (!std::isfinite(ref.meters) || ref.meters <= 0 || ref.meters > 10000 ||
            !std::isfinite(ref.heightRatio) || ref.heightRatio <= 0 || ref.heightRatio > 1) ref.heightRatio = 0;
    }
    target_hysteresis_ratio   = get_double("target_stabilizer", "target_hysteresis_ratio",   target_hysteresis_ratio);
    target_max_distance_px    = get_double("target_stabilizer", "target_max_distance_px",    target_max_distance_px);
    target_hysteresis_ratio   = std::clamp(target_hysteresis_ratio, 1.0, 10.0);
    target_max_distance_px    = std::max(0.0, target_max_distance_px);

    hotkeys.clear();
    bool migratedRecoilSpeed = false;
    bool migratedRecoilMaximum = false;
    std::vector<size_t> legacySecondaryProfiles;
    {
        CSimpleIniA::TNamesDepend sections;
        ini.GetAllSections(sections);
        std::vector<std::pair<int, std::string>> hk_sections;
        for (const auto& s : sections)
        {
            std::string name = s.pItem;
            const std::string prefix = "hotkey.";
            if (name.rfind(prefix, 0) != 0)
                continue;
            int idx = 0;
            try { idx = std::stoi(name.substr(prefix.size())); }
            catch (...) { continue; }
            hk_sections.emplace_back(idx, std::move(name));
        }
        std::sort(hk_sections.begin(), hk_sections.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

        for (const auto& entry : hk_sections)
        {
            const char* sec = entry.second.c_str();
            HotkeyProfile hk;
            hk.name = get_string(sec, "name", hk.name);
            hk.enabled = get_bool(sec, "enabled", true);
            hk.group = get_string(sec, "group", hk.group);
            if (hk.group.empty())
                hk.group = u8"默认";
            hk.keys = splitString(get_string(sec, "keys", "RightMouseButton"));
            hk.keys_chord = get_bool(sec, "keys_chord", false);
            hk.ballistic_plan = ballisticId(get_string(sec, "ballistic_plan", ""));
            if (ini.GetValue(sec, "ballistic_aim_mode", nullptr))
                hk.ballistic_aim_mode = get_bool(sec, "ballistic_aim_mode", false);
            const int bindingCount = std::clamp(get_long(sec, "ballistic_binding_count", 0), 0, 1024);
            for (int i = 1; i <= bindingCount; ++i) {
                const auto section = "ballistic." + entry.second + "." + std::to_string(i);
                const auto* bindingSection = section.c_str();
                auto id = ballisticId(get_string(bindingSection, "id", ""));
                if (!id.empty()) hk.ballistic_bindings.try_emplace(std::move(id), loadBallisticBinding(bindingSection));
            }

            hk.enable_toggle_key = get_string(sec,"enable_toggle_key", "");
            hk.block_hotkey = get_bool(sec, "block_hotkey", false);
            hk.block_second_key_only = get_bool(sec, "block_second_key_only", false);
            std::istringstream recoilScopes(get_string(sec, "recoil_scopes", ""));
            for (int weapon, id; recoilScopes >> weapon >> id;) {
                if (id < -1 || weapon < 0 || weapon > recoilCount || (weapon && !recoilIndices[weapon])) continue;
                const auto section = "recoil." + entry.second + "." + std::to_string(weapon) + "." + std::to_string(id);
                if (ini.GetSection(section.c_str()))
                    hk.recoilOverrides.emplace(std::make_pair(recoilIndices[weapon], id), loadRecoil(section.c_str()));
            }
            const int storedRecoil = get_long(sec, "recoil_profile", -1);
            hk.recoil_profile = storedRecoil == -1 ? aimpoint_recoil_active_profile :
                (storedRecoil >= 0 && storedRecoil <= recoilCount ? recoilIndices[storedRecoil] : 0);

            hk.fovX = get_long(sec, "fovX", hk.fovX);
            hk.mask_x = get_bool(sec, "mask_x", false);
            hk.mask_y = get_bool(sec, "mask_y", false);
            hk.mask_delay_ms = static_cast<int>(std::clamp(get_long(sec, "mask_delay_ms", 0), 0, 5000));
            hk.unlock_x = get_bool(sec, "unlock_x", false);
            hk.unlock_y = get_bool(sec, "unlock_y", false);
            hk.auto_flash_enabled = get_bool(sec, "auto_flash_enabled", true);
            hk.unlock_y_delay_ms = static_cast<int>(std::clamp(
                get_long(sec, "unlock_y_delay_ms", 0), 0, 5000));
            hk.aim_delay_ms = static_cast<int>(std::clamp(get_long(sec, "aim_delay_ms", 0), 0, 2000));
            hk.dynamic_fov_shrink_ms = static_cast<int>(std::clamp(
                get_long(sec, "dynamic_fov_shrink_ms", 200), 0, 2000));
            hk.dynamic_fov_size = static_cast<int>(std::clamp(
                get_long(sec, "dynamic_fov_size", 40), 1, 4096));
            hk.dynamic_fov_expand_ms = static_cast<int>(std::clamp(
                get_long(sec, "dynamic_fov_expand_ms", 120), 0, 2000));
            hk.fovY = get_long(sec, "fovY", hk.fovY);

            {
                const std::string aim_raw = get_string(sec, "aim_classes", "");
                hk.aim_classes = parse_aim_classes(aim_raw);
                if (aim_raw.empty())
                {
                    for (int slot = 1; slot <= 3; ++slot)
                    {
                        const std::string suffix = std::to_string(slot);
                        const int class_id = static_cast<int>(get_long(
                            sec, ("target_class_" + suffix).c_str(), -1));
                        if (class_id < 0) continue;

                        const float y_top = static_cast<float>(get_double(
                            sec, ("target_y_top_" + suffix).c_str(), 0.0));
                        const float y_bot = static_cast<float>(get_double(
                            sec, ("target_y_bot_" + suffix).c_str(), 1.0));
                        HotkeyAimClass migrated;
                        migrated.class_id = class_id;
                        migrated.y_offset = std::clamp(1.0f - y_bot, 0.0f, 1.0f);
                        migrated.y_offset_max = std::clamp(1.0f - y_top, 0.0f, 1.0f);
                        if (migrated.y_offset > migrated.y_offset_max)
                            std::swap(migrated.y_offset, migrated.y_offset_max);
                        migrated.min_conf = static_cast<float>(get_double(
                            sec, ("target_min_conf_" + suffix).c_str(), 0.0));
                        hk.aim_classes.push_back(migrated);
                    }
                }
            }

            hk.crosshair=static_cast<const CrosshairProfileConfig&>(*this);
            hk.crosshair_profile_configured=get_bool(sec,"crosshair_profile_configured",false);
            if(hk.crosshair_profile_configured){
                hk.crosshair.crosshair_algorithm=std::clamp(get_long(sec,"crosshair_algorithm",hk.crosshair.crosshair_algorithm),0,4);
                hk.crosshair.crosshair_full_range=get_bool(sec,"crosshair_full_range",hk.crosshair.crosshair_full_range);
                hk.crosshair.crosshair_template_enabled=get_bool(sec,"crosshair_template_enabled",hk.crosshair.crosshair_template_enabled);
                hk.crosshair.crosshair_template_ids=get_string(sec,"crosshair_template_ids",hk.crosshair.crosshair_template_ids);
                hk.crosshair.crosshair_template_scale=get_double(sec,"crosshair_template_scale",hk.crosshair.crosshair_template_scale);
                if(!std::isfinite(hk.crosshair.crosshair_template_scale))hk.crosshair.crosshair_template_scale=1.0; hk.crosshair.crosshair_template_scale=std::clamp(hk.crosshair.crosshair_template_scale,0.25,3.0);
                hk.crosshair.crosshair_optimization_enabled=get_bool(sec,"crosshair_optimization_enabled",hk.crosshair.crosshair_optimization_enabled);
                hk.crosshair.crosshair_rect_w=std::clamp(get_long(sec,"crosshair_rect_w",hk.crosshair.crosshair_rect_w),4,512);
                hk.crosshair.crosshair_rect_h=std::clamp(get_long(sec,"crosshair_rect_h",hk.crosshair.crosshair_rect_h),4,512);
                hk.crosshair.crosshair_offset_y=std::clamp(get_long(sec,"crosshair_offset_y",hk.crosshair.crosshair_offset_y),-2048,2048);
                hk.crosshair.crosshair_max_deviation_x_percent=std::clamp(get_double(sec,"crosshair_max_deviation_x_percent",hk.crosshair.crosshair_max_deviation_x_percent),0.,50.);
                hk.crosshair.crosshair_max_deviation_y_percent=std::clamp(get_double(sec,"crosshair_max_deviation_y_percent",hk.crosshair.crosshair_max_deviation_y_percent),0.,50.);
                hk.crosshair.crosshair_activation_delay_ms=std::clamp(get_long(sec,"crosshair_activation_delay_ms",hk.crosshair.crosshair_activation_delay_ms),0,5000);
                hk.crosshair.crosshair_force_new_result=get_bool(sec,"crosshair_force_new_result",hk.crosshair.crosshair_force_new_result);
                hk.crosshair.crosshair_require_same_frame=get_bool(sec,"crosshair_require_same_frame",hk.crosshair.crosshair_require_same_frame);
                hk.crosshair.crosshair_cache_frames=std::clamp(get_long(sec,"crosshair_cache_frames",hk.crosshair.crosshair_cache_frames),0,120);
                hk.crosshair.crosshair_frequency_enabled=get_bool(sec,"crosshair_frequency_enabled",hk.crosshair.crosshair_frequency_enabled);
                hk.crosshair.crosshair_frequency_multiplier=get_double(sec,"crosshair_frequency_multiplier",hk.crosshair.crosshair_frequency_multiplier);
                if(!std::isfinite(hk.crosshair.crosshair_frequency_multiplier))hk.crosshair.crosshair_frequency_multiplier=1.0; hk.crosshair.crosshair_frequency_multiplier=std::clamp(hk.crosshair.crosshair_frequency_multiplier,0.1,16.0);
                hk.crosshair.crosshair_min_pixel_count=std::clamp(get_long(sec,"crosshair_min_pixel_count",hk.crosshair.crosshair_min_pixel_count),1,10000);
                hk.crosshair.crosshair_close_radius=std::clamp(get_long(sec,"crosshair_close_radius",hk.crosshair.crosshair_close_radius),0,7);
                hk.crosshair.crosshair_class_id=std::clamp(get_long(sec,"crosshair_class_id",hk.crosshair.crosshair_class_id),-1,65535);
                {
                    const double ox=get_double(sec,"crosshair_class_offset_x",hk.crosshair.crosshair_class_offset_x);
                    hk.crosshair.crosshair_class_offset_x=std::isfinite(ox)?std::clamp(ox,-512.,512.):0.;
                    const double oy=get_double(sec,"crosshair_class_offset_y",hk.crosshair.crosshair_class_offset_y);
                    hk.crosshair.crosshair_class_offset_y=std::isfinite(oy)?std::clamp(oy,-512.,512.):0.;
                    const double mc=get_double(sec,"crosshair_class_min_conf",hk.crosshair.crosshair_class_min_conf);
                    hk.crosshair.crosshair_class_min_conf=std::isfinite(mc)?std::clamp(mc,0.,1.):0.;
                }
                hk.crosshair.crosshair_class_fov_w=std::clamp(get_long(sec,"crosshair_class_fov_w",hk.crosshair.crosshair_class_fov_w),0,4096);
                hk.crosshair.crosshair_class_fov_h=std::clamp(get_long(sec,"crosshair_class_fov_h",hk.crosshair.crosshair_class_fov_h),0,4096);
                hk.crosshair.crosshair_class_color_enhance=get_bool(sec,"crosshair_class_color_enhance",hk.crosshair.crosshair_class_color_enhance);
                const int count=std::clamp(get_long(sec,"crosshair_color_count",-1),-1,64);
                if(count>=0){hk.crosshair.crosshair_colors.clear();for(int j=0;j<count;++j){
                    const auto key="crosshair_color."+std::to_string(j)+".";CrosshairColorProfileConfig c;
                    c.name=get_string(sec,(key+"name").c_str(),"Color");c.enabled=get_bool(sec,(key+"enabled").c_str(),true);c.exact_hsv=get_bool(sec,(key+"exact_hsv").c_str(),false);
                    c.h_low=std::clamp(get_long(sec,(key+"h_low").c_str(),c.h_low),0,179);
                    c.h_high=std::clamp(get_long(sec,(key+"h_high").c_str(),c.h_high),0,179);
                    c.s_min=std::clamp(get_long(sec,(key+"s_min").c_str(),c.s_min),0,255);
                    c.s_max=std::clamp(get_long(sec,(key+"s_max").c_str(),c.s_max),0,255);
                    c.v_min=std::clamp(get_long(sec,(key+"v_min").c_str(),c.v_min),0,255);
                    c.v_max=std::clamp(get_long(sec,(key+"v_max").c_str(),c.v_max),0,255);
                    hk.crosshair.crosshair_colors.push_back(c);
                }}
            }
            hk.crosshair_detect_enabled  = get_bool(sec, "crosshair_detect_enabled", false);
            hk.class_crosshair_enabled   = get_bool(sec, "class_crosshair_enabled", false);
            hk.laser_detect_enabled = get_bool(sec, "laser_detect_enabled", false);
            hk.aimpoint_recoil_enabled = get_bool(sec, "aimpoint_recoil_enabled", false);
            hk.head_body_fusion_enabled=get_bool(sec,"head_body_fusion_enabled",true);
            hk.target_switch_delay_ms=std::clamp(int(get_long(sec,"target_switch_delay_ms",0)),0,5000);
            hk.y_weakening_bottom_percent=std::clamp(get_double(sec,"y_weakening_bottom_percent",0.),0.,100.);
            hk.y_weakening_top_percent=std::clamp(get_double(sec,"y_weakening_top_percent",100.),0.,100.);
            hk.y_weakening_bottom_percent=std::min(hk.y_weakening_bottom_percent,hk.y_weakening_top_percent);
            hk.y_weakening_enabled=get_bool(sec,"y_weakening_enabled",false);
            hk.y_weakening_return_strength=std::clamp(get_double(sec,"y_weakening_return_strength",.25),0.,1.);
            hk.x_weakening_enabled=get_bool(sec,"x_weakening_enabled",false);
            hk.x_weakening_right_percent=std::clamp(get_double(sec,"x_weakening_right_percent",100.),0.,100.);
            hk.x_weakening_left_percent=std::clamp(get_double(sec,"x_weakening_left_percent",0.),0.,hk.x_weakening_right_percent);
            hk.x_weakening_return_strength=std::clamp(get_double(sec,"x_weakening_return_strength",.25),0.,1.);
            for (int bank = 0; bank < 3; ++bank)
                hk.world_distance_aim_allowed[bank]=get_bool(sec,("world_distance_aim_allowed_"+std::to_string(bank)).c_str(),true);
            if (!hasGlobalRecoilSpeed && !migratedRecoilSpeed &&
                ini.GetValue(sec, "aimpoint_recoil_speed_px_s", nullptr)) {
                const double value = get_double(sec, "aimpoint_recoil_speed_px_s", 30.0);
                aimpoint_recoil_speed_px_s = std::isfinite(value) ? std::clamp(value, 0.0, 2000.0) : 30.0;
                migratedRecoilSpeed = true;
            }
            if (!hasGlobalRecoilMaximum && !migratedRecoilMaximum &&
                ini.GetValue(sec, "aimpoint_recoil_max_px", nullptr)) {
                const double value = get_double(sec, "aimpoint_recoil_max_px", 60.0);
                aimpoint_recoil_max_px = std::isfinite(value) ? std::clamp(value, 0.0, 2000.0) : 60.0;
                migratedRecoilMaximum = true;
            }
            if (hk.ballistic_aim_mode.value_or(false)) {
                hk.crosshair_detect_enabled = false;
                hk.class_crosshair_enabled = false;
                hk.laser_detect_enabled = false;
            } else if (hk.class_crosshair_enabled) {
                hk.crosshair_detect_enabled = false;
                hk.laser_detect_enabled = false;
            } else if (hk.crosshair_detect_enabled) {
                hk.laser_detect_enabled = false;
            }
            if (hk.crosshair_detect_enabled || hk.class_crosshair_enabled || hk.laser_detect_enabled) hk.aimpoint_recoil_enabled = false;

            {
                hk.dynamic_fov_enabled = get_bool(sec, "dynamic_fov_enabled", hk.dynamic_fov_enabled);
                // The former strength depended on target box size and cannot
                // be converted to a fixed diameter. Missing new fields use defaults.
            }

            hk.recovered_pid.algorithm = control::cleanPidAlgorithm(get_long(sec, "recovered_pid_algorithm", 0));
            hk.recovered_pid.kpX = static_cast<float>(get_double(sec, "recovered_pid_kp_x", hk.recovered_pid.kpX));
            hk.recovered_pid.kiX = static_cast<float>(get_double(sec, "recovered_pid_ki_x", hk.recovered_pid.kiX));
            hk.recovered_pid.kdX = static_cast<float>(get_double(sec, "recovered_pid_kd_x", hk.recovered_pid.kdX));
            hk.recovered_pid.kpY = static_cast<float>(get_double(sec, "recovered_pid_kp_y", hk.recovered_pid.kpY));
            hk.recovered_pid.kiY = static_cast<float>(get_double(sec, "recovered_pid_ki_y", hk.recovered_pid.kiY));
            hk.recovered_pid.kdY = static_cast<float>(get_double(sec, "recovered_pid_kd_y", hk.recovered_pid.kdY));
            hk.recovered_pid.deadzoneX = static_cast<float>(get_double(sec, "recovered_pid_deadzone_x", hk.recovered_pid.deadzoneX));
            hk.recovered_pid.deadzoneY = static_cast<float>(get_double(sec, "recovered_pid_deadzone_y", hk.recovered_pid.deadzoneY));
            hk.recovered_pid.hardDeadzoneX = get_deadzone_percent(sec, "recovered_pid_hard_deadzone_x_percent", "recovered_pid_hard_deadzone_x");
            hk.recovered_pid.hardDeadzoneY = get_deadzone_percent(sec, "recovered_pid_hard_deadzone_y_percent", "recovered_pid_hard_deadzone_y");
            hk.recovered_pid.feedforwardX = static_cast<float>(get_double(sec, "recovered_pid_ff_x", hk.recovered_pid.feedforwardX));
            hk.recovered_pid.feedforwardY = static_cast<float>(get_double(sec, "recovered_pid_ff_y", hk.recovered_pid.feedforwardY));
            hk.recovered_pid.motionPixelsPerCountX = get_motion_gain(sec, "recovered_pid_motion_px_per_count_x", hk.recovered_pid.motionPixelsPerCountX);
            hk.recovered_pid.motionPixelsPerCountY = get_motion_gain(sec, "recovered_pid_motion_px_per_count_y", hk.recovered_pid.motionPixelsPerCountY);
            hk.recovered_pid.motionDelayMs = get_motion_delay(sec, "recovered_pid_motion_delay_ms", hk.recovered_pid.motionDelayMs);
            hk.recovered_pid.smoothMaxPixel = static_cast<float>(get_double(sec, "recovered_pid_smooth_max_pixel", hk.recovered_pid.smoothMaxPixel));
            hk.recovered_pid.followX = get_follow_strength(sec, "recovered_pid_follow_x");
            hk.recovered_pid.followY = get_follow_strength(sec, "recovered_pid_follow_y");
            const double recovered_pid_lead = get_double(sec, "recovered_pid_lead_half_box", 0.0);
            hk.recovered_pid.leadHalfBox = std::isfinite(recovered_pid_lead)
                ? static_cast<float>(std::clamp(recovered_pid_lead, 0.0, double(control::kMaxLeadHalfBox))) : 0.0f;
            hk.recovered_pid.segmentEnabled = get_bool(sec, "recovered_pid_segment_enabled", hk.recovered_pid.segmentEnabled);
            hk.recovered_pid.segment = static_cast<float>(get_double(sec, "recovered_pid_segment", hk.recovered_pid.segment));
            hk.activation_key = get_string(sec, "activation_key", "");
            hk.activation_selected = get_bool(sec, "activation_selected", false);
            if (!ini.GetValue(sec, "activation_key", nullptr) &&
                (ini.GetValue(sec, "secondary_select_key", nullptr) ||
                 ini.GetValue(sec, "secondary_toggle_key", nullptr)))
                legacySecondaryProfiles.push_back(hotkeys.size());
            hk.primary_select_key = get_string(sec, "primary_select_key", hk.primary_select_key);
            // Preserve the old binding as the secondary activation key only.
            // An explicitly disabled old binding stays disabled.
            hk.secondary_select_key = get_string(sec, "secondary_select_key",
                get_string(sec, "secondary_toggle_key", hk.secondary_select_key));
            hk.recovered_secondary_pid = hk.recovered_pid;
            hk.recovered_secondary_pid.algorithm = control::cleanPidAlgorithm(get_long(sec, "recovered_secondary_pid_algorithm", hk.recovered_pid.algorithm));
            hk.recovered_secondary_pid.kpX = static_cast<float>(get_double(sec, "recovered_secondary_pid_kp_x", hk.recovered_secondary_pid.kpX));
            hk.recovered_secondary_pid.kiX = static_cast<float>(get_double(sec, "recovered_secondary_pid_ki_x", hk.recovered_secondary_pid.kiX));
            hk.recovered_secondary_pid.kdX = static_cast<float>(get_double(sec, "recovered_secondary_pid_kd_x", hk.recovered_secondary_pid.kdX));
            hk.recovered_secondary_pid.kpY = static_cast<float>(get_double(sec, "recovered_secondary_pid_kp_y", hk.recovered_secondary_pid.kpY));
            hk.recovered_secondary_pid.kiY = static_cast<float>(get_double(sec, "recovered_secondary_pid_ki_y", hk.recovered_secondary_pid.kiY));
            hk.recovered_secondary_pid.kdY = static_cast<float>(get_double(sec, "recovered_secondary_pid_kd_y", hk.recovered_secondary_pid.kdY));
            hk.recovered_secondary_pid.deadzoneX = static_cast<float>(get_double(sec, "recovered_secondary_pid_deadzone_x", hk.recovered_secondary_pid.deadzoneX));
            hk.recovered_secondary_pid.deadzoneY = static_cast<float>(get_double(sec, "recovered_secondary_pid_deadzone_y", hk.recovered_secondary_pid.deadzoneY));
            hk.recovered_secondary_pid.hardDeadzoneX = get_deadzone_percent(sec, "recovered_secondary_pid_hard_deadzone_x_percent", "recovered_secondary_pid_hard_deadzone_x");
            hk.recovered_secondary_pid.hardDeadzoneY = get_deadzone_percent(sec, "recovered_secondary_pid_hard_deadzone_y_percent", "recovered_secondary_pid_hard_deadzone_y");
            hk.recovered_secondary_pid.feedforwardX = static_cast<float>(get_double(sec, "recovered_secondary_pid_ff_x", hk.recovered_secondary_pid.feedforwardX));
            hk.recovered_secondary_pid.feedforwardY = static_cast<float>(get_double(sec, "recovered_secondary_pid_ff_y", hk.recovered_secondary_pid.feedforwardY));
            hk.recovered_secondary_pid.motionPixelsPerCountX = get_motion_gain(sec, "recovered_secondary_pid_motion_px_per_count_x", hk.recovered_secondary_pid.motionPixelsPerCountX);
            hk.recovered_secondary_pid.motionPixelsPerCountY = get_motion_gain(sec, "recovered_secondary_pid_motion_px_per_count_y", hk.recovered_secondary_pid.motionPixelsPerCountY);
            hk.recovered_secondary_pid.motionDelayMs = get_motion_delay(sec, "recovered_secondary_pid_motion_delay_ms", hk.recovered_secondary_pid.motionDelayMs);
            hk.recovered_secondary_pid.smoothMaxPixel = static_cast<float>(get_double(sec, "recovered_secondary_pid_smooth_max_pixel", hk.recovered_secondary_pid.smoothMaxPixel));
            hk.recovered_secondary_pid.followX = get_follow_strength(sec, "recovered_secondary_pid_follow_x");
            hk.recovered_secondary_pid.followY = get_follow_strength(sec, "recovered_secondary_pid_follow_y");
            const double recovered_secondary_pid_lead = get_double(sec, "recovered_secondary_pid_lead_half_box", 0.0);
            hk.recovered_secondary_pid.leadHalfBox = std::isfinite(recovered_secondary_pid_lead)
                ? static_cast<float>(std::clamp(recovered_secondary_pid_lead, 0.0, double(control::kMaxLeadHalfBox))) : 0.0f;
            hk.recovered_secondary_pid.segmentEnabled = get_bool(sec, "recovered_secondary_pid_segment_enabled", hk.recovered_secondary_pid.segmentEnabled);
            hk.recovered_secondary_pid.segment = static_cast<float>(get_double(sec, "recovered_secondary_pid_segment", hk.recovered_secondary_pid.segment));
            hk.recovered_scope_pid = hk.recovered_pid;
            hk.recovered_scope_pid.algorithm = control::cleanPidAlgorithm(get_long(sec, "recovered_scope_pid_algorithm", hk.recovered_pid.algorithm));
            hk.recovered_scope_pid.kpX = static_cast<float>(get_double(sec, "recovered_scope_pid_kp_x", hk.recovered_scope_pid.kpX));
            hk.recovered_scope_pid.kiX = static_cast<float>(get_double(sec, "recovered_scope_pid_ki_x", hk.recovered_scope_pid.kiX));
            hk.recovered_scope_pid.kdX = static_cast<float>(get_double(sec, "recovered_scope_pid_kd_x", hk.recovered_scope_pid.kdX));
            hk.recovered_scope_pid.kpY = static_cast<float>(get_double(sec, "recovered_scope_pid_kp_y", hk.recovered_scope_pid.kpY));
            hk.recovered_scope_pid.kiY = static_cast<float>(get_double(sec, "recovered_scope_pid_ki_y", hk.recovered_scope_pid.kiY));
            hk.recovered_scope_pid.kdY = static_cast<float>(get_double(sec, "recovered_scope_pid_kd_y", hk.recovered_scope_pid.kdY));
            hk.recovered_scope_pid.deadzoneX = static_cast<float>(get_double(sec, "recovered_scope_pid_deadzone_x", hk.recovered_scope_pid.deadzoneX));
            hk.recovered_scope_pid.deadzoneY = static_cast<float>(get_double(sec, "recovered_scope_pid_deadzone_y", hk.recovered_scope_pid.deadzoneY));
            hk.recovered_scope_pid.hardDeadzoneX = get_deadzone_percent(sec, "recovered_scope_pid_hard_deadzone_x_percent", "recovered_scope_pid_hard_deadzone_x");
            hk.recovered_scope_pid.hardDeadzoneY = get_deadzone_percent(sec, "recovered_scope_pid_hard_deadzone_y_percent", "recovered_scope_pid_hard_deadzone_y");
            hk.recovered_scope_pid.feedforwardX = static_cast<float>(get_double(sec, "recovered_scope_pid_ff_x", hk.recovered_scope_pid.feedforwardX));
            hk.recovered_scope_pid.feedforwardY = static_cast<float>(get_double(sec, "recovered_scope_pid_ff_y", hk.recovered_scope_pid.feedforwardY));
            hk.recovered_scope_pid.motionPixelsPerCountX = get_motion_gain(sec, "recovered_scope_pid_motion_px_per_count_x", hk.recovered_scope_pid.motionPixelsPerCountX);
            hk.recovered_scope_pid.motionPixelsPerCountY = get_motion_gain(sec, "recovered_scope_pid_motion_px_per_count_y", hk.recovered_scope_pid.motionPixelsPerCountY);
            hk.recovered_scope_pid.motionDelayMs = get_motion_delay(sec, "recovered_scope_pid_motion_delay_ms", hk.recovered_scope_pid.motionDelayMs);
            hk.recovered_scope_pid.smoothMaxPixel = static_cast<float>(get_double(sec, "recovered_scope_pid_smooth_max_pixel", hk.recovered_scope_pid.smoothMaxPixel));
            hk.recovered_scope_pid.followX = get_follow_strength(sec, "recovered_scope_pid_follow_x");
            hk.recovered_scope_pid.followY = get_follow_strength(sec, "recovered_scope_pid_follow_y");
            const double recovered_scope_pid_lead = get_double(sec, "recovered_scope_pid_lead_half_box", 0.0);
            hk.recovered_scope_pid.leadHalfBox = std::isfinite(recovered_scope_pid_lead)
                ? static_cast<float>(std::clamp(recovered_scope_pid_lead, 0.0, double(control::kMaxLeadHalfBox))) : 0.0f;
            hk.recovered_scope_pid.segmentEnabled = get_bool(sec, "recovered_scope_pid_segment_enabled", hk.recovered_scope_pid.segmentEnabled);
            hk.recovered_scope_pid.segment = static_cast<float>(get_double(sec, "recovered_scope_pid_segment", hk.recovered_scope_pid.segment));
            hk.ctl_y_offset     = get_double(sec, "ctl_y_offset",     hk.ctl_y_offset);
            hk.ctl_nearest_y=get_bool(sec,"ctl_nearest_y",false);
            hk.ctl_aim_motion_mode=control::cleanAimMotionMode(static_cast<int>(get_long(sec,"ctl_aim_motion_mode",0)));
            hk.ctl_aim_motion_speed_percent=control::cleanAimMotionSpeed(get_double(sec,"ctl_aim_motion_speed_percent",25.0));
            hk.ctl_region_head_class=std::clamp<long>(get_long(sec,"ctl_region_head_class",-1),-1,65535);
            hk.ctl_region_body_class=std::clamp<long>(get_long(sec,"ctl_region_body_class",-1),-1,65535);
            if(hk.ctl_region_body_class==hk.ctl_region_head_class)hk.ctl_region_body_class=-1;
            hk.ctl_region_class_mode=get_bool(sec,"ctl_region_class_mode",hk.ctl_region_head_class>=0||hk.ctl_region_body_class>=0);
            hk.ctl_region_switch_delay_ms=std::clamp<long>(get_long(sec,"ctl_region_switch_delay_ms",0),0,60000);
            hk.ctl_region_switch_speed_percent=get_double(sec,"ctl_region_switch_speed_percent",100.);
            hk.ctl_region_switch_speed_percent=std::isfinite(hk.ctl_region_switch_speed_percent)?std::clamp(hk.ctl_region_switch_speed_percent,1.,1000.):100.;
            for(auto& ac:hk.aim_classes){const auto key="aim_class_"+std::to_string(ac.class_id)+"_regions";
                ac.y_weakening_enabled=get_bool(sec,("aim_class_"+std::to_string(ac.class_id)+"_y_weakening_enabled").c_str(),true);
                ac.x_weakening_enabled=get_bool(sec,("aim_class_"+std::to_string(ac.class_id)+"_x_weakening_enabled").c_str(),true);
                ac.regions_override=get_bool(sec,(key+"_override").c_str(),false);
                ac.regions_enabled=get_bool(sec,(key+"_enabled").c_str(),false);
                const auto text=get_string(sec,key.c_str(),"");ac.regions=text.empty()?control::defaultAimRegions():control::parseAimRegions(text);
            }
            hk.ctl_regions_enabled=get_bool(sec,"ctl_regions_enabled",false);
            const auto regionText=get_string(sec,"ctl_regions","");
            hk.ctl_regions=regionText.empty()?control::defaultAimRegions():control::parseAimRegions(regionText);
            hk.ctl_y_offset_max = get_double(sec, "ctl_y_offset_max", hk.ctl_y_offset_max);
            hk.ctl_x_offset     = get_double(sec, "ctl_x_offset",     hk.ctl_x_offset);
            hk.ctl_x_offset_max = get_double(sec, "ctl_x_offset_max", hk.ctl_x_offset_max);
            hk.ctl_offset_mode = get_long(sec,"ctl_offset_mode",0)==1?1:0;
            hk.ctl_pixel_x_min=control::cleanAimPixelOffset(get_double(sec,"ctl_pixel_x_min",0));
            hk.ctl_pixel_x_max=control::cleanAimPixelOffset(get_double(sec,"ctl_pixel_x_max",0));
            hk.ctl_pixel_y_min=control::cleanAimPixelOffset(get_double(sec,"ctl_pixel_y_min",0));
            hk.ctl_pixel_y_max=control::cleanAimPixelOffset(get_double(sec,"ctl_pixel_y_max",0));
            hk.ctl_enabled = get_bool(sec, "ctl_enabled", false);
            hk.ctl_random_seed =
                static_cast<int>(get_double(sec, "ctl_random_seed", hk.ctl_random_seed));

            hk.scope_ctl_enabled = static_cast<int>(
                get_double(sec, "ctl_scope_enabled", hk.scope_ctl_enabled));

            auto loadTriggerBank = [&](const std::string& pfx, TriggerParams& t, bool legacyStopAlias) {
                auto k = [&](const char* name) { return pfx + name; };
                t.trigger_enabled = get_bool(sec, k("trigger_enabled").c_str(), t.trigger_enabled);
                t.trigger_mode = static_cast<int>(get_double(sec, k("trigger_mode").c_str(), t.trigger_mode));
                t.trigger_snap_px_per_count = get_double(sec, k("trigger_snap_px_per_count").c_str(), t.trigger_snap_px_per_count);
                t.trigger_snap_max_counts = static_cast<int>(get_double(sec, k("trigger_snap_max_counts").c_str(), t.trigger_snap_max_counts));
                t.trigger_snap_tolerance_px = get_double(sec, k("trigger_snap_tolerance_px").c_str(), t.trigger_snap_tolerance_px);
                t.trigger_snap_counts_per_second = static_cast<int>(get_double(sec, k("trigger_snap_counts_per_second").c_str(), t.trigger_snap_counts_per_second));
                t.trigger_return_counts_per_second = static_cast<int>(get_double(sec, k("trigger_return_counts_per_second").c_str(), t.trigger_return_counts_per_second));
                t.trigger_return_y_percent = static_cast<int>(get_double(sec, k("trigger_return_y_percent").c_str(), t.trigger_return_y_percent));
                t.trigger_spin_counts_per_turn = static_cast<int>(get_double(sec, k("trigger_spin_counts_per_turn").c_str(), t.trigger_spin_counts_per_turn));
                t.trigger_spin_step_degrees = static_cast<int>(get_double(sec, k("trigger_spin_step_degrees").c_str(), t.trigger_spin_step_degrees));
                t.trigger_spin_step_ms = static_cast<int>(get_double(sec, k("trigger_spin_step_ms").c_str(), t.trigger_spin_step_ms));
                t.trigger_spin_hold_ms = static_cast<int>(get_double(sec, k("trigger_spin_hold_ms").c_str(), t.trigger_spin_hold_ms));
                t.trigger_spin_counts_per_second = static_cast<int>(get_double(sec, k("trigger_spin_counts_per_second").c_str(), t.trigger_spin_counts_per_second));
                t.trigger_spin_turns = static_cast<int>(get_double(sec, k("trigger_spin_turns").c_str(), t.trigger_spin_turns));
                t.trigger_snap_fire_hold_ms = static_cast<int>(get_double(sec, k("trigger_snap_fire_hold_ms").c_str(), t.trigger_snap_fire_hold_ms));
                t.trigger_snap_cooldown_ms = static_cast<int>(get_double(sec, k("trigger_snap_cooldown_ms").c_str(), t.trigger_snap_cooldown_ms));
                t.trigger_flash_disappear_ms = static_cast<int>(get_double(sec, k("trigger_flash_disappear_ms").c_str(), t.trigger_flash_disappear_ms));
                t.trigger_loss_delay_ms = static_cast<int>(get_double(sec, k("trigger_loss_delay_ms").c_str(), t.trigger_loss_delay_ms));
                t.trigger_fire_delay = static_cast<int>(get_double(sec, k("trigger_fire_delay").c_str(), t.trigger_fire_delay));
                t.trigger_reaction_delay_ms = std::clamp(get_long(sec, k("trigger_reaction_delay_ms").c_str(), 0), 0, 2000);
                t.trigger_prearm_enabled = get_bool(sec, k("trigger_prearm_enabled").c_str(), t.trigger_prearm_enabled);
                t.trigger_prearm_expand_percent = static_cast<int>(get_double(sec, k("trigger_prearm_expand_percent").c_str(), t.trigger_prearm_expand_percent));
                t.trigger_fire_duration = static_cast<int>(get_double(sec, k("trigger_fire_duration").c_str(), t.trigger_fire_duration));
                t.trigger_fire_mode = std::clamp(static_cast<int>(get_double(sec, k("trigger_fire_mode").c_str(), t.trigger_fire_duration > 0 ? 0 : 3)), -1, 3);
                t.trigger_fire_interval = static_cast<int>(get_double(sec, k("trigger_fire_interval").c_str(), t.trigger_fire_interval));
                t.trigger_y_percent = static_cast<int>(get_double(sec, k("trigger_y_percent").c_str(), t.trigger_y_percent));
                t.trigger_delay_jitter_ms = static_cast<int>(get_double(sec, k("trigger_delay_jitter_ms").c_str(), t.trigger_delay_jitter_ms));
                t.trigger_duration_jitter_ms = static_cast<int>(get_double(sec, k("trigger_duration_jitter_ms").c_str(), t.trigger_duration_jitter_ms));
                t.trigger_interval_jitter_ms = static_cast<int>(get_double(sec, k("trigger_interval_jitter_ms").c_str(), t.trigger_interval_jitter_ms));
                t.trigger_click_gap_ms = get_long(sec, k("trigger_click_gap_ms").c_str(), -1);
                t.trigger_click_gap_jitter_ms = get_long(sec, k("trigger_click_gap_jitter_ms").c_str(), -1);
                t.trigger_click_until_release = get_bool(sec, k("trigger_click_until_release").c_str(), false);
                t.trigger_switch_cooldown_ms = static_cast<int>(get_double(sec, k("trigger_switch_cooldown_ms").c_str(), t.trigger_switch_cooldown_ms));
                t.trigger_auto_scope = static_cast<int>(get_double(sec, k("trigger_auto_scope").c_str(), t.trigger_auto_scope));
                t.trigger_scope_delay_ms = static_cast<int>(get_double(sec, k("trigger_scope_delay_ms").c_str(), t.trigger_scope_delay_ms));
                t.trigger_auto_stop = static_cast<int>(get_double(sec, k("trigger_auto_stop").c_str(), t.trigger_auto_stop));
                t.trigger_stop_before_ms = static_cast<int>(get_double(sec, k("trigger_stop_before_ms").c_str(), t.trigger_stop_before_ms));
                t.trigger_stop_after_ms = static_cast<int>(get_double(sec, k("trigger_stop_after_ms").c_str(),
                    legacyStopAlias ? get_double(sec, "trigger_stop_ms", t.trigger_stop_after_ms) : t.trigger_stop_after_ms));
                t.trigger_stop_restore_ms = static_cast<int>(get_double(sec, k("trigger_stop_restore_ms").c_str(), t.trigger_stop_restore_ms));
                t.trigger_weapon_switch31 = get_bool(sec, k("trigger_weapon_switch31").c_str(), t.trigger_weapon_switch31);
                t.trigger_switch31_delay_ms = static_cast<int>(get_double(sec, k("trigger_switch31_delay_ms").c_str(), t.trigger_switch31_delay_ms));
                t.trigger_switch31_step_ms = static_cast<int>(get_double(sec, k("trigger_switch31_step_ms").c_str(), t.trigger_switch31_step_ms));
                t.trigger_priority_mode = static_cast<int>(get_double(sec, k("trigger_priority_mode").c_str(), t.trigger_priority_mode));
                t.trigger_min_zone_px = static_cast<int>(get_double(sec, k("trigger_min_zone_px").c_str(), t.trigger_min_zone_px));
                t.trigger_confirm_frames = static_cast<int>(get_double(sec, k("trigger_confirm_frames").c_str(), t.trigger_confirm_frames));
                t.trigger_burst_count = static_cast<int>(get_double(sec, k("trigger_burst_count").c_str(), t.trigger_burst_count));
            };
            hk.trigger_classes = parse_trigger_classes(get_string(sec, "trigger_classes", ""));
            TriggerParams primaryTrig = triggerParamsOf(hk);
            loadTriggerBank("", primaryTrig, true);
            applyTriggerParams(hk, primaryTrig);
            hk.secondary_trigger = primaryTrig;
            hk.secondary_trigger_custom = get_bool(sec, "secondary_trigger_custom", false);
            if (hk.secondary_trigger_custom)
                loadTriggerBank("secondary_", hk.secondary_trigger, false);

            hk.aim_path_mode = static_cast<int>(get_double(sec, "aim_path_mode", hk.aim_path_mode));
            hk.aim_path_influence = static_cast<int>(get_double(sec, "aim_path_influence", hk.aim_path_influence));
            hk.aim_path_bezier_cx1 = static_cast<float>(get_double(sec, "aim_path_bezier_cx1", hk.aim_path_bezier_cx1));
            hk.aim_path_bezier_cy1 = static_cast<float>(get_double(sec, "aim_path_bezier_cy1", hk.aim_path_bezier_cy1));
            hk.aim_path_bezier_cx2 = static_cast<float>(get_double(sec, "aim_path_bezier_cx2", hk.aim_path_bezier_cx2));
            hk.aim_path_bezier_cy2 = static_cast<float>(get_double(sec, "aim_path_bezier_cy2", hk.aim_path_bezier_cy2));
            hk.aim_path_random_amplitude = get_double(sec,"aim_path_random_amplitude",.12);
            hk.aim_path_wind_gravity = static_cast<float>(get_double(sec, "aim_path_wind_gravity", hk.aim_path_wind_gravity));
            hk.aim_path_wind_wind = static_cast<float>(get_double(sec, "aim_path_wind_wind", hk.aim_path_wind_wind));
            hk.aim_path_wind_step = static_cast<float>(get_double(sec, "aim_path_wind_step", hk.aim_path_wind_step));
            hk.aim_path_wind_distance = static_cast<float>(get_double(sec, "aim_path_wind_distance", hk.aim_path_wind_distance));
            hk.aim_path_wind_threshold = static_cast<int>(get_double(sec, "aim_path_wind_threshold", hk.aim_path_wind_threshold));
            {
                // 手绘曲线采样点。★ 空值/缺失 ⇒ 保持 nullptr (模式 2 会退化成直线)。
                const auto legacy = legacyCurves.find(sec);
                const std::string cs = legacy != legacyCurves.end() ? legacy->second :
                    get_string(sec, "aim_path_custom_samples", "");
                if (!cs.empty())
                {
                    auto samples = parse_custom_samples(cs);
                    if (!samples.empty())
                        hk.aim_path_custom_samples =
                            std::make_shared<const std::vector<float>>(std::move(samples));
                }
            }
            const std::string trainedField = get_string(
                sec, "aim_path_neural_trained", "");
            const bool legacyNeural = get_bool(sec, "aim_path_neural_enabled", false);
            hk.aim_path_neural_trained = trainedField.empty()
                ? legacyNeural : get_bool(sec, "aim_path_neural_trained", false);
            const double neuralExamples = get_double(sec, "aim_path_neural_examples", 0);
            hk.aim_path_neural_examples = std::isfinite(neuralExamples)
                ? static_cast<int>(std::clamp(neuralExamples, 0.0, 200.0)) : 0;
            hk.aim_path_neural_validation_rmse = static_cast<float>(get_double(
                sec, "aim_path_neural_validation_rmse", 0.0));
            hk.aim_path_neural_validation_p95 = static_cast<float>(get_double(
                sec, "aim_path_neural_validation_p95", 0.0));
            hk.aim_path_neural_slope_variation = static_cast<float>(get_double(
                sec, "aim_path_neural_slope_variation", 0.0));
            if (hk.aim_path_neural_trained)
            {
                const auto tokens = splitString(
                    get_string(sec, "aim_path_neural_weights", ""), ',');
                if (tokens.size() == hk.aim_path_neural_weights.size())
                {
                    for (size_t wi = 0; wi < tokens.size(); ++wi)
                    {
                        try
                        {
                            size_t parsed = 0;
                            const float value = std::stof(tokens[wi], &parsed);
                            if (parsed != tokens[wi].size() || !std::isfinite(value) ||
                                std::abs(value) > 20.0f)
                                throw std::invalid_argument("invalid neural weight");
                            hk.aim_path_neural_weights[wi] = value;
                        }
                        catch (...) { hk.aim_path_neural_trained = false; break; }
                    }
                }
                else hk.aim_path_neural_trained = false;
            }
            if (!hk.aim_path_neural_trained)
                hk.aim_path_neural_weights.fill(0.0f);
            else if (trainedField.empty() && legacyNeural && hk.aim_path_mode == 2)
                hk.aim_path_mode = 4; // 旧版神经网络挂在 Custom 模式下。

            for(int bank=0;bank<3;++bank){
                auto& store=hk.pid_parameters[bank];store.seed(hotkey_pid::active(hk,bank));
                for(int mode=0;mode<control::kPidAlgorithmCount;++mode){
                    const auto prefix="pid_parameters."+std::to_string(bank)+"."+std::to_string(mode)+".";
                    if(!get_bool(sec,(prefix+"present").c_str(),false))continue;
                    auto& parameters=store.algorithms[mode];parameters.algorithm=mode;
                    // Resolve missing Y fields from this bank's loaded X values,
                    // not from the seed copied before reading the bank.
                    parameters.ballisticStrengthY=parameters.ballisticMaxTimeMsY=parameters.ballisticMaxOffsetPercentY=-1;
                    parameters.ballisticRevision=1;
                    control::predictionFields(parameters.prediction,[&](const std::string& name,float& value,double low,double high){
                        const double read=get_double(sec,(prefix+"prediction."+name).c_str(),value);
                        if(std::isfinite(read)&&read>=low&&read<=high&&(name.rfind("x_",0)!=0||read==-1||read>=0)&&
                           (!control::predictionIntegerField(name)||std::floor(read)==read))value=float(read);
                    });
                    for(const auto& field:control::pidParameterFields){
                        const double value=get_double(sec,(prefix+field.name).c_str(),parameters.*field.member);
                        if(std::isfinite(value)&&value>=double(float(field.low))&&value<=double(float(field.high))&&
                           (std::string(field.name)!="motion_delay_ms"||value>=0||value==-1))parameters.*field.member=float(value);
                    }
                    parameters.segmentEnabled=get_bool(sec,(prefix+"segment_enabled").c_str(),parameters.segmentEnabled);
                    parameters=control::simpleBallisticProfile(parameters);
                    control::enforceBallisticGains(parameters);
                }
                const auto predictivePrefix="pid_parameters."+std::to_string(bank)+".4.present";
                if(!get_bool(sec,predictivePrefix.c_str(),false)){store.algorithms[4]=store.algorithms[1];store.algorithms[4].algorithm=4;}
                const int activeMode=hotkey_pid::active(hk,bank).algorithm;
                if((activeMode==3||activeMode==4) && get_bool(sec,("pid_parameters."+std::to_string(bank)+"."+std::to_string(activeMode)+".present").c_str(),false))
                    {control::enforceBallisticGains(store.algorithms[activeMode]);hotkey_pid::active(hk,bank)=store.algorithms[activeMode];}
                hotkey_pid::active(hk,bank).prediction=store.algorithms[control::cleanPidAlgorithm(hotkey_pid::active(hk,bank).algorithm)].prediction;
                store.remember(hotkey_pid::active(hk,bank));
                const auto ballisticPrefix="pid_parameters."+std::to_string(bank)+".3.present";
                if(!get_bool(sec,ballisticPrefix.c_str(),false)){
                    store.algorithms[3]=store.algorithms[1];store.algorithms[3].algorithm=3;control::enforceBallisticGains(store.algorithms[3]);
                }
            }
            if(get_long(sec,"pid_algorithms_version",0)<4)hotkey_pid::promoteClassic(hk);
            hotkey_pid::promoteRetired(hk);
            hotkeys.push_back(std::move(hk));
        }

        if (hotkeys.empty())
        {
            HotkeyProfile hk;
            apply_default_hotkey(hk);
            hotkeys.push_back(std::move(hk));
        }
    }

    // Earlier files selected a shared weapon profile by index. Copy the effective settings
    // once so changing any hotkey or class can never modify another hotkey's trajectory.
    const auto recoilSettingsVersion = get_long("", "recoil_settings_version", 0);
    if (recoilSettingsVersion < 1) {
        for (auto& hk : hotkeys) {
            AimpointRecoilProfile old{"", aimpoint_recoil_speed_px_s, aimpoint_recoil_max_px,
                    aimpoint_recoil_angle_deg, aimpoint_recoil_reset_on_target,
                    aimpoint_recoil_fire_key, aimpoint_recoil_curve};
            hk.recoilOverrides.try_emplace(std::make_pair(0,-1), std::move(old));
        }
    }
    if (recoilSettingsVersion < 2) {
        for (const auto& hotkey : hotkeys) {
            for (const auto& [binding, saved] : hotkey.recoilOverrides) {
                if (saved.steps.empty() || aimpoint_recoil_profiles.size() >= AimpointRecoilProfile::MaxProfiles ||
                    std::any_of(aimpoint_recoil_profiles.begin(), aimpoint_recoil_profiles.end(),
                        [&](const auto& profile) { return profile.steps == saved.steps; })) continue;
                AimpointRecoilProfile profile;
                profile.name = hotkey.name + u8" · 迁移弹道 " + std::to_string(aimpoint_recoil_profiles.size()+1);
                profile.steps = saved.steps;
                aimpoint_recoil_profiles.push_back(std::move(profile));
            }
        }
    }
    if (recoilSettingsVersion < 4) {
        std::string plan;
        std::map<std::string, BallisticBinding> defaults;
        if (!recoil_builtin_path.empty()) plan = "b:" + recoil_builtin_path;
        else if (aimpoint_recoil_active_profile > 0)
            plan = "c:" + std::to_string(aimpoint_recoil_active_profile);
        for (size_t i = 0; i < aimpoint_recoil_profiles.size(); ++i) {
            const auto& profile = aimpoint_recoil_profiles[i];
            const auto& link = profile.link;
            if (!profile.steps.empty() && (!link.on.empty() || !link.off.empty() || !link.toggle.empty()))
                defaults["c:" + std::to_string(i + 1)].link = link;
        }
        if (recoilSettingsVersion == 3) {
            const int count = std::clamp(get_long("", "recoil_binding_count", 0), 0, 1024);
            for (int i = 1; i <= count; ++i) {
                const auto section = "ballistic_binding." + std::to_string(i);
                const auto id = ballisticId(get_string(section.c_str(), "id", ""));
                if (id.empty()) continue;
                if (plan.empty() && get_bool(section.c_str(), "active", false)) plan = id;
                defaults.insert_or_assign(id, loadBallisticBinding(section.c_str()));
            }
        }
        for (auto& hotkey : hotkeys) {
            hotkey.ballistic_plan = plan;
            hotkey.ballistic_bindings = defaults;
        }
    }

    active_hotkey_group = get_string("", "active_hotkey_group", u8"\xe9\xbb\x98\xe8\xae\xa4");

    {
        bool matched = false;
        for (const auto& hk : hotkeys)
            if (hk.group == active_hotkey_group) { matched = true; break; }
        if (!matched && !hotkeys.empty())
            active_hotkey_group = hotkeys[0].group;
    }

    auto clamp_target_fields = [](HotkeyProfile& hk) {

        for (auto& ac : hk.aim_classes)
        {
            ac.y_offset = std::clamp(ac.y_offset, -1.0f, 3.0f);
            ac.y_offset_max = std::clamp(ac.y_offset_max, -1.0f, 3.0f);
            if (ac.y_offset > ac.y_offset_max)
                std::swap(ac.y_offset, ac.y_offset_max);
            ac.x_offset = std::clamp(ac.x_offset, 0.0f, 1.0f);
            ac.x_offset_max = std::clamp(ac.x_offset_max, 0.0f, 1.0f);
            if (ac.x_offset > ac.x_offset_max)
                std::swap(ac.x_offset, ac.x_offset_max);
            ac.min_conf = std::clamp(ac.min_conf, 0.0f, 1.0f);
        }

        hk.scope_ctl_enabled = std::clamp(hk.scope_ctl_enabled, 0, 1);

        hk.ctl_y_offset = std::clamp(hk.ctl_y_offset, -1.0, 3.0);
        hk.ctl_y_offset_max = std::clamp(hk.ctl_y_offset_max, -1.0, 3.0);
        if (hk.ctl_y_offset > hk.ctl_y_offset_max)
            std::swap(hk.ctl_y_offset, hk.ctl_y_offset_max);
        hk.ctl_x_offset = std::clamp(hk.ctl_x_offset, 0.0, 1.0);
        hk.ctl_x_offset_max = std::clamp(hk.ctl_x_offset_max, 0.0, 1.0);
        if (hk.ctl_x_offset > hk.ctl_x_offset_max)
            std::swap(hk.ctl_x_offset, hk.ctl_x_offset_max);


        auto clampTrigger = [](TriggerParams& t) {
            t.trigger_mode = std::clamp(t.trigger_mode, 0, 2);
            t.trigger_snap_px_per_count = std::isfinite(t.trigger_snap_px_per_count)
                ? std::clamp(t.trigger_snap_px_per_count, 0.05, 50.0) : 1.0;
            t.trigger_snap_max_counts = std::clamp(t.trigger_snap_max_counts, 1, 500);
            t.trigger_snap_tolerance_px = std::isfinite(t.trigger_snap_tolerance_px)
                ? std::clamp(t.trigger_snap_tolerance_px, 1.0, 30.0) : 3.0;
            t.trigger_snap_counts_per_second = std::clamp(t.trigger_snap_counts_per_second, 50, 20000);
            t.trigger_return_counts_per_second = std::clamp(t.trigger_return_counts_per_second, 2000, 40000);
            t.trigger_return_y_percent = std::clamp(t.trigger_return_y_percent, 0, 150);
            t.trigger_spin_counts_per_turn = std::clamp(t.trigger_spin_counts_per_turn, 100, 200000);
            t.trigger_spin_step_degrees = std::clamp(t.trigger_spin_step_degrees, 1, 180);
            t.trigger_spin_step_ms = std::clamp(t.trigger_spin_step_ms, 10, 1000);
            t.trigger_spin_hold_ms = std::clamp(t.trigger_spin_hold_ms, 0, 10000);
            t.trigger_spin_counts_per_second = std::clamp(t.trigger_spin_counts_per_second, 500, 200000);
            t.trigger_spin_turns = std::clamp(t.trigger_spin_turns, 1, 10);
            t.trigger_snap_fire_hold_ms = std::clamp(t.trigger_snap_fire_hold_ms, 20, 2000);
            t.trigger_snap_cooldown_ms = std::clamp(t.trigger_snap_cooldown_ms, 1, 2000);
            t.trigger_flash_disappear_ms = std::clamp(t.trigger_flash_disappear_ms, 0, 2000);
            t.trigger_fire_delay = std::max(0, t.trigger_fire_delay);
            t.trigger_reaction_delay_ms = std::clamp(t.trigger_reaction_delay_ms, 0, 2000);
            t.trigger_prearm_expand_percent = std::clamp(t.trigger_prearm_expand_percent, 0, 300);
            t.trigger_fire_duration = std::max(0, t.trigger_fire_duration);
            t.trigger_fire_mode = std::clamp(t.trigger_fire_mode, -1, 3);
            t.trigger_fire_interval = std::max(0, t.trigger_fire_interval);
            t.trigger_delay_jitter_ms = std::max(0, t.trigger_delay_jitter_ms);
            t.trigger_duration_jitter_ms = std::max(0, t.trigger_duration_jitter_ms);
            t.trigger_interval_jitter_ms = std::max(0, t.trigger_interval_jitter_ms);
            t.trigger_click_gap_ms = std::clamp(t.trigger_click_gap_ms, -1, 2000);
            t.trigger_click_gap_jitter_ms = std::clamp(t.trigger_click_gap_jitter_ms, -1, 500);
            t.trigger_switch_cooldown_ms = std::max(0, t.trigger_switch_cooldown_ms);
            t.trigger_loss_delay_ms = std::clamp(t.trigger_loss_delay_ms, 0, 1000);
            t.trigger_scope_delay_ms = std::max(0, t.trigger_scope_delay_ms);
            t.trigger_y_percent = std::clamp(t.trigger_y_percent, 10, 1000);
            if (t.trigger_auto_scope == 3) t.trigger_auto_scope = 0;
            t.trigger_auto_scope = std::clamp(t.trigger_auto_scope, 0, 4);
            t.trigger_auto_stop = std::clamp(t.trigger_auto_stop, 0, 3);
            t.trigger_stop_before_ms = std::clamp(t.trigger_stop_before_ms, 0, 1000);
            t.trigger_stop_after_ms = std::clamp(t.trigger_stop_after_ms, 0, 1000);
            t.trigger_stop_restore_ms = std::clamp(t.trigger_stop_restore_ms, 0, 2000);
            t.trigger_switch31_delay_ms = std::clamp(t.trigger_switch31_delay_ms, 0, 2000);
            t.trigger_switch31_step_ms = std::clamp(t.trigger_switch31_step_ms, 5, 100);
            t.trigger_priority_mode = std::clamp(t.trigger_priority_mode, 0, 1);
            t.trigger_min_zone_px = std::clamp(t.trigger_min_zone_px, 0, 100);
            t.trigger_confirm_frames = std::clamp(t.trigger_confirm_frames, 1, 5);
            t.trigger_burst_count = std::clamp(t.trigger_burst_count, 1, 10);
        };
        auto primaryTrigger = triggerParamsOf(hk);
        clampTrigger(primaryTrigger);
        applyTriggerParams(hk, primaryTrigger);
        if (hk.secondary_trigger_custom)
            clampTrigger(hk.secondary_trigger);
        else
            hk.secondary_trigger = primaryTrigger;

        hk.aim_path_mode = std::clamp(hk.aim_path_mode, 0, 5);
        hk.aim_path_random_amplitude = std::isfinite(hk.aim_path_random_amplitude)?std::clamp(hk.aim_path_random_amplitude,0.,.5):.12;
        hk.aim_path_neural_examples = std::clamp(hk.aim_path_neural_examples, 0, 200);
        if (!std::isfinite(hk.aim_path_neural_validation_rmse) ||
            hk.aim_path_neural_validation_rmse < 0.0f)
            hk.aim_path_neural_validation_rmse = 0.0f;
        if (!std::isfinite(hk.aim_path_neural_validation_p95) ||
            hk.aim_path_neural_validation_p95 < 0.0f)
            hk.aim_path_neural_validation_p95 = 0.0f;
        if (!std::isfinite(hk.aim_path_neural_slope_variation) ||
            hk.aim_path_neural_slope_variation < 0.0f)
            hk.aim_path_neural_slope_variation = 0.0f;
        hk.aim_path_influence = std::clamp(hk.aim_path_influence, 0, 100);
        hk.aim_path_bezier_cx1 = std::clamp(hk.aim_path_bezier_cx1, 0.0f, 1.0f);
        hk.aim_path_bezier_cx2 = std::clamp(hk.aim_path_bezier_cx2, 0.0f, 1.0f);
        hk.aim_path_bezier_cy1 = std::clamp(hk.aim_path_bezier_cy1, -1.0f, 1.0f);
        hk.aim_path_bezier_cy2 = std::clamp(hk.aim_path_bezier_cy2, -1.0f, 1.0f);
        hk.aim_path_wind_gravity = std::clamp(hk.aim_path_wind_gravity, 0.1f, 100.0f);
        hk.aim_path_wind_wind    = std::clamp(hk.aim_path_wind_wind, 0.0f, 100.0f);
        hk.aim_path_wind_step    = std::clamp(hk.aim_path_wind_step, 1.0f, 200.0f);
        hk.aim_path_wind_distance = std::clamp(hk.aim_path_wind_distance, 1.0f, 200.0f);
        hk.aim_path_wind_threshold = std::max(0, hk.aim_path_wind_threshold);
    };
    for (auto& hk : hotkeys)
        clamp_target_fields(hk);

    // Preserve configured legacy secondary settings as a complete, editable
    // profile. Saving activation_key (even empty) makes this migration one-shot.
    for (size_t index : legacySecondaryProfiles) {
        auto& main = hotkeys[index];
        if (main.keys.empty() || main.primary_select_key.empty() || main.secondary_select_key.empty() ||
            main.primary_select_key == main.secondary_select_key) continue;
        const auto& a = main.recovered_pid;
        const auto& b = main.recovered_secondary_pid;
        const bool different = a.kpX != b.kpX || a.kiX != b.kiX || a.kdX != b.kdX ||
            a.kpY != b.kpY || a.kiY != b.kiY || a.kdY != b.kdY ||
            a.followX != b.followX || a.followY != b.followY || a.leadHalfBox != b.leadHalfBox ||
            a.deadzoneX != b.deadzoneX || a.deadzoneY != b.deadzoneY ||
            a.hardDeadzoneX != b.hardDeadzoneX || a.hardDeadzoneY != b.hardDeadzoneY ||
            a.feedforwardX != b.feedforwardX || a.feedforwardY != b.feedforwardY ||
            a.smoothMaxPixel != b.smoothMaxPixel || a.segmentEnabled != b.segmentEnabled ||
            a.segment != b.segment;
        if (!different && !main.secondary_trigger_custom) continue;
        HotkeyProfile secondary = main;
        main.activation_key = main.primary_select_key;
        main.activation_selected = true;
        secondary.name += u8" · 备用";
        secondary.activation_key = main.secondary_select_key;
        secondary.activation_selected = false;
        secondary.recovered_pid = main.recovered_secondary_pid;
        secondary.pid_parameters={};
        if (main.secondary_trigger_custom) applyTriggerParams(secondary, main.secondary_trigger);
        hotkeys.push_back(std::move(secondary));
    }

    static const std::unordered_set<std::string> kAllowedAimKeys = {
        "None", "LeftMouseButton", "RightMouseButton",
        "MiddleMouseButton", "X1MouseButton", "X2MouseButton",
        // 滚轮上/下：触发按键、组合第二键都可以选。读取靠本机滚轮钩子
        // （macros::wheelKeyId），没有 HID 码，所以必须显式放行。
        "WheelUp", "WheelDown",
    };
    for (auto& hk : hotkeys)
    {
        for (auto& k : hk.keys)
        {
            if (kAllowedAimKeys.find(k) == kAllowedAimKeys.end() && macros::hidKey(k) == 0)
                k = "None";
        }
        if (hk.keys.empty())
            hk.keys.push_back("None");
    }

    return true;
}

void Config::retargetConfigPath(const std::string& filename)
{
    const std::string target = filename.empty() ? "config.ini" : filename;
    std::error_code absEc;
    const std::filesystem::path absPath =
        std::filesystem::absolute(std::filesystem::u8path(target), absEc);
    config_path = absEc ? target : absPath.u8string();
}

bool Config::saveConfig(const std::string& filename)
{
    std::string target = filename.empty() ? "config.ini" : filename;
    if (target == "config.ini" && !config_path.empty())
        target = config_path;

    std::filesystem::path targetPath = std::filesystem::u8path(target);
    std::error_code mkEc;
    if (targetPath.has_parent_path())
        std::filesystem::create_directories(targetPath.parent_path(), mkEc);

    std::ofstream file(targetPath.wstring().c_str(), std::ios::out | std::ios::trunc);
    if (!file.is_open())
    {
        DWORD winErr = ::GetLastError();
        std::cerr << "[Config] Error opening config for writing: " << target
                  << " (errno=" << errno << ", GetLastError=" << winErr << ")" << std::endl;
        return false;
    }

    file << "# Apotheosis configuration.\n";
    file << "# Generated automatically; hand-edit with care.\n\n";

    file << u8"# Capture  (只有「采集卡」一种方式; 参数必须来自设备真实能力探测,\n"
            u8"# 组合对不上会直接报错, 不做任何替换)\n"
        << "capture_device = " << capture_device << "\n"
        << "capture_source = " << capture_source << "\n"
        << "capture_device_api = " << capture_device_api << "\n"
        << "capture_stream_url = " << capture_stream_url << "\n"
        << "capture_ndi_source = " << capture_ndi_source << "\n"
        << "capture_l2_device = " << capture_l2_device << "\n"
        << "capture_dxgi_output = " << capture_dxgi_output << "\n"
        << "capture_wgc_target = " << capture_wgc_target << "\n"
        << "capture_format = " << capture_format << "\n"
        << "capture_width = " << capture_width << "\n"
        << "capture_height = " << capture_height << "\n"
        << "capture_fps = " << capture_fps << "\n"
        << "capture_gpu_decode = " << to_bool_str(capture_gpu_decode) << "\n"
        << "capture_nv12_direct = " << to_bool_str(capture_nv12_direct) << "\n"
        << "crosshair_inference_overlap = " << to_bool_str(crosshair_inference_overlap) << "\n"
        << "detection_resolution = " << detection_resolution << "\n"
        << "adaptive_inference_size = " << adaptive_inference_size << "\n"
        << "circle_mask = " << to_bool_str(circle_mask) << "\n\n";

    file << "# Hardware / input device\n"
        << "# MAKCU | MAKCUNEW | KMBOXNET | FERRUM | DHZBOX_MINI | WINDOWS | CAT | CPBOX | PNA | JANUS | OLIVERBOX\n"
        << "input_method = " << input_method << "\n"
        << "makcu_baudrate = " << makcu_baudrate << "\n"
        << "makcu_port = " << makcu_port << "\n"
        << "makcu_new_baudrate = " << makcu_new_baudrate << "\n"
        << "makcu_new_port = " << makcu_new_port << "\n"
        << "makcu_new_baudrate_kbd = " << makcu_new_baudrate_kbd << "\n"
        << "makcu_new_port_kbd = " << makcu_new_port_kbd << "\n"
        << "# KMBox Net: 三个值照抄盒子屏幕上显示的 ip / port / uuid\n"
        << "kmbox_net_ip = " << kmbox_net_ip << "\n"
        << "kmbox_net_port = " << kmbox_net_port << "\n"
        << "kmbox_net_uuid = " << kmbox_net_uuid << "\n"
        << "ferrum_port = " << ferrum_port << "\n"
        << "ferrum_baudrate = " << ferrum_baudrate << "\n"
        << "janus_transport = " << janus_transport << "\n"
        << "janus_ip = " << janus_ip << "\n"
        << "janus_ip_port = " << janus_ip_port << "\n"
        << "janus_port = " << janus_port << "\n"
        << "janus_baudrate = " << janus_baudrate << "\n"
        << "# 板子侧参数：连上时自动下发（janus_apply_on_connect=0 可关掉）\n"
        << "# janus_pass_mode: 0 键鼠都透传 | 1 只键盘 | 2 只鼠标 | 3 都不透传\n"
        << "# janus_rate: 0=1K 1=2K 2=4K 3=8K（改这个会让被控机重新枚举一次）\n"
        << "janus_pass_mode = " << janus_pass_mode << "\n"
        << "# janus_mode: 0 性能模式(8K 合并, 注入延迟最低) | 1 透传模式(描述符保真, 节奏跟随真设备)\n"
        << "#   切换模式会改描述符 -> 被控机重新枚举(约 20ms 断流), 请在游戏外切换\n"
        << "janus_mode = " << janus_mode << "\n"
        << "janus_gamepad_config = " << janus_gamepad_config << "\n"
        << "janus_mode_hotkey = " << janus_mode_hotkey << "\n"
        << "janus_pause_aim_when_swapped = " << janus_pause_aim_when_swapped << "\n"
        << "janus_rate = " << janus_rate << "\n"
        << "janus_smooth = " << janus_smooth << "\n"
        << "janus_smooth_steps = " << janus_smooth_steps << "\n"
        << "janus_smooth_maxstep = " << janus_smooth_maxstep << "\n"
        << "janus_identity_clone = " << janus_identity_clone << "\n"
        << "janus_inject_timeout_ms = " << janus_inject_timeout_ms << "\n"
        << "janus_kbd_hold_ms = " << janus_kbd_hold_ms << "\n"
        << "janus_apply_on_connect = " << janus_apply_on_connect << "\n"
        << "janus_auto_reconnect = " << janus_auto_reconnect << "\n"
        << "secondary.enabled = " << secondary_box.enabled << "\n"
        << "secondary.method = " << secondary_box.method << "\n"
        << "secondary.port = " << secondary_box.port << "\n"
        << "secondary.baud = " << secondary_box.baud << "\n"
        << "secondary.ip = " << secondary_box.ip << "\n"
        << "secondary.udp_port = " << secondary_box.udp_port << "\n"
        << "secondary.uuid = " << secondary_box.uuid << "\n"
        << "secondary.monitor_port = " << secondary_box.monitor_port << "\n"
        << "secondary.key = " << secondary_box.key << "\n"
        << "secondary.janus_transport = " << secondary_box.janus_transport << "\n"
        << "secondary.janus_ip = " << secondary_box.janus_ip << "\n"
        << "secondary.janus_ip_port = " << secondary_box.janus_ip_port << "\n"
        << "secondary.janus_port = " << secondary_box.janus_port << "\n"
        << "secondary.janus_baudrate = " << secondary_box.janus_baudrate << "\n"
        << "secondary.janus_pass_mode = " << secondary_box.janus_pass_mode << "\n"
        << "secondary.janus_mode = " << secondary_box.janus_mode << "\n"
        << "secondary.janus_gamepad_config = " << secondary_box.janus_gamepad_config << "\n"
        << "secondary.janus_mode_hotkey = " << secondary_box.janus_mode_hotkey << "\n"
        << "secondary.janus_pause_aim_when_swapped = " << secondary_box.janus_pause_aim_when_swapped << "\n"
        << "secondary.janus_rate = " << secondary_box.janus_rate << "\n"
        << "secondary.janus_smooth = " << secondary_box.janus_smooth << "\n"
        << "secondary.janus_smooth_steps = " << secondary_box.janus_smooth_steps << "\n"
        << "secondary.janus_smooth_maxstep = " << secondary_box.janus_smooth_maxstep << "\n"
        << "secondary.janus_identity_clone = " << secondary_box.janus_identity_clone << "\n"
        << "secondary.janus_inject_timeout_ms = " << secondary_box.janus_inject_timeout_ms << "\n"
        << "secondary.janus_kbd_hold_ms = " << secondary_box.janus_kbd_hold_ms << "\n"
        << "secondary.janus_apply_on_connect = " << secondary_box.janus_apply_on_connect << "\n"
        << "cpbox_port = " << cpbox_port << "\n"
        << "pna_port = " << pna_port << "\n"
        << "# P&A PRO: 只支持 115200 / 500000 / 1000000 / 2000000 / 4000000 / 8000000\n"
        << "pna_baudrate = " << pna_baudrate << "\n"
        << "cat_ip = " << cat_ip << "\n"
        << "cat_port = " << cat_port << "\n"
        << "cat_uuid = " << cat_uuid << "\n"
        << "cat_monitor_port = " << cat_monitor_port << "\n"
        << "dhzbox_ip = " << dhzbox_ip << "\n"
        << "dhzbox_port = " << dhzbox_port << "\n"
        << "dhzbox_key = " << dhzbox_key << "\n\n";

    file << "# AI\n"
        << "ai_model = " << ai_model << "\n"
        << std::fixed << std::setprecision(2)
        << "confidence_threshold = " << confidence_threshold << "\n"
        << "nms_threshold = " << nms_threshold << "\n"
        << "small_target_enabled = " << to_bool_str(small_target_enabled) << "\n"
        << std::setprecision(3)
        << "small_target_area_frac = " << small_target_area_frac << "\n"
        << std::setprecision(2)
        << "small_target_confidence = " << small_target_confidence << "\n"
        << std::setprecision(0)
        << "fixed_input_size = " << to_bool_str(fixed_input_size) << "\n"
        << "# 引擎精度: fp16 | int8  (int8 需要校准图集; 改完必须删旧 .engine)\n"
        << "engine_precision = " << engine_precision << "\n"
        << "int8_calib_dir = " << int8_calib_dir << "\n"
        << "int8_calib_images = " << int8_calib_images << "\n\n";

    file << "# CUDA / system\n"
        << "use_cuda_graph = " << to_bool_str(use_cuda_graph) << "\n"
        << "use_spin_wait_sync = " << to_bool_str(use_spin_wait_sync) << "\n"
        << "spin_wait_timeout_ms = " << spin_wait_timeout_ms << "\n"
        << "use_process_boost = " << to_bool_str(use_process_boost) << "\n"
        << "use_mmcss = " << to_bool_str(use_mmcss) << "\n"
        << "mmcss_task_name = " << mmcss_task_name << "\n"
        << "gpuMemoryReserveMB = " << gpuMemoryReserveMB << "\n"
        << "enableGpuExclusiveMode = " << to_bool_str(enableGpuExclusiveMode) << "\n"
        << "cpuCoreReserveCount = " << cpuCoreReserveCount << "\n"
        << "systemMemoryReserveMB = " << systemMemoryReserveMB << "\n\n";

    file << "# Replay\n"
        << "replay_record_enabled = " << to_bool_str(replay_record_enabled) << "\n"
        << "replay_seconds = " << replay_seconds << "\n"
        << "replay_playback_speed = " << replay_playback_speed << "\n\n";

    file << "# Crosshair color detector (palette + ROI; per-hotkey toggle lives on each [hotkey.N])\n"
        << "crosshair_algorithm = " << crosshair_algorithm << "\n"
        << "crosshair_full_range = " << to_bool_str(crosshair_full_range) << "\n"
        << "crosshair_template_enabled = " << to_bool_str(crosshair_template_enabled) << "\n"
        << "crosshair_template_ids = " << crosshair_template_ids << "\n"
        << std::setprecision(4) << "crosshair_template_scale = " << crosshair_template_scale << "\n" << std::setprecision(0)
        << "crosshair_optimization_enabled = " << to_bool_str(crosshair_optimization_enabled) << "\n"
        << "crosshair_activation_delay_ms = " << crosshair_activation_delay_ms << "\n"
        << "crosshair_force_new_result = " << to_bool_str(crosshair_force_new_result) << "\n"
        << "crosshair_require_same_frame = " << to_bool_str(crosshair_require_same_frame) << "\n"
        << "crosshair_cache_frames = " << crosshair_cache_frames << "\n"
        << "crosshair_frequency_enabled = " << to_bool_str(crosshair_frequency_enabled) << "\n"
        << std::setprecision(2)
        << "crosshair_frequency_multiplier = " << crosshair_frequency_multiplier << "\n"
        << std::setprecision(0)
        << "crosshair_rect_w = "          << crosshair_rect_w          << "\n"
        << "crosshair_rect_h = "          << crosshair_rect_h          << "\n"
        << "crosshair_offset_y = "        << crosshair_offset_y        << "\n"
        << "crosshair_max_deviation_x_percent = " << crosshair_max_deviation_x_percent << "\n"
        << "crosshair_max_deviation_y_percent = " << crosshair_max_deviation_y_percent << "\n"
        << "crosshair_min_pixel_count = " << crosshair_min_pixel_count << "\n"
        << "crosshair_close_radius = "    << crosshair_close_radius    << "\n"
        << "crosshair_class_id = "        << crosshair_class_id        << "\n"
        << std::fixed << std::setprecision(2)
        << "crosshair_class_offset_x = "  << crosshair_class_offset_x  << "\n"
        << "crosshair_class_offset_y = "  << crosshair_class_offset_y  << "\n"
        << std::setprecision(3)
        << "crosshair_class_min_conf = "  << crosshair_class_min_conf  << "\n"
        << std::setprecision(0)
        << "crosshair_class_fov_w = "     << crosshair_class_fov_w     << "\n"
        << "crosshair_class_fov_h = "     << crosshair_class_fov_h     << "\n"
        << "crosshair_class_color_enhance = " << to_bool_str(crosshair_class_color_enhance) << "\n"
        << std::fixed << std::setprecision(1)
        << "recoil_settings_version = 4\n"
        << "recoil_global_enabled = " << to_bool_str(recoil_global_enabled) << "\n"
        << "recoil_require_aim_trigger = " << to_bool_str(recoil_require_aim_trigger) << "\n"
        << "recoil_global_input = " << recoil_global_input << "\n"
        << "recoil_builtin_path = " << recoil_builtin_path << "\n"
        << "recoil_global_all_keys = " << to_bool_str(recoil_global_all_keys) << "\n"
        << "recoil_link_enabled = " << to_bool_str(recoil_link_enabled) << "\n"
        << "recoil_master_active = " << to_bool_str(recoil_link_master_active) << "\n"
        << "recoil_link_armed = " << to_bool_str(recoil_link_armed) << "\n"
        << "recoil_master_on = " << recoil_master_on << "\nrecoil_master_off = " << recoil_master_off
        << "\nrecoil_pause_keys = " << joinStrings(recoil_pause_keys) << "\n"
        << "aimpoint_recoil_speed_px_s = " << aimpoint_recoil_speed_px_s << "\n"
        << "aimpoint_recoil_max_px = " << aimpoint_recoil_max_px << "\n"
        << "aimpoint_recoil_angle_deg = " << aimpoint_recoil_angle_deg << "\n"
        << "aimpoint_recoil_reset_on_target = " << to_bool_str(aimpoint_recoil_reset_on_target) << "\n"
        << "aimpoint_recoil_fire_key = " << aimpoint_recoil_fire_key << "\n"
        << "aimpoint_recoil_curve = " << serialize_recoil_curve(aimpoint_recoil_curve) << "\n"
        << "aimpoint_recoil_profile_count = " << aimpoint_recoil_profiles.size() << "\n"
        << "ballistic_builtin_edit_count = " << ballistic_builtin_edits.size() << "\n"
        << "aimpoint_recoil_active_profile = " << aimpoint_recoil_active_profile << "\n"
        << "ff_calibration_key = " << ff_calibration_key << "\n"
        << std::setprecision(3)
        << "laser_rect_w = " << laser_rect_w << "\n"
        << "laser_rect_h = " << laser_rect_h << "\n"
        << "laser_center_x = " << laser_center_x << "\n"
        << "laser_center_y = " << laser_center_y << "\n"
        << "laser_target_center_x = " << laser_target_center_x << "\n"
        << "laser_target_center_y = " << laser_target_center_y << "\n"
        << "laser_target_rect_w = " << laser_target_rect_w << "\n"
        << "laser_target_rect_h = " << laser_target_rect_h << "\n"
        << "laser_min_pixel_count = " << laser_min_pixel_count << "\n"
        << "laser_close_radius = " << laser_close_radius << "\n"
        << "laser_min_elongation = " << laser_min_elongation << "\n"
        << "laser_smooth = " << laser_smooth << "\n\n";

    file << "# Debug\n"
        << "show_window = " << to_bool_str(show_window) << "\n"
        << "show_deadzone = " << to_bool_str(show_deadzone) << "\n"
        << "show_percent_deadzone = " << to_bool_str(show_percent_deadzone) << "\n"
        << "show_preview_status_text = " << to_bool_str(show_preview_status_text) << "\n"
        << "show_fps = " << to_bool_str(show_fps) << "\n"
        << "screenshot_button = " << joinStrings(screenshot_button) << "\n"
        << "screenshot_delay = " << screenshot_delay << "\n"
        << "verbose = " << to_bool_str(verbose) << "\n\n";

    file << "# Auto capture (data collection harness)\n"
        << "auto_capture_enabled = "    << to_bool_str(auto_capture_enabled) << "\n"
        << "auto_capture_trigger_only = " << to_bool_str(auto_capture_trigger_only) << "\n"
        << "auto_capture_aim_only = " << to_bool_str(auto_capture_aim_only) << "\n"
        << "auto_capture_format = " << auto_capture_format << "\n"
        << "auto_capture_quality = " << auto_capture_quality << "\n"
        << "auto_capture_use_high = "   << to_bool_str(auto_capture_use_high) << "\n"
        << "auto_capture_high_conf = "  << auto_capture_high_conf << "\n"
        << "auto_capture_use_low = "    << to_bool_str(auto_capture_use_low) << "\n"
        << "auto_capture_low_conf = "   << auto_capture_low_conf << "\n"
        << "auto_capture_min_conf = "   << auto_capture_min_conf << "\n"
        << "auto_capture_max_conf = "   << auto_capture_max_conf << "\n"
        << "auto_capture_on_detection = " << to_bool_str(auto_capture_on_detection) << "\n"
        << "auto_capture_any_detection = "  << to_bool_str(auto_capture_any_detection)  << "\n"
        << "auto_capture_cooldown_ms = " << auto_capture_cooldown_ms << "\n"
        << "auto_capture_force_all = " << to_bool_str(auto_capture_force_all) << "\n"
        << "disk_logs_enabled = " << to_bool_str(disk_logs_enabled) << "\n"
        << "optic_auto_enabled = " << to_bool_str(optic_auto_enabled) << "\n"
        << "optic_ads_key_enabled = " << to_bool_str(optic_ads_key_enabled) << "\n"
        << "optic_ads_key_toggle = " << to_bool_str(optic_ads_key_toggle) << "\n"
        << "optic_ads_key = " << optic_ads_key << "\n"
        << "optic_zoom_listener_enabled = " << to_bool_str(optic_zoom_listener_enabled) << "\n"
        << "optic_zoom_key = " << optic_zoom_key << "\n"
        << "optic_zoom_reset_key = " << optic_zoom_reset_key << "\n"
        << "auto_capture_force_keys = " << joinStrings(auto_capture_force_keys) << "\n"
        << "auto_capture_output_dir = " << auto_capture_output_dir << "\n"
        << "auto_capture_save_label = " << to_bool_str(auto_capture_save_label) << "\n"
        << "auto_capture_profile_subdir = " << to_bool_str(auto_capture_profile_subdir) << "\n"
        << "auto_capture_date_subdir = " << to_bool_str(auto_capture_date_subdir) << "\n"
        << "auto_capture_excluded_classes = ";
    for(size_t i=0;i<auto_capture_excluded_classes.size();++i){if(i)file<<',';file<<auto_capture_excluded_classes[i];}
    file << "\n\n";

    file << "# Auto flash: percent of the full detection frame area\n"
         << "auto_flash_enabled = " << to_bool_str(auto_flash_enabled) << "\n"
         << "auto_flash_press_ms = " << auto_flash_press_ms << "\n"
         << "auto_flash_cooldown_ms = " << auto_flash_cooldown_ms << "\n"
         << "auto_flash_confirmation_ms = " << auto_flash_confirmation_ms << "\n"
         << "auto_flash_area_percent = " << auto_flash_area_percent << "\n"
         << "auto_flash_mode = " << auto_flash_mode << "\n"
         << "auto_flash_distance_meters = " << auto_flash_distance_meters << "\n"
         << "auto_flash_distance_rules = " << runtime::joinAutoFlashRules(auto_flash_distance_rules,true) << "\n"
         << "# 按瞄准类别单独设的阈值：\"类别:面积%;类别:面积%\"；空 = 全部用上面的全局值\n"
         << "auto_flash_rules = " << runtime::joinAutoFlashRules(auto_flash_rules) << "\n"
         << "auto_flash_key = " << auto_flash_key << "\n\n";

    file << "# Legacy Lua fields retained for configuration compatibility.\n"
            "# Visual macros use [macro_editor] and [macro.N] below.\n"
        << "macro_enabled = " << to_bool_str(macro_enabled) << "\n"
        << "macro_script_path = " << macro_script_path << "\n"
        << "macro_primary_button_events = " << to_bool_str(macro_primary_button_events) << "\n\n";

    file << "[classes]\n";
    file << "# Format: <class_id> = <bucket>,<display_name>\n";
    file << "# bucket in { delete, filter, aim }\n";
    for (const auto& cf : class_filters)
    {
        file << cf.class_id << " = " << bucket_to_str(cf.bucket);
        if (!cf.class_name.empty())
            file << "," << cf.class_name;
        file << "\n";
    }
    file << "\n";

    file << "active_hotkey_group = " << active_hotkey_group << "\n\n";

    file << "[head_body_fusion]\n"
         << "enabled = " << to_bool_str(head_body_fusion_enabled) << "\n"
         << "head_class_id = " << head_body_head_class_id << "\n"
         << "body_class_id = " << head_body_body_class_id << "\n\n";

    for (size_t i = 0; i < hotkeys.size(); ++i)
    {
        const auto& hk = hotkeys[i];
        file << "[hotkey." << i << "]\n";
        if (!hk.recoilOverrides.empty()) {
            file << "recoil_scopes =";
            for (const auto& scope : hk.recoilOverrides) file << ' ' << scope.first.first << ' ' << scope.first.second;
            file << "\n";
        }
        file << "pid_algorithms_version = 4\n";
        file << "enabled = " << to_bool_str(hk.enabled) << "\n";
        file << "name = " << hk.name << "\n";
        file << "group = " << hk.group << "\n";
        file << "keys = " << joinStrings(hk.keys) << "\n";
        file << "keys_chord = " << to_bool_str(hk.keys_chord) << "\n";
        file << "ballistic_plan = " << hk.ballistic_plan << "\n"
             << "ballistic_binding_count = " << hk.ballistic_bindings.size() << "\n";
        if (hk.ballistic_aim_mode.has_value())
            file << "ballistic_aim_mode = " << to_bool_str(*hk.ballistic_aim_mode) << "\n";
        for(int bank=0;bank<3;++bank){
            const auto store=hotkey_pid::snapshot(hk,bank);
            for(int mode=0;mode<control::kPidAlgorithmCount;++mode){
                const auto prefix="pid_parameters."+std::to_string(bank)+"."+std::to_string(mode)+".";
                file << prefix << "present = true\n";
                for(const auto& field:control::pidParameterFields)file<<prefix<<field.name<<" = "<<std::setprecision(9)<<(store.algorithms[mode].*field.member)<<"\n";
                control::predictionFields(store.algorithms[mode].prediction,[&](const std::string& name,float value,double,double){
                    file<<prefix<<"prediction."<<name<<" = "<<std::setprecision(9)<<value<<"\n";
                });
                file<<prefix<<"segment_enabled = "<<to_bool_str(store.algorithms[mode].segmentEnabled)<<"\n";
            }
        }
        file << "enable_toggle_key = " << hk.enable_toggle_key << "\n";
        file << "block_second_key_only = " << to_bool_str(hk.block_second_key_only) << "\n";
        file << "recoil_profile = " << hk.recoil_profile << "\n";
        file << "block_hotkey = " << to_bool_str(hk.block_hotkey) << "\n";
        file << "fovX = " << hk.fovX << "\n";
        file << "mask_x = " << to_bool_str(hk.mask_x) << "\n"
             << "mask_y = " << to_bool_str(hk.mask_y) << "\n"
             << "mask_delay_ms = " << std::clamp(hk.mask_delay_ms, 0, 5000) << "\n"
             << "unlock_x = " << to_bool_str(hk.unlock_x) << "\n"
             << "unlock_y = " << to_bool_str(hk.unlock_y) << "\n"
             << "auto_flash_enabled = " << to_bool_str(hk.auto_flash_enabled) << "\n"
             << "unlock_y_delay_ms = " << std::clamp(hk.unlock_y_delay_ms, 0, 5000) << "\n"
             << "aim_delay_ms = " << std::clamp(hk.aim_delay_ms, 0, 2000) << "\n"
             << "dynamic_fov_shrink_ms = " << std::clamp(hk.dynamic_fov_shrink_ms, 0, 2000) << "\n";
        file << "fovY = " << hk.fovY << "\n";
        file << std::setprecision(0)
             << "aim_classes = "       << serialize_aim_classes(hk.aim_classes) << "\n"
             << "crosshair_detect_enabled = "  << to_bool_str(hk.crosshair_detect_enabled && !hk.class_crosshair_enabled)  << "\n"
             << "class_crosshair_enabled = "   << to_bool_str(hk.class_crosshair_enabled) << "\n"
             << "laser_detect_enabled = " << to_bool_str(hk.laser_detect_enabled && !hk.crosshair_detect_enabled && !hk.class_crosshair_enabled) << "\n"
             << "aimpoint_recoil_enabled = " << to_bool_str(hk.aimpoint_recoil_enabled && !hk.crosshair_detect_enabled && !hk.class_crosshair_enabled && !hk.laser_detect_enabled) << "\n"
             << "dynamic_fov_enabled = " << to_bool_str(hk.dynamic_fov_enabled) << "\n"
             << std::fixed << std::setprecision(3)
             << "dynamic_fov_size = " << std::clamp(hk.dynamic_fov_size, 1, 4096) << "\n"
             << "dynamic_fov_expand_ms = " << std::clamp(hk.dynamic_fov_expand_ms, 0, 2000) << "\n"
             << std::setprecision(4);

        file << std::fixed << std::setprecision(4)
             << "ctl_enabled = " << to_bool_str(hk.ctl_enabled) << "\n"
             << "head_body_fusion_enabled = " << to_bool_str(hk.head_body_fusion_enabled) << "\n"
             << "target_switch_delay_ms = " << std::clamp(hk.target_switch_delay_ms,0,5000) << "\n"
             << "y_weakening_bottom_percent = " << hk.y_weakening_bottom_percent << "\n"
             << "y_weakening_top_percent = " << hk.y_weakening_top_percent << "\n"
             << "y_weakening_enabled = " << to_bool_str(hk.y_weakening_enabled) << "\n"
             << "y_weakening_return_strength = " << hk.y_weakening_return_strength << "\n"
             << "x_weakening_enabled = " << to_bool_str(hk.x_weakening_enabled) << "\n"
             << "x_weakening_left_percent = " << hk.x_weakening_left_percent << "\n"
             << "x_weakening_right_percent = " << hk.x_weakening_right_percent << "\n"
             << "x_weakening_return_strength = " << hk.x_weakening_return_strength << "\n"
             << "world_distance_aim_allowed_0 = " << to_bool_str(hk.world_distance_aim_allowed[0]) << "\n"
             << "world_distance_aim_allowed_1 = " << to_bool_str(hk.world_distance_aim_allowed[1]) << "\n"
             << "world_distance_aim_allowed_2 = " << to_bool_str(hk.world_distance_aim_allowed[2]) << "\n"
             << "ctl_y_offset = " << hk.ctl_y_offset << "\n"
             << "ctl_nearest_y = " << to_bool_str(hk.ctl_nearest_y) << "\n"
             << "ctl_aim_motion_mode = " << control::cleanAimMotionMode(hk.ctl_aim_motion_mode) << "\n"
             << "ctl_aim_motion_speed_percent = " << control::cleanAimMotionSpeed(hk.ctl_aim_motion_speed_percent) << "\n"
             << "ctl_region_class_mode = " << to_bool_str(hk.ctl_region_class_mode) << "\n"
             << "ctl_region_head_class = " << hk.ctl_region_head_class << "\n"
             << "ctl_region_body_class = " << hk.ctl_region_body_class << "\n"
             << "ctl_region_switch_delay_ms = " << hk.ctl_region_switch_delay_ms << "\n"
             << "ctl_region_switch_speed_percent = " << hk.ctl_region_switch_speed_percent << "\n"
             << "ctl_regions_enabled = " << to_bool_str(hk.ctl_regions_enabled) << "\n"
             << "ctl_regions = " << (hk.ctl_regions.empty()?"none":control::joinAimRegions(hk.ctl_regions)) << "\n"
             << "ctl_y_offset_max = " << hk.ctl_y_offset_max << "\n"
             << "ctl_x_offset = " << hk.ctl_x_offset << "\n"
             << "ctl_x_offset_max = " << hk.ctl_x_offset_max << "\n"
             << "ctl_offset_mode = " << hk.ctl_offset_mode << "\n"
             << "ctl_pixel_x_min = " << hk.ctl_pixel_x_min << "\n"
             << "ctl_pixel_x_max = " << hk.ctl_pixel_x_max << "\n"
             << "ctl_pixel_y_min = " << hk.ctl_pixel_y_min << "\n"
             << "ctl_pixel_y_max = " << hk.ctl_pixel_y_max << "\n"
             << "ctl_random_seed = " << hk.ctl_random_seed << "\n";

        for(const auto& ac:hk.aim_classes){const auto key="aim_class_"+std::to_string(ac.class_id)+"_regions";
            file<<"aim_class_"<<ac.class_id<<"_y_weakening_enabled = "<<to_bool_str(ac.y_weakening_enabled)<<"\n";
            file<<"aim_class_"<<ac.class_id<<"_x_weakening_enabled = "<<to_bool_str(ac.x_weakening_enabled)<<"\n";
            file<<key<<"_override = "<<to_bool_str(ac.regions_override)<<"\n"<<key<<"_enabled = "<<to_bool_str(ac.regions_enabled)<<"\n"
                <<key<<" = "<<(ac.regions.empty()?"none":control::joinAimRegions(ac.regions))<<"\n";
        }
        const auto& recovered = hk.recovered_pid;
        file << "recovered_pid_algorithm = " << control::cleanPidAlgorithm(recovered.algorithm) << "\n"
             << "recovered_pid_kp_x = " << recovered.kpX << "\n"
             << "recovered_pid_ki_x = " << recovered.kiX << "\n"
             << "recovered_pid_kd_x = " << recovered.kdX << "\n"
             << "recovered_pid_kp_y = " << recovered.kpY << "\n"
             << "recovered_pid_ki_y = " << recovered.kiY << "\n"
             << "recovered_pid_kd_y = " << recovered.kdY << "\n"
             << "recovered_pid_deadzone_x = " << recovered.deadzoneX << "\n"
             << "recovered_pid_deadzone_y = " << recovered.deadzoneY << "\n"
             << "recovered_pid_hard_deadzone_x_percent = " << recovered.hardDeadzoneX << "\n"
             << "recovered_pid_hard_deadzone_y_percent = " << recovered.hardDeadzoneY << "\n"
             << "recovered_pid_ff_x = " << recovered.feedforwardX << "\n"
             << "recovered_pid_ff_y = " << recovered.feedforwardY << "\n"
             << "recovered_pid_motion_px_per_count_x = " << recovered.motionPixelsPerCountX << "\n"
             << "recovered_pid_motion_px_per_count_y = " << recovered.motionPixelsPerCountY << "\n"
             << "recovered_pid_motion_delay_ms = " << recovered.motionDelayMs << "\n"
             << "recovered_pid_smooth_max_pixel = " << recovered.smoothMaxPixel << "\n"
             << "recovered_pid_follow_x = " << recovered.followX << "\n"
             << "recovered_pid_follow_y = " << recovered.followY << "\n"
             << "recovered_pid_lead_half_box = " << recovered.leadHalfBox << "\n"
             << "recovered_pid_segment_enabled = " << to_bool_str(recovered.segmentEnabled) << "\n"
             << "recovered_pid_segment = " << recovered.segment << "\n";
        const auto& secondary = hk.recovered_secondary_pid;
        file << "activation_key = " << hk.activation_key << "\n"
             << "activation_selected = " << to_bool_str(hk.activation_selected) << "\n"
             << "primary_select_key = " << hk.primary_select_key << "\n"
             << "secondary_select_key = " << hk.secondary_select_key << "\n"
             << "recovered_secondary_pid_algorithm = " << control::cleanPidAlgorithm(secondary.algorithm) << "\n"
             << "recovered_secondary_pid_kp_x = " << secondary.kpX << "\n"
             << "recovered_secondary_pid_ki_x = " << secondary.kiX << "\n"
             << "recovered_secondary_pid_kd_x = " << secondary.kdX << "\n"
             << "recovered_secondary_pid_kp_y = " << secondary.kpY << "\n"
             << "recovered_secondary_pid_ki_y = " << secondary.kiY << "\n"
             << "recovered_secondary_pid_kd_y = " << secondary.kdY << "\n"
             << "recovered_secondary_pid_deadzone_x = " << secondary.deadzoneX << "\n"
             << "recovered_secondary_pid_deadzone_y = " << secondary.deadzoneY << "\n"
             << "recovered_secondary_pid_hard_deadzone_x_percent = " << secondary.hardDeadzoneX << "\n"
             << "recovered_secondary_pid_hard_deadzone_y_percent = " << secondary.hardDeadzoneY << "\n"
             << "recovered_secondary_pid_ff_x = " << secondary.feedforwardX << "\n"
             << "recovered_secondary_pid_ff_y = " << secondary.feedforwardY << "\n"
             << "recovered_secondary_pid_motion_px_per_count_x = " << secondary.motionPixelsPerCountX << "\n"
             << "recovered_secondary_pid_motion_px_per_count_y = " << secondary.motionPixelsPerCountY << "\n"
             << "recovered_secondary_pid_motion_delay_ms = " << secondary.motionDelayMs << "\n"
             << "recovered_secondary_pid_smooth_max_pixel = " << secondary.smoothMaxPixel << "\n"
             << "recovered_secondary_pid_follow_x = " << secondary.followX << "\n"
             << "recovered_secondary_pid_follow_y = " << secondary.followY << "\n"
             << "recovered_secondary_pid_lead_half_box = " << secondary.leadHalfBox << "\n"
             << "recovered_secondary_pid_segment_enabled = " << to_bool_str(secondary.segmentEnabled) << "\n"
             << "recovered_secondary_pid_segment = " << secondary.segment << "\n";
        const auto& recoveredScope = hk.recovered_scope_pid;
        file << "recovered_scope_pid_algorithm = " << control::cleanPidAlgorithm(recoveredScope.algorithm) << "\n"
             << "recovered_scope_pid_kp_x = " << recoveredScope.kpX << "\n"
             << "recovered_scope_pid_ki_x = " << recoveredScope.kiX << "\n"
             << "recovered_scope_pid_kd_x = " << recoveredScope.kdX << "\n"
             << "recovered_scope_pid_kp_y = " << recoveredScope.kpY << "\n"
             << "recovered_scope_pid_ki_y = " << recoveredScope.kiY << "\n"
             << "recovered_scope_pid_kd_y = " << recoveredScope.kdY << "\n"
             << "recovered_scope_pid_deadzone_x = " << recoveredScope.deadzoneX << "\n"
             << "recovered_scope_pid_deadzone_y = " << recoveredScope.deadzoneY << "\n"
             << "recovered_scope_pid_hard_deadzone_x_percent = " << recoveredScope.hardDeadzoneX << "\n"
             << "recovered_scope_pid_hard_deadzone_y_percent = " << recoveredScope.hardDeadzoneY << "\n"
             << "recovered_scope_pid_ff_x = " << recoveredScope.feedforwardX << "\n"
             << "recovered_scope_pid_ff_y = " << recoveredScope.feedforwardY << "\n"
             << "recovered_scope_pid_motion_px_per_count_x = " << recoveredScope.motionPixelsPerCountX << "\n"
             << "recovered_scope_pid_motion_px_per_count_y = " << recoveredScope.motionPixelsPerCountY << "\n"
             << "recovered_scope_pid_motion_delay_ms = " << recoveredScope.motionDelayMs << "\n"
             << "recovered_scope_pid_smooth_max_pixel = " << recoveredScope.smoothMaxPixel << "\n"
             << "recovered_scope_pid_follow_x = " << recoveredScope.followX << "\n"
             << "recovered_scope_pid_follow_y = " << recoveredScope.followY << "\n"
             << "recovered_scope_pid_lead_half_box = " << recoveredScope.leadHalfBox << "\n"
             << "recovered_scope_pid_segment_enabled = " << to_bool_str(recoveredScope.segmentEnabled) << "\n"
             << "recovered_scope_pid_segment = " << recoveredScope.segment << "\n";
        file << "ctl_scope_enabled = " << hk.scope_ctl_enabled << "\n";

        auto writeTriggerBank = [&](const char* pfx, const TriggerParams& t) {
            file << pfx << "trigger_enabled = " << to_bool_str(t.trigger_enabled) << "\n"
                 << pfx << "trigger_mode = " << t.trigger_mode << "\n"
                 << pfx << "trigger_snap_px_per_count = " << t.trigger_snap_px_per_count << "\n"
                 << pfx << "trigger_snap_max_counts = " << t.trigger_snap_max_counts << "\n"
                 << pfx << "trigger_snap_tolerance_px = " << t.trigger_snap_tolerance_px << "\n"
                 << pfx << "trigger_snap_counts_per_second = " << t.trigger_snap_counts_per_second << "\n"
                 << pfx << "trigger_return_counts_per_second = " << t.trigger_return_counts_per_second << "\n"
                 << pfx << "trigger_return_y_percent = " << t.trigger_return_y_percent << "\n"
                 << pfx << "trigger_spin_counts_per_turn = " << t.trigger_spin_counts_per_turn << "\n"
                 << pfx << "trigger_spin_step_degrees = " << t.trigger_spin_step_degrees << "\n"
                 << pfx << "trigger_spin_step_ms = " << t.trigger_spin_step_ms << "\n"
                 << pfx << "trigger_spin_hold_ms = " << t.trigger_spin_hold_ms << "\n"
                 << pfx << "trigger_spin_counts_per_second = " << t.trigger_spin_counts_per_second << "\n"
                 << pfx << "trigger_spin_turns = " << t.trigger_spin_turns << "\n"
                 << pfx << "trigger_snap_fire_hold_ms = " << t.trigger_snap_fire_hold_ms << "\n"
                 << pfx << "trigger_snap_cooldown_ms = " << t.trigger_snap_cooldown_ms << "\n"
                 << pfx << "trigger_flash_disappear_ms = " << t.trigger_flash_disappear_ms << "\n"
                 << pfx << "trigger_fire_delay = " << t.trigger_fire_delay << "\n"
                 << pfx << "trigger_reaction_delay_ms = " << t.trigger_reaction_delay_ms << "\n"
                 << pfx << "trigger_prearm_enabled = " << (t.trigger_prearm_enabled ? "true" : "false") << "\n"
                 << pfx << "trigger_prearm_expand_percent = " << t.trigger_prearm_expand_percent << "\n"
                 << pfx << "trigger_fire_mode = " << t.trigger_fire_mode << "\n"
                 << pfx << "trigger_fire_duration = " << t.trigger_fire_duration << "\n"
                 << pfx << "trigger_fire_interval = " << t.trigger_fire_interval << "\n"
                 << pfx << "trigger_y_percent = " << t.trigger_y_percent << "\n"
                 << pfx << "trigger_delay_jitter_ms = " << t.trigger_delay_jitter_ms << "\n"
                 << pfx << "trigger_duration_jitter_ms = " << t.trigger_duration_jitter_ms << "\n"
                 << pfx << "trigger_interval_jitter_ms = " << t.trigger_interval_jitter_ms << "\n"
                 << pfx << "trigger_click_gap_ms = " << t.trigger_click_gap_ms << "\n"
                 << pfx << "trigger_click_gap_jitter_ms = " << t.trigger_click_gap_jitter_ms << "\n"
                 << pfx << "trigger_click_until_release = " << to_bool_str(t.trigger_click_until_release) << "\n"
                 << pfx << "trigger_switch_cooldown_ms = " << t.trigger_switch_cooldown_ms << "\n"
                 << pfx << "trigger_loss_delay_ms = " << t.trigger_loss_delay_ms << "\n"
                 << pfx << "trigger_auto_scope = " << t.trigger_auto_scope << "\n"
                 << pfx << "trigger_scope_delay_ms = " << t.trigger_scope_delay_ms << "\n"
                 << pfx << "trigger_auto_stop = " << t.trigger_auto_stop << "\n"
                 << pfx << "trigger_stop_before_ms = " << t.trigger_stop_before_ms << "\n"
                 << pfx << "trigger_stop_after_ms = " << t.trigger_stop_after_ms << "\n"
                 << pfx << "trigger_stop_restore_ms = " << t.trigger_stop_restore_ms << "\n"
                 << pfx << "trigger_weapon_switch31 = " << to_bool_str(t.trigger_weapon_switch31) << "\n"
                 << pfx << "trigger_switch31_delay_ms = " << t.trigger_switch31_delay_ms << "\n"
                 << pfx << "trigger_switch31_step_ms = " << t.trigger_switch31_step_ms << "\n"
                 << pfx << "trigger_priority_mode = " << t.trigger_priority_mode << "\n"
                 << pfx << "trigger_min_zone_px = " << t.trigger_min_zone_px << "\n"
                 << pfx << "trigger_confirm_frames = " << t.trigger_confirm_frames << "\n"
                 << pfx << "trigger_burst_count = " << t.trigger_burst_count << "\n";
        };
        file << "trigger_classes = " << serialize_trigger_classes(hk.trigger_classes) << "\n";
        writeTriggerBank("", triggerParamsOf(hk));
        file << "secondary_trigger_custom = " << to_bool_str(hk.secondary_trigger_custom) << "\n";
        writeTriggerBank("secondary_", hk.secondary_trigger);

        file << "aim_path_mode = "          << hk.aim_path_mode << "\n"
             << "aim_path_influence = "     << hk.aim_path_influence << "\n"
             << "aim_path_bezier_cx1 = "    << hk.aim_path_bezier_cx1 << "\n"
             << "aim_path_bezier_cy1 = "    << hk.aim_path_bezier_cy1 << "\n"
             << "aim_path_bezier_cx2 = "    << hk.aim_path_bezier_cx2 << "\n"
             << "aim_path_bezier_cy2 = "    << hk.aim_path_bezier_cy2 << "\n"
             << "aim_path_random_amplitude = " << hk.aim_path_random_amplitude << "\n"
             << "aim_path_wind_gravity = "  << hk.aim_path_wind_gravity << "\n"
             << "aim_path_wind_wind = "     << hk.aim_path_wind_wind << "\n"
             << "aim_path_wind_step = "     << hk.aim_path_wind_step << "\n"
             << "aim_path_wind_distance = " << hk.aim_path_wind_distance << "\n"
             << "aim_path_wind_threshold = " << hk.aim_path_wind_threshold << "\n";

            file << "crosshair_profile_configured = " << to_bool_str(hk.crosshair_profile_configured) << "\n";
        if(hk.crosshair_profile_configured){
            file << std::setprecision(4) << "crosshair_algorithm = " << hk.crosshair.crosshair_algorithm << "\n";
            file << "crosshair_full_range = " << to_bool_str(hk.crosshair.crosshair_full_range) << "\n";
            file << std::setprecision(4) << "crosshair_template_enabled = " << to_bool_str(hk.crosshair.crosshair_template_enabled) << "\n";
            file << std::setprecision(4) << "crosshair_template_ids = " << hk.crosshair.crosshair_template_ids << "\n";
            file << std::setprecision(4) << "crosshair_template_scale = " << hk.crosshair.crosshair_template_scale << "\n";
            file << std::setprecision(4) << "crosshair_optimization_enabled = " << to_bool_str(hk.crosshair.crosshair_optimization_enabled) << "\n";
            file << std::setprecision(4) << "crosshair_rect_w = " << hk.crosshair.crosshair_rect_w << "\n";
            file << std::setprecision(4) << "crosshair_rect_h = " << hk.crosshair.crosshair_rect_h << "\n";
            file << std::setprecision(4) << "crosshair_offset_y = " << hk.crosshair.crosshair_offset_y << "\n";
            file << "crosshair_max_deviation_x_percent = " << hk.crosshair.crosshair_max_deviation_x_percent << "\n";
            file << "crosshair_max_deviation_y_percent = " << hk.crosshair.crosshair_max_deviation_y_percent << "\n";
            file << std::setprecision(4) << "crosshair_activation_delay_ms = " << hk.crosshair.crosshair_activation_delay_ms << "\n";
            file << std::setprecision(4) << "crosshair_force_new_result = " << to_bool_str(hk.crosshair.crosshair_force_new_result) << "\n";
            file << std::setprecision(4) << "crosshair_require_same_frame = " << to_bool_str(hk.crosshair.crosshair_require_same_frame) << "\n";
            file << std::setprecision(4) << "crosshair_cache_frames = " << hk.crosshair.crosshair_cache_frames << "\n";
            file << std::setprecision(4) << "crosshair_frequency_enabled = " << to_bool_str(hk.crosshair.crosshair_frequency_enabled) << "\n";
            file << std::setprecision(4) << "crosshair_frequency_multiplier = " << hk.crosshair.crosshair_frequency_multiplier << "\n";
            file << std::setprecision(4) << "crosshair_min_pixel_count = " << hk.crosshair.crosshair_min_pixel_count << "\n";
            file << std::setprecision(4) << "crosshair_close_radius = " << hk.crosshair.crosshair_close_radius << "\n";
            file << std::setprecision(0) << "crosshair_class_id = " << hk.crosshair.crosshair_class_id << "\n";
            file << std::fixed << std::setprecision(2)
                 << "crosshair_class_offset_x = " << hk.crosshair.crosshair_class_offset_x << "\n"
                 << "crosshair_class_offset_y = " << hk.crosshair.crosshair_class_offset_y << "\n"
                 << std::setprecision(3)
                 << "crosshair_class_min_conf = " << hk.crosshair.crosshair_class_min_conf << "\n"
                 << std::setprecision(0)
                 << "crosshair_class_fov_w = " << hk.crosshair.crosshair_class_fov_w << "\n"
                 << "crosshair_class_fov_h = " << hk.crosshair.crosshair_class_fov_h << "\n"
                 << "crosshair_class_color_enhance = " << to_bool_str(hk.crosshair.crosshair_class_color_enhance) << "\n";
            file << std::setprecision(0) << "crosshair_color_count = " << hk.crosshair.crosshair_colors.size() << "\n";
            for(size_t j=0;j<hk.crosshair.crosshair_colors.size();++j){const auto& c=hk.crosshair.crosshair_colors[j];const auto key="crosshair_color."+std::to_string(j)+".";
                file << key << "name = " << c.name << "\n";
                file << key << "enabled = " << to_bool_str(c.enabled) << "\n";
                file << key << "exact_hsv = " << to_bool_str(c.exact_hsv) << "\n";
                file << key << "h_low = " << c.h_low << "\n";
                file << key << "h_high = " << c.h_high << "\n";
                file << key << "s_min = " << c.s_min << "\n";
                file << key << "s_max = " << c.s_max << "\n";
                file << key << "v_min = " << c.v_min << "\n";
                file << key << "v_max = " << c.v_max << "\n";
            }
        }
        // 手绘曲线采样点。★ 换行折行: 160KB 挤在一行虽然 SimpleIni 能吃下
        //   (它整文件 fread 进内存, 无行长上限), 但任何文本编辑器都会卡死,
        //   人也没法看。每 64 个值一折行, 解析端已按空白/逗号跳过。
        if (hk.aim_path_custom_samples && !hk.aim_path_custom_samples->empty())
        {
            const auto& s = *hk.aim_path_custom_samples;
            file << "aim_path_custom_samples = <<<APOTHEOSIS_CURVE_END\n";
        for (size_t i = 0; i < s.size(); ++i)
            {
                if (i) { file << ","; if (i % 64 == 0) file << "\n    "; }
                file << static_cast<int>(std::lround(
                    std::clamp(static_cast<double>(s[i]), -1.0, 1.0) * 10000.0));
            }
            file << "\nAPOTHEOSIS_CURVE_END\n";
        }
        file << "aim_path_neural_trained = " << to_bool_str(hk.aim_path_neural_trained) << "\n"
             << "aim_path_neural_examples = " << hk.aim_path_neural_examples << "\n"
             << "aim_path_neural_validation_rmse = " << hk.aim_path_neural_validation_rmse << "\n"
             << "aim_path_neural_validation_p95 = " << hk.aim_path_neural_validation_p95 << "\n"
             << "aim_path_neural_slope_variation = " << hk.aim_path_neural_slope_variation << "\n";
        if (hk.aim_path_neural_trained)
        {
            file << "aim_path_neural_weights = " << std::setprecision(9);
            for (size_t wi = 0; wi < hk.aim_path_neural_weights.size(); ++wi)
            {
                if (wi) file << ',';
                file << hk.aim_path_neural_weights[wi];
            }
            file << std::setprecision(4) << "\n";
        }

        file << "\n";
    }

    for (size_t i = 0; i < crosshair_colors.size(); ++i)
    {
        const auto& c = crosshair_colors[i];
        file << "[crosshair_color." << i << "]\n"
             << "name = "    << c.name    << "\n"
             << "enabled = " << to_bool_str(c.enabled) << "\n"
             << "exact_hsv = " << to_bool_str(c.exact_hsv) << "\n"
             << "h_low = "   << c.h_low   << "\n"
             << "h_high = "  << c.h_high  << "\n"
             << "s_min = "   << c.s_min   << "\n"
             << "s_max = "   << c.s_max   << "\n"
             << "v_min = "   << c.v_min   << "\n"
             << "v_max = "   << c.v_max   << "\n\n";
    }

    for (size_t i = 0; i < laser_colors.size(); ++i)
    {
        const auto& c = laser_colors[i];
        file << "[laser_color." << i << "]\n"
             << "name = " << c.name << "\n"
             << "enabled = " << to_bool_str(c.enabled) << "\n"
             << "exact_hsv = " << to_bool_str(c.exact_hsv) << "\n"
             << "h_low = " << c.h_low << "\n"
             << "h_high = " << c.h_high << "\n"
             << "s_min = " << c.s_min << "\n"
             << "s_max = " << c.s_max << "\n"
             << "v_min = " << c.v_min << "\n"
             << "v_max = " << c.v_max << "\n\n";
    }

    const auto writeSteps = [&](const std::vector<BallisticStep>& steps) {
        file << "ballistic_steps =";
        for (const auto& step : steps) file << ' ' << step.waitMs << ' ' << step.dx << ' ' << step.dy;
        file << "\n\n";
    };
    const auto writeRecoil = [&](const AimpointRecoilProfile& profile) {
        file << std::fixed << std::setprecision(1)
             << "speed = " << profile.speed << "\nmaximum = " << profile.maximum << "\nangle = " << profile.angle
             << "\nreset_on_target = " << to_bool_str(profile.resetOnTarget) << "\nfire_key = " << profile.fireKey
             << "\nuniform_time = " << to_bool_str(profile.uniformTime)
             << "\ncurve = " << serialize_recoil_curve(profile.curve) << "\n";
        writeSteps(profile.steps);
    };
    for (size_t i = 0; i < hotkeys.size(); ++i) {
        for (const auto& [id, profile] : hotkeys[i].recoilOverrides) {
            file << "[recoil.hotkey." << i << "." << id.first << "." << id.second << "]\n";
            writeRecoil(profile);
        }
    }
    for (size_t i = 0; i < aimpoint_recoil_profiles.size(); ++i) {
        const auto& profile = aimpoint_recoil_profiles[i];
        file << "[aimpoint_recoil." << i + 1 << "]\nname = " << profile.name << "\n";
        file << "link_enabled = " << to_bool_str(profile.link.enabled)
             << "\nlink_on = " << joinStrings(profile.link.on) << "\nlink_off = " << joinStrings(profile.link.off)
             << "\nlink_toggle = " << joinStrings(profile.link.toggle) << "\n";
        writeRecoil(profile);
    }
    int builtinEditIndex = 0;
    for (const auto& [id, profile] : ballistic_builtin_edits) {
        file << "[ballistic_builtin_edit." << ++builtinEditIndex << "]\nid = " << id
             << "\nname = " << profile.name << "\n";
        writeSteps(profile.steps);
    }
    for (size_t i = 0; i < hotkeys.size(); ++i) {
        int index = 0;
        for (const auto& [id, binding] : hotkeys[i].ballistic_bindings) {
            file << "[ballistic.hotkey." << i << "." << ++index << "]\nid = " << id
                 << "\nall_keys = " << to_bool_str(binding.allKeys)
                 << "\ntrigger = " << binding.trigger
                 << "\nlink_enabled = " << to_bool_str(binding.link.enabled)
                 << "\non = " << joinStrings(binding.link.on)
                 << "\noff = " << joinStrings(binding.link.off)
                 << "\ntoggle = " << joinStrings(binding.link.toggle) << "\n\n";
        }
    }

    file << std::defaultfloat << std::setprecision(17);
    file << "[world_model]\n"
         << "enabled = " << to_bool_str(world.enabled) << "\nshow_scene = " << to_bool_str(world.showScene) << "\nmode = " << world.mode
         << "\ndepth_model = " << world.depthModel << "\ndepth_fps = " << world.depthFps
         << "\ndepth_width = " << world.depthWidth << "\ndepth_height = " << world.depthHeight
         << "\nhorizontal_fov = " << world.horizontalFov << "\nlost_grace_ms = " << world.lostGraceMs
         << "\nconfirm_ms = " << world.confirmMs << "\ncooldown_ms = " << world.cooldownMs
         << "\nscore_margin = " << world.scoreMargin
         << "\ntraining_head_class = " << world.trainingHeadClass << "\ntraining_body_class = " << world.trainingBodyClass
         << "\ncombat_head_class = " << world.combatHeadClass << "\ncombat_body_class = " << world.combatBodyClass
         << "\nhead_body_height_ratio = " << world.headBodyHeightRatio << "\npreview_bank = " << world.previewBank
         << "\ninfer_virtual_person = " << to_bool_str(world.inferVirtualPerson) << "\nsmall_target_height = " << world.smallTargetHeight
         << "\ndistance_aim_enabled = " << to_bool_str(world.distanceAimEnabled)
         << "\ndistance_aim_threshold_m = " << world.distanceAimThresholdM << "\n";
    file<<"distance_aim_disabled_classes = ";
    for(size_t i=0;i<world.distanceAimDisabledClasses.size();++i){if(i)file<<",";file<<world.distanceAimDisabledClasses[i];}file<<"\n";
    for(int bank=0;bank<3;++bank){
        file << "near_aim_x_" << bank << " = " << world.nearAimX[bank] << "\nfar_aim_x_" << bank << " = " << world.farAimX[bank] << "\n";
        file << "near_aim_y_" << bank << " = " << world.nearAimY[bank] << "\nfar_aim_y_" << bank << " = " << world.farAimY[bank] << "\n";
    }
    file << "\n";
    for (size_t i = 0; i < world.references.size(); ++i) {
        const auto& r = world.references[i];
        file << "[world_range." << i << "]\nmeters = " << r.meters
             << "\nheight_ratio = " << r.heightRatio << "\nclass_id = " << r.classId
             << "\ncontext = " << r.context << "\nhead_height_ratio = " << r.headHeightRatio
             << "\nbody_height_ratio = " << r.bodyHeightRatio << "\n\n";
    }
    file << "[target_stabilizer]\n"
         << "target_hysteresis_ratio = "   << target_hysteresis_ratio << "\n"
         << "target_max_distance_px = "    << target_max_distance_px << "\n"
         << "\n";

    file << std::defaultfloat << std::setprecision(17);
    file << "[lua_script]\n" << "enabled = " << to_bool_str(lua_enabled)
         << "\nstop_key = " << lua_stop_key
         << "\nsource_hex = " << macros::encodeText(lua_scripts::selectedSource(lua_scripts,lua_active_script,lua_script))
         << "\nactive_id = " << lua_active_script << "\ncount = " << lua_scripts.size() << "\n\n";
    for(size_t i=0;i<lua_scripts.size();++i){
        const auto& entry=lua_scripts[i];
        file << "[lua_script." << i << "]\nid = " << entry.id
             << "\nname_hex = " << macros::encodeText(entry.name)
             << "\nsource_hex = " << macros::encodeText(entry.source) << "\n\n";
    }
    file << "[macro_editor]\n" << "enabled = " << to_bool_str(macro_programs_enabled)
         << "\nstop_key = " << macro_stop_key << "\ncount = " << macro_programs.size() << "\n\n";
    for(size_t i=0;i<macro_programs.size();++i) {
        auto p=macro_programs[i]; macros::normalize(p);
        file << "[macro." << i << "]\nid = " << p.id << "\nname = " << p.name
             << "\nenabled = " << to_bool_str(p.enabled) << "\ntrigger = " << p.trigger
             << "\nblock_trigger = " << to_bool_str(p.blockTrigger)
             << "\nmode = " << static_cast<int>(p.mode) << "\nloop_interval_ms = " << p.loopIntervalMs
             << "\ntarget_only = " << to_bool_str(p.targetOnly) << "\nheight_filter = " << to_bool_str(p.heightFilter)
             << "\nmin_height_percent = " << p.minHeightPercent << "\nmax_height_percent = " << p.maxHeightPercent
             << "\nclasses = ";
        for(int id:p.classes) file << id << ' ';
        file << "\noption_count = " << p.options.size() << "\ncondition_count = " << p.conditions.size() << '\n';
        size_t optionIndex=0;
        for(const auto& entry:p.options) {
            const auto prefix="option."+std::to_string(optionIndex++)+".";
            file<<prefix<<"key_hex = "<<macros::encodeText(entry.first)<<'\n'<<prefix<<"value_hex = "<<macros::encodeText(entry.second)<<'\n';
        }
        for(size_t j=0;j<p.conditions.size();++j) {
            const auto& c=p.conditions[j];const auto prefix="condition."+std::to_string(j)+".";
            file<<prefix<<"metric = "<<c.metric<<'\n'<<prefix<<"comparison = "<<c.comparison<<'\n'
                <<prefix<<"text_hex = "<<macros::encodeText(c.text)<<'\n'<<prefix<<"value = "<<c.value<<'\n'
                <<prefix<<"upper = "<<c.upper<<'\n'<<prefix<<"class = "<<c.classId<<'\n'<<prefix<<"parent = "<<c.parent<<'\n';
            for(int k=0;k<4;++k)file<<prefix<<"region"<<k<<" = "<<c.region[k]<<'\n';
        }
        file << "\naction_count = " << p.actions.size() << '\n';
        for(size_t j=0;j<p.actions.size();++j) {
            const auto& a=p.actions[j]; const auto prefix="action."+std::to_string(j)+".";
            file << prefix << "type = " << static_cast<int>(a.type) << '\n'
                 << prefix << "key = " << a.key << '\n' << prefix << "a = " << a.a << '\n'
                 << prefix << "b = " << a.b << '\n' << prefix << "c = " << a.c << '\n'
                 << prefix << "d = " << a.d << '\n' << prefix << "value = " << a.value << '\n'
                 << prefix << "text_hex = " << macros::encodeText(a.text) << '\n';
        }
        file << '\n';
    }
    file.close();
    return !file.fail();
}

void Config::sync_class_filters_from_model(int class_count,
                                           const std::vector<std::string>& class_names)
{
    std::unordered_map<int, ClassFilterState> keep;
    keep.reserve(class_filters.size());
    for (const auto& cf : class_filters)
        keep[cf.class_id] = cf;

    class_filters.clear();
    class_filters.reserve(static_cast<size_t>(std::max(0, class_count)));

    for (int id = 0; id < class_count; ++id)
    {
        ClassFilterState st;
        auto it = keep.find(id);
        if (it != keep.end())
            st = it->second;
        st.class_id = id;

        if (id < static_cast<int>(class_names.size()) && !class_names[static_cast<size_t>(id)].empty())
            st.class_name = class_names[static_cast<size_t>(id)];
        else if (st.class_name.empty())
            st.class_name = "class_" + std::to_string(id);

        class_filters.push_back(std::move(st));
    }

}
