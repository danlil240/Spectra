// Tables that are not text: NumPy, Excel and MATLAB files, how their type is
// found, and that damaged ones end with a message.

#include <gtest/gtest.h>

#include <atomic>
#include <cmath>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "io/file_type.hpp"
#include "io/inflate.hpp"
#include "io/zip_reader.hpp"
#include "table_file_makers.hpp"
#include "ui/data/csv_loader.hpp"
#include "ui/data/table_file.hpp"

using namespace spectra;
using namespace spectra::test;

namespace
{

using Names  = std::vector<std::string>;
using Values = std::vector<double>;

std::span<const uint8_t> bytes(std::string_view text)
{
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

CsvData read(const std::string& name, const std::string& content, const CsvOptions& options = {})
{
    const TableFile file(name, content);
    return parse_csv(file.path(), nullptr, nullptr, options);
}

// For many damaged versions of a file: a new file for each is slow on Windows.
CsvData read_as(const TableFile& file, const std::string& content)
{
    file.write(content);
    return parse_csv(file.path());
}

Names labels(const CsvData& data)
{
    Names out;
    for (const CsvTable& t : data.tables)
        out.push_back(t.label);
    return out;
}

std::string from_hex(std::string_view hex)
{
    std::string out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2)
        out += static_cast<char>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16));
    return out;
}

// "# zlib of Python, level 9: a block with codes of its own."
const std::string PYTHON_ZLIB = from_hex(
    "78da2dd1cb8d20310804d07b45b101d4a1f9da44b5d25e26fdc50337baf50405fef8f1dfdf9f3f1f84767e4b81f3"
    "f86fa928ca0083247d8443837748c0923a26e1c5187390ce1a7371bbfb98823177d00775dad43df5d0c788e228cf"
    "2a835256394c18ab02a9bcab1215d46507d653965d9c8fb5ac204a1ba61fc27886a9a09239b5c29dbeca50c2bbca"
    "d1bf6559a0178c6589ce55cb0e2e75d545067355414f9f746ffae15eda3813441f7e9c295459531b6ed15739b2d3"
    "aceae307655942fa36cb3a40b29675827ea36505bfcc61fec1943ab5403acc285724cfa23e40efbcca7183be2a70"
    "8a7759e2f40b2c3be84d62d97d1fb5ac1eb361f1bd06392ce4b58ea9f5cdf455f6c22cf2975256c58b1fabf22d76"
    "979ddf9597dd778c5c56f80f1956b3e5");

std::string python_text()
{
    std::string out;
    for (int i = 0; i < 60; ++i)
        out += std::to_string(i * i % 97) + "," + std::to_string(i * 37 % 101) + ",row "
               + std::to_string(i) + "\n";
    return out;
}

}   // namespace

// ─── Unpacking ───────────────────────────────────────────────────────────────

TEST(Inflate, EveryKindOfBlock)
{
    using End              = InflateResult::End;
    const std::string text = python_text();
    std::string       out(text.size(), '\0');
    const auto room = [&] { return std::span(reinterpret_cast<uint8_t*>(out.data()), out.size()); };

    InflateResult r = zlib_inflate(bytes(PYTHON_ZLIB), room());
    EXPECT_EQ(r.end, End::Complete);
    EXPECT_EQ(r.read, PYTHON_ZLIB.size());
    EXPECT_EQ(out, text);

    // Fixed codes, with long matches: what stb writes.
    const std::string z = packed(text);
    out.assign(text.size(), '\0');
    EXPECT_EQ(zlib_inflate(bytes(z), room()).end, End::Complete);
    EXPECT_EQ(out, text);

    // Two blocks that are not compressed.
    const std::string plain = std::string("\x00\x03\x00\xFC\xFF", 5) + "abc"
                              + std::string("\x01\x02\x00\xFD\xFF", 5) + "de";
    out.assign(5, '\0');
    r = inflate(bytes(plain), room());
    EXPECT_EQ(r.end, End::Complete);
    EXPECT_EQ(r.read, plain.size());
    EXPECT_EQ(out, "abcde");
}

TEST(Inflate, NumbersThatDoNotCompressComeBack)
{
    std::mt19937_64     random(7);
    std::vector<double> values(40000);
    for (double& v : values)
        v = std::ldexp(static_cast<double>(random() % 1000003), -10);
    const std::string data = bytes_of(values);
    const std::string z    = packed(data);
    std::string       out(data.size(), '\0');
    const auto        r =
        zlib_inflate(bytes(z), std::span(reinterpret_cast<uint8_t*>(out.data()), out.size()));
    EXPECT_EQ(r.end, InflateResult::End::Complete);
    EXPECT_TRUE(out == data);
}

TEST(Inflate, TheFirstBytesAndACancel)
{
    using End              = InflateResult::End;
    const std::string text = python_text();
    std::string       out(100, '\0');
    const auto room = [&] { return std::span(reinterpret_cast<uint8_t*>(out.data()), out.size()); };
    InflateResult r = zlib_inflate(bytes(PYTHON_ZLIB), room());
    EXPECT_EQ(r.end, End::Full);
    EXPECT_EQ(r.written, 100u);
    EXPECT_EQ(out, text.substr(0, 100));

    out.assign(8 * 1024 * 1024, 'x');
    const std::string z = packed(out);
    r                   = zlib_inflate(bytes(z), room(), [](size_t) { return false; });
    // One block: a cancel comes between blocks, or at the end of a full one.
    EXPECT_TRUE(r.end == End::Stopped || r.end == End::Complete);

    std::string many;
    for (int i = 0; i < 40; ++i)
        many += std::string(1, i == 39 ? '\x01' : '\0') + "\xFF\xFF" + std::string(2, '\0')
                + std::string(65535, 'x');
    EXPECT_EQ(inflate(bytes(many), room()).end, End::Complete);
    r = inflate(bytes(many), room(), [](size_t) { return false; });
    EXPECT_EQ(r.end, End::Stopped);
    EXPECT_LT(r.written, 2u * 1024 * 1024);
}

