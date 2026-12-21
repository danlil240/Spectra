#pragma once

// Weak references to axes and series by instance_id(): every live AxesBase and
// Series registers itself in a process-wide table while it lives (the LiveAxes
// / LiveSeries members of the classes, see <spectra/axes.hpp> and
// <spectra/series.hpp>); a handle that holds only the ID resolves to the
// object, or to nullptr once it is destroyed.

#include <cstdint>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>
#include <type_traits>

namespace spectra
{

/// The live AxesBase / Series with this instance_id(), or nullptr once it is
/// destroyed (or for 0).  Thread-safe (one mutex per table).
AxesBase* live_axes(std::uint64_t instance);
Series*   live_series(std::uint64_t instance);

/// A weak reference to an axes: holds only its instance_id() and resolves on
/// get().  T is AxesBase, Axes or Axes3D (or a const version of one); get() is
/// nullptr once the object is gone or is not a T.
template <class T>
class AxesRef
{
   public:
    AxesRef() = default;
    /// Implicit on purpose (`ref = &ax;`); nullptr gives an empty ref.
    AxesRef(const AxesBase* axes) : id_(axes != nullptr ? axes->instance_id() : 0) {}
    T* get() const
    {
        using Bare = std::remove_const_t<T>;
        Bare* p    = dynamic_cast<Bare*>(live_axes(id_));
        return p != nullptr ? static_cast<T*>(p) : nullptr;
    }
    std::uint64_t id() const { return id_; }
    explicit      operator bool() const { return get() != nullptr; }
    void          reset() { id_ = 0; }
    bool          operator==(const AxesRef&) const = default;
    /// The object this ref names is alive at @p p.  Never reads *p, so @p p may
    /// point to an object already destroyed (cleanup code passes those).
    bool is(const AxesBase* p) const { return p != nullptr && id_ != 0 && live_axes(id_) == p; }

   private:
    std::uint64_t id_ = 0;
};

/// A weak reference to a series: like AxesRef, over Series or a subclass (or a
/// const version) and live_series().
template <class T>
class SeriesRef
{
   public:
    SeriesRef() = default;
    /// Implicit on purpose (`ref = &s;`); nullptr gives an empty ref.
    SeriesRef(const Series* series) : id_(series != nullptr ? series->instance_id() : 0) {}
    T* get() const
    {
        using Bare = std::remove_const_t<T>;
        Bare* p    = dynamic_cast<Bare*>(live_series(id_));
        return p != nullptr ? static_cast<T*>(p) : nullptr;
    }
    std::uint64_t id() const { return id_; }
    explicit      operator bool() const { return get() != nullptr; }
    void          reset() { id_ = 0; }
    bool          operator==(const SeriesRef&) const = default;
    /// The object this ref names is alive at @p p.  Never reads *p, so @p p may
    /// point to an object already destroyed (cleanup code passes those).
    bool is(const Series* p) const { return p != nullptr && id_ != 0 && live_series(id_) == p; }

   private:
    std::uint64_t id_ = 0;
};

}   // namespace spectra