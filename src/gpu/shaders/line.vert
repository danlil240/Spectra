#version 450

// 2D thick polyline renderer: one quad per segment, joined by round joins.
//
// Each segment's quad is extended by half_width + AA at both ends and the
// fragment shader shades it as a capsule (rounded rectangle) SDF, so every
// vertex of the polyline gets a round join and the free ends get round caps.
// The quads of neighbouring segments overlap around shared vertices; to keep
// translucent lines from being blended twice there, each pixel is drawn only
// by the nearest segment within a window of +-2 segments (ties go to the lower
// index).  The vertex shader therefore passes the screen positions of these
// five segments to the fragment shader as flat varyings.  The fragment
// shader works from gl_FragCoord, which is bit-identical for every draw that
// covers a pixel, so the ownership test is exact (no seams, no double hits).

// Per-frame UBO (set 0, binding 0) — must match FrameUBO in backend.hpp
layout(set = 0, binding = 0) uniform FrameUBO
{
    mat4  projection;
    mat4  view;
    mat4  model;
    vec2  viewport_size;
    float time;
    float _pad0;
    vec3  camera_pos;
    float near_plane;
    vec3  light_dir;
    float far_plane;
    vec2  viewport_origin;
    float pixel_scale;
    float _pad1;
};

// Per-series push constant — must match SeriesPushConstants in backend.hpp.
// The line pipeline reads SeriesPushConstants::_pad2 as two uints (see
// render/line_geometry.hpp): the polyline's first and last point index in
// the buffer, bit 31 of the latter flagging a buffer of (x, y, dash phase).
// last <= first means "isolated segments" (no joins, every segment capped).
layout(push_constant) uniform SeriesPC
{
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
    uint  poly_first;
    uint  poly_last;
};

// Vertex data via SSBO (set 1, binding 0): tightly packed floats, two (x, y)
// or three (x, y, dash phase) per point.
layout(std430, set = 1, binding = 0) readonly buffer VertexData
{
    float pdata[];
};

// Start (xy) and end (zw) of the segments i-2 .. i+2 on the screen, in logical
// px from the viewport's top-left corner; v_seg2 is this segment.
layout(location = 0) flat out vec4 v_seg0;
layout(location = 1) flat out vec4 v_seg1;
layout(location = 2) flat out vec4 v_seg2;
layout(location = 3) flat out vec4 v_seg3;
layout(location = 4) flat out vec4 v_seg4;
// Dash phase at the start of v_seg2 in px (0 without a phase buffer).
layout(location = 5) flat out float v_phase;
// Bit k set: v_seg<k> exists (0: i-2, 1: i-1, 3: i+1, 4: i+2).  Bit 5: v_seg2 is
// the dot of a lone sample.
layout(location = 6) flat out uint v_neighbours;

const uint  PHASE_FLAG   = 0x80000000u;
const float SCREEN_GUARD = 32768.0;

bool has_phase()
{
    return (poly_last & PHASE_FLAG) != 0u;
}

vec2 load_point(int i)
{
    int stride = has_phase() ? 3 : 2;
    return vec2(pdata[i * stride], pdata[i * stride + 1]);
}

// Data point -> screen position.  Must give bit-identical results for the
// same point in every invocation (the fragment ownership test relies on it).
vec2 to_screen(vec2 p, mat4 mvp)
{
    precise vec4 clip = mvp * vec4(p + vec2(data_offset_x, data_offset_y), 0.0, 1.0);
    precise vec2 s    = (clip.xy / clip.w * 0.5 + 0.5) * viewport_size;
    // Keeps the arithmetic of clip_segment() finite.
    return clamp(s, vec2(-1e15), vec2(1e15));
}

// p, or where the segment from p to q enters the guard band if p is outside.
vec2 enter_guard(vec2 p, vec2 q)
{
    vec2         lo = vec2(-SCREEN_GUARD);
    vec2         hi = viewport_size + SCREEN_GUARD;
    precise vec2 r  = p;
    if (p.x < lo.x || p.x > hi.x)
    {
        float edge = p.x < lo.x ? lo.x : hi.x;
        r          = vec2(edge, p.y + (edge - p.x) * ((q.y - p.y) / (q.x - p.x)));
    }
    if (r.y < lo.y || r.y > hi.y)
    {
        float edge = r.y < lo.y ? lo.y : hi.y;
        r          = vec2(p.x + (edge - p.y) * ((q.x - p.x) / (q.y - p.y)), edge);
    }
    return r;
}

