#include "axes3d_pick.hpp"

#include <bit>
#include <spectra/series_shapes3d.hpp>
#include <utility>

#include "core/stored_samples.hpp"
#include "ui/overlay/measure_math.hpp"

namespace spectra
{

namespace
{

constexpr std::size_t POINT_BLOCK = 1024;   // points of one box

bool finite3(const vec3& p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

// Inside the axes box (limits), with a little tolerance.
bool in_limits(const Pick3DView& view, const vec3& p)
{
    if (!finite3(p))
        return false;
    const double c[3] = {p.x, p.y, p.z};
    for (int a = 0; a < 3; ++a)
    {
        const AxisLimits& lim = view.limits[a];
        const double      lo  = std::min(lim.min, lim.max);
        const double      hi  = std::max(lim.min, lim.max);
        const double      eps = (hi - lo) * 1e-6;
        if (!(c[a] >= lo - eps && c[a] <= hi + eps))
            return false;
    }
    return true;
}

// Slab test of the ray under the pointer against a box, up to t = max_t.
bool ray_hits_box(const Pick3DView& view, const SampleBox& box, double max_t)
{
    if (box.empty())
        return false;
    const vec3&  o     = view.ray_origin;
    const vec3&  d     = view.ray_dir;
    double       t0    = 0.0;
    double       t1    = std::min(1.0, max_t);
    const double oo[3] = {o.x, o.y, o.z};
    const double dd[3] = {d.x, d.y, d.z};
    const double l[3]  = {box.lo.x, box.lo.y, box.lo.z};
    const double h[3]  = {box.hi.x, box.hi.y, box.hi.z};
    for (int a = 0; a < 3; ++a)
    {
        if (std::fabs(dd[a]) < 1e-300)
        {
            if (oo[a] < l[a] || oo[a] > h[a])
                return false;
            continue;
        }
        double ta = (l[a] - oo[a]) / dd[a];
        double tb = (h[a] - oo[a]) / dd[a];
        if (ta > tb)
            std::swap(ta, tb);
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
        if (t0 > t1)
            return false;
    }
    return true;
}

// Squared distance in pixels from the pointer to the screen rectangle of a box,
// not more than the true one; 0 when the box crosses the eye plane.
double distance2_on_screen(const Pick3DView& view, const SampleBox& box)
{
    if (box.empty())
        return SampleBox::INF;
    const vec3 p = box.lo - view.origin;
    const vec3 e = box.hi - box.lo;
    // x, y and w of the lower corner, and what each edge adds.
    double at[3];
    double edge[3][3];
    for (int k = 0; k < 3; ++k)
    {
        const int    row = k == 2 ? 3 : k;
        const double mx  = view.mvp.m[row];
        const double my  = view.mvp.m[4 + row];
        const double mz  = view.mvp.m[8 + row];
        at[k]            = mx * p.x + my * p.y + mz * p.z + view.mvp.m[12 + row];
        edge[0][k]       = mx * e.x;
        edge[1][k]       = my * e.y;
        edge[2][k]       = mz * e.z;
    }
    double x0 = SampleBox::INF, y0 = x0, x1 = -x0, y1 = -x0;
    for (int c = 0; c < 8; ++c)
    {
        double v[3] = {at[0], at[1], at[2]};
        for (int a = 0; a < 3; ++a)
            if (((c >> a) & 1) != 0)
                for (int k = 0; k < 3; ++k)
                    v[k] += edge[a][k];
        if (!(v[2] > 0.001))
            return 0.0;
        const double x = v[0] / v[2];
        const double y = v[1] / v[2];
        x0             = std::min(x0, x);
        x1             = std::max(x1, x);
        y0             = std::min(y0, y);
        y1             = std::max(y1, y);
    }
    const Rect& vp      = view.viewport;
    const auto  outside = [](double lo, double hi, double c)
    { return std::max({lo - c, c - hi, 0.0}); };
    const double dx = outside(vp.x + (x0 + 1.0) * 0.5 * vp.w - 1.0,
                              vp.x + (x1 + 1.0) * 0.5 * vp.w + 1.0,
                              view.cursor_x);
    const double dy = outside(vp.y + (y0 + 1.0) * 0.5 * vp.h - 1.0,
                              vp.y + (y1 + 1.0) * 0.5 * vp.h + 1.0,
                              view.cursor_y);
    return dx * dx + dy * dy;
}

// The search for the frontmost surface, mesh or wire under the pointer.
class SurfacePick
{
   public:
    SurfacePick(const Pick3DView& view, SampleBoxCache& boxes, SearchEffort& effort)
        : view_(view), boxes_(boxes), effort_(effort)
    {
    }

    Nearest3DPickCandidate best;

    bool grid(const Pick3DSource& s)
    {
        const std::size_t cols = s.cols;
        const std::size_t rows = s.rows;
        const auto        vtx  = [&](std::size_t i, std::size_t j)
        { return vec3{s.x[j], s.y[i], s.z[i * cols + j]}; };
        // Cells along a side of one box: not too many boxes.
        const std::size_t block = std::max<std::size_t>(
            16,
            std::bit_ceil(static_cast<std::size_t>(std::sqrt(static_cast<double>(cols * rows)))
                          / 128));
        const std::size_t bcols = (cols + block - 1) / block;
        const std::size_t brows = (rows + block - 1) / block;
        const auto        all   = boxes_.of(s.id, s.edition).blocks(0, bcols * brows);
        if (!effort_.take(bcols * brows * (s.wireframe ? 4 : 1)))
            return false;
        for (std::size_t b = 0; b < all.size(); ++b)
        {
            const std::size_t bi = b / bcols * block;
            const std::size_t bj = b % bcols * block;
            const std::size_t ie = std::min(bi + block, rows - 1);
            const std::size_t je = std::min(bj + block, cols - 1);
            if (all[b].end == 0)
            {
                if (!effort_.build(block * block))
                    return false;
                SampleBox box;
                for (std::size_t i = bi; i <= ie; ++i)
                    for (std::size_t j = bj; j <= je; ++j)
                        if (const vec3 p = vtx(i, j); finite3(p))
                            box.add(p);
                box.end = 1;
                all[b]  = box;
            }
            if (!(s.wireframe ? near_wire(all[b]) : ray_hits_box(view_, all[b], best_t_)))
                continue;
            if (!effort_.take(block * block * 6))
                return false;
            if (!s.wireframe)
            {
                for (std::size_t i = bi; i < ie; ++i)
                    for (std::size_t j = bj; j < je; ++j)
                    {
                        const std::size_t i00 = i * cols + j;
                        const std::size_t i01 = i00 + 1;
                        const std::size_t i10 = i00 + cols;
                        const std::size_t i11 = i10 + 1;
                        const vec3        p00 = vtx(i, j), p01 = vtx(i, j + 1);
                        const vec3        p10 = vtx(i + 1, j), p11 = vtx(i + 1, j + 1);
                        if (!finite3(p00) || !finite3(p01) || !finite3(p10) || !finite3(p11))
                            continue;
                        triangle(s.series, {p00, p10, p01}, {i00, i10, i01});
                        triangle(s.series, {p01, p10, p11}, {i01, i10, i11});
                    }
                continue;
            }
            // The drawn grid lines: row segments (i, j)-(i, j+1) and column
            // segments (i, j)-(i+1, j).  Each block owns those starting in it.
            for (std::size_t i = bi; i < std::min(bi + block, rows); ++i)
                for (std::size_t j = bj; j < std::min(bj + block, cols); ++j)
                {
                    const vec3 p = vtx(i, j);
                    if (!finite3(p))
                        continue;
                    const std::size_t at = i * cols + j;
                    if (j + 1 < cols)
                        wire(s.series, p, vtx(i, j + 1), at, at + 1);
                    if (i + 1 < rows)
                        wire(s.series, p, vtx(i + 1, j), at, at + cols);
                }
        }
        return true;
    }

    // Triangles, or the edges of a wireframe: its faces are open.
    bool faces(const Pick3DSource& s)
    {
        const std::size_t corners = s.wireframe ? 2 : 3;
        const std::size_t count   = s.indices.size() / corners;
        // Triangles or edges of one box.
        const std::size_t block  = std::clamp<std::size_t>(std::bit_ceil(count / 32768), 64, 256);
        const std::size_t blocks = (count + block - 1) / block;
        const auto        vtx    = [&](std::size_t i)
        { return s.offset + vec3{s.x[i * 6], s.x[i * 6 + 1], s.x[i * 6 + 2]}; };
        const auto all = boxes_.of(s.id, s.edition).blocks(0, blocks);
        if (!effort_.take(blocks * (s.wireframe ? 4 : 1)))
            return false;
        for (std::size_t b = 0; b < blocks; ++b)
        {
            const std::size_t begin = b * block;
            const std::size_t end   = std::min(count, begin + block);
            if (all[b].end == 0)
            {
                if (!effort_.build(block * 2))
                    return false;
                SampleBox box;
                for (std::size_t k = begin * corners; k < end * corners; ++k)
                    if (s.indices[k] < s.count)
                        if (const vec3 p = vtx(s.indices[k]); finite3(p))
                            box.add(p);
                box.end = 1;
                all[b]  = box;
            }
            if (!(s.wireframe ? near_wire(all[b]) : ray_hits_box(view_, all[b], best_t_)))
                continue;
            if (!effort_.take(block * 3))
                return false;
            for (std::size_t f = begin; f < end; ++f)
            {
                const uint32_t* id = &s.indices[f * corners];
                if (id[0] >= s.count || id[1] >= s.count || id[corners - 1] >= s.count)
                    continue;
                const vec3 p = vtx(id[0]);
                const vec3 q = vtx(id[1]);
                if (!finite3(p) || !finite3(q))
                    continue;
                if (s.wireframe)
                    wire(s.series, p, q, id[0], id[1]);
                else if (const vec3 r = vtx(id[2]); finite3(r))
                    triangle(s.series, {p, q, r}, {id[0], id[1], id[2]});
            }
        }
        return true;
    }

   private:
    bool near_wire(const SampleBox& box) const
    {
        return distance2_on_screen(view_, box)
               <= static_cast<double>(WIREFRAME_PICK_PX) * WIREFRAME_PICK_PX;
    }

    void triangle(const Series* series, const vec3 (&p)[3], const std::size_t (&index)[3])
    {
        double t = 0.0, u = 0.0, v = 0.0;
        if (!ray_triangle_hit(view_.ray_origin, view_.ray_dir, p[0], p[1], p[2], t, u, v) || t < 0.0
            || t > 1.0 || t >= best_t_)
            return;
        const vec3 hit = view_.ray_origin + view_.ray_dir * t;
        if (!in_limits(view_, hit))
            return;
        // Against a wireframe candidate (other series) compare screen depth.
        const Projected3DPoint proj  = view_.project(hit);
        const float            depth = proj.visible ? proj.ndc_depth : 1.0f;
        if (best.found && best.distance_px > 0.0f && !(depth < best.ndc_depth))
            return;
        best_t_ = t;
        // Snap to the vertex with the largest barycentric weight.
        const double           w[3] = {1.0 - u - v, u, v};
        const int              k    = (w[0] >= w[1] && w[0] >= w[2]) ? 0 : (w[1] >= w[2] ? 1 : 2);
        const Projected3DPoint on_screen = view_.project(p[k]);
        best.found                       = true;
        best.series                      = series;
        best.point_index                 = index[k];
        best.data_x                      = p[k].x;
        best.data_y                      = p[k].y;
        best.data_z                      = p[k].z;
        best.distance_px                 = 0.0f;
        best.ndc_depth                   = depth;
        best.screen_x                    = on_screen.visible ? on_screen.screen_x : view_.cursor_x;
        best.screen_y                    = on_screen.visible ? on_screen.screen_y : view_.cursor_y;
    }

    // In double precision: wires that meet differ little in depth.
    Projected3DPoint project(const vec3& point) const
    {
        const vec3       p = point - view_.origin;
        const auto&      m = view_.mvp.m;
        const Rect&      v = view_.viewport;
        Projected3DPoint out;
        const double     w = m[3] * p.x + m[7] * p.y + m[11] * p.z + m[15];
        if (!(w > 0.001))
            return out;
        const double x = m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12];
        const double y = m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13];
        const double z = m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14];
        out.screen_x   = static_cast<float>(v.x + (x / w + 1.0) * 0.5 * v.w);
        out.screen_y   = static_cast<float>(v.y + (y / w + 1.0) * 0.5 * v.h);
        out.ndc_depth  = static_cast<float>(z / w);
        out.visible    = true;
        return out;
    }

