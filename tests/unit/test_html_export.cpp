// Interactive HTML export (io/html_export.cpp): what the page holds, that texts and
// the policy keep it harmless and offline, and, where Google Chrome is installed,
// that the viewer runs and makes the ticks and readouts of the app.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/axis_scale.hpp"
#include "core/axis_text_style.hpp"
#include "core/axis_ticks.hpp"
#include "core/datetime_ticks.hpp"
#include "core/state_strips.hpp"
#include "core/text_metrics.hpp"
#include "core/time_zone.hpp"
#include "draw/axes_frame.hpp"
#include "draw/marked_ranges.hpp"
#include "draw/state_bands.hpp"
#include "io/html_export.hpp"
#include "io/vector_scene.hpp"
#include "ui/overlay/readout_format.hpp"

namespace spectra
{
namespace
{

namespace fs = std::filesystem;

constexpr double NaN    = std::numeric_limits<double>::quiet_NaN();
constexpr float  NaNf   = std::numeric_limits<float>::quiet_NaN();
constexpr char   EVIL[] = "</script><img src=x onerror=alert(1)>\"'&{\\";

// ─── A small JSON reader ────────────────────────────────────────────────────

struct Value
{
    double                       number = 0.0;
    bool                         null   = false;
    std::string                  text;
    std::vector<Value>           items;
    std::map<std::string, Value> fields;

    bool         has(const std::string& key) const { return fields.contains(key); }
    const Value& operator[](const std::string& key) const
    {
        static const Value none;
        const auto         it = fields.find(key);
        return it == fields.end() ? none : it->second;
    }
    const Value& operator[](size_t i) const
    {
        static const Value none;
        return i < items.size() ? items[i] : none;
    }
    size_t size() const { return items.size(); }
};

class Reader
{
   public:
    explicit Reader(std::string_view s) : s_(s) {}
    Value read()
    {
        Value v = value();
        ok_     = ok_ && at_ == s_.size();
        return v;
    }
    bool ok() const { return ok_; }

   private:
    char next() { return at_ < s_.size() ? s_[at_++] : fail(); }
    char fail()
    {
        ok_ = false;
        at_ = s_.size();
        return '\0';
    }
    bool take(char c)
    {
        if (at_ >= s_.size() || s_[at_] != c)
            return false;
        ++at_;
        return true;
    }
    Value value()
    {
        Value v;
        if (take('{'))
        {
            if (take('}'))
                return v;
            do
            {
                if (!take('"'))
                    fail();
                std::string key = string();
                if (!take(':') || v.fields.contains(key))
                    fail();
                v.fields[key] = value();
            } while (ok_ && take(','));
            if (!take('}'))
                fail();
        }
        else if (take('['))
        {
            if (take(']'))
                return v;
            do
                v.items.push_back(value());
            while (ok_ && take(','));
            if (!take(']'))
                fail();
        }
        else if (take('"'))
            v.text = string();
        else if (s_.substr(at_, 4) == "null")
        {
            at_ += 4;
            v.null = true;
        }
        else
        {
            const std::string digits(s_.substr(at_, 40));
            char*             end = nullptr;
            v.number              = std::strtod(digits.c_str(), &end);
            if (end == digits.c_str())
                fail();
            at_ += static_cast<size_t>(end - digits.c_str());
        }
        return v;
    }
    std::string string()
    {
        std::string out;
        while (ok_)
        {
            char c = next();
            if (c == '"')
                break;
            if (static_cast<unsigned char>(c) < 0x20)
                fail();
            if (c != '\\')
            {
                out += c;
                continue;
            }
            c = next();
            if (c == 'u')
            {
                const int code = std::stoi(std::string(s_.substr(at_, 4)), nullptr, 16);
                at_ += 4;
                if (code < 0x80)
                    out += static_cast<char>(code);
                else
                    out += std::format("[{:x}]", code);
            }
            else
                out += c;
        }
        return out;
    }

    std::string_view s_;
    size_t           at_ = 0;
    bool             ok_ = true;
};

size_t count_of(std::string_view text, std::string_view needle)
{
    size_t n = 0;
    for (size_t at = text.find(needle); at != std::string_view::npos;
         at        = text.find(needle, at + needle.size()))
        ++n;
    return n;
}

struct Page
{
    explicit Page(Figure& fig, const HtmlExtras& extras = {}, const SvgExportHost& host = {})
    {
        fig.compute_layout();
        html = html_export_to_string(fig, default_svg_style_for(fig), host, extras);
        const std::string open  = "<script type=\"application/json\" id=\"figure\">";
        const size_t      begin = html.find(open);
        const size_t      end   = html.find("</script>", begin);
        EXPECT_NE(begin, std::string::npos);
        EXPECT_NE(end, std::string::npos);
        Reader reader(
            std::string_view(html).substr(begin + open.size(), end - begin - open.size()));
        json = reader.read();
        EXPECT_TRUE(reader.ok()) << "the figure is not valid JSON";
    }

    const Value& plot(size_t i = 0) const { return json["plots"][i]; }
    const Value& series(size_t i = 0, const char* side = "left") const
    {
        return plot()[side]["series"][i];
    }
    const Value* part(const Value& series, std::string_view kind) const
    {
        for (const Value& p : series["parts"].items)
            if (p["k"].text == kind)
                return &p;
        return nullptr;
    }

    std::vector<uint8_t> bytes(const Value& index) const
    {
        const std::string&   text = json["data"][static_cast<size_t>(index.number)].text;
        std::vector<uint8_t> out;
        uint32_t             bits  = 0;
        int                  count = 0;
        for (const char c : text)
        {
            const int v = c >= 'A' && c <= 'Z'   ? c - 'A'
                          : c >= 'a' && c <= 'z' ? c - 'a' + 26
                          : c >= '0' && c <= '9' ? c - '0' + 52
                          : c == '+'             ? 62
                          : c == '/'             ? 63
                                                 : -1;
            if (v < 0)
                break;
            bits = bits << 6 | static_cast<uint32_t>(v);
            count += 6;
            if (count >= 8)
            {
                count -= 8;
                out.push_back(static_cast<uint8_t>(bits >> count & 0xFF));
            }
        }
        return out;
    }
    // The numbers of a column, as the viewer reads them.
    std::vector<double> column(const Value& ref) const
    {
        const std::vector<uint8_t> raw = bytes(ref[0]);
        std::vector<double>        out;
        if (ref[1].number == 8)
        {
            out.resize(raw.size() / 8);
            std::memcpy(out.data(), raw.data(), out.size() * 8);
            return out;
        }
        std::vector<float> f(raw.size() / 4);
        std::memcpy(f.data(), raw.data(), f.size() * 4);
        for (const float v : f)
            out.push_back(v + ref[2].number);
        return out;
    }
    std::string remarks() const
    {
        std::string all;
        for (const Value& r : json["remarks"].items)
            all += r.text + "\n";
        return all;
    }

    std::string html;
    Value       json;
};

std::vector<float> ramp(size_t n)
{
    std::vector<float> v(n);
    std::iota(v.begin(), v.end(), 0.0f);
    return v;
}

// ─── A page that does no harm ───────────────────────────────────────────────

TEST(HtmlExport, TextsCannotBecomeMarkup)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    fig.suptitle(EVIL);
    ax.title(EVIL);
    ax.xlabel(EVIL);
    ax.ylabel(EVIL);
    ax.line(ramp(3), ramp(3)).label(EVIL);
    ax.text(1.0, 1.0, EVIL);
    ax.bar({EVIL, "b"}, std::vector<float>{1.0f, 2.0f});
    HtmlExtras extras;
    extras.notes.push_back({.axes = 0, .x = 1.0, .y = 1.0, .lines = {EVIL}});
    const Page page(fig, extras);

    // The figure and the viewer, and nothing that a text brought.
    EXPECT_EQ(count_of(page.html, "<script"), 2u);
    EXPECT_EQ(count_of(page.html, "</script"), 2u);
    EXPECT_EQ(count_of(page.html, "<img"), 0u);
    EXPECT_EQ(count_of(page.html, "onerror"),
              count_of(page.html, "\\u003cimg src=x onerror=alert(1)\\u003e")
                  + 1 /* of the window's title */);
    // They arrive as they were.
    EXPECT_EQ(page.json["title"].text, EVIL);
    EXPECT_EQ(page.plot()["title"].text, EVIL);
    EXPECT_EQ(page.plot()["x"]["label"].text, EVIL);
    EXPECT_EQ(page.series()["name"].text, EVIL);
    EXPECT_EQ(page.plot()["left"]["texts"][0]["t"].text, EVIL);
    EXPECT_EQ(page.plot()["notes"][0]["lines"][0].text, EVIL);
    EXPECT_EQ(page.series(1)["catx"]["names"][0][1].text, EVIL);
}

TEST(HtmlExport, BytesThatAreNotTextDoNotBreakThePage)
{
    Figure fig({.width = 400, .height = 300});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.title("a\xff\x01\n\xe2\x80\xa8"
             "b");
    const Page page(fig);
    // As everywhere in the app, such a byte is read as Latin-1.
    EXPECT_EQ(page.plot()["title"].text, "a\xc3\xbf\x01\n[2028]b");
}

TEST(HtmlExport, NothingIsLoadedFromAnywhere)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(3), ramp(3)).label("a");
    const Page page(fig);
    for (const char* word : {"http:",
                             "https:",
                             "//cdn",
                             "@import",
                             "url(",
                             "<link",
                             "<iframe",
                             "fetch(",
                             "XMLHttpRequest",
                             "import(",
                             "WebSocket",
                             "sendBeacon",
                             "localStorage",
                             "document.cookie",
                             "innerHTML",
                             "eval("})
        EXPECT_EQ(count_of(page.html, word), 0u) << word;
    EXPECT_EQ(count_of(page.html, "http-equiv=\"Content-Security-Policy\""), 1u);
    EXPECT_EQ(count_of(page.html, "default-src 'none'"), 1u);
    EXPECT_EQ(count_of(page.html, "unsafe-inline"), 0u);
    // Browsers take the hash of the script with Unix line ends.
    EXPECT_EQ(page.html.find('\r'), std::string::npos);
}

// ─── What is in it ──────────────────────────────────────────────────────────

TEST(HtmlExport, HoldsTheDataAndTheAxes)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(2, 1, 1);
    ax.line(std::vector<float>{0.0f, 1.0f, NaNf, 3.0f}, std::vector<float>{5.0f, NaNf, 7.0f, 8.0f})
        .label("speed")
        .width(3.0f);
    ax.title("Title");
    ax.xlabel("X");
    ax.xlim(10.0, -2.0);   // reversed
    ax.ylim(0.5, 9.5);
    auto& low = fig.subplot(2, 1, 2);
    low.yscale(ScaleType::Log10);
    low.ylim(1.0, 1000.0);
    low.xaxis_datetime(true);
    const Page page(fig);

    EXPECT_EQ(page.json["rows"].number, 2.0);
    ASSERT_EQ(page.json["plots"].size(), 2u);
    EXPECT_EQ(page.plot()["title"].text, "Title");
    EXPECT_EQ(page.plot()["x"]["min"].number, 10.0);
    EXPECT_EQ(page.plot()["x"]["max"].number, -2.0);
    EXPECT_EQ(page.plot()["left"]["y"]["min"].number, 0.5);
    EXPECT_EQ(page.plot(1)["left"]["y"]["scale"].text, "log10");
    EXPECT_EQ(page.plot(1)["x"]["time"].number, 1.0);

    const Value* line = page.part(page.series(), "line");
    ASSERT_NE(line, nullptr);
    EXPECT_EQ((*line)["w"].number, 4.0);
    const auto x = page.column((*line)["x"]);
    const auto y = page.column((*line)["y"]);
    ASSERT_EQ(x.size(), 4u);
    ASSERT_EQ(y.size(), 4u);
    EXPECT_EQ(x[3], 3.0);
    EXPECT_EQ(y[0], 5.0);
    EXPECT_TRUE(std::isnan(x[2]));
    EXPECT_TRUE(std::isnan(y[1]));
    EXPECT_EQ(page.remarks(), "");
}

