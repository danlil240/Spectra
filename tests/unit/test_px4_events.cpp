// Unit tests for the events of a PX4 log: the .xz decoder, the texts of the events, and how they
// come among the text messages.

#include <gtest/gtest.h>

#include "adapters/px4/logs/px4_events.hpp"
#include "adapters/px4/logs/xz_decoder.hpp"

#include "px4_event_log.hpp"
#include "ulog_builder.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace spectra::px4;
using namespace px4_test;

namespace
{

std::vector<uint8_t> bytes_of(const std::string& s)
{
    return {s.begin(), s.end()};
}

std::vector<uint8_t> fixture(const std::string& name)
{
    std::ifstream in(std::string(SPECTRA_SOURCE_DIR) + "/tests/data/xz/" + name, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// What the fixtures hold: pattern() in tests/data/xz/make_xz_fixtures.py.
std::vector<uint8_t> pattern(size_t n)
{
    std::vector<uint8_t> out;
    uint32_t             x    = 1;
    const auto           draw = [&x](size_t below)
    {
        x = (x * 1103515245u + 12345u) & 0x7FFFFFFFu;
        return static_cast<size_t>(x >> 8) % below;
    };
    while (out.size() < n)
    {
        if (out.size() / 4096 % 4 == 3)
            out.push_back(static_cast<uint8_t>(draw(256)));
        else if (out.size() < 16 || draw(4) != 0)
            out.push_back(static_cast<uint8_t>('a' + draw(6)));
        else
        {
            const size_t distance = 1 + draw(draw(2) != 0 ? out.size() : 16);
            for (size_t left = 2 + draw(30); left > 0; --left)
                out.push_back(out[out.size() - distance]);
        }
    }
    out.resize(n);
    return out;
}

constexpr size_t kPattern = 20000;

struct Decoded
{
    bool                 ok{false};
    std::vector<uint8_t> out;
    std::string          error;
};

Decoded decode(std::span<const uint8_t> in, size_t max_output = 1u << 20)
{
    Decoded d;
    d.out = {1, 2, 3};   // of a call before
    d.ok  = xz_decompress(in, max_output, d.out, d.error);
    return d;
}

std::string text_of(uint32_t id, const std::string& arguments = {})
{
    Px4EventDictionary dictionary;
    std::string        error;
    EXPECT_TRUE(dictionary.parse_json(kEvents, error)) << error;
    const auto args = bytes_of(arguments);
    return dictionary.describe(id, args).text;
}

// A log with a dictionary; its messages as "1.500 WARN text".
class EventLog
{
   public:
    explicit EventLog(const std::string& dictionary = xz_stored(kEvents))
    {
        log.add_format("vehicle_status:uint64_t timestamp;uint8_t nav_state;");
        define_events(log, dictionary);
        log.add_subscription(0, 1, "vehicle_status");
    }

    void mode(uint64_t t_us, uint8_t nav_state) { log.add_data(1, t_us, &nav_state, 1); }

    void event(uint64_t           t_us,
               uint32_t           id,
               const std::string& arguments = {},
               uint8_t            levels    = event_levels(6, 4))
    {
        add_event(log, t_us, id, levels, arguments);
    }

    // The head of a report of checks; the checks follow.
    void report(uint64_t t_us)
    {
        event(t_us, kSummary, event_arguments(uint64_t{0}), event_levels(8, 8));
    }

    Px4Messages messages()
    {
        const auto path =
            std::filesystem::temp_directory_path()
            / (std::string("spectra_px4_events_")
               + testing::UnitTest::GetInstance()->current_test_info()->name() + ".ulg");
        log.write_to_file(path.string());
        Px4Messages out;
        {
            ULogReader reader;
            EXPECT_TRUE(reader.open(path.string())) << reader.last_error();
            out = px4_messages(reader);
        }
        std::filesystem::remove(path);
        return out;
    }

    std::vector<std::string> lines()
    {
        std::vector<std::string> out;
        for (const ULogLogMessage& m : messages().lines)
            out.push_back(std::to_string(m.timestamp_us / 1000) + " " + m.level_name() + " "
                          + m.message);
        return out;
    }

    ULogBuilder log;
};

using Lines = std::vector<std::string>;

constexpr uint32_t kEveryMode = 0xFFFFFFFFu;

}   // namespace

// ─── The .xz decoder ─────────────────────────────────────────────────────

TEST(XzDecoderTest, ReadsWhatPythonAndXzWrite)
{
    for (const char* name : {"python.xz", "none.xz", "blocks.xz"})
    {
        const auto in = fixture(name);
        ASSERT_FALSE(in.empty()) << name;
        const Decoded d = decode(in);
        EXPECT_TRUE(d.ok) << name << ": " << d.error;
        EXPECT_TRUE(d.error.empty()) << name;
        EXPECT_TRUE(d.out == pattern(kPattern)) << name;
    }
}

TEST(XzDecoderTest, NothingInIsNotAnEmptyFile)
{
    EXPECT_FALSE(decode({}).ok);
    const Decoded empty = decode(bytes_of(xz_stored("")));
    EXPECT_TRUE(empty.ok) << empty.error;
    EXPECT_TRUE(empty.out.empty());
}

TEST(XzDecoderTest, ATruncatedFileIsAnError)
{
    for (const char* name : {"python.xz", "none.xz", "blocks.xz"})
    {
        const auto in = fixture(name);
        for (size_t n = 0; n < in.size(); n += n < 100 || n + 100 > in.size() ? 1 : 61)
        {
            const Decoded d = decode(std::span(in).first(n));
            EXPECT_FALSE(d.ok) << name << " cut at " << n;
            EXPECT_TRUE(d.out.empty()) << name << " cut at " << n;
            EXPECT_FALSE(d.error.empty()) << name << " cut at " << n;
        }
    }
}

// Whatever is damaged, wrong bytes never come out of a file with a checksum.
TEST(XzDecoderTest, AFlippedBitIsAnError)
{
    const auto right = pattern(kPattern);
    for (const char* name : {"python.xz", "blocks.xz"})
    {
        auto in = fixture(name);
        for (size_t i = 0; i < in.size(); i += i < 100 || i + 100 > in.size() ? 1 : 61)
        {
            const auto flip = static_cast<uint8_t>(1u << (i % 8));
            in[i] ^= flip;
            const Decoded d = decode(in);
            EXPECT_TRUE(d.ok ? d.out == right : d.out.empty()) << name << " byte " << i;
            in[i] ^= flip;
        }
    }
}

TEST(XzDecoderTest, TheOutputHasALimit)
{
    const auto python = fixture("python.xz");
    EXPECT_TRUE(decode(python, kPattern).ok);
    EXPECT_FALSE(decode(python, kPattern - 1).ok);
    const auto blocks = fixture("blocks.xz");   // no single block is too large
    EXPECT_TRUE(decode(blocks, kPattern).ok);
    EXPECT_FALSE(decode(blocks, kPattern - 1).ok);

    const auto zeros = fixture("zeros.xz");
    ASSERT_LT(zeros.size(), 2000u);
    const Decoded d = decode(zeros, 1u << 20);
    EXPECT_FALSE(d.ok);
    EXPECT_EQ(d.error, "more data than expected");
    EXPECT_EQ(decode(zeros, 3000000).out, std::vector<uint8_t>(3000000, 0));
}

TEST(XzDecoderTest, HeadersThatDoNotFitTheData)
{
    const std::string data  = "0123456789";
    const std::string lzma2 = lzma2_stored(data);
    const auto        error = [&](const XzFaults& faults)
    { return decode(bytes_of(xz_file(lzma2, data, faults))).error; };

    EXPECT_EQ(error({}), "");
    const std::string packed = xz_number(lzma2.size());
    EXPECT_EQ(error({.sizes = packed + xz_number(data.size())}), "");
    EXPECT_NE(error({.sizes = packed + xz_number(data.size() + 1)}), "");
    EXPECT_NE(error({.sizes = xz_number(lzma2.size() + 1) + xz_number(data.size())}), "");
    // Believing this one would take all the memory there is.
    EXPECT_NE(error({.sizes = packed + xz_number(uint64_t{1} << 62)}), "");
    EXPECT_EQ(error({.index_unpacked = 1}), "a damaged index");
    EXPECT_EQ(error({.check = 10}), "an unsupported checksum");   // SHA-256
    EXPECT_EQ(error({.filters = "\x03\x21"}), "an unsupported compression");
    EXPECT_EQ(error({.filters = "\x04"}), "an unsupported compression");
    // Data that is not compressed decodes whatever is in it: only the checksum tells.
    EXPECT_EQ(decode(bytes_of(xz_file(lzma2_stored("0123456780"), data))).error,
              "a wrong checksum");
    // A second file behind the first one would be lost without a word.
    const std::string file = xz_file(lzma2, data);
    EXPECT_EQ(decode(bytes_of(file + file)).error, "more than one stream");
    EXPECT_TRUE(decode(bytes_of(file + std::string(4, '\0'))).ok);
}

TEST(XzDecoderTest, ChunksThatReferToWhatIsNotThere)
{
    const auto error = [](const std::string& lzma2)
    { return decode(bytes_of(xz_file(lzma2, ""))).error; };

    // Goes on with a dictionary, and with properties, that nothing has set.
    EXPECT_EQ(error(std::string("\x02\x00\x00x\x00", 5)), "a damaged chunk");
    EXPECT_EQ(error(std::string("\x80\x00\x00\x00\x05\0\0\0\0\0\0\0", 12)), "a damaged chunk");
    EXPECT_EQ(error(std::string("\x01\x00\x00x\x80\x00\x00\x00\x05\0\0\0\0\0\0\0", 16)),
              "a damaged chunk");
    EXPECT_EQ(error("\x03"), "a damaged chunk");
    EXPECT_EQ(error("\x7F"), "a damaged chunk");
    // Properties out of range: 225, and four literal bits with one position bit.
    EXPECT_EQ(error(std::string("\xE0\x00\x00\x00\x05\xE1\0\0\0\0\0\0\0", 13)), "a damaged chunk");
    EXPECT_EQ(error(std::string("\xE0\x00\x00\x00\x05\x0D\0\0\0\0\0\0\0", 13)), "a damaged chunk");
    // A match at the very start: all the bits of the range coder are ones.
    EXPECT_EQ(error(std::string("\xE0\x00\x10\x00\x07\x5D\x00\xFF\xFF\xFF\xFF\xFF\xFF\xFF\0", 15)),
              "damaged data");
}

// ─── The texts ───────────────────────────────────────────────────────────

TEST(Px4EventTextTest, ArgumentsEnumsUnitsAndDecimals)
{
    EXPECT_EQ(text_of(kLowBatteryLevel), "Low battery level, return advised");
    EXPECT_EQ(text_of(kFailsafe, event_arguments(uint8_t{3}, uint8_t{2}, uint16_t{5})),
              "Critical battery level: switching to RTL in 5 seconds");
    EXPECT_EQ(text_of(kReturn, event_arguments(int32_t{-41}, 10.04f)),
              "RTL: start return at -41 m (10.0 m above destination)");
    EXPECT_EQ(text_of(kSensors, event_arguments(uint16_t{0x0102}, 2.5f)),
              "Failed: gyro, magnetometer, 2.50 m/s, 2.5 m\xC2\xB2, 2 \xC2\xB0"
              "C");
    EXPECT_EQ(text_of(kTypes,
                      event_arguments(int8_t{-3},
                                      uint8_t{200},
                                      int16_t{-300},
                                      uint32_t{4000000000u},
                                      std::numeric_limits<int64_t>::min(),
                                      std::numeric_limits<uint64_t>::max(),
                                      0.1f)),
              "-3 200 -300 4000000000 -9223372036854775808 18446744073709551615 0.1");
    EXPECT_EQ(text_of(kOtherComponent, event_arguments(uint8_t{7})), "Gimbal 7");
}

TEST(Px4EventTextTest, WhatTheDictionaryDoesNotHave)
{
    // Another action than those in the list, and one with an empty name.
    EXPECT_EQ(text_of(kFailsafe, event_arguments(uint8_t{99}, uint8_t{2}, uint16_t{5})),
              "Critical battery level: switching to 99 in 5 seconds");
    EXPECT_EQ(text_of(kFailsafe, event_arguments(uint8_t{0}, uint8_t{2}, uint16_t{5})),
              "Critical battery level: switching to in 5 seconds");
    // Never a number made up from bytes that are not there or not understood.
    EXPECT_EQ(text_of(kReturn, event_arguments(int32_t{7})),
              "RTL: start return at 7 m (? above destination)");
    EXPECT_EQ(text_of(kStrange, event_arguments(uint8_t{1}, uint8_t{2}, uint8_t{3})), "1 ? ?");
    EXPECT_EQ(text_of(0x01FFFFFF), "Unknown event 33554431");
    EXPECT_EQ(text_of(kSensors, event_arguments(uint16_t{0}, 1.0f)).substr(0, 9), "Failed: 0");
}

TEST(Px4EventTextTest, TagsAndEscapesBecomePlainTextOnOneLine)
{
    EXPECT_EQ(text_of(kMarkup), "Set NAV_RCL_ACT to <5 {x} {0} {a} a < b");
}

TEST(Px4EventTextTest, JsonOfAnotherShapeIsAnErrorAndNotACrash)
{
    for (const char* text :
         {"",
          "[1, 2]",
          "{\"components\": 5}",
          "{\"components\": {}}",
          "{\"components\": {\"1\": 5, \"x\": {}, \"2\": {\"event_groups\": 3}}}",
          "{\"components\": {\"1\": {\"event_groups\": {\"g\": {\"events\": []}}}}}",
          "{\"components\": {\"1\": "})
    {
        Px4EventDictionary dictionary;
        std::string        error;
        EXPECT_FALSE(dictionary.parse_json(text, error)) << text;
        EXPECT_FALSE(error.empty()) << text;
    }
    // Members of the wrong type count as missing.
    Px4EventDictionary dictionary;
    std::string        error;
    ASSERT_TRUE(dictionary.parse_json(
        R"({"components": {"1": {"namespace": 7, "enums": [], "event_groups": {"default": {"events":
            {"1": {"message": 3}, "2": {"message": "two", "arguments": {}}, "x": {}, "3": null}}}}}})",
        error));
    EXPECT_EQ(dictionary.describe(0x01000001, {}).text, "Unknown event 16777217");
    EXPECT_EQ(dictionary.describe(0x01000002, {}).text, "two");
}

