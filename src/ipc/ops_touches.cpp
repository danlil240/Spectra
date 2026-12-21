#include "ipc/ops_touches.hpp"

#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

namespace spectra::ipc
{

std::vector<OpsTouches::Key> OpsTouches::keys(uint64_t figure, const SeriesOp& op)
{
    std::vector<Key> ks;
    switch (op.kind)
    {
        case SeriesOp::Kind::Remove:
        case SeriesOp::Kind::Create:
            // They bring their samples (or take them): a later Samples or
            // Points of the series is not undone over them, nor they over it.
            ks.push_back(Key{figure, Structure, op.series, 0, 0, 0, 0});
            ks.push_back(Key{figure, Samples, op.series, 0, 0, 0, 0});
            break;
        case SeriesOp::Kind::Move:
            ks.push_back(Key{figure, Structure, op.series, 0, 0, 0, 0});
            break;
        case SeriesOp::Kind::Samples:
        case SeriesOp::Kind::Points:
            ks.push_back(Key{figure, Samples, op.series, 0, 0, 0, 0});
            break;
        case SeriesOp::Kind::Set:
        {
            uint64_t target = 0;
            if (op.node == static_cast<uint8_t>(PropertyNode::Series)
                || op.node == static_cast<uint8_t>(PropertyNode::SeriesKind))
                target = op.series;
            else if (op.node == static_cast<uint8_t>(PropertyNode::Axes)
                     || op.node == static_cast<uint8_t>(PropertyNode::Annotation))
                target = op.axes;
            const uint32_t annotation =
                op.node == static_cast<uint8_t>(PropertyNode::Annotation) ? op.annotation : 0;
            for (const uint16_t p : op.props)
                ks.push_back(Key{figure, Set, 0, op.node, target, annotation, p});
            break;
        }
        case SeriesOp::Kind::Layout:
            ks.push_back(Key{figure, Layout, 0, 0, 0, 0, 0});
            break;
    }
    return ks;
}

void OpsTouches::note(uint64_t figure, std::span<const SeriesOp> ops)
{
    const uint64_t t = stamp();
    for (const SeriesOp& op : ops)
        for (const Key& k : keys(figure, op))
            stamps_[k] = t;
}

std::vector<SeriesOp> OpsTouches::fresh(uint64_t                  figure,
                                        uint64_t                  since,
                                        std::span<const SeriesOp> ops) const
{
    const auto touched = [this, since](const Key& k)
    {
        const auto it = stamps_.find(k);
        return it != stamps_.end() && it->second > since;
    };
    std::vector<SeriesOp> out;
    for (const SeriesOp& op : ops)
    {
        const std::vector<Key> ks = keys(figure, op);
        if (op.kind == SeriesOp::Kind::Set)
        {
            std::vector<uint16_t> kept;
            for (size_t i = 0; i < op.props.size(); ++i)
                if (!touched(ks[i]))
                    kept.push_back(op.props[i]);
            if (op.props.empty() || !kept.empty())
            {
                SeriesOp fresh_op = op;
                fresh_op.props    = std::move(kept);
                out.push_back(std::move(fresh_op));
            }
        }
        else
        {
            bool drop = false;
            for (const Key& k : ks)
                drop = drop || touched(k);
            if (!drop)
                out.push_back(op);
        }
    }
    return out;
}

void OpsTouches::forget(uint64_t figure)
{
    for (auto it = stamps_.begin(); it != stamps_.end();)
        it = (it->first.figure == figure) ? stamps_.erase(it) : std::next(it);
}

}   // namespace spectra::ipc