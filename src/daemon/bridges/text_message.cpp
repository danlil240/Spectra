#include "text_message.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "core/json_read.hpp"

namespace spectra::daemon
{

namespace
{

bool is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

std::string_view trim(std::string_view s)
{
    while (!s.empty() && is_ws(s.front()))
        s.remove_prefix(1);
    while (!s.empty() && is_ws(s.back()))
        s.remove_suffix(1);
    return s;
}

// Parse a whole token as a finite double.  Accepts a leading '+'.
bool parse_number(std::string_view s, double& out)
{
    if (!s.empty() && s.front() == '+')
        s.remove_prefix(1);
    if (s.empty())
        return false;
    // strtod rather than <charconv>: Apple libc++ has no floating-point from_chars.
    // strtod also takes leading spaces and hex floats, which from_chars would reject.
    char buf[64];
    if (s.size() >= sizeof(buf) || is_ws(s.front()))
        return false;
    for (char c : s)
        if (c == 'x' || c == 'X')
            return false;
    std::memcpy(buf, s.data(), s.size());
    buf[s.size()]    = '\0';
    char*        end = nullptr;
    const double v   = std::strtod(buf, &end);
    if (end != buf + s.size() || !std::isfinite(v))
        return false;
    out = v;
    return true;
}

using Json = nlohmann::json;

bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

// Half of a surrogate pair at @p i ("\\ud83d")?  @p second: its second hex digits.
bool is_half_pair(std::string_view text, size_t i, std::string_view second)
{
    return i + 6 <= text.size() && text[i] == '\\' && text[i + 1] == 'u'
           && (text[i + 2] == 'd' || text[i + 2] == 'D')
           && second.find(text[i + 3]) != std::string_view::npos;
}

// "-007" at @p i becomes "  -7".
void blank_leading_zeros(std::string& text, size_t i)
{
    const bool negative = text[i] == '-';
    size_t     at       = i + (negative ? 1 : 0);
    while (text[at] == '0' && at + 1 < text.size() && is_digit(text[at + 1]))
        text[at++] = ' ';
    if (negative && at > i + 1)
    {
        text[i]      = ' ';
        text[at - 1] = '-';
    }
}

// What senders write and JSON does not have, as JSON of the same length: the NaN and
// Infinity of Python's json.dumps() and numbers that no double holds (no sample, as
// null), zeros in front of a number ("007", as of printf("%03d")), and a surrogate
// without its other half (U+FFFD).  Bytes that are not UTF-8
// are marked; json_restore_bytes() undoes that.
std::string to_plain_json(std::string_view datagram)
{
    std::string text = json_mark_bytes(datagram);
    // A text is no sample and has no smallest length.
    const auto blank = [&text](size_t at, size_t n)
    { text.replace(at, n, "\"\"" + std::string(n - 2, ' ')); };

    bool in_string = false;
    for (size_t i = 0; i < text.size();)
    {
        const std::string_view rest = std::string_view(text).substr(i);
        if (in_string)
        {
            size_t n = 1;
            if (rest.front() == '\\')
            {
                n = 2;
                if (is_half_pair(text, i, "89abAB") && is_half_pair(text, i + 6, "cdefCDEF"))
                    n = 12;
                else if (is_half_pair(text, i, "89abcdefABCDEF"))
                    text.replace(i, 6, "\\ufffd");
            }
            else if (rest.front() == '"')
            {
                in_string = false;
            }
            i += n;
        }
        else if (rest.front() == '-' || is_digit(rest.front()))
        {
            if (rest.starts_with("-Infinity"))
            {
                blank(i, 9);
                i += 9;
                continue;
            }
            const size_t n = std::min(rest.find_first_not_of("0123456789+-.eE"), rest.size());
            if (n > 2 && std::isinf(std::strtod(text.c_str() + i, nullptr)))
                blank(i, n);
            else
                blank_leading_zeros(text, i);
            i += n;
        }
        else
        {
            for (const std::string_view word : {"NaN", "Infinity"})
            {
                if (rest.starts_with(word))
                {
                    blank(i, word.size());
                    break;
                }
            }
            in_string = text[i] == '"' && !rest.starts_with("\"\"");
            i += text[i] == '"' && !in_string ? 2 : 1;
        }
    }
    return text;
}

// Keeps the numbers and booleans of a JSON value with their paths.
class Flattener : public nlohmann::json_sax<Json>
{
   public:
    explicit Flattener(std::vector<FlatField>& out) : out_(out) {}

    size_t error_at = 0;   // characters read up to the error
    bool   too_deep = false;

    bool null() override { return value(); }
    bool boolean(bool v) override { return sample(v ? 1.0 : 0.0); }
    bool number_integer(number_integer_t v) override { return sample(static_cast<double>(v)); }
    bool number_unsigned(number_unsigned_t v) override { return sample(static_cast<double>(v)); }
    bool number_float(number_float_t v, const string_t&) override { return sample(v); }
    bool string(string_t&) override { return value(); }
    bool binary(binary_t&) override { return false; }

    bool start_object(std::size_t) override { return open(false); }
    bool start_array(std::size_t) override { return open(true); }
    bool end_object() override { return close(); }
    bool end_array() override { return close(); }

    bool key(string_t& v) override
    {
        json_restore_bytes(v);
        enter(v.empty() ? "_" : v);
        return true;
    }

    bool parse_error(std::size_t position, const std::string&, const Json::exception&) override
    {
        error_at = position;
        return false;
    }

   private:
    struct Level
    {
        size_t path_size;   // of the path of this object or array
        bool   is_array;
        size_t next = 0;   // index of the next item
    };

