#ifdef SPECTRA_USE_IMGUI

    #include "imgui_integration_internal.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/workspace/document_session.hpp"

    #include <format>
    #include <unordered_set>

    #include "core/bidi.hpp"
    #include "core/figure_layout.hpp"
    #include "ui/figures/subplot_ops.hpp"
    #include "ui/figures/tab_title_fit.hpp"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/overlay/live_status.hpp"
    #include "ui/theme/theme_imgui.hpp"
    #include <spectra/window_defaults.hpp>

namespace spectra
{

// ─── Per-pane tab headers ────────────────────────────────────────────────────
// Draws a compact tab bar above each split pane leaf. Supports:
//  - Click to switch active figure within a pane
//  - Drag tabs between panes (cross-pane drag)
//  - Smooth animated tab positions and drag ghost

void ImGuiIntegration::draw_pane_tab_headers()
{
    if (!dock_system_)
        return;

    // Draw pane tab headers into per-pane ImGui windows so that ImGui's own
    // window z-ordering naturally puts popups (menus, context menus) above
    // the tab headers.  Previously we used GetForegroundDrawList() which
    // renders above ALL windows including popups — causing the z-order bug.

    auto&  theme = ui::theme();
    float  dt    = ImGui::GetIO().DeltaTime;
    ImVec2 mouse = ImGui::GetMousePos();
    // Where the strip is hovered and clicked: nowhere while a menu, popup or
    // dialog covers it.
    const ImVec2 hit = ui::canvas_has_pointer() ? mouse : ImVec2(-FLT_MAX, -FLT_MAX);

    const float     scale          = theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f;
    const float     TAB_H          = SplitPane::PANE_TAB_HEIGHT * scale;
    const float     TAB_PAD        = 8.0f * scale;
    const float     TAB_MIN_W      = 60.0f * scale;
    const float     TAB_MAX_W      = 150.0f * scale;
    const float     CLOSE_SZ       = 12.0f * scale;
    const float     ADD_BTN_W      = 22.0f * scale;
    constexpr float ANIM_SPEED     = 14.0f;
    constexpr float DRAG_THRESHOLD = 5.0f;

    auto panes = dock_system_->split_view().all_panes();
    (void)dock_system_->active_figure_index();   // Available if needed

    // Helper: get figure title
    auto fig_title = [&](size_t fig_idx) -> std::string
    {
        if (get_figure_title_)
            return get_figure_title_(fig_idx);
        return default_figure_title(fig_idx + 1);
    };

    // Tab layout of one pane header.  Tabs take their natural width (title +
    // padding, clamped) and are compressed evenly when they would run past
    // the header; the active tab keeps its natural width so its title stays
    // readable.  The "+" button always has room.  Once the tabs are
    // compressed a "v" button at the right end lists every tab of the pane,
    // and when they would get narrower than TAB_FIT_MIN_W only a run of tabs
    // around the active one is shown (width 0 = hidden, reachable from the
    // list).
    const float TAB_FIT_MIN_W  = 80.0f * scale;
    const float OVERFLOW_BTN_W = 22.0f * scale;
    // The button also has the number of hidden tabs.
    auto overflow_button_w = [&](const SplitPane& pane)
    { return OVERFLOW_BTN_W + ImGui::CalcTextSize(std::to_string(pane.figure_count()).c_str()).x; };
    auto tab_widths = [&](const SplitPane& pane, float header_w)
    {
        const auto&        figs = pane.figure_indices();
        std::vector<float> natural(figs.size());
        for (size_t i = 0; i < figs.size(); ++i)
        {
            const ImVec2 tsz = ImGui::CalcTextSize(fig_title(figs[i]).c_str());
            natural[i]       = std::clamp(tsz.x + TAB_PAD * 2 + CLOSE_SZ, TAB_MIN_W, TAB_MAX_W);
        }
        const float avail = header_w - 2.0f - (ADD_BTN_W + 12.0f);
        return ui::layout_tab_strip(std::move(natural),
                                    pane.active_local_index(),
                                    avail,
                                    avail - (overflow_button_w(pane) + 4.0f),
                                    TAB_FIT_MIN_W,
                                    1.0f,
                                    &pane_tab_scroll_[pane.id()]);
    };

    // Helper: ImU32 from theme color
    auto to_col = [](const ui::Color& c, float a = -1.0f) -> ImU32
    {
        float alpha = a >= 0.0f ? a : c.a;
        return IM_COL32(uint8_t(c.r * 255),
                        uint8_t(c.g * 255),
                        uint8_t(c.b * 255),
                        uint8_t(alpha * 255));
    };

    // ── Phase 1: Compute tab layouts per pane ────────────────────────────

    struct TabRect
    {
        size_t figure_index;
        float  x, y, w, h;
        bool   is_active;
        bool   is_hovered;
    };

    struct PaneHeader
    {
        SplitPane*           pane;
        Rect                 header_rect;
        std::vector<TabRect> tabs;
        Rect                 add_button_rect{};
        bool                 show_add_button = false;
        Rect                 overflow_rect{};
        bool                 show_overflow = false;
        size_t               hidden        = 0;       // tabs that are only in the list
        float                gap_x         = -1.0f;   // where a dragged tab goes
    };

    std::vector<PaneHeader> headers;
    // Tab animation keys used this frame; the rest (closed panes / figures)
    // are dropped after phase 1 so the map does not grow with churn.
    std::unordered_set<PaneTabAnimKey, PaneTabAnimKeyHash> live_anims;
    headers.reserve(panes.size());

    // Compute insertion gap: when dragging a tab over a pane header,
    // determine which position the tab would be inserted at
    constexpr float GAP_WIDTH         = 60.0f;   // Width of the insertion gap
    bool            has_active_gap    = false;
    uint32_t        gap_pane_id       = 0;
    size_t          gap_insert_before = SIZE_MAX;   // Local index of the tab behind the gap
    bool            over_strip        = false;

    if (pane_tab_drag_.dragging && pane_tab_drag_.dragged_figure_index != INVALID_FIGURE_ID)
    {
        for (auto* pane_const : panes)
        {
            auto* pane = const_cast<SplitPane*>(pane_const);
            if (!pane->is_leaf())
                continue;
            Rect b = pane->bounds();
            Rect hr{b.x, b.y, b.w, TAB_H};
            if (mouse.x >= hr.x && mouse.x < hr.x + hr.w
                && mouse.y >= hr.y - DockSystem::TAB_STRIP_MARGIN
                && mouse.y < hr.y + hr.h + DockSystem::TAB_STRIP_MARGIN)
            {
                // Mouse is over this pane's header — compute insertion index
                if (pane->id() != pane_tab_drag_.source_pane_id || pane->figure_count() > 1)
                {
                    const auto& figs = pane->figure_indices();
                    const auto  it =
                        std::find(figs.begin(), figs.end(), pane_tab_drag_.dragged_figure_index);
                    const size_t dragged =
                        it == figs.end() ? SIZE_MAX : static_cast<size_t>(it - figs.begin());
                    const auto drop = ui::tab_drop_at(tab_widths(*pane, hr.w).widths,
                                                      hr.x + 2.0f,
                                                      mouse.x,
                                                      dragged);
                    over_strip      = true;
                    // No gap at the place the tab already has.
                    has_active_gap                  = drop.moves;
                    gap_pane_id                     = pane->id();
                    gap_insert_before               = drop.before;
                    pane_tab_drag_.hover_pane_id    = pane->id();
                    pane_tab_drag_.hover_insert_idx = drop.slot;
                }
                break;
            }
        }
    }
    if (!over_strip && pane_tab_drag_.dragging)
    {
        pane_tab_drag_.hover_pane_id    = 0;
        pane_tab_drag_.hover_insert_idx = SIZE_MAX;
    }

    // Update insertion gap animation
    float lerp_t_gap = std::min(1.0f, ANIM_SPEED * dt);
    if (has_active_gap)
    {
        insertion_gap_.target_pane_id    = gap_pane_id;
        insertion_gap_.insert_before_idx = gap_insert_before;
        insertion_gap_.target_gap        = GAP_WIDTH;
    }
    else
    {
        insertion_gap_.target_gap = 0.0f;
    }
    insertion_gap_.current_gap +=
        (insertion_gap_.target_gap - insertion_gap_.current_gap) * lerp_t_gap;
    pane_tabs_moving_ = std::abs(insertion_gap_.target_gap - insertion_gap_.current_gap) > 0.5f;
    if (insertion_gap_.current_gap < 0.5f && insertion_gap_.target_gap == 0.0f)
    {
        insertion_gap_.current_gap       = 0.0f;
        insertion_gap_.target_pane_id    = 0;
        insertion_gap_.insert_before_idx = SIZE_MAX;
    }

    for (auto* pane_const : panes)
    {
        auto* pane = const_cast<SplitPane*>(pane_const);
        if (!pane->is_leaf())
            continue;

        Rect b = pane->bounds();
        Rect hr{b.x, b.y, b.w, TAB_H};

        PaneHeader ph{};
        ph.pane        = pane;
        ph.header_rect = hr;

        const auto& figs   = pane->figure_indices();
        auto        layout = tab_widths(*pane, hr.w);
        // The wheel moves the shown run of tabs.
        if (layout.hidden > 0 && hit.x >= hr.x && hit.x < hr.x + hr.w && hit.y >= hr.y
            && hit.y < hr.y + hr.h && !pane_tab_drag_.dragging)
        {
            auto& scroll = pane_tab_scroll_[pane->id()];
            pane_tab_wheel_ -= ImGui::GetIO().MouseWheel + ImGui::GetIO().MouseWheelH;
            const float steps = std::trunc(pane_tab_wheel_);
            if (steps != 0.0f)
            {
                pane_tab_wheel_ -= steps;
                scroll.first =
                    static_cast<size_t>(std::clamp(static_cast<float>(scroll.first) + steps,
                                                   0.0f,
                                                   static_cast<float>(layout.hidden)));
                layout = tab_widths(*pane, hr.w);
            }
        }
        const auto& widths = layout.widths;
        float       cur_x  = hr.x + 2.0f;

        // Tabs slide only while a tab is dragged (the gap opening).  Any
        // other change of the layout (window or pane resized, tab closed) is
        // applied at once: a tab still on its way would be drawn under the
        // "+" button, which already sits at its final place.
        const bool animate_tabs = pane_tab_drag_.dragging || insertion_gap_.current_gap > 0.0f;

        // Check if this pane has an active insertion gap
        bool pane_has_gap =
            (insertion_gap_.current_gap > 0.1f && pane->id() == insertion_gap_.target_pane_id);

        for (size_t li = 0; li < figs.size(); ++li)
        {
            size_t      fig_idx = figs[li];
            const float tw      = widths[li];
            if (tw <= 0.0f)
                continue;   // hidden: listed in the overflow menu

            // Add insertion gap before this tab if needed
            if (pane_has_gap && li == insertion_gap_.insert_before_idx)
            {
                ph.gap_x = cur_x + insertion_gap_.current_gap * 0.5f;
                cur_x += insertion_gap_.current_gap;
            }

            // Animate position (keyed by pane+figure to avoid cross-pane interference)
            const PaneTabAnimKey anim_key{ph.pane->id(), fig_idx};
            live_anims.insert(anim_key);
            auto& anim    = pane_tab_anims_[anim_key];
            anim.target_x = cur_x;
            if (!animate_tabs || (anim.current_x == 0.0f && anim.target_x != 0.0f))
            {
                anim.current_x = anim.target_x;   // First frame / no drag: snap
            }
            float lerp_t = std::min(1.0f, ANIM_SPEED * dt);
            anim.current_x += (anim.target_x - anim.current_x) * lerp_t;

            float draw_x = anim.current_x;

            bool is_active_local = (li == pane->active_local_index());
            bool hovered =
                (hit.x >= draw_x && hit.x < draw_x + tw && hit.y >= hr.y && hit.y < hr.y + TAB_H);
            anim.target_opacity = hovered ? 1.0f : (is_active_local ? 0.72f : 0.0f);
            anim.opacity += (anim.target_opacity - anim.opacity) * lerp_t;
            pane_tabs_moving_ = pane_tabs_moving_ || std::abs(anim.target_x - anim.current_x) > 0.5f
                                || std::abs(anim.target_opacity - anim.opacity) > 0.01f;

            TabRect tr{};
            tr.figure_index = fig_idx;
            tr.x            = draw_x;
            tr.y            = hr.y;
            tr.w            = tw;
            tr.h            = TAB_H;
            tr.is_active    = is_active_local;
            tr.is_hovered   = hovered;
            ph.tabs.push_back(tr);

            cur_x += tw + 1.0f;
        }

        if (pane_has_gap && insertion_gap_.insert_before_idx >= figs.size())
            ph.gap_x = cur_x + insertion_gap_.current_gap * 0.5f;

        if (layout.overflow)
        {
            ph.show_overflow = true;
            ph.hidden        = layout.hidden;
            ph.overflow_rect = Rect{hr.x + hr.w - overflow_button_w(*pane) - 4.0f,
                                    hr.y + 4.0f,
                                    overflow_button_w(*pane),
                                    TAB_H - 8.0f};
        }
        // "+" follows the last tab; the layout above keeps room for it.
        const float add_w   = ADD_BTN_W;
        const float add_max = (layout.overflow ? ph.overflow_rect.x : hr.x + hr.w) - 4.0f - add_w;
        float       add_x   = figs.empty() ? (hr.x + 4.0f) : (cur_x + 4.0f);
        add_x               = std::min(add_x, add_max);
        if (add_x >= hr.x + 2.0f)
        {
            ph.show_add_button = true;
            ph.add_button_rect = Rect{add_x, hr.y + 4.0f, add_w, TAB_H - 8.0f};
        }

        headers.push_back(std::move(ph));
    }

    std::erase_if(pane_tab_anims_, [&](const auto& kv) { return live_anims.count(kv.first) == 0; });
    std::erase_if(pane_tab_scroll_,
                  [&](const auto& kv)
                  {
                      return std::none_of(headers.begin(),
                                          headers.end(),
                                          [&](const PaneHeader& ph)
                                          { return ph.pane->id() == kv.first; });
                  });

    // ── Phase 2: Draw + input handling via per-pane ImGui windows ───────
    // Each pane header is drawn inside its own ImGui window so that ImGui's
    // z-ordering naturally puts popups (menus) above these windows.

    pane_tab_hovered_ = false;

    ImGuiWindowFlags pane_win_flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollWithMouse
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus
        | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollbar
        | ImGuiWindowFlags_NoInputs;

    for (size_t header_slot = 0; header_slot < headers.size(); ++header_slot)
    {
        auto& ph = headers[header_slot];
        Rect  hr = ph.header_rect;

        // Create a tiny ImGui window covering this pane's tab header area.
        // Named by slot, not pane id: pane ids grow with every split and
        // ImGui never frees a window, so per-id names leak one window per
        // pane ever created.  The window is input-less and placed every
        // frame, so it carries no per-pane state.
        const std::string win_id = std::format("##pane_tab_{}", header_slot);
        ImGui::SetNextWindowPos(ImVec2(hr.x, hr.y));
        ImGui::SetNextWindowSize(ImVec2(hr.w, hr.h));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg,
                              ImVec4(0, 0, 0, 0));   // transparent — we draw bg ourselves

        if (!ImGui::Begin(win_id.c_str(), nullptr, pane_win_flags))
        {
            ImGui::End();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar(3);
            continue;
        }

        auto* draw_list = ImGui::GetWindowDrawList();

        // Draw header background and borders
        draw_list->AddRectFilled(ImVec2(hr.x, hr.y),
                                 ImVec2(hr.x + hr.w, hr.y + hr.h),
                                 to_col(theme.bg_secondary.lerp(theme.bg_primary, 0.12f)));
        draw_list->AddLine(ImVec2(hr.x, hr.y),
                           ImVec2(hr.x + hr.w, hr.y),
                           to_col(theme.border_subtle, 0.28f),
                           1.0f);
        draw_list->AddLine(ImVec2(hr.x, hr.y + hr.h - 1),
                           ImVec2(hr.x + hr.w, hr.y + hr.h - 1),
                           to_col(theme.border_default, 0.70f),
                           1.0f);
        if (insertion_gap_.target_gap > 0.0f && ph.gap_x >= 0.0f)
        {
            const float gap_x = ph.gap_x;
            draw_list->AddLine(ImVec2(gap_x, hr.y + 5.0f),
                               ImVec2(gap_x, hr.y + hr.h - 5.0f),
                               to_col(theme.accent_hover, 0.92f),
                               2.0f);
            draw_list->AddLine(ImVec2(gap_x, hr.y + 5.0f),
                               ImVec2(gap_x, hr.y + hr.h - 5.0f),
                               to_col(theme.accent_glow, 0.20f),
                               5.0f);
        }

        for (auto& tr : ph.tabs)
        {
            bool is_being_dragged =
                pane_tab_drag_.dragging && pane_tab_drag_.dragged_figure_index == tr.figure_index;

            // Skip drawing the tab in its original position if it's being dragged
            // cross-pane or if the tearoff preview card is active
            if (is_being_dragged && (pane_tab_drag_.cross_pane || pane_tab_drag_.preview_active))
                continue;

            // Tab background
            ImU32      bg         = 0;
            ImU32      border_col = 0;
            const bool is_focused_pane =
                (panes.size() <= 1)
                || (ph.pane->figure_index() == dock_system_->active_figure_index());
            const bool is_active_styled = tr.is_active;
            auto&      anim             = pane_tab_anims_[{ph.pane->id(), tr.figure_index}];
            float      motion_t         = std::clamp(anim.opacity, 0.0f, 1.0f);
            float      active_t =
                is_active_styled ? (is_focused_pane ? std::max(0.72f, motion_t) : 0.30f) : 0.0f;
            float hover_t = tr.is_hovered ? std::max(0.45f, motion_t) : motion_t * 0.45f;
            if (is_being_dragged)
            {
                bg         = to_col(theme.bg_elevated);
                border_col = to_col(theme.border_strong, 0.88f);
            }
            else if (is_active_styled && is_focused_pane)
            {
                bg = to_col(theme.bg_tertiary.lerp(theme.accent, 0.10f + active_t * 0.08f), 0.96f);
                border_col = to_col(theme.border_default, 0.92f);
            }
            else if (is_active_styled)
            {
                bg         = to_col(theme.bg_tertiary, 0.72f);
                border_col = to_col(theme.border_subtle, 0.65f);
            }
            else if (tr.is_hovered)
            {
                bg         = to_col(theme.bg_tertiary.lerp(theme.accent, 0.06f + hover_t * 0.06f),
                            0.72f + hover_t * 0.18f);
                border_col = to_col(theme.border_subtle, 0.68f + hover_t * 0.14f);
            }
            else
            {
                bg         = to_col(theme.bg_secondary.lerp(theme.bg_tertiary, 0.18f), 0.35f);
                border_col = to_col(theme.border_subtle, 0.20f);
            }

            float  lift    = active_t * 2.0f + hover_t * 0.7f;
            float  inset_y = 4.0f - active_t * 1.4f;
            ImVec2 tl(tr.x, tr.y + inset_y - lift);
            ImVec2 br(tr.x + tr.w, tr.y + tr.h - lift * 0.3f);
            if (is_active_styled || is_being_dragged)
            {
                draw_list->AddRectFilled(ImVec2(tl.x, tl.y + 1.0f),
                                         ImVec2(br.x, br.y + 3.0f),
                                         IM_COL32(0, 0, 0, 44),
                                         6.0f,
                                         ImDrawFlags_RoundCornersTop);
            }
            if (hover_t > 0.01f || active_t > 0.01f)
            {
                draw_list->AddRectFilled(
                    ImVec2(tl.x - 1.0f, tl.y - 1.0f),
                    ImVec2(br.x + 1.0f, br.y + 1.5f),
                    to_col(theme.accent_glow, 0.06f + hover_t * 0.04f + active_t * 0.08f),
                    6.0f,
                    ImDrawFlags_RoundCornersTop);
            }
            draw_list->AddRectFilled(tl, br, bg, 4.0f, ImDrawFlags_RoundCornersTop);
            draw_list->AddRect(tl, br, border_col, 4.0f, ImDrawFlags_RoundCornersTop);

            float underline_t = is_active_styled ? 1.0f : hover_t;
            if (underline_t > 0.01f)
            {
                float cx       = (tl.x + br.x) * 0.5f;
                float half_len = (tr.w - 10.0f) * (0.18f + underline_t * 0.82f) * 0.5f;
                draw_list->AddLine(ImVec2(cx - half_len, br.y - 1.0f),
                                   ImVec2(cx + half_len, br.y - 1.0f),
                                   to_col(is_active_styled ? theme.accent_hover : theme.accent,
                                          0.35f + underline_t * 0.65f),
                                   is_active_styled ? 2.5f : 1.5f);
            }

            // Title text.  A compressed tab shows "Fig…12" (head and the
            // figure number) and the whole title in a tooltip on hover.
            const std::string full_title = fig_title(tr.figure_index);
            const float       title_w    = tr.w - TAB_PAD - CLOSE_SZ - 2;
            const std::string title =
                ui::fit_tab_title(full_title,
                                  title_w,
                                  [](std::string_view s)
                                  { return ImGui::CalcTextSize(s.data(), s.data() + s.size()).x; });
            ImVec2 text_sz = ImGui::CalcTextSize(title.c_str());
            ImVec2 text_pos(tr.x + TAB_PAD, tr.y + (tr.h - text_sz.y) * 0.5f);

            if (tr.is_hovered && title != full_title)
                ui::widgets::tooltip(visual_order(full_title).c_str());
            draw_list->PushClipRect(ImVec2(tr.x, tr.y),
                                    ImVec2(tr.x + tr.w - CLOSE_SZ - 2, tr.y + tr.h),
                                    true);
            draw_list->AddText(
                text_pos,
                is_active_styled ? to_col(theme.text_primary) : to_col(theme.text_secondary),
                visual_order(title).c_str());
            draw_list->PopClipRect();

            // Unsaved changes: a dot where the close button sits until hovered.
            const bool tab_modified =
                document_ && document_->is_figure_modified(static_cast<FigureId>(tr.figure_index));
            if (tab_modified && !tr.is_hovered)
            {
                draw_list->AddCircleFilled(
                    ImVec2(tr.x + tr.w - CLOSE_SZ * 0.5f - 4.0f, tr.y + tr.h * 0.5f - lift * 0.2f),
                    3.5f,
                    to_col(theme.warning));
            }

            // Hide close X on narrow inactive tabs (<72 px) to prevent accidental closes
            const bool allow_close_btn = tr.is_active || tr.w >= 72.0f * scale;
            float      close_vis =
                allow_close_btn
                         ? (tr.is_hovered ? 1.0f : (tr.is_active && !tab_modified ? 0.24f : 0.0f))
                         : 0.0f;
            if (close_vis > 0.01f)
            {
                float cx = tr.x + tr.w - CLOSE_SZ * 0.5f - 4.0f;
                float cy = tr.y + tr.h * 0.5f - lift * 0.2f;
                float sz = 3.5f * scale;

                bool close_hovered = (std::abs(hit.x - cx) < CLOSE_SZ * 0.5f
                                      && std::abs(hit.y - cy) < CLOSE_SZ * 0.5f);
                if (close_hovered)
                {
                    draw_list->AddCircleFilled(ImVec2(cx, cy),
                                               CLOSE_SZ * 0.5f,
                                               to_col(theme.error, 0.18f));
                }
                ImU32 x_col = close_hovered
                                  ? to_col(theme.error)
                                  : to_col(theme.text_tertiary, 0.45f + close_vis * 0.40f);
                draw_list->AddLine(ImVec2(cx - sz, cy - sz), ImVec2(cx + sz, cy + sz), x_col, 1.5f);
                draw_list->AddLine(ImVec2(cx - sz, cy + sz), ImVec2(cx + sz, cy - sz), x_col, 1.5f);

                // A click is a press and a release on the x.
                if (close_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    pane_tab_close_pressed_ = tr.figure_index;
                    pane_tab_hovered_       = true;
                    continue;
                }
                if (close_hovered && pane_tab_close_pressed_ == tr.figure_index
                    && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
                {
                    if (pane_tab_close_cb_)
                        pane_tab_close_cb_(tr.figure_index);
                    pane_tab_hovered_ = true;
                    continue;
                }
            }

            // Click / drag handling
            if (tr.is_hovered)
            {
                pane_tab_hovered_ = true;

                // Middle-click closes the tab (Chrome-style)
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
                {
                    if (pane_tab_close_cb_)
                        pane_tab_close_cb_(tr.figure_index);
                    continue;
                }

                // Double-click opens rename popup directly
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    pane_tab_renaming_   = true;
                    pane_tab_rename_fig_ = tr.figure_index;
                    std::string title    = fig_title(tr.figure_index);
                    strncpy(pane_tab_rename_buf_, title.c_str(), sizeof(pane_tab_rename_buf_) - 1);
                    pane_tab_rename_buf_[sizeof(pane_tab_rename_buf_) - 1] = '\0';
                    if (tab_drag_controller_ && tab_drag_controller_->is_active())
                        tab_drag_controller_->cancel();
                    pane_tab_drag_.dragging             = false;
                    pane_tab_drag_.dragged_figure_index = INVALID_FIGURE_ID;
                    continue;
                }

                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    // Activate this tab
                    for (size_t li = 0; li < ph.pane->figure_indices().size(); ++li)
                    {
                        if (ph.pane->figure_indices()[li] == tr.figure_index)
                        {
                            dock_system_->activate_local_tab(ph.pane->id(), li);
                            break;
                        }
                    }
                    // Start potential drag via TabDragController
                    if (tab_drag_controller_)
                    {
                        tab_drag_controller_->on_mouse_down(ph.pane->id(),
                                                            tr.figure_index,
                                                            mouse.x,
                                                            mouse.y);
                        tab_drag_controller_->set_ghost_title(fig_title(tr.figure_index));
                        // Its own window has this tab alone, first in the strip.
                        float strip_x = ph.header_rect.x;
                        float strip_y = ph.header_rect.y;
                        for (const auto& other : headers)
                        {
                            strip_x = std::min(strip_x, other.header_rect.x);
                            strip_y = std::min(strip_y, other.header_rect.y);
                        }
                        tab_drag_controller_->set_drop_anchor(strip_x + 2.0f + mouse.x - tr.x,
                                                              strip_y + mouse.y - tr.y);
                    }
                    // After a very fast click the button is up already and no drag
                    // starts; the next press on the plot must not start one either.
                    const bool pressed = !tab_drag_controller_ || tab_drag_controller_->is_active();
                    // Sync to legacy state for rendering compatibility
                    pane_tab_drag_.dragging       = false;
                    pane_tab_drag_.source_pane_id = ph.pane->id();
                    pane_tab_drag_.dragged_figure_index =
                        pressed ? tr.figure_index : INVALID_FIGURE_ID;
                    pane_tab_drag_.drag_start_x   = mouse.x;
                    pane_tab_drag_.drag_start_y   = mouse.y;
                    pane_tab_drag_.cross_pane     = false;
                    pane_tab_drag_.dock_dragging  = false;
                    pane_tab_drag_.preview_active = false;
                }

                // Right-click context menu (opened once in Phase 5 ##pane_tab_popup_host)
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                {
                    pane_ctx_menu_fig_  = tr.figure_index;
                    pane_ctx_menu_open_ = true;
                }
            }
        }

