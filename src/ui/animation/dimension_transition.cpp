#include "ui/animation/dimension_transition.hpp"

#include <algorithm>
#include <cmath>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <unordered_set>
#include <utility>

#include "ui/commands/dimension_ops.hpp"

namespace spectra
{

namespace
{

// A slow frame (the first one uploads the data) does not skip a part of the movement.
constexpr double MAX_STEP = 0.05;
// Below this half_height / distance the camera is orthographic: from there on the picture
// differs by less than a pixel.
constexpr double FLAT_PERSPECTIVE = 0.002;

double smooth(double t)
{
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

double lerp(double a, double b, double t)
{
    return a + (b - a) * t;
}

// From @p a to @p b, both above zero, by the same factor each step.
double zoomed(double a, double b, double t)
{
    return a > 0.0 && b > 0.0 ? a * std::pow(b / a, t) : lerp(a, b, t);
}

AxisLimits limits_between(const AxisLimits& a, const AxisLimits& b, double t)
{
    const double ra = a.max - a.min;
    const double rb = b.max - b.min;
    // The range changes by the same factor each step, about the point that stays in place.
    const double r    = ra * std::pow(rb / ra, t);
    const double part = std::abs(rb - ra) > 1e-6 * std::abs(ra) ? (r - ra) / (rb - ra) : t;
    return {lerp(a.min, b.min, part), lerp(a.max, b.max, part)};
}

mat4 rows(vec3 right, vec3 up, vec3 back)
{
    mat4 m = mat4_identity();
    for (int col = 0; col < 3; ++col)
    {
        m.m[col * 4]     = static_cast<float>(right[col]);
        m.m[col * 4 + 1] = static_cast<float>(up[col]);
        m.m[col * 4 + 2] = static_cast<float>(back[col]);
    }
    return m;
}

float aspect_of(const Rect& r)
{
    return r.w / std::max(r.h, 1.0f);
}

bool placed(const Rect& r)
{
    return r.w >= 1.0f && r.h >= 1.0f;
}

bool usable(const AxisLimits& l)
{
    return std::isfinite(l.min) && std::isfinite(l.max) && l.min != l.max;
}

float opacity_of_box(float flat)
{
    return static_cast<float>(1.0 - smooth((flat - 0.3) / 0.4));
}

float opacity_of_flat(float flat)
{
    return static_cast<float>(smooth((flat - 0.7) / 0.3));
}

// A few points of a curve, to know it again on another plane.
struct Probe
{
    std::uint64_t                        node  = 0;   // 0: not named yet, as before the first edit
    size_t                               index = 0;   // in the axes
    size_t                               count = 0;
    std::array<std::array<double, 3>, 3> at{};
};

template <typename S>
void sample(const S& s, Probe& to)
{
    to.count = s.point_count();
    if (to.count == 0)
        return;
    const size_t index[3] = {0, to.count / 2, to.count - 1};
    for (size_t i = 0; i < 3; ++i)
    {
        if constexpr (requires { s.z_samples(); })
            to.at[i] = {s.x_samples()[index[i]], s.y_samples()[index[i]], s.z_samples()[index[i]]};
        else
            to.at[i] = {s.x_at(index[i]) + s.x_offset(), s.y_at(index[i]) + s.y_offset(), 0.0};
    }
}

std::vector<Probe> probes_of(const AxesBase& axes)
{
    std::vector<Probe> out;
    out.reserve(axes.series().size());
    for (size_t i = 0; i < axes.series().size(); ++i)
    {
        const auto& s = axes.series()[i];
        if (!s)
            continue;
        Probe p;
        p.node  = s->node_id();
        p.index = i;
        if (const auto* line = dynamic_cast<const LineSeries*>(s.get()))
            sample(*line, p);
        else if (const auto* dots = dynamic_cast<const ScatterSeries*>(s.get()))
            sample(*dots, p);
        else if (const auto* line3 = dynamic_cast<const LineSeries3D*>(s.get()))
            sample(*line3, p);
        else if (const auto* dots3 = dynamic_cast<const ScatterSeries3D*>(s.get()))
            sample(*dots3, p);
        else
            continue;
        out.push_back(p);
    }
    return out;
}

const Probe* same_curve(const std::vector<Probe>& in, const Probe& as)
{
    for (const Probe& p : in)
        if (p.node != 0 && as.node != 0 ? p.node == as.node
                                        : p.index == as.index && p.count == as.count)
            return &p;
    return nullptr;
}

bool share_curves(const std::vector<Probe>& a, const std::vector<Probe>& b)
{
    return std::ranges::any_of(a, [&](const Probe& p) { return same_curve(b, p) != nullptr; });
}

// The plane of the 3D curves @p of on which the 2D ones @p flat are.  None for a 3D plot of
// three curves: it has another first coordinate than each of them.
std::optional<FlatPlane> plane_shown(const std::vector<Probe>& flat, const std::vector<Probe>& of)
{
    const auto near = [](double a, double b)
    {
        return (std::isnan(a) && std::isnan(b))
               || std::abs(a - b) <= 1e-6 * std::max(std::abs(a), std::abs(b));
    };
    for (const FlatPlane plane : ALL_FLAT_PLANES)
    {
        const auto shown = flat_plane_axes(plane);
        const bool all   = std::ranges::all_of(
            flat,
            [&](const Probe& p)
            {
                const Probe* q = same_curve(of, p);
                if (!q)
                    return true;
                if (p.count != q->count)
                    return false;
                for (size_t i = 0; i < 3; ++i)
                    if (!near(p.at[i][0], q->at[i][static_cast<size_t>(shown[0])])
                        || !near(p.at[i][1], q->at[i][static_cast<size_t>(shown[1])]))
                        return false;
                return true;
            });
        if (all)
            return plane;
    }
    return std::nullopt;
}

const std::string& label_of(const Axes3D& axes, int which)
{
    return which == 0 ? axes.xlabel() : which == 1 ? axes.ylabel() : axes.zlabel();
}

// The frame of a 2D plot of @p plane without its curves, to fade out: all that is not in
// @p box, the 3D plot it is one of, looks like @p like.
std::unique_ptr<Axes> frame_only(const Axes3D& box, FlatPlane plane, const AxesBase& like)
{
    auto       out   = std::make_unique<Axes>();
    const auto shown = flat_plane_axes(plane);
    out->xlabel(label_of(box, shown[0]));
    out->ylabel(label_of(box, shown[1]));
    out->title(like.title());
    out->grid(like.grid_enabled());
    out->show_axes(like.axes_visible());
    const AxisStyle& from = like.axis_style();
    AxisStyle&       to   = out->axis_style();
    to.tick_color         = from.tick_color;
    to.label_color        = from.label_color;
    to.grid_color         = from.grid_color;
    to.label_size         = from.label_size;
    to.title_size         = from.title_size;
    to.tick_size          = from.tick_size;
    to.title_bold         = from.title_bold;
    return out;
}

}   // namespace

// ─── Views ──────────────────────────────────────────────────────────────────

PlotView view_of_3d(const Axes3D& axes)
{
    Camera camera = axes.camera();
    camera.apply_orbit_changes();
    PlotView v;
    v.limits         = {axes.x_limits(), axes.y_limits(), axes.z_limits()};
    v.known          = {true, true, true};
    v.viewport       = axes.viewport();
    v.turn           = quat_from_mat4(camera.view_matrix());
    v.target         = camera.target;
    const double fit = axes.projection_fit_scale(v.viewport);
    if (camera.projection_mode == Camera::ProjectionMode::Perspective)
    {
        v.perspective = std::tan(deg_to_rad(camera.fov) * 0.5f) * fit;
        v.half_height = v.perspective * vec3_length(camera.position - camera.target);
    }
    else
        v.half_height = camera.ortho_size * fit;
    v.half_width = v.half_height * aspect_of(v.viewport);
    return v;
}

PlotView view_of_flat(FlatPlane plane, AxisLimits x, AxisLimits y, const Rect& viewport)
{
    PlotView   v;
    const auto shown = flat_plane_axes(plane);
    vec3       right;
    vec3       up;
    right[shown[0]]                         = 1.0;
    up[shown[1]]                            = 1.0;
    v.limits[static_cast<size_t>(shown[0])] = x;
    v.limits[static_cast<size_t>(shown[1])] = y;
    v.known[static_cast<size_t>(shown[0])]  = true;
    v.known[static_cast<size_t>(shown[1])]  = true;
    v.viewport                              = viewport;
    v.turn        = quat_from_mat4(rows(right, up, vec3_cross(right, up)));
    v.half_width  = Axes3D::box_half_size();
    v.half_height = Axes3D::box_half_size();
    v.flat        = 1.0f;
    return v;
}

bool views_connect(const PlotView& a, const PlotView& b)
{
    if (!placed(a.viewport) || !placed(b.viewport))
        return false;
    for (size_t i = 0; i < 3; ++i)
    {
        if (!a.known[i] && !b.known[i])
            return false;
        if ((a.known[i] && !usable(a.limits[i])) || (b.known[i] && !usable(b.limits[i])))
            return false;
        if (a.known[i] && b.known[i]
            && (a.limits[i].max > a.limits[i].min) != (b.limits[i].max > b.limits[i].min))
            return false;
    }
    return a.half_width > 0.0 && a.half_height > 0.0 && b.half_width > 0.0 && b.half_height > 0.0;
}

PlotView view_between(const PlotView& a, const PlotView& b, double t)
{
    PlotView v;
    for (size_t i = 0; i < 3; ++i)
    {
        v.limits[i] = !a.known[i]   ? b.limits[i]
                      : !b.known[i] ? a.limits[i]
                                    : limits_between(a.limits[i], b.limits[i], t);
        v.known[i]  = true;
    }
    const auto mix = [t](float from, float to) { return static_cast<float>(lerp(from, to, t)); };
    v.viewport     = {mix(a.viewport.x, b.viewport.x),
                      mix(a.viewport.y, b.viewport.y),
                      mix(a.viewport.w, b.viewport.w),
                      mix(a.viewport.h, b.viewport.h)};
    v.turn         = quat_slerp(a.turn, b.turn, static_cast<float>(t));
    v.target       = vec3_lerp(a.target, b.target, t);
    v.half_width   = zoomed(a.half_width, b.half_width, t);
    v.half_height  = zoomed(a.half_height, b.half_height, t);
    v.perspective  = lerp(a.perspective, b.perspective, t);
    // From one plane to another it is a 3D plot in the middle.
    const double both = static_cast<double>(a.flat) * b.flat * 4.0 * t * (1.0 - t);
    v.flat            = static_cast<float>(lerp(a.flat, b.flat, t) * (1.0 - both));
    return v;
}

void apply_view(const PlotView& v, Axes3D& axes)
{
    axes.equal_aspect(false);   // in the limits
    axes.xlim(v.limits[0].min, v.limits[0].max);
    axes.ylim(v.limits[1].min, v.limits[1].max);
    axes.zlim(v.limits[2].min, v.limits[2].max);
    axes.place_plot_area(v.viewport);

    const float  fit    = axes.projection_fit_scale(v.viewport);
    const bool   ortho  = v.perspective < FLAT_PERSPECTIVE;
    const double away   = ortho ? 100.0 : v.half_height / v.perspective;
    const quat   back   = quat_conjugate(quat_normalize(v.turn));
    Camera&      camera = axes.camera();
    camera.target       = v.target;
    camera.position     = v.target + quat_rotate(back, vec3{0.0, 0.0, away});
    camera.up           = quat_rotate(back, vec3{0.0, 1.0, 0.0});
    if (ortho)
    {
        camera.projection_mode = Camera::ProjectionMode::Orthographic;
        camera.ortho_size      = static_cast<float>(v.half_height) / fit;
    }
    else
    {
        camera.projection_mode = Camera::ProjectionMode::Perspective;
        camera.fov = rad_to_deg(2.0f * std::atan(static_cast<float>(v.perspective) / fit));
    }
    camera.near_clip = static_cast<float>(std::max(0.01, away - 1000.0));
    camera.far_clip  = static_cast<float>(away + 1000.0);
    axes.set_turn(
        {static_cast<float>(v.half_height * aspect_of(v.viewport) / v.half_width), 1.0f - v.flat});
}

// ─── What was drawn ─────────────────────────────────────────────────────────

struct DimensionTransition::Motion
{
    PlotView                from;
    double                  time = 0.0;
    std::unique_ptr<Axes3D> box;     // draws the curves of a 2D plot
    std::unique_ptr<Axes>   frame;   // of the 2D plot that was there
    FlatPlane               was = FlatPlane::XY;
};

struct DimensionTransition::Cell
{
    std::uint64_t            axes  = 0;   // AxesBase::instance_id(); 0: empty
    bool                     is_3d = false;
    std::optional<PlotView>  view;   // as it was drawn: a 3D plot, or one that was turning
    AxisLimits               x;      // of a 2D plot
    AxisLimits               y;
    Rect                     viewport;
    std::optional<FlatPlane> plane;   // of a 2D plot that was a 3D one
    std::vector<Probe>       curves;
    std::unique_ptr<Motion>  motion;
};

struct DimensionTransition::Shown
{
    std::uint64_t     frame = 0;
    std::vector<Cell> cells;
};

DimensionTransition::DimensionTransition()  = default;
DimensionTransition::~DimensionTransition() = default;

void DimensionTransition::next_frame(bool animate)
{
    const auto now = std::chrono::steady_clock::now();
    next_frame(std::chrono::duration<double>(now - last_).count(), animate);
    last_ = now;
}

void DimensionTransition::next_frame(double dt, bool animate)
{
    // A figure that was not drawn has nothing on the screen to turn from.
    std::erase_if(figures_, [this](const auto& f) { return f.second->frame != frame_; });
    ++frame_;
    animate_ = animate;
    for (auto& [id, shown] : figures_)
        for (Cell& cell : shown->cells)
            if (cell.motion)
            {
                cell.motion->time += std::clamp(dt, 0.0, MAX_STEP);
                if (!animate || cell.motion->time >= DURATION)
                {
                    cell.motion.reset();
                    cell.view.reset();
                }
            }
}

bool DimensionTransition::is_active() const
{
    for (const auto& [id, shown] : figures_)
        for (const Cell& cell : shown->cells)
            if (cell.motion)
                return true;
    return false;
}

void DimensionTransition::observe(Figure& fig, Shown& shown)
{
    const auto& flat = fig.axes();
    const auto& deep = fig.all_axes();
    const bool  seen = shown.frame + 1 == frame_;
    shown.frame      = frame_;
    shown.cells.resize(std::max(flat.size(), deep.size()));
    for (size_t i = 0; i < shown.cells.size(); ++i)
    {
        Cell&     cell  = shown.cells[i];
        Axes*     two   = i < flat.size() ? flat[i].get() : nullptr;
        Axes3D*   three = !two && i < deep.size() ? dynamic_cast<Axes3D*>(deep[i].get()) : nullptr;
        AxesBase* now   = two ? static_cast<AxesBase*>(two) : three;
        if (!now)
        {
            cell = Cell{};
            continue;
        }

        std::vector<Probe> curves = probes_of(*now);
        const bool         linear = !two
                            || (two->xscale() == ScaleType::Linear
                                && two->yscale() == ScaleType::Linear && !two->twin());
        std::optional<FlatPlane> plane;
        if (two && linear && two->flat_view())
            plane = two->flat_view()->plane;

        if (cell.axes != now->instance_id())
        {
            std::unique_ptr<Motion> motion;
            const bool              turns =
                seen && animate_ && cell.axes != 0 && linear && (three || plane)
                && (cell.is_3d != (three != nullptr) || (cell.plane && plane != cell.plane))
                && share_curves(cell.curves, curves);
            if (turns)
            {
                motion = std::make_unique<Motion>();
                const PlotView to =
                    three ? view_of_3d(*three)
                          : view_of_flat(*plane, two->x_limits(), two->y_limits(), two->viewport());
                const auto was =
                    cell.plane || !three ? cell.plane : plane_shown(cell.curves, curves);
                motion->was = was.value_or(FlatPlane::XY);
                if (cell.view)
                    motion->from = *cell.view;
                else if (was || !three)
                    motion->from = view_of_flat(motion->was, cell.x, cell.y, cell.viewport);
                // The limits of the 2D plot are of something else, as of the time.
                else
                    motion->from =
                        view_of_flat(motion->was, to.limits[0], to.limits[1], cell.viewport);
                if (!views_connect(motion->from, to))
                    motion.reset();
            }
            if (motion && two)
                motion->box = dimension_ops::raised_copy(*two);
            if (motion && !cell.is_3d)
                motion->frame = frame_only(three ? *three : *motion->box, motion->was, *now);
            cell.motion = std::move(motion);
        }

        // The 2D plot can stop being a plain plane of it, as with a log scale.
        if (two && !plane)
            cell.motion.reset();

        cell.axes     = now->instance_id();
        cell.is_3d    = three != nullptr;
        cell.plane    = plane;
        cell.viewport = now->viewport();
        cell.curves   = std::move(curves);
        if (two)
        {
            cell.x = two->x_limits();
            cell.y = two->y_limits();
        }
        if (cell.motion)
        {
            const PlotView to =
                three ? view_of_3d(*three) : view_of_flat(*plane, cell.x, cell.y, cell.viewport);
            if (views_connect(cell.motion->from, to))
                cell.view =
                    view_between(cell.motion->from, to, smooth(cell.motion->time / DURATION));
            else
                cell.motion.reset();
        }
        if (!cell.motion)
        {
            if (three)
                cell.view = view_of_3d(*three);
            else if (linear)
                cell.view.reset();
            // The curves of a logarithmic plot are in no box: nothing turns from it.
            else
                cell.view = PlotView{};
        }
    }
}

// ─── Drawing ────────────────────────────────────────────────────────────────

// Puts what is only drawn into the figure, and takes it out again.
class DimensionTransition::Drawing : public SeriesLooks
{
   public:
    Drawing(Figure& fig, std::vector<Cell>& cells, const SeriesLooks* base) : fig_(fig), base_(base)
    {
        const size_t flat = fig.axes().size();
        const size_t deep = fig.all_axes().size();
        for (size_t i = 0; i < cells.size(); ++i)
        {
            Cell& cell = cells[i];
            if (!cell.motion)
                continue;
            Motion&         m    = *cell.motion;
            const PlotView& view = *cell.view;
            const bool      late = m.time >= 0.5 * DURATION;   // the frame is of the new plot
            if (cell.is_3d)
            {
                auto& axes = static_cast<Axes3D&>(*fig.all_axes()[i]);
                kept_.push_back({&axes,
                                 axes.camera(),
                                 {axes.explicit_xlim(), axes.explicit_ylim(), axes.explicit_zlim()},
                                 axes.equal_aspect(),
                                 axes.viewport()});
                apply_view(view, axes);
                opacity_.emplace_back(&axes, opacity_of_box(view.flat));
            }
            else
            {
                Axes& axes = *fig.axes()[i];
                opacity_.emplace_back(&axes, late || !m.frame ? opacity_of_flat(view.flat) : 0.0f);
                std::unordered_map<std::uint64_t, const Series*> nodes;
                for (const auto& s : axes.series())
                    if (s)
                    {
                        hidden_.insert(s.get());
                        nodes.emplace(s->node_id(), s.get());
                    }
                for (const auto& s : m.box->series())
                    if (const auto it = nodes.find(s->node_id()); it != nodes.end())
                        real_.emplace(s.get(), it->second);
                apply_view(view, *m.box);
                m.box->set_text_scale(axes.text_scale());
                opacity_.emplace_back(m.box.get(), opacity_of_box(view.flat));
                fig.all_axes_mut().push_back(std::move(m.box));
                back_.push_back(
                    [&m, &fig, at = fig.all_axes().size() - 1]
                    { m.box.reset(static_cast<Axes3D*>(fig.all_axes_mut()[at].release())); });
            }
            if (m.frame && (cell.is_3d || !late))
            {
                const auto shown = flat_plane_axes(m.was);
                const auto x     = view.limits[static_cast<size_t>(shown[0])];
                const auto y     = view.limits[static_cast<size_t>(shown[1])];
                m.frame->xlim(x.min, x.max);
                m.frame->ylim(y.min, y.max);
                m.frame->place_plot_area(view.viewport);
                m.frame->set_text_scale(cell.is_3d ? fig.all_axes()[i]->text_scale()
                                                   : fig.axes()[i]->text_scale());
                opacity_.emplace_back(m.frame.get(), opacity_of_flat(view.flat));
                fig.axes_mut().push_back(std::move(m.frame));
                back_.push_back([&m, &fig, at = fig.axes().size() - 1]
                                { m.frame = std::move(fig.axes_mut()[at]); });
            }
        }
        flat_ = flat;
        deep_ = deep;
    }

