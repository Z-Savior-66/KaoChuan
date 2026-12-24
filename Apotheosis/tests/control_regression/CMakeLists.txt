cmake_minimum_required(VERSION 3.24)
project(ControlRegression LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options(/utf-8 /Zc:char8_t- /EHsc)
include_directories("${ROOT}/Apotheosis/src" "${ROOT}/Apotheosis/qt_ui")
add_executable(control_regression test_logic.cpp
    "${ROOT}/Apotheosis/src/mouse/dhzbox_driver.cpp"
    "${ROOT}/Apotheosis/src/control/types.cpp")
target_link_libraries(control_regression PRIVATE ws2_32)
add_executable(trigger_timing_regression test_trigger_timing.cpp
    "${ROOT}/Apotheosis/src/control/types.cpp")
add_executable(switch31_regression test_switch31.cpp)
add_executable(auto_save_regression test_auto_save.cpp)
target_link_libraries(auto_save_regression PRIVATE Qt6::Core)
add_executable(macro_ui_regression test_ui.cpp
    "${ROOT}/Apotheosis/qt_ui/widgets/MacroTriggerCard.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/MacroConditionList.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/MacroActionTimeline.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/MacroRuleEditor.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/CardWidget.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/ToggleSwitch.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/FormKit.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/IconFont.cpp")
target_link_libraries(macro_ui_regression PRIVATE Qt6::Widgets)

set(CROSSHAIR_TEST_OPENCV_ROOT "${ROOT}/build/toolchain/opencv/opencv/build" CACHE PATH "Bundled OpenCV for crosshair UI regression")
add_executable(crosshair_ui_regression test_crosshair_ui.cpp
    "${ROOT}/Apotheosis/qt_ui/widgets/TriggerWorkflowEditor.cpp"
    "${ROOT}/Apotheosis/src/crosshair/reticle_templates.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/ReticleTemplatePanel.cpp"
    "${ROOT}/Apotheosis/qt_ui/pages/CrosshairPage.cpp"
    "${ROOT}/Apotheosis/qt_ui/config/ConfigManager.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/CardWidget.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/ToggleSwitch.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/FormKit.cpp"
    "${ROOT}/Apotheosis/qt_ui/widgets/IconFont.cpp"
    "${ROOT}/Apotheosis/src/config/config.cpp"
    "${ROOT}/Apotheosis/src/crosshair/color_picker.cpp")
target_include_directories(crosshair_ui_regression PRIVATE
    "${ROOT}/Apotheosis/src/config" "${CROSSHAIR_TEST_OPENCV_ROOT}/include")
target_link_libraries(crosshair_ui_regression PRIVATE Qt6::Widgets ws2_32
    "${CROSSHAIR_TEST_OPENCV_ROOT}/x64/vc16/lib/opencv_world4130.lib")

get_filename_component(FEATURE_TEST_TOOLCHAIN_ROOT "${CROSSHAIR_TEST_OPENCV_ROOT}/../../.." ABSOLUTE)
add_executable(win32_capture_regression test_win32_capture.cpp
    "${ROOT}/Apotheosis/src/capture/win32_capture.cpp")
target_include_directories(win32_capture_regression PRIVATE
    "${CROSSHAIR_TEST_OPENCV_ROOT}/include" "${FEATURE_TEST_TOOLCHAIN_ROOT}/cuda/include")
target_link_libraries(win32_capture_regression PRIVATE gdi32 user32
    "${CROSSHAIR_TEST_OPENCV_ROOT}/x64/vc16/lib/opencv_world4130.lib"
    "${FEATURE_TEST_TOOLCHAIN_ROOT}/cuda/lib/x64/cudart.lib")
