// What the renderer takes from the UI: a theme (PlotTheme) and how a view
// shows the series (SeriesLooks).  Drawn into a logging backend, no GPU.

#include <gtest/gtest.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>

#include "draw/data_palette.hpp"
#include "draw/plot_colors.hpp"
#include "draw/plot_theme.hpp"
#include "draw/series_look.hpp"
#include "render/renderer.hpp"
#include "render/vulkan/window_context.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/theme/theme.hpp"
#include "ui/viewmodel/figure_view_model.hpp"

#include "support/draw_log_backend.hpp"

using namespace spectra;
using spectra::test::DrawLogBackend;
using spectra::test::LoggedDraw;

namespace
{

const std::vector<float> kX = {1.0f, 2.0f, 3.0f};
const std::vector<float> kY = {2.0f, 4.0f, 3.0f};

// A theme that is not the UI's ThemeManager.
struct PlainTheme : ui::PlotTheme
{
    ui::ThemeColors tokens;
    ui::DataPalette palette;
    ui::CVDType     cvd = ui::CVDType::None;

    PlainTheme()
    {
        tokens.bg_canvas    = ui::Color(0.0f, 0.0f, 0.0f);
        tokens.text_primary = ui::Color(0.9f, 0.8f, 0.7f);
        palette.colors      = {ui::Color(0.0f, 1.0f, 0.5f)};
    }
    const ui::ThemeColors& colors() const override { return tokens; }
    bool                   linear_colors() const override { return false; }
    ui::CVDType            cvd_preview() const override { return cvd; }
    ui::ThemeColors        plot_surface_colors(const FigureStyle&) const override { return tokens; }
    const ui::DataPalette& plot_surface_data_palette(const FigureStyle&) const override
    {
        return palette;
    }
};

// One renderer; draws_of() is one frame of `fig` and its draws of `pipeline`.
struct Frames
{
    DrawLogBackend backend;
    Renderer       renderer;

    explicit Frames(const ui::PlotTheme& theme) : renderer(backend, theme)
    {
        EXPECT_TRUE(renderer.init());
    }

    std::vector<LoggedDraw> draws_of(Figure& fig, const SeriesLooks* looks, PipelineType pipeline)
    {
        backend.draws.clear();
        fig.legend().visible = false;
        fig.compute_layout();
        renderer.render_figure_content(fig, looks);
        std::vector<LoggedDraw> out;
        for (const auto& d : backend.draws)
            if (d.pipeline == pipeline)
                out.push_back(d);
        return out;
    }
};

}   // namespace

TEST(PlotView, AnyThemeAndViewCanDriveTheRenderer)
{
    Figure fig({.width = 400, .height = 300});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(kX, kY);   // auto-coloured, from the palette
    auto& ink    = ax.line(kX, kY).color(colors::black);
    auto& hidden = ax.line(kX, kY);

    struct Looks : SeriesLooks
    {
        const Series* ink    = nullptr;
        const Series* hidden = nullptr;
        SeriesLook    look_of(const Series& s) const override
        {
            return {&s != hidden, s.color(), &s == ink ? 0.5f : 1.0f};
        }
    } looks;
    looks.ink    = &ink;
    looks.hidden = &hidden;

    PlainTheme theme;
    Frames     frames(theme);
    const auto d = frames.draws_of(fig, &looks, PipelineType::Line);
    ASSERT_EQ(d.size(), 2u);
    EXPECT_FLOAT_EQ(d[0].pc.color[0], 0.0f);
    EXPECT_FLOAT_EQ(d[0].pc.color[1], 1.0f);
    EXPECT_FLOAT_EQ(d[0].pc.color[2], 0.5f);
    // Black on a dark canvas is drawn in the theme's ink.
    EXPECT_FLOAT_EQ(d[1].pc.color[0], 0.9f);
    EXPECT_FLOAT_EQ(d[1].pc.color[3], 0.5f);

    // The theme's colour vision preview reaches the series.
    theme.cvd       = ui::CVDType::Achromatopsia;
    const auto grey = frames.draws_of(fig, &looks, PipelineType::Line);
    ASSERT_EQ(grey.size(), 2u);
    EXPECT_GT(grey[0].pc.color[0], 0.1f);
    EXPECT_NEAR(grey[0].pc.color[0], grey[0].pc.color[1], 1e-4f);
}

