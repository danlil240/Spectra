// Window title and cascade placement rules.

#include <chrono>
#include <filesystem>
#include <gtest/gtest.h>
#include <span>
#include <spectra/app.hpp>
#include <utility>
#include <vector>

#include "platform/file_lock.hpp"
#include "ui/window/window_placement.hpp"

using namespace spectra;

TEST(WindowPlacement, TitleFromFigure)
{
    EXPECT_EQ(window_title_for_figure("Telemetry"), "Telemetry — Spectra");
    EXPECT_EQ(window_title_for_figure("Figure 2"), "Figure 2 — Spectra");
    EXPECT_EQ(window_title_for_figure(""), "Spectra");
}

TEST(WindowPlacement, CascadeOffsetsEachWindow)
{
    const ScreenWorkArea wa{0, 0, 1920, 1080};
    auto                 p0 = cascade_window_position(100, 80, 0, 800, 600, wa);
    auto                 p1 = cascade_window_position(100, 80, 1, 800, 600, wa);
    auto                 p2 = cascade_window_position(100, 80, 2, 800, 600, wa);
    EXPECT_EQ(p0, std::make_pair(100, 80));
    EXPECT_EQ(p1, std::make_pair(100 + WINDOW_CASCADE_STEP, 80 + WINDOW_CASCADE_STEP));
    EXPECT_EQ(p2, std::make_pair(100 + 2 * WINDOW_CASCADE_STEP, 80 + 2 * WINDOW_CASCADE_STEP));
}

TEST(WindowPlacement, CascadeWrapsToWorkArea)
{
    const ScreenWorkArea wa{0, 30, 1280, 800};   // e.g. a top panel
    const int            w = 800;
    const int            h = 600;
    for (int i = 0; i < 40; ++i)
    {
        auto [x, y] = cascade_window_position(0, 30, i, w, h, wa);
        EXPECT_GE(x, wa.x) << i;
        EXPECT_GE(y, wa.y) << i;
        EXPECT_LE(x + w, wa.x + wa.w) << i;
        EXPECT_LE(y + h, wa.y + wa.h) << i;
    }
    // (800 - 600) / 30 = 6 steps fit vertically -> 7 positions, then wrap.
    EXPECT_EQ(cascade_window_position(0, 30, 7, w, h, wa), std::make_pair(0, 30));
    EXPECT_EQ(cascade_window_position(0, 30, 8, w, h, wa),
              std::make_pair(WINDOW_CASCADE_STEP, 30 + WINDOW_CASCADE_STEP));
}

TEST(WindowPlacement, CascadeClampsOffscreenBaseAndOversizedWindow)
{
    const ScreenWorkArea wa{0, 0, 1024, 768};
    auto [x, y] = cascade_window_position(5000, -200, 0, 800, 600, wa);
    EXPECT_EQ(x, 1024 - 800);
    EXPECT_EQ(y, 0);
    // Window larger than the work area: pinned to its corner, never NaN-like.
    EXPECT_EQ(cascade_window_position(300, 300, 3, 2000, 2000, wa), std::make_pair(0, 0));
}

TEST(WindowPlacement, CascadeWithoutWorkAreaJustOffsets)
{
    EXPECT_EQ(cascade_window_position(10, 20, 3, 800, 600, ScreenWorkArea{}),
              std::make_pair(10 + 3 * WINDOW_CASCADE_STEP, 20 + 3 * WINDOW_CASCADE_STEP));
}

// ─── fit_window_to_work_area ────────────────────────────────────────────────

TEST(WindowFit, FitsUnchanged)
{
    const ScreenWorkArea wa{0, 0, 1920, 1050};
    EXPECT_EQ(fit_window_to_work_area(1500, 900, wa), std::make_pair(1500, 900));
}

TEST(WindowFit, ShrinksDefaultOnSmallLaptopKeepingAspect)
{
    // 1366x768 screen minus a 32 px panel.
    const ScreenWorkArea wa{0, 32, 1366, 736};
    const auto [w, h] = fit_window_to_work_area(1500, 900, wa);
    EXPECT_LE(w, static_cast<int>(1366 * WINDOW_MAX_WORK_AREA_FRACTION));
    EXPECT_LE(h, static_cast<int>(736 * WINDOW_MAX_WORK_AREA_FRACTION));
    EXPECT_NEAR(static_cast<double>(w) / h, 1500.0 / 900.0, 0.01);
    EXPECT_GE(h, 650);   // height is the limiting side: 0.9 * 736 = 662
}

