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

    // Add an axes to a figure. Returns the axes index.
    uint32_t add_axes(uint64_t figure_id,
                      double   x_min = 0.0,
                      double   x_max = 1.0,
                      double   y_min = 0.0,
                      double   y_max = 1.0,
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
    ipc::DiffOp set_colorbar_visible(uint64_t figure_id, uint32_t axes_index, bool visible);
    ipc::DiffOp set_colorbar_label(uint64_t           figure_id,
                                   uint32_t           axes_index,
                                   const std::string& label);
    // Fixed ticks of one axis (0 = x, 1 = y); `set` false = automatic.
    // false (and no op) when the axes does not exist.
    bool set_axis_ticks(uint64_t                 figure_id,
                        uint32_t                 axes_index,
                        int                      axis,
                        bool                     set,
                        std::vector<double>      positions,
                        std::vector<std::string> labels,
                        ipc::DiffOp*             op_out);

    // Set axis xlabel. Returns a DiffOp.
    ipc::DiffOp set_axis_xlabel(uint64_t figure_id, uint32_t axes_index, const std::string& label);

    // Set axis ylabel. Returns a DiffOp.
    ipc::DiffOp set_axis_ylabel(uint64_t figure_id, uint32_t axes_index, const std::string& label);

    // Set axis title. Returns a DiffOp.
    ipc::DiffOp set_axis_title(uint64_t figure_id, uint32_t axes_index, const std::string& title);

    // Change the scale / date-time mode of a 2D axes.  Each argument is the new
    // value or KEEP_AXIS_FORMAT (-1) to leave it as is; scales use the
    // spectra::ScaleType wire values (0 linear, 1 log10, 2 log2, 3 sqrt).
    // Returns false (no change, no revision bump) when the figure or axes does
    // not exist, the axes is 3D or a value is out of range; on success *op_out
    // holds the SET_AXIS_SCALE diff carrying the axes' full format state.
    static constexpr int KEEP_AXIS_FORMAT = -1;
    bool                 set_axis_format(uint64_t     figure_id,
                                         uint32_t     axes_index,
                                         int          x_scale,
                                         int          y_scale,
                                         int          x_datetime,
                                         int          y_datetime,
                                         ipc::DiffOp* op_out);

    // Change how the bar series of a 2D axes share a position (spectra::BarMode
    // wire value: 0 grouped, 1 stacked, 2 overlay).  Same contract as
    // set_axis_format(): false on a bad figure / axes / value, otherwise
    // *op_out holds the SET_AXIS_SCALE diff with the axes' full format state.
    bool set_bar_mode(uint64_t figure_id, uint32_t axes_index, int bar_mode, ipc::DiffOp* op_out);

    // --- Text annotations (2D axes) ---
    // Each returns false (no change, no revision bump) when the figure, axes or
    // annotation index does not exist; on success *op_out holds the diff.

    // Append an annotation to an axes.
    bool add_annotation(uint64_t                            figure_id,
                        uint32_t                            axes_index,
                        const ipc::SnapshotAnnotationState& annotation,
                        ipc::DiffOp*                        op_out);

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

    // Replace annotation @p index of an axes.
    bool set_annotation(uint64_t                            figure_id,
                        uint32_t                            axes_index,
                        uint32_t                            index,
                        const ipc::SnapshotAnnotationState& annotation,
                        ipc::DiffOp*                        op_out);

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

    // Add a series and return a DiffOp for broadcasting to agents.
    // out_index receives the new series index.
    ipc::DiffOp add_series_with_diff(uint64_t           figure_id,
                                     const std::string& name,
                                     const std::string& type,
                                     uint32_t           axes_index,
                                     uint32_t&          out_index);

    // Set series color. Returns a DiffOp.
    ipc::DiffOp set_series_color(uint64_t figure_id,
                                 uint32_t series_index,
                                 float    r,
                                 float    g,
                                 float    b,
                                 float    a);

    // Colour a series with MATLAB format letter @p letter (r g b c m y k w).
    // The window resolves the letter's shade for its theme; the op carries the
    // dark-background shade in f1..f4 and the letter in str_val.  A non-letter
    // leaves the series unchanged (the op then carries its current colour).
    ipc::DiffOp set_series_color_letter(uint64_t figure_id, uint32_t series_index, char letter);

    // Give a series data-palette slot @p slot ("C<n>" colours, theme-aware):
    // records it as the auto colour index and returns a SET_SERIES_COLOR op
    // with str_val ipc::palette_slot_tag(slot).  A negative slot is ignored.
    ipc::DiffOp set_series_palette_index(uint64_t figure_id, uint32_t series_index, int32_t slot);

    // Set series visibility. Returns a DiffOp.
    ipc::DiffOp set_series_visible(uint64_t figure_id, uint32_t series_index, bool visible);

    // Set series line width. Returns a DiffOp.
    ipc::DiffOp set_line_width(uint64_t figure_id, uint32_t series_index, float width);

    // Set series marker size. Returns a DiffOp.
    ipc::DiffOp set_marker_size(uint64_t figure_id, uint32_t series_index, float size);

    // Set series line / marker style (spectra::LineStyle / MarkerStyle wire
    // values). Returns a DiffOp.
    ipc::DiffOp set_series_line_style(uint64_t figure_id, uint32_t series_index, uint8_t style);
    ipc::DiffOp set_series_marker_style(uint64_t figure_id, uint32_t series_index, uint8_t style);

    // 3D style of a series (depth shade, surface edges / floor contours):
    // `edit` changes the stored fields; returns a SET_SERIES_STYLE_3D op
    // carrying all of them.
    ipc::DiffOp update_series_style_3d(uint64_t figure_id,
                                       uint32_t series_index,
                                       const std::function<void(ipc::SnapshotSeriesState&)>& edit);

    // Colormap of a surface / colormapped scatter (type, direction, user
    // colours, value range): `edit` changes the stored fields; returns a
    // SET_SERIES_COLORMAP op carrying all of them in `op_out`.  false (and no
    // op) when the series does not exist.
    bool update_series_colormap(uint64_t                                              figure_id,
                                uint32_t                                              series_index,
                                const std::function<void(ipc::SnapshotSeriesState&)>& edit,
                                ipc::DiffOp*                                          op_out);

    // Per-point colormap values of a scatter (empty clears them); returns a
    // SET_SERIES_COLOR_VALUES op in `op_out`.  false (and no op) when the
    // series does not exist.
    bool set_series_color_values(uint64_t           figure_id,
                                 uint32_t           series_index,
                                 std::vector<float> values,
                                 ipc::DiffOp*       op_out);

    // 3D light of an axes (light mode, fog, light angles), likewise; returns
    // a SET_AXES_LIGHT_3D op.
    ipc::DiffOp update_axes_light_3d(uint64_t                                            figure_id,
                                     uint32_t                                            axes_index,
                                     const std::function<void(ipc::SnapshotAxisState&)>& edit);

    // Set series opacity. Returns a DiffOp.
    ipc::DiffOp set_opacity(uint64_t figure_id, uint32_t series_index, float opacity);

    // Set series label/name. Returns a DiffOp.
    ipc::DiffOp set_series_label(uint64_t           figure_id,
                                 uint32_t           series_index,
                                 const std::string& label);

    // Remove a series from a figure. Returns a DiffOp for broadcasting.
    // Every later series index shifts down by one. When the figure or index
    // does not exist nothing changes (no revision bump) and *removed_out is
    // set to false; callers must not broadcast the returned op in that case.
    ipc::DiffOp remove_series(uint64_t figure_id,
                              uint32_t series_index,
                              bool*    removed_out = nullptr);

    // Set series data (raw floats). Returns a DiffOp.
    ipc::DiffOp set_series_data(uint64_t                  figure_id,
                                uint32_t                  series_index,
                                const std::vector<float>& data);

    // Set the double-precision data origins of a 2D series (logical value =
    // origin + stored float), e.g. for epoch timestamps sent from Python as
    // float offsets.  Returns a SET_SERIES_DATA op carrying the data and the new
    // origins.  *ok_out is false (nothing changed; do not broadcast) when the
    // figure or series does not exist.
    ipc::DiffOp set_series_origin(uint64_t figure_id,
                                  uint32_t series_index,
                                  double   x_origin,
                                  double   y_origin,
                                  bool*    ok_out = nullptr);

    // Append data to existing series (streaming).  Returns an
    // APPEND_SERIES_DATA op with the appended points.  When max_points > 0
    // the series is trimmed to its newest max_points points (rolling window).
    ipc::DiffOp append_series_data(uint64_t                  figure_id,
                                   uint32_t                  series_index,
                                   const std::vector<float>& data,
                                   size_t                    max_points = 0);

    // Set figure title. Returns a DiffOp.
    ipc::DiffOp set_figure_title(uint64_t figure_id, const std::string& title);

    // Set the figure suptitle (Figure::suptitle()). Returns a DiffOp.
    ipc::DiffOp set_figure_suptitle(uint64_t figure_id, const std::string& text);

    // Set constrained layout and the sharex / sharey modes (spectra::ShareAxes).
    // Returns a DiffOp.
    ipc::DiffOp set_figure_layout(uint64_t  figure_id,
                                  bool      constrained,
                                  ShareAxes share_x,
                                  ShareAxes share_y);

    // Set live streaming FPS for a figure. 0 disables live streaming.
    void set_live_fps(uint64_t figure_id, float fps);

    // Interactive parameter knobs (shown in the PARAMETERS panel).
    bool add_knob(const ipc::SnapshotKnobState& knob);
    bool set_knob_value(const std::string& name, float value);

    // --- Snapshot / Diff ---

    // Produce a full STATE_SNAPSHOT of all figures (or a subset by ID).
    ipc::StateSnapshotPayload snapshot() const;
    ipc::StateSnapshotPayload snapshot(const std::vector<uint64_t>& figure_ids) const;

    // Replace all figures from an incoming StateSnapshotPayload (app → backend push).
    // Clears existing figures and loads from the snapshot. Returns new figure IDs.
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
    // not built (or a statistics series before its data, for its type's
    // table), or a state that does not verify or names a property the table
    // lacks.  Publish the change with window_updates(..., {figure_id}).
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

    // Whether the series' data is a structured payload (box, violin, bar,
    // image, ...) that appended points would corrupt.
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
        std::string type;             // as the client named it ("mesh" draws as line3d)
        // A statistics series before its data (or with data that does not
        // build) is a hidden line in the Figure, as in the windows: its own
        // visibility is kept here.
        bool placeholder = false;
        bool visible     = true;
        // Removed by a window (apply_ops()): the slot keeps its number and the
        // node ID of its series, which an undo creates again.
        bool     removed = false;
        uint64_t node_id = 0;
        // The kind (series_kind()) of the series a window removed: a Create
        // of another kind in its place (a plot-kind change) retypes the slot.
        std::string removed_kind;
        // Whether a client set the line / marker style: the snapshot says
        // SERIES_STYLE_UNSET (the type's own) otherwise.
        bool line_style_set   = false;
        bool marker_style_set = false;
        // A statistics series' data as its client sent it (the payloads of
        // figure_snapshot.hpp): the snapshot gives it back as it came, and
        // the series is built again from it when a change needs that.
        std::vector<float> source;
        // A bar's categories set before its data: the hidden line has none.
        std::vector<std::string> categories;
        // A series that is not built (a 3D type on a 2D axes, no such axes)
        // keeps only its label.
        std::string name;
    };
    // The slot of a series a window made (apply_ops()): typed and labelled
    // as @p s, its style its own, a statistics series' data as a client
    // would send it.  axes_index and id are left to the caller.
    static SeriesSlot slot_for_window_series(const Series& s);
    // The kind of a built series, as a snapshot names it ("line", "box").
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
    static int32_t axes_index_of(const FigureData& fd, const AxesBase* ax);
    // Snapshot state of an axes / series in client numbering.
    static ipc::SnapshotAxisState   axes_state(const FigureData& fd, uint32_t index);
    static ipc::SnapshotSeriesState series_state(FigureData& fd, uint32_t index);
    ipc::SnapshotFigureState        figure_state(FigureData& fd) const;
    ipc::StateSnapshotPayload       snapshot_locked(const std::vector<uint64_t>& figure_ids) const;
    // Applies @p op (client numbering) to the Figure.  False when it names
    // nothing there or is not an op a figure takes.
    bool apply(FigureData& fd, const ipc::DiffOp& op);
    // Builds series @p index again from @p ss at its place in its axes (new
    // data for a statistics series or a surface, categories); its samples
    // then go to the windows whole.
    Series* replace_series(FigureData& fd, uint32_t index, ipc::SnapshotSeriesState ss);
    // Adds a series built from @p ss to the end of @p ax; for a statistics
    // series that does not build, the hidden line that stands in for it.
    static Series* add_series_to(AxesBase&                       ax,
                                 SeriesSlot&                     slot,
                                 const ipc::SnapshotSeriesState& ss);
    // New data (interleaved points, or a statistics payload) for series
    // @p index, with its origins.  False when there is no such series.
    bool set_data(FigureData&               fd,
                  uint32_t                  index,
                  const std::vector<float>& data,
                  double                    x_origin,
                  double                    y_origin);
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
