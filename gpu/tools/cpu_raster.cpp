// SPDX-License-Identifier: GPL-2.0-or-later
#include "cpu_raster.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "miniz.h"

namespace CpuRaster {

namespace {

// ---- textures (ImGui 1.92: the backend creates and updates them) and a CPU rasterizer ----
struct Texture {
    int w = 0, h = 0;
    std::vector<unsigned char> rgba;
};
std::vector<Texture> textures(1);

} // namespace

void UpdateTextures(ImDrawData* data) {
    if (!data->Textures) {
        return;
    }
    for (ImTextureData* tex : *data->Textures) {
        if (tex->Status == ImTextureStatus_OK || tex->Status == ImTextureStatus_Destroyed) {
            continue;
        }
        if (tex->Status == ImTextureStatus_WantDestroy) {
            tex->SetTexID(ImTextureID_Invalid);
            tex->BackendUserData = nullptr;
            tex->SetStatus(ImTextureStatus_Destroyed);
            continue;
        }
        if (tex->Status == ImTextureStatus_WantCreate) {
            textures.emplace_back();
            tex->SetTexID(ImTextureID(textures.size() - 1));
        }
        Texture& t = textures[size_t(tex->GetTexID())];
        t.w = tex->Width;
        t.h = tex->Height;
        t.rgba.assign(size_t(t.w) * t.h * 4, 0);
        const unsigned char* pixels = static_cast<const unsigned char*>(tex->GetPixels());
        for (int i = 0; i < t.w * t.h; ++i) {
            if (tex->Format == ImTextureFormat_Alpha8) {
                t.rgba[i * 4 + 0] = t.rgba[i * 4 + 1] = t.rgba[i * 4 + 2] = 255;
                t.rgba[i * 4 + 3] = pixels[i];
            } else {
                std::memcpy(&t.rgba[i * 4], pixels + i * 4, 4);
            }
        }
        tex->SetStatus(ImTextureStatus_OK);
    }
}

namespace {

void Sample(const Texture& t, float u, float v, float out[4]) {
    if (t.w == 0) {
        out[0] = out[1] = out[2] = out[3] = 1.0f;
        return;
    }
    const float x = u * t.w - 0.5f, y = v * t.h - 0.5f;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const float fx = x - x0, fy = y - y0;
    float acc[4] = {};
    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            const int px = std::clamp(x0 + dx, 0, t.w - 1), py = std::clamp(y0 + dy, 0, t.h - 1);
            const float wgt = (dx ? fx : 1.0f - fx) * (dy ? fy : 1.0f - fy);
            const unsigned char* p = &t.rgba[(size_t(py) * t.w + px) * 4];
            for (int c = 0; c < 4; ++c) {
                acc[c] += wgt * p[c] / 255.0f;
            }
        }
    }
    std::memcpy(out, acc, sizeof(acc));
}

} // namespace

void Rasterize(Canvas& canvas, ImDrawData* data) {
    for (const ImDrawList* list : data->CmdLists) {
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.UserCallback) {
                continue;
            }
            const Texture& tex = textures[std::min<size_t>(size_t(cmd.GetTexID()), textures.size() - 1)];
            const int cx0 = std::max(0, int(cmd.ClipRect.x)), cy0 = std::max(0, int(cmd.ClipRect.y));
            const int cx1 = std::min(canvas.w, int(std::ceil(cmd.ClipRect.z)));
            const int cy1 = std::min(canvas.h, int(std::ceil(cmd.ClipRect.w)));
            for (unsigned i = 0; i + 2 < cmd.ElemCount; i += 3) {
                const ImDrawVert* v[3];
                for (int k = 0; k < 3; ++k) {
                    v[k] = &list->VtxBuffer[int(cmd.VtxOffset + list->IdxBuffer[int(cmd.IdxOffset + i + k)])];
                }
                const float area = (v[1]->pos.x - v[0]->pos.x) * (v[2]->pos.y - v[0]->pos.y) -
                                   (v[2]->pos.x - v[0]->pos.x) * (v[1]->pos.y - v[0]->pos.y);
                if (std::fabs(area) < 1e-6f) {
                    continue;
                }
                const int x0 = std::max(cx0, int(std::floor(std::min({v[0]->pos.x, v[1]->pos.x, v[2]->pos.x}))));
                const int x1 = std::min(cx1, int(std::ceil(std::max({v[0]->pos.x, v[1]->pos.x, v[2]->pos.x}))));
                const int y0 = std::max(cy0, int(std::floor(std::min({v[0]->pos.y, v[1]->pos.y, v[2]->pos.y}))));
                const int y1 = std::min(cy1, int(std::ceil(std::max({v[0]->pos.y, v[1]->pos.y, v[2]->pos.y}))));
                for (int y = y0; y < y1; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        const float px = x + 0.5f, py = y + 0.5f;
                        float b[3];
                        for (int k = 0; k < 3; ++k) {
                            const ImDrawVert* a = v[(k + 1) % 3];
                            const ImDrawVert* c = v[(k + 2) % 3];
                            b[k] = ((c->pos.x - a->pos.x) * (py - a->pos.y) - (px - a->pos.x) * (c->pos.y - a->pos.y)) /
                                   area;
                        }
                        if (b[0] < 0 || b[1] < 0 || b[2] < 0) {
                            continue;
                        }
                        float color[4] = {}, uv[2] = {};
                        for (int k = 0; k < 3; ++k) {
                            const ImU32 c = v[k]->col;
                            color[0] += b[k] * ((c >> IM_COL32_R_SHIFT) & 0xff) / 255.0f;
                            color[1] += b[k] * ((c >> IM_COL32_G_SHIFT) & 0xff) / 255.0f;
                            color[2] += b[k] * ((c >> IM_COL32_B_SHIFT) & 0xff) / 255.0f;
                            color[3] += b[k] * ((c >> IM_COL32_A_SHIFT) & 0xff) / 255.0f;
                            uv[0] += b[k] * v[k]->uv.x;
                            uv[1] += b[k] * v[k]->uv.y;
                        }
                        float texel[4];
                        Sample(tex, uv[0], uv[1], texel);
                        const float alpha = color[3] * texel[3];
                        float* dst = &canvas.rgb[(size_t(y) * canvas.w + x) * 3];
                        for (int c = 0; c < 3; ++c) {
                            dst[c] = dst[c] * (1.0f - alpha) + color[c] * texel[c] * alpha;
                        }
                    }
                }
            }
        }
    }
}

bool WritePng(const Canvas& canvas, const std::string& path) {
    std::vector<unsigned char> pixels(size_t(canvas.w) * canvas.h * 3);
    for (size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = (unsigned char)std::clamp(int(canvas.rgb[i] * 255.0f + 0.5f), 0, 255);
    }
    size_t size = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(pixels.data(), canvas.w, canvas.h, 3, &size);
    if (!png) {
        return false;
    }
    FILE* file = std::fopen(path.c_str(), "wb");
    const bool ok = file && std::fwrite(png, 1, size, file) == size;
    if (file) {
        std::fclose(file);
    }
    mz_free(png);
    return ok;
}

} // namespace CpuRaster
