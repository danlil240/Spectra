#include <algorithm>
#include <atomic>
#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <thread>

#include "ui/data/axis_link.hpp"
#include "ui/data/axis_link_state.hpp"
#include "ui/input/input.hpp"

using namespace spectra;

// ─── Helper ──────────────────────────────────────────────────────────────────

// Create a figure with N subplots (1 row, N cols) and set explicit limits
static std::unique_ptr<Figure> make_figure(int n_axes)
{
    auto fig = std::make_unique<Figure>();
    for (int i = 0; i < n_axes; ++i)
    {
        auto& ax = fig->subplot(1, n_axes, i + 1);
        ax.xlim(0.0f, 10.0f);
        ax.ylim(-1.0f, 1.0f);
    }
    return fig;
}

static Axes& ax(Figure& fig, int idx)
{
    return *fig.axes_mut()[static_cast<size_t>(idx)];
}

// ─── LinkAxis enum ───────────────────────────────────────────────────────────

TEST(LinkAxisEnum, BitwiseOr)
{
    auto both = LinkAxis::X | LinkAxis::Y;
    EXPECT_EQ(static_cast<uint8_t>(both), 0x03);
    EXPECT_EQ(both, LinkAxis::Both);
}

TEST(LinkAxisEnum, BitwiseAnd)
{
    EXPECT_TRUE(has_flag(LinkAxis::Both, LinkAxis::X));
    EXPECT_TRUE(has_flag(LinkAxis::Both, LinkAxis::Y));
    EXPECT_TRUE(has_flag(LinkAxis::X, LinkAxis::X));
    EXPECT_FALSE(has_flag(LinkAxis::X, LinkAxis::Y));
    EXPECT_FALSE(has_flag(LinkAxis::Y, LinkAxis::X));
}

// ─── Construction ────────────────────────────────────────────────────────────

TEST(AxisLinkConstruction, DefaultEmpty)
{
    AxisLinkManager mgr;
    EXPECT_EQ(mgr.group_count(), 0u);
}

TEST(AxisLinkConstruction, CreateGroup)
{
    AxisLinkManager mgr;
    auto            id = mgr.create_group("X Link", LinkAxis::X);
    EXPECT_GT(id, 0u);
    EXPECT_EQ(mgr.group_count(), 1u);
    auto* g = mgr.group(id);
    ASSERT_NE(g, nullptr);
    EXPECT_EQ(g->name, "X Link");
    EXPECT_EQ(g->axis, LinkAxis::X);
    EXPECT_TRUE(g->members.empty());
}

TEST(AxisLinkConstruction, MultipleGroups)
{
    AxisLinkManager mgr;
    auto            id1 = mgr.create_group("G1", LinkAxis::X);
    auto            id2 = mgr.create_group("G2", LinkAxis::Y);
    auto            id3 = mgr.create_group("G3", LinkAxis::Both);
    EXPECT_NE(id1, id2);
    EXPECT_NE(id2, id3);
    EXPECT_EQ(mgr.group_count(), 3u);
}

// ─── Membership ──────────────────────────────────────────────────────────────

TEST(AxisLinkMembership, AddToGroup)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    auto            id = mgr.create_group("G1", LinkAxis::X);
    mgr.add_to_group(id, &ax(*fig, 0));
    mgr.add_to_group(id, &ax(*fig, 1));

    auto* g = mgr.group(id);
    ASSERT_NE(g, nullptr);
    EXPECT_EQ(g->members.size(), 2u);
}

TEST(AxisLinkMembership, NoDuplicates)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    auto            id = mgr.create_group("G1", LinkAxis::X);
    mgr.add_to_group(id, &ax(*fig, 0));
    mgr.add_to_group(id, &ax(*fig, 0));   // duplicate
    EXPECT_EQ(mgr.group(id)->members.size(), 1u);
}

TEST(AxisLinkMembership, RemoveFromGroup)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    auto            id = mgr.create_group("G1", LinkAxis::X);
    mgr.add_to_group(id, &ax(*fig, 0));
    mgr.add_to_group(id, &ax(*fig, 1));
    mgr.add_to_group(id, &ax(*fig, 2));

    mgr.remove_from_group(id, &ax(*fig, 1));
    auto* g = mgr.group(id);
    ASSERT_NE(g, nullptr);
    EXPECT_EQ(g->members.size(), 2u);
    EXPECT_FALSE(g->contains(&ax(*fig, 1)));
}

TEST(AxisLinkMembership, RemoveFromAll)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    auto            id1 = mgr.create_group("G1", LinkAxis::X);
    auto            id2 = mgr.create_group("G2", LinkAxis::Y);
    mgr.add_to_group(id1, &ax(*fig, 0));
    mgr.add_to_group(id1, &ax(*fig, 1));
    mgr.add_to_group(id2, &ax(*fig, 0));
    mgr.add_to_group(id2, &ax(*fig, 2));

    mgr.remove_from_all(&ax(*fig, 0));
    EXPECT_FALSE(mgr.is_linked(&ax(*fig, 0)));
    EXPECT_EQ(mgr.group(id1)->members.size(), 1u);
    EXPECT_EQ(mgr.group(id2)->members.size(), 1u);
}

