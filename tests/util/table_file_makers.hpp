#pragma once

// table_file_makers.hpp — small NumPy, ZIP, Excel and MATLAB files for tests,
// written byte by byte as those programs do.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "io/inflate.hpp"
#include "io/zlib_compress.hpp"

namespace spectra::test
{

// A file that is gone at the end of the test.
class TableFile
{
   public:
    TableFile(const std::string& name, std::string_view bytes)
    {
        std::random_device random;
        folder_ = std::filesystem::temp_directory_path()
                  / ("spectra_table_" + std::to_string(random()) + std::to_string(random()));
        std::filesystem::create_directories(folder_);
        path_ = (folder_ / name).string();
        write(bytes);
    }
    ~TableFile()
    {
        std::error_code ec;
        std::filesystem::remove_all(folder_, ec);
    }
    TableFile(const TableFile&)            = delete;
    TableFile& operator=(const TableFile&) = delete;

    void write(std::string_view bytes) const
    {
        std::ofstream(path_, std::ios::binary)
            .write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    const std::string& path() const { return path_; }

   private:
    std::filesystem::path folder_;
    std::string           path_;
};

// The bytes of numbers: as this PC has them (little-endian), or the other way round.
template <typename T>
std::string bytes_of(const std::vector<T>& values, bool big_endian = false)
{
    std::string out;
    for (const T& value : values)
    {
        char bytes[sizeof(T)];
        std::memcpy(bytes, &value, sizeof(T));
        if (big_endian)
            std::reverse(bytes, bytes + sizeof(T));
        out.append(bytes, sizeof(T));
    }
    return out;
}

inline std::string little(uint64_t value, int bytes)
{
    std::string out;
    for (int i = 0; i < bytes; ++i)
        out += static_cast<char>((value >> (8 * i)) & 0xFF);
    return out;
}

// numpy.save().  `type` as Python writes it: "'<f8'" or "[('t', '<f8')]".
inline std::string npy(const std::string& type,
                       const std::string& shape,
                       std::string_view   data,
                       bool               fortran = false)
{
    std::string header = "{'descr': " + type + ", 'fortran_order': " + (fortran ? "True" : "False")
                         + ", 'shape': " + shape + ", }";
    header.resize((header.size() + 10 + 1 + 63) / 64 * 64 - 11, ' ');
    header += '\n';
    return std::string("\x93NUMPY\x01\x00", 8) + little(header.size(), 2) + header
           + std::string(data);
}

struct ZipFile
{
    std::string name;
    std::string data;
    bool        deflated = false;
};

inline std::string packed(std::string_view data)
{
    const auto z = zlib_compress({reinterpret_cast<const uint8_t*>(data.data()), data.size()}, 8);
    return {z.begin(), z.end()};
}

inline std::string zip(const std::vector<ZipFile>& files)
{
    std::string out;
    std::string list;
    for (const ZipFile& f : files)
    {
        std::string data = f.data;
        if (f.deflated)
        {
            // Without the header and the checksum of zlib.
            data = packed(f.data);
            data = data.substr(2, data.size() - 6);
        }
        const uint32_t crc =
            crc32({reinterpret_cast<const uint8_t*>(f.data.data()), f.data.size()});
        const std::string same = little(20, 2) + little(0, 2) + little(f.deflated ? 8 : 0, 2)
                                 + little(0, 4) + little(crc, 4) + little(data.size(), 4)
                                 + little(f.data.size(), 4) + little(f.name.size(), 2)
                                 + little(0, 2);
        list += "PK\x01\x02" + little(20, 2) + same + little(0, 2) + little(0, 2) + little(0, 2)
                + little(0, 4) + little(out.size(), 4) + f.name;
        out += "PK\x03\x04" + same + f.name + data;
    }
    const size_t at = out.size();
    return out + list + "PK\x05\x06" + little(0, 4) + little(files.size(), 2)
           + little(files.size(), 2) + little(list.size(), 4) + little(at, 4) + little(0, 2);
}

struct SheetFile
{
    std::string name;
    std::string rows;   // of <sheetData>
    std::string attributes{};
};

// A workbook as Excel writes it, without what Spectra does not need.
inline std::string xlsx(const std::vector<SheetFile>& sheets,
                        const std::string&            texts    = "",
                        const std::string&            formats  = "",
                        const std::string&            settings = "")
{
    static const std::string XML = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    static const std::string REL =
        "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    std::string          book = XML + "<workbook xmlns:r=\"" + REL + "\">" + settings + "<sheets>";
    std::string          rels = XML + "<Relationships>";
    std::vector<ZipFile> files;
    for (size_t i = 0; i < sheets.size(); ++i)
    {
        const std::string n = std::to_string(i + 1);
        book += "<sheet name=\"" + sheets[i].name + "\" sheetId=\"" + n + "\" "
                + sheets[i].attributes + " r:id=\"rId" + n + "\"/>";
        rels += "<Relationship Id=\"rId" + n + "\" Type=\"" + REL
                + "/worksheet\" Target=\"worksheets/sheet" + n + ".xml\"/>";
        files.push_back(
            {"xl/worksheets/sheet" + n + ".xml",
             XML + "<worksheet><sheetData>" + sheets[i].rows + "</sheetData></worksheet>",
             true});
    }
    rels += "<Relationship Id=\"rIdA\" Type=\"" + REL
            + "/sharedStrings\" Target=\"sharedStrings.xml\"/>"
            + "<Relationship Id=\"rIdB\" Type=\"" + REL
            + "/styles\" Target=\"/xl/styles.xml\"/></Relationships>";
    files.push_back({"xl/workbook.xml", book + "</sheets></workbook>", true});
    files.push_back({"xl/_rels/workbook.xml.rels", rels, true});
    if (!texts.empty())
        files.push_back({"xl/sharedStrings.xml", XML + "<sst>" + texts + "</sst>", true});
    if (!formats.empty())
        files.push_back({"xl/styles.xml", XML + "<styleSheet>" + formats + "</styleSheet>", true});
    return zip(files);
}

// Pieces of a MATLAB file of version 5.
class MatMaker
{
   public:
    explicit MatMaker(bool big_endian = false) : big_(big_endian) {}

