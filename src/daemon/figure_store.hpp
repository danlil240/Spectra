#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <spectra/figure.hpp>

#include "../ipc/figure_document.hpp"
#include "../ipc/message.hpp"
#include "topic_live_view.hpp"

namespace spectra::daemon
{

// The backend's figures: one core Figure each (the one the windows show),
// changed in place by the clients' requests as the C++ API would change it.
// Next to each Figure the store keeps only what the Figure does not hold: the
// client numbering of its axes and series (creation order; the Figure orders
// series axes by axes), the type each series was created as, the series that
// are not built, and the axes that follow topic data.
//
// What the windows were sent is not the store's: a WindowFeed (window_feed.hpp)
// keeps it, told of each change through Observer.
//
// Thread-safe: every public method takes the store's lock; the observer is
// called with it held.
class FigureStore
{
   public:
    FigureStore()                              = default;
    FigureStore(const FigureStore&)            = delete;
    FigureStore& operator=(const FigureStore&) = delete;

    // --- Figure lifecycle ---

    // Create a new figure with default state. Returns the figure ID.
    uint64_t create_figure(const std::string& title  = "Figure",
                           uint32_t           width  = DEFAULT_WINDOW_WIDTH,
                           uint32_t           height = DEFAULT_WINDOW_HEIGHT);

    // Remove a figure by ID. Returns true if found and removed.
    bool remove_figure(uint64_t figure_id);

    // --- Axes management ---

    // Update the subplot grid dimensions for a figure.
    void set_grid(uint64_t figure_id, int32_t rows, int32_t cols);

    // Read the current subplot grid dimensions. Returns false if the figure is unknown.
    bool get_grid(uint64_t figure_id, int32_t& rows, int32_t& cols) const;

    // Add an axes to a figure, in its next grid cell: autoscaled, with no
    // explicit limits, as Figure::subplot() makes one (REQ_CREATE_AXES).
    // Returns the axes index.
    uint32_t add_axes(uint64_t figure_id, bool is_3d = false);

    // The axes at 1-based position @p index of a @p rows x @p cols grid (the
    // figure's grid grows to it).  The figure's own grid gives the axes that is
    // there; a cell that is taken otherwise, the next free one.  -1 for a position
    // that does not exist.  *created is true when a new axes was added.
    int32_t add_subplot(uint64_t figure_id,
                        int32_t  rows,
                        int32_t  cols,
                        int32_t  index,
                        bool     is_3d,
                        bool*    created = nullptr);

    // The same with explicit x and y limits (and z 0..1 for a 3D axes).
    uint32_t add_axes(uint64_t figure_id,
                      double   x_min,
                      double   x_max,
                      double   y_min,
                      double   y_max,
                      bool     is_3d = false);

    // Add (or get) the twinx() twin of 2D axes @p host_index: an axes sharing
    // the host's plot area and x axis, with its own y axis on the right.
    // Returns its index (the host's own index when it is a twin, its existing
    // twin when it has one), or -1 for an unknown figure / axes or a 3D axes.
    // *created is true when a new axes was added.
    int32_t add_twin_axes(uint64_t figure_id, uint32_t host_index, bool* created = nullptr);

    // Set axis limits. Returns a DiffOp for broadcasting.
    ipc::DiffOp set_axis_limits(uint64_t figure_id,
                                uint32_t axes_index,
                                double   x_min,
                                double   x_max,
                                double   y_min,
                                double   y_max);

    // Set 3D z-axis limits. Returns a DiffOp for broadcasting.
    ipc::DiffOp set_axis_zlimits(uint64_t figure_id,
                                 uint32_t axes_index,
                                 double   z_min,
                                 double   z_max);

    // --- Topic-fed axes ---
    // Only the backend sees topic samples, so it fits axes fed by a topic
    // subscription: they follow their data until a client sets limits or the
    // user scrolls the axes in a window.
    void set_follow_data(uint64_t figure_id, uint32_t axes_index, bool follow);
    bool follows_data(uint64_t figure_id, uint32_t axes_index) const;

    // Fit a following axes to all of its series (5% padding). Returns the limit
    // ops to broadcast; empty when the axes does not follow, has no finite data
    // or already shows those limits.
    std::vector<ipc::DiffOp> fit_followed_axes(uint64_t figure_id, uint32_t axes_index);