// Blocks that no program writes.
TEST(Inflate, ABlockThatMakesNoSenseIsDamaged)
{
    using End = InflateResult::End;
    std::string out(16, '\0');
    const auto  end_of = [&](const std::string& in)
    {
        const auto room = std::span(reinterpret_cast<uint8_t*>(out.data()), out.size());
        return inflate(bytes(in), room).end;
    };
    EXPECT_EQ(end_of(std::string("\x01\x02\x00\xFD\xFF", 5) + "de"), End::Complete);
    EXPECT_EQ(end_of(std::string("\x01\x02\x00\xFE\xFF", 5) + "de"), End::Damaged)
        << "a length that does not match its check";
    EXPECT_EQ(end_of(std::string("\x03\x02\x00", 3)), End::Damaged)
        << "a copy of what is before the first byte";
    // It ends in a copy that is longer than the room.
    const std::string z = packed(std::string(259, 'a'));
    EXPECT_EQ(end_of(z.substr(2)), End::Full);

    // An empty block with codes of its own, one bit each: two, or one more than there are.
    const auto empty_block = [](unsigned literals)
    {
        std::string in;
        int         at  = 0;
        const auto  put = [&](unsigned value, int bits)
        {
            for (int i = 0; i < bits; ++i, ++at)
            {
                if (at % 8 == 0)
                    in += '\0';
                in.back() = static_cast<char>(in.back() | ((value >> i & 1u) << (at % 8)));
            }
        };
        put(1, 1);                // the last block
        put(2, 2);                // with its own codes
        put(literals - 257, 5);   // the symbols and
        put(0, 5);                // one distance
        put(14, 4);
        for (int i = 0; i < 18; ++i)
            put(i == 2 || i == 17 ? 1 : 0, 3);   // 0: a length of 1, 1: many zeros
        put(0, 1);                               // symbol 0
        put(1 | 127 << 1, 8);
        put(1 | 106 << 1, 8);
        for (unsigned i = 256; i < literals; ++i)
            put(0, 1);
        put(0, 1);   // the distance
        put(1, 1);   // symbol 256: the end
        return in;
    };
    EXPECT_EQ(end_of(empty_block(257)), End::Complete);
    EXPECT_EQ(end_of(empty_block(258)), End::Damaged);
}

// Every cut and every changed byte ends with an answer, and nothing is written
// or read outside.
TEST(Inflate, DamagedDataIsFound)
{
    using End              = InflateResult::End;
    const std::string text = python_text();
    std::string       out(text.size(), '\0');
    const auto room = [&] { return std::span(reinterpret_cast<uint8_t*>(out.data()), out.size()); };
    for (size_t n = 0; n < PYTHON_ZLIB.size(); ++n)
    {
        const std::string cut(PYTHON_ZLIB.data(), n);
        EXPECT_NE(zlib_inflate(bytes(cut), room()).end, End::Complete) << n;
    }
    size_t found = 0;
    for (size_t n = 0; n < PYTHON_ZLIB.size(); ++n)
        for (const int bit : {0, 3, 7})
        {
            std::string changed = PYTHON_ZLIB;
            changed[n]          = static_cast<char>(changed[n] ^ (1 << bit));
            const auto r        = zlib_inflate(bytes(changed), room());
            EXPECT_LE(r.written, out.size());
            found += r.end != End::Complete ? 1 : 0;
        }
    // All but one: a bit after the last block, which fills up its byte.
    EXPECT_EQ(found + 1, PYTHON_ZLIB.size() * 3);
}

TEST(Inflate, CrcIsThatOfZipFiles)
{
    EXPECT_EQ(crc32(bytes("123456789")), 0xCBF43926u);
    EXPECT_EQ(crc32(bytes(python_text())), 0xf6ad0ebdu);
    EXPECT_EQ(crc32({}), 0u);
}

// ─── What a file is ──────────────────────────────────────────────────────────

TEST(FileType, IsFoundByTheContent)
{
    const auto type = [](std::string_view head) { return look_at(head).type; };
    EXPECT_EQ(type(""), FileType::Empty);
    EXPECT_EQ(type("a,b\n1,2\n"), FileType::Text);
    EXPECT_EQ(type(std::string("ULog\x01\x12\x35\x01", 8)), FileType::Ulog);
    EXPECT_EQ(type("\x89MCAP0\r\n"), FileType::Mcap);
    EXPECT_EQ(type("{\n  \"version\": 3,\n  \"layout_only\": true}"), FileType::Spectra);
    EXPECT_EQ(type("{\"a\": 1}"), FileType::Text);
    EXPECT_EQ(type(std::string("SPWS\0\0\0\1", 8)), FileType::Spectra);
    EXPECT_EQ(type(npy("'<f8'", "(0,)", "")), FileType::Npy);
    EXPECT_EQ(type(zip({{"a", "b"}})), FileType::Zip);
    EXPECT_EQ(type(MatMaker().file("")), FileType::Mat);
    EXPECT_EQ(type(MatMaker(true).file("")), FileType::Mat);
    EXPECT_EQ(type(std::string("\xFF\xFE"
                               "a\0,\0",
                               6)),
              FileType::Text)
        << "UTF-16";
    EXPECT_EQ(type(std::string("ab\0\1", 4)), FileType::Other);

    // The letters alone can begin a table.
    EXPECT_EQ(type("SPWS,PAR1\n1,2\n"), FileType::Text);
    EXPECT_EQ(type("PAR1,b\n1,2\n"), FileType::Text);
    EXPECT_EQ(look_at(std::string("PAR1\x15\0", 6)).name, "a Parquet file");

    EXPECT_EQ(look_at("\x89PNG\r\n\x1a\n").name, "a PNG image");
    EXPECT_EQ(look_at("%PDF-1.7").name, "a PDF document");
    EXPECT_EQ(look_at("\n <!DOCTYPE HTML><html>").name, "a web page");
    EXPECT_NE(look_at("\x1F\x8B\x08").advice, "");
    EXPECT_NE(look_at("MATLAB 7.3 MAT-file, Platform: GLNXA64").name.find("7.3"),
              std::string::npos);
}

TEST(FileType, WhatIsNoTableSaysWhatItIs)
{
    const auto why = [](const char* name, const std::string& content)
    { return why_no_table(TableFile(name, content).path()); };
    EXPECT_EQ(why("run", "0 1\n1 2\n2 3\n"), "");
    EXPECT_EQ(why("run.dat", "# t v\n0 1\n1 2\n"), "");
    EXPECT_EQ(why("run", "t v state\n0 1 on\n"), "");
    EXPECT_EQ(why("a", ""), "It is empty.");
    EXPECT_EQ(why("a.dat", "\x89PNG\r\n\x1a\n"), "It is a PNG image.");
    EXPECT_EQ(why("a.gz", "\x1F\x8B\x08"), "It is a file compressed with gzip. Unpack it first.");
    EXPECT_NE(why("a.zip", zip({{"readme.txt", "hello"}})).find("ZIP archive"), std::string::npos);
    EXPECT_NE(why("a.docx", zip({{"word/document.xml", "<a/>"}})).find("Word"), std::string::npos);
    EXPECT_NE(why("a.ods", zip({{"content.xml", "<a/>"}})).find("OpenDocument"), std::string::npos);
    EXPECT_NE(why("a.bin", std::string("\1\2\0\3", 4)).find("binary"), std::string::npos);
    EXPECT_EQ(why("a.md", "# Title\n\nSome words, and 5 more in this line.\nAnother line.\n"),
              "It is text without a table of numbers.");
    // A text with a number here and there is no table.
    EXPECT_EQ(why("a.log",
                  "started the engine\nread 5 files in 3 s\nfound nothing\nstopped the engine\n"
                  "all is well\n"),
              "It is text without a table of numbers.");
    EXPECT_EQ(why_no_table("/no/such/file"), "It cannot be read.");
    // A log or a layout is no table, whatever its name.
    EXPECT_NE(why("a.csv", std::string("ULog\x01\x12\x35\x01", 8)).find("PX4 log"),
              std::string::npos);
}

