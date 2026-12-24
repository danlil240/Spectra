#include "axis_link.hpp"

#include <algorithm>
#include <sstream>

#include "core/axis_scale.hpp"
#include "core/json_key.hpp"

namespace spectra
{

namespace
{

// Drop members whose axes has been destroyed: weak refs that no longer resolve.
template <class T>
void prune_dead_members(std::vector<AxesRef<T>>& members)
{
    members.erase(std::remove_if(members.begin(),
                                 members.end(),
                                 [](const AxesRef<T>& r) { return r.get() == nullptr; }),
                  members.end());
}

}   // namespace

// ─── LinkGroup ───────────────────────────────────────────────────────────────

bool LinkGroup::contains(const Axes* ax) const
{
    return std::any_of(members.begin(),
                       members.end(),
                       [ax](const AxesRef<Axes>& r) { return r.is(ax); });
}

void LinkGroup::remove(const Axes* ax)
{
    members.erase(std::remove_if(members.begin(),
                                 members.end(),
                                 [ax](const AxesRef<Axes>& r) { return r.is(ax); }),
                  members.end());
}

// ─── AxisLinkManager ─────────────────────────────────────────────────────────

AxisLinkManager::AxisLinkManager()  = default;
AxisLinkManager::~AxisLinkManager() = default;

// ─── Group lifecycle ─────────────────────────────────────────────────────────

LinkGroupId AxisLinkManager::create_group(const std::string& name, LinkAxis axis)
{
    std::lock_guard lock(mutex_);
    LinkGroupId     id = next_id_++;
    LinkGroup       group;
    group.id   = id;
    group.axis = axis;
    group.name = name;
    // Assign a color based on group ID for visual distinction
    static constexpr Color group_colors[] = {
        {0.34f, 0.65f, 0.96f},   // blue
        {0.96f, 0.49f, 0.31f},   // orange
        {0.30f, 0.78f, 0.47f},   // green
        {0.89f, 0.35f, 0.40f},   // red
        {0.58f, 0.40f, 0.74f},   // purple
        {0.09f, 0.75f, 0.81f},   // cyan
        {0.89f, 0.47f, 0.76f},   // pink
        {0.74f, 0.74f, 0.13f},   // olive
    };
    group.color = group_colors[(id - 1) % 8];
    groups_[id] = std::move(group);
    return id;
}

void AxisLinkManager::remove_group(LinkGroupId id)
{
    std::lock_guard lock(mutex_);
    groups_.erase(id);
    notify();
}

// ─── Membership ──────────────────────────────────────────────────────────────

void AxisLinkManager::add_to_group(LinkGroupId id, Axes* ax)
{
    if (!ax)
        return;
    std::lock_guard lock(mutex_);
    auto            it = groups_.find(id);
    if (it == groups_.end())
        return;
    auto& group = it->second;
    if (!group.contains(ax))
    {
        group.members.push_back(ax);
        notify();
    }
}

void AxisLinkManager::remove_from_group(LinkGroupId id, Axes* ax)
{
    if (!ax)
        return;
    std::lock_guard lock(mutex_);
    auto            it = groups_.find(id);
    if (it == groups_.end())
        return;
    it->second.remove(ax);
    prune_dead_members(it->second.members);
    // Remove empty groups
    if (it->second.members.empty())
    {
        groups_.erase(it);
    }
    notify();
}

void AxisLinkManager::remove_from_all(Axes* ax)
{
    if (!ax)
        return;
    std::lock_guard          lock(mutex_);
    bool                     changed = false;
    std::vector<LinkGroupId> empty_groups;
    for (auto& [id, group] : groups_)
    {
        if (group.contains(ax))
        {
            group.remove(ax);
            prune_dead_members(group.members);
            changed = true;
            if (group.members.empty())
            {
                empty_groups.push_back(id);
            }
        }
    }
    for (auto id : empty_groups)
    {
        groups_.erase(id);
    }
    if (changed)
    {
        notify();
    }
}

// ─── Convenience ─────────────────────────────────────────────────────────────

LinkGroupId AxisLinkManager::link(Axes* a, Axes* b, LinkAxis axis)
{
    if (!a || !b || a == b)
        return 0;
    std::lock_guard lock(mutex_);

    // Check if they already share a group with the same axis type
    for (auto& [id, group] : groups_)
    {
        if (group.axis == axis && group.contains(a) && group.contains(b))
        {
            return id;   // Already linked
        }
        // If a is in a group with this axis type, add b to it
        if (group.axis == axis && group.contains(a) && !group.contains(b))
        {
            group.members.push_back(b);
            notify();
            return id;
        }
        // If b is in a group with this axis type, add a to it
        if (group.axis == axis && group.contains(b) && !group.contains(a))
        {
            group.members.push_back(a);
            notify();
            return id;
        }
    }

    // Create a new group
    LinkGroupId id = next_id_++;
    LinkGroup   group;
    group.id                              = id;
    group.axis                            = axis;
    group.name                            = "Link " + std::to_string(id);
    static constexpr Color group_colors[] = {
        {0.34f, 0.65f, 0.96f},
        {0.96f, 0.49f, 0.31f},
        {0.30f, 0.78f, 0.47f},
        {0.89f, 0.35f, 0.40f},
        {0.58f, 0.40f, 0.74f},
        {0.09f, 0.75f, 0.81f},
        {0.89f, 0.47f, 0.76f},
        {0.74f, 0.74f, 0.13f},
    };
    group.color = group_colors[(id - 1) % 8];
    group.members.push_back(a);
    group.members.push_back(b);
    groups_[id] = std::move(group);
    notify();
    return id;
}

void AxisLinkManager::unlink(Axes* ax)
{
    remove_from_all(ax);
}

// ─── Propagation ─────────────────────────────────────────────────────────────

void AxisLinkManager::propagate_from(Axes* source, AxisLimits /*old_xlim*/, AxisLimits /*old_ylim*/)
{
    if (!source)
        return;
    std::lock_guard lock(mutex_);
    if (propagating_)
        return;   // Guard re-entrant calls
    propagating_ = true;

    auto new_xlim = source->x_limits();
    auto new_ylim = source->y_limits();

    for (auto& [id, group] : groups_)
    {
        if (!group.contains(source))
            continue;
        prune_dead_members(group.members);

        for (const auto& ref : group.members)
        {
            Axes* peer = ref.get();
            if (peer == source)
                continue;

            if (has_flag(group.axis, LinkAxis::X))
            {
                peer->xlim(new_xlim.min, new_xlim.max);
            }
            if (has_flag(group.axis, LinkAxis::Y))
            {
                peer->ylim(new_ylim.min, new_ylim.max);
            }
        }
    }

    propagating_ = false;
}

void AxisLinkManager::propagate_zoom(Axes* source, double data_x, double data_y, double factor)
{
    if (!source)
        return;
    std::lock_guard lock(mutex_);
    if (propagating_)
        return;
    propagating_ = true;

    for (auto& [id, group] : groups_)
    {
        if (!group.contains(source))
            continue;
        prune_dead_members(group.members);

        for (const auto& ref : group.members)
        {
            Axes* peer = ref.get();
            if (peer == source)
                continue;

            // Zoom in the peer's axis space so a log peer keeps its ratios
            // about the anchor (and never crosses zero), like the source.
            if (has_flag(group.axis, LinkAxis::X))
            {
                const AxisLimits z =
                    zoom_limits_about(peer->xscale(), peer->x_limits(), data_x, factor);
                peer->xlim(z.min, z.max);
            }
            if (has_flag(group.axis, LinkAxis::Y))
            {
                const AxisLimits z =
                    zoom_limits_about(peer->yscale(), peer->y_limits(), data_y, factor);
                peer->ylim(z.min, z.max);
            }
        }
    }

    propagating_ = false;
}

void AxisLinkManager::propagate_pan(Axes* source, double dx, double dy)
{
    if (!source)
        return;
    std::lock_guard lock(mutex_);
    if (propagating_)
        return;
    propagating_ = true;

    for (auto& [id, group] : groups_)
    {
        if (!group.contains(source))
            continue;
        prune_dead_members(group.members);

        for (const auto& ref : group.members)
        {
            Axes* peer = ref.get();
            if (peer == source)
                continue;

            if (has_flag(group.axis, LinkAxis::X))
            {
                const AxisLimits t = translate_limits(peer->xscale(), peer->x_limits(), dx);
                peer->xlim(t.min, t.max);
            }
            if (has_flag(group.axis, LinkAxis::Y))
            {
                const AxisLimits t = translate_limits(peer->yscale(), peer->y_limits(), dy);
                peer->ylim(t.min, t.max);
            }
        }
    }

    propagating_ = false;
}

void AxisLinkManager::propagate_limits(Axes* source, AxisLimits new_xlim, AxisLimits new_ylim)
{
    if (!source)
        return;
    std::lock_guard lock(mutex_);
    if (propagating_)
        return;
    propagating_ = true;

    for (auto& [id, group] : groups_)
    {
        if (!group.contains(source))
            continue;
        prune_dead_members(group.members);

        for (const auto& ref : group.members)
        {
            Axes* peer = ref.get();
            if (peer == source)
                continue;

            if (has_flag(group.axis, LinkAxis::X))
            {
                peer->xlim(new_xlim.min, new_xlim.max);
            }
            if (has_flag(group.axis, LinkAxis::Y))
            {
                peer->ylim(new_ylim.min, new_ylim.max);
            }
        }
    }

    propagating_ = false;
}

// ─── Queries ─────────────────────────────────────────────────────────────────

std::vector<LinkGroupId> AxisLinkManager::groups_for(const Axes* ax) const
{
    std::lock_guard          lock(mutex_);
    std::vector<LinkGroupId> result;
    for (const auto& [id, group] : groups_)
    {
        if (group.contains(ax))
        {
            result.push_back(id);
        }
    }
    return result;
}

std::vector<Axes*> AxisLinkManager::linked_peers(const Axes* ax, LinkAxis dims) const
{
    std::lock_guard    lock(mutex_);
    std::vector<Axes*> result;
    for (const auto& [id, group] : groups_)
    {
        if (!has_flag(group.axis, dims) || !group.contains(ax))
            continue;
        for (const auto& ref : group.members)
        {
            Axes* member = ref.get();
            if (member != nullptr && member != ax)
            {
                // Avoid duplicates (axes could be in multiple groups)
                if (std::find(result.begin(), result.end(), member) == result.end())
                {
                    result.push_back(member);
                }
            }
        }
    }
    return result;
}

bool AxisLinkManager::is_linked(const Axes* ax) const
{
    std::lock_guard lock(mutex_);
    for (const auto& [id, group] : groups_)
    {
        if (group.contains(ax))
        {
            // Count live members only: a destroyed member no longer links
            // anything, exactly as remove_from_all() would have removed it.
            size_t live = 0;
            for (const auto& ref : group.members)
            {
                if (ref.get() != nullptr)
                    ++live;
            }
            if (live > 1)
            {
                return true;
            }
        }
    }
    return false;
}

const LinkGroup* AxisLinkManager::group(LinkGroupId id) const
{
    std::lock_guard lock(mutex_);
    auto            it = groups_.find(id);
    return it != groups_.end() ? &it->second : nullptr;
}

const std::unordered_map<LinkGroupId, LinkGroup>& AxisLinkManager::groups() const
{
    // Note: caller must hold awareness that this is a snapshot reference.
    // For thread-safe iteration, use groups_for() or linked_peers() instead.
    return groups_;
}

size_t AxisLinkManager::group_count() const
{
    std::lock_guard lock(mutex_);
    return groups_.size();
}

// ─── Serialization ───────────────────────────────────────────────────────────

std::string AxisLinkManager::serialize(const AxesToIndex& mapper) const
{
    std::lock_guard lock(mutex_);
    if (groups_.empty())
        return "{}";

    std::ostringstream ss;
    ss << "{\"groups\":[";
    bool first = true;
    for (const auto& [id, group] : groups_)
    {
        std::vector<int> members;
        for (const auto& ref : group.members)
        {
            const Axes* ax  = ref.get();   // null: destroyed
            const int   idx = ax ? mapper(ax) : -1;
            if (idx >= 0)
                members.push_back(idx);
        }
        if (members.size() < 2)
            continue;   // links nothing (any more)
        if (!first)
            ss << ",";
        first = false;
        ss << "{\"id\":" << id << R"(,"name":")" << group.name << "\""
           << ",\"axis\":" << static_cast<int>(group.axis) << ",\"members\":[";
        for (size_t i = 0; i < members.size(); ++i)
            ss << (i ? "," : "") << members[i];
        ss << "]}";
    }
    ss << "]}";
    return ss.str();
}

