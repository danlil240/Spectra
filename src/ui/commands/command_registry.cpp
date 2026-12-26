#include "command_registry.hpp"

#include <algorithm>
#include <string_view>
#include <cctype>

#include "ui/native_dialog_policy.hpp"
#include "ui/ui_interaction_log.hpp"

namespace spectra
{

namespace
{

bool is_automation_side_effect_command(const std::string& id)
{
    // (Export Accessible HTML Table and Sonify ask for a path like every
    // other export, so they run here too.)
    static constexpr const char* kBlocked[] = {
        "help.show",
    };
    for (const char* blocked : kBlocked)
    {
        if (id == blocked)
            return true;
    }
    return false;
}

}   // namespace

// ─── Registration ────────────────────────────────────────────────────────────

void CommandRegistry::register_command(Command cmd)
{
    std::lock_guard lock(mutex_);
    commands_[cmd.id] = std::move(cmd);
}

void CommandRegistry::register_command(const std::string&    id,
                                       const std::string&    label,
                                       std::function<void()> callback,
                                       const std::string&    shortcut,
                                       const std::string&    category,
                                       uint16_t              icon)
{
    Command cmd;
    cmd.id       = id;
    cmd.label    = label;
    cmd.callback = std::move(callback);
    cmd.shortcut = shortcut;
    cmd.category = category;
    cmd.icon     = icon;
    register_command(std::move(cmd));
}

void CommandRegistry::unregister_command(const std::string& id)
{
    std::lock_guard lock(mutex_);
    commands_.erase(id);
}

// ─── Execution ───────────────────────────────────────────────────────────────

bool CommandRegistry::execute(const std::string& id)
{
    std::function<void()>        cb;
    std::function<std::string()> unavailable;
    {
        std::lock_guard lock(mutex_);
        auto            it = commands_.find(id);
        if (it == commands_.end() || !it->second.callback)
        {
            ui::log_ui_action("command", id, "miss", "not_found");
            return false;
        }
        if (!it->second.enabled)
        {
            ui::log_ui_action("command", id, "miss", "disabled");
            return false;
        }
        cb          = it->second.callback;
        unavailable = it->second.unavailable;
    }
    if (unavailable)
    {
        if (const std::string reason = unavailable(); !reason.empty())
        {
            ui::log_ui_action("command", id, "skipped", reason);
            Command            cmd;
            UnavailableHandler handler;
            {
                std::lock_guard lock(mutex_);
                handler = on_unavailable_;
                if (auto it = commands_.find(id); it != commands_.end())
                    cmd = it->second;
            }
            if (handler)
                handler(cmd, reason);
            return true;
        }
    }
    if (!native_dialogs_enabled() && is_automation_side_effect_command(id))
    {
        ui::log_ui_action("command", id, "skipped", "automation");
        return true;
    }
    // Execute outside the lock to avoid deadlocks
    cb();
    ui::log_ui_action("command", id, "ok");
    record_execution(id);
    return true;
}

// ─── Search ──────────────────────────────────────────────────────────────────

namespace
{

std::string lower_copy(std::string_view in)
{
    std::string out;
    out.reserve(in.size());
    for (char c : in)
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// Label without a trailing "..." / U+2026, so "export" equals "Export...".
std::string_view strip_ellipsis(std::string_view t)
{
    while (!t.empty() && (t.back() == '.' || t.back() == ' '))
        t.remove_suffix(1);
    if (t.size() >= 3 && t.substr(t.size() - 3) == "\xE2\x80\xA6")
        t.remove_suffix(3);
    while (!t.empty() && t.back() == ' ')
        t.remove_suffix(1);
    return t;
}

bool is_word_char(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) != 0;
}

// Position of @p term in @p text: 2 = starts a word, 1 = inside a word, 0 = absent.
int term_match(std::string_view text, std::string_view term)
{
    int best = 0;
    for (size_t pos = text.find(term); pos != std::string_view::npos;
         pos        = text.find(term, pos + 1))
    {
        if (pos == 0 || !is_word_char(text[pos - 1]))
            return 2;
        best = 1;
    }
    return best;
}

// Words people type for a command that is labelled differently.  All that occur in a query
// count, so a word can have several lines.
struct Synonym
{
    std::string_view typed;
    std::string_view label_word;
    // The command people mean, also where another has the typed word in its label.
    bool first = false;
};
constexpr Synonym k_synonyms[] = {
    {"font", "ui scale"},
    {"text size", "ui scale"},
    {"zoom ui", "ui scale"},
    {"dpi", "ui scale"},
    {"colour", "color"},
    {"color", "colour"},
    {"preferences", "settings"},
    {"options", "settings"},
    {"logarithmic", "log"},
    {"dark mode", "theme"},
    {"light mode", "theme"},
    // The plot, not Spectrum Options or Transform: FFT.
    {"fft", "show spectrum", true},
    {"frequency", "spectrum"},
    {"stats", "statistics"},   // the Statistics table (S5-27)
    {"screenshot", "export"},
    {"save image", "export"},
    {"quit", "exit"},
    {"exit", "quit"},
    {"import", "open"},
    {"load", "open"},
    {"full screen", "fullscreen"},
    {"new tab", "new figure"},
    {"close tab", "close figure"},
    {"help", "documentation"},
    {"help", "shortcuts"},
    {"version", "about"},
    {"rename", "edit series style"},
    {"rename", "edit axes"},
    {"save picture", "export"},
    {"picture", "image"},
    {"picture", "export"},
    {"print", "export pdf"},
    {"sync", "link"},
    {"synchronize", "link"},
    {"data cursor", "data tip"},
    {"clear", "remove all"},
    {"maximum", "peak"},
    {"max", "peak"},
    {"minimum", "trough"},
    {"min", "trough"},
    {"duplicate", "copy"},
    {"trend line", "fit curve"},
    {"trendline", "fit curve"},
    {"regression", "fit curve"},
    {"smooth", "low-pass"},
    {"smooth", "moving average"},
    {"smooth", "gaussian filter"},
    {"rolling", "moving average"},
    {"lowpass", "low-pass"},
    {"low pass", "low-pass"},
    {"highpass", "high-pass"},
    {"high pass", "high-pass"},
    {"notch", "band-stop"},
    {"hum", "band-stop"},
    {"spike", "median filter"},
    {"average", "mean"},
    {"subtract", "difference"},
    {"divide", "ratio"},
    {"multiply", "scale"},
    {"gain", "scale"},
    {"differentiate", "derivative"},
};

}   // namespace

int CommandRegistry::fuzzy_score(const std::string& query, const std::string& text)
{
    if (query.empty())
        return 1;
    if (text.empty())
        return 0;

    // Case-insensitive.  Best first:
    //   200  the whole label ("export" == "Export...")
    //   150  label prefix
    //   125  substring at a word start
    //   100  substring inside a word
    //   60+  every word of the query occurs (any order)
    // Queries of one or two characters also match scattered letters ("rv" ->
    // "Reset View"); longer ones do not, they produced unrelated results.
    const std::string q_lower = lower_copy(query);
    const std::string t_lower = lower_copy(text);

    // Exact substring match
    auto pos = t_lower.find(q_lower);
    if (pos != std::string::npos)
    {
        int score = 100;
        if (pos == 0)
            score += 50;   // Prefix bonus
        else if (term_match(t_lower, q_lower) == 2)
            score += 25;   // Word-start bonus
        if (q_lower.size() == strip_ellipsis(t_lower).size())
            score += 50;   // Exact match bonus
        return score;
    }

    if (q_lower.size() >= 3)
    {
        // Every whitespace-separated term must occur.
        int    terms      = 0;
        int    word_start = 0;
        size_t i          = 0;
        while (i < q_lower.size())
        {
            while (i < q_lower.size() && std::isspace(static_cast<unsigned char>(q_lower[i])))
                ++i;
            size_t j = i;
            while (j < q_lower.size() && !std::isspace(static_cast<unsigned char>(q_lower[j])))
                ++j;
            if (j > i)
            {
                const int m = term_match(t_lower, std::string_view(q_lower).substr(i, j - i));
                if (m == 0)
                    return 0;
                ++terms;
                word_start += m == 2 ? 1 : 0;
            }
            i = j;
        }
        if (terms < 2)
            return 0;
        return 60 + (word_start == terms ? 20 : 0);
    }

    // Fuzzy character matching
    size_t qi                = 0;
    int    score             = 0;
    bool   prev_matched      = false;
    int    consecutive_bonus = 0;

    for (size_t ti = 0; ti < t_lower.size() && qi < q_lower.size(); ++ti)
    {
        if (t_lower[ti] == q_lower[qi])
        {
            score += 10;

            // Consecutive match bonus
            if (prev_matched)
            {
                consecutive_bonus += 5;
                score += consecutive_bonus;
            }
            else
            {
                consecutive_bonus = 0;
            }

            // Word boundary bonus (after space, underscore, dot, or uppercase transition)
            if (ti == 0 || text[ti - 1] == ' ' || text[ti - 1] == '_' || text[ti - 1] == '.'
                || (std::islower(static_cast<unsigned char>(text[ti - 1]))
                    && std::isupper(static_cast<unsigned char>(text[ti]))))
            {
                score += 15;
            }

            prev_matched = true;
            ++qi;
        }
        else
        {
            prev_matched      = false;
            consecutive_bonus = 0;
        }
    }

    // All query chars must match
    if (qi < q_lower.size())
        return 0;

    return score;
}

std::vector<CommandSearchResult> CommandRegistry::search(const std::string& query,
                                                         size_t             max_results) const
{
    std::lock_guard                  lock(mutex_);
    std::vector<CommandSearchResult> results;
    results.reserve(commands_.size());

    // The query with a synonym swapped in ("font" -> "ui scale"), one for each that occurs.
    struct AltQuery
    {
        std::string text;
        bool        first;
    };
    std::vector<AltQuery> alt_queries;
    const std::string     q_lower = lower_copy(query);
    for (const Synonym& syn : k_synonyms)
    {
        const size_t at = q_lower.find(syn.typed);
        if (at == std::string::npos || (at > 0 && is_word_char(q_lower[at - 1])))
            continue;
        alt_queries.push_back({q_lower, syn.first});
        alt_queries.back().text.replace(at, syn.typed.size(), syn.label_word);
    }

    // Ids are matched only for a query that looks like one ("view.reset",
    // "toggle_grid"): plain words matched "panel.open_settings", so "open"
    // listed Settings (QA S1-32).
    const bool id_like = query.find_first_of("._") != std::string::npos;

    for (const auto& [id, cmd] : commands_)
    {
        // Score against label, id, and category.  The label is what the user
        // reads, so an id or category hit never outranks an equal label hit.
        int label_score = fuzzy_score(query, cmd.label);
        int id_score    = id_like ? fuzzy_score(query, cmd.id) * 2 / 3 : 0;
        int cat_score   = fuzzy_score(query, cmd.category) / 2;   // Category match worth less
        int syn_score   = 0;
        for (const AltQuery& alt : alt_queries)
        {
            const int score = fuzzy_score(alt.text, cmd.label);
            syn_score       = std::max(syn_score, alt.first ? score : score / 2);
        }

        int best = std::max({label_score, id_score, cat_score, syn_score});
        if (best > 0)
        {
            results.push_back({&cmd, best, {}});
        }
    }

    // Sort by score descending, then shorter labels (closer to the query),
    // then by category+label for stability
    std::sort(results.begin(),
              results.end(),
              [](const CommandSearchResult& a, const CommandSearchResult& b)
              {
                  if (a.score != b.score)
                      return a.score > b.score;
                  if (a.command->label.size() != b.command->label.size())
                      return a.command->label.size() < b.command->label.size();
                  if (a.command->category != b.command->category)
                      return a.command->category < b.command->category;
                  return a.command->label < b.command->label;
              });

    if (results.size() > max_results)
    {
        results.resize(max_results);
    }
    return results;
}

std::vector<CommandSearchResult> CommandRegistry::default_listing(
    const CommandListingOptions& options) const
{
    std::lock_guard                  lock(mutex_);
    std::vector<CommandSearchResult> results;
    results.reserve(commands_.size());
    std::vector<std::string_view> listed;

    auto is_listed = [&listed](std::string_view id)
    { return std::find(listed.begin(), listed.end(), id) != listed.end(); };

    size_t recent_count = 0;
    for (const auto& id : recent_ids_)
    {
        if (recent_count >= options.max_recent)
            break;
        auto it = commands_.find(id);
        if (it == commands_.end() || is_listed(id)
            || std::find(options.recent_exclude_ids.begin(), options.recent_exclude_ids.end(), id)
                   != options.recent_exclude_ids.end())
        {
            continue;
        }
        results.push_back({&it->second, 0, RECENT_SECTION});
        listed.push_back(it->first);
        ++recent_count;
    }

    for (const auto& id : options.featured_ids)
    {
        auto it = commands_.find(id);
        if (it == commands_.end() || is_listed(id))
            continue;
        results.push_back({&it->second, 0, SUGGESTED_SECTION});
        listed.push_back(it->first);
    }

    size_t rest_begin = results.size();
    for (const auto& [id, cmd] : commands_)
    {
        if (!is_listed(id))
            results.push_back({&cmd, 0, {}});
    }
    std::sort(results.begin() + static_cast<std::ptrdiff_t>(rest_begin),
              results.end(),
              [](const CommandSearchResult& a, const CommandSearchResult& b)
              {
                  if (a.command->category != b.command->category)
                      return a.command->category < b.command->category;
                  if (a.command->label != b.command->label)
                      return a.command->label < b.command->label;
                  return a.command->id < b.command->id;
              });
    return results;
}

// ─── Queries ─────────────────────────────────────────────────────────────────

const Command* CommandRegistry::find(const std::string& id) const
{
    std::lock_guard lock(mutex_);
    auto            it = commands_.find(id);
    return it != commands_.end() ? &it->second : nullptr;
}

std::vector<const Command*> CommandRegistry::all_commands() const
{
    std::lock_guard             lock(mutex_);
    std::vector<const Command*> result;
    result.reserve(commands_.size());
    for (const auto& [id, cmd] : commands_)
    {
        result.push_back(&cmd);
    }
    std::sort(result.begin(),
              result.end(),
              [](const Command* a, const Command* b)
              {
                  if (a->category != b->category)
                      return a->category < b->category;
                  return a->label < b->label;
              });
    return result;
}

std::vector<const Command*> CommandRegistry::commands_in_category(const std::string& category) const
{
    std::lock_guard             lock(mutex_);
    std::vector<const Command*> result;
    for (const auto& [id, cmd] : commands_)
    {
        if (cmd.category == category)
        {
            result.push_back(&cmd);
        }
    }
    std::sort(result.begin(),
              result.end(),
              [](const Command* a, const Command* b) { return a->label < b->label; });
    return result;
}

std::vector<std::string> CommandRegistry::categories() const
{
    std::lock_guard          lock(mutex_);
    std::vector<std::string> cats;
    for (const auto& [id, cmd] : commands_)
    {
        if (std::find(cats.begin(), cats.end(), cmd.category) == cats.end())
        {
            cats.push_back(cmd.category);
        }
    }
    std::sort(cats.begin(), cats.end());
    return cats;
}

size_t CommandRegistry::count() const
{
    std::lock_guard lock(mutex_);
    return commands_.size();
}

void CommandRegistry::set_unavailable(const std::string& id, std::function<std::string()> reason)
{
    std::lock_guard lock(mutex_);
    if (auto it = commands_.find(id); it != commands_.end())
        it->second.unavailable = std::move(reason);
}

void CommandRegistry::set_checked(const std::string& id, std::function<bool()> checked)
{
    std::lock_guard lock(mutex_);
    if (auto it = commands_.find(id); it != commands_.end())
        it->second.checked = std::move(checked);
}

void CommandRegistry::set_on_unavailable(UnavailableHandler handler)
{
    std::lock_guard lock(mutex_);
    on_unavailable_ = std::move(handler);
}

void CommandRegistry::set_enabled(const std::string& id, bool enabled)
{
    std::lock_guard lock(mutex_);
    auto            it = commands_.find(id);
    if (it != commands_.end())
    {
        it->second.enabled = enabled;
    }
}

std::vector<std::string> CommandRegistry::ids_owned_by(const void* owner) const
{
    std::vector<std::string> ids;
    if (!owner)
        return ids;
    std::lock_guard lock(mutex_);
    for (const auto& [id, cmd] : commands_)
    {
        if (cmd.owner == owner)
            ids.push_back(id);
    }
    return ids;
}

// ─── Recent commands ─────────────────────────────────────────────────────────

void CommandRegistry::record_execution(const std::string& id)
{
    std::lock_guard lock(mutex_);
    // Remove existing entry if present
    std::erase(recent_ids_, id);
    // Insert at front
    recent_ids_.insert(recent_ids_.begin(), id);
    // Trim
    if (recent_ids_.size() > MAX_RECENT)
    {
        recent_ids_.resize(MAX_RECENT);
    }
}

std::vector<const Command*> CommandRegistry::recent_commands(size_t max_count) const
{
    std::lock_guard             lock(mutex_);
    std::vector<const Command*> result;
    for (const auto& id : recent_ids_)
    {
        if (result.size() >= max_count)
            break;
        auto it = commands_.find(id);
        if (it != commands_.end())
        {
            result.push_back(&it->second);
        }
    }
    return result;
}

void CommandRegistry::clear_recent()
{
    std::lock_guard lock(mutex_);
    recent_ids_.clear();
}

}   // namespace spectra
