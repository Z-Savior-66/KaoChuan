#include "config/config_bridge.h"
#include "config/ConfigManager.h"

#include <QSignalBlocker>
#include <QTimer>
#include <QSettings>
#include <mutex>
#include <string>

#include "Apotheosis.h"
#include "config.h"
#include "crosshair/reticle_templates.h"
#include "capture.h"
#include "runtime/active_hotkey.h"
#include "runtime/inference_session.h"
#include "runtime/config_snapshot.h"
#include "runtime/aim_telemetry.h"

extern std::atomic<bool> detector_model_changed;

ConfigBridge::ConfigBridge() : QObject(nullptr),m_autoSaver([]{
    std::lock_guard<std::recursive_mutex> lock(configMutex);config.saveConfig();
}) {

    connect(&ConfigManager::instance(), &ConfigManager::configChanged,
            this, &ConfigBridge::syncToRuntime);
    connect(&ConfigManager::instance(), &ConfigManager::crosshairEditorChanged,
            this, [] {
        runtime::g_crosshair_edit_hotkey_index.store(ConfigManager::instance().crosshairEditHotkey());
    });
    connect(&ConfigManager::instance(), &ConfigManager::crosshairEditorSynced,
            this, [](int index) {
        runtime::g_crosshair_edit_hotkey_index.store(index);
    });
}

ConfigBridge& ConfigBridge::instance() {
    static ConfigBridge s;
    return s;
}

void ConfigBridge::markDirty() {
    runtime_config::publish();
    m_autoSaver.changed();
}

bool ConfigBridge::autoSavePreference() {
    return ConfigAutoSaver::preference();
}

void ConfigBridge::setAutoSaveEnabled(bool enabled) {
    if(m_autoSaver.setEnabled(enabled))emit autoSaveChanged(enabled);
}

void ConfigBridge::discardPendingSave() { m_autoSaver.cancel(); }

void ConfigBridge::flush() {
    m_autoSaver.flush();
}

void ConfigBridge::onSaveTimeout() { flush(); }