void AxisLinkManager::deserialize(const std::string& json, const IndexToAxes& mapper)
{
    std::lock_guard lock(mutex_);
    groups_.clear();
    next_id_ = 1;

    if (json.empty() || json == "{}")
        return;

    // Minimal JSON parser — find groups array
    auto find_array = [&](const std::string& key) -> std::pair<size_t, size_t>
    {
        auto pos = json_find_key(json, key);
        if (pos == std::string::npos)
            return {std::string::npos, std::string::npos};
        pos = json.find('[', pos);
        if (pos == std::string::npos)
            return {std::string::npos, std::string::npos};
        // Find matching ]
        int    depth = 1;
        size_t end   = pos + 1;
        while (end < json.size() && depth > 0)
        {
            if (json[end] == '[')
                depth++;
            else if (json[end] == ']')
                depth--;
            end++;
        }
        return {pos + 1, end - 1};
    };

    auto [groups_start, groups_end] = find_array("groups");
    if (groups_start == std::string::npos)
        return;

    // Parse each group object
    size_t pos = groups_start;
    while (pos < groups_end)
    {
        auto obj_start = json.find('{', pos);
        if (obj_start == std::string::npos || obj_start >= groups_end)
            break;

        // Find matching }
        int    depth   = 1;
        size_t obj_end = obj_start + 1;
        while (obj_end < json.size() && depth > 0)
        {
            if (json[obj_end] == '{')
                depth++;
            else if (json[obj_end] == '}')
                depth--;
            obj_end++;
        }

        std::string obj = json.substr(obj_start, obj_end - obj_start);

        // Extract fields
        auto extract_int = [&](const std::string& obj_str, const std::string& key) -> int
        {
            auto kpos = json_find_key(obj_str, key);
            if (kpos == std::string::npos)
                return -1;
            kpos = obj_str.find(':', kpos);
            if (kpos == std::string::npos)
                return -1;
            kpos++;
            while (kpos < obj_str.size() && obj_str[kpos] == ' ')
                kpos++;
            return std::atoi(obj_str.c_str() + kpos);
        };

        auto extract_string = [&](const std::string& obj_str, const std::string& key) -> std::string
        {
            auto kpos = json_find_key(obj_str, key);
            if (kpos == std::string::npos)
                return "";
            kpos = obj_str.find(':', kpos);
            if (kpos == std::string::npos)
                return "";
            auto qstart = obj_str.find('"', kpos + 1);
            if (qstart == std::string::npos)
                return "";
            auto qend = obj_str.find('"', qstart + 1);
            if (qend == std::string::npos)
                return "";
            return obj_str.substr(qstart + 1, qend - qstart - 1);
        };

        int         gid   = extract_int(obj, "id");
        std::string gname = extract_string(obj, "name");
        int         gaxis = extract_int(obj, "axis");

        if (gid <= 0 || gaxis < 1 || gaxis > 3)
        {
            pos = obj_end;
            continue;
        }

        LinkGroup group;
        group.id   = static_cast<LinkGroupId>(gid);
        group.name = gname;
        group.axis = static_cast<LinkAxis>(gaxis);

        // Parse members array
        auto mem_pos = obj.find("\"members\"");
        if (mem_pos != std::string::npos)
        {
            auto arr_start = obj.find('[', mem_pos);
            auto arr_end   = obj.find(']', arr_start);
            if (arr_start != std::string::npos && arr_end != std::string::npos)
            {
                std::string        arr = obj.substr(arr_start + 1, arr_end - arr_start - 1);
                std::istringstream iss(arr);
                std::string        token;
                while (std::getline(iss, token, ','))
                {
                    int   idx = std::atoi(token.c_str());
                    Axes* ax  = mapper(idx);
                    if (ax)
                    {
                        group.members.push_back(ax);
                    }
                }
            }
        }

        static constexpr Color group_colors[] = {
            {0.34f, 0.65f, 0.96f},
            {0.96f, 0.49f, 0.31f},
            {0.30f, 0.78f, 0.47f},
            {0.89f, 0.35f, 0.40f},
            {0.58f, 0.40f, 0.74f},
            {0.09f, 0.75f, 0.81f},
            {0.89f, 0.47f, 0.76f},
            {0.74f, 0.74f, 0.13f},
        };
        group.color = group_colors[(group.id - 1) % 8];

        groups_[group.id] = std::move(group);
        if (static_cast<LinkGroupId>(gid) >= next_id_)
        {
            next_id_ = static_cast<LinkGroupId>(gid) + 1;
        }

        pos = obj_end;
    }
}

