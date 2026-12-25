// test_plugin_guard.cpp — Unit tests for plugin crash isolation.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#include "adapters/data_source_registry.hpp"
#include "core/plugin_guard.hpp"
#include "math/data_transform.hpp"
#include "ui/commands/series_transform.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/overlay/overlay_registry.hpp"
#include "ui/workspace/plugin_api.hpp"

using namespace spectra;

// UBSan intercepts null-pointer dereferences before our signal handler can act,
// so crash-recovery tests must be skipped under UBSan.
static bool running_under_ubsan()
{
    // Compile-time detection (Clang / GCC 14+)
#if defined(__has_feature)
    #if __has_feature(undefined_behavior_sanitizer)
    return true;
    #endif
#endif
#if defined(__SANITIZE_UNDEFINED__)
    return true;
#endif
    // Runtime fallback: CI sets UBSAN_OPTIONS when running UBSan
    return std::getenv("UBSAN_OPTIONS") != nullptr;
}

// ─── Basic guard tests ──────────────────────────────────────────────────────

TEST(PluginGuard, SuccessfulCallback)
{
    int  value  = 0;
    auto result = plugin_guard_invoke("test", [&]() { value = 42; });
    EXPECT_EQ(result, PluginCallResult::Success);
    EXPECT_EQ(value, 42);
}

TEST(PluginGuard, CatchStdException)
{
    auto result =
        plugin_guard_invoke("throw_test", [&]() { throw std::runtime_error("test error"); });
    EXPECT_EQ(result, PluginCallResult::Exception);
}

TEST(PluginGuard, CatchUnknownException)
{
    auto result = plugin_guard_invoke("throw_int", [&]() { throw 42; });
    EXPECT_EQ(result, PluginCallResult::Exception);
}

TEST(PluginGuard, NullContextName)
{
    auto result = plugin_guard_invoke(nullptr, [&]() {});
    EXPECT_EQ(result, PluginCallResult::Success);
}

#ifndef _WIN32
TEST(PluginGuard, CatchSegfault)
{
    if (running_under_ubsan())
        GTEST_SKIP() << "Skipped under UBSan (intentional null deref)";

    auto result = plugin_guard_invoke("segfault_test",
                                      [&]()
                                      {
                                          volatile int* p = nullptr;
                                          *p              = 42;   // SIGSEGV
                                      });
    EXPECT_EQ(result, PluginCallResult::Signal);
}
#endif

TEST(PluginGuard, MultipleSuccessfulCalls)
{
    int count = 0;
    for (int i = 0; i < 10; i++)
    {
        auto result = plugin_guard_invoke("loop_test", [&]() { count++; });
        EXPECT_EQ(result, PluginCallResult::Success);
    }
    EXPECT_EQ(count, 10);
}

TEST(PluginGuard, RecoveryAfterException)
{
    // First call: exception
    auto r1 = plugin_guard_invoke("fail", [&]() { throw std::runtime_error("boom"); });
    EXPECT_EQ(r1, PluginCallResult::Exception);

    // Second call: should succeed (guard resets properly)
    int  value = 0;
    auto r2    = plugin_guard_invoke("ok", [&]() { value = 99; });
    EXPECT_EQ(r2, PluginCallResult::Success);
    EXPECT_EQ(value, 99);
}

#ifndef _WIN32
TEST(PluginGuard, RecoveryAfterSignal)
{
    if (running_under_ubsan())
        GTEST_SKIP() << "Skipped under UBSan (intentional null deref)";

    // First call: segfault
    auto r1 = plugin_guard_invoke("crash",
                                  [&]()
                                  {
                                      volatile int* p = nullptr;
                                      *p              = 1;
                                  });
    EXPECT_EQ(r1, PluginCallResult::Signal);

    // Second call: should succeed
    int  value = 0;
    auto r2    = plugin_guard_invoke("ok", [&]() { value = 77; });
    EXPECT_EQ(r2, PluginCallResult::Success);
    EXPECT_EQ(value, 77);
}
#endif

