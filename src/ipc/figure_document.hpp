#pragma once

// A figure as protocol messages: its document state (src/doc) and its samples.
//
// A full figure is STATE_DOCUMENT (full), then one STATE_SAMPLES per samples
// buffer, then STATE_DOCUMENT_END.  Afterwards a STATE_DOCUMENT that is not
// full carries changed properties, and a STATE_SAMPLES on its own replaces or
// appends to one series' samples.

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "data/sample_view.hpp"
#include "ipc/message.hpp"
#include "ipc/shared_bytes.hpp"

namespace spectra
{
class Figure;
class Series;
}   // namespace spectra

namespace spectra::ipc
{

// The samples buffers of a ChunkedLineSeries are cut at this many points, so
// no message comes near MAX_PAYLOAD_SIZE.
inline constexpr size_t DOCUMENT_SAMPLE_BLOCK = size_t{1} << 20;

// A line or scatter of more points than this comes in blocks of as many: 16
// bytes a point as doubles, so one buffer would not fit in a message.
inline constexpr size_t DOCUMENT_POINT_BLOCK = size_t{1} << 23;

struct FigureSamples
{
    uint32_t    series_index = 0;
    bool        append       = false;
    SharedBytes data;              // one doc::encode_samples() buffer
    uint32_t    keep_points = 0;   // after an append, keep the newest (0 = all)
};

// Points [first, ...) of the series with node ID `series`, one
// doc::encode_points() buffer.
struct FigurePoints
{
    uint64_t             series = 0;
    uint32_t             first  = 0;
    std::vector<uint8_t> data;
};

struct FigureDocument
{
    uint64_t                   figure_id    = 0;
    uint32_t                   window_group = 0;
    float                      live_fps     = 0.0f;
    std::vector<uint8_t>       doc;       // a doc::fb::FigureDoc buffer
    std::vector<FigureSamples> samples;   // in the order they apply
    // Points of series whose samples it does not have (an undo step's document
    // before the change): what a Points op on just these points undoes to.
    std::vector<FigurePoints> points;

    // Adds @p s: one that does not append first drops the earlier buffers of
    // its series.
    void store(FigureSamples s);
};

// The figure's document and the samples of every series.  nullopt when a
// series has more samples than a message can hold.
std::optional<FigureDocument> capture_figure_document(const Figure& figure, uint64_t figure_id);

// The figure's document alone (properties and structure, no samples).
std::vector<uint8_t> encode_figure_doc(const Figure& figure);

// The series of @p figure in document order: FigureDoc.series, and the index
// of STATE_SAMPLES.
std::vector<const Series*> figure_series(const Figure& figure);

// Takes the points that other threads added to the thread-safe series of
// @p figure (Series::commit_pending()).  True when a series has data to send.
bool take_new_data(Figure& figure);

// Gives @p series the samples @p s (one that appends adds to those it has).
bool apply_series_samples(Series& series, const FigureSamples& s);

// The samples of @p series, series @p index of its figure's document: one or
// more blocks of at most DOCUMENT_SAMPLE_BLOCK (DOCUMENT_POINT_BLOCK) points
// (the first replaces, the others append).  Empty when a block does not fit in a message.
std::vector<FigureSamples> series_samples(const Series& series, uint32_t index);

// Points @p xs / @p ys appended to series @p index, a line or scatter series
// (@p like gives the type), as STATE_SAMPLES blocks that append and then keep
// the newest @p keep_points points (0 = all).  Empty for another series type.
std::vector<FigureSamples> appended_samples(const Series&           like,
                                            uint32_t                index,
                                            const data::SampleView& xs,
                                            const data::SampleView& ys,
                                            uint32_t                keep_points);

// The newest @p points points of a line or scatter series (2D or 3D), as
// STATE_SAMPLES blocks that append them; empty when the series has fewer
// (trimmed past them) or is of another type.
std::vector<FigureSamples> newest_samples(const Series& s,
                                          uint32_t      index,
                                          size_t        points,
                                          uint32_t      keep);

// Which points of a 2D line or scatter series were sent (its stream position).
struct SentSamples
{
    SentSamples() = default;
    explicit SentSamples(const Series& s);

