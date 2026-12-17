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

#include "ipc/message.hpp"

namespace spectra
{
class Figure;
}

namespace spectra::ipc
{

// The samples buffers of a ChunkedLineSeries are cut at this many points, so
// no message comes near MAX_PAYLOAD_SIZE.
inline constexpr size_t DOCUMENT_SAMPLE_BLOCK = size_t{1} << 20;

struct FigureSamples
{
    uint32_t             series_index = 0;
    bool                 append       = false;
    std::vector<uint8_t> data;   // one doc::encode_samples() buffer
};

struct FigureDocument
{
    uint64_t                   figure_id    = 0;
    uint32_t                   window_group = 0;
    float                      live_fps     = 0.0f;
    std::vector<uint8_t>       doc;       // a doc::fb::FigureDoc buffer
    std::vector<FigureSamples> samples;   // in the order they apply

    // Adds @p s: one that does not append first drops the earlier buffers of
    // its series.
    void store(FigureSamples s);
};

// The figure's document and the samples of every series.  nullopt when a
// series has more samples than a message can hold.
std::optional<FigureDocument> capture_figure_document(const Figure& figure, uint64_t figure_id);

// The figure's document alone (properties and structure, no samples).
std::vector<uint8_t> encode_figure_doc(const Figure& figure);

// A new figure from @p d.  nullptr when the document does not verify or does
// not build, or a samples buffer does not apply.
std::unique_ptr<Figure> build_figure(const FigureDocument& d);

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
    };

    static bool handles(MessageType type);

    // An event when a full figure is complete or a change arrives; nullopt
    // otherwise, also for a message that does not decode or verify (logged).
    std::optional<Event> receive(const Message& msg);

   private:
    struct Pending
    {
        FigureDocument document;
        Revision       revision = 0;
    };
    std::unordered_map<uint64_t, Pending> pending_;
};

}   // namespace spectra::ipc