TEST(HtmlExport, TimesKeepTheirMicroseconds)
{
    std::vector<double> t;
    std::vector<double> v;
    for (int i = 0; i < 100; ++i)
    {
        t.push_back(1.8e9 + i * 1.000001);
        v.push_back(100000.0 + i * 0.001);
    }
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(t, v);
    ax.xaxis_datetime(true);
    const Page page(fig);
    const auto x = page.column(page.series()["pts"]["x"]);
    const auto y = page.column(page.series()["pts"]["y"]);
    ASSERT_EQ(x.size(), t.size());
    for (size_t i = 0; i < t.size(); ++i)
    {
        EXPECT_NEAR(x[i], t[i], 1e-6);
        EXPECT_NEAR(y[i], v[i], 1e-9);
    }
}

TEST(HtmlExport, TheRightAxisHasItsOwnSeriesAndRange)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(3), ramp(3)).label("left");
    auto& right = ax.twinx();
    right.line(ramp(3), ramp(3)).label("right");
    right.ylabel("Right");
    right.ylim(-5.0, 5.0);
    const Page page(fig);
    ASSERT_EQ(page.plot()["left"]["series"].size(), 1u);
    ASSERT_EQ(page.plot()["right"]["series"].size(), 1u);
    EXPECT_EQ(page.series(0, "right")["name"].text, "right");
    EXPECT_EQ(page.plot()["right"]["y"]["label"].text, "Right");
    EXPECT_EQ(page.plot()["right"]["y"]["min"].number, -5.0);
    const Value& rows = page.plot()["legend"]["rows"];
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[1]["side"].number, 1.0);
}

// Whoever gets the page could show them again: it is the page of the figure without them.
TEST(HtmlExport, HiddenCurvesAreNotInThePage)
{
    const auto page_of = [](bool with_hidden, bool with_shown)
    {
        Figure fig({.width = 800, .height = 600});
        auto&  ax    = fig.subplot(1, 1, 1);
        auto&  right = ax.twinx();
        // The palette goes by the place of a series.
        const auto shown = [&](Axes& a, const char* name)
        {
            if (with_shown)
                a.line(ramp(5), ramp(5)).label(name).color(Color{1.0f, 0.0f, 0.0f, 1.0f});
        };
        const auto hide = [](Series& s) { s.label("secret").visible(false); };
        if (with_hidden)
        {
            hide(ax.line(ramp(7), ramp(7)));
            hide(ax.scatter(ramp(7), ramp(7)));
        }
        shown(ax, "first");
        if (with_hidden)
        {
            hide(ax.bar({"secret a", "secret b"}, std::vector<float>{1.0f, 2.0f}));
            hide(ax.states(std::vector<double>{0.0, 2.0},
                           std::vector<std::string>{"secret on", "secret off"}));
            hide(ax.shapes().text(1.0f, 1.0f, "secret text"));
            // Long enough for a remark below the figure.
            hide(ax.line(ramp(HTML_MAX_POINTS + 1), ramp(HTML_MAX_POINTS + 1)));
            hide(right.line(ramp(7), ramp(7)));
        }
        shown(ax, "second");
        shown(right, "third");
        ax.xlim(0.0, 4.0);
        ax.ylim(0.0, 4.0);
        right.ylim(0.0, 8.0);
        return Page(fig);
    };
    for (const bool with_shown : {true, false})
    {
        SCOPED_TRACE(with_shown);
        const Page page = page_of(true, with_shown);
        EXPECT_EQ(count_of(page.html, "secret"), 0u);
        EXPECT_EQ(page.remarks(), "");
        EXPECT_EQ(page.plot()["left"]["series"].size(), with_shown ? 2u : 0u);
        EXPECT_EQ(page.plot()["legend"]["rows"].size(), with_shown ? 3u : 0u);
        // Not EXPECT_EQ, which would print both pages.
        EXPECT_TRUE(page.html == page_of(false, with_shown).html);
    }
}

// The window shows them as long as the curve is there; they have its name and a value.
TEST(HtmlExport, DataTipsOfHiddenCurvesAreNotInThePage)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(3), ramp(3)).label("shown");
    ax.line(ramp(3), ramp(3)).label("hidden").visible(false);
    auto& right = ax.twinx();
    right.line(ramp(3), ramp(3)).label("hidden").visible(false);
    right.line(ramp(3), ramp(3)).label("shown");
    HtmlExtras extras;
    const auto tip = [&](std::string text, bool on_right, int series)
    { extras.notes.push_back({.right = on_right, .lines = {std::move(text)}, .series = series}); };
    tip("left shown", false, 0);
    tip("left hidden", false, 1);
    tip("right hidden", true, 0);
    tip("right shown", true, 1);
    tip("a note", false, -1);
    const Page               page(fig, extras);
    std::vector<std::string> texts;
    for (const Value& note : page.plot()["notes"].items)
        texts.push_back(note["lines"][0].text);
    EXPECT_EQ(texts, (std::vector<std::string>{"left shown", "right shown", "a note"}));
}

TEST(HtmlExport, EveryKindOfSeriesHasShapesAndReadouts)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.bar({"one", "two"}, std::vector<float>{3.0f, -4.0f}).label("bars");
    ax.histogram(std::vector<float>{1.0f, 1.5f, 2.0f, 2.0f, 7.0f}, 5).label("bins");
    ax.box_plot().add_box(1.0f, std::vector<float>{1, 2, 3, 4, 5, 50}).label("boxes");
    ax.violin().add_violin(2.0f, std::vector<float>{1, 2, 3, 4, 5}).label("violins");
    ax.stem(ramp(3), ramp(3)).label("stems");
    ax.band(ramp(3), ramp(3), std::vector<float>{4, 5, 6}).label("band");
    ax.scatter(ramp(3), ramp(3)).label("dots");
    ax.hline(2.0).label("limit");
    ax.imshow(ramp(6), 3, 2).label("image");
    const std::vector<float> hill = {0, 1, 0, 1, 4, 1, 0, 1, 0};
    ax.contour(hill, 3, 3).label("contour");
    ax.shapes().rect(0.0f, 0.0f, 2.0f, 1.0f).label("shapes");
    const Page page(fig);

    const auto& series = page.plot()["left"]["series"].items;
    ASSERT_EQ(series.size(), 11u);
    for (const Value& s : series)
        EXPECT_GT(s["parts"].size(), 0u) << s["name"].text;
    EXPECT_EQ(page.remarks(), "");

    // Bars: a box to point at, with the value, and the names under them.
    const Value& bars = series[0];
    EXPECT_EQ(bars["catx"]["names"][1][1].text, "two");
    EXPECT_EQ(page.column(bars["boxes"]["y0"]).at(1), -4.0);
    EXPECT_EQ(bars["boxes"]["rows"][1]["n"].text, "Value");
    EXPECT_EQ(page.column(bars["boxes"]["rows"][1]["v"]).at(0), 3.0);
    EXPECT_EQ(page.column(series[1]["boxes"]["x0"]).size(), 5u);
    // The outlier is the greatest value of its box.
    EXPECT_EQ(page.column(series[2]["boxes"]["rows"][1]["v"]).at(0), 50.0);
    // A reference line has one coordinate.
    EXPECT_EQ(series[7]["pts"]["only"].text, "y");
    const Value* image = page.part(series[8], "image");
    ASSERT_NE(image, nullptr);
    EXPECT_EQ((*image)["cols"].number, 3.0);
    EXPECT_EQ(page.column((*image)["v"]).at(5), 5.0);
}

TEST(HtmlExport, EmptyAndSingleSampleFigures)
{
    Figure empty({.width = 400, .height = 300});
    EXPECT_EQ(Page(empty).json["plots"].size(), 0u);

    Figure bare({.width = 400, .height = 300});
    bare.subplot(1, 1, 1).line();
    EXPECT_EQ(Page(bare).plot()["left"]["series"].size(), 1u);

    Figure one({.width = 400, .height = 300});
    one.subplot(1, 1, 1).line(std::vector<float>{2.0f}, std::vector<float>{3.0f});
    const Page page(one);
    EXPECT_LT(page.plot()["x"]["min"].number, page.plot()["x"]["max"].number);
    EXPECT_EQ(page.column(page.series()["pts"]["y"]).at(0), 3.0);
}

TEST(HtmlExport, ThreeDPlotsArePicturesAndThePageSaysSo)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot3d(1, 2, 1);
    ax.title("Path");
    ax.line3d(ramp(3), ramp(3), ramp(3));
    fig.subplot(1, 2, 2).line(ramp(3), ramp(3));
    const Page page(fig);
    ASSERT_EQ(page.json["plots"].size(), 2u);
    const Value& picture = page.plot(1)["picture"];
    const auto   svg     = page.bytes(picture["b"]);
    const auto   text    = std::string(svg.begin(), svg.end());
    EXPECT_NE(text.find("<svg"), std::string::npos);
    EXPECT_NE(text.find("Path"), std::string::npos);
    EXPECT_GT(picture["cell"][2].number, 0.0);
    EXPECT_NE(page.remarks().find("The 3D plot \"Path\" is a picture"), std::string::npos);
}

TEST(HtmlExport, APluginSeriesIsDrawnOrNamed)
{
    Figure      fig({.width = 400, .height = 300});
    auto&       ax    = fig.subplot(1, 1, 1);
    auto        cells = std::make_unique<CustomSeries>("cells");
    const float data  = 0.0f;
    cells->set_data(&data, sizeof(data), 1);
    cells->label("Grid");
    ax.series_mut().push_back(std::move(cells));

    const Page without(fig);
    EXPECT_NE(without.remarks().find("\"Grid\" (made by a plugin, type \"cells\") is not in this"),
              std::string::npos);

    SvgExportHost host;
    host.custom_series = [](const CustomSeries&, const float*, float, CustomVectorSink& sink)
    {
        const float xy[]   = {0, 0, 1, 0, 1, 1};
        const float rgba[] = {1, 0, 0, 1};
        sink.fill_polygon(xy, 3, rgba);
        return static_cast<const char*>(nullptr);
    };
    const Page   with(fig, {}, host);
    const Value* shape = with.part(with.series(), "poly");
    ASSERT_NE(shape, nullptr);
    EXPECT_EQ((*shape)["c"].text, "#ff0000");
    EXPECT_EQ(with.remarks(), "");
}

TEST(HtmlExport, NotesAndLinkedPlotsOfTheWindow)
{
    Figure fig({.width = 800, .height = 600});
    for (int i = 1; i <= 3; ++i)
        fig.subplot(3, 1, i).line(ramp(3), ramp(3));
    HtmlExtras extras;
    extras.notes.push_back(
        {.axes = 1, .x = 1.0, .y = 2.0, .lines = {"take-off", "12:00"}, .dx = 5.0f, .dy = -9.0f});
    extras.linked_x = {{0, 2}};
    const Page page(fig, extras);
    EXPECT_FALSE(page.plot(0).has("notes"));
    const Value& note = page.plot(1)["notes"][0];
    EXPECT_EQ(note["lines"][1].text, "12:00");
    EXPECT_EQ(note["dy"].number, -9.0);
    EXPECT_EQ(page.plot(2)["xg"].number, page.plot(0)["xg"].number);
    EXPECT_NE(page.plot(1)["xg"].number, page.plot(0)["xg"].number);
}

