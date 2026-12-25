#include "split_view.hpp"
#include "core/json_key.hpp"

#include <cmath>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <locale>
#include <sstream>
#include <string_view>

namespace spectra
{

namespace
{
// The whole of @p text as a number; false when it is anything else.
template <typename T>
bool parse_number(std::string_view text, T& out)
{
    while (!text.empty() && text.front() == ' ')
        text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ')
        text.remove_suffix(1);
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc{} && end == text.data() + text.size();
}
}   // namespace

// ─── SplitPane ───────────────────────────────────────────────────────────────

static std::atomic<SplitPane::PaneId> s_next_pane_id{1};

SplitPane::PaneId SplitPane::next_id()
{
    return s_next_pane_id.fetch_add(1, std::memory_order_relaxed);
}

SplitPane::SplitPane(FigureId figure_id) : id_(next_id()), figure_index_(figure_id)
{
    figure_indices_.push_back(figure_id);
}

void SplitPane::set_active_local_index(size_t local_idx)
{
    if (local_idx < figure_indices_.size())
    {
        active_local_ = local_idx;
        figure_index_ = figure_indices_[active_local_];
    }
}

void SplitPane::add_figure(FigureId fig_idx)
{
    if (!has_figure(fig_idx))
    {
        figure_indices_.push_back(fig_idx);
        // Activate the newly added figure
        active_local_ = figure_indices_.size() - 1;
        figure_index_ = fig_idx;
    }
}

void SplitPane::insert_figure_at(FigureId fig_id, size_t insert_idx)
{
    if (!is_leaf())
        return;
    for (size_t i = 0; i < figure_indices_.size(); ++i)
    {
        if (figure_indices_[i] == fig_id)
        {
            reorder_figure(fig_id, insert_idx);
            return;
        }
    }
    size_t pos = std::min(insert_idx, figure_indices_.size());
    figure_indices_.insert(figure_indices_.begin() + static_cast<std::ptrdiff_t>(pos), fig_id);
    set_active_local_index(pos);
}

std::vector<FigureId> SplitPane::tabs_besides(FigureId fig_id) const
{
    if (!has_figure(fig_id))
        return {};
    std::vector<FigureId> out = figure_indices_;
    std::erase(out, fig_id);
    return out;
}

std::vector<FigureId> SplitPane::tabs_right_of(FigureId fig_id) const
{
    const auto it = std::find(figure_indices_.begin(), figure_indices_.end(), fig_id);
    if (it == figure_indices_.end())
        return {};
    return {it + 1, figure_indices_.end()};
}

void SplitPane::sync_figures(std::span<const FigureId> ids)
{
    const std::vector<FigureId> current = figure_indices_;
    for (FigureId id : current)
        if (std::find(ids.begin(), ids.end(), id) == ids.end())
            remove_figure(id);
    for (FigureId id : ids)
        add_figure(id);
}

bool SplitPane::reorder_figure(FigureId fig_id, size_t target_idx)
{
    if (!is_leaf() || figure_indices_.size() < 2)
        return false;
    auto it = std::find(figure_indices_.begin(), figure_indices_.end(), fig_id);
    if (it == figure_indices_.end())
        return false;
    size_t old_idx = static_cast<size_t>(it - figure_indices_.begin());
    size_t clamped = std::min(target_idx, figure_indices_.size() - 1);
    if (old_idx == clamped)
        return false;
    figure_indices_.erase(it);
    if (clamped > figure_indices_.size())
        clamped = figure_indices_.size();
    figure_indices_.insert(figure_indices_.begin() + static_cast<std::ptrdiff_t>(clamped), fig_id);
    set_active_local_index(clamped);
    return true;
}

void SplitPane::remove_figure(FigureId fig_idx)
{
    auto it = std::find(figure_indices_.begin(), figure_indices_.end(), fig_idx);
    if (it == figure_indices_.end())
        return;
    size_t removed_idx = static_cast<size_t>(it - figure_indices_.begin());
    figure_indices_.erase(it);
    if (figure_indices_.empty())
    {
        figure_index_ = INVALID_FIGURE_ID;
        active_local_ = 0;
        return;
    }
    if (active_local_ >= figure_indices_.size())
    {
        active_local_ = figure_indices_.size() - 1;
    }
    else if (active_local_ > removed_idx)
    {
        active_local_--;
    }
    figure_index_ = figure_indices_[active_local_];
}

bool SplitPane::has_figure(FigureId fig_idx) const
{
    return std::find(figure_indices_.begin(), figure_indices_.end(), fig_idx)
           != figure_indices_.end();
}

void SplitPane::swap_contents(SplitPane& other)
{
    std::swap(figure_index_, other.figure_index_);
    std::swap(figure_indices_, other.figure_indices_);
    std::swap(active_local_, other.active_local_);
}

void SplitPane::set_ui_scale(float scale)
{
    ui_scale_ = scale;
    if (first_)
        first_->set_ui_scale(scale);
    if (second_)
        second_->set_ui_scale(scale);
}

Rect SplitPane::content_bounds() const
{
    if (!is_leaf())
        return bounds_;
    // Always reserve space for the tab header (unified tab bar)
    if (!figure_indices_.empty())
    {
        return Rect{bounds_.x,
                    bounds_.y + tab_height(),
                    bounds_.w,
                    std::max(0.0f, bounds_.h - tab_height())};
    }
    return bounds_;
}

SplitPane* SplitPane::split(SplitDirection direction, FigureId new_figure_index, float ratio)
{
    if (is_split())
    {
        return nullptr;   // Already split
    }

    ratio = std::clamp(ratio, MIN_RATIO, MAX_RATIO);

    // Create two children: first gets ALL our figures, second gets the new figure
    auto first_child = std::make_unique<SplitPane>(figure_index_);
    // Transfer the full figure list (not just the primary figure_index_)
    first_child->figure_indices_ = figure_indices_;
    first_child->active_local_   = active_local_;
    first_child->figure_index_   = figure_index_;

    auto second_child = std::make_unique<SplitPane>(new_figure_index);

    first_child->parent_  = this;
    second_child->parent_ = this;

    split_direction_ = direction;
    split_ratio_     = ratio;

    first_  = std::move(first_child);
    second_ = std::move(second_child);

    // This node is now internal — clear leaf state
    figure_index_ = INVALID_FIGURE_ID;
    figure_indices_.clear();
    active_local_ = 0;

    // Recompute layout if we have bounds
    if (bounds_.w > 0.0f && bounds_.h > 0.0f)
    {
        compute_layout(bounds_);
    }

    return second_.get();
}

bool SplitPane::unsplit(bool keep_first)
{
    if (is_leaf())
    {
        return false;
    }

    SplitPane* kept = keep_first ? first_.get() : second_.get();
    if (!kept)
    {
        return false;
    }

    id_ = kept->id_;
    if (kept->is_leaf())
    {
        // Simple case: kept child is a leaf — absorb ALL its figures
        figure_index_   = kept->figure_index_;
        figure_indices_ = kept->figure_indices_;
        active_local_   = kept->active_local_;
        first_.reset();
        second_.reset();
    }
    else
    {
        // Kept child is an internal node — adopt its children
        split_direction_ = kept->split_direction_;
        split_ratio_     = kept->split_ratio_;
        figure_index_    = kept->figure_index_;
        figure_indices_  = kept->figure_indices_;
        active_local_    = kept->active_local_;

        // Move grandchildren up
        auto new_first  = std::move(kept->first_);
        auto new_second = std::move(kept->second_);

        first_  = std::move(new_first);
        second_ = std::move(new_second);

        if (first_)
            first_->parent_ = this;
        if (second_)
            second_->parent_ = this;
    }

    // Recompute layout
    if (bounds_.w > 0.0f && bounds_.h > 0.0f)
    {
        compute_layout(bounds_);
    }

    return true;
}

void SplitPane::set_split_ratio(float ratio)
{
    split_ratio_ = std::clamp(ratio, MIN_RATIO, MAX_RATIO);
}

float SplitPane::split_position() const
{
    const bool  horizontal = split_direction_ == SplitDirection::Horizontal;
    const float start      = horizontal ? bounds_.x : bounds_.y;
    const float extent     = horizontal ? bounds_.w : bounds_.h;
    const float pos        = start + extent * split_ratio_;
    // Both panes keep their smallest size while there is room for it.
    if (extent < 2.0f * MIN_PANE_SIZE + SPLITTER_WIDTH)
        return pos;
    const float margin = MIN_PANE_SIZE + SPLITTER_WIDTH * 0.5f;
    return std::clamp(pos, start + margin, start + extent - margin);
}

void SplitPane::compute_layout(const Rect& bounds)
{
    bounds_ = bounds;

    if (is_leaf())
    {
        return;
    }

    float half_splitter = SPLITTER_WIDTH * 0.5f;

    if (split_direction_ == SplitDirection::Horizontal)
    {
        // Left | Right
        const float split_x  = split_position();
        float       first_w  = split_x - bounds_.x - half_splitter;
        float       second_x = split_x + half_splitter;
        float       second_w = bounds_.x + bounds_.w - second_x;

        first_w  = std::max(first_w, 0.0f);
        second_w = std::max(second_w, 0.0f);

        if (first_)
        {
            first_->compute_layout(Rect{bounds_.x, bounds_.y, first_w, bounds_.h});
        }
        if (second_)
        {
            second_->compute_layout(Rect{second_x, bounds_.y, second_w, bounds_.h});
        }
    }
    else
    {
        // Top / Bottom
        const float split_y  = split_position();
        float       first_h  = split_y - bounds_.y - half_splitter;
        float       second_y = split_y + half_splitter;
        float       second_h = bounds_.y + bounds_.h - second_y;

        first_h  = std::max(first_h, 0.0f);
        second_h = std::max(second_h, 0.0f);

        if (first_)
        {
            first_->compute_layout(Rect{bounds_.x, bounds_.y, bounds_.w, first_h});
        }
        if (second_)
        {
            second_->compute_layout(Rect{bounds_.x, second_y, bounds_.w, second_h});
        }
    }
}

Rect SplitPane::splitter_rect() const
{
    if (is_leaf())
    {
        return Rect{0, 0, 0, 0};
    }

    float half_splitter = SPLITTER_WIDTH * 0.5f;

    if (split_direction_ == SplitDirection::Horizontal)
    {
        const float split_x = split_position();
        return Rect{split_x - half_splitter, bounds_.y, SPLITTER_WIDTH, bounds_.h};
    }

    const float split_y = split_position();
    return Rect{bounds_.x, split_y - half_splitter, bounds_.w, SPLITTER_WIDTH};
}

void SplitPane::collect_leaves(std::vector<SplitPane*>& out)
{
    if (is_leaf())
    {
        out.push_back(this);
        return;
    }
    if (first_)
        first_->collect_leaves(out);
    if (second_)
        second_->collect_leaves(out);
}

void SplitPane::collect_leaves(std::vector<const SplitPane*>& out) const
{
    if (is_leaf())
    {
        out.push_back(this);
        return;
    }
    if (first_)
        first_->collect_leaves(out);
    if (second_)
        second_->collect_leaves(out);
}

SplitPane* SplitPane::find_by_figure(FigureId figure_index)
{
    if (is_leaf() && has_figure(figure_index))
    {
        return this;
    }
    if (first_)
    {
        if (auto* found = first_->find_by_figure(figure_index))
            return found;
    }
    if (second_)
    {
        if (auto* found = second_->find_by_figure(figure_index))
            return found;
    }
    return nullptr;
}

const SplitPane* SplitPane::find_by_figure(FigureId figure_index) const
{
    if (is_leaf() && has_figure(figure_index))
    {
        return this;
    }
    if (first_)
    {
        if (auto* found = first_->find_by_figure(figure_index))
            return found;
    }
    if (second_)
    {
        if (auto* found = second_->find_by_figure(figure_index))
            return found;
    }
    return nullptr;
}

SplitPane* SplitPane::find_at_point(float x, float y)
{
    if (is_leaf())
    {
        if (x >= bounds_.x && x < bounds_.x + bounds_.w && y >= bounds_.y
            && y < bounds_.y + bounds_.h)
        {
            return this;
        }
        return nullptr;
    }
    if (first_)
    {
        if (auto* found = first_->find_at_point(x, y))
            return found;
    }
    if (second_)
    {
        if (auto* found = second_->find_at_point(x, y))
            return found;
    }
    return nullptr;
}

SplitPane* SplitPane::find_by_id(PaneId target_id)
{
    if (id_ == target_id)
        return this;
    if (first_)
    {
        if (auto* found = first_->find_by_id(target_id))
            return found;
    }
    if (second_)
    {
        if (auto* found = second_->find_by_id(target_id))
            return found;
    }
    return nullptr;
}

size_t SplitPane::count_nodes() const
{
    size_t count = 1;
    if (first_)
        count += first_->count_nodes();
    if (second_)
        count += second_->count_nodes();
    return count;
}

size_t SplitPane::count_leaves() const
{
    if (is_leaf())
        return 1;
    size_t count = 0;
    if (first_)
        count += first_->count_leaves();
    if (second_)
        count += second_->count_leaves();
    return count;
}

std::string SplitPane::serialize() const
{
    std::ostringstream ss;
    ss << "{";
    ss << "\"id\":" << id_;
    ss << ",\"leaf\":" << (is_leaf() ? "true" : "false");

    if (is_leaf())
    {
        ss << ",\"figure\":" << figure_index_;
        if (!figure_indices_.empty())
        {
            ss << ",\"figures\":[";
            for (size_t i = 0; i < figure_indices_.size(); ++i)
            {
                if (i > 0)
                    ss << ",";
                ss << figure_indices_[i];
            }
            ss << "],\"active_local\":" << active_local_;
        }
    }
    else
    {
        ss << R"(,"dir":")" << (split_direction_ == SplitDirection::Horizontal ? "h" : "v") << "\"";
        ss << ",\"ratio\":" << split_ratio_;
        if (first_)
            ss << ",\"first\":" << first_->serialize();
        if (second_)
            ss << ",\"second\":" << second_->serialize();
    }
    ss << "}";
    return ss.str();
}

