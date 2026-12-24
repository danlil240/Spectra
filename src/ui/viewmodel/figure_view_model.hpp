#pragma once

#include <cstdint>
#include <functional>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/fwd.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#include "draw/series_look.hpp"
#include "ui/input/view_history.hpp"
#include "ui/viewmodel/alive_token.hpp"
#include "ui/viewmodel/axes_view_model.hpp"
#include "ui/viewmodel/series_view_model.hpp"

namespace spectra
{

class UndoManager;

/**
 * FigureViewModel — View-layer state for a single Figure.
 *
 * Part of the Model/ViewModel separation.
 *
 * The core Figure class is the *model*: it owns pure data (axes, series,
 * style, legend, config).  FigureViewModel is the *view-model*: it owns
 * all per-figure UI state that the renderer, inspector, tab bar, and
 * interaction subsystems need but that is NOT part of the data model.
 *
 * Phase 1: Absorbed the fields previously in FigureState (figure_manager.hpp).
 *          FigureState remains a type alias for backward compatibility.
 * Phase 2: Migrated per-figure state from WindowUIContext into ViewModel.
 * Phase 3: All fields behind accessor methods.  Setters fire ChangeCallback
 *          with a ChangeField tag.  Optional UndoManager integration pushes
 *          undoable actions for key property mutations (title, modified,
 *          3D mode, selection).
 */
class FigureViewModel : public SeriesLooks
{
   public:
    // ── Enumeration of mutable properties (Phase 3) ──────────────────
    enum class ChangeField
    {
        SelectedSeriesIndex,
        SelectedAxesIndex,
        InspectorScrollY,
        IsModified,
        CustomTitle,
        HomeLimits,
        ZoomCache,
        AxesSnapshots,
    };

    FigureViewModel() = default;
    explicit FigureViewModel(FigureId id, Figure* model = nullptr);

    // ── Model reference ──────────────────────────────────────────────
    Figure* model() const { return model_; }
    void    set_model(Figure* m);   // and the child view models' figure

    FigureId figure_id() const { return figure_id_; }
    void     set_figure_id(FigureId id) { figure_id_ = id; }

    // ── Undo integration (Phase 3) ───────────────────────────────────
    // When non-null, setters for key properties push UndoActions.
    void         set_undo_manager(UndoManager* mgr);   // and the child view models'
    UndoManager* undo_manager() const { return undo_mgr_; }

    // ── Axis limit snapshots (restored on tab switch) ────────────────
    struct AxesSnapshot
    {
        AxisLimits x_limits;
        AxisLimits y_limits;
    };

    void save_axes_state();
    void restore_axes_state();

    // ── Change notification (Phase 3: fully wired) ───────────────────
    using ChangeCallback = std::function<void(FigureViewModel&, ChangeField)>;
    void set_on_changed(ChangeCallback cb) { on_changed_ = std::move(cb); }

    // ── Accessor methods (Phase 3: encapsulated, notify on change) ───

    // Axes snapshots
    const std::vector<AxesSnapshot>& axes_snapshots() const { return axes_snapshots_; }
    std::vector<AxesSnapshot>&       axes_snapshots_mut() { return axes_snapshots_; }

    // Inspector selection state
    int  selected_series_index() const { return selected_series_index_; }
    void set_selected_series_index(int idx);

    int  selected_axes_index() const { return selected_axes_index_; }
    void set_selected_axes_index(int idx);

    // Scroll positions
    float inspector_scroll_y() const { return inspector_scroll_y_; }
    void  set_inspector_scroll_y(float y);

    // Modified flag
    bool is_modified() const { return is_modified_; }
    void set_is_modified(bool v);

    // Custom title
    const std::string& custom_title() const { return custom_title_; }
    void               set_custom_title(const std::string& title);

    // Initial axes limits for Home button
    using InitialLimits = HomeView;
    // The limits @p ax started with, or nullptr.  Keyed by instance ID, so
    // an entry of a destroyed axes can never be picked up by a new object.
    const InitialLimits* home_limits_for(const Axes* ax) const;
    void                 set_home_limit(Axes* ax, const InitialLimits& lim);
    // Drops @p ax's home limits; @p ax must still be alive (its ID is read).
    void forget_home(const Axes* ax);

