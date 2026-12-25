// line.wgsl — WGSL port of line.vert + line.frag for the WebGPU backend.
// Renders thick anti-aliased polylines with round joins/caps and optional
// dash patterns.  Data is read from a storage buffer (two floats per point, or
// three with a dash phase) rather than vertex attributes, matching the Vulkan
// SSBO-based approach.  See line.vert for the overall scheme: each segment's
// quad is extended past its endpoints and shaded as a capsule; a pixel is
// drawn only by the nearest segment within +-2 segments so overlapping quads
// never blend the same pixel twice.

// ── Bind group 0: per-frame and per-series uniforms ─────────────────────────

struct FrameUBO {
    projection     : mat4x4<f32>,
    view           : mat4x4<f32>,
    model          : mat4x4<f32>,
    viewport_width : f32,
    viewport_height: f32,
    time           : f32,
    _pad0          : f32,
    camera_pos     : vec3<f32>,
    near_plane     : f32,
    light_dir      : vec3<f32>,
    far_plane      : f32,
    viewport_origin: vec2<f32>,
    pixel_scale    : f32,
    _pad1          : f32,
};

// poly_first / poly_last alias SeriesPushConstants::_pad2 (see line.vert).
struct SeriesPC {
    color         : vec4<f32>,
    line_width    : f32,
    point_size    : f32,
    data_offset_x : f32,
    data_offset_y : f32,
    line_style    : u32,
    marker_type   : u32,
    marker_size   : f32,
    opacity       : f32,
    // 8 dash floats packed as two vec4s: uniform-space arrays need a 16-byte
    // element stride, so array<f32, 8> is invalid here.  Same bytes as
    // SeriesPushConstants::dash_pattern[8] (offset 48, 32 bytes).
    dash_pattern  : array<vec4<f32>, 2>,
    dash_total    : f32,
    dash_count    : i32,
    poly_first    : u32,
    poly_last     : u32,
};

@group(0) @binding(0) var<uniform> frame      : FrameUBO;
@group(0) @binding(1) var<uniform> series_pc  : SeriesPC;

// ── Bind group 1: per-series vertex data (SSBO) ─────────────────────────────

@group(1) @binding(0) var<storage, read> vertex_data : array<f32>;

// ── Vertex output / fragment input ──────────────────────────────────────────

struct VertexOutput {
    @builtin(position)                clip_pos    : vec4<f32>,
    // Start (xy) and end (zw) of the segments i-2 .. i+2 (seg2 is this one),
    // in logical px with y up from the viewport's bottom edge.
    @location(0) @interpolate(flat)   seg0        : vec4<f32>,
    @location(1) @interpolate(flat)   seg1        : vec4<f32>,
    @location(2) @interpolate(flat)   seg2        : vec4<f32>,
    @location(3) @interpolate(flat)   seg3        : vec4<f32>,
    @location(4) @interpolate(flat)   seg4        : vec4<f32>,
    @location(5) @interpolate(flat)   phase       : f32,
    @location(6) @interpolate(flat)   neighbours  : u32,
};

const PHASE_FLAG   : u32 = 0x80000000u;
const SCREEN_GUARD : f32 = 32768.0;

fn has_phase() -> bool {
    return (series_pc.poly_last & PHASE_FLAG) != 0u;
}

fn load_point(i: i32) -> vec2<f32> {
    let stride = select(2, 3, has_phase());
    return vec2<f32>(vertex_data[i * stride], vertex_data[i * stride + 1]);
}

fn finite_f32(v: f32) -> bool {
    return (bitcast<u32>(v) & 0x7f800000u) != 0x7f800000u;
}

fn to_screen(p: vec2<f32>, mvp: mat4x4<f32>, viewport_size: vec2<f32>) -> vec2<f32> {
    let data_offset = vec2<f32>(series_pc.data_offset_x, series_pc.data_offset_y);
    let clip = mvp * vec4<f32>(p + data_offset, 0.0, 1.0);
    let s    = (clip.xy / clip.w * 0.5 + vec2<f32>(0.5)) * viewport_size;
    // Keeps the arithmetic of clip_segment() finite.
    return clamp(s, vec2<f32>(-1e15), vec2<f32>(1e15));
}

