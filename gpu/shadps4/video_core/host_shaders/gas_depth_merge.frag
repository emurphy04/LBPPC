// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc gas (T3): the scene depth drawn into LBP3's gas depth where it is nearer (the pipeline tests LESS), so the
// gas passes are hidden behind what the scene drew there (Sackboy and the other creatures are not in the gas depth).
// Zero (rows the scene never drew: letterbox) is left out.

#version 450 core
#extension GL_EXT_samplerless_texture_functions : require

layout (binding = 0, set = 0) uniform texture2D scene_depth;

layout (location = 0) in vec2 uv;

void main() {
    const ivec2 size = textureSize(scene_depth, 0);
    const ivec2 coord = min(ivec2(uv * vec2(size)), size - 1);
    const float depth = texelFetch(scene_depth, coord, 0).r;
    if (!(depth > 0.0) || depth >= 1.0) discard;
    gl_FragDepth = depth;
}