// ─── 3D axis linking ─────────────────────────────────────────────────────────

LinkGroupId AxisLinkManager::link_3d(Axes3D* a, Axes3D* b, LinkAxis axis)
{
    if (!a || !b || a == b)
        return 0;
    std::lock_guard lock(mutex_);

    // Check if they already share a 3D group with the same axis flags
    for (auto& [id, group] : groups_3d_)
    {
        if (group.axis != axis)
            continue;
        if (group.contains(a) && group.contains(b))
            return id;
        if (group.contains(a) && !group.contains(b))
        {
            group.members.push_back(b);
            notify();
            return id;
        }
        if (group.contains(b) && !group.contains(a))
        {
            group.members.push_back(a);
            notify();
            return id;
        }
    }

    // Create new 3D group
    LinkGroupId id = next_id_++;
    Link3DGroup group;
    group.id             = id;
    group.axis           = axis;
    std::string axis_str = has_flag(axis, LinkAxis::Z) && !has_flag(axis, LinkAxis::X) ? "Z"
                           : (axis == LinkAxis::All)                                   ? "XYZ"
                                                                                       : "3D";
    group.name           = axis_str + " Link " + std::to_string(id);
    static constexpr Color group_colors[] = {
        {0.34f, 0.65f, 0.96f},
        {0.96f, 0.49f, 0.31f},
        {0.30f, 0.78f, 0.47f},
        {0.89f, 0.35f, 0.40f},
        {0.58f, 0.40f, 0.74f},
        {0.09f, 0.75f, 0.81f},
        {0.89f, 0.47f, 0.76f},
        {0.74f, 0.74f, 0.13f},
    };
    group.color = group_colors[(id - 1) % 8];
    group.members.push_back(a);
    group.members.push_back(b);
    groups_3d_[id] = std::move(group);
    notify();
    return id;
}

