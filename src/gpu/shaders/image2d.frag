#version 450

// ImageSeries fragment shader: samples the value grid (set 1) and maps it
// through the colormap lookup table (set 2).  CPU mirror of the mapping:
// src/core/image_colormap.hpp (keep in sync).

layout(set = 1, binding = 0) uniform sampler2D values_tex;   // R32F scalars or RGBA8
layout(set = 2, binding = 0) uniform sampler2D lut_tex;      // n x 1 RGBA8

layout(push_constant) uniform SeriesPC {
    vec4  color;
    float line_width;
    float point_size;
    float data_offset_x;
    float data_offset_y;
    uint  line_style;
    uint  marker_type;
    float marker_size;
    float opacity;
    float dash_pattern[8];
    float dash_total;
    int   dash_count;
    float _pad2[2];
};

const uint FLAG_BILINEAR     = 1u;    // interpolate between samples
const uint FLAG_RGBA         = 2u;    // colour grid: no lookup table
const uint FLAG_BANDED       = 4u;    // filled contours: drop values outside the levels
const uint FLAG_NODES        = 8u;    // samples sit on the extent edges (not cell centres)
const uint FLAG_ORIGIN_UPPER = 16u;   // row 0 at the top
const uint FLAG_X_LOG        = 32u;   // uneven axes: see extent_fraction()
const uint FLAG_X_SQRT       = 64u;
const uint FLAG_Y_LOG        = 128u;
const uint FLAG_Y_SQRT       = 256u;
const float BAND_EPS = 1e-6;          // image_colormap::BAND_EPS

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

// v_uv runs evenly along the axes, the samples lie evenly in the data.  On a log
// or sqrt axis this turns the place t across the quad into the fraction of the
// extent there.  `inv` comes from image_axis() in render_2d.cpp.
// Log:  fraction inv.x at a reference value, inv.y = that value over the width of
//       the extent, inv.zw = ln(value / reference) at t = 0 and 1.
// Sqrt: fraction inv.x at t = 0, inv.y = 1 / width of the extent, inv.z = the
//       signed root at t = 0, inv.w = how much it grows up to t = 1.
float extent_fraction(float t, vec4 inv, bool log_axis) {
    if (log_axis) {
        float d = mix(inv.z, inv.w, t);
        float e = abs(d) < 0.01 ? d * (1.0 + d * (0.5 + d / 6.0)) : exp(d) - 1.0;
        return inv.x + inv.y * e;
    }
    float d = inv.w * t;
    float r = inv.z + d;
    float s = r * inv.z >= 0.0 ? d * (abs(r) + abs(inv.z)) : r * abs(r) - inv.z * abs(inv.z);
    return inv.x + inv.y * s;
}

// Colours are mixed premultiplied: what an invisible texel holds must not show.
vec4 premultiplied(vec4 s, bool rgba) {
    return rgba ? vec4(s.rgb * s.a, s.a) : s;
}
vec4 straight(vec4 s, bool rgba) {
    return rgba && s.a > 0.0 ? vec4(s.rgb / s.a, s.a) : s;
}

bool usable(vec4 s, bool rgba) {
    return rgba || !(isnan(s.r) || isinf(s.r));
}

// Mean of the samples in the pixel around p, which is `cells` samples wide: one
// of them alone would change with every move.  Every sample counts by the part
// of it inside.  Samples without a value are left out; without any, `centre`.
// Above 64 samples a pixel, 64 spread over it.
vec4 pixel_mean(vec2 p, vec2 cells, ivec2 size, bool rgba, vec4 centre) {
    vec2  lo    = clamp(p + 0.5 - cells * 0.5, vec2(0.0), vec2(size));
    vec2  hi    = clamp(p + 0.5 + cells * 0.5, vec2(0.0), vec2(size));
    ivec2 first = ivec2(floor(lo));
    ivec2 need  = max(ivec2(ceil(hi)) - first, ivec2(1));
    ivec2 n     = min(need, ivec2(8));
    n.x         = min(need.x, 64 / n.y);
    n.y         = min(need.y, 64 / n.x);

    vec4  sum    = vec4(0.0);
    float weight = 0.0;
    vec2  full   = vec2(equal(n, need));   // 1: every sample is read
    for (int i = 0; i < 64; ++i) {
        if (i >= n.x * n.y)
            break;
        vec2 k    = vec2(i % n.x, i / n.x) + 0.5;
        vec2 each = vec2(first) + k;
        vec2 at   = mix(lo + k * (hi - lo) / vec2(n), each, full);
        vec2 part = mix(vec2(1.0), min(hi, each + 0.5) - max(lo, each - 0.5), full);
        vec4 s    = texelFetch(values_tex, clamp(ivec2(at), ivec2(0), size - 1), 0);
        if (usable(s, rgba)) {
            float w = max(part.x, 0.0) * max(part.y, 0.0);
            sum += premultiplied(s, rgba) * w;
            weight += w;
        }
    }
    if (weight <= 0.0)
        return centre;
    return straight(sum / weight, rgba);
}