    // One drawn line p-q: picked when its projection passes within
    // WIREFRAME_PICK_PX of the cursor inside the box; the frontmost such line
    // wins and the candidate snaps to its nearer end.
    void wire(const Series* series, const vec3& p, const vec3& q, std::size_t ip, std::size_t iq)
    {
        if (!finite3(q))
            return;
        const Projected3DPoint sp = project(p);
        const Projected3DPoint sq = project(q);
        if (!sp.visible || !sq.visible)
            return;
        const float ex = sq.screen_x - sp.screen_x, ey = sq.screen_y - sp.screen_y;
        const float len2 = ex * ex + ey * ey;
        float       f    = 0.0f;
        if (len2 > 1e-12f)
            f = std::clamp(
                ((view_.cursor_x - sp.screen_x) * ex + (view_.cursor_y - sp.screen_y) * ey) / len2,
                0.0f,
                1.0f);
        const float dx   = sp.screen_x + f * ex - view_.cursor_x;
        const float dy   = sp.screen_y + f * ey - view_.cursor_y;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (!(dist <= WIREFRAME_PICK_PX))
            return;
        const float depth = sp.ndc_depth + f * (sq.ndc_depth - sp.ndc_depth);
        if ((best.found && !(depth < best.ndc_depth))
            || !in_limits(view_, p + (q - p) * static_cast<double>(f)))
            return;
        const bool              nq  = f > 0.5f;
        const vec3&             sv  = nq ? q : p;
        const Projected3DPoint& svp = nq ? sq : sp;
        best.found                  = true;
        best.series                 = series;
        best.point_index            = nq ? iq : ip;
        best.data_x                 = sv.x;
        best.data_y                 = sv.y;
        best.data_z                 = sv.z;
        best.distance_px            = dist;
        best.ndc_depth              = depth;
        best.screen_x               = svp.screen_x;
        best.screen_y               = svp.screen_y;
    }

