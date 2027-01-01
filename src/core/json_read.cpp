#include "core/json_read.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <deque>
#include <locale>
#include <sstream>

#include "core/utf8.hpp"

namespace spectra
{

namespace
{

using Json = nlohmann::ordered_json;   // members() in the order of the text

// dump() of the library calls itself for each level.
constexpr size_t MAX_DEPTH = 512;

// Stands for a NaN or an infinity in a mended text: U+10FE00, which no text uses,
// and the name of the number.  restore() undoes it.
constexpr std::string_view NUMBER_MARK = "\xF4\x8F\xB8\x80";

// A byte that is not UTF-8 as a code point that no text uses: U+10FF00 + the byte.
void append_byte_mark(std::string& out, unsigned char byte)
{
    out += "\xF4\x8F";
    out += static_cast<char>(0xBC | (byte >> 6));
    out += static_cast<char>(0x80 | (byte & 0x3F));
}

// Builds the value of a text.  Unlike the library's own reader it has a limit for
// the nesting, and of two members with the same key the first one counts.
class Builder : public nlohmann::json_sax<Json>
{
   public:
    Json root;
    bool failed = false;

    bool null() override { return add(nullptr); }
    bool boolean(bool v) override { return add(v); }
    bool number_integer(number_integer_t v) override { return add(v); }
    bool number_unsigned(number_unsigned_t v) override { return add(v); }
    bool number_float(number_float_t v, const string_t&) override { return add(v); }
    bool string(string_t& v) override { return add(std::move(v)); }
    bool binary(binary_t&) override { return false; }

    bool start_object(std::size_t) override { return open(Json::object()); }
    bool start_array(std::size_t) override { return open(Json::array()); }
    bool end_object() override { return close(); }
    bool end_array() override { return close(); }

    bool key(string_t& v) override
    {
        key_ = std::move(v);
        return true;
    }

    bool parse_error(std::size_t, const std::string&, const Json::exception&) override
    {
        failed = true;
        return false;
    }

   private:
    Json* place(Json&& v)
    {
        if (open_.empty())
        {
            root = std::move(v);
            return &root;
        }
        Json* in = open_.back();
        if (!in)
            return nullptr;   // inside a member that does not count
        if (in->is_array())
        {
            in->push_back(std::move(v));
            return &in->back();
        }
        if (in->contains(key_))
            return nullptr;
        return &(in->operator[](key_) = std::move(v));
    }

    bool add(Json v)
    {
        place(std::move(v));
        return true;
    }

    bool open(Json v)
    {
        if (open_.size() >= MAX_DEPTH)
        {
            failed = true;
            return false;
        }
        open_.push_back(place(std::move(v)));
        return true;
    }

    bool close()
    {
        open_.pop_back();
        return true;
    }

    std::vector<Json*> open_;
    std::string        key_;
};

bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

bool is_hex4(std::string_view s, size_t i)
{
    return i + 4 <= s.size()
           && std::all_of(s.begin() + static_cast<std::ptrdiff_t>(i),
                          s.begin() + static_cast<std::ptrdiff_t>(i) + 4,
                          [](unsigned char c) { return std::isxdigit(c) != 0; });
}

// Puts a damaged text right, token by token: each string and number in the form
// that JSON has for it, and the commas and closing brackets that are missing.
class Mender
{
   public:
    Mender(std::string_view text, const JsonReadOptions& options) : in_(text), options_(options) {}

    std::string run(bool& complete)
    {
        while (pos_ < in_.size() && !done_)
            token();
        const bool only_space =
            std::all_of(in_.begin() + static_cast<std::ptrdiff_t>(pos_), in_.end(), is_space);
        complete = complete_ && done_ && only_space;
        if (!open_.empty())
            finish();
        return std::move(out_);
    }

   private:
    struct Level
    {
        char                       type  = '{';     // or '['
        size_t                     start = 0;       // in out_, before its comma and key
        bool                       used  = false;   // has an item
        std::optional<std::string> key;             // waits for its value, as JSON text
    };

    bool needs_key() const
    {
        return !open_.empty() && open_.back().type == '{' && !open_.back().key;
    }

    void token()
    {
        const char c = in_[pos_];
        if (c == '"')
        {
            string();
            return;
        }
        if (c == '{' || c == '[')
        {
            const size_t start = out_.size();
            begin_value();
            open_.push_back(Level{.type = c, .start = start, .used = false, .key = {}});
            out_ += c;
        }
        else if (c == '}' || c == ']')
        {
            if (!open_.empty())
            {
                complete_ = complete_ && (c == '}') == (open_.back().type == '{');
                close();
                done_ = open_.empty();
            }
        }
        else if (c == ',')
        {
            if (!open_.empty())
                open_.back().key.reset();   // {"a":, "b": 1}
        }
        else if (!is_space(c) && c != ':')
        {
            word();
            return;
        }
        ++pos_;
    }

