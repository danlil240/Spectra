#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

#include "ui/accessibility/sonification.hpp"
#include "ui/data/html_table_export.hpp"

using namespace spectra;

// ─── HTML Table Export ───────────────────────────────────────────────────────

class HtmlTableTest : public ::testing::Test
{
   protected:
    Figure fig_{FigureConfig{800, 600}};
};

TEST_F(HtmlTableTest, EmptyFigureProducesHtml)
{
    std::string html = figure_to_html_table(fig_);
    EXPECT_FALSE(html.empty());
    EXPECT_NE(html.find("<!DOCTYPE html>"), std::string::npos);
    EXPECT_NE(html.find("</html>"), std::string::npos);
}

TEST_F(HtmlTableTest, ContainsAxesTitleAndLabels)
{
    auto& ax = fig_.subplot(1, 1, 1);
    ax.title("Temperature vs Time");
    ax.xlabel("Time (s)");
    ax.ylabel("Temp (°C)");

    float x[] = {1.0f, 2.0f, 3.0f};
    float y[] = {20.0f, 22.0f, 25.0f};
    ax.line(x, y).label("sensor1");

    std::string html = figure_to_html_table(fig_);

    EXPECT_NE(html.find("Temperature vs Time"), std::string::npos);
    EXPECT_NE(html.find("Time (s)"), std::string::npos);
    EXPECT_NE(html.find("Temp"), std::string::npos);   // °C may be entity-encoded
    EXPECT_NE(html.find("sensor1"), std::string::npos);
}

TEST_F(HtmlTableTest, ALongStreamKeepsItsTimes)
{
    auto& line = fig_.subplot(1, 1, 1).line();
    line.append(1.7e9, 0.1);
    line.append(1.7e9 + 86400.25, 0.3);
    line.append(1.7e9 + 86400.251, 0.7);
    const std::string html = figure_to_html_table(fig_);
    EXPECT_NE(html.find("<td>1700086400.251</td><td>0.7</td>"), std::string::npos) << html;
}

TEST_F(HtmlTableTest, SeriesOnTheRightAxisHaveATable)
{
    auto& ax = fig_.subplot(1, 1, 1);
    ax.ylabel("speed");
    ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{3.0f, 4.0f}).label("left");
    Axes& right = ax.twinx();
    right.ylabel("height");
    right.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{50.0f, 60.0f}).label("up");
    const std::string html = figure_to_html_table(fig_);
    EXPECT_NE(html.find("<caption>up</caption>"), std::string::npos) << html;
    EXPECT_NE(html.find("<th scope=\"col\">height</th>"), std::string::npos) << html;
    EXPECT_NE(html.find("<td>1</td><td>60</td>"), std::string::npos) << html;
}

TEST_F(HtmlTableTest, EveryKindOfSeriesHasATableOrASentence)
{
    using V  = std::vector<float>;
    auto& ax = fig_.subplot(1, 1, 1);
    ax.xlabel("time");
    ax.ylabel("v");
    ax.bar(V{1.0f, 2.0f}, V{5.0f, 7.5f}).categories({"first <", "second"}).label("bars");
    ax.histogram(V{0.0f, 1.0f, 1.0f, 2.0f}, 2).label("hist");
    ax.box_plot().add_box(3.0f, 2.0f, 1.0f, 4.0f, 0.5f, 6.0f, V{9.0f, 10.0f}).label("box");
    ax.violin().add_violin(4.0f, V{1.0f, 2.0f, 3.0f}).label("violin");
    ax.stem(V{1.0f}, V{8.25f}).label("stem");
    ax.band(V{1.0f, 2.0f}, V{-1.5f, -2.5f}, V{1.5f, 2.5f}).label("band");
    ax.imshow(V{1.0f, 2.0f, 3.0f, 42.5f}, 2, 2).label("image");
    ax.contour(V{0.0f, 1.0f, 2.0f, 33.5f}, 2, 2).label("contour");
    ax.shapes().rect(0.0f, 0.0f, 1.0f, 1.0f).label("box shape");

    std::vector<std::string> left_out;
    const std::string        html = figure_to_html_table(fig_, &left_out);
    const auto has = [&html](const char* text) { return html.find(text) != std::string::npos; };
    EXPECT_TRUE(has("<td>first &lt;</td><td>5</td>")) << html;
    EXPECT_TRUE(has("time (from)</th><th scope=\"col\">time (to)</th><th scope=\"col\">Count"));
    EXPECT_TRUE(has("<td>0</td><td>1</td><td>1</td>"));   // the first bin
    EXPECT_TRUE(
        has("<td>3</td><td>0.5</td><td>1</td><td>2</td><td>4</td><td>6</td><td>9, 10</td>"));
    EXPECT_TRUE(has("<caption>violin</caption>"));
    EXPECT_TRUE(has("<td>4</td><td>3</td>"));   // three samples
    EXPECT_TRUE(has("<td>8.25</td>"));
    EXPECT_TRUE(has("<td>2</td><td>-2.5</td><td>2.5</td>"));
    EXPECT_TRUE(has("<td>42.5</td>"));
    EXPECT_TRUE(has("<td>33.5</td>"));
    EXPECT_TRUE(has("<p>box shape (shapes) has no table.</p>"));
    EXPECT_EQ(left_out, std::vector<std::string>{"box shape"});
}

