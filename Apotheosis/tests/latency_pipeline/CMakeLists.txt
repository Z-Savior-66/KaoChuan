cmake_minimum_required(VERSION 3.24)
project(PipelineIntegrationChecks LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets Network Svg)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(SRC "${ROOT}/Apotheosis/src")
set(UI "${ROOT}/Apotheosis/qt_ui")
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options(/utf-8 /Zc:char8_t- /EHsc)
add_executable(pipeline_ui_check test_ui.cpp
    "${UI}/config/config_bridge.h" "${UI}/config/ConfigManager.h"
    "${SRC}/runtime/kx_diagnostics.cpp"
    "${UI}/pages/StatsPage.cpp" "${UI}/pages/StatsPage.h"
    "${UI}/widgets/CardWidget.cpp" "${UI}/widgets/CardWidget.h"
    "${UI}/widgets/FormKit.cpp" "${UI}/widgets/ToggleSwitch.cpp" "${UI}/widgets/ToggleSwitch.h"
    "${UI}/widgets/IconFont.cpp" "${SRC}/runtime/aim_telemetry.cpp")
target_include_directories(pipeline_ui_check PRIVATE "${UI}" "${SRC}"
    "D:/Kaochuan/tool/include"
    "D:/Kaochuan/tool/opencv/opencv/build/include")
target_link_libraries(pipeline_ui_check PRIVATE Qt6::Widgets
    "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")

add_executable(kx_diagnostics_check test_kx.cpp "${SRC}/runtime/kx_diagnostics.cpp")
target_include_directories(kx_diagnostics_check PRIVATE "${SRC}")
target_compile_options(kx_diagnostics_check PRIVATE /UNDEBUG)

