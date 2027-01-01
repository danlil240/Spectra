// Shareable layout files: binding URIs, layout-only save / load, backward
// compatibility with existing workspaces, and binding resolution with fake
// topic / CSV providers.

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <set>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <sstream>
#include <string>
#include <thread>
#ifdef _WIN32
    #include <process.h>
    #define getpid _getpid
#else
    #include <unistd.h>
#endif

#include "computed_curves.hpp"
#include "table_file_makers.hpp"
#include "daemon/topic_registry.hpp"
#include "env_guard.hpp"
#include "math/data_transform.hpp"
#include "ui/commands/computed_series.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/commands/series_transform.hpp"
#include "ui/commands/time_shift.hpp"
#include "ui/commands/transform_steps.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/csv_x_formula.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/workspace/binding_resolver.hpp"
#include "ui/workspace/csv_match.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "core/data_binding.hpp"
#include "ui/workspace/layout.hpp"
#include "ui/workspace/layout_session.hpp"
#include "ui/workspace/workspace.hpp"

using namespace spectra;
namespace fs = std::filesystem;

namespace
{

std::string read_file(const fs::path& p)
{
    std::ifstream      f(p);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

fs::path temp_path(const std::string& name)
{
    return fs::temp_directory_path() / ("spectra_layout_" + std::to_string(getpid()) + "_" + name);
}

class FakeTopics : public TopicBindingProvider
{
   public:
    std::map<std::string, Result> results;   // topic -> result (default Pending)
    struct Call
    {
        std::string topic;
        FigureId    figure_id;
        uint32_t    axes_index;
        Series*     series;
    };
    std::vector<Call> calls;

    Result bind_topic(const std::string& topic,
                      FigureId           figure_id,
                      uint32_t           axes_index,
                      Series&            series) override
    {
        calls.push_back({topic, figure_id, axes_index, &series});
        auto it = results.find(topic);
        return it == results.end() ? Result::Pending : it->second;
    }
};

class FakeCsv : public CsvBindingProvider
{
   public:
    std::map<std::string, CsvData> files;   // file name -> contents

    std::string locate(const std::string& file_name) override
    {
        return files.count(file_name) ? "/fake/" + file_name : std::string{};
    }
    const CsvData& load(const std::string& path, const CsvOptions&) override
    {
        static const CsvData missing = []
        {
            CsvData d;
            d.error = "missing";
            return d;
        }();
        const std::string name = path.substr(std::string("/fake/").size());
        auto              it   = files.find(name);
        return it == files.end() ? missing : it->second;
    }

    void add(const std::string&               name,
             std::vector<std::string>         headers,
             std::vector<std::vector<double>> cols)
    {
        CsvData d;
        d.headers   = std::move(headers);
        d.columns   = std::move(cols);
        d.num_cols  = d.columns.size();
        d.num_rows  = d.columns.empty() ? 0 : d.columns[0].size();
        files[name] = std::move(d);
    }
};

// A dashboard: one figure, two subplots.  Top: a topic-bound line (explicit
// colour, dashed, circle markers).  Bottom: a CSV-bound scatter (palette
// colour) and a CSV-bound line (letter colour).
std::unique_ptr<Figure> make_dashboard()
{
    auto  fig = std::make_unique<Figure>();
    auto& top = fig->subplot(2, 1, 1);
    auto& bot = fig->subplot(2, 1, 2);

    std::vector<float> x = {0.0f, 1.0f, 2.0f};
    std::vector<float> y = {5.0f, 6.0f, 7.0f};

    auto& accel = top.line(x, y);
    accel.label("accel_x");
    accel.color(Color(0.1f, 0.2f, 0.3f, 1.0f));
    accel.width(3.5f);
    accel.line_style(LineStyle::Dashed);
    accel.marker_style(MarkerStyle::Circle);
    accel.opacity(0.75f);
    accel.set_data_binding(topic_binding_uri("imu/accel_x"));
    top.xlim(-1.0f, 4.0f);
    top.ylim(-2.0f, 9.5f);
    top.xlabel("time (s)");
    top.ylabel("accel");
    top.title("IMU");

    auto& temp = bot.scatter(x, y);
    temp.label("temp");
    temp.size(9.0f);
    temp.set_data_binding(csv_binding_uri("flight.csv", "time", "temp"));

    auto& alt = bot.plot(x, y, "r--");
    alt.label("alt");
    alt.set_data_binding(csv_binding_uri("flight.csv", "", "alt"));
    alt.visible(false);
    bot.xlim(0.0f, 100.0f);
    bot.ylim(10.0f, 20.0f);
    return fig;
}

WorkspaceData capture_layout(Figure& fig)
{
    std::vector<Figure*> figs = {&fig};
    auto                 data = Workspace::capture(figs, 0, "dark", true, 300.0f, false);
    data.undo_count           = 7;
    data.plugin_state         = "{\"x\":1}";
    data.last_export_dir      = "/home/me/exports";
    data.shortcut_overrides.push_back({"view.reset", "Ctrl+R", false});
    OverlaySnapshot::MarkerEntry m;
    m.data_x = 1.0;
    data.interaction.markers.push_back(m);
    WorkspaceData::TransformState t;
    t.figure_index = 0;
    t.axes_index   = 1;
    t.steps.push_back({static_cast<int>(TransformType::Scale), 2.0f, true});
    t.steps.push_back({static_cast<int>(TransformType::Offset), 1.0f, true});
    t.steps.push_back({static_cast<int>(TransformType::Negate), 0.0f, false});   // disabled
    data.transforms.push_back(t);
    data.dock_state = "{\"active\":0,\"root\":{\"id\":1,\"leaf\":true,\"figure\":0}}";
    Workspace::make_layout(data);
    return data;
}

}   // namespace

// ─── Binding URIs ───────────────────────────────────────────────────────────

TEST(DataBindingUri, TopicRoundTrip)
{
    auto b = parse_data_binding("topic://imu/accel_x");
    ASSERT_TRUE(b);
    EXPECT_EQ(b->scheme, BindingScheme::Topic);
    EXPECT_EQ(b->source, "imu/accel_x");
    EXPECT_EQ(format_data_binding(*b), "topic://imu/accel_x");
    EXPECT_EQ(topic_binding_uri("imu/accel_x"), "topic://imu/accel_x");
}

TEST(DataBindingUri, CsvWithAndWithoutXColumn)
{
    auto b = parse_data_binding("csv://flight log.csv?x=time#accel x");
    ASSERT_TRUE(b);
    EXPECT_EQ(b->scheme, BindingScheme::Csv);
    EXPECT_EQ(b->source, "flight log.csv");
    EXPECT_EQ(b->x_field, "time");
    EXPECT_EQ(b->field, "accel x");
    EXPECT_EQ(format_data_binding(*b), "csv://flight log.csv?x=time#accel x");

    auto no_x = parse_data_binding("csv://data.csv#y");
    ASSERT_TRUE(no_x);
    EXPECT_TRUE(no_x->x_field.empty());
    EXPECT_EQ(csv_binding_uri("data.csv", "", "y"), "csv://data.csv#y");
    const auto dated = parse_data_binding("csv://data.csv?x=day&dates=dmy#y");
    ASSERT_TRUE(dated.has_value());
    EXPECT_EQ(dated->x_dates, "dmy");
    EXPECT_EQ(format_data_binding(*dated), "csv://data.csv?x=day&dates=dmy#y");

    // Unknown query keys are ignored (forward compatibility).
    auto extra = parse_data_binding("csv://d.csv?unit=m&x=t#y");
    ASSERT_TRUE(extra);
    EXPECT_EQ(extra->x_field, "t");
}

TEST(DataBindingUri, AnXFormulaRoundTrips)
{
    DataBinding b;
    b.scheme    = BindingScheme::Csv;
    b.source    = "imu.csv";
    b.field     = "ax";
    b.x_formula = "sec + nanosec / 1e9";
    EXPECT_EQ(format_data_binding(b), "csv://imu.csv?xformula=sec + nanosec / 1e9#ax");
    EXPECT_EQ(parse_data_binding(format_data_binding(b)), b);

    b.x_formula = "a >= 1 ? a % 2 : b == 3";
    b.x_dates   = "dmy";
    b.read      = "separator:tab";
    EXPECT_EQ(parse_data_binding(format_data_binding(b)), b) << format_data_binding(b);
}

TEST(DataBindingUri, SpecialCharactersArePercentEncoded)
{
    DataBinding b;
    b.scheme              = BindingScheme::Csv;
    b.source              = "a#b?.csv";
    b.x_field             = "t=0&1";
    b.field               = "50%#";
    const std::string uri = format_data_binding(b);
    EXPECT_EQ(uri, "csv://a%23b%3F.csv?x=t%3D0%261#50%25%23");
    auto parsed = parse_data_binding(uri);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(*parsed, b);

    DataBinding t;
    t.scheme = BindingScheme::Topic;
    t.source = "odd#topic?";
    auto tp  = parse_data_binding(format_data_binding(t));
    ASSERT_TRUE(tp);
    EXPECT_EQ(*tp, t);
}

TEST(DataBindingUri, UlogRoundTrip)
{
    auto b = parse_data_binding("ulog://vehicle_attitude.q[0]");
    ASSERT_TRUE(b);
    EXPECT_EQ(b->scheme, BindingScheme::Ulog);
    EXPECT_EQ(b->source, "vehicle_attitude");
    EXPECT_EQ(b->field, "q[0]");
    EXPECT_EQ(format_data_binding(*b), "ulog://vehicle_attitude.q[0]");

    DataBinding dotted{BindingScheme::Ulog, "a.b", "c.d", "", ""};
    auto        rt = parse_data_binding(format_data_binding(dotted));
    ASSERT_TRUE(rt);
    EXPECT_EQ(*rt, dotted);
}

// The field of a recording that is not a ULog.
TEST(DataBindingUri, LogRoundTrip)
{
    const auto b = parse_data_binding("log:///imu.angular_velocity.x");
    ASSERT_TRUE(b);
    EXPECT_EQ(*b, (DataBinding{BindingScheme::Log, "/imu", "angular_velocity.x", "", ""}));
    EXPECT_EQ(format_data_binding(*b), "log:///imu.angular_velocity.x");
    EXPECT_FALSE(parse_data_binding("log:///imu"));
}

// A field over another field of the log, not over time.
TEST(DataBindingUri, TheXFieldOfALogRoundTrips)
{
    const auto b = parse_data_binding("ulog://gps/1.lat?x=gps/1.lon&file=/logs/run 1.ulg");
    ASSERT_TRUE(b);
    EXPECT_EQ(b->source, "gps/1");
    EXPECT_EQ(b->field, "lat");
    EXPECT_EQ(b->x_source, "gps/1");
    EXPECT_EQ(b->x_field, "lon");
    EXPECT_EQ(b->file, "/logs/run 1.ulg");
    EXPECT_EQ(format_data_binding(*b), "ulog://gps/1.lat?x=gps/1.lon&file=/logs/run 1.ulg");

    for (const char* x : {"c.d", "q[0]", "odd?steps=&file=%"})
        for (const char* steps : {"", "Scale:2;Abs"})
            for (const char* file : {"", "/a&x=b/run?.ulg"})
                for (const BindingScheme scheme : {BindingScheme::Ulog, BindingScheme::Log})
                {
                    DataBinding xy;
                    xy.scheme     = scheme;
                    xy.source     = "/imu.raw";
                    xy.field      = "position.y";
                    xy.x_source   = "/pose.raw";
                    xy.x_field    = x;
                    xy.steps      = steps;
                    xy.file       = file;
                    const auto rt = parse_data_binding(format_data_binding(xy));
                    ASSERT_TRUE(rt) << format_data_binding(xy);
                    EXPECT_EQ(*rt, xy) << format_data_binding(xy);
                }

    std::string error;
    EXPECT_FALSE(parse_data_binding("ulog://gps.lat?x=lon", &error));
    EXPECT_FALSE(parse_data_binding("ulog://gps.lat?x=."));
    EXPECT_NE(error.find("x"), std::string::npos) << error;
}

// Which of several logs it is.
TEST(DataBindingUri, TheFileOfALogRoundTrips)
{
    const auto b = parse_data_binding("ulog://gps/1.alt?file=/logs/run 1.ulg");
    ASSERT_TRUE(b);
    EXPECT_EQ(b->source, "gps/1");
    EXPECT_EQ(b->field, "alt");
    EXPECT_EQ(b->file, "/logs/run 1.ulg");
    EXPECT_EQ(format_data_binding(*b), "ulog://gps/1.alt?file=/logs/run 1.ulg");

    for (const char* file : {"C:/a&file=b/100%?steps=c#d.ulg", "../x.mcap", ""})
        for (const char* steps : {"", "Scale:2;Abs"})
            for (const BindingScheme scheme : {BindingScheme::Ulog, BindingScheme::Log})
            {
                DataBinding named;
                named.scheme = scheme;
                named.source = "gps";
                named.field  = "a?file=b";
                named.steps  = steps;
                named.file   = file;
                EXPECT_EQ(parse_data_binding(format_data_binding(named)), named)
                    << format_data_binding(named);
            }
}

TEST(DataBindingUri, TransformStepsRoundTrip)
{
    DataBinding b;
    b.scheme = BindingScheme::Csv;
    b.source = "flight.csv";
    b.field  = "alt";
    b.steps  = "Scale:2.5;Clamp:-1:5";
    EXPECT_EQ(format_data_binding(b), "csv://flight.csv?steps=Scale:2.5;Clamp:-1:5#alt");
    EXPECT_EQ(parse_data_binding(format_data_binding(b)), b);
    b.x_field = "t";
    b.x_dates = "dmy";
    EXPECT_EQ(parse_data_binding(format_data_binding(b)), b);
    b        = {};
    b.scheme = BindingScheme::Ulog;
    b.source = "sensor_gps/1";
    b.field  = "a?steps=b.c";
    b.steps  = "my filter & more";
    EXPECT_EQ(parse_data_binding(format_data_binding(b)), b);

    // The same column, but other data.
    EXPECT_FALSE(same_csv_binding("csv://a.csv#alt", "csv://a.csv?steps=Abs#alt"));

    // How to read the file.
    b = *parse_data_binding("csv://scope.csv?read=header:6;separator:tab&steps=Abs#CH1");
    EXPECT_EQ(b.read, "header:6;separator:tab");
    EXPECT_EQ(b.steps, "Abs");
    EXPECT_EQ(b.x_field, "");
    EXPECT_EQ(format_data_binding(b), "csv://scope.csv?read=header:6;separator:tab&steps=Abs#CH1");
}

TEST(DataBindingUri, MalformedUrisAreRejected)
{
    std::string err;
    EXPECT_FALSE(parse_data_binding("", &err));
    EXPECT_FALSE(err.empty());
    EXPECT_FALSE(parse_data_binding("imu/accel_x", &err));
    EXPECT_FALSE(parse_data_binding("http://example.com", &err));
    EXPECT_NE(err.find("unknown binding scheme"), std::string::npos);
    EXPECT_FALSE(parse_data_binding("topic://", &err));
    EXPECT_FALSE(parse_data_binding("csv://data.csv", &err));   // no column
    EXPECT_FALSE(parse_data_binding("csv://#y", &err));         // no file
    EXPECT_FALSE(parse_data_binding("csv://d.csv#", &err));     // empty column
    EXPECT_FALSE(parse_data_binding("topic://bad%2", &err));    // truncated escape
    EXPECT_FALSE(parse_data_binding("topic://bad%zz", &err));
    EXPECT_FALSE(parse_data_binding("ulog://nofield", &err));
    // Scheme names are case-insensitive.
    EXPECT_TRUE(parse_data_binding("TOPIC://a"));
}

TEST(BindingResolver, AnAddonResolvesItsOwnScheme)
{
    LineSeries    line;
    LayoutSession session;
    EXPECT_EQ(session.resolver().resolve("ros:///imu#x", line, 7, 2).status,
              BindingStatus::Unresolved);

    session.set_binding_provider(
        "ros",
        [&](const std::string& uri, Series& series, FigureId figure, uint32_t axes)
        {
            EXPECT_EQ(uri, "ros:///imu#x");
            EXPECT_EQ(&series, &line);
            EXPECT_EQ(figure, 7u);
            EXPECT_EQ(axes, 2u);
            return BindingResult{BindingStatus::Waiting, "waiting for /imu"};
        });
    const BindingResult result = session.resolver().resolve("ros:///imu#x", line, 7, 2);
    EXPECT_EQ(result.status, BindingStatus::Waiting);
    EXPECT_EQ(result.message, "waiting for /imu");
    // The other kinds are not its business.
    EXPECT_EQ(session.resolver().resolve("topic://a", line, 7, 2).status,
              BindingStatus::Unresolved);

    session.set_binding_provider("ros", {});
    EXPECT_EQ(session.resolver().resolve("ros:///imu#x", line, 7, 2).status,
              BindingStatus::Unresolved);
}

TEST(DataBindingUri, SeriesCopiesKeepBinding)
{
    LineSeries a;
    a.set_data_binding("topic://x");
    LineSeries b(a);
    EXPECT_EQ(b.data_binding(), "topic://x");
    LineSeries c;
    c = a;
    EXPECT_EQ(c.data_binding(), "topic://x");
}

// ─── Layout-only files ──────────────────────────────────────────────────────

TEST(LayoutFile, SaveStoresBindingsAndNoSessionState)
{
    auto fig  = make_dashboard();
    auto data = capture_layout(*fig);

    EXPECT_TRUE(data.layout_only);
    EXPECT_EQ(data.layout_version, WorkspaceData::LAYOUT_VERSION);
    EXPECT_EQ(data.undo_count, 0u);
    EXPECT_TRUE(data.plugin_state.empty());
    EXPECT_TRUE(data.last_export_dir.empty());
    EXPECT_TRUE(data.shortcut_overrides.empty());
    EXPECT_TRUE(data.interaction.markers.empty());

    const auto path = temp_path("save.spectra");
    ASSERT_TRUE(Workspace::save(path.string(), data));
    const std::string text = read_file(path);
    EXPECT_NE(text.find("\"layout_only\": true"), std::string::npos);
    EXPECT_NE(text.find("\"binding\": \"topic://imu/accel_x\""), std::string::npos);
    EXPECT_NE(text.find("\"binding\": \"csv://flight.csv?x=time#temp\""), std::string::npos);
    // No data: every point count is zero and no sample arrays are written.
    EXPECT_EQ(text.find("\"point_count\": 3"), std::string::npos);
    EXPECT_EQ(text.find("x_data"), std::string::npos);
    fs::remove(path);
}

// The events and flight modes of a log, whose samples a layout does not hold,
// opened as "Armed [unresolved: no data source]".
TEST(LayoutFile, ReferenceLinesWithoutASourceAreLeftOut)
{
    auto  fig = make_dashboard();
    Axes& ax  = *fig->axes_mut()[0];
    ax.vline(1.0).label("Armed");
    const std::vector<float> x{0.0f, 1.0f}, lo{0.0f, 0.0f}, hi{1.0f, 1.0f};
    ax.band(x, lo, hi).label("Hold").set_reference_line(true);
    ax.vline(2.0).label("t0").set_data_binding(csv_binding_uri("flight.csv", "", "t0"));
    ax.line().label("no source");

    const WorkspaceData      data = capture_layout(*fig);
    std::vector<std::string> names;
    for (const auto& s : data.figures.at(0).series)
        names.push_back(s.name);
    EXPECT_EQ(names, (std::vector<std::string>{"accel_x", "t0", "no source", "temp", "alt"}));
}

// The figures before the cut opened without a word, and saving lost the rest.
TEST(LayoutFile, ACutOffFileIsRefused)
{
    auto fig = make_dashboard();
    fig->subplot(2, 1, 1).title("a \"quoted\" } ] title \\");
    const std::string whole = Workspace::serialize_json(capture_layout(*fig));
    WorkspaceData     data;
    ASSERT_TRUE(Workspace::deserialize_json(whole, data));
    EXPECT_TRUE(Workspace::deserialize_json(whole + "\r\n  \n", data));
    const size_t last = whole.rfind('}');
    for (size_t size = 0; size <= last; ++size)
    {
        WorkspaceData cut;
        ASSERT_FALSE(Workspace::deserialize_json(whole.substr(0, size), cut)) << size;
    }
    EXPECT_FALSE(Workspace::deserialize_json(whole + "}", data));
}

TEST(LayoutFile, RoundTripPreservesStylesLimitsAndTransforms)
{
    auto       fig  = make_dashboard();
    const auto data = capture_layout(*fig);
    const auto path = temp_path("roundtrip.spectra");
    ASSERT_TRUE(Workspace::save(path.string(), data));

    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(path.string(), loaded));
    fs::remove(path);