// The message of the loader for a file with the name of a table.
TEST(FileType, TheLoaderSaysWhatTheFileIs)
{
    EXPECT_EQ(read("a.csv", "\x89PNG\r\n\x1a\n").error, "It is a PNG image.");
    EXPECT_EQ(read("a.mat", "MATLAB 7.3 MAT-file, Platform: GLNXA64").error,
              "It is a MATLAB file of version 7.3 (HDF5). Save it in MATLAB as version 7: "
              "save('file.mat', '-v7').");
    EXPECT_NE(read("a.csv", std::string("\1\2\0\3", 4)).error.find("binary"), std::string::npos);
}

// ─── NumPy ───────────────────────────────────────────────────────────────────

TEST(Npy, OneAndTwoDimensions)
{
    const CsvData line = read("a.npy", npy("'<f8'", "(3,)", bytes_of<double>({1.5, NAN, -2.0})));
    ASSERT_TRUE(line.error.empty()) << line.error;
    EXPECT_EQ(line.source, CsvSource::Arrays);
    EXPECT_EQ(line.headers, (Names{""}));
    EXPECT_EQ(line.header(0), "Column 1");
    ASSERT_EQ(line.num_rows, 3u);
    EXPECT_EQ(line.columns[0][0], 1.5);
    EXPECT_TRUE(std::isnan(line.columns[0][1]));
    EXPECT_EQ(line.preview[0][0], "1.5");
    EXPECT_EQ(line.preview[1][0], "");

    const Values  numbers = {0, 10, 20, 1, 11, 21, 2, 12, 22, 3, 13, 23};
    const CsvData c       = read("c.npy", npy("'<f8'", "(4, 3)", bytes_of(numbers)));
    ASSERT_EQ(c.num_cols, 3u) << c.error;
    EXPECT_EQ(c.headers, (Names{"Column 1", "Column 2", "Column 3"}));
    EXPECT_EQ(c.columns[1], (Values{10, 11, 12, 13}));
    EXPECT_TRUE(c.tables.empty()) << "a tall matrix is read in one way";

    // The same matrix column by column.
    const Values  by_column = {0, 1, 2, 3, 10, 11, 12, 13, 20, 21, 22, 23};
    const CsvData f         = read("f.npy", npy("'<f8'", "(4, 3)", bytes_of(by_column), true));
    EXPECT_EQ(f.columns, c.columns);
    EXPECT_NE(read("e.npy", npy("'<f8'", "(0,)", "")).error.find("The array (empty)"),
              std::string::npos);
    // One column of a matrix is a line.
    EXPECT_EQ(read("o.npy", npy("'<f8'", "(4, 1)", bytes_of<double>({1, 2, 3, 4}))).num_cols, 1u);
}

TEST(Npy, EveryTypeOfNumberInBothByteOrders)
{
    const auto column = [](const std::string& type, const std::string& data, int count)
    {
        const CsvData d =
            read("a.npy", npy("'" + type + "'", "(" + std::to_string(count) + ",)", data));
        EXPECT_EQ(d.error, "") << type;
        return d.columns.empty() ? Values{} : d.columns[0];
    };
    for (const bool big : {false, true})
    {
        const std::string o = big ? ">" : "<";
        EXPECT_EQ(column(o + "f8", bytes_of<double>({1e300, -0.1}, big), 2), (Values{1e300, -0.1}));
        EXPECT_EQ(column(o + "f4", bytes_of<float>({1.5f, -3e20f}, big), 2),
                  (Values{1.5, static_cast<double>(-3e20f)}));
        EXPECT_EQ(column(o + "i8", bytes_of<int64_t>({-5, 1LL << 52}, big), 2),
                  (Values{-5, 4503599627370496.0}));
        EXPECT_EQ(column(o + "u8", bytes_of<uint64_t>({1ULL << 63}, big), 1),
                  (Values{9223372036854775808.0}));
        EXPECT_EQ(column(o + "i4", bytes_of<int32_t>({-70000, 70000}, big), 2),
                  (Values{-70000, 70000}));
        EXPECT_EQ(column(o + "u4", bytes_of<uint32_t>({4000000000u}, big), 1), (Values{4e9}));
        EXPECT_EQ(column(o + "i2", bytes_of<int16_t>({-300, 300}, big), 2), (Values{-300, 300}));
        EXPECT_EQ(column(o + "u2", bytes_of<uint16_t>({65000}, big), 1), (Values{65000}));
        // 1.0, -2.0, the largest, the smallest, infinity.
        EXPECT_EQ(
            column(o + "f2", bytes_of<uint16_t>({0x3C00, 0xC000, 0x7BFF, 0x0001, 0x7C00}, big), 5),
            (Values{1.0,
                    -2.0,
                    65504.0,
                    std::ldexp(1.0, -24),
                    std::numeric_limits<double>::infinity()}));
    }
    EXPECT_EQ(column("|i1", bytes_of<int8_t>({-100, 100}), 2), (Values{-100, 100}));
    EXPECT_EQ(column("|u1", bytes_of<uint8_t>({200}), 1), (Values{200}));
    EXPECT_EQ(column("|b1", bytes_of<uint8_t>({0, 1}), 2), (Values{0, 1}));
    EXPECT_TRUE(std::isnan(column("<f2", bytes_of<uint16_t>({0x7E00}), 1)[0]));
}

TEST(Npy, DatesAndDurations)
{
    const int64_t nat = std::numeric_limits<int64_t>::min();
    const auto    one = [&](const std::string& type, const std::vector<int64_t>& values)
    {
        return read(
            "a.npy",
            npy("'" + type + "'", "(" + std::to_string(values.size()) + ",)", bytes_of(values)));
    };
    // 2024-03-10 09:30:15.250000001
    const CsvData ns = one("<M8[ns]", {1710063015250000001, nat});
    ASSERT_EQ(ns.error, "");
    EXPECT_TRUE(ns.is_datetime(0));
    EXPECT_NEAR(ns.columns[0][0], 1710063015.25, 1e-6);
    EXPECT_TRUE(std::isnan(ns.columns[0][1]));
    EXPECT_EQ(ns.preview[0][0], "2024-03-10 09:30:15.250");
    EXPECT_EQ(one("<M8[s]", {1710063015}).columns[0][0], 1710063015.0);
    EXPECT_EQ(one("<M8[D]", {1, -1}).columns[0], (Values{86400, -86400}));
    EXPECT_EQ(one("<M8[25s]", {2}).columns[0], (Values{50}));
    // Years and months are of different lengths.
    EXPECT_EQ(one("<M8[Y]", {54}).columns[0], (Values{1704067200}));                  // 2024
    EXPECT_EQ(one("<M8[M]", {650, -1}).columns[0], (Values{1709251200, -2678400}));   // March 2024

    const CsvData ms = one("<m8[ms]", {1500, nat});
    EXPECT_FALSE(ms.is_datetime(0));
    EXPECT_EQ(ms.columns[0][0], 1.5);
    EXPECT_NE(one("<M8", {1}).error, "") << "without a unit";
}

