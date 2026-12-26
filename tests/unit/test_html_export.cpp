// Interactive HTML export (io/html_export.cpp): what the page holds, that texts and
// the policy keep it harmless and offline, and, where Google Chrome is installed,
// that the viewer runs and makes the ticks and readouts of the app.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <gtest/gtest.h>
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
#include <spectra/series_stats.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/axis_ticks.hpp"
#include "core/datetime_ticks.hpp"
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

TEST(HtmlExport, AHiddenSeriesIsMarkedAndKeepsItsData)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(3), ramp(3)).label("shown");
    ax.line(ramp(5), ramp(5)).label("hidden").visible(false);
    const Page page(fig);
    EXPECT_FALSE(page.series(0).has("off"));
    EXPECT_EQ(page.series(1)["off"].number, 1.0);
    EXPECT_EQ(page.column(page.series(1)["pts"]["x"]).size(), 5u);
    // Its legend entry shows it again.
    EXPECT_EQ(page.plot()["legend"]["rows"].size(), 2u);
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
        "timeout 60 {0} --headless=new --disable-gpu --no-first-run --disable-extensions "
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

TEST(HtmlExport, TicksAreThoseOfTheApp)
{
    struct Case
    {
        ScaleType scale;
        bool      time;
        double    lo, hi;
    };
    const Case cases[] = {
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
    };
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
                (x_axis ? ax.xlim(c.lo, c.hi) : ax.ylim(c.lo, c.hi));
                const auto side = static_cast<float>(px);
                ax.set_viewport({0.0f, 0.0f, side, side});
                const AxisLimits lim   = x_axis ? ax.x_limits() : ax.y_limits();
                const TickResult t     = x_axis ? ax.compute_x_ticks() : ax.compute_y_ticks();
                const char*      scale = c.scale == ScaleType::Log10  ? "'log10'"
                                         : c.scale == ScaleType::Log2 ? "'log2'"
                                         : c.scale == ScaleType::Sqrt ? "'sqrt'"
                                                                      : "undefined";
                script += std::format("[{{scale: {}, time: {}}}, {}, {}, {}, {}, [",
                                      scale,
                                      c.time ? 1 : 0,
                                      js_number(lim.min),
                                      js_number(lim.max),
                                      px,
                                      x_axis);
                for (const double v : t.positions)
                    script += js_number(v) + ",";
                script += "], [";
                for (const std::string& l : t.labels)
                    script += js_text(l) + ",";
                script += "], " + js_text(t.offset_label) + "],\n";
            }
    script += R"(];
    for (const [d, lo, hi, px, side, at, labels, offset] of cases) {
      const t = V.ticks(d, lo, hi, { px, target: side ? 90 : 80, side });
      const near = (a, b) => Math.abs(a - b) <= 1e-9 * Math.abs(hi - lo) + 1e-14 * Math.abs(b);
      const same = t.at.length === at.length && t.at.every((v, i) => near(v, at[i]))
        && t.labels.every((l, i) => l === labels[i]) && (t.offset || '') === offset;
      if (!same) out += JSON.stringify([d, lo, hi, px, side]) + '\n  page ' + JSON.stringify([t.at, t.labels, t.offset])
        + '\n  app  ' + JSON.stringify([at, labels, offset]) + '\n';
    })";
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
    for (const double t : {1.8e9, 1.8e9 + 0.123456, 1.8e9 + 59.9999999, 1234.5, -5.0, 1.7e9 + 0.5})
        for (const double step : {0.0, 1e-6, 0.004, 0.5, 1.0, 90.0, 100000.0})
            script += std::format("[{}, {}, {}],",
                                  js_number(t),
                                  js_number(step),
                                  js_text(format_datetime_readout(t, step)));
    script += R"(];
    for (const [v, text] of numbers)
      if (V.readout(v) !== text) out += v + ': ' + V.readout(v) + ' is not ' + text + '\n';
    for (const [t, step, text] of times)
      if (V.timeReadout(t, step) !== text) out += t + ' / ' + step + ': ' + V.timeReadout(t, step) + ' is not ' + text + '\n';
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

}   // namespace
}   // namespace spectra