    EXPECT_TRUE(loaded.layout_only);
    EXPECT_EQ(loaded.layout_version, WorkspaceData::LAYOUT_VERSION);
    EXPECT_EQ(loaded.version, WorkspaceData::FORMAT_VERSION);
    ASSERT_EQ(loaded.figures.size(), 1u);
    const auto& fs0 = loaded.figures[0];
    ASSERT_EQ(fs0.axes.size(), 2u);
    ASSERT_EQ(fs0.series.size(), 3u);

    EXPECT_FLOAT_EQ(fs0.axes[0].x_min, -1.0f);
    EXPECT_FLOAT_EQ(fs0.axes[0].y_max, 9.5f);
    EXPECT_EQ(fs0.axes[0].title, "IMU");

    const auto& accel = fs0.series[0];
    EXPECT_EQ(accel.binding, "topic://imu/accel_x");
    EXPECT_EQ(accel.axes_index, 0);
    EXPECT_EQ(accel.point_count, 0u);
    EXPECT_EQ(accel.color_source, "rgb");
    EXPECT_FLOAT_EQ(accel.color_b, 0.3f);
    EXPECT_FLOAT_EQ(accel.line_width, 3.5f);
    EXPECT_EQ(accel.line_style, static_cast<int>(LineStyle::Dashed));
    EXPECT_EQ(accel.marker_style, static_cast<int>(MarkerStyle::Circle));
    EXPECT_FLOAT_EQ(accel.opacity, 0.75f);

    EXPECT_EQ(fs0.series[1].axes_index, 1);
    EXPECT_EQ(fs0.series[1].type, "scatter");
    EXPECT_EQ(fs0.series[1].color_source, "auto");
    EXPECT_FLOAT_EQ(fs0.series[1].marker_size, 9.0f);
    EXPECT_EQ(fs0.series[2].color_source, "letter");
    EXPECT_EQ(fs0.series[2].color_letter, "r");
    EXPECT_FALSE(fs0.series[2].visible);

    ASSERT_EQ(loaded.transforms.size(), 1u);
    EXPECT_EQ(loaded.transforms[0].axes_index, 1u);
    ASSERT_EQ(loaded.transforms[0].steps.size(), 3u);
    EXPECT_FALSE(loaded.transforms[0].steps[2].enabled);
    EXPECT_EQ(loaded.dock_state, data.dock_state);

    // Opening it rebuilds empty, styled series carrying their bindings.
    FigureRegistry  registry;
    FakeTopics      topics;
    FakeCsv         csv;   // no files: CSV bindings stay unresolved
    BindingResolver resolver(&topics, &csv);
    auto            result = instantiate_layout(loaded, registry, resolver);
    ASSERT_EQ(result.figure_ids.size(), 1u);
    Figure* opened = registry.get(result.figure_ids[0]);
    ASSERT_NE(opened, nullptr);
    ASSERT_EQ(opened->axes().size(), 2u);
    Axes& top = *opened->axes()[0];
    Axes& bot = *opened->axes()[1];
    EXPECT_FLOAT_EQ(top.x_limits().min, -1.0f);
    EXPECT_FLOAT_EQ(top.y_limits().max, 9.5f);
    EXPECT_FLOAT_EQ(bot.x_limits().max, 100.0f);
    EXPECT_EQ(top.get_title(), "IMU");
    EXPECT_EQ(top.get_xlabel(), "time (s)");
    ASSERT_EQ(top.series().size(), 1u);
    ASSERT_EQ(bot.series().size(), 2u);

    auto* l = dynamic_cast<LineSeries*>(top.series()[0].get());
    ASSERT_NE(l, nullptr);
    EXPECT_EQ(l->point_count(), 0u);
    EXPECT_EQ(l->data_binding(), "topic://imu/accel_x");
    EXPECT_EQ(l->label(), "accel_x");   // waiting, not unresolved
    EXPECT_FALSE(l->has_auto_color());
    EXPECT_FLOAT_EQ(l->color().g, 0.2f);
    EXPECT_FLOAT_EQ(l->width(), 3.5f);
    EXPECT_EQ(l->line_style(), LineStyle::Dashed);
    EXPECT_EQ(l->marker_style(), MarkerStyle::Circle);
    EXPECT_FLOAT_EQ(l->opacity(), 0.75f);

    auto* sc = dynamic_cast<ScatterSeries*>(bot.series()[0].get());
    ASSERT_NE(sc, nullptr);
    EXPECT_TRUE(sc->has_auto_color());
    EXPECT_FLOAT_EQ(sc->size(), 9.0f);
    auto* alt = bot.series()[1].get();
    EXPECT_EQ(alt->color_letter(), 'r');
    EXPECT_FALSE(alt->visible());

    // Re-capturing the opened layout gives back the same bindings.
    std::vector<Figure*> figs  = {opened};
    auto                 again = Workspace::capture(figs, 0, "dark", true, 300.0f, false);
    ASSERT_EQ(again.figures[0].series.size(), 3u);
    EXPECT_EQ(again.figures[0].series[0].binding, "topic://imu/accel_x");
    EXPECT_EQ(again.figures[0].series[2].binding, "csv://flight.csv#alt");
}

TEST(LayoutFile, BindingsWithJsonCharactersSurviveTheFile)
{
    WorkspaceData data;
    data.layout_only = true;
    WorkspaceData::FigureState fs;
    fs.axes.emplace_back();
    WorkspaceData::SeriesState a;
    a.type    = "line";
    a.binding = "ulog://vehicle_attitude.q[0]";
    WorkspaceData::SeriesState b;
    b.type    = "line";
    b.name    = "after";
    b.binding = "csv://{odd}\"name\".csv#col]";
    fs.series = {a, b};
    data.figures.push_back(fs);
    data.dock_state = "{\"active\":0}";

    const auto path = temp_path("chars.spectra");
    ASSERT_TRUE(Workspace::save(path.string(), data));
    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(path.string(), loaded));
    fs::remove(path);
    ASSERT_EQ(loaded.figures.size(), 1u);
    ASSERT_EQ(loaded.figures[0].series.size(), 2u);
    EXPECT_EQ(loaded.figures[0].series[0].binding, a.binding);
    EXPECT_EQ(loaded.figures[0].series[1].binding, b.binding);
    EXPECT_EQ(loaded.figures[0].series[1].name, "after");
    EXPECT_EQ(loaded.dock_state, data.dock_state);
}

// A plain workspace (File > Save, autosave) is not a layout, but it keeps the
// split-pane arrangement so reopening or recovering brings the panes back.
TEST(LayoutFile, PlainWorkspaceSaveKeepsDockState)
{
    auto                 fig  = make_dashboard();
    std::vector<Figure*> figs = {fig.get()};
    auto                 data = Workspace::capture(figs, 0, "dark", true, 300.0f, false);
    data.dock_state =
        "{\"active\":0,\"root\":{\"id\":1,\"split\":\"h\",\"ratio\":0.5,\"children\":[1,2]}}";
    const auto path = temp_path("plain.spectra");
    ASSERT_TRUE(Workspace::save(path.string(), data));
    const std::string text = read_file(path);
    WorkspaceData     loaded;
    ASSERT_TRUE(Workspace::load(path.string(), loaded));
    fs::remove(path);
    EXPECT_EQ(text.find("layout_only"), std::string::npos);
    EXPECT_NE(text.find("dock_state"), std::string::npos);
    EXPECT_NE(text.find("\"point_count\": 3"), std::string::npos);
    EXPECT_FALSE(loaded.layout_only);
    EXPECT_EQ(loaded.dock_state, data.dock_state);
    ASSERT_EQ(loaded.figures.size(), 1u);
}

// A v3 workspace written by an older build: no layout keys, no axes_index,
// no bindings.
TEST(LayoutFile, LoadsExistingV3Workspace)
{
    const char* v3   = R"({
  "version": 3,
  "theme_name": "light",
  "active_figure_index": 0,
  "panels": {
    "inspector_visible": false,
    "inspector_width": 280,
    "nav_rail_expanded": true
  },
  "figures": [
    {
      "title": "",
      "width": 1024,
      "height": 600,
      "grid_rows": 1,
      "grid_cols": 2,
      "is_modified": true,
      "custom_tab_title": "Old tab",
      "axes": [
        {"x_min": 0, "x_max": 10, "y_min": -1, "y_max": 1, "auto_fit": false,
         "grid_visible": true, "x_label": "t", "y_label": "v", "title": "left"},
        {"x_min": 5, "x_max": 6, "y_min": 0, "y_max": 2, "auto_fit": false,
         "grid_visible": false, "x_label": "", "y_label": "", "title": ""}
      ],
      "series": [
        {"name": "sig", "type": "line", "color_r": 1, "color_g": 0, "color_b": 0,
         "color_a": 1, "line_width": 2, "marker_size": 6, "visible": true,
         "point_count": 500, "opacity": 1, "line_style": 1, "marker_style": 0,
         "dash_pattern": []}
      ]
    }
  ],
  "interaction": {"crosshair_enabled": true, "tooltip_enabled": false,
                  "markers": [], "annotations": []},
  "undo_count": 4,
  "redo_count": 0,
  "axis_link_state": "",
  "transforms": [],
  "shortcut_overrides": [],
  "timeline": {"playhead": 0, "duration": 10, "fps": 30, "loop_mode": 0,
               "loop_start": 0, "loop_end": 0, "playing": false},
  "plugin_state": "",
  "data_palette_name": "",
  "last_export_dir": ""
}
)";
    const auto  path = temp_path("v3.spectra");
    {
        std::ofstream f(path);
        f << v3;
    }
    WorkspaceData data;
    ASSERT_TRUE(Workspace::load(path.string(), data));
    fs::remove(path);

    EXPECT_EQ(data.version, 3u);
    EXPECT_FALSE(data.layout_only);
    EXPECT_EQ(data.layout_version, 0u);
    EXPECT_EQ(data.theme_name, "light");
    EXPECT_EQ(data.undo_count, 4u);
    ASSERT_EQ(data.figures.size(), 1u);
    ASSERT_EQ(data.figures[0].series.size(), 1u);
    EXPECT_EQ(data.figures[0].series[0].axes_index, -1);
    EXPECT_TRUE(data.figures[0].series[0].binding.empty());
    EXPECT_EQ(data.figures[0].series[0].point_count, 500u);
    EXPECT_EQ(data.figures[0].custom_tab_title, "Old tab");

    // Opened as a layout: same subplot grid and limits, no series, nothing
    // to resolve.
    FigureRegistry  registry;
    BindingResolver resolver(nullptr, nullptr);
    auto            result = instantiate_layout(data, registry, resolver);
    ASSERT_EQ(result.figure_ids.size(), 1u);
    EXPECT_TRUE(result.slots.empty());
    Figure* fig = registry.get(result.figure_ids[0]);
    ASSERT_NE(fig, nullptr);
    ASSERT_EQ(fig->axes().size(), 2u);
    EXPECT_FLOAT_EQ(fig->axes()[1]->x_limits().min, 5.0f);
    EXPECT_FALSE(fig->axes()[1]->grid_enabled());
    EXPECT_TRUE(fig->axes()[0]->series().empty());
}

// ─── Resolution ─────────────────────────────────────────────────────────────

TEST(LayoutResolve, TopicAndCsvBindingsWithFakeProviders)
{
    auto fig  = make_dashboard();
    auto data = capture_layout(*fig);

    FakeTopics topics;
    topics.results["imu/accel_x"] = TopicBindingProvider::Result::Subscribed;
    FakeCsv csv;
    csv.add("flight.csv",
            {"time", "temp", "alt"},
            {{0.0f, 1.0f, 2.0f, 3.0f}, {20.0f, 21.0f, 22.0f, 23.0f}, {5.0f, 6.0f, 7.0f, 8.0f}});

    FigureRegistry  registry;
    BindingResolver resolver(&topics, &csv);
    auto            result = instantiate_layout(data, registry, resolver);
    ASSERT_EQ(result.slots.size(), 3u);
    EXPECT_EQ(result.count(BindingStatus::Bound), 3u);

    ASSERT_EQ(topics.calls.size(), 1u);
    EXPECT_EQ(topics.calls[0].topic, "imu/accel_x");
    EXPECT_EQ(topics.calls[0].figure_id, result.figure_ids[0]);
    EXPECT_EQ(topics.calls[0].axes_index, 0u);

    Figure* opened = registry.get(result.figure_ids[0]);
    ASSERT_NE(opened, nullptr);
    EXPECT_EQ(topics.calls[0].series, opened->axes()[0]->series()[0].get());

    // CSV on axes 1, which has the saved transform: y * 2 + 1 (third step disabled).
    auto* temp = dynamic_cast<ScatterSeries*>(opened->axes()[1]->series()[0].get());
    ASSERT_NE(temp, nullptr);
    ASSERT_EQ(temp->point_count(), 4u);
    EXPECT_FLOAT_EQ(temp->x_data()[3], 3.0f);
    EXPECT_FLOAT_EQ(temp->y_data()[0], 41.0f);
    EXPECT_FLOAT_EQ(temp->y_data()[3], 47.0f);
    // No x column: row index.
    auto* alt = dynamic_cast<LineSeries*>(opened->axes()[1]->series()[1].get());
    ASSERT_NE(alt, nullptr);
    ASSERT_EQ(alt->point_count(), 4u);
    EXPECT_FLOAT_EQ(alt->x_data()[2], 2.0f);
    EXPECT_FLOAT_EQ(alt->y_data()[2], 15.0f);
    EXPECT_EQ(alt->label(), "alt");
}

TEST(LayoutResolve, UnresolvedBindingsAreLabelledAndCanBeReplaced)
{
    auto fig  = make_dashboard();
    auto data = capture_layout(*fig);

    FakeTopics topics;
    topics.results["imu/accel_x"] = TopicBindingProvider::Result::Unavailable;
    FakeCsv csv;   // flight.csv missing

    FigureRegistry  registry;
    BindingResolver resolver(&topics, &csv);
    auto            result = instantiate_layout(data, registry, resolver);
    ASSERT_EQ(result.slots.size(), 3u);
    EXPECT_EQ(result.count(BindingStatus::Unresolved), 3u);

    Figure* opened = registry.get(result.figure_ids[0]);
    Series* accel  = opened->axes()[0]->series()[0].get();
    EXPECT_EQ(accel->label(), "accel_x [unresolved: topic://imu/accel_x]");
    auto* temp = dynamic_cast<ScatterSeries*>(opened->axes()[1]->series()[0].get());
    EXPECT_EQ(temp->point_count(), 0u);
    EXPECT_NE(result.slots[1].result.message.find("not found"), std::string::npos);

    // Replacement picked: another CSV that has the column.
    csv.add("other.csv", {"temp"}, {{1.0f, 2.0f}});
    ASSERT_TRUE(rebind_slot(result.slots[1], "csv://other.csv#temp", registry, resolver));
    EXPECT_EQ(result.slots[1].result.status, BindingStatus::Bound);
    EXPECT_EQ(temp->label(), "temp");
    EXPECT_EQ(temp->data_binding(), "csv:///fake/other.csv#temp");   // the very file
    ASSERT_EQ(temp->point_count(), 2u);
    EXPECT_FLOAT_EQ(temp->y_data()[1], 5.0f);   // the axes' transform still applies

    // A column that does not exist stays unresolved with a reason.
    ASSERT_TRUE(rebind_slot(result.slots[2], "csv://other.csv#nope", registry, resolver));
    EXPECT_EQ(result.slots[2].result.status, BindingStatus::Unresolved);
    EXPECT_NE(result.slots[2].result.message.find("nope"), std::string::npos);

    // Without a log there is nothing to take a log's field from.
    ASSERT_TRUE(rebind_slot(result.slots[0], "ulog://vehicle_attitude.roll", registry, resolver));
    EXPECT_EQ(result.slots[0].result.status, BindingStatus::Unresolved);

    // Once the series is removed the slot can no longer be rebound.
    opened->axes_mut()[0]->clear_series();
    EXPECT_FALSE(rebind_slot(result.slots[0], "topic://a", registry, resolver));
}

// The allocator often gives a new series the address of the one just deleted.
TEST(LayoutResolve, ASlotDoesNotTakeANewSeriesAtItsAddress)
{
    auto fig  = make_dashboard();
    auto data = capture_layout(*fig);

    FakeCsv         csv;   // flight.csv missing
    FigureRegistry  registry;
    BindingResolver resolver(nullptr, &csv);
    auto            result = instantiate_layout(data, registry, resolver);
    auto&           slot   = result.slots[1];
    auto*           temp   = dynamic_cast<ScatterSeries*>(
        registry.get(result.figure_ids[0])->axes()[1]->series()[0].get());
    ASSERT_NE(temp, nullptr);
    ASSERT_EQ(find_series(registry, slot.figure_id, slot.series), temp);

    std::destroy_at(temp);
    std::construct_at(temp);
    temp->label("my own data");
    csv.add("flight.csv", {"temp"}, {{1.0f, 2.0f}});
    EXPECT_EQ(find_series(registry, slot.figure_id, slot.series), nullptr);
    EXPECT_FALSE(rebind_slot(slot, slot.uri, registry, resolver));
    EXPECT_EQ(temp->point_count(), 0u);
    EXPECT_EQ(temp->label(), "my own data");
}