TEST(HtmlExport, OnlyTextsThatMayLeaveThePlotAreMarked)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.text(1.0, 1.0, "cut off");
    ax.text(1.0, 9.0, "subtitle").clip(false);
    const Page   page(fig);
    const Value& texts = page.plot()["left"]["texts"];
    EXPECT_FALSE(texts[0].has("free"));
    EXPECT_TRUE(texts[1].has("free"));
}

TEST(HtmlExport, BoldTextsComeWithTheirFont)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.title("Title");
    ax.text(1.0, 1.0, "plain");
    EXPECT_FALSE(Page(fig).json.has("fontBold"));
    ax.text(1.0, 9.0, "loud").bold(true);
    ax.axis_style().title_bold = true;
    const Page   page(fig);
    const Value& texts = page.plot()["left"]["texts"];
    EXPECT_FALSE(texts[0].has("bold"));
    EXPECT_TRUE(texts[1].has("bold"));
    EXPECT_TRUE(page.plot().has("titleBold"));
    EXPECT_EQ(page.json.has("fontBold"), page.json.has("font"));
}

TEST(HtmlExport, ThePageRoundsTheCornersOfBars)
{
    Figure                   fig;
    auto&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> x{0, 1};
    ax.bar(x, std::vector<float>{1, 2}).corner_radius(6.0f);
    ax.bar(x, std::vector<float>{0, 2}).corner_radius(6.0f);
    ax.bar_mode(BarMode::Stacked);
    const Page page(fig);
    EXPECT_EQ((*page.part(page.series(1), "fill"))["round"]["at"].text, "31");
    for (const char* kind : {"fill", "line"})
    {
        const Value* part = page.part(page.series(), kind);
        ASSERT_NE(part, nullptr);
        EXPECT_EQ((*part)["round"]["r"].number, 6.0);
        EXPECT_EQ((*part)["round"]["at"].text, "10");
        EXPECT_TRUE((*part)["round"].has("up"));
    }
}

TEST(HtmlExport, SharedAxesOfTheFigureMoveTogether)
{
    Figure fig({.width = 800, .height = 600});
    auto&  a = fig.subplot(2, 1, 1);
    auto&  b = fig.subplot(2, 1, 2);
    b.sharex(a);
    const Page page(fig);
    EXPECT_EQ(page.plot(1)["xg"].number, 0.0);
    EXPECT_EQ(page.plot(1)["yg"].number, 1.0);
}

// ─── Long series ────────────────────────────────────────────────────────────

TEST(HtmlExport, KeptPointsHaveTheExtremesAndTheGaps)
{
    std::vector<double> x(100000);
    std::vector<double> y(x.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<double>(i);
        y[i] = std::sin(static_cast<double>(i) * 0.01);
    }
    y[777]   = 50.0;
    y[77777] = -50.0;
    std::fill(y.begin() + 40000, y.begin() + 41000, NaN);
    const auto kept = html_kept_points(x, y, 4000);
    EXPECT_LE(kept.size(), 4100u);
    EXPECT_TRUE(std::ranges::is_sorted(kept));
    EXPECT_EQ(std::ranges::adjacent_find(kept), kept.end());
    EXPECT_EQ(kept.front(), 0u);
    EXPECT_EQ(kept.back(), x.size() - 1);
    EXPECT_TRUE(std::ranges::binary_search(kept, 777u));
    EXPECT_TRUE(std::ranges::binary_search(kept, 77777u));
    EXPECT_TRUE(std::ranges::any_of(kept, [&](size_t i) { return std::isnan(y[i]); }));

    EXPECT_EQ(html_kept_points(x, y, x.size()).size(), x.size());
    EXPECT_TRUE(html_kept_points({}, {}, 10).empty());
    EXPECT_FALSE(
        html_kept_points(std::vector<double>(100, NaN), std::vector<double>(100, 1.0), 10).empty());
}

TEST(HtmlExport, KeptPointsOfACurveThatTurnsBackKeepItsWidth)
{
    // A circle, many times around.
    std::vector<double> x(50000);
    std::vector<double> y(x.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = std::cos(static_cast<double>(i) * 0.037);
        y[i] = std::sin(static_cast<double>(i) * 0.037);
    }
    x[12345]        = 9.0;
    const auto kept = html_kept_points(x, y, 3000);
    EXPECT_LE(kept.size(), 3000u);
    EXPECT_TRUE(std::ranges::binary_search(kept, 12345u));
}

TEST(HtmlExport, ALongSeriesIsReducedAndThePageSaysSo)
{
    std::vector<float> y(300000, 0.0f);
    y[150001] = 7.0f;
    Figure fig({.width = 800, .height = 600});
    fig.subplot(1, 1, 1).line(ramp(y.size()), y).label("long");
    const Page page(fig);
    const auto shown = page.column(page.part(page.series(), "line")->operator[]("y"));
    EXPECT_LE(shown.size(), HTML_MAX_POINTS + 10);
    EXPECT_GT(shown.size(), HTML_MAX_POINTS / 4);
    EXPECT_EQ(std::ranges::max(shown), 7.0);
    EXPECT_NE(page.remarks().find("\"long\" has 300000 samples"), std::string::npos);
}

TEST(HtmlExport, AVeryLargeImageIsAveragedAndThePageSaysSo)
{
    const size_t side = 2100;
    Figure       fig({.width = 800, .height = 600});
    fig.subplot(1, 1, 1).imshow(std::vector<float>(side * side, 2.0f), side, side).label("map");
    const Page   page(fig);
    const Value* image = page.part(page.series(), "image");
    ASSERT_NE(image, nullptr);
    EXPECT_EQ((*image)["cols"].number, 1050.0);
    EXPECT_EQ(page.column((*image)["v"]).size(), 1050u * 1050u);
    EXPECT_NE(page.remarks().find("each cell is the mean of 2 x 2"), std::string::npos);
}

// ─── Marked ranges, states, zones ───────────────────────────────────────────

// A strip whose state changes at 0, 1, 2, ... : "off", "on", "off", ...
StateSeries& on_off(Axes& ax, size_t changes)
{
    std::vector<double>      x(changes);
    std::vector<std::string> states(changes);
    for (size_t i = 0; i < changes; ++i)
    {
        x[i]      = static_cast<double>(i);
        states[i] = i % 2 == 0 ? "off" : "on";
    }
    return ax.states(x, states).label("power");
}

TEST(HtmlExport, MarkedRangesAreInThePage)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(11), ramp(11));
    ax.twinx().line(ramp(11), ramp(11));
    ax.marked_ranges({{.start = 2.0, .end = 4.5, .name = EVIL, .note = "for me", .color = {}},
                      {.start = 6.0,
                       .end   = 7.0,
                       .name  = {},
                       .note  = {},
                       .color = Color{1.0f, 0.0f, 0.0f, 1.0f}}});
    const Page   page(fig);
    const Value& ranges = page.plot()["ranges"];
    ASSERT_EQ(ranges.size(), 2u);
    EXPECT_EQ(ranges[0]["a"].number, 2.0);
    EXPECT_EQ(ranges[0]["b"].number, 4.5);
    EXPECT_EQ(ranges[0]["t"].text, EVIL);
    EXPECT_EQ(ranges[1]["c"].text, "rgba(255,0,0,0.140)");
    EXPECT_EQ(ranges[1]["e"].text, "rgba(255,0,0,0.700)");
    // The note is for the one who marked it: the page would show it nowhere.
    EXPECT_EQ(page.html.find("for me"), std::string::npos);
    EXPECT_EQ(page.remarks(), "");
}

TEST(HtmlExport, AStripHasItsBandsAndNotItsSamples)
{
    // 90000 samples, three states, and no state for a while.
    std::vector<double>      t(90000);
    std::vector<std::string> states(t.size());
    for (size_t i = 0; i < t.size(); ++i)
    {
        t[i]      = 1.8e9 + static_cast<double>(i);
        states[i] = i < 30000 ? "idle" : i < 50000 ? "run" : i < 60000 ? "" : EVIL;
    }
    Figure fig({.width = 800, .height = 600});
    fig.subplot(1, 1, 1).states(t, states).label("mode");
    const Page   page(fig);
    const Value& strip = page.series()["strip"];
    EXPECT_EQ(page.column(strip["x"]), (std::vector<double>{1.8e9, 1.8e9 + 30000, 1.8e9 + 60000}));
    EXPECT_EQ(page.column(strip["e"]),
              (std::vector<double>{1.8e9 + 30000, 1.8e9 + 50000, 1.8e9 + 89999}));
    EXPECT_EQ(page.bytes(strip["s"][0]), (std::vector<uint8_t>{0, 1, 2}));
    EXPECT_EQ(strip["row"].text, "mode");
    ASSERT_EQ(strip["states"].size(), 3u);
    EXPECT_EQ(strip["states"][1][0].text, "run");
    EXPECT_EQ(strip["states"][2][0].text, EVIL);
    EXPECT_FALSE(strip.has("n"));
    EXPECT_EQ(page.remarks(), "");
    EXPECT_LT(page.html.size(), 250000u);
    // The legend, which is there with a curve, shows the colours of its bands.
    fig.axes_mut()[0]->line(t, t).label("time");
    const Page   both(fig);
    const Value& entry = both.plot()["legend"]["rows"][0];
    EXPECT_EQ(entry["k"].text, "states");
    ASSERT_EQ(entry["cs"].size(), 3u);
    for (size_t i = 0; i < 3; ++i)
        EXPECT_EQ(entry["cs"][i].text, strip["states"][i][1].text);
}

TEST(HtmlExport, AStripWithVeryManyBandsIsReducedAndThePageSaysSo)
{
    const size_t             n = 2 * HTML_MAX_POINTS;
    std::vector<double>      x(n);
    std::vector<std::string> states(n);
    double                   at     = 0.0;
    size_t                   alarms = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const bool alarm = i % 1009 == 4;   // after any number of short ones
        x[i]             = at;
        states[i]        = alarm ? "alarm" : i % 2 == 0 ? "off" : "on";
        at += alarm ? 5000.0 : i % 2 == 0 ? 1.0 : 3.0;
        alarms += alarm ? 1 : 0;
    }
    Figure fig({.width = 800, .height = 600});
    fig.subplot(1, 1, 1).states(x, states).label("power");
    const Page   page(fig);
    const Value& strip = page.series()["strip"];
    const auto   begin = page.column(strip["x"]);
    const auto   end   = page.column(strip["e"]);
    const auto   count = page.column(strip["n"]);
    const auto   state = page.bytes(strip["s"][0]);
    ASSERT_EQ(end.size(), begin.size());
    ASSERT_EQ(count.size(), begin.size());
    ASSERT_EQ(state.size(), begin.size());
    EXPECT_LE(begin.size(), HTML_MAX_POINTS);
    EXPECT_GT(begin.size(), HTML_MAX_POINTS / 10);
    // None is lost, they do not overlap, and the longest are still themselves.
    EXPECT_EQ(std::accumulate(count.begin(), count.end(), 0.0), static_cast<double>(n));
    EXPECT_EQ(begin.front(), 0.0);
    EXPECT_EQ(end.back(), x.back());
    for (size_t i = 0; i < begin.size(); ++i)
    {
        EXPECT_LE(begin[i], end[i]);
        if (i > 0)
        {
            ASSERT_GE(begin[i], end[i - 1]);
        }
        if (strip["states"][state[i]][0].text == "alarm")
        {
            --alarms;
            EXPECT_EQ(end[i] - begin[i], 5000.0);
            EXPECT_EQ(count[i], 1.0);
        }
        else if (count[i] > 1.0)
        {
            // "on" holds three times as long as "off".
            ASSERT_EQ(strip["states"][state[i]][0].text, "on");
        }
    }
    EXPECT_EQ(alarms, 0u);
    EXPECT_NE(page.remarks().find("\"power\" has 400000 bands"), std::string::npos)
        << page.remarks();
}