    void enter(std::string_view name)
    {
        path_.resize(open_.back().path_size);
        if (!path_.empty())
            path_ += '/';
        path_ += name;
    }

    // Every value starts here.
    bool value()
    {
        if (open_.size() > MAX_JSON_DEPTH)
        {
            too_deep = true;
            return false;
        }
        if (!open_.empty() && open_.back().is_array)
            enter(std::to_string(open_.back().next++));
        return true;
    }

    bool sample(double v)
    {
        if (!value())
            return false;
        if (out_.size() < MAX_FIELDS_PER_MESSAGE)
            out_.push_back(FlatField{path_, v});
        return true;
    }

    bool open(bool is_array)
    {
        if (!value())
            return false;
        open_.push_back({path_.size(), is_array});
        return true;
    }

    bool close()
    {
        open_.pop_back();
        return true;
    }

    std::vector<FlatField>& out_;
    std::vector<Level>      open_;
    std::string             path_;
};

// An input iterator that tells how far the library has read.
class CountingIterator
{
   public:
    using iterator_category = std::input_iterator_tag;
    using value_type        = char;
    using difference_type   = std::ptrdiff_t;
    using pointer           = const char*;
    using reference         = const char&;

    CountingIterator(const char* at, const char** read_to) : at_(at), read_to_(read_to) {}

    reference         operator*() const { return *at_; }
    CountingIterator& operator++()
    {
        *read_to_ = ++at_;
        return *this;
    }
    CountingIterator operator++(int)
    {
        CountingIterator before = *this;
        ++*this;
        return before;
    }
    bool operator==(const CountingIterator& other) const { return at_ == other.at_; }

   private:
    const char*  at_;
    const char** read_to_;
};

// Reads the value at @p pos of a text from to_plain_json(), and moves @p pos past it.
bool flatten_value(std::string_view        text,
                   size_t&                 pos,
                   std::vector<FlatField>& out,
                   std::string*            error)
{
    const size_t mark    = out.size();
    const char*  read_to = text.data() + pos;
    Flattener    flattener(out);
    if (!Json::sax_parse(CountingIterator(text.data() + pos, &read_to),
                         CountingIterator(text.data() + text.size(), &read_to),
                         &flattener,
                         Json::input_format_t::json,
                         /*strict=*/false))
    {
        out.resize(mark);
        if (error)
        {
            const size_t read = static_cast<size_t>(read_to - text.data());
            *error            = flattener.too_deep
                                    ? "nesting too deep at offset " + std::to_string(read - 1)
                                    : "invalid JSON at offset " + std::to_string(pos + flattener.error_at - 1);
        }
        return false;
    }
    // The end of a number is only seen at the character after it.
    const char* first = text.data() + pos;
    while (is_ws(*first))
        ++first;
    if ((*first == '-' || is_digit(*first)) && !is_digit(read_to[-1]))
        --read_to;
    pos = static_cast<size_t>(read_to - text.data());
    return true;
}

}   // namespace

bool flatten_json(std::string_view text, std::vector<FlatField>& out, std::string* error)
{
    const std::string json = to_plain_json(text);
    const size_t      mark = out.size();
    size_t            pos  = 0;
    if (!flatten_value(json, pos, out, error))
        return false;
    if (!trim(std::string_view(json).substr(pos)).empty())
    {
        out.resize(mark);
        if (error)
            *error = "trailing data after JSON value";
        return false;
    }
    return true;
}

bool parse_csv_line(std::string_view line, std::vector<FlatField>& out)
{
    const size_t mark  = out.size();
    size_t       index = 0;
    while (true)
    {
        size_t           comma = line.find(',');
        std::string_view token = trim(line.substr(0, comma));
        if (!token.empty() && out.size() - mark < MAX_FIELDS_PER_MESSAGE)
        {
            double v  = 0.0;
            size_t eq = token.find('=');
            if (eq != std::string_view::npos)
            {
                std::string_view key = trim(token.substr(0, eq));
                if (!key.empty() && parse_number(trim(token.substr(eq + 1)), v))
                    out.push_back(FlatField{std::string(key), v});
            }
            else if (parse_number(token, v))
            {
                out.push_back(FlatField{std::to_string(index), v});
            }
        }
        ++index;
        if (comma == std::string_view::npos)
            break;
        line.remove_prefix(comma + 1);
    }
    return out.size() > mark;
}

size_t decode_text_datagram(std::string_view                     datagram,
                            std::vector<std::vector<FlatField>>& out,
                            std::string*                         error)
{
    size_t           errors = 0;
    std::string_view body   = trim(datagram);
    if (body.empty())
        return 0;

    if (body.front() == '{' || body.front() == '[')
    {
        const std::string json = to_plain_json(body);
        for (size_t pos = 0; pos < json.size();)
        {
            std::vector<FlatField> fields;
            if (!flatten_value(json, pos, fields, error))
            {
                ++errors;
                break;   // cannot resynchronise inside a broken JSON stream
            }
            if (!fields.empty())
                out.push_back(std::move(fields));
        }
        return errors;
    }

    while (!body.empty())
    {
        size_t           nl   = body.find('\n');
        std::string_view line = trim(body.substr(0, nl));
        if (!line.empty())
        {
            std::vector<FlatField> fields;
            if (parse_csv_line(line, fields))
                out.push_back(std::move(fields));
            else if (++errors == 1 && error)
                *error = "no number";
        }
        if (nl == std::string_view::npos)
            break;
        body.remove_prefix(nl + 1);
    }
    return errors;
}

}   // namespace spectra::daemon
