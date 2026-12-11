#pragma once

// Pure text matching for the Settings search box (no ImGui dependency,
// unit-tested).  A query matches a section when every whitespace-separated
// term starts a word, case-insensitively, of the section's title or keywords
// ("pal" finds "palette"; "line" does not find "timeline").

#include <cctype>
#include <string>
#include <string_view>

namespace spectra::ui::settings
{

inline std::string settings_lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// True when @p term (lower case) starts a word of @p haystack (lower case).
// Words are runs of letters and digits.
inline bool settings_word_prefix(std::string_view haystack, std::string_view term)
{
    auto is_word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    for (size_t pos = haystack.find(term); pos != std::string_view::npos;
         pos        = haystack.find(term, pos + 1))
    {
        if (pos == 0 || !is_word(haystack[pos - 1]))
            return true;
    }
    return false;
}

// True when `query` is empty or blank, or every term of it starts a word of
// `title` or `keywords` (case-insensitive).
inline bool settings_query_matches(std::string_view query,
                                   std::string_view title,
                                   std::string_view keywords)
{
    const std::string haystack = settings_lower(title) + ' ' + settings_lower(keywords);
    size_t            i        = 0;
    while (i < query.size())
    {
        while (i < query.size() && std::isspace(static_cast<unsigned char>(query[i])))
            ++i;
        size_t j = i;
        while (j < query.size() && !std::isspace(static_cast<unsigned char>(query[j])))
            ++j;
        if (j > i && !settings_word_prefix(haystack, settings_lower(query.substr(i, j - i))))
            return false;
        i = j;
    }
    return true;
}

// True when the query has at least one non-space character.
inline bool settings_query_active(std::string_view query)
{
    for (char c : query)
        if (!std::isspace(static_cast<unsigned char>(c)))
            return true;
    return false;
}

}   // namespace spectra::ui::settings
