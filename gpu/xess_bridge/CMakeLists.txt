# SPDX-FileCopyrightText: Copyright 2026 lbp3 contributors
# SPDX-License-Identifier: MIT
#
# lbp3_xess.dll links the Intel XeSS SDK (MSVC only) and is built separately from the port:
#   cmake -S gpu/xess_bridge -B out/xess-bridge -G Ninja -DCMAKE_BUILD_TYPE=Release \
#         -DXESS_SDK_ROOT=<XeSS SDK (github.com/intel/xess releases)> -DVULKAN_INCLUDE=<Vulkan-Headers include>
#   cmake --build out/xess-bridge
# (scripts\build_xess_bridge.ps1 does both and copies the DLLs.)

cmake_minimum_required(VERSION 3.20)
project(lbp3_xess LANGUAGES CXX)

set(XESS_SDK_ROOT "" CACHE PATH "Intel XeSS SDK root (contains inc/ and lib/)")
set(VULKAN_INCLUDE "" CACHE PATH "Vulkan-Headers include directory")

if (NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The XeSS bridge is Windows x64 only")
endif()
if (NOT EXISTS "${XESS_SDK_ROOT}/inc/xess/xess_vk.h")
    message(FATAL_ERROR "Set XESS_SDK_ROOT to the Intel XeSS SDK (github.com/intel/xess releases)")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

add_library(lbp3_xess SHARED lbp3_xess_bridge.cpp ../dlss_bridge/lbp3_dlss_bridge.h)
target_include_directories(lbp3_xess PRIVATE "${XESS_SDK_ROOT}/inc" "${VULKAN_INCLUDE}")
target_link_libraries(lbp3_xess PRIVATE "${XESS_SDK_ROOT}/lib/libxess.lib")
target_compile_definitions(lbp3_xess PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
