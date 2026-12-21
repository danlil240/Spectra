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

namespace spectra::daemon
{

// Authoritative figure model owned by the backend daemon.
// All mutations go through this class; it tracks revisions and can
// produce STATE_SNAPSHOT and STATE_DIFF payloads.
// Thread-safe — all public methods lock the internal mutex.
class FigureModel
{
   public:
    FigureModel() = default;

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
    // not apply; @p why then says why.  Publish with window_updates(...,
    // {figure_id}).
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
    // window_updates(..., {figure_id}).  False, with nothing changed, the
    // reason in @p why and the status for the client in @p code (404: no
    // such figure or series; 403: an app's figure; 400: a buffer that does
    // not verify or is for another type).  A series that is not built (a 3D
    // type on a 2D axes) takes any valid buffer and stays as it is.
    bool set_series_samples(uint64_t                 figure_id,
                            uint32_t                 series_index,
                            std::span<const uint8_t> bytes,
                            std::string*             why  = nullptr,
                            int*                     code = nullptr);

    // Topics (backend only, no wire message): the points of a line or
    // scatter series (2D or 3D) become @p data, interleaved x,y(,z), with
    // no offsets.  Returns a SET_SERIES_DATA op that marks the figure
    // changed; nothing changes for another type or no such series.
    ipc::DiffOp set_series_points(uint64_t                  figure_id,
                                  uint32_t                  series_index,
                                  const std::vector<float>& data);

    // Append data to a line or scatter series (2D or 3D; streaming): points
    // interleaved x,y(,z), offsets from the series' origin (its x_offset /
    // y_offset).  Returns an APPEND_SERIES_DATA op with the appended points.
    // When max_points > 0 the series is trimmed to its newest max_points
    // points (rolling window).  Other series do not change.
    ipc::DiffOp append_series_data(uint64_t                  figure_id,
                                   uint32_t                  series_index,
                                   const std::vector<float>& data,
                                   size_t                    max_points = 0);

    // Set live streaming FPS for a figure. 0 disables live streaming.
    void set_live_fps(uint64_t figure_id, float fps);

    // Interactive parameter knobs (shown in the PARAMETERS panel).
    bool add_knob(const ipc::SnapshotKnobState& knob);
    bool set_knob_value(const std::string& name, float value);

    // --- Snapshot / Diff ---

    // A STATE_SNAPSHOT of all figures (or a subset by ID): each figure's id,
    // title, window group and live FPS, and the knobs.  The figures
    // themselves reach the windows as documents (documents()).
    ipc::StateSnapshotPayload snapshot() const;
    ipc::StateSnapshotPayload snapshot(const std::vector<uint64_t>& figure_ids) const;

    // Replace all figures from an incoming StateSnapshotPayload (app → backend
    // push): empty figures with the snapshot's ids and titles, which
    // attach_document() fills, and its knobs.  Returns the figure IDs.
    std::vector<uint64_t> load_snapshot(const ipc::StateSnapshotPayload& snap);

    // Apply a DiffOp to the model (used when receiving EVT_INPUT mutations).
    // Returns true if the op was applied successfully.
    bool apply_diff_op(const ipc::DiffOp& op);

    // Current revision number.
    ipc::Revision revision() const;

    // --- What the windows get (protocol 1.2) ---
    //
    // A figure's state is a core Figure: the one the windows show, which
    // reaches them as a document (STATE_DOCUMENT and its samples).  The
    // requests above change it in place; an app's figure is built from the
    // document the app pushed (a "document figure", whose axes and series
    // snapshot() leaves out and the requests of other clients do not reach).

    // Gives figure @p figure_id (from load_snapshot()) the document its app
    // pushed.  False when there is no such figure or the document does not
    // build.
    bool attach_document(uint64_t figure_id, ipc::FigureDocument document);
    // New properties (a FigureDoc buffer) for a document figure.
    bool set_document_properties(uint64_t figure_id, std::vector<uint8_t> doc);
    // Samples for one series of a document figure.
    bool store_document_samples(uint64_t figure_id, ipc::FigureSamples samples);
    bool is_document_figure(uint64_t figure_id) const;
    // The documents of @p figure_ids, samples included, for windows that do
    // not have them yet.
    std::vector<ipc::FigureDocument> documents(const std::vector<uint64_t>& figure_ids);
    // Figure @p figure_id's document, with every series' samples when
    // @p samples, for a client or an export; what the windows were sent stays
    // as it is.  nullopt when there is no such figure, or (@p samples) when a
    // series has more samples than a message holds.
    std::optional<ipc::FigureDocument> document(uint64_t figure_id, bool samples) const;
    // One figure's change for the windows that show it: messages whose
    // window id the sender fills in.
    struct WindowUpdate
    {
        uint64_t                  figure_id = 0;
        std::vector<ipc::Message> messages;
        // messages[0] is a properties-only document: the window a change
        // came from has those properties already and may skip it.  It still
        // takes the rest (samples, structure), which the next structure
        // change's index map counts on.
        bool properties_first = false;
    };
    // For each figure the ops of @p diff (already applied) changed, the
    // messages that bring a window's copy up to date: a properties-only
    // document, the samples of the series whose data changed, or the whole
    // document when the structure changed.  @p rest gets the ops that are
    // not part of a figure's document (knobs, playback, live redraw, ops on
    // unknown figures); they still go out as STATE_DIFF.
    // Figures @p shown says no window shows get nothing (a window that
    // shows one later asks for its document).  @p changed names figures a
    // request changed without an op (set_properties()).
    std::vector<WindowUpdate> window_updates(const ipc::StateDiffPayload&         diff,
                                             ipc::SessionId                       sid,
                                             ipc::StateDiffPayload&               rest,
                                             const std::function<bool(uint64_t)>& shown,
                                             std::span<const uint64_t>            changed = {});
    // window_updates() in two steps, so that a figure's update can be sent
    // later: the figures @p diff and @p changed changed, in order (the ops
    // outside documents go to @p rest) ...
    std::vector<uint64_t> changed_figures(const ipc::StateDiffPayload& diff,
                                          ipc::StateDiffPayload&       rest,
                                          std::span<const uint64_t>    changed = {}) const;
    // ... and the messages for @p figure_ids: everything they changed since
    // their last update (the properties, the structure with the index map
    // from what the windows have, replaced series and the points appended
    // since), however many requests that took.  Unknown figures get nothing.
    std::vector<WindowUpdate> window_updates(std::span<const uint64_t>            figure_ids,
                                             ipc::SessionId                       sid,
                                             const std::function<bool(uint64_t)>& shown);