        if (ph.show_add_button)
        {
            const Rect& add_rect    = ph.add_button_rect;
            bool        add_hovered = (hit.x >= add_rect.x && hit.x < add_rect.x + add_rect.w
                                && hit.y >= add_rect.y && hit.y < add_rect.y + add_rect.h);

            if (add_hovered)
                pane_tab_hovered_ = true;

            ImU32 add_bg = add_hovered
                               ? to_col(theme.bg_tertiary.lerp(theme.accent, 0.08f), 0.84f)
                               : to_col(theme.bg_secondary.lerp(theme.bg_tertiary, 0.18f), 0.35f);
            draw_list->AddRectFilled(ImVec2(add_rect.x, add_rect.y),
                                     ImVec2(add_rect.x + add_rect.w, add_rect.y + add_rect.h),
                                     add_bg,
                                     4.0f);
            draw_list->AddRect(ImVec2(add_rect.x, add_rect.y),
                               ImVec2(add_rect.x + add_rect.w, add_rect.y + add_rect.h),
                               add_hovered ? to_col(theme.border_default, 0.88f)
                                           : to_col(theme.border_subtle, 0.24f),
                               4.0f);

            ImVec2 center(add_rect.x + add_rect.w * 0.5f, add_rect.y + add_rect.h * 0.5f);
            ImU32  add_col = add_hovered ? to_col(theme.accent) : to_col(theme.text_tertiary);
            float  add_sz  = 4.5f * scale;
            draw_list->AddLine(ImVec2(center.x - add_sz, center.y),
                               ImVec2(center.x + add_sz, center.y),
                               add_col,
                               1.5f);
            draw_list->AddLine(ImVec2(center.x, center.y - add_sz),
                               ImVec2(center.x, center.y + add_sz),
                               add_col,
                               1.5f);

            if (add_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                // Make this pane the active one first: the new figure is
                // placed in the pane of the active figure, so "+" in another
                // split pane would otherwise add the tab to that pane.
                if (!ph.pane->figure_indices().empty())
                    dock_system_->activate_local_tab(ph.pane->id(), ph.pane->active_local_index());
                if (command_registry_)
                    command_registry_->execute("figure.new");
            }
        }