TEST(Npy, RecordsHaveTheNamesOfTheirFields)
{
    // t, pos of three, flag, a gap of three bytes, and a name.
    std::string data;
    for (int i = 0; i < 2; ++i)
        data += bytes_of<double>({i + 0.5}) + bytes_of<float>({1.f + i, 2.f + i, 3.f + i})
                + bytes_of<uint8_t>({1, 0, 0, 0}) + (i == 0 ? "ab" : "c") + std::string(i, '\0');
    const CsvData d = read("r.npy",
                           npy("[('t', '<f8'), ('pos', '<f4', (3,)), ('ok', '|b1'), ('', '|V3'), "
                               "('name', '|S2')]",
                               "(2,)",
                               data));
    ASSERT_EQ(d.error, "");
    EXPECT_EQ(d.headers, (Names{"t", "pos[:,0]", "pos[:,1]", "pos[:,2]", "ok", "name"}));
    EXPECT_EQ(d.columns[0], (Values{0.5, 1.5}));
    EXPECT_EQ(d.columns[3], (Values{3, 4}));
    EXPECT_EQ(d.columns[4], (Values{1, 1}));
    EXPECT_FALSE(d.plottable(5));
    EXPECT_EQ(d.preview[0][5], "ab");
    EXPECT_EQ(d.preview[1][5], "c");

    // Records in records, and a title.
    const CsvData nested =
        read("n.npy",
             npy("[('a', [('x', '<i2'), ('y', '<i2')]), (('Speed', 'v'), '<f4')]",
                 "(1,)",
                 bytes_of<int16_t>({3, 4}) + bytes_of<float>({5.f})));
    EXPECT_EQ(nested.headers, (Names{"a.x", "a.y", "v"})) << nested.error;
    EXPECT_EQ(nested.columns[2], (Values{5}));
}

TEST(Npy, ManyFieldsHaveALongHeader)
{
    std::string type;
    for (int i = 0; i < 400; ++i)
        type += "('field_" + std::to_string(i) + "', '|u1'), ";
    const std::string array = npy("[" + type + "]", "(2,)", std::string(800, '\2'));
    for (const CsvData& d : {read("a.npy", array), read("a.npz", zip({{"r.npy", array, true}}))})
    {
        ASSERT_EQ(d.num_cols, 400u) << d.error;
        EXPECT_EQ(d.columns[399], (Values{2, 2}));
    }
}

TEST(Npy, ComplexNumbersAreTwoColumns)
{
    const CsvData d = read("c.npy", npy("'<c16'", "(2,)", bytes_of<double>({1, 2, 3, 4})));
    ASSERT_EQ(d.num_cols, 2u) << d.error;
    EXPECT_EQ(d.headers, (Names{"real", "imag"}));
    EXPECT_EQ(d.columns[1], (Values{2, 4}));
}

// t and its curves saved as rows: numpy.save(f, [t, a, b]).
TEST(Npy, AWideMatrixIsTurned)
{
    Values values;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 200; ++c)
            values.push_back(r * 1000 + c);
    const std::string file = npy("'<f8'", "(3, 200)", bytes_of(values));
    const CsvData     d    = read("w.npy", file);
    ASSERT_EQ(d.error, "");
    EXPECT_EQ(d.headers, (Names{"Row 1", "Row 2", "Row 3"}));
    EXPECT_EQ(d.num_rows, 200u);
    EXPECT_EQ(d.columns[2][5], 2005);
    // The other way can be chosen, and what was read says so.
    EXPECT_EQ(labels(d), (Names{"200 rows, 3 columns", "3 rows, 200 columns"}));
    EXPECT_EQ(d.options.table, d.tables[0].name);
    const CsvData as_is = read("w.npy", file, {.table = d.tables[1].name});
    EXPECT_EQ(as_is.num_rows, 3u);
    EXPECT_EQ(as_is.num_cols, 200u);
    EXPECT_EQ(as_is.columns[5], (Values{5, 1005, 2005}));

    // Not so clear: as it is, and it can be turned.
    const CsvData small =
        read("s.npy", npy("'<f8'", "(2, 3)", bytes_of<double>({1, 2, 3, 4, 5, 6})));
    EXPECT_EQ(small.num_rows, 2u);
    ASSERT_EQ(small.tables.size(), 2u);
    EXPECT_EQ(read("s.npy",
                   npy("'<f8'", "(2, 3)", bytes_of<double>({1, 2, 3, 4, 5, 6})),
                   {.table = small.tables[1].name})
                  .columns[1],
              (Values{4, 5, 6}));
}

TEST(Npy, WhatCannotBePlottedIsNamed)
{
    EXPECT_EQ(read("a.npy", npy("'<f8'", "(2, 2, 2)", std::string(64, '\0'))).error,
              "There is no array of numbers in it to plot: The array (3 dimensions)");
    EXPECT_NE(
        read("a.npy", npy("'|O'", "(2,)", "xxxxxxxxxxxxxxxxxxxx")).error.find("Python objects"),
        std::string::npos);
    EXPECT_NE(read("a.npy", npy("'<f8'", "(0,)", "")).error, "");
    EXPECT_NE(read("a.npy", npy("'<U2'", "(1,)", std::string("a\0\0\0b\0\0\0", 8))).error, "")
        << "only text";
    // One value is a point.
    EXPECT_EQ(read("a.npy", npy("'<f8'", "()", bytes_of<double>({5}))).columns[0], (Values{5}));
}

TEST(Npy, DamagedFilesHaveAMessage)
{
    const std::string whole = npy("'<f8'", "(100,)", std::string(800, '\1'));
    for (const size_t n : {8u, 9u, 11u, 40u, 100u, 128u, 500u, 927u})
        EXPECT_NE(read("a.npy", whole.substr(0, n)).error, "") << n;
    EXPECT_EQ(read("a.npy", whole).error, "");
    for (const char* shape : {"(99999999999999999999,)",
                              "(4611686018427387904, 4)",
                              "(1000000000000,)",
                              "(-1,)",
                              "('a',)",
                              "5"})
        EXPECT_NE(read("a.npy", npy("'<f8'", shape, std::string(64, '\1'))).error, "") << shape;
    for (const char* type : {"'<f99'",
                             "'<i3'",
                             "''",
                             "'<'",
                             "[('a',)]",
                             "[('a', '<f8', (99999999999999,))]",
                             "5",
                             "[]",
                             "'<S0'",
                             "'|V8'"})
        EXPECT_NE(read("a.npy", npy(type, "(2,)", std::string(64, '\1'))).error, "") << type;
    EXPECT_NE(read("a.npy", npy(std::string(5000, '['), "(2,)", "")).error, "") << "too deep";
    // Any changed byte of the header gives a table or a message.
    const TableFile file("a.npy", whole);
    for (size_t i = 6; i < 80; ++i)
        for (const char c : {'\0', '9', '(', '\xFF'})
        {
            std::string changed = whole;
            changed[i]          = c;
            read_as(file, changed);
        }
}