TEST(LayoutResolve, NoProvidersMeansUnresolved)
{
    LineSeries      s;
    BindingResolver resolver(nullptr, nullptr);
    EXPECT_EQ(resolver.resolve("topic://a", s, 1, 0).status, BindingStatus::Unresolved);
    EXPECT_EQ(resolver.resolve("csv://a.csv#y", s, 1, 0).status, BindingStatus::Unresolved);
    EXPECT_EQ(resolver.resolve("garbage", s, 1, 0).status, BindingStatus::Unresolved);
}

TEST(LayoutResolve, FileCsvProviderSearchesDirsAndPickedFiles)
{
    const fs::path dir = temp_path("csvdir");
    fs::create_directories(dir);
    {
        std::ofstream f(dir / "log.csv");
        f << "time,value\n0,1\n1,4\n2,9\n";
    }
    FileCsvBindingProvider csv;
    EXPECT_TRUE(csv.locate("log.csv").empty());
    csv.add_search_dir(dir.string());
    csv.add_search_dir(dir.string());   // de-duplicated
    EXPECT_EQ(csv.search_dirs().size(), 1u);
    EXPECT_EQ(fs::path(csv.locate("log.csv")), dir / "log.csv");

    LineSeries      s;
    BindingResolver resolver(nullptr, &csv);
    auto            r = resolver.resolve("csv://log.csv?x=time#value", s, 1, 0);
    EXPECT_EQ(r.status, BindingStatus::Bound) << r.message;
    ASSERT_EQ(s.point_count(), 3u);
    EXPECT_FLOAT_EQ(s.y_data()[2], 9.0f);

    // A file the user picked for a missing name.
    const fs::path other = dir / "renamed.csv";
    fs::copy_file(dir / "log.csv", other);
    EXPECT_TRUE(csv.locate("teammate.csv").empty());
    csv.set_file("teammate.csv", other.string());
    EXPECT_EQ(fs::path(csv.locate("teammate.csv")), other);
    fs::remove_all(dir);
}

// df.to_csv() of pandas writes no name for the index: ",temp,volt".  A layout
// calls that column what the app shows, "Column 1".
TEST(LayoutResolve, AColumnWithoutAHeaderIsFound)
{
    FakeCsv csv;
    csv.files["log.csv"] = parse_csv_text(",temp,Column 5,\n0,20,1,7\n1,21,2,8\n");
    BindingResolver resolver(nullptr, &csv);
    LineSeries      s;
    ASSERT_EQ(resolver.resolve("csv://log.csv?x=Column 1#temp", s, 1, 0).status,
              BindingStatus::Bound);
    EXPECT_EQ(s.x_at(1) + s.x_offset(), 1.0);
    EXPECT_EQ(resolver.resolve("csv://log.csv#Column 4", s, 1, 0).status, BindingStatus::Bound);
    // A column of that name comes first; a named one is not "Column 2".
    ASSERT_EQ(resolver.resolve("csv://log.csv#Column 5", s, 1, 0).status, BindingStatus::Bound);
    EXPECT_EQ(s.y_at(1) + s.y_offset(), 2.0);
    EXPECT_EQ(resolver.resolve("csv://log.csv#Column 2", s, 1, 0).status,
              BindingStatus::Unresolved);
}

TEST(LayoutResolve, AStripTakesWordsAndNumbers)
{
    FakeCsv csv;
    csv.files["log.csv"] = parse_csv_text("t,state,mode,id\n0,OK,3,a\n1,WARN,3,b\n2,,4,c\n");
    BindingResolver resolver(nullptr, &csv);
    StateSeries     s;
    auto            r = resolver.resolve("csv://log.csv?x=t#state", s, 1, 0);
    ASSERT_EQ(r.status, BindingStatus::Bound) << r.message;
    ASSERT_EQ(s.point_count(), 3u);
    EXPECT_EQ(s.name_at(1), "WARN");
    EXPECT_EQ(s.name_at(2), "");
    ASSERT_EQ(resolver.resolve("csv://log.csv?x=t#mode", s, 1, 0).status, BindingStatus::Bound);
    EXPECT_EQ(s.name_at(2), "4");

    LineSeries line;
    r = resolver.resolve("csv://log.csv?x=t#state", line, 1, 0);
    EXPECT_EQ(r.status, BindingStatus::Unresolved);
    EXPECT_NE(r.message.find("holds text, no numbers"), std::string::npos) << r.message;
    r = resolver.resolve("csv://log.csv?x=state#mode", line, 1, 0);
    EXPECT_NE(r.message.find("no x values"), std::string::npos) << r.message;
}

// Wide values with small changes: a 0.01 Pa step on 101325 Pa, 7 decimals of
// latitude.  Neither the values nor their derivative may come out as stairs.
TEST(LayoutResolve, CsvValuesKeepTheirDigitsAlsoThroughATransform)
{
    FakeCsv             csv;
    std::vector<double> t;
    std::vector<double> p;
    for (int i = 0; i < 100; ++i)
    {
        t.push_back(1.7e9 + 0.01 * i);
        p.push_back(101325.0 + 0.001 * i);
    }
    csv.add("log.csv", {"t", "p"}, {t, p});
    BindingResolver resolver(nullptr, &csv);

    LineSeries plain;
    ASSERT_EQ(resolver.resolve("csv://log.csv?x=t#p", plain, 1, 0, {}).status,
              BindingStatus::Bound);
    for (size_t i = 0; i < t.size(); ++i)
    {
        EXPECT_DOUBLE_EQ(plain.x_offset() + plain.x_at(i), t[i]);
        EXPECT_DOUBLE_EQ(plain.y_offset() + plain.y_at(i), p[i]);
    }

    const LayoutTransformStep step{static_cast<int>(TransformType::Derivative), 0.0f, true};
    LineSeries                slope;
    ASSERT_EQ(resolver.resolve("csv://log.csv?x=t#p", slope, 1, 0, std::span(&step, 1)).status,
              BindingStatus::Bound);
    ASSERT_EQ(slope.point_count(), t.size() - 1);
    for (size_t i = 0; i < slope.point_count(); ++i)
        EXPECT_NEAR(slope.y_offset() + slope.y_at(i), 0.1, 1e-3);

    // The spectrum starts at 0 Hz, not at the time of the log.
    const LayoutTransformStep fft{static_cast<int>(TransformType::FFT), 0.0f, true};
    LineSeries                spectrum;
    ASSERT_EQ(resolver.resolve("csv://log.csv?x=t#p", spectrum, 1, 0, std::span(&fft, 1)).status,
              BindingStatus::Bound);
    ASSERT_GT(spectrum.point_count(), 1u);
    EXPECT_EQ(spectrum.x_offset() + spectrum.x_at(0), 0.0);
    EXPECT_NEAR(spectrum.x_offset() + spectrum.x_at(spectrum.point_count() - 1), 50.0, 0.1);
}

TEST(LayoutResolve, TransformStepsMatchDataTransforms)
{
    std::vector<double>              x = {0, 1, 2};
    std::vector<double>              y = {-3, 1, 5};
    std::vector<LayoutTransformStep> steps;
    steps.push_back({static_cast<int>(TransformType::Abs), 0.0f, true});
    steps.push_back({static_cast<int>(TransformType::Clamp), 4.0f, true});
    steps.push_back({999, 1.0f, true});                                       // unknown: skipped
    steps.push_back({static_cast<int>(TransformType::Custom), 1.0f, true});   // skipped
    apply_transform_steps(steps, x, y);
    ASSERT_EQ(y.size(), 3u);
    EXPECT_FLOAT_EQ(y[0], 3.0f);
    EXPECT_FLOAT_EQ(y[2], 4.0f);
}

// ─── Session helpers ────────────────────────────────────────────────────────

TEST(LayoutSession, SavedLabelsAndCsvReplacement)
{
    const fs::path cfg = temp_path("cfg");
    fs::create_directories(cfg);
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(cfg.string());

    auto fig  = make_dashboard();
    auto data = capture_layout(*fig);

    FigureRegistry registry;
    LayoutSession  session;
    session.set_figure_registry(&registry);
    auto result = instantiate_layout(data, registry, session.resolver());
    session.adopt(std::move(result));
    EXPECT_EQ(session.unresolved_count(), 3u);   // no topic provider, no CSV dirs
    EXPECT_TRUE(session.is_visible());

    Series* accel = nullptr;
    for (const auto& slot : session.slots())
    {
        if (slot.uri.rfind("topic://", 0) == 0)
            accel = find_series(registry, slot.figure_id, slot.series);
    }
    ASSERT_NE(accel, nullptr);
    EXPECT_NE(accel->label().find("[unresolved"), std::string::npos);
    session.with_saved_labels([&]() { EXPECT_EQ(accel->label(), "accel_x"); });
    EXPECT_NE(accel->label().find("[unresolved"), std::string::npos);

    // Locating flight.csv binds both CSV series.
    {
        std::ofstream f(cfg / "my_flight.csv");
        f << "time,temp,alt\n0,1,2\n1,3,4\n";
    }
    EXPECT_EQ(session.use_csv_file("flight.csv", (cfg / "my_flight.csv").string()), 2u);
    EXPECT_EQ(session.unresolved_count(), 1u);

    // Recent layouts live in the config dir.
    session.recent().push((cfg / "a.spectra").string());
    session.recent().push((cfg / "b.spectra").string());
    session.recent().push((cfg / "a.spectra").string());
    RecentLayouts reloaded(RecentLayouts::default_path());
    ASSERT_TRUE(reloaded.load());
    ASSERT_EQ(reloaded.entries().size(), 2u);
    EXPECT_EQ(fs::path(reloaded.entries()[0]).filename(), "a.spectra");

    // Requested opens run once a handler is wired.
    std::vector<std::string> opened;
    session.request_open("x.spectra");
    session.poll();   // no handler yet: kept
    EXPECT_TRUE(session.has_pending_open());
    session.set_open_handler(
        [&](const std::string& p)
        {
            opened.push_back(p);
            return true;
        });
    session.poll();
    ASSERT_EQ(opened.size(), 1u);
    EXPECT_FALSE(session.has_pending_open());

    // Removing a figure prunes its slots.
    for (auto id : registry.all_ids())
        registry.unregister_figure(id);
    session.prune();
    EXPECT_TRUE(session.slots().empty());

    fs::remove_all(cfg);
}

namespace
{

// A window that opened the layout file @p layout, and what one of its figures
// holds.
struct OpenedLayout
{
    OpenedLayout() { session.set_figure_registry(&registry); }
    explicit OpenedLayout(const std::string& layout, std::vector<std::string> other_dirs = {})
        : OpenedLayout()
    {
        open(layout, std::move(other_dirs));
    }

    void open(const std::string& layout, std::vector<std::string> other_dirs = {})
    {
        WorkspaceData data;
        EXPECT_TRUE(Workspace::load(layout, data));
        find_log_files(data, layout);
        session.csv_provider().search_first(
            Workspace::layout_search_dirs(data, layout, other_dirs));
        auto result = instantiate_layout(data, registry, session.resolver());
        figure      = registry.get(result.figure_ids.at(0));
        session.adopt(std::move(result));
    }

    // Column 1 of a CSV file against column 0, as from the Data panel.
    void plot(const fs::path& csv)
    {
        if (!figure)
            figure = registry.get(registry.register_figure(std::make_unique<Figure>()));
        Axes& ax = figure->axes().empty() ? figure->subplot(1, 1, 1) : *figure->axes()[0];
        EXPECT_NE(plot_csv_column(ax, parse_csv(csv.string()), csv.string(), 0, 1), nullptr);
    }

    // File > Export > Shareable Layout.
    void export_to(const std::string& layout)
    {
        WorkspaceData data;
        session.with_saved_labels(
            [&] { data = Workspace::capture({figure}, 0, "dark", true, 300.0f, false); });
        Workspace::make_layout(data);
        std::map<std::string, std::string> files;
        std::vector<std::string>           dirs;
        for (const auto& series : data.figures.at(0).series)
        {
            const auto        b     = parse_data_binding(series.binding);
            const std::string found = session.csv_provider().locate(b->source);
            files[b->source]        = found;
            if (std::ranges::count(followed, fs::path(found)) > 0)
                data.followed_files.push_back(b->source);
            dirs.push_back(fs::path(found).parent_path().string());
        }
        Workspace::set_layout_data_dirs(data, dirs, layout);
        keep_csv_files(data, layout, files);
        EXPECT_TRUE(Workspace::save(layout, data));
    }

    Series&     series(size_t i) { return *figure->axes().at(0)->series_mut().at(i); }
    double      first_y(size_t i) { return line(i).y_offset() + line(i).y_at(0); }
    LineSeries& line(size_t i) { return dynamic_cast<LineSeries&>(series(i)); }
    std::string file(size_t i) { return fs::path(session.slots().at(i).result.file).string(); }

    FigureRegistry        registry;
    LayoutSession         session;
    Figure*               figure = nullptr;
    std::vector<fs::path> followed{};
};

// The binding @p uri with its file name replaced by the path @p file.
std::string in_folder_of(const std::string& uri, const fs::path& file)
{
    auto binding    = parse_data_binding(uri);
    binding->source = file.generic_string();
    return format_data_binding(*binding);
}

void write_text(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path) << text;
}

// A layout of one line per binding.
void write_layout(const fs::path& path, const std::vector<std::string>& bindings)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    for (const auto& uri : bindings)
        ax.line().label(uri.substr(uri.find('#') + 1)).set_data_binding(uri);
    auto data = Workspace::capture({&fig}, 0, "dark", true, 300.0f, false);
    Workspace::make_layout(data);
    fs::create_directories(path.parent_path());
    ASSERT_TRUE(Workspace::save(path.string(), data));
}

}   // namespace

// Replace file... in the Data Bindings window: the layout exported after it
// opens with the new file, though the old one is still found.
TEST(LayoutSession, AReplacedCsvIsWhatIsSaved)
{
    const fs::path root = temp_path("replaced");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    write_text(root / "d1/day1.csv", "when,a,b\n01/02/2024,1,2\n02/02/2024,3,4\n");
    write_text(root / "d2/day 2.csv", "when,a\n01/03/2024,10\n02/03/2024,30\n");
    write_text(root / "d1/other.csv", "a\n7\n");
    write_layout(root / "d1/first.spectra",
                 {"csv://day1.csv?x=when&dates=dmy#a",
                  "csv://other.csv#a",
                  "csv://day1.csv#a",
                  "csv://day1.csv#b"});

    OpenedLayout first((root / "d1/first.spectra").string());
    ASSERT_EQ(first.session.unresolved_count(), 0u);
    EXPECT_EQ(first.session.use_csv_file("day1.csv", (root / "d2/day 2.csv").string()), 2u);

    // Every series of the file, with its columns and dates; no other one.
    const std::vector<std::string> expected = {"csv://day 2.csv?x=when&dates=dmy#a",
                                               "csv://other.csv#a",
                                               "csv://day 2.csv#a",
                                               "csv://day 2.csv#b"};
    const std::vector<fs::path>    files    = {root / "d2/day 2.csv",
                                               root / "d1/other.csv",
                                               root / "d2/day 2.csv",
                                               root / "d2/day 2.csv"};
    for (size_t i = 0; i < expected.size(); ++i)
    {
        EXPECT_EQ(first.session.slots()[i].uri, expected[i]);
        EXPECT_EQ(first.series(i).data_binding(), in_folder_of(expected[i], files[i]));
    }
    EXPECT_EQ(fs::path(first.file(0)), root / "d2/day 2.csv");
    EXPECT_EQ(fs::path(first.file(1)), root / "d1/other.csv");
    // The new file has no column b: said with its name, and not saved as day 1.
    EXPECT_EQ(first.session.slots()[3].result.message, "no column 'b' in day 2.csv");
    // Another layout that names the old file still gets that file.
    EXPECT_EQ(fs::path(first.session.csv_provider().locate("day1.csv")), root / "d1/day1.csv");

    const std::string second = (root / "d3/second.spectra").string();
    fs::create_directories(root / "d3");
    first.export_to(second);
    OpenedLayout reopened(second, {(root / "d1").string()});
    for (size_t i = 0; i < expected.size(); ++i)
    {
        EXPECT_EQ(reopened.session.slots()[i].uri, expected[i]);
        EXPECT_EQ(reopened.series(i).data_binding(), in_folder_of(expected[i], files[i]));
    }
    EXPECT_EQ(reopened.session.unresolved_count(), 1u);
    EXPECT_EQ(reopened.first_y(0), 10.0);
    EXPECT_EQ(reopened.line(0).x_offset() + reopened.line(0).x_at(0), 1709251200.0);   // 1 March
    EXPECT_EQ(reopened.first_y(1), 7.0);
    EXPECT_EQ(reopened.first_y(2), 10.0);
    fs::remove_all(root);
}

// Two runs with an imu.csv each, plotted together.
TEST(LayoutSession, TwoCsvFilesOfOneNameStayTwo)
{
    const fs::path root = temp_path("two_runs");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    write_text(root / "a/run1/imu.csv", "t,ax\n0,1\n");
    write_text(root / "a/run2/imu.csv", "t,ax\n0,30\n");
    write_text(root / "a/run2/gps.csv", "t,ax\n0,500\n");
    fs::create_directories(root / "a/layouts");

    OpenedLayout plotted;
    plotted.plot(root / "a/run1/imu.csv");
    plotted.plot(root / "a/run2/imu.csv");
    plotted.plot(root / "a/run2/gps.csv");
    for (const char* folder : {"layouts", "run1", "run2"})
    {
        const std::string layout = (root / "a" / folder / "dash.spectra").string();
        plotted.export_to(layout);
        OpenedLayout opened(layout);
        EXPECT_EQ(opened.session.unresolved_count(), 0u) << folder;
        EXPECT_EQ(opened.first_y(0), 1.0) << folder;
        EXPECT_EQ(opened.first_y(1), 30.0) << folder;
        EXPECT_EQ(opened.first_y(2), 500.0) << folder;
        // The name alone stands for no run but one next to the layout.
        EXPECT_EQ(opened.session.slots()[0].uri == "csv://imu.csv?x=t#ax",
                  folder == std::string("run1"));
        EXPECT_EQ(opened.session.slots()[1].uri == "csv://imu.csv?x=t#ax",
                  folder == std::string("run2"));
        EXPECT_EQ(opened.session.slots()[2].uri, "csv://gps.csv?x=t#ax") << folder;

        // It is shared: no folder of this PC is in it.
        std::ifstream     in(layout);
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        EXPECT_EQ(text.find(root.filename().string()), std::string::npos) << text;
    }

    // The ones that are followed are called what their curves call them.
    plotted.followed = {root / "a/run2/imu.csv", root / "a/run2/gps.csv"};
    plotted.export_to((root / "a/run1/live.spectra").string());
    WorkspaceData live;
    ASSERT_TRUE(Workspace::load((root / "a/run1/live.spectra").string(), live));
    EXPECT_EQ(live.followed_files, (std::vector<std::string>{"../run2/imu.csv", "gps.csv"}));

    // On another PC, and there without the first run.
    fs::rename(root / "a", root / "b");
    EXPECT_EQ(OpenedLayout((root / "b/layouts/dash.spectra").string()).first_y(1), 30.0);
    fs::remove(root / "b/run1/imu.csv");
    OpenedLayout one_run((root / "b/layouts/dash.spectra").string());
    EXPECT_EQ(one_run.session.unresolved_count(), 1u) << "the second run is not the first one";
    EXPECT_EQ(one_run.session.slots()[0].result.status, BindingStatus::Unresolved);
    fs::remove_all(root);
}