// ─── Overlay registry integration tests ──────────────────────────────────────

TEST(PluginGuard, OverlayFaultSkipsFutureInvocations)
{
    OverlayRegistry reg;

    int good_count = 0;

    reg.register_overlay("good_overlay", [&](const OverlayDrawContext&) { good_count++; });
    reg.register_overlay("bad_overlay",
                         [&](const OverlayDrawContext&)
                         { throw std::runtime_error("plugin bug"); });

    OverlayDrawContext ctx{};
    ctx.viewport_w = 800;
    ctx.viewport_h = 600;

    // First call: bad overlay faults, good overlay runs
    reg.draw_all(ctx);
    EXPECT_EQ(good_count, 1);

    // Second call: bad overlay is skipped (faulted), good overlay runs
    reg.draw_all(ctx);
    EXPECT_EQ(good_count, 2);

    // Third call: same — faulted overlay stays disabled
    reg.draw_all(ctx);
    EXPECT_EQ(good_count, 3);
}

TEST(PluginGuard, OverlayAllFaultedStaysStable)
{
    OverlayRegistry reg;

    reg.register_overlay("bad1",
                         [&](const OverlayDrawContext&) { throw std::runtime_error("fault1"); });
    reg.register_overlay("bad2",
                         [&](const OverlayDrawContext&) { throw std::runtime_error("fault2"); });

    OverlayDrawContext ctx{};

    // Both fault on first call
    reg.draw_all(ctx);

    // Subsequent calls are no-ops (all faulted) — no crash
    reg.draw_all(ctx);
    reg.draw_all(ctx);

    // Count should still be 2 (entries exist but are faulted)
    EXPECT_EQ(reg.count(), 2u);
}

// ─── The callbacks a C plugin registers ─────────────────────────────────────

namespace
{
float throwing_scalar(float value, void*)
{
    if (value > 1.5f)
        throw std::runtime_error("bad value");
    return value * 10.0f;
}

void throwing_xy(const float*, const float*, size_t, float*, float*, size_t*, void*)
{
    throw std::runtime_error("no xy today");
}

void too_many_xy(const float*, const float*, size_t count, float*, float*, size_t* out, void*)
{
    *out = count + 1000000;
}

void throwing_step(void*)
{
    throw std::runtime_error("cannot undo");
}

void count_step(void* counter)
{
    ++*static_cast<int*>(counter);
}

bool lists(const TransformRegistry& reg, const std::string& name)
{
    const auto names = reg.available_transforms();
    return std::find(names.begin(), names.end(), name) != names.end();
}
}   // namespace

TEST(PluginCallbackGuard, AFailedTransformLeavesTheDataAndIsSwitchedOff)
{
    TransformRegistry reg;
    ASSERT_EQ(spectra_register_transform(&reg, "Scalar", throwing_scalar, nullptr, ""), 0);
    ASSERT_EQ(spectra_register_xy_transform(&reg, "XY", throwing_xy, nullptr, ""), 0);
    ASSERT_EQ(spectra_register_xy_transform(&reg, "Many", too_many_xy, nullptr, ""), 0);
    take_plugin_faults();

    const std::vector<double> x = {0.0, 1.0, 2.0};
    const std::vector<double> y = {1.0, 2.0, 3.0};
    for (const char* name : {"Scalar", "XY", "Many"})
    {
        SCOPED_TRACE(name);
        DataTransform t;
        ASSERT_TRUE(reg.get_transform(name, t));
        std::vector<double> rx;
        std::vector<double> ry;
        t.apply_y(x, y, rx, ry);
        EXPECT_EQ(rx, x);
        EXPECT_EQ(ry, y);
        EXPECT_FALSE(t.is_available());
        EXPECT_FALSE(lists(reg, name));
        EXPECT_FALSE(reg.get_transform(name, t));
    }
    const auto faults = take_plugin_faults();
    ASSERT_EQ(faults.size(), 3u);
    EXPECT_EQ(faults[0].name, "Scalar");
    EXPECT_EQ(faults[0].reason, "bad value");
    EXPECT_EQ(faults[2].name, "Many");
    EXPECT_TRUE(take_plugin_faults().empty());
}