    // The live time window of a 2D axes that shows topics (topic_live_view.hpp).
    // These have no DiffOp: publish the figure as changed.
    //
    // start_live_window() is start_live_view() on the axes; an axes with a live
    // window no longer follows its data by fitting.
    LiveView start_live_window(uint64_t          figure_id,
                               uint32_t          axes_index,
                               float             seconds,
                               const TopicShape& topic);
    // End the live window and fit all data again.
    void end_live_window(uint64_t figure_id, uint32_t axes_index);
    // This axes and those of the figure that share its x, and so its window.
    std::vector<uint32_t> axes_sharing_x(uint64_t figure_id, uint32_t axes_index);
    // start_date_axis() on the axes; true if it became one of dates.
    bool start_date_axis(uint64_t figure_id, uint32_t axes_index, double first_x);
    // keep_newest_in_view() on the axes; true if its view moved.
    bool keep_newest_in_view(uint64_t figure_id, uint32_t axes_index, double newest_x);

    // Where the data of a series comes from (Series::data_binding()).
    void set_series_data_binding(uint64_t figure_id, uint32_t series_index, const std::string& uri);
    std::string series_data_binding(uint64_t figure_id, uint32_t series_index);

    // Apply the built-in plot style `name` (StyleSheet) to a figure: new axes
    // and series follow it, existing ones are restyled like Figure::apply_style.
    // Returns false (no change) for an unknown figure or style.
    bool set_figure_style(uint64_t figure_id, const std::string& name, ipc::DiffOp* op_out);

    // Set grid visibility. Returns a DiffOp.
    ipc::DiffOp set_grid_visible(uint64_t figure_id, uint32_t axes_index, bool visible);

    // --- Text annotations (2D axes) ---
    // Each returns false (no change, no revision bump) when the figure, axes or
    // annotation index does not exist; on success *op_out holds the diff.

    // REQ_ADD_ANNOTATION: append an annotation to a 2D axes with the
    // AnnotationState properties @p props set from @p state (the others keep
    // a new annotation's defaults).  Nothing is added when the change does
    // not apply; @p why then says why.  Publish with
    // WindowFeed::window_updates(..., {figure_id}).
    bool add_annotation(uint64_t                  figure_id,
                        uint32_t                  axes_index,
                        std::span<const uint16_t> props,
                        std::span<const uint8_t>  state,
                        std::string*              why);

    // Remove every annotation of an axes.
    bool clear_annotations(uint64_t figure_id, uint32_t axes_index, ipc::DiffOp* op_out);

    // Number of annotations on an axes (0 when unknown).
    size_t annotation_count(uint64_t figure_id, uint32_t axes_index) const;

    // True when the figure has an axes @p axes_index (client numbering).
    bool has_axes(uint64_t figure_id, uint32_t axes_index) const;

    // --- Series management ---

    // Add a series to a figure's axes. Returns the series index.
    uint32_t add_series(uint64_t           figure_id,
                        const std::string& name = "",
                        const std::string& type = "line");

    // Add a series of @p type ("line", "scatter", "chunked_line", "shapes",
    // "custom:<plugin type>", "line3d", "scatter3d", "surface", "mesh",
    // "shapes3d", "bar", "histogram", "band", "stem", "box", "violin",
    // "image", "contour") with its type's defaults and no
    // samples, and return a DiffOp for broadcasting to agents.  A 3D type on
    // a 2D axes (or the reverse), an unknown type or axes keeps a slot with
    // no series.  out_index receives the new series index.
    ipc::DiffOp add_series_with_diff(uint64_t           figure_id,
                                     const std::string& name,
                                     const std::string& type,
                                     uint32_t           axes_index,
                                     uint32_t&          out_index);

    // Per-point colormap values of a scatter (empty clears them); returns a
    // SET_SERIES_COLOR_VALUES op in `op_out`.  false (and no op) when the
    // series does not exist.
    bool set_series_color_values(uint64_t           figure_id,
                                 uint32_t           series_index,
                                 std::vector<float> values,
                                 ipc::DiffOp*       op_out);

    // Remove a series from a figure. Returns a DiffOp for broadcasting.
    // Every later series index shifts down by one. When the figure or index
    // does not exist nothing changes (no revision bump) and *removed_out is
    // set to false; callers must not broadcast the returned op in that case.
    ipc::DiffOp remove_series(uint64_t figure_id,
                              uint32_t series_index,
                              bool*    removed_out = nullptr);