TEST(WindowFit, ShrinksWidthLimitedWindow)
{
    const ScreenWorkArea wa{0, 0, 1400, 1000};
    const auto [w, h] = fit_window_to_work_area(1500, 900, wa);
    EXPECT_EQ(w, 1260);   // 0.9 * 1400
    EXPECT_EQ(h, 756);
}

TEST(WindowFit, UnknownWorkAreaOrBadSizeLeavesSizeAlone)
{
    EXPECT_EQ(fit_window_to_work_area(1500, 900, ScreenWorkArea{}), std::make_pair(1500, 900));
    EXPECT_EQ(fit_window_to_work_area(0, 900, ScreenWorkArea{0, 0, 800, 600}),
              std::make_pair(0, 900));
}

TEST(WindowFit, NeverBelowOnePixel)
{
    const auto [w, h] = fit_window_to_work_area(5000, 10, ScreenWorkArea{0, 0, 100, 100});
    EXPECT_GE(w, 1);
    EXPECT_GE(h, 1);
}

// QA M5: a first window the OS placed partly under the taskbar is pulled
// back into the work area, decorations included.
TEST(WindowPlacement, KeepWindowInWorkArea)
{
    const ScreenWorkArea wa{0, 0, 1366, 728};   // 768 px screen, 40 px taskbar
    // Fits already: unchanged.
    EXPECT_EQ(keep_window_in_work_area(100, 100, 800, 500, 8, 31, 8, 8, wa),
              (std::pair<int, int>{100, 100}));
    // Bottom under the taskbar: moved up so the bottom border ends at 728.
    EXPECT_EQ(keep_window_in_work_area(100, 300, 800, 500, 8, 31, 8, 8, wa),
              (std::pair<int, int>{100, 728 - 8 - 500}));
    // Off the left / top edge: the frame starts at the work-area corner.
    EXPECT_EQ(keep_window_in_work_area(-50, -10, 800, 500, 8, 31, 8, 8, wa),
              (std::pair<int, int>{8, 31}));
    // Taller than the work area: the title bar stays on screen.
    EXPECT_EQ(keep_window_in_work_area(100, 200, 800, 900, 8, 31, 8, 8, wa),
              (std::pair<int, int>{100, 31}));
    // Unknown work area: unchanged.
    EXPECT_EQ(keep_window_in_work_area(-50, 900, 800, 500, 8, 31, 8, 8, ScreenWorkArea{}),
              (std::pair<int, int>{-50, 900}));
}

// The clamp uses the monitor a window is on, not the primary one: a window
// the OS placed on a secondary display must stay there (PR #211 review).
TEST(WindowPlacement, WorkAreaWithMostOverlap)
{
    const ScreenWorkArea areas[] = {
        {0, 0, 1920, 1040},      // primary, taskbar at the bottom
        {1920, 0, 2560, 1400},   // secondary to the right
    };
    // Entirely on the secondary monitor.
    EXPECT_EQ(work_area_with_most_overlap(2100, 100, 1200, 800, areas), 1);
    // Straddling both: the larger share wins.
    EXPECT_EQ(work_area_with_most_overlap(1500, 100, 1200, 800, areas), 1);
    EXPECT_EQ(work_area_with_most_overlap(1000, 100, 1200, 800, areas), 0);
    // Off every monitor, or no monitors known.
    EXPECT_EQ(work_area_with_most_overlap(-5000, -5000, 100, 100, areas), -1);
    EXPECT_EQ(work_area_with_most_overlap(0, 0, 100, 100, std::span<const ScreenWorkArea>{}), -1);

    // The secondary monitor's work area keeps the window where it is.
    const ScreenWorkArea& wa = areas[work_area_with_most_overlap(2100, 100, 1200, 800, areas)];
    EXPECT_EQ(keep_window_in_work_area(2108, 131, 1184, 761, 8, 31, 8, 8, wa),
              (std::pair<int, int>{2108, 131}));
}