TEST(HtmlExport, TheRangeOfYIsWrittenWithoutTheRoomForStrips)
{
    const auto range = [](bool strip, bool fixed, ScaleType scale)
    {
        Figure fig({.width = 800, .height = 600});
        auto&  ax = fig.subplot(1, 1, 1);
        ax.yscale(scale);
        ax.line(ramp(11), std::vector<float>{3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13});
        if (strip)
            on_off(ax, 5);
        if (fixed)
            ax.ylim(2.0, 14.0);
        const Page   page(fig);
        const Value& y = page.plot()["left"]["y"];
        return std::array{y["min"].number, y["max"].number, y["auto"].number};
    };
    for (const ScaleType scale : {ScaleType::Linear, ScaleType::Log10, ScaleType::Sqrt})
    {
        const auto with    = range(true, false, scale);
        const auto without = range(false, false, scale);
        EXPECT_NEAR(with[0], without[0], 1e-6);
        EXPECT_NEAR(with[1], without[1], 1e-6);
        EXPECT_EQ(with[2], 1.0);
        EXPECT_EQ(range(true, true, scale), (std::array{2.0, 14.0, 0.0}));
    }

    // Plots that share y all have the room that the strip of one of them needs.
    Figure fig({.width = 800, .height = 600});
    auto&  a = fig.subplot(1, 2, 1);
    auto&  b = fig.subplot(1, 2, 2);
    a.line(ramp(11), ramp(11));
    b.line(ramp(11), ramp(11));
    on_off(b, 5);
    b.sharey(a);
    const Page page(fig);
    ASSERT_LT(a.y_limits().min, -0.6);
    for (const size_t i : {0u, 1u})
        EXPECT_NEAR(page.plot(i)["left"]["y"]["min"].number, -0.5, 1e-6) << i;
}

TEST(HtmlExport, TheClockOfTheFigureIsInThePage)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<double>{1.8e9, 1.8e9 + 60.0}, std::vector<double>{0.0, 1.0});
    fig.time_zone("+05:30");
    // Without dates there is nothing to write.
    EXPECT_FALSE(Page(fig).json.has("zone"));
    ax.xaxis_datetime(true);
    const Page fixed(fig);
    EXPECT_EQ(fixed.json["zone"]["first"].number, 19800.0);
    EXPECT_EQ(fixed.json["zone"]["changes"].size(), 0u);
    fig.time_zone("");
    EXPECT_FALSE(Page(fig).json.has("zone"));

    if (!TimeZone::find("Europe/Berlin"))
        GTEST_SKIP() << "no time zone database";
    fig.time_zone("Europe/Berlin");
    const Page   berlin(fig);
    const Value& changes = berlin.json["zone"]["changes"];
    const auto   summer =
        std::ranges::find_if(changes.items,
                             [](const Value& c) { return c[0].number == 1774746000.0; });
    ASSERT_NE(summer, changes.items.end());   // 29 March 2026, 1:00 UTC
    EXPECT_EQ((*summer)[1].number, 7200.0);
    EXPECT_LT(changes.size(), 400u);
}

TEST(HtmlExport, TheViewerDoesNotAskTheBrowserForDates)
{
    Figure fig({.width = 400, .height = 300});
    fig.subplot(1, 1, 1);
    const std::string html   = Page(fig).html;
    const std::string viewer = html.substr(html.rfind("<script>"));
    ASSERT_GT(viewer.size(), 10000u);
    EXPECT_EQ(viewer.find("new Date"), std::string::npos);
    EXPECT_EQ(viewer.find("Intl"), std::string::npos);
}

TEST(HtmlExport, WholeNumbersAreFoundInAllSamples)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(4), ramp(4));
    ax.line(ramp(4), ramp(4)).draw_style(DrawStyle::StepsPost);
    ax.scatter(ramp(4), ramp(4));
    ax.line(ramp(4), std::vector<float>{0.0f, 1.5f, 2.0f, 3.0f});
    ax.line(std::vector<float>{}, std::vector<float>{});
    ax.line(ramp(4), ramp(4)).set_excluded_from_autoscale(true);
    on_off(ax, 3);
    // One value among many that the page leaves out.
    std::vector<float> long_one(3 * HTML_MAX_POINTS);
    for (size_t i = 0; i < long_one.size(); ++i)
        long_one[i] = static_cast<float>(i % 100);
    long_one[100051] = 50.5f;
    ax.line(ramp(long_one.size()), long_one);
    const Page page(fig);
    const auto is = [&](size_t i, double whole, bool value, bool counts)
    {
        const Value& s = page.series(i);
        EXPECT_EQ(s["whole"].number, whole) << i;
        EXPECT_EQ(s.has("noValue"), !value) << i;
        EXPECT_EQ(s.has("noWhole"), !counts) << i;
    };
    is(0, 1.0, true, true);
    is(1, 2.0, true, true);
    is(2, 2.0, true, true);
    is(3, 0.0, true, true);
    is(4, 1.0, false, true);
    EXPECT_TRUE(page.series(5).has("noWhole"));
    EXPECT_TRUE(page.series(6).has("noWhole"));
    is(7, 0.0, true, true);
}

TEST(HtmlExport, WritesTheFileOrLeavesNone)
{
    Figure fig({.width = 400, .height = 300});
    fig.subplot(1, 1, 1).line(ramp(3), ramp(3));
    fig.compute_layout();
    const fs::path dir = fs::temp_directory_path() / "spectra_test_html_write";
    fs::create_directories(dir);
    const fs::path file = dir / "page.html";
    EXPECT_TRUE(html_export_write(file.string(), fig, SvgStyle{}, {}));
    EXPECT_GT(fs::file_size(file), 10000u);
    EXPECT_FALSE(html_export_write((dir / "missing" / "page.html").string(), fig, SvgStyle{}, {}));
    EXPECT_FALSE(fs::exists(dir / "missing"));
    fs::remove_all(dir);
}

// ─── In a browser ───────────────────────────────────────────────────────────

// The document after its scripts ran; "" when no browser could be started.
std::string in_browser(const std::string& html)
{
#ifdef _WIN32
    (void)html;
    return {};
#else
    const char* browser = nullptr;
    for (const char* p :
         {"/usr/bin/google-chrome", "/usr/bin/chromium", "/usr/bin/chromium-browser"})
        if (!browser && fs::exists(p))
            browser = p;
    if (!browser)
        return {};
    const auto     test = ::testing::UnitTest::GetInstance()->current_test_info();
    const fs::path dir  = fs::temp_directory_path() / (std::string("spectra_html_") + test->name());
    fs::remove_all(dir);
    fs::create_directories(dir);
    std::ofstream(dir / "page.html", std::ios::binary) << html;
    const std::string cmd = std::format(
        "TZ=Pacific/Auckland timeout 60 {0} --headless=new --disable-gpu --no-first-run "
        "--disable-extensions "
        "--disable-background-networking --user-data-dir=\"{1}/profile\" --window-size=1000,800 "
        "--virtual-time-budget=5000 --dump-dom \"file://{1}/page.html\" > \"{1}/dom.html\" "
        "2> \"{1}/log\"",
        browser,
        dir.string());
    const int   status = std::system(cmd.c_str());
    std::string dom;
    {
        std::ifstream in(dir / "dom.html", std::ios::binary);
        dom.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    return status == 0 ? dom : std::string();
#endif
}

TEST(HtmlExport, ABrowserRunsThePageUnderItsPolicy)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.title(EVIL);
    ax.line(ramp(3), ramp(3)).label("curve");
    const std::string dom = in_browser(Page(fig).html);
    if (dom.empty())
        GTEST_SKIP() << "no browser";
    // The viewer sets it when everything is drawn.
    EXPECT_NE(dom.find("data-ready=\"1\""), std::string::npos);
    EXPECT_NE(dom.find("<canvas"), std::string::npos);
    EXPECT_NE(dom.find(">curve<"), std::string::npos);
    EXPECT_EQ(count_of(dom, "<img"), 0u);
}

// Runs `script` in the page of `fig`, without the policy that keeps it out, and
// returns the text it leaves in `out`.
std::string script_result(Figure& fig, const std::string& script)
{
    std::string  html  = Page(fig).html;
    const size_t begin = html.find("<meta http-equiv");
    html.erase(begin, html.find('\n', begin) - begin);
    html.insert(html.rfind("</body>"),
                "<pre id=\"result\"></pre><script>\n"
                "document.fonts.ready.then(() => setTimeout(() => {\nlet out = '';\n"
                "const V = window.spectraViewer;\n"
                    + script
                    + "\ndocument.getElementById('result').textContent = 'BEGIN' + out + 'END';\n"
                      "}, 200));</script>\n");
    const std::string dom   = in_browser(html);
    const size_t      first = dom.find("\">BEGIN");
    if (first == std::string::npos)
        return dom.empty() ? "" : "the script did not run";
    return "." + dom.substr(first + 7, dom.find("END<", first) - first - 7);
}

