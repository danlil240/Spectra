#version 450

// Font atlas texture (set 1, binding 0)
layout(set = 1, binding = 0) uniform sampler2D font_atlas;

layout(location = 0) in vec2 frag_uv;
layout(location = 1) in vec4 frag_color;

layout(location = 0) out vec4 out_color;

void main() {
    // The atlas has 4 texels per pixel of the font's own size, and each holds the
    // coverage of a whole pixel around it.  So one texel is the answer at that
    // size; averaging a pixel's worth of them again would only blur it.
    float coverage = textureGrad(font_atlas, frag_uv, dFdx(frag_uv) * 0.25, dFdy(frag_uv) * 0.25).a;
    // Strokes thinner than a pixel never cover one: raise the contrast around one
    // half, so that they reach their full colour without getting heavier.
    coverage = clamp((coverage - 0.2) / 0.6, 0.0, 1.0);
    if (coverage < 0.005)
        discard;

    out_color = vec4(frag_color.rgb, frag_color.a * coverage);
}