    uint64_t edition  = 0;   // 0: not known, everything is sent
    uint64_t first    = 0;   // stream indices [first, end)
    uint64_t end      = 0;
    double   x_offset = 0.0;
    double   y_offset = 0.0;
};

// What a copy that has @p sent of @p s needs: only the new points when points
// were just added (and old ones dropped), else all.  @p sent is then what it has.
std::vector<FigureSamples> changed_samples(const Series& s, uint32_t index, SentSamples& sent);

// A new figure from @p d.  nullptr when the document does not verify or does
// not build, or a samples buffer does not apply.
std::unique_ptr<Figure> build_figure(const FigureDocument& d);

// True when two FigureDoc buffers have the same axes and series (types and
// places), so that one updates a figure built from the other.
bool same_document_structure(std::span<const uint8_t> a, std::span<const uint8_t> b);

// Gives @p figure, built from document @p previous, the properties that differ
// in @p next (doc::update_document()).  False when either does not verify or
// the structure differs: build the figure again.
bool update_figure(Figure&                  figure,
                   std::span<const uint8_t> previous,
                   std::span<const uint8_t> next);

// Gives the series @p s names (FigureDoc.series order) of @p figure its
// samples.  False when it does not apply (box plot and violin series take
// samples only when new): build the figure again.
bool apply_figure_samples(Figure& figure, const FigureSamples& s);

// The messages of a full figure, in order.
std::vector<Message> document_messages(const FigureDocument& d,
                                       SessionId             sid,
                                       WindowId              wid,
                                       Revision              revision);

// The messages of a structure change for receivers that have the figure:
// its document, @p series_from (series i keeps the samples of the receiver's
// series series_from[i], -1 for a new series), then d.samples, the samples
// of the new and changed series only.
std::vector<Message> restructure_messages(const FigureDocument&    d,
                                          std::span<const int32_t> series_from,
                                          SessionId                sid,
                                          WindowId                 wid,
                                          Revision                 revision);

// A receiver's copy after a structure change: gives @p next the samples of
// @p previous (moved out of it) moved by @p series_from, before the samples
// @p next brought.  False, and @p next unchanged, when the map does not fit
// the two documents (wrong size, an index out of range or twice).
bool keep_samples(FigureDocument&          previous,
                  FigureDocument&          next,
                  std::span<const int32_t> series_from);

// A changed-properties STATE_DOCUMENT and a lone STATE_SAMPLES.
Message properties_message(const FigureDocument& d, SessionId sid, WindowId wid, Revision revision);
Message samples_message(uint64_t figure_id, const FigureSamples& s, SessionId sid, WindowId wid);

// Collects the messages above, per figure.
class DocumentReceiver
{
   public:
    struct Event
    {
        enum class Kind
        {
            Full,         // document: a complete figure
            Properties,   // document.doc: the new properties
            Samples,      // samples: for a figure the receiver already has
        };
        Kind           kind     = Kind::Full;
        Revision       revision = 0;
        FigureDocument document;
        FigureSamples  samples;
        // Full only: a structure change of a figure the receiver has.  Its
        // samples are those of the new and changed series; the rest come from
        // the receiver's copy (with_kept_samples()).
        std::optional<std::vector<int32_t>> series_from;
    };

    static bool handles(MessageType type);

    // An event when a full figure is complete or a change arrives; nullopt
    // otherwise, also for a message that does not decode or verify (logged).
    std::optional<Event> receive(const Message& msg);

   private:
    struct Pending
    {
        FigureDocument                      document;
        Revision                            revision = 0;
        std::optional<std::vector<int32_t>> series_from;
    };
    std::unordered_map<uint64_t, Pending> pending_;
};

}   // namespace spectra::ipc