// ─── Among the messages ──────────────────────────────────────────────────

TEST(Px4MessagesTest, EventsComeAmongTheTextsByTime)
{
    EventLog log;
    log.log.add_log_message('6', 1'000'000, "[logger] started");
    log.event(2'000'000, kLowBatteryLevel);
    log.log.add_log_message('4', 3'000'000, "[gps] lost");
    log.event(2'500'000, kReturn, event_arguments(int32_t{30}, 10.0f), event_levels(6, 6));
    log.event(4'000'000, kOtherComponent, event_arguments(uint8_t{1}), event_levels(3, 6));
    EXPECT_EQ(log.lines(),
              (Lines{"1000 INFO [logger] started",
                     "2000 WARN Low battery level, return advised",
                     "2500 INFO RTL: start return at 30 m (10.0 m above destination)",
                     "3000 WARN [gps] lost",
                     "4000 ERROR Gimbal 1"}));
}

// "Protocol" and "disabled" are levels for other programs.
TEST(Px4MessagesTest, EventsThatAreNotForPeopleAreNotListed)
{
    EventLog log;
    log.event(1'000'000, kLowBatteryLevel, {}, event_levels(8, 8));
    log.event(2'000'000, kLowBatteryLevel, {}, event_levels(9, 9));
    log.event(3'000'000, kLowBatteryLevel, {}, event_levels(7, 9));
    EXPECT_EQ(log.lines(), Lines{"3000 DEBUG Low battery level, return advised"});
}

