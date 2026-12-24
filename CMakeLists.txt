cmake_minimum_required(VERSION 3.24)
project(KaoChuanWorkspace LANGUAGES C CXX)

option(BUILD_JANUS "Build Janus host library and tools" ON)
option(BUILD_NDI "Build NDI runtime and desktop sender" ON)
option(BUILD_APOTHEOSIS "Build Apotheosis main desktop application" ON)

if(NOT CMAKE_PREFIX_PATH AND EXISTS "D:/KFGJ/Qt/6.8.3/msvc2022_64")
    set(CMAKE_PREFIX_PATH "D:/KFGJ/Qt/6.8.3/msvc2022_64" CACHE PATH "Qt6 prefix" FORCE)
endif()

if(BUILD_JANUS)
    add_subdirectory(Janus)
endif()

if(BUILD_NDI)
    set(BUILD_NDI_SENDER ON CACHE BOOL "Build the NDI desktop sender")
    add_subdirectory(NDI)
endif()

if(BUILD_APOTHEOSIS)
    add_subdirectory(Apotheosis)
endif()
