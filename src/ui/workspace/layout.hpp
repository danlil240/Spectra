#pragma once

// layout.hpp — shareable layout files (File > Save Layout / Open Layout).
//
// A layout is a workspace v4 JSON file with "layout_only": true.  It keeps the
// figures, subplot grid, axes limits / labels, series styles and colours,
// transform presets and dock arrangement, and for each series a data-binding
// URI instead of its data.  Opening it builds empty figures and re-resolves
// every binding (binding_resolver.hpp), so a teammate can open the same
// dashboard against their own CSV files or live topics.

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <spectra/fwd.hpp>
#include <string>
#include <vector>

#include "binding_resolver.hpp"
#include "core/live_objects.hpp"
#include "workspace.hpp"

namespace spectra
{

class FigureRegistry;
class Series;

// One series of an opened layout and what its binding resolved to.
struct LayoutBindingSlot
{
    FigureId                         figure_id  = INVALID_FIGURE_ID;
    uint32_t                         axes_index = 0;
    SeriesRef<const Series>          series;
    std::string                      uri;     // "" = no binding saved
    std::string                      label;   // saved series label
    BindingResult                    result;
    std::vector<LayoutTransformStep> steps;   // the axes' saved transform steps
    bool        fit_view = false;   // the axes showed all its data before this one was bound
    std::string log{};   // name of the log it was saved with: its time shift is for that one
};

struct LayoutOpenResult
{
    std::vector<FigureId>          figure_ids;   // registered, in file order
    std::vector<LayoutBindingSlot> slots;        // every rebuilt series
    std::vector<std::string>       logs;         // the logs the layout was made from

    size_t count(BindingStatus status) const;
};

// Builds and registers one figure per layout figure (Workspace::build_layout_figure
// + Workspace::apply) and resolves every series binding through @p resolver.
// A plain workspace (layout_only == false) gets its figures without series.
// Unresolved series stay empty and get the unresolved_label() as legend label.
LayoutOpenResult instantiate_layout(const WorkspaceData&   data,
                                    FigureRegistry&        registry,
                                    const BindingResolver& resolver);

// Re-resolve one slot (e.g. after the user picked a replacement binding);
// updates slot.uri, slot.result, the series binding and its label.
// Returns false when the slot's series no longer exists.
bool rebind_slot(LayoutBindingSlot&     slot,
                 const std::string&     uri,
                 FigureRegistry&        registry,
                 const BindingResolver& resolver);

// Data from another file may lie outside of the view.  Call note_view() for the
// slots that are about to be bound again and show_data() once all of them are:
// an axes that showed all its data does so again, and one that shows none of
// the new data is fitted.  Another view stays.
void note_view(LayoutBindingSlot& slot, const FigureRegistry& registry);
void show_data(const LayoutBindingSlot& slot, const FigureRegistry& registry);

// The binding that the slot's series has: slot.uri, with the very file it is read from.
std::string series_binding(const LayoutBindingSlot& slot);

// Takes the samples out of the slot's series.
void clear_slot(const LayoutBindingSlot& slot, const FigureRegistry& registry);

// Resolve a slot again that waited for the file it was found in.  Returns false
// when the slot's series no longer exists.
bool refill_slot(LayoutBindingSlot&     slot,
                 FigureRegistry&        registry,
                 const BindingResolver& resolver);

// CSV bindings of a layout file name a file without its folder, and opening the
// layout searches for it (Workspace::layout_search_dirs()).  Where that would
// find another file of the same name, or the layout uses two of that name, the
// binding gets the path from the layout's folder.  @p files: path of the file
// behind the source of each binding.  WorkspaceData::followed_files follow their
// bindings.  Call after Workspace::set_layout_data_dirs().
void keep_csv_files(WorkspaceData&                            data,
                    const std::string&                        layout_path,
                    const std::map<std::string, std::string>& files);

// The bindings of a layout that uses one log do not name it (DataBinding::file): it opens
// with another one.  With several logs they do, by the path from the layout's folder;
// find_log_files() makes them whole paths again when the layout is opened.
void keep_log_files(WorkspaceData& data, const std::string& layout_path);
void find_log_files(WorkspaceData& data, const std::string& layout_path);

// Legend label of a series whose binding could not be resolved.
std::string unresolved_label(const std::string& label, const std::string& uri);

// The live series @p series of figure @p figure_id, or nullptr if the figure or
// series is gone.
Series* find_series(const FigureRegistry&          registry,
                    FigureId                       figure_id,
                    const SeriesRef<const Series>& series);

// Rewrites the figure ids in a DockSystem state string ("figure" and
// "figures" of each leaf pane and "active").  @p map returns the replacement
// id, or nullopt to keep it.  Files store figure positions (0, 1, ...) instead
// of this session's ids; dock_arrange::restore_saved() reads them.
std::string remap_dock_figures(const std::string&                                      dock_state,
                               const std::function<std::optional<FigureId>(FigureId)>& map);

// Most-recently used layout files (File > Recent Layouts), one absolute path
// per line in <config dir>/recent_layouts.txt.
class RecentLayouts
{
   public:
    static constexpr size_t DEFAULT_MAX_ENTRIES = 10;

    // Empty path = in memory only.
    explicit RecentLayouts(std::string path = {}, size_t max_entries = DEFAULT_MAX_ENTRIES);

    static std::string default_path();

    bool load();
    bool save() const;
    // Moves @p file to the front (absolute, normalized) and saves.
    void push(const std::string& file);
    void remove(const std::string& file);
    void clear();

    const std::vector<std::string>& entries() const { return entries_; }
    bool                            empty() const { return entries_.empty(); }

   private:
    // Another window or another Spectra may have changed the list since.
    void reload();

    std::string              path_;
    size_t                   max_entries_;
    std::vector<std::string> entries_;
};

}   // namespace spectra