    // The comma and the key before a value.
    void begin_value()
    {
        if (open_.empty())
            return;
        Level& level = open_.back();
        if (level.used)
            out_ += ',';
        level.used = true;
        if (level.type == '{')
            out_ += level.key.value_or("\"\"") + ':';   // none: a key without quotes
        level.key.reset();
    }

    void close()
    {
        out_ += open_.back().type == '{' ? '}' : ']';
        open_.pop_back();
    }

    // The text ends before its brackets do.
    void finish()
    {
        for (size_t i = 1; i < open_.size(); ++i)
        {
            if (options_.drop_unfinished || open_[i - 1].type == '[')
            {
                out_.resize(open_[i].start);
                open_.resize(i);
                break;
            }
        }
        while (!open_.empty())
            close();
    }

    void string()
    {
        std::string text = "\"";
        size_t      i    = pos_ + 1;
        while (i < in_.size() && in_[i] != '"' && !(in_[i] == '\n' && member_follows(i + 1)))
            i = character(text, i);
        const bool ended = i < in_.size() && in_[i] == '"';
        if (!ended && i < in_.size())   // the comma after the missing quote
            text = text.substr(0, text.ends_with("\\u000d") ? text.size() - 6 : text.size());
        if (!ended && i < in_.size() && text.ends_with(','))
            text.pop_back();
        text += '"';
        pos_      = std::min(ended ? i + 1 : i, in_.size());
        complete_ = complete_ && ended && !open_.empty();

        if (!needs_key())
        {
            if (!open_.empty())
            {
                begin_value();
                out_ += text;
            }
            return;
        }
        // Without a ':' or a value behind it, it is a stray text.
        i = skip_space(pos_);
        if (ended && i < in_.size() && !key_at(i)
            && std::string_view(":[{\"-0123456789").find(in_[i]) != std::string_view::npos)
            open_.back().key = std::move(text);
    }

    size_t skip_space(size_t i) const
    {
        while (i < in_.size() && is_space(in_[i]))
            ++i;
        return i;
    }

    // The line at @p i starts with a key: the text on the line before it has lost its end quote.
    bool member_follows(size_t i) const { return key_at(skip_space(i)); }

    bool key_at(size_t i) const
    {
        if (i >= in_.size() || in_[i] != '"')
            return false;
        const size_t end = in_.find_first_of("\"\n", i + 1);
        if (end == std::string_view::npos || in_[end] != '"')
            return false;
        i = skip_space(end + 1);
        return i < in_.size() && in_[i] == ':';
    }

    // Appends the character of a string at @p i, returns where the next one is.
    size_t character(std::string& text, size_t i) const
    {
        const auto c = static_cast<unsigned char>(in_[i]);
        if (c == '\\')
        {
            if (i + 1 >= in_.size())
            {
                text += "\\\\";
                return i + 1;
            }
            const char e = in_[i + 1];
            if (std::string_view("\"\\/bfnrt").find(e) != std::string_view::npos)
            {
                text += in_.substr(i, 2);
                return i + 2;
            }
            if (e == 'u' && is_hex4(in_, i + 2))
                return code_unit(text, i);
            if (options_.keep_unknown_escapes)
                text += "\\\\";
            return i + 1;
        }
        if (c < 0x20)
        {
            constexpr std::string_view HEX = "0123456789abcdef";
            text += "\\u00";
            text += HEX[c >> 4];
            text += HEX[c & 0xF];
            return i + 1;
        }
        const size_t n = utf8_sequence_length(in_, i);
        if (n == 0)
            append_byte_mark(text, c);
        else
            text += in_.substr(i, n);
        return i + std::max<size_t>(n, 1);
    }

    // \uXXXX: half of a pair without the other half becomes U+FFFD.
    size_t code_unit(std::string& text, size_t i) const
    {
        const auto is_half = [&](size_t at, std::string_view second_digit)
        {
            return in_.substr(at, 2) == "\\u" && is_hex4(in_, at + 2)
                   && (in_[at + 2] == 'd' || in_[at + 2] == 'D')
                   && second_digit.find(in_[at + 3]) != std::string_view::npos;
        };
        constexpr std::string_view HIGH = "89abAB";
        constexpr std::string_view LOW  = "cdefCDEF";
        if (is_half(i, HIGH) && is_half(i + 6, LOW))
        {
            text += in_.substr(i, 12);
            return i + 12;
        }
        if (is_half(i, HIGH) || is_half(i, LOW))
            text += "\\ufffd";
        else
            text += in_.substr(i, 6);
        return i + 6;
    }

