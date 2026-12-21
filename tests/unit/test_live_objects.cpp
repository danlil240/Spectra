// Weak references to live axes and series by instance_id() (src/core/live_objects.hpp):
// an AxesRef / SeriesRef holds only the ID and resolves while the object lives;
// it is nullptr once the axes is destroyed or the series is removed, for a wrong
// type, for 0 and after reset().  A copied series gets its own ID and entry.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "core/live_objects.hpp"

using namespace spectra;

TEST(LiveObjects, BareAxesAndFigureAxesResolve)
{
    Axes bare;
    EXPECT_EQ(live_axes(bare.instance_id()), &bare);

    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);

    AxesRef<Axes>     ref2d(&ax);
    AxesRef<AxesBase> refBase(&ax);
    EXPECT_EQ(ref2d.get(), &ax);
    EXPECT_EQ(refBase.get(), &ax);
    EXPECT_TRUE(ref2d);
    EXPECT_EQ(ref2d.id(), ax.instance_id());
    EXPECT_EQ(ref2d.id(), refBase.id());
    EXPECT_TRUE(ref2d.is(&ax));
}

TEST(LiveObjects, AxesRefEmptyAfterAxesDies)
{
    AxesRef<Axes> ref;
    {
        Axes bare;
        ref = &bare;
        EXPECT_TRUE(ref);
    }
    EXPECT_FALSE(ref);
    EXPECT_EQ(ref.get(), nullptr);
    EXPECT_EQ(live_axes(ref.id()), nullptr);

    {
        Figure fig;
        Axes&  ax = fig.subplot(1, 1, 1);
        ref       = &ax;
        EXPECT_TRUE(ref);
    }
    EXPECT_FALSE(ref);
}

TEST(LiveObjects, AxesRefTypeChecks)
{
    Figure  fig;
    Axes&   ax  = fig.subplot(2, 2, 1);
    Axes3D& ax3 = fig.subplot3d(2, 2, 4);

    // An AxesBase ref works for both 2D and 3D.
    EXPECT_EQ(AxesRef<AxesBase>(&ax).get(), &ax);
    EXPECT_EQ(AxesRef<AxesBase>(&ax3).get(), static_cast<AxesBase*>(&ax3));
    // A 2D axes is not an Axes3D and vice versa.
    EXPECT_EQ(AxesRef<Axes3D>(&ax).get(), nullptr);
    EXPECT_EQ(AxesRef<Axes>(&ax3).get(), nullptr);
    EXPECT_EQ(AxesRef<Axes3D>(&ax3).get(), &ax3);
    // The const versions resolve the same.
    EXPECT_EQ(AxesRef<const Axes>(&ax).get(), static_cast<const Axes*>(&ax));
    EXPECT_EQ(AxesRef<const Axes3D>(&ax3).get(), static_cast<const Axes3D*>(&ax3));
    EXPECT_EQ(AxesRef<const AxesBase>(&ax3).get(), static_cast<const AxesBase*>(&ax3));
    // is() compares IDs, not types.
    EXPECT_TRUE(AxesRef<Axes3D>(&ax3).is(&ax3));
    EXPECT_FALSE(AxesRef<Axes3D>(&ax3).is(&ax));
    EXPECT_FALSE(AxesRef<Axes3D>(&ax3).is(nullptr));
}

TEST(LiveObjects, SeriesRefResolvesUntilRemoved)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);

    SeriesRef<Series>     refBase;
    SeriesRef<LineSeries> refLine;
    {
        LineSeries& s = ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
        refBase       = &s;
        refLine       = &s;
        EXPECT_EQ(refBase.get(), static_cast<Series*>(&s));
        EXPECT_EQ(refLine.get(), &s);
        EXPECT_TRUE(refLine.is(&s));
        EXPECT_EQ(live_series(s.instance_id()), static_cast<Series*>(&s));

        LineSeries& s2 = ax.line(std::vector<float>{2.f, 3.f}, std::vector<float>{3.f, 4.f});
        ASSERT_TRUE(ax.remove_series(0));
        EXPECT_FALSE(refBase);   // s destroyed
        EXPECT_FALSE(refLine);
        EXPECT_EQ(refLine.get(), nullptr);
        EXPECT_EQ(live_series(s2.instance_id()), &s2);
    }
    ax.clear_series();
    EXPECT_FALSE(refLine);
    EXPECT_EQ(live_series(refLine.id()), nullptr);
}

