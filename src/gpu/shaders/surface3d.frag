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

// Per-series push constant — must match SeriesPushConstants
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

layout(location = 0) in vec3 v_world_pos;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec3 v_view_dir;
layout(location = 3) in float v_value;   // data-space z (see surface3d.vert)

layout(location = 0) out vec4 out_color;

// Colormap lookup table (set 2): Colormap::rgba8() (src/core/colormap.cpp),
// n x 1 RGBA8, bound by the renderer for every surface draw.
layout(set = 2, binding = 0) uniform sampler2D lut_tex;

// dash_count > 0 enables the colormap; dash_pattern[0..1] = data value range
// mapped onto it (SurfaceSeries::colormap_min/max), dash_pattern[2] > 0.5
// enables colormap alpha, dash_pattern[3..4] = alpha at the low / high end.
// Nearest entry min(int(t * n), n - 1), as Colormap::sample() and image2d.frag.
// Alpha is the table's (user colormaps may be translucent); it multiplies the
// series opacity and the colormap alpha ramp.
vec4 apply_colormap(float t) {
    t       = clamp(t, 0.0, 1.0);
    int n   = textureSize(lut_tex, 0).x;
    int idx = clamp(int(t * float(n)), 0, n - 1);
    return texelFetch(lut_tex, ivec2(idx, 0), 0);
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

void main() {
    // Flat face normal, computed in uniform control flow (before any discard)
    vec3 face_normal = cross(dFdx(v_world_pos), dFdy(v_world_pos));

    // Discard fragments outside the bounding box
    const float BOX_HS = 3.0; // must match Axes3D::box_half_size()
    // Wireframe mesh edges (mode 3) often lie exactly on a box face: allow a
    // hair of rounding so they are not dotted by the clip.
    float box_tol = dash_pattern[5] > 2.5 ? 1e-3 : 0.0;
    if (any(greaterThan(abs(v_world_pos), vec3(BOX_HS + box_tol)))) discard;

    // Normalize interpolated vectors. Meshes supplied without normals (all
    // zero) fall back to the flat face normal from screen-space derivatives.
    vec3 N = v_normal;
    if (!(dot(N, N) > 1e-8)) {
        N = face_normal;
    }
    N = normalize(N);
    vec3 V = normalize(v_view_dir);

    // Ensure normal faces the viewer (for back-face rendering)
    if (dot(N, V) < 0.0) {
        N = -N;
    }

    // Position of the data value in the colormap range (0.5 for a flat range)
    bool  alpha_map = dash_pattern[2] > 0.5;
    float t         = 0.5;
    if (dash_count > 0 || alpha_map) {
        float v_min   = dash_pattern[0];
        float v_range = dash_pattern[1] - v_min;
        t = (abs(v_range) > 1e-30) ? clamp((v_value - v_min) / v_range, 0.0, 1.0) : 0.5;
    }

    // Determine base color: use colormap if dash_count > 0, else push constant color
    vec3  base_color = color.rgb;
    float alpha      = color.a * opacity;
    if (dash_count > 0) {
        vec4 lut   = apply_colormap(t);
        base_color = lut.rgb;
        alpha *= lut.a;
    }
    if (alpha_map) {
        alpha *= mix(dash_pattern[3], dash_pattern[4], t);
    }

    // Edge lines over the faces / floor contour projection / wireframe mesh
    // edges (dash_pattern[5], see surface3d.vert): flat, unlit colour (the
    // colormap for contours).
    if (dash_pattern[5] > 0.5) {
        out_color = vec4(apply_depth_cue(base_color, v_world_pos, 0.0), alpha);
        return;
    }

    // Lighting disabled (Axes3D::lighting_enabled(false)): the renderer sends a
    // zero light_dir, and the surface is drawn in its flat base colour.
    if (dot(light_dir, light_dir) < 1e-12) {
        out_color = vec4(apply_depth_cue(base_color, v_world_pos, 0.0), alpha);
        return;
    }

    // Decode material properties from push constants:
    // _pad2[0] = ambient strength  (0 = use default 0.40)
    // _pad2[1] = specular strength (0 = use default 0.12)
    // Defaults keep the base colour readable: a high ambient floor plus a soft
    // fill light so faces turned away from the key light keep their hue, and a
    // weak, base-tinted specular so highlights do not bleach the colour to white.
    float ambient_strength  = _pad2[0] > 0.001 ? _pad2[0] : 0.40;
    float specular_strength = _pad2[1] > 0.001 ? _pad2[1] : 0.12;

    // Primary (key) light direction from UBO (never zero here, see above).
    // Scaled like the data to match the normals, but not mirrored: a surface over
    // a reversed axis is still lit from above.
    vec3 light_scale = abs(vec3(model[0][0], model[1][1], model[2][2]));
    vec3 L = normalize(light_scale * light_dir);

    // Diffuse (Lambertian) from the key light
    float diffuse = max(dot(N, L), 0.0) * 0.55;

    // Soft fill light from the opposite side so shadowed faces are not crushed
    vec3 L2 = normalize(light_scale * vec3(-0.3, -0.5, 0.4));
    float fill = max(dot(N, L2), 0.0) * 0.25;

    // Shading only scales the base colour (hue and chroma ratios are preserved)
    // and never brightens it past the true colour, so colormaps stay faithful.
    float shade = min(ambient_strength + diffuse + fill, 1.0);

    // Specular (Blinn-Phong), tinted by the base colour.
    // marker_size encodes shininess (0 = use default 32)
    float shininess = (marker_type == 0u && marker_size > 1.0) ? marker_size : 32.0;
    vec3 H = normalize(L + V);
    float NdotH = max(dot(N, H), 0.0);
    float specular = pow(NdotH, shininess) * specular_strength;
    vec3 spec_color = mix(base_color, vec3(1.0), 0.35) * specular;

    vec3 lit_color = clamp(base_color * shade + spec_color, 0.0, 1.0);

    out_color = vec4(apply_depth_cue(lit_color, v_world_pos, 0.0), alpha);
}
