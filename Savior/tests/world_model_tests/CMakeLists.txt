cmake_minimum_required(VERSION 3.24)
project(WorldModelTests LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_AUTOMOC ON)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(TC "${ROOT}/build/toolchain" CACHE PATH "Portable test dependencies")
set(CMAKE_PREFIX_PATH "${TC}/qt/6.8.3/msvc2022_64")
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options(/utf-8 /Zc:char8_t- /EHsc)
include_directories("${ROOT}/Savior/src" "${ROOT}/Savior/src/config" "${ROOT}/Savior/qt_ui"
    "${TC}/opencv/opencv/build/include" "${TC}/TensorRT-10.15.1.29/include" "${TC}/cuda/include" "${TC}/include")
set(CORE "${ROOT}/Savior/src/control")
add_subdirectory("${ROOT}/Savior/src/lua" lua51)
add_executable(world_logic test_logic.cpp "${CORE}/types.cpp" "${CORE}/anchor.cpp"
    "${CORE}/recovered_tracker.cpp" "${CORE}/recovered_pid.cpp" "${CORE}/recovered_aim_controller.cpp"
    "${ROOT}/Savior/src/config/config.cpp" "${ROOT}/Savior/src/runtime/world_state.cpp")
target_sources(world_logic PRIVATE "${ROOT}/Savior/src/runtime/aim_loop_config.cpp")
target_link_libraries(world_logic PRIVATE ws2_32 "${TC}/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")
add_executable(depth_probe depth_probe.cpp "${ROOT}/Savior/src/depth/depth_engine.cpp"
    "${ROOT}/Savior/src/depth/depth_worker.cpp" "${ROOT}/Savior/src/mem/gpu_image.cpp")
target_link_libraries(depth_probe PRIVATE
    "${TC}/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib"
    "${TC}/TensorRT-10.15.1.29/lib/nvinfer_10.lib" "${TC}/TensorRT-10.15.1.29/lib/nvonnxparser_10.lib"
    "${TC}/cuda/lib/x64/cudart.lib")
add_executable(world_ui test_ui.cpp
    "${ROOT}/Savior/src/crosshair/crosshair_detector.cpp"
    "${ROOT}/Savior/src/crosshair/reticle_templates.cpp"
    "${ROOT}/Savior/qt_ui/pages/AimpointRecoilPage.cpp"
    "${ROOT}/Savior/qt_ui/pages/BallisticTraceDialog.cpp"
    "${ROOT}/Savior/qt_ui/widgets/TopNavBar.cpp" "${ROOT}/Savior/qt_ui/widgets/TopNavBar.h"
    "${ROOT}/Savior/qt_ui/widgets/StatusPill.cpp"
    "${ROOT}/Savior/qt_ui/pages/SessionPage.cpp" "${ROOT}/Savior/qt_ui/pages/SessionPage.h"
    "${ROOT}/Savior/qt_ui/pages/LuaPage.cpp" "${ROOT}/Savior/qt_ui/pages/LuaPage.h"
    "${ROOT}/Savior/src/lua/lua_engine.cpp"
    "${CORE}/types.cpp"
    "${ROOT}/Savior/qt_ui/widgets/AimRegionEditor.cpp"
    "${ROOT}/Savior/qt_ui/widgets/AimPointMotionEditor.cpp" "${ROOT}/Savior/qt_ui/widgets/AimPointMotionEditor.h"
    "${ROOT}/Savior/qt_ui/pages/AutoFlashPage.cpp"
    "${ROOT}/Savior/src/runtime/aim_telemetry.cpp"
    "${ROOT}/Savior/qt_ui/widgets/WorldSceneView.cpp"
    "${ROOT}/Savior/qt_ui/pages/HeadBodyFusionPage.cpp"
    "${ROOT}/Savior/qt_ui/pages/AutoCapturePage.cpp"
    "${ROOT}/Savior/qt_ui/pages/WorldModelPage.cpp" "${ROOT}/Savior/qt_ui/config/ConfigManager.cpp"
    "${ROOT}/Savior/qt_ui/config/config_bridge.h" "${ROOT}/Savior/qt_ui/widgets/CardWidget.cpp"
    "${ROOT}/Savior/qt_ui/widgets/FormKit.cpp" "${ROOT}/Savior/qt_ui/widgets/ToggleSwitch.cpp"
    "${ROOT}/Savior/qt_ui/widgets/IconFont.cpp" "${ROOT}/Savior/src/config/config.cpp"
    "${ROOT}/Savior/src/runtime/world_state.cpp")
target_link_libraries(world_ui PRIVATE Qt6::Widgets ws2_32 savior_lua51
    "${TC}/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib")
add_executable(capture_regression test_capture.cpp "${ROOT}/Savior/src/capture/auto_capture.cpp"
    "${ROOT}/Savior/src/capture/image_encoding.cpp" "${ROOT}/Savior/src/config/config.cpp"
    "${ROOT}/Savior/src/mem/gpu_image.cpp")
target_link_libraries(capture_regression PRIVATE ws2_32
    "${TC}/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib" "${TC}/cuda/lib/x64/cudart.lib")

add_executable(wgc_probe wgc_probe.cpp "${ROOT}/Savior/src/capture/wgc_capture.cpp" "${ROOT}/Savior/src/mem/gpu_image.cpp")
target_include_directories(wgc_probe PRIVATE "${ROOT}/NDI" "${TC}/msvc/Windows Kits/10/Include/10.0.26100.0/cppwinrt")
target_link_libraries(wgc_probe PRIVATE Qt6::Widgets d3d11 dxgi WindowsApp
    "${TC}/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib" "${TC}/cuda/lib/x64/cudart.lib")
