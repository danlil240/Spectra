#include "ui/commands/palette_signal.hpp"

#include <algorithm>
#include <cctype>
#include <numeric>

namespace spectra
{

namespace
{

std::string lower_copy(std::string_view in)
{
    std::string out(in);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool is_space(char c)
{
    return std::isspace(static_cast<unsigned char>(c)) != 0;
}

std::string_view trimmed(std::string_view t)
{
    while (!t.empty() && is_space(t.front()))
        t.remove_prefix(1);
    while (!t.empty() && is_space(t.back()))
        t.remove_suffix(1);
    return t;
}

bool starts_word(std::string_view text, std::string_view word)
{
    for (size_t pos = text.find(word); pos != std::string_view::npos;
         pos        = text.find(word, pos + 1))
    {
        if (pos == 0 || std::isalnum(static_cast<unsigned char>(text[pos - 1])) == 0)
            return true;
    }
    return false;
}

// `query` is lower case and trimmed.
int score_lower(std::string_view shown, std::string_view context, std::string_view query)
{
    if (query.empty())
        return 1;
    const std::string name = lower_copy(shown);
    // The last part is what people call it: "roll" of "attitude/roll".
    const size_t           slash = name.rfind('/');
    const std::string_view leaf  = slash == std::string::npos
                                       ? std::string_view(name)
                                       : std::string_view(name).substr(slash + 1);

    if (name == query || leaf == query)
        return 140;
    if (name.starts_with(query) || leaf.starts_with(query))
        return 120;
    if (starts_word(name, query))
        return 110;
    if (name.find(query) != std::string::npos)
        return 90;

    const std::string whole = lower_copy(context) + "/" + name;
    bool              words = true;
    for (size_t i = 0; i < query.size();)
    {
        size_t j = i;
        while (j < query.size() && !is_space(query[j]))
            ++j;
        const std::string_view term = query.substr(i, j - i);
        if (whole.find(term) == std::string::npos)
            return 0;
        words = words && starts_word(whole, term);
        while (j < query.size() && is_space(query[j]))
            ++j;
        i = j;
    }
    return words ? 70 : 55;
}

}   // namespace

int palette_signal_score(const PaletteSignal& signal, std::string_view query)
{
    return palette_text_score(signal.name, signal.source, query);
}

int palette_text_score(std::string_view name, std::string_view context, std::string_view query)
{
    const std::string lower = lower_copy(query);
    return score_lower(name, context, trimmed(lower));
}

std::vector<size_t> search_palette_signals(const std::vector<PaletteSignal>& signals,
                                           std::string_view                  query)
{
    const std::string      lower = lower_copy(query);
    const std::string_view q     = trimmed(lower);

    std::vector<size_t> found;
    if (q.empty())
    {
        found.resize(signals.size());
        std::iota(found.begin(), found.end(), size_t{0});
        return found;
    }
    std::vector<int> scores(signals.size());
    for (size_t i = 0; i < signals.size(); ++i)
    {
        scores[i] = score_lower(signals[i].name, signals[i].source, q);
        if (scores[i] > 0)
            found.push_back(i);
    }
    std::stable_sort(found.begin(),
                     found.end(),
                     [&](size_t a, size_t b)
                     {
                         // One that cannot be plotted comes after those that can.
                         const bool a_off = !signals[a].disabled.empty();
                         const bool b_off = !signals[b].disabled.empty();
                         if (scores[a] != scores[b])
                             return scores[a] > scores[b];
                         if (a_off != b_off)
                             return b_off;
                         return signals[a].name.size() < signals[b].name.size();
                     });
    return found;
}

}   // namespace spectra
