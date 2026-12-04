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

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec2 in_uv;

layout(location = 0) out vec2 frag_uv;

void main() {
    frag_uv     = (flags & FLAG_FLIP_V) != 0u ? vec2(in_uv.x, 1.0 - in_uv.y) : in_uv;
    gl_Position = projection * view * vec4(to_world(in_position), 1.0);
}