    // REQ_SET_SAMPLES: series @p series_index of @p figure_id takes the
    // samples in @p bytes, a SeriesData buffer (doc::encode_samples) of its
    // type, offsets included.  A box plot or violin that has data is built
    // again at its place with the new samples (same slot, node ID and
    // properties).  The windows get the samples whole: publish with
    // WindowFeed::window_updates(..., {figure_id}).  False, with nothing
    // changed, the reason in @p why and the status for the client in @p code
    // (404: no such figure or series; 403: an app's figure; 400: a buffer
    // that does not verify or is for another type).  A series that is not
    // built (a 3D type on a 2D axes) takes any valid buffer and stays as it is.
    bool set_series_samples(uint64_t                 figure_id,
                            uint32_t                 series_index,
                            std::span<const uint8_t> bytes,
                            std::string*             why  = nullptr,
                            int*                     code = nullptr);

    // Topics (backend only, no wire message): the points of a line or
    // scatter series (2D or 3D) become @p data, interleaved x,y(,z), with
    // no offsets.  Returns a SET_SERIES_DATA op that marks the figure
    // changed; nothing changes for another type or no such series.
    ipc::DiffOp set_series_points(uint64_t                   figure_id,
                                  uint32_t                   series_index,
                                  const std::vector<double>& data);

    // Append data to a line or scatter series (2D or 3D; streaming): points
    // interleaved x,y(,z), offsets from the series' origin (its x_offset /
    // y_offset).  Returns an APPEND_SERIES_DATA op with the appended points.
    // When max_points > 0 the series is trimmed to its newest max_points
    // points (rolling window).  Other series do not change.
    ipc::DiffOp append_series_data(uint64_t                   figure_id,
                                   uint32_t                   series_index,
                                   const std::vector<double>& data,
                                   size_t                     max_points = 0);

    // Set live streaming FPS for a figure. 0 disables live streaming.
    void set_live_fps(uint64_t figure_id, float fps);

    // Interactive parameter knobs (shown in the PARAMETERS panel).
    bool add_knob(const ipc::SnapshotKnobState& knob);

    // REQ_SET_PROPERTIES: sets the properties @p props (property IDs of the
    // node's doc state table) of one node of a figure this store draws to
    // their values in @p state, a buffer of that table.  @p index is the axes
    // or series in client numbering; @p annotation an annotation of axes
    // @p index.  False, with the figure unchanged and the reason in @p why,
    // for an unknown or app figure, a node it does not have, a series that is
    // not built, or a state that does not verify or names a property the
    // table lacks.  Publish the change with
    // WindowFeed::window_updates(..., {figure_id}).
    bool set_properties(uint64_t                  figure_id,
                        ipc::PropertyNode         node,
                        uint32_t                  index,
                        uint32_t                  annotation,
                        std::span<const uint16_t> props,
                        std::span<const uint8_t>  state,
                        std::string*              why);

    // REQ_APPLY_OPS from a window: applies @p ops (by node ID) to the Figure
    // of a figure this store draws, all or none, and (through the observer)
    // to what the windows were sent, as each window applies the STATE_OPS
    // that follows to its cache.  A removed series keeps its slot, marked
    // removed, so that clients' series numbers stay; a created series takes
    // the slot a window removed it from (an undo, a replacement), or a new
    // slot at the end (a new series: a window's paste or plot), typed as the
    // series the window built; a moved series keeps its slot, with its new
    // axes.  Bumps the revision.  False, with nothing changed and the reason
    // in @p why, for an unknown or app figure, or an op that does not apply
    // to the Figure or to what the windows were sent (ipc::apply_ops()).
    bool apply_ops(uint64_t figure_id, std::span<const ipc::SeriesOp> ops, std::string* why);

    // ipc::follow_points() on the Figure of @p figure_id, before apply_ops():
    // the points a window's request names may have moved since it was made.
    void follow_points(uint64_t figure_id, std::span<ipc::SeriesOp> ops);

    // Whether series @p series_index of @p figure_id was removed by a window
    // (apply_ops()): requests that name it are refused.
    bool series_removed(uint64_t figure_id, uint32_t series_index) const;

    // --- Snapshot / Diff ---

    // A STATE_SNAPSHOT of all figures (or a subset by ID): each figure's id,
    // title, window group and live FPS, and the knobs.  The figures
    // themselves reach the windows as documents (WindowFeed::documents()).
    ipc::StateSnapshotPayload snapshot() const;
    ipc::StateSnapshotPayload snapshot(const std::vector<uint64_t>& figure_ids) const;

