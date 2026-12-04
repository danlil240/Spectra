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

layout(location = 0) in vec3 v_world_pos;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec4 v_color;

layout(location = 0) out vec4 out_color;

void main() {
    vec3 N = normalize(v_normal);
    vec3 V = normalize(camera_pos - v_world_pos);
    if (dot(N, V) < 0.0)
        N = -N;   // two-sided

    vec3 L = dot(light_dir, light_dir) > 1e-6 ? normalize(light_dir)
                                              : normalize(vec3(0.5, 0.7, 1.0));
    vec3 H = normalize(L + V);

    float ambient  = 0.35;
    float diffuse  = max(dot(N, L), 0.0) * 0.5 + max(dot(N, V), 0.0) * 0.15;
    float specular = pow(max(dot(N, H), 0.0), 32.0) * 0.2;

    vec3 base = mix(v_color.rgb, vec3(1.0, 0.9, 0.3), highlight);
    out_color = vec4(base * min(ambient + diffuse, 1.0) + vec3(specular), v_color.a * opacity);
}
