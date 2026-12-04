// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc: ImGui's draw lists rasterized on the CPU and written as PNGs (miniz), for checks that run without a GPU:
// menu-preview (the in-game menu) and osk-test --shot (the on-screen keyboard). Moved out of menu_preview.cpp.
#pragma once
#include <string>
#include <vector>

#include "imgui.h"

namespace CpuRaster {

struct Canvas {
    int w, h;
    std::vector<float> rgb; // linear blend in 0..1 sRGB values (as the swapchain blends them)
};

/// Once a frame after ImGui::Render: the font atlas and other textures ImGui asks the backend to create or update.
void UpdateTextures(ImDrawData* data);
/// Draws `data` over the canvas.
void Rasterize(Canvas& canvas, ImDrawData* data);
bool WritePng(const Canvas& canvas, const std::string& path);

} // namespace CpuRaster
