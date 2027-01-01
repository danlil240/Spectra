// The shared JSON reader (src/core/json_read.hpp): what it makes of valid text and
// of damaged text.

#include <gtest/gtest.h>

#include <cmath>
#include <string>

#include "core/json_read.hpp"

using namespace spectra;

namespace
{
// The value of @p text as JSON text, "" when there is none.
std::string read(std::string_view text, const JsonReadOptions& options = {})
{
    const JsonValue v = read_json(text, options);
    return v ? v.dump() : std::string{};
}

bool is_complete(std::string_view text)
{
    bool complete = false;
    read_json(text, {}, &complete);
    return complete;
}
}   // namespace

TEST(JsonRead, ValuesAndTypes)
{
    const JsonValue v = read_json(
        R"({"s":"a\u00e9\n","i":-3,"u":18446744073709551615,"d":1.5,"b":true,"n":null,"a":[1,"x",{}]})");
    EXPECT_EQ(v.member("s").string(), "a\xC3\xA9\n");
    EXPECT_EQ(v.member("i").integer<int>(), -3);
    EXPECT_EQ(v.member("i").integer<unsigned>(), std::nullopt);
    EXPECT_EQ(v.member("u").integer<uint64_t>(), 18446744073709551615u);
    EXPECT_EQ(v.member("u").integer<int64_t>(), std::nullopt);
    EXPECT_EQ(v.member("u").integer<uint32_t>(), std::nullopt);
    EXPECT_EQ(v.member("d").number(), 1.5);
    EXPECT_EQ(v.member("d").integer<int>(), std::nullopt);
    EXPECT_EQ(v.member("i").number(), -3.0);
    EXPECT_EQ(v.member("b").boolean(), true);
    EXPECT_EQ(v.member("b").number(), std::nullopt);
    EXPECT_TRUE(v.member("n"));
    EXPECT_TRUE(v.member("n").is_null());
    EXPECT_FALSE(v.member("x"));
    EXPECT_FALSE(v.member("x").is_null());
    EXPECT_EQ(v.member("a").items().size(), 3u);
    EXPECT_EQ(v.texts("a"), std::vector<std::string>{"x"});
    EXPECT_EQ(v.objects("a").size(), 1u);
    EXPECT_EQ(v.members().size(), 7u);
    EXPECT_EQ(v.members()[1].first, "i");
}

TEST(JsonRead, AMissingValueHasNothing)
{
    const JsonValue none;
    EXPECT_FALSE(none);
    EXPECT_FALSE(none.is_object());
    EXPECT_FALSE(none.member("a").find("b").string());
    EXPECT_TRUE(none.items().empty());
    EXPECT_TRUE(none.members().empty());
    EXPECT_EQ(none.text("a", "b"), "b");
    EXPECT_EQ(none.number("a", 2.0), 2.0);
    EXPECT_FALSE(read_json(""));
    EXPECT_FALSE(read_json("no json"));
}

// A value keeps the text it came from alive.
TEST(JsonRead, AValueOutlivesTheOthers)
{
    JsonValue inner;
    {
        const std::string text = R"({"a":{"b":["kept"]}})";
        inner                  = read_json(text).find("b");
    }
    EXPECT_EQ(inner.items().front().string(), "kept");
}

TEST(JsonRead, FindTakesTheKeyThatIsNestedLeast)
{
    const JsonValue v = read_json(
        R"({"label":"x","p":{"x":1,"q":{"z":4}},"l":[{"x":2},{"y":5}],"x":3,"r":{"z":6}})");
    EXPECT_EQ(v.number("x", 0), 3.0);
    EXPECT_EQ(v.number("y", 0), 5.0);
    EXPECT_EQ(v.number("z", 0), 6.0);
    EXPECT_FALSE(v.member("z"));
    EXPECT_FALSE(v.find("w"));
}

TEST(JsonRead, FallbacksForOtherTypes)
{
    const JsonValue v = read_json(R"({"a":"5","b":5,"c":nan,"d":-Infinity,"e":1e999})");
    EXPECT_EQ(v.number("a", 1), 1.0);
    EXPECT_EQ(v.text("b", "none"), "none");
    EXPECT_TRUE(v.flag("b", true));
    EXPECT_EQ(v.number("c", 1), 1.0);
    EXPECT_TRUE(std::isnan(v.find("c").number().value()));
    EXPECT_EQ(v.find("d").number(), -INFINITY);
    EXPECT_EQ(v.number("e", 1), 1.0);
}

TEST(JsonRead, TheFirstOfTwoMembersCounts)
{
    EXPECT_EQ(read(R"({"a":1,"a":{"b":[2]},"c":3,"a":4})"), R"({"a":1,"c":3})");
}

TEST(JsonRead, DamagedText)
{
    const std::string good = R"({"a":[1,2],"b":"x"})";
    EXPECT_EQ(read(R"({"a":[1,2,],"b":"x",})"), good);
    EXPECT_EQ(read(R"({,"a":[1,,2]"b":"x"})"), good);
    EXPECT_EQ(read(R"({"a":[1 2] "b":"x"})"), good);
    EXPECT_EQ(read("{\"a\":[1,2], // two\n\"b\":\"x\"}"), good);
    EXPECT_EQ(read("\xEF\xBB\xBF" + good + " and more"), good);
    EXPECT_EQ(read(R"({"a":[1,2],"b":"x","c":})"), good);
    EXPECT_EQ(read(R"({"a":[1,2],"c":,"b":"x"})"), good);
    EXPECT_EQ(read(R"({"a":[1,2],"stray","b":"x"})"), good);
    EXPECT_EQ(read(R"({"a":[1,2},"b":"x"})"), R"({"a":[1,2],"b":"x"})");
    EXPECT_EQ(read(R"({a:{"b":1},"c":2})"), R"({"":{"b":1},"c":2})");
}

