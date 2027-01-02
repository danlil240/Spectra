#include "view_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/figure.hpp>
#include <sstream>

#include "ui/figures/subplot_ops.hpp"

namespace spectra
{

namespace
{

constexpr std::string_view k_header = "spectra-view 1";
constexpr std::string_view k_auto_x = " auto-x";
constexpr std::string_view k_auto_y = " auto-y";
// The limits of the right Y axis (twinx), and whether they are the ones of its data.
constexpr std::string_view k_twin_y      = " twin-y";
constexpr std::string_view k_twin_auto_y = " twin-auto-y";

// The axes of a figure in the order the view is stored, 2D and 3D ones.
template <typename Fn>
void for_each_view_axes(const Figure& fig, Fn&& fn)
{
    for (AxesBase* ax : axes_by_cell(fig))
        fn(ax);
}

size_t view_axes_count(const Figure& fig)
{
    return axes_by_cell(fig).size();
}

// Doubles are stored as their bit pattern in hex: exact, and independent of
// the locale and of the standard library's float parsing.
void put(std::string& out, double v)
{
    uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(bits));
    out += buf;
}

bool get(const char*& p, const char* end, double& v)
{
    while (p < end && *p == ' ')
        ++p;
    if (end - p < 16)
        return false;
    uint64_t bits = 0;
    for (int i = 0; i < 16; ++i, ++p)
    {
        const char c = *p;
        int        d = 0;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else
            return false;
        bits = (bits << 4) | static_cast<uint64_t>(d);
    }
    std::memcpy(&v, &bits, sizeof(v));
    return true;
}

struct AxesView
{
    bool        is_3d = false;
    double      lim[6]{};
    bool        auto_x = false;   // the limits are only the ones the data had
    bool        auto_y = false;
    bool        twin   = false;
    double      twin_lim[2]{};
    bool        twin_auto_y = false;
    std::string camera;
};

bool finite_range(double lo, double hi)
{
    return std::isfinite(lo) && std::isfinite(hi) && lo != hi;
}

}   // namespace

std::string capture_view_state(const std::vector<const Figure*>& figures)
{
    std::string out(k_header);
    out += '\n';
    for (const Figure* fig : figures)
    {
        if (!fig)
            continue;
        out += "fig " + std::to_string(view_axes_count(*fig)) + '\n';
        for_each_view_axes(
            *fig,
            [&out](const AxesBase* base)
            {
                if (const auto* a3 = dynamic_cast<const Axes3D*>(base))
                {
                    out += "ax3";
                    for (const AxisLimits& l : {a3->x_limits(), a3->y_limits(), a3->z_limits()})
                    {
                        out += ' ';
                        put(out, l.min);
                        out += ' ';
                        put(out, l.max);
                    }
                    out += '\n';
                    out += "cam " + a3->camera().serialize() + '\n';
                }
                else if (const auto* a2 = dynamic_cast<const Axes*>(base))
                {
                    out += "ax2";
                    for (const AxisLimits& l : {a2->x_limits(), a2->y_limits()})
                    {
                        out += ' ';
                        put(out, l.min);
                        out += ' ';
                        put(out, l.max);
                    }
                    // Older versions read no further than the limits.
                    if (!a2->explicit_xlim())
                        out += k_auto_x;
                    if (!a2->explicit_ylim())
                        out += k_auto_y;
                    if (const Axes* right = a2->twin())
                    {
                        out += k_twin_y;
                        out += ' ';
                        put(out, right->y_limits().min);
                        out += ' ';
                        put(out, right->y_limits().max);
                        if (!right->explicit_ylim())
                            out += k_twin_auto_y;
                    }
                    out += '\n';
                }
                else
                {
                    out += "none\n";
                }
            });
    }
    return out;
}

uint64_t view_fingerprint(const std::vector<const Figure*>& figures)
{
    const std::string text = capture_view_state(figures);
    uint64_t          h    = 1469598103934665603ULL;
    for (unsigned char c : text)
        h = (h ^ c) * 1099511628211ULL;
    return h;
}

