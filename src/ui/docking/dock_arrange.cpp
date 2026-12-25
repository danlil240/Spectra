#include "dock_arrange.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace spectra::dock_arrange
{

namespace
{

std::shared_ptr<const Node> capture_node(const SplitPane& pane)
{
    auto n  = std::make_shared<Node>();
    n->leaf = pane.is_leaf();
    if (n->leaf)
    {
        n->figures = pane.figure_indices();
        n->active  = pane.figure_index();
    }
    else
    {
        n->direction = pane.split_direction();
        n->ratio     = pane.split_ratio();
        if (pane.first())
            n->first = capture_node(*pane.first());
        if (pane.second())
            n->second = capture_node(*pane.second());
    }
    return n;
}

bool same(const std::shared_ptr<const Node>& a, const std::shared_ptr<const Node>& b)
{
    if (!a || !b)
        return !a && !b;
    if (a->leaf != b->leaf)
        return false;
    if (a->leaf)
        return a->figures == b->figures && a->active == b->active;
    return a->direction == b->direction && std::abs(a->ratio - b->ratio) < 1e-4f
           && same(a->first, b->first) && same(a->second, b->second);
}

void set_pane_figures(SplitPane& pane, const std::vector<FigureId>& figures, FigureId active)
{
    while (pane.figure_count() > 0)
        pane.remove_figure(pane.figure_indices().back());
    for (FigureId id : figures)
        pane.add_figure(id);
    for (size_t i = 0; i < pane.figure_indices().size(); ++i)
    {
        if (pane.figure_indices()[i] == active)
        {
            pane.set_active_local_index(i);
            break;
        }
    }
}

// @p left: the figures without a tab so far.
void build(const Node& n, SplitPane& pane, std::vector<FigureId>& left)
{
    if (n.leaf || !n.first || !n.second)
    {
        std::vector<FigureId> keep;
        for (FigureId id : n.figures)
            if (std::erase(left, id) > 0)
                keep.push_back(id);
        set_pane_figures(pane, keep, n.active);
        return;
    }
    pane.split(n.direction, INVALID_FIGURE_ID, n.ratio);
    if (!pane.first() || !pane.second())
        return;
    build(*n.first, *pane.first(), left);
    build(*n.second, *pane.second(), left);
}

// Close leaves that ended up without a figure.
void prune_empty(SplitPane& root)
{
    for (;;)
    {
        std::vector<SplitPane*> leaves;
        root.collect_leaves(leaves);
        SplitPane* empty = nullptr;
        for (SplitPane* leaf : leaves)
        {
            if (leaf->figure_count() == 0 && leaf->parent())
            {
                empty = leaf;
                break;
            }
        }
        if (!empty)
            return;
        SplitPane* parent = empty->parent();
        parent->unsplit(parent->second() == empty);
    }
}

// Screen cells a subtree spans along `dir` when every leaf has equal size.
int cells(const SplitPane& pane, SplitDirection dir)
{
    if (pane.is_leaf() || !pane.first() || !pane.second())
        return 1;
    const int a = cells(*pane.first(), dir);
    const int b = cells(*pane.second(), dir);
    return pane.split_direction() == dir ? a + b : std::max(a, b);
}

bool equalize_node(SplitPane& pane)
{
    if (pane.is_leaf() || !pane.first() || !pane.second())
        return false;
    const int   a       = cells(*pane.first(), pane.split_direction());
    const int   b       = cells(*pane.second(), pane.split_direction());
    const float ratio   = static_cast<float>(a) / static_cast<float>(a + b);
    bool        changed = std::abs(pane.split_ratio() - ratio) > 1e-4f;
    pane.set_split_ratio(ratio);
    changed = equalize_node(*pane.first()) || changed;
    changed = equalize_node(*pane.second()) || changed;
    return changed;
}

std::shared_ptr<const Node> leaf_node(std::vector<FigureId> figures, FigureId active)
{
    auto n     = std::make_shared<Node>();
    n->figures = std::move(figures);
    n->active  = std::find(n->figures.begin(), n->figures.end(), active) != n->figures.end()
                     ? active
                     : (n->figures.empty() ? INVALID_FIGURE_ID : n->figures.front());
    return n;
}

// `cells` side by side (or stacked) with equal sizes: a right-leaning chain
// whose k-th split gives its first child 1 / (remaining) of the space.
std::shared_ptr<const Node> chain(std::vector<std::shared_ptr<const Node>> cells_in,
                                  SplitDirection                           dir)
{
    if (cells_in.empty())
        return nullptr;
    std::shared_ptr<const Node> tail = cells_in.back();
    for (size_t i = cells_in.size() - 1; i-- > 0;)
    {
        auto n       = std::make_shared<Node>();
        n->leaf      = false;
        n->direction = dir;
        n->ratio     = 1.0f / static_cast<float>(cells_in.size() - i);
        n->first     = cells_in[i];
        n->second    = tail;
        tail         = n;
    }
    return tail;
}

}   // namespace

bool Snapshot::operator==(const Snapshot& other) const
{
    return active == other.active && same(root, other.root);
}

Snapshot capture(const DockSystem& dock)
{
    Snapshot snap;
    snap.active = dock.active_figure_index();
    if (const SplitPane* root = dock.split_view().root())
        snap.root = capture_node(*root);
    return snap;
}

void restore(DockSystem& dock, const Snapshot& snap, const std::vector<FigureId>& existing)
{
    auto& sv = dock.split_view();
    sv.unsplit_all();
    SplitPane* root = sv.root();
    if (!root)
        return;
    std::vector<FigureId> left = existing;
    if (snap.root)
        build(*snap.root, *root, left);
    prune_empty(*root);

    std::vector<SplitPane*> leaves;
    root->collect_leaves(leaves);

    // Figures the snapshot does not know go to the active pane.
    FigureId active = snap.active;
    if (std::find(existing.begin(), existing.end(), active) == existing.end())
        active = INVALID_FIGURE_ID;
    SplitPane* home = active != INVALID_FIGURE_ID ? root->find_by_figure(active) : nullptr;
    if (!home && !leaves.empty())
        home = leaves.front();
    if (home)
    {
        const FigureId shown = home->figure_index();
        for (FigureId id : existing)
        {
            bool listed = false;
            for (SplitPane* leaf : leaves)
                listed = listed || leaf->has_figure(id);
            if (!listed)
                home->add_figure(id);
        }
        // add_figure() activates what it adds: keep the tab that was shown.
        if (shown != INVALID_FIGURE_ID)
            for (size_t i = 0; i < home->figure_indices().size(); ++i)
                if (home->figure_indices()[i] == shown)
                    home->set_active_local_index(i);
        if (active == INVALID_FIGURE_ID)
            active = home->figure_index();
    }
    if (active != INVALID_FIGURE_ID)
    {
        if (SplitPane* pane = root->find_by_figure(active))
            for (size_t i = 0; i < pane->figure_indices().size(); ++i)
                if (pane->figure_indices()[i] == active)
                    pane->set_active_local_index(i);
        dock.set_active_figure_index(active);
    }
    dock.update_layout(sv.canvas_bounds());
    dock.notify_layout_changed();
}

bool restore_saved(DockSystem& dock, const std::string& state, const std::vector<FigureId>& figures)
{
    DockSystem saved;
    if (!saved.deserialize(state))
        return false;
    const std::vector<SplitPane*> panes = saved.split_view().all_panes();

    // names[i] is the number that the tab lists have for figure i: i itself.
    // Files up to 0.8.1 have figure ids there, of the session that wrote them;
    // only the shown tab of a pane has its position too.  The figures were in
    // the order of the tabs (0.8.1) or of their ids (before): take the one
    // that gives every shown tab its position.
    std::vector<FigureId> names(figures.size());
    std::iota(names.begin(), names.end(), FigureId{0});
    const auto fits = [&]()
    {
        return std::all_of(
            panes.begin(),
            panes.end(),
            [&](const SplitPane* p)
            {
                const FigureId i = p->figure_index();
                return i >= figures.size()
                       || (i < names.size()
                           && names[i] == p->figure_indices()[p->active_local_index()]);
            });
    };
    if (!fits())
    {
        names.clear();
        for (const SplitPane* p : panes)
            names.insert(names.end(), p->figure_indices().begin(), p->figure_indices().end());
        if (!fits())
            std::sort(names.begin(), names.end());
        if (!fits())
            names.clear();   // the shown tabs only
    }

    const auto figure_at = [&figures](FigureId i)
    { return i < figures.size() ? figures[i] : INVALID_FIGURE_ID; };
    for (SplitPane* p : panes)
    {
        const FigureId        shown = figure_at(p->figure_index());
        std::vector<FigureId> tabs;
        for (FigureId name : p->figure_indices())
        {
            const auto it = std::find(names.begin(), names.end(), name);
            if (it != names.end())
                tabs.push_back(figure_at(static_cast<FigureId>(it - names.begin())));
        }
        if (tabs.empty())
            tabs.push_back(shown);
        set_pane_figures(*p, tabs, shown);
    }
    Snapshot snap                = capture(saved);
    snap.active                  = figure_at(snap.active);
    std::vector<FigureId> loaded = figures;
    std::erase(loaded, INVALID_FIGURE_ID);
    restore(dock, snap, loaded);
    return true;
}

Snapshot make_layout(const std::vector<FigureId>& figures, Mode mode, FigureId active)
{
    Snapshot snap;
    snap.active = std::find(figures.begin(), figures.end(), active) != figures.end()
                      ? active
                      : (figures.empty() ? INVALID_FIGURE_ID : figures.front());
    if (figures.empty())
        return snap;

    // One pane per figure up to the pane limit; the rest share the last pane.
    const size_t panes = std::min(figures.size(), SplitViewManager::MAX_PANES);
    std::vector<std::shared_ptr<const Node>> cells_out;
    for (size_t i = 0; i < panes; ++i)
    {
        std::vector<FigureId> tabs{figures[i]};
        if (i + 1 == panes)
            tabs.insert(tabs.end(),
                        figures.begin() + static_cast<std::ptrdiff_t>(panes),
                        figures.end());
        cells_out.push_back(leaf_node(std::move(tabs), snap.active));
    }

    if (mode == Mode::SideBySide)
    {
        snap.root = chain(std::move(cells_out), SplitDirection::Horizontal);
    }
    else if (mode == Mode::Stacked)
    {
        snap.root = chain(std::move(cells_out), SplitDirection::Vertical);
    }
    else
    {
        const size_t cols = static_cast<size_t>(std::ceil(std::sqrt(static_cast<double>(panes))));
        std::vector<std::shared_ptr<const Node>> rows;
        for (size_t start = 0; start < panes; start += cols)
        {
            const size_t end = std::min(panes, start + cols);
            rows.push_back(chain({cells_out.begin() + static_cast<std::ptrdiff_t>(start),
                                  cells_out.begin() + static_cast<std::ptrdiff_t>(end)},
                                 SplitDirection::Horizontal));
        }
        snap.root = chain(std::move(rows), SplitDirection::Vertical);
    }
    return snap;
}

bool arrange(DockSystem& dock, const std::vector<FigureId>& figures, Mode mode, FigureId active)
{
    if (figures.size() < 2)
        return false;
    restore(dock, make_layout(figures, mode, active), figures);
    return true;
}

bool equalize(DockSystem& dock)
{
    auto&      sv   = dock.split_view();
    SplitPane* root = sv.root();
    if (!root || root->is_leaf())
        return false;
    const bool changed = equalize_node(*root);
    dock.update_layout(sv.canvas_bounds());
    if (changed)
        dock.notify_layout_changed();
    return changed;
}

bool close_pane_keep_tabs(DockSystem& dock, FigureId figure)
{
    auto&      sv   = dock.split_view();
    SplitPane* root = sv.root();
    if (!root || root->is_leaf())
        return false;
    SplitPane* pane = root->find_by_figure(figure);
    if (!pane || !pane->parent())
        return false;
    const std::vector<FigureId> tabs   = pane->figure_indices();
    SplitPane*                  parent = pane->parent();
    SplitPane* sibling = parent->first() == pane ? parent->second() : parent->first();
    // The neighbour that takes the tabs: the sibling, or its nearest leaf.
    FigureId neighbour = INVALID_FIGURE_ID;
    if (sibling)
    {
        std::vector<SplitPane*> leaves;
        sibling->collect_leaves(leaves);
        if (!leaves.empty())
            neighbour = (parent->first() == pane ? leaves.front() : leaves.back())->figure_index();
    }
    if (!dock.close_split(figure))
        return false;
    if (SplitPane* target = sv.root() ? sv.root()->find_by_figure(neighbour) : nullptr)
    {
        const FigureId shown = target->figure_index();
        for (FigureId id : tabs)
            target->add_figure(id);
        for (size_t i = 0; i < target->figure_indices().size(); ++i)
            if (target->figure_indices()[i] == shown)
                target->set_active_local_index(i);
        dock.set_active_figure_index(shown);
    }
    dock.notify_layout_changed();
    return true;
}

const char* splitter_action_label(const SplitPane& splitter, SplitterAction action)
{
    const bool side_by_side = splitter.split_direction() == SplitDirection::Horizontal;
    switch (action)
    {
        case SplitterAction::Equalize:
            return "Equal Sizes";
        case SplitterAction::Swap:
            return "Swap Panes";
        case SplitterAction::CloseFirst:
            return side_by_side ? "Close Left Pane" : "Close Top Pane";
        case SplitterAction::CloseSecond:
            return side_by_side ? "Close Right Pane" : "Close Bottom Pane";
    }
    return "";
}

bool splitter_action_available(const SplitPane& splitter, SplitterAction action)
{
    if (splitter.is_leaf() || !splitter.first() || !splitter.second())
        return false;
    switch (action)
    {
        case SplitterAction::Equalize:
            return std::abs(splitter.split_ratio() - 0.5f) > 1e-4f;
        case SplitterAction::Swap:
            return true;
        case SplitterAction::CloseFirst:
            return splitter.first()->is_leaf()
                   && splitter.first()->figure_index() != INVALID_FIGURE_ID;
        case SplitterAction::CloseSecond:
            return splitter.second()->is_leaf()
                   && splitter.second()->figure_index() != INVALID_FIGURE_ID;
    }
    return false;
}

bool apply_splitter_action(DockSystem& dock, SplitPane& splitter, SplitterAction action)
{
    if (!splitter_action_available(splitter, action))
        return false;
    switch (action)
    {
        case SplitterAction::Equalize:
            splitter.set_split_ratio(0.5f);
            break;
        case SplitterAction::Swap:
        {
            // Swap the subtrees by swapping each side's contents; inner
            // splits keep their shape (mirror of the two halves).
            SplitPane* a = splitter.first();
            SplitPane* b = splitter.second();
            if (a->is_leaf() && b->is_leaf())
                a->swap_contents(*b);
            else
                splitter.swap_children();
            break;
        }
        case SplitterAction::CloseFirst:
            return close_pane_keep_tabs(dock, splitter.first()->figure_index());
        case SplitterAction::CloseSecond:
            return close_pane_keep_tabs(dock, splitter.second()->figure_index());
    }
    dock.update_layout(dock.split_view().canvas_bounds());
    dock.notify_layout_changed();
    return true;
}

}   // namespace spectra::dock_arrange
