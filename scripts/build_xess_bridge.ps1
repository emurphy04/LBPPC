# Builds lbp3_xess.dll (gpu/xess_bridge, MIT) with MSVC and puts it, with Intel's libxess.dll,
# next to out\lbp3-probe.exe. The port loads both at run time when present (vk_dlss.cpp);
# without them the XeSS option stays disabled.
#
#   powershell -ExecutionPolicy Bypass -File scripts\build_xess_bridge.ps1 -XessSdk <unzipped XeSS SDK>
#
# Needs: Visual Studio 2022+ Build Tools (C++; its CMake and Ninja are used), the Vulkan SDK
# headers, and the Intel XeSS SDK (XeSS_SDK_<version>.zip from github.com/intel/xess releases,
# Intel Simplified Software License: libxess.dll may be shipped unmodified with its LICENSE.txt).
param(
    [string]$XessSdk = (Join-Path $PSScriptRoot '..\..\work\deps\xess'),
    [string]$VulkanInclude = $(if ($env:VULKAN_SDK) { Join-Path $env:VULKAN_SDK 'Include' } else { 'C:\VulkanSDK\1.4.363.0\Include' }),
    [string]$Out = (Join-Path $PSScriptRoot '..\out')
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$XessSdk = (Resolve-Path $XessSdk).Path
if (-not (Test-Path (Join-Path $XessSdk 'inc\xess\xess_vk.h'))) { throw "No XeSS SDK at $XessSdk" }
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio C++ build tools found' }
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
if (-not (Test-Path $cmake)) { $cmake = 'cmake' }
$build = Join-Path $Out 'xess-bridge'
$src = Join-Path $repo 'gpu\xess_bridge'
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$cmd = "`"$vcvars`" >nul && `"$cmake`" -S `"$src`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=Release " +
       "-DXESS_SDK_ROOT=`"$XessSdk`" -DVULKAN_INCLUDE=`"$VulkanInclude`" && `"$cmake`" --build `"$build`""
cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "XeSS bridge build failed ($LASTEXITCODE)" }
Copy-Item (Join-Path $build 'lbp3_xess.dll') $Out -Force
Copy-Item (Join-Path $XessSdk 'bin\libxess.dll') $Out -Force
Copy-Item (Join-Path $XessSdk 'LICENSE.txt') (Join-Path $Out 'Intel-XeSS-LICENSE.txt') -Force
Write-Host "lbp3_xess.dll and libxess.dll copied to $Out"