        if (ph.show_overflow)
        {
            const Rect& r = ph.overflow_rect;
            const bool  hovered =
                hit.x >= r.x && hit.x < r.x + r.w && hit.y >= r.y && hit.y < r.y + r.h;
            if (hovered)
                pane_tab_hovered_ = true;
            draw_list->AddRectFilled(
                ImVec2(r.x, r.y),
                ImVec2(r.x + r.w, r.y + r.h),
                hovered ? to_col(theme.bg_tertiary.lerp(theme.accent, 0.08f), 0.84f)
                        : to_col(theme.bg_secondary.lerp(theme.bg_tertiary, 0.18f), 0.35f),
                4.0f);
            draw_list->AddRect(
                ImVec2(r.x, r.y),
                ImVec2(r.x + r.w, r.y + r.h),
                hovered ? to_col(theme.border_default, 0.88f) : to_col(theme.border_subtle, 0.24f),
                4.0f);
            // Chevron pointing down, behind the number of hidden tabs.
            ImVec2      c(r.x + r.w * 0.5f, r.y + r.h * 0.5f);
            const ImU32 col = hovered ? to_col(theme.accent) : to_col(theme.text_secondary);
            if (ph.hidden > 0)
            {
                const std::string number = std::to_string(ph.hidden);
                const ImVec2      size   = ImGui::CalcTextSize(number.c_str());
                c.x                      = r.x + r.w - OVERFLOW_BTN_W * 0.5f;
                draw_list->AddText(ImVec2(r.x + OVERFLOW_BTN_W * 0.25f, c.y - size.y * 0.5f),
                                   col,
                                   number.c_str());
            }
            draw_list->AddLine(ImVec2(c.x - 4.0f, c.y - 2.0f), ImVec2(c.x, c.y + 2.0f), col, 1.5f);
            draw_list->AddLine(ImVec2(c.x, c.y + 2.0f), ImVec2(c.x + 4.0f, c.y - 2.0f), col, 1.5f);
            if (hovered)
            {
                if (!ImGui::IsPopupOpen("",
                                        ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
                    ui::widgets::tooltip(
                        std::format("All tabs of this pane ({})", ph.pane->figure_count()).c_str());
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    pane_overflow_menu_pane_ = ph.pane->id();
                    pane_overflow_menu_open_ = true;
                    pane_overflow_menu_x_    = r.x + r.w;
                    pane_overflow_menu_y_    = r.y + r.h + 2.0f;
                }
            }
        }

        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(3);
    }

    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
        pane_tab_close_pressed_ = INVALID_FIGURE_ID;