    const Pick3DView& view_;
    SampleBoxCache&   boxes_;
    SearchEffort&     effort_;
    double            best_t_ = std::numeric_limits<double>::max();
};

// The search for the nearest point, and the nearest place on a line.
class PointPick
{
   public:
    PointPick(const Pick3DView&             view,
              const Nearest3DPickCandidate& surface,
              SampleBoxCache&               boxes,
              SearchEffort&                 effort)
        : view_(view), surface_(surface), boxes_(boxes), effort_(effort)
    {
    }

    Nearest3DPickCandidate best;
    Nearest3DPickCandidate best_segment;

    // The place on a line to report: a sample of it that is within reach, as in 2D.
    const Nearest3DPickCandidate& nearest() const
    {
        if (!best_segment.found || !(best_segment.distance_px < best.distance_px || !best.found))
            return best;
        const bool sample = best.found && best.series == best_segment.series
                            && best.distance_px <= LINE_SEGMENT_PICK_PX
                            && measure::hover_prefers_sample(false,
                                                             samples_apart_,
                                                             best.distance_px,
                                                             best_segment.distance_px);
        return sample ? best : best_segment;
    }

    bool points(const Pick3DSource& s)
    {
        if (s.count < 4 * POINT_BLOCK)
            return effort_.take(s.count * (is_line(s) ? 5 : 2) / 2) && scan(s, 0, s.count);
        const std::uint64_t first  = s.first / POINT_BLOCK;
        const std::size_t   skip   = s.first % POINT_BLOCK;   // points of block 0 that are gone
        const std::size_t   blocks = (skip + s.count + POINT_BLOCK - 1) / POINT_BLOCK;
        const auto          all    = boxes_.of(s.id, s.edition).blocks(first, blocks);
        if (!effort_.take(blocks * 4))
            return false;
        distance_.resize(blocks);
        const auto begin_of = [&](std::size_t b) { return std::max(b * POINT_BLOCK, skip) - skip; };
        // With the first point of the next block: a line between them is in it.
        const auto end_of = [&](std::size_t b)
        { return std::min(s.count, (b + 1) * POINT_BLOCK + 1 - skip); };
        for (std::size_t b = 0; b < blocks; ++b)
        {
            const std::size_t end = end_of(b) + skip - b * POINT_BLOCK;
            if (all[b].end != end)
            {
                if (!effort_.build(POINT_BLOCK / 2))
                    return false;
                SampleBox box;
                for (std::size_t i = begin_of(b); i < end_of(b); ++i)
                    if (const vec3 p{s.x[i], s.y[i], s.z[i]}; finite3(p))
                        box.add(p);
                box.end = end;
                all[b]  = box;
            }
            distance_[b] = distance2_on_screen(view_, all[b]);
        }
        // How near a point can be got, from the block that starts nearest.
        const auto closest =
            static_cast<std::size_t>(std::ranges::min_element(distance_) - distance_.begin());
        if (!effort_.take(POINT_BLOCK))
            return false;
        double reach = SampleBox::INF;
        for (std::size_t i = begin_of(closest); i < end_of(closest); ++i)
            if (const vec3 p{s.x[i], s.y[i], s.z[i]}; in_limits(view_, p))
                if (const Projected3DPoint at = view_.project(p);
                    at.visible && !hidden(s, p, at.ndc_depth))
                    reach = std::min(reach, distance2(at));
        for (std::size_t b = 0; b < blocks; ++b)
        {
            const double d = distance_[b];
            if (d > std::min(reach, static_cast<double>(best_dist2_)) + SAME_PLACE
                && !(is_line(s) && d <= best_segment_dist2_ + SAME_PLACE))
                continue;
            if (!effort_.take(POINT_BLOCK * (is_line(s) ? 5 : 2) / 2)
                || !scan(s, begin_of(b), end_of(b)))
                return false;
        }
        return true;
    }

