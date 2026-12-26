#include "ui/data/table_file.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <system_error>

#include "io/file_type.hpp"
#include "io/zip_reader.hpp"

namespace spectra
{

namespace
{

// "It is a PNG image. Unpack it first."
std::string it_is(std::string_view name, std::string_view advice = {})
{
    std::string out = "It is " + std::string(name) + ".";
    if (!advice.empty())
        out += " " + std::string(advice) + ".";
    return out;
}

bool ends_with_npy(const ZipEntry& entry)
{
    return entry.name.ends_with(".npy");
}

// What is in a ZIP archive: its reader, or the reason that there is none.
TableReader find_zip_reader(const std::string& path, std::string& error)
{
    ZipReader zip;
    if (!zip.open(path))
    {
        error = zip.error();
        return nullptr;
    }
    if (std::ranges::any_of(zip.entries(), ends_with_npy))
        return read_npz;
    if (zip.find("xl/workbook.xml"))
        return read_xlsx;
    static constexpr std::string_view AS_XLSX = "Save it as .xlsx";
    if (zip.find("xl/workbook.bin"))
        error = it_is("a binary Excel workbook (.xlsb)", AS_XLSX);
    else if (zip.find("content.xml"))
        error = it_is("an OpenDocument file", AS_XLSX);
    else if (zip.find("word/document.xml"))
        error = it_is("a Word document");
    else if (zip.find("ppt/presentation.xml"))
        error = it_is("a PowerPoint presentation");
    else
        error = it_is("a ZIP archive without tables", "Unpack it and open the files in it");
    return nullptr;
}

}   // namespace

const std::vector<std::string>& table_file_patterns()
{
    static const std::vector<std::string> PATTERNS = {"*.csv",
                                                      "*.tsv",
                                                      "*.txt",
                                                      "*.dat",
                                                      "*.log",
                                                      "*.asc",
                                                      "*.out",
                                                      "*.npy",
                                                      "*.npz",
                                                      "*.xlsx",
                                                      "*.xlsm",
                                                      "*.mat"};
    return PATTERNS;
}

bool is_table_extension(std::string_view extension)
{
    return std::ranges::any_of(table_file_patterns(),
                               [&](std::string_view p) { return p.substr(2) == extension; });
}

TableReader find_table_reader(const std::string& path, std::string& error)
{
    const FileLook look = look_at_file(path);
    switch (look.type)
    {
        case FileType::Npy:
            return read_npy;
        case FileType::Mat:
            return read_mat;
        case FileType::Zip:
            return find_zip_reader(path, error);
        case FileType::Ulog:
        case FileType::Mcap:
        case FileType::Spectra:
            error = it_is(look.name, "It is not a table");
            return nullptr;
        case FileType::Other:
            if (!look.name.empty())
                error = it_is(look.name, look.advice);
            return nullptr;
        case FileType::Unreadable:
        case FileType::Empty:
        case FileType::Text:
            break;
    }
    return nullptr;
}

std::string why_no_table(const std::string& path)
{
    const FileLook look = look_at_file(path);
    if (look.type == FileType::Unreadable)
        return "It cannot be read.";
    if (look.type == FileType::Empty)
        return "It is empty.";
    if (look.type == FileType::Other && look.name.empty())
        return "It is binary, of a kind that Spectra does not know.";
    std::string       error;
    const TableReader reader = find_table_reader(path, error);
    if (reader || !error.empty())
        return error;
    // A number here and there does not make a table: one column has them all the way
    // down, as the time does.  A single row says nothing about that, so most of it has
    // to be numbers.
    const CsvData head         = parse_csv_head(path);
    const auto    nearly_whole = [&](const std::vector<double>& column)
    {
        const auto gaps = std::ranges::count_if(column, [](double v) { return std::isnan(v); });
        return static_cast<size_t>(gaps) * 10 <= column.size();
    };
    const auto numbers = static_cast<size_t>(std::ranges::count_if(head.columns, nearly_whole));
    const bool table   = head.num_rows > 1 ? numbers > 0 : numbers * 2 > head.num_cols;
    return head.error.empty() && table ? "" : "It is text without a table of numbers.";
}

uint64_t table_work_bytes(const std::string& path)
{
    std::error_code ec;
    const uint64_t  size = std::filesystem::file_size(path, ec);
    if (ec)
        return 0;
    const FileType type = look_at_file(path).type;
    if (type != FileType::Zip)
        // The arrays of a MAT file are compressed too, but do not say how far.
        return type == FileType::Mat ? size * 4 : size;
    ZipReader zip;
    if (!zip.open(path))
        return size;
    uint64_t unpacked = 0;
    for (const ZipEntry& entry : zip.entries())
        unpacked += entry.size;
    return std::max(size, unpacked);
}

}   // namespace spectra
