// Which functions of Spectra's libraries the Windows programs export to native
// plugins (cmake/native_plugin).  The library is made here byte by byte, so the
// test runs everywhere.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "../../cmake/native_plugin/coff_functions.hpp"

namespace
{

struct Symbol
{
    std::string name;
    uint32_t    section = 1;      // 0: defined elsewhere
    uint32_t    type    = 0x20;   // a function
    uint32_t    storage = 2;      // external
    uint32_t    extra   = 0;      // auxiliary records that follow
};

std::string le(uint32_t value, size_t bytes)
{
    std::string out;
    for (size_t i = 0; i < bytes; ++i)
        out += static_cast<char>(value >> (8 * i));
    return out;
}

std::string object(const std::vector<Symbol>& symbols, bool big)
{
    std::string table;
    std::string names;
    uint32_t    count = 0;
    for (const Symbol& s : symbols)
    {
        std::string record;
        if (s.name.size() <= 8)
            record = s.name + std::string(8 - s.name.size(), '\0');
        else
        {
            record = le(0, 4) + le(static_cast<uint32_t>(4 + names.size()), 4);
            names += s.name + '\0';
        }
        record += le(0, 4) + le(s.section, big ? 4 : 2) + le(s.type, 2) + le(s.storage, 1)
                  + le(s.extra, 1);
        table += record + std::string(s.extra * record.size(), '\x7f');
        count += 1 + s.extra;
    }
    const std::string header =
        big ? le(0, 2) + le(0xffff, 2) + le(2, 2) + std::string(42, '\0') + le(56, 4) + le(count, 4)
            : le(0x8664, 2) + le(1, 2) + le(0, 4) + le(20, 4) + le(count, 4) + le(0, 4);
    return header + table + le(static_cast<uint32_t>(4 + names.size()), 4) + names;
}

std::string member(const std::string& name, const std::string& data)
{
    std::string size = std::to_string(data.size());
    size.resize(10, ' ');
    std::string header = name;
    header.resize(48, ' ');
    return header + size + "`\n" + data + (data.size() % 2 ? "\n" : "");
}

const std::vector<Symbol> kSymbols = {
    {"?run@App@spectra@@QEAAHXZ"},
    {"?elsewhere@spectra@@YAXXZ", 0},
    {"?count@App@spectra@@2HA", 1, 0},        // data
    {"?hidden@spectra@@YAXXZ", 1, 0x20, 3},   // static
    {".text", 1, 0, 3, 1},
    {"short"},
};

}   // namespace

TEST(CoffFunctions, FindsTheExternalFunctionsOfEveryObject)
{
    const std::string library = "!<arch>\n" + member("/", "index") + member("//", "a long name")
                                + member("/0", object(kSymbols, false))
                                + member("b.obj/", object({{"in_a_big_object"}}, true));
    std::set<std::string> found;
    coff::add_archive_functions(library, found);
    EXPECT_EQ(found,
              (std::set<std::string>{"?run@App@spectra@@QEAAHXZ", "in_a_big_object", "short"}));
}

TEST(CoffFunctions, SkipsWhatIsNoObject)
{
    // An entry of an import library.
    const std::string     entry = le(0, 2) + le(0xffff, 2) + le(0, 2) + std::string(60, 'x');
    std::set<std::string> found;
    coff::add_archive_functions("!<arch>\n" + member("dll/", entry), found);
    EXPECT_TRUE(found.empty());
}

TEST(CoffFunctions, SaysWhenTheFileIsDamaged)
{
    std::set<std::string> found;
    EXPECT_THROW(coff::add_archive_functions("not a library", found), std::runtime_error);
    const std::string whole = "!<arch>\n" + member("a/", object(kSymbols, false));
    EXPECT_THROW(coff::add_archive_functions(whole.substr(0, whole.size() - 40), found),
                 std::runtime_error);
}

TEST(CoffFunctions, PluginsGetSpectraAndImGui)
{
    using coff::is_for_plugins;
    EXPECT_TRUE(is_for_plugins("?run@App@spectra@@QEAAHXZ", "spectra::App::run"));
    EXPECT_TRUE(is_for_plugins("?Text@ImGui@@YAXPEBDZZ", "ImGui::Text"));
    EXPECT_TRUE(is_for_plugins("?AddLine@ImDrawList@@QEAAXXZ", "ImDrawList::AddLine"));
    EXPECT_TRUE(is_for_plugins("spectra_host_build_id", ""));
    EXPECT_FALSE(is_for_plugins("stbi_load", ""));
    EXPECT_FALSE(is_for_plugins("?Import@@YAXXZ", "Import"));
    EXPECT_FALSE(is_for_plugins("?now@system_clock@std@@SAXXZ", "std::system_clock::now"));
    EXPECT_FALSE(is_for_plugins("??_GApp@spectra@@UEAAPEAXI@Z", "spectra::App::`scalar...'"));
    EXPECT_FALSE(is_for_plugins("?f@?A0x1@spectra@@YAXXZ", "spectra::`anonymous namespace'::f"));
}
