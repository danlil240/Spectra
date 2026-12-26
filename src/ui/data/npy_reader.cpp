// npy_reader.cpp — arrays saved by NumPy: .npy (numpy.save) and .npz
// (numpy.savez, savez_compressed), which is a ZIP archive of .npy files.

#include <algorithm>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "io/zip_reader.hpp"
#include "ui/data/array_table.hpp"

namespace spectra
{

namespace
{

using Kind = TableArray::Kind;

constexpr std::string_view MAGIC = "\x93NUMPY";
constexpr size_t           HEAD  = 4096;   // longer than most headers

// A value of the header, which is written as Python: strings, numbers, True and
// False, and lists, tuples and dicts of them (a dict as key, value, key, value).
struct PyValue
{
    enum class Type : uint8_t
    {
        Text,
        Number,
        Flag,
        List,
        Dict,
        None,
    };
    Type                 type = Type::None;
    std::string          text{};
    size_t               number = 0;
    std::vector<PyValue> items{};

    const PyValue* find(std::string_view key) const
    {
        for (size_t i = 0; i + 1 < items.size(); i += 2)
            if (items[i].type == Type::Text && items[i].text == key)
                return &items[i + 1];
        return nullptr;
    }
};

class PyParser
{
   public:
    explicit PyParser(std::string_view text) : text_(text) {}

    bool parse(PyValue& out, int depth = 0)
    {
        static constexpr int DEEPEST = 16;
        skip_space();
        if (text_.empty() || depth > DEEPEST)
            return false;
        const char c = text_.front();
        if (c == '{' || c == '[' || c == '(')
            return parse_items(out, c, depth);
        if (c == '\'' || c == '"' || text_.starts_with("b'") || text_.starts_with("u'"))
            return parse_text(out);
        if (c >= '0' && c <= '9')
            return parse_number(out);
        for (const std::string_view word : {"True", "False", "None"})
        {
            if (!text_.starts_with(word))
                continue;
            text_.remove_prefix(word.size());
            out.type   = word == "None" ? PyValue::Type::None : PyValue::Type::Flag;
            out.number = word == "True" ? 1 : 0;
            return true;
        }
        return false;
    }

   private:
    void skip_space()
    {
        text_.remove_prefix(std::min(text_.find_first_not_of(" \t\r\n"), text_.size()));
    }
    bool parse_items(PyValue& out, char open, int depth)
    {
        const char close = open == '{' ? '}' : open == '[' ? ']' : ')';
        out.type         = open == '{' ? PyValue::Type::Dict : PyValue::Type::List;
        text_.remove_prefix(1);
        while (true)
        {
            skip_space();
            if (text_.empty())
                return false;
            if (text_.front() == close)
            {
                text_.remove_prefix(1);
                return true;
            }
            if (!parse(out.items.emplace_back(), depth + 1))
                return false;
            skip_space();
            if (!text_.empty() && (text_.front() == ',' || text_.front() == ':'))
                text_.remove_prefix(1);
            else if (text_.empty() || text_.front() != close)
                return false;
        }
    }
    bool parse_text(PyValue& out)
    {
        out.type = PyValue::Type::Text;
        if (text_.front() != '\'' && text_.front() != '"')
            text_.remove_prefix(1);
        const char quote = text_.front();
        for (size_t i = 1; i < text_.size(); ++i)
        {
            if (text_[i] == quote)
            {
                text_.remove_prefix(i + 1);
                return true;
            }
            if (text_[i] == '\\' && i + 1 < text_.size())
                ++i;
            out.text += text_[i];
        }
        return false;
    }
    bool parse_number(PyValue& out)
    {
        out.type = PyValue::Type::Number;
        size_t i = 0;
        for (; i < text_.size() && text_[i] >= '0' && text_[i] <= '9'; ++i)
            if (!multiply(out.number, 10, out.number)
                || out.number + static_cast<size_t>(text_[i] - '0') < out.number)
                return false;
            else
                out.number += static_cast<size_t>(text_[i] - '0');
        // Python 2 wrote 1000L.
        text_.remove_prefix(i);
        if (text_.starts_with('L'))
            text_.remove_prefix(1);
        return true;
    }