   private:
    static constexpr float LINE_SEGMENT_PICK_PX = 8.0f;
    static constexpr float SAME_PLACE           = 4.0f;   // px^2: the front one wins

    static bool is_line(const Pick3DSource& s) { return s.kind == Pick3DSource::Kind::Line; }

    // A place on a surface is drawn over it.
    bool hidden(const Pick3DSource& s, const vec3& p, float depth) const
    {
        return surface_.found && surface_.distance_px == 0.0f && depth > surface_.ndc_depth
               && view_.drawn.lifted_depth(p, s.lift) > surface_.ndc_depth;
    }

    double distance2(const Projected3DPoint& p) const
    {
        const float dx = view_.cursor_x - p.screen_x;
        const float dy = view_.cursor_y - p.screen_y;
        return dx * dx + dy * dy;
    }

    bool scan(const Pick3DSource& s, std::size_t begin, std::size_t end)
    {
        const bool       line = is_line(s);
        vec3             before;
        Projected3DPoint before_at;   // not visible: no line from there
        for (std::size_t i = begin; i < end; ++i)
        {
            const vec3 p{s.x[i], s.y[i], s.z[i]};
            const bool inside = in_limits(view_, p);
            if (!inside && !line)
                continue;
            const Projected3DPoint at = finite3(p) ? view_.project(p) : Projected3DPoint{};
            if (inside && at.visible && !hidden(s, p, at.ndc_depth))
                point(s, i, p, at);
            if (line && at.visible && before_at.visible)
                segment(s, i, before, before_at, p, at);
            before    = p;
            before_at = at;
        }
        return true;
    }