void main() {
    uint  flags = uint(dash_count);
    ivec2 size  = textureSize(values_tex, 0);
    vec2  at    = v_uv;   // fraction of the extent
    if ((flags & (FLAG_X_LOG | FLAG_X_SQRT)) != 0u)
        at.x = extent_fraction(v_uv.x,
                               vec4(line_width, point_size, data_offset_x, data_offset_y),
                               (flags & FLAG_X_LOG) != 0u);
    if ((flags & (FLAG_Y_LOG | FLAG_Y_SQRT)) != 0u)
        at.y = extent_fraction(v_uv.y,
                               vec4(dash_pattern[6], dash_pattern[7], _pad2[0], _pad2[1]),
                               (flags & FLAG_Y_LOG) != 0u);
    vec2  uv    = at;
    if ((flags & FLAG_ORIGIN_UPPER) != 0u)
        uv.y = 1.0 - uv.y;

    // Sample space: integer coordinates are sample centres.
    vec2 p = ((flags & FLAG_NODES) != 0u) ? uv * vec2(max(size - 1, ivec2(0)))
                                         : uv * vec2(size) - 0.5;
    vec2  pc      = clamp(p, vec2(0.0), vec2(size - 1));
    ivec2 nearest = clamp(ivec2(floor(pc + 0.5)), ivec2(0), size - 1);

    bool rgba = (flags & FLAG_RGBA) != 0u;

    // Samples per pixel along the grid's columns and rows.  One to a pixel, but
    // for rounding, is shown as it is.
    vec2 cells = fwidth(at) * vec2(size);

    vec4 s;
    if (any(greaterThan(cells, vec2(1.01)))) {
        s = pixel_mean(pc, cells, size, rgba, texelFetch(values_tex, nearest, 0));
    } else if ((flags & FLAG_BILINEAR) != 0u) {
        ivec2 i0 = ivec2(floor(pc));
        ivec2 i1 = min(i0 + 1, size - 1);
        vec2  f  = pc - vec2(i0);
        vec4  a  = premultiplied(texelFetch(values_tex, i0, 0), rgba);
        vec4  b  = premultiplied(texelFetch(values_tex, ivec2(i1.x, i0.y), 0), rgba);
        vec4  c  = premultiplied(texelFetch(values_tex, ivec2(i0.x, i1.y), 0), rgba);
        vec4  d  = premultiplied(texelFetch(values_tex, i1, 0), rgba);
        s = straight(mix(mix(a, b, f.x), mix(c, d, f.x), f.y), rgba);
        // A NaN neighbour poisons the blend: fall back to the nearest sample.
        if (isnan(s.r))
            s = texelFetch(values_tex, nearest, 0);
    } else {
        s = texelFetch(values_tex, nearest, 0);
    }

    if (rgba) {
        float a = s.a * color.a;
        if (a <= 0.0)
            discard;
        out_color = vec4(s.rgb, a);
        return;
    }

    float v = s.r;
    if (isnan(v) || isinf(v))
        discard;
    float vmin  = dash_pattern[4];
    float vmax  = dash_pattern[5];
    float range = vmax - vmin;
    float t     = range != 0.0 ? (v - vmin) / range : 0.5;
    if ((flags & FLAG_BANDED) != 0u && (t < -BAND_EPS || t > 1.0 + BAND_EPS))
        discard;
    t = clamp(t, 0.0, 1.0);
    int  n   = textureSize(lut_tex, 0).x;
    int  idx = clamp(int(t * float(n)), 0, n - 1);
    vec4 lut = texelFetch(lut_tex, ivec2(idx, 0), 0);
    out_color = vec4(lut.rgb, lut.a * color.a);
}