    // Adds the figures of an incoming StateSnapshotPayload (app → backend
    // push): empty figures with the snapshot's titles, which attach_document()
    // builds from the app's documents, and its knobs.  The figures of other
    // clients stay: one that has an id of the snapshot keeps it.
    // Returns the IDs here, in the snapshot's order.
    std::vector<uint64_t> load_snapshot(const ipc::StateSnapshotPayload& snap);

    // Apply a DiffOp to the store (used when receiving EVT_INPUT mutations).
    // Returns true if the op was applied successfully.
    bool apply_diff_op(const ipc::DiffOp& op);

    // Current revision number.
    ipc::Revision revision() const;

    // --- An app's figures (protocol 1.2) ---
    //
    // An app's figure is built from the document the app pushed (a
    // "document figure", whose axes and series snapshot() leaves out and the
    // requests of other clients do not reach).

    // Gives figure @p figure_id (from load_snapshot()) the document its app
    // pushed.  False when there is no such figure or the document does not
    // build.
    bool attach_document(uint64_t figure_id, ipc::FigureDocument document);
    // New properties (a FigureDoc buffer) for a document figure.
    bool set_document_properties(uint64_t figure_id, std::vector<uint8_t> doc);
    // Samples for one series of a document figure.
    bool store_document_samples(uint64_t figure_id, ipc::FigureSamples samples);
    bool is_document_figure(uint64_t figure_id) const;

    // Figure @p figure_id's document, with every series' samples when
    // @p samples, for a client or an export; what the windows were sent stays
    // as it is.  nullopt when there is no such figure, or (@p samples) when a
    // series has more samples than a message holds.
    std::optional<ipc::FigureDocument> document(uint64_t figure_id, bool samples) const;
    // The Figure of @p figure_id, for export; null when there is no such
    // figure.  Valid until the next store call.
    const Figure* live_figure(uint64_t figure_id);

    // --- Queries ---

    // Type name of a series ("line", "bar", ...), or "" when it does not exist.
    std::string series_type(uint64_t figure_id, uint32_t series_index) const;

    // Whether the series takes its samples whole only (box, violin, bar,
    // image, surface, ...): REQ_APPEND_DATA is for line and scatter series.
    bool has_structured_data(uint64_t figure_id, uint32_t series_index) const;

    // Whether other clients may change figure @p figure_id; *why says why not
    // (unknown, or drawn by its app).
    bool accepts_requests(uint64_t figure_id, std::string* why = nullptr) const;

    // Grid visibility of an axes. Returns false if not found.
    bool get_grid_visible(uint64_t figure_id, uint32_t axes_index, bool& visible) const;

    size_t                figure_count() const;
    std::vector<uint64_t> all_figure_ids() const;
    bool                  has_figure(uint64_t figure_id) const;

    // Get current axis limits for a figure's axes. Returns false if not found.
    bool get_axis_limits(uint64_t figure_id,
                         uint32_t axes_index,
                         double&  x_min,
                         double&  x_max,
                         double&  y_min,
                         double&  y_max) const;

    // --- What a WindowFeed sees ---

    // A figure as the windows get it.
    struct FigureView
    {
        uint64_t      id           = 0;
        const Figure* figure       = nullptr;   // never null
        uint32_t      window_group = 0;
        float         live_fps     = 0.0f;
        bool          from_app     = false;   // an app's document figure
    };
    // The figures, under the store's lock (read()).
    class Reader
    {
       public:
        std::optional<FigureView> find(uint64_t figure_id) const;
        ipc::Revision             revision() const;

       private:
        friend class FigureStore;
        explicit Reader(const FigureStore& store) : store_(store) {}
        const FigureStore& store_;
    };
    // Calls @p fn with the store locked.
    void read(const std::function<void(const Reader&)>& fn) const;

    // Told of the changes the windows get other than through a figure's
    // document: series samples, and series built again.  Called with the
    // store's lock held, so an observer that reads the store only through
    // read() and these calls is guarded by that lock.  Series are named by
    // Series::instance_id().
    class Observer
    {
       public:
        virtual ~Observer() = default;
        // Figure @p figure_id is new, removed or built again: forget it.
        virtual void figure_reset(uint64_t figure_id) = 0;
        // Series @p series has new samples, which the windows get whole.
        virtual void samples_replaced(uint64_t figure_id, uint64_t series) = 0;
        // @p points points were appended to series @p series, which then
        // keeps its newest @p keep (0: all).
        virtual void points_appended(uint64_t figure_id,
                                     uint64_t series,
                                     size_t   points,
                                     uint32_t keep) = 0;
        // Series @p from is now series @p to (built again, or moved to
        // other axes), or is gone (@p to 0).
        virtual void series_replaced(uint64_t figure_id, uint64_t from, uint64_t to) = 0;
        // apply_ops(): whether @p ops apply to what the windows were sent;
        // false, with the reason in @p why, refuses them.  ops_applied()
        // follows when they applied to the Figure too.
        virtual bool ops_check(uint64_t                       figure_id,
                               std::span<const ipc::SeriesOp> ops,
                               std::string*                   why)                           = 0;
        virtual void ops_applied(uint64_t figure_id, const Figure& figure) = 0;
    };
    // One observer at a time (null: none).
    void set_observer(Observer* observer);