// The import options that the user chose for a file are part of its series.
TEST(LayoutSession, AFileIsReadWithItsImportOptions)
{
    const fs::path root = temp_path("import");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    write_text(root / "scope.csv", "a;b\n1;2\n3;1.234,5\nt;v\n7;1.234,5\n8;2,5\n");
    const std::string path = (root / "scope.csv").string();
    OpenedLayout      plotted;
    plotted.figure =
        plotted.registry.get(plotted.registry.register_figure(std::make_unique<Figure>()));
    const CsvOptions options{.header_line = 4, .decimal = ','};
    ASSERT_NE(plot_csv_column(plotted.figure->subplot(1, 1, 1),
                              parse_csv(path, nullptr, nullptr, options),
                              path,
                              0,
                              1),
              nullptr);
    plotted.export_to((root / "scope.spectra").string());

    OpenedLayout opened((root / "scope.spectra").string());
    ASSERT_EQ(opened.session.unresolved_count(), 0u);
    EXPECT_EQ(opened.first_y(0), 1234.5);
    EXPECT_EQ(opened.series(0).data_binding(), plotted.series(0).data_binding());
    // The same file as it reads by itself.
    ASSERT_TRUE(opened.session.rebind(0, "csv://scope.csv#a"));
    EXPECT_EQ(opened.line(0).point_count(), 5u);
    fs::remove_all(root);
}

// A layout opened with a file of another time: the plots show its data.
TEST(LayoutSession, TheViewFollowsAnotherFile)
{
    const fs::path root = temp_path("view");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const auto write_log = [&](const char* name, int t0, double scale)
    {
        std::string csv = "t,a,b,c\n";
        for (int i = 0; i < 100; ++i)
        {
            const std::string v = "," + std::to_string(scale * i);
            csv += std::to_string(t0 + i) + v + v + v + "\n";
        }
        write_text(root / name, csv);
    };
    write_log("run.csv", 1700000000, 1.0);
    write_log("later.csv", 1700005000, 1.0);
    write_log("volts.csv", 1700000000, 1000.0);

    OpenedLayout plotted;
    plotted.figure =
        plotted.registry.get(plotted.registry.register_figure(std::make_unique<Figure>()));
    CsvPlotRequest request;
    request.path   = (root / "run.csv").string();
    request.data   = std::make_shared<const CsvData>(parse_csv(request.path));
    request.y_cols = {1, 2, 3};
    request.layout = CsvPlotLayout::Subplots;
    ASSERT_EQ(plot_csv_selection(*plotted.figure, nullptr, request), 3u);
    const std::string fitted = (root / "fitted.spectra").string();
    const std::string zoomed = (root / "zoomed.spectra").string();
    plotted.export_to(fitted);
    plotted.figure->axes()[1]->xlim(1700000010.25, 1700000020.5);
    for (auto& ax : plotted.figure->axes())
        ax->ylim(5.0, 25.0);
    plotted.export_to(zoomed);
    using Limits    = std::vector<std::array<double, 4>>;
    const auto view = [](const OpenedLayout& l)
    {
        Limits out;
        for (const auto& ax : l.figure->axes())
        {
            const auto x = ax->x_limits();
            const auto y = ax->y_limits();
            out.push_back({x.min, x.max, y.min, y.max});
        }
        return out;
    };
    const auto shows = [&](const OpenedLayout& l, double x0, double x1, double y1)
    {
        for (const auto& [x_min, x_max, y_min, y_max] : view(l))
        {
            EXPECT_TRUE(x_min <= x0 && x_min > x0 - 10 && x_max >= x1 && x_max < x1 + 10)
                << std::fixed << x_min << " " << x_max;
            EXPECT_TRUE(y_min <= 0 && y_max >= y1 && y_max < y1 * 1.2) << y_min << " " << y_max;
        }
    };

    // Saved with all data in view: all of it again, also from another file.
    OpenedLayout opened(fitted);
    shows(opened, 1700000000, 1700000099, 99);
    ASSERT_EQ(opened.session.use_csv_file("run.csv", (root / "later.csv").string()), 3u);
    shows(opened, 1700005000, 1700005099, 99);

    // A zoomed view stays as it was, to the digit, while it shows something.
    const Limits zoom = {{1700000010.25, 1700000020.5, 5.0, 25.0},
                         {1700000010.25, 1700000020.5, 5.0, 25.0},
                         {1700000010.25, 1700000020.5, 5.0, 25.0}};
    OpenedLayout detail(zoomed);
    EXPECT_EQ(view(detail), zoom);
    // The same time in other units: only the values are fitted.
    ASSERT_EQ(detail.session.use_csv_file("run.csv", (root / "volts.csv").string()), 3u);
    for (const auto& [x_min, x_max, y_min, y_max] : view(detail))
    {
        EXPECT_EQ(x_min, 1700000010.25);
        EXPECT_EQ(x_max, 1700000020.5);
        EXPECT_GE(y_max, 99000.0);
    }
    ASSERT_EQ(detail.session.use_csv_file("volts.csv", (root / "later.csv").string()), 3u);
    shows(detail, 1700005000, 1700005099, 99);

    // The file of the layout is gone and another one is picked.
    fs::remove(root / "run.csv");
    for (const std::string& layout : {fitted, zoomed})
    {
        OpenedLayout empty(layout);
        ASSERT_EQ(empty.session.unresolved_count(), 3u);
        ASSERT_EQ(empty.session.use_csv_file("run.csv", (root / "later.csv").string()), 3u);
        shows(empty, 1700005000, 1700005099, 99);
    }
    fs::remove_all(root);
}

// Transforms > Scale and the like: the layout applies them to the file again.
TEST(LayoutSession, TransformedSeriesAreTransformedAgain)
{
    const fs::path root = temp_path("transforms");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    std::string csv = "t,alt\n";
    for (int i = 0; i < 16; ++i)
        csv += std::to_string(1700000000 + i) + "," + std::to_string(i * i - 50) + ".25\n";
    write_text(root / "data.csv", csv);

    OpenedLayout plotted;
    plotted.plot(root / "data.csv");
    Axes&       ax = *plotted.figure->axes()[0];
    UndoManager undo;
    OpsUndo::install(
        undo,
        {[] { return std::vector<FigureId>{1}; }, [&](FigureId) { return plotted.figure; }});
    SeriesTransformHooks hooks;
    hooks.figure_of  = [&](Axes*) { return plotted.figure; };
    const auto apply = [&](const std::string&     name,
                           TransformType          type,
                           const TransformParams& params,
                           SeriesTransformMode    mode)
    {
        SeriesTransformSpec spec;
        if (type == TransformType::Custom)
        {
            ASSERT_TRUE(make_registry_transform_spec(name, spec));
        }
        else
        {
            const DataTransform transform(type, params);
            spec.fn = [transform](const auto& x, const auto& y, auto& x_out, auto& y_out)
            { transform.apply_y(x, y, x_out, y_out); };
            spec.suffix     = name;
            spec.x_absolute = type == TransformType::FFT;
            spec.step       = transform_step(name, params);
        }
        const auto result =
            apply_series_transform({{&ax, ax.series_mut()[0].get()}}, spec, mode, &undo, hooks);
        EXPECT_EQ(result.applied, 1u) << name;
    };

    TransformParams p;
    p.scale_factor = -2.1f;
    p.offset_value = 0.3f;
    p.clamp_min    = -150.5f;
    p.clamp_max    = 60.0f;
    p.fft_db = p.fft_remove_dc = true;
    const std::string raw      = plotted.series(0).data_binding();
    apply("Scale", TransformType::Scale, p, SeriesTransformMode::Overwrite);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(plotted.series(0).data_binding(), raw);
    ASSERT_TRUE(undo.redo());
    EXPECT_NE(plotted.series(0).data_binding(), raw);
    apply("Clamp", TransformType::Clamp, p, SeriesTransformMode::Overwrite);
    apply("sqrt", TransformType::Custom, p, SeriesTransformMode::Copy);
    apply("Offset", TransformType::Offset, p, SeriesTransformMode::Copy);
    apply("Derivative", TransformType::Custom, p, SeriesTransformMode::Copy);
    apply("FFT", TransformType::FFT, p, SeriesTransformMode::NewSubplot);
    ASSERT_EQ(plotted.figure->axes().size(), 2u);

    const std::string layout = (root / "dash.spectra").string();
    plotted.export_to(layout);
    OpenedLayout opened(layout);
    EXPECT_EQ(opened.session.unresolved_count(), 0u);
    const auto samples = [](Figure& fig)
    {
        std::vector<std::pair<std::string, std::vector<double>>> out;
        for (const auto& axes : fig.axes())
            for (const auto& s : axes->series())
            {
                const auto&         line = dynamic_cast<const LineSeries&>(*s);
                std::vector<double> values;
                for (size_t i = 0; i < line.point_count(); ++i)
                {
                    values.push_back(line.x_offset() + line.x_at(i));
                    const double y = line.y_offset() + line.y_at(i);
                    values.push_back(std::isnan(y) ? -12345.0 : y);
                }
                out.emplace_back(s->label(), std::move(values));
            }
        return out;
    };
    const auto before = samples(*plotted.figure);
    const auto after  = samples(*opened.figure);
    ASSERT_EQ(before.size(), 5u);
    ASSERT_EQ(after.size(), before.size());
    for (size_t s = 0; s < before.size(); ++s)
    {
        EXPECT_EQ(after[s].first, before[s].first);
        ASSERT_EQ(after[s].second.size(), before[s].second.size()) << before[s].first;
        EXPECT_GT(before[s].second.size(), 8u) << before[s].first;
        for (size_t i = 0; i < before[s].second.size(); ++i)
            EXPECT_NEAR(after[s].second[i], before[s].second[i], 1e-3)
                << before[s].first << " " << i;
    }

    // A formula may read other series: its result is no column of the file.
    SeriesTransformSpec formula;
    formula.fn = [](const auto& x, const auto& y, auto& x_out, auto& y_out)
    {
        x_out.assign(x.begin(), x.end());
        y_out.assign(y.begin(), y.end());
    };
    formula.suffix = "y + s2_y";
    apply_series_transform({{&ax, ax.series_mut()[0].get()}},
                           formula,
                           SeriesTransformMode::Overwrite,
                           nullptr);
    EXPECT_EQ(plotted.series(0).data_binding(), "");
    fs::remove_all(root);
}

TEST(LayoutResolve, TransformsOfALogField)
{
    struct Log : UlogBindingProvider
    {
        BindingResult bind_ulog(const std::string&, const std::string& field, Series& s) override
        {
            EXPECT_EQ(field, "alt");
            dynamic_cast<LineSeries&>(s)
                .set_x(std::vector<double>{1e6, 1e6 + 1})
                .set_y(std::vector<double>{100.0, 200.0});
            return {BindingStatus::Bound, "2 points"};
        }
    } log;
    const BindingResolver resolver(nullptr, nullptr, &log);
    LineSeries            line;
    EXPECT_EQ(resolver.resolve("ulog://gps.alt?steps=Scale:2", line, 1, 0).status,
              BindingStatus::Bound);
    ASSERT_EQ(line.point_count(), 2u);
    EXPECT_EQ(line.y_offset() + line.y_at(1), 400.0);
    EXPECT_EQ(line.x_offset() + line.x_at(1), 1e6 + 1);

    // A plugin's transform that is not loaded here: not the values as if there
    // was none.
    const auto missing = resolver.resolve("ulog://gps.alt?steps=Scale:2;my filter", line, 1, 0);
    EXPECT_EQ(missing.status, BindingStatus::Unresolved);
    EXPECT_NE(missing.message.find("my filter"), std::string::npos) << missing.message;
    EXPECT_EQ(line.point_count(), 0u);
}

// An add-on fills lines only: a strip of states is read as without it.
TEST(LayoutResolve, StatesOfALogFieldBesideAnAddon)
{
    struct Px4 : UlogBindingProvider
    {
        BindingResult bind_ulog(const std::string&, const std::string&, Series& s) override
        {
            if (!dynamic_cast<LineSeries*>(&s))
                return {BindingStatus::Unresolved, "only line series can take ULog data"};
            return {BindingStatus::Bound, "of the add-on"};
        }
    } px4;
    const BindingResolver resolver(nullptr,
                                   nullptr,
                                   &px4,
                                   nullptr,
                                   [](const DataBinding&, Series&, FigureId, uint32_t)
                                   { return BindingResult{BindingStatus::Bound, "of the log"}; });
    LineSeries            line;
    StateSeries           strip;
    EXPECT_EQ(resolver.resolve("ulog://vehicle_status.nav_state", line, 1, 0).message,
              "of the add-on");
    const auto read = resolver.resolve("ulog://vehicle_status.nav_state", strip, 1, 0);
    EXPECT_EQ(read.status, BindingStatus::Bound);
    EXPECT_EQ(read.message, "of the log");
}

// An add-on knows fields over time only.
TEST(LayoutResolve, AFieldOverAnotherIsReadFromTheLogBesideAnAddon)
{
    struct Px4 : UlogBindingProvider
    {
        BindingResult bind_ulog(const std::string&, const std::string&, Series&) override
        {
            return {BindingStatus::Bound, "of the add-on"};
        }
    } px4;
    const BindingResolver resolver(nullptr,
                                   nullptr,
                                   &px4,
                                   nullptr,
                                   [](const DataBinding&, Series&, FigureId, uint32_t)
                                   { return BindingResult{BindingStatus::Bound, "of the log"}; });
    LineSeries            line;
    EXPECT_EQ(resolver.resolve("ulog://gps.lat?x=gps.lon", line, 1, 0).message, "of the log");
    EXPECT_EQ(BindingResolver(nullptr, nullptr, &px4)
                  .resolve("ulog://gps.lat?x=gps.lon", line, 1, 0)
                  .status,
              BindingStatus::Unresolved);
}

// The curves come once a log is open, whether that is opened before the layout
// or after it.
TEST(LayoutSession, ALogOpenedAfterTheLayoutFillsIt)
{
    const fs::path root = temp_path("log_layout");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path layout = root / "dash/l.spectra";
    write_layout(layout, {"ulog://gps.alt", "ulog://gps.lat", "log:///imu.x", "csv://no.csv#a"});
    {
        WorkspaceData data;
        ASSERT_TRUE(Workspace::load(layout.string(), data));
        const std::string log = (root / "logs" / "flight1.ulg").string();
        Workspace::set_layout_logs(data, {log, log}, layout.string());
        EXPECT_EQ(data.data_logs, std::vector<std::string>{"../logs/flight1.ulg"});
        ASSERT_TRUE(Workspace::save(layout.string(), data));
        WorkspaceData again;
        ASSERT_TRUE(Workspace::load(layout.string(), again));
        EXPECT_EQ(Workspace::layout_logs(again, layout.string()), std::vector<std::string>{log});
    }

    // Topics of the open log, and what their values start with.
    std::map<std::string, double> open;
    OpenedLayout                  window;
    window.session.set_log_provider(
        [&](const DataBinding& b, Series& s, FigureId, uint32_t)
        {
            const auto it = open.find(b.source);
            if (it == open.end())
                return BindingResult{BindingStatus::Unresolved, "no log with " + b.source};
            dynamic_cast<LineSeries&>(s)
                .set_x(std::vector<double>{0.0, 1.0})
                .set_y(std::vector<double>{it->second, 7.0});
            return BindingResult{BindingStatus::Bound, "read"};
        });
    window.open(layout.string());
    EXPECT_EQ(window.session.unresolved_count(), 4u);
    EXPECT_TRUE(window.session.is_visible());

    window.session.set_visible(false);
    open = {{"gps", 1.0}};
    window.session.logs_changed("/logs/a.ulg");
    window.session.poll();
    EXPECT_EQ(window.session.unresolved_count(), 2u);
    EXPECT_EQ(window.first_y(0), 1.0);
    EXPECT_EQ(window.first_y(1), 1.0);
    EXPECT_EQ(window.series(0).label().find("unresolved"), std::string::npos);
    EXPECT_FALSE(window.session.is_visible());   // closed by the user

    // The next log gives what was missing; the curves that are there stay.
    open = {{"gps", 2.0}, {"/imu", 3.0}};
    window.session.logs_changed("/logs/b.ulg");
    window.session.poll();
    EXPECT_EQ(window.session.unresolved_count(), 1u);
    EXPECT_EQ(window.first_y(0), 1.0);
    EXPECT_EQ(window.first_y(2), 3.0);

    // Picked with "Replace log...": all of them show it, also with nothing.
    open = {{"gps", 4.0}};
    window.session.use_log("/logs/c.ulg");
    window.session.logs_changed("/logs/c.ulg");
    window.session.poll();
    EXPECT_EQ(window.first_y(0), 4.0);
    EXPECT_EQ(window.first_y(1), 4.0);
    EXPECT_EQ(window.line(2).point_count(), 0u);

    // The window that asked for the log goes when nothing is missing any more.
    write_layout(layout, {"ulog://gps.alt"});
    open.clear();
    OpenedLayout asks;
    asks.session.set_log_provider(
        [&](const DataBinding&, Series&, FigureId, uint32_t) {
            return BindingResult{open.empty() ? BindingStatus::Unresolved : BindingStatus::Bound,
                                 ""};
        });
    asks.open(layout.string());
    EXPECT_TRUE(asks.session.is_visible());
    asks.session.logs_changed("/logs/a.mcap");
    asks.session.poll();
    EXPECT_TRUE(asks.session.is_visible());
    open = {{"gps", 1.0}};
    asks.session.logs_changed("/logs/a.ulg");
    asks.session.poll();
    EXPECT_FALSE(asks.session.is_visible());
    fs::remove_all(root);
}

