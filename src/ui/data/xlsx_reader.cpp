// xlsx_reader.cpp — the sheets of an Excel workbook (.xlsx, .xlsm) as tables.
// The cells of a sheet are written as text with tabs between them, and
// parse_csv_text() finds the names, dates and numbers in it as in any CSV file.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <map>
#include <string_view>
#include <utility>

#include "core/datetime_ticks.hpp"
#include "io/xml_reader.hpp"
#include "io/zip_reader.hpp"
#include "ui/data/table_readers.hpp"

namespace spectra
{

namespace
{

using Event = XmlReader::Event;

constexpr size_t MOST_ROWS    = 1'048'576;   // of a sheet, as Excel has them
constexpr size_t MOST_COLUMNS = 16'384;

// How a cell with a number is shown.
enum class NumberFormat : uint8_t
{
    Number,
    Date,      // with or without a time
    Time,      // of the day
    Elapsed,   // [h]:mm:ss
};

struct Sheet
{
    std::string name;
    std::string path;   // in the archive
    bool        hidden = false;
};

struct Workbook
{
    std::vector<Sheet>        sheets;
    bool                      from_1904 = false;
    std::vector<NumberFormat> formats;   // by the style of a cell
    // The texts of the cells, one after another, and where each ends.
    std::string         texts;
    std::vector<size_t> text_ends;

    std::string_view text(size_t i) const
    {
        const size_t begin = i == 0 ? 0 : text_ends[i - 1];
        return std::string_view(texts).substr(begin, text_ends[i] - begin);
    }
};

NumberFormat format_of_code(std::string_view code)
{
    bool date = false;
    bool time = false;
    bool m    = false;   // months, or minutes next to hours or seconds
    for (size_t i = 0; i < code.size() && code[i] != ';'; ++i)
    {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(code[i])));
        if (c == '"' || c == '[')
        {
            const size_t end = code.find(c == '[' ? ']' : '"', i + 1);
            if (end == std::string_view::npos)
                break;
            const std::string_view inner = code.substr(i + 1, end - i - 1);
            if (c == '[' && !inner.empty()
                && inner.find_first_not_of(inner.front() == 'h' || inner.front() == 'H'   ? "hH"
                                           : inner.front() == 'm' || inner.front() == 'M' ? "mM"
                                                                                          : "sS")
                       == std::string_view::npos)
                return NumberFormat::Elapsed;
            i = end;
        }
        else if (c == '\\' || c == '_' || c == '*')
            ++i;
        else if (c == 'g')
            i += 6;   // General
        else if (c == 'a')
        {
            time = true;   // AM/PM
            i += code.substr(i).starts_with("A/P") ? 2 : 4;
        }
        else if (c == 'y' || c == 'd')
            date = true;
        else if (c == 'h' || c == 's')
            time = true;
        else if (c == 'm')
            m = true;
    }
    return date || (m && !time) ? NumberFormat::Date
           : time               ? NumberFormat::Time
                                : NumberFormat::Number;
}

// The formats that Excel does not write into the file.
NumberFormat format_of_number(int id)
{
    const auto within = [id](int first, int last) { return id >= first && id <= last; };
    if (id == 46)
        return NumberFormat::Elapsed;
    if (within(18, 21) || within(32, 35) || id == 45 || id == 47 || id == 55 || id == 56)
        return NumberFormat::Time;
    if (within(14, 17) || id == 22 || within(27, 31) || id == 36 || within(50, 54) || id == 57
        || id == 58)
        return NumberFormat::Date;
    return NumberFormat::Number;
}

// The text of a date or time, as the loader reads it.  "" when it is none.
std::string date_text(double serial, NumberFormat format, bool from_1904)
{
    static constexpr double LAST_DAY = 2'958'466.0;   // of the year 9999
    if (!(serial >= 0.0) || serial >= LAST_DAY)
        return "";
    // A double has no more digits than this next to a day of this century.
    static constexpr double PARTS = 86400.0 * 1e5;
    double                  day   = std::floor(serial);
    double                  part  = std::round((serial - day) * PARTS);
    if (part >= PARTS)
    {
        part = 0.0;
        day += 1.0;
    }
    const auto              parts     = static_cast<int64_t>(part);
    const int64_t           seconds   = parts / 100'000;
    const int64_t           fraction  = parts % 100'000;
    static constexpr double MOST_DAYS = 41.0;   // 999 hours
    const bool              clock = day < 1.0 || (format != NumberFormat::Date && day < MOST_DAYS);
    std::string             out;
    if (!clock)
    {
        // Excel counts the 29th of February 1900, which there was not.
        const int64_t days = static_cast<int64_t>(day)
                             + (from_1904    ? days_from_civil(1904, 1, 1)
                                : day < 61.0 ? days_from_civil(1899, 12, 31)
                                             : days_from_civil(1899, 12, 30));
        const CivilTime date = civil_from_epoch(static_cast<double>(days) * 86400.0);
        out                  = std::format("{:04}-{:02}-{:02}", date.year, date.month, date.day);
        if (parts == 0)
            return out;
        out += ' ';
    }
    const int64_t hours = seconds / 3600 + (clock ? static_cast<int64_t>(day) * 24 : 0);
    out += std::format("{:02}:{:02}:{:02}", hours, seconds / 60 % 60, seconds % 60);
    if (fraction != 0)
        out += std::format(".{:05}", fraction);
    return out;
}