void AxisLinkManager::add_to_group_3d(LinkGroupId id, Axes3D* ax)
{
    if (!ax)
        return;
    std::lock_guard lock(mutex_);
    auto            it = groups_3d_.find(id);
    if (it == groups_3d_.end())
        return;
    if (!it->second.contains(ax))
    {
        it->second.members.push_back(ax);
        notify();
    }
}

void AxisLinkManager::remove_from_all_3d(Axes3D* ax)
{
    if (!ax)
        return;
    std::lock_guard          lock(mutex_);
    bool                     changed = false;
    std::vector<LinkGroupId> empty_groups;
    for (auto& [id, group] : groups_3d_)
    {
        if (group.contains(ax))
        {
            group.remove(ax);
            prune_dead_members(group.members);
            changed = true;
            if (group.members.empty())
                empty_groups.push_back(id);
        }
    }
    for (auto gid : empty_groups)
        groups_3d_.erase(gid);
    if (changed)
        notify();
}

void AxisLinkManager::propagate_from_3d(Axes3D* source)
{
    if (!source)
        return;
    std::lock_guard lock(mutex_);
    if (propagating_)
        return;
    propagating_ = true;

    auto new_xlim = source->x_limits();
    auto new_ylim = source->y_limits();
    auto new_zlim = source->z_limits();

    for (auto& [id, group] : groups_3d_)
    {
        if (!group.contains(source))
            continue;
        prune_dead_members(group.members);
        for (const auto& ref : group.members)
        {
            Axes3D* peer = ref.get();
            if (peer == source)
                continue;
            if (has_flag(group.axis, LinkAxis::X))
                peer->xlim(new_xlim.min, new_xlim.max);
            if (has_flag(group.axis, LinkAxis::Y))
                peer->ylim(new_ylim.min, new_ylim.max);
            if (has_flag(group.axis, LinkAxis::Z))
                peer->zlim(new_zlim.min, new_zlim.max);
        }
    }

    propagating_ = false;
}