bool apply_view_state(std::string_view text, const std::vector<Figure*>& figures)
{
    // Parse everything first: a file that does not match is not applied in part.
    std::vector<std::vector<AxesView>> parsed;
    std::istringstream                 in{std::string(text)};
    std::string                        line;
    if (!std::getline(in, line) || line != k_header)
        return false;
    while (std::getline(in, line))
    {
        if (line.rfind("fig ", 0) == 0)
        {
            parsed.emplace_back();
            continue;
        }
        if (parsed.empty())
            return false;
        auto& axes = parsed.back();
        if (line.rfind("cam ", 0) == 0)
        {
            if (axes.empty() || !axes.back().is_3d)
                return false;
            axes.back().camera = line.substr(4);
            continue;
        }
        AxesView v;
        size_t   want = 0;
        if (line.rfind("ax2", 0) == 0)
            want = 4;
        else if (line.rfind("ax3", 0) == 0)
            want = 6;
        else if (line != "none")
            return false;
        v.is_3d          = want == 6;
        const char* p    = line.data() + std::min<size_t>(3, line.size());
        const char* end  = line.data() + line.size();
        size_t      have = 0;
        while (have < want)
        {
            if (!get(p, end, v.lim[have]))
                return false;
            ++have;
        }
        const std::string_view rest(p, static_cast<size_t>(end - p));
        v.auto_x = rest.find(k_auto_x) != std::string_view::npos;
        v.auto_y = rest.find(k_auto_y) != std::string_view::npos;
        if (const size_t at = rest.find(k_twin_y); at != std::string_view::npos)
        {
            const char* q = rest.data() + at + k_twin_y.size();
            v.twin        = get(q, end, v.twin_lim[0]) && get(q, end, v.twin_lim[1]);
            v.twin_auto_y = rest.find(k_twin_auto_y) != std::string_view::npos;
        }
        if (want == 0)
            v.lim[0] = v.lim[1] = std::nan("");   // placeholder: nothing to apply
        axes.push_back(std::move(v));
    }

    std::vector<Figure*> live;
    for (Figure* f : figures)
    {
        if (f)
            live.push_back(f);
    }
    if (parsed.size() != live.size())
        return false;
    for (size_t i = 0; i < live.size(); ++i)
    {
        if (parsed[i].size() != view_axes_count(*live[i]))
            return false;
        size_t ai = 0;
        bool   ok = true;
        for_each_view_axes(*live[i],
                           [&](const AxesBase* base)
                           {
                               const AxesView& v = parsed[i][ai++];
                               if (dynamic_cast<const Axes3D*>(base))
                                   ok = ok && v.is_3d;
                               else if (dynamic_cast<const Axes*>(base))
                                   ok = ok && !v.is_3d && !std::isnan(v.lim[0]);
                           });
        if (!ok)
            return false;
    }

    for (size_t i = 0; i < live.size(); ++i)
    {
        size_t ai = 0;
        for_each_view_axes(*live[i],
                           [&](AxesBase* base)
                           {
                               const AxesView& v = parsed[i][ai++];
                               if (auto* a3 = dynamic_cast<Axes3D*>(base))
                               {
                                   if (finite_range(v.lim[0], v.lim[1]))
                                       a3->xlim(v.lim[0], v.lim[1]);
                                   if (finite_range(v.lim[2], v.lim[3]))
                                       a3->ylim(v.lim[2], v.lim[3]);
                                   if (finite_range(v.lim[4], v.lim[5]))
                                       a3->zlim(v.lim[4], v.lim[5]);
                                   if (!v.camera.empty())
                                       a3->camera().deserialize(v.camera);
                               }
                               else if (auto* a2 = dynamic_cast<Axes*>(base))
                               {
                                   if (finite_range(v.lim[0], v.lim[1]))
                                       a2->xlim(v.lim[0], v.lim[1]);
                                   // One kept fitted is where x puts it.
                                   if (finite_range(v.lim[2], v.lim[3]) && !a2->keep_y_fitted())
                                       a2->ylim(v.lim[2], v.lim[3]);
                                   if (v.auto_x)
                                       a2->clear_xlim();
                                   if (v.auto_y)
                                       a2->clear_ylim();
                                   if (Axes* right = a2->twin(); right && v.twin)
                                   {
                                       // The right axis has followed the left one to
                                       // its new range: what comes now is its own.
                                       a2->sync_twin_y();
                                       if (right->keep_y_fitted())
                                           return;
                                       if (v.twin_auto_y)
                                           right->clear_ylim();
                                       else if (finite_range(v.twin_lim[0], v.twin_lim[1]))
                                           right->ylim(v.twin_lim[0], v.twin_lim[1]);
                                   }
                               }
                           });
    }
    return true;
}

}   // namespace spectra