TEST_F(HtmlTableTest, TimesOnADateAxisAreDates)
{
    auto& ax = fig_.subplot(1, 1, 1);
    ax.xaxis_datetime(true);
    auto& line = ax.line();
    line.append(1798106400.0, 1.0);
    line.append(1798106400.25, 2.0);
    const std::string html = figure_to_html_table(fig_);
    EXPECT_NE(html.find("<td>2026-12-24 10:00:00.00</td><td>1</td>"), std::string::npos) << html;
    EXPECT_NE(html.find("<td>2026-12-24 10:00:00.25</td><td>2</td>"), std::string::npos) << html;
}

TEST_F(HtmlTableTest, SurfacesHaveATable)
{
    using V  = std::vector<float>;
    auto& ax = fig_.subplot3d(1, 1, 1);
    ax.zlabel("height");
    ax.surface(V{0.0f, 1.0f}, V{5.0f, 6.0f}, V{1.0f, 2.0f, 3.0f, 4.5f}).label("s");
    const std::string html = figure_to_html_table(fig_);
    EXPECT_NE(html.find("<td>3</td><td>1</td><td>6</td><td>4.5</td>"), std::string::npos) << html;
    EXPECT_NE(html.find("<th scope=\"col\">height</th>"), std::string::npos) << html;
}

TEST_F(HtmlTableTest, DataValuesAppearsInRows)
{
    auto& ax  = fig_.subplot(1, 1, 1);
    float x[] = {1.0f, 2.0f, 3.0f};
    float y[] = {10.0f, 20.0f, 30.0f};
    ax.line(x, y).label("series");

    std::string html = figure_to_html_table(fig_);

    EXPECT_NE(html.find("<table>"), std::string::npos);
    EXPECT_NE(html.find("<tbody>"), std::string::npos);
    EXPECT_NE(html.find("1"), std::string::npos);
    EXPECT_NE(html.find("10"), std::string::npos);
}

TEST_F(HtmlTableTest, HtmlSpecialCharsEscaped)
{
    auto& ax = fig_.subplot(1, 1, 1);
    ax.title("Signal <A> & B");

    std::string html = figure_to_html_table(fig_);

    // Title must be escaped, raw < must not appear inside the h2 text
    EXPECT_NE(html.find("Signal &lt;A&gt; &amp; B"), std::string::npos);
}

TEST_F(HtmlTableTest, WriteToFileSucceeds)
{
    auto& ax  = fig_.subplot(1, 1, 1);
    float x[] = {0.0f, 1.0f};
    float y[] = {0.0f, 1.0f};
    ax.line(x, y);

    const std::string path =
        (std::filesystem::temp_directory_path() / "test_spectra_table.html").string();
    EXPECT_TRUE(figure_to_html_table_file(fig_, path));
    EXPECT_TRUE(std::filesystem::exists(path));
    std::filesystem::remove(path);
}

TEST_F(HtmlTableTest, SectionAriaLabelPresent)
{
    fig_.subplot(1, 1, 1);
    std::string html = figure_to_html_table(fig_);
    EXPECT_NE(html.find("aria-label"), std::string::npos);
}