std::string js_text(const std::string& s)
{
    std::string out = "\"";
    for (const char c : s)
    {
        if (c == '"' || c == '\\')
            out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string js_number(double v)
{
    return std::format("{:.17g}", v);
}

// As the page has it.
std::string js_zone(const TimeZone* zone)
{
    if (!zone)
        return "null";
    const std::vector<double> changes = zone->changes(-1e18, 1e18);
    std::string               out     = std::format("{{first: {}, changes: [",
                                  zone->offset(changes.empty() ? 0.0 : changes.front() - 1.0));
    for (const double at : changes)
        out += std::format("[{}, {}],", js_number(at), zone->offset(at));
    return out + "]}";
}

TEST(HtmlExport, TicksAreThoseOfTheApp)
{
    struct Case
    {
        ScaleType   scale;
        bool        time;
        double      lo, hi;
        const char* zone = "";
        // Fixed ticks.
        std::vector<double> own = {};
    };
    std::vector<Case> cases = {
        {ScaleType::Linear, false, 0.0, 1.0},
        {ScaleType::Linear, false, -3.7, 12.9},
        {ScaleType::Linear, false, 0.0, 1e9},
        {ScaleType::Linear, false, 1e-7, 4.2e-7},
        {ScaleType::Linear, false, 1e6 + 0.001, 1e6 + 0.004},
        {ScaleType::Linear, false, 12.0, -5.0},
        {ScaleType::Linear, false, 5.0, 5.0},
        {ScaleType::Linear, false, 99999.0, 100001.0},
        {ScaleType::Linear, false, -1e-3, 1e-3},
        {ScaleType::Log10, false, 1.0, 1000.0},
        {ScaleType::Log10, false, 0.0012, 4.5e7},
        {ScaleType::Log10, false, 20.0, 70.0},
        {ScaleType::Log10, false, 1e-20, 1e20},
        {ScaleType::Log2, false, 1.0, 1024.0},
        {ScaleType::Sqrt, false, 0.0, 100.0},
        {ScaleType::Sqrt, false, -50.0, 2000.0},
        {ScaleType::Linear, true, 1.8e9, 1.8e9 + 0.01},
        {ScaleType::Linear, true, 1.8e9, 1.8e9 + 7.0},
        {ScaleType::Linear, true, 1.8e9, 1.8e9 + 300.0},
        {ScaleType::Linear, true, 1.8e9, 1.8e9 + 86400.0},
        {ScaleType::Linear, true, 1.8e9, 1.8e9 + 86400.0 * 9},
        {ScaleType::Linear, true, 1.8e9, 1.8e9 + 86400.0 * 400},
        {ScaleType::Linear, true, 0.0, 1.8e9},
        {ScaleType::Linear, true, 1.8e9 + 86400.0 * 3, 1.8e9},
        {ScaleType::Linear, true, 0.0, 5000.0},
        {ScaleType::Linear, true, 0.0, 5000.0, "+02:00"},
        // Times of the day have no zone.
        {ScaleType::Linear, true, 0.0, 5000.0, "+05:45"},
        {ScaleType::Linear, true, 0.0, 40000.0, "+05:45"},
        {ScaleType::Linear, true, 0.0, 5000.0, "+05:45", {600.0, 1800.0, 4000.0}},
        {ScaleType::Linear, true, 1.8e9, 1.8e9 + 9000.0, "+05:45", {1.8e9, 1.8e9 + 1800.0}},
        {ScaleType::Linear, true, 1.8e9, 1.8e9 + 9000.0, "", {1.8e9, 1.8e9 + 1800.0}},
    };
    // Over both changes to and from daylight saving, one at midnight, and none.
    constexpr double                     SPRING  = 1774746000.0;   // 29 March 2026, 1:00 UTC
    constexpr double                     AUTUMN  = 1792890000.0;   // 25 October 2026, 1:00 UTC
    constexpr double                     HAVANA  = 1772946000.0;   // 8 March 2026, 5:00 UTC
    constexpr double                     DAY     = 86400.0;
    const std::pair<const char*, double> zones[] = {{"Europe/Berlin", SPRING},
                                                    {"Europe/Berlin", AUTUMN},
                                                    {"America/Havana", HAVANA},
                                                    {"America/St_Johns", SPRING},
                                                    {"-09:30", SPRING},
                                                    {"UTC", SPRING}};
    for (const auto& [zone, at] : zones)
        if (TimeZone::find(zone))
            for (const auto& [before, after] :
                 std::initializer_list<std::pair<double, double>>{{0.004, 0.004},
                                                                  {40.0, 25.0},
                                                                  {5000.0, 6000.0},
                                                                  {0.4 * DAY, 0.3 * DAY},
                                                                  {-7200.0, 0.3 * DAY},
                                                                  {2.0 * DAY, 3.0 * DAY},
                                                                  {20.0 * DAY, 10.0 * DAY},
                                                                  {100.0 * DAY, 500.0 * DAY},
                                                                  {4000.0 * DAY, 9000.0 * DAY},
                                                                  {-0.3 * DAY, -0.4 * DAY}})
                cases.push_back({ScaleType::Linear, true, at - before, at + after, zone});
    if (TimeZone::find("Europe/Berlin"))
        for (const double at : {SPRING, AUTUMN})
            cases.push_back({ScaleType::Linear,
                             true,
                             at - 9000.0,
                             at + 9000.0,
                             "Europe/Berlin",
                             {at - 7200.0, at - 3600.0, at, at + 3600.0, at + 5400.0}});
    Figure      fig({.width = 800, .height = 600});
    std::string script = "const cases = [\n";
    for (const Case& c : cases)
        for (const double px : {600.0, 240.0, 90.0})
            for (const bool x_axis : {true, false})
            {
                Axes ax;
                (x_axis ? ax.xscale(c.scale) : ax.yscale(c.scale));
                if (c.time)
                    (x_axis ? ax.xaxis_datetime(true) : ax.yaxis_datetime(true));
                const TimeZone* zone = TimeZone::of_figure(c.zone);
                ax.date_zone(zone);
                (x_axis ? ax.xlim(c.lo, c.hi) : ax.ylim(c.lo, c.hi));
                std::string own;
                if (!c.own.empty())
                {
                    (x_axis ? ax.xticks(c.own) : ax.yticks(c.own));
                    for (const double v : c.own)
                        own += js_number(v) + ",";
                    own = ", ticks: {at: [" + own + "]}";
                }
                const auto side = static_cast<float>(px);
                ax.set_viewport({0.0f, 0.0f, side, side});
                const AxisLimits lim   = x_axis ? ax.x_limits() : ax.y_limits();
                const TickResult t     = x_axis ? ax.compute_x_ticks() : ax.compute_y_ticks();
                const char*      scale = c.scale == ScaleType::Log10  ? "'log10'"
                                         : c.scale == ScaleType::Log2 ? "'log2'"
                                         : c.scale == ScaleType::Sqrt ? "'sqrt'"
                                                                      : "undefined";
                script += std::format("[{{scale: {}, time: {}{}}}, {}, {}, {}, {}, {}, [",
                                      scale,
                                      c.time ? 1 : 0,
                                      own,
                                      js_number(lim.min),
                                      js_number(lim.max),
                                      px,
                                      x_axis,
                                      js_zone(zone));
                for (const double v : t.positions)
                    script += js_number(v) + ",";
                script += "], [";
                for (const std::string& l : t.labels)
                    script += js_text(l) + ",";
                script += "], " + js_text(t.offset_label) + "],\n";
            }
    script += R"(];
    for (const [d, lo, hi, px, side, zone, at, labels, offset] of cases) {
      const t = V.ticks(d, lo, hi, { px, target: side ? 90 : 80, side, zone: zone && V.zone(zone) });
      const near = (a, b) => Math.abs(a - b) <= 1e-9 * Math.abs(hi - lo) + 1e-14 * Math.abs(b);
      const same = t.at.length === at.length && t.at.every((v, i) => near(v, at[i]))
        && t.labels.every((l, i) => l === labels[i]) && (t.offset || '') === offset;
      if (!same) out += JSON.stringify([d, lo, hi, px, side, zone && zone.first]) + '\n  page ' + JSON.stringify([t.at, t.labels, t.offset])
        + '\n  app  ' + JSON.stringify([at, labels, offset]) + '\n';
    })";
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

TEST(HtmlExport, MinorTicksAreThoseOfTheApp)
{
    struct Case
    {
        ScaleType           scale;
        const char*         name;
        std::vector<double> majors;
        double              lo, hi;
    };
    const std::vector<Case> cases = {
        {ScaleType::Log10, "'log10'", {1, 2, 3, 5, 10, 20, 50}, 1.0, 50.0},
        {ScaleType::Log10, "'log10'", {0.1, 0.2, 0.3, 0.7, 1}, 0.1, 1.0},
        {ScaleType::Log2, "'log2'", {2, 3, 4}, 2.0, 4.0},
        {ScaleType::Linear, "undefined", {0, 1, 2}, -0.3, 2.3},
    };
    std::string script = "const cases = [\n";
    for (const Case& c : cases)
    {
        const auto list = [](const std::vector<double>& values)
        {
            std::string out = "[";
            for (const double v : values)
                out += js_number(v) + ",";
            return out + "]";
        };
        script += std::format("[{}, {}, {}, {}, {}],\n",
                              c.name,
                              list(c.majors),
                              js_number(c.lo),
                              js_number(c.hi),
                              list(minor_tick_values(c.scale, c.majors, c.lo, c.hi)));
    }
    script += R"(];
    for (const [scale, at, lo, hi, want] of cases) {
      const got = V.minorTicks(scale, at, lo, hi);
      if (got.length !== want.length || !got.every((v, i) => Math.abs(v - want[i]) < 1e-9))
        out += JSON.stringify([scale, at, got, want]) + '\n';
    })";
    Figure            fig({.width = 800, .height = 600});
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

TEST(HtmlExport, ReadoutsAreThoseOfTheApp)
{
    Figure      fig({.width = 800, .height = 600});
    std::string script = "const numbers = [";
    for (const double v : {0.0,
                           1.0,
                           -1.5,
                           1234.5678,
                           123456.789,
                           1234567.89,
                           1e-5,
                           0.00012,
                           6.02214e23,
                           1e10,
                           99999.95,
                           0.1 + 0.2,
                           -1.0 / 3.,
                           1e-300,
                           1000000.0,
                           0.001})
        script += std::format("[{}, {}],", js_number(v), js_text(ui::format_readout_value(v, 6)));
    script += "], times = [";
    const auto times = [&](const char* name, std::initializer_list<double> at)
    {
        const TimeZone* zone = TimeZone::of_figure(name);
        for (const double t : at)
            for (const double step : {0.0, 1e-6, 0.004, 0.5, 1.0, 90.0, 100000.0})
                script += std::format("[{}, {}, {}, {}],",
                                      js_number(t),
                                      js_number(step),
                                      js_text(format_datetime_readout(t, step, zone)),
                                      js_zone(zone));
    };
    times("", {1.8e9, 1.8e9 + 0.123456, 1.8e9 + 59.9999999, 1234.5, -5.0, 1.7e9 + 0.5});
    times("+05:30", {1.8e9 + 0.25, 1234.5});
    if (TimeZone::find("Europe/Berlin"))   // both hours that show 2:xx, and the one before
        times("Europe/Berlin",
              {1792890000.0 - 7000.0,
               1792890000.0 - 1.5,
               1792890000.0,
               1792890000.0 + 3599.0,
               1792890000.0 + 3600.0,
               1774746000.0 - 1.0,
               1774746000.0});
    script += R"(];
    for (const [v, text] of numbers)
      if (V.readout(v) !== text) out += v + ': ' + V.readout(v) + ' is not ' + text + '\n';
    for (const [t, step, text, zone] of times) {
      const got = V.timeReadout(t, step, zone && V.zone(zone));
      if (got !== text) out += t + ' / ' + step + ': ' + got + ' is not ' + text + '\n';
    }
    )";
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

TEST(HtmlExport, GesturesZoomMoveAndReadValues)
{
    Figure fig({.width = 800, .height = 600});
    auto&  top = fig.subplot(2, 1, 1);
    top.line(ramp(11), ramp(11)).label("up");
    top.line(ramp(11), std::vector<float>(11, 8.0f)).label("flat");
    top.xlim(0.0, 10.0);
    top.ylim(0.0, 10.0);
    auto& low = fig.subplot(2, 1, 2);
    low.line(ramp(11), ramp(11));
    low.sharex(top);
    const std::string script = R"(
    const over = document.querySelectorAll('#stage > canvas')[1], [a, b] = V.plots, vp = a.vp;
    const place = (x, y) => [a.x.px(x), a.sides[0].y.px(y)];
    const r = over.getBoundingClientRect();
    const send = (type, [x, y], more) => over.dispatchEvent(new (type === 'wheel' ? WheelEvent : PointerEvent)(type,
      { clientX: x + r.left, clientY: y + r.top, pointerId: 1, button: 0, bubbles: true, cancelable: true, pointerType: 'mouse', ...more }));
    over.setPointerCapture = () => {};
    const near = (u, v) => Math.abs(u - v) < 0.02;
    const check = (what, ok) => { if (!ok) out += what + ' ' + JSON.stringify([a.x.min, a.x.max, a.sides[0].y.min, a.sides[0].y.max, b.x.min]) + '\n'; };
    const tip = document.getElementById('tip');

    send('pointermove', place(3, 3.1));
    check('hover ' + tip.textContent, !tip.hidden && tip.textContent === 'upX3Y3');
    // The wheel keeps the place under the pointer, and zooms the linked plot.
    send('wheel', place(2, 5), { deltaY: -100 });
    const f = Math.exp(-0.16);
    check('wheel', near(a.x.min, 2 - 2 * f) && near(a.x.max, 2 + 8 * f) && near(a.sides[0].y.max, 5 + 5 * f) && b.x.min === a.x.min);
    check('no tip while it moves', tip.hidden);
    const tap = (p) => { send('pointerdown', p); send('pointerup', p); };
    tap(place(5, 5)); tap(place(5, 5));
    check('double click', a.x.min === 0 && a.x.max === 10 && a.sides[0].y.min === 0 && b.x.max === 10);
    send('wheel', place(5, 5), { deltaY: 100, shiftKey: true });
    check('wheel with Shift: x only', a.x.min < -0.5 && a.sides[0].y.min === 0);
    tap(place(5, 5)); tap(place(5, 5));
    let from = place(5, 5), to = place(3, 6);
    send('pointerdown', from); send('pointermove', to); send('pointerup', to);
    check('drag', near(a.x.min, 2) && near(a.x.max, 12) && near(a.sides[0].y.min, -1) && near(b.x.min, 2));
    tap(place(5, 5)); tap(place(5, 5));
    from = place(2, 8); to = place(6, 4);
    send('pointerdown', from, { ctrlKey: true }); send('pointermove', to, { ctrlKey: true }); send('pointerup', to, { ctrlKey: true });
    check('zoom box', near(a.x.min, 2) && near(a.x.max, 6) && near(a.sides[0].y.min, 4) && near(a.sides[0].y.max, 8));
    a.el.dispatchEvent(new KeyboardEvent('keydown', { key: '0' }));
    check('0 key', a.x.min === 0 && a.x.max === 10);
    a.el.dispatchEvent(new KeyboardEvent('keydown', { key: 'ArrowRight' }));
    check('arrow key', near(a.x.min, 1));
    a.el.dispatchEvent(new KeyboardEvent('keydown', { key: 'Home' }));
    // Two fingers beside each other.
    const touch = (id) => ({ pointerId: id, pointerType: 'touch' });
    const [p, q, p2, q2] = [4, 6, 3, 7].map((x) => place(x, 5));
    send('pointerdown', p, touch(1)); send('pointerdown', q, touch(2));
    send('pointermove', p2, touch(1)); send('pointermove', q2, touch(2));
    send('pointerup', p2, touch(1)); send('pointerup', q2, touch(2));
    check('pinch', near(a.x.min, 2.5) && near(a.x.max, 7.5) && a.sides[0].y.min === 0);
    a.el.dispatchEvent(new KeyboardEvent('keydown', { key: '0' }));
    // A tap reads a value, which stays when the finger is gone.
    send('pointerdown', place(3, 3.5), touch(1)); send('pointerup', place(3, 3.5), touch(1)); send('pointerleave', place(3, 3.5), touch(1));
    check('tap ' + tip.textContent, !tip.hidden && tip.textContent === 'upX3Y3');
    // The legend hides a curve, and the pointer does not find it any more.
    const entry = document.querySelectorAll('.legend button')[0];
    entry.click();
    check('legend', a.sides[0].series[0].hidden && entry.getAttribute('aria-pressed') === 'false');
    send('pointermove', place(3, 3));
    check('hidden ' + tip.textContent, tip.hidden);
    )";
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

// The y ticks for curves of whole numbers, with those that the page shows.
TEST(HtmlExport, WholeNumberTicksAreThoseOfTheApp)
{
    Figure      fig({.width = 800, .height = 600});
    Axes&       ax      = fig.subplot(1, 1, 1);
    LineSeries& fine    = ax.line(ramp(3), std::vector<float>{0.0f, 0.5f, 2.0f});
    LineSeries& between = ax.line(ramp(3), ramp(3));
    LineSeries& steps   = ax.line(ramp(3), ramp(3)).draw_style(DrawStyle::StepsPost);
    LineSeries& empty   = ax.line(std::vector<float>{}, std::vector<float>{});
    LineSeries* all[]   = {&fine, &between, &steps, &empty};
    fig.compute_layout();
    ax.set_viewport({50.0f, 50.0f, 300.0f, 300.0f});
    std::string script = "const cases = [\n";
    for (unsigned shown = 0; shown < 16; ++shown)
        for (const auto& [lo, hi] : std::initializer_list<std::pair<double, double>>{{-0.1, 2.1},
                                                                                     {-0.1, 3.2},
                                                                                     {0.2, 1.3},
                                                                                     {0.0, 9.0},
                                                                                     {0.0, 40.0},
                                                                                     {1.1, 1.4}})
        {
            script += std::format("[{}, {}, [", js_number(lo), js_number(hi));
            for (size_t i = 0; i < 4; ++i)
            {
                all[i]->visible((shown >> i & 1u) != 0);
                script += all[i]->visible() ? "0," : "1,";
            }
            ax.ylim(lo, hi);
            script += "], [";
            for (const std::string& l : ax.compute_y_ticks().labels)
                script += js_text(l) + ",";
            script += "]],\n";
        }
    for (LineSeries* s : all)
        s->visible(true);
    script += R"(];
    const p = V.plots[0], y = p.sides[0].y;
    p.setViewport(50, 50, 300, 300);
    for (const [lo, hi, hidden, labels] of cases) {
      p.sides[0].series.forEach((s, i) => { s.hidden = !!hidden[i]; });
      p.collect();
      y.set(lo, hi);
      const got = y.ticks().labels;
      if (got.join() !== labels.join()) out += [lo, hi, 'hidden', ...hidden] + ': ' + got + ' is not ' + labels + '\n';
    })";
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

// A view of x in the plot at its present place.
std::string js_view(const Axes& ax, double lo, double hi)
{
    const Rect& vp = ax.viewport();
    return std::format("lo: {}, hi: {}, vp: [{}, {}, {}, {}]", lo, hi, vp.x, vp.y, vp.w, vp.h);
}

TEST(HtmlExport, StripsAreThoseOfTheApp)
{
    // Short states that a pixel cannot show, a gap, and a strip with a long name.
    std::vector<double>      t;
    std::vector<std::string> states;
    double                   at = 0.0;
    for (int i = 0; i < 400; ++i)
    {
        t.push_back(at);
        states.push_back(i % 7 == 6 ? "" : i % 2 == 0 ? "idle" : "running");
        at += i % 5 == 0 ? 0.01 : i % 11 == 0 ? 12.0 : 0.7;
    }
    const auto check = [&](Figure& fig, const std::vector<Rect>& places, const std::string& what)
    {
        Axes&       ax     = *fig.axes()[0];
        std::string script = "const cases = [\n";
        for (const Rect& place : places)
            for (const auto& [lo, hi] :
                 std::initializer_list<std::pair<double, double>>{{0.0, 700.0},
                                                                  {700.0, 0.0},
                                                                  {10.0, 40.0},
                                                                  {-300.0, 5000.0},
                                                                  {9.0, 9.4}})
            {
                ax.set_viewport(place);
                ax.xlim(lo, hi);
                script += "{" + js_view(ax, lo, hi) + ", rows: [";
                for (const Axes* a : {static_cast<const Axes*>(ax.twin()), &std::as_const(ax)})
                    for (const StateStrip& strip : a ? state_strips(*a) : std::vector<StateStrip>{})
                    {
                        script += std::format("{{y: {}, h: {}, name: {}, bands: [",
                                              strip.row.y,
                                              strip.row.h,
                                              js_text(strip.series->label()));
                        for (const StateBand& b : state_bands(strip, axes_data_map(ax), false))
                            script +=
                                std::format("[{}, {}, {}],", b.box.x, b.box.x + b.box.w, b.state);
                        script += "]},";
                    }
                const AxisLimits y = ax.y_limits();
                script +=
                    std::format("], y: [{}, {}], ticks: [", js_number(y.min), js_number(y.max));
                for (const std::string& l : ax.compute_y_ticks().labels)
                    script += js_text(l) + ",";
                script += "]},\n";
            }
        ax.clear_xlim();
        // Hidden with a click in the page, which has no series that are hidden in the app.
        script += "], hidden = [";
        for (const auto& s : ax.series())
        {
            script += s->visible() ? "false," : "true,";
            s->visible(true);
        }
        script += R"(];
        const p = V.plots[0];
        p.sides[0].series.forEach((s, i) => { s.hidden = hidden[i]; });
        const near = (a, b) => Math.abs(a - b) < 0.02;
        for (const c of cases) {
          p.x.set(c.lo, c.hi);
          V.refresh();
          p.setViewport(...c.vp);
          V.setAutoRanges();
          const rows = V.stripRows(p), y = p.sides[0].y, where = JSON.stringify([c.lo, c.hi, c.vp]);
          if (rows.length !== c.rows.length) { out += where + ' has ' + rows.length + ' rows\n'; continue; }
          rows.forEach((r, i) => {
            const e = c.rows[i], bands = V.stripBands(p, r.s.d.strip);
            if (!near(r.y, e.y) || !near(r.h, e.h) || r.s.d.name !== e.name)
              out += where + ' row ' + [r.s.d.name, r.y, r.h] + ' is not ' + [e.name, e.y, e.h] + '\n';
            const same = bands.length === e.bands.length && bands.every((b, k) =>
              near(b.x0, e.bands[k][0]) && near(b.x1, e.bands[k][1]) && b.state === e.bands[k][2]);
            if (!same) out += where + ' bands ' + bands.length + ' ' + JSON.stringify(bands.slice(0, 4)) + ' are not '
              + e.bands.length + ' ' + JSON.stringify(e.bands.slice(0, 4)) + '\n';
          });
          const size = Math.abs(c.y[1] - c.y[0]);
          if (Math.abs(y.min - c.y[0]) + Math.abs(y.max - c.y[1]) > 1e-6 * size) out += where + ' y ' + [y.min, y.max] + ' is not ' + c.y + '\n';
          if (y.ticks().labels.join() !== c.ticks.join()) out += where + ' ticks ' + y.ticks().labels + ' are not ' + c.ticks + '\n';
        })";
        const std::string result = script_result(fig, script);
        if (!result.empty())
        {
            EXPECT_EQ(result, ".") << what;
        }
        return !result.empty();
    };

    // Nothing but strips: their names are on the y axis.
    Figure only({.width = 800, .height = 600});
    auto&  a = only.subplot(1, 1, 1);
    a.states(t, states).label("motor");
    a.states(std::vector<double>{3.0, 20.0, 650.0},
             std::vector<std::string>{"open", "shut", "open"})
        .label("door");
    a.states(t, states).label("not shown").visible(false);
    if (!check(only,
               {{60.0f, 20.0f, 500.0f, 200.0f}, {60.0f, 20.0f, 200.0f, 40.0f}},
               "only strips"))
        GTEST_SKIP() << "no browser";

    // Below the data, on both axes; the last place has little height for them.
    Figure both({.width = 800, .height = 600});
    auto&  b = both.subplot(1, 1, 1);
    b.line(ramp(700), ramp(700)).label("ramp");
    b.states(t, states).label("motor");
    auto& right = b.twinx();
    right.line(ramp(700), ramp(700));
    right.states(t, states).label("door");
    check(both, {{60.0f, 20.0f, 500.0f, 400.0f}, {60.0f, 20.0f, 300.0f, 60.0f}}, "over data");
}

TEST(HtmlExport, StripsBesideAHiddenCurveHaveThePlotForThemselves)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(9), ramp(9)).label("speed").visible(false);
    ax.states(std::vector<double>{0.0, 3.0}, std::vector<std::string>{"idle", "run"})
        .label("motor");
    ax.states(std::vector<double>{0.0, 5.0}, std::vector<std::string>{"open", "shut"})
        .label("door");
    // Their names are on the y axis, so there is no legend.
    const std::string result = script_result(fig, R"(
    out = V.plots[0].sides[0].y.ticks().labels.join() + ' ' + document.querySelectorAll('.legend').length;
    )");
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".motor,door 0");
}

