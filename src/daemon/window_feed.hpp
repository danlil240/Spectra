#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "../ipc/figure_document.hpp"
#include "../ipc/message.hpp"
#include "figure_store.hpp"

namespace spectra::daemon
{

// What the windows get of a FigureStore's figures (protocol 1.2): each
// figure's document (STATE_DOCUMENT and its samples) when a window first
// shows it, then what changes: a properties-only document, the samples of the
// series whose data changed, or the structure with an index map from what the
// windows have.  It keeps what the windows were last sent of each figure (the
// document, its series), and what changed since (series whose samples were
// replaced, points appended), and follows the ops a window applies
// (STATE_OPS) on its record.
//
// An app's figures are not the feed's: the app's own messages reach the
// windows.
//
// Registers itself as @p store's observer for its lifetime; its state is
// guarded by the store's lock.
class WindowFeed final : private FigureStore::Observer
{
   public:
    explicit WindowFeed(FigureStore& store);
    ~WindowFeed() override;
    WindowFeed(const WindowFeed&)            = delete;
    WindowFeed& operator=(const WindowFeed&) = delete;

    // The documents of @p figure_ids, samples included, for windows that do
    // not have them yet; the windows then have them.
    std::vector<ipc::FigureDocument> documents(const std::vector<uint64_t>& figure_ids);

    // One figure's change for the windows that show it: messages whose
    // window id the sender fills in.
    struct Update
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
    // request changed without an op (FigureStore::set_properties()).
    std::vector<Update> window_updates(const ipc::StateDiffPayload&         diff,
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
    std::vector<Update> window_updates(std::span<const uint64_t>            figure_ids,
                                       ipc::SessionId                       sid,
                                       const std::function<bool(uint64_t)>& shown);

    // Whether series of @p figure_id have replaced samples the windows were
    // not sent yet (a contour whose extent replaced its coordinates): publish
    // them with window_updates(..., {figure_id}).
    bool samples_waiting(uint64_t figure_id) const;

   private:
    using FigureView = FigureStore::FigureView;

    // What the windows were last sent of a figure (document and series, by
    // instance id in document order), and what changed since.
    struct Sent
    {
        std::vector<uint8_t>  doc;
        std::vector<uint64_t> series;
        std::vector<uint64_t> new_samples;   // series whose samples were replaced
        struct Appended
        {
            uint64_t id     = 0;
            size_t   points = 0;   // appended since the last send
            uint32_t keep   = 0;   // rolling window (0 = none)
        };
        std::vector<Appended> appended;
    };

    FigureStore&                       store_;
    std::unordered_map<uint64_t, Sent> sent_;
    // apply_ops(): what the windows will have once the ops checked apply.
    uint64_t             checked_figure_ = 0;
    std::vector<uint8_t> checked_doc_;

    // FigureStore::Observer
    void figure_reset(uint64_t figure_id) override;
    void samples_replaced(uint64_t figure_id, uint64_t series) override;
    void points_appended(uint64_t figure_id,
                         uint64_t series,
                         size_t   points,
                         uint32_t keep) override;
    void series_replaced(uint64_t figure_id, uint64_t from, uint64_t to) override;
    bool ops_check(uint64_t                       figure_id,
                   std::span<const ipc::SeriesOp> ops,
                   std::string*                   why) override;
    void ops_applied(uint64_t figure_id, const Figure& figure) override;

    // A document of @p f's state as of now, without samples.
    static ipc::FigureDocument properties_of(const FigureView& f, std::vector<uint8_t> doc);
    // @p f's document as of now, samples included; the windows then have it.
    static std::optional<ipc::FigureDocument> capture(const FigureView& f, Sent& sent);
    // A structure change for the windows, which have sent.doc: the
    // document @p doc of series @p ids, @p from (series i keeps the samples of
    // the windows' series from[i], -1 = none) and the samples of the new and
    // changed series.  Records it as sent.  nullopt when a series does not
    // fit in a message.
    static std::optional<ipc::FigureDocument> restructure(const FigureView&            f,
                                                          Sent&                        sent,
                                                          const std::vector<uint64_t>& ids,
                                                          std::vector<uint8_t>         doc,
                                                          std::vector<int32_t>&        from);
};

}   // namespace spectra::daemon