TEST_F(HtmlTableTest, TheadWithScopePresent)
{
    auto& ax  = fig_.subplot(1, 1, 1);
    float x[] = {1.0f};
    float y[] = {2.0f};
    ax.line(x, y).label("s");

    std::string html = figure_to_html_table(fig_);
    EXPECT_NE(html.find("<thead>"), std::string::npos);
    EXPECT_NE(html.find("scope=\"col\""), std::string::npos);
}

// The HTML table writes each value as loaded: the series' x/y offsets added
// back (GPS latitude, timestamps) and every digit of a plain float kept.  It
// wrote only the stored float with 6 significant digits, so latitude
// 47.3977419 came out as 0 and 1e-07 and 102.9989 as 102.999.
TEST_F(HtmlTableTest, ValuesAreWrittenAsLoaded)
{
    auto& ax  = fig_.subplot(1, 1, 1);
    float x[] = {0.0f, 1.0f};
    float y[] = {0.0f, 1.0e-7f};
    ax.line(x, y).label("lat").x_offset(1.7e9).y_offset(47.3977419);
    float x2[] = {100000.0f, 2.0f};
    float y2[] = {102.9989f, 16777216.0f};
    ax.line(x2, y2).label("plain");

    const std::string html = figure_to_html_table(fig_);
    EXPECT_NE(html.find("<td>1700000000</td><td>47.3977419</td>"), std::string::npos) << html;
    EXPECT_NE(html.find("<td>47.397742"), std::string::npos);
    EXPECT_NE(html.find("<td>102.9989</td>"), std::string::npos) << html;
    EXPECT_NE(html.find("<td>100000</td>"), std::string::npos);
    EXPECT_NE(html.find("<td>16777216</td>"), std::string::npos);
}

TEST_F(HtmlTableTest, MultipleAxesMultipleSections)
{
    auto& ax1 = fig_.subplot(1, 2, 1);
    auto& ax2 = fig_.subplot(1, 2, 2);
    float x[] = {1.0f};
    float y[] = {2.0f};
    ax1.line(x, y).label("a");
    ax2.line(x, y).label("b");

    std::string html = figure_to_html_table(fig_);
    EXPECT_NE(html.find("aria-label=\"Axes 1\""), std::string::npos);
    EXPECT_NE(html.find("aria-label=\"Axes 2\""), std::string::npos);
}

// ─── Sonification ────────────────────────────────────────────────────────────

class SonificationTest : public ::testing::Test
{
   protected:
    Figure fig_{FigureConfig{800, 600}};
};

TEST_F(SonificationTest, EmptyAxesReturnsEmpty)
{
    auto& ax  = fig_.subplot(1, 1, 1);
    auto  pcm = sonify_axes(static_cast<const Axes&>(ax));
    EXPECT_TRUE(pcm.empty());
}

TEST_F(SonificationTest, LineSeriesProducesSamples)
{
    auto& ax  = fig_.subplot(1, 1, 1);
    float x[] = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
    float y[] = {0.0f, 1.0f, 2.0f, 1.0f, 0.0f};
    ax.line(x, y).label("wave");

    SonificationParams params;
    params.duration_sec = 0.1f;   // short for test speed

    auto pcm = sonify_axes(static_cast<const Axes&>(ax), params);
    EXPECT_FALSE(pcm.empty());

    uint32_t expected_samples =
        static_cast<uint32_t>(params.duration_sec * static_cast<float>(params.sample_rate));
    EXPECT_EQ(pcm.size(), static_cast<size_t>(expected_samples));
}

TEST_F(SonificationTest, SamplesWithinRange)
{
    auto& ax  = fig_.subplot(1, 1, 1);
    float x[] = {0.0f, 1.0f, 2.0f};
    float y[] = {-1.0f, 0.0f, 1.0f};
    ax.line(x, y);

    SonificationParams params;
    params.duration_sec = 0.05f;
    params.amplitude    = 0.5f;

    auto pcm = sonify_axes(static_cast<const Axes&>(ax), params);
    ASSERT_FALSE(pcm.empty());

    for (auto s : pcm)
    {
        EXPECT_LE(s, static_cast<int16_t>(32767));
        EXPECT_GE(s, static_cast<int16_t>(-32768));
    }
}