// "BC12" -> 54 and 12.  Zeros for what is missing.
std::pair<size_t, size_t> place_of(std::string_view ref)
{
    size_t column = 0;
    size_t row    = 0;
    for (const char c : ref)
    {
        if (c >= 'A' && c <= 'Z' && column <= MOST_COLUMNS)
            column = column * 26 + static_cast<size_t>(c - 'A' + 1);
        else if (c >= '0' && c <= '9' && row <= MOST_ROWS)
            row = row * 10 + static_cast<size_t>(c - '0');
    }
    return {column, row};
}

std::string column_letters(size_t column)
{
    std::string out;
    for (size_t n = column + 1; n > 0; n = (n - 1) / 26)
        out.insert(out.begin(), static_cast<char>('A' + (n - 1) % 26));
    return out;
}

// A text as one cell between quotes.
void append_quoted(std::string& out, std::string_view text)
{
    out += '"';
    for (const char c : text)
    {
        if (c == '"')
            out += '"';
        out += c == '\t' || c == '\n' || c == '\r' ? ' ' : c;
    }
    out += '"';
}

class XlsxReader
{
   public:
    explicit XlsxReader(const TableRead& how) : how_(how) {}

    CsvData read(const std::string& path)
    {
        if (!zip_.open(path) || !read_workbook())
            return failed();
        if (book_.sheets.empty())
            return table_error("There is no sheet in it");
        size_t      chosen = 0;
        const auto& wanted = how_.options.table;
        if (!wanted.empty() && book_.sheets.size() > 1)
        {
            chosen = static_cast<size_t>(std::ranges::find(book_.sheets, wanted, &Sheet::name)
                                         - book_.sheets.begin());
            if (chosen == book_.sheets.size())
                return table_error("There is no sheet \"" + wanted + "\" in it");
        }
        CsvData result = read_sheet(book_.sheets[chosen]);
        // The first with numbers.
        if (wanted.empty() && !result.error.empty() && !how_.stopped())
            for (size_t i = 1; i < book_.sheets.size() && !book_.sheets[i].hidden; ++i)
            {
                CsvData other = read_sheet(book_.sheets[i]);
                if (how_.stopped())
                    break;
                if (!other.error.empty())
                    continue;
                result = std::move(other);
                chosen = i;
                break;
            }
        if (how_.stopped())
            return table_error("Cancelled");
        if (book_.sheets.size() > 1 && result.error.empty())
        {
            for (const Sheet& sheet : book_.sheets)
                result.tables.push_back(
                    {sheet.name, sheet.name + (sheet.hidden ? " (hidden)" : "")});
            result.options.table = book_.sheets[chosen].name;
        }
        else
            result.options.table.clear();
        return result;
    }

   private:
    CsvData failed() const { return table_error(how_.stopped() ? "Cancelled" : zip_.error()); }

    bool unpack(const ZipEntry& entry, std::string& out, size_t want = ZipReader::ALL)
    {
        ByteBuffer bytes;
        if (!zip_.read(entry, bytes, want, [&](size_t) { return !how_.stopped(); }))
            return false;
        out.assign(reinterpret_cast<const char*>(bytes.data.get()), bytes.size);
        return true;
    }

    // The first bytes of a sheet or of the texts are enough for the first rows.
    size_t wanted_bytes() const
    {
        static constexpr size_t HEAD = 512 * 1024;
        return how_.max_rows == TableRead::ALL ? ZipReader::ALL : HEAD;
    }

