cmake_minimum_required(VERSION 3.24)

project(Apotheosis LANGUAGES C CXX)
add_subdirectory(src/lua lua51)
get_filename_component(APOTHEOSIS_REPOSITORY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
if(NOT TARGET janus_host)
    add_subdirectory("${APOTHEOSIS_REPOSITORY_ROOT}/Janus" "${CMAKE_CURRENT_BINARY_DIR}/janus")
endif()
if(NOT TARGET ndi_runtime)
    add_subdirectory("${APOTHEOSIS_REPOSITORY_ROOT}/NDI" "${CMAKE_CURRENT_BINARY_DIR}/ndi")
endif()

if(NOT WIN32)
    message(FATAL_ERROR "Apotheosis only supports Windows builds.")
endif()

if(NOT CMAKE_GENERATOR MATCHES "^Visual Studio (17 2022|18 2026)$|^Ninja( Multi-Config)?$")
    message(FATAL_ERROR "Use Visual Studio 2022/2026 or Ninja with MSVC. Current: ${CMAKE_GENERATOR}")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CUDA_STANDARD 17)
set(CMAKE_CUDA_STANDARD_REQUIRED ON)

# Qt6 requires AUTOMOC for Q_OBJECT macro processing
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(EXISTS "D:/KFGJ/Qt/6.8.3/msvc2022_64")
    set(_DEFAULT_QT_PREFIX "D:/KFGJ/Qt/6.8.3/msvc2022_64")
else()
    set(_DEFAULT_QT_PREFIX "C:/Qt/6.8.3/msvc2022_64")
endif()
set(CMAKE_PREFIX_PATH "${_DEFAULT_QT_PREFIX}" CACHE PATH "Qt6 prefix")

if(NOT CMAKE_CUDA_FLAGS MATCHES "(^| )--allow-unsupported-compiler($| )")
    string(APPEND CMAKE_CUDA_FLAGS " --allow-unsupported-compiler")
endif()
enable_language(CUDA)

set(SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")
# 授权用的 app_secret_k1：构建时注入，不落客户端配置文件。
set(APOTH_K1 "" CACHE STRING "license app_secret_k1 baked into the client")
set(APOTH_RESP_PUB "" CACHE STRING "trusted license response signing public key")
set(APOTH_PIN "" CACHE STRING "trusted server certificate sha256 pin")
set(APOTH_SERVER "https://43.142.96.150:8443" CACHE STRING "trusted license server URL")
if(NOT APOTH_SERVER MATCHES "^https://")
    message(FATAL_ERROR "APOTH_SERVER must use HTTPS")
endif()
add_compile_definitions(APOTH_SERVER="${APOTH_SERVER}")
if(APOTH_K1)
    add_compile_definitions(APOTH_K1="${APOTH_K1}")
endif()
if(APOTH_RESP_PUB)
    add_compile_definitions(APOTH_RESP_PUB="${APOTH_RESP_PUB}")
endif()
if(APOTH_PIN)
    string(LENGTH "${APOTH_PIN}" APOTH_PIN_LENGTH)
    if(NOT APOTH_PIN_LENGTH EQUAL 64 OR NOT APOTH_PIN MATCHES "^[0-9a-fA-F]+$")
        message(FATAL_ERROR "APOTH_PIN must be a 64-character certificate SHA-256 fingerprint")
    endif()
    add_compile_definitions(APOTH_PIN="${APOTH_PIN}")
endif()
set(APOTHEOSIS_OUTPUT_DIR "${CMAKE_BINARY_DIR}/Apotheosis" CACHE PATH "Application runtime output")
file(MAKE_DIRECTORY "${APOTHEOSIS_OUTPUT_DIR}/licenses")
configure_file("${SRC_DIR}/modules/lua-5.1.5/COPYRIGHT" "${APOTHEOSIS_OUTPUT_DIR}/licenses/Lua-5.1.5.txt" COPYONLY)
set(PACKAGES_DIR "${APOTHEOSIS_REPOSITORY_ROOT}/packages" CACHE PATH "NuGet dependencies")
set(OPENCV_ROOT "${SRC_DIR}/modules/opencv/prebuilt/opencv/build" CACHE PATH "OpenCV Windows build root")
set(SERIAL_ROOT "${SRC_DIR}/modules/serial" CACHE PATH "wjwwood serial source root")
set(NPCAP_ROOT "${SRC_DIR}/modules/npcap-sdk" CACHE PATH "Npcap SDK root")
set(TENSORRT_ROOT "${SRC_DIR}/modules/TensorRT-10.15.1.29" CACHE PATH "TensorRT 10.15 root")
if(EXISTS "D:/KFGJ/CUDNN/v9.17")
    set(_DEFAULT_CUDNN_ROOT "D:/KFGJ/CUDNN/v9.17")
else()
    set(_DEFAULT_CUDNN_ROOT "$ENV{ProgramW6432}/NVIDIA/CUDNN/v9.17")
endif()
set(CUDNN_ROOT "${_DEFAULT_CUDNN_ROOT}" CACHE PATH "cuDNN 9 root")
file(GLOB _MSVC_CRT_CANDIDATES LIST_DIRECTORIES true
    "D:/KFGJ/msvc144/VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT"
    "$ENV{ProgramFiles\(x86\)}/Microsoft Visual Studio/*/BuildTools/VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT"
    "$ENV{ProgramW6432}/Microsoft Visual Studio/*/Community/VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT"
    "$ENV{ProgramW6432}/Microsoft Visual Studio/*/Professional/VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT"
    "$ENV{ProgramW6432}/Microsoft Visual Studio/*/Enterprise/VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT")
if(_MSVC_CRT_CANDIDATES)
    list(SORT _MSVC_CRT_CANDIDATES COMPARE NATURAL ORDER DESCENDING)
    list(GET _MSVC_CRT_CANDIDATES 0 _DEFAULT_MSVC_REDIST_DIR)
else()
    set(_DEFAULT_MSVC_REDIST_DIR "$ENV{ProgramW6432}/Microsoft Visual Studio/18/Community/VC/Redist/MSVC/14.50.35710/x64/Microsoft.VC145.CRT")
endif()
set(MSVC_REDIST_DIR "${_DEFAULT_MSVC_REDIST_DIR}" CACHE PATH "MSVC x64 runtime redist")
set(WINDOWS_DEBUGGERS_X64_DIR "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/Debuggers/x64" CACHE PATH "Windows Debugging Tools x64")

function(pick_latest_dir out_var glob_pattern)
    file(GLOB candidates LIST_DIRECTORIES true "${glob_pattern}")
    if(candidates)
        list(SORT candidates COMPARE NATURAL ORDER DESCENDING)
        list(GET candidates 0 latest)
        set(${out_var} "${latest}" PARENT_SCOPE)
    else()
        set(${out_var} "" PARENT_SCOPE)
    endif()
endfunction()

function(require_file path label)
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "${label} not found: ${path}")
    endif()