// The pitch heard in the part [from, to] of the sound (0..1), from the upward
// zero crossings.
static double pitch_of(const std::vector<int16_t>& pcm, double from, double to)
{
    const auto a     = static_cast<size_t>(from * static_cast<double>(pcm.size()));
    const auto b     = static_cast<size_t>(to * static_cast<double>(pcm.size()));
    size_t     first = 0, last = 0, count = 0;
    for (size_t i = a + 1; i < b; ++i)
    {
        if (pcm[i - 1] < 0 && pcm[i] >= 0)
        {
            first = count == 0 ? i : first;
            last  = i;
            ++count;
        }
    }
    return count < 2 ? 0.0
                     : 44100.0 * static_cast<double>(count - 1) / static_cast<double>(last - first);
}

static bool silent(const std::vector<int16_t>& pcm, double from, double to)
{
    const auto a = static_cast<size_t>(from * static_cast<double>(pcm.size()));
    const auto b = static_cast<size_t>(to * static_cast<double>(pcm.size()));
    return std::all_of(pcm.begin() + static_cast<std::ptrdiff_t>(a),
                       pcm.begin() + static_cast<std::ptrdiff_t>(b),
                       [](int16_t v) { return v == 0; });
}

TEST_F(SonificationTest, PlaysTheGivenSeries)
{
    auto&               ax = fig_.subplot(1, 1, 1);
    std::vector<double> x, falls, rises;
    for (int i = 0; i <= 100; ++i)
    {
        x.push_back(i);
        falls.push_back(100 - i);
        rises.push_back(i * 0.5);
    }
    ax.line(x, falls);
    auto& second = ax.line(x, rises);
    auto& right  = ax.twinx().line(x, rises);
    for (const auto& pcm : {sonify_axes(ax, {}, &second), sonify_axes(*ax.twin(), {}, &right)})
    {
        ASSERT_FALSE(pcm.empty());
        EXPECT_NEAR(pitch_of(pcm, 0.0, 0.1), 253.0, 8.0);
        EXPECT_NEAR(pitch_of(pcm, 0.9, 1.0), 847.0, 8.0);
    }
    EXPECT_NEAR(pitch_of(sonify_axes(ax), 0.0, 0.1), 847.0, 8.0) << "the first series";
}

TEST_F(SonificationTest, TimeFollowsXAndGapsAreSilent)
{
    auto&        ax  = fig_.subplot(1, 1, 1);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    // Low until x = 5, a gap until 6, then high; most of the points are early.
    std::vector<double> x, y;
    for (int i = 0; i <= 500; ++i)
    {
        x.push_back(i * 0.01);
        y.push_back(0.0);
    }
    x.insert(x.end(), {5.5, 6.0, 10.0});
    y.insert(y.end(), {nan, 1.0, 1.0});
    ax.line(x, y);
    const auto pcm = sonify_axes(ax);
    ASSERT_FALSE(pcm.empty());
    EXPECT_NEAR(pitch_of(pcm, 0.05, 0.45), 220.0, 3.0);
    EXPECT_TRUE(silent(pcm, 0.52, 0.59));
    EXPECT_NEAR(pitch_of(pcm, 0.62, 0.95), 880.0, 5.0);
}

