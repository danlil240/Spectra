#include "tab_bar.hpp"

#include <spectra/logger.hpp>

namespace spectra
{

TabBar::TabBar()
{
    // Start with one default tab
    add_tab("Figure 1", true);
}

size_t TabBar::add_tab(const std::string& title, bool can_close)
{
    tabs_.emplace_back(title, can_close);
    size_t new_index = tabs_.size() - 1;
    SPECTRA_LOG_TRACE("tab", "Tab added: index={} title='{}'", new_index, title);

    // Auto-activate the new tab
    set_active_tab(new_index);

    return new_index;
}

void TabBar::remove_tab(size_t index)
{
    if (index >= tabs_.size())
    {
        return;
    }

    if (!tabs_[index].can_close)
    {
        return;   // Can't close this tab
    }

    SPECTRA_LOG_TRACE("tab", "Tab removed: index={} title='{}'", index, tabs_[index].title);

    // Notify callback before removal
    if (on_tab_close_)
    {
        on_tab_close_(index);
    }

    tabs_.erase(tabs_.begin() + index);

    // Adjust active tab if necessary
    if (active_tab_ >= tabs_.size())
    {
        active_tab_ = !tabs_.empty() ? tabs_.size() - 1 : 0;
    }
    else if (active_tab_ > index)
    {
        active_tab_--;
    }
}

void TabBar::clear_tabs()
{
    tabs_.clear();
    active_tab_ = 0;
}

void TabBar::set_tabs(const std::vector<std::string>& titles, size_t active)
{
    clear_tabs();
    for (const std::string& title : titles)
        tabs_.emplace_back(title, true);
    active_tab_ = active < tabs_.size() ? active : 0;
}

void TabBar::set_tab_title(size_t index, const std::string& title)
{
    if (index < tabs_.size())
    {
        tabs_[index].title = title;
    }
}

const std::string& TabBar::get_tab_title(size_t index) const
{
    static const std::string empty;
    return (index < tabs_.size()) ? tabs_[index].title : empty;
}

void TabBar::set_active_tab(size_t index)
{
    if (index < tabs_.size() && index != active_tab_)
    {
        SPECTRA_LOG_TRACE("tab",
                          "Active tab changed: {} -> {} title='{}'",
                          active_tab_,
                          index,
                          tabs_[index].title);
        active_tab_ = index;

        // Notify callback
        if (on_tab_change_)
        {
            on_tab_change_(active_tab_);
        }
    }
}

void TabBar::set_tab_modified(size_t index, bool modified)
{
    if (index < tabs_.size())
    {
        tabs_[index].is_modified = modified;
    }
}

bool TabBar::is_tab_modified(size_t index) const
{
    if (index < tabs_.size())
    {
        return tabs_[index].is_modified;
    }
    return false;
}

}   // namespace spectra
