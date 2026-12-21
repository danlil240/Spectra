#pragma once

// Weak references to axes and series by instance_id(): every live AxesBase and
// Series registers itself in a process-wide table while it lives (the LiveAxes
// / LiveSeries members of the classes, see <spectra/axes.hpp> and
// <spectra/series.hpp>); a handle that holds only the ID resolves to the
// object, or to nullptr once it is destroyed.

#include <cstddef>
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

/// A member that reads like a raw `T*` but cannot dangle: it keeps only the
/// object's instance_id() and looks the object up on every use, giving
/// nullptr once it is destroyed.  For UI state that used to keep an Axes* or
/// Series* across frames (and needed a forget/notify call when it went):
/// uses keep their pointer syntax (`p->f()`, `if (p)`, `p == q`, passing p as
/// a T*).  T is AxesBase, Axes, Axes3D, Series or a Series subclass, or a
/// const version of one; an object of another dynamic type resolves to
/// nullptr, as dynamic_cast does.
///
/// Assigning takes the ID of a LIVE object (it reads `p->instance_id()`).
/// Each use takes the live table's lock: in a loop, resolve once into a
/// local T*.
template <class T>
class LivePtr
{
    using Bare = std::remove_const_t<T>;

   public:
    LivePtr() = default;
    LivePtr(std::nullptr_t) {}
    LivePtr(T* p) : id_(p != nullptr ? p->instance_id() : 0) {}
    LivePtr& operator=(std::nullptr_t)
    {
        id_ = 0;
        return *this;
    }
    LivePtr& operator=(T* p)
    {
        id_ = p != nullptr ? p->instance_id() : 0;
        return *this;
    }

    T* get() const
    {
        if (id_ == 0)
            return nullptr;
        if constexpr (std::is_base_of_v<Series, Bare>)
            return static_cast<T*>(dynamic_cast<Bare*>(live_series(id_)));
        else
            return static_cast<T*>(dynamic_cast<Bare*>(live_axes(id_)));
    }
    operator T*() const { return get(); }
    T* operator->() const { return get(); }
    T& operator*() const { return *get(); }

    /// The instance ID kept (0: none); nonzero also after the object is gone.
    std::uint64_t id() const { return id_; }
    /// The object kept is alive at @p p.  Never reads *p, so @p p may point
    /// to an object already destroyed.
    bool is(const Bare* p) const { return p != nullptr && get() == p; }

   private:
    std::uint64_t id_ = 0;
};

}   // namespace spectra