    void point(const Pick3DSource& s, std::size_t index, const vec3& p, const Projected3DPoint& at)
    {
        const auto dist2 = static_cast<float>(distance2(at));
        if (best.found && !(dist2 < best_dist2_ - 1e-4f)
            && !(std::abs(dist2 - best_dist2_) <= SAME_PLACE
                 && at.ndc_depth < best.ndc_depth - 1e-6f))
            return;
        best_dist2_ = dist2;
        set(best, s, index, p, at.screen_x, at.screen_y, at.ndc_depth, dist2);
    }

    // Between the points of a sparse line, when the pointer is near the drawn
    // segment rather than right on a vertex.
    void segment(const Pick3DSource&     s,
                 std::size_t             index,
                 const vec3&             a,
                 const Projected3DPoint& sa,
                 const vec3&             b,
                 const Projected3DPoint& sb)
    {
        const float ex   = sb.screen_x - sa.screen_x;
        const float ey   = sb.screen_y - sa.screen_y;
        const float len2 = ex * ex + ey * ey;
        if (!(len2 > 1e-6f))
            return;
        const float f = std::clamp(
            ((view_.cursor_x - sa.screen_x) * ex + (view_.cursor_y - sa.screen_y) * ey) / len2,
            0.0f,
            1.0f);
        const float px    = sa.screen_x + f * ex;
        const float py    = sa.screen_y + f * ey;
        const float dx    = view_.cursor_x - px;
        const float dy    = view_.cursor_y - py;
        const float dist2 = dx * dx + dy * dy;
        const float depth = sa.ndc_depth + f * (sb.ndc_depth - sa.ndc_depth);
        if (!(dist2 < best_segment_dist2_ - 1e-4f)
            && !(best_segment.found && std::abs(dist2 - best_segment_dist2_) <= SAME_PLACE
                 && depth < best_segment.ndc_depth - 1e-6f))
            return;
        // Halfway on the screen is nearer to the end that is further away.
        const float t = f * sa.clip_w / (sb.clip_w + f * (sa.clip_w - sb.clip_w));
        const vec3  p = a + (b - a) * static_cast<double>(t);
        if (hidden(s, p, depth) || !in_limits(view_, p))
            return;
        best_segment_dist2_ = dist2;
        set(best_segment, s, f >= 0.5f ? index : index - 1, p, px, py, depth, dist2);
        best_segment.interpolated = f > 0.0f && f < 1.0f;
        samples_apart_            = std::sqrt(len2);
    }