TEST(AxisLinkMembership, RemoveGroupCleansUp)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    auto            id = mgr.create_group("G1", LinkAxis::X);
    mgr.add_to_group(id, &ax(*fig, 0));
    mgr.add_to_group(id, &ax(*fig, 1));

    mgr.remove_group(id);
    EXPECT_EQ(mgr.group_count(), 0u);
    EXPECT_FALSE(mgr.is_linked(&ax(*fig, 0)));
}

TEST(AxisLinkMembership, EmptyGroupAutoRemoved)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    auto            id = mgr.create_group("G1", LinkAxis::X);
    mgr.add_to_group(id, &ax(*fig, 0));

    mgr.remove_from_group(id, &ax(*fig, 0));
    EXPECT_EQ(mgr.group_count(), 0u);   // Empty group auto-removed
}

TEST(AxisLinkMembership, AddNullIgnored)
{
    AxisLinkManager mgr;
    auto            id = mgr.create_group("G1", LinkAxis::X);
    mgr.add_to_group(id, nullptr);
    EXPECT_EQ(mgr.group(id)->members.size(), 0u);
}

TEST(AxisLinkMembership, AddToNonexistentGroup)
{
    auto            fig = make_figure(1);
    AxisLinkManager mgr;
    mgr.add_to_group(999, &ax(*fig, 0));   // No crash
    EXPECT_FALSE(mgr.is_linked(&ax(*fig, 0)));
}

// ─── Convenience link() ──────────────────────────────────────────────────────

TEST(AxisLinkConvenience, LinkTwoAxes)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    auto            id = mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    EXPECT_GT(id, 0u);
    EXPECT_EQ(mgr.group_count(), 1u);
    EXPECT_TRUE(mgr.is_linked(&ax(*fig, 0)));
    EXPECT_TRUE(mgr.is_linked(&ax(*fig, 1)));
}

TEST(AxisLinkConvenience, LinkAlreadyLinked)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    auto            id1 = mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    auto            id2 = mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    EXPECT_EQ(id1, id2);   // Same group reused
    EXPECT_EQ(mgr.group_count(), 1u);
}

TEST(AxisLinkConvenience, LinkThirdToExistingGroup)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    auto            id1 = mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    auto            id2 = mgr.link(&ax(*fig, 0), &ax(*fig, 2), LinkAxis::X);
    EXPECT_EQ(id1, id2);   // ax0 already in group, ax2 joins
    EXPECT_EQ(mgr.group_count(), 1u);
    EXPECT_EQ(mgr.group(id1)->members.size(), 3u);
}

TEST(AxisLinkConvenience, LinkSameAxesReturnsZero)
{
    auto            fig = make_figure(1);
    AxisLinkManager mgr;
    auto            id = mgr.link(&ax(*fig, 0), &ax(*fig, 0), LinkAxis::X);
    EXPECT_EQ(id, 0u);
}

TEST(AxisLinkConvenience, LinkNullReturnsZero)
{
    auto            fig = make_figure(1);
    AxisLinkManager mgr;
    EXPECT_EQ(mgr.link(nullptr, &ax(*fig, 0), LinkAxis::X), 0u);
    EXPECT_EQ(mgr.link(&ax(*fig, 0), nullptr, LinkAxis::X), 0u);
}

TEST(AxisLinkConvenience, UnlinkRemovesFromAll)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    mgr.link(&ax(*fig, 0), &ax(*fig, 2), LinkAxis::Y);

    mgr.unlink(&ax(*fig, 0));
    EXPECT_FALSE(mgr.is_linked(&ax(*fig, 0)));
}

// ─── Queries ─────────────────────────────────────────────────────────────────

TEST(AxisLinkQueries, GroupsFor)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    auto            id1 = mgr.create_group("G1", LinkAxis::X);
    auto            id2 = mgr.create_group("G2", LinkAxis::Y);
    mgr.add_to_group(id1, &ax(*fig, 0));
    mgr.add_to_group(id2, &ax(*fig, 0));
    mgr.add_to_group(id1, &ax(*fig, 1));

    auto groups = mgr.groups_for(&ax(*fig, 0));
    EXPECT_EQ(groups.size(), 2u);
}

TEST(AxisLinkQueries, LinkedPeers)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    mgr.link(&ax(*fig, 0), &ax(*fig, 2), LinkAxis::Y);

    auto peers = mgr.linked_peers(&ax(*fig, 0));
    EXPECT_EQ(peers.size(), 2u);
}

TEST(AxisLinkQueries, LinkedPeersNoDuplicates)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    auto            id1 = mgr.create_group("G1", LinkAxis::X);
    auto            id2 = mgr.create_group("G2", LinkAxis::Y);
    // ax0 and ax1 in both groups
    mgr.add_to_group(id1, &ax(*fig, 0));
    mgr.add_to_group(id1, &ax(*fig, 1));
    mgr.add_to_group(id2, &ax(*fig, 0));
    mgr.add_to_group(id2, &ax(*fig, 1));

    auto peers = mgr.linked_peers(&ax(*fig, 0));
    EXPECT_EQ(peers.size(), 1u);   // ax1 appears once despite being in 2 groups
}