    // ── Phase 3: Drag update ─────────────────────────────────────────────
    // The TabDragController manages the state machine (threshold detection,
    // dock-drag transitions, drop/cancel).  We call update() each frame and
    // sync its state back to pane_tab_drag_ for rendering compatibility.

    if (tab_drag_controller_ && tab_drag_controller_->is_active())
    {
        // Compute screen-space cursor position via GLFW (not ImGui).
        // ImGui::GetMousePos() returns garbage when the cursor leaves
        // the GLFW window, causing int overflow → INT_MIN coordinates.
        // GLFW's glfwGetCursorPos works correctly even outside the window.
        float screen_mx = 0.0f;
        float screen_my = 0.0f;
        {
            double sx = 0.0;
            double sy = 0.0;
            if (tab_drag_controller_->get_screen_cursor(sx, sy))
            {
                screen_mx = static_cast<float>(sx);
                screen_my = static_cast<float>(sy);
            }
            else
            {
                ImVec2 wpos = ImGui::GetMainViewport()->Pos;
                screen_mx   = wpos.x + mouse.x;
                screen_my   = wpos.y + mouse.y;
            }
        }

        // Check mouse button across ALL GLFW windows.  On X11, creating
        // a new GLFW window (the preview) during an active drag can break
        // the implicit pointer grab on the source window, causing
        // glfwGetMouseButton on the source to return RELEASE even though
        // the user is still holding the button.  The grab may transfer
        // to the newly created preview window.
        bool mouse_held = tab_drag_controller_->check_mouse_held();

        // Released over the tab strip of another pane: the tab moves there.
        // (The controller itself only knows splits and other windows, so the
        // tab used to snap back.)
        bool moved_to_pane = false;
        if (!mouse_held && tab_drag_controller_->is_dragging())
        {
            const FigureId dragged = tab_drag_controller_->dragged_figure();
            for (auto& ph : headers)
            {
                const Rect hr = ph.header_rect;
                if (mouse.x < hr.x || mouse.x >= hr.x + hr.w
                    || mouse.y < hr.y - DockSystem::TAB_STRIP_MARGIN
                    || mouse.y >= hr.y + hr.h + DockSystem::TAB_STRIP_MARGIN)
                    continue;
                if (dragged != INVALID_FIGURE_ID && !ph.pane->has_figure(dragged))
                {
                    const auto target = ph.pane->id();
                    tab_drag_controller_->cancel();
                    move_tab_to_pane(dragged, target, pane_tab_drag_.hover_insert_idx);
                    moved_to_pane = true;
                }
                break;
            }
        }
        if (!moved_to_pane)
            tab_drag_controller_->update(mouse.x, mouse.y, mouse_held, screen_mx, screen_my);

        // Sync controller state → legacy pane_tab_drag_ for rendering
        if (tab_drag_controller_->is_dragging())
        {
            pane_tab_drag_.dragging      = true;
            pane_tab_drag_.cross_pane    = tab_drag_controller_->is_cross_pane();
            pane_tab_drag_.dock_dragging = tab_drag_controller_->is_dock_dragging();
        }

        // If controller returned to Idle, commit a tab dropped on a strip (the
        // dock system takes no drop there), then reset legacy state.
        if (!tab_drag_controller_->is_active())
        {
            if (!moved_to_pane && pane_tab_drag_.dragging
                && pane_tab_drag_.dragged_figure_index != INVALID_FIGURE_ID
                && pane_tab_drag_.hover_pane_id != 0 && pane_tab_drag_.hover_insert_idx != SIZE_MAX)
            {
                dock_system_->move_figure_to_pane_at(pane_tab_drag_.dragged_figure_index,
                                                     pane_tab_drag_.hover_pane_id,
                                                     pane_tab_drag_.hover_insert_idx);
            }
            pane_tab_drag_.dragging             = false;
            pane_tab_drag_.dragged_figure_index = INVALID_FIGURE_ID;
            pane_tab_drag_.cross_pane           = false;
            pane_tab_drag_.dock_dragging        = false;
            pane_tab_drag_.hover_pane_id        = 0;
            pane_tab_drag_.hover_insert_idx     = SIZE_MAX;
        }
    }
    else if (pane_tab_drag_.dragged_figure_index != INVALID_FIGURE_ID
             && ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        // Fallback: no controller — use legacy inline logic
        float dx   = mouse.x - pane_tab_drag_.drag_start_x;
        float dy   = mouse.y - pane_tab_drag_.drag_start_y;
        float dist = std::sqrt(dx * dx + dy * dy);

        if (!pane_tab_drag_.dragging && dist > DRAG_THRESHOLD)
        {
            pane_tab_drag_.dragging = true;
        }

        if (pane_tab_drag_.dragging)
        {
            constexpr float DOCK_DRAG_THRESHOLD = 30.0f;
            if (!pane_tab_drag_.dock_dragging && std::abs(dy) > DOCK_DRAG_THRESHOLD)
            {
                bool over_any_header = false;
                for (auto& ph : headers)
                {
                    Rect hr = ph.header_rect;
                    if (mouse.x >= hr.x && mouse.x < hr.x + hr.w && mouse.y >= hr.y - 10
                        && mouse.y < hr.y + hr.h + 10)
                    {
                        over_any_header = true;
                        break;
                    }
                }
                if (!over_any_header)
                {
                    pane_tab_drag_.dock_dragging = true;
                    dock_system_->begin_drag(pane_tab_drag_.dragged_figure_index, mouse.x, mouse.y);
                }
            }

            if (pane_tab_drag_.dock_dragging)
            {
                dock_system_->update_drag(mouse.x, mouse.y);
            }
        }
    }