std::unique_ptr<SplitPane> SplitPane::deserialize(const std::string& data, int depth)
{
    // Minimal JSON parser for our known format
    if (data.empty() || data[0] != '{' || depth > MAX_DEPTH)
        return nullptr;

    auto find_value = [&](const std::string& key) -> std::string
    {
        auto pos = json_find_key(data, key);
        if (pos == std::string::npos)
            return "";
        pos = data.find(':', pos + key.size() + 2) + 1;
        // Skip whitespace
        while (pos < data.size() && data[pos] == ' ')
            ++pos;
        if (pos >= data.size())
            return "";

        if (data[pos] == '"')
        {
            // String value
            auto end = data.find('"', pos + 1);
            if (end == std::string::npos)
                return "";
            return data.substr(pos + 1, end - pos - 1);
        }
        if (data[pos] == '{')
        {
            // Object value — find matching brace
            int    depth = 0;
            size_t start = pos;
            for (size_t i = pos; i < data.size(); ++i)
            {
                if (data[i] == '{')
                    ++depth;
                else if (data[i] == '}')
                {
                    --depth;
                    if (depth == 0)
                        return data.substr(start, i - start + 1);
                }
            }
            return "";
        }

        if (data[pos] == '[')
        {
            int    depth = 0;
            size_t start = pos;
            for (size_t i = pos; i < data.size(); ++i)
            {
                if (data[i] == '[')
                    ++depth;
                else if (data[i] == ']')
                {
                    --depth;
                    if (depth == 0)
                        return data.substr(start, i - start + 1);
                }
            }
            return "";
        }

        // Number or bool
        auto end = data.find_first_of(",}", pos);
        if (end == std::string::npos)
            return "";
        return data.substr(pos, end - pos);
    };

    bool is_leaf = (find_value("leaf") == "true");

    if (is_leaf)
    {
        FigureId    fig_idx = 0;
        std::string fig_str = find_value("figure");
        if (!fig_str.empty() && !parse_number(fig_str, fig_idx))
            return nullptr;
        auto        pane     = std::make_unique<SplitPane>(fig_idx);
        std::string figs_str = find_value("figures");
        if (figs_str.size() >= 2 && figs_str.front() == '[' && figs_str.back() == ']')
        {
            std::vector<FigureId> parsed_figs;
            std::istringstream    iss(figs_str.substr(1, figs_str.size() - 2));
            std::string           item;
            while (std::getline(iss, item, ','))
            {
                if (item.empty())
                    continue;
                if (!parse_number(item, parsed_figs.emplace_back()))
                    return nullptr;
            }
            if (!parsed_figs.empty())
            {
                pane = std::make_unique<SplitPane>(parsed_figs[0]);
                for (size_t i = 1; i < parsed_figs.size(); ++i)
                    pane->add_figure(parsed_figs[i]);
                std::string active_str = find_value("active_local");
                if (!active_str.empty())
                {
                    size_t active_idx = 0;
                    if (parse_number(active_str, active_idx) && active_idx < pane->figure_count())
                        pane->set_active_local_index(active_idx);
                }
                // The same figure, except in files up to 0.8.1: see
                // dock_arrange::restore_saved().
                if (!fig_str.empty())
                    pane->set_figure_index(fig_idx);
            }
        }
        return pane;
    }

    // Internal node
    std::string    dir_str = find_value("dir");
    SplitDirection dir = (dir_str == "v") ? SplitDirection::Vertical : SplitDirection::Horizontal;

    float       ratio     = 0.5f;
    std::string ratio_str = find_value("ratio");
    if (!ratio_str.empty())
    {
        // Not std::from_chars(): libc++ has none for float.
        std::istringstream in(ratio_str);
        in.imbue(std::locale::classic());
        if (!(in >> ratio) || !std::isfinite(ratio))
            return nullptr;
        ratio = std::clamp(ratio, MIN_RATIO, MAX_RATIO);
    }

    std::string first_str  = find_value("first");
    std::string second_str = find_value("second");

    auto first_child  = deserialize(first_str, depth + 1);
    auto second_child = deserialize(second_str, depth + 1);

    if (!first_child || !second_child)
        return nullptr;

    // Build internal node: create a dummy pane, then manually set children
    auto node              = std::make_unique<SplitPane>(INVALID_FIGURE_ID);
    node->split_direction_ = dir;
    node->split_ratio_     = ratio;
    node->figure_index_    = INVALID_FIGURE_ID;

    first_child->parent_  = node.get();
    second_child->parent_ = node.get();

    node->first_  = std::move(first_child);
    node->second_ = std::move(second_child);

    return node;
}