TEST(HtmlExport, NamesOfMarkedRangesAreWhereTheAppHasThem)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(101), ramp(101));
    ax.marked_ranges(
        {{.start = 10.0, .end = 40.0, .name = "warm up", .note = {}, .color = {}},
         {.start = 12.0, .end = 13.0, .name = "door open", .note = {}, .color = {}},
         {.start = 14.0, .end = 14.0, .name = "a moment", .note = {}, .color = {}},
         {.start = 95.0, .end = 99.0, .name = "at the very end of it", .note = {}, .color = {}},
         {.start = 50.0,
          .end   = 60.0,
          .name  = "a name that is much too long to be shown in this small plot as it is",
          .note  = {},
          .color = {}},
         {.start = 61.0, .end = 70.0, .name = "", .note = {}, .color = {}}});
    fig.compute_layout();
    const float       px     = axis_text_metrics(ax).tick_px;
    const TextMeasure font   = {[px](const std::string& s)
                                { return inter_text_width(s, inter_em_px(px)); },
                                px};
    std::string       script = "const cases = [\n";
    for (const Rect& place :
         {Rect{60.0f, 20.0f, 600.0f, 300.0f}, Rect{60.0f, 20.0f, 250.0f, 70.0f}})
        for (const auto& [lo, hi] :
             std::initializer_list<std::pair<double, double>>{{0.0, 100.0},
                                                              {100.0, 0.0},
                                                              {11.0, 30.0},
                                                              {-500.0, 600.0},
                                                              {80.0, 90.0}})
        {
            ax.set_viewport(place);
            ax.xlim(lo, hi);
            script += "{" + js_view(ax, lo, hi) + ", bands: [";
            for (const MarkedBand& b : marked_bands(ax, axes_data_map(ax), Color{}, font))
                script += std::format("[{}, {}, {}, {}, {}, {}, {}],",
                                      b.x0,
                                      b.x1,
                                      b.starts,
                                      b.ends,
                                      js_text(b.name.text),
                                      b.name.text.empty() ? 0.0f : b.name.x,
                                      b.name.text.empty() ? 0.0f : b.name.y);
            script += "]},\n";
        }
    ax.clear_xlim();
    script += R"(];
    const p = V.plots[0];
    let names = 0;
    for (const c of cases) {
      p.x.set(c.lo, c.hi);
      p.setViewport(...c.vp);
      const got = V.markedBands(p).map((b) => [b.x0, b.x1, b.starts, b.ends, b.name ? b.name.t : '', b.name ? b.name.x : 0, b.name ? b.name.y : 0]);
      names += got.filter((b) => b[4]).length;
      const same = got.length === c.bands.length && got.every((b, i) => b.every((v, k) =>
        (typeof v === 'number' ? Math.abs(v - c.bands[i][k]) < 0.6 : v === c.bands[i][k])));
      if (!same) out += JSON.stringify([c.lo, c.hi, c.vp]) + '\n  page ' + JSON.stringify(got) + '\n  app  ' + JSON.stringify(c.bands) + '\n';
    }
    if (names < 15) out += 'only ' + names + ' names';
    )";
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