// A layout of one log opens with any other; one that compares logs says which is which.
TEST(LayoutFile, ALogIsNamedOnlyWhereSeveralAre)
{
    const fs::path root   = temp_path("logs_of_layout");
    const fs::path layout = root / "dash/l.spectra";
    const auto source = [&](const char* name) { return (root / "logs" / name).generic_string(); };
    const auto saved  = [&](const std::vector<std::string>& bindings)
    {
        WorkspaceData data;
        data.figures.emplace_back();
        for (const std::string& binding : bindings)
            data.figures[0].series.emplace_back().binding = binding;
        keep_log_files(data, layout.string());
        return data;
    };
    const auto bindings = [](const WorkspaceData& data)
    {
        std::vector<std::string> out;
        for (const auto& series : data.figures[0].series)
            out.push_back(series.binding);
        return out;
    };
    const std::string one = "ulog://gps.alt?file=" + source("run1.ulg");
    const std::string two = "log:///imu.x?steps=Abs&file=" + source("run2.mcap");

    EXPECT_EQ(bindings(saved({one, one, "csv://a.csv#x"})),
              (std::vector<std::string>{"ulog://gps.alt", "ulog://gps.alt", "csv://a.csv#x"}));

    WorkspaceData both = saved({one, two, "ulog://gps.lat"});
    EXPECT_EQ(bindings(both),
              (std::vector<std::string>{"ulog://gps.alt?file=../logs/run1.ulg",
                                        "log:///imu.x?steps=Abs&file=../logs/run2.mcap",
                                        "ulog://gps.lat"}));
    find_log_files(both, layout.string());
    EXPECT_EQ(bindings(both), (std::vector<std::string>{one, two, "ulog://gps.lat"}));
}

// The time shift of a saved curve belongs to the log it was saved with.
TEST(LayoutSession, AnotherLogDoesNotGetTheTimeShift)
{
    const fs::path root = temp_path("log_shift");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path layout = root / "l.spectra";
    write_layout(layout, {"ulog://gps.alt"});
    WorkspaceData data;
    ASSERT_TRUE(Workspace::load(layout.string(), data));
    Workspace::set_layout_logs(data, {(root / "run1.ulg").string()}, layout.string());
    data.figures[0].series[0].time_shift = 1.7;
    ASSERT_TRUE(Workspace::save(layout.string(), data));

    for (const auto& [name, shift] : {std::pair{"run1.ulg", 1.7}, std::pair{"run2.ulg", 0.0}})
    {
        OpenedLayout window;
        window.session.set_log_provider(
            [&,
             file =
                 (root / name).generic_string()](const DataBinding&, Series& s, FigureId, uint32_t)
            {
                dynamic_cast<LineSeries&>(s)
                    .set_x(std::vector<double>{0.0, 1.0})
                    .set_y(std::vector<double>{5.0, 7.0});
                BindingResult result{BindingStatus::Bound, "read"};
                result.file = file;
                return result;
            });
        window.open(layout.string());
        EXPECT_EQ(window.session.unresolved_count(), 0u);
        EXPECT_EQ(window.series(0).time_shift(), shift) << name;
        EXPECT_EQ(window.line(0).x_offset() + window.line(0).x_at(0), shift) << name;
    }
    fs::remove_all(root);
}

// A layout that compares two logs: another one takes the place of the one that is picked.
TEST(LayoutSession, OneOfSeveralLogsIsReplaced)
{
    const fs::path root = temp_path("replace_one");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const auto source = [&](const char* name)
    { return ui::logs::log_source((root / name).string()); };
    write_layout(root / "l.spectra",
                 {"ulog://gps.alt?file=run1.ulg", "ulog://gps.alt?file=run2.ulg"});

    std::map<std::string, double> open;   // the open logs, and what their values start with
    OpenedLayout                  window;
    window.session.set_log_provider(
        [&](const DataBinding& b, Series& s, FigureId, uint32_t)
        {
            const auto it = open.find(b.file);
            if (it == open.end())
                return BindingResult{BindingStatus::Unresolved, b.file + " is not open"};
            dynamic_cast<LineSeries&>(s)
                .set_x(std::vector<double>{0.0, 1.0})
                .set_y(std::vector<double>{it->second, 7.0});
            return BindingResult{BindingStatus::Bound, "read", it->first};
        });
    open = {{source("run1.ulg"), 1.0}};
    window.open((root / "l.spectra").string());
    EXPECT_EQ(window.first_y(0), 1.0);
    EXPECT_EQ(window.session.unresolved_count(), 1u);

    // Another file for the one that is missing.
    open[source("run3.ulg")] = 3.0;
    window.session.use_log((root / "run3.ulg").string(), source("run2.ulg"));
    window.session.logs_changed((root / "run3.ulg").string());
    window.session.poll();
    EXPECT_EQ(window.session.unresolved_count(), 0u);
    EXPECT_EQ(window.first_y(0), 1.0);
    EXPECT_EQ(window.first_y(1), 3.0);
    EXPECT_EQ(window.series(1).data_binding(), "ulog://gps.alt?file=" + source("run3.ulg"));
    fs::remove_all(root);
}

// Layouts of two projects, each with its own log.csv, in one window.
TEST(LayoutSession, ASecondLayoutGetsItsOwnFile)
{
    const fs::path root = temp_path("two_layouts");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    write_text(root / "d1/log.csv", "a\n1\n");
    write_text(root / "d2/log.csv", "a\n2\n");
    write_text(root / "d3/picked.csv", "a\n3\n");
    write_text(root / "d3/log.csv", "a\n4\n");
    for (const char* folder : {"d1", "d2", "d3"})
        write_layout(root / folder / "l.spectra", {"csv://log.csv#a"});

    OpenedLayout window((root / "d1/l.spectra").string());
    EXPECT_EQ(window.first_y(0), 1.0);
    window.open((root / "d2/l.spectra").string());
    EXPECT_EQ(window.first_y(0), 2.0);
    // Nor the file that was picked for another layout.
    window.session.use_csv_file("log.csv", (root / "d3/picked.csv").string());
    window.open((root / "d3/l.spectra").string());
    EXPECT_EQ(window.first_y(0), 4.0);
    fs::remove_all(root);
}

// The new file has the name of the old one, in another folder.
TEST(LayoutSession, AReplacedCsvOfTheSameNameIsWhatIsSaved)
{
    const fs::path root = temp_path("samename");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    write_text(root / "d1/log.csv", "t,a\n0,1\n");
    write_text(root / "d2/log.csv", "t,a\n0,10\n");
    write_layout(root / "d1/first.spectra", {"csv://log.csv?x=t#a"});

    OpenedLayout first((root / "d1/first.spectra").string());
    ASSERT_EQ(first.first_y(0), 1.0);
    EXPECT_EQ(first.session.use_csv_file("log.csv", (root / "d2/log.csv").string()), 1u);
    EXPECT_EQ(first.first_y(0), 10.0);
    EXPECT_EQ(fs::path(first.file(0)), root / "d2/log.csv");

    // Next to the old file, next to the new one, and next to neither.
    fs::create_directories(root / "d3");
    for (const char* folder : {"d1", "d2", "d3"})
    {
        const std::string layout = (root / folder / "second.spectra").string();
        first.export_to(layout);
        OpenedLayout reopened(layout, {(root / "d1").string()});
        EXPECT_EQ(reopened.first_y(0), 10.0) << folder;
        EXPECT_EQ(fs::path(reopened.file(0)), root / "d2/log.csv") << folder;
        // The folder is only named where the name alone finds the other file.
        EXPECT_EQ(
            reopened.session.slots()[0].uri,
            folder == std::string("d1") ? "csv://../d2/log.csv?x=t#a" : "csv://log.csv?x=t#a");
        // And it can be exported again from there.
        reopened.export_to((root / "d3/third.spectra").string());
        EXPECT_EQ(OpenedLayout((root / "d3/third.spectra").string()).first_y(0), 10.0) << folder;
    }
    fs::remove_all(root);
}

// The name of the new file is taken by a file that other series use.
TEST(LayoutSession, AReplacedCsvIsNotMixedUpWithAnotherOfItsName)
{
    const fs::path root = temp_path("taken");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    write_text(root / "d1/a.csv", "v\n1\n");
    write_text(root / "d1/b.csv", "v\n2\n");
    write_text(root / "d2/b.csv", "v\n20\n");
    write_layout(root / "d1/first.spectra", {"csv://a.csv#v", "csv://b.csv#v"});

    OpenedLayout first((root / "d1/first.spectra").string());
    EXPECT_EQ(first.session.use_csv_file("a.csv", (root / "d2/b.csv").string()), 1u);
    EXPECT_EQ(first.session.slots()[1].uri, "csv://b.csv#v");
    EXPECT_NE(first.series(0).data_binding(), first.series(1).data_binding());
    for (const char* folder : {"d1", "d2"})
    {
        const std::string layout = (root / folder / "second.spectra").string();
        first.export_to(layout);
        OpenedLayout reopened(layout);
        EXPECT_EQ(reopened.first_y(0), 20.0) << folder;
        EXPECT_EQ(reopened.first_y(1), 2.0) << folder;
    }
    fs::remove_all(root);
}

TEST(LayoutRecent, KeepsMostRecentFirstAndCaps)
{
    // Entries are stored absolute ("/d" becomes "D:\\d" on Windows).
    auto          norm = [](const char* p) { return fs::absolute(p).lexically_normal().string(); };
    RecentLayouts r({}, 3);
    r.push("/a");
    r.push("/b");
    r.push("/c");
    r.push("/d");
    ASSERT_EQ(r.entries().size(), 3u);
    EXPECT_EQ(r.entries()[0], norm("/d"));
    r.push("/c");
    EXPECT_EQ(r.entries()[0], norm("/c"));
    EXPECT_EQ(r.entries().size(), 3u);
    r.remove("/c");
    EXPECT_EQ(r.entries()[0], norm("/d"));
    r.clear();
    EXPECT_TRUE(r.empty());
}

// Two windows, or two Spectras: each read the list at its start.
TEST(LayoutRecent, AChangeKeepsWhatAnotherWindowSaved)
{
    auto       norm = [](const char* p) { return fs::absolute(p).lexically_normal().string(); };
    const auto file = fs::temp_directory_path() / "spectra_recent_layouts_two.txt";
    fs::remove(file);
    RecentLayouts a(file.string());
    RecentLayouts b(file.string());
    a.load();
    b.load();
    a.push("/a");
    b.push("/b");
    a.push("/c");
    EXPECT_EQ(a.entries(), (std::vector<std::string>{norm("/c"), norm("/b"), norm("/a")}));
    b.remove("/a");
    RecentLayouts disk(file.string());
    ASSERT_TRUE(disk.load());
    EXPECT_EQ(disk.entries(), (std::vector<std::string>{norm("/c"), norm("/b")}));
    fs::remove(file);
}

TEST(LayoutDock, FigureIdsAreRemapped)
{
    const std::string dock =
        R"({"active":42,"root":{"id":1,"leaf":false,"dir":"h","ratio":0.5,)"
        R"("first":{"id":2,"leaf":true,"figure":42},"second":{"id":3,"leaf":true,"figure":7}}})";
    auto out = remap_dock_figures(dock,
                                  [](FigureId id) -> std::optional<FigureId>
                                  {
                                      if (id == 42)
                                          return 0;
                                      if (id == 7)
                                          return 1;
                                      return std::nullopt;
                                  });
    EXPECT_EQ(
        out,
        R"({"active":0,"root":{"id":1,"leaf":false,"dir":"h","ratio":0.5,)"
        R"("first":{"id":2,"leaf":true,"figure":0},"second":{"id":3,"leaf":true,"figure":1}}})");
    // Unknown ids are kept.
    EXPECT_EQ(remap_dock_figures(R"({"figure":5})", [](FigureId) { return std::nullopt; }),
              R"({"figure":5})");
}

TEST(LayoutDock, EveryTabOfAPaneIsRemapped)
{
    const std::string dock =
        R"({"active":2,"root":{"id":2,"leaf":true,"figure":2,"figures":[30,2,5],"active_local":1}})";
    EXPECT_EQ(
        remap_dock_figures(dock,
                           [](FigureId id) -> std::optional<FigureId>
                           { return id == 5 ? std::nullopt : std::optional<FigureId>(id + 1); }),
        R"({"active":3,"root":{"id":2,"leaf":true,"figure":3,"figures":[31,3,5],"active_local":1}})");
}

// ─── Pending topic subscriptions ────────────────────────────────────────────

TEST(TopicRegistryPending, SubscriptionBeforeDeclareIsPromoted)
{
    daemon::TopicRegistry     reg;
    daemon::TopicSubscription sub{1, 0, 5};
    EXPECT_FALSE(reg.subscribe_or_defer("imu/a", sub, nullptr, nullptr));
    EXPECT_EQ(reg.pending_count("imu/a"), 1u);
    EXPECT_FALSE(reg.subscribe_or_defer("imu/a", sub, nullptr, nullptr));   // no duplicate
    EXPECT_EQ(reg.pending_count("imu/a"), 1u);

    reg.declare("imu/a", ipc::TopicKind::Scalar2D, "", 0, 9);
    EXPECT_EQ(reg.pending_count("imu/a"), 0u);
    std::vector<daemon::TopicSubscription> subs;
    ASSERT_TRUE(reg.publish("imu/a", {1.0, 2.0}, nullptr, &subs));
    ASSERT_EQ(subs.size(), 1u);
    EXPECT_EQ(subs[0], sub);

    // Existing topic: subscribed immediately.
    daemon::TopicSubscription sub2{1, 0, 6};
    EXPECT_TRUE(reg.subscribe_or_defer("imu/a", sub2, nullptr, nullptr));

    // Pending subscriptions can be dropped before the topic exists.
    daemon::TopicSubscription sub3{2, 0, 1};
    reg.subscribe_or_defer("later", sub3, nullptr, nullptr);
    reg.unsubscribe(sub3);
    EXPECT_EQ(reg.pending_count("later"), 0u);
    reg.subscribe_or_defer("later", sub3, nullptr, nullptr);
    reg.on_series_removed(2, 1);
    EXPECT_EQ(reg.pending_count("later"), 0u);
}

// QA 2026-12: a layout saved away from its CSV opened empty (file names only).
TEST(LayoutDataDirs, SavedRelativeAndSearchedInOrder)
{
    namespace fs        = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "spectra_layout_dirs_test";
    fs::remove_all(root);
    fs::create_directories(root / "project" / "data");
    fs::create_directories(root / "project" / "layouts");
    fs::create_directories(root / "moved" / "layouts");
    const std::string data_dir = (root / "project" / "data").string();
    const std::string layout   = (root / "project" / "layouts" / "dash.spectra").string();

    WorkspaceData data;
    Workspace::make_layout(data);
    Workspace::set_layout_data_dirs(data, {data_dir, data_dir, ""}, layout);
    // The absolute folder would show everyone the user's name.
    EXPECT_TRUE(data.data_dirs.empty());
    ASSERT_EQ(data.data_dirs_rel.size(), 1u);
    EXPECT_EQ(data.data_dirs_rel[0], "../data");

    ASSERT_TRUE(Workspace::save(layout, data));
    WorkspaceData back;
    ASSERT_TRUE(Workspace::load(layout, back));
    EXPECT_EQ(back.data_dirs, data.data_dirs);
    EXPECT_EQ(back.data_dirs_rel, data.data_dirs_rel);

    // Opened where it was saved: layout folder, then the data folder (once).
    auto dirs = Workspace::layout_search_dirs(back, layout, {"/somewhere/recent", data_dir});
    ASSERT_EQ(dirs.size(), 3u);
    EXPECT_EQ(dirs[0], (root / "project" / "layouts").string());
    EXPECT_EQ(dirs[1], data_dir);
    // Search folders are normalised to the platform's separators.
    EXPECT_EQ(fs::path(dirs[2]), fs::path("/somewhere/recent"));

    // The project folder moved: the relative folder comes before the old
    // absolute one, which earlier versions wrote too.
    const std::string moved = (root / "moved" / "layouts" / "dash.spectra").string();
    back.data_dirs          = {data_dir};
    dirs                    = Workspace::layout_search_dirs(back, moved, {});
    ASSERT_EQ(dirs.size(), 3u);
    EXPECT_EQ(dirs[1], (root / "moved" / "data").string());
    EXPECT_EQ(dirs[2], data_dir);

    // A plain workspace writes neither key.
    WorkspaceData ws;
    ws.data_dirs = {"/x"};
    EXPECT_EQ(Workspace::serialize_json(ws).find("data_dirs"), std::string::npos);
    fs::remove_all(root);
}

// The window stays usable while a large file is read, and the parsed copy goes
// away once the series have their data.
TEST(LayoutSession, ALargeCsvIsReadInTheBackground)
{
    const fs::path dir = fs::temp_directory_path() / "spectra_layout_large_csv";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string path = (dir / "large.csv").string();
    std::size_t       rows = 0;
    {
        std::string text = "t,a,b\n";
        while (text.size() < FileCsvBindingProvider::BACKGROUND_BYTES)
        {
            const std::string n = std::to_string(rows++);
            text += n + "," + n + ".5,-" + n + "\n";
        }
        std::ofstream(path, std::ios::binary) << text;
    }

    FigureRegistry registry;
    const FigureId id = registry.register_figure(std::make_unique<Figure>());
    Axes&          ax = registry.get(id)->subplot(1, 1, 1);
    LayoutSession  session;
    session.set_figure_registry(&registry);
    session.csv_provider().add_search_dir(dir.string());
    LayoutOpenResult opened;
    for (const char* column : {"a", "b", "none"})
    {
        LayoutBindingSlot slot;
        slot.figure_id = id;
        slot.series    = &ax.line(std::span<const float>{}, std::span<const float>{});
        slot.label     = column;
        slot.uri       = std::string("csv://large.csv?x=t#") + column;
        slot.result    = session.resolver().resolve(slot.uri, *ax.series_mut().back(), id, 0);
        EXPECT_EQ(slot.result.status, BindingStatus::Waiting) << slot.result.message;
        opened.slots.push_back(slot);
    }
    session.adopt(std::move(opened));
    ASSERT_TRUE(session.loading().has_value());
    EXPECT_EQ(fs::path(session.loading()->path), fs::path(path));
    EXPECT_FALSE(session.is_visible());

    for (int i = 0; i < 2000 && session.loading(); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        session.poll();
    }
    ASSERT_FALSE(session.loading().has_value());
    EXPECT_EQ(session.slots()[0].result.status, BindingStatus::Bound);
    EXPECT_EQ(session.slots()[1].result.status, BindingStatus::Bound);
    EXPECT_EQ(session.slots()[2].result.status, BindingStatus::Unresolved);
    EXPECT_TRUE(session.is_visible()) << "the missing column is shown";
    const auto& b = dynamic_cast<const LineSeries&>(*ax.series()[1]);
    ASSERT_EQ(b.point_count(), rows);
    EXPECT_EQ(b.y_at(rows - 1) + b.y_offset(), -static_cast<double>(rows - 1));

    // Not in the cache any more: another binding reads the file again.
    EXPECT_FALSE(session.csv_provider().ready(path));
    while (!session.csv_provider().poll())
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    fs::remove_all(dir);
}