// ─── SplitViewManager ────────────────────────────────────────────────────────

SplitViewManager::SplitViewManager() : root_(std::make_unique<SplitPane>(0)) {}

SplitPane* SplitViewManager::split_pane(FigureId       figure_index,
                                        SplitDirection direction,
                                        FigureId       new_figure_index,
                                        float          ratio)
{
    std::lock_guard<std::mutex> lock(mutex_);

    if (!root_)
        return nullptr;

    // Check max panes
    if (root_->count_leaves() >= MAX_PANES)
        return nullptr;

    auto* pane = root_->find_by_figure(figure_index);
    if (!pane)
        return nullptr;

    auto* new_pane = pane->split(direction, new_figure_index, ratio);
    if (new_pane)
    {
        recompute_layout();
        if (on_split_)
            on_split_(new_pane);
    }
    return new_pane;
}

SplitPane* SplitViewManager::split_active(SplitDirection direction,
                                          FigureId       new_figure_index,
                                          float          ratio)
{
    return split_pane(active_figure_index_, direction, new_figure_index, ratio);
}

bool SplitViewManager::close_pane(FigureId figure_index)
{
    std::lock_guard<std::mutex> lock(mutex_);

    if (!root_)
        return false;

    // Can't close the last pane
    if (root_->is_leaf())
        return false;

    auto* pane = root_->find_by_figure(figure_index);
    if (!pane)
        return false;

    auto* parent = pane->parent();
    if (!parent)
    {
        // This is the root — can't close
        return false;
    }

    // Determine which child to keep
    bool keep_first = (parent->second() == pane);

    // Migrate all figures from the closed pane into the kept sibling's first leaf
    // so tabs are never silently orphaned in 3+ pane layouts.
    SplitPane* kept        = keep_first ? parent->first() : parent->second();
    SplitPane* kept_leaf   = nullptr;
    FigureId   kept_figure = INVALID_FIGURE_ID;
    if (kept && kept->is_leaf())
    {
        kept_leaf   = kept;
        kept_figure = kept->figure_index();
    }
    else if (kept)
    {
        std::vector<SplitPane*> leaves;
        kept->collect_leaves(leaves);
        if (!leaves.empty())
        {
            kept_leaf   = leaves[0];
            kept_figure = kept_leaf->figure_index();
        }
    }
    if (kept_leaf)
    {
        const size_t preserved_local = kept_leaf->active_local_index();
        for (FigureId fid : pane->figure_indices())
            kept_leaf->add_figure(fid);
        if (preserved_local < kept_leaf->figure_count())
            kept_leaf->set_active_local_index(preserved_local);
        kept_figure = kept_leaf->figure_index();
    }

    if (on_unsplit_)
        on_unsplit_(pane);

    parent->unsplit(keep_first);

    // Update active figure if the closed pane was active
    if (active_figure_index_ == figure_index && kept_figure != INVALID_FIGURE_ID)
    {
        active_figure_index_ = kept_figure;
        if (on_active_changed_)
            on_active_changed_(active_figure_index_);
    }

    recompute_layout();
    return true;
}

