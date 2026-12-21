#pragma once

// OpsTouches: what changes from elsewhere touched in each figure, and when,
// so a step's undo leaves alone what someone else changed after the step was
// made (a property of a node, a series' place, the axes layout).

#include <cstdint>
#include <map>
#include <span>
#include <tuple>
#include <vector>

#include "ipc/message.hpp"

namespace spectra::ipc
{

// What changes from elsewhere touched in each figure, and when: undo leaves
// alone what someone else changed after the step was made (a property of a
// node, a series' place, the axes layout).
class OpsTouches
{
   public:
    // A new stamp, later than every note so far.  A step takes one when it
    // is made, and again each time it is undone or redone.
    uint64_t stamp() { return ++clock_; }

    // @p ops from elsewhere were applied to figure @p figure: every target
    // they touch gets a new stamp (one stamp for the whole call).
    void note(uint64_t figure, std::span<const SeriesOp> ops);

    // @p ops (a step's on figure @p figure, stamped @p since) without what a
    // note() touched after @p since: a Remove, Create or Move of a series
    // whose structure was touched (a Remove or Create: or its samples); a
    // Samples or Points of a series whose samples were touched; of a Set the
    // props that were touched (the op goes when none is left); a Layout when
    // the layout was touched.
    std::vector<SeriesOp> fresh(uint64_t                  figure,
                                uint64_t                  since,
                                std::span<const SeriesOp> ops) const;

    // Figure @p figure is gone: its notes go.
    void forget(uint64_t figure);

   private:
    // What an op touches: a series' structure (Remove, Create, Move), one
    // property of one node (Set), the figure's axes layout (Layout), or a
    // series' samples (Samples, Points; Remove and Create too).
    enum Target : uint8_t
    {
        Structure = 0,
        Set       = 1,
        Layout    = 2,
        Samples   = 3,
    };

    // A key: the figure, the target's kind, and what names it inside (a
    // series id; a node, its target's id, the annotation and the property).
    struct Key
    {
        uint64_t figure     = 0;
        uint8_t  kind       = Structure;
        uint64_t id         = 0;   // Structure: the series
        uint8_t  node       = 0;   // Set: the PropertyNode
        uint64_t target     = 0;   // Set: the series or axes id, 0 for Figure
        uint32_t annotation = 0;   // Set: the annotation of an Annotation node
        uint16_t prop       = 0;   // Set: the property id

        bool operator<(const Key& o) const
        {
            return std::tie(figure, kind, id, node, target, annotation, prop)
                   < std::tie(o.figure, o.kind, o.id, o.node, o.target, o.annotation, o.prop);
        }
    };

    static std::vector<Key> keys(uint64_t figure, const SeriesOp& op);

    std::map<Key, uint64_t> stamps_;
    uint64_t                clock_ = 0;
};

}   // namespace spectra::ipc