    // Cross-pane detection (shared by both controller and legacy paths)
    if (pane_tab_drag_.dragging)
    {
        bool over_source = false;
        for (auto& ph : headers)
        {
            Rect hr = ph.header_rect;
            if (mouse.x >= hr.x && mouse.x < hr.x + hr.w && mouse.y >= hr.y
                && mouse.y < hr.y + hr.h)
            {
                if (ph.pane->id() == pane_tab_drag_.source_pane_id)
                {
                    over_source = true;
                }
                else
                {
                    pane_tab_drag_.cross_pane = true;
                }
                break;
            }
        }
        if (!over_source && !pane_tab_drag_.dock_dragging)
        {
            pane_tab_drag_.cross_pane = true;
        }
        if (tab_drag_controller_)
        {
            tab_drag_controller_->set_cross_pane(pane_tab_drag_.cross_pane);
        }

        // ── Ghost tab / preview sync ──────────────────────────────────
        auto* draw_list   = ImGui::GetForegroundDrawList();   // Ghost/drop overlays always on top
        std::string title = fig_title(pane_tab_drag_.dragged_figure_index);

        // Sync preview_active from TabDragController's preview state
        // (the real preview window is managed by TabDragController + WindowManager)
        if (tab_drag_controller_ && tab_drag_controller_->is_preview_active())
            pane_tab_drag_.preview_active = true;

        if (!pane_tab_drag_.preview_active)
        {
            // Preview window not yet created — draw small ghost tab at cursor
            ImVec2 text_sz = ImGui::CalcTextSize(title.c_str());
            float  ghost_w = std::clamp(text_sz.x + TAB_PAD * 2 + CLOSE_SZ, TAB_MIN_W, TAB_MAX_W);
            float  ghost_h = TAB_H;
            float  ghost_x = mouse.x - ghost_w * 0.5f;
            float  ghost_y = mouse.y - ghost_h * 0.5f;
            draw_list->AddRectFilled(ImVec2(ghost_x + 2, ghost_y + 2),
                                     ImVec2(ghost_x + ghost_w + 2, ghost_y + ghost_h + 2),
                                     IM_COL32(0, 0, 0, 40),
                                     6.0f);
            draw_list->AddRectFilled(ImVec2(ghost_x, ghost_y),
                                     ImVec2(ghost_x + ghost_w, ghost_y + ghost_h),
                                     to_col(theme.bg_elevated),
                                     6.0f);
            draw_list->AddRect(ImVec2(ghost_x, ghost_y),
                               ImVec2(ghost_x + ghost_w, ghost_y + ghost_h),
                               to_col(theme.accent, 0.6f),
                               6.0f,
                               0,
                               1.5f);
            ImVec2 gtext_pos(ghost_x + TAB_PAD, ghost_y + (ghost_h - text_sz.y) * 0.5f);
            draw_list->AddText(gtext_pos, to_col(theme.text_primary), visual_order(title).c_str());
        }
        // else: preview is rendered in a separate OS window by WindowManager

        // Draw drop indicator on target pane header
        for (auto& ph : headers)
        {
            if (ph.pane->id() == pane_tab_drag_.source_pane_id && ph.pane->figure_count() <= 1)
                continue;

            Rect hr = ph.header_rect;
            if (mouse.x >= hr.x && mouse.x < hr.x + hr.w && mouse.y >= hr.y - 10
                && mouse.y < hr.y + hr.h + 10)
            {
                // Highlight target header
                draw_list->AddRectFilled(ImVec2(hr.x, hr.y),
                                         ImVec2(hr.x + hr.w, hr.y + hr.h),
                                         to_col(theme.accent, 0.08f));
            }
        }
    }

