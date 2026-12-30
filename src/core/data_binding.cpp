#include "data_binding.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace spectra
{

namespace
{

bool needs_escape(unsigned char c)
{
    return c < 0x20 || c == 0x7f || c == '%' || c == '#' || c == '?' || c == '&' || c == '=';
}

std::string encode_component(std::string_view s)
{
    static constexpr char HEX[] = "0123456789ABCDEF";
    std::string           out;
    out.reserve(s.size());
    for (char ch : s)
    {
        const auto c = static_cast<unsigned char>(ch);
        if (needs_escape(c))
        {
            out += '%';
            out += HEX[c >> 4];
            out += HEX[c & 0x0f];
        }
        else
        {
            out += ch;
        }
    }
    return out;
}

int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// Percent-decodes @p s.  A '%' not followed by two hex digits is an error.
std::optional<std::string> decode_component(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] != '%')
        {
            out += s[i];
            continue;
        }
        if (i + 2 >= s.size())
            return std::nullopt;
        const int hi = hex_value(s[i + 1]);
        const int lo = hex_value(s[i + 2]);
        if (hi < 0 || lo < 0)
            return std::nullopt;
        out += static_cast<char>((hi << 4) | lo);
        i += 2;
    }
    return out;
}

bool iequals_prefix(std::string_view s, std::string_view prefix)
{
    if (s.size() < prefix.size())
        return false;
    for (size_t i = 0; i < prefix.size(); ++i)
    {
        if (std::tolower(static_cast<unsigned char>(s[i])) != prefix[i])
            return false;
    }
    return true;
}

std::optional<DataBinding> fail(std::string* error, std::string msg)
{
    if (error)
        *error = std::move(msg);
    return std::nullopt;
}

}   // namespace

const char* binding_scheme_name(BindingScheme scheme)
{
    switch (scheme)
    {
        case BindingScheme::Topic:
            return "topic";
        case BindingScheme::Csv:
            return "csv";
        case BindingScheme::Ulog:
            return "ulog";
        case BindingScheme::Log:
            return "log";
    }
    return "topic";
}

