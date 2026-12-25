#include "html_table_export.hpp"

#include "clipboard_export.hpp"
#include "core/mathtext.hpp"
#include "core/series_columns.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <span>
#include <sstream>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>

namespace spectra
{

namespace
{

// Escape text for safe HTML embedding.
static std::string html_escape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s)
    {
        switch (c)
        {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            case '"':
                out += "&quot;";
                break;
            case '\'':
                out += "&#39;";
                break;
            default:
                out += static_cast<char>(c);
                break;
        }
    }
    return out;
}

// Render a single 2D series as an HTML <table>.
static std::string series_2d_table(const Series& s, int series_idx)
{
    const auto* line    = dynamic_cast<const LineSeries*>(&s);
    const auto* scatter = dynamic_cast<const ScatterSeries*>(&s);

    if (!line && !scatter)
        return {};

    const std::string lbl =
        s.label().empty() ? ("Series " + std::to_string(series_idx + 1)) : s.label();

    std::string xname = "X";
    std::string yname = "Y";

    std::ostringstream o;
    o << "<table>\n"
      << "  <caption>" << html_escape(lbl) << "</caption>\n"
      << "  <thead><tr><th scope=\"col\">Index</th>" << "<th scope=\"col\">" << html_escape(xname)
      << "</th>" << "<th scope=\"col\">" << html_escape(yname) << "</th></tr></thead>\n"
      << "  <tbody>\n";

    const data::SampleView xs = line ? x_samples(*line) : x_samples(*scatter);
    const data::SampleView ys = line ? y_samples(*line) : y_samples(*scatter);
    const size_t           n  = std::min(xs.size(), ys.size());
    // Values as loaded: the series offsets put back, every digit kept.
    const ExportColumnFormat xf = export_format_for_column(s.x_offset(), xs);
    const ExportColumnFormat yf = export_format_for_column(s.y_offset(), ys);
    for (size_t i = 0; i < n; ++i)
    {
        o << "    <tr><td>" << i << "</td><td>" << format_export_value(xs[i], xf) << "</td><td>"
          << format_export_value(ys[i], yf) << "</td></tr>\n";
    }

    o << "  </tbody>\n</table>\n";
    return o.str();
}

// Render a single 3D series as an HTML <table>.
static std::string series_3d_table(const Series& s, int series_idx)
{
    const auto* line3 = dynamic_cast<const LineSeries3D*>(&s);
    const auto* scat3 = dynamic_cast<const ScatterSeries3D*>(&s);
    if (!line3 && !scat3)
        return {};

    const std::string lbl =
        s.label().empty() ? ("Series " + std::to_string(series_idx + 1)) : s.label();

    std::ostringstream o;
    o << "<table>\n"
      << "  <caption>" << html_escape(lbl) << "</caption>\n"
      << "  <thead><tr><th scope=\"col\">Index</th>" << "<th scope=\"col\">X</th>"
      << "<th scope=\"col\">Y</th>" << "<th scope=\"col\">Z</th></tr></thead>\n"
      << "  <tbody>\n";

    const data::SampleView xs = line3 ? line3->x_samples() : scat3->x_samples();
    const data::SampleView ys = line3 ? line3->y_samples() : scat3->y_samples();
    const data::SampleView zs = line3 ? line3->z_samples() : scat3->z_samples();
    const size_t           n  = std::min({xs.size(), ys.size(), zs.size()});

    const ExportColumnFormat xf = export_format_for_column(s.x_offset(), xs);
    const ExportColumnFormat yf = export_format_for_column(s.y_offset(), ys);
    const ExportColumnFormat zf = export_format_for_column(0.0, zs);
    for (size_t i = 0; i < n; ++i)
    {
        o << "    <tr><td>" << i << "</td><td>" << format_export_value(xs[i], xf) << "</td><td>"
          << format_export_value(ys[i], yf) << "</td><td>" << format_export_value(zs[i], zf)
          << "</td></tr>\n";
    }

    o << "  </tbody>\n</table>\n";
    return o.str();
}

}   // anonymous namespace

std::string figure_to_html_table(const Figure& fig)
{
    std::ostringstream o;

    o << "<!DOCTYPE html>\n"
      << "<html lang=\"en\">\n"
      << "<head><meta charset=\"UTF-8\">" << "<title>Spectra Figure Data</title></head>\n"
      << "<body>\n"
      << "<h1>Figure Data</h1>\n";

    // 2D axes
    int ax_idx = 0;
    for (const auto& ax_ptr : fig.axes())
    {
        if (!ax_ptr)
            continue;
        ++ax_idx;

        const std::string ax_title = ax_ptr->title();
        const std::string xlabel   = mathtext::to_plain_text(ax_ptr->xlabel());
        const std::string ylabel   = mathtext::to_plain_text(ax_ptr->ylabel());

        o << "<section aria-label=\"Axes " << ax_idx << "\">\n";
        if (!ax_title.empty())
            o << "  <h2>" << html_escape(ax_title) << "</h2>\n";
        if (!xlabel.empty() || !ylabel.empty())
        {
            o << "  <p>";
            if (!xlabel.empty())
                o << "X: " << html_escape(xlabel);
            if (!xlabel.empty() && !ylabel.empty())
                o << " — ";
            if (!ylabel.empty())
                o << "Y: " << html_escape(ylabel);
            o << "</p>\n";
        }

        int s_idx = 0;
        for (const auto& sp : ax_ptr->series())
        {
            if (!sp)
                continue;
            o << series_2d_table(*sp, s_idx);
            ++s_idx;
        }
        o << "</section>\n";
    }

    // 3D axes
    for (const auto& ax_base_ptr : fig.all_axes())
    {
        if (!ax_base_ptr)
            continue;
        const auto* ax3d = dynamic_cast<const Axes3D*>(ax_base_ptr.get());
        if (!ax3d)
            continue;
        ++ax_idx;

        const std::string ax_title = ax3d->title();
        o << "<section aria-label=\"3D Axes " << ax_idx << "\">\n";
        if (!ax_title.empty())
            o << "  <h2>" << html_escape(ax_title) << "</h2>\n";

        int s_idx = 0;
        for (const auto& sp : ax3d->series())
        {
            if (!sp)
                continue;
            o << series_3d_table(*sp, s_idx);
            ++s_idx;
        }
        o << "</section>\n";
    }

    o << "</body>\n</html>\n";
    return o.str();
}

bool figure_to_html_table_file(const Figure& fig, const std::string& path)
{
    std::ofstream f(path);
    if (!f.is_open())
        return false;
    f << figure_to_html_table(fig);
    return f.good();
}

}   // namespace spectra