TEST(PluginCallbackGuard, AFailedTransformChangesNoSeries)
{
    auto& reg = TransformRegistry::instance();
    ASSERT_EQ(spectra_register_transform(&reg, "GuardScalar", throwing_scalar, nullptr, ""), 0);
    Figure                   fig;
    Axes&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    const std::vector<float> y  = {1.0f, 2.0f, 3.0f};
    LineSeries&              s  = ax.line(x, y);
    SeriesTransformSpec      spec;
    ASSERT_TRUE(make_registry_transform_spec("GuardScalar", spec));
    UndoManager undo;
    for (const auto mode : {SeriesTransformMode::Overwrite, SeriesTransformMode::Copy})
    {
        const auto result = apply_series_transform({{&ax, &s}}, spec, mode, &undo, {});
        EXPECT_EQ(result.applied, 0u);
        EXPECT_EQ(ax.series().size(), 1u);
        EXPECT_FLOAT_EQ(s.y_data()[0], 1.0f);
        EXPECT_EQ(undo.undo_count(), 0u);
    }
    reg.unregister_transform("GuardScalar");
}

TEST(PluginCallbackGuard, AFailedUndoStepIsDropped)
{
    UndoManager undo;
    int         undone = 0;
    int         redone = 0;
    ASSERT_EQ(spectra_push_undo(&undo, "Good", count_step, &undone, count_step, &redone), 0);
    ASSERT_EQ(spectra_push_undo(&undo, "", throwing_step, nullptr, count_step, &redone), 0);
    EXPECT_FALSE(undo.undo());
    EXPECT_FALSE(undo.can_redo());
    EXPECT_EQ(undo.undo_count(), 1u);
    EXPECT_TRUE(undo.undo());   // the step before it still works
    EXPECT_EQ(undone, 1);

    ASSERT_EQ(spectra_push_undo(&undo, "Redo", count_step, &undone, throwing_step, nullptr), 0);
    EXPECT_TRUE(undo.undo());
    EXPECT_FALSE(undo.redo());
    EXPECT_EQ(undo.undo_count(), 0u);
    EXPECT_FALSE(undo.can_redo());
}

TEST(PluginCallbackGuard, AFailedDataSourceIsNotRunning)
{
    SpectraDataSourceDesc desc{};
    desc.name          = "Bad Source";
    desc.name_fn       = [](void*) -> const char* { throw std::runtime_error("no name"); };
    desc.start_fn      = [](void*) {};
    desc.stop_fn       = [](void*) { throw std::runtime_error("no stop"); };
    desc.is_running_fn = [](void* running) { return *static_cast<int*>(running); };
    desc.poll_fn       = [](SpectraDataPoint*, size_t, void*) -> size_t { return 0; };
    desc.build_ui_fn   = [](void*) { throw std::runtime_error("no ui"); };
    int running        = 1;
    desc.user_data     = &running;

    DataSourceRegistry reg;
    ASSERT_EQ(spectra_register_data_source(&reg, &desc), 0);
    ASSERT_NE(reg.find("Bad Source"), nullptr);
    reg.find("Bad Source")->build_ui();
    reg.unregister_source("Bad Source");
    EXPECT_EQ(reg.count(), 0u);

    desc.name_fn       = nullptr;
    desc.is_running_fn = [](void*) -> int { throw std::runtime_error("no state"); };
    ASSERT_EQ(spectra_register_data_source(&reg, &desc), 0);
    EXPECT_FALSE(reg.find("Bad Source")->is_running());
    EXPECT_TRUE(reg.poll_all().empty());
}
