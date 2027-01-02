#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/fwd.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/live_objects.hpp"
#include "ui/commands/undo_manager.hpp"

namespace spectra
{

// Which axis dimensions are linked within a group
enum class LinkAxis : uint8_t
{
    X    = 0x01,
    Y    = 0x02,
    Both = 0x03,   // X | Y (2D)
    Z    = 0x04,
    All  = 0x07,   // X | Y | Z (3D)
};

inline LinkAxis operator|(LinkAxis a, LinkAxis b)
{
    return static_cast<LinkAxis>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}
inline LinkAxis operator&(LinkAxis a, LinkAxis b)
{
    return static_cast<LinkAxis>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
}
inline bool has_flag(LinkAxis val, LinkAxis flag)
{
    return (static_cast<uint8_t>(val) & static_cast<uint8_t>(flag)) != 0;
}

// A unique identifier for a link group
using LinkGroupId = uint32_t;

// A group of axes that are linked together
struct LinkGroup
{
    LinkGroupId                id   = 0;
    LinkAxis                   axis = LinkAxis::X;
    std::string                name;                   // User-visible label (e.g. "Group 1")
    Color                      color = colors::blue;   // Visual indicator color
    std::vector<AxesRef<Axes>> members;

    bool contains(const Axes* ax) const;
    void remove(const Axes* ax);
};

// A group of 3D axes that are linked together (xlim/ylim/zlim)
struct Link3DGroup
{
    LinkGroupId id   = 0;
    LinkAxis    axis = LinkAxis::All;   // X=xlim only, Y=ylim only, Z=zlim only, All=all three
    std::string name;
    Color       color = colors::blue;
    std::vector<AxesRef<Axes3D>> members;

    bool contains(const Axes3D* ax) const
    {
        return std::any_of(members.begin(),
                           members.end(),
                           [ax](const AxesRef<Axes3D>& r) { return r.is(ax); });
    }
    void remove(const Axes3D* ax)
    {
        members.erase(std::remove_if(members.begin(),
                                     members.end(),
                                     [ax](const AxesRef<Axes3D>& r) { return r.is(ax); }),
                      members.end());
    }
};

// Shared cursor state — represents a cursor position broadcast across linked axes.
// Stored in data coordinates of the source axes.
struct SharedCursor
{
    bool        valid       = false;
    float       data_x      = 0.0f;
    float       data_y      = 0.0f;
    double      screen_x    = 0.0;
    double      screen_y    = 0.0;
    const Axes* source_axes = nullptr;   // Which axes generated this cursor
};

// Callback fired when linked axes limits change (for UI redraw notification)
using LinkChangeCallback = std::function<void()>;

// Manages axis linking across subplots and figures.
// Thread-safe: all public methods lock an internal mutex.
//
// Usage:
//   auto group_id = mgr.create_group("Shared X", LinkAxis::X);
//   mgr.add_to_group(group_id, &axes1);
//   mgr.add_to_group(group_id, &axes2);
//   // Now when axes1 X-limits change, axes2 X-limits follow.
//
// Propagation:
//   Call propagate_from(source_axes, old_xlim, old_ylim) after mutating
//   the source's limits. All other members in the same group(s) will be
//   updated to match the source's new limits (for the linked dimensions).
//
class AxisLinkManager
{
   public:
    AxisLinkManager();
    ~AxisLinkManager();

    // ── Group lifecycle ──────────────────────────────────────────────

    // Create a new link group. Returns its ID.
    LinkGroupId create_group(const std::string& name, LinkAxis axis);

    // Remove a group entirely (unlinks all members).
    void remove_group(LinkGroupId id);

    // ── Membership ───────────────────────────────────────────────────

    // Add an axes to an existing group.
    void add_to_group(LinkGroupId id, Axes* ax);

    // Remove an axes from a specific group.
    void remove_from_group(LinkGroupId id, Axes* ax);

    // Remove an axes from ALL groups (e.g. when axes is destroyed).
    void remove_from_all(Axes* ax);

    // ── Convenience: link two axes together ──────────────────────────

    // Link two axes on the given dimension(s). Creates a new group if
    // they don't already share one, or adds to an existing group.
    LinkGroupId link(Axes* a, Axes* b, LinkAxis axis);

    // Unlink an axes from all groups.
    void unlink(Axes* ax);