TEST(Npz, ArraysOfOneLengthMakeATable)
{
    for (const bool deflated : {false, true})
    {
        const auto file = [&]
        {
            return zip(
                {{"speed.npy", npy("'<f8'", "(4,)", bytes_of<double>({1, 2, 3, 4})), deflated},
                 {"t.npy", npy("'<f4'", "(4,)", bytes_of<float>({0, .5f, 1, 1.5f})), deflated},
                 {"pos.npy",
                  npy("'<i2'", "(4, 2)", bytes_of<int16_t>({1, 2, 3, 4, 5, 6, 7, 8})),
                  deflated},
                 {"across.npy",
                  npy("'<i2'", "(2, 4)", bytes_of<int16_t>({1, 2, 3, 4, 5, 6, 7, 8})),
                  deflated},
                 {"fs.npy", npy("'<f8'", "()", bytes_of<double>({100})), deflated},
                 {"cube.npy", npy("'<f8'", "(2, 2, 2)", std::string(64, '\0')), deflated},
                 {"slow.npy", npy("'<f8'", "(2,)", bytes_of<double>({7, 8})), deflated}});
        };
        const CsvData d = read("a.npz", file());
        ASSERT_EQ(d.error, "");
        // Time first; a matrix is turned when that is how it fits.
        EXPECT_EQ(d.headers,
                  (Names{"t", "speed", "pos[:,0]", "pos[:,1]", "across[0]", "across[1]"}));
        EXPECT_EQ(d.columns[3], (Values{2, 4, 6, 8}));
        EXPECT_EQ(d.columns[5], (Values{5, 6, 7, 8}));
        EXPECT_EQ(d.left_out, "cube (3 dimensions), fs = 100");
        EXPECT_EQ(
            labels(d),
            (Names{"t, speed, pos and 1 more  (4 rows, 6 columns)", "slow  (2 rows, 1 column)"}));
        EXPECT_EQ(d.options.table, "t");

        const CsvData slow = read("a.npz", file(), {.table = "slow"});
        EXPECT_EQ(slow.columns, (std::vector<Values>{{7, 8}}));
        EXPECT_EQ(slow.options.table, "slow");
        // By any of its arrays, as another file may begin with a different one.
        EXPECT_EQ(read("a.npz", file(), {.table = "pos"}).num_rows, 4u);
        EXPECT_EQ(read("a.npz", file(), {.table = "gone"}).error,
                  "There is no table \"gone\" in it");
    }
}

TEST(Npz, DamagedArchivesHaveAMessage)
{
    const std::string array = npy("'<f8'", "(20,)", std::string(160, '\1'));
    const std::string whole = zip({{"a.npy", array, true}, {"b.npy", array, false}});
    const TableFile   file("a.npz", whole);
    ASSERT_EQ(parse_csv(file.path()).error, "");
    for (size_t n = 4; n < whole.size(); n += 7)
        EXPECT_NE(read_as(file, whole.substr(0, n)).error, "") << n;
    // Any changed byte gives a table or a message, never a crash.
    size_t with_message = 0;
    for (size_t i = 4; i < whole.size(); ++i)
    {
        std::string changed = whole;
        changed[i]          = static_cast<char>(~changed[i]);
        with_message += read_as(file, changed).error.empty() ? 0 : 1;
    }
    EXPECT_GT(with_message, whole.size() / 2) << "changed numbers are found by the checksum";
}

TEST(Npz, WhatIsNotReadIsNamed)
{
    const std::string two  = npy("'<f8'", "(2,)", bytes_of<double>({1, 2}));
    std::string       lock = zip({{"a.npy", two}});
    lock[lock.find("PK\x01\x02") + 8] |= 1;
    EXPECT_EQ(read("a.npz", lock).error, "It is protected with a password");

    const CsvData wide = read(
        "a.npz",
        zip({{"t.npy", two}, {"m.npy", npy("'|u1'", "(2, 20000)", std::string(40000, '\1'))}}));
    EXPECT_EQ(wide.headers, (Names{"t"})) << wide.error;
    EXPECT_EQ(wide.left_out, "m (20000 columns are too many)");
}

// A few KB that say they hold 3 GB.
TEST(Npz, AZipBombIsRefused)
{
    std::string big =
        zip({{"a.npy", npy("'<f8'", "(400000000,)", std::string(100000, '\0')), true}});
    // The size in the list of files, as one that holds as much as it says.
    const size_t      list = big.rfind("PK\x01\x02");
    const std::string size = little(3200000128u, 4);
    big.replace(list + 24, 4, size);
    const CsvData lies = read("a.npz", big);
    EXPECT_NE(lies.error.find("fill the memory"), std::string::npos) << lies.error;

    // One that holds more than it says is read no further.
    std::string  more = zip({{"a.npy", npy("'<f8'", "(2,)", std::string(1 << 20, '\0')), true}});
    const size_t at   = more.rfind("PK\x01\x02");
    const std::string less = little(144, 4);
    more.replace(at + 24, 4, less);
    EXPECT_EQ(read("a.npz", more).error, "a.npy in it is damaged");
}

TEST(Npz, TheHeadHasTheColumns)
{
    Values values(100000);
    for (size_t i = 0; i < values.size(); ++i)
        values[i] = static_cast<double>(i);
    const TableFile file("a.npz",
                         zip({{"t.npy", npy("'<f8'", "(100000,)", bytes_of(values)), true},
                              {"v.npy", npy("'<f8'", "(100000,)", bytes_of(values)), false}}));
    const CsvData   head = parse_csv_head(file.path());
    EXPECT_EQ(head.headers, (Names{"t", "v"})) << head.error;
    EXPECT_GT(head.num_rows, 10u);
    EXPECT_LT(head.num_rows, 10000u);
    EXPECT_EQ(head.columns[1][9], 9.0);
    EXPECT_GT(table_work_bytes(file.path()), 1600000u);
}

// ─── Excel ───────────────────────────────────────────────────────────────────