void ConfigBridge::syncToRuntime() {
    auto& cm = ConfigManager::instance();
    const int crosshairEditor=cm.crosshairEditHotkey();cm.setCrosshairEditHotkeySilently(-1);
    std::lock_guard<std::recursive_mutex> lk(configMutex);

    auto qs = [](const QString& s) { return s.toStdString(); };

    const std::string oldCaptureDevice = config.capture_device;
    const std::string oldCaptureSource = config.capture_source;
    const std::string oldCaptureDeviceApi = config.capture_device_api;
    const std::string oldCaptureStreamUrl = config.capture_stream_url;
    const std::string oldCaptureNdiSource = config.capture_ndi_source;
    const std::string oldCaptureL2Device = config.capture_l2_device;
    const std::string oldCaptureDxgiOutput = config.capture_dxgi_output;
    const std::string oldCaptureWgcTarget = config.capture_wgc_target;
    const std::string oldCaptureFormat = config.capture_format;
    const int  oldCaptureWidth  = config.capture_width;
    const int  oldCaptureHeight = config.capture_height;
    const int  oldCaptureFps    = config.capture_fps;
    const bool oldCaptureGpu    = config.capture_gpu_decode;

    config.capture_device     = qs(cm.captureDevice());
    config.capture_source     = qs(cm.captureSource());
    config.capture_device_api = qs(cm.captureDeviceApi());
    config.capture_stream_url = qs(cm.captureStreamUrl());
    config.capture_ndi_source = qs(cm.captureNdiSource());
    config.capture_l2_device  = qs(cm.captureL2Device());
    config.capture_dxgi_output = qs(cm.captureDxgiOutput());
    config.capture_wgc_target = qs(cm.captureWgcTarget());
    config.capture_format     = qs(cm.captureFormat());
    config.capture_width      = cm.captureWidth();
    config.capture_height     = cm.captureHeight();
    config.capture_fps        = cm.captureFps();
    config.capture_gpu_decode = cm.captureGpuDecode();
    config.capture_nv12_direct = cm.captureNv12Direct();
    config.crosshair_inference_overlap = cm.crosshairInferenceOverlap();

    const int oldDetRes = config.detection_resolution;

    std::string oldInput = config.input_method;
    config.input_method      = qs(cm.inputMethod());
    config.makcu_baudrate = cm.makcuBaudrate();
    config.makcu_port     = qs(cm.makcuPort());
    config.makcu_new_baudrate = cm.makcuNewBaudrate();
    config.makcu_new_port     = qs(cm.makcuNewPort());
    config.makcu_new_baudrate_kbd = cm.makcuNewBaudrateKbd();
    config.makcu_new_port_kbd     = qs(cm.makcuNewPortKbd());
    config.kmbox_net_ip       = qs(cm.kmboxNetIp());
    config.kmbox_net_port     = qs(cm.kmboxNetPort());
    config.kmbox_net_uuid     = qs(cm.kmboxNetUuid());
    config.ferrum_port = qs(cm.ferrumPort());
    config.ferrum_baudrate = cm.ferrumBaudrate();
    config.cpbox_port = qs(cm.cpboxPort());
    config.pna_port = qs(cm.pnaPort());
    config.pna_baudrate = cm.pnaBaudrate();
    config.dhzbox_ip = qs(cm.dhzboxIp());
    config.dhzbox_port = cm.dhzboxPort();
    config.dhzbox_key = cm.dhzboxKey();
    config.cat_ip = qs(cm.catIp());
    config.cat_port = cm.catPort();
    config.cat_uuid = qs(cm.catUuid());
    config.cat_monitor_port = cm.catMonitorPort();
    // ★ JANUS 的四个字段：漏掉的话界面能改、跑起来没变（静默失效），
    //   而且切方案时会把上一份方案的值灌回全局配置。
    config.janus_transport = qs(cm.janusTransport());
    config.janus_ip = qs(cm.janusIp());
    config.janus_ip_port = cm.janusIpPort();
    config.janus_port = qs(cm.janusPort());
    config.janus_baudrate = cm.janusBaudrate();
    config.janus_pass_mode = cm.janusPassMode();
    config.janus_mode      = cm.janusMode();
    config.janus_gamepad_config=cm.janusGamepadConfig().toStdString();
    config.janus_mode_hotkey=cm.janusModeHotkey();
    config.janus_pause_aim_when_swapped=cm.janusPauseAimWhenSwapped();
    config.janus_rate = cm.janusRate();
    config.janus_smooth = cm.janusSmooth() ? 1 : 0;
    config.janus_smooth_steps = cm.janusSmoothSteps();
    config.janus_smooth_maxstep = cm.janusSmoothMaxstep();
    config.janus_identity_clone = cm.janusIdentityClone() ? 1 : 0;
    config.janus_inject_timeout_ms = cm.janusInjectTimeoutMs();
    config.janus_kbd_hold_ms = cm.janusKbdHoldMs();
    config.janus_apply_on_connect = cm.janusApplyOnConnect() ? 1 : 0;
    std::string oldModel = config.ai_model;
    const std::string oldPrecision = config.engine_precision;
    config.backend              = "TRT";
    config.ai_model             = qs(cm.aiModel());
    config.engine_precision     = qs(cm.enginePrecision());
    config.int8_calib_dir       = qs(cm.int8CalibDir());
    config.confidence_threshold = cm.confidenceThreshold();
    config.nms_threshold        = cm.nmsThreshold();
    config.max_detections       = kFixedMaxDetections;
    config.small_target_enabled    = cm.smallTargetEnabled();
    config.small_target_confidence = cm.smallTargetConfidence();
    config.small_target_area_frac  = cm.smallTargetAreaFrac();

    config.macro_enabled = cm.macroEnabled();
    config.macro_script_path = qs(cm.macroScriptPath());
    config.macro_primary_button_events = cm.macroPrimaryButtonEvents();

    config.crosshair_rect_w         = cm.crosshairRectW();
    config.crosshair_rect_h         = cm.crosshairRectH();
    config.crosshair_offset_y       = cm.crosshairOffsetY();
    config.crosshair_max_deviation_x_percent=cm.crosshairMaxDeviationXPercent();
    config.crosshair_max_deviation_y_percent=cm.crosshairMaxDeviationYPercent();
    config.crosshair_min_pixel_count = cm.crosshairMinPixelCount();
    config.crosshair_algorithm = cm.crosshairAlgorithm();
    config.crosshair_full_range = cm.crosshairFullRange();
    config.crosshair_template_enabled = cm.crosshairTemplateEnabled();
    config.crosshair_template_ids = qs(cm.crosshairTemplateIds());
    config.crosshair_template_scale = cm.crosshairTemplateScale();
    config.crosshair_reticles = config.crosshair_template_enabled ? crosshair::compileReticles(config.crosshair_template_ids,config.crosshair_template_scale) : nullptr;
    config.crosshair_optimization_enabled = cm.crosshairOptimizationEnabled();
    config.crosshair_activation_delay_ms = cm.crosshairActivationDelayMs();
    config.crosshair_force_new_result = cm.crosshairForceNewResult();
    config.crosshair_require_same_frame = cm.crosshairRequireSameFrame();
    config.crosshair_cache_frames = cm.crosshairCacheFrames();
    config.crosshair_frequency_enabled = cm.crosshairFrequencyEnabled();
    config.crosshair_frequency_multiplier = cm.crosshairFrequencyMultiplier();
    config.crosshair_close_radius   = cm.crosshairCloseRadius();
    config.crosshair_class_id       = cm.crosshairClassId();
    config.crosshair_class_offset_x = cm.crosshairClassOffsetX();
    config.crosshair_class_offset_y = cm.crosshairClassOffsetY();
    config.crosshair_class_min_conf = cm.crosshairClassMinConf();
    config.crosshair_class_fov_w    = cm.crosshairClassFovW();
    config.crosshair_class_fov_h    = cm.crosshairClassFovH();
    config.crosshair_class_color_enhance = cm.crosshairClassColorEnhance();
    config.laser_rect_w = cm.laserRectW();
    config.laser_rect_h = cm.laserRectH();
    config.laser_center_x = cm.laserCenterX();
    config.laser_center_y = cm.laserCenterY();
    config.laser_target_center_x = cm.laserTargetCenterX();
    config.laser_target_center_y = cm.laserTargetCenterY();
    config.laser_target_rect_w = cm.laserTargetRectW();
    config.laser_target_rect_h = cm.laserTargetRectH();
    config.laser_min_pixel_count = cm.laserMinPixelCount();
    config.laser_close_radius = cm.laserCloseRadius();
    config.laser_min_elongation = cm.laserMinElongation();
    config.laser_smooth = cm.laserSmooth();

    {
        auto qcolors = cm.crosshairColors();
        config.crosshair_colors.clear();
        for (const auto& qc : qcolors) {
            CrosshairColorProfileConfig c;
            c.name    = qs(qc.name);
            c.enabled = qc.enabled;
            c.exact_hsv = qc.exactHsv;
            c.h_low   = qc.hLow;
            c.h_high  = qc.hHigh;
            c.s_min   = qc.sMin;
            c.s_max   = qc.sMax;
            c.v_min   = qc.vMin;
            c.v_max   = qc.vMax;
            config.crosshair_colors.push_back(c);
        }
    }

    {
        auto qcolors = cm.laserColors();
        config.laser_colors.clear();
        for (const auto& qc : qcolors) {
            CrosshairColorProfileConfig c;
            c.name = qs(qc.name);
            c.enabled = qc.enabled;
            c.exact_hsv = qc.exactHsv;
            c.h_low = qc.hLow; c.h_high = qc.hHigh;
            c.s_min = qc.sMin; c.s_max = qc.sMax;
            c.v_min = qc.vMin; c.v_max = qc.vMax;
            config.laser_colors.push_back(c);
        }
    }

    config.show_fps   = cm.showFps();
    config.verbose    = cm.verbose();
    config.screenshot_delay = cm.screenshotDelay();
    config.screenshot_button = { cm.screenshotButton().toStdString() };
    config.show_window      = cm.showWindow();
    config.show_preview_status_text = cm.showPreviewStatusText();
    config.replay_record_enabled = cm.replayRecordEnabled();
    config.replay_seconds        = cm.replaySeconds();
    config.replay_playback_speed = cm.replayPlaybackSpeed();
    runtime::ReplayBuffer::instance().setRetentionSeconds(config.replay_seconds);
    runtime::ReplayBuffer::instance().setEnabled(config.replay_record_enabled);

    // 全局选靶与稳定器
    config.target_hysteresis_ratio   = cm.targetHysteresisRatio();
    config.target_max_distance_px    = cm.targetMaxDistancePx();

    const bool captureDeviceChanged =
        config.capture_device != oldCaptureDevice
        || config.capture_source != oldCaptureSource
        || config.capture_device_api != oldCaptureDeviceApi
        || config.capture_stream_url != oldCaptureStreamUrl
        || config.capture_ndi_source != oldCaptureNdiSource
        || config.capture_l2_device != oldCaptureL2Device
        || config.capture_dxgi_output != oldCaptureDxgiOutput
        || config.capture_wgc_target != oldCaptureWgcTarget
        || config.capture_format != oldCaptureFormat
        || config.capture_width  != oldCaptureWidth
        || config.capture_height != oldCaptureHeight
        || config.capture_fps    != oldCaptureFps
        || config.capture_gpu_decode != oldCaptureGpu;
    if (captureDeviceChanged)
        capture_method_changed = true;
    if (config.detection_resolution != oldDetRes)
        detection_resolution_changed = true;
    if (config.capture_fps != oldCaptureFps)
        capture_fps_changed = true;
    if (config.ai_model != oldModel || config.engine_precision != oldPrecision) {
        // 精度变了也要重建引擎 —— .engine 是按精度烘死的, 只换模型名不够。
        detector_model_changed = true;
        std::string model_path = "models/" + config.ai_model;
        runtime::preload_model_metadata(model_path, false);
    }
    if (config.input_method != oldInput)
        input_method_changed = true;

    cm.setCrosshairEditHotkeySilently(crosshairEditor);
    runtime::g_crosshair_edit_hotkey_index.store(crosshairEditor);
    for(int i=0;i<static_cast<int>(config.hotkeys.size())&&i<cm.hotkeyCount();++i){
        if(cm.crosshairProfileConfigured(i)){config.hotkeys[i].crosshair=cm.readCrosshairProfile(i);config.hotkeys[i].crosshair_profile_configured=true;}
    }
    markDirty();
}

