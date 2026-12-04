#version 450

// Per-frame UBO (set 0, binding 0)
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
};

// Push constants of the scene pipelines: SeriesPushConstants as filled by
// scene_push_constants() in render/scene_pipelines.hpp.
layout(push_constant) uniform ScenePC {
    vec4  color;
    float line_width;
    float point_size;
    float _unused0;
    float _unused1;
    uint  flags;
    uint  first_point;
    float highlight;
    float opacity;
    vec4  model_row0;
    vec4  model_row1;
    vec4  model_row2;
};

const uint FLAG_PER_POINT_COLOR = 1u;
const uint FLAG_SIZE_IN_METRES  = 2u;
const uint FLAG_SEGMENTS        = 4u;
const uint FLAG_BUTT_CAPS       = 8u;
const uint FLAG_FLIP_V          = 16u;
const uint FLAG_CORE            = 32u;

vec3 to_world(vec3 p) {
    vec4 h = vec4(p, 1.0);
    return vec3(dot(model_row0, h), dot(model_row1, h), dot(model_row2, h));
}

struct PointData {
    float x, y, z;
    uint  rgba;   // R in the lowest byte
};

layout(std430, set = 1, binding = 0) readonly buffer PointBuffer {
    PointData points[];
};

// Distances in logical pixels; linear in screen space.
layout(location = 0) noperspective out vec2 v_pos;          // along / across the segment
layout(location = 1) noperspective out float v_half_width;
layout(location = 2) flat out float v_length;
layout(location = 3) out vec4 v_color;
layout(location = 4) flat out uint v_core;

// The core and the fringe pass of an opaque line must get the same depth.
invariant gl_Position;

void cull() {
    gl_Position  = vec4(0.0, 0.0, 2.0, 1.0);   // beyond the far plane
    v_pos        = vec2(0.0);
    v_half_width = 0.0;
    v_length     = 0.0;
    v_color      = vec4(0.0);
    v_core       = 0u;
}

float half_width_px(float w) {
    float px = line_width;
    if ((flags & FLAG_SIZE_IN_METRES) != 0u)
        px *= abs(projection[1][1]) * viewport_size.y * 0.5 / max(w, 1e-4);
    return clamp(px * 0.5, 0.5, 2000.0);
}

void main() {
    // Six vertices (one quad) per segment.
    int segment = gl_VertexIndex / 6;
    int corner  = int[6](0, 1, 2, 2, 1, 3)[gl_VertexIndex % 6];
    int stride  = (flags & FLAG_SEGMENTS) != 0u ? 2 : 1;
    int i0      = int(first_point) + segment * stride;

    PointData p0 = points[i0];
    PointData p1 = points[i0 + 1];

    mat4 vp    = projection * view;
    vec4 clip0 = vp * vec4(to_world(vec3(p0.x, p0.y, p0.z)), 1.0);
    vec4 clip1 = vp * vec4(to_world(vec3(p1.x, p1.y, p1.z)), 1.0);
    vec4 c0    = unpackUnorm4x8(p0.rgba);
    vec4 c1    = unpackUnorm4x8(p1.rgba);

    // Clip against the near plane: a point behind the camera has no meaningful
    // screen position.
    if (clip0.z < 0.0 && clip1.z < 0.0) {
        cull();
        return;
    }
    if (clip0.z < 0.0) {
        float t = clip0.z / (clip0.z - clip1.z);
        clip0   = mix(clip0, clip1, t);
        c0      = mix(c0, c1, t);
    } else if (clip1.z < 0.0) {
        float t = clip1.z / (clip1.z - clip0.z);
        clip1   = mix(clip1, clip0, t);
        c1      = mix(c1, c0, t);
    }
    if (clip0.w <= 0.0 || clip1.w <= 0.0) {
        cull();
        return;
    }

    vec2  s0  = clip0.xy / clip0.w * 0.5 * viewport_size;
    vec2  s1  = clip1.xy / clip1.w * 0.5 * viewport_size;
    vec2  dir = s1 - s0;
    float len = length(dir);
    dir       = len > 1e-4 ? dir / len : vec2(1.0, 0.0);

    bool  at_end = corner >= 2;
    float side   = (corner & 1) == 0 ? -1.0 : 1.0;
    vec4  clip   = at_end ? clip1 : clip0;
    float hw     = half_width_px(clip.w);
    float extent = hw + 1.0;   // one pixel for anti-aliasing
    float along  = (flags & FLAG_BUTT_CAPS) != 0u ? 0.0 : extent;

    vec2 screen = (at_end ? s1 + dir * along : s0 - dir * along) + vec2(-dir.y, dir.x) * side * extent;

    // 0.2 % of the distance towards the viewer, so that lines lying on a surface
    // stay visible.
    float depth = max(clip.z - 0.002 * near_plane, 0.0);
    gl_Position  = vec4(screen / (0.5 * viewport_size) * clip.w, depth, clip.w);
    v_pos        = vec2(at_end ? len + along : -along, side * extent);
    v_half_width = hw;
    v_length     = len;
    v_core       = flags & FLAG_CORE;

    vec4 c = color;
    if ((flags & FLAG_PER_POINT_COLOR) != 0u)
        c *= at_end ? c1 : c0;
    c.rgb   = mix(c.rgb, vec3(1.0, 0.9, 0.3), highlight);
    v_color = vec4(c.rgb, c.a * opacity);
}