namespace
{

// Styles 0 to 5: a number, a date, date and time, a time, [h]:mm:ss, a price in
// red with a word that has the letters of a date.
const std::string FORMATS =
    "<numFmts count=\"3\"><numFmt numFmtId=\"164\" formatCode=\"yyyy\\-mm\\-dd\\ hh:mm:ss.000\"/>"
    "<numFmt numFmtId=\"165\" formatCode=\"[h]:mm:ss\"/>"
    "<numFmt numFmtId=\"166\" formatCode=\"[Red]0.00&quot; days&quot;;General\"/></numFmts>"
    "<cellStyleXfs><xf numFmtId=\"14\"/></cellStyleXfs>"
    "<cellXfs><xf numFmtId=\"0\"/><xf numFmtId=\"14\"/><xf numFmtId=\"164\"/>"
    "<xf numFmtId=\"20\"/><xf numFmtId=\"165\"/><xf numFmtId=\"166\"/></cellXfs>";

std::string cell(const std::string& at,
                 const std::string& value,
                 const std::string& attributes = "")
{
    return "<c r=\"" + at + "\"" + (attributes.empty() ? "" : " ") + attributes + "><v>" + value
           + "</v></c>";
}

std::string row(int number, const std::string& cells)
{
    return "<row r=\"" + std::to_string(number) + "\">" + cells + "</row>";
}

}   // namespace

TEST(Xlsx, NumbersTextsAndNames)
{
    const std::string texts = "<si><t>time</t></si>"
                              "<si><r><t>Temp </t></r><r><rPr><b/></rPr><t "
                              "xml:space=\"preserve\">&#176;C &amp; \"x\"</t></r>"
                              "<rPh sb=\"0\" eb=\"1\"><t>phonetic</t></rPh></si>"
                              "<si><t>two\nlines</t></si><si><t/></si>";
    const std::string rows =
        row(1,
            cell("A1", "0", "t=\"s\"") + cell("B1", "1", "t=\"s\"") + cell("C1", "2", "t=\"s\"")
                + "<c r=\"D1\" t=\"inlineStr\"><is><t>ok</t></is></c>")
        // A formula by its value, an error, a truth value.
        + row(2,
              cell("A2", "0.5") + "<c r=\"B2\"><f>A2*2</f><v>1.5E-3</v></c>"
                  + cell("C2", "#DIV/0!", "t=\"e\"") + cell("D2", "1", "t=\"b\""))
        // Cells and rows that are not there.
        + row(4,
              cell("A4", "1.5") + "<c r=\"B4\" s=\"1\"/>" + cell("C4", "7", "t=\"str\"")
                  + cell("D4", "0", "t=\"b\""))
        // No places written: the next row, the next cells.
        + "<row><c><v>2.5</v></c><c><v>-4</v></c></row>";
    const CsvData d = read("a.xlsx", xlsx({{"Data", rows}}, texts, FORMATS));
    ASSERT_EQ(d.error, "");
    EXPECT_EQ(d.source, CsvSource::Sheet);
    EXPECT_EQ(d.headers,
              (Names{"time",
                     "Temp \xC2\xB0"
                     "C & \"x\"",
                     "two lines",
                     "ok"}));
    ASSERT_EQ(d.num_rows, 3u);
    EXPECT_EQ(d.columns[0], (Values{0.5, 1.5, 2.5}));
    EXPECT_EQ(d.columns[1][0], 1.5e-3);
    EXPECT_TRUE(std::isnan(d.columns[1][1])) << "an empty cell is a gap, not 0";
    EXPECT_EQ(d.columns[1][2], -4.0);
    EXPECT_TRUE(std::isnan(d.columns[2][0])) << "an error is a gap";
    EXPECT_EQ(d.columns[2][1], 7.0);
    EXPECT_EQ(d.columns[3][0], 1.0);
    EXPECT_EQ(d.columns[3][1], 0.0);
    EXPECT_EQ(d.header_line, 1u);
    EXPECT_TRUE(d.tables.empty()) << "one sheet";
    EXPECT_EQ(d.options, CsvOptions{}) << "a layout needs no options for it";
    EXPECT_EQ(csv_problems(d), "");
}

TEST(Xlsx, DatesByTheFormatOfTheCell)
{
    const auto rows = [](const std::string& serial, int style)
    {
        return row(1,
                   "<c r=\"A1\" t=\"inlineStr\"><is><t>when</t></is></c>"
                   "<c r=\"B1\" t=\"inlineStr\"><is><t>v</t></is></c>")
               + row(2, cell("A2", serial, "s=\"" + std::to_string(style) + "\"") + cell("B2", "1"))
               + row(3,
                     cell("A3", serial, "s=\"" + std::to_string(style) + "\"") + cell("B3", "2"));
    };
    const auto when = [&](const std::string& serial, int style, const std::string& settings = "")
    {
        const CsvData d = read("a.xlsx", xlsx({{"S", rows(serial, style)}}, "", FORMATS, settings));
        EXPECT_EQ(d.error, "") << serial;
        EXPECT_EQ(d.is_datetime(0), style != 0 && style != 5) << serial << " " << style;
        return d.columns.empty() ? NAN : d.columns[0][0];
    };
    constexpr double DAY = 86400.0;
    // 2024-03-10 is day 45361.
    EXPECT_EQ(when("45361", 1), 1710028800.0);
    EXPECT_NEAR(when("45361.396009837961", 2), 1710028800.0 + 34215.25, 1e-4);
    EXPECT_EQ(when("45361", 0), 45361.0) << "the same number without a date format";
    EXPECT_EQ(when("45361", 5), 45361.0) << "a word in the format is not a date";
    // The days of 1904, which old Macs counted from.
    EXPECT_EQ(when("43899", 1, "<workbookPr date1904=\"1\"/>"), 1710028800.0);
    // Before the leap day of 1900 that never was.
    EXPECT_EQ(when("1", 1), -25567.0 * DAY);
    EXPECT_EQ(when("61", 1), -25508.0 * DAY);
    // A time of the day, and hours past a day.
    EXPECT_EQ(when("0.25", 3), 6 * 3600.0);
    EXPECT_EQ(when("1.25", 4), 30 * 3600.0);
    // Rounded to the digits that there are: no 09:29:59.999999.
    EXPECT_EQ(when("45361.395833333336", 2), 1710028800.0 + 9.5 * 3600.0);
}

TEST(Xlsx, ATableAnywhereOnTheSheet)
{
    const std::string rows =
        row(3, "<c r=\"B3\" t=\"inlineStr\"><is><t>Report of Monday</t></is></c>")
        + row(5,
              "<c r=\"C5\" t=\"inlineStr\"><is><t>t</t></is></c>"
              "<c r=\"F5\" t=\"inlineStr\"><is><t>v</t></is></c>")
        + row(6, cell("C6", "1") + cell("F6", "10")) + row(7, cell("C7", "2") + cell("F7", "20"));
    const CsvData d = read("a.xlsx", xlsx({{"S", rows}}));
    ASSERT_EQ(d.error, "");
    // B has only the title: nothing to plot, and D and E are empty.
    EXPECT_EQ(d.headers, (Names{"Column B", "t", "v"}));
    EXPECT_FALSE(d.plottable(0));
    EXPECT_EQ(d.columns[1], (Values{1, 2}));
    EXPECT_EQ(d.columns[2], (Values{10, 20}));
    EXPECT_EQ(d.header_line, 5u) << "the row of Excel";

    // Without names the letters of Excel.
    const CsvData bare =
        read("a.xlsx",
             xlsx({{"S", row(2, cell("C2", "1") + cell("AB2", "10")) + row(3, cell("C3", "2"))}}));
    EXPECT_EQ(bare.headers, (Names{"Column C", "Column AB"}));
}