void SplitViewManager::unsplit_all()
{
    std::lock_guard<std::mutex> lock(mutex_);

    size_t fig = active_figure_index_;
    root_      = std::make_unique<SplitPane>(fig);
    recompute_layout();
}

FigureId SplitViewManager::active_figure_index() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return active_figure_index_;
}

void SplitViewManager::set_active_figure_index(FigureId idx)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (root_)
    {
        if (auto* pane = root_->find_by_figure(idx))
        {
            const auto& figs = pane->figure_indices();
            for (size_t i = 0; i < figs.size(); ++i)
            {
                if (figs[i] == idx)
                {
                    pane->set_active_local_index(i);
                    break;
                }
            }
        }
    }
    if (idx != active_figure_index_)
    {
        if (root_ && root_->find_by_figure(active_figure_index_))
            last_active_in_pane_ = active_figure_index_;
        active_figure_index_ = idx;
        if (on_active_changed_)
            on_active_changed_(idx);
    }
}

bool SplitViewManager::focus_adjacent_pane(int delta)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!root_ || root_->is_leaf())
        return false;
    std::vector<SplitPane*> leaves;
    root_->collect_leaves(leaves);
    if (leaves.size() < 2)
        return false;
    size_t cur = 0;
    for (size_t i = 0; i < leaves.size(); ++i)
    {
        if (leaves[i]->has_figure(active_figure_index_))
        {
            cur = i;
            break;
        }
    }
    const int n    = static_cast<int>(leaves.size());
    int       next = (static_cast<int>(cur) + delta) % n;
    if (next < 0)
        next += n;
    const FigureId next_fig = leaves[static_cast<size_t>(next)]->figure_index();
    if (next_fig == active_figure_index_)
        return false;
    active_figure_index_ = next_fig;
    if (on_active_changed_)
        on_active_changed_(active_figure_index_);
    return true;
}