    // ── Phase 4: Drag end (drop) ─────────────────────────────────────────
    // When TabDragController is active, drop/cancel is handled by its
    // update() call above (callbacks fire on state transitions).
    // The legacy fallback handles the case when no controller is set.

    if (!tab_drag_controller_ && pane_tab_drag_.dragged_figure_index != INVALID_FIGURE_ID
        && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
    {
        if (pane_tab_drag_.dragging && pane_tab_drag_.dock_dragging)
        {
            // Check if mouse is outside the window → detach to new window
            ImVec2 display_size = ImGui::GetIO().DisplaySize;
            bool   outside      = (mouse.x < 0 || mouse.y < 0 || mouse.x >= display_size.x
                            || mouse.y >= display_size.y);

            if (outside && pane_tab_detach_cb_)
            {
                dock_system_->cancel_drag();
                ImVec2 wpos = ImGui::GetMainViewport()->Pos;
                pane_tab_detach_cb_(pane_tab_drag_.dragged_figure_index,
                                    wpos.x + mouse.x,
                                    wpos.y + mouse.y);
            }
            else
            {
                // Dock-drag mode: let dock system handle the split
                dock_system_->end_drag(mouse.x, mouse.y);
            }
        }
        else if (pane_tab_drag_.dragging && pane_tab_drag_.cross_pane)
        {
            // Cross-pane tab move: find target pane under mouse
            for (auto& ph : headers)
            {
                Rect hr = ph.header_rect;
                if (mouse.x >= hr.x && mouse.x < hr.x + hr.w && mouse.y >= hr.y - 10
                    && mouse.y < hr.y + hr.h + 10)
                {
                    if (ph.pane->id() != pane_tab_drag_.source_pane_id)
                    {
                        dock_system_->move_figure_to_pane(pane_tab_drag_.dragged_figure_index,
                                                          ph.pane->id());
                    }
                    break;
                }
            }
        }

        // Reset drag state
        pane_tab_drag_.dragging             = false;
        pane_tab_drag_.dragged_figure_index = INVALID_FIGURE_ID;
        pane_tab_drag_.cross_pane           = false;
        pane_tab_drag_.dock_dragging        = false;
    }

    // Cancel drag on escape or right-click
    if (pane_tab_drag_.dragged_figure_index != INVALID_FIGURE_ID
        && (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)))
    {
        if (tab_drag_controller_ && tab_drag_controller_->is_active())
        {
            tab_drag_controller_->cancel();
        }
        else
        {
            if (pane_tab_drag_.dock_dragging)
            {
                dock_system_->cancel_drag();
            }
        }
        pane_tab_drag_.dragging             = false;
        pane_tab_drag_.dragged_figure_index = INVALID_FIGURE_ID;
        pane_tab_drag_.cross_pane           = false;
        pane_tab_drag_.dock_dragging        = false;
    }

