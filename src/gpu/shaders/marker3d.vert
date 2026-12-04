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

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec4 in_color;

// Per-instance transform (rows of a 3x4 matrix) and colour.
struct Instance {
    vec4 row0;
    vec4 row1;
    vec4 row2;
    uint rgba;
    uint _pad0;
    uint _pad1;
    uint _pad2;
};

layout(std430, set = 1, binding = 0) readonly buffer InstanceBuffer {
    Instance instances[];
};

layout(location = 0) out vec3 v_world_pos;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec4 v_color;

// Cofactor matrix applied to the normal: correct under non-uniform and zero
// scales (flat markers), where an inverse does not exist.
vec3 transform_normal(vec3 r0, vec3 r1, vec3 r2, vec3 n) {
    return vec3(dot(cross(r1, r2), n), dot(cross(r2, r0), n), dot(cross(r0, r1), n));
}

void main() {
    Instance inst = instances[gl_InstanceIndex];

    vec4 p     = vec4(in_position, 1.0);
    vec3 local = vec3(dot(inst.row0, p), dot(inst.row1, p), dot(inst.row2, p));
    vec4 h     = vec4(local, 1.0);
    vec3 world = vec3(dot(model_row0, h), dot(model_row1, h), dot(model_row2, h));

    vec3 n = transform_normal(inst.row0.xyz, inst.row1.xyz, inst.row2.xyz, in_normal);
    n      = transform_normal(model_row0.xyz, model_row1.xyz, model_row2.xyz, n);

    float n_len = length(n);
    v_normal    = n_len > 1e-20 ? n / n_len : vec3(0.0, 0.0, 1.0);
    v_world_pos = world;
    v_color     = unpackUnorm4x8(inst.rgba) * in_color * color;
    gl_Position = projection * view * vec4(world, 1.0);
}