SplitPane* SplitViewManager::active_pane()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!root_)
        return nullptr;
    return root_->find_by_figure(active_figure_index_);
}

SplitPane* SplitViewManager::pane_for_new_figure()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!root_)
        return nullptr;
    for (const FigureId id : {active_figure_index_, last_active_in_pane_})
        if (SplitPane* pane = root_->find_by_figure(id))
            return pane;
    std::vector<SplitPane*> leaves;
    root_->collect_leaves(leaves);
    return leaves.empty() ? nullptr : leaves.front();
}

const SplitPane* SplitViewManager::active_pane() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!root_)
        return nullptr;
    return root_->find_by_figure(active_figure_index_);
}

void SplitViewManager::update_layout(const Rect& canvas_bounds)
{
    std::lock_guard<std::mutex> lock(mutex_);
    canvas_bounds_ = canvas_bounds;
    if (root_)
    {
        root_->set_ui_scale(ui_scale_);
        root_->compute_layout(canvas_bounds);
    }
}

bool SplitViewManager::is_split() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return root_ && root_->is_split();
}

size_t SplitViewManager::pane_count() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return root_ ? root_->count_leaves() : 0;
}

std::vector<SplitPane*> SplitViewManager::all_panes()
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<SplitPane*>     result;
    if (root_)
        root_->collect_leaves(result);
    return result;
}

