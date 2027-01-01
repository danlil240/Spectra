#include "ui/commands/palette_field.hpp"

#include <algorithm>

#include "ui/commands/palette_signal.hpp"

namespace spectra
{

int palette_field_score(const PaletteField& field, std::string_view query)
{
    return palette_text_score(field.name, field.where + ' ' + field.keywords, query);
}

std::vector<size_t> search_palette_fields(const std::vector<PaletteField>& fields,
                                          std::string_view                 query)
{
    std::vector<size_t> found;
    if (query.find_first_not_of(" \t") == std::string_view::npos)
        return found;
    std::vector<int> scores(fields.size());
    for (size_t i = 0; i < fields.size(); ++i)
    {
        scores[i] = palette_field_score(fields[i], query);
        if (scores[i] > 0)
            found.push_back(i);
    }
    std::stable_sort(found.begin(),
                     found.end(),
                     [&](size_t a, size_t b) { return scores[a] > scores[b]; });
    return found;
}

}   // namespace spectra
