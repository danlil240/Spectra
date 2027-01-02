#include "figure_manager.hpp"

#include <algorithm>
#include <cassert>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <limits>
#include <spectra/axes3d.hpp>
#include <spectra/logger.hpp>
#include <spectra/series3d.hpp>
#include <spectra/window_defaults.hpp>
#include <sstream>
#include <string_view>
#include <utility>

#include "tab_bar.hpp"
#include "../workspace/figure_serializer.hpp"

namespace spectra
{

std::string numbered_title(const std::string&                             title,
                           const std::function<bool(const std::string&)>& taken)
{
    std::string out = title;
    for (int n = 2; taken(out); ++n)
        out = title + " (" + std::to_string(n) + ")";
    return out;
}

std::string title_after_file_change(const std::string& title,
                                    const std::string& from,
                                    const std::string& to)
{
    const std::string stem = std::filesystem::path(from).stem().string();
    if (stem.empty() || !title.starts_with(stem))
        return {};
    std::string rest = title.substr(stem.size());
    // The number of numbered_title().
    if (const size_t at = rest.rfind(" ("); at != std::string::npos && rest.ends_with(")"))
    {
        const std::string number = rest.substr(at + 2, rest.size() - at - 3);
        if (!number.empty() && number != "1" && number.front() != '0'
            && number.find_first_not_of("0123456789") == std::string::npos)
            rest.resize(at);
    }
    if (!rest.empty() && !(rest.starts_with(" + ") && rest.ends_with(" more")))
        return {};
    return std::filesystem::path(to).stem().string() + rest;
}

FigureManager::FigureManager(FigureRegistry& registry) : registry_(registry)
{
    // Import any existing figures from the registry.
    // Use FigureId-based titles (stable across windows) rather than
    // position-based titles (which change when figures move between windows).
    for (auto id : registry_.all_ids())
    {
        ordered_ids_.push_back(id);
        FigureState st(id, registry_.get(id));
        // Leave custom_title empty so get_title() falls back to either the
        // figure's own tab_title (set via easy API) or default_title(id).
        states_[id] = std::move(st);
    }
    if (!ordered_ids_.empty())
    {
        active_index_ = ordered_ids_[0];
    }
}

size_t FigureManager::id_to_pos(FigureId id) const
{
    for (size_t i = 0; i < ordered_ids_.size(); ++i)
    {
        if (ordered_ids_[i] == id)
            return i;
    }
    return SIZE_MAX;
}

void FigureManager::set_tab_bar(TabBar* tab_bar)
{
    tab_bar_ = tab_bar;
    if (tab_bar_)
    {
        sync_tab_bar();
    }
}

FigureId FigureManager::create_figure(const FigureConfig& config)
{
    auto new_figure = std::make_unique<Figure>(config);
    // The user's plot defaults (Settings), before the first axes exists.
    if (new_figure_hook_)
        new_figure_hook_(*new_figure);
    // UI-created figures should open directly on a plot canvas, not the
    // startup welcome state shown for a truly blank figure.
    new_figure->subplot(1, 1, 1);

    auto id = registry_.register_figure(std::move(new_figure));
    ordered_ids_.push_back(id);

    SPECTRA_LOG_TRACE("figure", "Created figure id={}", id);

    // Add state for the new figure (use next available figure number)
    FigureState new_state(id, registry_.get(id));
    new_state.set_custom_title(default_title(next_figure_number()));
    states_[id] = std::move(new_state);

    // Sync tab bar
    if (tab_bar_)
    {
        tab_bar_->add_tab(get_title(id));
    }

    // Switch to the new figure
    switch_to(id);

    return id;
}

bool FigureManager::close_figure(FigureId index, bool keep_window, UndoneFigure* undone)
{
    size_t pos = id_to_pos(index);
    if (pos == SIZE_MAX)
    {
        return false;
    }

    SPECTRA_LOG_TRACE("figure", "Closing figure id={}", index);

    // Last figure: request window close instead of closing the figure
    if (ordered_ids_.size() <= 1 && !keep_window)
    {
        if (on_window_close_request_)
            on_window_close_request_();
        return false;
    }

    // Notify before removal
    notify_closing(index, undone != nullptr);

    // Remove from tab bar first (before modifying vectors)
    if (tab_bar_)
    {
        tab_bar_->remove_tab(pos);
    }

    // Remove from ordered list and registry
    ordered_ids_.erase(ordered_ids_.begin() + static_cast<std::ptrdiff_t>(pos));
    if (undone)
    {
        undone->state  = std::move(states_[index]);
        undone->figure = registry_.release(index);
        undone->kept   = std::exchange(kept_, {});
    }
    else
        discard_figure(index);
    states_.erase(index);

    // Adjust active index
    if (ordered_ids_.empty())
    {
        active_index_ = INVALID_FIGURE_ID;
    }
    else if (active_index_ == index)
    {
        // Switch to nearest remaining figure
        size_t new_pos = (pos < ordered_ids_.size()) ? pos : ordered_ids_.size() - 1;
        active_index_  = ordered_ids_[new_pos];
    }

    // Sync tab bar active state
    if (tab_bar_)
    {
        size_t active_pos = id_to_pos(active_index_);
        if (active_pos != SIZE_MAX)
            tab_bar_->set_active_tab(active_pos);
    }

    // Notify figure changed
    if (on_figure_changed_)
    {
        on_figure_changed_(active_index_, active_figure());
    }

    return true;
}

bool FigureManager::close_all_except(FigureId index)
{
    if (id_to_pos(index) == SIZE_MAX)
    {
        return false;
    }

    // Save the figure we want to keep
    save_active_state();

    // Collect IDs to remove
    std::vector<FigureId> to_remove;
    for (auto id : ordered_ids_)
    {
        if (id != index)
            to_remove.push_back(id);
    }

    for (auto id : to_remove)
    {
        notify_closing(id);
        discard_figure(id);
        states_.erase(id);
    }

    ordered_ids_  = {index};
    active_index_ = index;

    // Rebuild tab bar
    sync_tab_bar();

    if (on_figure_changed_)
    {
        on_figure_changed_(active_index_, active_figure());
    }

    return true;
}

bool FigureManager::close_to_right(FigureId index)
{
    size_t pos = id_to_pos(index);
    if (pos == SIZE_MAX)
    {
        return false;
    }

    // Nothing to close if this is the last tab positionally
    if (pos + 1 >= ordered_ids_.size())
    {
        return false;
    }

    save_active_state();

    // Collect IDs to the right
    std::vector<FigureId> to_remove(ordered_ids_.begin() + static_cast<std::ptrdiff_t>(pos + 1),
                                    ordered_ids_.end());

    for (auto id : to_remove)
    {
        notify_closing(id);
        discard_figure(id);
        states_.erase(id);
    }

    ordered_ids_.resize(pos + 1);

    // Adjust active index if it was beyond the closed range
    if (id_to_pos(active_index_) == SIZE_MAX)
    {
        active_index_ = index;
    }

    sync_tab_bar();

    if (on_figure_changed_)
    {
        on_figure_changed_(active_index_, active_figure());
    }

    return true;
}

namespace
{
size_t series_bytes(const Figure& figure)
{
    size_t     bytes = 0;
    const auto add   = [&bytes](const AxesBase* ax)
    {
        if (ax)
            for (const auto& s : ax->series())
                bytes += s->memory_bytes();
    };
    for (const auto& ax : figure.axes())
    {
        add(ax.get());
        add(ax ? ax->twin() : nullptr);
    }
    for (const auto& ax : figure.all_axes())
        add(ax.get());
    return bytes;
}
}   // namespace

bool FigureManager::has_data(FigureId id) const
{
    const Figure* fig = registry_.get(id);
    if (!fig)
        return false;
    auto shows = [](const auto& ax) { return ax && !ax->series().empty(); };
    return std::any_of(fig->axes().begin(), fig->axes().end(), shows)
           || std::any_of(fig->all_axes().begin(), fig->all_axes().end(), shows);
}

void FigureManager::notify_closing(FigureId id, bool by_undo)
{
    kept_ = keep_for_reopen_ ? keep_for_reopen_(id, by_undo) : Kept{};
    if (on_figure_closed_)
        on_figure_closed_(id);
}

void FigureManager::discard_figure(FigureId id)
{
    Kept kept = std::exchange(kept_, {});
    if (!has_data(id))
    {
        registry_.unregister_figure(id);
        return;
    }
    ClosedFigure closed;
    closed.title  = get_title(id);
    closed.figure = registry_.release(id);
    closed.bytes  = series_bytes(*closed.figure) + kept.bytes;
    closed.kept   = std::move(kept);
    closed_.push_back(std::move(closed));
    size_t total = 0;
    for (const ClosedFigure& c : closed_)
        total += c.bytes;
    while (closed_.size() > MAX_REOPENABLE || (closed_.size() > 1 && total > reopen_memory_limit_))
    {
        total -= closed_.front().bytes;
        closed_.erase(closed_.begin());
    }
}

FigureId FigureManager::reopen_closed()
{
    if (closed_.empty())
        return INVALID_FIGURE_ID;
    ClosedFigure closed = std::move(closed_.back());
    closed_.pop_back();
    const FigureId id = registry_.register_figure(std::move(closed.figure));
    ordered_ids_.push_back(id);
    FigureState state(id, registry_.get(id));
    state.set_custom_title(closed.title);
    states_[id] = std::move(state);
    if (tab_bar_)
        tab_bar_->add_tab(get_title(id));
    switch_to(id);
    if (closed.kept.restore)
        closed.kept.restore(id);
    return id;
}

FigureState FigureManager::remove_figure(FigureId id)
{
    size_t pos = id_to_pos(id);
    if (pos == SIZE_MAX)
        return {};

    SPECTRA_LOG_TRACE("figure", "Removing figure id={}", id);

    // Save current state before removal
    if (id == active_index_)
        save_active_state();

    // Extract state
    FigureState extracted;
    auto        st_it = states_.find(id);
    if (st_it != states_.end())
    {
        extracted = std::move(st_it->second);
        states_.erase(st_it);
    }

    // Remove from tab bar before modifying ordered_ids_
    if (tab_bar_)
        tab_bar_->remove_tab(pos);

    // Remove from ordered list (do NOT unregister from registry)
    ordered_ids_.erase(ordered_ids_.begin() + static_cast<std::ptrdiff_t>(pos));

    // Adjust active index
    if (active_index_ == id)
    {
        if (!ordered_ids_.empty())
        {
            size_t new_pos = (pos < ordered_ids_.size()) ? pos : ordered_ids_.size() - 1;
            active_index_  = ordered_ids_[new_pos];
        }
        else
        {
            active_index_ = INVALID_FIGURE_ID;
        }
    }

    // Sync tab bar active state
    if (tab_bar_ && !ordered_ids_.empty())
    {
        size_t active_pos = id_to_pos(active_index_);
        if (active_pos != SIZE_MAX)
            tab_bar_->set_active_tab(active_pos);
    }

    // Notify figure changed
    if (on_figure_changed_)
        on_figure_changed_(active_index_, active_figure());

    return extracted;
}

void FigureManager::add_figure(FigureId id, FigureState fig_state)
{
    // Don't add duplicates
    if (id_to_pos(id) != SIZE_MAX)
        return;

    // Verify figure exists in registry
    if (!registry_.get(id))
        return;

    SPECTRA_LOG_TRACE("figure", "Adding figure id={}", id);
    fig_state.set_figure_id(id);
    fig_state.set_model(registry_.get(id));
    ordered_ids_.push_back(id);
    states_[id] = std::move(fig_state);

    // Sync tab bar
    if (tab_bar_)
        tab_bar_->add_tab(get_title(id));

    // Switch to the new figure
    switch_to(id);
}

FigureId FigureManager::duplicate_figure(FigureId index)
{
    Figure* src = registry_.get(index);
    if (!src)
    {
        return INVALID_FIGURE_ID;
    }

    // Copy through the .spectra serializer, as savefig() does, so the copy
    // has every series type and figure setting the file format holds.
    FigureConfig cfg;
    cfg.width         = src->width();
    cfg.height        = src->height();
    auto  new_fig_ptr = std::make_unique<Figure>(cfg);
    auto& new_fig     = *new_fig_ptr;
    {
        std::stringstream copy(std::ios::in | std::ios::out | std::ios::binary);
        if (!FigureSerializer::save(copy, *src) || !FigureSerializer::load(copy, new_fig))
        {
            SPECTRA_LOG_ERROR("figure", "Duplicate Figure: could not copy figure id={}", index);
            return INVALID_FIGURE_ID;
        }
    }

    // NOTE: Animation callbacks are NOT copied to duplicates.
    // The on_frame callback captures references to the original figure's
    // series objects (e.g. scatter.set_data()), so copying it would cause
    // the duplicate's animation to mutate the original figure's data.
    // Duplicated figures are static snapshots of the current frame.

    auto new_id = registry_.register_figure(std::move(new_fig_ptr));
    ordered_ids_.push_back(new_id);

    // Create state with next available figure number
    FigureState new_state(new_id, registry_.get(new_id));
    new_state.set_custom_title(default_title(next_figure_number()));
    states_[new_id] = std::move(new_state);

    // Sync tab bar
    if (tab_bar_)
    {
        tab_bar_->add_tab(get_title(new_id));
    }

    switch_to(new_id);
    if (on_figure_duplicated_)
        on_figure_duplicated_(index, new_id);
    return new_id;
}

void FigureManager::switch_to(FigureId index)
{
    size_t pos = id_to_pos(index);
    if (pos == SIZE_MAX || index == active_index_)
    {
        return;
    }

    SPECTRA_LOG_TRACE("figure", "Switching to figure id={} (from id={})", index, active_index_);

    // Save current figure state before switching
    save_active_state();

    active_index_ = index;
    // The axes limits are not restored from the snapshot: each figure keeps
    // its own limits on its axes, and they can change while another figure
    // is active (a drop on its split pane, live data, a script).

    // Sync tab bar
    if (tab_bar_)
    {
        tab_bar_->set_active_tab(pos);
    }

    // Notify
    if (on_figure_changed_)
    {
        on_figure_changed_(active_index_, active_figure());
    }
}

void FigureManager::switch_to_next()
{
    if (ordered_ids_.size() <= 1)
        return;
    size_t pos = id_to_pos(active_index_);
    if (pos == SIZE_MAX)
        return;
    size_t next_pos = (pos + 1) % ordered_ids_.size();
    switch_to(ordered_ids_[next_pos]);
}

void FigureManager::switch_to_previous()
{
    if (ordered_ids_.size() <= 1)
        return;
    size_t pos = id_to_pos(active_index_);
    if (pos == SIZE_MAX)
        return;
    size_t prev_pos = (pos == 0) ? ordered_ids_.size() - 1 : pos - 1;
    switch_to(ordered_ids_[prev_pos]);
}

void FigureManager::move_tab(FigureId from_index, FigureId to_index)
{
    size_t from_pos = id_to_pos(from_index);
    size_t to_pos   = id_to_pos(to_index);
    if (from_pos == SIZE_MAX || to_pos == SIZE_MAX || from_pos == to_pos)
    {
        return;
    }

    // Reorder in ordered_ids_
    auto id = ordered_ids_[from_pos];
    ordered_ids_.erase(ordered_ids_.begin() + static_cast<std::ptrdiff_t>(from_pos));
    ordered_ids_.insert(ordered_ids_.begin() + static_cast<std::ptrdiff_t>(to_pos), id);

    sync_tab_bar();
}

void FigureManager::set_tab_order(std::span<const FigureId> order)
{
    std::vector<FigureId> ids;
    ids.reserve(ordered_ids_.size());
    auto take = [&ids](FigureId id)
    {
        if (std::find(ids.begin(), ids.end(), id) == ids.end())
            ids.push_back(id);
    };
    for (FigureId id : order)
        if (id_to_pos(id) != SIZE_MAX)
            take(id);
    for (FigureId id : ordered_ids_)
        take(id);
    if (ids == ordered_ids_)
        return;
    ordered_ids_ = std::move(ids);
    if (tab_bar_)
    {
        std::vector<std::string> titles;
        for (FigureId id : ordered_ids_)
            titles.push_back(get_title(id));
        const size_t active_pos = id_to_pos(active_index_);
        tab_bar_->set_tabs(titles, active_pos != SIZE_MAX ? active_pos : 0);
    }
}

Figure* FigureManager::active_figure() const
{
    return registry_.get(active_index_);
}

Figure* FigureManager::get_figure(FigureId id) const
{
    return registry_.get(id);
}

bool FigureManager::can_close(FigureId index) const
{
    (void)index;
    return ordered_ids_.size() > 1;
}

FigureState& FigureManager::state(FigureId index)
{
    ensure_states();
    auto it = states_.find(index);
    if (it == states_.end())
    {
        static FigureState dummy;
        return dummy;
    }
    // Lazily keep model pointer up-to-date (figure may have been
    // re-registered or the pointer invalidated by registry changes).
    if (!it->second.model())
        it->second.set_model(registry_.get(index));
    return it->second;
}

const FigureState& FigureManager::state(FigureId index) const
{
    auto it = states_.find(index);
    if (it == states_.end())
    {
        static const FigureState dummy;
        return dummy;
    }
    return it->second;
}

FigureState& FigureManager::active_state()
{
    return state(active_index_);
}

std::string FigureManager::get_title(FigureId index) const
{
    auto it = states_.find(index);
    if (it != states_.end() && !it->second.custom_title().empty())
    {
        return it->second.custom_title();
    }
    // Fall back to a tab_title set on the Figure itself (easy API).
    Figure* fig = registry_.get(index);
    if (fig && !fig->tab_title().empty())
        return fig->tab_title();
    // Final fallback: FigureId-based title (stable across windows).
    return default_title(index);
}

void FigureManager::set_title(FigureId index, const std::string& title)
{
    ensure_states();
    auto it = states_.find(index);
    if (it != states_.end())
    {
        it->second.set_custom_title(title);
        if (tab_bar_)
        {
            size_t pos = id_to_pos(index);
            if (pos != SIZE_MAX)
                tab_bar_->set_tab_title(pos, title);
        }
    }
}

void FigureManager::set_numbered_title(FigureId index, const std::string& title)
{
    set_title(index,
              numbered_title(title,
                             [&](const std::string& t)
                             {
                                 return std::ranges::any_of(
                                     ordered_ids_,
                                     [&](FigureId id)
                                     { return id != index && get_title(id) == t; });
                             }));
}

bool FigureManager::has_default_title(FigureId index) const
{
    const std::string          title  = get_title(index);
    constexpr std::string_view prefix = "Figure ";
    return title.starts_with(prefix) && title.size() > prefix.size()
           && title.find_first_not_of("0123456789", prefix.size()) == std::string::npos;
}

void FigureManager::name_after_file(FigureId index, const std::string& path, size_t more)
{
    const std::string stem = std::filesystem::path(path).stem().string();
    if (has_default_title(index) && !stem.empty())
        set_numbered_title(index, more ? stem + " + " + std::to_string(more) + " more" : stem);
}

std::string FigureManager::file_name_for(FigureId index) const
{
    if (get_figure(index) == nullptr || has_default_title(index))
        return {};
    std::string name = get_title(index);
    for (char& c : name)
        if (static_cast<unsigned char>(c) < 0x20 || std::strchr("/\\:*?\"<>|", c) != nullptr)
            c = '_';
    while (!name.empty() && (name.back() == ' ' || name.back() == '.'))
        name.pop_back();
    return name.find_first_not_of(" ._") == std::string::npos ? std::string() : name;
}

void FigureManager::mark_modified(FigureId index, bool modified)
{
    ensure_states();
    auto it = states_.find(index);
    if (it != states_.end())
    {
        it->second.set_is_modified(modified);
    }
}

bool FigureManager::is_modified(FigureId index) const
{
    auto it = states_.find(index);
    if (it == states_.end())
        return false;
    return it->second.is_modified();
}

bool FigureManager::process_pending()
{
    bool changed = false;

    if (pending_create_ || !pending_create_callbacks_.empty())
    {
        FigureConfig cfg;
        if (const Figure* current = active_figure())
        {
            cfg.width  = current->width();
            cfg.height = current->height();
        }
        if (std::exchange(pending_create_, false))
            create_figure(cfg);
        // Every callback gets a figure of its own.  They may queue again: run
        // a moved-out copy.
        const auto callbacks = std::exchange(pending_create_callbacks_, {});
        for (const auto& cb : callbacks)
            cb(create_figure(cfg));
        changed = true;
    }

    // Closing a figure may queue again (the tab bar's callback): run a
    // moved-out copy.  A switch asked for before wins over the tab that the
    // closing itself makes active.
    const FigureId wanted = std::exchange(pending_switch_, INVALID_FIGURE_ID);
    for (const auto& [id, keep_window, undone] : std::exchange(pending_closes_, {}))
    {
        close_figure(id, keep_window, undone.get());
        changed = true;
    }

    if (id_to_pos(wanted) != SIZE_MAX)
        pending_switch_ = wanted;
    if (pending_switch_ != INVALID_FIGURE_ID)
    {
        FigureId idx    = pending_switch_;
        pending_switch_ = INVALID_FIGURE_ID;
        if (id_to_pos(idx) != SIZE_MAX && idx != active_index_)
        {
            switch_to(idx);
            changed = true;
        }
    }

    return changed;
}

void FigureManager::queue_create(std::function<void(FigureId)> on_created)
{
    if (on_created)
        pending_create_callbacks_.push_back(std::move(on_created));
    else
        pending_create_ = true;
}

void FigureManager::queue_close(FigureId index)
{
    pending_closes_.push_back({index, false});
}

void FigureManager::queue_close_keep_window(FigureId index)
{
    pending_closes_.push_back({index, true});
}

std::function<void()> FigureManager::queue_close_for_undo(FigureId index)
{
    if (id_to_pos(index) == SIZE_MAX)
        return {};
    auto undone = std::make_shared<UndoneFigure>();
    undone->id  = index;
    pending_closes_.push_back({index, true, undone});
    return [this, undone] { open_undone(*undone); };
}

void FigureManager::open_undone(UndoneFigure& undone)
{
    // Redone before the frame's end closed it: it stays.
    std::erase_if(pending_closes_,
                  [&](const PendingClose& close) { return close.undone.get() == &undone; });
    if (!undone.figure || !registry_.register_figure(undone.id, std::move(undone.figure)))
        return;
    add_figure(undone.id, std::move(undone.state));
    if (const Kept kept = std::exchange(undone.kept, {}); kept.restore)
        kept.restore(undone.id);
}

void FigureManager::queue_switch(FigureId index)
{
    pending_switch_ = index;
}

void FigureManager::save_active_state()
{
    ensure_states();
    Figure* fig = registry_.get(active_index_);
    if (!fig)
    {
        return;
    }

    auto it = states_.find(active_index_);
    if (it == states_.end())
        return;

    // Ensure the ViewModel has the model pointer, then delegate.
    it->second.set_model(fig);
    it->second.save_axes_state();
}

std::string FigureManager::default_title(FigureId index)
{
    return default_figure_title(index);
}

void FigureManager::sync_tab_bar()
{
    if (!tab_bar_)
        return;

    // Rebuild tab bar from scratch (clear without firing callbacks)
    tab_bar_->clear_tabs();

    for (unsigned long ordered_id : ordered_ids_)
    {
        tab_bar_->add_tab(get_title(ordered_id));
    }

    // Set active
    size_t active_pos = id_to_pos(active_index_);
    if (active_pos != SIZE_MAX)
    {
        tab_bar_->set_active_tab(active_pos);
    }
}

void FigureManager::ensure_states()
{
    for (auto id : ordered_ids_)
    {
        if (states_.find(id) == states_.end())
        {
            FigureState st(id, registry_.get(id));
            // Leave custom_title empty; get_title() resolves from Figure::tab_title
            // or default_title(id).
            states_[id] = std::move(st);
        }
    }
}

size_t FigureManager::next_figure_number() const
{
    // Past the highest "Figure N" in use, here and in the other windows.
    size_t     next = ordered_ids_.size();
    const auto skip = [&next](const std::string& title)
    {
        constexpr std::string_view PREFIX = "Figure ";
        if (!title.starts_with(PREFIX))
            return;
        size_t      num = 0;
        const char* end = title.data() + title.size();
        if (std::from_chars(title.data() + PREFIX.size(), end, num).ec == std::errc{} && num >= next
            && num < std::numeric_limits<size_t>::max())
            next = num + 1;
    };
    for (const auto& [id, st] : states_)
        skip(st.custom_title());
    if (titles_elsewhere_)
        for (const std::string& title : titles_elsewhere_())
            skip(title);
    return next;
}

}   // namespace spectra