// On a date axis the milliseconds of a file are seconds: as plotted, also when
// the file is read again and in a layout.
TEST(ReloadCsv, MillisecondsStaySecondsOnADateAxis)
{
    const fs::path root = temp_path("reload_ms");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path file = root / "live.csv";
    write_text(file, "t,u\n1704326760000,1\n1704326761000,2\n");
    OpenedLayout plotted;
    plotted.plot(file);
    Axes&      ax   = *plotted.figure->axes()[0];
    const auto x_of = [&](size_t i)
    { return plotted.line(0).x_offset() + plotted.line(0).x_at(i); };
    Figure* const figures[] = {plotted.figure};
    const auto    data      = std::make_shared<const CsvData>(parse_csv(file.string()));

    set_x_axis_datetime(ax, true);
    ASSERT_NEAR(x_of(1), 1704326761.0, 1e-5);
    ASSERT_EQ(reload_csv(nullptr, figures, file.string(), data).series, 1u);
    EXPECT_NEAR(x_of(1), 1704326761.0, 1e-5);

    FileCsvBindingProvider csv;
    csv.add_search_dir(root.string());
    const BindingResolver resolver(nullptr, &csv);
    LineSeries            read;
    ASSERT_EQ(resolver.resolve("csv://live.csv?x=t#u", read, 1, 0, {}, &ax).status,
              BindingStatus::Bound);
    EXPECT_NEAR(read.x_offset() + read.x_at(1), 1704326761.0, 1e-5);

    set_x_axis_datetime(ax, false);
    ASSERT_EQ(reload_csv(nullptr, figures, file.string(), data).series, 1u);
    EXPECT_NEAR(x_of(1), 1.0, 1e-5);
    fs::remove_all(root);
}

// A formula of several curves has no file to be read from: the message names it.
TEST(ReloadCsv, CurvesOfNoFileAreNamed)
{
    const fs::path root = temp_path("reload_left");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path file = root / "live.csv";
    write_text(file, "t,u\n0,1\n1,2\n");
    OpenedLayout plotted;
    plotted.plot(file);
    Axes&         ax        = *plotted.figure->axes()[0];
    Figure* const figures[] = {plotted.figure};
    const auto    data      = std::make_shared<const CsvData>(parse_csv(file.string()));
    EXPECT_TRUE(reload_csv(nullptr, figures, file.string(), data).not_updated.empty());

    ax.hline(1.5f);
    ax.line().label("imu").set_data_binding("topic://imu/ax");
    ax.line().label("other").set_data_binding("csv://other.csv?x=t#u");
    ax.line().label("setpoint - u");
    ax.line().label("");
    const CsvReload done = reload_csv(nullptr, figures, file.string(), data);
    EXPECT_EQ(done.series, 1u);
    EXPECT_EQ(done.not_updated, (std::vector<std::string>{"setpoint - u", "(no name)"}));
    EXPECT_EQ(not_updated_text(done.not_updated), "\nNot updated: setpoint - u, (no name)");
    EXPECT_EQ(not_updated_text({}), "");
    fs::remove_all(root);
}

// ─── Curves that are computed from those of a file ──────────────────────────

namespace
{

using Points = std::vector<std::pair<double, double>>;
using Names  = std::vector<std::string>;

Points points(const Series& s)
{
    const auto& line = dynamic_cast<const LineSeries&>(s);
    Points      out;
    for (size_t i = 0; i < line.point_count(); ++i)
        out.emplace_back(line.x_offset() + line.x_at(i), line.y_offset() + line.y_at(i));
    return out;
}

// The columns a and b of a file, in one plot.
struct ComputedPlot
{
    explicit ComputedPlot(const std::string& name) : root(temp_path(name)), file(root / "run.csv")
    {
        config_env.set(root.string());
        write_text(file, "t,a,b\n0,1,10\n1,2,20\n");
        plotted.plot(file);
        figure = plotted.figure;
        EXPECT_NE(plot_csv_column(ax(), *read(), file.string(), 0, 2), nullptr);
        OpsUndo::install(
            undo,
            {[this] { return other ? std::vector<FigureId>{1, 2} : std::vector<FigureId>{1}; },
             [this](FigureId id) { return id == 1 ? figure : other.get(); }});
    }
    ~ComputedPlot()
    {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    std::shared_ptr<const CsvData> read(const std::string& path = {}) const
    {
        return std::make_shared<const CsvData>(parse_csv(path.empty() ? file.string() : path));
    }
    std::vector<Figure*> figures() const
    {
        return other ? std::vector<Figure*>{figure, other.get()} : std::vector<Figure*>{figure};
    }
    CsvReload reload(const std::string& text)
    {
        write_text(file, text);
        return reload_csv(&undo, figures(), file.string(), read());
    }
    Axes&   ax() { return *figure->axes_mut().at(0); }
    Series& a() { return plotted.series(0); }
    Series& b() { return plotted.series(1); }
    Series& formula(const std::string& text, Series& y)
    {
        return test::add_formula(*figure, undo, text, ax(), y);
    }

    fs::path                root;
    fs::path                file;
    test::EnvGuard          config_env{"SPECTRA_CONFIG_DIR"};
    OpenedLayout            plotted;
    std::unique_ptr<Figure> other;
    Figure*                 figure = nullptr;
    UndoManager             undo;
};

}   // namespace

TEST(ReloadComputed, FormulasGetTheNewDataInTheSameStep)
{
    ComputedPlot p("computed");
    Series&      b      = p.b();   // results are added after their source
    Series&      error  = p.formula("b - a", p.a());
    Series&      scaled = p.formula("y * 2 + 1", b);
    error.label("error").set_color(colors::red);
    error.visible(false);
    ASSERT_EQ(points(error), (Points{{0, 9}, {1, 18}}));
    const size_t steps = p.undo.undo_count();

    const CsvReload done = p.reload("t,a,b\n0,1,100\n1,2,200\n2,3,300\n");
    EXPECT_EQ(done.series, 2u);
    EXPECT_EQ(done.not_updated, Names{});
    EXPECT_EQ(points(error), (Points{{0, 99}, {1, 198}, {2, 297}}));
    EXPECT_EQ(points(scaled), (Points{{0, 201}, {1, 401}, {2, 601}}));
    EXPECT_EQ(error.label(), "error");
    EXPECT_EQ(error.color().r, colors::red.r);
    EXPECT_EQ(error.color().g, colors::red.g);
    EXPECT_FALSE(error.visible());
    EXPECT_GE(p.ax().y_limits().max, 601.0) << "all of the data was in view, and is again";

    EXPECT_EQ(p.undo.undo_count(), steps + 1);
    ASSERT_TRUE(p.undo.undo());
    EXPECT_EQ(points(error), (Points{{0, 9}, {1, 18}}));
    EXPECT_EQ(points(scaled), (Points{{0, 21}, {1, 41}}));
    ASSERT_TRUE(p.undo.redo());
    EXPECT_EQ(points(error), (Points{{0, 99}, {1, 198}, {2, 297}}));
    EXPECT_EQ(points(scaled), (Points{{0, 201}, {1, 401}, {2, 601}}));

    EXPECT_EQ(p.reload("t,a,b\n0,1,3\n").not_updated, Names{});
    EXPECT_EQ(points(error), (Points{{0, 2}}));
}

TEST(ReloadComputed, AFormulaOfAFormulaIsComputedAfterIt)
{
    ComputedPlot p("computed_twice");
    Series&      error = p.formula("b - a", p.a());
    error.label("error");
    Series& worse = p.formula("error * 10", error);
    EXPECT_EQ(p.reload("t,a,b\n0,1,5\n").not_updated, Names{});
    EXPECT_EQ(points(error), (Points{{0, 4}}));
    EXPECT_EQ(points(worse), (Points{{0, 40}}));

    // Each from the other: neither can be computed.
    ComputedFrom from = *parse_computed_from(error.computed_from());
    from.target       = worse.node_id();
    error.set_computed_from(computed_from_text(from));
    const Names both{"error", "error * 10"};
    EXPECT_EQ(p.reload("t,a,b\n0,1,6\n").not_updated, both);
    EXPECT_EQ(points(error), (Points{{0, 4}}));
    EXPECT_EQ(points(worse), (Points{{0, 40}}));
}

TEST(ReloadComputed, AFormulaKeepsItsCurvesWhateverTheyAreCalled)
{
    ComputedPlot p("computed_names");
    Series&      a     = p.a();
    Series&      error = p.formula("s1_y - a", a);
    a.label("position");
    auto& list = p.ax().series_mut();
    list.insert(list.begin(), std::make_unique<LineSeries>());
    list.front()->label("a");
    dynamic_cast<LineSeries&>(*list.front())
        .set_x(std::vector<double>{0, 1})
        .set_y(std::vector<double>{-1000, -1000});
    EXPECT_EQ(p.reload("t,a,b\n0,1,5\n1,2,7\n").not_updated, Names{"a"}) << "the new one";
    EXPECT_EQ(points(error), (Points{{0, 4}, {1, 5}}));
}

TEST(ReloadComputed, WhatCannotBeComputedIsNamedAndStays)
{
    ComputedPlot        p("computed_gone");
    Series&             b      = p.b();
    Series&             of_a   = p.formula("a * 3", p.a());
    Series&             edited = p.formula("b * 2", b);
    SeriesTransformSpec negate;
    ASSERT_TRUE(make_registry_transform_spec("Negate", negate));
    SeriesTransformHooks hooks;
    hooks.figure_of = [&](Axes*) { return p.figure; };
    apply_series_transform({{&p.ax(), &edited}},
                           negate,
                           SeriesTransformMode::Overwrite,
                           &p.undo,
                           hooks);
    edited.label("edited");
    Series& broken = p.formula("b * 4", b);
    auto    from   = *parse_computed_from(broken.computed_from());
    from.formula   = "nothing(b";
    broken.set_computed_from(computed_from_text(from));
    Series& kept = p.formula("b * 5", b);

    auto& list = p.ax().series_mut();
    list.erase(list.begin());   // a
    const auto done = p.reload("t,a,b\n0,1,50\n");
    EXPECT_EQ(std::set<std::string>(done.not_updated.begin(), done.not_updated.end()),
              (std::set<std::string>{"a * 3", "edited", "b * 4"}));
    EXPECT_EQ(points(of_a), (Points{{0, 3}, {1, 6}}));
    EXPECT_EQ(points(edited), (Points{{0, -20}, {1, -40}}));
    EXPECT_EQ(points(broken), (Points{{0, 40}, {1, 80}}));
    EXPECT_EQ(points(kept), (Points{{0, 250}}));
}

TEST(ReloadComputed, CombinedCurvesAndTimeShifts)
{
    ComputedPlot p("computed_combined");
    Series&      a = p.a();
    Series&      b = p.b();
    Series& mean   = test::add_combined(*p.figure, p.undo, SeriesCombineOp::Mean, p.ax(), {&a, &b});
    Series& twice  = p.formula("y * 2", a);
    EXPECT_EQ(p.reload("t,a,b\n0,1,3\n1,2,6\n").not_updated, Names{});
    EXPECT_EQ(points(mean), (Points{{0, 2}, {1, 4}}));
    a.time_shift(5.0);
    b.time_shift(5.0);
    EXPECT_EQ(p.reload("t,a,b\n0,1,5\n1,2,8\n").not_updated, Names{});
    EXPECT_EQ(points(mean), (Points{{5, 3}, {6, 5}}));
    EXPECT_EQ(points(twice), (Points{{5, 2}, {6, 4}}));
}

TEST(ReloadComputed, AMovedResultIsNoLongerWhereTheFormulaPutsIt)
{
    ComputedPlot      p("computed_moved");
    Series&           error = p.formula("b - a", p.a());
    const std::string was   = error.computed_from();
    set_time_shift(&p.undo, shift_group(p.figures(), error), 3.0);
    EXPECT_EQ(error.computed_from(), "");
    ASSERT_TRUE(p.undo.undo());
    EXPECT_EQ(error.computed_from(), was);
    ASSERT_TRUE(p.undo.redo());
    EXPECT_EQ(p.reload("t,a,b\n0,1,5\n").not_updated, Names{"b - a"});
    EXPECT_EQ(points(error), (Points{{3, 9}, {4, 18}}));
}

TEST(ReloadComputed, MillisecondsOnADateAxis)
{
    ComputedPlot      p("computed_dates");
    const std::string text = "t,a,b\n1704326760000,1,2\n1704326761000,3,5\n";
    p.reload(text);
    Series&    slope = p.formula("deriv(y)", p.a());
    const auto was   = points(slope);
    Series&    apart = test::add_formula(*p.figure,
                                      p.undo,
                                      "a * 2",
                                      p.ax(),
                                      p.a(),
                                      SeriesTransformMode::NewSubplot);
    const auto left  = points(apart);
    set_x_axis_datetime(p.ax(), true);
    EXPECT_EQ(p.reload(text).not_updated, Names{"a * 2"}) << "its plot is in milliseconds";
    EXPECT_EQ(points(apart), left);
    ASSERT_EQ(points(slope).size(), 2u);
    EXPECT_NEAR(points(slope)[1].first, 1704326761.0, 1e-5);
    EXPECT_NEAR(points(slope)[1].second, was[1].second, 1e-9);
}

TEST(ReloadComputed, AnotherFileAndAnotherFigure)
{
    ComputedPlot p("computed_replaced");
    p.other           = std::make_unique<Figure>();
    Axes&   elsewhere = p.other->subplot(1, 1, 1);
    Series& error     = p.formula("b - a", p.a());
    auto&   moved     = elsewhere.line(std::vector<double>{0, 1}, std::vector<double>{9, 18});
    moved.label("moved").set_computed_from(
        computed_from_in(error.computed_from(), *p.figure, *p.other));
    const size_t steps = p.undo.undo_count();

    const fs::path next = p.root / "next.csv";
    write_text(next, "t,a,b\n0,1,7\n");
    const auto done =
        replace_csv(&p.undo, p.figures(), p.file.string(), next.string(), p.read(next.string()));
    EXPECT_EQ(done.series, 2u);
    EXPECT_EQ(done.not_updated, Names{});
    EXPECT_EQ(points(error), (Points{{0, 6}}));
    EXPECT_EQ(points(moved), (Points{{0, 6}}));
    EXPECT_EQ(p.undo.undo_count(), steps + 1);
    ASSERT_TRUE(p.undo.undo());
    EXPECT_EQ(points(error), (Points{{0, 9}, {1, 18}}));
    EXPECT_EQ(points(moved), (Points{{0, 9}, {1, 18}}));
}

TEST(ReloadComputed, AReopenedFigureComputesItsFormulas)
{
    ComputedPlot p("computed_saved");
    Series&      b = p.b();
    p.formula("b - a", p.a()).label("error");
    p.formula("y * 2", b).label("twice");
    const auto reopen = [&](Figure& figure)
    {
        std::ostringstream os(std::ios::binary);
        EXPECT_TRUE(FigureSerializer::save(os, *p.figure));
        std::istringstream is(os.str(), std::ios::binary);
        EXPECT_TRUE(FigureSerializer::load(is, figure));
    };
    const auto reload = [&](Figure& figure)
    {
        Figure* const figures[] = {&figure};
        return reload_csv(nullptr, figures, p.file.string(), p.read());
    };
    const auto named = [](const Figure& figure, const std::string& name) -> Series&
    {
        for (const auto& s : figure.axes()[0]->series())
            if (s->label() == name)
                return *s;
        throw std::runtime_error(name);
    };
    write_text(p.file, "t,a,b\n0,1,5\n");
    Figure reopened;
    reopen(reopened);
    EXPECT_EQ(reload(reopened).not_updated, Names{});
    EXPECT_EQ(points(named(reopened, "error")), (Points{{0, 4}}));
    EXPECT_EQ(points(named(reopened, "twice")), (Points{{0, 10}}));

    // A file of a version that did not save how they were computed.
    named(*p.figure, "twice").set_computed_from({});
    // And one whose curve is gone: another one may get its number.
    auto& list = p.ax().series_mut();
    list.erase(list.begin());
    Figure without;
    reopen(without);
    EXPECT_EQ(named(without, "error").computed_from(), "");
    const auto done = reload(without).not_updated;
    EXPECT_EQ(std::set<std::string>(done.begin(), done.end()),
              (std::set<std::string>{"error", "twice"}));
    EXPECT_EQ(points(named(without, "error")), (Points{{0, 9}, {1, 18}}));
}

// Seconds in one column, nanoseconds in another.
TEST(LayoutSession, AnXFormulaIsSavedAndComputedAgain)
{
    const fs::path root = temp_path("xformula");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path file = root / "imu.csv";
    write_text(file, "stamp.sec,stamp.nanosec,ax\n100,250000000,1\n100,750000000,2\n");
    const std::string formula = "stamp_sec + stamp_nanosec / 1e9";

    OpenedLayout plotted;
    plotted.figure =
        plotted.registry.get(plotted.registry.register_figure(std::make_unique<Figure>()));
    std::string   error;
    const CsvData data = csv_with_x_formula(parse_csv(file.string()), formula, "Time (s)", &error);
    ASSERT_EQ(error, "");
    Axes& ax = plotted.figure->subplot(1, 1, 1);
    ASSERT_NE(plot_csv_column(ax, data, file.string(), 3, 2), nullptr);
    const auto x_of = [](OpenedLayout& in, size_t i)
    { return in.line(0).x_offset() + in.line(0).x_at(i); };
    EXPECT_DOUBLE_EQ(x_of(plotted, 1), 100.75);
    EXPECT_EQ(ax.xlabel(), "Time (s)");
    const auto binding = parse_data_binding(plotted.series(0).data_binding());
    ASSERT_TRUE(binding);
    EXPECT_EQ(binding->x_formula, formula);
    EXPECT_EQ(binding->x_field, "");
    // The computed column is not in the file: nothing to find it by.
    EXPECT_EQ(csv_column_binding(data, file.string(), 0, 3), "");

    plotted.export_to((root / "imu.spectra").string());
    OpenedLayout opened((root / "imu.spectra").string());
    ASSERT_EQ(opened.session.unresolved_count(), 0u);
    EXPECT_DOUBLE_EQ(x_of(opened, 0), 100.25);
    EXPECT_DOUBLE_EQ(x_of(opened, 1), 100.75);
    EXPECT_DOUBLE_EQ(opened.first_y(0), 1.0);

    // The file has more rows now.
    write_text(file, "stamp.sec,stamp.nanosec,ax\n5,500000000,1\n6,0,2\n7,0,3\n");
    Figure* const figures[] = {plotted.figure};
    const auto    again     = std::make_shared<const CsvData>(parse_csv(file.string()));
    EXPECT_EQ(reload_csv(nullptr, figures, file.string(), again).series, 1u);
    ASSERT_EQ(plotted.line(0).point_count(), 3u);
    EXPECT_DOUBLE_EQ(x_of(plotted, 0), 5.5);

    // Another recording, without one of the columns.
    write_text(root / "imu.csv", "stamp.sec,ax\n5,1\n");
    OpenedLayout other((root / "imu.spectra").string());
    ASSERT_EQ(other.session.unresolved_count(), 1u);
    EXPECT_NE(other.session.slots().at(0).result.message.find("stamp_nanosec"), std::string::npos)
        << other.session.slots().at(0).result.message;
    fs::remove_all(root);
}

TEST(LayoutSession, AnXFormulaWithAWordIsSavedAndComputedAgain)
{
    const fs::path root = temp_path("xformula_word");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path file = root / "oven.csv";
    write_text(file, "t,state,v\n0,RAMP,1\n1,STABLE,2\n2,STABLE,3\n");
    const std::string formula = "state == \"STABLE\" && t != 2 ? t : nan";

    OpenedLayout plotted;
    plotted.figure =
        plotted.registry.get(plotted.registry.register_figure(std::make_unique<Figure>()));
    std::string   error;
    const CsvData data = csv_with_x_formula(parse_csv(file.string()), formula, "", &error);
    ASSERT_EQ(error, "");
    Axes& ax = plotted.figure->subplot(1, 1, 1);
    ASSERT_NE(plot_csv_column(ax, data, file.string(), 3, 2), nullptr);
    plotted.export_to((root / "oven.spectra").string());

    OpenedLayout opened((root / "oven.spectra").string());
    ASSERT_EQ(opened.session.unresolved_count(), 0u);
    const auto binding = parse_data_binding(opened.series(0).data_binding());
    ASSERT_TRUE(binding);
    EXPECT_EQ(binding->x_formula, formula);
    EXPECT_EQ(opened.figure->axes()[0]->xlabel(), ax.xlabel());
    ASSERT_EQ(opened.line(0).point_count(), 3u);
    EXPECT_TRUE(std::isnan(opened.line(0).x_at(0)));
    EXPECT_DOUBLE_EQ(opened.line(0).x_offset() + opened.line(0).x_at(1), 1.0);
    EXPECT_TRUE(std::isnan(opened.line(0).x_at(2)));

    // A run that is not stable yet is the same kind of file.
    write_text(file, "t,state,v\n0,RAMP,5\n");
    Figure* const figures[] = {plotted.figure};
    const auto    again     = std::make_shared<const CsvData>(parse_csv(file.string()));
    const auto    done      = reload_csv(nullptr, figures, file.string(), again);
    EXPECT_EQ(done.series, 1u) << done.failed;
    EXPECT_EQ(plotted.line(0).point_count(), 1u);
    fs::remove_all(root);
}

TEST(LayoutResolve, AnXFormulaReadsDatesAsTheyWereRead)
{
    FakeCsv csv;
    csv.files["log.csv"] = parse_csv_text("day,ms,v\n01/02/2024,500,1\n02/02/2024,0,2\n");
    const CsvData& data  = csv.files["log.csv"];
    ASSERT_TRUE(data.ambiguous_date(0));
    ASSERT_EQ(data.date_order(0), CsvDateOrder::MonthFirst);
    std::string   error;
    const CsvData day_first =
        csv_with_x_formula(csv_with_date_order(data, 0, CsvDateOrder::DayFirst),
                           "day + ms / 1e3",
                           "",
                           &error);
    ASSERT_EQ(error, "");
    const std::string uri = csv_column_binding(day_first, "log.csv", 3, 2);
    EXPECT_EQ(uri, "csv://log.csv?xformula=day + ms / 1e3&dates=dmy#v");

    const BindingResolver resolver(nullptr, &csv);
    LineSeries            line;
    ASSERT_EQ(resolver.resolve(uri, line, 1, 0).status, BindingStatus::Bound);
    EXPECT_DOUBLE_EQ(line.x_offset() + line.x_at(0), day_first.columns[3][0]);
    EXPECT_DOUBLE_EQ(line.x_offset() + line.x_at(0), 1706745600.5) << "1 February";
}

// The file is written again while its columns are plotted.
TEST(ReloadCsv, CurvesGetTheNewDataAsOneStep)
{
    const fs::path root = temp_path("reload");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path file = root / "live.csv";
    write_text(file, "t,u,v\n0,1,10\n1,2,20\n");
    write_text(root / "other.csv", "t,u\n0,7\n1,8\n");

    OpenedLayout plotted;
    plotted.plot(file);
    Axes& ax = *plotted.figure->axes()[0];
    ASSERT_NE(plot_csv_column(ax, parse_csv(file.string()), file.string(), 0, 2), nullptr);
    plotted.plot(root / "other.csv");
    ax.auto_fit();
    plotted.series(0).label("speed").set_color(colors::red);
    UndoManager undo;
    OpsUndo::install(
        undo,
        {[] { return std::vector<FigureId>{1}; }, [&](FigureId) { return plotted.figure; }});

    Figure* const figures[] = {plotted.figure};
    EXPECT_EQ(count_csv_series(figures, file.string()), 2u);
    write_text(file, "t,u\n0,3\n1,4\n2,50\n");
    const auto      data = std::make_shared<const CsvData>(parse_csv(file.string()));
    const CsvReload done = reload_csv(&undo, figures, file.string(), data);

    // u has its three rows and its looks; v is no longer in the file.
    EXPECT_EQ(done.series, 1u);
    EXPECT_NE(done.failed.find("v"), std::string::npos) << done.failed;
    ASSERT_EQ(plotted.line(0).point_count(), 3u);
    EXPECT_DOUBLE_EQ(plotted.line(0).y_offset() + plotted.line(0).y_at(2), 50.0);
    EXPECT_EQ(plotted.series(0).label(), "speed");
    EXPECT_EQ(plotted.series(0).color().r, colors::red.r);
    EXPECT_EQ(plotted.series(0).color().g, colors::red.g);
    EXPECT_EQ(plotted.line(1).point_count(), 2u);
    EXPECT_DOUBLE_EQ(plotted.first_y(1), 10.0);
    EXPECT_DOUBLE_EQ(plotted.first_y(2), 7.0) << "another file";
    EXPECT_EQ(ax.series().size(), 3u);
    EXPECT_GE(ax.y_limits().max, 50.0) << "the whole curve was in view, and is again";

    ASSERT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(plotted.line(0).point_count(), 2u);
    EXPECT_DOUBLE_EQ(plotted.first_y(0), 1.0);
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(plotted.line(0).point_count(), 3u);

    // A part zoomed in on stays.
    ax.xlim(0.5, 1.5);
    ax.ylim(0.0, 5.0);
    reload_csv(&undo, figures, file.string(), data);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 1.5);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 5.0);
    fs::remove_all(root);
}