// p, or where the segment from p to q enters the guard band if p is outside.
fn enter_guard(p: vec2<f32>, q: vec2<f32>, lo: vec2<f32>, hi: vec2<f32>) -> vec2<f32> {
    var r = p;
    if p.x < lo.x || p.x > hi.x {
        let edge = select(hi.x, lo.x, p.x < lo.x);
        r = vec2<f32>(edge, p.y + (edge - p.x) * ((q.y - p.y) / (q.x - p.x)));
    }
    if r.y < lo.y || r.y > hi.y {
        let edge = select(hi.y, lo.y, r.y < lo.y);
        r = vec2<f32>(p.x + (edge - p.y) * ((q.x - p.x) / (q.y - p.y)), edge);
    }
    return r;
}

struct ClippedSegment {
    seg    : vec4<f32>,
    exists : bool,
};

// Cuts a segment to the guard band, see line.vert.
fn clip_segment(a: vec2<f32>, b: vec2<f32>, viewport_size: vec2<f32>) -> ClippedSegment {
    let lo = vec2<f32>(-SCREEN_GUARD);
    let hi = viewport_size + vec2<f32>(SCREEN_GUARD);
    if any(max(a, b) < lo) || any(min(a, b) > hi) {
        return ClippedSegment(vec4<f32>(0.0), false);
    }
    let p = enter_guard(a, b, lo, hi);
    let q = enter_guard(b, a, lo, hi);
    return ClippedSegment(vec4<f32>(p, q), all(min(p, q) >= lo) && all(max(p, q) <= hi));
}

// ── Vertex shader ─────────────────────────────────────────────────────────────

@vertex
fn vs_main(@builtin(vertex_index) vertex_index: u32) -> VertexOutput {
    var out: VertexOutput;

    let segment_index = i32(vertex_index) / 6;
    let tri_vert      = i32(vertex_index) % 6;
    let corner_map    = array<i32, 6>(0, 1, 2, 2, 1, 3);
    let corner        = corner_map[tri_vert];

    let mvp           = frame.projection * frame.view * frame.model;
    let viewport_size = vec2<f32>(frame.viewport_width, frame.viewport_height);

    let last_idx  = series_pc.poly_last & ~PHASE_FLAG;
    let connected = last_idx > series_pc.poly_first;

    var pts: array<vec2<f32>, 6>;
    var ok : array<bool, 6>;
    for (var k = 0; k < 6; k++) {
        let idx    = segment_index - 2 + k;
        let own    = (k == 2) || (k == 3);
        let in_rng = own || (connected && idx >= i32(series_pc.poly_first) && idx <= i32(last_idx));
        var p      = vec2<f32>(0.0);
        if in_rng {
            p = load_point(idx);
        }
        ok[k]  = in_rng && finite_f32(p.x) && finite_f32(p.y);
        pts[k] = vec2<f32>(0.0);
        if ok[k] {
            pts[k] = to_screen(p, mvp, viewport_size);
        }
    }

    // Point i-3, which only tells whether point i-2 is alone.
    let before    = segment_index - 3;
    var ok_before = false;
    if connected && ok[0] && !ok[1] && before >= i32(series_pc.poly_first) {
        let p     = load_point(before);
        ok_before = finite_f32(p.x) && finite_f32(p.y);
    }

    var segs: array<vec4<f32>, 5>;
    var drawable = false;
    var nb       = 0u;
    for (var k = 0; k < 5; k++) {
        segs[k] = vec4<f32>(0.0);
        // A sample between two gaps is drawn as a segment without length, see
        // line.vert.
        let idx  = segment_index - 2 + k;
        var p    = k;
        var q    = k + 1;
        var lone = connected && ok[k] != ok[k + 1] && idx < i32(last_idx);
        if lone && ok[k] {
            var joined = ok_before;
            if k > 0 {
                joined = ok[k - 1];
            }
            lone = !joined;
            q    = k;
        } else if lone {
            lone = idx + 1 == i32(last_idx);
            p    = k + 1;
        }
        if !(lone || (ok[k] && ok[k + 1])) { continue; }
        let clipped = clip_segment(pts[p], pts[q], viewport_size);
        if !clipped.exists { continue; }
        segs[k] = clipped.seg;
        if k == 2 {
            drawable = true;
            if lone {
                nb = nb | 32u;
            }
        } else {
            nb = nb | (1u << u32(k));
        }
    }

    let s0 = segs[2].xy;
    let s1 = segs[2].zw;

    var dir = s1 - s0;
    let seg_len = length(dir);
    if seg_len > 0.0001 {
        dir = dir / seg_len;
    } else {
        dir = vec2<f32>(1.0, 0.0);
    }
    let perp = vec2<f32>(-dir.y, dir.x);

    let ext   = series_pc.line_width * 0.5 + 1.0;
    let along = select(-1.0, 1.0, corner >= 2);
    let side  = select(-1.0, 1.0, (corner & 1) != 0);

    let base       = select(s0, s1, corner >= 2);
    let screen_pos = base + dir * along * ext + perp * side * ext;
    let ndc        = (screen_pos / viewport_size) * 2.0 - vec2<f32>(1.0);

    if drawable {
        out.clip_pos = vec4<f32>(ndc, 0.0, 1.0);
    } else {
        out.clip_pos = vec4<f32>(0.0);
    }

    out.seg0       = segs[0];
    out.seg1       = segs[1];
    out.seg2       = segs[2];
    out.seg3       = segs[3];
    out.seg4       = segs[4];
    out.neighbours = nb;
    out.phase      = 0.0;
    if has_phase() {
        out.phase = vertex_data[segment_index * 3 + 2];
    }
    // The dashes count from the point, also when the segment was cut.  One that is
    // too far away to count from leaves them where the cut is.
    let cut = distance(pts[2], s0);
    if drawable && series_pc.dash_total > 0.0 && cut > 0.0 {
        let t     = out.phase + cut;
        out.phase = select(0.0, t - series_pc.dash_total * floor(t / series_pc.dash_total), cut < 1e7);
    }

    return out;
}