    std::string number(uint32_t value) const { return bytes_of<uint32_t>({value}, big_); }
    std::string element(uint32_t type, const std::string& data) const
    {
        std::string out = number(type) + number(static_cast<uint32_t>(data.size())) + data;
        out.resize((out.size() + 7) / 8 * 8, '\0');
        return out;
    }
    // Up to four bytes stand in the tag itself.
    std::string small(uint32_t type, const std::string& data) const
    {
        std::string out = number(static_cast<uint32_t>(data.size()) << 16 | type) + data;
        out.resize(8, '\0');
        return out;
    }
    std::string head(uint32_t                    flags,
                     const std::vector<int32_t>& shape,
                     const std::string&          name) const
    {
        return element(6, number(flags) + number(0)) + element(5, bytes_of(shape, big_))
               + (name.size() <= 4 && !name.empty() ? small(1, name) : element(1, name));
    }
    // `kind`: 6 double, 7 single...; `stored`: 9 double, 2 uint8...
    std::string array(const std::string&          name,
                      const std::vector<int32_t>& shape,
                      uint32_t                    stored,
                      const std::string&          data,
                      uint32_t                    kind = 6) const
    {
        return element(14, head(kind, shape, name) + element(stored, data));
    }
    std::string structure(const std::string&              name,
                          const std::vector<std::string>& fields,
                          const std::vector<std::string>& values) const
    {
        std::string names;
        for (const std::string& field : fields)
            names += field + std::string(32 - field.size(), '\0');
        std::string out = head(2, {1, 1}, name) + small(5, number(32)) + element(1, names);
        for (const std::string& value : values)
            out += value;
        return element(14, out);
    }
    std::string compressed(const std::string& matrix) const
    {
        const std::string z = packed(matrix);
        return number(15) + number(static_cast<uint32_t>(z.size())) + z;
    }
    std::string file(const std::string& variables) const
    {
        std::string out = "MATLAB 5.0 MAT-file, made by a test";
        out.resize(124, ' ');
        return out + (big_ ? std::string("\x01\x00MI", 4) : std::string("\x00\x01IM", 4))
               + variables;
    }

   private:
    bool big_;
};

}   // namespace spectra::test
