#version 450

// Per-frame UBO (set 0, binding 0) — must match FrameUBO in backend.hpp
layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 projection;
    mat4 view;
    mat4 model;
    vec2 viewport_size;
    float time;
    float _pad0;
    vec3 camera_pos;
    float near_plane;
    vec3 light_dir;
    float far_plane;
    vec2 viewport_origin;
    float pixel_scale;
    float _pad1;
    vec3 depth_cue_color;
    float fog;
    float depth_cue_near;
    float depth_cue_far;
};

// Per-series push constant — must match SeriesPushConstants in backend.hpp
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

layout(location = 0) noperspective in vec2 v_pos;
layout(location = 1) flat in float v_length;
layout(location = 2) flat in float v_phase;
layout(location = 3) in vec3 v_model_pos;
layout(location = 4) flat in vec4 v_before;
layout(location = 5) flat in vec4 v_seg;
layout(location = 6) flat in vec4 v_after;
layout(location = 7) flat in uint v_neighbours;

layout(location = 0) out vec4 out_color;

// Compute signed distance to the nearest dash edge along the line.
// Returns negative when inside a dash (draw), positive when in a gap.
float dash_sdf(float dist_along) {
    if (dash_count <= 0 || dash_total <= 0.0) return -1.0;

    float t = mod(dist_along, dash_total);

    // Find which segment we're in and compute distance to nearest boundary
    float accum = 0.0;
    for (int i = 0; i < dash_count && i < 8; i++) {
        float seg_start = accum;
        accum += dash_pattern[i];
        float seg_end = accum;

        if (t < seg_end) {
            bool is_gap = (i % 2) == 1;
            // Distance to nearest boundary of this segment
            float d_to_start = t - seg_start;
            float d_to_end   = seg_end - t;
            float d_boundary  = min(d_to_start, d_to_end);
            return is_gap ? d_boundary : -d_boundary;
        }
    }
    return -1.0;
}

// Depth cue (series depth shade / Axes3D::fog): fade `rgb` towards the plot
// background by `strength` times the fragment's depth within the axes box
// (0 at its nearest corner, 1 at its farthest).  `world_pos` is box space.
vec3 apply_depth_cue(vec3 rgb, vec3 world_pos, float strength) {
    float s = max(strength, fog);
    float span = depth_cue_far - depth_cue_near;
    if (s <= 0.0 || span <= 1e-6) return rgb;
    float d = -(view * vec4(world_pos, 1.0)).z;
    float t = clamp((d - depth_cue_near) / span, 0.0, 1.0);
    return mix(rgb, depth_cue_color, s * t);
}

// Opaque ones draw in two passes: the core writes depth, then the soft edge,
// which blends with what is behind and so writes none, once every core is there.
// 0: everything, 1: core, 2: edge.
bool other_pass(bool core, int pass) {
    return pass != 0 && core != (pass == 1);
}

// Distance from q to the segment a-b.  `precise` keeps the result
// bit-identical between the draws of neighbouring segments.
float seg_dist(vec2 q, vec2 a, vec2 b) {
    precise vec2  ab = b - a;
    precise vec2  aq = q - a;
    precise float l2 = dot(ab, ab);
    precise float t  = l2 > 0.0 ? clamp(dot(aq, ab) / l2, 0.0, 1.0) : 0.0;
    precise float d  = length(aq - ab * t);
    return d;
}

void main() {
    // Discard fragments outside the bounding box
    const float BOX_HS = 3.0; // must match Axes3D::box_half_size()
    if (any(greaterThan(abs(v_model_pos), vec3(BOX_HS)))) discard;

    float half_w = line_width * 0.5;
    // The soft edge is one framebuffer pixel wide.
    float aa = 1.0 / max(pixel_scale, 1.0);

    // The segment is a capsule, which makes the joins and the ends round.  A pixel
    // near a joint belongs to the nearest segment, the lower one on a tie.
    float past = max(max(-v_pos.x, v_pos.x - v_length), 0.0);
    float dist = length(vec2(past, v_pos.y));
    if (v_neighbours != 0u) {
        vec2  q = gl_FragCoord.xy / max(pixel_scale, 1.0) - viewport_origin;
        float d = seg_dist(q, v_seg.xy, v_seg.zw);
        if ((v_neighbours & 1u) != 0u && seg_dist(q, v_before.xy, v_before.zw) <= d) discard;
        if ((v_neighbours & 2u) != 0u && seg_dist(q, v_after.xy, v_after.zw) < d) discard;
    }
    // Centred half a logical pixel outside the line, as in line.frag.
    float edge       = half_w + 0.5;
    float edge_alpha = 1.0 - smoothstep(edge - 0.5 * aa, edge + 0.5 * aa, dist);

    // ── Dash pattern with smooth anti-aliased transitions ───────────────
    float dash_alpha = 1.0;
    if (dash_count > 0 && dash_total > 0.0) {
        // Use round-cap dashes: treat each dash as a capsule SDF.
        // The dash_sdf gives signed distance to nearest gap boundary.
        float d = dash_sdf(v_phase + clamp(v_pos.x, 0.0, v_length));
        dash_alpha = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, d);
    }

    float alpha = edge_alpha * dash_alpha;
    // _pad2[1] = pass.  The core of a line thinner than a pixel is one wide.
    bool core = dist <= max(half_w, 0.5) && dash_alpha >= 0.99;
    if (alpha < 0.002 || other_pass(core, int(_pad2[1]))) discard;

    // _pad2[0] = depth shade strength (LineSeries3D::depth_shade).
    out_color = vec4(apply_depth_cue(color.rgb, v_model_pos, _pad2[0]), color.a * opacity * alpha);
}
