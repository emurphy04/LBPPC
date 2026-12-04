#!/usr/bin/env bash
# Builds bbport_dlss.dll (gpu/dlss_bridge, the only code that uses the NVIDIA DLSS SDK) with
# MSVC and puts it with NVIDIA's nvngx_dlss.dll (Super Resolution) and nvngx_dlssg.dll (Frame
# Generation) next to out/LBPPC-Game.exe; package.sh ships them.
# Needs Visual Studio 2022 (Build Tools; another with VS_GENERATOR, e.g. "Visual Studio 18 2026") and a
# checkout of https://github.com/NVIDIA/DLSS:
#   DLSS_SDK_ROOT=F:/sdk/DLSS bash packaging/windows/build_dlss.sh
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
sdk=${DLSS_SDK_ROOT:?Set DLSS_SDK_ROOT to a checkout of github.com/NVIDIA/DLSS}
cmake=${CMAKE_EXE:-cmake}
# Only the Vulkan headers: MSYS2's C headers must not reach MSVC.
rm -rf out/vkinclude && mkdir -p out/vkinclude
cp -r /c/msys64/clang64/include/vulkan /c/msys64/clang64/include/vk_video out/vkinclude/
"$cmake" -S gpu/dlss_bridge -B out/dlss-bridge -G "${VS_GENERATOR:-Visual Studio 17 2022}" -A x64 \
    -DDLSS_SDK_ROOT="$(cygpath -m "$sdk")" -DVULKAN_INCLUDE="$(cygpath -m "$PWD/out/vkinclude")"
"$cmake" --build out/dlss-bridge --config Release
# The bridge ships as lbppc_dlss.dll (its CMake target keeps the Bloodborne port's name: the same source).
cp out/dlss-bridge/Release/bbport_dlss.dll out/lbppc_dlss.dll
cp "$sdk/lib/Windows_x86_64/rel/nvngx_dlss.dll" "$sdk/lib/Windows_x86_64/rel/nvngx_dlssg.dll" out/
cp "$sdk/LICENSE.txt" out/NVIDIA-DLSS-LICENSE.txt
echo "DLSS bridge ready: out/lbppc_dlss.dll, out/nvngx_dlss.dll, out/nvngx_dlssg.dll"