std::vector<const SplitPane*> SplitViewManager::all_panes() const
{
    std::lock_guard<std::mutex>   lock(mutex_);
    std::vector<const SplitPane*> result;
    if (root_)
        root_->collect_leaves(result);
    return result;
}

SplitPane* SplitViewManager::pane_at_point(float x, float y)
{
    std::lock_guard<std::mutex> lock(mutex_);
    return root_ ? root_->find_at_point(x, y) : nullptr;
}

SplitPane* SplitViewManager::pane_for_figure(FigureId figure_index)
{
    std::lock_guard<std::mutex> lock(mutex_);
    return root_ ? root_->find_by_figure(figure_index) : nullptr;
}

bool SplitViewManager::is_figure_visible(FigureId figure_index) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return root_ && root_->find_by_figure(figure_index) != nullptr;
}

SplitPane* SplitViewManager::splitter_at_point(float x, float y)
{
    std::lock_guard<std::mutex> lock(mutex_);
    return find_splitter_recursive(root_.get(), x, y);
}

SplitPane* SplitViewManager::find_splitter_recursive(SplitPane* node, float x, float y)
{
    if (!node || node->is_leaf())
        return nullptr;

    Rect            sr  = node->splitter_rect();
    constexpr float pad = 3.0f;   // 12 px hit slop around the 6 px visual bar
    if (node->split_direction() == SplitDirection::Horizontal)
    {
        sr.x -= pad;
        sr.w += pad * 2.0f;
    }
    else
    {
        sr.y -= pad;
        sr.h += pad * 2.0f;
    }
    if (x >= sr.x && x < sr.x + sr.w && y >= sr.y && y < sr.y + sr.h)
    {
        return node;
    }

    // Check children (they may have their own splitters)
    if (auto* found = find_splitter_recursive(node->first(), x, y))
        return found;
    if (auto* found = find_splitter_recursive(node->second(), x, y))
        return found;
    return nullptr;
}

