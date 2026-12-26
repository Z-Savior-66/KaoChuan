if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "NDI sender requires 64-bit Windows")
endif()

add_library(ndi_sender_engine STATIC engine.cpp diagnostics.cpp)
target_compile_features(ndi_sender_engine PUBLIC cxx_std_20)
target_compile_definitions(ndi_sender_engine PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(ndi_sender_engine PUBLIC ndi_runtime)
target_link_libraries(ndi_sender_engine PUBLIC d3d11 dxgi d3dcompiler winmm psapi iphlpapi advapi32 user32 shcore avrt)
if(NOT TARGET Qt6::Widgets)
    find_package(Qt6 REQUIRED COMPONENTS Widgets)
endif()
add_executable(ndi_sender WIN32 main.cpp ui.cpp ndi_sender.manifest ${SAVIOR_REPOSITORY_ROOT}/shared/qt/style/theme.qrc)
set(NDI_SENDER_OUTPUT_DIR "${CMAKE_BINARY_DIR}" CACHE PATH "NDI sender runtime output")
set_target_properties(ndi_sender PROPERTIES
    OUTPUT_NAME "NDI"
    RUNTIME_OUTPUT_DIRECTORY "${NDI_SENDER_OUTPUT_DIR}")
target_link_libraries(ndi_sender PRIVATE ndi_sender_engine Qt6::Widgets user32 gdi32 advapi32 crypt32 bcrypt ws2_32 shell32)
target_include_directories(ndi_sender PRIVATE "${SAVIOR_REPOSITORY_ROOT}/shared/qt")
# Relink when delivery helpers change so POST_BUILD cannot leave an older guide
# or collector in an otherwise up-to-date output directory.
set_property(TARGET ndi_sender APPEND PROPERTY LINK_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics-guide.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/collect-logs.cmd"
    "${CMAKE_CURRENT_SOURCE_DIR}/environment/collect-diagnostics.ps1"
    "${CMAKE_CURRENT_SOURCE_DIR}/environment/collect-root-trace.ps1"
    "${CMAKE_CURRENT_SOURCE_DIR}/environment/ndi-root-trace.wprp"
    "${CMAKE_CURRENT_SOURCE_DIR}/environment/ndi-ipsec.ps1")
add_executable(verify_gpu_uyvy EXCLUDE_FROM_ALL verify_gpu_uyvy.cpp)
target_link_libraries(verify_gpu_uyvy PRIVATE ndi_sender_engine)
set_target_properties(verify_gpu_uyvy PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
if(MSVC)
    target_compile_options(verify_gpu_uyvy PRIVATE /utf-8 /W4 /EHsc)
endif()
add_executable(verify_shared_roi EXCLUDE_FROM_ALL verify_shared_roi.cpp)
target_link_libraries(verify_shared_roi PRIVATE ndi_sender_engine)
set_target_properties(verify_shared_roi PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
if(MSVC)
    target_compile_options(verify_shared_roi PRIVATE /utf-8 /W4 /EHsc)
endif()
add_executable(verify_gpu_wakeup EXCLUDE_FROM_ALL verify_gpu_wakeup.cpp ndi_sender.manifest)
target_link_libraries(verify_gpu_wakeup PRIVATE ndi_sender_engine)
set_target_properties(verify_gpu_wakeup PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
if(MSVC)
    target_compile_options(verify_gpu_wakeup PRIVATE /utf-8 /W4 /EHsc)
endif()
add_executable(verify_cpu_uyvy EXCLUDE_FROM_ALL verify_cpu_uyvy.cpp)
target_link_libraries(verify_cpu_uyvy PRIVATE ndi_sender_engine)
set_target_properties(verify_cpu_uyvy PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
if(MSVC)
    target_compile_options(verify_cpu_uyvy PRIVATE /utf-8 /W4 /EHsc)
endif()
foreach(target ndi_sender ndi_sender_engine)
    set_target_properties(${target} PROPERTIES AUTOMOC OFF AUTORCC OFF MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /W4 /EHsc)
    endif()
endforeach()
set_target_properties(ndi_sender PROPERTIES AUTORCC ON)
get_filename_component(NDI_QT_ROOT "${Qt6_DIR}/../../.." ABSOLUTE)
foreach(qt_component Core Gui Widgets)
    add_custom_command(TARGET ndi_sender POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:Qt6::${qt_component}>" "$<TARGET_FILE_DIR:ndi_sender>")
endforeach()
add_custom_command(TARGET ndi_sender POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ndi_sender>/platforms"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${NDI_QT_ROOT}/plugins/platforms/qwindows$<$<CONFIG:Debug>:d>.dll" "$<TARGET_FILE_DIR:ndi_sender>/platforms")
if(NOT DEFINED MSVC_REDIST_DIR)
    set(MSVC_REDIST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../build/toolchain/msvc/VC/Redist/MSVC/14.44.35112/x64/Microsoft.VC143.CRT")
endif()
file(GLOB ndi_crt_dlls "${MSVC_REDIST_DIR}/*.dll")
foreach(crt_dll IN LISTS ndi_crt_dlls)
    add_custom_command(TARGET ndi_sender POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${crt_dll}" "$<TARGET_FILE_DIR:ndi_sender>")
endforeach()
add_custom_command(TARGET ndi_sender POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ndi_sender>/environment"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/environment/collect-root-trace.ps1" "$<TARGET_FILE_DIR:ndi_sender>/environment/collect-root-trace.ps1"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/environment/ndi-root-trace.wprp" "$<TARGET_FILE_DIR:ndi_sender>/environment/ndi-root-trace.wprp"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/environment/ndi-ipsec.ps1" "$<TARGET_FILE_DIR:ndi_sender>/environment/ndi-ipsec.ps1")
add_custom_command(TARGET ndi_sender POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/environment/collect-diagnostics.ps1" "$<TARGET_FILE_DIR:ndi_sender>/environment/collect-diagnostics.ps1"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/collect-logs.cmd" "$<TARGET_FILE_DIR:ndi_sender>/collect-logs.cmd"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics-guide.txt" "$<TARGET_FILE_DIR:ndi_sender>/diagnostics-guide.txt")
if(EXISTS "${NDI_PROJECT_DIR}/third_party/ndi/runtime/Processing.NDI.Lib.x64.dll")
    add_custom_command(TARGET ndi_sender POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${NDI_PROJECT_DIR}/third_party/ndi/runtime/Processing.NDI.Lib.x64.dll"
            "$<TARGET_FILE_DIR:ndi_sender>/Processing.NDI.Lib.x64.dll")
endif()
