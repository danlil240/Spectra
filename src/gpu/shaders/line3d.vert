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
};

// Per-series push constant — must match SeriesPushConstants in backend.hpp
layout(push_constant) uniform SeriesPC {
    vec4  color;
    float line_width;
    float point_size;
    float data_offset_x;
    float data_offset_y;
    uint  first_point;   // line_style: range of points of this polyline
    uint  last_point;    // marker_type
    float lift;          // marker_size: pixels to draw it nearer, besides its own width
    float opacity;
    float dash_pattern[8];
    float dash_total;
    int   dash_count;
    float _pad2[2];
};

// Vertex data via SSBO (set 1, binding 0) — 3D points stored as vec4 (xyz + dash phase)
layout(std430, set = 1, binding = 0) readonly buffer VertexData {
    vec4 points[];
};

// Logical px from the start of the segment, along and across it.  Linear on the
// screen, whatever the depth of its ends.
layout(location = 0) noperspective out vec2 v_pos;
layout(location = 1) flat out float v_length;
layout(location = 2) flat out float v_phase;     // dash phase at its start
layout(location = 3) out vec3 v_model_pos;
// For a translucent line, whose joints must not blend twice (as in line.vert):
// start (xy) and end (zw) of the segments before, this one and after, and which
// of the outer two exist (bits 0 and 1).  Bit 2: the dot of a lone sample.
layout(location = 4) flat out vec4 v_before;
layout(location = 5) flat out vec4 v_seg;
layout(location = 6) flat out vec4 v_after;
layout(location = 7) flat out uint v_neighbours;

// The core and the edge pass of an opaque line must get the same depth.
invariant gl_Position;

vec4 to_clip(vec4 world) {
    precise vec4 clip = projection * view * world;
    return clip;
}

vec2 to_screen(vec4 clip) {
    precise vec2 s = (clip.xy / clip.w * 0.5 + 0.5) * viewport_size;
    return s;
}

vec4 load_point(int i) {
    return model * vec4(points[i].xyz + vec3(data_offset_x, data_offset_y, 0.0), 1.0);
}

bool finite_point(int i) {
    vec3 p = points[i].xyz;
    return !any(isnan(p)) && !any(isinf(p));
}

// The segment between two points on the screen, cut at the near plane: behind
// the camera a point has no screen position.  Must give the same bits in every
// invocation.  False when no part of it is in front.
bool project_segment(inout vec4 w0, inout vec4 w1, out vec4 clip0, out vec4 clip1, out vec4 seg) {
    clip0 = to_clip(w0);
    clip1 = to_clip(w1);
    seg   = vec4(0.0);
    if (!(clip0.z >= 0.0) && !(clip1.z >= 0.0))
        return false;
    if (clip0.z < 0.0) {
        precise float t = clip0.z / (clip0.z - clip1.z);
        clip0 = mix(clip0, clip1, t);
        w0    = mix(w0, w1, t);
    } else if (clip1.z < 0.0) {
        precise float t = clip1.z / (clip1.z - clip0.z);
        clip1 = mix(clip1, clip0, t);
        w1    = mix(w1, w0, t);
    }
    // Also false for a NaN gap.
    if (!(clip0.w > 0.0) || !(clip1.w > 0.0))
        return false;
    seg = vec4(to_screen(clip0), to_screen(clip1));
    return !(any(isnan(seg)) || any(isinf(seg)));
}

// Depth of a point drawn `px` pixels nearer than it is, so that the surface it
// lies on does not cut it (Axes3DView::lifted_depth in the exports).
float lifted_depth(vec4 clip, float px) {
    float lift = min(2.0 * px / (viewport_size.y * abs(projection[1][1])), 0.5) * clip.w;
    return max((clip.z + projection[2][2] * lift) / (clip.w + projection[2][3] * lift), 0.0);
}