    // ── Phase 5: Right-click context menu ────────────────────────────────
    // OpenPopup/BeginPopup require an active ImGui window context.
    // Create an invisible overlay window for the popup scope.
    {
        ImGuiIO& popup_io = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(popup_io.DisplaySize.x, popup_io.DisplaySize.y));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGuiWindowFlags popup_host_flags =
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus
            | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBackground
            | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav;
        ImGui::Begin("##pane_tab_popup_host", nullptr, popup_host_flags);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);

        // Open the popup if right-click was detected in Phase 2
        if (pane_ctx_menu_open_ && pane_ctx_menu_fig_ != INVALID_FIGURE_ID)
        {
            ImGui::OpenPopup("##pane_tab_ctx");
            pane_ctx_menu_open_ = false;   // Only open once
        }

        // Programmatic close request — handled inside BeginPopup below

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(ui::tokens::SPACE_3, ui::tokens::SPACE_2));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                            ImVec2(ui::tokens::SPACE_2, ui::tokens::SPACE_1));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(ui::tokens::SPACE_2, ui::tokens::SPACE_1));
        ImGui::PushStyleColor(
            ImGuiCol_PopupBg,
            ImVec4(theme.bg_elevated.r, theme.bg_elevated.g, theme.bg_elevated.b, 1.0f));
        ImGui::PushStyleColor(
            ImGuiCol_Border,
            ImVec4(theme.border_default.r, theme.border_default.g, theme.border_default.b, 0.5f));

        if (ImGui::BeginPopup("##pane_tab_ctx"))
        {
            // Programmatic close (QA agent)
            if (pane_ctx_menu_close_requested_)
            {
                pane_ctx_menu_close_requested_ = false;
                ImGui::CloseCurrentPopup();
            }
            else if (pane_ctx_menu_fig_ != INVALID_FIGURE_ID)
            {
                auto menu_item = [&](const char* label) -> bool
                {
                    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
                    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
                                          ImVec4(theme.accent_subtle.r,
                                                 theme.accent_subtle.g,
                                                 theme.accent_subtle.b,
                                                 0.5f));
                    ImGui::PushStyleColor(ImGuiCol_HeaderActive,
                                          ImVec4(theme.accent_muted.r,
                                                 theme.accent_muted.g,
                                                 theme.accent_muted.b,
                                                 0.7f));
                    float item_h  = ImGui::GetTextLineHeight() + 8.0f;
                    bool  clicked = ImGui::Selectable(label,
                                                     false,
                                                     ImGuiSelectableFlags_None,
                                                     ImVec2(0, item_h));
                    ImGui::PopStyleColor(3);
                    return clicked;
                };

                if (menu_item("Rename..."))
                {
                    pane_tab_renaming_   = true;
                    pane_tab_rename_fig_ = pane_ctx_menu_fig_;
                    std::string title    = fig_title(pane_ctx_menu_fig_);
                    strncpy(pane_tab_rename_buf_, title.c_str(), sizeof(pane_tab_rename_buf_) - 1);
                    pane_tab_rename_buf_[sizeof(pane_tab_rename_buf_) - 1] = '\0';
                }

                if (command_registry_ && menu_item("New Figure"))
                {
                    command_registry_->execute("figure.new");
                }

                if (menu_item("Duplicate"))
                {
                    if (pane_tab_duplicate_cb_)
                        pane_tab_duplicate_cb_(pane_ctx_menu_fig_);
                }

                ImGui::Dummy(ImVec2(0, 2));
                ImGui::PushStyleColor(ImGuiCol_Separator,
                                      ImVec4(theme.border_subtle.r,
                                             theme.border_subtle.g,
                                             theme.border_subtle.b,
                                             0.3f));
                ImGui::Separator();
                ImGui::PopStyleColor();
                ImGui::Dummy(ImVec2(0, 2));

                if (menu_item("Split Right"))
                {
                    if (pane_tab_split_right_cb_)
                        pane_tab_split_right_cb_(pane_ctx_menu_fig_);
                }

                if (menu_item("Split Down"))
                {
                    if (pane_tab_split_down_cb_)
                        pane_tab_split_down_cb_(pane_ctx_menu_fig_);
                }

                // Every other pane, named by the tab it shows.
                {
                    std::vector<const SplitPane*> others;
                    for (auto* p : dock_system_->split_view().all_panes())
                        if (p && p->is_leaf() && !p->has_figure(pane_ctx_menu_fig_))
                            others.push_back(p);
                    // Same row height as the items above.
                    if (!others.empty())
                        ImGui::Dummy(ImVec2(0, 2));
                    const bool open_sub = !others.empty() && ImGui::BeginMenu("Move to Pane");
                    if (!others.empty())
                        ImGui::Dummy(ImVec2(0, 2));
                    if (open_sub)
                    {
                        for (size_t i = 0; i < others.size(); ++i)
                        {
                            const FigureId shown = others[i]->figure_index();
                            std::string    label = shown != INVALID_FIGURE_ID
                                                       ? fig_title(shown)
                                                       : std::string("Empty pane");
                            if (others[i]->figure_count() > 1)
                                label += std::format(" (+{})", others[i]->figure_count() - 1);
                            label += std::format("##pane{}", others[i]->id());
                            if (ImGui::MenuItem(label.c_str()))
                                move_tab_to_pane(pane_ctx_menu_fig_, others[i]->id());
                        }
                        ImGui::EndMenu();
                    }
                }

                size_t total_window_tabs = 0;
                for (auto* p : panes)
                    total_window_tabs += p->figure_count();

                if (total_window_tabs > 1 && menu_item("Move to New Window"))
                {
                    if (pane_tab_detach_cb_)
                    {
                        double gsx = 0.0;
                        double gsy = 0.0;
                        if (tab_drag_controller_
                            && tab_drag_controller_->get_screen_cursor(gsx, gsy))
                        {
                            pane_tab_detach_cb_(pane_ctx_menu_fig_,
                                                static_cast<float>(gsx),
                                                static_cast<float>(gsy));
                        }
                        else
                        {
                            ImVec2 m    = ImGui::GetMousePos();
                            ImVec2 wpos = ImGui::GetMainViewport()->Pos;
                            pane_tab_detach_cb_(pane_ctx_menu_fig_, wpos.x + m.x, wpos.y + m.y);
                        }
                    }
                }

                ImGui::Dummy(ImVec2(0, 2));
                ImGui::PushStyleColor(ImGuiCol_Separator,
                                      ImVec4(theme.border_subtle.r,
                                             theme.border_subtle.g,
                                             theme.border_subtle.b,
                                             0.3f));
                ImGui::Separator();
                ImGui::PopStyleColor();
                ImGui::Dummy(ImVec2(0, 2));

                if (menu_item("Close"))
                {
                    if (pane_tab_close_cb_)
                        pane_tab_close_cb_(pane_ctx_menu_fig_);
                }
                // The tabs of this pane, in the order they are drawn.
                const SplitPane* menu_pane =
                    dock_system_->split_view().pane_for_figure(pane_ctx_menu_fig_);
                if (menu_pane && pane_tab_close_several_cb_)
                {
                    auto others = menu_pane->tabs_besides(pane_ctx_menu_fig_);
                    if (!others.empty() && menu_item("Close Others"))
                        pane_tab_close_several_cb_(std::move(others), pane_ctx_menu_fig_);
                    auto right = menu_pane->tabs_right_of(pane_ctx_menu_fig_);
                    if (!right.empty() && menu_item("Close to the Right"))
                        pane_tab_close_several_cb_(std::move(right), pane_ctx_menu_fig_);
                }
                if (command_registry_ && command_registry_->find("figure.reopen_closed")
                    && menu_item("Reopen Closed Figure"))
                {
                    command_registry_->execute("figure.reopen_closed");
                }

                // Paste Series (from clipboard into first axes of this figure)
                if (series_clipboard_ && series_clipboard_->has_data())
                {
                    ImGui::Dummy(ImVec2(0, 2));
                    ImGui::PushStyleColor(ImGuiCol_Separator,
                                          ImVec4(theme.border_subtle.r,
                                                 theme.border_subtle.g,
                                                 theme.border_subtle.b,
                                                 0.3f));
                    ImGui::Separator();
                    ImGui::PopStyleColor();
                    ImGui::Dummy(ImVec2(0, 2));

                    if (menu_item("Paste Series"))
                    {
                        // Find the figure and paste into its first axes (2D or 3D)
                        Figure* paste_fig = nullptr;
                        if (get_figure_ptr_)
                            paste_fig = get_figure_ptr_(pane_ctx_menu_fig_);
                        if (paste_fig)
                        {
                            AxesBase* target = first_axes(*paste_fig);
                            // One undo step, told to the structure hooks.
                            if (target && series_clipboard_->peek())
                                series_ops::add_series(
                                    series_ops_host_,
                                    series_ops::find_axes(series_ops_host_, target),
                                    {*series_clipboard_->peek()},
                                    "Paste series");
                        }
                    }
                }
            }
            ImGui::EndPopup();
        }
        else
        {
            pane_ctx_menu_open_ = false;
            pane_ctx_menu_fig_  = INVALID_FIGURE_ID;
        }

        // ── "All tabs" list of a pane whose tabs do not all fit ──────────────
        if (pane_overflow_menu_open_)
        {
            ImGui::SetNextWindowPos(ImVec2(pane_overflow_menu_x_, pane_overflow_menu_y_),
                                    ImGuiCond_Always,
                                    ImVec2(1.0f, 0.0f));
            ImGui::OpenPopup("##pane_tab_overflow");
            pane_overflow_menu_open_ = false;
        }
        if (ImGui::BeginPopup("##pane_tab_overflow"))
        {
            const SplitPane* pane = nullptr;
            for (auto* p : dock_system_->split_view().all_panes())
                if (p && p->is_leaf() && p->id() == pane_overflow_menu_pane_)
                    pane = p;
            if (!pane)
            {
                ImGui::CloseCurrentPopup();
            }
            else
            {
                const auto& figs = pane->figure_indices();
                for (size_t li = 0; li < figs.size(); ++li)
                {
                    const std::string label =
                        std::format("{}##ovf{}", visual_order(fig_title(figs[li])), figs[li]);
                    if (ImGui::MenuItem(label.c_str(), nullptr, li == pane->active_local_index()))
                        dock_system_->activate_local_tab(pane->id(), li);
                }
            }
            ImGui::EndPopup();
        }

        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(4);

        // ── Rename popup ─────────────────────────────────────────────────────

        if (pane_tab_renaming_ && pane_tab_rename_fig_ != INVALID_FIGURE_ID)
        {
            ImGui::OpenPopup("##pane_tab_rename");
            pane_tab_renaming_ = false;
        }

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(ui::tokens::SPACE_4, ui::tokens::SPACE_3));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f);
        ImGui::PushStyleColor(
            ImGuiCol_PopupBg,
            ImVec4(theme.bg_elevated.r, theme.bg_elevated.g, theme.bg_elevated.b, 1.0f));

        if (ImGui::BeginPopup("##pane_tab_rename"))
        {
            ImGui::TextUnformatted("Rename tab");
            ImGui::Spacing();
            bool enter = ImGui::InputText(
                "##pane_rename_input",
                pane_tab_rename_buf_,
                sizeof(pane_tab_rename_buf_),
                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            if (ImGui::IsWindowAppearing())
                ImGui::SetKeyboardFocusHere(-1);
            ImGui::Spacing();

            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                                ImVec2(ui::tokens::SPACE_4, ui::tokens::SPACE_2));
            const ui::widgets::DialogButton hit = ui::widgets::dialog_buttons("OK");
            if (enter || hit == ui::widgets::DialogButton::Main)
            {
                std::string new_title(pane_tab_rename_buf_);
                if (!new_title.empty() && pane_tab_rename_fig_ != INVALID_FIGURE_ID)
                {
                    if (pane_tab_rename_cb_)
                        pane_tab_rename_cb_(pane_tab_rename_fig_, new_title);
                }
                pane_tab_rename_fig_ = INVALID_FIGURE_ID;
                ImGui::CloseCurrentPopup();
            }
            if (hit == ui::widgets::DialogButton::Cancel || ImGui::IsKeyPressed(ImGuiKey_Escape))
            {
                pane_tab_rename_fig_ = INVALID_FIGURE_ID;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopStyleVar();
            ImGui::EndPopup();
        }

        ImGui::PopStyleColor();
        ImGui::PopStyleVar(3);

        ImGui::End();   // ##pane_tab_popup_host
    }   // Phase 5 scope
}

void ImGuiIntegration::move_tab_to_pane(FigureId figure, uint32_t pane_id, size_t insert_idx)
{
    if (!dock_system_)
        return;
    auto move = [this, figure, pane_id, insert_idx]()
    {
        if (dock_system_->move_figure_to_pane_at(figure, pane_id, insert_idx))
            dock_system_->set_active_figure_index(figure);
    };
    if (dock_step_)
        dock_step_("Move tab to pane", move);
    else
        move();
}

