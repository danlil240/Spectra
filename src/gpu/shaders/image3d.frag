#version 450

// Image texture (set 1, binding 0)
layout(set = 1, binding = 0) uniform sampler2D image_texture;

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

layout(location = 0) in vec2 frag_uv;

layout(location = 0) out vec4 out_color;

void main() {
    vec4 c  = texture(image_texture, frag_uv) * color;
    c.a    *= opacity;
    if (c.a < 0.004)
        discard;   // transparent texels must not write depth
    out_color = c;
}