TEST(AxisLinkQueries, IsLinkedFalseForUnlinked)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    EXPECT_FALSE(mgr.is_linked(&ax(*fig, 0)));
}

TEST(AxisLinkQueries, IsLinkedFalseForSoleGroupMember)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    auto            id = mgr.create_group("G1", LinkAxis::X);
    mgr.add_to_group(id, &ax(*fig, 0));
    // Only 1 member — not meaningfully "linked"
    EXPECT_FALSE(mgr.is_linked(&ax(*fig, 0)));
}

TEST(AxisLinkQueries, GroupReturnsNullForInvalidId)
{
    AxisLinkManager mgr;
    EXPECT_EQ(mgr.group(999), nullptr);
}

// ─── Propagation: X-axis ────────────────────────────────────────────────────

TEST(AxisLinkPropagateX, PropagateFromSetsXLimits)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    mgr.link(&ax(*fig, 0), &ax(*fig, 2), LinkAxis::X);

    auto old_xlim = ax(*fig, 0).x_limits();
    auto old_ylim = ax(*fig, 0).y_limits();
    ax(*fig, 0).xlim(2.0f, 8.0f);
    mgr.propagate_from(&ax(*fig, 0), old_xlim, old_ylim);

    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, 2.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().max, 8.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 2).x_limits().min, 2.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 2).x_limits().max, 8.0f);
}

TEST(AxisLinkPropagateX, PropagateFromDoesNotChangeY)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);

    ax(*fig, 1).ylim(-5.0f, 5.0f);
    auto old_xlim = ax(*fig, 0).x_limits();
    auto old_ylim = ax(*fig, 0).y_limits();
    ax(*fig, 0).xlim(1.0f, 9.0f);
    mgr.propagate_from(&ax(*fig, 0), old_xlim, old_ylim);

    // Y should be unchanged
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().min, -5.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().max, 5.0f);
}

TEST(AxisLinkPropagateX, PropagateZoom)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);

    // Zoom ax0 around center (5.0) with factor 0.5 (zoom in)
    float cx = 5.0f, cy = 0.0f, factor = 0.5f;
    auto  xlim     = ax(*fig, 0).x_limits();
    float new_xmin = cx + (xlim.min - cx) * factor;
    float new_xmax = cx + (xlim.max - cx) * factor;
    ax(*fig, 0).xlim(new_xmin, new_xmax);

    mgr.propagate_zoom(&ax(*fig, 0), cx, cy, factor);

    // ax1 should have same zoom applied
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, new_xmin);
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().max, new_xmax);
}

TEST(AxisLinkPropagateX, PropagatePan)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);

    float dx = 3.0f, dy = 0.5f;
    auto  xlim0 = ax(*fig, 1).x_limits();
    mgr.propagate_pan(&ax(*fig, 0), dx, dy);

    // X should shift by dx
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, xlim0.min + dx);
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().max, xlim0.max + dx);
    // Y should NOT shift (X-only link)
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().min, -1.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().max, 1.0f);
}

TEST(AxisLinkPropagateX, PropagateLimits)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);

    AxisLimits new_x{-5.0f, 15.0f};
    AxisLimits new_y{-2.0f, 2.0f};
    mgr.propagate_limits(&ax(*fig, 0), new_x, new_y);

    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, -5.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().max, 15.0f);
    // Y unchanged for X-only link
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().min, -1.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().max, 1.0f);
}

// ─── Propagation: Y-axis ────────────────────────────────────────────────────

TEST(AxisLinkPropagateY, PropagateFromSetsYLimits)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::Y);

    auto old_xlim = ax(*fig, 0).x_limits();
    auto old_ylim = ax(*fig, 0).y_limits();
    ax(*fig, 0).ylim(-3.0f, 3.0f);
    mgr.propagate_from(&ax(*fig, 0), old_xlim, old_ylim);

    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().min, -3.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().max, 3.0f);
    // X unchanged
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, 0.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().max, 10.0f);
}

TEST(AxisLinkPropagateY, PropagatePanYOnly)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::Y);

    float dx = 3.0f, dy = 0.5f;
    auto  ylim0 = ax(*fig, 1).y_limits();
    mgr.propagate_pan(&ax(*fig, 0), dx, dy);

    // Y should shift by dy
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().min, ylim0.min + dy);
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().max, ylim0.max + dy);
    // X should NOT shift
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, 0.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().max, 10.0f);
}

// ─── Propagation: Both axes ─────────────────────────────────────────────────

TEST(AxisLinkPropagateBoth, PropagateFromSetsBoth)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::Both);

    auto old_xlim = ax(*fig, 0).x_limits();
    auto old_ylim = ax(*fig, 0).y_limits();
    ax(*fig, 0).xlim(1.0f, 5.0f);
    ax(*fig, 0).ylim(-0.5f, 0.5f);
    mgr.propagate_from(&ax(*fig, 0), old_xlim, old_ylim);

    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, 1.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().max, 5.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().min, -0.5f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().max, 0.5f);
}