void ConfigBridge::syncFromRuntime()
{
    auto& cm = ConfigManager::instance();
    const int crosshairEditor=cm.crosshairEditHotkey();cm.setCrosshairEditHotkeySilently(-1);
    std::lock_guard<std::recursive_mutex> lk(configMutex);

    auto qstr = [](const std::string& s) { return QString::fromStdString(s); };

    QSignalBlocker blocker(&cm);

    cm.setCaptureDevice(qstr(config.capture_device));
    cm.setCaptureSource(qstr(config.capture_source));
    cm.setCaptureDeviceApi(qstr(config.capture_device_api));
    cm.setCaptureStreamUrl(qstr(config.capture_stream_url));
    cm.setCaptureNdiSource(qstr(config.capture_ndi_source));
    cm.setCaptureL2Device(qstr(config.capture_l2_device));
    cm.setCaptureDxgiOutput(qstr(config.capture_dxgi_output));
    cm.setCaptureWgcTarget(qstr(config.capture_wgc_target));
    cm.setCaptureFormat(qstr(config.capture_format));
    cm.setCaptureWidth(config.capture_width);
    cm.setCaptureHeight(config.capture_height);
    cm.setCaptureFps(config.capture_fps);
    cm.setCaptureGpuDecode(config.capture_gpu_decode);
    cm.setCaptureNv12Direct(config.capture_nv12_direct);
    cm.setCrosshairInferenceOverlap(config.crosshair_inference_overlap);
    cm.setDetectionResolution(config.detection_resolution);
    cm.setCircleMask(config.circle_mask);

    cm.setInputMethod(qstr(config.input_method));
    cm.setMakcuBaudrate(config.makcu_baudrate);
    cm.setMakcuPort(qstr(config.makcu_port));
    cm.setMakcuNewBaudrate(config.makcu_new_baudrate);
    cm.setMakcuNewPort(qstr(config.makcu_new_port));
    cm.setMakcuNewBaudrateKbd(config.makcu_new_baudrate_kbd);
    cm.setMakcuNewPortKbd(qstr(config.makcu_new_port_kbd));
    cm.setKmboxNetIp(qstr(config.kmbox_net_ip));
    cm.setKmboxNetPort(qstr(config.kmbox_net_port));
    cm.setKmboxNetUuid(qstr(config.kmbox_net_uuid));
    cm.setFerrumPort(qstr(config.ferrum_port));
    cm.setFerrumBaudrate(config.ferrum_baudrate);
    cm.setCpboxPort(qstr(config.cpbox_port));
    cm.setPnaPort(qstr(config.pna_port));
    cm.setPnaBaudrate(config.pna_baudrate);
    cm.setDhzboxIp(qstr(config.dhzbox_ip));
    cm.setDhzboxPort(config.dhzbox_port);
    cm.setDhzboxKey(config.dhzbox_key);
    cm.setCatIp(qstr(config.cat_ip));
    cm.setCatPort(config.cat_port);
    cm.setCatUuid(qstr(config.cat_uuid));
    cm.setCatMonitorPort(config.cat_monitor_port);
    // 反向同理：切方案后要按新方案重发这三个值, 否则控件里留着旧方案的 janus 配置,
    // 用户在本页改任何别的字段都会把它整片写回 config。
    cm.setJanusTransport(qstr(config.janus_transport));
    cm.setJanusIp(qstr(config.janus_ip));
    cm.setJanusIpPort(config.janus_ip_port);
    cm.setJanusPort(qstr(config.janus_port));
    cm.setJanusBaudrate(config.janus_baudrate);
    cm.setJanusPassMode(config.janus_pass_mode);
    cm.setJanusMode(config.janus_mode);
    cm.setJanusGamepadConfig(QString::fromStdString(config.janus_gamepad_config));
    cm.setJanusModeHotkey(config.janus_mode_hotkey);
    cm.setJanusPauseAimWhenSwapped(config.janus_pause_aim_when_swapped);
    cm.setJanusRate(config.janus_rate);
    cm.setJanusSmooth(config.janus_smooth != 0);
    cm.setJanusSmoothSteps(config.janus_smooth_steps);
    cm.setJanusSmoothMaxstep(config.janus_smooth_maxstep);
    cm.setJanusIdentityClone(config.janus_identity_clone != 0);
    cm.setJanusInjectTimeoutMs(config.janus_inject_timeout_ms);
    cm.setJanusKbdHoldMs(config.janus_kbd_hold_ms);
    cm.setJanusApplyOnConnect(config.janus_apply_on_connect != 0);
    cm.setAiModel(qstr(config.ai_model));
    cm.setEnginePrecision(qstr(config.engine_precision));
    cm.setInt8CalibDir(qstr(config.int8_calib_dir));
    cm.setConfidenceThreshold(config.confidence_threshold);
    cm.setNmsThreshold(config.nms_threshold);
    cm.setMaxDetections(kFixedMaxDetections);
    cm.setSmallTargetEnabled(config.small_target_enabled);
    cm.setSmallTargetConfidence(config.small_target_confidence);
    cm.setSmallTargetAreaFrac(config.small_target_area_frac);

    cm.setMacroEnabled(config.macro_enabled);
    cm.setMacroScriptPath(qstr(config.macro_script_path));
    cm.setMacroPrimaryButtonEvents(config.macro_primary_button_events);

    cm.setCrosshairRectW(config.crosshair_rect_w);
    cm.setCrosshairRectH(config.crosshair_rect_h);
    cm.setCrosshairOffsetY(config.crosshair_offset_y);
    cm.setCrosshairMaxDeviationXPercent(config.crosshair_max_deviation_x_percent);
    cm.setCrosshairMaxDeviationYPercent(config.crosshair_max_deviation_y_percent);
    cm.setCrosshairMinPixelCount(config.crosshair_min_pixel_count);
    cm.setCrosshairAlgorithm(config.crosshair_algorithm);
    cm.setCrosshairFullRange(config.crosshair_full_range);
    cm.setCrosshairTemplateEnabled(config.crosshair_template_enabled);
    cm.setCrosshairTemplateIds(QString::fromStdString(config.crosshair_template_ids));
    cm.setCrosshairTemplateScale(config.crosshair_template_scale);
    cm.setCrosshairOptimizationEnabled(config.crosshair_optimization_enabled);
    cm.setCrosshairActivationDelayMs(config.crosshair_activation_delay_ms);
    cm.setCrosshairForceNewResult(config.crosshair_force_new_result);
    cm.setCrosshairRequireSameFrame(config.crosshair_require_same_frame);
    cm.setCrosshairCacheFrames(config.crosshair_cache_frames);
    cm.setCrosshairFrequencyEnabled(config.crosshair_frequency_enabled);
    cm.setCrosshairFrequencyMultiplier(config.crosshair_frequency_multiplier);
    cm.setCrosshairCloseRadius(config.crosshair_close_radius);
    cm.setCrosshairClassId(config.crosshair_class_id);
    cm.setCrosshairClassOffsetX(config.crosshair_class_offset_x);
    cm.setCrosshairClassOffsetY(config.crosshair_class_offset_y);
    cm.setCrosshairClassMinConf(config.crosshair_class_min_conf);
    cm.setCrosshairClassFovW(config.crosshair_class_fov_w);
    cm.setCrosshairClassFovH(config.crosshair_class_fov_h);
    cm.setCrosshairClassColorEnhance(config.crosshair_class_color_enhance);
    {
        QList<ConfigManager::ClassOption> classOpts;
        classOpts.reserve(static_cast<int>(config.class_filters.size()));
        for (const auto& cf : config.class_filters) {
            classOpts.push_back({cf.class_id, QString::fromUtf8(cf.class_name.c_str())});
        }
        cm.setAvailableClasses(classOpts);
    }
    cm.setLaserRectW(config.laser_rect_w);
    cm.setLaserRectH(config.laser_rect_h);
    cm.setLaserCenterX(config.laser_center_x);
    cm.setLaserCenterY(config.laser_center_y);
    cm.setLaserTargetCenterX(config.laser_target_center_x);
    cm.setLaserTargetCenterY(config.laser_target_center_y);
    cm.setLaserTargetRectW(config.laser_target_rect_w);
    cm.setLaserTargetRectH(config.laser_target_rect_h);
    cm.setLaserMinPixelCount(config.laser_min_pixel_count);
    cm.setLaserCloseRadius(config.laser_close_radius);
    cm.setLaserMinElongation(config.laser_min_elongation);
    cm.setLaserSmooth(config.laser_smooth);
    {
        QList<ConfigManager::ColorProfile> qcolors;
        for (const auto& c : config.crosshair_colors) {
            ConfigManager::ColorProfile qc;
            qc.name    = qstr(c.name);
            qc.enabled = c.enabled;
            qc.exactHsv = c.exact_hsv;
            qc.hLow    = c.h_low;
            qc.hHigh   = c.h_high;
            qc.sMin    = c.s_min;
            qc.sMax    = c.s_max;
            qc.vMin    = c.v_min;
            qc.vMax    = c.v_max;
            qcolors.append(qc);
        }
        cm.setCrosshairColors(qcolors);
    }
    {
        QList<ConfigManager::ColorProfile> qcolors;
        for (const auto& c : config.laser_colors) {
            ConfigManager::ColorProfile qc;
            qc.name = qstr(c.name); qc.enabled = c.enabled;
            qc.exactHsv = c.exact_hsv;
            qc.hLow = c.h_low; qc.hHigh = c.h_high;
            qc.sMin = c.s_min; qc.sMax = c.s_max;
            qc.vMin = c.v_min; qc.vMax = c.v_max;
            qcolors.append(qc);
        }
        cm.setLaserColors(qcolors);
    }
    cm.setShowFps(config.show_fps);
    cm.setVerbose(config.verbose);
    cm.setScreenshotDelay(config.screenshot_delay);
    cm.setScreenshotButton(config.screenshot_button.empty()
        ? QStringLiteral("None")
        : QString::fromStdString(config.screenshot_button.front()));
    cm.setShowWindow(config.show_window);
    cm.setShowPreviewStatusText(config.show_preview_status_text);
    cm.setReplayRecordEnabled(config.replay_record_enabled);
    cm.setReplaySeconds(config.replay_seconds);
    cm.setReplayPlaybackSpeed(config.replay_playback_speed);
    runtime::ReplayBuffer::instance().setRetentionSeconds(config.replay_seconds);
    runtime::ReplayBuffer::instance().setEnabled(config.replay_record_enabled);

    // 全局选靶与稳定器
    cm.setTargetHysteresisRatio(config.target_hysteresis_ratio);
    cm.setTargetMaxDistancePx(config.target_max_distance_px);

    cm.setActiveHotkeyGroup(qstr(config.active_hotkey_group));

    for (int i = static_cast<int>(config.hotkeys.size()); i < cm.hotkeyCount(); )
        cm.removeHotkey(cm.hotkeyCount() - 1);
    for (int i = 0; i < static_cast<int>(config.hotkeys.size()); ++i) {
        const auto& hp = config.hotkeys[i];
        ConfigManager::HotkeyData hd;
        hd.enabled = hp.enabled;
        hd.name = qstr(hp.name);
        hd.group = qstr(hp.group);
        hd.keys.clear();
        for (const auto& k : hp.keys)
            hd.keys.push_back(qstr(k));
        hd.fovX = hp.fovX;
        hd.fovY = hp.fovY;
        {
            QString joined;
            for (size_t ai = 0; ai < hp.aim_classes.size(); ++ai) {
                if (ai > 0) joined.append(';');
                const auto& ac = hp.aim_classes[ai];
                joined.append(QString::number(ac.class_id));
                joined.append(':');
                joined.append(QString::number(ac.y_offset, 'f', 3));
                joined.append(':');
                joined.append(QString::number(ac.y_offset_max, 'f', 3));
                joined.append(':');
                joined.append(QString::number(ac.min_conf, 'f', 3));
                joined.append(':');
                joined.append(QString::number(ac.x_offset, 'f', 3));
                joined.append(':');
                joined.append(QString::number(ac.x_offset_max, 'f', 3));
            }
            hd.aimClasses = joined;
        }
        hd.classCrosshairEnabled = hp.class_crosshair_enabled;
        hd.crosshairDetectEnabled = hp.crosshair_detect_enabled && !hp.class_crosshair_enabled;
        hd.laserDetectEnabled = hp.laser_detect_enabled && !hp.crosshair_detect_enabled && !hp.class_crosshair_enabled;
        hd.dynamicFovEnabled  = hp.dynamic_fov_enabled;
        hd.dynamicFovSize = hp.dynamic_fov_size;
        hd.dynamicFovExpandMs = hp.dynamic_fov_expand_ms;
        hd.dynamicFovShrinkMs = hp.dynamic_fov_shrink_ms;
        hd.maskX = hp.mask_x;
        hd.blockHotkey = hp.block_hotkey;
        hd.blockSecondKeyOnly = hp.block_second_key_only;
        hd.recoilProfile = hp.recoil_profile;
        hd.maskY = hp.mask_y;
        hd.unlockX = hp.unlock_x;
        hd.unlockY = hp.unlock_y;
        hd.autoFlashEnabled = hp.auto_flash_enabled;
        hd.unlockYDelayMs = hp.unlock_y_delay_ms;
        hd.aimDelayMs = hp.aim_delay_ms;
        hd.maskDelayMs = hp.mask_delay_ms;
        hd.ctlEnabled          = hp.ctl_enabled;
        hd.ctlYOffset          = hp.ctl_y_offset;
        hd.ctlYOffsetMax       = hp.ctl_y_offset_max;
        hd.ctlXOffset          = hp.ctl_x_offset;
        hd.ctlXOffsetMax       = hp.ctl_x_offset_max;
        hd.ctlRandomSeed       = hp.ctl_random_seed;
        if (i < cm.hotkeyCount())
            cm.setHotkey(i, hd);
        else
            cm.addHotkey(hd);
        cm.writeCrosshairProfile(i,hp.crosshair,hp.crosshair_profile_configured);
    }
    const int resolvedCrosshairEditor = std::min(crosshairEditor, cm.hotkeyCount() - 1);
    cm.setCrosshairEditHotkeySilently(resolvedCrosshairEditor);
    runtime::g_crosshair_edit_hotkey_index.store(resolvedCrosshairEditor);
}