TEST(JsonRead, AMissingColon)
{
    const std::string good = R"({"a":[1,2],"b":"x","c":-3})";
    EXPECT_EQ(read(R"({"a"[1,2],"b":"x","c":-3})"), good);
    EXPECT_EQ(read(R"({"a":[1,2],"b" "x","c" -3})"), good);
    EXPECT_EQ(read(R"({"a":[1,2],"stray""b":"x","c":-3})"), good);
}

// What is on the other lines is read.
TEST(JsonRead, AMissingQuote)
{
    for (const std::string eol : {"\n", "\r\n"})
    {
        const auto lines = [&](const std::string& b)
        { return read("{" + eol + "  \"a\": 1," + eol + b + eol + "  \"c\": \"z\"" + eol + "}"); };
        EXPECT_EQ(lines(R"(  "b": "x y",)"), R"({"a":1,"b":"x y","c":"z"})");
        EXPECT_EQ(lines(R"(  "b": "x y,)"), R"({"a":1,"b":"x y","c":"z"})");
        EXPECT_EQ(lines(R"(  "b: "x y",)"), R"({"a":1,"c":"z"})");
        EXPECT_EQ(lines(R"(  b": "x y",)"), R"({"a":1,"c":"z"})");
    }
    // Line breaks that belong to the text.
    const std::string breaks = R"({"a":"x\n","b":"y\n\n"})";
    EXPECT_EQ(read("{\"a\":\"x\n\",\"b\":\"y\n\n\"}"), breaks);
}

TEST(JsonRead, DamagedNumbersAndWords)
{
    EXPECT_EQ(read("[.5,+5,007,1.,-.25,1e,2e+3,00,]"), "[0.5,5,7,1,-0.25,1,2000.0,0]");
    EXPECT_EQ(read("[yes,True,nullx,12px,]"), "[null,null,null,12]");
    EXPECT_EQ(read("[1e999]"), "[\"1e999\"]") << "no double holds it, but its text says so";
}

TEST(JsonRead, DamagedTexts)
{
    const auto text = [](const std::string& json, bool keep = false)
    { return read_json(json, {.keep_unknown_escapes = keep}).items().at(0).string().value(); };
    EXPECT_EQ(text("[\"a\nb\x01\"]"), "a\nb\x01");
    EXPECT_EQ(text("[\"\xB0"
                   "C \xC3\xA9\"]"),
              "\xB0"
              "C \xC3\xA9");
    EXPECT_EQ(text("[\"\xFF\x80\xC0\"]"), "\xFF\x80\xC0");
    // Not in the macros: MSVC reads the escapes of raw strings there.
    const std::string path   = R"(["C:\dir\u12"])";
    const std::string halves = R"(["\ud83d\ude00 \ud83d \ude00 \ud83dx"])";
    const std::string open   = R"(["cut off\)";
    EXPECT_EQ(text(path), "C:diru12");
    EXPECT_EQ(text(path, true), "C:\\dir\\u12");
    EXPECT_EQ(text(halves), "\xF0\x9F\x98\x80 \xEF\xBF\xBD \xEF\xBF\xBD \xEF\xBF\xBDx");
    EXPECT_EQ(text(R"(["cut off)"), "cut off");
    EXPECT_EQ(text(open), "cut off\\");
}

TEST(JsonRead, TextThatIsCutOff)
{
    const std::string json = R"({"a":{"b":1,"c":{"d":2}},"l":[{"e":3},{"f":4,"g":[5)";
    EXPECT_EQ(read(json), R"({"a":{"b":1,"c":{"d":2}},"l":[{"e":3}]})");
    EXPECT_EQ(read(json, {.drop_unfinished = true}), R"({"a":{"b":1,"c":{"d":2}}})");
    EXPECT_EQ(read(R"({"a":{"b":1,"c")"), R"({"a":{"b":1}})");
    EXPECT_EQ(read(R"({"a":{"b":1,"c")", {.drop_unfinished = true}), "{}");
    EXPECT_EQ(read(R"({"a":1,"b":)"), R"({"a":1})");

    // None of them throws, and only the whole text is complete.
    const std::string whole = json + "]}]}";
    EXPECT_TRUE(is_complete(whole));
    EXPECT_TRUE(is_complete(whole + "\r\n "));
    EXPECT_FALSE(is_complete(whole + "}"));
    EXPECT_FALSE(is_complete(whole + "{}"));
    EXPECT_FALSE(is_complete("x" + whole.substr(1)));
    for (size_t size = 0; size < whole.size(); ++size)
        EXPECT_FALSE(is_complete(whole.substr(0, size))) << size;
    // Damaged, but not cut off.
    EXPECT_TRUE(is_complete(R"({"a":[1,2,],"b":nan})"));
    EXPECT_FALSE(is_complete(R"({"a":[1,2},"b":3]})"));
}

TEST(JsonRead, DeepNestingIsRefused)
{
    const auto nested = [](size_t n) { return std::string(n, '[') + std::string(n, ']'); };
    EXPECT_EQ(read(nested(500)).size(), 1000u);
    EXPECT_FALSE(read_json(nested(1000000)));
    EXPECT_EQ(read(std::string(1000000, '[')), "[]") << "what is not closed is left out";
}

TEST(JsonRead, BytesThatAreNotUtf8ComeBack)
{
    const std::string text = "a\xE9\xB0 \xC3\xA9 \xF0\x9F\x98\x80\xFF";
    std::string       back = json_mark_bytes(text);
    EXPECT_NE(back, text);
    json_restore_bytes(back);
    EXPECT_EQ(back, text);
}