// ─── Shared cursor ───────────────────────────────────────────────────────────

void AxisLinkManager::update_shared_cursor(const SharedCursor& cursor)
{
    std::lock_guard lock(mutex_);
    shared_cursor_        = cursor;
    shared_cursor_source_ = cursor.source_axes;
}

SharedCursor AxisLinkManager::shared_cursor_for(const Axes* ax) const
{
    if (!ax)
        return {};
    std::lock_guard lock(mutex_);

    if (!shared_cursor_.valid)
        return {};

    // A source that was destroyed (or never set) means "no cursor"; the stored
    // raw pointer in shared_cursor_ is never dereferenced.
    const Axes* source = shared_cursor_source_.get();
    if (source == nullptr)
        return {};

    // Source axes always sees its own cursor
    if (source == ax)
        return shared_cursor_;

    // Check if ax and the source are in any common group
    for (const auto& [_, group] : groups_)
    {
        if (group.contains(ax) && group.contains(source))
        {
            return shared_cursor_;
        }
    }
    return {};
}

void AxisLinkManager::clear_shared_cursor()
{
    std::lock_guard lock(mutex_);
    shared_cursor_ = {};
    shared_cursor_source_.reset();
}

// ─── Internal ────────────────────────────────────────────────────────────────

void AxisLinkManager::notify()
{
    if (on_change_)
    {
        on_change_();
    }
}