std::optional<DataBinding> parse_data_binding(std::string_view uri, std::string* error)
{
    if (uri.empty())
        return fail(error, "empty binding");

    const auto sep = uri.find("://");
    if (sep == std::string_view::npos)
        return fail(error, "missing '://' in binding '" + std::string(uri) + "'");
    const std::string_view scheme = uri.substr(0, sep + 3);
    const std::string_view rest   = uri.substr(sep + 3);

    DataBinding b;
    if (iequals_prefix(scheme, "topic://") && scheme.size() == 8)
    {
        b.scheme  = BindingScheme::Topic;
        auto name = decode_component(rest);
        if (!name)
            return fail(error, "bad percent-encoding in topic name");
        if (name->empty())
            return fail(error, "topic binding has no topic name");
        b.source = std::move(*name);
        return b;
    }

    if (iequals_prefix(scheme, "csv://") && scheme.size() == 6)
    {
        b.scheme       = BindingScheme::Csv;
        const auto pos = rest.find('#');
        if (pos == std::string_view::npos)
            return fail(error, "CSV binding needs a column: csv://<file>#<column>");
        std::string_view path  = rest.substr(0, pos);
        std::string_view query = {};
        if (const auto q = path.find('?'); q != std::string_view::npos)
        {
            query = path.substr(q + 1);
            path  = path.substr(0, q);
        }
        auto file   = decode_component(path);
        auto column = decode_component(rest.substr(pos + 1));
        if (!file || !column)
            return fail(error, "bad percent-encoding in CSV binding");
        if (file->empty())
            return fail(error, "CSV binding has no file name");
        if (column->empty())
            return fail(error, "CSV binding has an empty column name");
        b.source = std::move(*file);
        b.field  = std::move(*column);
        // Query: key=value pairs separated by '&'.  "x", "xformula", "dates", "read"
        // and "steps" are defined; unknown keys are ignored so newer files still open.
        while (!query.empty())
        {
            const auto       amp  = query.find('&');
            std::string_view pair = query.substr(0, amp);
            query = amp == std::string_view::npos ? std::string_view{} : query.substr(amp + 1);
            const auto eq = pair.find('=');
            if (eq == std::string_view::npos)
                continue;
            if (pair.substr(0, eq) == "x" || pair.substr(0, eq) == "xformula")
            {
                auto x = decode_component(pair.substr(eq + 1));
                if (!x)
                    return fail(error, "bad percent-encoding in CSV x column");
                (pair.substr(0, eq) == "x" ? b.x_field : b.x_formula) = std::move(*x);
            }
            else if (const auto dates = pair.substr(eq + 1);
                     pair.substr(0, eq) == "dates" && (dates == "dmy" || dates == "mdy"))
            {
                b.x_dates = std::string(dates);
            }
            else if (pair.substr(0, eq) == "steps" || pair.substr(0, eq) == "read")
            {
                auto text = decode_component(pair.substr(eq + 1));
                if (!text)
                    return fail(error, "bad percent-encoding in CSV binding");
                (pair.substr(0, eq) == "read" ? b.read : b.steps) = std::move(*text);
            }
        }
        return b;
    }

    const bool ulog = iequals_prefix(scheme, "ulog://") && scheme.size() == 7;
    if (ulog || (iequals_prefix(scheme, "log://") && scheme.size() == 6))
    {
        b.scheme       = ulog ? BindingScheme::Ulog : BindingScheme::Log;
        const auto dot = rest.find('.');
        if (dot == std::string_view::npos)
            return fail(error,
                        ulog ? "ULog binding needs a field: ulog://<topic>.<field>"
                             : "log binding needs a field: log://<topic>.<field>");
        static constexpr std::string_view STEPS = "?steps=";
        static constexpr std::string_view FROM  = "file=";

        std::string_view                  path  = rest.substr(dot + 1);
        std::string_view                  after = {};
        std::string_view                  from  = {};
        std::string_view                  over  = {};
        std::string_view                  depth = {};
        // The steps come first: versions that do not know "file" find them there.
        if (const auto q = path.rfind(FROM);
            q != std::string_view::npos && q > 0 && (path[q - 1] == '?' || path[q - 1] == '&'))
        {
            from = path.substr(q + FROM.size());
            path = path.substr(0, q - 1);
        }
        // Before the steps: versions that do not know "x" find no such field then, and do not
        // draw it over the time.
        if (const auto q = std::min(path.find("?x="), path.find("?z="));
            q != std::string_view::npos)
        {
            std::string_view query = path.substr(q + 1);
            path                   = path.substr(0, q);
            while (!query.empty())
            {
                const auto             amp  = query.find('&');
                const std::string_view pair = query.substr(0, amp);
                query = amp == std::string_view::npos ? std::string_view{} : query.substr(amp + 1);
                if (pair.starts_with("x="))
                {
                    over = pair.substr(2);
                    if (over.find('.') == std::string_view::npos)
                        return fail(error,
                                    "the x of a log binding needs a field: ?x=<topic>.<field>");
                }
                else if (pair.starts_with("z="))
                {
                    depth = pair.substr(2);
                    if (depth.find('.') == std::string_view::npos && depth != DataBinding::Z_TIME)
                        return fail(error,
                                    "the z of a log binding needs a field: ?z=<topic>.<field>");
                }
                else if (pair.starts_with(STEPS.substr(1)))
                    after = pair.substr(STEPS.size() - 1);
            }
        }
        else if (const auto q = path.find(STEPS); q != std::string_view::npos)
        {
            after = path.substr(q + STEPS.size());
            path  = path.substr(0, q);
        }
        auto topic = decode_component(rest.substr(0, dot));
        auto field = decode_component(path);
        auto steps = decode_component(after);
        auto file  = decode_component(from);
        // Without an x both are "", and so for z.  The time has no topic.
        const auto x_dot   = std::min(over.find('.'), over.size());
        auto       x_topic = decode_component(over.substr(0, x_dot));
        auto       x_field = decode_component(over.substr(std::min(x_dot + 1, over.size())));
        const bool z_time  = depth == DataBinding::Z_TIME;
        const auto z_dot   = std::min(depth.find('.'), depth.size());
        auto       z_topic = decode_component(z_time ? "" : depth.substr(0, z_dot));
        auto       z_field =
            decode_component(z_time ? depth : depth.substr(std::min(z_dot + 1, depth.size())));
        if (!topic || !field || !steps || !file || !x_topic || !x_field || !z_topic || !z_field)
            return fail(error, "bad percent-encoding in log binding");
        if (topic->empty() || field->empty()
            || (!over.empty() && (x_topic->empty() || x_field->empty()))
            || (!depth.empty() && !z_time && (z_topic->empty() || z_field->empty())))
            return fail(error, "log binding needs a topic and a field");
        b.source   = std::move(*topic);
        b.field    = std::move(*field);
        b.steps    = std::move(*steps);
        b.file     = std::move(*file);
        b.x_source = std::move(*x_topic);
        b.x_field  = std::move(*x_field);
        b.z_source = std::move(*z_topic);
        b.z_field  = std::move(*z_field);
        return b;
    }

    return fail(error, "unknown binding scheme '" + std::string(uri.substr(0, sep)) + "'");
}