    // true, false, null, a number, or what is none of these.
    void word()
    {
        const size_t start = pos_;
        while (pos_ < in_.size() && !is_space(in_[pos_])
               && std::string_view(",:{}[]\"").find(in_[pos_]) == std::string_view::npos)
            ++pos_;
        if (open_.empty() || needs_key())
            return;
        begin_value();
        const std::string_view word = in_.substr(start, pos_ - start);
        for (const std::string_view literal : {"true", "false"})
        {
            if (word.starts_with(literal))
            {
                out_ += literal;
                return;
            }
        }
        out_ += number(word);
    }

    // The number that @p word starts with, as JSON text: "+.5" is 0.5, "007" is 7.
    static std::string number(std::string_view word)
    {
        size_t     i      = 0;
        const bool minus  = word.starts_with('-');
        const auto digits = [&]
        {
            const size_t from = i;
            while (i < word.size() && is_digit(word[i]))
                ++i;
            return word.substr(from, i - from);
        };
        if (minus || word.starts_with('+'))
            ++i;

        std::string name(word.substr(i, 3));
        std::transform(name.begin(),
                       name.end(),
                       name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "nan" || name == "inf")
            return '"' + std::string(NUMBER_MARK) + (minus ? "-" : "") + name + '"';

        std::string_view whole = digits();
        std::string_view fraction;
        if (i < word.size() && word[i] == '.')
        {
            ++i;
            fraction = digits();
        }
        if (whole.empty() && fraction.empty())
            return "null";
        whole.remove_prefix(std::min(whole.find_first_not_of('0'), whole.size()));
        std::string out = minus ? "-" : "";
        out += whole.empty() ? "0" : whole;
        if (!fraction.empty())
            (out += '.') += fraction;
        if (i < word.size() && (word[i] == 'e' || word[i] == 'E'))
        {
            ++i;
            std::string power = "e";
            if (i < word.size() && (word[i] == '-' || word[i] == '+'))
                power += word[i++];
            if (const std::string_view exponent = digits(); !exponent.empty())
                (out += power) += exponent;
        }
        // One that no double holds ends the library's reading.
        std::istringstream in(out);
        in.imbue(std::locale::classic());
        double v = 0.0;
        in >> v;
        return in.fail() || !std::isfinite(v) ? '"' + out + '"' : out;
    }

    std::string_view   in_;
    JsonReadOptions    options_;
    std::string        out_;
    std::vector<Level> open_;
    size_t             pos_      = 0;
    bool               done_     = false;
    bool               complete_ = true;
};

// Puts back what the mender wrote stand-ins for.
void restore(Json& root)
{
    std::vector<Json*> todo{&root};
    while (!todo.empty())
    {
        Json& v = *todo.back();
        todo.pop_back();
        if (v.is_string())
        {
            auto& s = v.get_ref<std::string&>();
            if (s.starts_with(NUMBER_MARK))
            {
                const std::string_view name = std::string_view(s).substr(NUMBER_MARK.size());
                constexpr double       INF  = std::numeric_limits<double>::infinity();
                v = name.ends_with("nan") ? std::numeric_limits<double>::quiet_NaN()
                    : name == "-inf"      ? -INF
                                          : INF;
            }
            else
            {
                json_restore_bytes(s);
            }
        }
        else if (v.is_structured())
        {
            for (Json& item : v)
                todo.push_back(&item);
        }
    }
}

const Json& as_json(const std::shared_ptr<const void>& node)
{
    static const Json none;
    return node ? *static_cast<const Json*>(node.get()) : none;
}

}   // namespace

std::string json_mark_bytes(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();)
    {
        const size_t n = utf8_sequence_length(text, i);
        if (n == 0)
            append_byte_mark(out, static_cast<unsigned char>(text[i]));
        else
            out += text.substr(i, n);
        i += std::max<size_t>(n, 1);
    }
    return out;
}

void json_restore_bytes(std::string& text)
{
    size_t to = 0;
    for (size_t i = 0; i < text.size(); ++to)
    {
        const auto at = [&](size_t k) { return static_cast<unsigned char>(text[i + k]); };
        if (i + 3 < text.size() && at(0) == 0xF4 && at(1) == 0x8F && (at(2) & 0xFE) == 0xBE)
        {
            text[to] = static_cast<char>(((at(2) & 0x03) << 6) | (at(3) & 0x3F));
            i += 4;
        }
        else
        {
            text[to] = text[i++];
        }
    }
    text.resize(to);
}

