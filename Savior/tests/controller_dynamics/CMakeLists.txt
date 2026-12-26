cmake_minimum_required(VERSION 3.24)
project(ControllerDynamics LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(CORE "${ROOT}/src/control")
add_executable(controller_dynamics test_dynamics.cpp
    "${CORE}/types.cpp" "${CORE}/anchor.cpp" "${CORE}/recovered_pid.cpp"
    "${CORE}/recovered_tracker.cpp" "${CORE}/recovered_aim_controller.cpp")
target_include_directories(controller_dynamics PRIVATE "${ROOT}/src")
if(MSVC)
    target_compile_options(controller_dynamics PRIVATE /utf-8 /EHsc /W4)
    target_compile_definitions(controller_dynamics PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
enable_testing()
add_test(NAME controller_dynamics COMMAND controller_dynamics)
add_executable(aim_point_motion test_aim_motion.cpp
    "${CORE}/types.cpp" "${CORE}/anchor.cpp" "${CORE}/recovered_pid.cpp"
    "${CORE}/recovered_tracker.cpp" "${CORE}/recovered_aim_controller.cpp")
target_include_directories(aim_point_motion PRIVATE "${ROOT}/src")
if(MSVC)
    target_compile_options(aim_point_motion PRIVATE /utf-8 /EHsc /W4)
    target_compile_definitions(aim_point_motion PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
add_test(NAME aim_point_motion COMMAND aim_point_motion)


add_executable(tracking_feedback test_tracking_feedback.cpp
    "${CORE}/types.cpp" "${CORE}/anchor.cpp" "${CORE}/recovered_pid.cpp"
    "${CORE}/recovered_tracker.cpp" "${CORE}/recovered_aim_controller.cpp")
target_include_directories(tracking_feedback PRIVATE "${ROOT}/src")
if(MSVC)
    target_compile_options(tracking_feedback PRIVATE /utf-8 /EHsc /W4)
    target_compile_definitions(tracking_feedback PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
add_test(NAME tracking_feedback COMMAND tracking_feedback)

add_executable(motion_timing test_motion_timing.cpp
    "${CORE}/types.cpp" "${CORE}/anchor.cpp" "${CORE}/recovered_pid.cpp"
    "${CORE}/recovered_tracker.cpp" "${CORE}/recovered_aim_controller.cpp")
target_include_directories(motion_timing PRIVATE "${ROOT}/src")
if(MSVC)
    target_compile_options(motion_timing PRIVATE /utf-8 /EHsc /W4)
    target_compile_definitions(motion_timing PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
add_test(NAME motion_timing COMMAND motion_timing)

add_executable(manual_lead test_manual_lead.cpp
    "${CORE}/types.cpp" "${CORE}/anchor.cpp" "${CORE}/recovered_pid.cpp"
    "${CORE}/recovered_tracker.cpp" "${CORE}/recovered_aim_controller.cpp")
target_include_directories(manual_lead PRIVATE "${ROOT}/src")
if(MSVC)
    target_compile_options(manual_lead PRIVATE /utf-8 /EHsc /W4)
    target_compile_definitions(manual_lead PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
add_test(NAME manual_lead COMMAND manual_lead)

add_executable(lead_observation test_lead_observation.cpp
    "${CORE}/types.cpp" "${CORE}/anchor.cpp" "${CORE}/recovered_pid.cpp"
    "${CORE}/recovered_tracker.cpp" "${CORE}/recovered_aim_controller.cpp")
target_include_directories(lead_observation PRIVATE "${ROOT}/src")
if(MSVC)
    target_compile_options(lead_observation PRIVATE /utf-8 /EHsc /W4)
    target_compile_definitions(lead_observation PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
add_test(NAME lead_observation COMMAND lead_observation)

add_executable(lead_error_builder test_lead_error_builder.cpp "${CORE}/recovered_pid.cpp")
target_include_directories(lead_error_builder PRIVATE "${ROOT}/src")
add_test(NAME lead_error_builder COMMAND lead_error_builder)

add_executable(lead_stability test_lead_stability.cpp "${CORE}/recovered_pid.cpp")
target_include_directories(lead_stability PRIVATE "${ROOT}/src")
add_test(NAME lead_stability COMMAND lead_stability)

add_executable(feature_motion test_feature_motion.cpp
    "${CORE}/types.cpp" "${CORE}/anchor.cpp" "${CORE}/recovered_pid.cpp"
    "${CORE}/recovered_tracker.cpp" "${CORE}/recovered_aim_controller.cpp")
target_include_directories(feature_motion PRIVATE "${ROOT}/src")
if(MSVC)
    target_compile_options(feature_motion PRIVATE /utf-8 /EHsc /W4)
    target_compile_definitions(feature_motion PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
add_test(NAME feature_motion COMMAND feature_motion)

if(DEFINED PID_REFERENCE_DIR)
    add_executable(pid_modes test_pid_modes.cpp
        "${CORE}/types.cpp" "${CORE}/anchor.cpp" "${CORE}/recovered_pid.cpp"
        "${CORE}/recovered_tracker.cpp" "${CORE}/recovered_aim_controller.cpp"
        "${PID_REFERENCE_DIR}/classic_reference/recovered_pid.cpp"
        "${PID_REFERENCE_DIR}/observed_reference/types.cpp"
        "${PID_REFERENCE_DIR}/observed_reference/anchor.cpp"
        "${PID_REFERENCE_DIR}/observed_reference/recovered_pid.cpp"
        "${PID_REFERENCE_DIR}/observed_reference/recovered_tracker.cpp"
        "${PID_REFERENCE_DIR}/observed_reference/recovered_aim_controller.cpp")
    target_include_directories(pid_modes PRIVATE "${ROOT}/src" "${PID_REFERENCE_DIR}")
    if(MSVC)
        target_compile_options(pid_modes PRIVATE /utf-8 /EHsc /W4)
        target_compile_definitions(pid_modes PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
    add_test(NAME pid_modes COMMAND pid_modes)
    add_executable(baseline_motion_timing "${PID_REFERENCE_DIR}/baseline_motion_timing.cpp"
        "${PID_REFERENCE_DIR}/classic_reference/types.cpp"
        "${PID_REFERENCE_DIR}/classic_reference/anchor.cpp"
        "${PID_REFERENCE_DIR}/classic_reference/recovered_pid.cpp"
        "${PID_REFERENCE_DIR}/classic_reference/recovered_tracker.cpp"
        "${PID_REFERENCE_DIR}/classic_reference/recovered_aim_controller.cpp")
    target_include_directories(baseline_motion_timing PRIVATE "${ROOT}/src" "${PID_REFERENCE_DIR}")
    if(MSVC)
        target_compile_options(baseline_motion_timing PRIVATE /utf-8 /EHsc /W4)
        target_compile_definitions(baseline_motion_timing PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
endif()