    void set(Nearest3DPickCandidate& c,
             const Pick3DSource&     s,
             std::size_t             index,
             const vec3&             p,
             float                   screen_x,
             float                   screen_y,
             float                   depth,
             float                   dist2)
    {
        c.found       = true;
        c.series      = s.series;
        c.point_index = index;
        c.data_x      = p.x;
        c.data_y      = p.y;
        c.data_z      = p.z;
        c.screen_x    = screen_x;
        c.screen_y    = screen_y;
        c.ndc_depth   = depth;
        c.lift        = s.lift;
        c.distance_px = std::sqrt(dist2);
    }

    const Pick3DView&             view_;
    const Nearest3DPickCandidate& surface_;
    SampleBoxCache&               boxes_;
    SearchEffort&                 effort_;
    std::vector<double>           distance_;
    float                         best_dist2_         = std::numeric_limits<float>::max();
    float                         best_segment_dist2_ = LINE_SEGMENT_PICK_PX * LINE_SEGMENT_PICK_PX;
    float                         samples_apart_      = 0.0f;   // of best_segment, on the screen
};

bool pick_surfaces(const Pick3DView&             view,
                   std::span<const Pick3DSource> sources,
                   SampleBoxCache&               boxes,
                   SearchEffort&                 effort,
                   Nearest3DPickCandidate&       out)
{
    out = {};
    if (!view.has_ray)
        return true;
    SurfacePick pick(view, boxes, effort);
    for (const Pick3DSource& s : sources)
    {
        if (s.kind == Pick3DSource::Kind::Grid && !pick.grid(s))
            return false;
        if (s.kind == Pick3DSource::Kind::Triangles && !pick.faces(s))
            return false;
    }
    out = pick.best;
    return true;
}

}   // namespace

