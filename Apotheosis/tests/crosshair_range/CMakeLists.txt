cmake_minimum_required(VERSION 3.24)
project(CrosshairRangeTests LANGUAGES CXX CUDA)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CUDA_STANDARD 17)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(TC "${ROOT}/build/toolchain")
add_executable(crosshair_range test_range.cpp
    "${ROOT}/Apotheosis/src/crosshair/crosshair_detector.cpp"
    "${ROOT}/Apotheosis/src/crosshair/color_picker.cpp"
    "${ROOT}/Apotheosis/src/capture/gpu_color_ops.cu")
target_compile_definitions(crosshair_range PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(crosshair_range PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8 /EHsc>)
target_compile_options(crosshair_range PRIVATE $<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8>)
target_include_directories(crosshair_range PRIVATE "${ROOT}/Apotheosis/src"
    "${TC}/opencv/opencv/build/include" "${TC}/cuda/include")
target_link_libraries(crosshair_range PRIVATE
    "${TC}/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib" "${TC}/cuda/lib/x64/cudart.lib")

add_executable(crosshair_runtime_tests test_runtime.cpp
    "${ROOT}/Apotheosis/src/crosshair/crosshair_runtime.cpp"
    "${ROOT}/Apotheosis/src/crosshair/crosshair_detector.cpp"
    "${ROOT}/Apotheosis/src/crosshair/laser_detector.cpp"
    "${ROOT}/Apotheosis/src/mem/gpu_image.cpp"
    "${ROOT}/Apotheosis/src/capture/gpu_color_ops.cu")
target_compile_definitions(crosshair_runtime_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(crosshair_runtime_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8 /Zc:char8_t- /EHsc>)
target_compile_options(crosshair_runtime_tests PRIVATE $<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8>)
target_include_directories(crosshair_runtime_tests PRIVATE "${ROOT}/Apotheosis/src" "${ROOT}/Apotheosis/src/config"
    "${TC}/opencv/opencv/build/include" "${TC}/cuda/include")
target_link_libraries(crosshair_runtime_tests PRIVATE
    "${TC}/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib" "${TC}/cuda/lib/x64/cudart.lib")

add_executable(crosshair_gpu_tests test_gpu.cpp
    "${ROOT}/Apotheosis/src/crosshair/crosshair_detector.cpp"
    "${ROOT}/Apotheosis/src/crosshair/color_picker.cpp"
    "${ROOT}/Apotheosis/src/capture/gpu_color_ops.cu")
target_compile_definitions(crosshair_gpu_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(crosshair_gpu_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8 /EHsc>)
target_compile_options(crosshair_gpu_tests PRIVATE $<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8>)
target_include_directories(crosshair_gpu_tests PRIVATE "${ROOT}/Apotheosis/src"
    "${TC}/opencv/opencv/build/include" "${TC}/cuda/include")
target_link_libraries(crosshair_gpu_tests PRIVATE
    "${TC}/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib" "${TC}/cuda/lib/x64/cudart.lib")
foreach(target crosshair_range crosshair_runtime_tests crosshair_gpu_tests)
    target_sources(${target} PRIVATE "${ROOT}/Apotheosis/src/crosshair/reticle_templates.cpp")
endforeach()
