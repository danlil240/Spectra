#pragma once

// Field path syntax of the ROS2 adapter, without any ROS dependency.
//
//   path     := segment ('.' segment)*
//   segment  := name ('[' digits ']')?
//
// "position[3]", "pose.covariance[35]" and "points[2].x" name one numeric
// element of an array field.  A segment without an index keeps its old
// meaning: a scalar, a nested message, or element 0 of an array.
//
// The same syntax is used by the plot paths of the field tree, `--topics
// /joint_states:position[3]`, session files, bag decoding and expression
// variables, so the parsing lives here once.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace spectra::adapters::ros2
{

// Largest element index a path may name.  Far above any ROS message array; it
// only keeps absurd input ("a[99999999999999999999]") from overflowing.
inline constexpr size_t kMaxFieldPathIndex = 1u << 24;

// Field tree: the most elements of one array that get their own row, and how
// many a dynamic array shows before a message told its real length.
inline constexpr size_t kMaxTreeArrayElements        = 64;
inline constexpr size_t kDefaultDynamicTreeElements  = 16;
inline constexpr size_t kMaxTreeMessageArrayElements = 16;

struct FieldPathSegment
{
    std::string           name;
    std::optional<size_t> index;   // set for "name[i]"
};

// Split `path` into segments.  Empty segments ("a..b", a leading or trailing
// '.') are skipped.  Returns false, with `out` cleared, for a malformed segment:
// a missing or non-numeric index, an unclosed bracket, text after ']' or an
// index above kMaxFieldPathIndex.
inline bool parse_field_path(std::string_view path, std::vector<FieldPathSegment>& out)
{
    out.clear();
    size_t pos = 0;
    while (pos <= path.size())
    {
        size_t end = path.find('.', pos);
        if (end == std::string_view::npos)
            end = path.size();
        const std::string_view token = path.substr(pos, end - pos);
        pos                          = end + 1;
        if (token.empty())
            continue;

        FieldPathSegment seg;
        const size_t     open = token.find('[');
        if (open == std::string_view::npos)
        {
            if (token.find(']') != std::string_view::npos)
            {
                out.clear();
                return false;
            }
            seg.name = std::string(token);
        }
        else
        {
            if (open == 0 || token.back() != ']' || token.size() < open + 3)
            {
                out.clear();
                return false;
            }
            const std::string_view digits = token.substr(open + 1, token.size() - open - 2);
            size_t                 value  = 0;
            for (const char c : digits)
            {
                if (c < '0' || c > '9')
                {
                    out.clear();
                    return false;
                }
                value = value * 10 + static_cast<size_t>(c - '0');
                if (value > kMaxFieldPathIndex)
                {
                    out.clear();
                    return false;
                }
            }
            seg.name  = std::string(token.substr(0, open));
            seg.index = value;
            if (seg.name.find(']') != std::string::npos)
            {
                out.clear();
                return false;
            }
        }
        out.push_back(std::move(seg));
    }
    return true;
}

// The path without its indexes: "points[2].x" -> "points.x".  A path that does
// not parse is returned as it is.
inline std::string strip_field_path_indices(std::string_view path)
{
    std::vector<FieldPathSegment> segs;
    if (!parse_field_path(path, segs) || segs.empty())
        return std::string(path);
    std::string plain;
    for (const auto& seg : segs)
    {
        if (!plain.empty())
            plain += '.';
        plain += seg.name;
    }
    return plain;
}

// "name[3]" for an array path and an element index.
inline std::string array_element_path(std::string_view array_path, size_t index)
{
    std::string out(array_path);
    out += '[';
    out += std::to_string(index);
    out += ']';
    return out;
}

// True when the last segment of `path` carries an index.
inline bool field_path_has_index(std::string_view path)
{
    std::vector<FieldPathSegment> segs;
    return parse_field_path(path, segs) && !segs.empty() && segs.back().index.has_value();
}

// The element rows the field tree shows for one array field.
struct ArrayElementPlan
{
    size_t count{0};           // element rows to draw
    size_t total{0};           // elements the array has (or is believed to have)
    bool   truncated{false};   // more elements exist than rows (draw a "..." row)
    bool   length_known{false};
};

// Fixed arrays: all elements up to `cap`.  Dynamic arrays: the length of the
// latest message when one is known (up to `cap`), else the first
// kDefaultDynamicTreeElements.
inline ArrayElementPlan plan_array_elements(bool                  dynamic,
                                            uint32_t              fixed_size,
                                            std::optional<size_t> known_length,
                                            size_t                cap = kMaxTreeArrayElements)
{
    ArrayElementPlan plan;
    if (!dynamic)
    {
        plan.total        = fixed_size;
        plan.length_known = true;
    }
    else if (known_length.has_value())
    {
        plan.total        = *known_length;
        plan.length_known = true;
    }
    else
    {
        plan.total = kDefaultDynamicTreeElements;
        plan.count = std::min(kDefaultDynamicTreeElements, cap);
        return plan;
    }
    plan.count     = std::min(plan.total, cap);
    plan.truncated = plan.total > plan.count;
    return plan;
}

}   // namespace spectra::adapters::ros2