TEST(AxisLinkPropagateBoth, PropagatePanBoth)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::Both);

    float dx = 2.0f, dy = 0.3f;
    mgr.propagate_pan(&ax(*fig, 0), dx, dy);

    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, 0.0f + dx);
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().max, 10.0f + dx);
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().min, -1.0f + dy);
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().max, 1.0f + dy);
}

// ─── Propagation: edge cases ─────────────────────────────────────────────────

TEST(AxisLinkPropagateEdge, PropagateNullSource)
{
    AxisLinkManager mgr;
    // Should not crash
    mgr.propagate_from(nullptr, {0, 10}, {-1, 1});
    mgr.propagate_zoom(nullptr, 5.0f, 0.0f, 0.5f);
    mgr.propagate_pan(nullptr, 1.0f, 1.0f);
    mgr.propagate_limits(nullptr, {0, 10}, {-1, 1});
}

TEST(AxisLinkPropagateEdge, PropagateUnlinkedAxes)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    // ax0 is not linked to anything
    auto old_xlim = ax(*fig, 0).x_limits();
    auto old_ylim = ax(*fig, 0).y_limits();
    ax(*fig, 0).xlim(1.0f, 5.0f);
    mgr.propagate_from(&ax(*fig, 0), old_xlim, old_ylim);
    // ax1 should be unchanged
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, 0.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().max, 10.0f);
}

TEST(AxisLinkPropagateEdge, SourceNotModifiedByPropagate)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);

    ax(*fig, 0).xlim(2.0f, 8.0f);
    mgr.propagate_limits(&ax(*fig, 0), {2.0f, 8.0f}, {-1.0f, 1.0f});

    // Source should be unchanged
    EXPECT_FLOAT_EQ(ax(*fig, 0).x_limits().min, 2.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 0).x_limits().max, 8.0f);
}

TEST(AxisLinkPropagateEdge, ReentrantGuard)
{
    // Propagation should not recurse
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    mgr.link(&ax(*fig, 1), &ax(*fig, 2), LinkAxis::X);

    ax(*fig, 0).xlim(2.0f, 8.0f);
    mgr.propagate_limits(&ax(*fig, 0), {2.0f, 8.0f}, {-1.0f, 1.0f});

    // All three should have the same X limits (they're in the same group
    // since link() merges into existing groups)
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, 2.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 2).x_limits().min, 2.0f);
}

// ─── Multiple groups ─────────────────────────────────────────────────────────

TEST(AxisLinkMultiGroup, SeparateXAndYGroups)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    mgr.link(&ax(*fig, 0), &ax(*fig, 2), LinkAxis::Y);

    // Change both X and Y on ax0
    ax(*fig, 0).xlim(1.0f, 5.0f);
    ax(*fig, 0).ylim(-2.0f, 2.0f);
    mgr.propagate_limits(&ax(*fig, 0), {1.0f, 5.0f}, {-2.0f, 2.0f});

    // ax1: X linked, Y not
    EXPECT_FLOAT_EQ(ax(*fig, 1).x_limits().min, 1.0f);
    EXPECT_FLOAT_EQ(ax(*fig, 1).y_limits().min, -1.0f);   // unchanged

    // ax2: Y linked, X not
    EXPECT_FLOAT_EQ(ax(*fig, 2).x_limits().min, 0.0f);   // unchanged
    EXPECT_FLOAT_EQ(ax(*fig, 2).y_limits().min, -2.0f);
}

TEST(AxisLinkMultiGroup, AxesInMultipleGroups)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    auto            id1 = mgr.create_group("X-link", LinkAxis::X);
    auto            id2 = mgr.create_group("Y-link", LinkAxis::Y);
    mgr.add_to_group(id1, &ax(*fig, 0));
    mgr.add_to_group(id1, &ax(*fig, 1));
    mgr.add_to_group(id2, &ax(*fig, 0));
    mgr.add_to_group(id2, &ax(*fig, 2));

    auto groups = mgr.groups_for(&ax(*fig, 0));
    EXPECT_EQ(groups.size(), 2u);

    auto peers = mgr.linked_peers(&ax(*fig, 0));
    EXPECT_EQ(peers.size(), 2u);   // ax1 and ax2
}

// ─── Callback ────────────────────────────────────────────────────────────────

TEST(AxisLinkCallback, OnChangeCalledOnLink)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    int             count = 0;
    mgr.set_on_change([&]() { count++; });

    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    EXPECT_GT(count, 0);
}

TEST(AxisLinkCallback, OnChangeCalledOnUnlink)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);

    int count = 0;
    mgr.set_on_change([&]() { count++; });
    mgr.unlink(&ax(*fig, 0));
    EXPECT_GT(count, 0);
}

TEST(AxisLinkCallback, OnChangeCalledOnRemoveGroup)
{
    AxisLinkManager mgr;
    auto            id    = mgr.create_group("G1", LinkAxis::X);
    int             count = 0;
    mgr.set_on_change([&]() { count++; });
    mgr.remove_group(id);
    EXPECT_GT(count, 0);
}

// ─── Serialization ───────────────────────────────────────────────────────────