void ImGuiIntegration::draw_live_pill(Figure& figure, Axes& axes, size_t live_index)
{
    const auto&              colors = theme_mgr_->colors();
    const ui::LiveAxesStatus st     = ui::live_status(axes);
    const std::string        label  = ui::live_pill_label(st);

    Rect anchor = axes.viewport();
    if (anchor.w <= 0.0f || anchor.h <= 0.0f)
        anchor = layout_manager_->canvas_rect();

    ImGui::PushFont(font_body_);
    const float  icon_w  = 10.0f;
    const float  pad_x   = 10.0f;
    const ImVec2 text_sz = ImGui::CalcTextSize(label.c_str());
    const ImVec2 pill_sz(pad_x + icon_w + 6.0f + text_sz.x + pad_x,
                         std::max(24.0f, text_sz.y + 8.0f));

    // Above the plot's top-right corner, clear of the legend's default slot.
    float pill_x = anchor.x + anchor.w - pill_sz.x - 12.0f;
    float pill_y = anchor.y - pill_sz.y - 8.0f;
    if (pill_y < 4.0f)
        pill_y = 4.0f;
    const Rect area = ui::figure_area(&figure);
    if (pill_y + pill_sz.y <= area.y || pill_y >= area.y + area.h)
    {
        ImGui::PopFont();
        return;   // scrolled out of view
    }

    const std::string window_id =
        std::format("##live_overlay_{}_{}", static_cast<void*>(&figure), live_index);
    ImGui::SetNextWindowPos(ImVec2(pill_x, pill_y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(pill_sz, ImGuiCond_Always);
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing
        | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse
        | ImGuiWindowFlags_NoScrollbar;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    if (ImGui::Begin(window_id.c_str(), nullptr, flags))
    {
        ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
        const bool clicked = ImGui::InvisibleButton("##live_pill", pill_sz);
        const bool hovered = ImGui::IsItemHovered();
        if (clicked)
        {
            if (st.following)
                ui::pause_live_follow(axes);
            else
                ui::resume_live_follow(axes);
        }

        ImDrawList*      dl    = ImGui::GetWindowDrawList();
        const ImVec2     p0    = ImGui::GetItemRectMin();
        const ImVec2     p1    = ImGui::GetItemRectMax();
        const ui::Color& state = st.ok() ? colors.success : colors.warning;
        const float      r     = (p1.y - p0.y) * 0.5f;
        dl->AddRectFilled(p0, p1, ui::to_imu32(colors.bg_elevated, hovered ? 1.0f : 0.92f), r);
        dl->AddRect(p0, p1, ui::to_imu32(state, hovered ? 1.0f : 0.75f), r, 0, 1.0f);

        const float cy = (p0.y + p1.y) * 0.5f;
        const float ix = p0.x + pad_x;
        if (st.following)
        {
            dl->AddCircleFilled(ImVec2(ix + icon_w * 0.5f, cy), 4.0f, ui::to_imu32(state, 1.0f));
        }
        else
        {
            const float bar_w = 2.6f;
            const float bar_h = 9.0f;
            dl->AddRectFilled(ImVec2(ix + 1.0f, cy - bar_h * 0.5f),
                              ImVec2(ix + 1.0f + bar_w, cy + bar_h * 0.5f),
                              ui::to_imu32(state, 1.0f),
                              1.0f);
            dl->AddRectFilled(ImVec2(ix + 6.0f, cy - bar_h * 0.5f),
                              ImVec2(ix + 6.0f + bar_w, cy + bar_h * 0.5f),
                              ui::to_imu32(state, 1.0f),
                              1.0f);
        }
        dl->AddText(ImVec2(ix + icon_w + 6.0f, cy - text_sz.y * 0.5f),
                    ui::to_imu32(colors.text_primary, 1.0f),
                    label.c_str());

        if (hovered)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ui::widgets::tooltip(st.following ? "Live: following new data. Click to pause."
                                              : "Paused. Click or press End to follow new data.");
        }
    }
    ui::clip_current_window(area);
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
}

void ImGuiIntegration::draw_plot_overlays(Figure& figure)
{
    if (!layout_manager_)
        return;

    ImDrawList* dl     = ImGui::GetBackgroundDrawList();
    const auto& colors = theme_mgr_->colors();
    const Rect  area   = ui::figure_area(&figure);
    dl->PushClipRect(ImVec2(area.x, area.y), ImVec2(area.x + area.w, area.y + area.h));

    // ── Subplot separation: draw subtle divider lines between subplot cells ──
    int rows = figure.grid_rows();
    int cols = figure.grid_cols();
    if (rows > 1 || cols > 1)
    {
        ImU32 sep_col       = IM_COL32(static_cast<uint8_t>(colors.border_subtle.r * 255),
                                 static_cast<uint8_t>(colors.border_subtle.g * 255),
                                 static_cast<uint8_t>(colors.border_subtle.b * 255),
                                 50);
        float sep_thickness = 1.0f;
        float inset         = 12.0f;

        // Vertical dividers between columns
        const GridDividers dividers = grid_dividers(figure);
        for (const float x : dividers.cols)
            dl->AddLine(ImVec2(x, area.y + inset),
                        ImVec2(x, area.y + area.h - inset),
                        sep_col,
                        sep_thickness);
        // Horizontal dividers between rows
        for (const float y : dividers.rows)
            dl->AddLine(ImVec2(area.x + inset, y),
                        ImVec2(area.x + area.w - inset, y),
                        sep_col,
                        sep_thickness);
    }

    // ── Live pill per live axes (top-right of its viewport) ──────────────
    // "Following" while the view tracks new data, "No data for N s" when none
    // comes, "Paused · N s behind" once
    // the user panned/zoomed away; a click (or End) resumes following.
    {
        size_t live_index = 0;
        for (auto& ax_ptr : figure.axes_mut())
        {
            if (!ax_ptr || !ax_ptr->has_presented_buffer())
                continue;
            draw_live_pill(figure, *ax_ptr, live_index++);
        }
    }

    // Selection highlight is now rendered by the GPU pipeline
    // (Renderer::render_selection_highlight)

    // ── Plugin overlay callbacks ─────────────────────────────────────────────
    // Invoke registered overlays for each axes viewport so plugins can draw
    // custom annotations (crosshairs, rulers, indicators, etc.) on top of the
    // plot canvas.  The draw_list in OverlayDrawContext maps to the background
    // ImDrawList, which sits above the Vulkan plot surface but below ImGui
    // popups and menus.
    if (overlay_registry_ && overlay_registry_->count() > 0)
    {
        ImDrawList* overlay_dl = ImGui::GetBackgroundDrawList();
        ImGuiIO&    io         = ImGui::GetIO();
        const float overlay_ui_scale =
            ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi;

        const auto draw_for = [&](const AxesBase* ax, size_t index)
        {
            if (!ax)
                return;

            Rect vp = ax->viewport();
            if (vp.w <= 0.0f || vp.h <= 0.0f)
                return;

            bool is_hovered = (io.MousePos.x >= vp.x && io.MousePos.x <= vp.x + vp.w
                               && io.MousePos.y >= vp.y && io.MousePos.y <= vp.y + vp.h);

            OverlayDrawContext ctx{};
            ctx.viewport_x = vp.x;
            ctx.viewport_y = vp.y;
            ctx.viewport_w = vp.w;
            ctx.viewport_h = vp.h;
            ctx.mouse_x    = io.MousePos.x;
            ctx.mouse_y    = io.MousePos.y;
            ctx.is_hovered = is_hovered;
            ctx.figure_id =
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&figure) & 0xFFFFFFFF);
            ctx.axes_index   = static_cast<int>(index);
            ctx.series_count = static_cast<int>(ax->series().size());
            ctx.draw_list    = static_cast<void*>(overlay_dl);
            ctx.theme        = theme_mgr_ ? &theme_mgr_->colors() : nullptr;
            ctx.ui_scale     = overlay_ui_scale;
            ctx.font_size    = ImGui::GetFontSize();

            overlay_registry_->draw_all(ctx);
        };
        for (size_t i = 0; i < figure.axes().size(); ++i)
            draw_for(figure.axes()[i].get(), i);
        for (size_t i = 0; i < figure.all_axes().size(); ++i)
            draw_for(figure.all_axes()[i].get(), i);
    }
    dl->PopClipRect();
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