// Cuts a segment to the guard band around the viewport: far off-screen
// endpoints (deep zoom with sparse data) reach millions of px, where a few px
// of extrusion fall below float precision.  Cut along the segment, so it stays
// on its line.  A segment within the band is returned unchanged; returns false
// when no part of it is.
bool clip_segment(vec2 a, vec2 b, out vec4 seg)
{
    vec2 lo = vec2(-SCREEN_GUARD);
    vec2 hi = viewport_size + SCREEN_GUARD;
    seg     = vec4(0.0);
    if (any(lessThan(max(a, b), lo)) || any(greaterThan(min(a, b), hi)))
        return false;
    vec2 p = enter_guard(a, b);
    vec2 q = enter_guard(b, a);
    seg    = vec4(p, q);
    // One that passes a corner of the band ends beside it.
    return all(greaterThanEqual(min(p, q), lo)) && all(lessThanEqual(max(p, q), hi));
}

bool finite2(vec2 p)
{
    return !(isnan(p.x) || isnan(p.y) || isinf(p.x) || isinf(p.y));
}

void main()
{
    // Each segment produces 6 vertices (2 triangles = 1 quad, triangle list).
    // gl_VertexIndex: segment_index * 6 + tri_vert (0..5)
    int segment_index = gl_VertexIndex / 6;
    int tri_vert      = gl_VertexIndex % 6;
    int corner_map[6] = int[6](0, 1, 2, 2, 1, 3);
    int corner        = corner_map[tri_vert];

    mat4 mvp = projection * view * model;

    uint last_idx  = poly_last & ~PHASE_FLAG;
    bool connected = last_idx > poly_first;

    // Points i-2 .. i+3; a point outside the polyline or non-finite (NaN gap)
    // is absent.  Isolated segments only see their own two points.
    vec2 pts[6];
    bool ok[6];
    for (int k = 0; k < 6; ++k)
    {
        int  idx    = segment_index - 2 + k;
        bool own    = (k == 2 || k == 3);
        bool in_rng = own || (connected && idx >= int(poly_first) && idx <= int(last_idx));
        vec2 p      = in_rng ? load_point(idx) : vec2(0.0);
        ok[k]       = in_rng && finite2(p);
        pts[k]      = ok[k] ? to_screen(p, mvp) : vec2(0.0);
    }

    // Point i-3, which only tells whether point i-2 is alone.
    int  before    = segment_index - 3;
    bool ok_before = connected && ok[0] && !ok[1] && before >= int(poly_first)
                     && finite2(load_point(before));

    vec4 segs[5];
    bool drawable = false;
    uint nb       = 0u;
    for (int k = 0; k < 5; ++k)
    {
        // A sample between two gaps has no segment.  It is drawn as one without
        // length, a round dot: the segment that starts at it, or the last one of
        // the polyline, which ends at it.
        int  idx   = segment_index - 2 + k;
        int  p     = k;
        int  q     = k + 1;
        bool lone  = connected && ok[k] != ok[k + 1] && idx < int(last_idx);
        if (lone && ok[k])
        {
            lone = !(k > 0 ? ok[k - 1] : ok_before);
            q    = k;
        }
        else if (lone)
        {
            lone = idx + 1 == int(last_idx);
            p    = k + 1;
        }
        bool exists = (lone || (ok[k] && ok[k + 1])) && clip_segment(pts[p], pts[q], segs[k]);
        if (!exists)
            segs[k] = vec4(0.0);
        else if (k == 2)
        {
            drawable = true;
            nb |= lone ? 1u << 5 : 0u;
        }
        else
            nb |= 1u << k;
    }

    vec2 s0 = segs[2].xy;
    vec2 s1 = segs[2].zw;

    vec2  dir     = s1 - s0;
    float seg_len = length(dir);
    dir           = seg_len > 0.0001 ? dir / seg_len : vec2(1.0, 0.0);
    vec2 perp     = vec2(-dir.y, dir.x);

    // Extrusion: half line width + 1px AA margin, sideways and past both
    // endpoints, so the round joins / caps fit inside the quad.
    float ext = line_width * 0.5 + 1.0;

    float along = (corner < 2) ? -1.0 : 1.0;
    float side  = ((corner & 1) == 0) ? -1.0 : 1.0;

    vec2 screen_pos = ((corner < 2) ? s0 : s1) + dir * along * ext + perp * side * ext;
    vec2 ndc        = (screen_pos / viewport_size) * 2.0 - 1.0;

    // A segment touching a NaN point is a gap: collapse its quad.
    gl_Position = drawable ? vec4(ndc, 0.0, 1.0) : vec4(0.0);

    v_seg0       = segs[0];
    v_seg1       = segs[1];
    v_seg2       = segs[2];
    v_seg3       = segs[3];
    v_seg4       = segs[4];
    v_neighbours = nb;
    v_phase      = has_phase() ? pdata[segment_index * 3 + 2] : 0.0;
    // The dashes count from the point, also when the segment was cut.  One that is
    // too far away to count from leaves them where the cut is.
    float cut = distance(pts[2], s0);
    if (drawable && dash_total > 0.0 && cut > 0.0)
        v_phase = cut < 1e7 ? mod(v_phase + cut, dash_total) : 0.0;
}
