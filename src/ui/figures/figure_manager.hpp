#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <spectra/figure.hpp>
#include <spectra/fwd.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include <spectra/figure_registry.hpp>

#include "ui/viewmodel/figure_view_model.hpp"

namespace spectra
{

class TabBar;

// Backward-compatible alias.  FigureState was a plain struct holding
// per-figure UI state.  It is now FigureViewModel.
// Existing code that uses FigureState continues to compile unchanged.
using FigureState = FigureViewModel;

// "heater", or the first of "heater (2)", "heater (3)", ... that is not @p taken.
std::string numbered_title(const std::string&                             title,
                           const std::function<bool(const std::string&)>& taken);

// What a tab called @p title after the file @p from is called when the file @p to takes its
// place: "run1", "run1 + 4 more" and "run1 (2)" begin with "run2" then.  The number is left
// out, see numbered_title().  Empty when the tab is not called after that file.
std::string title_after_file_change(const std::string& title,
                                    const std::string& from,
                                    const std::string& to);

/**
 * FigureManager — Manages multi-figure lifecycle for Spectra.
 *
 * Encapsulates figure creation, closing, switching, reordering, and
 * duplication. Maintains per-figure state that persists across tab switches.
 * Designed to work with TabBar for UI representation.
 */
class FigureManager
{
   public:
    using FigureChangeCallback       = std::function<void(FigureId new_id, Figure* fig)>;
    using FigureCloseCallback        = std::function<void(FigureId id)>;
    using WindowCloseRequestCallback = std::function<void()>;
    // Called by create_figure() on the new, still empty figure.
    using NewFigureHook = std::function<void(Figure&)>;
    void set_new_figure_hook(NewFigureHook hook) { new_figure_hook_ = std::move(hook); }

    explicit FigureManager(FigureRegistry& registry);
    ~FigureManager() = default;

    // Disable copying
    FigureManager(const FigureManager&)            = delete;
    FigureManager& operator=(const FigureManager&) = delete;

    // Wire to TabBar for synchronized UI
    void    set_tab_bar(TabBar* tab_bar);
    TabBar* tab_bar() const { return tab_bar_; }

    // Figure lifecycle
    FigureId create_figure(const FigureConfig& config = {});
    // @p keep_window: closing the last figure empties the window instead of
    // requesting a window close.
    bool close_figure(FigureId index, bool keep_window = false)
    {
        return close_figure(index, keep_window, nullptr);
    }
    bool     close_all_except(FigureId index);
    bool     close_to_right(FigureId index);
    FigureId duplicate_figure(FigureId index);

    // Reopen Closed Figure: the figures closed last (with their data, newest
    // first, at most MAX_REOPENABLE; empty figures are not kept) come back
    // one at a time as new tabs.  Returns the reopened figure, or
    // INVALID_FIGURE_ID when there is none.
    // The samples of the older ones count too: they go when all of them together need more
    // than the memory limit.  The figure closed last is always kept.
    static constexpr size_t MAX_REOPENABLE = 10;
    void                    set_reopen_memory_limit(size_t bytes) { reopen_memory_limit_ = bytes; }
    FigureId                reopen_closed();
    size_t                  reopenable_count() const { return closed_.size(); }
    // Whether figure @p id shows any series (closing it keeps it for reopening).
    bool has_data(FigureId id) const;

    // Cross-window figure transfer (does NOT unregister from FigureRegistry)
    // remove_figure: removes from this manager's ordered list and tab bar,
    //   returns the FigureState (axis snapshots, inspector state, title).
    //   Returns default FigureState if not found.
    FigureState remove_figure(FigureId id);

    // add_figure: adds an existing registry figure to this manager with
    //   the given state.  Appends to tab bar and switches to it.
    void add_figure(FigureId id, FigureState state);

    // Navigation
    void switch_to(FigureId index);
    void switch_to_next();
    void switch_to_previous();
    void move_tab(FigureId from_index, FigureId to_index);
    // Take over the order of the drawn tabs, so that the tab shortcuts and
    // the saved workspace follow it.  Figures not in @p order go last.
    void set_tab_order(std::span<const FigureId> order);

    // State queries
    FigureId active_index() const { return active_index_; }
    Figure*  active_figure() const;
    size_t   count() const { return ordered_ids_.size(); }
    bool     can_close(FigureId index) const;

    // Figure access by positional index (for backward compatibility)
    Figure*                      get_figure(FigureId id) const;
    const std::vector<FigureId>& figure_ids() const { return ordered_ids_; }
    FigureRegistry&              registry() { return registry_; }

    // Per-figure state
    FigureState&       state(FigureId index);
    const FigureState& state(FigureId index) const;
    FigureState&       active_state();

    // Title management
    std::string get_title(FigureId index) const;
    void        set_title(FigureId index, const std::string& title);
    // For a name that is not typed but made from a file or a curve: with a number when another
    // tab has it, "heater (2)".
    void set_numbered_title(FigureId index, const std::string& title);
    // Names a tab that is still called "Figure N" after the file it shows, and
    // the number of other files shown with it: "run1", "run1 + 4 more".
    void name_after_file(FigureId index, const std::string& path, size_t more = 0);
    // Whether the title is still the one it was made with ("Figure 3").
    bool has_default_title(FigureId index) const;
    // The titles of the figures in the other windows: a new "Figure N" here is none of them.
    void set_titles_elsewhere(std::function<std::vector<std::string>()> titles)
    {
        titles_elsewhere_ = std::move(titles);
    }
    // The title as the name of a file to save (without an extension), "" while
    // it is the default one.
    std::string file_name_for(FigureId index) const;
    void        mark_modified(FigureId index, bool modified = true);
    bool        is_modified(FigureId index) const;