std::vector<Axes*> AxisLinkManager::peers_in_group_unlocked(const LinkGroup& group,
                                                            const Axes*      ax) const
{
    std::vector<Axes*> result;
    for (const auto& ref : group.members)
    {
        Axes* member = ref.get();
        if (member != nullptr && member != ax)
        {
            result.push_back(member);
        }
    }
    return result;
}

// ─── Whole-set link actions ──────────────────────────────────────────────────

bool axes_all_linked(const AxisLinkManager& mgr, const std::vector<Axes*>& axes, LinkAxis axis)
{
    if (axes.size() < 2)
        return false;
    const auto groups = mgr.groups();
    for (const auto& [id, group] : groups)
    {
        if ((group.axis & axis) != axis)
            continue;
        if (std::all_of(axes.begin(), axes.end(), [&](const Axes* a) { return group.contains(a); }))
            return true;
    }
    return false;
}

size_t link_axes_synced(AxisLinkManager&          mgr,
                        const std::vector<Axes*>& axes,
                        LinkAxis                  axis,
                        Axes*                     anchor)
{
    std::vector<Axes*> list;
    for (Axes* a : axes)
        if (a && std::find(list.begin(), list.end(), a) == list.end())
            list.push_back(a);
    if (list.size() < 2)
        return 0;
    if (!anchor || std::find(list.begin(), list.end(), anchor) == list.end())
        anchor = list.front();

    // Read the anchor's view first: linking must not change it.
    const AxisLimits xlim = anchor->x_limits();
    const AxisLimits ylim = anchor->y_limits();
    if (!axes_all_linked(mgr, list, axis))
    {
        const LinkGroupId gid = mgr.create_group(axis == LinkAxis::X   ? "X Link"
                                                 : axis == LinkAxis::Y ? "Y Link"
                                                                       : "XY Link",
                                                 axis);
        for (Axes* a : list)
            mgr.add_to_group(gid, a);
    }
    for (Axes* a : list)
    {
        if (a == anchor)
            continue;
        if (has_flag(axis, LinkAxis::X))
            a->xlim(xlim.min, xlim.max);
        if (has_flag(axis, LinkAxis::Y))
            a->ylim(ylim.min, ylim.max);
    }
    return list.size();
}