    bool read_workbook()
    {
        std::string xml;
        // Where the parts are: by the id of a sheet, or the kind of the others.
        std::map<std::string, std::string> parts;
        if (const ZipEntry* entry = zip_.find("xl/_rels/workbook.xml.rels"))
        {
            if (!unpack(*entry, xml))
                return false;
            XmlReader reader(xml);
            for (Event e = reader.next(); e != Event::End; e = reader.next())
            {
                if (e != Event::Open || reader.name() != "Relationship")
                    continue;
                std::string       target = reader.attribute("Target");
                const std::string type   = reader.attribute("Type");
                const std::string kind   = type.substr(type.rfind('/') + 1);
                target = target.starts_with('/') ? target.substr(1) : "xl/" + target;
                parts[kind == "worksheet" ? reader.attribute("Id") : "kind:" + kind] = target;
            }
        }
        const ZipEntry* entry = zip_.find("xl/workbook.xml");
        if (!entry || !unpack(*entry, xml))
            return false;
        XmlReader reader(xml);
        for (Event e = reader.next(); e != Event::End; e = reader.next())
        {
            if (e != Event::Open)
                continue;
            if (reader.name() == "workbookPr")
            {
                const std::string from = reader.attribute("date1904");
                book_.from_1904        = from == "1" || from == "true";
            }
            if (reader.name() != "sheet")
                continue;
            // A sheet that is only a chart has no cells.
            const auto part = parts.find(reader.attribute("id"));
            if (part == parts.end())
                continue;
            const std::string state = reader.attribute("state");
            book_.sheets.push_back(
                {reader.attribute("name"), part->second, !state.empty() && state != "visible"});
        }
        std::ranges::stable_partition(book_.sheets, [](const Sheet& s) { return !s.hidden; });
        const auto other = [&](const char* kind, const char* usual)
        {
            const auto part = parts.find(std::string("kind:") + kind);
            return zip_.find(part == parts.end() ? usual : part->second);
        };
        return read_styles(other("styles", "xl/styles.xml"))
               && read_texts(other("sharedStrings", "xl/sharedStrings.xml"));
    }

    bool read_styles(const ZipEntry* entry)
    {
        std::string xml;
        if (!entry)
            return true;
        if (!unpack(*entry, xml))
            return false;
        std::map<int, NumberFormat> own;
        XmlReader                   reader(xml);
        bool                        cells = false;
        for (Event e = reader.next(); e != Event::End; e = reader.next())
        {
            if (reader.name() == "cellXfs")
                cells = e == Event::Open;
            if (e != Event::Open)
                continue;
            const auto id = [&] { return std::atoi(reader.attribute("numFmtId").c_str()); };
            if (reader.name() == "numFmt")
                own[id()] = format_of_code(reader.attribute("formatCode"));
            else if (cells && reader.name() == "xf")
            {
                const auto it = own.find(id());
                book_.formats.push_back(it != own.end() ? it->second : format_of_number(id()));
            }
        }
        return true;
    }

    bool read_texts(const ZipEntry* entry)
    {
        std::string xml;
        if (!entry)
            return true;
        if (!unpack(*entry, xml, wanted_bytes()))
            return false;
        XmlReader reader(xml);
        bool      in_text  = false;
        bool      phonetic = false;   // how to say it, which is no part of it
        for (Event e = reader.next(); e != Event::End; e = reader.next())
        {
            if (e == Event::Text && in_text && !phonetic)
                reader.append_text(book_.texts);
            else if (e == Event::Text)
                continue;
            else if (reader.name() == "t")
                in_text = e == Event::Open;
            else if (reader.name() == "rPh")
                phonetic = e == Event::Open;
            else if (reader.name() == "si" && e == Event::Close)
                book_.text_ends.push_back(book_.texts.size());
        }
        return true;
    }

    // One cell, as text for the loader.
    void append_cell(std::string&     out,
                     std::string_view type,
                     size_t           style,
                     std::string&     value) const
    {
        if (type == "s")
        {
            const size_t i = static_cast<size_t>(std::strtoull(value.c_str(), nullptr, 10));
            // Behind the part that was read: a text all the same.
            append_quoted(out, i < book_.text_ends.size() ? book_.text(i) : "?");
        }
        else if (type == "str" || type == "inlineStr" || type == "d")
        {
            // 2024-03-10T09:30:00Z of the strict kind of files.
            append_quoted(out, value);
        }
        else if (type != "e")
        {
            const NumberFormat format =
                type.empty() || type == "n"
                    ? style < book_.formats.size() ? book_.formats[style] : NumberFormat::Number
                    : NumberFormat::Number;
            if (format == NumberFormat::Number)
                std::ranges::copy_if(value,
                                     std::back_inserter(out),
                                     [](char c) { return c > ' ' && c != '"'; });
            else
                out += date_text(std::strtod(value.c_str(), nullptr), format, book_.from_1904);
        }
    }

