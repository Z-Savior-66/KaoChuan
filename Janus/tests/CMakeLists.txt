set(FIRMWARE "${CMAKE_CURRENT_SOURCE_DIR}/../firmware")
set(APOTHEOSIS_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../../Apotheosis/src")

function(janus_test name)
    add_executable(${name} ${ARGN})
    target_compile_features(${name} PRIVATE c_std_11 cxx_std_20)
    target_include_directories(${name} PRIVATE "${FIRMWARE}/User" "${FIRMWARE}/tests/stubs-lite"
        "${CMAKE_CURRENT_SOURCE_DIR}/../host/janus")
    if(MSVC)
        target_compile_options(${name} PRIVATE /utf-8 /Zc:char8_t- /UNDEBUG)
    else()
        target_compile_options(${name} PRIVATE -UNDEBUG $<$<COMPILE_LANGUAGE:CXX>:-fno-char8_t>)
    endif()
    add_test(NAME ${name} COMMAND ${name})
endfunction()

janus_test(janus_firmware_logic "${FIRMWARE}/tests/test_logic.c" "${FIRMWARE}/User/proto.c" "${FIRMWARE}/User/state.c")
janus_test(janus_temporal_overlap "${FIRMWARE}/tests/test_temporal_overlap.c")
janus_test(janus_hid_map "${FIRMWARE}/tests/test_hid_map.c" "${FIRMWARE}/User/hid_report_map.c")
janus_test(janus_hid_diag "${FIRMWARE}/tests/test_hid_diag.c" "${FIRMWARE}/User/hid_diag.c" "${FIRMWARE}/User/state.c")
janus_test(janus_gamepad "${FIRMWARE}/tests/test_gamepad.c" "${FIRMWARE}/User/gamepad.c")
janus_test(janus_gamepad_mapping "${FIRMWARE}/tests/test_gamepad_mapping.c" "${FIRMWARE}/User/gamepad.c")
janus_test(janus_usb_split "${FIRMWARE}/tests/test_usb_split.c" "${FIRMWARE}/User/usb_split.c")
janus_test(janus_hid_cadence "${FIRMWARE}/tests/test_hid_cadence.c" "${FIRMWARE}/User/hid_cadence.c")
janus_test(janus_clone_control "${FIRMWARE}/tests/test_clone_control.c" "${FIRMWARE}/User/clone_control.c")
janus_test(janus_clone_host_ep0 "${FIRMWARE}/tests/test_clone_host_ep0.c" "${FIRMWARE}/User/clone_host_ep0.c")
janus_test(janus_clone_out "${FIRMWARE}/tests/test_clone_out.c" "${FIRMWARE}/User/clone_out.c")
janus_test(janus_usb_desc "${FIRMWARE}/tests/test_usb_desc.c" "${FIRMWARE}/User/usb_desc.c" "${FIRMWARE}/User/hid_report_map.c")
janus_test(janus_led "${FIRMWARE}/tests/test_led.c" "${FIRMWARE}/User/led_rgb.c")
janus_test(janus_async_push "${FIRMWARE}/tests/test_async_push.c" "${FIRMWARE}/User/safety.c"
    "${FIRMWARE}/User/link.c" "${FIRMWARE}/User/proto.c" "${FIRMWARE}/User/state.c")
janus_test(janus_clone_source "${FIRMWARE}/tests/test_clone_source.c" "${FIRMWARE}/User/clone_source.c"
    "${FIRMWARE}/User/hid_clone.c" "${FIRMWARE}/User/hid_report_map.c")
janus_test(janus_clone_stream "${FIRMWARE}/tests/test_clone_stream.c" "${FIRMWARE}/User/clone_stream.c"
    "${FIRMWARE}/User/state.c" "${FIRMWARE}/User/hid_clone.c" "${FIRMWARE}/User/hid_report_map.c")
janus_test(janus_customer_rog_output "${FIRMWARE}/tests/test_customer_rog_output.c"
    "${FIRMWARE}/User/clone_source.c" "${FIRMWARE}/User/clone_stream.c" "${FIRMWARE}/User/state.c"
    "${FIRMWARE}/User/hid_clone.c" "${FIRMWARE}/User/hid_report_map.c"
    "${FIRMWARE}/User/hid_diag.c" "${FIRMWARE}/User/runtime_perf.c")
janus_test(janus_hid_boundaries "${FIRMWARE}/tests/test_hid_boundaries.c" "${FIRMWARE}/User/hid_report_map.c")
janus_test(janus_hid_fuzz "${FIRMWARE}/tests/fuzz_hid_protocol.c" "${FIRMWARE}/User/hid_report_map.c"
    "${FIRMWARE}/User/hid_clone.c" "${FIRMWARE}/User/proto.c")
option(JANUS_FUZZ_ASAN "Instrument the native randomized descriptor/protocol test" OFF)
if(MSVC AND JANUS_FUZZ_ASAN)
    target_compile_options(janus_hid_fuzz PRIVATE /fsanitize=address /Zi)
    target_link_options(janus_hid_fuzz PRIVATE /INCREMENTAL:NO /DEBUG)
    get_filename_component(janus_compiler_dir "${CMAKE_C_COMPILER}" DIRECTORY)
    add_custom_command(TARGET janus_hid_fuzz POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${janus_compiler_dir}/clang_rt.asan_dynamic-x86_64.dll" "$<TARGET_FILE_DIR:janus_hid_fuzz>")
endif()
janus_test(janus_hid_output "${FIRMWARE}/tests/test_hid_output.c" "${FIRMWARE}/User/hid_output.c" "${FIRMWARE}/User/state.c")
janus_test(janus_eth_runtime "${FIRMWARE}/tests/test_eth_runtime.c" "${FIRMWARE}/User/link_eth.c"
    "${FIRMWARE}/User/link.c" "${FIRMWARE}/User/dispatch.c" "${FIRMWARE}/User/proto.c" "${FIRMWARE}/User/state.c")
target_include_directories(janus_eth_runtime BEFORE PRIVATE "${FIRMWARE}/tests/runtime-stubs")
if(WIN32)
    janus_test(janus_config_safety "${FIRMWARE}/tests/test_config_safety.c" "${FIRMWARE}/User/cfg_store.c"
        "${FIRMWARE}/User/safety.c" "${FIRMWARE}/User/proto.c" "${FIRMWARE}/User/state.c")
    target_include_directories(janus_config_safety BEFORE PRIVATE "${FIRMWARE}/tests/runtime-stubs")
endif()
janus_test(janus_dispatch "${FIRMWARE}/tests/test_dispatch.c" "${FIRMWARE}/tests/stubs-lite/test_link_stub.c"
    "${FIRMWARE}/User/dispatch.c" "${FIRMWARE}/User/state.c" "${FIRMWARE}/User/proto.c" "${FIRMWARE}/User/link.c")
target_sources(janus_dispatch PRIVATE "${FIRMWARE}/User/runtime_perf.c")
target_sources(janus_eth_runtime PRIVATE "${FIRMWARE}/User/runtime_perf.c")
janus_test(janus_clone "${FIRMWARE}/tests/test_clone.c" "${FIRMWARE}/User/hid_clone.c" "${FIRMWARE}/User/hid_report_map.c")
janus_test(janus_host_runtime "${FIRMWARE}/tests/test_host_runtime.c" "${FIRMWARE}/User/host_hid.c"
    "${FIRMWARE}/User/host_hub_km002.c" "${FIRMWARE}/User/state.c" "${FIRMWARE}/User/hid_report_map.c"
    "${FIRMWARE}/User/host_clone.c" "${FIRMWARE}/User/clone_source.c" "${FIRMWARE}/User/hid_clone.c"
    "${FIRMWARE}/User/clone_stream.c" "${FIRMWARE}/User/clone_control.c")
target_sources(janus_host_runtime PRIVATE "${FIRMWARE}/User/host_poll.c" "${FIRMWARE}/User/hid_cadence.c")
target_sources(janus_host_runtime PRIVATE "${FIRMWARE}/User/host_descriptor.c")
foreach(diag_target janus_dispatch janus_eth_runtime janus_host_runtime janus_clone_stream janus_hid_output)
    target_sources(${diag_target} PRIVATE "${FIRMWARE}/User/hid_diag.c")
endforeach()
foreach(diag_target janus_host_runtime janus_clone_stream janus_hid_output)
    target_sources(${diag_target} PRIVATE "${FIRMWARE}/User/runtime_perf.c")
endforeach()
target_include_directories(janus_host_runtime BEFORE PRIVATE "${FIRMWARE}/tests/host-stubs")
janus_test(janus_host_descriptor "${FIRMWARE}/tests/test_host_descriptor.c" "${FIRMWARE}/User/host_descriptor.c")
target_include_directories(janus_host_descriptor BEFORE PRIVATE "${FIRMWARE}/tests/host-stubs")
janus_test(janus_host_poll "${FIRMWARE}/tests/test_host_poll.c" "${FIRMWARE}/User/host_poll.c"
    "${FIRMWARE}/User/hid_cadence.c" "${FIRMWARE}/User/clone_source.c"
    "${FIRMWARE}/User/hid_clone.c" "${FIRMWARE}/User/hid_report_map.c")
target_include_directories(janus_host_poll BEFORE PRIVATE "${FIRMWARE}/tests/host-stubs")
janus_test(janus_protocol "${FIRMWARE}/tests/verify_janus_proto.cpp" "${FIRMWARE}/User/proto.c")
janus_test(janus_connection "${FIRMWARE}/tests/janus_connection_test.cpp" "${FIRMWARE}/User/proto.c")
target_link_libraries(janus_protocol PRIVATE janus_host)
target_link_libraries(janus_connection PRIVATE janus_host)
janus_test(janus_serial_connect "${FIRMWARE}/tests/test_serial_connect.cpp")
target_link_libraries(janus_serial_connect PRIVATE janus_host)
janus_test(janus_fast_send "${FIRMWARE}/tests/test_fast_send.cpp" "${FIRMWARE}/User/proto.c")
target_link_libraries(janus_fast_send PRIVATE janus_host)
target_include_directories(janus_fast_send PRIVATE "${APOTHEOSIS_SRC}/mouse")
janus_test(janus_serial_runtime "${FIRMWARE}/tests/test_serial_runtime.c"
    "${FIRMWARE}/User/link_serial.c" "${FIRMWARE}/User/runtime_perf.c")
target_include_directories(janus_serial_runtime BEFORE PRIVATE "${FIRMWARE}/tests/serial-stubs")
janus_test(janus_perf_timer "${FIRMWARE}/tests/test_perf_timer.c" "${FIRMWARE}/User/runtime_perf.c")
target_compile_definitions(janus_perf_timer PRIVATE JANUS_PERF_TIMER_TEST=1)
target_include_directories(janus_perf_timer BEFORE PRIVATE "${FIRMWARE}/tests/perf-stubs")
target_sources(janus_connection PRIVATE "${APOTHEOSIS_SRC}/mouse/janus_driver.cpp")
target_include_directories(janus_connection PRIVATE "${APOTHEOSIS_SRC}")
foreach(test_name wiring_expr driver_iface)
    janus_test(janus_${test_name} "${FIRMWARE}/tests/janus_${test_name}_test.cpp" "${APOTHEOSIS_SRC}/mouse/janus_driver.cpp")
    target_include_directories(janus_${test_name} PRIVATE "${APOTHEOSIS_SRC}" "${APOTHEOSIS_SRC}/mouse")
    target_link_libraries(janus_${test_name} PRIVATE janus_host)
endforeach()
if(MSVC AND JANUS_FUZZ_ASAN)
    foreach(target janus_clone_control janus_clone_out janus_clone_stream janus_clone_source
                   janus_host_descriptor janus_host_poll janus_usb_desc janus_serial_runtime)
        target_compile_options(${target} PRIVATE /fsanitize=address /Zi)
        target_link_options(${target} PRIVATE /INCREMENTAL:NO /DEBUG)
    endforeach()
endif()

foreach(gp_target janus_dispatch janus_eth_runtime janus_config_safety)
    if(TARGET ${gp_target})
        target_sources(${gp_target} PRIVATE "${FIRMWARE}/User/gamepad.c")
    endif()
endforeach()
janus_test(janus_kmnet "${FIRMWARE}/tests/test_kmnet.cpp")
target_link_libraries(janus_kmnet PRIVATE janus_host)
if(WIN32)
    find_package(Qt6 REQUIRED COMPONENTS Core Network)
    janus_test(janus_net_bridge "${FIRMWARE}/tests/test_net_bridge.cpp"
        "${APOTHEOSIS_SRC}/../qt_ui/hardware/JanusNetBridge.cpp"
        "${APOTHEOSIS_SRC}/../qt_ui/hardware/JanusNetBridge.h"
        "${APOTHEOSIS_SRC}/mouse/janus_driver.cpp"
        "${APOTHEOSIS_SRC}/mouse/kmbox_net/kmboxNet.cpp")
    set_target_properties(janus_net_bridge PROPERTIES AUTOMOC ON)
    target_compile_definitions(janus_net_bridge PRIVATE NOMINMAX)
    target_include_directories(janus_net_bridge PRIVATE "${APOTHEOSIS_SRC}" "${APOTHEOSIS_SRC}/mouse"
        "${APOTHEOSIS_SRC}/../qt_ui/hardware")
    target_link_libraries(janus_net_bridge PRIVATE janus_host Qt6::Core Qt6::Network)
    set_tests_properties(janus_net_bridge PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>" TIMEOUT 20)
endif()

janus_test(janus_gamepad_input "${FIRMWARE}/tests/test_gamepad_input.c" "${FIRMWARE}/User/hid_report_map.c" "${FIRMWARE}/User/gamepad.c" "${FIRMWARE}/User/state.c")