Pick3DView::Pick3DView(const Axes3D& axes, float x, float y)
    : cursor_x(x), cursor_y(y), viewport(axes.viewport()), origin(axes.draw_origin()),
      limits{axes.x_limits(), axes.y_limits(), axes.z_limits()}, project(axes),
      drawn(axes3d_view(axes))
{
    const Rect& vp = viewport;
    if (vp.w <= 0.0f || vp.h <= 0.0f)
        return;
    inside  = x >= vp.x && x <= vp.x + vp.w && y >= vp.y && y <= vp.y + vp.h;
    mvp     = mat4_mul(axes.projection_matrix(vp),
                   mat4_mul(axes.camera().view_matrix(), axes.data_to_normalized_matrix(origin)));
    has_ray = axes3d_cursor_ray(axes, x, y, ray_origin, ray_dir);
}

std::vector<Pick3DSource> pick_3d_sources(const Axes3D& axes, std::vector<ShapeVertices>* shapes)
{
    using Kind = Pick3DSource::Kind;
    std::vector<Pick3DSource> out;
    for (const auto& series : axes.series())
    {
        if (!series || !series->visible())
            continue;
        Pick3DSource s;
        s.series         = series.get();
        s.id             = series->instance_id();
        const auto place = detail::StoredSamples::position(*series);
        s.edition        = place.edition;
        s.first          = place.first;
        const auto cloud = [&](Kind kind, const auto& of)
        {
            s.kind  = kind;
            s.x     = of.x_samples();
            s.y     = of.y_samples();
            s.z     = of.z_samples();
            s.count = of.point_count();
        };
        if (const auto* scatter = dynamic_cast<const ScatterSeries3D*>(s.series))
        {
            cloud(Kind::Points, *scatter);
            s.lift = scatter->size();
        }
        else if (const auto* line = dynamic_cast<const LineSeries3D*>(s.series))
        {
            const PlotStyle& style = line->plot_style();
            cloud(style.has_line() ? Kind::Line : Kind::Points, *line);
            s.lift = line->width() + (style.has_marker() ? style.marker_size : 0.0f);
        }
        else if (const auto* surface = dynamic_cast<const SurfaceSeries*>(s.series))
        {
            s.kind      = Kind::Grid;
            s.x         = surface->x_grid_samples();
            s.y         = surface->y_grid_samples();
            s.z         = surface->z_samples();
            s.cols      = static_cast<std::size_t>(std::max(surface->cols(), 0));
            s.rows      = static_cast<std::size_t>(std::max(surface->rows(), 0));
            s.wireframe = surface->wireframe();
            if (s.cols < 2 || s.rows < 2 || s.x.size() < s.cols || s.y.size() < s.rows
                || s.z.size() < s.cols * s.rows)
                continue;
            s.count = s.cols * s.rows;
        }
        else if (const auto* mesh = dynamic_cast<const MeshSeries*>(s.series))
        {
            s.kind      = Kind::Triangles;
            s.x         = mesh->vertex_samples();
            s.count     = s.x.size() / 6;
            s.wireframe = mesh->wireframe();
            s.indices   = s.wireframe ? mesh->edge_indices() : mesh->indices();
        }
        else if (const auto* shape = dynamic_cast<const ShapeSeries3D*>(s.series))
        {
            s.kind    = Kind::Triangles;
            s.count   = shape->vertex_count();
            s.indices = shape->indices();
            s.offset  = axes.draw_origin();
            if (s.offset == vec3{})
                s.x = shape->vertices();
            else
            {
                std::vector<ShapeVertices>  here;
                std::vector<ShapeVertices>& known = shapes != nullptr ? *shapes : here;
                auto it = std::ranges::find(known, s.id, &ShapeVertices::series);
                if (it == known.end())
                    it = known.insert(it,
                                      ShapeVertices{.series = s.id, .origin = {}, .vertices = {}});
                if (!it->vertices || it->generation != series->change_generation()
                    || !(it->origin == s.offset))
                    *it = {.series     = s.id,
                           .generation = series->change_generation(),
                           .origin     = s.offset,
                           .vertices   = std::make_shared<const std::vector<float>>(
                               shape->vertices_relative_to(s.offset))};
                s.x    = *it->vertices;
                s.keep = it->vertices;
            }
        }
        if (s.count > 0)
            out.push_back(std::move(s));
    }
    if (shapes != nullptr)
        std::erase_if(*shapes,
                      [&](const ShapeVertices& v)
                      { return std::ranges::find(out, v.series, &Pick3DSource::id) == out.end(); });
    return out;
}