    // ── 3D axis linking ───────────────────────────────────────────────

    // Link two 3D axes together. axis controls which limits propagate (X/Y/Z/All).
    LinkGroupId link_3d(Axes3D* a, Axes3D* b, LinkAxis axis = LinkAxis::All);

    // Add a 3D axes to an existing group.
    void add_to_group_3d(LinkGroupId id, Axes3D* ax);

    // Remove 3D axes from one 3D group.
    void remove_from_group_3d(LinkGroupId id, const std::vector<Axes3D*>& axes);

    // Remove a 3D axes from all 3D groups.
    void remove_from_all_3d(Axes3D* ax);

    // Propagate 3D limit changes from source to all linked 3D peers.
    void propagate_from_3d(Axes3D* source);

    // ── Propagation ──────────────────────────────────────────────────

    // After mutating source's limits, call this to propagate to linked
    // axes. old_xlim/old_ylim are the limits BEFORE the mutation.
    // The source's current limits are read and applied to all linked peers.
    void propagate_from(Axes* source, AxisLimits old_xlim, AxisLimits old_ylim);

    // Propagate a zoom centered on (data_x, data_y) with the given
    // factor to all axes linked to source. The source itself is NOT
    // modified (caller already did that).  Each peer zooms in its own axis
    // space (about log(anchor) on a log axis), matching the source.
    void propagate_zoom(Axes* source, double data_x, double data_y, double factor);

    // Propagate a pan delta to all axes linked to source.  The delta is in
    // axis-space units: data units on a linear peer, decades / octaves on a
    // log peer.
    void propagate_pan(Axes* source, double dx, double dy);

    // Propagate absolute limits to all axes linked to source.
    void propagate_limits(Axes* source, AxisLimits new_xlim, AxisLimits new_ylim);

    // ── Redo ─────────────────────────────────────────────────────────

    // The undo step, beside the one that added `node` (AxesBase::node_id()) to a figure,
    // that links the plot again after a redo.  Redo makes plots at the end of a frame, so
    // it joins in join_returned().  `figure` finds it, nullptr once it is closed.
    UndoAction rejoin_step(std::function<Figure*()> figure, std::uint64_t node) const;

    // join_x_link() for the plots that a redo brought back.  Call when no undo step waits.
    void join_returned();

    // ── Queries ──────────────────────────────────────────────────────

    // Get all groups an axes belongs to.
    std::vector<LinkGroupId> groups_for(const Axes* ax) const;

    // Get all axes linked to the given one on any of @p dims (across all
    // groups, excluding itself).
    std::vector<Axes*> linked_peers(const Axes* ax, LinkAxis dims = LinkAxis::All) const;

    // Is this axes linked to anything?
    bool is_linked(const Axes* ax) const;

    // Get a group by ID (returns nullptr if not found).
    const LinkGroup* group(LinkGroupId id) const;

    // Get all groups.
    const std::unordered_map<LinkGroupId, LinkGroup>& groups() const;

    // Get all 3D groups.
    const std::unordered_map<LinkGroupId, Link3DGroup>& groups_3d() const { return groups_3d_; }

    // Total number of groups.
    size_t group_count() const;

    // ── Serialization ────────────────────────────────────────────────

    // Serialize to minimal JSON string.
    // Axes are identified by their pointer address offset from a base
    // figure's axes vector — caller provides the mapping.
    using AxesToIndex = std::function<int(const Axes*)>;
    using IndexToAxes = std::function<Axes*(int)>;

    // 3D axes have positions of their own; without a 3D mapper their links are
    // left out.
    using Axes3DToIndex = std::function<int(const Axes3D*)>;
    using IndexToAxes3D = std::function<Axes3D*(int)>;

    std::string serialize(const AxesToIndex& mapper, const Axes3DToIndex& mapper3d = {}) const;
    // Replaces every group, or with @p keep_existing adds the saved ones to
    // them.  A saved group with fewer than two axes left is dropped.
    void deserialize(const std::string&   json,
                     const IndexToAxes&   mapper,
                     const IndexToAxes3D& mapper3d      = {},
                     bool                 keep_existing = false);

    // ── Callbacks ────────────────────────────────────────────────────

    void set_on_change(LinkChangeCallback cb) { on_change_ = std::move(cb); }

    // ── Shared cursor ────────────────────────────────────────────────