    std::string_view text_;
};

// The numbers in one element of the array: itself, or a field of a record.
struct Field
{
    std::string name{};
    std::string suffix{};
    Kind        kind       = Kind::Real;
    size_t      bytes      = 0;
    bool        big_endian = false;
    int64_t     unit       = 1;
    int64_t     per_second = 1;
    size_t      offset     = 0;
    size_t      count      = 0;   // of a field that is an array, else 0
};

struct Element
{
    size_t                   bytes = 0;
    std::vector<Field>       fields{};
    std::vector<std::string> left_out{};
};

// "<M8[25s]": the unit of a date or duration.
bool read_unit(std::string_view text, Field& field)
{
    if (!text.starts_with('[') || !text.ends_with(']'))
        return false;
    text           = text.substr(1, text.size() - 2);
    int64_t many   = 0;
    bool    digits = false;
    while (!text.empty() && text.front() >= '0' && text.front() <= '9' && many < 1'000'000'000)
    {
        many   = many * 10 + (text.front() - '0');
        digits = true;
        text.remove_prefix(1);
    }
    field.unit                                                    = digits ? many : 1;
    static constexpr std::pair<std::string_view, int64_t> LONG[]  = {{"W", 7 * 86400},
                                                                     {"D", 86400},
                                                                     {"h", 3600},
                                                                     {"m", 60},
                                                                     {"s", 1}};
    static constexpr std::pair<std::string_view, int64_t> SHORT[] = {
        {"ms", 1'000},
        {"us", 1'000'000},
        {"ns", 1'000'000'000},
        {"ps", 1'000'000'000'000},
        {"fs", 1'000'000'000'000'000},
        {"as", 1'000'000'000'000'000'000}};
    for (const auto& [name, seconds] : LONG)
        if (text == name)
        {
            field.unit *= seconds;
            return true;
        }
    for (const auto& [name, parts] : SHORT)
        if (text == name)
        {
            field.per_second = parts;
            return true;
        }
    if ((text != "Y" && text != "M") || field.kind != Kind::Date)
        return false;
    field.kind = Kind::CalendarDate;
    field.unit *= text == "Y" ? 12 : 1;
    return true;
}

// "<f8" and others.  False when it is no type at all; one that cannot be plotted
// is in `left_out`.
bool read_type(std::string_view text, const std::string& name, size_t offset, Element& out)
{
    if (text.empty())
        return false;
    const char order = text.front();
    if (order == '<' || order == '>' || order == '|' || order == '=')
        text.remove_prefix(1);
    if (text.empty())
        return false;
    const char kind = text.front();
    text.remove_prefix(1);
    size_t number = 0;
    size_t digits = 0;
    for (; digits < text.size() && digits < 9 && text[digits] >= '0' && text[digits] <= '9';
         ++digits)
        number = number * 10 + static_cast<size_t>(text[digits] - '0');
    const std::string_view rest = text.substr(digits);

    Field field{.name = name, .bytes = number, .offset = offset};
    field.big_endian = order == '>' || (order != '<' && std::endian::native == std::endian::big);
    out.bytes = kind == 'U' ? number * 4 : kind == 'O' ? std::max<size_t>(number, 8) : number;
    const bool whole = number == 1 || number == 2 || number == 4 || number == 8;
    const auto leave = [&](const char* what)
    {
        out.left_out.push_back(name + " (" + what + ")");
        return true;
    };
    switch (kind)
    {
        case 'f':
            if (number != 2 && number != 4 && number != 8)
                return leave("long double");
            break;
        case 'c':
            if (number != 8 && number != 16)
                return leave("complex long double");
            field.bytes  = number / 2;
            field.suffix = ".real";
            out.fields.push_back(field);
            field.suffix = ".imag";
            field.offset += number / 2;
            break;
        case 'i':
            field.kind = Kind::Integer;
            if (!whole)
                return false;
            break;
        case 'u':
        case 'b':
            field.kind = Kind::Unsigned;
            if (!whole)
                return false;
            break;
        case 'M':
        case 'm':
            field.kind = kind == 'M' ? Kind::Date : Kind::Duration;
            if (number != 8)
                return false;
            if (!read_unit(rest, field))
                return leave("time without a unit");
            break;
        case 'S':
        case 'a':
            field.kind = Kind::Text;
            break;
        case 'U':
            field.kind  = Kind::WideText;
            field.bytes = number * 4;
            break;
        case 'O':
            return leave("Python objects");
        case 'V':
            // The gaps of an aligned record have no name.
            return name.empty() && offset > 0 ? true : leave("raw bytes");
        default:
            return false;
    }
    out.fields.push_back(std::move(field));
    return true;
}

// The type of an element: a text, or a list of (name, type[, shape]).
bool read_element(const PyValue& type, const std::string& name, Element& out, int depth = 0)
{
    if (type.type == PyValue::Type::Text)
        return read_type(type.text, name, 0, out);
    if (type.type != PyValue::Type::List || depth > 8)
        return false;
    for (const PyValue& item : type.items)
    {
        if (item.type != PyValue::Type::List || item.items.size() < 2)
            return false;
        // A name may come with a title: (title, name).
        const PyValue& called = item.items[0];
        std::string    field  = called.type == PyValue::Type::List && called.items.size() == 2
                                    ? called.items[1].text
                                    : called.text;
        const bool     gap    = field.empty();
        if (!gap && !name.empty())
            field = name + "." + field;
        size_t count = 1;
        bool   flat  = true;
        if (item.items.size() > 2)
        {
            const PyValue& shape = item.items[2];
            flat                 = shape.type == PyValue::Type::Number || shape.items.size() == 1;
            if (shape.type == PyValue::Type::Number)
                count = shape.number;
            for (const PyValue& n : shape.items)
                if (n.type != PyValue::Type::Number || !multiply(count, n.number, count))
                    return false;
        }
        Element inner;
        if (!read_element(item.items[1], field, inner, depth + 1))
            return false;
        size_t       bytes = 0;
        const size_t at    = out.bytes;
        if (!multiply(inner.bytes, count, bytes) || bytes > (size_t{1} << 30))
            return false;
        out.bytes += bytes;
        if (gap)
            continue;
        const bool list = item.items.size() > 2;
        if (list && (!flat || inner.fields.empty() || item.items[1].type == PyValue::Type::List))
        {
            out.left_out.push_back(field + " (an array of records or of more dimensions)");
            continue;
        }
        for (Field& f : inner.fields)
        {
            f.offset += at;
            f.count = list ? count : 0;
            out.fields.push_back(std::move(f));
        }
        std::ranges::move(inner.left_out, std::back_inserter(out.left_out));
    }
    return true;
}

struct Header
{
    size_t              size    = 0;   // of all of it: where the data starts
    bool                fortran = false;
    std::vector<size_t> shape{};
    PyValue             type{};
};

// The size of the header, 0 when `head` is not the beginning of a .npy file.
size_t header_size(std::span<const uint8_t> head)
{
    if (head.size() < 12 || std::memcmp(head.data(), MAGIC.data(), MAGIC.size()) != 0)
        return 0;
    const auto   byte  = [&](size_t i) { return static_cast<size_t>(head[i]); };
    const bool   first = head[6] == 1;
    const size_t text =
        first ? byte(8) | byte(9) << 8 : byte(8) | byte(9) << 8 | byte(10) << 16 | byte(11) << 24;
    static constexpr size_t LONGEST = 16 * 1024 * 1024;
    return head[6] < 1 || head[6] > 3 || text > LONGEST ? 0 : text + (first ? 10 : 12);
}

std::optional<Header> read_header(std::span<const uint8_t> head)
{
    Header out;
    out.size = header_size(head);
    if (out.size == 0 || out.size > head.size())
        return std::nullopt;
    const size_t start = head[6] == 1 ? 10 : 12;
    PyValue      dict;
    if (!PyParser({reinterpret_cast<const char*>(head.data()) + start, out.size - start})
             .parse(dict)
        || dict.type != PyValue::Type::Dict)
        return std::nullopt;
    const PyValue* type    = dict.find("descr");
    const PyValue* fortran = dict.find("fortran_order");
    const PyValue* shape   = dict.find("shape");
    if (!type || !fortran || !shape || shape->type != PyValue::Type::List)
        return std::nullopt;
    for (const PyValue& n : shape->items)
    {
        if (n.type != PyValue::Type::Number)
            return std::nullopt;
        out.shape.push_back(n.number);
    }
    out.fortran = fortran->number != 0;
    out.type    = *type;
    return out;
}

// Adds the arrays of one .npy file, whose bytes are `source` and `size` long.
// "" or what is wrong with it.
std::string add_arrays(const Header&             header,
                       const std::string&        name,
                       size_t                    source,
                       uint64_t                  size,
                       std::vector<TableArray>&  arrays,
                       std::vector<std::string>& left_out)
{
    static constexpr const char* DAMAGED = "It is damaged or not complete";
    Element                      element;
    if (!read_element(header.type, name, element))
        return "It holds a type of numbers that Spectra does not know";
    // Dimensions of 1 count only as far as they make rows and columns.
    struct Dimension
    {
        size_t size;
        size_t step;
    };
    std::vector<Dimension> dims;
    size_t                 bytes = element.bytes;
    for (size_t i = 0; i < header.shape.size(); ++i)
    {
        const size_t n = header.shape[header.fortran ? i : header.shape.size() - 1 - i];
        dims.push_back({n, bytes});
        if (!multiply(bytes, n, bytes))
            return DAMAGED;
    }
    if (bytes > size || header.size > size - bytes)
        return DAMAGED;
    if (!header.fortran)
        std::ranges::reverse(dims);
    for (size_t i = dims.size(); i-- > 0 && dims.size() > 2;)
        if (dims[i].size == 1)
            dims.erase(dims.begin() + static_cast<std::ptrdiff_t>(i));
    if (dims.size() == 2 && dims[1].size == 1)
        dims.pop_back();
    const std::string what = name.empty() ? "The array" : name;
    if (dims.size() > 2)
    {
        left_out.push_back(what + " (" + std::to_string(dims.size()) + " dimensions)");
        return "";
    }
    for (std::string& text : element.left_out)
        left_out.push_back(text.starts_with(' ') ? "The array" + text : std::move(text));
    for (Field& f : element.fields)
    {
        if (f.count > 0 && dims.size() > 1)
        {
            left_out.push_back(f.name + " (3 dimensions)");
            continue;
        }
        TableArray a{.name       = std::move(f.name),
                     .suffix     = std::move(f.suffix),
                     .kind       = f.kind,
                     .bytes      = f.bytes,
                     .big_endian = f.big_endian,
                     .unit       = f.unit,
                     .per_second = f.per_second,
                     .source     = source,
                     .offset     = header.size + f.offset};
        if (!dims.empty())
        {
            a.rows     = dims[0].size;
            a.row_step = dims[0].step;
        }
        if (dims.size() == 2)
        {
            a.cols     = dims[1].size;
            a.col_step = dims[1].step;
            a.vector   = false;
        }
        else if (f.count > 0)
        {
            a.cols     = f.count;
            a.col_step = a.suffix.empty() ? f.bytes : f.bytes * 2;
            a.vector   = false;
        }
        arrays.push_back(std::move(a));
    }
    return "";
}

}   // namespace

CsvData read_npy(const std::string& path, const TableRead& how)
{
    std::ifstream   file(path, std::ios::binary);
    std::error_code ec;
    const uint64_t  size = std::filesystem::file_size(path, ec);
    if (!file.is_open() || ec)
        return table_error("Cannot open file: " + path);
    const ReadArrayBytes read = [&](size_t,
                                    size_t                             want,
                                    const std::function<bool(size_t)>& go_on,
                                    ByteBuffer&                        out,
                                    std::string&                       error)
    {
        // In pieces, so that a cancel does not wait for a slow disk.
        static constexpr size_t PIECE = 16 * 1024 * 1024;
        ByteBuffer              bytes(static_cast<size_t>(std::min<uint64_t>(want, size)));
        file.clear();
        file.seekg(0);
        for (size_t done = 0; done < bytes.size;)
        {
            const size_t n = std::min(PIECE, bytes.size - done);
            if (!file.read(reinterpret_cast<char*>(bytes.data.get()) + done,
                           static_cast<std::streamsize>(n)))
            {
                error = "It cannot be read to its end";
                return false;
            }
            done += n;
            if (!go_on(done))
                return false;
        }
        out = std::move(bytes);
        return true;
    };

    ByteBuffer  head;
    std::string error;
    const auto  go_on = [](size_t) { return true; };
    if (!read(0, HEAD, go_on, head, error)
        || (header_size(head.bytes()) > head.size
            && !read(0, header_size(head.bytes()), go_on, head, error)))
        return table_error(error);
    const std::optional<Header> header = read_header(head.bytes());
    if (!header)
        return table_error("It is damaged or not complete");
    std::vector<TableArray>  arrays;
    std::vector<std::string> left_out;
    if (std::string why = add_arrays(*header, "", 0, size, arrays, left_out); !why.empty())
        return table_error(std::move(why));
    return table_of_arrays(std::move(arrays), std::move(left_out), ArrayNames::Python, read, how);
}

CsvData read_npz(const std::string& path, const TableRead& how)
{
    static constexpr std::string_view EXTENSION = ".npy";
    ZipReader                         zip;
    if (!zip.open(path))
        return table_error(zip.error());
    std::vector<TableArray>  arrays;
    std::vector<std::string> left_out;
    for (size_t i = 0; i < zip.entries().size(); ++i)
    {
        const ZipEntry& entry = zip.entries()[i];
        if (!entry.name.ends_with(EXTENSION))
            continue;
        if (how.stopped())
            return table_error("Cancelled");
        const std::string name = entry.name.substr(0, entry.name.size() - EXTENSION.size());
        ByteBuffer        head;
        if (!zip.read(entry, head, HEAD)
            || (header_size(head.bytes()) > head.size
                && !zip.read(entry, head, header_size(head.bytes()))))
            return table_error(zip.error());
        const std::optional<Header> header = read_header(head.bytes());
        std::string                 why    = "It is damaged";
        if (header)
            why = add_arrays(*header, name, i, entry.size, arrays, left_out);
        if (!why.empty())
            return table_error(name + ": " + why);
    }
    const ReadArrayBytes read = [&](size_t                             source,
                                    size_t                             want,
                                    const std::function<bool(size_t)>& go_on,
                                    ByteBuffer&                        out,
                                    std::string&                       error)
    {
        if (zip.read(zip.entries()[source], out, want, go_on))
            return true;
        error = zip.error();
        return false;
    };
    return table_of_arrays(std::move(arrays), std::move(left_out), ArrayNames::Python, read, how);
}

}   // namespace spectra