set(BUILD_JANUS_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${ROOT}/Janus" janus EXCLUDE_FROM_ALL)
add_executable(capture_recovery_check test_recovery.cpp)
target_include_directories(capture_recovery_check PRIVATE "${SRC}")
target_compile_options(capture_recovery_check PRIVATE /UNDEBUG)
target_link_libraries(capture_recovery_check PRIVATE janus_host)
add_executable(independent_response_check test_response.cpp)
target_compile_options(independent_response_check PRIVATE /UNDEBUG)
target_link_libraries(independent_response_check PRIVATE janus_host)
add_executable(legacy_gamepad_check "${ROOT}/Janus/firmware/tests/test_gamepad.c")
add_executable(legacy_mapping_check "${ROOT}/Janus/firmware/tests/test_gamepad_mapping.c")
foreach(t legacy_gamepad_check legacy_mapping_check)
    set_property(TARGET ${t} PROPERTY C_STANDARD 11)
    target_compile_options(${t} PRIVATE /UNDEBUG)
    target_include_directories(${t} PRIVATE "${ROOT}/Janus/firmware/User")
    target_link_libraries(${t} PRIVATE janus_host)
endforeach()
add_executable(janus_bridge_check test_bridge.cpp
    "${UI}/hardware/JanusNetBridge.cpp" "${UI}/hardware/JanusNetBridge.h"
    "${SRC}/mouse/janus_driver.cpp" "${SRC}/mouse/kmbox_net/kmboxNet.cpp")
target_include_directories(janus_bridge_check PRIVATE "${UI}/hardware" "${SRC}" "${SRC}/mouse" "D:/Kaochuan/tool/include")
target_compile_options(janus_bridge_check PRIVATE /UNDEBUG)
target_link_libraries(janus_bridge_check PRIVATE Qt6::Core Qt6::Network janus_host ws2_32 advapi32)
add_library(pipeline_control_core STATIC
    "${SRC}/control/types.cpp" "${SRC}/control/anchor.cpp" "${SRC}/control/recovered_pid.cpp"
    "${SRC}/control/recovered_tracker.cpp" "${SRC}/control/recovered_aim_controller.cpp")
target_include_directories(pipeline_control_core PUBLIC "${SRC}")
add_executable(reacquire_latency_check test_reacquire.cpp)
target_link_libraries(reacquire_latency_check PRIVATE pipeline_control_core)
target_compile_options(reacquire_latency_check PRIVATE /UNDEBUG)
add_executable(legacy_controller_check "${ROOT}/Apotheosis/tests/controller_dynamics/test_dynamics.cpp")
target_link_libraries(legacy_controller_check PRIVATE pipeline_control_core)
add_executable(aim_motion_check "${ROOT}/Apotheosis/tests/controller_dynamics/test_aim_motion.cpp")
target_link_libraries(aim_motion_check PRIVATE pipeline_control_core)
add_executable(world_logic_check "${ROOT}/Apotheosis/tests/world_model_tests/test_logic.cpp"
    "${SRC}/config/config.cpp" "${SRC}/runtime/world_state.cpp" "${SRC}/runtime/aim_loop_config.cpp")
target_include_directories(world_logic_check PRIVATE "${UI}" "${SRC}/config"
    "D:/Kaochuan/tool/opencv/opencv/build/include" "D:/Kaochuan/tool/include"
    "D:/Kaochuan/tool/cuda/include" "D:/Kaochuan/tool/TensorRT-10.15.1.29/include")
target_link_libraries(world_logic_check PRIVATE pipeline_control_core ws2_32
    "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")
add_executable(pid_modes_ui_check test_pid_ui.cpp "${SRC}/config/config.cpp")
target_include_directories(pid_modes_ui_check PRIVATE "${UI}" "${SRC}" "${SRC}/config"
    "D:/Kaochuan/tool/include" "D:/Kaochuan/tool/opencv/opencv/build/include")
target_link_libraries(pid_modes_ui_check PRIVATE pipeline_control_core Qt6::Widgets ws2_32
    "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")
add_executable(requested_features_check test_requested_features.cpp "${SRC}/config/config.cpp")
add_executable(ballistic_check test_ballistic.cpp "${SRC}/config/config.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-reference/types.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-reference/anchor.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-reference/recovered_pid.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-reference/recovered_tracker.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-reference/recovered_aim_controller.cpp")
target_include_directories(ballistic_check PRIVATE "${ROOT}/build/local-release/pipeline-checks" "${UI}" "${SRC}" "${SRC}/config"
    "D:/Kaochuan/tool/include" "D:/Kaochuan/tool/opencv/opencv/build/include")
target_link_libraries(ballistic_check PRIVATE pipeline_control_core Qt6::Widgets ws2_32
    "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")

add_executable(ballistic_stability_check ballistic_stability_bench.cpp
    "${SRC}/control/types.cpp" "${SRC}/control/anchor.cpp" "${SRC}/control/recovered_pid.cpp"
    "${SRC}/control/recovered_tracker.cpp" "${SRC}/control/recovered_aim_controller.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-stability/reference/types.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-stability/reference/anchor.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-stability/reference/recovered_pid.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-stability/reference/recovered_tracker.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-stability/reference/recovered_aim_controller.cpp")
target_include_directories(ballistic_stability_check PRIVATE "${ROOT}/build/local-release/pipeline-checks" "${SRC}")
target_compile_definitions(ballistic_stability_check PRIVATE APOTH_BALLISTIC_BENCH)
add_executable(ballistic_trial_bench ballistic_trial_bench.cpp
    "${SRC}/control/types.cpp" "${SRC}/control/anchor.cpp" "${SRC}/control/recovered_pid.cpp"
    "${SRC}/control/recovered_tracker.cpp" "${SRC}/control/recovered_aim_controller.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/types.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/anchor.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/recovered_pid.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/recovered_tracker.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/recovered_aim_controller.cpp")
target_include_directories(ballistic_trial_bench PRIVATE "${ROOT}/build/local-release/pipeline-checks" "${SRC}")
target_compile_definitions(ballistic_trial_bench PRIVATE APOTH_BALLISTIC_BENCH)

add_executable(observed_prediction_bench observed_prediction_bench.cpp
    "${ROOT}/build/local-release/pipeline-checks/observed-prediction/reference/types.cpp"
    "${ROOT}/build/local-release/pipeline-checks/observed-prediction/reference/anchor.cpp"
    "${ROOT}/build/local-release/pipeline-checks/observed-prediction/reference/recovered_pid.cpp"
    "${ROOT}/build/local-release/pipeline-checks/observed-prediction/reference/recovered_tracker.cpp"
    "${ROOT}/build/local-release/pipeline-checks/observed-prediction/reference/recovered_aim_controller.cpp")
target_link_libraries(observed_prediction_bench PRIVATE pipeline_control_core)
target_include_directories(observed_prediction_bench PRIVATE "${ROOT}/build/local-release/pipeline-checks")
add_executable(observed_prediction_check test_observed_prediction.cpp
    "${UI}/remote/LanTuningServer.cpp" "${UI}/remote/LanTuningServer.h"
    "${UI}/widgets/ToggleSwitch.cpp" "${UI}/widgets/ToggleSwitch.h"
    "${SRC}/config/config.cpp" "${UI}/pages/PredictionPage.cpp" "${UI}/pages/PredictionPage.h"
    "${UI}/config/ConfigManager.h" "${UI}/config/config_bridge.h"
    "${UI}/widgets/CardWidget.cpp" "${UI}/widgets/FormKit.cpp" "${UI}/widgets/IconFont.cpp"
    "${ROOT}/build/local-release/pipeline-checks/observed-prediction/reference/types.cpp"
    "${ROOT}/build/local-release/pipeline-checks/observed-prediction/reference/anchor.cpp"
    "${ROOT}/build/local-release/pipeline-checks/observed-prediction/reference/recovered_pid.cpp"
    "${ROOT}/build/local-release/pipeline-checks/observed-prediction/reference/recovered_tracker.cpp"
    "${ROOT}/build/local-release/pipeline-checks/observed-prediction/reference/recovered_aim_controller.cpp")
target_include_directories(observed_prediction_check PRIVATE "${ROOT}/build/local-release/pipeline-checks" "${UI}" "${SRC}/config" "D:/Kaochuan/tool/include" "D:/Kaochuan/tool/opencv/opencv/build/include")
target_link_libraries(observed_prediction_check PRIVATE pipeline_control_core Qt6::Widgets ws2_32 "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")
target_include_directories(observed_prediction_check PRIVATE "${ROOT}/shared/qt")
target_link_libraries(observed_prediction_check PRIVATE Qt6::Network)
get_target_property(PREDICTION_TEST_SOURCES observed_prediction_check SOURCES)
get_target_property(PREDICTION_TEST_INCLUDES observed_prediction_check INCLUDE_DIRECTORIES)
list(REMOVE_ITEM PREDICTION_TEST_SOURCES test_observed_prediction.cpp)
add_executable(prediction_sampling_check test_prediction_sampling.cpp ${PREDICTION_TEST_SOURCES})
target_include_directories(prediction_sampling_check PRIVATE ${PREDICTION_TEST_INCLUDES})
target_include_directories(prediction_sampling_check PRIVATE "${SRC}/control")
target_link_libraries(prediction_sampling_check PRIVATE pipeline_control_core Qt6::Widgets Qt6::Network ws2_32 "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")
add_executable(nov15_features_check test_nov15_features.cpp ${PREDICTION_TEST_SOURCES})
target_sources(nov15_features_check PRIVATE "${UI}/assets/ballistic_sources.qrc" "${SRC}/crosshair/crosshair_detector.cpp" "${SRC}/crosshair/reticle_templates.cpp")
target_sources(nov15_features_check PRIVATE "${UI}/pages/BallisticTraceDialog.cpp")
target_sources(nov15_features_check PRIVATE "${UI}/pages/AutoFlashPage.cpp" "${UI}/remote/tuning.qrc")
target_sources(nov15_features_check PRIVATE "${SRC}/runtime/optic_recognition.cpp" "${SRC}/mem/gpu_image.cpp")
target_sources(nov15_features_check PRIVATE "${SRC}/runtime/aim_loop_config.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/types.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/anchor.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/recovered_pid.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/recovered_tracker.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/recovered_aim_controller.cpp"
    "${SRC}/capture/auto_capture.cpp" "${SRC}/capture/image_encoding.cpp" "${SRC}/runtime/kx_diagnostics.cpp" "${SRC}/runtime/aim_telemetry.cpp"
    "${UI}/pages/AutoCapturePage.cpp" "${UI}/pages/AutoCapturePage.h" "${UI}/pages/StatsPage.cpp" "${UI}/pages/StatsPage.h" "${UI}/widgets/MacroConditionList.cpp"
    "${UI}/widgets/AimRegionEditor.cpp" "${UI}/widgets/AimRegionEditor.h" "${UI}/widgets/AimPointMotionEditor.cpp" "${UI}/widgets/AimPointMotionEditor.h"
    "${UI}/pages/AimSettingsPage.cpp" "${UI}/pages/AimSettingsPage.h" "${UI}/pages/AimpointRecoilPage.cpp" "${UI}/pages/AimpointRecoilPage.h"
    "${UI}/pages/TargetPage.cpp" "${UI}/pages/TargetPage.h" "${UI}/widgets/CurveCanvas.cpp" "${UI}/widgets/CurveCanvas.h"
    "${UI}/widgets/NeuralCurveTrainer.cpp" "${UI}/widgets/HotkeyActivationWidget.cpp" "${UI}/widgets/HotkeyActivationWidget.h"
    "${UI}/widgets/TriggerWorkflowEditor.cpp" "${UI}/widgets/TriggerWorkflowEditor.h" "${UI}/widgets/TriggerTargetEditor.cpp" "${UI}/widgets/TriggerTargetEditor.h")
target_include_directories(nov15_features_check PRIVATE "D:/Kaochuan/tool/cuda/include")
target_sources(nov15_features_check PRIVATE
    "${UI}/widgets/TopNavBar.cpp" "${UI}/widgets/TopNavBar.h"
    "${UI}/widgets/SideNav.cpp" "${UI}/widgets/SideNav.h"
    "${UI}/widgets/StatusPill.cpp" "${UI}/widgets/StatusPill.h"
    "${UI}/widgets/StatusBar.cpp" "${UI}/widgets/StatusBar.h"
    "${ROOT}/shared/qt/style/theme.qrc")
set_target_properties(nov15_features_check PROPERTIES AUTORCC ON)
target_link_libraries(nov15_features_check PRIVATE Qt6::Svg)
target_link_libraries(nov15_features_check PRIVATE "D:/Kaochuan/tool/cuda/lib/x64/cudart.lib")
foreach(part detector capture mem mouse keyboard include)
    target_include_directories(nov15_features_check PRIVATE "${SRC}/${part}")
endforeach()
target_include_directories(nov15_features_check PRIVATE "D:/Kaochuan/tool/TensorRT-10.15.1.29/include")
target_include_directories(nov15_features_check PRIVATE "D:/Kaochuan/tool/serial/include" "${SRC}/modules/makcu/include" "${ROOT}/Janus/host")
target_include_directories(nov15_features_check PRIVATE ${PREDICTION_TEST_INCLUDES} "${ROOT}/shared/qt")
target_link_libraries(nov15_features_check PRIVATE pipeline_control_core Qt6::Widgets Qt6::Network ws2_32 "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")
add_library(nov15_widgets_compile OBJECT
    "${UI}/MainWindow.cpp" "${UI}/pages/AimSettingsPage.cpp" "${UI}/pages/MacroPage.cpp" "${UI}/pages/AutoCapturePage.cpp"
    "${UI}/widgets/TriggerWorkflowEditor.cpp" "${SRC}/macro/macro_engine.cpp" "${SRC}/capture/auto_capture.cpp")
target_include_directories(nov15_widgets_compile PRIVATE "${UI}" "${SRC}" "${SRC}/config" "${ROOT}/shared/qt"
    "D:/Kaochuan/tool/include" "D:/Kaochuan/tool/opencv/opencv/build/include" "D:/Kaochuan/tool/cuda/include" "D:/Kaochuan/tool/TensorRT-10.15.1.29/include")
target_link_libraries(nov15_widgets_compile PRIVATE Qt6::Widgets Qt6::Network)
foreach(part auth capture config crosshair detector include keyboard mem mouse overlay runtime scr tensorrt modules/makcu/include modules/stb modules/nv-codec-headers)
    target_include_directories(nov15_widgets_compile PRIVATE "${SRC}/${part}")
endforeach()
target_include_directories(nov15_widgets_compile PRIVATE "${ROOT}/Apotheosis" "D:/Kaochuan/tool/serial/include")
target_include_directories(nov15_widgets_compile PRIVATE "${ROOT}/Janus/host")
target_sources(nov15_widgets_compile PRIVATE "${SRC}/detector/trt_detector.cpp" "${SRC}/runtime/aim_loop.cpp" "${ROOT}/Apotheosis/client/modeltool/main.cpp")
target_sources(nov15_widgets_compile PRIVATE "${SRC}/keyboard/keyboard_listener.cpp" "${SRC}/runtime/optic_recognition.cpp" "${UI}/pages/StatsPage.cpp")
add_executable(optic_probe optic_probe.cpp)
target_include_directories(optic_probe PRIVATE "${SRC}" "D:/Kaochuan/tool/opencv/opencv/build/include")
target_link_libraries(optic_probe PRIVATE "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")
add_executable(prediction_history_check test_prediction_history.cpp
    "${ROOT}/build/local-release/pipeline-checks/pid-references/classic_reference/recovered_pid.cpp"
    "${ROOT}/build/local-release/pipeline-checks/pid-references/observed_reference/types.cpp"
    "${ROOT}/build/local-release/pipeline-checks/pid-references/observed_reference/anchor.cpp"
    "${ROOT}/build/local-release/pipeline-checks/pid-references/observed_reference/recovered_pid.cpp"
    "${ROOT}/build/local-release/pipeline-checks/pid-references/observed_reference/recovered_tracker.cpp"
    "${ROOT}/build/local-release/pipeline-checks/pid-references/observed_reference/recovered_aim_controller.cpp")
target_include_directories(prediction_history_check PRIVATE "${ROOT}/build/local-release/pipeline-checks/pid-references")
target_include_directories(prediction_history_check PRIVATE "${ROOT}/build/local-release/pipeline-checks")
target_link_libraries(prediction_history_check PRIVATE pipeline_control_core)
target_include_directories(requested_features_check PRIVATE "${UI}" "${SRC}" "${SRC}/config"
    "D:/Kaochuan/tool/include" "D:/Kaochuan/tool/opencv/opencv/build/include")
target_link_libraries(requested_features_check PRIVATE pipeline_control_core Qt6::Widgets ws2_32
    "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")
set(FW "${ROOT}/Janus/firmware")
add_executable(response_dispatch_check "${FW}/tests/test_dispatch.c" "${FW}/tests/stubs-lite/test_link_stub.c"
    "${FW}/User/dispatch.c" "${FW}/User/state.c" "${FW}/User/proto.c" "${FW}/User/link.c"
    "${FW}/User/runtime_perf.c" "${FW}/User/hid_diag.c" "${FW}/User/gamepad.c")
target_include_directories(response_dispatch_check PRIVATE "${FW}/User" "${FW}/tests/stubs-lite")
set_property(TARGET response_dispatch_check PROPERTY C_STANDARD 11)
target_compile_options(response_dispatch_check PRIVATE /UNDEBUG)
add_executable(response_flash_check "${FW}/tests/test_config_safety.c" "${FW}/User/cfg_store.c"
    "${FW}/User/safety.c" "${FW}/User/proto.c" "${FW}/User/state.c" "${FW}/User/gamepad.c")
target_include_directories(response_flash_check PRIVATE "${FW}/tests/runtime-stubs" "${FW}/User" "${FW}/tests/stubs-lite")
set_property(TARGET response_flash_check PROPERTY C_STANDARD 11)
target_compile_options(response_flash_check PRIVATE /UNDEBUG)
add_executable(response_protocol_check "${FW}/tests/verify_janus_proto.cpp" "${FW}/User/proto.c")
target_include_directories(response_protocol_check PRIVATE "${FW}/User" "${FW}/tests/stubs-lite" "${ROOT}/Janus/host/janus")
target_compile_options(response_protocol_check PRIVATE /UNDEBUG)
target_link_libraries(response_protocol_check PRIVATE janus_host)
add_executable(response_ui_check test_response_ui.cpp
    "${UI}/config/config_bridge.h" "${UI}/hardware/SecondaryBoxWidget.cpp" "${UI}/hardware/SecondaryBoxWidget.h"
    "${UI}/pages/JanusControlPage.cpp" "${UI}/pages/JanusControlPage.h"
    "${UI}/hardware/JanusNetBridge.cpp" "${UI}/hardware/JanusNetBridge.h"
    "${UI}/hardware/JanusActions.cpp" "${UI}/hardware/HardwareActions.cpp" "${UI}/hardware/HardwareActions.h"
    "${UI}/config/ConfigManager.cpp" "${UI}/config/ConfigManager.h" "${SRC}/config/config.cpp"
    "${SRC}/mouse/janus_driver.cpp" "${UI}/widgets/GamepadMappingWidget.cpp" "${UI}/widgets/GamepadMappingWidget.h"
    "${UI}/widgets/GamepadTestWidget.cpp" "${UI}/widgets/gamepad_assets.qrc"
    "${UI}/widgets/CardWidget.cpp" "${UI}/widgets/CardWidget.h" "${UI}/widgets/FormKit.cpp"
    "${UI}/widgets/ToggleSwitch.cpp" "${UI}/widgets/ToggleSwitch.h" "${UI}/widgets/IconFont.cpp")
set_target_properties(response_ui_check PROPERTIES AUTORCC ON)
target_compile_options(response_ui_check PRIVATE /UNDEBUG)
target_include_directories(response_ui_check PRIVATE "${UI}" "${SRC}" "${SRC}/config" "D:/Kaochuan/tool/include")
target_link_libraries(response_ui_check PRIVATE Qt6::Widgets Qt6::Network janus_host ws2_32 advapi32)

add_executable(janus_watchdog_check test_requested_watchdog.cpp "${SRC}/runtime/janus_watchdog.cpp" "${SRC}/mouse/janus_driver.cpp")
target_include_directories(janus_watchdog_check PRIVATE "${SRC}" "${SRC}/config" "D:/Kaochuan/tool/include")
target_compile_options(janus_watchdog_check PRIVATE /UNDEBUG)
target_link_libraries(janus_watchdog_check PRIVATE Qt6::Core janus_host ws2_32)

add_subdirectory("${ROOT}/Apotheosis/tests/input_routing" input-routing)

add_executable(net_keyboard_check test_net_keyboard.cpp "${SRC}/mouse/net_keyboard_driver.cpp")
target_include_directories(net_keyboard_check PRIVATE "${SRC}")
target_compile_options(net_keyboard_check PRIVATE /UNDEBUG)
target_link_libraries(net_keyboard_check PRIVATE ws2_32)

set(DHZ_DRIVER_SOURCE_DIR "${SRC}/mouse" CACHE PATH "DHZ source for production or original-code reproduction")
option(DHZ_LEGACY_BASELINE "Expect the original DHZ defects" OFF)
add_executable(dhz_recovery_check test_dhz.cpp "${DHZ_DRIVER_SOURCE_DIR}/dhzbox_driver.cpp")
target_include_directories(dhz_recovery_check PRIVATE "${DHZ_DRIVER_SOURCE_DIR}" "${SRC}/mouse")
target_compile_options(dhz_recovery_check PRIVATE /UNDEBUG)
target_link_libraries(dhz_recovery_check PRIVATE ws2_32)
if(DHZ_LEGACY_BASELINE)
    target_compile_definitions(dhz_recovery_check PRIVATE DHZ_LEGACY_BASELINE)
endif()

add_executable(layout_delay_check test_layout_delay.cpp)
target_compile_options(layout_delay_check PRIVATE /UNDEBUG)
target_link_libraries(layout_delay_check PRIVATE janus_host)

add_executable(gamepad_controls_check test_gamepad_controls.cpp)
target_compile_options(gamepad_controls_check PRIVATE /UNDEBUG)
target_link_libraries(gamepad_controls_check PRIVATE janus_host)

add_executable(ballistic_trial_check test_ballistic_trial.cpp "${SRC}/config/config.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-reference/types.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-reference/anchor.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-reference/recovered_pid.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-reference/recovered_tracker.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-reference/recovered_aim_controller.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/types.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/anchor.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/recovered_pid.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/recovered_tracker.cpp"
    "${ROOT}/build/local-release/pipeline-checks/ballistic-trial/reference/recovered_aim_controller.cpp")
target_include_directories(ballistic_trial_check PRIVATE "${ROOT}/build/local-release/pipeline-checks" "${UI}" "${SRC}" "${SRC}/config"
    "D:/Kaochuan/tool/include" "D:/Kaochuan/tool/opencv/opencv/build/include")
target_link_libraries(ballistic_trial_check PRIVATE pipeline_control_core Qt6::Widgets ws2_32
    "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")

# Reuse the application's existing ONNX Runtime; no new runtime environment.
set(OPTIC_ORT "D:/Kaochuan/tool/packages/Microsoft.ML.OnnxRuntime.1.22.0")
foreach(target nov15_features_check nov15_widgets_compile)
    target_include_directories(${target} PRIVATE "${OPTIC_ORT}/build/native/include")
endforeach()
target_link_libraries(nov15_features_check PRIVATE "${OPTIC_ORT}/runtimes/win-x64/native/onnxruntime.lib")
target_compile_definitions(nov15_features_check PRIVATE ORT_API_MANUAL_INIT)
add_executable(optic_shape_check test_optic_shape.cpp "${SRC}/runtime/optic_recognition.cpp"
    "${SRC}/mem/gpu_image.cpp" "${UI}/assets/optic_model.qrc")
set_target_properties(optic_shape_check PROPERTIES AUTORCC ON)
target_compile_definitions(optic_shape_check PRIVATE ORT_API_MANUAL_INIT)
target_include_directories(optic_shape_check PRIVATE "${SRC}" "${OPTIC_ORT}/build/native/include"
    "D:/Kaochuan/tool/opencv/opencv/build/include" "D:/Kaochuan/tool/cuda/include")
target_link_libraries(optic_shape_check PRIVATE Qt6::Widgets "${OPTIC_ORT}/runtimes/win-x64/native/onnxruntime.lib"
    "D:/Kaochuan/tool/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib" "D:/Kaochuan/tool/cuda/lib/x64/cudart.lib")