   private:
    mutable std::mutex mu_;
    ipc::Revision      revision_       = 0;
    uint64_t           next_figure_id_ = 1;
    Observer*          observer_       = nullptr;

    // A series in the order its clients number them (creation order across
    // the figure; the Figure orders them axes by axes).
    struct SeriesSlot
    {
        uint64_t    id         = 0;   // Series::instance_id() in the Figure; 0 = not built
        uint32_t    axes_index = 0;   // the axes, in client numbering
        std::string type;             // as the client named it
        // Removed by a window (apply_ops()): the slot keeps its number and the
        // node ID of its series, which an undo creates again.
        bool     removed = false;
        uint64_t node_id = 0;
        // The kind (series_kind()) of the series a window removed: a Create
        // of another kind in its place (a plot-kind change) retypes the slot.
        std::string removed_kind;
        // A series that is not built (a 3D type on a 2D axes, no such axes)
        // keeps only its label.
        std::string name;
    };
    // The slot of a series a window made (apply_ops()): typed and labelled
    // as @p s.  axes_index and id are left to the caller.
    static SeriesSlot slot_for_window_series(const Series& s);
    // The type name of a built series, as clients name it ("line", "box");
    // "" for one clients do not make (shapes, mesh, plugin).
    static std::string series_kind(const Series& s);

    struct FigureData
    {
        uint64_t                id           = 0;
        float                   live_fps     = 0.0f;
        uint32_t                window_group = 0;       // from the app's document
        bool                    from_app     = false;   // the app's document figure
        std::vector<uint32_t>   follow_axes;            // axes fitted to topic data
        std::unique_ptr<Figure> live;                   // the figure; never null

        // The Figure's axes and series in client numbering (an app's figure
        // has none: other clients do not reach it).
        std::vector<AxesBase*>  axes;
        std::vector<SeriesSlot> series;

        // An app's figure: the document its properties last came in, which
        // the next one updates.
        std::vector<uint8_t> app_doc;
    };

    std::unordered_map<uint64_t, FigureData> figures_;
    std::vector<uint64_t>                    figure_order_;   // insertion order
    std::vector<ipc::SnapshotKnobState>      knobs_;          // interactive parameter knobs

    // Bump revision (caller must hold lock).
    void bump_revision() { ++revision_; }

    // The rest take the lock as held.

    // A figure other clients may change: known and not an app's.
    FigureData* owned(uint64_t figure_id);
    // Axes / series @p index in client numbering, or null.
    static AxesBase* axes_at(FigureData& fd, uint32_t index);
    static Series*   series_at(FigureData& fd, uint32_t index);
    static Series*   series_by_id(FigureData& fd, const SeriesSlot& slot);
    // The client number of axes @p ax (twins included), or -1.
    static int32_t            axes_index_of(const FigureData& fd, const AxesBase* ax);
    ipc::StateSnapshotPayload snapshot_locked(const std::vector<uint64_t>& figure_ids) const;
    // add_axes(), with the limits x_min, x_max, y_min, y_max when given, in
    // grid cell @p slot (-1, or one that is taken: the next free one).
    uint32_t new_axes(FigureData& fd, bool is_3d, const double* limits, int slot = -1);
    // Applies @p op (client numbering) to the Figure.  False when it names
    // nothing there or is not an op a figure takes.
    bool apply(FigureData& fd, const ipc::DiffOp& op);
    // Builds the series of @p slot again at its place in its axes, with its
    // properties, node ID and the samples @p bytes (a box plot or violin
    // takes its data once).  Null, with nothing changed, when the samples
    // do not apply.
    Series* rebuild_with_samples(FigureData& fd, SeriesSlot& slot, std::span<const uint8_t> bytes);
    // Tell the observer (when there is one).
    void note_samples(const FigureData& fd, const Series* s);
    void note_reset(uint64_t figure_id);
};

}   // namespace spectra::daemon
