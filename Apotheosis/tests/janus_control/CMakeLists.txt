cmake_minimum_required(VERSION 3.24)
project(JanusControlRegression LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Core Widgets)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(BUILD_JANUS_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${ROOT}/Janus" janus)
add_executable(janus_control_regression test_control.cpp
    "${ROOT}/Apotheosis/qt_ui/hardware/HardwareActions.cpp"
    "${ROOT}/Apotheosis/qt_ui/hardware/HardwareActions.h"
    "${ROOT}/Apotheosis/qt_ui/hardware/JanusActions.cpp"
    "${ROOT}/Apotheosis/qt_ui/config/ConfigManager.cpp"
    "${ROOT}/Apotheosis/qt_ui/config/ConfigManager.h"
    "${ROOT}/Apotheosis/src/config/config.cpp"
    "${ROOT}/Apotheosis/src/mouse/janus_driver.cpp")
target_compile_definitions(janus_control_regression PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(janus_control_regression PRIVATE /utf-8 /Zc:char8_t- /EHsc /UNDEBUG)
target_include_directories(janus_control_regression PRIVATE
    "${ROOT}/Apotheosis/qt_ui" "${ROOT}/Apotheosis/src" "${ROOT}/Apotheosis/src/config"
    "D:/Kaochuan/tool/include")
target_link_libraries(janus_control_regression PRIVATE Qt6::Core janus_host ws2_32)
enable_testing()
add_test(NAME janus_control_headless COMMAND janus_control_regression)

add_executable(janus_baud_ui test_baud_ui.cpp)
target_compile_options(janus_baud_ui PRIVATE /utf-8 /Zc:char8_t- /EHsc /UNDEBUG)
target_include_directories(janus_baud_ui PRIVATE "${ROOT}/Apotheosis/qt_ui")
target_link_libraries(janus_baud_ui PRIVATE Qt6::Widgets janus_host)
add_test(NAME janus_baud_ui COMMAND janus_baud_ui)

add_executable(janus_gamepad_ui test_gamepad_ui.cpp "${ROOT}/Apotheosis/qt_ui/widgets/gamepad_assets.qrc")
set_target_properties(janus_gamepad_ui PROPERTIES AUTORCC ON)
target_compile_definitions(janus_gamepad_ui PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN TEST_THEME_FILE="${ROOT}/shared/qt/style/theme.qss")
target_compile_options(janus_gamepad_ui PRIVATE /utf-8 /Zc:char8_t- /EHsc /UNDEBUG)
target_include_directories(janus_gamepad_ui PRIVATE "${ROOT}/Apotheosis/qt_ui")
target_link_libraries(janus_gamepad_ui PRIVATE Qt6::Widgets)
add_test(NAME janus_gamepad_ui COMMAND janus_gamepad_ui)

add_executable(janus_mapping_ui test_mapping_ui.cpp "${ROOT}/Apotheosis/qt_ui/widgets/GamepadMappingWidget.h" "${ROOT}/Apotheosis/qt_ui/widgets/gamepad_assets.qrc")
set_target_properties(janus_mapping_ui PROPERTIES AUTORCC ON)
target_compile_definitions(janus_mapping_ui PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN TEST_THEME_FILE="${ROOT}/shared/qt/style/theme.qss")
target_compile_options(janus_mapping_ui PRIVATE /utf-8 /Zc:char8_t- /EHsc /UNDEBUG)
target_include_directories(janus_mapping_ui PRIVATE "${ROOT}/Apotheosis/qt_ui")
target_link_libraries(janus_mapping_ui PRIVATE Qt6::Widgets janus_host)
add_test(NAME janus_mapping_ui COMMAND janus_mapping_ui)