TEST(AxisLinkSerialization, EmptySerialize)
{
    AxisLinkManager mgr;
    auto            json = mgr.serialize([](const Axes*) { return -1; });
    EXPECT_EQ(json, "{}");
}

TEST(AxisLinkSerialization, RoundTrip)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    mgr.link(&ax(*fig, 0), &ax(*fig, 2), LinkAxis::Y);

    // Serialize
    auto json = mgr.serialize(
        [&](const Axes* a) -> int
        {
            for (size_t i = 0; i < fig->axes().size(); ++i)
            {
                if (fig->axes()[i].get() == a)
                    return static_cast<int>(i);
            }
            return -1;
        });

    EXPECT_FALSE(json.empty());
    EXPECT_NE(json, "{}");

    // Deserialize into a new manager
    AxisLinkManager mgr2;
    mgr2.deserialize(json,
                     [&](int idx) -> Axes*
                     {
                         if (idx < 0 || idx >= static_cast<int>(fig->axes().size()))
                             return nullptr;
                         return fig->axes_mut()[static_cast<size_t>(idx)].get();
                     });

    EXPECT_EQ(mgr2.group_count(), 2u);
    EXPECT_TRUE(mgr2.is_linked(&ax(*fig, 0)));
    EXPECT_TRUE(mgr2.is_linked(&ax(*fig, 1)));
    EXPECT_TRUE(mgr2.is_linked(&ax(*fig, 2)));
}

TEST(AxisLinkSerialization, DeserializeEmpty)
{
    AxisLinkManager mgr;
    mgr.deserialize("", [](int) -> Axes* { return nullptr; });
    EXPECT_EQ(mgr.group_count(), 0u);

    mgr.deserialize("{}", [](int) -> Axes* { return nullptr; });
    EXPECT_EQ(mgr.group_count(), 0u);
}

// A state written by 0.8 has no axes counts: it loads when every figure is
// there, and links nothing when one is missing (positions would be off).
TEST(AxisLinkSerialization, StateWithoutAxesCounts)
{
    auto              a     = make_figure(2);
    auto              b     = make_figure(2);
    const std::string state = R"({"groups":[{"id":1,"name":"X Link","axis":1,"members":[2,3]}]})";

    AxisLinkManager mgr;
    restore_axis_links(mgr, state, {a.get(), b.get()}, false);
    EXPECT_FALSE(mgr.is_linked(&ax(*a, 0)));
    EXPECT_TRUE(mgr.is_linked(&ax(*b, 0)));

    AxisLinkManager partial;
    restore_axis_links(partial, state, {nullptr, b.get()}, false);
    EXPECT_EQ(partial.group_count(), 0u);
}

// 2D and 3D links of a mixed figure keep their axes and dimensions.
TEST(AxisLinkSerialization, MixedFigureRoundTrip)
{
    Figure fig;
    Axes&  a = fig.subplot(2, 2, 1);
    Axes&  b = fig.subplot(2, 2, 2);
    auto&  c = fig.subplot3d(2, 2, 3);
    auto&  d = fig.subplot3d(2, 2, 4);

    AxisLinkManager mgr;
    mgr.link(&a, &b, LinkAxis::Y);
    mgr.link_3d(&c, &d, LinkAxis::Z);
    const std::string state = capture_axis_links(mgr, {&fig});

    AxisLinkManager back;
    restore_axis_links(back, state, {&fig}, false);
    EXPECT_TRUE(axes_all_linked(back, {&a, &b}, LinkAxis::Y));
    EXPECT_FALSE(axes_all_linked(back, {&a, &b}, LinkAxis::X));
    EXPECT_TRUE(axes3d_all_linked(back, {&c, &d}, LinkAxis::Z));
    EXPECT_FALSE(axes3d_all_linked(back, {&c, &d}, LinkAxis::X));
    EXPECT_EQ(axis_links_fingerprint(back, {{1, &fig}}), axis_links_fingerprint(mgr, {{1, &fig}}));

    back.remove_from_all_3d(&c);
    EXPECT_NE(axis_links_fingerprint(back, {{1, &fig}}), axis_links_fingerprint(mgr, {{1, &fig}}));
}

TEST(AxisLinkActions, Unlink3DOneDimensionKeepsTheOthers)
{
    Figure          fig;
    auto&           a = fig.subplot3d(1, 2, 1);
    auto&           b = fig.subplot3d(1, 2, 2);
    AxisLinkManager mgr;
    link_axes3d_synced(mgr, {&a, &b}, LinkAxis::All);
    EXPECT_EQ(unlink_axes3d(mgr, {&a, &b}, LinkAxis::Z), 2u);
    EXPECT_FALSE(axes3d_all_linked(mgr, {&a, &b}, LinkAxis::Z));
    EXPECT_TRUE(axes3d_all_linked(mgr, {&a, &b}, LinkAxis::X));
    EXPECT_TRUE(axes3d_all_linked(mgr, {&a, &b}, LinkAxis::Y));
}