// ── Fragment shader ───────────────────────────────────────────────────────────

fn seg_dist(q: vec2<f32>, a: vec2<f32>, b: vec2<f32>) -> f32 {
    let ab = b - a;
    let aq = q - a;
    let l2 = dot(ab, ab);
    var t  = 0.0;
    if l2 > 0.0 {
        t = clamp(dot(aq, ab) / l2, 0.0, 1.0);
    }
    return length(aq - ab * t);
}

// Distance along the line from arc position t to the nearest dash core
// (dash shortened by half the width at both ends; round caps fill the rest).
fn dash_core_dist(t: f32, half_w: f32) -> f32 {
    var best = 1e30;
    var acc  = 0.0;
    for (var i = 0; i < series_pc.dash_count && i < 8; i++) {
        let len = series_pc.dash_pattern[i / 4][i % 4];
        if (i & 1) == 0 {
            let c = acc + len * 0.5;
            let h = max(len * 0.5 - half_w, 0.0);
            var x = t - c;
            x     = x - series_pc.dash_total * floor(x / series_pc.dash_total + 0.5);
            best  = min(best, abs(x) - h);
        }
        acc += len;
    }
    return best;
}

@fragment
fn fs_main(in: VertexOutput) -> @location(0) vec4<f32> {
    var ps = frame.pixel_scale;
    if !(ps > 0.0) {
        ps = 1.0;
    }
    // Framebuffer y grows downwards; WebGPU NDC (and so screen space here)
    // has y up.
    let fb = in.clip_pos.xy / ps - frame.viewport_origin;
    let q  = vec2<f32>(fb.x, frame.viewport_height - fb.y);

    let a = in.seg2.xy;
    let b = in.seg2.zw;
    let d = seg_dist(q, a, b);

    let nb = in.neighbours;
    if (nb & 1u) != 0u && seg_dist(q, in.seg0.xy, in.seg0.zw) <= d { discard; }
    if (nb & 2u) != 0u && seg_dist(q, in.seg1.xy, in.seg1.zw) <= d { discard; }
    if (nb & 8u) != 0u && seg_dist(q, in.seg3.xy, in.seg3.zw) < d { discard; }
    if (nb & 16u) != 0u && seg_dist(q, in.seg4.xy, in.seg4.zw) < d { discard; }

    let half_w = series_pc.line_width * 0.5;
    let aa     = 1.0 / ps;

    var dist = d;
    let lone = (nb & 32u) != 0u;   // a dot, whatever the dashes
    if series_pc.dash_count > 0 && series_pc.dash_total > 0.0 && !lone {
        let ab  = b - a;
        let len = length(ab);
        var dir = vec2<f32>(1.0, 0.0);
        if len > 0.0001 {
            dir = ab / len;
        }
        let t = in.phase + dot(q - a, dir);
        let s = dash_core_dist(t, half_w);
        dist  = length(vec2<f32>(max(s, 0.0), d));
    }

    // Centred half a logical pixel outside the line, as in line.frag.
    let edge  = half_w + 0.5;
    let alpha = 1.0 - smoothstep(edge - 0.5 * aa, edge + 0.5 * aa, dist);
    if alpha < 0.002 { discard; }

    return vec4<f32>(series_pc.color.rgb, series_pc.color.a * series_pc.opacity * alpha);
}