    // Update the shared cursor from a source axes.
    // Broadcasts to all groups containing the source.
    void update_shared_cursor(const SharedCursor& cursor);

    // Get the shared cursor for a given axes.
    // Returns valid cursor only if the axes is in a group with the source.
    SharedCursor shared_cursor_for(const Axes* ax) const;

    // Clear the shared cursor (e.g. mouse left the window).
    void clear_shared_cursor();

   private:
    void notify();

    struct Returning
    {
        std::function<Figure*()> figure;
        std::uint64_t            node = 0;
    };
    // Shared: the steps outlive a window whose figures moved to another one.
    std::shared_ptr<std::vector<Returning>> returning_ = std::make_shared<std::vector<Returning>>();

    mutable std::mutex                           mutex_;
    std::unordered_map<LinkGroupId, LinkGroup>   groups_;
    std::unordered_map<LinkGroupId, Link3DGroup> groups_3d_;
    LinkGroupId                                  next_id_ = 1;
    LinkChangeCallback                           on_change_;

    // Guard against re-entrant propagation
    bool propagating_ = false;

    // Shared cursor state.  The source is held as a weak reference: a stored
    // source_axes that was destroyed is never dereferenced (treated as "no
    // cursor").
    SharedCursor        shared_cursor_;
    AxesRef<const Axes> shared_cursor_source_;
};

// ── Whole-set link actions (Axes menu, axes.link_* commands) ────────────────

// True when `axes` (two or more) all sit in one group that links `axis`
// (a Both group counts for X and for Y).
bool axes_all_linked(const AxisLinkManager& mgr, const std::vector<Axes*>& axes, LinkAxis axis);

// Link every axes in `axes` on `axis` and copy the linked limits of `anchor`
// (the first axes when null or not in the list) to the others, so they show
// the same range from the moment they are linked.  Returns the number of
// axes now linked (0 when fewer than two).
size_t link_axes_synced(AxisLinkManager&          mgr,
                        const std::vector<Axes*>& axes,
                        LinkAxis                  axis,
                        Axes*                     anchor = nullptr);

// The new plot `made` joins the X link of the others of `fig`, when those (two or more)
// are all linked, and shows the range they show.  Returns whether it joined.
bool join_x_link(AxisLinkManager& mgr, Figure& fig, Axes& made);

// Remove the `axis` link between the given axes.  A group that also links
// another dimension keeps that one (a Both group unlinked on X stays linked
// on Y).  Returns the number of axes that were unlinked.
size_t unlink_axes(AxisLinkManager& mgr, const std::vector<Axes*>& axes, LinkAxis axis);

// Same for 3D axes: link all on `axis` (X, Y, Z or All) and copy the first
// one's linked limits to the others.
size_t link_axes3d_synced(AxisLinkManager& mgr, const std::vector<Axes3D*>& axes, LinkAxis axis);
bool axes3d_all_linked(const AxisLinkManager& mgr, const std::vector<Axes3D*>& axes, LinkAxis axis);
size_t unlink_axes3d(AxisLinkManager& mgr, const std::vector<Axes3D*>& axes, LinkAxis axis);

// Subplots are also linked without the manager: they share an axis (Axes::sharex() / sharey(),
// as the plots of a flight log, or Figure::share_x() / share_y()).  For the user that is a
// link like any other, so what shows or removes links has to look at both.

// Does `ax` share X or Y, of those in `axis`, with another subplot?  Its own twin (twinx())
// does not count.
bool shares_axis(const Axes& ax, LinkAxis axis);

// Ends the sharing of `axis` between the subplots of `figure`, also for subplots added later.
// A twin stays on the X axis of its host.  Returns the number of subplots that shared it.
size_t unshare_subplots(Figure& figure, LinkAxis axis);

// Takes one subplot out of its share groups; the others go on sharing.
void unshare_subplot(Figure& figure, Axes& ax);

// Are the subplots of one figure linked on `axis`, by the manager or because they share it?
// 2D and 3D subplots are linked separately; a kind with fewer than two subplots, or without
// the dimension, does not count.
bool subplots_all_linked(const AxisLinkManager&      mgr,
                         const std::vector<Axes*>&   axes2d,
                         const std::vector<Axes3D*>& axes3d,
                         LinkAxis                    axis);

}   // namespace spectra