void keep_samples(Pick3DSource& s)
{
    if (dynamic_cast<const ShapeSeries3D*>(s.series) == nullptr)
    {
        s.keep = detail::StoredSamples::share(*s.series);
        return;
    }
    // Shapes are made of few vertices: a copy will do.
    struct Copy
    {
        std::shared_ptr<const void> vertices;
        std::vector<float>          own;
        std::vector<uint32_t>       indices;
    };
    auto copy      = std::make_shared<Copy>();
    copy->vertices = s.keep;
    if (!s.keep)
    {
        copy->own.assign(s.x.floats().begin(), s.x.floats().end());
        s.x = copy->own;
    }
    copy->indices.assign(s.indices.begin(), s.indices.end());
    s.indices = copy->indices;
    s.keep    = std::move(copy);
}

bool pick_3d(const Pick3DView&             view,
             std::span<const Pick3DSource> sources,
             SampleBoxCache&               boxes,
             SearchEffort&                 effort,
             Nearest3DPickCandidate&       out)
{
    out = {};
    if (!view.inside)
        return true;
    // Surfaces/meshes/shapes first, so points occluded behind an opaque surface
    // cannot override foreground points or the surface itself.
    Nearest3DPickCandidate surface;
    if (!pick_surfaces(view, sources, boxes, effort, surface))
        return false;
    PointPick pick(view, surface, boxes, effort);
    for (const Pick3DSource& s : sources)
        if ((s.kind == Pick3DSource::Kind::Points || s.kind == Pick3DSource::Kind::Line)
            && !pick.points(s))
            return false;

    out = pick.nearest();

    // A surface under the cursor wins unless an unoccluded point within the
    // hover radius is in front of it.
    constexpr float POINT_OVER_SURFACE_PX = 12.0f;
    if (surface.found
        && (!out.found || out.distance_px > POINT_OVER_SURFACE_PX
            || view.drawn.lifted_depth({out.data_x, out.data_y, out.data_z}, out.lift)
                   > surface.ndc_depth))
        out = surface;
    return true;
}

Nearest3DPickCandidate pick_surface_3d_in_axes(const Axes3D& axes, float cursor_x, float cursor_y)
{
    Nearest3DPickCandidate out;
    SampleBoxCache         boxes;
    SearchEffort           effort;
    (void)pick_surfaces({axes, cursor_x, cursor_y}, pick_3d_sources(axes), boxes, effort, out);
    return out;
}

Nearest3DPickCandidate find_nearest_3d_in_axes(const Axes3D& axes, float cursor_x, float cursor_y)
{
    Nearest3DPickCandidate out;
    SampleBoxCache         boxes;
    SearchEffort           effort;
    (void)pick_3d({axes, cursor_x, cursor_y}, pick_3d_sources(axes), boxes, effort, out);
    return out;
}

}   // namespace spectra
