// Automation add_series handler: JSON-escaped labels arrive decoded on the series.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <string>
#include <vector>

#include "ui/automation/automation_handler.hpp"
#include "ui/automation/automation_json.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/automation/automation_server.hpp"

using namespace spectra;

namespace
{

const AutomationHandlerEntry* find_handler(const std::vector<AutomationHandlerEntry>& v,
                                           const std::string&                         method)
{
    for (const auto& e : v)
        if (e.method == method)
            return &e;
    return nullptr;
}

}   // namespace

TEST(AutomationAddSeries, EscapedLabelIsDecodedOnSeries)
{
    App     app({.headless = true, .socket_path = ""});
    Figure& fig    = app.figure({.width = 320, .height = 240});
    auto    fig_id = app.figure_registry().find_id(&fig);
    ASSERT_NE(fig_id, 0u);

    const auto  handlers = make_figure_handlers();
    const auto* add      = find_handler(handlers, "add_series");
    ASSERT_NE(add, nullptr);

    AutomationRequest req;
    req.id          = 7;
    req.method      = "add_series";
    req.params_json = "{\"figure_id\":" + std::to_string(fig_id)
                      + R"(,"type":"line","x":[0,1,2],"y":[0,1,4],)"
                      + R"("label":"Signal A \u2014 \"\u0394t\" \ud83d\ude00\nline2"})";
    add->handler(req, &app, nullptr);

    EXPECT_NE(req.response_json.find("\"ok\":true"), std::string::npos) << req.response_json;
    ASSERT_FALSE(fig.axes().empty());
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series()[0]->label(),
              "Signal A \xE2\x80\x94 \"\xCE\x94t\" \xF0\x9F\x98\x80\nline2");
}

// Figure::axes() has no axes where the plot is 3D: this and the next one ended
// the program on a figure whose first plot is 3D.
TEST(AutomationAddSeries, AMixedFigureGetsItInItsFirst2DPlot)
{
    const auto  handlers = make_figure_handlers();
    const auto* add      = find_handler(handlers, "add_series");
    ASSERT_NE(add, nullptr);
    for (const int cell_3d : {1, 2})
    {
        SCOPED_TRACE(cell_3d);
        App     app({.headless = true, .socket_path = ""});
        Figure& fig  = app.figure({.width = 320, .height = 240});
        Axes3D& in3d = fig.subplot3d(1, 2, cell_3d);
        Axes&   in2d = fig.subplot(1, 2, 3 - cell_3d);

        AutomationRequest req;
        req.id          = 1;
        req.method      = "add_series";
        req.params_json = "{\"figure_id\":" + std::to_string(app.figure_registry().find_id(&fig))
                          + R"(,"type":"line","x":[0,1,2],"y":[0,1,4]})";
        add->handler(req, &app, nullptr);
        EXPECT_NE(req.response_json.find("\"ok\":true"), std::string::npos) << req.response_json;
        EXPECT_EQ(in2d.series().size(), 1u);
        EXPECT_TRUE(in3d.series().empty());
    }
}

TEST(AutomationFuzz, UpdateDataOfAMixedFigure)
{
    const auto  handlers = make_fuzz_handlers();
    const auto* fuzz     = find_handler(handlers, "fuzz_step");
    ASSERT_NE(fuzz, nullptr);
    for (const int cell_3d : {1, 2})
    {
        SCOPED_TRACE(cell_3d);
        App     app({.headless = true, .socket_path = ""});
        Figure& fig = app.figure({.width = 320, .height = 240});
        fig.subplot3d(1, 2, cell_3d);
        fig.subplot(1, 2, 3 - cell_3d)
            .line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 4.0f});

        AutomationRequest req;
        req.id          = 1;
        req.method      = "fuzz_step";
        req.params_json = R"({"seed":1,"action":"UpdateData"})";
        fuzz->handler(req, &app, nullptr);
        EXPECT_NE(req.response_json.find("\"points\":3"), std::string::npos) << req.response_json;
    }
}

// Injected input (MCP mouse_move, key_press, text_input, scroll, drag,
// double click) must wake an idle window like real input; only mouse_click
// did, so the rest was seen on the next unrelated frame (QA fix round, X6).
TEST(AutomationInput, InjectedInputWakesTheIdleRenderer)
{
    App app({.headless = true, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device";
    app.figure({.width = 320, .height = 240}).subplot(1, 1, 1);
    app.init_runtime();
    auto* ui   = app.ui_context();
    auto* sess = app.session();
    ASSERT_NE(ui, nullptr);
    ASSERT_NE(sess, nullptr);

    const auto handlers = make_input_handlers();
    struct Call
    {
        const char* method;
        const char* params;
    };
    for (const Call& c : {Call{"mouse_move", R"({"x":40,"y":50})"},
                          Call{"mouse_click", R"({"x":40,"y":50})"},
                          Call{"double_click", R"({"x":40,"y":50})"},
                          Call{"mouse_drag", R"({"x1":40,"y1":50,"x2":60,"y2":70})"},
                          Call{"scroll", R"({"x":40,"y":50,"dy":1})"},
                          Call{"key_press", R"({"key":65})"},
                          Call{"text_input", R"({"text":"ab"})"}})
    {
        // Let the window go idle first.
        for (int i = 0; i < 20 && !sess->redraw_tracker().is_idle(); ++i)
            app.step();
        ASSERT_TRUE(sess->redraw_tracker().is_idle()) << c.method;

        const auto* h = find_handler(handlers, c.method);
        ASSERT_NE(h, nullptr) << c.method;
        AutomationRequest req;
        req.id          = 1;
        req.method      = c.method;
        req.params_json = c.params;
        h->handler(req, &app, ui);
        EXPECT_NE(req.response_json.find("\"ok\":true"), std::string::npos)
            << c.method << ": " << req.response_json;
        EXPECT_TRUE(sess->redraw_tracker().needs_redraw()) << c.method << " left the window idle";
    }
    app.shutdown_runtime();
}