JsonValue read_json(std::string_view text, const JsonReadOptions& options, bool* complete)
{
    Builder valid;
    Json::sax_parse(text.begin(), text.end(), &valid);
    if (!valid.failed)
    {
        if (complete)
            *complete = true;
        auto root = std::make_shared<const Json>(std::move(valid.root));
        return JsonValue(std::shared_ptr<const void>(std::move(root)));
    }

    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3);
    bool              whole  = false;
    const std::string mended = Mender(text, options).run(whole);
    if (complete)
        *complete = whole;
    Builder built;
    Json::sax_parse(mended, &built);
    if (built.failed)
        return {};
    restore(built.root);
    auto root = std::make_shared<const Json>(std::move(built.root));
    return JsonValue(std::shared_ptr<const void>(std::move(root)));
}

bool JsonValue::is_null() const
{
    return node_ && as_json(node_).is_null();
}

bool JsonValue::is_object() const
{
    return as_json(node_).is_object();
}

bool JsonValue::is_array() const
{
    return as_json(node_).is_array();
}

bool JsonValue::is_string() const
{
    return as_json(node_).is_string();
}

std::optional<bool> JsonValue::boolean() const
{
    const Json& v = as_json(node_);
    return v.is_boolean() ? std::optional(v.get<bool>()) : std::nullopt;
}

std::optional<double> JsonValue::number() const
{
    const Json& v = as_json(node_);
    return v.is_number() ? std::optional(v.get<double>()) : std::nullopt;
}

std::optional<std::string> JsonValue::string() const
{
    const Json& v = as_json(node_);
    return v.is_string() ? std::optional(v.get<std::string>()) : std::nullopt;
}

std::optional<uint64_t> JsonValue::unsigned_integer() const
{
    const Json& v = as_json(node_);
    return v.is_number_unsigned() ? std::optional(v.get<uint64_t>()) : std::nullopt;
}

std::optional<int64_t> JsonValue::signed_integer() const
{
    const Json& v = as_json(node_);
    if (!v.is_number_integer()
        || (v.is_number_unsigned()
            && v.get<uint64_t>() > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())))
        return std::nullopt;
    return v.get<int64_t>();
}

std::string JsonValue::dump() const
{
    return as_json(node_).dump(-1, ' ', false, Json::error_handler_t::replace);
}

JsonValue JsonValue::member(std::string_view key) const
{
    const Json& v = as_json(node_);
    if (!v.is_object())
        return {};
    const auto it = v.find(key);
    return it == v.end() ? JsonValue{} : JsonValue(std::shared_ptr<const void>(node_, &*it));
}

JsonValue JsonValue::find(std::string_view key) const
{
    std::deque<const Json*> level{&as_json(node_)};
    while (!level.empty())
    {
        const Json& v = *level.front();
        level.pop_front();
        if (v.is_object())
        {
            if (const auto it = v.find(key); it != v.end())
                return JsonValue(std::shared_ptr<const void>(node_, &*it));
        }
        if (v.is_structured())
        {
            for (const Json& item : v)
                if (item.is_structured())
                    level.push_back(&item);
        }
    }
    return {};
}

std::vector<JsonValue> JsonValue::items() const
{
    std::vector<JsonValue> out;
    const Json&            v = as_json(node_);
    if (!v.is_array())
        return out;
    out.reserve(v.size());
    for (const Json& item : v)
        out.push_back(JsonValue(std::shared_ptr<const void>(node_, &item)));
    return out;
}

std::vector<std::pair<std::string, JsonValue>> JsonValue::members() const
{
    std::vector<std::pair<std::string, JsonValue>> out;
    const Json&                                    v = as_json(node_);
    if (!v.is_object())
        return out;
    for (const auto& [key, item] : v.items())
    {
        std::string name = key;
        json_restore_bytes(name);
        out.emplace_back(std::move(name), JsonValue(std::shared_ptr<const void>(node_, &item)));
    }
    return out;
}

std::string JsonValue::text(std::string_view key, std::string_view fallback) const
{
    return find(key).string().value_or(std::string(fallback));
}

double JsonValue::number(std::string_view key, double fallback) const
{
    const double v = find(key).number().value_or(fallback);
    return std::isfinite(v) ? v : fallback;
}

bool JsonValue::flag(std::string_view key, bool fallback) const
{
    return find(key).boolean().value_or(fallback);
}

std::vector<std::string> JsonValue::texts(std::string_view key) const
{
    std::vector<std::string> out;
    for (const JsonValue& item : find(key).items())
        if (std::optional<std::string> s = item.string())
            out.push_back(std::move(*s));
    return out;
}

std::vector<JsonValue> JsonValue::objects(std::string_view key) const
{
    std::vector<JsonValue> out = find(key).items();
    std::erase_if(out, [](const JsonValue& item) { return !item.is_object(); });
    return out;
}

}   // namespace spectra