TEST_F(SonificationTest, AShortSpikeIsHeard)
{
    auto&               ax = fig_.subplot(1, 1, 1);
    std::vector<double> x(1'000'000), y(1'000'000, 0.0);
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = static_cast<double>(i);
    y[500'003] = 1.0;
    ax.line(x, y);
    const auto pcm = sonify_axes(ax);
    ASSERT_FALSE(pcm.empty());
    EXPECT_NEAR(pitch_of(pcm, 0.1, 0.4), 220.0, 3.0);
    // Half of its step of 20 ms, which is 1/150 of the sound.
    double high = 0.0;
    for (double at = 0.49; at < 0.51; at += 0.0005)
        high = std::max(high, pitch_of(pcm, at, at + 0.0025));
    EXPECT_GT(high, 800.0);
}

TEST_F(SonificationTest, AXYCurvePlaysInItsOwnOrder)
{
    auto&               ax = fig_.subplot(1, 1, 1);
    std::vector<double> x, y;
    for (int i = 0; i <= 100; ++i)
    {
        x.push_back(i <= 50 ? i : 100 - i);
        y.push_back(i);
    }
    ax.line(x, y);
    const auto pcm = sonify_axes(ax);
    EXPECT_NEAR(pitch_of(pcm, 0.45, 0.55), 550.0, 8.0);
    EXPECT_NEAR(pitch_of(pcm, 0.9, 1.0), 847.0, 8.0);
}

TEST_F(SonificationTest, WriteWavCreatesFile)
{
    std::vector<int16_t> pcm(1000, 0);
    const std::string    path =
        (std::filesystem::temp_directory_path() / "test_spectra_sonify.wav").string();
    EXPECT_TRUE(write_wav(path, pcm, 44100u));
    EXPECT_TRUE(std::filesystem::exists(path));
    std::filesystem::remove(path);
}

TEST_F(SonificationTest, WriteWavEmptyReturnsFalse)
{
    std::vector<int16_t> empty;
    EXPECT_FALSE(write_wav("/tmp/should_not_exist.wav", empty, 44100u));
}

TEST_F(SonificationTest, SonifyToWavEndToEnd)
{
    auto& ax  = fig_.subplot(1, 1, 1);
    float x[] = {0.0f, 1.0f, 2.0f, 3.0f};
    float y[] = {0.0f, 1.0f, 0.5f, -0.5f};
    ax.line(x, y);

    SonificationParams params;
    params.duration_sec = 0.05f;

    const std::string path =
        (std::filesystem::temp_directory_path() / "test_spectra_wav_e2e.wav").string();
    EXPECT_TRUE(sonify_axes_to_wav(static_cast<const Axes&>(ax), path, params));
    EXPECT_GT(std::filesystem::file_size(path), 44u);   // at least WAV header
    std::filesystem::remove(path);
}

TEST_F(SonificationTest, WavFileHasCorrectHeader)
{
    std::vector<int16_t> pcm(44100, 0);   // 1 second at 44100 Hz
    const std::string    path =
        (std::filesystem::temp_directory_path() / "test_spectra_wav_hdr.wav").string();
    ASSERT_TRUE(write_wav(path, pcm, 44100u));

    std::ifstream f(path, std::ios::binary);
    ASSERT_TRUE(f.is_open());

    char riff[4];
    f.read(riff, 4);
    EXPECT_EQ(std::string(riff, 4), "RIFF");

    f.seekg(8);
    char wave[4];
    f.read(wave, 4);
    EXPECT_EQ(std::string(wave, 4), "WAVE");

    f.close();
    std::filesystem::remove(path);
}

// ─── Keyboard pan/zoom commands ─────────────────────────────────────────────
// These are smoke-tested via the shortcut_manager binding count.
// Full command execution tests live in test_shortcut_manager.cpp.

#include "ui/commands/shortcut_manager.hpp"

TEST(KeyboardNavShortcuts, ArrowKeysPanBound)
{
    using namespace spectra;
    ShortcutManager sm;
    sm.register_defaults();

    // Arrow keys must map to pan commands
    EXPECT_EQ(sm.command_for_shortcut(Shortcut::from_string("Left")), "view.pan_left");
    EXPECT_EQ(sm.command_for_shortcut(Shortcut::from_string("Right")), "view.pan_right");
    EXPECT_EQ(sm.command_for_shortcut(Shortcut::from_string("Up")), "view.pan_up");
    EXPECT_EQ(sm.command_for_shortcut(Shortcut::from_string("Down")), "view.pan_down");
}

TEST(KeyboardNavShortcuts, PlusMinusZoomBound)
{
    using namespace spectra;
    ShortcutManager sm;
    sm.register_defaults();

    EXPECT_EQ(sm.command_for_shortcut(Shortcut::from_string("=")), "view.zoom_in");
    EXPECT_EQ(sm.command_for_shortcut(Shortcut::from_string("-")), "view.zoom_out");
}