    ~Drawing() override
    {
        for (const auto& put_back : back_)
            put_back();
        fig_.axes_mut().resize(flat_);
        fig_.all_axes_mut().resize(deep_);
        for (const Kept& k : kept_)
        {
            k.axes->camera() = k.camera;
            k.axes->place_plot_area(k.viewport);
            k.axes->set_turn({});
            k.axes->equal_aspect(k.equal_aspect);
            const auto& [x, y, z] = k.limits;
            x ? k.axes->xlim(x->min, x->max) : k.axes->clear_xlim();
            y ? k.axes->ylim(y->min, y->max) : k.axes->clear_ylim();
            z ? k.axes->zlim(z->min, z->max) : k.axes->clear_zlim();
        }
    }
    Drawing(const Drawing&)            = delete;
    Drawing& operator=(const Drawing&) = delete;

    SeriesLook look_of(const Series& series) const override
    {
        const auto    it    = real_.find(&series);
        const Series* shown = it != real_.end() ? it->second : &series;
        SeriesLook    look  = base_ ? base_->look_of(*shown)
                                    : SeriesLook{shown->visible(), shown->color(), shown->opacity()};
        if (hidden_.contains(&series))
            look.visible = false;
        return look;
    }

    float frame_opacity(const AxesBase& axes) const override
    {
        for (const auto& [of, opacity] : opacity_)
            if (of == &axes)
                return opacity;
        return base_ ? base_->frame_opacity(axes) : 1.0f;
    }

   private:
    struct Kept
    {
        Axes3D*                                  axes = nullptr;
        Camera                                   camera;
        std::array<std::optional<AxisLimits>, 3> limits;
        bool                                     equal_aspect = false;
        Rect                                     viewport;
    };

    Figure&                                          fig_;
    const SeriesLooks*                               base_;
    size_t                                           flat_ = 0;
    size_t                                           deep_ = 0;
    std::vector<Kept>                                kept_;
    std::vector<std::function<void()>>               back_;
    std::unordered_set<const Series*>                hidden_;
    std::unordered_map<const Series*, const Series*> real_;   // of one that is drawn for it
    std::vector<std::pair<const AxesBase*, float>>   opacity_;
};

void DimensionTransition::draw(Figure& fig, const SeriesLooks* looks, const Render& render)
{
    auto& shown = figures_[fig.instance_id()];
    if (!shown)
        shown = std::make_unique<Shown>();
    observe(fig, *shown);
    if (std::ranges::none_of(shown->cells, [](const Cell& c) { return c.motion != nullptr; }))
    {
        render(looks);
        return;
    }
    const Drawing drawing(fig, shown->cells, looks);
    render(&drawing);
}

}   // namespace spectra