    CsvData read_sheet(const Sheet& sheet)
    {
        const ZipEntry* entry = zip_.find(sheet.path);
        if (!entry)
            return table_error("The sheet \"" + sheet.name + "\" is not in it: it is damaged");
        std::string xml;
        how_.go_on(0.05);
        if (!unpack(*entry, xml, wanted_bytes()))
            return failed();
        how_.go_on(0.3);

        std::string       text;   // line n is row n
        std::string       value;
        std::string       type;
        size_t            style     = 0;
        size_t            row       = 0;
        size_t            column    = 0;   // of the cell, from 1
        size_t            filled    = 0;   // cells written of the row
        bool              in_value  = false;
        size_t            rows_read = 0;
        size_t            steps     = 0;
        std::vector<bool> used;
        const size_t      most_text = xml.size() * 8 + 64 * 1024 * 1024;
        XmlReader         reader(xml);
        for (Event e = reader.next(); e != Event::End; e = reader.next())
        {
            if (e == Event::Text)
            {
                if (in_value)
                    reader.append_text(value);
                continue;
            }
            const std::string_view name = reader.name();
            if (name == "row" && e == Event::Open)
            {
                const size_t given = place_of(reader.attribute("r")).second;
                const size_t next  = given != 0 ? given : row + 1;
                if (next <= row || next > MOST_ROWS)
                    return table_error("The rows of the sheet are damaged");
                text.append(next - std::max<size_t>(row, 1), '\n');
                row    = next;
                column = 0;
                filled = 0;
                if ((++steps & 0xFFF) == 0 && !how_.go_on(0.3 + 0.4 * reader.done()))
                    return table_error("Cancelled");
            }
            else if (name == "row" && e == Event::Close)
            {
                if (filled > 0 && ++rows_read >= how_.max_rows)
                    break;
            }
            else if (name == "c" && e == Event::Open)
            {
                const size_t given = place_of(reader.attribute("r")).first;
                column             = given != 0 ? given : column + 1;
                if (row == 0 || column > MOST_COLUMNS)
                    return table_error("The cells of the sheet are damaged");
                type  = reader.attribute("t");
                style = static_cast<size_t>(std::atoi(reader.attribute("s").c_str()));
                value.clear();
            }
            else if (name == "c" && e == Event::Close)
            {
                if (value.empty() || column <= filled)
                    continue;
                text.append(column - std::max<size_t>(filled, 1), '\t');
                append_cell(text, type, style, value);
                filled = column;
                if (used.size() < column)
                    used.resize(column);
                used[column - 1] = true;
                if (text.size() > most_text)
                    return table_error("Its cells are too far apart");
            }
            // The formula (f) of a cell is not its value.
            else if (name == "v" || name == "t")
                in_value = e == Event::Open;
        }
        xml = {};
        return table_of(text, used);
    }

    CsvData table_of(const std::string& cells, const std::vector<bool>& used) const
    {
        // Only the columns with a cell, and all of them in each row: the loader looks
        // for rows of one length.
        std::vector<size_t> columns;
        for (size_t c = 0; c < used.size(); ++c)
            if (used[c])
                columns.push_back(c);
        std::string text;
        text.reserve(cells.size() + cells.size() / 4);
        for (size_t from = 0; from < cells.size(); ++from)
        {
            const size_t end = std::min(cells.find('\n', from), cells.size());
            for (size_t c = 0, n = 0; from < end; ++c)
            {
                const size_t next = std::min(cells.find('\t', from), end);
                if (n < columns.size() && columns[n] == c)
                {
                    text.append(n == 0 ? 0 : 1, '\t').append(cells, from, next - from);
                    ++n;
                }
                from = std::min(next + 1, end);
                if (from == end)
                    text.append(columns.size() - n, '\t');
            }
            text += '\n';
        }
        CsvOptions options;
        options.header_line = how_.options.header_line;
        options.separator   = '\t';
        CsvData result      = parse_csv_text(text, nullptr, how_.cancel, options);
        result.source       = CsvSource::Sheet;
        result.options      = how_.options;
        if (!result.error.empty())
            return result;

        // Columns without a name get the letter of Excel.
        result.headers.resize(result.num_cols);
        for (size_t c = 0; c < result.num_cols; ++c)
            if ((result.header_line == 0 || result.headers[c].empty()) && c < columns.size())
                result.headers[c] = "Column " + column_letters(columns[c]);
        disambiguate_headers(result.headers);
        for (auto& [number, line] : result.first_lines)
        {
            std::string shown;
            for (const char c : line)
                if (c == '\t')
                    shown += "  ";
                else if (c != '"')
                    shown += c;
            line = std::move(shown);
        }
        return result;
    }

    const TableRead& how_;
    ZipReader        zip_;
    Workbook         book_;
};

}   // namespace

CsvData read_xlsx(const std::string& path, const TableRead& how)
{
    return XlsxReader(how).read(path);
}

}   // namespace spectra
