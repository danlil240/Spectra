#pragma once

// The search for the sample under the pointer.  What it reads is collected into
// a NearestQuery first, so a search that takes long can run on a worker thread
// with copies of the samples (which share their memory with the series).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <thread>
#include <vector>

#include "core/series_columns.hpp"
#include "data/sample_view.hpp"
#include "ui/overlay/axes3d_pick.hpp"
#include "ui/overlay/axis_mapping.hpp"
#include "ui/overlay/sample_blocks.hpp"

namespace spectra
{

/// The samples of a 2D series.  The views are borrowed from the series, unless
/// `keep` holds them.
struct NearestSource
{
    const Series*               series       = nullptr;   // may be gone while a search runs
    int                         series_index = -1;        // in Axes::series()
    std::uint64_t               id           = 0;         // Series::instance_id()
    std::uint64_t               edition      = 0;         // of the samples (StreamPosition)
    std::uint64_t               first        = 0;
    double                      x_offset     = 0.0;
    double                      y_offset     = 0.0;
    data::SampleView            x, y;   // of the same length
    bool                        sorted   = false;
    bool                        vertices = true;    // the samples themselves can be hit
    bool                        segments = false;   // a place between two samples can be
    Endless                     endless  = Endless::No;
    std::shared_ptr<const void> keep;
};

/// A 2D axes under the pointer, with what can be hit in it.
struct NearestAxes
{
    std::size_t                index = 0;   // in axes_with_twins()
    AxisMapping                map;
    std::vector<NearestSource> sources;
};

struct NearestAxes3D
{
    std::size_t               index = 0;   // in Figure::all_axes()
    Pick3DView                view;
    std::vector<Pick3DSource> sources;
};

struct NearestQuery
{
    float                      x       = 0.0f;   // the pointer
    float                      y       = 0.0f;
    float                      snap_px = 0.0f;
    std::vector<NearestAxes>   axes;
    std::vector<NearestAxes3D> axes3d;

    // Everything the result depends on, as bits.
    std::vector<std::uint64_t> view;   // the pointer aside
    std::vector<std::uint64_t> data;

    [[nodiscard]] bool same_view(const NearestQuery& q) const
    {
        return view == q.view && data == q.data;
    }
    [[nodiscard]] bool same(const NearestQuery& q) const
    {
        return x == q.x && y == q.y && same_view(q);
    }
};

/// A place on a 2D series.
struct NearestHit
{
    bool        found        = false;
    std::size_t axes         = 0;    // NearestAxes::index
    int         series_index = -1;   // NearestSource::series_index
    bool        contour      = false;
    std::size_t point_index  = 0;
    double      data_x       = 0.0;
    double      data_y       = 0.0;
    float       screen_x     = 0.0f;
    float       screen_y     = 0.0f;
    float       dy_dx        = 0.0f;
    bool        dy_dx_valid  = false;
    float       distance2    = std::numeric_limits<float>::max();   // in pixels, squared
};

struct NearestFound
{
    NearestHit vertex;    // the nearest sample, at any distance
    NearestHit segment;   // the nearest place between two samples in the snap radius
    NearestHit gap;       // the nearest missing sample of a line in the radius, along x only
    // For each of NearestQuery::axes3d.
    std::vector<Nearest3DPickCandidate> picks;
    std::size_t                         samples_examined = 0;
};

/// What of @p figure is under the place (x, y).  @p shapes: see pick_3d_sources().
NearestQuery make_nearest_query(const Figure&               figure,
                                float                       x,
                                float                       y,
                                float                       snap_px,
                                std::vector<ShapeVertices>* shapes = nullptr);

/// The same for the samples (not the lines between them) of the lines and
/// scatters of @p axes (NearestHit::axes 0) and of its right Y axis (1).  With
/// @p only: of this series of @p axes, at any distance.
NearestQuery make_nearest_query(const Axes&   axes,
                                float         x,
                                float         y,
                                float         snap_px,
                                const Series* only = nullptr);

/// False when @p effort ran out before the end.
bool search_nearest(const NearestQuery& query,
                    SampleBoxCache&     boxes,
                    SearchEffort&       effort,
                    NearestFound&       out);

/// Runs the searches of one thread, each long one on a worker thread, one at a
/// time.  A newer query makes the running one stop.
class NearestSearch
{
   public:
    // What the calling thread does at most itself (SearchEffort): about 1 ms.
    static constexpr std::size_t EFFORT = 120'000;

    NearestSearch() = default;
    ~NearestSearch() { cancel(); }
    NearestSearch(const NearestSearch&)            = delete;
    NearestSearch& operator=(const NearestSearch&) = delete;

    /// Allow the worker thread.  @p wake is called on it when find() can answer
    /// again.  Without this find() always answers.
    void set_background(std::function<void()> wake, std::size_t effort = EFFORT)
    {
        wake_   = std::move(wake);
        effort_ = effort;
    }

    /// The answer to @p query, or null when it is not known yet: ask again when
    /// woken, or in the next frame when wants_frame().  @p now: wait for it.
    const NearestFound* find(NearestQuery query, bool now = false);

    /// True when find() would get further than the last time.
    [[nodiscard]] bool wants_frame() const
    {
        return changing_ || (job_ && job_->finished.load(std::memory_order_acquire));
    }
    /// Changes with every answer that was not known before.
    [[nodiscard]] std::uint64_t answers() const { return answers_; }

    /// Nobody waits for the running search any more.  Waits until it stopped,
    /// which takes well under a millisecond.
    void cancel();

   private:
    struct Job
    {
        NearestQuery      query;
        SampleBoxCache    boxes;
        NearestFound      found;
        bool              done = false;   // not stopped before the end
        std::size_t       used = 0;
        std::atomic<bool> stop{false};
        std::atomic<bool> finished{false};
        std::thread       thread;

        void run();
    };

    const NearestFound* answer(NearestQuery&& query, NearestFound&& found);
    // Joins the worker and takes over what it found.
    void collect();
    bool start(NearestQuery& query);

    std::function<void()> wake_;
    std::size_t           effort_ = EFFORT;
    std::unique_ptr<Job>  job_;
    SampleBoxCache        boxes_;

    bool                       known_ = false;   // query_ is answered by found_
    NearestQuery               query_;
    NearestFound               found_;
    std::uint64_t              answers_ = 0;
    std::vector<std::uint64_t> last_data_;   // of the last query
    bool                       changing_ = false;
    // A search in this view was too long for the calling thread.
    std::vector<std::uint64_t> long_view_;
};

}   // namespace spectra