void SplitViewManager::begin_splitter_drag(SplitPane* splitter_pane, float mouse_pos)
{
    std::lock_guard<std::mutex> lock(mutex_);
    dragging_splitter_ = splitter_pane ? splitter_pane->id() : 0;
    drag_start_pos_    = mouse_pos;
    drag_start_ratio_  = splitter_pane ? splitter_pane->split_ratio() : 0.5f;
}

SplitPane* SplitViewManager::dragging_splitter() const
{
    SplitPane* node = root_ && dragging_splitter_ ? root_->find_by_id(dragging_splitter_) : nullptr;
    return node && node->is_split() ? node : nullptr;
}

void SplitViewManager::update_splitter_drag(float mouse_pos)
{
    std::lock_guard<std::mutex> lock(mutex_);
    SplitPane*                  splitter = dragging_splitter();
    if (!splitter)
        return;

    Rect  b     = splitter->bounds();
    float delta = mouse_pos - drag_start_pos_;

    float total_size = NAN;
    if (splitter->split_direction() == SplitDirection::Horizontal)
    {
        total_size = b.w;
    }
    else
    {
        total_size = b.h;
    }

    if (total_size < 1.0f)
        return;

    float delta_ratio = delta / total_size;
    float new_ratio   = drag_start_ratio_ + delta_ratio;

    // Enforce minimum pane sizes (guard lo > hi on narrow <200 px splits)
    float min_ratio = SplitPane::MIN_PANE_SIZE / total_size;
    float max_ratio = 1.0f - min_ratio;
    float lo        = std::max(SplitPane::MIN_RATIO, min_ratio);
    float hi        = std::min(SplitPane::MAX_RATIO, max_ratio);
    new_ratio       = (lo > hi) ? 0.5f : std::clamp(new_ratio, lo, hi);

    splitter->set_split_ratio(new_ratio);
    recompute_layout();
}

