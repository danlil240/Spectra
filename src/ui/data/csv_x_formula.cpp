#include "ui/data/csv_x_formula.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <limits>
#include <string_view>
#include <unordered_map>

#include "math/expression_points.hpp"

namespace spectra
{

namespace
{

// Of the file: without a column computed from them.
size_t file_columns(const CsvData& data)
{
    return std::min(data.num_cols, data.columns.size()) - (data.x_formula.empty() ? 0 : 1);
}

std::string header_name(const CsvData& data, size_t column)
{
    return column < data.headers.size() ? series_formula_name(data.headers[column]) : std::string{};
}

bool is_constant(std::string_view name)
{
    return name == "pi" || name == "e" || name == "inf" || name == "nan";
}

// "col3" is 3, anything else 0.
size_t column_number(std::string_view name)
{
    size_t number = 0;
    if (!name.starts_with("col"))
        return 0;
    const char* const last       = name.data() + name.size();
    const auto [end, conversion] = std::from_chars(name.data() + 3, last, number);
    return conversion == std::errc{} && end == last ? number : 0;
}

// The column that `name` stands for in a formula, or npos with an `error`.
size_t find_column(const CsvData&                  data,
                   const std::vector<std::string>& names,
                   const std::string&              name,
                   std::string&                    error)
{
    size_t column =
        static_cast<size_t>(std::find(names.begin(), names.end(), name) - names.begin());
    if (column == names.size())
    {
        std::string choice;
        for (size_t c = 0; c < names.size(); ++c)
            if (header_name(data, c) == name)
                choice += (choice.empty() ? "" : " or ") + names[c];
        size_t number = column_number(name);
        // Layouts of 0.9.0 and earlier do not know the names in a comment.
        if (number == 0 && name.starts_with("Column_"))
            number = data.column_before_names("Column " + name.substr(7)) + 1;
        if (!choice.empty())
            error = "More than one column is called " + name + ": write " + choice;
        else if (number == 0 || number > names.size())
            error = "No column is called '" + name + "'";
        else
            column = number - 1;
    }
    return error.empty() ? column : std::string::npos;
}

// A header written as it stands in the file ("header.stamp.sec") is no name.
std::string header_as_written(const CsvData&                  data,
                              const std::vector<std::string>& names,
                              const std::string&              formula)
{
    size_t longest = names.size();
    for (size_t c = 0; c < names.size() && c < data.headers.size(); ++c)
    {
        const std::string& header = data.headers[c];
        if (series_formula_name(header) != header && formula.find(header) != std::string::npos
            && (longest == names.size() || header.size() > data.headers[longest].size()))
            longest = c;
    }
    return longest == names.size()
               ? std::string{}
               : "Write " + names[longest] + " for the column " + data.headers[longest];
}

// "e" is 2.718 in a formula, also when a column is called so: that column is
// not meant to be left out without a word.
std::string constant_for_column(const CsvData&                  data,
                                const std::vector<std::string>& names,
                                const std::string&              formula)
{
    const auto digit = [&](size_t i)
    { return i < formula.size() && std::isdigit(static_cast<unsigned char>(formula[i])) != 0; };
    const auto letter = [&](size_t i)
    {
        return i < formula.size()
               && (std::isalpha(static_cast<unsigned char>(formula[i])) != 0 || formula[i] == '_');
    };
    for (size_t i = 0; i < formula.size();)
    {
        const size_t begin = i;
        if (formula[i] == '"' || formula[i] == '\'')   // a word of a text column
        {
            i = std::min(formula.find(formula[i], i + 1), formula.size() - 1) + 1;
            continue;
        }
        if (digit(i) || formula[i] == '.')   // a number, such as 1e9
        {
            while (digit(i) || (i < formula.size() && formula[i] == '.'))
                ++i;
            if (i < formula.size() && (formula[i] == 'e' || formula[i] == 'E'))
            {
                const bool sign =
                    i + 1 < formula.size() && (formula[i + 1] == '+' || formula[i + 1] == '-');
                if (digit(i + (sign ? 2 : 1)))
                    for (i += sign ? 2 : 1; digit(i);)
                        ++i;
            }
            continue;
        }
        if (!letter(i))
        {
            ++i;
            continue;
        }
        while (letter(i) || digit(i))
            ++i;
        const std::string word = formula.substr(begin, i - begin);
        if (!is_constant(word))
            continue;
        for (size_t c = 0; c < names.size(); ++c)
            if (header_name(data, c) == word)
                return word + " is a number in formulas: write " + names[c] + " for the column "
                       + data.header(c);
    }
    return {};
}

// ─── Names of time columns ──────────────────────────────────────────────────

template <size_t N>
bool is_one_of(std::string_view word, const std::array<std::string_view, N>& words)
{
    return std::find(words.begin(), words.end(), word) != words.end();
}

constexpr std::array<std::string_view, 5> SECONDS = {"sec", "secs", "second", "seconds", "s"};
constexpr std::array<std::string_view, 8> MILLI =
    {"ms", "msec", "msecs", "millis", "millisec", "millisecs", "millisecond", "milliseconds"};
constexpr std::array<std::string_view, 8> MICRO =
    {"us", "usec", "usecs", "micros", "microsec", "microsecs", "microsecond", "microseconds"};
constexpr std::array<std::string_view, 8> NANO =
    {"ns", "nsec", "nsecs", "nanos", "nanosec", "nanosecs", "nanosecond", "nanoseconds"};

// "header_stamp_nanosec" is "header_stamp" and "nanosec".
struct TimeName
{
    std::string stamp;
    std::string word;
};

TimeName time_name(const CsvData& data, size_t column)
{
    std::string name = header_name(data, column);
    std::transform(name.begin(),
                   name.end(),
                   name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const size_t cut = name.rfind('_');
    if (cut == std::string::npos)
        return {{}, name};
    return {name.substr(0, cut), name.substr(cut + 1)};
}

std::optional<CsvFractionUnit> named_unit(std::string_view word)
{
    if (is_one_of(word, MILLI))
        return CsvFractionUnit::Milliseconds;
    if (is_one_of(word, MICRO))
        return CsvFractionUnit::Microseconds;
    if (is_one_of(word, NANO))
        return CsvFractionUnit::Nanoseconds;
    return std::nullopt;
}

double largest_value(const CsvData& data, size_t column)
{
    double largest = 0.0;
    if (column < data.columns.size())
        for (const double v : data.columns[column])
            if (std::isfinite(v))
                largest = std::max(largest, std::abs(v));
    return largest;
}

double per_second(CsvFractionUnit unit)
{
    switch (unit)
    {
        case CsvFractionUnit::Seconds:
            break;
        case CsvFractionUnit::Milliseconds:
            return 1e3;
        case CsvFractionUnit::Microseconds:
            return 1e6;
        case CsvFractionUnit::Nanoseconds:
            return 1e9;
    }
    return 1.0;
}

}   // namespace

std::vector<std::string> csv_formula_names(const CsvData& data)
{
    std::vector<std::string> headers(file_columns(data));
    for (size_t c = 0; c < headers.size(); ++c)
        headers[c] = header_name(data, c);

    std::unordered_map<std::string_view, size_t> uses;
    for (const std::string& name : headers)
        ++uses[name];
    const auto usable = [&](const std::string& name)
    { return !name.empty() && !is_constant(name) && uses[name] == 1; };
    std::vector<std::string> names = headers;
    for (size_t c = 0; c < names.size(); ++c)
    {
        if (usable(headers[c]))
            continue;
        names[c] = "col" + std::to_string(c + 1);
        while (uses.contains(names[c]))
            names[c] += '_';
    }
    return names;
}

CsvFormula::CsvFormula(const CsvData& data, const std::string& formula, CsvNewWord new_word)
    : data_(&data)
{
    if (std::all_of(formula.begin(),
                    formula.end(),
                    [](unsigned char c) { return std::isspace(c) != 0; }))
    {
        error_ = "Type a formula, or choose columns from the list";
        return;
    }
    const std::vector<std::string> names = csv_formula_names(data);
    CompileOptions                 options;
    options.plain_names          = true;
    options.state_names          = true;
    const CompileResult compiled = engine_.compile(formula, options);
    error_                       = compiled.error;
    if (compiled.ok)
    {
        for (const std::string& name : engine_.variables())
        {
            columns_.push_back(find_column(data, names, name, error_));
            if (!error_.empty())
                break;
        }
        if (error_.empty() && columns_.empty())
            error_ = "The formula names no column";
        else if (error_.empty())
            error_ = constant_for_column(data, names, formula);
        if (error_.empty() && engine_.is_stateful())
            error_ = "deriv, mean and others that look back need a time, which X is";
        if (error_.empty())
            error_ = bind_words(new_word);
    }
    if (error_.empty())
    {
        cells_.resize(columns_.size());
        is_datetime_ = gives_dates();
        return;
    }
    columns_.clear();
    if (std::string hint = header_as_written(data, names, formula); !hint.empty())
        error_ = std::move(hint);
}

// Text columns have the index of a word in their cells: gives the engine that of each
// word it compares with.  Returns what does not fit.
std::string CsvFormula::bind_words(CsvNewWord new_word)
{
    const std::vector<std::string>&       names = engine_.variables();
    std::vector<std::vector<std::string>> words(names.size());
    for (size_t v = 0; v < names.size(); ++v)
    {
        const size_t c = columns_[v];
        if (data_->plottable(c))
            continue;
        if (engine_.read_as_number(v))
            return data_->header(c) + " is a text column"
                   + (data_->has_states(c) ? ": compare it with a word, as in " + names[v]
                                                 + " == \"" + data_->column_words[c].front() + "\""
                                           : "");
        if (data_->has_states(c))
            words[v] = data_->column_words[c];
        else if (data_->holds_words(c))
            return data_->header(c) + ": " + data_->blocked_reason(c);
        if (new_word == CsvNewWord::MayCome)
            for (const StateTest& test : engine_.state_tests())
                if (test.variable == names[v]
                    && std::ranges::find(words[v], test.state) == words[v].end())
                    words[v].push_back(test.state);
    }
    return bind_states(engine_,
                       [&](size_t v)
                       { return data_->plottable(columns_[v]) ? nullptr : &words[v]; });
}

bool CsvFormula::gives_dates()
{
    std::vector<size_t> dates;
    for (const size_t c : columns_)
        if (data_->is_datetime(c))
            dates.push_back(c);
    if (dates.empty())
        return false;
    // Told by the first row that has an x: it is a date when it moves with the
    // dates that are read, and is near the latest of them.
    static constexpr double HOUR = 3600.0;
    static constexpr double DAY  = 86400.0;
    for (size_t row = 0; row < data_->num_rows; ++row)
    {
        const double x = at(row);
        if (std::isnan(x))
            continue;
        double latest = data_->columns[dates.front()][row];
        for (const size_t c : dates)
            latest = std::max(latest, data_->columns[c][row]);
        // A time of day is less than a day: next to a date it is added to it.
        const bool   only_times = latest < DAY;
        const double step       = only_times ? HOUR : DAY;
        for (size_t i = 0; i < columns_.size(); ++i)
            if (data_->is_datetime(columns_[i]) && (only_times || cells_[i] >= DAY))
                cells_[i] += step;
        const double moved = engine_.evaluate_values(cells_, 0.0) - x;
        return std::abs(moved - step) < 1e-3
               && std::abs(x - latest) <= std::max(std::abs(latest) / 2.0, DAY);
    }
    return false;   // no x in any row
}

double CsvFormula::at(size_t row)
{
    static constexpr double NONE = std::numeric_limits<double>::quiet_NaN();
    if (!error_.empty())
        return NONE;
    for (size_t i = 0; i < columns_.size(); ++i)
    {
        const std::vector<double>& column = data_->columns[columns_[i]];
        // Whatever the formula makes of a missing value: the row has no x.
        if (row >= column.size() || std::isnan(column[row]))
            return NONE;
        cells_[i] = column[row];
    }
    const double x = engine_.evaluate_values(cells_, 0.0);
    return std::isfinite(x) ? x : NONE;
}

std::vector<double> CsvFormula::values()
{
    std::vector<double> out(error_.empty() ? data_->num_rows : 0);
    for (size_t row = 0; row < out.size(); ++row)
        out[row] = at(row);
    return out;
}

CsvData csv_with_formula_dates(CsvData data, const std::string& formula, CsvDateOrder order)
{
    std::vector<size_t> dates = CsvFormula(data, formula, CsvNewWord::MayCome).columns();
    std::erase_if(dates, [&](size_t c) { return !data.ambiguous_date(c); });
    if (order == CsvDateOrder::None)
    {
        const bool day_first =
            std::any_of(dates.begin(),
                        dates.end(),
                        [&](size_t c) { return data.date_order(c) == CsvDateOrder::DayFirst; });
        order = day_first ? CsvDateOrder::DayFirst : CsvDateOrder::MonthFirst;
    }
    for (const size_t c : dates)
        data = csv_with_date_order(std::move(data), c, order);
    return data;
}

CsvData csv_with_x_formula(CsvData            data,
                           const std::string& formula,
                           const std::string& label,
                           std::string*       error,
                           CsvNewWord         new_word)
{
    data                       = csv_with_formula_dates(std::move(data), formula);
    const size_t        column = file_columns(data);
    std::vector<double> x;
    bool                dates = false;
    CsvDateOrder        order = CsvDateOrder::None;   // of dates that read both ways
    {
        CsvFormula computed(data, formula, new_word);
        if (error)
            *error = computed.error();
        if (!computed.error().empty())
            return data;
        x     = computed.values();
        dates = computed.is_datetime();
        for (size_t c : computed.columns())
            if (order == CsvDateOrder::None && data.ambiguous_date(c))
                order = data.date_order(c);
    }
    data.num_cols = column + 1;
    data.headers.resize(column);
    data.headers.push_back(label.empty() ? formula : label);
    data.columns.resize(column);
    data.columns.push_back(std::move(x));
    data.column_is_datetime.resize(column);
    data.column_is_datetime.push_back(dates ? 1 : 0);
    data.column_date_order.resize(column);
    data.column_date_order.push_back(order);
    data.column_date_ambiguous.resize(column);
    data.column_date_ambiguous.push_back(order != CsvDateOrder::None ? 1 : 0);
    data.column_is_text.resize(column);
    data.column_is_text.push_back(0);
    data.x_formula = formula;
    return data;
}

std::optional<CsvSecondsFraction> find_seconds_fraction(const CsvData& data)
{
    const size_t          n = file_columns(data);
    std::vector<TimeName> names;
    for (size_t c = 0; c < n; ++c)
        names.push_back(data.plottable(c) ? time_name(data, c) : TimeName{});

    for (size_t f = 0; f < n; ++f)
    {
        const auto unit = named_unit(names[f].word);
        // A second or more is no fraction: "t_ms" can be all of the time.
        if (!unit || largest_value(data, f) >= per_second(*unit))
            continue;
        // The seconds of the same stamp, else the only ones there are.
        size_t same  = n;
        size_t other = n;
        size_t count = 0;
        for (size_t c = 0; c < n; ++c)
        {
            if (!is_one_of(names[c].word, SECONDS))
                continue;
            if (same == n && names[c].stamp == names[f].stamp)
                same = c;
            // "speed_m_s" is no time.
            if (names[c].word != "s")
            {
                other = c;
                ++count;
            }
        }
        const size_t seconds = same < n ? same : count == 1 ? other : n;
        if (seconds < n)
            return CsvSecondsFraction{static_cast<int>(seconds), static_cast<int>(f), *unit};
    }
    return std::nullopt;
}

CsvFractionUnit guess_fraction_unit(const CsvData& data, size_t column)
{
    if (const auto unit = named_unit(time_name(data, column).word))
        return *unit;
    const double largest = largest_value(data, column);
    if (largest > 0.0 && largest < 1.0)
        return CsvFractionUnit::Seconds;
    if (largest > 0.0 && largest < 1e3)
        return CsvFractionUnit::Milliseconds;
    if (largest > 0.0 && largest < 1e6)
        return CsvFractionUnit::Microseconds;
    return CsvFractionUnit::Nanoseconds;
}

std::string seconds_fraction_formula(const CsvData& data, const CsvSecondsFraction& columns)
{
    const std::vector<std::string> names = csv_formula_names(data);
    const auto                     name  = [&](int column)
    {
        return column >= 0 && static_cast<size_t>(column) < names.size()
                   ? names[static_cast<size_t>(column)]
                   : std::string{};
    };
    const std::string sum = name(columns.seconds) + " + " + name(columns.fraction);
    switch (columns.unit)
    {
        case CsvFractionUnit::Seconds:
            break;
        case CsvFractionUnit::Milliseconds:
            return sum + " / 1e3";
        case CsvFractionUnit::Microseconds:
            return sum + " / 1e6";
        case CsvFractionUnit::Nanoseconds:
            return sum + " / 1e9";
    }
    return sum;
}

}   // namespace spectra