TEST(LiveObjects, SeriesRefEmptyWhenAxesDies)
{
    SeriesRef<Series> ref;
    {
        Figure      fig;
        Axes&       ax = fig.subplot(1, 1, 1);
        LineSeries& s  = ax.line(std::vector<float>{0.f}, std::vector<float>{1.f});
        ref            = &s;
        EXPECT_TRUE(ref);
    }
    EXPECT_FALSE(ref);
    EXPECT_EQ(live_series(ref.id()), nullptr);
}

TEST(LiveObjects, SeriesCopyGetsOwnIdAndRegistration)
{
    Series original;
    {
        Series copy(original);
        EXPECT_NE(copy.instance_id(), original.instance_id());
        EXPECT_EQ(live_series(copy.instance_id()), &copy);
        EXPECT_EQ(live_series(original.instance_id()), &original);
        EXPECT_EQ(SeriesRef<Series>(&copy).get(), &copy);
        EXPECT_EQ(SeriesRef<Series>(&original).get(), &original);
    }
    // The copy is gone; the original is still resolvable.
    EXPECT_EQ(live_series(original.instance_id()), &original);

    // Assignment keeps the target's ID and registration.
    Series        target;
    Series        source;
    std::uint64_t target_id = target.instance_id();
    target                  = source;
    EXPECT_EQ(target.instance_id(), target_id);
    EXPECT_EQ(live_series(target_id), &target);
}

TEST(LiveObjects, EmptyRefsZeroIdsAndIs)
{
    AxesRef<Axes>     axesRef;
    SeriesRef<Series> seriesRef;
    EXPECT_EQ(axesRef.id(), 0u);
    EXPECT_EQ(seriesRef.id(), 0u);
    EXPECT_FALSE(axesRef);
    EXPECT_FALSE(seriesRef);
    EXPECT_EQ(axesRef.get(), nullptr);
    EXPECT_EQ(live_axes(0), nullptr);
    EXPECT_EQ(live_series(0), nullptr);

    Axes bare;
    axesRef = nullptr;   // an empty ref
    EXPECT_FALSE(axesRef);
    EXPECT_FALSE(axesRef.is(&bare));   // id 0 never resolves

    axesRef = &bare;
    EXPECT_TRUE(axesRef);
    EXPECT_TRUE(axesRef.is(&bare));
    EXPECT_FALSE(axesRef.is(nullptr));
    AxesRef<Axes> same(&bare);
    EXPECT_TRUE(axesRef == same);
    axesRef.reset();
    EXPECT_EQ(axesRef.id(), 0u);
    EXPECT_FALSE(axesRef);
}

// is() compares addresses and never reads *p: cleanup code hands it the
// pointer of an object that is already destroyed, or one that never was an
// object at all.
TEST(LiveObjects, IsNeverReadsItsArgument)
{
    Series            live_series_obj;
    SeriesRef<Series> seriesRef(&live_series_obj);
    EXPECT_FALSE(seriesRef.is(reinterpret_cast<const Series*>(std::uintptr_t{0x10})));

    Axes          live_axes_obj;
    AxesRef<Axes> axesRef(&live_axes_obj);
    EXPECT_FALSE(axesRef.is(reinterpret_cast<const AxesBase*>(std::uintptr_t{0x10})));
}

TEST(LiveObjects, IsOfAFreedObjectIsFalse)
{
    std::unique_ptr<Series> owned = std::make_unique<Series>();
    const Series*           old   = owned.get();
    SeriesRef<Series>       ref(old);
    owned.reset();
    EXPECT_FALSE(ref.is(old));   // only the address reaches is(), never *old

    auto          axesOwned = std::make_unique<Axes>();
    const Axes*   oldAxes   = axesOwned.get();
    AxesRef<Axes> axesRef(oldAxes);
    axesOwned.reset();
    EXPECT_FALSE(axesRef.is(oldAxes));
}