size_t unlink_axes(AxisLinkManager& mgr, const std::vector<Axes*>& axes, LinkAxis axis)
{
    size_t     removed = 0;
    const auto groups  = mgr.groups();   // copy: groups are edited below
    for (const auto& [id, group] : groups)
    {
        if (!has_flag(group.axis, axis))
            continue;
        std::vector<Axes*> hit;
        size_t             live = 0;
        for (const auto& ref : group.members)
        {
            Axes* m = ref.get();
            if (m == nullptr)
                continue;
            ++live;
            if (std::find(axes.begin(), axes.end(), m) != axes.end())
                hit.push_back(m);
        }
        if (hit.empty())
            continue;
        for (Axes* m : hit)
            mgr.remove_from_group(id, m);
        removed = std::max(removed, hit.size());
        // A group left with a single member links nothing.
        if (const LinkGroup* left = mgr.group(id); left && live - hit.size() < 2)
            mgr.remove_group(id);

        // Keep the dimensions that were not asked to be unlinked.
        const auto rest =
            static_cast<uint8_t>(static_cast<uint8_t>(group.axis) & ~static_cast<uint8_t>(axis)
                                 & static_cast<uint8_t>(LinkAxis::Both));
        if (rest != 0 && hit.size() >= 2)
        {
            const LinkGroupId gid =
                mgr.create_group(rest == static_cast<uint8_t>(LinkAxis::X) ? "X Link" : "Y Link",
                                 static_cast<LinkAxis>(rest));
            for (Axes* m : hit)
                mgr.add_to_group(gid, m);
        }
    }
    return removed;
}

size_t link_axes3d_synced(AxisLinkManager& mgr, const std::vector<Axes3D*>& axes, LinkAxis axis)
{
    std::vector<Axes3D*> list;
    for (Axes3D* a : axes)
        if (a && std::find(list.begin(), list.end(), a) == list.end())
            list.push_back(a);
    if (list.size() < 2)
        return 0;
    for (size_t i = 1; i < list.size(); ++i)
        mgr.link_3d(list[0], list[i], axis);
    mgr.propagate_from_3d(list[0]);
    return list.size();
}

}   // namespace spectra