    // REQ_SET_PROPERTIES: sets the properties @p props (property IDs of the
    // node's doc state table) of one node of a figure this model draws to
    // their values in @p state, a buffer of that table.  @p index is the axes
    // or series in client numbering; @p annotation an annotation of axes
    // @p index.  False, with the figure unchanged and the reason in @p why,
    // for an unknown or app figure, a node it does not have, a series that is
    // not built, or a state that does not verify or names a property the
    // table lacks.  Publish the change with window_updates(..., {figure_id}).
    bool set_properties(uint64_t                  figure_id,
                        ipc::PropertyNode         node,
                        uint32_t                  index,
                        uint32_t                  annotation,
                        std::span<const uint16_t> props,
                        std::span<const uint8_t>  state,
                        std::string*              why);
    // REQ_APPLY_OPS from a window: applies @p ops (by node ID) to the Figure
    // of a figure this model draws, all or none, and to what the windows were
    // sent (sent_doc, sent_series), as each window applies the STATE_OPS that
    // follows to its cache.  A removed series keeps its slot, marked removed,
    // so that clients' series numbers stay; a created series takes the slot
    // a window removed it from (an undo, a replacement), or a new slot at the
    // end (a new series: a window's paste or plot), typed as the series the
    // window built; a moved series keeps its slot, with its new axes.  Bumps
    // the revision.  False, with nothing changed and the reason in @p why,
    // for an unknown or app figure, or an op that does not apply to the
    // Figure or to what the windows were sent (ipc::apply_ops()).
    bool apply_ops(uint64_t figure_id, std::span<const ipc::SeriesOp> ops, std::string* why);
    // Whether series of @p figure_id have replaced samples the windows were
    // not sent yet (a contour whose extent replaced its coordinates): publish
    // them with window_updates(..., {figure_id}).
    bool samples_waiting(uint64_t figure_id) const;
    // Whether series @p series_index of @p figure_id was removed by a window
    // (apply_ops()): requests that name it are refused.
    bool series_removed(uint64_t figure_id, uint32_t series_index) const;
    // The Figure of @p figure_id, for export; null when there is no such
    // figure.  Valid until the next model call.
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

   private:
    mutable std::mutex mu_;
    ipc::Revision      revision_       = 0;
    uint64_t           next_figure_id_ = 1;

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

        // What the windows were last sent (document and series, by instance
        // id in document order), and what changed since.
        std::vector<uint8_t>  sent_doc;
        std::vector<uint64_t> sent_series;
        std::vector<uint64_t> new_samples;   // series whose samples were replaced
        struct Appended
        {
            uint64_t id     = 0;
            size_t   points = 0;   // appended since the last send
            uint32_t keep   = 0;   // rolling window (0 = none)
        };
        std::vector<Appended> appended;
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
    // add_axes(), with the limits x_min, x_max, y_min, y_max when given.
    uint32_t new_axes(uint64_t figure_id, bool is_3d, const double* limits);
    // Applies @p op (client numbering) to the Figure.  False when it names
    // nothing there or is not an op a figure takes.
    bool apply(FigureData& fd, const ipc::DiffOp& op);
    // Builds the series of @p slot again at its place in its axes, with its
    // properties, node ID and the samples @p bytes (a box plot or violin
    // takes its data once).  Null, with nothing changed, when the samples
    // do not apply.
    static Series* rebuild_with_samples(FigureData&              fd,
                                        SeriesSlot&              slot,
                                        std::span<const uint8_t> bytes);
    // New samples / appended points of a series, for the next window update.
    static void note_samples(FigureData& fd, const Series* s);
    static void note_appended(FigureData& fd, const Series& s, size_t points, uint32_t keep);
    // @p fd's document as of now, samples included; the windows then have it.
    std::optional<ipc::FigureDocument> capture(FigureData& fd);
    // A structure change for the windows, which have fd.sent_doc: the
    // document @p doc of series @p ids, @p from (series i keeps the samples of
    // the windows' series from[i], -1 = none) and the samples of the new and
    // changed series.  Records it as sent.  nullopt when a series does not
    // fit in a message.
    std::optional<ipc::FigureDocument> restructure(FigureData&                  fd,
                                                   const std::vector<uint64_t>& ids,
                                                   std::vector<uint8_t>         doc,
                                                   std::vector<int32_t>&        from);
};

}   // namespace spectra::daemon