    // Callbacks
    void set_on_figure_changed(FigureChangeCallback cb) { on_figure_changed_ = std::move(cb); }
    void set_on_figure_closed(FigureCloseCallback cb) { on_figure_closed_ = std::move(cb); }
    // What the window keeps about a figure, but not in it (notes, data tips, undo
    // steps): called before a figure closes.  `restore` runs with the figure's ID
    // once it is reopened; `bytes` count towards the reopen memory limit.
    struct Kept
    {
        std::function<void(FigureId)> restore{};
        size_t                        bytes = 0;
    };
    // The second argument: undo closes it, so its steps stay where they are (redo
    // brings the figure back with its ID).
    void set_keep_for_reopen(std::function<Kept(FigureId, bool)> fn)
    {
        keep_for_reopen_ = std::move(fn);
    }
    // Copies the same to a duplicate of a figure (from, to).
    void set_on_figure_duplicated(std::function<void(FigureId, FigureId)> cb)
    {
        on_figure_duplicated_ = std::move(cb);
    }
    void set_on_window_close_request(WindowCloseRequestCallback cb)
    {
        on_window_close_request_ = std::move(cb);
    }

    // Process pending operations (call once per frame from main loop)
    // Returns true if active figure changed this frame
    bool process_pending();

    // Queue operations (safe to call from callbacks)
    // `on_created` (optional) is called once with the new figure's id when
    // the queued figure has been created.  Each call with one makes a figure of
    // its own; the calls without one of a frame make one figure.
    void queue_create(std::function<void(FigureId)> on_created = {});
    void queue_close(FigureId index);
    // Like queue_close(), but closing the last figure leaves the window empty
    // (start page) instead of asking to close the window (Ctrl+W / Q).
    void queue_close_keep_window(FigureId index);
    // Closes a figure that an undone step had opened, like
    // queue_close_keep_window(), and returns what opens it again as it was
    // (redo): with its ID, so that the steps made on it later find it, its tab
    // title and view.  Reopen Closed Figure does not list it.
    std::function<void()> queue_close_for_undo(FigureId index);
    void                  queue_switch(FigureId index);

    // Save/restore axis state for the current figure
    void save_active_state();

    // Generate default title for a figure
    static std::string default_title(FigureId index);

   private:
    FigureRegistry&       registry_;
    NewFigureHook         new_figure_hook_;
    std::vector<FigureId> ordered_ids_;   // Ordered list of registry IDs (tab order)
    std::unordered_map<FigureId, FigureViewModel> states_;
    FigureId                                      active_index_ = INVALID_FIGURE_ID;
    TabBar*                                       tab_bar_      = nullptr;

    // Convert positional index to FigureId and vice versa
    size_t id_to_pos(FigureId id) const;

    // Pending operations (processed in process_pending())
    // A figure closed by undo, for redo.
    struct UndoneFigure
    {
        FigureId                id = INVALID_FIGURE_ID;
        std::unique_ptr<Figure> figure{};
        FigureViewModel         state{};
        Kept                    kept{};
    };
    struct PendingClose
    {
        FigureId                      id          = INVALID_FIGURE_ID;
        bool                          keep_window = false;
        std::shared_ptr<UndoneFigure> undone{};   // where it goes ("": closed by the user)
    };
    FigureId                                   pending_switch_ = INVALID_FIGURE_ID;
    std::vector<PendingClose>                  pending_closes_;
    bool                                       pending_create_ = false;
    std::vector<std::function<void(FigureId)>> pending_create_callbacks_;

    // Callbacks
    FigureChangeCallback       on_figure_changed_;
    FigureCloseCallback        on_figure_closed_;
    WindowCloseRequestCallback on_window_close_request_;

    std::function<Kept(FigureId, bool)>     keep_for_reopen_;
    std::function<void(FigureId, FigureId)> on_figure_duplicated_;
    Kept                                    kept_;   // of the figure being closed

    // Recently closed figures (Reopen Closed Figure), oldest first.
    struct ClosedFigure
    {
        std::unique_ptr<Figure> figure;
        std::string             title;
        size_t                  bytes = 0;   // of its series and what is kept
        Kept                    kept{};
    };
    std::vector<ClosedFigure> closed_;
    size_t                    reopen_memory_limit_ = size_t{256} << 20;
    // Before a figure closes: what to keep of it, then the callback.
    void notify_closing(FigureId id, bool by_undo = false);
    // Removes @p id from the registry: kept for reopen_closed() when it has
    // data, destroyed otherwise.
    void discard_figure(FigureId id);
    bool close_figure(FigureId index, bool keep_window, UndoneFigure* undone);
    void open_undone(UndoneFigure& undone);

    // Internal helpers
    void   sync_tab_bar();
    void   ensure_states();
    size_t next_figure_number() const;

    std::function<std::vector<std::string>()> titles_elsewhere_;
};

}   // namespace spectra