std::string format_data_binding(const DataBinding& b)
{
    std::string out = binding_scheme_name(b.scheme);
    out += "://";
    switch (b.scheme)
    {
        case BindingScheme::Topic:
            out += encode_component(b.source);
            break;
        case BindingScheme::Csv:
        {
            out += encode_component(b.source);
            char       before = '?';
            const auto add    = [&](const char* key, const std::string& value)
            {
                if (value.empty())
                    return;
                out += before;
                out += key;
                out += encode_component(value);
                before = '&';
            };
            add("x=", b.x_field);
            add("xformula=", b.x_formula);
            if (!b.x_field.empty() || !b.x_formula.empty())
                add("dates=", b.x_dates);
            add("read=", b.read);
            add("steps=", b.steps);
            out += '#';
            out += encode_component(b.field);
            break;
        }
        case BindingScheme::Ulog:
        case BindingScheme::Log:
        {
            // The first '.' separates topic and field, so a '.' in the topic
            // name is encoded; field paths keep theirs (e.g. "q.0").
            const auto add_field = [&out](const std::string& topic, const std::string& field)
            {
                for (char c : encode_component(topic))
                {
                    if (c == '.')
                        out += "%2E";
                    else
                        out += c;
                }
                out += '.';
                out += encode_component(field);
            };
            add_field(b.source, b.field);
            char       before = '?';
            const auto next   = [&](const char* key)
            {
                out += std::exchange(before, '&');
                out += key;
            };
            if (!b.x_source.empty())
            {
                next("x=");
                add_field(b.x_source, b.x_field);
            }
            if (!b.z_source.empty())
            {
                next("z=");
                add_field(b.z_source, b.z_field);
            }
            else if (b.z_field == DataBinding::Z_TIME)
            {
                next("z=");
                out += DataBinding::Z_TIME;
            }
            if (!b.steps.empty())
            {
                next("steps=");
                out += encode_component(b.steps);
            }
            if (!b.file.empty())
            {
                next("file=");
                out += encode_component(b.file);
            }
            break;
        }
    }
    return out;
}

std::string topic_binding_uri(std::string_view topic_name)
{
    DataBinding b;
    b.scheme = BindingScheme::Topic;
    b.source = std::string(topic_name);
    return format_data_binding(b);
}

std::string csv_binding_uri(std::string_view file_name,
                            std::string_view x_column,
                            std::string_view y_column)
{
    DataBinding b;
    b.scheme  = BindingScheme::Csv;
    b.source  = std::string(file_name);
    b.field   = std::string(y_column);
    b.x_field = std::string(x_column);
    return format_data_binding(b);
}

std::string_view csv_file_name(std::string_view source)
{
    const size_t slash = source.find_last_of("/\\");
    return slash == std::string_view::npos ? source : source.substr(slash + 1);
}

std::string_view csv_file_stem(std::string_view source)
{
    const std::string_view name = csv_file_name(source);
    const size_t           dot  = name.find_last_of('.');
    return dot == std::string_view::npos || dot == 0 ? name : name.substr(0, dot);
}

bool same_csv_source(std::string_view a, std::string_view b)
{
    const std::string_view name_a = csv_file_name(a);
    const std::string_view name_b = csv_file_name(b);
    return a == b || (name_a == name_b && (name_a == a || name_b == b));
}

const std::string& binding_file(const DataBinding& binding)
{
    return binding.scheme == BindingScheme::Csv ? binding.source : binding.file;
}

std::string binding_field(const DataBinding& binding)
{
    if (binding.scheme != BindingScheme::Ulog && binding.scheme != BindingScheme::Log)
        return binding.field;
    const auto name = [&](std::string topic, const std::string& field)
    {
        if (const auto at = topic.rfind('/');
            binding.scheme == BindingScheme::Ulog && at != std::string::npos)
        {
            topic[at] = '[';
            topic += ']';
        }
        return topic + "." + field;
    };
    std::string text = name(binding.source, binding.field);
    if (!binding.x_source.empty())
        text += " over " + name(binding.x_source, binding.x_field);
    if (!binding.z_source.empty())
        text += " and " + name(binding.z_source, binding.z_field);
    else if (!binding.z_field.empty())
        text += " and the time";
    return text;
}

bool reads_file(const DataBinding& binding, std::string_view path)
{
    if (binding.scheme == BindingScheme::Csv)
        return same_csv_source(binding.source, path);
    return binding.scheme != BindingScheme::Topic && binding.file == path;
}

bool same_csv_binding(std::string_view a, std::string_view b)
{
    if (a == b)
        return true;
    // Without parsing: this runs for every series and field of the Data panel.
    static constexpr std::string_view SCHEME = "csv://";
    if (!a.starts_with(SCHEME) || !b.starts_with(SCHEME))
        return false;
    const size_t end_a = a.find_first_of("?#");
    const size_t end_b = b.find_first_of("?#");
    return end_a != std::string_view::npos && end_b != std::string_view::npos
           && a.substr(end_a) == b.substr(end_b)
           && same_csv_source(a.substr(SCHEME.size(), end_a - SCHEME.size()),
                              b.substr(SCHEME.size(), end_b - SCHEME.size()));
}

}   // namespace spectra