endfunction()

function(copy_runtime target path)
    if(EXISTS "${path}")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${path}" "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
    endif()
endfunction()

# ★ 2026-09-17: DirectML 后端整条移除, 所以这里不再选 DirectML 风味的 ORT 包。
#   ONNX Runtime 本身【保留】—— model_inspector.cpp 用它读 .onnx 的类别名与
#   输入输出形状 (与推理后端无关, 换模型时要用)。
pick_latest_dir(ONNXRUNTIME_DIR "${PACKAGES_DIR}/Microsoft.ML.OnnxRuntime.*")
pick_latest_dir(OPENCV_VC_DIR "${OPENCV_ROOT}/x64/vc*")
if(OPENCV_VC_DIR STREQUAL "")
    set(OPENCV_VC_DIR "${OPENCV_ROOT}/x64/vc18")
endif()

set(OPENCV_INCLUDE_DIR "${OPENCV_ROOT}/include")
set(OPENCV_LIB "${OPENCV_VC_DIR}/lib/opencv_world4130.lib")
set(OPENCV_DLL "${OPENCV_VC_DIR}/bin/opencv_world4130.dll")

if(DEFINED CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION)
    set(CPPWINRT_INCLUDE_DIR "C:/Program Files (x86)/Windows Kits/10/Include/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/cppwinrt")
endif()
if(NOT EXISTS "${CPPWINRT_INCLUDE_DIR}/winrt/base.h")
    pick_latest_dir(CPPWINRT_INCLUDE_DIR "C:/Program Files (x86)/Windows Kits/10/Include/*/cppwinrt")
endif()

require_file("${OPENCV_INCLUDE_DIR}/opencv2/opencv.hpp" "OpenCV headers")
require_file("${OPENCV_LIB}" "OpenCV library")
require_file("${OPENCV_DLL}" "OpenCV runtime")
# ★ ONNX Runtime 保留: model_inspector.cpp 用它读 .onnx 的类别名/输入输出形状,
#   与 DirectML 后端【无关】。DirectML 已于 2026-09-17 随 DML 后端一起移除
#   (见下方 DIRECTML_DIR / dml_detector 的删除说明)。
require_file("${ONNXRUNTIME_DIR}/build/native/include/onnxruntime_cxx_api.h" "ONNX Runtime headers")
require_file("${ONNXRUNTIME_DIR}/runtimes/win-x64/native/onnxruntime.lib" "ONNX Runtime library")
require_file("${TENSORRT_ROOT}/include/NvInfer.h" "TensorRT headers")
require_file("${TENSORRT_ROOT}/lib/nvinfer_10.lib" "TensorRT nvinfer library")
require_file("${TENSORRT_ROOT}/lib/nvonnxparser_10.lib" "TensorRT nvonnxparser library")
require_file("${CPPWINRT_INCLUDE_DIR}/winrt/base.h" "C++/WinRT headers")
require_file("${MSVC_REDIST_DIR}/vcruntime140.dll" "MSVC runtime redistributables")

find_package(CUDAToolkit REQUIRED)
find_package(Qt6 REQUIRED COMPONENTS Widgets Network)