// A layout made when the names in a comment were not read calls the columns by
// their number.
TEST(ReloadCsv, ColumnNumbersFindTheColumnsOfAFileWithNamesInAComment)
{
    const fs::path file = temp_path("comment_names");
    write_text(file, "# time,speed\n0,3\n1,4\n2,5\n");
    const CsvData data = parse_csv(file.string());
    ASSERT_EQ(data.headers, (std::vector<std::string>{"time", "speed"}));
    const auto missing = [&](const std::string& query)
    { return missing_in_csv(data, *parse_data_binding("csv://a.csv?" + query)); };
    EXPECT_EQ(missing("x=Column 1#Column 2"), "");
    EXPECT_EQ(missing("x=time#speed"), "");
    EXPECT_EQ(missing("xformula=Column_1 * 2#Column 2"), "");
    EXPECT_NE(missing("x=Column 1#Column 3"), "");
    EXPECT_NE(missing_in_csv(parse_csv_text("time,speed\n0,1\n"),
                             *parse_data_binding("csv://a.csv?x=Column 1#Column 2")),
              "")
        << "a header row was always read";
    fs::remove(file);
}

// A curve from a sheet of a workbook comes from that sheet again, whichever is
// read first, and so does one from an array file.
TEST(ReloadCsv, EachCurveComesFromItsTable)
{
    const auto rows = [](int v)
    {
        std::string out;
        for (int r = 1; r <= 2; ++r)
            out += "<row><c><v>" + std::to_string(r) + "</v></c><c><v>" + std::to_string(v * r)
                   + "</v></c></row>";
        return out;
    };
    const test::TableFile file("book.xlsx",
                               test::xlsx({{"Run 1", rows(10)}, {"Run; 100%", rows(100)}}));
    const std::string     path = file.path();
    Figure                fig({.width = 640, .height = 480});
    Axes&                 ax     = fig.subplot(1, 1, 1);
    const CsvData         first  = parse_csv(path);
    const CsvData         second = parse_csv(path, nullptr, nullptr, {.table = "Run; 100%"});
    LineSeries*           a      = plot_csv_column(ax, first, path, 0, 1);
    LineSeries*           b      = plot_csv_column(ax, second, path, 0, 1);
    ASSERT_NE(a, nullptr) << first.error;
    ASSERT_NE(b, nullptr) << second.error;

    file.write(test::xlsx({{"Run 1", rows(11)}, {"Run; 100%", rows(110)}}));
    Figure* const   figures[] = {&fig};
    const CsvReload done =
        reload_csv(nullptr, figures, path, std::make_shared<const CsvData>(parse_csv(path)));
    EXPECT_EQ(done.series, 2u) << done.failed;
    EXPECT_EQ(a->y_offset() + a->y_at(1), 22.0);
    EXPECT_EQ(b->y_offset() + b->y_at(1), 220.0);
    ASSERT_EQ(done.other_tables.size(), 1u) << "for its entry in the Data panel";
    EXPECT_EQ(done.other_tables[0]->options.table, "Run; 100%");

    // A layout that is opened reads them through its bindings.
    FileCsvBindingProvider provider;
    const BindingResolver  resolver(nullptr, &provider);
    LineSeries             line;
    const BindingResult    bound = resolver.resolve(b->data_binding(), line, 0, 0);
    EXPECT_EQ(bound.status, BindingStatus::Bound) << bound.message;
    EXPECT_EQ(line.y_offset() + line.y_at(1), 220.0);

    // Not in the file any more: said, not taken from another sheet.
    file.write(test::xlsx({{"Run 1", rows(12)}, {"Run 2", rows(120)}}));
    const CsvReload gone =
        reload_csv(nullptr, figures, path, std::make_shared<const CsvData>(parse_csv(path)));
    EXPECT_EQ(gone.series, 1u);
    EXPECT_NE(gone.failed.find("no sheet \"Run; 100%\""), std::string::npos) << gone.failed;
    EXPECT_EQ(b->y_offset() + b->y_at(1), 220.0);
}

// Replace File...: today's log in the plots of yesterday's.
TEST(ReplaceCsv, EveryCurveOfTheFileShowsTheNewOneAsOneStep)
{
    const fs::path root = temp_path("replace");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path one = root / "run1.csv";
    const fs::path two = root / "run2.csv";
    write_text(one, "t,u,v\n0,1,10\n1,2,20\n");
    write_text(two, "v,t,u\n30,1000,3\n40,1001,4\n50,1002,5\n");
    write_text(root / "other.csv", "t,u\n0,7\n1,8\n");

    OpenedLayout plotted;
    plotted.plot(one);
    Axes& ax = *plotted.figure->axes()[0];
    ASSERT_NE(plot_csv_column(ax, parse_csv(one.string()), one.string(), 0, 2), nullptr);
    plotted.plot(root / "other.csv");
    plotted.series(0).label("speed").set_color(colors::red);
    // As a curve is called next to one of another file.
    plotted.series(1).label("v (run1)");
    ax.auto_fit();
    UndoManager undo;
    OpsUndo::install(
        undo,
        {[] { return std::vector<FigureId>{1}; }, [&](FigureId) { return plotted.figure; }});
    const std::string before = plotted.series(1).data_binding();
    const std::string other  = plotted.series(2).data_binding();

    Figure* const   figures[] = {plotted.figure};
    const auto      data      = std::make_shared<const CsvData>(parse_csv(two.string()));
    const CsvReload done      = replace_csv(&undo, figures, one.string(), two.string(), data);
    EXPECT_EQ(done.series, 2u);
    EXPECT_EQ(done.kept, 0u);
    EXPECT_EQ(done.failed, "");
    ASSERT_EQ(plotted.line(0).point_count(), 3u);
    EXPECT_DOUBLE_EQ(plotted.first_y(0), 3.0);
    EXPECT_DOUBLE_EQ(plotted.first_y(1), 30.0) << "by its name, not its place in the file";
    EXPECT_DOUBLE_EQ(plotted.line(0).x_offset() + plotted.line(0).x_at(0), 1000.0);
    EXPECT_EQ(plotted.series(0).label(), "speed");
    EXPECT_EQ(plotted.series(0).color().r, colors::red.r);
    EXPECT_EQ(plotted.series(1).label(), "v (run2)");
    EXPECT_EQ(plotted.series(1).data_binding(), in_folder_of(before, two));
    EXPECT_DOUBLE_EQ(plotted.first_y(2), 7.0) << "another file";
    EXPECT_EQ(plotted.series(2).data_binding(), other);
    EXPECT_GE(ax.x_limits().max, 1002.0);
    EXPECT_EQ(count_csv_series(figures, one.string()), 0u);
    EXPECT_EQ(count_csv_series(figures, two.string()), 2u);

    ASSERT_EQ(undo.undo_count(), 1u);
    EXPECT_EQ(undo.undo_description(), "Replace run1.csv with run2.csv");
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(plotted.line(1).point_count(), 2u);
    EXPECT_DOUBLE_EQ(plotted.first_y(1), 10.0);
    EXPECT_EQ(plotted.series(1).data_binding(), before);
    EXPECT_EQ(plotted.series(1).label(), "v (run1)");
    EXPECT_LT(ax.x_limits().max, 10.0);
    ASSERT_TRUE(undo.redo());
    EXPECT_DOUBLE_EQ(plotted.first_y(1), 30.0);
    EXPECT_EQ(plotted.series(1).data_binding(), in_folder_of(before, two));
    EXPECT_EQ(plotted.series(1).label(), "v (run2)");
    fs::remove_all(root);
}

TEST(ReplaceCsv, AStripShowsTheWordsOfTheNewFile)
{
    const fs::path root = temp_path("replace_states");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path one = root / "run1.csv";
    const fs::path two = root / "run2.csv";
    write_text(one, "t,state\n0,OK\n1,WARN\n");
    write_text(two, "t,state\n0,WARN\n1,FAULT\n5,OK\n");

    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ASSERT_NE(plot_csv_signal(ax, parse_csv(one.string()), one.string(), 0, 1), nullptr);
    UndoManager undo;
    OpsUndo::install(undo,
                     {[] { return std::vector<FigureId>{1}; }, [&](FigureId) { return &fig; }});
    Figure* const   figures[] = {&fig};
    const auto      data      = std::make_shared<const CsvData>(parse_csv(two.string()));
    const CsvReload done      = replace_csv(&undo, figures, one.string(), two.string(), data);
    EXPECT_EQ(done.series, 1u);
    EXPECT_EQ(done.failed, "");
    const auto strip = [&]() -> const StateSeries&
    { return dynamic_cast<const StateSeries&>(*ax.series()[0]); };
    ASSERT_EQ(strip().point_count(), 3u);
    EXPECT_EQ(strip().name_at(1), "FAULT");
    EXPECT_GE(ax.x_limits().max, 5.0);
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(strip().point_count(), 2u);
    EXPECT_EQ(strip().name_at(1), "WARN");
    fs::remove_all(root);
}

TEST(ReplaceCsv, ACurveWhoseColumnIsMissingStaysAsItIs)
{
    const fs::path root = temp_path("replace_missing");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path one = root / "run1.csv";
    const fs::path two = root / "run2.csv";
    write_text(one, "t,u,v\n0,1,10\n1,2,20\n");
    write_text(two, "t,u\n0,3\n1,4\n2,5\n");

    OpenedLayout plotted;
    plotted.plot(one);
    Axes& ax = *plotted.figure->axes()[0];
    ASSERT_NE(plot_csv_column(ax, parse_csv(one.string()), one.string(), 0, 2), nullptr);
    const std::string before    = plotted.series(1).data_binding();
    Figure* const     figures[] = {plotted.figure};
    const auto        data      = std::make_shared<const CsvData>(parse_csv(two.string()));
    const CsvReload   done      = replace_csv(nullptr, figures, one.string(), two.string(), data);
    EXPECT_EQ(done.series, 1u);
    EXPECT_EQ(done.kept, 1u);
    EXPECT_NE(done.failed.find("v"), std::string::npos) << done.failed;
    EXPECT_DOUBLE_EQ(plotted.first_y(0), 3.0);
    EXPECT_EQ(plotted.line(1).point_count(), 2u);
    EXPECT_DOUBLE_EQ(plotted.first_y(1), 10.0);
    EXPECT_EQ(plotted.series(1).data_binding(), before);
    EXPECT_EQ(plotted.series(1).label(), "v");
    fs::remove_all(root);
}

// The shift lined the old run up with others.  The same file read again keeps it.
TEST(ReplaceCsv, AnotherFileDoesNotGetTheTimeShift)
{
    const fs::path root = temp_path("replace_shift");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path one   = root / "run1.csv";
    const fs::path two   = root / "run2.csv";
    const fs::path three = root / "run3.csv";
    for (const fs::path& file : {one, two, three})
        write_text(file, "t,u\n0,1\n1,2\n");
    OpenedLayout plotted;
    plotted.plot(one);
    plotted.plot(three);
    plotted.figure->axes()[0]->xlabel("Time (s)");
    plotted.series(0).time_shift(1.7);
    plotted.series(1).time_shift(-4.0);
    UndoManager undo;
    OpsUndo::install(
        undo,
        {[] { return std::vector<FigureId>{1}; }, [&](FigureId) { return plotted.figure; }});
    Figure* const figures[] = {plotted.figure};
    const auto    read      = [](const fs::path& file)
    { return std::make_shared<const CsvData>(parse_csv(file.string())); };

    EXPECT_EQ(reload_csv(&undo, figures, one.string(), read(one)).shift, "");
    EXPECT_EQ(plotted.series(0).time_shift(), 1.7);
    EXPECT_DOUBLE_EQ(plotted.line(0).x_offset() + plotted.line(0).x_at(0), 1.7);

    const CsvReload done = replace_csv(&undo, figures, one.string(), two.string(), read(two));
    EXPECT_EQ(done.shift, "+1.70 s");
    EXPECT_EQ(plotted.series(0).time_shift(), 0.0);
    EXPECT_EQ(plotted.line(0).x_offset() + plotted.line(0).x_at(0), 0.0);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(plotted.series(0).time_shift(), 1.7);
    EXPECT_DOUBLE_EQ(plotted.line(0).x_offset() + plotted.line(0).x_at(0), 1.7);

    // One that is on a plot already has its own.
    replace_csv(&undo, figures, one.string(), three.string(), read(three));
    EXPECT_EQ(plotted.series(0).time_shift(), -4.0);
    fs::remove_all(root);
}

TEST(ReplaceCsv, AZoomedViewStaysOnlyWhereItShowsTheNewData)
{
    const fs::path root = temp_path("replace_view");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const auto write_run = [&](const char* name, int t0)
    {
        std::string csv = "t,u\n";
        for (int i = 0; i < 100; ++i)
            csv += std::to_string(t0 + i) + "," + std::to_string(i) + "\n";
        write_text(root / name, csv);
    };
    write_run("run1.csv", 0);
    write_run("run2.csv", 5);
    write_run("run3.csv", 5000);
    OpenedLayout plotted;
    plotted.plot(root / "run1.csv");
    Axes& ax = *plotted.figure->axes()[0];
    ax.xlim(20.0, 30.0);
    ax.ylim(10.0, 40.0);
    Figure* const figures[] = {plotted.figure};
    const auto    replace   = [&](const char* from, const char* to)
    {
        const std::string path = (root / to).string();
        return replace_csv(nullptr,
                           figures,
                           (root / from).string(),
                           path,
                           std::make_shared<const CsvData>(parse_csv(path)))
            .series;
    };
    ASSERT_EQ(replace("run1.csv", "run2.csv"), 1u);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 20.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 40.0);
    // Another day: nothing of it is at 20 to 30 s.
    ASSERT_EQ(replace("run2.csv", "run3.csv"), 1u);
    EXPECT_GE(ax.x_limits().max, 5000.0);
    fs::remove_all(root);
}