    // Initial 3D cameras for Home: the camera each 3D axes started with.
    // Home turns the view back to its azimuth / elevation / projection (the
    // framing is fitted to the data); an axes without one gets the default
    // start orientation (see restore_home_camera).
    void          set_home_camera(const Axes3D* ax, const Camera& camera);
    const Camera* home_camera(const Axes3D* ax) const;

    // Turn @p ax back to its Home orientation and projection (stored camera,
    // else the default 45 / 30 degree start view).  Target and distance stay
    // as they are (Home fits them to the data first).
    void restore_home_camera(Axes3D& ax) const;

    // Zoom cache
    float cached_data_min() const { return cached_data_min_; }
    float cached_data_max() const { return cached_data_max_; }
    bool  zoom_cache_valid() const { return zoom_cache_valid_; }
    // What the extents were taken from (zoom_data_key(), ui/app/zoom_level.hpp).
    std::uint64_t zoom_cache_key() const { return zoom_cache_key_; }
    void          set_zoom_cache(float data_min, float data_max, std::uint64_t key);
    // Y extent for the status-bar zoom (S3-17), set together with the X one.
    float cached_data_y_min() const { return cached_data_y_min_; }
    float cached_data_y_max() const { return cached_data_y_max_; }
    void  set_zoom_cache_y(float data_min, float data_max)
    {
        cached_data_y_min_ = data_min;
        cached_data_y_max_ = data_max;
    }
    void invalidate_zoom_cache();

    // ── Sub-ViewModels ───────────────────────────────────────────────
    // Lazy-created per-axes and per-series view-models.  Callers use
    // get_or_create to obtain a ViewModel that inherits this VM's
    // UndoManager automatically.

    AxesViewModel&   get_or_create_axes_vm(Axes* ax);
    SeriesViewModel& get_or_create_series_vm(Series* s);

    AxesViewModel*   find_axes_vm(Axes* ax);
    SeriesViewModel* find_series_vm(Series* s);

    // The series with this view's overrides (creates no view model).
    SeriesLook look_of(const Series& series) const override;

    // Housekeeping only: entries are keyed by instance ID (never reused), so
    // a destroyed axes' / series' entry can never be picked up by a new
    // object.  @p ax / @p s must still be alive (their ID is read).
    void remove_axes_vm(Axes* ax);
    void remove_series_vm(Series* s);

   private:
    FigureId figure_id_ = INVALID_FIGURE_ID;
    Figure*  model_     = nullptr;

    // Inspector / selection
    int   selected_series_index_ = -1;
    int   selected_axes_index_   = -1;
    float inspector_scroll_y_    = 0.0f;

    // Figure metadata
    bool        is_modified_ = false;
    std::string custom_title_;

    // Axes snapshots (restored on tab switch)
    std::vector<AxesSnapshot> axes_snapshots_;

    // Home limits / cameras — keyed by AxesBase::instance_id()
    std::unordered_map<std::uint64_t, InitialLimits> home_limits_;
    std::unordered_map<std::uint64_t, Camera>        home_cameras_;

    // Zoom cache
    float         cached_data_min_   = 0.0f;
    float         cached_data_max_   = 0.0f;
    float         cached_data_y_min_ = 0.0f;
    float         cached_data_y_max_ = 0.0f;
    std::uint64_t zoom_cache_key_    = 0;
    bool          zoom_cache_valid_  = false;

    // Sub-ViewModels — keyed by instance ID (never reused): an entry of a
    // destroyed axes/series can never be picked up by a new object.
    std::unordered_map<std::uint64_t, AxesViewModel>   axes_vms_;
    std::unordered_map<std::uint64_t, SeriesViewModel> series_vms_;

    // Change notification
    ChangeCallback on_changed_;
    void           notify_changed(ChangeField field);

    // Undo
    UndoManager* undo_mgr_         = nullptr;
    bool         suppressing_undo_ = false;   // guard against re-entrant undo pushes
    AliveToken   alive_;                      // the steps' check that this is still there
};

}   // namespace spectra
