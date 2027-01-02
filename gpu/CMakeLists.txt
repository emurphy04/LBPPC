# bbport GPU library: shadPS4 video core + shader recompiler + Gnm/VideoOut
# drivers, adapted to the native_probe runtime through shims in shim/.
cmake_minimum_required(VERSION 3.24)
project(bbgpu LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
# Frame pointers keep the loader's thread dumps (watchdog, SIGUSR2 sampling) walkable.
add_compile_options(-fno-omit-frame-pointer)
# __FILE__ (log lines, asserts) relative to the repository (gpu/shadps4/...), so no path of the build PC ends up in
# the release (packaging/scan_local_paths.py checks it). Debug information keeps full paths; the release strips it.
# From LittleBigPlanet 3 PC.
get_filename_component(BB_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fmacro-prefix-map=${BB_REPO_ROOT}/=>")
if (MINGW)
    # Headers newer libc++ no longer includes transitively (see the file).
    add_compile_options(
        "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/mingw_libcxx_compat.h\">")
endif()

# bbport: link-time optimization (BB_LTO, default on) and profile-guided optimization
# (BB_PGO: off, generate = instrumented build writing into BB_PGO_DIR, use = build with that
# profile). Covers bbgpu and the static libraries linked into it. No -march: the same build
# runs on the Steam Deck.
option(BB_LTO "Link-time optimization of bbgpu" ON)
set(BB_PGO "off" CACHE STRING "Profile-guided optimization: off, generate, use")
set(BB_PGO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../pgo" CACHE PATH "Profile directory")
if (BB_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT bb_ipo_ok OUTPUT bb_ipo_error)
    if (bb_ipo_ok)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
    else()
        message(WARNING "LTO unavailable: ${bb_ipo_error}")
    endif()
endif()
if (BB_PGO STREQUAL "generate")
    # Atomic counters: the GPU, recording, preparation and copy threads run the same code.
    add_compile_options(-fprofile-generate=${BB_PGO_DIR} -fprofile-update=atomic)
    add_link_options(-fprofile-generate=${BB_PGO_DIR})
    add_compile_definitions(BB_PGO_GENERATE)
elseif (BB_PGO STREQUAL "use")
    # Partial training keeps unprofiled code optimized normally; counters from concurrent
    # threads can be slightly inconsistent (correction). Functions changed since the profile
    # (or built differently for it, bbgpu_init) are compiled without it.
    add_compile_options(-fprofile-use=${BB_PGO_DIR} -fprofile-partial-training
                        -fprofile-correction -Wno-missing-profile -Wno-coverage-mismatch)
endif()

find_package(Vulkan REQUIRED)
find_package(fmt REQUIRED)
find_package(Boost REQUIRED)
# bbport (Windows): MSYS2 has no magic_enum/miniz packages; the submodules are used instead.
find_package(magic_enum QUIET)
if (NOT magic_enum_FOUND)
    add_library(magic_enum INTERFACE)
    add_library(magic_enum::magic_enum ALIAS magic_enum)
    target_include_directories(magic_enum INTERFACE third_party/magic_enum/include
                                                    third_party/magic_enum/include/magic_enum)
endif()
find_package(tsl-robin-map REQUIRED)
find_package(VulkanMemoryAllocator CONFIG QUIET)
if (NOT VulkanMemoryAllocator_FOUND)
    # MSYS2 ships the header (include/vma/vk_mem_alloc.h) without a CMake package.
    find_path(VMA_INCLUDE_DIR vk_mem_alloc.h PATH_SUFFIXES vma REQUIRED)
    add_library(VulkanMemoryAllocator INTERFACE)
    add_library(GPUOpen::VulkanMemoryAllocator ALIAS VulkanMemoryAllocator)
    target_include_directories(VulkanMemoryAllocator INTERFACE ${VMA_INCLUDE_DIR})
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(XXHASH REQUIRED IMPORTED_TARGET libxxhash)
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
if (NOT WIN32)
    pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11)
endif()
find_package(miniz QUIET)
if (NOT miniz_FOUND)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    add_subdirectory(third_party/miniz EXCLUDE_FROM_ALL)
    unset(CMAKE_POLICY_VERSION_MINIMUM)
    add_library(miniz::miniz ALIAS miniz)
endif()
find_package(Zydis REQUIRED)
find_program(GLSLANG_COMPILER NAMES glslang glslangValidator REQUIRED)

set(SIRIT_USE_SYSTEM_SPIRV_HEADERS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/sirit EXCLUDE_FROM_ALL)

# bbport: FSR 3.1 temporal upscaling / frame generation, native Vulkan (MIT, FireBurn/FSR-Vulkan).
set(FFX_VK_PORTABLE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FFX_VK_PORTABLE_BUILD_PROBE OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/fsr-vulkan EXCLUDE_FROM_ALL)

# Host shaders -> headers (same scheme as shadPS4's host_shaders/CMakeLists.txt).
set(SHADER_SRC ${CMAKE_CURRENT_SOURCE_DIR}/shadps4/video_core/host_shaders)
set(SHADER_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/include)
set(SHADER_DIR ${SHADER_INCLUDE}/video_core/host_shaders)
set(SHADER_HEADERS "")
function(add_host_shader FILENAME SHADER_NAME)
    set(OUT ${SHADER_DIR}/${SHADER_NAME}.h)
    string(TOUPPER ${SHADER_NAME} SYMBOL)
    set(DEFINES ${ARGN})
    list(TRANSFORM DEFINES PREPEND "-D")
    add_custom_command(OUTPUT ${OUT}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
        COMMAND ${GLSLANG_COMPILER} --target-env vulkan1.3 -o ${OUT} --vn ${SYMBOL} ${DEFINES} ${SHADER_SRC}/${FILENAME}
        COMMAND ${CMAKE_COMMAND} "-DHEADER_FILE=${OUT}" -P ${SHADER_SRC}/AddShaderHeaderInclude.cmake
        DEPENDS ${SHADER_SRC}/${FILENAME} VERBATIM)
    set(SHADER_HEADERS ${SHADER_HEADERS} ${OUT} PARENT_SCOPE)
endfunction()
add_host_shader(color_to_ms_depth.frag color_to_ms_depth_frag)
add_host_shader(ms_image_blit.frag ms_image_blit_frag)
add_host_shader(ms_image_blit.frag ms_image_blit_msaa_frag SRC_MSAA=1)
add_host_shader(fault_buffer_process.comp fault_buffer_process_comp)
add_host_shader(fs_tri.vert fs_tri_vert)
add_host_shader(fsr.comp fsr_easu_comp SAMPLE_EASU=1)
add_host_shader(fsr.comp fsr_rcas_comp SAMPLE_RCAS=1)
add_host_shader(post_process.frag post_process_frag)
add_host_shader(camera_motion.comp camera_motion_comp)
add_host_shader(upscale_merge.comp upscale_merge_comp)
# lbppc (M-R13): LBP3's RGBA8 scene colour (native AA) and the F108 super-resolution compose.
add_host_shader(upscale_merge.comp upscale_merge_ldr_comp LDR_SCENE=1)
add_host_shader(sr_compose.comp sr_compose_comp)
# lbppc (0.2.1, LBPPC_SR_UI_AFTER): the tail's unjittered depth and its write-backs into the game's scene targets.
add_host_shader(sr_tail.comp sr_tail_comp)
add_host_shader(upscale_reactive.comp upscale_reactive_comp)
add_host_shader(fsr4vk_prepare.comp fsr4vk_prepare_comp)
add_host_shader(test_fsr411_consume.comp test_fsr411_consume_comp)
add_host_shader(taa.comp taa_comp)
add_host_shader(taa_sharpen.comp taa_sharpen_comp)
add_host_shader(taa_sharpen.comp taa_sharpen_ldr_comp LDR_OUTPUT=1)
add_host_shader(taa_sharpen.comp taa_sharpen_direct_comp DIRECT_HALF_INPUT=1)
add_host_shader(buffer_multi_copy.comp buffer_multi_copy_comp)
add_host_shader(depth_resample.frag depth_resample_frag)
add_host_shader(depth_resample.frag depth_stencil_resample_frag HAS_STENCIL=1)
add_host_shader(depth_resample.frag depth_stencil_bits_frag STENCIL_BITS=1)
add_host_shader(gas_depth_merge.frag gas_depth_merge_frag) # lbppc gas (T3): vk_gas_depth.cpp
add_host_shader(camera_motion.comp camera_motion_debug_comp DEBUG_OVERLAY=1)
# Frame generation (vk_frame_generation.cpp): its depth input and the UI over generated frames.
add_host_shader(frame_gen_inputs.comp frame_gen_inputs_comp)
add_host_shader(frame_gen_ui.comp frame_gen_ui_comp)
add_host_shader(frame_gen_fused_ui.comp frame_gen_fused_ui_comp)
# lbp3 (merge G1): LittleBigPlanet 3 PC's renderer core (indirect guard, stencil alias copies,
# scene profile camera, surface fill, stable depth / overlay AA used by their rasterizer).
add_host_shader(indirect_guard.comp indirect_guard_comp)
add_host_shader(stencil_to_color.frag stencil_to_color_frag)
add_host_shader(stencil_to_color.frag stencil_to_color_pack2_frag PACK=2)
add_host_shader(stencil_to_color.frag stencil_to_color_pack4_frag PACK=4)
add_host_shader(camera_motion_vp.comp camera_motion_vp_comp)
add_host_shader(camera_motion_vp.comp camera_motion_vp_tex_comp OBJ_TEX=1)
add_host_shader(mask_fill.comp mask_fill_comp)
add_host_shader(stable_depth.comp stable_depth_comp)
add_host_shader(overlay_aa.comp overlay_aa_comp)
add_host_shader(record_nv12.comp record_nv12_comp) # lbp3 (merge M-R7): video recording
foreach(BPP IN ITEMS 8 16 32 64 96 128)
    add_host_shader(tiling.comp tiling_micro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=0)
    add_host_shader(tiling.comp tiling_macro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=1)
endforeach()
add_custom_target(host_shaders DEPENDS ${SHADER_HEADERS})

file(GLOB_RECURSE VIDEO_CORE CONFIGURE_DEPENDS shadps4/video_core/*.cpp)
file(GLOB_RECURSE RECOMPILER CONFIGURE_DEPENDS shadps4/shader_recompiler/*.cpp)
list(FILTER VIDEO_CORE EXCLUDE REGEX "renderdoc\\.cpp$")
# lbppc: the fluid steps on the CPU match the GPU bit for bit only without fused multiply-adds.
set_source_files_properties(shadps4/video_core/renderer_vulkan/lbppc_fluid_cpu.cpp
                            PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
# lbp3 (merge M-R7): their video recording (vk_record.cpp, shim/lbp3_record*.cpp) is in; off unless lbppc.ini
# recording=1 (the menu's Recording page).

# bbport: the shader build, a fingerprint of the sources that decide what the pipeline cache
# holds (the recompiler, the registers it reads, the pipeline keys and their serialization).
# The cache keeps it and is rebuilt when another build wrote it (vk_pipeline_serialization.cpp).
# Line ends do not count, so a checkout with CRLF gives the same build as one with LF.
file(GLOB_RECURSE BB_SHADER_BUILD_SOURCES CONFIGURE_DEPENDS
    shadps4/shader_recompiler/*
    shadps4/video_core/amdgpu/regs*.h shadps4/video_core/amdgpu/pixel_format.h
    shadps4/video_core/amdgpu/resource.h
    shadps4/video_core/renderer_vulkan/vk_pipeline_*.cpp shadps4/video_core/renderer_vulkan/vk_pipeline_*.h
    shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.*
    shadps4/video_core/renderer_vulkan/vk_compute_pipeline.*
    shadps4/video_core/renderer_vulkan/vk_shader_util.*
    shadps4/video_core/cache_pairing.h shadps4/video_core/cache_integrity.h
    shadps4/video_core/cache_storage.cpp
    shadps4/common/serdes.h)
list(SORT BB_SHADER_BUILD_SOURCES)
set(BB_SHADER_BUILD_HASHES "")
foreach(source IN LISTS BB_SHADER_BUILD_SOURCES)
    file(READ "${source}" content)
    string(REPLACE "\r" "" content "${content}")
    file(RELATIVE_PATH name "${CMAKE_CURRENT_SOURCE_DIR}" "${source}")
    string(SHA256 hash "${name}\n${content}")
    string(APPEND BB_SHADER_BUILD_HASHES "${hash}\n")
endforeach()
string(SHA256 BB_SHADER_BUILD "${BB_SHADER_BUILD_HASHES}")
string(SUBSTRING "${BB_SHADER_BUILD}" 0 16 BB_SHADER_BUILD)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${BB_SHADER_BUILD_SOURCES})
file(CONFIGURE OUTPUT "${SHADER_INCLUDE}/video_core/shader_build.h"
    CONTENT "#pragma once\n#define BB_SHADER_BUILD \"@BB_SHADER_BUILD@\"\n" @ONLY)
list(LENGTH BB_SHADER_BUILD_SOURCES count)
message(STATUS "Shader build ${BB_SHADER_BUILD} (from ${count} sources)")
set(COMMON
    shadps4/common/decoder.cpp shadps4/common/error.cpp
    shadps4/common/io_file.cpp shadps4/common/native_clock.cpp shadps4/common/number_utils.cpp
    shadps4/common/path_util.cpp shadps4/common/rdtsc.cpp shadps4/common/spin_lock.cpp shadps4/common/recursive_lock.cpp
    shadps4/common/string_util.cpp shadps4/common/thread.cpp shadps4/common/signal_context.cpp
    shadps4/common/slot_vector.cpp
    shim/common/logging/log.cpp)
file(GLOB AVPLAYER CONFIGURE_DEPENDS shadps4/core/libraries/avplayer/*.cpp)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswscale libswresample)
file(GLOB SHIM_SOURCES CONFIGURE_DEPENDS shim/*.cpp shim/*/*.cpp)
# Windows: a DLL cannot leave the runtime_* symbols for LBPPC-Game.exe to resolve, so the
# library is static there and linked into the executable.
if (WIN32)
    set(BBGPU_KIND STATIC)
else()
    set(BBGPU_KIND SHARED)
endif()
add_library(bbgpu ${BBGPU_KIND} ${VIDEO_CORE} ${RECOMPILER} ${COMMON} ${SHIM_SOURCES}
    shadps4/core/libraries/gnmdriver/gnmdriver.cpp
    shadps4/core/libraries/videoout/driver.cpp shadps4/core/libraries/videoout/video_out.cpp
    shadps4/core/libraries/kernel/equeue.cpp ${AVPLAYER}
    shadps4/core/libraries/videodec/video_utils.cpp)
add_dependencies(bbgpu host_shaders)
# bbport online: shadPS4 v.0.20.0's network, NP and shadNet sources (bbnet/vendor/shadps4,
# 529ceb3, with bbnet/vendor-changes.diff), as Awaken (Awakenchan/BloodBorneButPc) put them
# together.
# See bbnet/SHADNET-PORT.md.
find_package(Protobuf CONFIG QUIET)
if(NOT Protobuf_FOUND)
    # Ubuntu's protobuf (3.21) has no CMake package files: CMake's FindProtobuf gives the same targets.
    find_package(Protobuf REQUIRED)
endif()
set(BBNET_VENDOR "${CMAKE_CURRENT_SOURCE_DIR}/bbnet/vendor/shadps4")
set(SHADNET_PROTO_OUT "${CMAKE_CURRENT_BINARY_DIR}/shadnet_proto_gen")
file(MAKE_DIRECTORY "${SHADNET_PROTO_OUT}")
add_custom_command(
    OUTPUT "${SHADNET_PROTO_OUT}/shadnet.pb.cc" "${SHADNET_PROTO_OUT}/shadnet.pb.h"
    COMMAND protobuf::protoc "--proto_path=${BBNET_VENDOR}/shadnet"
            "--cpp_out=${SHADNET_PROTO_OUT}" "${BBNET_VENDOR}/shadnet/shadnet.proto"
    DEPENDS "${BBNET_VENDOR}/shadnet/shadnet.proto")
file(GLOB_RECURSE BBNET_SOURCES CONFIGURE_DEPENDS
    bbnet/vendor/shadps4/core/libraries/net/*.cpp bbnet/vendor/shadps4/core/libraries/network/*.cpp
    bbnet/vendor/shadps4/core/libraries/np/*.cpp bbnet/vendor/shadps4/core/net/*.cpp
    bbnet/vendor/shadps4/shadnet/*.cpp)
# Trophies, commerce and the profile and Facebook dialogs stay in the C runtime.
list(FILTER BBNET_SOURCES EXCLUDE REGEX
    "np_trophy|trophy_ui|np_sns_facebook_dialog|np_profile_dialog/|np_commerce/")
find_package(nlohmann_json CONFIG REQUIRED)
add_library(bbnet STATIC ${BBNET_SOURCES} "${SHADNET_PROTO_OUT}/shadnet.pb.cc"
    bbnet/bbnet_glue.cpp)
target_include_directories(bbnet PRIVATE bbnet/include bbnet shim "${BBNET_VENDOR}"
    "${BBNET_VENDOR}/shadnet" shadps4 "${SHADNET_PROTO_OUT}" third_party/imgui third_party/httplib)
target_link_libraries(bbnet PRIVATE nlohmann_json::nlohmann_json)
# HTTPS (the community game server only speaks TLS) and gzip replies in cpp-httplib.
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
target_compile_definitions(bbnet PRIVATE CPPHTTPLIB_OPENSSL_SUPPORT CPPHTTPLIB_ZLIB_SUPPORT)
# OpenSSL verifies the server's chain (with the Windows ROOT and CA stores) and the host name.
# cpp-httplib's second check on Windows rebuilt the chain from the leaf alone and could pick an
# expired cross-signed "ISRG Root X2" from the user's intermediate store: "SSL server
# verification failed" (error 10) on some PCs.
target_compile_definitions(bbnet PRIVATE CPPHTTPLIB_DISABLE_WINDOWS_AUTOMATIC_ROOT_CERTIFICATES_UPDATE)
target_link_libraries(bbnet PRIVATE OpenSSL::SSL OpenSSL::Crypto ZLIB::ZLIB)
if (WIN32)
    target_sources(bbnet PRIVATE third_party/wepoll/wepoll.c)
    target_include_directories(bbnet PRIVATE third_party/wepoll)
endif()
# UPnP (net_upnp.h): static on Windows; the shared library elsewhere (libbbgpu.so is position-independent, and
# the AppImage brings libminiupnpc along).
find_path(MINIUPNPC_INCLUDE miniupnpc.h PATH_SUFFIXES miniupnpc REQUIRED)
target_include_directories(bbnet PRIVATE "${MINIUPNPC_INCLUDE}")
if (WIN32)
    find_library(MINIUPNPC_LIBRARY NAMES libminiupnpc.a miniupnpc REQUIRED)
    target_compile_definitions(bbnet PRIVATE MINIUPNP_STATICLIB)
else()
    find_library(MINIUPNPC_LIBRARY NAMES miniupnpc REQUIRED)
endif()
target_link_libraries(bbnet PRIVATE "${MINIUPNPC_LIBRARY}")
target_compile_definitions(bbnet PRIVATE BOOST_ASIO_STANDALONE NDEBUG)
target_compile_options(bbnet PRIVATE -Wno-deprecated-declarations -Wno-missing-field-initializers)
target_link_libraries(bbnet PUBLIC Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum
    protobuf::libprotobuf)
if (WIN32)
    target_compile_definitions(bbnet PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(bbnet PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-include ${CMAKE_CURRENT_SOURCE_DIR}/bbnet/include/bb_win_compat.h>)
    target_link_libraries(bbnet PUBLIC ws2_32 iphlpapi bcrypt crypt32)
endif()
target_link_libraries(bbgpu PUBLIC bbnet)
# In-game settings menu: Dear ImGui (third_party/imgui, MIT) with its Vulkan backend, and an
# embedded Cyrillic font (third_party/fonts).
target_sources(bbgpu PRIVATE third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_vulkan.cpp)
target_include_directories(bbgpu PRIVATE third_party/imgui third_party/imgui/backends)
target_compile_definitions(bbgpu PRIVATE IMGUI_IMPL_VULKAN_NO_PROTOTYPES
    BB_FONT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/DejaVuSans.ttf")
set_source_files_properties(shim/bbport_overlay.cpp PROPERTIES
    OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/DejaVuSans.ttf)
# lbp3 (merge M-R8): LittleBigPlanet 3 PC's menu look (lbp3_ui_style.cpp: Inter, Tabler Icons, Fredoka, Patrick Hand,
# SIL OFL 1.1 / MIT, third_party/fonts), the menu's "Look" choice; LBPPC's look stays the default.
target_compile_definitions(bbgpu PRIVATE LBP3_FONT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts")
set_source_files_properties(shim/lbp3_ui_style.cpp PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/Inter-Regular.ttf;${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/tabler-icons.ttf")
target_include_directories(bbgpu PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include third_party/half/include)
target_compile_definitions(bbgpu PRIVATE BOOST_ASIO_STANDALONE NDEBUG)
target_compile_options(bbgpu PRIVATE -Wno-deprecated-declarations -Wno-missing-field-initializers)
# Runtime symbols (runtime_memory_*, runtime_process_*) resolve against LBPPC-Game.
if (NOT WIN32)
    target_link_options(bbgpu PRIVATE -Wl,--allow-shlib-undefined)
endif()
target_link_libraries(bbgpu PRIVATE ffx-vulkan::portable ffx-vulkan::fsr4-v07-vulkan
    ffx-vulkan::fsr3-vk-framegeneration-3.1.6)
target_link_libraries(bbgpu PUBLIC Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum
    tsl::robin_map GPUOpen::VulkanMemoryAllocator PkgConfig::XXHASH PkgConfig::SDL3 PkgConfig::FFMPEG miniz::miniz Zydis::Zydis sirit)
target_include_directories(bbgpu PRIVATE third_party/xbyak)
if (WIN32)
    # Guest code is entered with the System V ABI; NOMINMAX/WIN32_LEAN_AND_MEAN keep
    # <windows.h> out of the way of std::min/max and the Vulkan/SDL headers.
    target_compile_definitions(bbgpu PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN VK_USE_PLATFORM_WIN32_KHR)
    target_sources(bbgpu PRIVATE fsr411_dx12/native_fsr411.cpp fsr411_dx12/fsr411_support.cpp)
    # AMD's runtime loader checks MSBuild's _WINDOWS macro, not MinGW's _WIN32.
    set_source_files_properties(fsr411_dx12/native_fsr411.cpp PROPERTIES COMPILE_DEFINITIONS _WINDOWS)
    set_source_files_properties(fsr411_dx12/fsr411_support.cpp PROPERTIES COMPILE_DEFINITIONS _WINDOWS)
    target_include_directories(bbgpu PRIVATE fsr411_dx12 fsr411_dx12/sdk/api/include fsr411_dx12/sdk/upscalers/include)
    target_compile_options(bbgpu PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/shim/bb_win_compat.h)
    target_link_libraries(bbgpu PUBLIC Vulkan::Vulkan ws2_32 bcrypt ntdll synchronization winmm d3d12 d3d11 dxgi dxguid gdi32 user32)
else()
    target_link_libraries(bbgpu PUBLIC PkgConfig::X11)
endif()

# bbport (Windows): bbgpu is a static library there, so the loader and the HLE runtime are
# linked here, where CMake knows its dependencies (build.sh builds them with ninja).
if (WIN32)
    enable_language(RC)
    file(GLOB BB_RUNTIME CONFIGURE_DEPENDS ../src/runtime*.c)
    file(GLOB BB_ATRAC9 CONFIGURE_DEPENDS ../third_party/LibAtrac9/C/src/*.c)
    add_library(atrac9 STATIC ${BB_ATRAC9})
    target_compile_options(atrac9 PRIVATE -w)
    set_target_properties(atrac9 PROPERTIES C_STANDARD 99 INTERPROCEDURAL_OPTIMIZATION OFF)
    add_executable(LBPPC-Game ../src/probe.c ${BB_RUNTIME} ../src/compat_win.c ../src/vulkan_smoke.c
        ../packaging/windows/LBPPC-Game.rc)
    # The .rc names the icon file; without this a new lbppc.ico left the old icon in the exe (M-R17 package check).
    set_source_files_properties(../packaging/windows/LBPPC-Game.rc PROPERTIES
        OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../launcher/assets/lbppc.ico)
    # The overlay's GPU usage comes from Windows' GPU Engine counters (pdh), the CPU name from the
    # registry (advapi32).
    target_link_libraries(bbgpu INTERFACE pdh advapi32)
    set_target_properties(LBPPC-Game PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
    target_compile_options(LBPPC-Game PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror>)
    # Clang 23 added -Wunused-but-set-global (on with -Wall): the runtime keeps a few
    # set-only state flags (e.g. common_initialized), so it stays a warning there.
    include(CheckCCompilerFlag)
    check_c_compiler_flag(-Wno-error=unused-but-set-global BB_HAS_UNUSED_SET_GLOBAL)
    if (BB_HAS_UNUSED_SET_GLOBAL)
        target_compile_options(LBPPC-Game PRIVATE
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=unused-but-set-global>)
    endif()
    target_include_directories(LBPPC-Game PRIVATE .. ../src)
    target_link_libraries(LBPPC-Game PRIVATE bbgpu atrac9 onecore bcrypt ws2_32 -pthread)
    add_executable(fsr411-compare EXCLUDE_FROM_ALL ../tests/test_fsr411_compare.cpp ${BB_RUNTIME} ../src/compat_win.c)
    target_include_directories(fsr411-compare PRIVATE .. ../src shim shadps4 third_party/gcn/include)
    target_link_libraries(fsr411-compare PRIVATE bbgpu atrac9 onecore bcrypt ws2_32 -pthread)
    target_include_directories(fsr411-compare PRIVATE ${SHADER_INCLUDE})
    add_dependencies(fsr411-compare host_shaders)
    add_executable(object-motion-cache-test EXCLUDE_FROM_ALL ../tests/test_object_motion_cache.cpp
        ${BB_RUNTIME} ../src/compat_win.c ../tests/test_probe_stubs.c)
    target_include_directories(object-motion-cache-test PRIVATE .. ../src shim shadps4 third_party/gcn/include)
    target_link_libraries(object-motion-cache-test PRIVATE bbgpu atrac9 onecore bcrypt ws2_32 -pthread)
    # lbppc (#66/#53): the driver compiler fault guard (GuardedCompile) and Windows sleeps (#63).
    add_executable(driver-fault-guard-test EXCLUDE_FROM_ALL ../tests/test_driver_fault_guard.cpp
        shim/bbport_write_log.cpp ../src/compat_win.c)
    target_include_directories(driver-fault-guard-test PRIVATE ../src shim)
    target_compile_options(driver-fault-guard-test PRIVATE -UNDEBUG
        $<$<COMPILE_LANGUAGE:CXX>:-include ${CMAKE_CURRENT_SOURCE_DIR}/shim/bb_win_compat.h>)
    target_link_libraries(driver-fault-guard-test PRIVATE bcrypt -pthread)
    # lbppc (#114): pipeline builds on Intel's driver with a made-up driver that faults (no GPU).
    add_executable(intel-pipelines-test EXCLUDE_FROM_ALL ../tests/test_intel_pipelines.cpp
        shim/bbport_intel_pipelines.cpp shim/bbport_write_log.cpp ../src/compat_win.c)
    target_include_directories(intel-pipelines-test PRIVATE ../src shim)
    target_compile_options(intel-pipelines-test PRIVATE -UNDEBUG
        $<$<COMPILE_LANGUAGE:CXX>:-include ${CMAKE_CURRENT_SOURCE_DIR}/shim/bb_win_compat.h>)
    target_link_libraries(intel-pipelines-test PRIVATE Vulkan::Headers bcrypt -pthread)
    # The PS4 range (64 GiB - 1 TiB) must stay free: no high-entropy ASLR for heaps and stacks.
    # The guest main thread runs on the process stack: 16 MiB, committed (no stack probes).
    target_link_options(LBPPC-Game PRIVATE -Wl,--disable-high-entropy-va "SHELL:-Xlinker --stack -Xlinker 16777216,16777216")
    add_executable(bb-gpu-capabilities ../tools/gpu_capabilities.c ../tools/fsr411_capabilities.cpp
        fsr411_dx12/fsr411_support.cpp ../packaging/windows/bb-gpu-capabilities.rc)
    target_include_directories(bb-gpu-capabilities PRIVATE shim fsr411_dx12
        fsr411_dx12/sdk/api/include fsr411_dx12/sdk/upscalers/include)
    target_compile_definitions(bb-gpu-capabilities PRIVATE NOMINMAX)
    target_link_libraries(bb-gpu-capabilities PRIVATE Vulkan::Vulkan d3d12 dxgi)
endif()

# Explicit test targets; neither launches the game nor needs a Vulkan device.
add_executable(fsr411-requirements-test EXCLUDE_FROM_ALL ../tests/test_fsr411_requirements.cpp)
target_include_directories(fsr411-requirements-test PRIVATE shim)
target_link_libraries(fsr411-requirements-test PRIVATE Vulkan::Headers)
target_compile_options(fsr411-requirements-test PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-missing-field-initializers)

# lbppc: the photo JPEG codec (encode, decode, header, size limits): ninja -C out/gpu jpeg-test, then run it.
add_executable(jpeg-test EXCLUDE_FROM_ALL ../tests/test_jpeg.c ../src/runtime_jpeg_codec.c)
target_include_directories(jpeg-test PRIVATE ../src)
target_compile_options(jpeg-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)

# lbppc: online (#57, #72): the NpManager request table and lookup cache; the FARC resource index.
add_executable(np-requests-test EXCLUDE_FROM_ALL ../tests/test_np_requests.cpp)
target_include_directories(np-requests-test PRIVATE bbnet/vendor/shadps4 shadps4)
target_compile_options(np-requests-test PRIVATE -UNDEBUG -Wall -Wextra)
add_executable(np-guest-test EXCLUDE_FROM_ALL ../tests/test_np_guest.cpp)
target_include_directories(np-guest-test PRIVATE bbnet/include bbnet/vendor/shadps4 shadps4)
target_compile_options(np-guest-test PRIVATE -UNDEBUG -Wall -Wextra)
# lbppc: online: the network wake handle (a late loopback byte froze the game's epoll wait, 2026-12-07).
add_executable(wake-handle-test EXCLUDE_FROM_ALL ../tests/test_wake_handle.cpp bbnet/vendor/shadps4/core/net/host_net.cpp)
target_include_directories(wake-handle-test PRIVATE bbnet/vendor/shadps4 shadps4)
target_compile_options(wake-handle-test PRIVATE -UNDEBUG -Wall -Wextra)
if(WIN32)
    target_sources(wake-handle-test PRIVATE third_party/wepoll/wepoll.c)
    target_include_directories(wake-handle-test PRIVATE third_party/wepoll)
    target_link_libraries(wake-handle-test PRIVATE ws2_32)
endif()
add_executable(farc-index-test EXCLUDE_FROM_ALL ../tests/test_farc_index.cpp)
target_include_directories(farc-index-test PRIVATE bbnet/vendor/shadps4)
target_compile_options(farc-index-test PRIVATE -UNDEBUG -Wall -Wextra)

add_executable(command-buffer-test EXCLUDE_FROM_ALL ../tests/test_command_buffers.cpp)
target_compile_options(command-buffer-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(command-buffer-test PRIVATE ..)

add_executable(fsr4vk-post-test EXCLUDE_FROM_ALL ../tests/test_fsr4vk_post.cpp
    shadps4/video_core/renderer_vulkan/fsr4vk_post.cpp)
target_include_directories(fsr4vk-post-test PRIVATE shadps4)
target_compile_options(fsr4vk-post-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(fsr4vk-post-test PRIVATE PkgConfig::XXHASH)

add_executable(motion-history-test EXCLUDE_FROM_ALL ../tests/test_motion_history.cpp)
target_compile_options(motion-history-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(motion-history-test PRIVATE ..)
if (NOT WIN32)
    add_executable(object-motion-cache-test EXCLUDE_FROM_ALL ../tests/test_object_motion_cache.cpp
        ../tests/test_gpu_runtime_stubs.cpp)
    target_include_directories(object-motion-cache-test PRIVATE .. shim shadps4 third_party/gcn/include)
    target_link_libraries(object-motion-cache-test PRIVATE bbgpu)
endif()
add_executable(motion-shader-test EXCLUDE_FROM_ALL ../tests/test_motion_shaders.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(motion-shader-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(motion-shader-test PRIVATE bbgpu)
add_executable(ui-composition-test EXCLUDE_FROM_ALL ../tests/test_ui_composition.cpp)
target_compile_options(ui-composition-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(ui-composition-test PRIVATE ..)
# lbppc (#68): the pipeline cache's meta/code pairing check, synthetic data: ninja -C out/gpu
# cache-integrity-test, then run it. No GPU.
add_executable(cache-integrity-test EXCLUDE_FROM_ALL ../tests/test_cache_integrity.cpp)
target_compile_options(cache-integrity-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(cache-integrity-test PRIVATE shadps4)
# lbppc (A10): how a cache got metadata and code from different writes, old rules against new
# (video_core/cache_pairing.h), synthetic data: ninja -C out/gpu cache-pairing-test. No GPU.
add_executable(cache-pairing-test EXCLUDE_FROM_ALL ../tests/test_cache_pairing.cpp)
target_compile_options(cache-pairing-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(cache-pairing-test PRIVATE shadps4)
add_executable(ui-composition-sharp-test EXCLUDE_FROM_ALL ../tests/test_ui_composition_sharp.cpp)
target_compile_options(ui-composition-sharp-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(ui-composition-sharp-test PRIVATE ..)

if (WIN32)
    add_executable(scene-resolution-test EXCLUDE_FROM_ALL ../tests/test_scene_resolution.cpp
        ${BB_RUNTIME} ../src/compat_win.c ../tests/test_probe_stubs.c)
    target_include_directories(scene-resolution-test PRIVATE .. ../src)
    target_link_libraries(scene-resolution-test PRIVATE atrac9 onecore bcrypt ws2_32 -pthread)
else()
    add_executable(scene-resolution-test EXCLUDE_FROM_ALL ../tests/test_scene_resolution.cpp
        ../tests/test_gpu_runtime_stubs.cpp)
endif()
target_include_directories(scene-resolution-test PRIVATE shim shadps4 third_party/gcn/include)
# The test's Vulkan-Hpp inline methods have a different set of platform extensions
# from vk_platform.cpp. Keep them local and use an explicit dispatcher in the test.
# Match bbgpu's Vulkan-Hpp dispatcher layout; the test re-enables its own
# assertions after including the renderer headers.
target_compile_options(scene-resolution-test PRIVATE -fPIC)
set_source_files_properties(../tests/test_scene_resolution.cpp PROPERTIES
    COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
target_link_libraries(scene-resolution-test PRIVATE bbgpu)
add_executable(taa-shader-test EXCLUDE_FROM_ALL ../tests/test_taa_shader.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(taa-shader-test PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include)
target_compile_options(taa-shader-test PRIVATE -fPIC)
set_source_files_properties(../tests/test_taa_shader.cpp PROPERTIES
    COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
target_link_libraries(taa-shader-test PRIVATE bbgpu)
add_dependencies(taa-shader-test host_shaders)
if (WIN32)
    target_link_libraries(taa-shader-test PRIVATE onecore)
endif()

add_executable(camera-motion-test EXCLUDE_FROM_ALL ../tests/test_camera_motion.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(camera-motion-test PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include)
target_compile_options(camera-motion-test PRIVATE -fPIC)
target_link_libraries(camera-motion-test PRIVATE bbgpu)
add_dependencies(camera-motion-test host_shaders)
if (WIN32)
    target_link_libraries(camera-motion-test PRIVATE onecore)
endif()

# lbppc: Platform::IrqController signalled and registered from two threads (boot crash at +0x4c2b2):
# ninja -C out/gpu irq-controller-test, then run it. No GPU.
add_executable(irq-controller-test EXCLUDE_FROM_ALL ../tests/test_irq_controller.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(irq-controller-test PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include)
target_compile_options(irq-controller-test PRIVATE -UNDEBUG -fPIC)
target_link_libraries(irq-controller-test PRIVATE bbgpu)
if (WIN32)
    target_link_libraries(irq-controller-test PRIVATE onecore)
endif()

# bbport: the generated SRT walker with tables that change between draws (null and bad pointers):
# ninja -C out/gpu srt-walker-test, then run it. No GPU.
add_executable(srt-walker-test EXCLUDE_FROM_ALL ../tests/test_srt_walker.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(srt-walker-test PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include)
target_compile_options(srt-walker-test PRIVATE -UNDEBUG -fPIC)
set_source_files_properties(../tests/test_srt_walker.cpp PROPERTIES
    COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
target_link_libraries(srt-walker-test PRIVATE bbgpu)
if (WIN32)
    target_link_libraries(srt-walker-test PRIVATE onecore)
endif()

# lbppc: online: the pause after a server's rate limit (#111), against two small servers on this PC. No game.
add_executable(http-backoff-test EXCLUDE_FROM_ALL ../tests/test_http_backoff.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(http-backoff-test PRIVATE bbnet/include bbnet shim third_party/httplib "${BBNET_VENDOR}" "${BBNET_VENDOR}/shadnet"
    shadps4 "${SHADNET_PROTO_OUT}")
target_compile_options(http-backoff-test PRIVATE -UNDEBUG -fPIC -Wno-deprecated-declarations)
target_compile_definitions(http-backoff-test PRIVATE CPPHTTPLIB_OPENSSL_SUPPORT CPPHTTPLIB_ZLIB_SUPPORT
    CPPHTTPLIB_DISABLE_WINDOWS_AUTOMATIC_ROOT_CERTIFICATES_UPDATE)
target_link_libraries(http-backoff-test PRIVATE bbgpu)
if (WIN32)
    target_compile_options(http-backoff-test PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/bbnet/include/bb_win_compat.h)
    target_link_libraries(http-backoff-test PRIVATE onecore)
endif()

# bbport: which mouse input is the controller's (a mapping program's): ninja -C out/gpu pad-use-test,
# then run it. No SDL, no GPU.
add_executable(pad-use-test EXCLUDE_FROM_ALL ../tests/test_pad_use.cpp)
target_include_directories(pad-use-test PRIVATE shim)
target_compile_options(pad-use-test PRIVATE -UNDEBUG)

# lbppc (0.2.0-beta2): the image sync fill skip rule: ninja -C out/gpu image-sync-skip-test, then run it. No GPU.
add_executable(image-sync-skip-test EXCLUDE_FROM_ALL ../tests/test_image_sync_skip.cpp)
target_include_directories(image-sync-skip-test PRIVATE shim shadps4)
target_compile_options(image-sync-skip-test PRIVATE -UNDEBUG)

# bbport: when the video memory banner comes up: ninja -C out/gpu vram-warning-test, then run it.
# No GPU.
add_executable(vram-warning-test EXCLUDE_FROM_ALL ../tests/test_vram_warning.cpp)
target_include_directories(vram-warning-test PRIVATE shim)
target_compile_options(vram-warning-test PRIVATE -UNDEBUG)

# bbport: FSR 4 benchmark outside the game (tools/fsr4_bench.cpp): ninja -C out/gpu fsr4-bench.
add_executable(upscaler-support-test EXCLUDE_FROM_ALL ../tests/test_upscaler_support.cpp
    shim/bbport_settings.cpp)
target_include_directories(upscaler-support-test PRIVATE shim)
target_compile_options(upscaler-support-test PRIVATE -UNDEBUG)

# lbppc (0.2.0, M-R13): the Upscaler choice (lbppc_upscaling.h) and its lbppc.ini keys: ninja lbp-upscaling-test.
add_executable(lbp-upscaling-test EXCLUDE_FROM_ALL ../tests/test_lbp_upscaling.cpp shim/bbport_settings.cpp)
target_include_directories(lbp-upscaling-test PRIVATE shim)
target_compile_options(lbp-upscaling-test PRIVATE -UNDEBUG)

add_executable(shared-graphics-test EXCLUDE_FROM_ALL ../tests/test_shared_graphics.cpp
    shim/bbport_settings.cpp)
target_include_directories(shared-graphics-test PRIVATE shim)
target_compile_options(shared-graphics-test PRIVATE -UNDEBUG)

# lbppc (merge M-R6): lbppc.ini after the settings union with LittleBigPlanet 3 PC: ninja -C out/gpu settings-union-test.
add_executable(settings-union-test EXCLUDE_FROM_ALL ../tests/test_settings_union.cpp
    shim/bbport_settings.cpp shim/lbp3_menu_options.cpp shim/lbp3_window_fit.cpp)
target_include_directories(settings-union-test PRIVATE shim)
target_compile_options(settings-union-test PRIVATE -UNDEBUG)
# lbppc (M-R13): the PC settings button of LBP3's own Settings screen and the menu's open request:
# ninja -C out/gpu game-menu-test.
add_executable(game-menu-test EXCLUDE_FROM_ALL ../tests/test_game_menu.cpp shim/bbport_game_menu.cpp
    shim/bbport_menu_request.cpp)
target_include_directories(game-menu-test PRIVATE shim)
target_compile_options(game-menu-test PRIVATE -UNDEBUG)
# lbppc (M-R13): the in-game menu's row table, seven pages, controller rules and the one-time move to the LBPPC look:
# ninja -C out/gpu menu-rows-test.
add_executable(menu-rows-test EXCLUDE_FROM_ALL ../tests/test_menu_rows.cpp shim/bbport_menu_rows.cpp
    shim/bbport_settings.cpp shim/lbp3_menu_options.cpp shim/lbp3_window_fit.cpp)
target_include_directories(menu-rows-test PRIVATE shim)
target_compile_options(menu-rows-test PRIVATE -UNDEBUG -Wall -Wextra)
# lbppc (M-R13): the LBPPC look drawn off screen without the game or a GPU (PNGs of our own menu only) and its layout
# numbers checked: ninja -C out/gpu menu-preview, then menu-preview <folder> (no folder: the checks only).
# M-R17: it runs the overlay's own sheet layout (bbport_menu_sheet.cpp) at 17 window sizes and fails on anything
# outside its panel, and walks every page with the controller (each row reached and changed).
add_executable(menu-preview EXCLUDE_FROM_ALL tools/menu_preview.cpp tools/cpu_raster.cpp shim/bbport_menu_skin.cpp shim/bbport_menu_sheet.cpp
    shim/bbport_menu_rows.cpp shim/lbp3_ui_style.cpp third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp)
target_include_directories(menu-preview PRIVATE shim third_party/imgui)
target_compile_definitions(menu-preview PRIVATE LBP3_FONT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts")
target_compile_options(menu-preview PRIVATE -UNDEBUG)
target_link_libraries(menu-preview PRIVATE miniz::miniz)
# The on-screen keyboard (osk_model, osk_words, osk_overlay; lbp3-recompiled's osktest) without the game, a window or
# a GPU: ninja -C out/gpu osk-test, then osk-test (the checks) or osk-test --shot <folder> (PNGs of every page).
add_executable(osk-test EXCLUDE_FROM_ALL ../tests/test_osk.cpp shim/osk_model.cpp shim/osk_words.cpp
    shim/osk_overlay.cpp shim/lbp3_ui_style.cpp tools/cpu_raster.cpp third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp)
target_include_directories(osk-test PRIVATE shim tools third_party/imgui)
target_compile_definitions(osk-test PRIVATE LBP3_FONT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts"
    OSK_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../data/osk")
target_compile_options(osk-test PRIVATE -UNDEBUG)
target_link_libraries(osk-test PRIVATE miniz::miniz PkgConfig::SDL3)

# lbp3 (merge M-R8): their tests/test_perf_overlay.cpp and test_graphics_settings.cpp adapted to the merged settings,
# and the in-game bug report's zip: ninja perf-overlay-test graphics-settings-test bug-report-test.
add_executable(perf-overlay-test EXCLUDE_FROM_ALL ../tests/test_perf_overlay.cpp
    shim/bbport_settings.cpp shim/lbp3_menu_options.cpp)
target_include_directories(perf-overlay-test PRIVATE shim)
target_compile_options(perf-overlay-test PRIVATE -UNDEBUG)
add_executable(graphics-settings-test EXCLUDE_FROM_ALL ../tests/test_graphics_settings.cpp
    shim/bbport_settings.cpp shim/lbp3_menu_options.cpp shim/lbp3_display.cpp)
target_include_directories(graphics-settings-test PRIVATE shim)
target_compile_options(graphics-settings-test PRIVATE -UNDEBUG)
add_executable(bug-report-test EXCLUDE_FROM_ALL ../tests/test_bug_report.cpp shim/bbport_bug_report.cpp
    shim/bbport_settings.cpp shim/lbp3_menu_options.cpp)
target_include_directories(bug-report-test PRIVATE shim ..)
target_compile_options(bug-report-test PRIVATE -UNDEBUG)
target_link_libraries(bug-report-test PRIVATE miniz::miniz PkgConfig::SDL3)

# lbp3 (merge M-R7): the menu's Button mapping on input.ini, checked with the runtime's parser: ninja input-map-test.
add_executable(input-map-test EXCLUDE_FROM_ALL ../tests/test_input_map.cpp shim/bbport_input_map.cpp
    ../src/runtime_input_config.c)
target_include_directories(input-map-test PRIVATE shim ../src)
target_link_libraries(input-map-test PRIVATE PkgConfig::SDL3)

if (WIN32)
    add_library(fsr-driver-fixture SHARED EXCLUDE_FROM_ALL ../tests/test_fsr_driver_fixture.cpp)
    target_include_directories(fsr-driver-fixture PRIVATE fsr411_dx12 fsr411_dx12/sdk/api/include)
    add_library(fsr-driver-invalid-fixture SHARED EXCLUDE_FROM_ALL ../tests/test_fsr_driver_invalid.c)
    target_link_options(fsr-driver-invalid-fixture PRIVATE -nostdlib -Wl,--entry,DllMain)
    add_executable(fsr-driver-test EXCLUDE_FROM_ALL ../tests/test_fsr_driver.cpp)
    target_include_directories(fsr-driver-test PRIVATE shim fsr411_dx12 fsr411_dx12/sdk/api/include)
    target_compile_options(fsr-driver-test PRIVATE -UNDEBUG)
    target_link_libraries(fsr-driver-test PRIVATE bcrypt)
    add_dependencies(fsr-driver-test fsr-driver-fixture fsr-driver-invalid-fixture)
    add_executable(shared-graphics-overlay-test EXCLUDE_FROM_ALL ../tests/test_shared_graphics_overlay.cpp
        ${BB_RUNTIME} ../src/compat_win.c ../tests/test_probe_stubs.c)
    target_include_directories(shared-graphics-overlay-test PRIVATE .. ../src shim shadps4
        third_party/gcn/include third_party/imgui third_party/imgui/backends)
    target_compile_definitions(shared-graphics-overlay-test PRIVATE IMGUI_IMPL_VULKAN_NO_PROTOTYPES
        BB_FONT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/DejaVuSans.ttf")
    target_compile_options(shared-graphics-overlay-test PRIVATE -UNDEBUG)
    target_link_libraries(shared-graphics-overlay-test PRIVATE bbgpu atrac9 onecore bcrypt ws2_32 -pthread)
endif()

add_executable(fsr4-bench EXCLUDE_FROM_ALL tools/fsr4_bench.cpp
    shadps4/video_core/renderer_vulkan/fsr411/fsr411.cpp)
target_include_directories(fsr4-bench PRIVATE shadps4/video_core/renderer_vulkan/fsr411)
target_link_libraries(fsr4-bench PRIVATE ffx-vulkan::fsr4-v07-vulkan ffx-vulkan::fsr4-v07-assets Vulkan::Vulkan)

if (WIN32)
    include(fg401_dx12/CMakeLists.txt)
endif()

# Compare the actual host RCAS shaders, including the legacy FP16 -> FP32 blit.
# Standalone Vulkan context: no game, runtime stubs or window is needed.
add_executable(fsr411-sharpen-test EXCLUDE_FROM_ALL ../tests/test_fsr411_sharpen.cpp)
target_include_directories(fsr411-sharpen-test PRIVATE shim shadps4 ${SHADER_INCLUDE})
target_compile_options(fsr411-sharpen-test PRIVATE -UNDEBUG -fPIC)
set_source_files_properties(../tests/test_fsr411_sharpen.cpp PROPERTIES
    COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
target_link_libraries(fsr411-sharpen-test PRIVATE Vulkan::Vulkan)
add_dependencies(fsr411-sharpen-test host_shaders)

# lbp3 (merge G1): LittleBigPlanet 3 PC's tests of the renderer core that came with their gpu/shadps4.
add_executable(aliasing-test EXCLUDE_FROM_ALL ../tests/test_aliasing.cpp
    shadps4/video_core/texture_cache/aliasing.cpp shadps4/video_core/texture_cache/host_compatibility.cpp)
target_compile_options(aliasing-test PRIVATE -UNDEBUG)
target_include_directories(aliasing-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(aliasing-test PRIVATE Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum)
add_executable(blend-rewrite-test EXCLUDE_FROM_ALL ../tests/test_blend_rewrite.cpp)
target_compile_options(blend-rewrite-test PRIVATE -UNDEBUG)
target_include_directories(blend-rewrite-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(blend-rewrite-test PRIVATE Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum)
add_executable(depth-stencil-state-test EXCLUDE_FROM_ALL ../tests/test_depth_stencil_state.cpp)
target_compile_options(depth-stencil-state-test PRIVATE -UNDEBUG)
target_include_directories(depth-stencil-state-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(depth-stencil-state-test PRIVATE Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum)
add_executable(async-compiler-test EXCLUDE_FROM_ALL ../tests/test_async_compiler.cpp)
target_compile_options(async-compiler-test PRIVATE -UNDEBUG)
target_include_directories(async-compiler-test PRIVATE shadps4)
foreach(test warmup-inbox readback-queue readback-sources)
    string(REPLACE "-" "_" file ${test})
    add_executable(${test}-test EXCLUDE_FROM_ALL ../tests/test_${file}.cpp)
    target_include_directories(${test}-test PRIVATE shadps4)
    target_compile_options(${test}-test PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-unknown-warning-option
        -Wno-unused-but-set-global)
endforeach()
add_executable(wait-diagnostics-test EXCLUDE_FROM_ALL ../tests/test_wait_diagnostics.cpp)
target_include_directories(wait-diagnostics-test PRIVATE shadps4)
target_compile_options(wait-diagnostics-test PRIVATE -UNDEBUG)
# lbppc (0.2.1): the shader list read as hostile bytes (video_core/shader_list.cpp): truncated,
# oversized and randomly mutated lists, every check's refusal, and the cache layout that
# scripts/shader_list_format.py assumes (its LAYOUT table): ninja -C out/gpu shader-list-test, then
# run it. No GPU, no game files.
add_executable(shader-list-test EXCLUDE_FROM_ALL ../tests/test_shader_list.cpp
    shadps4/video_core/shader_list.cpp)
target_include_directories(shader-list-test PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include
    third_party/half/include third_party/xbyak)
target_link_libraries(shader-list-test PRIVATE Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum)
target_compile_options(shader-list-test PRIVATE -UNDEBUG -Wall -Wextra -Wno-unused-parameter)
if (WIN32)
    target_compile_definitions(shader-list-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN VK_USE_PLATFORM_WIN32_KHR)
endif()
add_executable(page-state-test EXCLUDE_FROM_ALL ../tests/test_page_state.cpp)
target_include_directories(page-state-test PRIVATE ../tests/stubs shim shadps4)
target_link_libraries(page-state-test PRIVATE Boost::headers)
target_compile_options(page-state-test PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-unknown-warning-option
    -Wno-unused-but-set-global)

# Normalize dependency include paths for the Windows driver integration.
foreach(dependency PkgConfig::FFMPEG PkgConfig::SDL3 PkgConfig::XXHASH)
  get_target_property(includes ${dependency} INTERFACE_INCLUDE_DIRECTORIES)
  if(includes)
    set(normalized)
    foreach(directory IN LISTS includes)
      file(REAL_PATH "${directory}" canonical)
      list(APPEND normalized "${canonical}")
    endforeach()
    set_property(TARGET ${dependency} PROPERTY INTERFACE_INCLUDE_DIRECTORIES "${normalized}")
  endif()
endforeach()