void main() {
    // Each line segment produces 6 vertices (2 triangles = 1 quad, triangle list).
    // gl_VertexIndex: segment_index * 6 + tri_vert (0..5)
    // Triangle 0: corners 0,1,2  Triangle 1: corners 2,1,3
    int segment_index = gl_VertexIndex / 6;
    int tri_vert = gl_VertexIndex % 6;
    int corner_map[6] = int[6](0, 1, 2, 2, 1, 3);
    int corner = corner_map[tri_vert];

    vec4 mp0 = load_point(segment_index);
    vec4 mp1 = load_point(segment_index + 1);

    v_before     = vec4(0.0);
    v_seg        = vec4(0.0);
    v_after      = vec4(0.0);
    v_neighbours = 0u;
    v_pos        = vec2(0.0);
    v_length     = 0.0;
    v_phase      = 0.0;
    v_model_pos  = vec3(0.0);

    // A sample between two gaps is a dot: the segment that starts at it has no
    // length, or at the end of the line the one that ends at it.
    bool drawn0 = finite_point(segment_index);
    bool drawn1 = finite_point(segment_index + 1);
    if (drawn0 && !drawn1
        && (segment_index == int(first_point) || !finite_point(segment_index - 1))) {
        mp1 = mp0;
        v_neighbours = 4u;
    } else if (drawn1 && !drawn0 && segment_index + 1 == int(last_point)) {
        mp0 = mp1;
        v_neighbours = 4u;
    }

    vec4 clip0, clip1;
    if (!project_segment(mp0, mp1, clip0, clip1, v_seg)) {
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);   // beyond the far plane
        return;
    }
    vec2 screen0 = v_seg.xy;
    vec2 screen1 = v_seg.zw;

    // Direction along the segment in screen space
    vec2 dir = screen1 - screen0;
    float seg_length = length(dir);
    dir = seg_length > 0.0001 ? dir / seg_length : vec2(1.0, 0.0);

    // Perpendicular direction (screen space)
    vec2 perp = vec2(-dir.y, dir.x);

    // Extrusion: half line width + 1px AA margin, sideways and past both ends,
    // where the fragment shader rounds the joins and caps.
    // Cap max extrusion to avoid artifacts at extreme perspective
    float half_width = min(line_width * 0.5 + 1.0, 50.0);

    // Determine which endpoint and which side of the quad
    float along = (corner < 2) ? 0.0 : 1.0;
    float side  = ((corner & 1) == 0) ? -1.0 : 1.0;

    vec2 screen_pos = mix(screen0, screen1, along);
    screen_pos += perp * side * half_width + dir * (along * 2.0 - 1.0) * half_width;

    // Convert back from screen space to NDC
    vec2 ndc = (screen_pos / viewport_size) * 2.0 - 1.0;

    // Past an end the line gets no nearer than that end: a marker there is hidden
    // by the segments in front of it only, not by their round ends.
    float d0 = lifted_depth(clip0, 2.0 * half_width + lift);
    float d1 = lifted_depth(clip1, 2.0 * half_width + lift);
    float beyond = (d0 - d1) * min(half_width / max(seg_length, 0.0001), 1.0);
    float depth = corner < 2 ? max(d0, min(d0 + beyond, 1.0)) : max(d1, min(d1 - beyond, 1.0));
    float w = mix(clip0.w, clip1.w, along);

    gl_Position = vec4(ndc * w, depth * w, w);

    v_pos    = vec2(along * seg_length + (along * 2.0 - 1.0) * half_width, side * half_width);
    v_length = seg_length;

    if (_pad2[1] == 0.0) {   // drawn in one pass: translucent
        vec4 a, b, ca, cb;
        if (segment_index > int(first_point)) {
            a = load_point(segment_index - 1);
            b = load_point(segment_index);
            if (project_segment(a, b, ca, cb, v_before))
                v_neighbours |= 1u;
        }
        if (segment_index + 1 < int(last_point)) {
            a = load_point(segment_index + 1);
            b = load_point(segment_index + 2);
            if (project_segment(a, b, ca, cb, v_after))
                v_neighbours |= 2u;
        }
    }

    if (dash_count > 0)
        v_phase = points[segment_index].w;
    v_model_pos = mix(mp0.xyz, mp1.xyz, along);
}