TEST(Px4MessagesTest, ATextThatRepeatsAnEventIsLeftOut)
{
    EventLog log;
    // The same words.  The event has the values and the level, the text the module.
    log.log.add_log_message('4', 1'000'500, "[failsafe] low battery level, return advised");
    log.event(1'000'000, kLowBatteryLevel, {}, event_levels(6, 2));
    // Other words: PX4 ends its own copies with a tab.
    log.log.add_log_message('4', 2'000'400, "[failsafe] Failsafe activated\t");
    log.event(2'000'000,
              kFailsafe,
              event_arguments(uint8_t{3}, uint8_t{2}, uint16_t{5}),
              event_levels(6, 2));
    EXPECT_EQ(
        log.lines(),
        (Lines{"1000 CRIT [failsafe] Low battery level, return advised",
               "2000 CRIT [failsafe] Critical battery level: switching to RTL in 5 seconds"}));
}

TEST(Px4MessagesTest, ATextWithoutItsEventStays)
{
    EventLog log;
    log.event(1'000'000, kLowBatteryLevel);
    log.log.add_log_message('4', 1'000'050, "[battery] cell 3 is weak");   // no tab
    log.log.add_log_message('4', 1'000'100, "[failsafe] Failsafe activated\t");
    log.log.add_log_message('4', 1'000'200, "[commander] Kill engaged\t");   // one text per event
    // Long after an event, also with its words.
    log.event(2'000'000, kLowBatteryLevel);
    log.log.add_log_message('4', 2'500'000, "[failsafe] Failsafe again\t");
    log.log.add_log_message('4', 2'600'000, "[failsafe] Low battery level, return advised");
    EXPECT_EQ(log.lines(),
              (Lines{"1000 WARN [failsafe] Low battery level, return advised",
                     "1000 WARN [battery] cell 3 is weak",
                     "1000 WARN [commander] Kill engaged\t",
                     "2000 WARN Low battery level, return advised",
                     "2500 WARN [failsafe] Failsafe again\t",
                     "2600 WARN [failsafe] Low battery level, return advised"}));
}