set(QT_UI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/qt_ui")

# ★ AVA 选靶/瞄点那一组(mouse/ava_exact/, 12 个文件)已于 2026-09-17 删除。
#   它随瞄准控制链一起失去消费者后, 曾以"编进去但没人调"的状态保留了一段时间;
#   现按要求连同构建列表一起移除。
# 原 AVA PIDF 整条管线(pidf_mode1/mode2、postprocess、update、axis_policy、
# aim_movement_pipeline、controller_orchestration、pid_input、qx_curve、
# process_humanization、humanization_math、热键旁路、mouse_output、timed_button)
# 已全部删除。

set(APP_SOURCES
    "${SRC_DIR}/Apotheosis.cpp"
    "${SRC_DIR}/runtime/kx_diagnostics.cpp"
    "${SRC_DIR}/capture/auto_capture.cpp"
    "${SRC_DIR}/capture/image_encoding.cpp"
    "${SRC_DIR}/capture/capture.cpp"
    "${SRC_DIR}/capture/stream_capture.cpp"
    "${SRC_DIR}/capture/ndi_capture.cpp"
    "${SRC_DIR}/capture/l2_protocol.h"
    "${SRC_DIR}/capture/l2_capture.h"
    "${SRC_DIR}/capture/l2_capture.cpp"
    "${SRC_DIR}/capture/dxgi_capture.cpp"
    "${SRC_DIR}/capture/win32_capture.cpp"
    "${SRC_DIR}/capture/wgc_capture.cpp"
    "${SRC_DIR}/capture/wgc_capture.h"
    "${SRC_DIR}/capture/dxgi_capture.h"
    "${SRC_DIR}/capture/dxgi_capture_logic.h"
    "${SRC_DIR}/capture/capture_card_caps.h"
    "${SRC_DIR}/capture/capture_card_probe.h"
    "${SRC_DIR}/capture/capture_utils.cpp"
    "${SRC_DIR}/capture/dshow_capture.cpp"
    "${SRC_DIR}/capture/dshow_capture.h"
    "${SRC_DIR}/capture/dshow_helpers.h"
    "${SRC_DIR}/capture/hws_capture.cpp"
    "${SRC_DIR}/capture/gpu_color_ops.cu"
    "${SRC_DIR}/capture/gpu_jpeg_decoder.cpp"
    "${SRC_DIR}/capture/magewell_capture.cpp"
    "${SRC_DIR}/capture/mf_capture.cpp"
    "${SRC_DIR}/config/config.cpp"
    "${SRC_DIR}/crosshair/crosshair_detector.cpp"
      "${SRC_DIR}/crosshair/laser_detector.cpp"
    "${SRC_DIR}/crosshair/color_picker.cpp"
    "${SRC_DIR}/crosshair/crosshair_runtime.cpp"
    "${SRC_DIR}/crosshair/reticle_templates.cpp"
    "${SRC_DIR}/detector/cuda_preprocess.cu"
    "${SRC_DIR}/detector/detection_buffer.cpp"
    "${SRC_DIR}/detector/model_inspector.cpp"
    "${SRC_DIR}/detector/postProcess.cpp"
    "${SRC_DIR}/detector/trt_detector.cpp"
    "${SRC_DIR}/depth/depth_engine.cpp"
    "${SRC_DIR}/depth/depth_worker.cpp"
    "${SRC_DIR}/runtime/world_state.cpp"
    "${SRC_DIR}/tensorrt/engine_cache_key.cpp"
    "${SRC_DIR}/keyboard/keycodes.cpp"
    "${SRC_DIR}/keyboard/keyboard_listener.cpp"
    "${SRC_DIR}/keyboard/hotkey_blocking.cpp"
    "${SRC_DIR}/macro/macro_engine.cpp"
    "${SRC_DIR}/macro/rule_sources.cpp"
    "${SRC_DIR}/macro/macro_engine.h"
    "${SRC_DIR}/macro/macro_config.h"
    "${SRC_DIR}/mem/cpu_affinity_manager.cpp"
    "${SRC_DIR}/mem/gpu_image.cpp"
    "${SRC_DIR}/mem/gpu_resource_manager.cpp"
    "${SRC_DIR}/model_crypto/model_crypto.cpp"
    "${SRC_DIR}/license/LicenseGate.cpp"
    "${SRC_DIR}/auth/auth_client.cpp"
    "${SRC_DIR}/auth/auth_state.cpp"
    "${SRC_DIR}/modules/makcu/src/makcu.cpp"
    "${SRC_DIR}/modules/makcu/src/serialport.cpp"
    "${SRC_DIR}/mouse/AimbotTarget.cpp"
    # ★ 瞄准控制链已整条删除(2026-09-17): aim_pid / boss_aim / aim_tracker /
    #   aim_scale / aim_path / anchor_filter / auto_stop / trigger_scope /
    #   autotune_* 与 runtime/mouse_thread_loop.cpp 全部移除。
    #   本程序现在只做【采集 → 推理】, 检测结果供预览窗显示。
    "${SRC_DIR}/mouse/Makcu.cpp"
    "${SRC_DIR}/mouse/MakcuNew.cpp"
    # KMBox Net (以太网 UDP) 后端 + 驱动抽象层 (2026-09-15 恢复/新增)。
    # 抽象层的形状移植自 AimMagic 的驱动工厂 FUN_140040ff0 (见 mouse_driver.h)。
    "${SRC_DIR}/mouse/kmboxNetConnection.cpp"
    "${SRC_DIR}/mouse/kmbox_net/kmboxNet.cpp"
    "${SRC_DIR}/mouse/mouse_driver.cpp"
    "${SRC_DIR}/mouse/dhzbox_driver.cpp"
    "${SRC_DIR}/mouse/ferrum_driver.cpp"
    "${SRC_DIR}/mouse/cat_driver.cpp"
    "${SRC_DIR}/mouse/cpbox_driver.cpp"
    # P&A PRO: 串口控制通道 (P&A Native Command + Compact Binary Frame)。
    "${SRC_DIR}/mouse/pna_driver.cpp"
    "${SRC_DIR}/mouse/windows_driver.cpp"
    "${SRC_DIR}/mouse/windows_driver.h"
    "${SRC_DIR}/mouse/mouse.cpp"
    # ── Janus（YD-WCHV4X7-KIT-002 自研固件）后端 ──
    "${SRC_DIR}/mouse/janus_driver.cpp"
    "${SRC_DIR}/overlay/app_log.cpp"
    "${SRC_DIR}/overlay/preview_window.cpp"
    "${SRC_DIR}/runtime/active_hotkey.cpp"
    # 移植后的纯计算控制层。
    "${SRC_DIR}/control/types.cpp"
    "${SRC_DIR}/control/anchor.cpp"
    "${SRC_DIR}/control/recovered_pid.cpp"
    "${SRC_DIR}/control/recovered_tracker.cpp"
    "${SRC_DIR}/control/recovered_aim_controller.cpp"
    "${SRC_DIR}/runtime/aim_loop.cpp"
    "${SRC_DIR}/runtime/optic_recognition.cpp"
    "${SRC_DIR}/runtime/aim_path_config.h"
    # aim_loop_config.cpp 是【纯映射】, 不依赖 OpenCV/Windows ⇒ 逻辑测试也编它。
    "${SRC_DIR}/runtime/aim_loop_config.cpp"
    "${SRC_DIR}/runtime/aim_telemetry.cpp"
    "${SRC_DIR}/runtime/cuda_availability.cpp"
    "${SRC_DIR}/runtime/config_snapshot.cpp"
    "${SRC_DIR}/runtime/config_snapshot.h"
    "${SRC_DIR}/runtime/inference_session.cpp"
    "${SRC_DIR}/runtime/latency_probe.h"
    "${SRC_DIR}/runtime/live_tune.cpp"
    "${SRC_DIR}/runtime/live_tune.h"
    "${SRC_DIR}/runtime/sched_boost.cpp"
    "${SRC_DIR}/runtime/sched_boost.h"
    "${SRC_DIR}/scr/file_picker.cpp"
    "${SRC_DIR}/scr/other_tools.cpp"
    "${SRC_DIR}/tensorrt/nvinf.cpp"
    # Qt UI sources
    "${QT_UI_DIR}/MainWindow.cpp"
    "${QT_UI_DIR}/MainWindow.h"
    "${QT_UI_DIR}/remote/LanTuningServer.cpp"
    "${QT_UI_DIR}/remote/LanTuningServer.h"
    "${QT_UI_DIR}/remote/tuning.qrc"
    "${QT_UI_DIR}/pages/LanTuningPage.cpp"
    "${QT_UI_DIR}/pages/LanTuningPage.h"
    "${QT_UI_DIR}/config/ConfigManager.cpp"
    "${QT_UI_DIR}/config/ConfigManager.h"
    "${QT_UI_DIR}/config/config_profiles.cpp"
    "${QT_UI_DIR}/config/config_profiles.h"
    "${QT_UI_DIR}/config/config_bridge.cpp"
    "${QT_UI_DIR}/config/config_bridge.h"
    "${QT_UI_DIR}/pages/AiModelPage.cpp"
    "${QT_UI_DIR}/pages/AiModelPage.h"
    # ★★ 瞄准设置页 (2026-09-17 第三轮续重建): 热键管理 + 通用控制器层参数。
    #   它同时是 config.hotkeys[] 的唯一界面写入者。
    "${QT_UI_DIR}/pages/AimSettingsPage.cpp"
    "${QT_UI_DIR}/pages/PredictionPage.cpp"
    "${QT_UI_DIR}/pages/PredictionPage.h"
    "${QT_UI_DIR}/widgets/HotkeyActivationWidget.cpp"
    "${QT_UI_DIR}/widgets/HotkeyActivationWidget.h"
    "${QT_UI_DIR}/widgets/TriggerWorkflowEditor.cpp"
    "${QT_UI_DIR}/widgets/TriggerWorkflowEditor.h"
    "${QT_UI_DIR}/widgets/TriggerTargetEditor.cpp"
    "${QT_UI_DIR}/widgets/TriggerTargetEditor.h"
    "${QT_UI_DIR}/pages/AimSettingsPage.h"
    "${QT_UI_DIR}/pages/AutoCapturePage.cpp"
    "${QT_UI_DIR}/pages/AutoCapturePage.h"
    "${QT_UI_DIR}/pages/CapturePage.cpp"
    "${QT_UI_DIR}/pages/CapturePage.h"
    "${QT_UI_DIR}/pages/CrosshairPage.cpp"
    "${QT_UI_DIR}/pages/CrosshairPage.h"
    "${QT_UI_DIR}/widgets/ReticleTemplatePanel.cpp"
    "${QT_UI_DIR}/widgets/ReticleTemplatePanel.h"
    "${QT_UI_DIR}/pages/AimpointRecoilPage.cpp"
    "${QT_UI_DIR}/pages/BallisticTraceDialog.cpp"
    "${QT_UI_DIR}/pages/AimpointRecoilPage.h"
    "${QT_UI_DIR}/pages/AutoFlashPage.cpp"
    "${QT_UI_DIR}/pages/AutoFlashPage.h"
    "${QT_UI_DIR}/pages/MacroPage.cpp"
    "${QT_UI_DIR}/pages/MacroPage.h"
    "${QT_UI_DIR}/widgets/MacroRuleEditor.cpp"
    "${QT_UI_DIR}/widgets/MacroRuleEditor.h"
    "${QT_UI_DIR}/widgets/MacroTriggerCard.cpp"
    "${QT_UI_DIR}/widgets/MacroTriggerCard.h"
    "${QT_UI_DIR}/widgets/MacroConditionList.cpp"
    "${QT_UI_DIR}/widgets/MacroConditionList.h"
    "${QT_UI_DIR}/widgets/MacroActionTimeline.cpp"
    "${QT_UI_DIR}/widgets/MacroActionTimeline.h"
    "${QT_UI_DIR}/widgets/MacroSummary.h"
    "${QT_UI_DIR}/widgets/MacroUiCommon.h"
    "${QT_UI_DIR}/pages/HeadBodyFusionPage.cpp"
    "${QT_UI_DIR}/pages/HeadBodyFusionPage.h"
    "${QT_UI_DIR}/pages/WorldModelPage.cpp"
    "${QT_UI_DIR}/pages/WorldModelPage.h"
    "${QT_UI_DIR}/widgets/WorldSceneView.cpp"
    "${QT_UI_DIR}/widgets/AimRegionEditor.cpp"
    "${QT_UI_DIR}/widgets/AimRegionEditor.h"
    "${QT_UI_DIR}/widgets/WorldSceneView.h"
    "${QT_UI_DIR}/pages/DebugPage.cpp"
    "${QT_UI_DIR}/pages/DebugPage.h"
    "${QT_UI_DIR}/pages/HardwarePage.cpp"
    "${QT_UI_DIR}/pages/HardwarePage.h"
    "${QT_UI_DIR}/pages/JanusControlPage.cpp"
    "${QT_UI_DIR}/pages/JanusControlPage.h"
    "${QT_UI_DIR}/widgets/GamepadTestWidget.cpp"
    "${QT_UI_DIR}/widgets/GamepadTestWidget.h"
    "${QT_UI_DIR}/widgets/GamepadMappingWidget.cpp"
    "${QT_UI_DIR}/widgets/GamepadMappingWidget.h"
    "${QT_UI_DIR}/widgets/gamepad_assets.qrc"
    "${QT_UI_DIR}/widgets/GamepadArtwork.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/mouse/net_keyboard_driver.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/mouse/oliverbox_driver.cpp"
    "${QT_UI_DIR}/hardware/SecondaryBoxWidget.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/janus_watchdog.cpp"
    "${QT_UI_DIR}/hardware/HardwareActions.cpp"
    "${QT_UI_DIR}/hardware/HardwareActions.h"
    "${QT_UI_DIR}/hardware/JanusActions.cpp"
    "${QT_UI_DIR}/hardware/JanusActions.h"
    "${QT_UI_DIR}/hardware/JanusNetBridge.cpp"
    "${QT_UI_DIR}/hardware/JanusNetBridge.h"
    "${QT_UI_DIR}/pages/LogPage.cpp"
    "${QT_UI_DIR}/pages/LogPage.h"
    "${QT_UI_DIR}/pages/ModelToolsPage.cpp"
    "${QT_UI_DIR}/pages/ModelToolsPage.h"
    "${QT_UI_DIR}/pages/OverviewPage.cpp"
    "${QT_UI_DIR}/pages/OverviewPage.h"
    "${QT_UI_DIR}/pages/SessionPage.cpp"
    "${QT_UI_DIR}/pages/SessionPage.h"
    "${QT_UI_DIR}/pages/StatsPage.cpp"
    "${QT_UI_DIR}/pages/StatsPage.h"
    "${QT_UI_DIR}/pages/TargetPage.cpp"
    "${QT_UI_DIR}/pages/TargetPage.h"
    "${QT_UI_DIR}/widgets/CardWidget.cpp"
    "${QT_UI_DIR}/widgets/CardWidget.h"
    "${QT_UI_DIR}/widgets/AimPointMotionEditor.cpp"
    "${QT_UI_DIR}/widgets/AimPointMotionEditor.h"
    "${QT_UI_DIR}/widgets/CurveCanvas.cpp"
    "${QT_UI_DIR}/widgets/CurveCanvas.h"
    "${QT_UI_DIR}/widgets/NeuralCurveTrainer.cpp"
    "${QT_UI_DIR}/widgets/NeuralCurveTrainer.h"
    "${QT_UI_DIR}/widgets/FormKit.cpp"
    "${QT_UI_DIR}/widgets/FormKit.h"
    "${QT_UI_DIR}/widgets/IconFont.cpp"
    "${QT_UI_DIR}/widgets/IconFont.h"
    "${QT_UI_DIR}/widgets/LoginDialog.cpp"
    "${QT_UI_DIR}/widgets/LoginDialog.h"
    "${QT_UI_DIR}/widgets/MetricCard.cpp"
    "${QT_UI_DIR}/widgets/MetricCard.h"
    "${QT_UI_DIR}/widgets/SideNav.cpp"
    "${QT_UI_DIR}/widgets/SideNav.h"
    "${QT_UI_DIR}/widgets/StatusBar.cpp"
    "${QT_UI_DIR}/widgets/StatusBar.h"
    "${QT_UI_DIR}/widgets/StatusPill.cpp"
    "${QT_UI_DIR}/widgets/StatusPill.h"
    "${QT_UI_DIR}/widgets/TelemetryChart.cpp"
    "${QT_UI_DIR}/widgets/TelemetryChart.h"
    "${QT_UI_DIR}/widgets/ToggleSwitch.cpp"
    "${QT_UI_DIR}/widgets/ToggleSwitch.h"
    "${QT_UI_DIR}/widgets/TopNavBar.cpp"
    "${QT_UI_DIR}/widgets/TopNavBar.h"
)

add_library(serial_embedded STATIC
    "${SERIAL_ROOT}/src/serial.cc"
    "${SERIAL_ROOT}/src/impl/win.cc"
    "${SERIAL_ROOT}/src/impl/list_ports/list_ports_win.cc")

target_include_directories(serial_embedded PUBLIC "${SERIAL_ROOT}/include")
target_link_libraries(serial_embedded PUBLIC setupapi)

add_executable(Apotheosis WIN32 ${APP_SOURCES})
option(APOTH_LOCAL_TEST "Build the main application for local use without login or heartbeat" OFF)
if(APOTH_LOCAL_TEST)
    target_compile_definitions(Apotheosis PRIVATE APOTH_LOCAL_TEST)
endif()
if(APOTH_PIN)
    # 证书固定由 shared/pinnedtls/pinned_http.h 用系统 Schannel 在进程内完成：
    # 握手阶段就比对指纹，不需要额外的辅助 exe，也不会往临时目录丢文件。
    message(STATUS "certificate pinning: in-process Schannel")
endif()
target_link_libraries(Apotheosis PRIVATE secur32 ws2_32 crypt32)
target_sources(Apotheosis PRIVATE "${SRC_DIR}/lua/lua_engine.cpp" "${SRC_DIR}/lua/lua_runtime.cpp"
    "${QT_UI_DIR}/pages/LuaPage.cpp" "${QT_UI_DIR}/pages/LuaPage.h")
target_link_libraries(Apotheosis PRIVATE apotheosis_lua51)

# VMProtect：加 -DAPOTH_WITH_VMP=ON 时把授权闸门的关键函数标记为虚拟化
set(APOTH_VMP_SDK "D:/Kaochuan/VMProtect3.9.4Ultimate激活版" CACHE PATH "VMProtect install dir")
option(APOTH_WITH_VMP "compile VMProtect markers into the license gate" OFF)
if(APOTH_WITH_VMP)
    if(NOT EXISTS "${APOTH_VMP_SDK}/Include/C/VMProtectSDK.h")
        message(FATAL_ERROR "VMProtect SDK not found: ${APOTH_VMP_SDK}")
    endif()
    add_compile_definitions(BH_WITH_VMP)
    target_include_directories(Apotheosis PRIVATE "${APOTH_VMP_SDK}/Include/C")
    target_link_libraries(Apotheosis PRIVATE "${APOTH_VMP_SDK}/Lib/Windows/VMProtectSDK64.lib")
    if(APOTH_LOCAL_TEST AND MSVC)
        # The existing VMP project still references the gate markers. Retain
        # their functions in the image without calling them in local mode.
        target_link_options(Apotheosis PRIVATE
            "/INCLUDE:?AdoptSessionFromCommandLine@license@@YA_NHPEAPEAD@Z"
            "/INCLUDE:?VerifySession@license@@YA_NPEAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@PEAH@Z")
    endif()
    message(STATUS "VMProtect markers enabled")
endif()
target_sources(Apotheosis PRIVATE "${APOTHEOSIS_REPOSITORY_ROOT}/shared/qt/style/theme.qrc")
target_sources(Apotheosis PRIVATE "${QT_UI_DIR}/assets/optic_model.qrc" "${QT_UI_DIR}/assets/ballistic_sources.qrc")

# Optional official CPBox runtime. The SDK remains outside the source tree;
# set CPBOX_SDK_ROOT to the extracted cpbox_sdk_final directory to stage its DLL.
set(CPBOX_SDK_ROOT "" CACHE PATH "Root of the official CPBox SDK")
if(CPBOX_SDK_ROOT)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(CPBOX_ARCH "x64")
    else()
        set(CPBOX_ARCH "x86")
    endif()
    set(CPBOX_DLL "${CPBOX_SDK_ROOT}/bin/${CPBOX_ARCH}/cpbox_mouse_dll.dll")
    require_file("${CPBOX_DLL}" "CPBox SDK runtime DLL")
    copy_runtime(Apotheosis "${CPBOX_DLL}")
endif()

# Optional official Magewell SDK. The SDK is installed separately; its files are
# deliberately not copied into the source tree or packaged with the application.
set(MAGEWELL_SDK_ROOT "" CACHE PATH "Root of the Magewell Windows Capture SDK")
if(MAGEWELL_SDK_ROOT)
    find_path(MAGEWELL_SDK_INCLUDE_DIR LibMWCapture/MWCapture.h
        PATHS "${MAGEWELL_SDK_ROOT}/SDKv3/Include" "${MAGEWELL_SDK_ROOT}/Include"
        NO_DEFAULT_PATH)
    find_library(MAGEWELL_SDK_LIBRARY NAMES LibMWCapture
        PATHS "${MAGEWELL_SDK_ROOT}/SDKv3/Lib/x64" "${MAGEWELL_SDK_ROOT}/Lib/x64"
        NO_DEFAULT_PATH)
    if(NOT MAGEWELL_SDK_INCLUDE_DIR OR NOT MAGEWELL_SDK_LIBRARY)
        message(FATAL_ERROR "Magewell SDK headers or x64 import library not found under MAGEWELL_SDK_ROOT")
    endif()
    target_include_directories(Apotheosis PRIVATE "${MAGEWELL_SDK_INCLUDE_DIR}")
    target_link_libraries(Apotheosis PRIVATE "${MAGEWELL_SDK_LIBRARY}")
    target_compile_definitions(Apotheosis PRIVATE APOTHEOSIS_HAS_MAGEWELL_SDK)
    if(MSVC)
        target_link_options(Apotheosis PRIVATE "/DELAYLOAD:LibMWCapture.dll")
    endif()
endif()

# Native code for the deployed Turing/Ampere GPUs; compute_86 PTX provides
# forward JIT compatibility. TensorRT/driver compatibility is still required.
set_target_properties(Apotheosis PROPERTIES
    OUTPUT_NAME "Apotheosis"
    RUNTIME_OUTPUT_DIRECTORY "${APOTHEOSIS_OUTPUT_DIR}"
    CUDA_STANDARD 17
    CUDA_STANDARD_REQUIRED ON
    # 运行机使用的 V100 是 sm_70、CMP 40HX/TU106 是 sm_75，开发机 RTX 3060 是 sm_86。
    # 同时保留 compute_86 PTX，供更新架构的驱动进行前向 JIT，避免再次出现
    # “解码/产帧 FPS 正常，但 CUDA 转色/预处理核无法启动而画面全黑”。
    CUDA_ARCHITECTURES "70-real;75-real;86-real;86-virtual")

foreach(target serial_embedded Apotheosis)
    if(MSVC)
        set_target_properties(${target} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    endif()
endforeach()

target_compile_definitions(Apotheosis PRIVATE UNICODE _UNICODE _WINDOWS NOMINMAX WIN32_LEAN_AND_MEAN USE_CUDA)
target_link_libraries(Apotheosis PRIVATE gdi32 user32)
if(MSVC)
    target_compile_options(Apotheosis PRIVATE
        $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8 /Zc:char8_t->
        $<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8>
        $<$<COMPILE_LANGUAGE:CXX>:/W3>
        $<$<COMPILE_LANGUAGE:CXX>:/sdl>
        $<$<COMPILE_LANGUAGE:CXX>:/wd4005>
        $<$<COMPILE_LANGUAGE:CXX>:/wd4996>
        $<$<COMPILE_LANGUAGE:CXX>:/permissive->
        $<$<COMPILE_LANGUAGE:CXX>:/EHsc>)
    target_link_libraries(Apotheosis PRIVATE delayimp)
    target_link_options(Apotheosis PRIVATE "/ENTRY:mainCRTStartup" "/DELAYLOAD:nvinfer_10.dll" "/DELAYLOAD:nvonnxparser_10.dll")
endif()

target_include_directories(Apotheosis PRIVATE
    "${APOTHEOSIS_EXTRA_INCLUDE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${APOTHEOSIS_REPOSITORY_ROOT}/shared/qt"
    "${SRC_DIR}"
    "${SRC_DIR}/auth"
    "${SRC_DIR}/capture"
    "${SRC_DIR}/config"
    "${SRC_DIR}/crosshair"
    "${SRC_DIR}/detector"
    "${SRC_DIR}/include"
    "${SRC_DIR}/keyboard"
    "${SRC_DIR}/mem"
    "${SRC_DIR}/mouse"
    "${SRC_DIR}/overlay"
    "${SRC_DIR}/runtime"
    "${SRC_DIR}/scr"
    "${SRC_DIR}/tensorrt"
    "${SRC_DIR}/modules/makcu/include"
    "${SERIAL_ROOT}/include"
    "${SRC_DIR}/modules/stb"
    "${NPCAP_ROOT}/Include"
    "${SRC_DIR}/modules/nv-codec-headers"
    "${QT_UI_DIR}"
    "${OPENCV_INCLUDE_DIR}"
    "${ONNXRUNTIME_DIR}/build/native/include"
    "${CPPWINRT_INCLUDE_DIR}"
    "${TENSORRT_ROOT}/include")

if(EXISTS "${CUDNN_ROOT}/include/12.9/cudnn.h")
    target_include_directories(Apotheosis PRIVATE "${CUDNN_ROOT}/include/12.9")
elseif(EXISTS "${CUDNN_ROOT}/include/cudnn.h")
    target_include_directories(Apotheosis PRIVATE "${CUDNN_ROOT}/include")
endif()

target_link_directories(Apotheosis PRIVATE "${TENSORRT_ROOT}/lib")
target_link_libraries(Apotheosis PRIVATE
    serial_embedded
    janus_host
    ndi_runtime
    Qt6::Widgets
    Qt6::Network
    "${OPENCV_LIB}"
    "${ONNXRUNTIME_DIR}/runtimes/win-x64/native/onnxruntime.lib"
    CUDA::cuda_driver
    CUDA::cudart
    CUDA::nvjpeg
    CUDA::nppc
    CUDA::nppicc
    CUDA::nppidei
    "${NPCAP_ROOT}/Lib/x64/wpcap.lib"
    "${NPCAP_ROOT}/Lib/x64/Packet.lib"
    nvinfer_10
    nvonnxparser_10
    bcrypt
    winhttp
    crypt32
    cabinet
    # KMBox Net 走 UDP (mouse/kmbox_net/kmboxNet.cpp 用 winsock)。
    ws2_32
    iphlpapi
    d3d11
    dxgi
    d2d1
    setupapi
    cfgmgr32
    strmiids
    mf
    mfplat
    mfreadwrite
    mfuuid
    ole32
    oleaut32
    winmm
    # MMCSS (AvSetMmThreadCharacteristicsW / AvSetMmThreadPriority) —— 推理线程
    # 的调度保护, 对应原神AI 的 mmcss=true。见 runtime/sched_boost.cpp。
    avrt
    WindowsApp)

copy_runtime(Apotheosis "${APOTHEOSIS_REPOSITORY_ROOT}/shared/qt/assets/apotheosis_logo.png")

copy_runtime(Apotheosis "${OPENCV_DLL}")
copy_runtime(Apotheosis "${OPENCV_VC_DIR}/bin/opencv_videoio_ffmpeg4130_64.dll")
copy_runtime(Apotheosis "${ONNXRUNTIME_DIR}/runtimes/win-x64/native/onnxruntime.dll")
copy_runtime(Apotheosis "${MSVC_REDIST_DIR}/concrt140.dll")
copy_runtime(Apotheosis "${MSVC_REDIST_DIR}/msvcp140.dll")
copy_runtime(Apotheosis "${MSVC_REDIST_DIR}/msvcp140_1.dll")
copy_runtime(Apotheosis "${MSVC_REDIST_DIR}/vcruntime140.dll")
copy_runtime(Apotheosis "${MSVC_REDIST_DIR}/vcruntime140_1.dll")
copy_runtime(Apotheosis "${WINDOWS_DEBUGGERS_X64_DIR}/dbghelp.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/cudart64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/cublas64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/cublasLt64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/cufft64_11.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nvjpeg64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nppc64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nppial64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nppicc64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nppidei64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nppif64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nppig64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nppim64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nppist64_12.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nppitc64_12.dll")
copy_runtime(Apotheosis "${TENSORRT_ROOT}/bin/nvinfer_10.dll")
copy_runtime(Apotheosis "${TENSORRT_ROOT}/bin/nvonnxparser_10.dll")
copy_runtime(Apotheosis "${TENSORRT_ROOT}/bin/nvinfer_plugin_10.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nvrtc64_120_0.dll")
copy_runtime(Apotheosis "${CUDAToolkit_BIN_DIR}/nvrtc-builtins64_129.dll")
copy_runtime(Apotheosis "${APOTHEOSIS_REPOSITORY_ROOT}/NDI/third_party/ndi/runtime/Processing.NDI.Lib.x64.dll")

file(GLOB TENSORRT_RESOURCE_DLLS "${TENSORRT_ROOT}/bin/nvinfer_builder_resource_*.dll")
foreach(runtime_dll IN LISTS TENSORRT_RESOURCE_DLLS)
    copy_runtime(Apotheosis "${runtime_dll}")
endforeach()

# Retain the complete installed CUDA runtime set, including dynamically loaded
# JIT/math/NPP components which are not all visible in the EXE import table.
file(GLOB CUDA_RUNTIME_DLLS "${CUDAToolkit_BIN_DIR}/*.dll")
foreach(runtime_dll IN LISTS CUDA_RUNTIME_DLLS)
    copy_runtime(Apotheosis "${runtime_dll}")
endforeach()

file(GLOB CUDNN_RUNTIME_DLLS "${CUDNN_ROOT}/bin/12.9/*.dll" "${CUDNN_ROOT}/bin/*.dll")
foreach(runtime_dll IN LISTS CUDNN_RUNTIME_DLLS)
    copy_runtime(Apotheosis "${runtime_dll}")
endforeach()

# Deploy Qt6 runtime DLLs next to the executable
add_custom_command(TARGET Apotheosis POST_BUILD
    COMMAND "${CMAKE_PREFIX_PATH}/bin/windeployqt.exe"
            --no-translations --no-opengl-sw --no-system-d3d-compiler
            "$<TARGET_FILE:Apotheosis>"
    VERBATIM)

# Copy Qt UI assets (stylesheet, icon font) into build dir
add_custom_command(TARGET Apotheosis POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Apotheosis>/style"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${APOTHEOSIS_REPOSITORY_ROOT}/shared/qt/style/theme.qss"
            "$<TARGET_FILE_DIR:Apotheosis>/style/theme.qss"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Apotheosis>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${QT_UI_DIR}/assets/tabler-icons.ttf"
            "$<TARGET_FILE_DIR:Apotheosis>/assets/tabler-icons.ttf"
    VERBATIM)

# The workspace selects the NDI sender independently in ../CMakeLists.txt.
add_custom_command(TARGET Apotheosis POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/crosshair_templates"
        "$<TARGET_FILE_DIR:Apotheosis>/assets/crosshair_templates"
    VERBATIM)
