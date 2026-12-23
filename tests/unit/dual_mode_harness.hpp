#pragma once

// Dual-mode harness: one scenario runs twice, in-process and in server mode,
// and the figures it leaves must be the same.
//
//  - InProcMode: the app's figure in a FigureRegistry, changed through the
//    public C++ API; its UndoManager has OpsUndo as push hook (as the app).
//  - ServerMode: a daemon::FigureStore driven by the calls the backend's
//    request handlers make (python_message_handler.cpp), and one or two
//    window replicas fed what the backend sends them.  A replica does what
//    spectra-window does (src/agent/main.cpp): documents and STATE_OPS go to
//    its cache and built figure, its user's edits go through WindowOps (the
//    bridge) and WindowUndo, and reach the model as REQ_APPLY_OPS.
//
// A scenario names axes and series by client number (creation order, as the
// backend's clients do) and user actions by label, so one scenario runs on
// both.  Each copy (the in-process figure; the model's, each window's and
// each window cache's) is compared as its document and samples.
//
// Normalisations, the only ones: node IDs are cleared before comparing (each
// mode numbers its own nodes; a window's new series carry its client id in
// the top bits).  Window sizes need none: the replicas are never resized.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <string>
#include <utility>
#include <vector>

#include "agent/window_ops.hpp"
#include "agent/window_replica.hpp"
#include "agent/window_undo.hpp"
#include "daemon/figure_store.hpp"
#include "daemon/python_message_handler.hpp"
#include "daemon/window_feed.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/message.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/commands/undo_manager.hpp"

namespace spectra::test::dual
{

inline constexpr const char*    FIGURE_TITLE = "dual";
inline constexpr ipc::SessionId SESSION      = 1;

// ─── Nodes by ID ─────────────────────────────────────────────────────────────

inline AxesBase* axes_with_id(const Figure& f, uint64_t id)
{
    AxesBase* out = nullptr;
    f.for_each_axes(
        [&](auto* ax)
        {
            if (!out && ax && ax->node_id() == id)
                out = const_cast<AxesBase*>(static_cast<const AxesBase*>(ax));
        });
    return out;
}

inline Series* series_with_id(const Figure& f, uint64_t id)
{
    for (const Series* s : ipc::figure_series(f))
        if (s->node_id() == id)
            return const_cast<Series*>(s);
    return nullptr;
}

// The axes that lists @p s, or null.
inline AxesBase* owner_of(const Figure& f, const Series* s)
{
    AxesBase* out = nullptr;
    f.for_each_axes(
        [&](auto* ax)
        {
            if (out || !ax)
                return;
            for (const auto& p : ax->series())
                if (p.get() == s)
                    out = const_cast<AxesBase*>(static_cast<const AxesBase*>(ax));
        });
    return out;
}

// Takes @p s out of its axes at once (the app defers it to the frame's end).
inline void remove_now(AxesBase* owner, Series* s)
{
    if (!owner)
        return;
    const auto& v = owner->series();
    for (size_t k = 0; k < v.size(); ++k)
        if (v[k].get() == s)
        {
            owner->remove_series(k);
            return;
        }
}

// ─── User actions ────────────────────────────────────────────────────────────

// What a user action works with in one window: its figure, the series
// operations' host and its undo stack.
struct Ui
{
    Figure&                            figure;
    FigureId                           id;
    series_ops::Host&                  host;
    UndoManager&                       undo;
    std::function<AxesBase*(uint32_t)> axes;   // by client number