// Two events in the same moment: each text goes with its own, whatever the order.
TEST(Px4MessagesTest, TheSameWordsComeBeforeTheNearestEvent)
{
    EventLog log;
    log.event(1'000'000, kLowBatteryLevel);
    log.event(1'001'000, kReturn, event_arguments(int32_t{30}, 10.0f));
    log.log.add_log_message('4', 1'000'100, "[navigator] RTL: started\t");
    log.log.add_log_message('4', 1'000'900, "[failsafe] Low battery level, return advised\t");
    EXPECT_EQ(
        log.lines(),
        (Lines{"1000 WARN [failsafe] Low battery level, return advised",
               "1001 WARN [navigator] RTL: start return at 30 m (10.0 m above destination)"}));
}

TEST(Px4MessagesTest, AnEventTheDictionaryDoesNotKnow)
{
    EventLog log;
    log.event(1'000'000, 0x01FFFFFF);
    log.log.add_log_message('4', 1'000'100, "[commander] Something\t");   // says it better
    log.event(2'000'000, 0x01FFFFFF);
    EXPECT_EQ(log.lines(),
              (Lines{"1000 WARN [commander] Something\t", "2000 WARN Unknown event 33554431"}));
}

// PX4 sends the whole list of failing checks again whenever one of them changes.
TEST(Px4MessagesTest, ACheckIsListedWhenItAppears)
{
    EventLog   log;
    const auto gcs     = event_arguments(kEveryMode, uint8_t{1});
    const auto battery = [](float volt) { return event_arguments(kEveryMode, uint8_t{1}, volt); };
    log.mode(500'000, 4);
    log.report(1'000'000);
    log.event(1'000'000, kNoGcs, gcs);
    log.report(2'000'000);
    log.event(2'000'000, kNoGcs, gcs);
    log.event(2'000'000, kLowBattery, battery(14.21f));
    log.log.add_log_message('4', 2'000'100, "[health] Preflight Fail: low battery (14.2 V)");
    log.report(3'000'000);
    log.event(3'000'000, kNoGcs, gcs);
    log.event(3'000'000, kLowBattery, battery(14.1f));   // the same, with another value
    log.log.add_log_message('4', 3'000'100, "[health] Preflight Fail: low battery (14.1 V)");
    log.report(4'000'000);
    log.event(4'000'000, kNoGcs, gcs);
    log.report(5'000'000);
    log.event(5'000'000, kNoGcs, gcs);
    log.event(5'000'000, kLowBattery, battery(14.0f));   // gone in between
    log.event(5'000'000, kFlightTime, gcs);
    EXPECT_EQ(log.lines(),
              (Lines{"1000 WARN No connection to the ground control station",
                     "2000 WARN [health] Low battery (14.2 V)",
                     "5000 WARN Low battery (14.0 V)",
                     "5000 WARN Remaining flight time low"}));
}

// "No offboard signal" is an error of every log, for a mode that nobody flies.
TEST(Px4MessagesTest, OnlyChecksOfTheModeFlown)
{
    EventLog log;
    log.mode(1'000'000, 2);
    log.mode(3'000'000, 14);
    const auto in_offboard = event_arguments(uint32_t{1} << 14, uint8_t{1});
    log.report(500'000);   // before the first mode in the log: that one
    log.event(500'000, kNoGcs, in_offboard);
    log.event(500'000, kFlightTime, event_arguments(uint32_t{1} << 2, uint8_t{1}));
    log.report(2'000'000);
    log.event(2'000'000, kNoGcs, in_offboard);
    log.report(4'000'000);
    log.event(4'000'000, kNoGcs, in_offboard);
    log.event(4'000'000, kLowBattery, event_arguments(uint32_t{0}, uint8_t{1}, 14.0f));
    EXPECT_EQ(log.lines(),
              (Lines{"500 WARN Remaining flight time low",
                     "4000 WARN No connection to the ground control station",
                     "4000 WARN Low battery (14.0 V)"}));
}

TEST(Px4MessagesTest, WithoutADictionaryTheTextsAreAsTheyWere)
{
    const auto fill = [](EventLog& log)
    {
        log.event(1'000'000, kLowBatteryLevel);
        log.log.add_log_message('4', 1'000'100, "[failsafe] Failsafe activated\t");
        log.log.add_log_message('6', 500'000, "[logger] late\t");
    };
    const Lines texts{"1000 WARN [failsafe] Failsafe activated\t", "500 INFO [logger] late\t"};

    const std::string file = xz_stored(kEvents);
    EventLog          damaged(file.substr(0, file.size() / 2));
    fill(damaged);
    EXPECT_EQ(damaged.lines(), texts);
    EXPECT_NE(damaged.messages().problem.find("the data ends too early"), std::string::npos)
        << damaged.messages().problem;

    EventLog other(xz_stored("{}"));
    fill(other);
    EXPECT_EQ(other.lines(), texts);
    EXPECT_NE(other.messages().problem, "");

    ULogBuilder none;
    none.add_format(
        "event:uint64_t timestamp;uint32_t id;uint8_t[25] arguments;uint8_t log_levels;");
    none.add_subscription(0, 1, "event");
    const std::string fields(30, '\1');
    none.add_data(1, 1'000'000, reinterpret_cast<const uint8_t*>(fields.data()), fields.size());
    none.add_log_message('4', 1'000'100, "[failsafe] Failsafe activated\t");
    const auto path = std::filesystem::temp_directory_path() / "spectra_px4_events_none.ulg";
    none.write_to_file(path.string());
    {
        ULogReader reader;
        ASSERT_TRUE(reader.open(path.string()));
        const Px4Messages m = px4_messages(reader);
        ASSERT_EQ(m.lines.size(), 1u);
        EXPECT_EQ(m.lines[0].message, "[failsafe] Failsafe activated\t");
        EXPECT_EQ(m.problem, "");   // an older PX4: nothing is wrong with the log
    }
    std::filesystem::remove(path);
}

// An `event` topic of another shape is not read as the one known.
TEST(Px4MessagesTest, AnotherEventTopicIsLeftAlone)
{
    ULogBuilder log;
    log.add_info_multi("uint8_t[" + std::to_string(xz_stored(kEvents).size()) + "] metadata_events",
                       xz_stored(kEvents),
                       false);
    log.add_format("event:uint64_t timestamp;float id;uint8_t[2] arguments;");
    log.add_subscription(0, 1, "event");
    const std::string fields(6, '\1');
    log.add_data(1, 1'000'000, reinterpret_cast<const uint8_t*>(fields.data()), fields.size());
    log.add_log_message('4', 1'000'100, "text\t");
    const auto path = std::filesystem::temp_directory_path() / "spectra_px4_events_other.ulg";
    log.write_to_file(path.string());
    {
        ULogReader reader;
        ASSERT_TRUE(reader.open(path.string()));
        const Px4Messages m = px4_messages(reader);
        ASSERT_EQ(m.lines.size(), 1u);
        EXPECT_EQ(m.lines[0].message, "text\t");
    }
    std::filesystem::remove(path);
}

TEST(Px4MessagesTest, ReaderWithoutALog)
{
    ULogReader reader;
    EXPECT_TRUE(px4_messages(reader).lines.empty());
}