// 1/2 is 1 February in the first file, whose other dates say so; the second one
// could be read either way.
TEST(ReplaceCsv, DatesAreReadAsInTheOldFile)
{
    const fs::path root = temp_path("replace_dates");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path one = root / "jan.csv";
    const fs::path two = root / "feb.csv";
    write_text(one, "when,u\n30/01/2024,1\n31/01/2024,2\n");
    write_text(two, "when,u\n01/02/2024,3\n02/02/2024,4\n");
    OpenedLayout plotted;
    plotted.plot(one);
    Figure* const figures[] = {plotted.figure};
    const CsvData was       = parse_csv(one.string());
    ASSERT_EQ(replace_csv(nullptr,
                          figures,
                          one.string(),
                          two.string(),
                          std::make_shared<const CsvData>(parse_csv(two.string())),
                          &was)
                  .series,
              1u);
    const auto x_of = [&](size_t i)
    { return plotted.line(0).x_offset() + plotted.line(0).x_at(i); };
    EXPECT_NEAR(x_of(1) - x_of(0), 86400.0, 1e-6) << "a day apart, not a month";
    fs::remove_all(root);
}

// The Data Bindings window lists what is plotted from CSV files without a layout,
// and does not keep the old file after another one took its place elsewhere.
TEST(LayoutSession, BindingsFollowTheFigures)
{
    const fs::path root = temp_path("follow");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const fs::path one = root / "run1.csv";
    const fs::path two = root / "run2.csv";
    write_text(one, "t,u\n0,1\n1,2\n");
    write_text(two, "t,u\n0,3\n1,4\n");
    write_layout(root / "dash.spectra", {"csv://run1.csv?x=t#u"});

    OpenedLayout opened((root / "dash.spectra").string());
    ASSERT_EQ(opened.session.slots().size(), 1u);
    opened.session.follow_figures();
    ASSERT_EQ(opened.session.slots().size(), 1u);
    EXPECT_EQ(opened.session.slots()[0].uri, "csv://run1.csv?x=t#u") << "nothing changed";

    UndoManager undo;
    OpsUndo::install(
        undo,
        {[] { return std::vector<FigureId>{1}; }, [&](FigureId) { return opened.figure; }});
    Figure* const figures[] = {opened.figure};
    const auto    data      = std::make_shared<const CsvData>(parse_csv(two.string()));
    ASSERT_EQ(replace_csv(&undo, figures, one.string(), two.string(), data).series, 1u);
    opened.session.follow_figures();
    ASSERT_EQ(opened.session.slots().size(), 1u);
    EXPECT_EQ(opened.session.slots()[0].uri, opened.series(0).data_binding());
    EXPECT_NE(opened.session.slots()[0].uri.find("run2.csv"), std::string::npos);
    EXPECT_EQ(opened.session.slots()[0].result.status, BindingStatus::Bound);
    ASSERT_TRUE(undo.undo());
    opened.session.follow_figures();
    EXPECT_NE(opened.session.slots()[0].uri.find("run1.csv"), std::string::npos);
    ASSERT_TRUE(undo.redo());
    opened.session.follow_figures();
    EXPECT_EQ(fs::path(opened.file(0)), two);

    // Exported after that, it opens with the new file and names no folder of ours.
    const std::string again = (root / "again.spectra").string();
    opened.export_to(again);
    const std::string json = read_file(again);
    EXPECT_NE(json.find("csv://run2.csv?x=t#u"), std::string::npos) << json;
    EXPECT_EQ(json.find(root.filename().string()), std::string::npos) << json;
    OpenedLayout reopened(again);
    EXPECT_EQ(reopened.session.unresolved_count(), 0u);
    EXPECT_DOUBLE_EQ(reopened.first_y(0), 3.0);

    OpenedLayout plotted;
    EXPECT_FALSE(plotted.session.has_bindings());
    plotted.plot(one);
    EXPECT_TRUE(plotted.session.has_bindings());
    plotted.session.follow_figures();
    ASSERT_EQ(plotted.session.slots().size(), 1u);
    EXPECT_EQ(plotted.session.slots()[0].label, "u");
    EXPECT_EQ(plotted.session.unresolved_count(), 0u);

    // Those on a right axis too.
    Axes& right = plotted.figure->axes()[0]->twinx();
    ASSERT_NE(plot_csv_column(right, parse_csv(two.string()), two.string(), 0, 1), nullptr);
    plotted.session.follow_figures();
    EXPECT_EQ(plotted.session.slots().size(), 2u);
    fs::remove_all(root);
}

// `spectra --layout dash.spectra today.csv`
TEST(CsvMatch, FilesAreMatchedByTheColumnsTheLayoutReads)
{
    const fs::path root = temp_path("match");
    write_text(root / "speed.csv", "t,speed,unused\n0,1,2\n");
    write_text(root / "power.csv", "t,volts,amps\n0,1,2\n");
    write_text(root / "both.csv", "t,volts,amps,speed\n0,1,2,3\n");
    write_text(root / "volts.csv", "t,volts\n0,1\n");
    write_text(root / "text.csv", "name\nx\n");
    const auto                     in = [&](const char* name) { return (root / name).string(); };
    const std::vector<std::string> bindings{"csv://old_a.csv?x=t#speed",
                                            "csv://old_b.csv?x=t#volts",
                                            "csv://old_b.csv?x=t#amps",
                                            "topic://imu#ax",
                                            ""};
    const auto                     pairs = [&](const std::vector<std::string>& files)
    {
        std::map<std::string, std::string> out;
        for (const CsvMatch& m : match_csv_files(bindings, files))
            out[m.source] = fs::path(m.file).filename().string() + m.missing;
        return out;
    };
    using Pairs = std::map<std::string, std::string>;

    EXPECT_EQ(pairs({in("speed.csv")}), (Pairs{{"old_a.csv", "speed.csv"}}));
    EXPECT_EQ(pairs({in("power.csv"), in("speed.csv")}),
              (Pairs{{"old_a.csv", "speed.csv"}, {"old_b.csv", "power.csv"}}));
    // both.csv fits either one, and leaves the one that speed.csv needs.
    EXPECT_EQ(pairs({in("both.csv"), in("speed.csv")}),
              (Pairs{{"old_a.csv", "speed.csv"}, {"old_b.csv", "both.csv"}}));
    // Better than nothing, and what is missing is told.
    EXPECT_EQ(pairs({in("volts.csv")}), (Pairs{{"old_b.csv", "volts.csvno column 'amps'"}}));
    EXPECT_EQ(pairs({in("text.csv"), in("not_there.csv")}), Pairs{});
    fs::remove_all(root);
}

// `spectra --layout dash.spectra today.xlsx`: the sheets that the layout reads.
TEST(CsvMatch, TheTableOfTheLayoutHasToFit)
{
    const auto sheet = [](const std::string& name)
    {
        return "<row><c t=\"inlineStr\"><is><t>t</t></is></c><c t=\"inlineStr\"><is><t>" + name
               + "</t></is></c></row><row><c><v>1</v></c><c><v>2</v></c></row>";
    };
    const test::TableFile book("new.xlsx",
                               test::xlsx({{"Run 1", sheet("volts")}, {"Run 2", sheet("speed")}}));
    const auto            fits = [&](const char* binding)
    { return match_csv_files({binding}, {book.path()}).size() == 1; };
    EXPECT_TRUE(fits("csv://old.xlsx?x=t&read=table:Run 2#speed"));
    EXPECT_TRUE(fits("csv://old.xlsx?x=t&read=table:Run 1#volts"));
    EXPECT_FALSE(fits("csv://old.xlsx?read=table:Run 1#speed"));
}

TEST(CsvMatch, AFileOfTheSameNameComesFirst)
{
    const fs::path root = temp_path("match_name");
    write_text(root / "left.csv", "t,u\n0,1\n");
    write_text(root / "right.csv", "t,u\n0,1\n");
    write_text(root / "new.csv", "t,u\n0,1\n");
    const std::vector<std::string> bindings{"csv://left.csv?x=t#u", "csv://right.csv?x=t#u"};
    const auto                     matches =
        match_csv_files(bindings, {(root / "new.csv").string(), (root / "left.csv").string()});
    ASSERT_EQ(matches.size(), 2u);
    EXPECT_EQ(fs::path(matches[0].file).filename(), "left.csv");
    EXPECT_EQ(fs::path(matches[1].file).filename(), "new.csv");
    fs::remove_all(root);
}

// The matches are put in place one by one: the name of a file is free by then.
TEST(CsvMatch, AFileThatIsASourceTooComesAfterItsOwnMatch)
{
    const fs::path root = temp_path("match_order");
    write_text(root / "b.csv", "t,u\n0,1\n");
    write_text(root / "c.csv", "t,u,v\n0,1,2\n");
    const std::string              b = (root / "b.csv").generic_string();
    const std::vector<std::string> bindings{"csv://" + (root / "a.csv").generic_string() + "?x=t#u",
                                            "csv://" + b + "?x=t#u",
                                            "csv://" + b + "?x=t#v"};
    const auto                     matches =
        match_csv_files(bindings, {(root / "b.csv").string(), (root / "c.csv").string()});
    ASSERT_EQ(matches.size(), 2u);
    EXPECT_EQ(matches[0].source, b);
    EXPECT_EQ(fs::path(matches[0].file).filename(), "c.csv");
    EXPECT_EQ(fs::path(matches[1].file).filename(), "b.csv");
    fs::remove_all(root);
}

// A formula names its columns too, and the files may be long.
TEST(CsvMatch, FormulasAndLongFiles)
{
    const fs::path root = temp_path("match_long");
    std::string    rows = "sec,nsec,u\n";
    for (int i = 0; i < 60000; ++i)
        rows += std::to_string(i) + ",5,1\n";
    write_text(root / "long.csv", rows);
    write_text(root / "short.csv", "sec,u\n0,1\n");
    const std::vector<std::string> bindings{"csv://old.csv?xformula=sec + nsec / 1e9#u"};
    const auto                     fits = match_csv_files(bindings, {(root / "long.csv").string()});
    ASSERT_EQ(fits.size(), 1u);
    EXPECT_EQ(fits[0].missing, "");
    EXPECT_TRUE(match_csv_files(bindings, {(root / "short.csv").string()}).empty());

    // Its first rows do not have all words of a text column.
    write_text(root / "states.csv", "t,state,u\n0,RAMP,1\n");
    const auto stable =
        match_csv_files({"csv://old.csv?xformula=state %3D%3D \"STABLE\" %3F t : nan#u"},
                        {(root / "states.csv").string()});
    ASSERT_EQ(stable.size(), 1u);
    EXPECT_EQ(stable[0].missing, "");
    fs::remove_all(root);
}

TEST(CsvMatch, TheLayoutNamesTheNewFiles)
{
    WorkspaceData data;
    auto&         figure    = data.figures.emplace_back();
    figure.custom_tab_title = "run1";
    const auto add          = [&](const char* name, const char* binding)
    {
        auto& s   = figure.series.emplace_back();
        s.name    = name;
        s.binding = binding;
    };
    add("alt (run1)", "csv://run1.csv?x=t#alt");
    add("alt (base)", "csv://base.csv?x=t#alt");
    add("Height", "csv://run1.csv?x=t#alt");
    data.followed_files = {"base.csv", "run1.csv"};
    use_csv_matches(data, {{"run1.csv", "/data/run2.csv"}});
    EXPECT_EQ(data.followed_files, (std::vector<std::string>{"base.csv", "/data/run2.csv"}));
    EXPECT_EQ(figure.custom_tab_title, "run2");
    EXPECT_EQ(figure.series[0].name, "alt (run2)");
    EXPECT_EQ(figure.series[0].binding, "csv:///data/run2.csv?x=t#alt");
    EXPECT_EQ(figure.series[1].name, "alt (base)");
    EXPECT_EQ(figure.series[1].binding, "csv://base.csv?x=t#alt");
    EXPECT_EQ(figure.series[2].name, "Height");
    EXPECT_EQ(figure.series[2].binding, "csv:///data/run2.csv?x=t#alt");
}

// Tabs that got a number because they are of one file, and one that the user named.
TEST(CsvMatch, TheLayoutNamesNumberedTabsAfterTheNewFile)
{
    WorkspaceData data;
    const auto    add = [&](const char* title, const char* file)
    {
        auto& figure            = data.figures.emplace_back();
        figure.custom_tab_title = title;
        for (const char* field : {"#v", "#w"})
            figure.series.emplace_back().binding = std::string("csv://") + file + "?x=t" + field;
    };
    add("heater", "heater.csv");
    add("heater (2)", "heater.csv");
    add("heater cold (2)", "heater.csv");
    add("run2", "other.csv");
    add("pump", "pump.csv");
    add("fan", "fan.csv");
    use_csv_matches(data,
                    {{"heater.csv", "/data/run2.csv"},
                     {"pump.csv", "/data/fan.csv"},
                     {"fan.csv", "/data/pump.csv"}});
    std::vector<std::string> titles;
    for (const auto& figure : data.figures)
        titles.push_back(figure.custom_tab_title);
    EXPECT_EQ(titles,
              (std::vector<
                  std::string>{"run2 (2)", "run2 (3)", "heater cold (2)", "run2", "fan", "pump"}));
}

// The curves of logs are named otherwise than their fields: "gps/alt", "/imu/x", "roll".
TEST(CsvMatch, TheLayoutNamesTheNewLogs)
{
    WorkspaceData data;
    auto&         figure = data.figures.emplace_back();
    const auto    add    = [&](const char* name, const char* binding)
    {
        auto& s   = figure.series.emplace_back();
        s.name    = name;
        s.binding = binding;
    };
    add("/imu/x (one)", "log:///imu.x?file=/d/one.mcap");
    add("/imu/x (two)", "log:///imu.x?file=/d/two.mcap");
    add("Shaking (g)", "log:///imu.y?file=/d/one.mcap");
    use_csv_matches(data, {{"/d/one.mcap", "/n/today.mcap"}});
    EXPECT_EQ(figure.series[0].name, "/imu/x (today)");
    EXPECT_EQ(figure.series[0].binding, "log:///imu.x?file=/n/today.mcap");
    EXPECT_EQ(figure.series[1].name, "/imu/x (two)");
    EXPECT_EQ(figure.series[2].name, "Shaking (g)") << "a name of the user's";
}

TEST(LayoutSession, FilesThatTheLayoutDoesNotTakeAreOpenedAfterIt)
{
    const fs::path root = temp_path("given");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    write_text(root / "today.csv", "t,u\n0,3\n1,4\n");
    write_text(root / "else.csv", "a,b\n0,1\n");
    LayoutSession            session;
    FigureRegistry           registry;
    std::vector<std::string> events;
    session.set_figure_registry(&registry);
    session.set_open_handler(
        [&](const std::string& path)
        {
            for (const CsvMatch& m : session.match_given_files({"csv://old.csv?x=t#u"}))
                events.push_back("take " + fs::path(m.file).filename().string());
            events.push_back("open " + path);
            return true;
        });
    session.set_spare_file_handler(
        [&](const std::string& path)
        { events.push_back("spare " + fs::path(path).filename().string()); });
    session.request_open("dash.spectra",
                         {(root / "else.csv").string(), (root / "today.csv").string()});
    session.poll();
    EXPECT_EQ(events,
              (std::vector<std::string>{"take today.csv", "open dash.spectra", "spare else.csv"}));
    EXPECT_TRUE(session.match_given_files({"csv://old.csv?x=t#u"}).empty()) << "once";
    fs::remove_all(root);
}

TEST(LayoutFile, AStripOfStatesComesBackFromTheLayout)
{
    const fs::path root = temp_path("states_layout");
    fs::create_directories(root);
    write_text(root / "run.csv", "t,state\n0,OK\n1,WARN\n2,OK\n");
    auto  fig = std::make_unique<Figure>();
    Axes& ax  = fig->subplot(1, 1, 1);
    ASSERT_NE(plot_csv_signal(ax,
                              parse_csv((root / "run.csv").string()),
                              (root / "run.csv").string(),
                              0,
                              1),
              nullptr);
    const WorkspaceData saved = Workspace::capture({fig.get()}, 0, "dark", false, 0.0f, true);
    auto                built = Workspace::build_layout_figure(saved.figures.at(0));
    ASSERT_NE(built, nullptr);
    ASSERT_EQ(built->axes().at(0)->series().size(), 1u);
    auto* strip = dynamic_cast<StateSeries*>(built->axes()[0]->series()[0].get());
    ASSERT_NE(strip, nullptr);
    EXPECT_EQ(strip->label(), "state");
    FileCsvBindingProvider csv;
    csv.add_search_dir(root.string());
    BindingResolver resolver(nullptr, &csv);
    const auto      r = resolver.resolve(strip->data_binding(), *strip, 1, 0);
    ASSERT_EQ(r.status, BindingStatus::Bound) << r.message;
    EXPECT_EQ(strip->name_at(1), "WARN");
    fs::remove_all(root);
}

// spectra --layout flight.spectra today.ulg today.csv
TEST(LayoutSession, GivenLogsAreFoundForTheLayout)
{
    const fs::path root = temp_path("given_logs");
    test::EnvGuard config_env("SPECTRA_CONFIG_DIR");
    config_env.set(root.string());
    const std::string        log = (root / "today.ulg").string();
    LayoutSession            session;
    FigureRegistry           registry;
    std::vector<std::string> spare;
    session.set_figure_registry(&registry);
    session.set_open_handler(
        [&](const std::string&)
        {
            EXPECT_TRUE(session.match_given_files({"csv://old.csv#u"}).empty());
            const std::vector<std::string> old{"ulog://gps.alt?file=/d/old.ulg"};
            for (const bool take : {false, true})
            {
                const auto found = session.match_given_logs(old, take);
                EXPECT_EQ(found.size(), 1u);
                if (!found.empty())
                {
                    EXPECT_EQ(found[0].source, "/d/old.ulg");
                    EXPECT_EQ(found[0].file, ui::logs::log_source(log));
                }
            }
            EXPECT_TRUE(session.match_given_logs(old, true).empty()) << "taken";
            return true;
        });
    session.set_spare_file_handler([&](const std::string& path) { spare.push_back(path); });
    session.request_open("dash.spectra", {log});
    session.poll();
    EXPECT_TRUE(spare.empty());
    fs::remove_all(root);
}