// The card on the cursor has the shape of the window it stands for.
TEST(WindowPlacement, TearOffCardHasTheShapeOfTheWindow)
{
    EXPECT_EQ(tear_off_card_size(1500, 900), std::make_pair(320, 192));
    EXPECT_EQ(tear_off_card_size(1200, 1200), std::make_pair(240, 240));
    // Never too small to see, nor larger than the window's card box.
    EXPECT_EQ(tear_off_card_size(3000, 300), std::make_pair(320, 120));
    EXPECT_EQ(tear_off_card_size(300, 3000), std::make_pair(160, 240));
    // Unknown size.
    EXPECT_EQ(tear_off_card_size(0, 0), std::make_pair(320, 200));
}

// ─── A window opens as it was left ──────────────────────────────────────────

namespace
{
constexpr DisplayArea TWO_DISPLAYS[] = {
    {{0, 0, 1920, 1040}, 1.0f},      // primary, taskbar at the bottom
    {{1920, 0, 2560, 1400}, 1.0f},   // to the right
};

WindowPlacement left_at(int x, int y, int w, int h, bool maximized = false)
{
    return {{x, y, w, h}, 1.0f, true, maximized};
}
}   // namespace

TEST(WindowAsLeft, OpensAtItsPlaceOnItsDisplay)
{
    for (const WindowPlacement& was : {left_at(100, 80, 1200, 800),
                                       left_at(2100, 100, 2300, 1290),   // larger than the primary
                                       left_at(0, 0, 1920, 1040),        // fills it, no title bar
                                       left_at(300, 200, 900, 600, true)})
        EXPECT_EQ(place_window_again(was, TWO_DISPLAYS), was) << was.rect.x << " " << was.rect.w;
}

TEST(WindowAsLeft, WithoutItsDisplayTheWindowSystemPlacesIt)
{
    const std::span<const DisplayArea> only(TWO_DISPLAYS, 1);
    const WindowPlacement now = place_window_again(left_at(2100, 100, 2300, 1290, true), only);
    EXPECT_FALSE(now.positioned);
    EXPECT_TRUE(now.maximized);
    EXPECT_EQ(now.rect.w, 1920);
    EXPECT_EQ(now.rect.h, 1040 - WINDOW_TITLE_ROOM);
    // No display is known at all (a server without one).
    EXPECT_EQ(place_window_again(left_at(5, 6, 700, 500), {}).rect, (WindowRect{5, 6, 700, 500}));
    EXPECT_FALSE(place_window_again(left_at(5, 6, 700, 500), {}).positioned);
}

TEST(WindowAsLeft, OnASmallerDisplayItIsAllOnTheScreen)
{
    const DisplayArea     small[] = {{{0, 25, 1366, 743}, 1.0f}};
    const WindowPlacement now     = place_window_again(left_at(900, 500, 1500, 900), small);
    EXPECT_TRUE(now.positioned);
    EXPECT_EQ(now.rect, (WindowRect{0, 25 + WINDOW_TITLE_ROOM, 1366, 743 - WINDOW_TITLE_ROOM}));
    // Half of it was dragged off the screen.
    EXPECT_EQ(place_window_again(left_at(1000, 300, 800, 400), small).rect,
              (WindowRect{566, 300, 800, 400}));
}

TEST(WindowAsLeft, OnWaylandOnlyItsSizeIsKnown)
{
    WindowPlacement was = left_at(0, 0, 2300, 1300);
    was.positioned      = false;
    const auto now      = place_window_again(was, TWO_DISPLAYS);
    EXPECT_FALSE(now.positioned);
    EXPECT_EQ(now.rect, (WindowRect{0, 0, 2300, 1300}));   // it fits the larger one
}

TEST(WindowAsLeft, TheSizeFollowsTheScaleOfTheDisplay)
{
    const DisplayArea     scaled[] = {{{0, 0, 3840, 2080}, 1.5f}};
    const WindowPlacement now      = place_window_again(left_at(100, 80, 1200, 800), scaled);
    EXPECT_EQ(now.rect, (WindowRect{100, 80, 1800, 1200}));
    EXPECT_FLOAT_EQ(now.scale, 1.5f);
}

