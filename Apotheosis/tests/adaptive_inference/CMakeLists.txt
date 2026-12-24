cmake_minimum_required(VERSION 3.24)
project(AdaptiveInferenceTests LANGUAGES CXX CUDA)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CUDA_STANDARD 17)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(TC "${ROOT}/build/toolchain")
add_executable(adaptive_gpu test_gpu.cpp
    "${ROOT}/Apotheosis/src/detector/cuda_preprocess.cu"
    "${ROOT}/Apotheosis/src/mem/gpu_image.cpp")
target_compile_definitions(adaptive_gpu PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(adaptive_gpu PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8 /EHsc>)
target_include_directories(adaptive_gpu PRIVATE "${ROOT}/Apotheosis/src"
    "${TC}/opencv/opencv/build/include" "${TC}/TensorRT-10.15.1.29/include" "${TC}/cuda/include")
target_link_libraries(adaptive_gpu PRIVATE
    "${TC}/opencv/opencv/build/x64/vc16/lib/opencv_world4130.lib"
    "${TC}/TensorRT-10.15.1.29/lib/nvinfer_10.lib"
    "${TC}/cuda/lib/x64/cudart.lib")