TEST(Xlsx, SheetsAreTables)
{
    const auto text  = row(1, "<c r=\"A1\" t=\"inlineStr\"><is><t>only words</t></is></c>");
    const auto table = [](const char* v)
    { return row(1, cell("A1", "1") + cell("B1", v)) + row(2, cell("A2", "2") + cell("B2", v)); };
    const std::string file = xlsx({{"Secret", table("9"), "state=\"hidden\""},
                                   {"Notes", text},
                                   {"Run 1", table("10")},
                                   {"Run &amp; 2", table("20")}});
    const CsvData     d    = read("a.xlsx", file);
    ASSERT_EQ(d.error, "");
    EXPECT_EQ(d.options.table, "Run 1") << "the first with numbers that is shown";
    EXPECT_EQ(d.columns[1][0], 10.0);
    EXPECT_EQ(labels(d), (Names{"Notes", "Run 1", "Run & 2", "Secret (hidden)"}));
    EXPECT_EQ(read("a.xlsx", file, {.table = "Run & 2"}).columns[1][0], 20.0);
    EXPECT_EQ(read("a.xlsx", file, {.table = "Secret"}).columns[1][0], 9.0);
    const CsvData words = read("a.xlsx", file, {.table = "Notes"});
    EXPECT_NE(words.error, "");
    EXPECT_EQ(words.options.table, "Notes");
    // Another file with only one: that one, and no name for a layout to keep.
    const CsvData other = read("b.xlsx", xlsx({{"Data", table("5")}}), {.table = "Run 1"});
    EXPECT_EQ(other.columns[1][0], 5.0) << other.error;
    EXPECT_EQ(other.options, CsvOptions{});
    EXPECT_EQ(read("a.xlsx", file, {.table = "Run 3"}).error, "There is no sheet \"Run 3\" in it");
}

TEST(Xlsx, TheHeaderRowCanBeChosen)
{
    const std::string rows = row(1, cell("A1", "2023") + cell("B1", "2024"))
                             + row(2, cell("A2", "1") + cell("B2", "2"))
                             + row(3, cell("A3", "3") + cell("B3", "4"));
    const std::string file = xlsx({{"S", rows}});
    EXPECT_EQ(read("a.xlsx", file).num_rows, 3u);
    const CsvData d = read("a.xlsx", file, {.header_line = 1});
    EXPECT_EQ(d.headers, (Names{"2023", "2024"}));
    EXPECT_EQ(d.num_rows, 2u);
    EXPECT_EQ(d.options.header_line, 1);
    EXPECT_EQ(d.first_lines[0].second, "2023  2024");
}

TEST(Xlsx, DamagedFilesHaveAMessage)
{
    const std::string rows  = row(1, cell("A1", "1") + cell("B1", "2")) + row(2, cell("A2", "3"));
    const std::string whole = xlsx({{"S", rows}}, "<si><t>a</t></si>", FORMATS);
    const TableFile   file("a.xlsx", whole);
    ASSERT_EQ(parse_csv(file.path()).error, "");
    for (size_t n = 4; n < whole.size(); n += 11)
        EXPECT_NE(read_as(file, whole.substr(0, n)).error, "") << n;
    for (size_t i = 4; i < whole.size(); ++i)
    {
        std::string changed = whole;
        changed[i]          = static_cast<char>(~changed[i]);
        read_as(file, changed);
    }
    // Whole archives with a sheet that makes no sense.
    const auto error = [](const std::string& of_rows)
    { return read("a.xlsx", xlsx({{"S", of_rows}})).error; };
    EXPECT_NE(error(row(5, cell("A5", "1")) + row(2, cell("A2", "1"))), "");
    EXPECT_NE(error(row(99999999, cell("A1", "1"))), "");
    EXPECT_NE(error(row(1, cell("ZZZZZ1", "1"))), "");
    EXPECT_NE(error("<row r=\"1\"><c r=\"A1\"><v>1"), "");
    EXPECT_NE(error("<row r=\"1\"><c r='A1"), "");
    EXPECT_NE(error("<!-- "), "");
    EXPECT_NE(error("<![CDATA["), "");
    EXPECT_NE(error(""), "");
    // Every row as wide as Excel allows, with one cell: 16 GB of nothing.
    std::string wide;
    for (int r = 1; r <= 40000; ++r)
        wide += "<row><c r=\"XFD" + std::to_string(r) + "\"><v>1</v></c></row>";
    wide = "<row><c r=\"A1\"><v>1</v></c></row>" + wide;
    EXPECT_NE(error(wide), "");
}

// ─── MATLAB ──────────────────────────────────────────────────────────────────

TEST(Mat, ArraysByTheirNames)
{
    for (const bool big : {false, true})
    {
        const MatMaker    m(big);
        const std::string t = m.array("t", {1, 4}, 9, bytes_of<double>({0, .5, 1, 1.5}, big));
        // MATLAB stores 1, 2, 3 of a double array as bytes.
        const std::string speed = m.array("speed", {4, 1}, 2, bytes_of<uint8_t>({1, 2, 3, 200}));
        // Column by column.
        const std::string pos =
            m.array("pos", {4, 2}, 7, bytes_of<float>({1, 2, 3, 4, 5, 6, 7, 8}, big), 7);
        const std::string fs   = m.array("fs", {1, 1}, 3, bytes_of<int16_t>({-100}, big));
        const std::string text = m.array("note", {1, 2}, 4, bytes_of<uint16_t>({72, 105}, big), 4);
        const std::string cube = m.array("cube", {2, 2, 2}, 9, std::string(64, '\0'));
        const std::string slow = m.array("slow", {1, 2}, 9, bytes_of<double>({7, 8}, big));
        for (const bool compressed : {false, true})
        {
            const auto put = [&](const std::string& v) { return compressed ? m.compressed(v) : v; };
            const CsvData d = read("a.mat",
                                   m.file(put(speed) + put(t) + put(pos) + put(fs) + put(text)
                                          + put(cube) + put(slow)));
            ASSERT_EQ(d.error, "") << big << compressed;
            EXPECT_EQ(d.source, CsvSource::Arrays);
            EXPECT_EQ(d.headers, (Names{"t", "speed", "pos(:,1)", "pos(:,2)"}));
            EXPECT_EQ(d.columns[0], (Values{0, .5, 1, 1.5}));
            EXPECT_EQ(d.columns[1], (Values{1, 2, 3, 200}));
            EXPECT_EQ(d.columns[3], (Values{5, 6, 7, 8}));
            EXPECT_EQ(d.left_out, "note (text), cube (3 dimensions), fs = -100");
            EXPECT_EQ(d.tables.size(), 2u);
        }
    }
}