void SplitViewManager::end_splitter_drag()
{
    std::lock_guard<std::mutex> lock(mutex_);
    dragging_splitter_ = 0;
}

std::string SplitViewManager::serialize() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::ostringstream          ss;
    ss << "{\"active\":" << active_figure_index_;
    if (root_)
    {
        ss << ",\"root\":" << root_->serialize();
    }
    ss << "}";
    return ss.str();
}

bool SplitViewManager::deserialize(const std::string& data)
{
    std::lock_guard<std::mutex> lock(mutex_);

    if (data.empty())
        return false;

    // Find active figure index (applied only if the layout is accepted)
    bool     has_active    = false;
    FigureId parsed_active = active_figure_index_;
    auto     active_pos    = data.find("\"active\":");
    if (active_pos != std::string::npos)
    {
        active_pos += 9;
        auto end = data.find_first_of(",}", active_pos);
        if (end != std::string::npos)
        {
            has_active = parse_number(std::string_view(data).substr(active_pos, end - active_pos),
                                      parsed_active);
        }
    }

    // Find root object
    auto root_pos = data.find("\"root\":");
    if (root_pos != std::string::npos)
    {
        root_pos += 7;
        // Find matching brace
        int    depth = 0;
        size_t start = root_pos;
        for (size_t i = root_pos; i < data.size(); ++i)
        {
            if (data[i] == '{')
                ++depth;
            else if (data[i] == '}')
            {
                --depth;
                if (depth == 0)
                {
                    auto root_data = data.substr(start, i - start + 1);
                    auto new_root  = SplitPane::deserialize(root_data);
                    // Enforce the same pane limit as split_pane(): reject a
                    // layout with more leaves than MAX_PANES.
                    if (new_root && new_root->count_leaves() <= MAX_PANES)
                    {
                        if (has_active)
                            active_figure_index_ = parsed_active;
                        root_ = std::move(new_root);
                        recompute_layout();
                        return true;
                    }
                    return false;
                }
            }
        }
    }

    return false;
}

void SplitViewManager::recompute_layout()
{
    if (root_ && canvas_bounds_.w > 0.0f && canvas_bounds_.h > 0.0f)
    {
        root_->set_ui_scale(ui_scale_);
        root_->compute_layout(canvas_bounds_);
    }
}

}   // namespace spectra
