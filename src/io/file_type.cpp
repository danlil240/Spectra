#include "io/file_type.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>

namespace spectra
{

namespace
{

using namespace std::string_view_literals;

struct Signature
{
    std::string_view bytes;
    FileType         type;
    std::string_view name;
    std::string_view advice{};
};

constexpr std::string_view UNPACK = "Unpack it first";

constexpr Signature SIGNATURES[] = {
    {"ULog\x01\x12\x35"sv, FileType::Ulog, "a PX4 log (ULog)"},
    {"\x89MCAP0\r\n"sv, FileType::Mcap, "an MCAP recording"},
    {"SPWS"sv, FileType::Spectra, "a Spectra workspace"},
    {"FCPS"sv, FileType::Spectra, "a Spectra figure"},
    {"\x93NUMPY"sv, FileType::Npy, "a NumPy array"},
    {"PK\x03\x04"sv, FileType::Zip, "a ZIP archive", UNPACK},
    {"PK\x05\x06"sv, FileType::Zip, "an empty ZIP archive"},
    {"MATLAB 7.3 MAT-file"sv,
     FileType::Other,
     "a MATLAB file of version 7.3 (HDF5)",
     "Save it in MATLAB as version 7: save('file.mat', '-v7')"},
    {"\x89HDF\r\n\x1a\n"sv,
     FileType::Other,
     "an HDF5 file",
     "Save its arrays as CSV or, in Python, with numpy.savez"},
    {"PAR1"sv, FileType::Other, "a Parquet file", "Save it as CSV or, in Python, with numpy.savez"},
    {"ARROW1"sv,
     FileType::Other,
     "an Arrow file",
     "Save it as CSV or, in Python, with numpy.savez"},
    {"\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1"sv,
     FileType::Other,
     "an Excel workbook of the old kind (.xls), or one with a password",
     "Save it as .xlsx without a password"},
    {"CDF\x01"sv, FileType::Other, "a NetCDF file", "Save its variables as CSV"},
    {"CDF\x02"sv, FileType::Other, "a NetCDF file", "Save its variables as CSV"},
    {"TDSm"sv, FileType::Other, "a LabVIEW file (TDMS)", "Save it as CSV"},
    {"MDF     "sv, FileType::Other, "a measurement file (MDF)", "Save it as CSV"},
    {"#ROSBAG V"sv,
     FileType::Other,
     "a ROS 1 bag",
     "Convert it to MCAP: mcap convert file.bag file.mcap"},
    {"SQLite format 3\0"sv, FileType::Other, "an SQLite database", "Save its table as CSV"},
    {"\x1F\x8B"sv, FileType::Other, "a file compressed with gzip", UNPACK},
    {"BZh"sv, FileType::Other, "a file compressed with bzip2", UNPACK},
    {"\xFD"
     "7zXZ\0"sv,
     FileType::Other,
     "a file compressed with xz",
     UNPACK},
    {"\x28\xB5\x2F\xFD"sv, FileType::Other, "a file compressed with zstd", UNPACK},
    {"7z\xBC\xAF\x27\x1C"sv, FileType::Other, "a 7-Zip archive", UNPACK},
    {"Rar!\x1A\x07"sv, FileType::Other, "a RAR archive", UNPACK},
    {"\x89PNG\r\n\x1a\n"sv, FileType::Other, "a PNG image"},
    {"\xFF\xD8\xFF"sv, FileType::Other, "a JPEG image"},
    {"GIF8"sv, FileType::Other, "a GIF image"},
    {"%PDF-"sv, FileType::Other, "a PDF document"},
    {"RIFF"sv, FileType::Other, "a sound, video or WebP file"},
    {"\x7F"
     "ELF"sv,
     FileType::Other,
     "a program"},
};

// "PAR1" can also be the first column of a table: a text is no such file.
bool is_only_a_word(std::string_view signature)
{
    return signature.size() <= 6
           && std::ranges::all_of(signature, [](unsigned char c) { return std::isalnum(c) != 0; });
}

bool starts_with_word(std::string_view text, std::string_view lower_case)
{
    return text.size() >= lower_case.size()
           && std::ranges::equal(text.substr(0, lower_case.size()),
                                 lower_case,
                                 [](unsigned char a, char b) { return std::tolower(a) == b; });
}

// The end of the 128 bytes that a MAT file starts with: version 1.0 and the byte
// order.  The text before them is free.
bool is_mat(std::string_view head)
{
    return head.size() >= 128
           && (head.substr(124, 4) == "\x00\x01IM"sv || head.substr(124, 4) == "\x01\x00MI"sv);
}

// Version 4 has no text at its beginning, only five numbers: how they are stored
// (as this PC does: 0 to 52), rows, columns, complex or not, and how long the name
// after them is.
bool is_mat4(std::string_view head)
{
    const auto number = [&](size_t i)
    {
        uint32_t value = 0;
        for (size_t b = 0; b < 4; ++b)
            value |= static_cast<uint32_t>(static_cast<unsigned char>(head[4 * i + b])) << (8 * b);
        return value;
    };
    if (head.size() < 20 || number(0) > 52 || number(3) > 1)
        return false;
    const size_t name = number(4);   // with the NUL at its end
    if (name < 2 || name > 64 || head.size() < 20 + name)
        return false;
    const std::string_view text = head.substr(20, name - 1);
    return head[20 + name - 1] == '\0' && std::isalpha(static_cast<unsigned char>(text[0])) != 0
           && std::ranges::all_of(text,
                                  [](unsigned char c) { return std::isalnum(c) != 0 || c == '_'; });
}

}   // namespace

FileLook look_at(std::string_view head)
{
    if (head.empty())
        return {FileType::Empty, "an empty file"};
    const bool binary = head.find('\0') != std::string_view::npos;
    for (const Signature& s : SIGNATURES)
        if (head.starts_with(s.bytes) && (binary || !is_only_a_word(s.bytes)))
            return {s.type, s.name, s.advice};
    if (is_mat(head))
        return {FileType::Mat, "a MATLAB file"};
    if (is_mat4(head))
        return {FileType::Other,
                "a MATLAB file of version 4",
                "Save it as version 7: save('file.mat', '-v7')"};

    // UTF-16 has NUL bytes, other text has none.
    const bool utf16 = head.starts_with("\xFF\xFE") || head.starts_with("\xFE\xFF");
    if (!utf16 && binary)
        return {FileType::Other};
    const std::string_view text =
        head.substr(std::min(head.find_first_not_of(" \t\r\n"), head.size()));
    // A layout says so right after its version.
    if (text.starts_with('{') && head.find("\"layout_only\"") != std::string_view::npos)
        return {FileType::Spectra, "a Spectra layout"};
    if (starts_with_word(text, "<!doctype html") || starts_with_word(text, "<html"))
        return {FileType::Other, "a web page", "Save the table in it as CSV"};
    return {FileType::Text, "text"};
}

bool read_file_head(const std::string& path, std::string& head, size_t bytes)
{
    // Reading from a pipe would take its first bytes away.
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
        return false;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open())
        return false;
    head.resize(bytes);
    in.read(head.data(), static_cast<std::streamsize>(bytes));
    head.resize(static_cast<size_t>(std::max<std::streamsize>(0, in.gcount())));
    return true;
}

FileLook look_at_file(const std::string& path)
{
    std::string head;
    return read_file_head(path, head, FILE_LOOK_BYTES) ? look_at(head) : FileLook{};
}

}   // namespace spectra