    Series* series(const std::string& label) const
    {
        for (const Series* s : ipc::figure_series(figure))
            if (s->label() == label)
                return const_cast<Series*>(s);
        ADD_FAILURE() << "no series " << label << " in the window";
        return nullptr;
    }
    series_ops::SeriesRef ref(const std::string& label) const
    {
        Series* s = series(label);
        return {series_ops::AxesRef{id, s ? owner_of(figure, s) : nullptr}, s};
    }
    series_ops::AxesRef axes_ref(uint32_t i) const { return {id, axes(i)}; }
};

// ─── Requests ────────────────────────────────────────────────────────────────

// A series a scenario plots: the C++ call that makes it (with its data and
// arguments), the type a client asks REQ_ADD_SERIES for, and its label.  A
// type clients cannot make (empty client_type) is made in a window, as a plot
// or paste is, and reaches the backend as a Create.
struct SeriesSpec
{
    std::string                       label;
    std::string                       client_type;
    std::function<Series&(AxesBase&)> make;
};

// A property change: the C++ call on the node, and the properties a client
// sends in REQ_SET_PROPERTIES (their values are what the call left).
struct Edit
{
    std::string                    what;
    ipc::PropertyNode              node  = ipc::PropertyNode::Figure;
    uint32_t                       index = 0;   // axes / series client number
    std::vector<uint16_t>          props;
    std::function<void(Figure&)>   figure;
    std::function<void(AxesBase&)> axes;
    std::function<void(Series&)>   series;   // Series and SeriesKind nodes
};

template <class P>
std::vector<uint16_t> prop_ids(std::initializer_list<P> p)
{
    std::vector<uint16_t> out;
    for (const P x : p)
        out.push_back(static_cast<uint16_t>(x));
    return out;
}

inline Edit figure_edit(std::string                            what,
                        std::initializer_list<doc::FigureProp> p,
                        std::function<void(Figure&)>           fn)
{
    Edit e;
    e.what   = std::move(what);
    e.node   = ipc::PropertyNode::Figure;
    e.props  = prop_ids(p);
    e.figure = std::move(fn);
    return e;
}

inline Edit axes_edit(std::string                          what,
                      uint32_t                             axes,
                      std::initializer_list<doc::AxesProp> p,
                      std::function<void(Axes&)>           fn)
{
    Edit e;
    e.what  = std::move(what);
    e.node  = ipc::PropertyNode::Axes;
    e.index = axes;
    e.props = prop_ids(p);
    e.axes  = [fn = std::move(fn)](AxesBase& a) { fn(dynamic_cast<Axes&>(a)); };
    return e;
}

inline Edit axes3d_edit(std::string                            what,
                        uint32_t                               axes,
                        std::initializer_list<doc::Axes3DProp> p,
                        std::function<void(Axes3D&)>           fn)
{
    Edit e;
    e.what  = std::move(what);
    e.node  = ipc::PropertyNode::Axes;
    e.index = axes;
    e.props = prop_ids(p);
    e.axes  = [fn = std::move(fn)](AxesBase& a) { fn(dynamic_cast<Axes3D&>(a)); };
    return e;
}

inline Edit series_edit(std::string                            what,
                        uint32_t                               series,
                        std::initializer_list<doc::SeriesProp> p,
                        std::function<void(Series&)>           fn)
{
    Edit e;
    e.what   = std::move(what);
    e.node   = ipc::PropertyNode::Series;
    e.index  = series;
    e.props  = prop_ids(p);
    e.series = std::move(fn);
    return e;
}

// A property of the series' type (LineProp::Width of a LineSeries ...).
template <class S, class P>
Edit kind_edit(std::string              what,
               uint32_t                 series,
               std::initializer_list<P> p,
               std::function<void(S&)>  fn)
{
    Edit e;
    e.what   = std::move(what);
    e.node   = ipc::PropertyNode::SeriesKind;
    e.index  = series;
    e.props  = prop_ids(p);
    e.series = [fn = std::move(fn)](Series& s) { fn(dynamic_cast<S&>(s)); };
    return e;
}

// The buffer of the type-specific state @p k holds.
inline std::vector<uint8_t> kind_bytes(const doc::fb::SeriesKindUnion& k)
{
#define SPECTRA_DUAL_KIND_BYTES(State, Class) \
    if (const auto* p = k.As##State())        \
        return doc::encode(*p);
    SPECTRA_DOC_SERIES_KIND(SPECTRA_DUAL_KIND_BYTES)
#undef SPECTRA_DUAL_KIND_BYTES
    return {};
}

// The type-specific properties that differ from @p from in @p to, and @p to
// as a buffer in @p state.
inline std::vector<uint16_t> kind_delta(const doc::fb::SeriesKindUnion& from,
                                        const doc::fb::SeriesKindUnion& to,
                                        std::vector<uint8_t>&           state)
{
    std::vector<uint16_t> out;
#define SPECTRA_DUAL_KIND_DELTA(State, Class)                              \
    if (from.As##State() && to.As##State())                                \
    {                                                                      \
        for (const auto p : doc::diff(*from.As##State(), *to.As##State())) \
            out.push_back(static_cast<uint16_t>(p));                       \
        state = doc::encode(*to.As##State());                              \
        return out;                                                        \
    }
    SPECTRA_DOC_SERIES_KIND(SPECTRA_DUAL_KIND_DELTA)
#undef SPECTRA_DUAL_KIND_DELTA
    return out;
}

// Runs @p e's C++ call on its node of @p f (named by client number through
// @p axes_ids / @p series_ids) and returns the node's state after it: what a
// client sends.
inline std::vector<uint8_t> run_edit(Figure&                      f,
                                     const Edit&                  e,
                                     const std::vector<uint64_t>& axes_ids,
                                     const std::vector<uint64_t>& series_ids)
{
    switch (e.node)
    {
        case ipc::PropertyNode::Figure:
            e.figure(f);
            return doc::encode(doc::capture(f));
        case ipc::PropertyNode::Axes:
        {
            AxesBase* a = e.index < axes_ids.size() ? axes_with_id(f, axes_ids[e.index]) : nullptr;
            if (!a)
            {
                ADD_FAILURE() << e.what << ": no axes " << e.index;
                return {};
            }
            e.axes(*a);
            if (const auto* a3 = dynamic_cast<const Axes3D*>(a))
                return doc::encode(doc::capture(*a3));
            return doc::encode(doc::capture(dynamic_cast<const Axes&>(*a)));
        }
        case ipc::PropertyNode::Series:
        case ipc::PropertyNode::SeriesKind:
        {
            Series* s =
                e.index < series_ids.size() ? series_with_id(f, series_ids[e.index]) : nullptr;
            if (!s)
            {
                ADD_FAILURE() << e.what << ": no series " << e.index;
                return {};
            }
            e.series(*s);
            if (e.node == ipc::PropertyNode::Series)
                return doc::encode(doc::capture(*s));
            return kind_bytes(doc::capture_kind(*s));
        }
        default:
            ADD_FAILURE() << e.what << ": node type not covered";
            return {};
    }
}

// ─── Comparison ──────────────────────────────────────────────────────────────

struct Snapshot
{
    std::optional<doc::fb::FigureDocT> doc;   // node IDs cleared
    std::vector<ipc::FigureSamples>    samples;
};

inline Snapshot snapshot_of(const Figure& f)
{
    Snapshot out;
    auto     d = ipc::capture_figure_document(f, 1);
    if (!d)
        return out;
    out.doc = doc::decode<doc::fb::FigureDocT>(d->doc);
    if (out.doc)
    {
        for (auto& e : out.doc->axes)
            if (e)
                e->id = 0;
        for (auto& e : out.doc->series)
            if (e)
                e->id = 0;
    }
    out.samples = std::move(d->samples);
    return out;
}

template <class T>
std::string props_differ(const T& a, const T& b)
{
    const auto d = doc::diff(a, b);
    return d.empty() ? std::string() : doc::prop_names<T>(d);
}

// The first field where @p got differs from @p want, as a path with the
// properties that differ ("axes[1] AxesState: title"); empty when they are
// the same.
inline std::string first_difference(const Snapshot& want, const Snapshot& got)
{
    if (!want.doc || !got.doc)
        return "document: does not capture or decode";
    const auto& a = *want.doc;
    const auto& b = *got.doc;
    if (bool(a.figure) != bool(b.figure))
        return "figure: missing";
    if (a.figure)
        if (auto n = props_differ(*a.figure, *b.figure); !n.empty())
            return "figure: " + n;
    if (a.grid_rows != b.grid_rows || a.grid_cols != b.grid_cols)
        return "grid: " + std::to_string(a.grid_rows) + "x" + std::to_string(a.grid_cols) + " vs "
               + std::to_string(b.grid_rows) + "x" + std::to_string(b.grid_cols);
    if (a.axes.size() != b.axes.size())
        return "axes: " + std::to_string(a.axes.size()) + " vs " + std::to_string(b.axes.size());
    for (size_t i = 0; i < a.axes.size(); ++i)
    {
        const auto&       p     = *a.axes[i];
        const auto&       q     = *b.axes[i];
        const std::string where = "axes[" + std::to_string(i) + "]";
        if (p.cell != q.cell)
            return where + ".cell: " + std::to_string(p.cell) + " vs " + std::to_string(q.cell);
        if (p.twin_of != q.twin_of)
            return where + ".twin_of";
        if (p.axes.type != q.axes.type)
            return where + ": 2D vs 3D";
        if (p.axes.AsAxesState())
            if (auto n = props_differ(*p.axes.AsAxesState(), *q.axes.AsAxesState()); !n.empty())
                return where + " AxesState: " + n;
        if (p.axes.AsAxes3DState())
            if (auto n = props_differ(*p.axes.AsAxes3DState(), *q.axes.AsAxes3DState()); !n.empty())
                return where + " Axes3DState: " + n;
        if (p.annotations.size() != q.annotations.size())
            return where + ".annotations: count";
        for (size_t k = 0; k < p.annotations.size(); ++k)
            if (auto n = props_differ(*p.annotations[k], *q.annotations[k]); !n.empty())
                return where + ".annotations[" + std::to_string(k) + "]: " + n;
    }
    if (a.series.size() != b.series.size())
        return "series: " + std::to_string(a.series.size()) + " vs "
               + std::to_string(b.series.size());
    for (size_t i = 0; i < a.series.size(); ++i)
    {
        const auto&       p     = *a.series[i];
        const auto&       q     = *b.series[i];
        const std::string where = "series[" + std::to_string(i) + "]";
        if (p.axes != q.axes)
            return where + ".axes: " + std::to_string(p.axes) + " vs " + std::to_string(q.axes);
        if (p.kind.type != q.kind.type)
            return where + ": type " + std::to_string(int(p.kind.type)) + " vs "
                   + std::to_string(int(q.kind.type));
        if (p.plugin_type != q.plugin_type)
            return where + ".plugin_type";
        if (bool(p.series) != bool(q.series))
            return where + " SeriesState: missing";
        if (p.series)
            if (auto n = props_differ(*p.series, *q.series); !n.empty())
                return where + " SeriesState (" + p.series->label + "): " + n;
#define SPECTRA_DUAL_KIND_DIFF(State, Class)                                             \
    if (p.kind.As##State() && q.kind.As##State())                                        \
        if (auto n = props_differ(*p.kind.As##State(), *q.kind.As##State()); !n.empty()) \
            return where + " " #State ": " + n;
        SPECTRA_DOC_SERIES_KIND(SPECTRA_DUAL_KIND_DIFF)
#undef SPECTRA_DUAL_KIND_DIFF
    }
    if (want.samples.size() != got.samples.size())
        return "samples: " + std::to_string(want.samples.size()) + " buffers vs "
               + std::to_string(got.samples.size());
    for (size_t k = 0; k < want.samples.size(); ++k)
    {
        const auto&       p = want.samples[k];
        const auto&       q = got.samples[k];
        const std::string where =
            "samples[" + std::to_string(k) + "] (series " + std::to_string(p.series_index) + ")";
        if (p.series_index != q.series_index || p.append != q.append
            || p.keep_points != q.keep_points)
            return where + ": series, append or keep differ";
        if (p.data != q.data)
            return where + ": " + std::to_string(p.data.size()) + " bytes vs "
                   + std::to_string(q.data.size())
                   + (p.data.size() == q.data.size() ? ", values" : "");
    }
    if (doc::encode(a) != doc::encode(b))
        return "document: a field the comparison does not name";
    return {};
}

// ─── The two modes ───────────────────────────────────────────────────────────

// One copy of the figure, to compare.
struct Copy
{
    std::string             who;
    const Figure*           figure = nullptr;
    std::unique_ptr<Figure> owned;   // a copy built for the comparison
};

class Mode
{
   public:
    virtual ~Mode() = default;

    // REQ_CREATE_AXES / Figure::subplot(): returns the axes' client number.
    virtual uint32_t subplot(int rows, int cols, int index, bool is_3d) = 0;
    // REQ_ADD_SERIES with its samples and arguments / the C++ call.
    virtual uint32_t plot(uint32_t axes, const SeriesSpec& spec) = 0;
    // REQ_SET_PROPERTIES / the C++ setter.
    virtual void edit(const Edit& e) = 0;
    // REQ_REMOVE_SERIES / AxesBase::remove_series(): later numbers shift.
    virtual void remove(uint32_t series) = 0;
    // REQ_SET_SAMPLES (in chunks of @p chunk bytes, 0 = one) / @p data.
    virtual void set_samples(uint32_t                            series,
                             const std::function<void(Series&)>& data,
                             size_t                              chunk) = 0;
    // REQ_APPEND_DATA / append(): points interleaved x,y(,z).
    virtual void append(uint32_t series, const std::vector<float>& points) = 0;
    // A user action in window @p window (in-process: the app's window).
    virtual void ui(const std::function<void(Ui&)>& action, size_t window) = 0;

    virtual std::vector<Copy> copies() = 0;

    const std::vector<uint64_t>& axes_ids() const { return axes_ids_; }
    const std::vector<uint64_t>& series_ids() const { return series_ids_; }

   protected:
    // The node IDs of a document's axes and series.
    struct Ids
    {
        std::vector<uint64_t> axes;
        std::vector<uint64_t> series;
    };
    static Ids ids_of(const std::optional<doc::fb::FigureDocT>& d)
    {
        Ids out;
        if (!d)
            return out;
        for (const auto& e : d->axes)
            if (e)
                out.axes.push_back(e->id);
        for (const auto& e : d->series)
            if (e)
                out.series.push_back(e->id);
        return out;
    }

    // The one node of @p after that @p before has not, as the next client
    // number in @p numbers.
    static void number_new(const std::vector<uint64_t>& before,
                           const std::vector<uint64_t>& after,
                           std::vector<uint64_t>&       numbers,
                           const std::string&           what)
    {
        std::vector<uint64_t> fresh;
        for (const uint64_t id : after)
            if (std::find(before.begin(), before.end(), id) == before.end())
                fresh.push_back(id);
        EXPECT_EQ(fresh.size(), 1u) << what << ": new nodes";
        if (!fresh.empty())
            numbers.push_back(fresh[0]);
    }

    std::vector<uint64_t> axes_ids_;
    std::vector<uint64_t> series_ids_;   // a series a window removed keeps its number
};

// The app: its figure in a registry, the C++ API, OpsUndo.
class InProcMode : public Mode
{
   public:
    InProcMode()
    {
        FigureConfig cfg;
        cfg.width  = DEFAULT_WINDOW_WIDTH;
        cfg.height = DEFAULT_WINDOW_HEIGHT;
        auto fig   = std::make_unique<Figure>(cfg);
        fig->set_tab_title(FIGURE_TITLE);
        id_ = registry_.register_figure(std::move(fig));
        ops_undo_ =
            OpsUndo::install(undo_,
                             OpsUndo::Figures{[this] { return std::vector<FigureId>{id_}; },
                                              [this](FigureId f) { return registry_.get(f); }});
        // As the app: structure flips wait for the frame end (ui() applies
        // them after each action).
        ops_undo_->set_deferred(true);
        host_.figure_ids = [this] { return std::vector<FigureId>{id_}; };
        host_.figure     = [this](FigureId f) { return registry_.get(f); };
        host_.remove     = remove_now;
        host_.undo       = &undo_;
    }

    Figure&      figure() { return *registry_.get(id_); }
    UndoManager& undo() { return undo_; }

    uint32_t subplot(int rows, int cols, int index, bool is_3d) override
    {
        const Ids before = ids_of(current());
        if (is_3d)
            figure().subplot3d(rows, cols, index);
        else
            figure().subplot(rows, cols, index);
        number_new(before.axes, ids_of(current()).axes, axes_ids_, "in-process subplot");
        return static_cast<uint32_t>(axes_ids_.size() - 1);
    }

    uint32_t plot(uint32_t axes, const SeriesSpec& spec) override
    {
        AxesBase* a = axes < axes_ids_.size() ? axes_with_id(figure(), axes_ids_[axes]) : nullptr;
        if (!a)
        {
            ADD_FAILURE() << "in-process: no axes " << axes;
            return 0;
        }
        const Ids before = ids_of(current());
        spec.make(*a).label(spec.label);
        number_new(before.series, ids_of(current()).series, series_ids_, spec.label);
        return static_cast<uint32_t>(series_ids_.size() - 1);
    }

    void edit(const Edit& e) override { run_edit(figure(), e, axes_ids_, series_ids_); }

    void remove(uint32_t series) override
    {
        Series* s = series_at(series);
        if (!s)
            return;
        remove_now(owner_of(figure(), s), s);
        series_ids_.erase(series_ids_.begin() + series);
    }

    void set_samples(uint32_t                            series,
                     const std::function<void(Series&)>& data,
                     size_t /*chunk*/) override
    {
        if (Series* s = series_at(series))
            data(*s);
    }

    void append(uint32_t series, const std::vector<float>& p) override
    {
        Series* s = series_at(series);
        if (!s)
            return;
        auto* l3 = dynamic_cast<LineSeries3D*>(s);
        auto* s3 = dynamic_cast<ScatterSeries3D*>(s);
        if (l3 || s3)
        {
            for (size_t i = 0; i + 2 < p.size(); i += 3)
                l3 ? l3->append(p[i], p[i + 1], p[i + 2]) : s3->append(p[i], p[i + 1], p[i + 2]);
            return;
        }
        for (size_t i = 0; i + 1 < p.size(); i += 2)
            s->append(p[i], p[i + 1]);
    }

    void ui(const std::function<void(Ui&)>& action, size_t /*window*/) override
    {
        Ui u{figure(), id_, host_, undo_, [this](uint32_t i) {
                 return i < axes_ids_.size() ? axes_with_id(figure(), axes_ids_[i]) : nullptr;
             }};
        action(u);
        ops_undo_->apply_deferred();   // the frame end (WindowRuntime::update())
        current();
    }

    std::vector<Copy> copies() override
    {
        std::vector<Copy> out;
        out.push_back({"in-process", &figure(), nullptr});
        return out;
    }

   private:
    Series* series_at(uint32_t i)
    {
        Series* s = i < series_ids_.size() ? series_with_id(figure(), series_ids_[i]) : nullptr;
        if (!s)
            ADD_FAILURE() << "in-process: no series " << i;
        return s;
    }

    // The figure's document; the capture gives new nodes their IDs.
    std::optional<doc::fb::FigureDocT> current()
    {
        const auto d = ipc::capture_figure_document(figure(), 1);
        if (!d)
        {
            ADD_FAILURE() << "in-process: the figure does not capture";
            return std::nullopt;
        }
        return doc::decode<doc::fb::FigureDocT>(d->doc);
    }

    FigureRegistry           registry_;
    FigureId                 id_ = INVALID_FIGURE_ID;
    UndoManager              undo_;
    std::shared_ptr<OpsUndo> ops_undo_;
    series_ops::Host         host_;
};

// A spectra-window that shows one figure (src/agent/main.cpp): its document
// cache, built figure, WindowOps, WindowUndo and UndoManager.
struct Replica
{
    static constexpr FigureId REG_ID = 1;   // the figure's id in the window's registry

    ipc::WindowId                      id  = 0;
    uint64_t                           fid = 0;
    ipc::DocumentReceiver              receiver;
    std::optional<ipc::FigureDocument> cache;
    std::unique_ptr<Figure>            figure;
    agent::WindowOps                   ops;
    std::shared_ptr<agent::WindowUndo> undo;
    UndoManager                        mgr;
    series_ops::Host                   host;
    agent::StructureHooks              hooks;
    bool                               dirty    = false;
    int                                rebuilds = 0;

    Replica(ipc::WindowId window, uint64_t figure_id) : id(window), fid(figure_id)
    {
        ops.set_client(id);
        undo = std::make_shared<agent::WindowUndo>(
            ops,
            agent::WindowUndo::Figures{
                [this]
                { return figure && cache ? std::vector<uint64_t>{fid} : std::vector<uint64_t>{}; },
                [this](uint64_t f) -> Figure* { return f == fid ? figure.get() : nullptr; },
                [this](uint64_t f) -> const ipc::FigureDocument*
                { return f == fid && cache ? &*cache : nullptr; }});
        mgr.set_push_hook(
            [weak = std::weak_ptr(undo)](UndoAction& a)
            {
                if (const auto u = weak.lock())
                    u->pushed(a);
            });
        // main.cpp's edit hook: edit() and edit_structure() steps are ops.
        mgr.set_edit_hook(
            [weak = std::weak_ptr(undo)](const DocEdit& e, UndoAction& a)
            {
                const auto u = weak.lock();
                return u && u->edited(e, a);
            });
        host.figure_ids = [this]
        { return figure ? std::vector<FigureId>{REG_ID} : std::vector<FigureId>{}; };
        host.figure  = [this](FigureId f) { return f == REG_ID ? figure.get() : nullptr; };
        host.remove  = remove_now;
        host.removed = [this](AxesBase&, Series& s, bool)
        { ops.removed(fid, s, cache ? &*cache : nullptr); };
        host.added = [this](AxesBase&, Series& s, bool moved, size_t index)
        {
            if (figure)
                ops.added(fid, *figure, s, moved, index, cache ? &*cache : nullptr);
        };
        host.undo = &mgr;
        // main.cpp's structure hooks: undo actions with callbacks that may
        // reach the figure go when series or axes leave it.
        hooks.took_out = [this](uint64_t, Figure& f, const agent::Gone&)
        {
            mgr.remove_if([&f](const UndoAction& a)
                          { return agent::goes_with(a, f, [](const void*) { return false; }); });
        };
        undo->set_hooks(hooks);
    }

    // A message from the backend.
    void take(ipc::Message m)
    {
        m.header.window_id = id;
        if (m.header.type == ipc::MessageType::STATE_OPS)
        {
            const auto p = ipc::decode_state_ops(m.payload);
            if (!p)
            {
                ADD_FAILURE() << "window " << id << ": STATE_OPS does not decode";
                return;
            }
            state_ops(*p);
            return;
        }
        auto e = receiver.receive(m);
        if (e && document_event(std::move(*e)))
            dirty = true;
    }

    // main.cpp's STATE_OPS case.
    void state_ops(const ipc::StateOpsPayload& p)
    {
        if (p.figure_id != fid)
            return;
        undo->received(p, id);
        if (agent::receive_ops(ops, p, id, cache ? &*cache : nullptr, figure.get(), &hooks))
            dirty = true;
    }

    // main.cpp's document events for this window's one figure: true when the
    // figure must be built again from the cache.
    bool document_event(ipc::DocumentReceiver::Event&& e)
    {
        using Kind = ipc::DocumentReceiver::Event::Kind;
        if (e.document.figure_id != fid)
            return false;
        const bool cached = cache.has_value();
        if (!cached && e.kind != Kind::Full)
            return false;
        if (!cached)
            cache.emplace();
        const agent::DocumentTaken taken =
            agent::take_document(*cache, cached, std::move(e), figure.get(), &ops);
        if (!taken.map_fits)
            ADD_FAILURE() << "window " << id << ": the series map does not fit its cache";
        return taken.rebuild;
    }

    // The loop's first steps (main.cpp's loop top): the undo flips' structure
    // ops, the bridge, then the requests to send.  The user acted after the
    // last settle().
    std::vector<ipc::ReqApplyOpsPayload> pass()
    {
        undo->apply_deferred();
        if (figure && cache)
            ops.bridge(fid, *figure, *cache);
        return ops.take();
    }

    // After the requests went out: an undo flip that did not apply in place
    // asks for a rebuild.
    void after_send()
    {
        if (!undo->take_rebuild().empty())
            dirty = true;
    }

    // After the messages: build the figure again when something asked.
    void settle()
    {
        if (dirty && cache)
            rebuild();
        dirty = false;
    }

    // main.cpp's rebuild of one figure (rebuild_one()).
    void rebuild()
    {
        ++rebuilds;
        auto again = agent::build_again(fid, *cache, ops);
        if (!again)
        {
            ADD_FAILURE() << "window " << id << ": the cache does not build";
            return;
        }
        mgr.remove_if([](const UndoAction& a) { return !a.by_ops; });
        figure = std::move(again);
    }
};

// The backend: a FigureStore and the windows that show its figure.
class ServerMode : public Mode
{
   public:
    explicit ServerMode(size_t windows = 1)
    {
        fid_ = model_.create_figure(FIGURE_TITLE);
        for (size_t i = 0; i < windows; ++i)
            windows_.push_back(std::make_unique<Replica>(static_cast<ipc::WindowId>(i + 1), fid_));
        // A new window gets the figure's document (send_figures()).
        const auto docs = feed_.documents({fid_});
        EXPECT_EQ(docs.size(), 1u);
        for (auto& w : windows_)
        {
            if (!docs.empty())
                for (const auto& m : ipc::document_messages(docs[0], SESSION, w->id, 1))
                    w->take(m);
            w->settle();
        }
    }

    daemon::FigureStore& model() { return model_; }
    uint64_t             figure_id() const { return fid_; }
    Replica&             window(size_t i) { return *windows_.at(i); }

    // What windows sent without a user action (an echo of the backend's
    // change), and what the model refused (a window's ops, a client's samples).
    std::vector<std::string> echoes;
    std::vector<std::string> refusals;

    uint32_t subplot(int rows, int cols, int /*index*/, bool is_3d) override
    {
        // handle_req_create_axes(): the index is the next free cell.
        const Ids before = ids_of(current());
        model_.set_grid(fid_, rows, cols);
        const uint32_t i = model_.add_axes(fid_, is_3d);
        ipc::DiffOp    op;
        op.type       = ipc::DiffOp::Type::ADD_AXES;
        op.figure_id  = fid_;
        op.axes_index = i;
        op.bool_val   = is_3d;
        int32_t r = 1, c = 1;
        if (model_.get_grid(fid_, r, c))
        {
            op.f1 = r;
            op.f2 = c;
        }
        publish("subplot", {op});
        number_new(before.axes, ids_of(current()).axes, axes_ids_, "subplot");
        EXPECT_EQ(i + 1, axes_ids_.size()) << "the model's axes number";
        return i;
    }

    uint32_t plot(uint32_t axes, const SeriesSpec& spec) override
    {
        if (spec.client_type.empty())
            return plot_in_window(axes, spec);
        // handle_req_add_series()
        EXPECT_TRUE(model_.has_axes(fid_, axes)) << spec.label;
        const Ids  before_add = ids_of(current());
        const auto before     = model_.document(fid_, false);
        uint32_t   idx        = 0;
        auto       op = model_.add_series_with_diff(fid_, spec.label, spec.client_type, axes, idx);
        std::vector<ipc::DiffOp> ops{op};
        if (!spec.label.empty())
        {
            ipc::DiffOp label;
            label.type         = ipc::DiffOp::Type::SET_SERIES_LABEL;
            label.figure_id    = fid_;
            label.series_index = idx;
            label.str_val      = spec.label;
            ops.push_back(label);
        }
        publish("add " + spec.label, ops);
        number_new(before_add.series, ids_of(current()).series, series_ids_, spec.label);
        EXPECT_EQ(idx + 1, series_ids_.size()) << spec.label << ": the model's series number";

        // The samples and arguments of the call, as the client sends them:
        // the call made on a copy of the model's axes before the add (as the
        // in-process figure's, with the series before it, for the colour
        // cycle).
        auto      copy = before ? ipc::build_figure(*before) : nullptr;
        AxesBase* ax =
            copy && axes < axes_ids_.size() ? axes_with_id(*copy, axes_ids_[axes]) : nullptr;
        if (!ax)
        {
            ADD_FAILURE() << spec.label << ": the model's axes " << axes << " does not build";
            return idx;
        }
        Series& made = spec.make(*ax);
        made.label(spec.label);
        // A type whose data is a property (shapes) or a plugin's has no
        // samples, and a client sends none.
        for (const auto& buf : doc::encode_samples(made))
            if (flatbuffers::GetRoot<doc::fb::SeriesData>(buf.data())->samples_type()
                != doc::fb::SeriesSamples::NONE)
                send_samples(idx, buf, 0);

        const Figure* live = model_.live_figure(fid_);
        const Series* now =
            live && idx < series_ids_.size() ? series_with_id(*live, series_ids_[idx]) : nullptr;
        if (!now)
        {
            ADD_FAILURE() << spec.label << ": not in the model's figure";
            return idx;
        }
        // Its arguments: the series and type-specific properties the call
        // left different from the model's new series (noted in `defaults`).
        const auto            made_state = doc::capture(made);
        const auto            now_state  = doc::capture(*now);
        std::vector<uint16_t> series_props;
        for (const auto p : doc::diff(now_state, made_state))
            series_props.push_back(static_cast<uint16_t>(p));
        if (!series_props.empty())
        {
            defaults.push_back(
                spec.label + " SeriesState: "
                + doc::prop_names<doc::fb::SeriesStateT>(doc::diff(now_state, made_state)));
            std::string why;
            EXPECT_TRUE(model_.set_properties(fid_,
                                              ipc::PropertyNode::Series,
                                              idx,
                                              0,
                                              series_props,
                                              doc::encode(made_state),
                                              &why))
                << spec.label << ": " << why;
            publish("properties of " + spec.label, {}, true);
        }
        live = model_.live_figure(fid_);
        now  = live ? series_with_id(*live, series_ids_[idx]) : nullptr;
        std::vector<uint8_t> state;
        const auto props = now ? kind_delta(doc::capture_kind(*now), doc::capture_kind(made), state)
                               : std::vector<uint16_t>{};
        if (!props.empty())
        {
            std::string why;
            EXPECT_TRUE(model_.set_properties(fid_,
                                              ipc::PropertyNode::SeriesKind,
                                              idx,
                                              0,
                                              props,
                                              state,
                                              &why))
                << spec.label << ": " << why;
            publish("arguments of " + spec.label, {}, true);
        }
        return idx;
    }

    // The SeriesState properties each plot() sent: the ones the scenario set,
    // and any default where the model's new series differs from the C++
    // call's (colour cycle ...), a mode difference to report.
    std::vector<std::string> defaults;

    void edit(const Edit& e) override
    {
        // The values: the C++ call on a copy of the model's figure.
        const auto d = model_.document(fid_, true);
        auto       f = d ? ipc::build_figure(*d) : nullptr;
        if (!f)
        {
            ADD_FAILURE() << e.what << ": the model's document does not build";
            return;
        }
        const auto  state = run_edit(*f, e, axes_ids_, series_ids_);
        std::string why;
        EXPECT_TRUE(model_.set_properties(fid_, e.node, e.index, 0, e.props, state, &why))
            << e.what << ": refused: " << why;
        publish(e.what, {}, true);
    }

    void remove(uint32_t series) override
    {
        bool removed = false;
        auto op      = model_.remove_series(fid_, series, &removed);
        EXPECT_TRUE(removed) << "remove series " << series;
        if (!removed)
            return;
        publish("remove", {op});
        series_ids_.erase(series_ids_.begin() + series);
    }

    void set_samples(uint32_t                            series,
                     const std::function<void(Series&)>& data,
                     size_t                              chunk) override
    {
        // The client's buffer: the data set on a copy of the series.
        const auto d = model_.document(fid_, false);
        auto       f = d ? ipc::build_figure(*d) : nullptr;
        Series*    s =
            f && series < series_ids_.size() ? series_with_id(*f, series_ids_[series]) : nullptr;
        if (!s)
        {
            ADD_FAILURE() << "set_samples: no series " << series;
            return;
        }
        data(*s);
        const auto bufs = doc::encode_samples(*s);
        EXPECT_EQ(bufs.size(), 1u);
        for (const auto& b : bufs)
            send_samples(series, b, chunk);
    }

    void append(uint32_t series, const std::vector<float>& points) override
    {
        // handle_req_append_data()
        EXPECT_FALSE(model_.has_structured_data(fid_, series)) << "append to series " << series;
        auto op = model_.append_series_data(fid_, series, {points.begin(), points.end()});
        publish("append", {op});
    }

    void ui(const std::function<void(Ui&)>& action, size_t window) override
    {
        Replica& w = *windows_.at(window);
        if (!w.figure)
        {
            ADD_FAILURE() << "window " << w.id << " shows no figure";
            return;
        }
        Ui u{*w.figure, Replica::REG_ID, w.host, w.mgr, [this, &w](uint32_t i) {
                 return i < axes_ids_.size() && w.figure ? axes_with_id(*w.figure, axes_ids_[i])
                                                         : nullptr;
             }};
        action(u);
        flush();
    }

    // Points a topic adds to a line that keeps the newest @p keep.
    void stream(uint32_t series, const std::vector<double>& points, size_t keep)
    {
        publish("stream", {model_.append_series_data(fid_, series, points, keep)});
    }

    // A user action in the first window whose requests reach the model only
    // after @p meanwhile.
    void ui_late(const std::function<void(Ui&)>& action, const std::function<void()>& meanwhile)
    {
        Replica& w = *windows_.at(0);
        Ui       u{*w.figure, Replica::REG_ID, w.host, w.mgr, [](uint32_t) { return nullptr; }};
        action(u);
        std::vector<std::pair<ipc::RequestId, ipc::ReqApplyOpsPayload>> late;
        for (const auto& req : w.pass())
        {
            late.emplace_back(next_request_++, req);
            w.ops.sent(late.back().first, req);
        }
        w.after_send();
        meanwhile();
        for (const auto& [id, req] : late)
        {
            const auto got = ipc::decode_req_apply_ops(ipc::encode_req_apply_ops(req));
            ASSERT_TRUE(got);
            apply_ops(w, id, *got);
        }
        for (auto& each : windows_)
            each->settle();
        flush();
    }

    std::vector<Copy> copies() override
    {
        std::vector<Copy> out;
        out.push_back({"the model", model_.live_figure(fid_), nullptr});
        for (auto& w : windows_)
        {
            const std::string name = "window " + std::to_string(w->id);
            out.push_back({name, w->figure.get(), nullptr});
            if (w->cache)
            {
                auto built = ipc::build_figure(*w->cache);
                out.push_back({name + " (built from its cache)", built.get(), std::move(built)});
            }
            EXPECT_EQ(w->ops.pending(), 0u) << name << ": requests not answered";
            EXPECT_EQ(w->ops.queued(), 0u) << name << ": ops not sent";
        }
        return out;
    }

   private:
    // A window makes the series (a plot or paste: series_ops::record_added),
    // which reaches the model as a Create.
    uint32_t plot_in_window(uint32_t axes, const SeriesSpec& spec)
    {
        const size_t before = series_ids_.size();
        const Ids    ids    = ids_of(current());
        ui(
            [&](Ui& u)
            {
                AxesBase* a = u.axes(axes);
                if (!a)
                {
                    ADD_FAILURE() << spec.label << ": the window has no axes " << axes;
                    return;
                }
                Series& s = spec.make(*a);
                s.label(spec.label);
                series_ops::record_added(u.host, u.axes_ref(axes), {&s}, "Plot " + spec.label);
            },
            0);
        const Ids after = ids_of(current());
        if (after.series.size() == ids.series.size())
        {
            // The window kept it (record_added() takes snapshot types only).
            stays_local.push_back(spec.label);
            return static_cast<uint32_t>(before);
        }
        number_new(ids.series, after.series, series_ids_, spec.label);
        return static_cast<uint32_t>(series_ids_.size() - 1);
    }

   public:
    // Series a window made that never reached the model (plot()).
    std::vector<std::string> stays_local;

   private:
    // REQ_SET_SAMPLES, in chunks of @p chunk bytes (0: one message), through
    // the wire codec and the backend's SamplesChunkAssembler.
    void send_samples(uint32_t series, const std::vector<uint8_t>& bytes, size_t chunk)
    {
        const size_t   size  = chunk == 0 ? std::max<size_t>(bytes.size(), 1) : chunk;
        const uint32_t count = static_cast<uint32_t>((bytes.size() + size - 1) / size);
        for (uint32_t k = 0; k < std::max(count, 1u); ++k)
        {
            ipc::ReqSetSamplesPayload p;
            p.figure_id     = fid_;
            p.series_index  = series;
            const size_t lo = size_t{k} * size;
            const size_t hi = std::min(bytes.size(), lo + size);
            p.samples.assign(bytes.begin() + lo, bytes.begin() + hi);
            p.chunk_index = k;
            p.chunk_count = std::max(count, 1u);
            p.total_size  = p.chunk_count > 1 ? bytes.size() : 0;
            auto req      = ipc::decode_req_set_samples(ipc::encode_req_set_samples(p));
            if (!req)
            {
                ADD_FAILURE() << "REQ_SET_SAMPLES does not decode";
                return;
            }
            auto r = chunks_.add(1, std::move(*req));
            if (r.status == daemon::SamplesChunkAssembler::Status::Error)
            {
                ADD_FAILURE() << "REQ_SET_SAMPLES: " << r.error;
                return;
            }
            if (r.status == daemon::SamplesChunkAssembler::Status::Pending)
                continue;
            std::string why;
            int         code = 0;
            if (!model_.set_series_samples(fid_, series, r.bytes, &why, &code))
            {
                refusals.push_back("REQ_SET_SAMPLES of series " + std::to_string(series) + ": "
                                   + std::to_string(code) + " " + why);
                return;
            }
            publish("set_samples", {}, true);
        }
    }

    // publish_to_windows(): the figures @p ops (or the request, @p changed)
    // changed go to every window.  Then the windows run their loop: with no
    // user action they must send nothing.
    void publish(const std::string& what, std::vector<ipc::DiffOp> ops, bool changed = false)
    {
        ipc::StateDiffPayload diff, rest;
        diff.ops = std::move(ops);
        std::vector<uint64_t> changed_ids;
        if (changed)
            changed_ids.push_back(fid_);
        const auto ids = feed_.changed_figures(diff, rest, changed_ids);
        send_updates(ids);
        for (auto& w : windows_)
            w->settle();
        if (const size_t sent = flush())
            echoes.push_back(what + ": " + std::to_string(sent) + " request(s) with "
                             + describe_last_);
    }

    void send_updates(std::span<const uint64_t> ids)
    {
        for (auto& u : feed_.window_updates(ids, SESSION, [](uint64_t) { return true; }))
            for (auto& w : windows_)
                for (const auto& m : u.messages)
                    w->take(m);
    }

    // The windows' loop passes until none sends anything: each request goes
    // through the codec to the model (handle_req_apply_ops()), its STATE_OPS
    // to every window.  Returns the number of requests sent.
    size_t flush()
    {
        size_t sent = 0;
        for (int round = 0; round < 8; ++round)
        {
            bool any = false;
            for (auto& w : windows_)
            {
                for (const auto& req : w->pass())
                {
                    any = true;
                    ++sent;
                    describe_last_          = describe(req);
                    const ipc::RequestId id = next_request_++;
                    w->ops.sent(id, req);
                    const auto got = ipc::decode_req_apply_ops(ipc::encode_req_apply_ops(req));
                    if (!got)
                    {
                        ADD_FAILURE() << "REQ_APPLY_OPS does not decode";
                        continue;
                    }
                    apply_ops(*w, id, *got);
                }
                w->after_send();
            }
            for (auto& w : windows_)
                w->settle();
            if (!any)
                return sent;
        }
        ADD_FAILURE() << "the windows keep sending ops";
        return sent;
    }

    void apply_ops(Replica& from, ipc::RequestId id, ipc::ReqApplyOpsPayload req)
    {
        std::string why;
        model_.follow_points(req.figure_id, req.ops);
        if (!model_.apply_ops(req.figure_id, req.ops, &why))
        {
            refusals.push_back(why + " (" + describe(req) + ")");
            if (from.ops.refused(id, 409))
                from.dirty = true;
            return;
        }
        for (auto& op : req.ops)
            op.was.clear();
        ipc::StateOpsPayload out;
        out.figure_id  = req.figure_id;
        out.revision   = model_.revision();
        out.window_id  = from.id;
        out.request_id = id;
        out.ops        = req.ops;
        ipc::Message m;
        m.header.type        = ipc::MessageType::STATE_OPS;
        m.header.session_id  = SESSION;
        m.payload            = ipc::encode_state_ops(out);
        m.header.payload_len = static_cast<uint32_t>(m.payload.size());
        for (auto& w : windows_)
            w->take(m);
        // send_state_ops(): replaced samples follow, to every window.
        if (feed_.samples_waiting(req.figure_id))
        {
            const uint64_t ids[] = {req.figure_id};
            send_updates(ids);
        }
    }

    static std::string describe(const ipc::ReqApplyOpsPayload& req)
    {
        std::string out;
        for (const auto& op : req.ops)
            out += (out.empty() ? "ops " : ", ") + std::string("kind ")
                   + std::to_string(static_cast<int>(op.kind)) + " node "
                   + std::to_string(static_cast<int>(op.node));
        return out;
    }

    std::optional<doc::fb::FigureDocT> current()
    {
        const auto d = model_.document(fid_, false);
        if (!d)
        {
            ADD_FAILURE() << "the model has no document";
            return std::nullopt;
        }
        return doc::decode<doc::fb::FigureDocT>(d->doc);
    }

    daemon::FigureStore                   model_;
    daemon::WindowFeed                    feed_{model_};
    uint64_t                              fid_ = 0;
    daemon::SamplesChunkAssembler         chunks_;
    std::vector<std::unique_ptr<Replica>> windows_;
    ipc::RequestId                        next_request_ = 1;
    std::string                           describe_last_;
};

// ─── Both at once ────────────────────────────────────────────────────────────

struct Difference
{
    std::string who;
    std::string path;
};

// A scenario's steps run on both modes; expect_same() compares every copy
// with the in-process figure.
struct Dual
{
    InProcMode inproc;
    ServerMode server;

    explicit Dual(size_t windows = 1) : server(windows) {}

    // A new axes, with no explicit limits in either mode (BareSubplotLimits).
    // With @p pin_limits both then get limits 0..1 as a client's next
    // request, so the scenarios' views do not depend on their data.
    uint32_t subplot(int rows, int cols, int index, bool is_3d = false, bool pin_limits = true)
    {
        const uint32_t a = inproc.subplot(rows, cols, index, is_3d);
        const uint32_t b = server.subplot(rows, cols, index, is_3d);
        EXPECT_EQ(a, b) << "subplot " << index;
        if (!pin_limits)
            return a;
        if (is_3d)
            edit(axes3d_edit(
                "limits 0..1",
                a,
                {doc::Axes3DProp::XLimits, doc::Axes3DProp::YLimits, doc::Axes3DProp::ZLimits},
                [](Axes3D& x)
                {
                    x.xlim(0.0, 1.0);
                    x.ylim(0.0, 1.0);
                    x.zlim(0.0, 1.0);
                }));
        else
            edit(axes_edit("limits 0..1",
                           a,
                           {doc::AxesProp::XLimits, doc::AxesProp::YLimits},
                           [](Axes& x)
                           {
                               x.xlim(0.0, 1.0);
                               x.ylim(0.0, 1.0);
                           }));
        return a;
    }
    uint32_t plot(uint32_t axes, const SeriesSpec& spec)
    {
        const uint32_t a = inproc.plot(axes, spec);
        const uint32_t b = server.plot(axes, spec);
        EXPECT_EQ(a, b) << "plot " << spec.label;
        return a;
    }
    void edit(const Edit& e)
    {
        inproc.edit(e);
        server.edit(e);
    }
    void remove(uint32_t series)
    {
        inproc.remove(series);
        server.remove(series);
    }
    void set_samples(uint32_t series, const std::function<void(Series&)>& data, size_t chunk)
    {
        inproc.set_samples(series, data, chunk);
        server.set_samples(series, data, chunk);
    }
    void append(uint32_t series, const std::vector<float>& points)
    {
        inproc.append(series, points);
        server.append(series, points);
    }
    void ui(const std::function<void(Ui&)>& action, size_t window = 0)
    {
        inproc.ui(action, 0);
        server.ui(action, window);
    }

    // Where each copy differs from the in-process figure.
    std::vector<Difference> differences()
    {
        std::vector<Difference> out;
        auto                    want = inproc.copies();
        if (want.empty() || !want[0].figure)
        {
            out.push_back({"in-process", "no figure"});
            return out;
        }
        const Snapshot ref = snapshot_of(*want[0].figure);
        for (auto& c : server.copies())
        {
            if (!c.figure)
            {
                out.push_back({c.who, "no figure"});
                continue;
            }
            if (auto path = first_difference(ref, snapshot_of(*c.figure)); !path.empty())
                out.push_back({c.who, std::move(path)});
        }
        return out;
    }

    // Every copy equals the in-process figure after @p step, and the windows
    // sent nothing on their own and had nothing refused.
    void expect_same(const std::string& step)
    {
        for (const auto& d : differences())
            ADD_FAILURE() << step << ": " << d.who << " differs from the in-process figure at "
                          << d.path;
        for (const auto& e : server.echoes)
            ADD_FAILURE() << step << ": a window sent ops with no user action: " << e;
        for (const auto& r : server.refusals)
            ADD_FAILURE() << step << ": the model refused: " << r;
        server.echoes.clear();
        server.refusals.clear();
    }
};

}   // namespace spectra::test::dual