TEST(PlotView, ViewModelOverridesHideSeries)
{
    ui::ThemeManager theme;
    theme.ensure_initialized();
    Frames frames(theme);

    Figure          fig({.width = 400, .height = 300});
    auto&           a = fig.subplot(1, 1, 1).line(kX, kY);
    auto&           b = fig.subplot(1, 1, 1).line(kX, kY);
    FigureViewModel vm(FigureId{1}, &fig);
    vm.get_or_create_series_vm(&a).set_visible_override(false);
    b.visible(false);
    vm.get_or_create_series_vm(&b).set_visible_override(true);
    b.color(Color{0.25f, 0.5f, 0.75f});
    const auto d = frames.draws_of(fig, &vm, PipelineType::Line);
    ASSERT_EQ(d.size(), 1u);
    EXPECT_FLOAT_EQ(d[0].pc.color[0], 0.25f);

    Figure          fig3({.width = 400, .height = 300});
    auto&           ax3 = fig3.subplot3d(1, 1, 1);
    auto&           s3  = ax3.scatter3d(kX, kY, kX);
    auto&           t3  = ax3.scatter3d(kX, kY, kY);
    FigureViewModel vm3(FigureId{2}, &fig3);
    EXPECT_EQ(frames.draws_of(fig3, &vm3, PipelineType::Scatter3D).size(), 2u);
    vm3.get_or_create_series_vm(&s3).set_visible_override(false);
    EXPECT_EQ(frames.draws_of(fig3, &vm3, PipelineType::Scatter3D).size(), 1u);
    t3.visible(false);
    EXPECT_EQ(frames.draws_of(fig3, &vm3, PipelineType::Scatter3D).size(), 0u);
}

TEST(PlotView, ViewModelOverridesRecolourSeries)
{
    ui::ThemeManager theme;
    theme.ensure_initialized();
    Frames          frames(theme);
    Figure          fig({.width = 400, .height = 300});
    auto&           s = fig.subplot(1, 1, 1).line(kX, kY).color(Color{0.9f, 0.1f, 0.1f});
    FigureViewModel vm(FigureId{1}, &fig);
    auto&           svm = vm.get_or_create_series_vm(&s);
    svm.set_color_override(Color{0.25f, 0.5f, 0.75f});
    svm.set_opacity_override(0.5f);
    const auto d = frames.draws_of(fig, &vm, PipelineType::Line);
    ASSERT_EQ(d.size(), 1u);
    EXPECT_FLOAT_EQ(d[0].pc.color[0], 0.25f);
    EXPECT_FLOAT_EQ(d[0].pc.color[2], 0.75f);
    EXPECT_FLOAT_EQ(d[0].pc.color[3], 0.5f);
    // The series itself is unchanged.
    EXPECT_FLOAT_EQ(s.color().r, 0.9f);
}

// Drawing only reads the view: it leaves no view model of a series behind.
TEST(PlotView, DrawingCreatesNoViewModels)
{
    ui::ThemeManager theme;
    theme.ensure_initialized();
    Frames          frames(theme);
    Figure          fig({.width = 400, .height = 300});
    auto&           s = fig.subplot(1, 1, 1).line(kX, kY);
    FigureViewModel vm(FigureId{1}, &fig);
    EXPECT_EQ(frames.draws_of(fig, &vm, PipelineType::Line).size(), 1u);
    EXPECT_EQ(vm.find_series_vm(&s), nullptr);
}

#ifdef SPECTRA_USE_IMGUI
// The backend's window frees its UI bundle without knowing the type.
TEST(PlotView, WindowFreesItsUi)
{
    auto alive = std::make_shared<int>(0);
    auto ui    = [&]
    {
        auto bundle            = std::make_unique<WindowUIContext>();
        bundle->title_document = [alive] { return std::string(); };
        return bundle;
    };
    {
        WindowContext window;
        window.ui_ctx = ui();
        EXPECT_EQ(alive.use_count(), 2);
        window.ui_ctx = ui();   // replaced: the first one is freed
        EXPECT_EQ(alive.use_count(), 2);
        WindowContext moved = std::move(window);
        EXPECT_FALSE(window.ui_ctx);
        EXPECT_EQ(alive.use_count(), 2);
    }
    EXPECT_EQ(alive.use_count(), 1);
}
#endif
