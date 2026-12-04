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

layout(location = 0) out vec4 v_color;

void main() {
    PointData pt = points[gl_VertexIndex];
    gl_Position  = projection * view * vec4(to_world(vec3(pt.x, pt.y, pt.z)), 1.0);

    float size = point_size;
    if ((flags & FLAG_SIZE_IN_METRES) != 0u)
        size *= abs(projection[1][1]) * viewport_size.y * 0.5 / max(gl_Position.w, 1e-4);
    gl_PointSize = clamp(size * max(pixel_scale, 1e-3), 1.0, 255.0);

    vec4 c = color;
    if ((flags & FLAG_PER_POINT_COLOR) != 0u)
        c *= unpackUnorm4x8(pt.rgba);
    c.rgb   = mix(c.rgb, vec3(1.0, 0.9, 0.3), highlight);
    v_color = vec4(c.rgb, c.a * opacity);
}