TEST(Mat, AStructByItsFields)
{
    const MatMaker    m;
    const std::string log = m.structure(
        "log",
        {"t", "gyro", "info", "none"},
        {m.array("", {3, 1}, 9, bytes_of<double>({1, 2, 3})),
         // Complex numbers have two parts.
         m.element(14,
                   m.head(0x800 | 6, {3, 1}, "") + m.element(9, bytes_of<double>({4, 5, 6}))
                       + m.element(2, bytes_of<uint8_t>({7, 8, 9}))),
         m.structure("", {"a"}, {m.array("", {1, 1}, 9, bytes_of<double>({1}))}),
         m.element(14, "")});
    // So long that its fields are not in the first bytes.
    const std::string big = m.structure("big",
                                        {"a", "b"},
                                        {m.array("", {1000, 1}, 9, std::string(8000, '\0')),
                                         m.array("", {1000, 1}, 9, std::string(8000, '\0'))});
    for (const bool compressed : {false, true})
    {
        const auto    put = [&](const std::string& v) { return compressed ? m.compressed(v) : v; };
        const CsvData d   = read("a.mat", m.file(put(log)));
        ASSERT_EQ(d.error, "");
        EXPECT_EQ(d.headers, (Names{"log.t", "log.gyro.real", "log.gyro.imag"}));
        EXPECT_EQ(d.columns[0], (Values{1, 2, 3}));
        EXPECT_EQ(d.columns[1], (Values{4, 5, 6}));
        EXPECT_EQ(d.columns[2], (Values{7, 8, 9}));
        EXPECT_EQ(d.left_out, "log.none (empty), log.info.a = 1");

        const CsvData two = read("a.mat", m.file(put(log) + put(big)));
        EXPECT_EQ(two.headers, (Names{"big.a", "big.b"})) << two.error;
        EXPECT_EQ(two.num_rows, 1000u);
        EXPECT_EQ(two.tables.size(), 2u);
    }
}

TEST(Mat, StructsInStructs)
{
    const MatMaker    m;
    const std::string line  = m.array("", {3, 1}, 9, bytes_of<double>({1, 2, 3}));
    std::string       value = m.structure("", {"t", "gyro"}, {line, line});
    const CsvData     d = read("a.mat", m.file(m.structure("run", {"imu", "t"}, {value, line})));
    EXPECT_EQ(d.headers, (Names{"run.imu.t", "run.t", "run.imu.gyro"})) << d.error;

    for (int i = 0; i < 1000; ++i)
        value = m.structure("", {"a"}, {value});
    EXPECT_NE(read("a.mat", m.file(m.structure("run", {"a"}, {value}))).error.find("in too many"),
              std::string::npos);
}

TEST(Mat, WhatCannotBePlottedIsNamed)
{
    const MatMaker m;
    const auto     error = [&](const std::string& variables)
    { return read("a.mat", m.file(variables)).error; };
    EXPECT_NE(error("").find("no array"), std::string::npos);
    EXPECT_NE(error(m.array("c", {2, 2}, 9, "", 1)).find("c (a cell array)"), std::string::npos);
    EXPECT_NE(error(m.array("s", {2, 2}, 9, "", 5)).find("s (a sparse matrix)"), std::string::npos);
    // A table or datetime has its name where others have their size.
    EXPECT_NE(error(m.element(14,
                              m.element(6, m.number(17) + m.number(0)) + m.element(1, "when")
                                  + m.element(1, "MCOS")))
                  .find("when (a table, date or other object"),
              std::string::npos);
    // Version 4 has no header of its own.
    const std::string four = little(0, 4) + little(3, 4) + little(1, 4) + little(0, 4)
                             + little(2, 4) + std::string("x\0", 2) + bytes_of<double>({1, 2, 3});
    EXPECT_NE(read("a.mat", four).error.find("version 4"), std::string::npos);
}

TEST(Mat, DamagedFilesHaveAMessage)
{
    const MatMaker    m;
    const std::string a = m.array("alpha", {20, 1}, 9, std::string(160, '\1'));
    const std::string s =
        m.structure("s", {"b"}, {m.array("", {20, 1}, 9, std::string(160, '\1'))});
    const std::string whole = m.file(a + m.compressed(a) + m.compressed(s) + s);
    const TableFile   file("a.mat", whole);
    ASSERT_EQ(parse_csv(file.path()).error, "");
    for (size_t n = 128; n < whole.size(); n += 5)
        read_as(file, whole.substr(0, n));
    EXPECT_NE(read_as(file, whole.substr(0, 136 + 100)).error, "");
    EXPECT_NE(read_as(file, whole.substr(0, whole.size() - 1)).error, "");
    for (size_t i = 128; i < whole.size(); ++i)
        for (const char c : {'\0', '\x7F', '\xFF'})
        {
            std::string changed = whole;
            changed[i]          = c;
            read_as(file, changed);
        }
    // Three numbers where there should be four: the next are those of another array.
    const std::string three = m.array("", {4, 1}, 9, bytes_of<double>({1, 2, 3}));
    const std::string four  = m.array("", {4, 1}, 9, bytes_of<double>({4, 5, 6, 7}));
    EXPECT_NE(read("a.mat", m.file(m.structure("s", {"a", "b"}, {three, four}))).error, "");
    EXPECT_EQ(read("a.mat", m.file(m.structure("s", {"a", "b"}, {four, four}))).error, "");
    // 4 GB in a few bytes.
    std::string bomb = m.array("a", {30000, 1}, 9, std::string(240000, '\0'));
    bomb.replace(4, 4, little(4000000000u, 4));
    const std::string dims = bytes_of<int32_t>({30000, 1});
    bomb.replace(bomb.find(dims), 8, bytes_of<int32_t>({499999990, 1}));
    bomb.replace(bomb.find(little(240000, 4)), 4, little(3999999920u, 4));
    EXPECT_NE(read("a.mat", m.file(m.compressed(bomb))).error.find("too large"), std::string::npos);
}

// ─── All of them ─────────────────────────────────────────────────────────────

TEST(TableFile, ACancelStopsEveryReader)
{
    const std::string       two = npy("'<f8'", "(2,)", bytes_of<double>({1, 2}));
    const MatMaker          m;
    const std::atomic<bool> cancel = true;
    for (const auto& [name, content] :
         {std::pair<std::string, std::string>{"a.npy", two},
          {"a.npz", zip({{"a.npy", two}})},
          {"a.xlsx", xlsx({{"S", row(1, cell("A1", "1"))}})},
          {"a.mat", m.file(m.array("a", {2, 1}, 9, bytes_of<double>({1, 2})))}})
    {
        const TableFile file(name, content);
        EXPECT_EQ(parse_csv(file.path()).error, "") << name;
        EXPECT_EQ(parse_csv(file.path(), nullptr, &cancel).error, "Cancelled") << name;
    }
}