// Draws, reads values and hides: a range, a strip and a date axis with a zone.
TEST(HtmlExport, StripsAndRangesAreDrawnAndRead)
{
    constexpr double T0 = 1774746000.0 - 600.0;   // ten minutes before summer time
    Figure           fig({.width = 800, .height = 600});
    auto&            ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<double>{T0, T0 + 1200.0}, std::vector<double>{0.0, 1.0}).label("level");
    ax.states(std::vector<double>{T0, T0 + 500.0, T0 + 500.5, T0 + 900.0, T0 + 1200.0},
              std::vector<std::string>{"idle", "alarm", "run", "", ""})
        .label("motor");
    ax.marked_ranges({{.start = T0 + 100.0,
                       .end   = T0 + 200.0,
                       .name  = {},
                       .note  = {},
                       .color = Color{1.0f, 0.0f, 0.0f, 1.0f}}});
    ax.xaxis_datetime(true);
    ax.grid(false);
    fig.time_zone(TimeZone::find("Europe/Berlin") ? "Europe/Berlin" : "+01:00");
    const bool        summer = TimeZone::find("Europe/Berlin") != nullptr;
    const std::string script =
        std::format("const T0 = {}, summer = {};", js_number(T0), summer) + R"(
    const over = document.querySelectorAll('#stage > canvas')[1], g = document.querySelector('#stage > canvas').getContext('2d');
    const p = V.plots[0], tip = document.getElementById('tip'), r = over.getBoundingClientRect(), k = window.devicePixelRatio;
    const send = (type, x, y, more) => over.dispatchEvent(new (type === 'wheel' ? WheelEvent : PointerEvent)(type,
      { clientX: x + r.left, clientY: y + r.top, pointerId: 1, button: 0, bubbles: true, cancelable: true, pointerType: 'mouse', ...more }));
    const pixel = (x, y) => Array.from(g.getImageData(Math.round(x * k), Math.round(y * k), 1, 1).data).slice(0, 3);
    const away = (a, b) => Math.max(...a.map((v, i) => Math.abs(v - b[i])));
    const strip = p.sides[0].series[1], states = strip.d.strip.states;
    const row = () => V.stripRows(p)[0];
    const read = (t) => { send('pointermove', p.x.px(t), row().y + row().h / 2); return tip.hidden ? '' : Array.from(tip.children, (c) => Array.from(c.children, (e) => e.textContent).join(' ').trim()).join('|'); };
    const check = (what, ok) => { if (!ok) out += what + '\n'; };

    let got = read(T0 + 300);
    check('idle: ' + got, got === 'motor|State idle|From 2026-03-29 01:50:00|To 2026-03-29 01:58:20');
    got = read(T0 + 700);
    check('over the change: ' + got, got === 'motor|State run|From 2026-03-29 01:58:21|To 2026-03-29 ' + (summer ? '03' : '02') + ':05:00');
    got = read(T0 + 1100);
    check('no state: ' + got, !got.includes('State'));
    // Half a second is a fifth of a pixel: it has two, and the pointer finds it.
    const y = row().y + row().h / 2, x = p.x.px(T0 + 500);
    check('the band is there', p.vp.w / 1200 < 1 && V.stripBands(p, strip.d.strip).some((b) => states[b.state][0] === 'alarm' && b.x1 - b.x0 === 2));
    const want = states.find((s) => s[0] === 'alarm')[1].match(/[0-9a-f]{2}/g).map((h) => parseInt(h, 16));
    check('its colour ' + pixel(x + 0.7, y) + ' / ' + want, away(pixel(x + 0.7, y), want) < 40);
    // The band of the range lies over the background, from the top to the bottom.
    const bg = pixel(p.x.px(T0 + 50), p.vp.y + 30), red = pixel(p.x.px(T0 + 150), p.vp.y + 30);
    check('range ' + red + ' on ' + bg, red[0] - bg[0] > 10 || bg[1] - red[1] > 10);
    check('not beside it', away(pixel(p.x.px(T0 + 250), p.vp.y + 30), bg) < 3);

    // It moves with the data.
    const place = p.x.px(T0 + 150);
    send('wheel', p.x.px(T0 + 600), p.vp.y + 40, { deltaY: -60 });
    V.refresh();
    check('zoomed', Math.abs(p.x.px(T0 + 150) - place) > 15);
    check('range moved', away(pixel(p.x.px(T0 + 150), p.vp.y + 30), red) < 3 && away(pixel(p.x.px(T0 + 250), p.vp.y + 30), bg) < 3);

    // Without the strip y needs no room for it, and with it again there is.
    send('pointerdown', 300, 300); send('pointerup', 300, 300); send('pointerdown', 300, 300); send('pointerup', 300, 300);
    V.refresh();
    const min = p.sides[0].y.min;
    const entry = Array.from(document.querySelectorAll('.legend button')).find((b) => b.textContent === 'motor');
    entry.click();
    V.refresh();
    check('hidden: ' + min + ' ' + p.sides[0].y.min, V.stripRows(p).length === 0 && min < -0.08 && Math.abs(p.sides[0].y.min + 0.05) < 1e-6);
    entry.click();
    V.refresh();
    check('shown again', p.sides[0].y.min === min);
    const t = p.x.ticks();
    check('zone ' + t.offset, t.offset === (summer ? '2026-03-29 UTC+1/+2' : '2026-03-29 UTC+1'));
    check('change ' + t.labels, !summer || t.labels.some((l) => l === '03:00 UTC+2'));
    )";
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

TEST(HtmlExport, WordsNamesAndSamplesOfStripsAreDrawn)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<double>{0.0, 1000.0}, std::vector<double>{0.0, 1.0}).label("level");
    // "run" is there for less than a pixel, and nothing follows it.
    ax.states(std::vector<double>{0.0, 400.0, 700.0, 700.5, 900.0, 1000.0},
              std::vector<std::string>{"idle", "warm", "run", "", "idle", "idle"})
        .label("motor");
    ax.marked_ranges({{.start = 100.0, .end = 300.0, .name = "gusts", .note = {}, .color = {}}});
    const std::string script = R"(
    const [base, over] = document.querySelectorAll('#stage > canvas'), g = base.getContext('2d');
    const p = V.plots[0], tip = document.getElementById('tip'), r = over.getBoundingClientRect();
    const check = (what, ok) => { if (!ok) out += what + '\n'; };

    // The word is on its band when it has the room, the name of the range in the range.
    const texts = [], fill = g.fillText;
    g.fillText = function (t, x, ...more) {
      const m = this.getTransform();
      texts.push([t, (m.e + m.a * x) / window.devicePixelRatio]);
      return fill.call(this, t, x, ...more);
    };
    V.refresh();
    const within = (t, a, b) => texts.some(([s, x]) => s === t && x > p.x.px(a) && x < p.x.px(b));
    check('words ' + JSON.stringify(texts), within('idle', 0, 400) && within('warm', 400, 700) && within('idle', 900, 1000));
    check('no room for run', !texts.some(([s]) => s === 'run'));
    check('name of the range', within('gusts', 100, 300));

    // The second pixel of the narrow band is beyond its end, and is still the band.
    const strip = p.sides[0].series[1].d.strip, row = V.stripRows(p)[0];
    const band = V.stripBands(p, strip).find((b) => strip.states[b.state][0] === 'run');
    const read = (x) => {
      over.dispatchEvent(new PointerEvent('pointermove', { clientX: x + r.left, clientY: row.y + row.h / 2 + r.top, pointerType: 'mouse' }));
      return tip.hidden ? '' : tip.textContent;
    };
    check('it is narrow', band.x1 - band.x0 === 2 && p.x.px(700.5) < band.x0 + 1);
    check('run: ' + read(band.x0 + 1.1), read(band.x0 + 1.1) === 'motorState' + 'run' + 'From700' + 'To700.5');
    check('nothing: ' + read(band.x0 + 4), !read(band.x0 + 4).includes('State'));

    // The entry of the legend has a piece of each colour.
    const entry = Array.from(document.querySelectorAll('.legend button')).find((b) => b.textContent === 'motor');
    const c = entry.querySelector('canvas'), q = c.getContext('2d'), k = c.height / 16, W = c.width / k - 6;
    const colours = p.d.legend.rows[1].cs, shade = document.createElement('canvas').getContext('2d');
    check('three colours: ' + colours, colours.length === 3 && new Set(colours).size === 3);
    colours.forEach((colour, i) => {
      shade.fillStyle = colour;
      shade.fillRect(0, 0, 1, 1);
      const want = shade.getImageData(0, 0, 1, 1).data.join();
      const got = q.getImageData(Math.round((3 + W / 2 - 9 + 18 * (i + 0.5) / colours.length) * k), c.height >> 1, 1, 1).data.join();
      check('sample ' + got + ' is not ' + want, got === want);
    });
    )";
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