// Two Spectra programs run: the second one must be seen, wherever the first is.
TEST(WindowAsLeft, ASecondProgramOpensBesideTheFirst)
{
    const ScreenWorkArea& a = TWO_DISPLAYS[0].work;
    for (const WindowPlacement& was : {left_at(100, 80, 1200, 800),
                                       left_at(0, 0, 1920, 1040),
                                       left_at(960, 0, 960, 1040),
                                       left_at(1100, 520, 820, 520),
                                       left_at(0, 0, 1920, 1040, true)})
    {
        std::vector<WindowRect> taken{was.rect};
        for (int others = 1; others <= 3; ++others)
        {
            const WindowPlacement now = place_window_again(was, TWO_DISPLAYS, others);
            EXPECT_FALSE(now.maximized);   // or it hides the first one
            for (const WindowRect& t : taken)
                EXPECT_TRUE(t.x != now.rect.x && t.y != now.rect.y)
                    << now.rect.x << "," << now.rect.y << " others " << others;
            EXPECT_GE(now.rect.x, a.x);
            EXPECT_GE(now.rect.y, a.y);
            EXPECT_LE(now.rect.x + now.rect.w, a.x + a.w);
            EXPECT_LE(now.rect.y + now.rect.h, a.y + a.h);
            taken.push_back(now.rect);
        }
    }
}

TEST(NormalWindowRect, IsThePlaceBeforeMaximising)
{
    using namespace std::chrono_literals;
    const WindowRect                          normal{100, 80, 1200, 800};
    const WindowRect                          full{0, 0, 1920, 1040};
    const NormalWindowRect::Clock::time_point t{};

    // The size first, "maximised" a moment later.
    NormalWindowRect r;
    r.seen(normal, false, t);
    r.seen(full, false, t + 5s);
    r.seen(full, true, t + 5s + 20ms);
    EXPECT_EQ(r.get(t + 60s), normal);

    // The other way round, and back: "not maximised" with the old size first.
    r.seen(full, false, t + 61s);
    r.seen(normal, false, t + 61s + 20ms);
    r.seen(normal, true, t + 70s);
    r.seen(full, true, t + 70s + 20ms);
    EXPECT_EQ(r.get(t + 80s), normal);

    // It opened maximised.
    NormalWindowRect opened;
    opened.set(normal);
    opened.seen(full, true, t);
    EXPECT_EQ(opened.get(t + 10s), normal);
    EXPECT_FALSE(NormalWindowRect().get(t));
}

TEST(FileLock, IsForOneAtATime)
{
    const auto path = std::filesystem::temp_directory_path() / "spectra_test_window.lock";
    std::filesystem::remove(path);
    {
        auto first = platform::FileLock::take(path);
        ASSERT_TRUE(first);
        EXPECT_FALSE(platform::FileLock::take(path));
        const platform::FileLock moved = std::move(*first);
        first.reset();
        EXPECT_FALSE(platform::FileLock::take(path));
    }
    EXPECT_TRUE(platform::FileLock::take(path));
    EXPECT_FALSE(
        platform::FileLock::take(path.parent_path() / "spectra no such folder" / "x.lock"));
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// Programs made with the library do not open as the Spectra app was left.
TEST(WindowAsLeft, IsForTheSpectraAppOnly)
{
    EXPECT_FALSE(AppConfig{}.remember_window);
}

TEST(WindowPlacement, ADisplayOfAFractionalRateIsNotRoundedDown)
{
    EXPECT_EQ(whole_refresh_rate(119), 120.0f);   // 119.88 Hz
    EXPECT_EQ(whole_refresh_rate(59), 60.0f);
    EXPECT_EQ(whole_refresh_rate(143), 144.0f);
    EXPECT_EQ(whole_refresh_rate(174), 175.0f);
    EXPECT_EQ(whole_refresh_rate(60), 60.0f);
    EXPECT_EQ(whole_refresh_rate(144), 144.0f);
    EXPECT_EQ(whole_refresh_rate(170), 170.0f);
}