// LivePtr: a member that reads like a raw T* but cannot dangle (InputHandler's
// axes members, AxesView entries): it keeps the instance_id and resolves on
// every use, nullptr once the object is gone.
TEST(LiveObjects, LivePtrResolvesWhileAliveAndNullOnceGone)
{
    LivePtr<Axes> p;
    EXPECT_EQ(p.get(), nullptr);
    EXPECT_FALSE(p);
    EXPECT_EQ(p.id(), 0u);

    {
        Axes bare;
        p = &bare;
        EXPECT_TRUE(p);
        EXPECT_EQ(p.get(), &bare);
        EXPECT_EQ(p->instance_id(), bare.instance_id());
        EXPECT_TRUE(p.is(&bare));
        EXPECT_NE(p.id(), 0u);

        Axes other;
        EXPECT_FALSE(p.is(&other));
        EXPECT_FALSE(p.is(nullptr));
    }
    // The ID is kept after the object is gone; every use resolves to nullptr.
    EXPECT_FALSE(p);
    EXPECT_EQ(p.get(), nullptr);
    EXPECT_NE(p.id(), 0u);
}

TEST(LiveObjects, LivePtrTypeChecksAndConversion)
{
    Figure  fig;
    Axes&   ax  = fig.subplot(1, 1, 1);
    Axes3D& ax3 = fig.subplot3d(1, 1, 1);

    // The right dynamic type resolves; a base or const view of it resolves too.
    EXPECT_EQ(LivePtr<Axes>(&ax).get(), &ax);
    EXPECT_EQ(LivePtr<Axes3D>(&ax3).get(), &ax3);
    EXPECT_EQ(LivePtr<AxesBase>(&ax).get(), &ax);
    EXPECT_EQ(LivePtr<AxesBase>(&ax3).get(), &ax3);
    EXPECT_EQ(LivePtr<const Axes>(&ax).get(), static_cast<const Axes*>(&ax));

    // Reads like a T*: conversion, ->, * and assignment from T* / nullptr.
    LivePtr<Axes> p(&ax);
    Axes*         raw = p;
    EXPECT_EQ(raw, &ax);
    EXPECT_EQ(p->instance_id(), ax.instance_id());
    EXPECT_EQ(&*p, &ax);
    p = nullptr;
    EXPECT_FALSE(p);
    p = &ax;
    EXPECT_TRUE(p.is(&ax));
}

TEST(LiveObjects, LivePtrSeriesResolvesUntilRemoved)
{
    LivePtr<const Series> sp;
    {
        Figure      fig;
        Axes&       ax = fig.subplot(1, 1, 1);
        LineSeries& s  = ax.line(std::vector<float>{0.f}, std::vector<float>{1.f});
        sp             = &s;
        EXPECT_TRUE(sp);
        EXPECT_EQ(sp.get(), static_cast<const Series*>(&s));
        EXPECT_TRUE(sp.is(&s));
    }
    EXPECT_FALSE(sp);
    EXPECT_EQ(sp.get(), nullptr);
}

// LivePtr<T> — the UI-member form: pointer syntax, nullptr once the object dies.
TEST(LiveObjects, LivePtrResolvesUntilTheObjectDies)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);

    LivePtr<AxesBase> axes(&ax);
    EXPECT_EQ(axes.get(), static_cast<AxesBase*>(&ax));
    EXPECT_TRUE(axes.is(&ax));

    LivePtr<Series> series;
    {
        LineSeries& s = ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
        series        = &s;
        EXPECT_EQ(series.get(), static_cast<Series*>(&s));
        EXPECT_TRUE(series.is(&s));
        Series* as_raw = series;   // converts to a raw T*
        EXPECT_EQ(as_raw, static_cast<Series*>(&s));
        ASSERT_TRUE(ax.remove_series(0));   // destroys s
    }
    EXPECT_EQ(series.get(), nullptr);   // the series is destroyed
    EXPECT_NE(axes.get(), nullptr);     // the axes lives on

    {
        Axes dead;
        axes = &dead;
        EXPECT_TRUE(axes.is(&dead));
    }
    EXPECT_EQ(axes.get(), nullptr);   // destroyed with its axes
}