TEST(HtmlExport, ABandThatStandsForManySaysSo)
{
    const size_t             n = 2 * HTML_MAX_POINTS;
    std::vector<double>      x(n);
    std::vector<std::string> states(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i]      = static_cast<double>(i) + (i % 2 == 0 ? 0.0 : 0.25);
        states[i] = i % 2 == 0 ? "off" : "on";
    }
    Figure fig({.width = 800, .height = 600});
    fig.subplot(1, 1, 1).states(x, states).label("power");
    const std::string script = R"(
    const over = document.querySelectorAll('#stage > canvas')[1], p = V.plots[0], tip = document.getElementById('tip');
    const r = over.getBoundingClientRect(), row = V.stripRows(p)[0];
    over.dispatchEvent(new PointerEvent('pointermove', { clientX: 400 + r.left, clientY: row.y + row.h / 2 + r.top, pointerType: 'mouse' }));
    if (!/^powerBands\d+Longestoff?From\d+To\d+/.test(tip.textContent)) out += tip.textContent;
    )";
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

// A plot whose y keeps to what x shows: the ranges are those of the app.
TEST(HtmlExport, YFollowsXAsInTheApp)
{
    struct Case
    {
        const char*                name;
        std::function<void(Axes&)> make;
    };
    std::vector<float> wave(200);
    for (size_t i = 0; i < wave.size(); ++i)
        wave[i] = 3.0f + std::sin(static_cast<float>(i) * 0.1f) * static_cast<float>(i) * 0.01f;
    const Case cases[] = {
        {"line", [&](Axes& ax) { ax.line(ramp(200), wave); }},
        {"line with strip",
         [&](Axes& ax)
         {
             ax.line(ramp(200), wave);
             on_off(ax, 150);
         }},
        {"log",
         [&](Axes& ax)
         {
             ax.line(ramp(200), wave);
             ax.yscale(ScaleType::Log10);
         }},
        {"square root",
         [&](Axes& ax)
         {
             ax.scatter(ramp(200), wave);
             ax.yscale(ScaleType::Sqrt);
         }},
        {"tight",
         [&](Axes& ax)
         {
             ax.line(ramp(200), wave);
             ax.autoscale_mode(AutoscaleMode::Tight);
         }},
        {"unsorted",
         [&](Axes& ax)
         {
             std::vector<float> x = ramp(200);
             std::ranges::reverse(x);
             std::swap(x[3], x[100]);
             ax.line(x, wave);
         }},
        {"a hidden one and one that does not count",
         [&](Axes& ax)
         {
             ax.line(ramp(200), wave);
             ax.line(ramp(200), std::vector<float>(200, 90.0f)).visible(false);
             ax.line(ramp(200), std::vector<float>(200, 80.0f)).set_excluded_from_autoscale(true);
         }},
        {"bars", [&](Axes& ax) { ax.bar(ramp(200), wave); }},
        {"stems", [&](Axes& ax) { ax.stem(ramp(200), wave); }},
        {"band", [&](Axes& ax) { ax.band(ramp(200), std::vector<float>(200, 1.0f), wave); }},
        {"image",
         [&](Axes& ax)
         {
             ax.imshow(std::vector<float>(100, 1.0f), 10, 10).extent(0.0, 60.0, -4.0, 9.0);
             ax.line(ramp(200), wave);
         }},
        {"runs backwards",
         [&](Axes& ax)
         {
             ax.line(ramp(200), wave);
             ax.ylim(9.0, -9.0);
         }},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.name);
        Figure fig({.width = 800, .height = 600});
        Axes&  ax = fig.subplot(1, 1, 1);
        c.make(ax);
        ax.keep_y_fitted(true);
        ax.xlim(0.0, 150.0);
        fig.compute_layout();
        ax.set_viewport({60.0f, 20.0f, 500.0f, 400.0f});
        std::string script = "const cases = [\n";
        for (const auto& [lo, hi] :
             std::initializer_list<std::pair<double, double>>{{0.0, 150.0},
                                                              {20.2, 41.7},
                                                              {150.0, 199.0},
                                                              {60.0, 30.0},
                                                              {300.0, 400.0}})
        {
            ax.xlim(lo, hi);
            const AxisLimits y = ax.y_limits();
            script +=
                std::format("[{}, {}, {}, {}],\n", lo, hi, js_number(y.min), js_number(y.max));
        }
        ax.xlim(0.0, 150.0);
        script += R"(];
        const p = V.plots[0], y = p.sides[0].y;
        for (const [lo, hi, a, b] of cases) {
          p.x.set(lo, hi);
          p.setViewport(60, 20, 500, 400);
          V.setAutoRanges();
          if (Math.abs(y.min - a) + Math.abs(y.max - b) > 1e-5 * Math.abs(b - a)) out += [lo, hi] + ': ' + [y.min, y.max] + ' is not ' + [a, b] + '\n';
        })";
        const std::string result = script_result(fig, script);
        if (result.empty())
            GTEST_SKIP() << "no browser";
        EXPECT_EQ(result, ".");
    }
}

TEST(HtmlExport, PlotsThatShareYAreThoseOfTheApp)
{
    for (const bool kept : {false, true})
        for (const bool strip : {false, true})
        {
            SCOPED_TRACE(std::format("kept {}, strip {}", kept, strip));
            Figure fig({.width = 800, .height = 600});
            auto&  a = fig.subplot(1, 2, 1);
            auto&  b = fig.subplot(1, 2, 2);
            a.line(ramp(101), ramp(101)).label("wide");
            b.line(std::vector<float>{0.0f, 100.0f}, std::vector<float>{10.0f, 30.0f});
            if (strip)
                on_off(b, 90);
            b.sharey(a);
            a.keep_y_fitted(kept);
            fig.compute_layout();
            a.set_viewport({60.0f, 20.0f, 300.0f, 400.0f});
            b.set_viewport({420.0f, 20.0f, 300.0f, 400.0f});
            std::string script = "const cases = [\n";
            for (const auto& [a0, a1, b0, b1] : {std::array{0.0, 100.0, 0.0, 100.0},
                                                 std::array{40.0, 60.0, 0.0, 100.0},
                                                 std::array{0.0, 5.0, 0.0, 100.0},
                                                 std::array{0.0, 100.0, 0.0, 10.0}})
            {
                a.xlim(a0, a1);
                b.xlim(b0, b1);
                const AxisLimits y = a.y_limits();
                EXPECT_EQ(b.y_limits().min, y.min);
                script += std::format("[{}, {}, {}, {}, {}, {}],\n",
                                      a0,
                                      a1,
                                      b0,
                                      b1,
                                      js_number(y.min),
                                      js_number(y.max));
            }
            a.xlim(0.0, 100.0);
            b.xlim(0.0, 100.0);
            script += R"(];
            const [p, q] = V.plots;
            for (const [a0, a1, b0, b1, lo, hi] of cases) {
              p.x.set(a0, a1);
              q.x.set(b0, b1);
              p.setViewport(60, 20, 300, 400);
              q.setViewport(420, 20, 300, 400);
              V.setAutoRanges();
              for (const { y } of [p.sides[0], q.sides[0]])
                if (Math.abs(y.min - lo) + Math.abs(y.max - hi) > 1e-5 * (hi - lo)) out += [a0, a1, b0, b1] + ': ' + [y.min, y.max] + ' is not ' + [lo, hi] + '\n';
            })";
            const std::string result = script_result(fig, script);
            if (result.empty())
                GTEST_SKIP() << "no browser";
            EXPECT_EQ(result, ".");
        }
}

TEST(HtmlExport, GesturesOnAPlotWhoseYFollowsX)
{
    std::vector<float> y(101);
    for (size_t i = 0; i < y.size(); ++i)
        y[i] = static_cast<float>(i * i);
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(101), y);
    ax.xlim(0.0, 100.0);
    ax.keep_y_fitted(true);
    const std::string script = R"(
    const over = document.querySelectorAll('#stage > canvas')[1], p = V.plots[0], axis = p.sides[0].y, vp = p.vp;
    const r = over.getBoundingClientRect();
    const send = (type, [x, y], more) => over.dispatchEvent(new (type === 'wheel' ? WheelEvent : PointerEvent)(type,
      { clientX: x + r.left, clientY: y + r.top, pointerId: 1, button: 0, bubbles: true, cancelable: true, pointerType: 'mouse', ...more }));
    over.setPointerCapture = () => {};
    const check = (what, ok) => { if (!ok) out += what + ' ' + JSON.stringify([p.x.min, p.x.max, axis.min, axis.max]) + '\n'; };
    const fits = (lo, hi) => Math.abs(axis.min - (lo - 0.05 * (hi - lo))) + Math.abs(axis.max - (hi + 0.05 * (hi - lo))) < 1e-3 * hi;
    const at = (x, f) => [p.x.px(x), vp.y + vp.h * f];
    const tap = (q) => { send('pointerdown', q); send('pointerup', q); };
    check('start', fits(0, 10000));

    // The hand moves x only; y waits for its end.
    const y0 = axis.min;
    let from = at(80, 0.5), to = [from[0] + p.x.px(60) - p.x.px(30), vp.y + vp.h * 0.8];
    send('pointerdown', from); send('pointermove', to);
    V.refresh();
    check('while it moves', axis.min === y0 && Math.abs(p.x.min + 30) < 0.1);
    send('pointerup', to);
    V.refresh();
    check('after it', fits(0, 4900));
    // A box takes its width alone.
    tap(at(20, 0.4)); tap(at(20, 0.4));
    V.refresh();
    check('double click', fits(0, 10000));
    from = at(9.7, 0.3); to = at(20.3, 0.6);
    send('pointerdown', from, { ctrlKey: true }); send('pointermove', to, { ctrlKey: true }); send('pointerup', to, { ctrlKey: true });
    V.refresh();
    check('zoom box', fits(100, 400));
    // Keys too.
    p.el.dispatchEvent(new KeyboardEvent('keydown', { key: '0' }));
    V.refresh();
    p.el.dispatchEvent(new KeyboardEvent('keydown', { key: 'ArrowUp' }));
    V.refresh();
    check('arrow up', fits(0, 10000));
    p.el.dispatchEvent(new KeyboardEvent('keydown', { key: 'ArrowLeft', shiftKey: true }));
    V.refresh();
    check('arrow left', p.x.min === -50 && fits(0, 2500));
    // The wheel with Ctrl zooms y alone, and then y stays there.
    p.el.dispatchEvent(new KeyboardEvent('keydown', { key: '0' }));
    V.refresh();
    send('wheel', at(50, 0.5), { deltaY: -200, ctrlKey: true });
    V.refresh();
    const own = [axis.min, axis.max];
    check('y by hand', !axis.follows() && own[1] - own[0] < 9000 && p.x.min === 0);
    send('wheel', at(50, 0.5), { deltaY: -200, shiftKey: true });
    V.refresh();
    check('it stays', axis.min === own[0] && axis.max === own[1] && p.x.min > 0);
    tap(at(50, 0.5)); tap(at(50, 0.5));
    V.refresh();
    check('follows again', axis.follows() && fits(0, 10000));
    )";
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

TEST(HtmlExport, RowsWithNothingButStripsAreLow)
{
    Figure fig({.width = 800, .height = 600});
    fig.subplot(2, 1, 1).line(ramp(5), ramp(5));
    on_off(fig.subplot(2, 1, 2), 5);
    const std::string script = R"(
    const [a, b] = V.plots;
    const want = Math.round(b.d.tickPx * 2.2 + 3 + 3);
    if (b.vp.h !== want || a.vp.h < 5 * b.vp.h) out += [a.vp.h, b.vp.h, want];
    if (b.d.legend) out += ' legend';
    )";
    const std::string result = script_result(fig, script);
    if (result.empty())
        GTEST_SKIP() << "no browser";
    EXPECT_EQ(result, ".");
}

}   // namespace
}   // namespace spectra
