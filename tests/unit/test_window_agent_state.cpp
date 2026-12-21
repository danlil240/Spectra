// State the multiproc window agent (spectra-window) takes from settings and
// from daemon diffs: saved theme / data palette and series colours (P0-10).

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <vector>

#include "daemon/figure_store.hpp"
#include "ipc/codec.hpp"
#include "ipc/message.hpp"
#include "model_edits.hpp"
#include "ui/settings/settings_store.hpp"
#include "ui/theme/theme.hpp"

using spectra::ui::ThemeManager;
using spectra::ui::settings::SettingsStore;

// ─── Saved settings on a fresh ThemeManager (as in spectra-window) ──────────

TEST(WindowAgentSettings, ApplyToFreshThemeManagerAppliesSavedTheme)
{
    for (const char* theme : {"light", "high_contrast", "dark"})
    {
        ThemeManager tm;   // no themes registered yet
        ThemeManager::set_current(&tm);

        SettingsStore store;
        store.data_mut().default_theme        = theme;
        store.data_mut().default_data_palette = "colorblind";
        store.apply_to(tm);

        EXPECT_EQ(tm.current_theme_name(), theme);
        EXPECT_EQ(tm.current_data_palette_name(), "colorblind");
        // The lazy first-use initialisation must not reset it to "night".
        EXPECT_EQ(ThemeManager::instance().current_theme_name(), theme);
        EXPECT_EQ(tm.current().name, theme);

        ThemeManager::set_current(nullptr);
    }
}

// ─── Explicit colour from Python reaches the window unchanged ───────────────

TEST(WindowAgentSeries, ExplicitColorReachesTheWindow)
{
    // python/spectra/_easy.py: color="blue" -> (0.2, 0.4, 1.0, 1.0)
    spectra::daemon::FigureStore model;
    auto                         fid = model.create_figure("f");
    model.add_axes(fid);
    uint32_t i0 = 0;
    uint32_t i1 = 0;
    model.add_series_with_diff(fid, "a", "line", 0, i0);
    model.add_series_with_diff(fid, "b", "line", 0, i1);

    ASSERT_TRUE(spectra::test::set_series_color(model, fid, i1, 0.2f, 0.4f, 1.0f, 1.0f));

    // The figure the window shows carries it as explicit; the other keeps its
    // palette slot.
    const auto* fig = model.live_figure(fid);
    ASSERT_NE(fig, nullptr);
    const auto& ser = fig->axes()[0]->series();
    ASSERT_EQ(ser.size(), 2u);
    EXPECT_FALSE(ser[i1]->has_auto_color());
    const auto c = ser[i1]->color();
    EXPECT_FLOAT_EQ(c.r, 0.2f);
    EXPECT_FLOAT_EQ(c.g, 0.4f);
    EXPECT_FLOAT_EQ(c.b, 1.0f);
    EXPECT_EQ(ser[i0]->auto_color_index(), 0);
}
