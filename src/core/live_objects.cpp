#include "live_objects.hpp"

#include <mutex>
#include <unordered_map>

namespace spectra
{
namespace
{
// One process-wide table per kind: instance_id() -> live object, guarded by
// its own mutex.
template <class T>
struct LiveTable
{
    std::mutex                            mutex;
    std::unordered_map<std::uint64_t, T*> objects;

    T* find(std::uint64_t id)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto                  it = objects.find(id);
        return it != objects.end() ? it->second : nullptr;
    }
    void insert(T* object, std::uint64_t id)
    {
        std::lock_guard<std::mutex> lock(mutex);
        objects[id] = object;
    }
    void erase(std::uint64_t id)
    {
        std::lock_guard<std::mutex> lock(mutex);
        objects.erase(id);
    }
};

// Never destroyed: an axes or series in a static object may outlive a static
// table at exit.
LiveTable<AxesBase>& axes_table()
{
    static auto* table = new LiveTable<AxesBase>;
    return *table;
}

LiveTable<Series>& series_table()
{
    static auto* table = new LiveTable<Series>;
    return *table;
}
}   // namespace

AxesBase* live_axes(std::uint64_t instance)
{
    return instance == 0 ? nullptr : axes_table().find(instance);
}

Series* live_series(std::uint64_t instance)
{
    return instance == 0 ? nullptr : series_table().find(instance);
}

// The LiveAxes / LiveSeries members declared in the public headers: they
// register (object, id) while the member lives and erase id from the table on
// destruction.  IDs are process-unique and never reused, so insert never
// collides; a copied object registers itself under its fresh ID (its own
// default member initializer), never the source's.
namespace detail
{
LiveAxes::LiveAxes(AxesBase* axes, std::uint64_t id) : id_(id)
{
    axes_table().insert(axes, id);
}

LiveAxes::~LiveAxes()
{
    axes_table().erase(id_);
}

LiveSeries::LiveSeries(Series* series, std::uint64_t id) : id_(id)
{
    series_table().insert(series, id);
}

LiveSeries::~LiveSeries()
{
    series_table().erase(id_);
}
}   // namespace detail

}   // namespace spectra