TEST(AxisLinkSerialization, DeserializePreservesAxisType)
{
    auto            fig = make_figure(2);
    AxisLinkManager mgr;
    auto            id = mgr.create_group("XY Link", LinkAxis::Both);
    mgr.add_to_group(id, &ax(*fig, 0));
    mgr.add_to_group(id, &ax(*fig, 1));

    auto json = mgr.serialize(
        [&](const Axes* a) -> int
        {
            for (size_t i = 0; i < fig->axes().size(); ++i)
            {
                if (fig->axes()[i].get() == a)
                    return static_cast<int>(i);
            }
            return -1;
        });

    AxisLinkManager mgr2;
    mgr2.deserialize(json,
                     [&](int idx) -> Axes*
                     {
                         if (idx < 0 || idx >= static_cast<int>(fig->axes().size()))
                             return nullptr;
                         return fig->axes_mut()[static_cast<size_t>(idx)].get();
                     });

    EXPECT_EQ(mgr2.group_count(), 1u);
    auto groups = mgr2.groups_for(&ax(*fig, 0));
    ASSERT_EQ(groups.size(), 1u);
    auto* g = mgr2.group(groups[0]);
    ASSERT_NE(g, nullptr);
    EXPECT_EQ(g->axis, LinkAxis::Both);
}

// ─── Thread safety ───────────────────────────────────────────────────────────

TEST(AxisLinkThreadSafety, ConcurrentLinkUnlink)
{
    auto            fig = make_figure(4);
    AxisLinkManager mgr;

    std::atomic<bool> done{false};
    std::thread       t1(
        [&]()
        {
            for (int i = 0; i < 100; ++i)
            {
                mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
                mgr.unlink(&ax(*fig, 0));
            }
            done = true;
        });

    std::thread t2(
        [&]()
        {
            for (int i = 0; i < 100; ++i)
            {
                mgr.link(&ax(*fig, 2), &ax(*fig, 3), LinkAxis::Y);
                mgr.unlink(&ax(*fig, 2));
            }
        });

    t1.join();
    t2.join();
    // No crash, no deadlock
    EXPECT_TRUE(done.load());
}

TEST(AxisLinkThreadSafety, ConcurrentPropagateAndQuery)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    mgr.link(&ax(*fig, 0), &ax(*fig, 1), LinkAxis::X);
    mgr.link(&ax(*fig, 0), &ax(*fig, 2), LinkAxis::X);

    std::atomic<bool> done{false};
    std::thread       t1(
        [&]()
        {
            for (int i = 0; i < 100; ++i)
            {
                mgr.propagate_limits(&ax(*fig, 0),
                                           {static_cast<float>(i), static_cast<float>(i + 10)},
                                           {-1.0f, 1.0f});
            }
            done = true;
        });

    std::thread t2(
        [&]()
        {
            for (int i = 0; i < 100; ++i)
            {
                mgr.is_linked(&ax(*fig, 1));
                mgr.linked_peers(&ax(*fig, 0));
                mgr.groups_for(&ax(*fig, 0));
            }
        });

    t1.join();
    t2.join();
    EXPECT_TRUE(done.load());
}

// ─── LinkGroup struct ────────────────────────────────────────────────────────

TEST(LinkGroupStruct, ContainsAndRemove)
{
    auto      fig = make_figure(3);
    LinkGroup group;
    group.members.push_back(&ax(*fig, 0));
    group.members.push_back(&ax(*fig, 1));

    EXPECT_TRUE(group.contains(&ax(*fig, 0)));
    EXPECT_TRUE(group.contains(&ax(*fig, 1)));
    EXPECT_FALSE(group.contains(&ax(*fig, 2)));

    group.remove(&ax(*fig, 0));
    EXPECT_FALSE(group.contains(&ax(*fig, 0)));
    EXPECT_EQ(group.members.size(), 1u);
}

// ─── Integration with InputHandler ──────────────────────────────────────────

TEST(AxisLinkInput, SetterGetter)
{
    InputHandler handler;
    EXPECT_EQ(handler.axis_link_manager(), nullptr);

    AxisLinkManager mgr;
    handler.set_axis_link_manager(&mgr);
    EXPECT_EQ(handler.axis_link_manager(), &mgr);
}

// ─── Whole-set link actions (Axes menu / axes.link_* commands) ──────────────

TEST(AxisLinkActions, LinkSyncsRangesToAnchor)
{
    auto            fig = make_figure(3);
    AxisLinkManager mgr;
    ax(*fig, 0).xlim(0.0, 10.0);
    ax(*fig, 1).xlim(2.0, 4.0);
    ax(*fig, 2).xlim(-5.0, 5.0);
    ax(*fig, 0).ylim(0.0, 1.0);
    ax(*fig, 1).ylim(10.0, 20.0);

    std::vector<Axes*> all = {&ax(*fig, 0), &ax(*fig, 1), &ax(*fig, 2)};
    EXPECT_FALSE(axes_all_linked(mgr, all, LinkAxis::X));
    EXPECT_EQ(link_axes_synced(mgr, all, LinkAxis::X, &ax(*fig, 1)), 3u);
    EXPECT_TRUE(axes_all_linked(mgr, all, LinkAxis::X));
    EXPECT_FALSE(axes_all_linked(mgr, all, LinkAxis::Y));

    // The others take the anchor's X range; Y is untouched.
    EXPECT_DOUBLE_EQ(ax(*fig, 0).x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(ax(*fig, 2).x_limits().max, 4.0);
    EXPECT_DOUBLE_EQ(ax(*fig, 0).y_limits().max, 1.0);

    // Linking again adds no second group.
    link_axes_synced(mgr, all, LinkAxis::X);
    EXPECT_EQ(mgr.group_count(), 1u);
}

TEST(AxisLinkActions, FewerThanTwoAxesLinksNothing)
{
    auto            fig = make_figure(1);
    AxisLinkManager mgr;
    EXPECT_EQ(link_axes_synced(mgr, {&ax(*fig, 0)}, LinkAxis::X), 0u);
    EXPECT_EQ(mgr.group_count(), 0u);
    EXPECT_FALSE(axes_all_linked(mgr, {&ax(*fig, 0)}, LinkAxis::X));
}

TEST(AxisLinkActions, UnlinkOneDimensionKeepsTheOther)
{
    auto               fig = make_figure(2);
    AxisLinkManager    mgr;
    std::vector<Axes*> all = {&ax(*fig, 0), &ax(*fig, 1)};
    link_axes_synced(mgr, all, LinkAxis::Both);
    EXPECT_TRUE(axes_all_linked(mgr, all, LinkAxis::X));
    EXPECT_TRUE(axes_all_linked(mgr, all, LinkAxis::Y));
    EXPECT_TRUE(axes_all_linked(mgr, all, LinkAxis::Both));

    EXPECT_EQ(unlink_axes(mgr, all, LinkAxis::X), 2u);
    EXPECT_FALSE(axes_all_linked(mgr, all, LinkAxis::X));
    EXPECT_TRUE(axes_all_linked(mgr, all, LinkAxis::Y));

    unlink_axes(mgr, all, LinkAxis::Y);
    EXPECT_EQ(mgr.group_count(), 0u);
}

// Taking one subplot out leaves the others linked, whichever way the figure shares X.
TEST(AxisLinkActions, UnshareOneSubplotKeepsTheOthers)
{
    for (const bool by_mode : {false, true})
    {
        SCOPED_TRACE(by_mode ? "share_x()" : "sharex()");
        auto fig = make_figure(4);
        ax(*fig, 0).twinx();
        ax(*fig, 2).twinx();
        if (by_mode)
            fig->share_x(ShareAxes::All);
        else
            for (int i = 1; i < 4; ++i)
                ax(*fig, i).sharex(ax(*fig, 0));
        if (!by_mode)
            for (int i : {0, 2})
                ax(*fig, i).twin()->sharex(ax(*fig, i));
        ax(*fig, 0).xlim(0.0, 10.0);
        EXPECT_TRUE(shares_axis(ax(*fig, 0), LinkAxis::X));
        EXPECT_FALSE(shares_axis(ax(*fig, 0), LinkAxis::Y));

        unshare_subplot(*fig, ax(*fig, 0));
        EXPECT_FALSE(shares_axis(ax(*fig, 0), LinkAxis::Both)) << "its twin does not count";
        EXPECT_EQ(fig->share_x(), ShareAxes::None);
        ax(*fig, 0).xlim(4.0, 5.0);
        EXPECT_EQ(ax(*fig, 0).twin()->x_limits().max, 5.0);
        ax(*fig, 1).xlim(6.0, 7.0);
        EXPECT_EQ(ax(*fig, 0).x_limits().max, 5.0);
        EXPECT_EQ(ax(*fig, 2).x_limits().max, 7.0);
        EXPECT_EQ(ax(*fig, 2).twin()->x_limits().max, 7.0);
        EXPECT_EQ(ax(*fig, 3).x_limits().max, 7.0);

        EXPECT_EQ(unshare_subplots(*fig, LinkAxis::Both), 3u);
        EXPECT_EQ(unshare_subplots(*fig, LinkAxis::Both), 0u);
    }
}

TEST(AxisLinkActions, LinkAcrossFigures)
{
    auto            fig_a = make_figure(1);
    auto            fig_b = make_figure(1);
    AxisLinkManager mgr;
    ax(*fig_a, 0).xlim(0.0, 100.0);
    ax(*fig_b, 0).xlim(5.0, 6.0);
    std::vector<Axes*> all = {&ax(*fig_a, 0), &ax(*fig_b, 0)};
    EXPECT_EQ(link_axes_synced(mgr, all, LinkAxis::X), 2u);
    EXPECT_DOUBLE_EQ(ax(*fig_b, 0).x_limits().max, 100.0);

    // A pan of one moves the other.
    ax(*fig_a, 0).xlim(10.0, 110.0);
    mgr.propagate_limits(&ax(*fig_a, 0), ax(*fig_a, 0).x_limits(), ax(*fig_a, 0).y_limits());
    EXPECT_DOUBLE_EQ(ax(*fig_b, 0).x_limits().min, 10.0);
}

// ─── Destroyed members (groups hold weak refs, never raw pointers) ───────────

TEST(AxisLinkDestroyed, PropagatesAfterMemberDestroyedWithoutRemoveFromAll)
{
    auto a0 = std::make_unique<Axes>();
    auto a1 = std::make_unique<Axes>();
    auto a2 = std::make_unique<Axes>();
    a0->xlim(0.0, 10.0);
    a0->ylim(-1.0, 1.0);
    AxisLinkManager mgr;
    mgr.link(a0.get(), a1.get(), LinkAxis::X);
    mgr.link(a0.get(), a2.get(), LinkAxis::Both);

    // Destroy a1 WITHOUT remove_from_all(): the group must never write to it.
    a1.reset();

    mgr.propagate_limits(a0.get(), {-3.0, 7.0}, {-4.0, 4.0});
    EXPECT_DOUBLE_EQ(a2->x_limits().min, -3.0);
    EXPECT_DOUBLE_EQ(a2->x_limits().max, 7.0);
    EXPECT_DOUBLE_EQ(a2->y_limits().min, -4.0);
    EXPECT_DOUBLE_EQ(a2->y_limits().max, 4.0);

    mgr.propagate_pan(a0.get(), 2.0, 0.0);
    EXPECT_DOUBLE_EQ(a2->x_limits().min, -1.0);
    EXPECT_DOUBLE_EQ(a2->x_limits().max, 9.0);

    // Zoom about (5, 0) with factor 0.5: X [-1, 9] -> [2, 7], Y [-4, 4] -> [-2, 2].
    mgr.propagate_zoom(a0.get(), 5.0, 0.0, 0.5);
    EXPECT_DOUBLE_EQ(a2->x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(a2->x_limits().max, 7.0);
    EXPECT_DOUBLE_EQ(a2->y_limits().min, -2.0);
    EXPECT_DOUBLE_EQ(a2->y_limits().max, 2.0);

    // Queries on the live axes still work.
    EXPECT_TRUE(mgr.is_linked(a0.get()));
    EXPECT_TRUE(mgr.is_linked(a2.get()));
    EXPECT_EQ(mgr.groups_for(a0.get()).size(), 2u);
    auto peers = mgr.linked_peers(a0.get());
    EXPECT_EQ(peers.size(), 1u);
    EXPECT_EQ(peers[0], a2.get());
}

TEST(AxisLinkDestroyed, SingleLiveMemberAfterDestroyBehavesLikeRemoveFromAll)
{
    auto            a0 = std::make_unique<Axes>();
    auto            a1 = std::make_unique<Axes>();
    AxisLinkManager mgr;
    auto            id = mgr.link(a0.get(), a1.get(), LinkAxis::X);

    a1.reset();
    mgr.propagate_limits(a0.get(), {0.0, 5.0}, {-1.0, 1.0});   // must not crash

    // Same as remove_from_all(): one live member left, group kept, nothing linked.
    EXPECT_FALSE(mgr.is_linked(a0.get()));
    EXPECT_EQ(mgr.group_count(), 1u);
    const LinkGroup* g = mgr.group(id);
    ASSERT_NE(g, nullptr);
    EXPECT_EQ(g->members.size(), 1u);   // the dead ref was pruned
}

TEST(AxisLinkDestroyed, PropagateFrom3dAfterMemberDestroyed)
{
    auto a = std::make_unique<Axes3D>();
    auto b = std::make_unique<Axes3D>();
    auto c = std::make_unique<Axes3D>();
    a->xlim(0.0, 10.0);
    a->ylim(0.0, 10.0);
    a->zlim(0.0, 10.0);
    AxisLinkManager mgr;
    mgr.link_3d(a.get(), b.get(), LinkAxis::All);
    mgr.link_3d(a.get(), c.get(), LinkAxis::All);   // joins the same group

    // Destroy b WITHOUT remove_from_all_3d().
    b.reset();

    a->xlim(-1.0, 5.0);
    a->ylim(2.0, 8.0);
    a->zlim(-2.0, 2.0);
    mgr.propagate_from_3d(a.get());

    EXPECT_DOUBLE_EQ(c->x_limits().min, -1.0);
    EXPECT_DOUBLE_EQ(c->x_limits().max, 5.0);
    EXPECT_DOUBLE_EQ(c->y_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(c->y_limits().max, 8.0);
    EXPECT_DOUBLE_EQ(c->z_limits().min, -2.0);
    EXPECT_DOUBLE_EQ(c->z_limits().max, 2.0);
}

TEST(AxisLinkDestroyed, StoredCursorWithDestroyedSourceReportsNoCursor)
{
    auto            a0 = std::make_unique<Axes>();
    auto            a1 = std::make_unique<Axes>();
    AxisLinkManager mgr;
    mgr.link(a0.get(), a1.get(), LinkAxis::X);

    SharedCursor sc;
    sc.valid       = true;
    sc.data_x      = 5.0f;
    sc.source_axes = a0.get();
    mgr.update_shared_cursor(sc);
    EXPECT_TRUE(mgr.shared_cursor_for(a1.get()).valid);

    // Destroy the source WITHOUT clear_shared_cursor(): no cursor is reported
    // (the default-constructed "no cursor" the API returns today).
    a0.reset();
    auto result = mgr.shared_cursor_for(a1.get());
    EXPECT_FALSE(result.valid);
}
