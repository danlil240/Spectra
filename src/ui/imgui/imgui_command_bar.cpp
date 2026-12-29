#ifdef SPECTRA_USE_IMGUI

    #include "imgui_integration_internal.hpp"

    #include <cstdio>
    #include <cstring>
    #include <format>

    #include "../native_dialog_policy.hpp"
    #include "../logs/log_browser_panel.hpp"
    #include "../topics/topics_panel.hpp"
    #include "core/bidi.hpp"
    #include "ui/commands/series_ops.hpp"
    #include "ui/commands/series_combine.hpp"
    #include "ui/commands/transform_commands.hpp"
    #include "ui/commands/filter_transform.hpp"
    #include "ui/commands/series_transform.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/input/tool_hints.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/overlay_text_fit.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/settings/settings_panel.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/shell/floating_panel.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "io/export_registry.hpp"
    #include "ui/theme/glass_draw.hpp"
    #include "ui/ui_interaction_log.hpp"
    #include "ui/workspace/native_plugin_loader.hpp"
    #include "ui/workspace/plugin_api.hpp"

namespace spectra
{

// ─── Icon sidebar ───────────────────────────────────────────────────────────

// Helper: draw a clickable icon + label button for the Vision nav rail.
// Icon centered above a tiny label, subtle pill bg on active,
// very muted inactive state, generous vertical cell height.
static bool icon_label_button(const char* icon_codepoint,
                              const char* label,
                              bool        active,
                              ImFont*     icon_font,
                              ImFont*     label_font,
                              float       width,
                              float       scale   = 1.0f,
                              const char* tooltip = nullptr)
{
    using namespace ui;

    const auto& colors     = theme();
    auto&       tm         = ui::ThemeManager::instance();
    const float glow_scale = tm.effective_glow_intensity();
    scale                  = std::max(scale,
                     LayoutManager::NAV_RAIL_CELL_HEIGHT_MIN / LayoutManager::NAV_RAIL_CELL_HEIGHT);

    // Rail metrics: icon above label, centered, with consistent spacing tokens.
    // Floors keep icon/label legible even when the rail compresses on short windows.
    float icon_sz =
        std::max(ui::tokens::NAV_RAIL_ICON_SIZE_BASE * scale, ui::tokens::NAV_RAIL_ICON_SIZE_MIN);
    float label_sz =
        std::max(ui::tokens::NAV_RAIL_LABEL_SIZE_BASE * scale, ui::tokens::NAV_RAIL_LABEL_SIZE_MIN);
    float icon_gap = ui::tokens::SPACE_1 * 0.75f * scale;
    float cell_h   = LayoutManager::NAV_RAIL_CELL_HEIGHT * scale;
    float pill_pad = ui::tokens::SPACE_2 * scale;
    float pill_w   = width - pill_pad * 2.0f;

    ImVec2 cursor = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    ImGuiStorage* storage        = ImGui::GetStateStorage();
    ImGuiID       hover_anim_id  = ImGui::GetID("hover_anim");
    ImGuiID       active_anim_id = ImGui::GetID("active_anim");
    ImGuiID       tip_off_id     = ImGui::GetID("tip_off");
    ImGui::InvisibleButton("##btn", ImVec2(width, cell_h));
    bool clicked = ImGui::IsItemClicked();
    bool hovered = ImGui::IsItemHovered();
    // A click dismisses the tooltip until the pointer leaves the button: the
    // panel it opens is right next to the rail and the tooltip would sit on
    // its rows (S2-35).
    if (clicked || !hovered)
        storage->SetBool(tip_off_id, clicked);
    // The label is drawn under the icon; a tooltip only adds something when it
    // says more (e.g. the tool's key).  It sits right of the rail, level with
    // the button, not at the pointer, and a click hides it until the pointer leaves.
    if (tooltip && ui::shell::NavRail::tooltip_wanted(tooltip, label, active)
        && !storage->GetBool(tip_off_id) && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        const ImVec2 bmin = ImGui::GetItemRectMin();
        const ImVec2 bmax = ImGui::GetItemRectMax();
        ImGui::SetNextWindowPos(ImVec2(bmax.x + ui::tokens::SPACE_1, (bmin.y + bmax.y) * 0.5f),
                                ImGuiCond_Always,
                                ImVec2(0.0f, 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 1.0f);   // also of a faded button
        ImGui::SetTooltip("%s", tooltip);
        ImGui::PopStyleVar();
    }
    float dt       = ImGui::GetIO().DeltaTime;
    float hover_t  = storage->GetFloat(hover_anim_id, hovered ? 1.0f : 0.0f);
    float active_t = storage->GetFloat(active_anim_id, active ? 1.0f : 0.0f);
    hover_t += ((hovered ? 1.0f : 0.0f) - hover_t) * std::min(1.0f, dt * 16.0f);
    active_t += ((active ? 1.0f : 0.0f) - active_t) * std::min(1.0f, dt * 12.0f);
    storage->SetFloat(hover_anim_id, hover_t);
    storage->SetFloat(active_anim_id, active_t);
    ImGui::PopID();

    ImDrawList* dl = ImGui::GetWindowDrawList();

    float  motion_t = std::max(hover_t, active_t);
    float  lift     = active_t * 1.5f + hover_t * 0.75f;
    ImVec2 pill_min = ImVec2(cursor.x + pill_pad, cursor.y + 3.0f * scale - lift);
    ImVec2 pill_max = ImVec2(cursor.x + pill_pad + pill_w, cursor.y + cell_h - 3.0f * scale - lift);

    if (motion_t > 0.01f || active)
    {
        // Layered outer glow — refined and stronger only on the active tool.
        ui::Color glow_color = ui::control_glow_color(colors);
        if (glow_scale > 0.01f)
            glow_color = glow_color.lerp(glass_palette::kAccentCyan, 0.25f * glow_scale);
        const float glow_a = (ui::tokens::NAV_RAIL_GLOW_ALPHA_HOVER * hover_t
                              + ui::tokens::NAV_RAIL_GLOW_ALPHA_ACTIVE * active_t)
                             * glow_scale;
        for (int gi = 2; gi >= 1; --gi)
        {
            float e = static_cast<float>(gi);
            dl->AddRect(ImVec2(pill_min.x - e, pill_min.y - e),
                        ImVec2(pill_max.x + e, pill_max.y + e),
                        ImGui::ColorConvertFloat4ToU32(
                            ImVec4(glow_color.r, glow_color.g, glow_color.b, glow_a / e)),
                        tokens::RADIUS_MD + e,
                        0,
                        1.5f);
        }

        ui::Color pill_fill = ui::control_surface_color(colors, active, hovered);
        float     pill_a    = ui::tokens::NAV_RAIL_SURFACE_ALPHA_INACTIVE
                       + active_t
                             * (ui::tokens::NAV_RAIL_SURFACE_ALPHA_ACTIVE
                                - ui::tokens::NAV_RAIL_SURFACE_ALPHA_INACTIVE)
                       + hover_t
                             * (ui::tokens::NAV_RAIL_SURFACE_ALPHA_HOVER
                                - ui::tokens::NAV_RAIL_SURFACE_ALPHA_INACTIVE);
        dl->AddRectFilled(
            pill_min,
            pill_max,
            ImGui::ColorConvertFloat4ToU32(ImVec4(pill_fill.r, pill_fill.g, pill_fill.b, pill_a)),
            tokens::RADIUS_MD);

        // Top inner highlight on the pill (night glass only).
        if (glow_scale > 0.01f)
        {
            ui::Color hi   = colors.text_primary;
            int       hi_a = static_cast<int>((24.0f + 18.0f * active_t) * glow_scale);
            dl->AddLine(ImVec2(pill_min.x + 4.0f * scale, pill_min.y + 1.0f),
                        ImVec2(pill_max.x - 4.0f * scale, pill_min.y + 1.0f),
                        IM_COL32(static_cast<uint8_t>(hi.r * 255),
                                 static_cast<uint8_t>(hi.g * 255),
                                 static_cast<uint8_t>(hi.b * 255),
                                 hi_a),
                        1.0f);
        }

        ui::Color border   = ui::control_border_color(colors, active, hovered);
        float     border_a = ui::tokens::NAV_RAIL_BORDER_ALPHA_HOVER * hover_t
                         + ui::tokens::NAV_RAIL_BORDER_ALPHA_ACTIVE * active_t;
        dl->AddRect(pill_min,
                    pill_max,
                    ImGui::ColorConvertFloat4ToU32(ImVec4(border.r, border.g, border.b, border_a)),
                    tokens::RADIUS_MD);
    }

    // Single active state = the glowing pill above. No separate left accent bar
    // (avoids multiple cyan indicators that make several tools look active).

    ui::Color icon_color   = ui::control_text_color(colors, active, hovered);
    ui::Color text_color   = active ? colors.accent_hover : colors.text_secondary;
    float     icon_alpha_v = active ? ui::tokens::NAV_RAIL_ICON_ALPHA_ACTIVE
                                    : (hovered ? ui::tokens::NAV_RAIL_ICON_ALPHA_HOVER
                                               : ui::tokens::NAV_RAIL_ICON_ALPHA_INACTIVE);
    float     text_alpha_v = active ? ui::tokens::NAV_RAIL_LABEL_ALPHA_ACTIVE
                                    : (hovered ? ui::tokens::NAV_RAIL_LABEL_ALPHA_HOVER
                                               : ui::tokens::NAV_RAIL_LABEL_ALPHA_INACTIVE);
    // With the style's alpha: a tool that does not work here is faded.
    ImU32 icon_col =
        ImGui::GetColorU32(ImVec4(icon_color.r, icon_color.g, icon_color.b, icon_alpha_v));
    ImU32 text_col =
        ImGui::GetColorU32(ImVec4(text_color.r, text_color.g, text_color.b, text_alpha_v));

    float icon_draw_sz  = icon_sz * (1.0f + active_t * 0.03f);
    float label_draw_sz = label_sz;
    float content_h     = icon_draw_sz + icon_gap + label_draw_sz;
    float y_start       = std::floor(cursor.y + (cell_h - content_h) * 0.5f - lift * 0.35f);

    if (icon_font)
    {
        ImVec2 isz = icon_font->CalcTextSizeA(icon_draw_sz, FLT_MAX, 0.0f, icon_codepoint);
        float  ix  = std::floor(cursor.x + (width - isz.x) * 0.5f);
        dl->AddText(icon_font, icon_draw_sz, ImVec2(ix, y_start), icon_col, icon_codepoint);
    }

    if (label_font)
    {
        const auto text_w = [&](std::string_view text)
        {
            return label_font
                ->CalcTextSizeA(label_draw_sz,
                                FLT_MAX,
                                0.0f,
                                text.data(),
                                text.data() + text.size())
                .x;
        };
        const std::string fitting =
            ui::overlay_fit::ellipsize(label, width - 4.0f, text_w, "\xE2\x80\xA6");
        float lx = std::floor(cursor.x + (width - text_w(fitting)) * 0.5f);
        float ly = std::floor(y_start + icon_draw_sz + icon_gap);
        dl->AddText(label_font, label_draw_sz, ImVec2(lx, ly), text_col, fitting.c_str());
    }

    if (clicked)
        ui::log_ui_action("nav_rail", label, "ok");

    return clicked;
}

bool ImGuiIntegration::icon_label_button_rail(const char* icon_codepoint,
                                              const char* label,
                                              bool        active,
                                              ImFont*     icon_font,
                                              ImFont*     label_font,
                                              float       width,
                                              float       scale,
                                              const char* tooltip)
{
    return icon_label_button(icon_codepoint,
                             label,
                             active,
                             icon_font,
                             label_font,
                             width,
                             scale,
                             tooltip);
}

void ImGuiIntegration::render_menubar_menu(const char* label, const MenuItemsFn& items)
{
    draw_menubar_menu(label, items);
}

ui::shell::MenuBar& ImGuiIntegration::fallback_menu_bar()
{
    using ui::shell::SpectraAppShell;
    if (fallback_menu_bar_)
        return *fallback_menu_bar_;

    fallback_menu_bar_ = std::make_unique<ui::shell::MenuBar>();

    // Without a PanelRegistry the inspector is the layout manager's panel.
    SpectraAppShell::CoreMenuHooks hooks;
    hooks.panel_visible = [this](std::string_view id) {
        return id == "core.inspector" && layout_manager_ && layout_manager_->is_inspector_visible();
    };
    hooks.set_panel_visible = [this](std::string_view id, bool visible)
    {
        if (id != "core.inspector" || !layout_manager_)
            return;
        layout_manager_->set_inspector_visible(visible);
        panel_open_ = visible;
    };
    SpectraAppShell::populate_core_menus(*fallback_menu_bar_, this, hooks);

    ui::shell::PanelMenuHooks panel_hooks;
    panel_hooks.is_visible = [this](const std::string& id)
    {
        if (id == "core.inspector")
            return layout_manager_ && layout_manager_->is_inspector_visible();
        if (id == "core.timeline")
            return show_timeline_;
        if (id == "core.plugins")
            return show_plugins_panel_;
        if (id == "core.topics")
            return topics_panel_ && topics_panel_->is_visible();
        if (id == "core.logs")
            return log_browser_panel_ && log_browser_panel_->is_visible();
        if (id == "core.table")
            return table_panel_.is_visible();
        if (id == "core.settings")
            return settings_panel_ && settings_panel_->is_visible();
        return false;
    };
    // No toggle hook: each item runs its panel command (panel.toggle_* /
    // panel.open_settings), which handles the no-shell case itself.
    SpectraAppShell::add_core_panel_menu(*fallback_menu_bar_, this, panel_hooks);
    return *fallback_menu_bar_;
}

void ImGuiIntegration::draw_fallback_menus()
{
    ui::shell::MenuBar& bar = fallback_menu_bar();
    ui::shell::SpectraAppShell::sync_plugin_export_menu(bar, this);
    if (const uint64_t now = recent().revision(); now != fallback_recent_revision_)
    {
        ui::shell::SpectraAppShell::sync_recent_layouts_menu(bar, this);
        fallback_recent_revision_ = now;
    }
    bar.draw_inline([this](const char* label, const MenuItemsFn& items)
                    { draw_menubar_menu(label, items); },
                    [this](const char* label) { return menubar_menu_width(label); });
}

float ImGuiIntegration::menubar_menu_width(const char* label) const
{
    ImGui::PushFont(font_menubar_);
    const float text = ImGui::CalcTextSize(label).x;
    ImGui::PopFont();
    // The padding of the button in draw_menubar_menu().
    return text + 2.0f * ui::tokens::SPACE_3 * ui::overlay_scale();
}

// ─── Legacy Methods (removed — use SpectraAppShell / draw_command_bar) ────────

// ─── Legacy Panel Drawing Methods ──────────────────────────────────────────

// Helper for drawing dropdown menus — modern 2026 style with:
//   • auto-close on mouse leave
//   • hover-switch between adjacent menus
//   • popup anchored to button's bottom-left corner
void ImGuiIntegration::resolve_menu_move()
{
    menu_to_open_.clear();
    if (menu_move_ == MenuMove::Close && is_menu_open())
        return;   // its popup does it
    const MenuMove move = std::exchange(menu_move_, MenuMove::None);
    const size_t   n    = menu_button_rects_.size();
    if (n == 0 || move == MenuMove::None || move == MenuMove::Close)
        return;
    size_t at = 0;
    for (size_t i = 0; i < n; ++i)
    {
        if (move != MenuMove::First && menu_button_rects_[i].first == open_menu_label_)
            at = (move == MenuMove::Next ? i + 1 : i + n - 1) % n;
    }
    menu_to_open_ = menu_button_rects_[at].first;
}

void ImGuiIntegration::draw_menubar_menu(const char* label, const MenuItemsFn& items)
{
    if (menu_button_rects_frame_ != ImGui::GetFrameCount())
        resolve_menu_move();
    const auto& colors       = theme_colors();
    const float ui_s         = ui::overlay_scale();
    bool        menu_is_open = open_menu_label_ == label;

    ImGui::PushFont(font_menubar_);
    // Menu labels read at the same weight as body text so navigation feels intentional.
    ui::Color menu_text = menu_is_open ? colors.accent_hover : colors.text_primary;
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ImVec4(menu_text.r,
                                 menu_text.g,
                                 menu_text.b,
                                 menu_is_open ? 1.0f : ui::tokens::COMMAND_BAR_MENU_TEXT_ALPHA));
    // Glass-pill open/hover/active states (translucent accent tint, rounded).
    ui::Color menu_bg = ui::control_surface_color(colors, menu_is_open, false);
    ImGui::PushStyleColor(ImGuiCol_Button,
                          ImVec4(menu_bg.r, menu_bg.g, menu_bg.b, menu_is_open ? 0.80f : 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.12f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.24f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(ui::tokens::SPACE_3 * ui_s, (ui::tokens::SPACE_2 + 1.0f) * ui_s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::tokens::RADIUS_MD * ui_s);

    // Remember button rect for popup positioning and auto-close
    ImVec2 btn_pos     = ImGui::GetCursorScreenPos();
    bool   clicked     = ImGui::Button(label);
    ImVec2 btn_size    = ImGui::GetItemRectSize();
    ImVec2 btn_max     = ImVec2(btn_pos.x + btn_size.x, btn_pos.y + btn_size.y);
    bool   btn_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup);
    if (menu_button_rects_frame_ != ImGui::GetFrameCount())
    {
        menu_button_rects_.clear();
        menu_button_rects_frame_ = ImGui::GetFrameCount();
    }
    menu_button_rects_.emplace_back(label, Rect{btn_pos.x, btn_pos.y, btn_size.x, btn_size.y});

    // Click opens this menu, and so do Alt, F10 and the arrows from the menu next to it
    const bool by_key = menu_to_open_ == label;
    if (clicked || by_key)
    {
        SPECTRA_LOG_DEBUG("menu", (by_key ? "Key open: " : "Click open: ") + std::string(label));
        ImGui::OpenPopup(label);
        open_menu_label_ = label;
        open_submenu_label_.clear();
    }

    // Hover-switch: if another menu is open and user hovers this button, switch
    if (btn_hovered && !open_menu_label_.empty() && open_menu_label_ != label)
    {
        SPECTRA_LOG_DEBUG("menu",
                          "Hover switch: " + std::string(open_menu_label_) + " -> " + label);
        ImGui::OpenPopup(label);
        open_menu_label_ = label;
        open_submenu_label_.clear();
    }

    // Anchor popup at button's bottom-left corner (not at mouse position)
    const float popup_y = btn_max.y + 2.0f * ui_s;
    ImGui::SetNextWindowPos(ImVec2(btn_pos.x, popup_y));
    // A menu taller than the room below the button scrolls inside the window
    // instead of running off its bottom edge (QA S3-33).
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(0.0f, 0.0f),
        ImVec2(FLT_MAX,
               std::max(ImGui::GetIO().DisplaySize.y - popup_y - ui::tokens::SPACE_2 * ui_s,
                        4.0f * ImGui::GetFrameHeight())));

    // Modern popup styling
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_2 * ui_s, ui::tokens::SPACE_2 * ui_s));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, ui::tokens::RADIUS_LG * ui_s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ui::tokens::SPACE_2 * ui_s, ui::tokens::SPACE_1 * ui_s));
    ImGui::PushStyleColor(
        ImGuiCol_PopupBg,
        ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(
        ImGuiCol_Border,
        ImVec4(colors.border_subtle.r, colors.border_subtle.g, colors.border_subtle.b, 0.4f));

    if (ImGui::BeginPopup(label))
    {
        // Track that this menu is the open one
        open_menu_label_ = label;

        const ImVec2 popup_pos  = ImGui::GetWindowPos();
        const ImVec2 popup_size = ImGui::GetWindowSize();

        if (by_key)
            ui::show_keyboard_choice();

        // Esc, F10 and Alt close the menu; Ctrl+K closes it and opens the
        // command palette (an open popup otherwise keeps the keyboard).
        const bool opened_now  = ImGui::IsWindowAppearing();   // by the same F10
        const bool close_asked = std::exchange(menu_move_, MenuMove::None) == MenuMove::Close;
        const bool esc_pressed = close_asked || ImGui::IsKeyPressed(ImGuiKey_Escape, false)
                                 || (!opened_now && ImGui::IsKeyPressed(ImGuiKey_F10, false));
        const bool palette_keys = ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift
                                  && !ImGui::GetIO().KeyAlt
                                  && ImGui::IsKeyPressed(ImGuiKey_K, false);
        if (esc_pressed || palette_keys)
        {
            ImGui::CloseCurrentPopup();
            open_menu_label_.clear();
            open_submenu_label_.clear();
            if (palette_keys && command_registry_)
                command_registry_->execute("app.command_palette");
        }

        // Multi-layer soft shadow behind popup (elevation 3)
        ImDrawList* bg_dl        = ImGui::GetBackgroundDrawList();
        float       popup_shadow = ui::tokens::ELEVATION_3_SPREAD * ui_s;
        for (int si = 1; si <= 4; ++si)
        {
            float st    = static_cast<float>(si) / 4.0f;
            float soff  = popup_shadow * st;
            float salph = 0.12f * (1.0f - st * 0.7f);
            bg_dl->AddRectFilled(
                ImVec2(popup_pos.x + soff * 0.3f, popup_pos.y + soff * 0.5f),
                ImVec2(popup_pos.x + popup_size.x + soff * 0.5f, popup_pos.y + popup_size.y + soff),
                IM_COL32(0, 0, 0, static_cast<int>(salph * 255)),
                ui::tokens::RADIUS_LG * ui_s + soff * 0.5f);
        }

        menu_arrow_used_ = false;
        draw_menu_rows(items(), 0);

        // Left and Right go to the menu next to this one.
        if (!menu_arrow_used_ && !opened_now && is_menu_open())
        {
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false))
                menu_move_ = MenuMove::Previous;
            else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false))
                menu_move_ = MenuMove::Next;
        }

        ImGui::EndPopup();
    }
    else
    {
        // Popup closed (e.g. by clicking outside) — clear tracking if this was the open one
        if (open_menu_label_ == label)
        {
            open_menu_label_.clear();
            open_submenu_label_.clear();
        }
    }

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
    ImGui::PopFont();
}

// Rows of a command-bar menu popup: [check] [icon] label ..... shortcut, plus
// cascading submenus (MenuItem::children) that open to the right on hover.
bool ImGuiIntegration::draw_menu_rows(const std::vector<MenuItem>& items, int depth)
{
    const auto& colors = theme_colors();
    // ── Row layout: [check] [icon] label ............ shortcut ──
    // Columns are reserved only when some item in this menu uses them, so
    // plain menus keep their compact look.
    struct RowText
    {
        std::string_view label;
        std::string_view shortcut;
    };
    auto split_row = [](const ImGuiIntegration::MenuItem& it) -> RowText
    {
        // Legacy items may still encode the shortcut as "Label\tShortcut".
        std::string_view l   = it.label;
        const size_t     tab = l.find('\t');
        if (tab != std::string_view::npos && it.shortcut.empty())
            return {l.substr(0, tab), l.substr(tab + 1)};
        return {l, it.shortcut};
    };

    const float ui_s      = ui::overlay_scale();
    const float gap       = ui::tokens::SPACE_2 * ui_s;
    const float pad_x     = gap;
    const float line_h    = ImGui::GetTextLineHeight();
    const float item_h    = line_h + 10.0f * ui_s;
    const float check_w   = line_h * 0.8f;
    bool        has_check = false;
    bool        has_icon  = false;
    float       max_label = 0.0f;
    float       max_short = 0.0f;
    for (const auto& item : items)
    {
        if (item.label.empty())
            continue;
        const RowText row = split_row(item);
        has_check         = has_check || static_cast<bool>(item.checked);
        has_icon          = has_icon || item.icon != 0;
        max_label =
            std::max(max_label,
                     ImGui::CalcTextSize(row.label.data(), row.label.data() + row.label.size()).x);
        if (!row.shortcut.empty())
        {
            max_short = std::max(
                max_short,
                ImGui::CalcTextSize(row.shortcut.data(), row.shortcut.data() + row.shortcut.size())
                    .x);
        }
    }
    const float check_col   = has_check ? check_w + gap : 0.0f;
    const float icon_sz     = line_h;
    const float icon_col    = has_icon ? icon_sz + gap : 0.0f;
    const float label_x     = pad_x + check_col + icon_col;
    bool        has_submenu = false;
    for (const auto& item : items)
        has_submenu = has_submenu || !item.children.empty();
    const float chevron_w = has_submenu ? line_h : 0.0f;
    const float short_gap = (max_short > 0.0f || has_submenu) ? ui::tokens::SPACE_6 * ui_s : 0.0f;
    const float row_w = label_x + max_label + short_gap + std::max(max_short, chevron_w) + pad_x;

    auto to_u32 = [](const ui::Color& c, float a)
    { return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, a)); };

    int  row_index  = 0;
    bool close_menu = false;
    for (const auto& item : items)
    {
        if (item.label.empty())
        {
            ImGui::Dummy(ImVec2(0, 2.0f * ui_s));
            ImGui::PushStyleColor(ImGuiCol_Separator,
                                  ImVec4(colors.border_subtle.r,
                                         colors.border_subtle.g,
                                         colors.border_subtle.b,
                                         0.3f));
            ImGui::Separator();
            ImGui::PopStyleColor();
            ImGui::Dummy(ImVec2(0, 2.0f * ui_s));
            continue;
        }

        if (item.heading)
        {
            ImGui::Indent(pad_x);
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(colors.text_tertiary.r,
                                         colors.text_tertiary.g,
                                         colors.text_tertiary.b,
                                         1.0f));
            ImGui::TextUnformatted(item.label.c_str());
            ImGui::PopStyleColor();
            ImGui::Unindent(pad_x);
            continue;
        }

        // Null callback + non-empty label → disabled / grayed-out item.
        // text_tertiary is the theme field for placeholders / disabled text.
        const bool    is_submenu = !item.children.empty();
        const bool    enabled    = is_submenu || static_cast<bool>(item.callback);
        const RowText row        = split_row(item);
        const bool    checked    = item.checked && item.checked();

        // The row whose cascade is open keeps the hover highlight.
        const bool sub_open = is_submenu && depth == 0 && open_submenu_label_ == item.label;

        ImGui::PushID(row_index++);
        ImGui::PushStyleColor(ImGuiCol_Header,
                              sub_open ? ImVec4(colors.accent_subtle.r,
                                                colors.accent_subtle.g,
                                                colors.accent_subtle.b,
                                                0.5f)
                                       : ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(
            ImGuiCol_HeaderHovered,
            ImVec4(colors.accent_subtle.r, colors.accent_subtle.g, colors.accent_subtle.b, 0.5f));
        ImGui::PushStyleColor(
            ImGuiCol_HeaderActive,
            ImVec4(colors.accent_muted.r, colors.accent_muted.g, colors.accent_muted.b, 0.7f));
        ImGuiSelectableFlags sel_flags =
            enabled ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_Disabled;
        if (item.keep_open || is_submenu)
            sel_flags |= ImGuiSelectableFlags_NoAutoClosePopups;
        const bool clicked =
            ImGui::Selectable("##menu_item", sub_open, sel_flags, ImVec2(row_w, item_h));
        // The open cascade is a popup above this one: still track hover here so
        // moving to another row switches or closes it.
        // With the arrows the choice only passes over a cascade: Right or Enter opens it.
        const bool row_hovered =
            !ui::choosing_with_keyboard()
            && ImGui::IsItemHovered(depth == 0 ? ImGuiHoveredFlags_AllowWhenBlockedByPopup
                                               : ImGuiHoveredFlags_None);
        const bool right_pressed = is_submenu && depth == 0 && ImGui::IsItemFocused()
                                   && ImGui::IsKeyPressed(ImGuiKey_RightArrow, false);
        menu_arrow_used_ = menu_arrow_used_ || right_pressed;
        const bool tip_hovered =
            item.tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        ImGui::PopStyleColor(3);
        const ImVec2 rmin = ImGui::GetItemRectMin();
        const ImVec2 rmax = ImGui::GetItemRectMax();

        if (tip_hovered)
        {
            const std::string tip = item.tooltip();
            if (!tip.empty())
                ImGui::SetTooltip("%s", tip.c_str());
        }
        const float text_y   = rmin.y + (item_h - line_h) * 0.5f;
        ImDrawList* dl       = ImGui::GetWindowDrawList();
        const ImU32 text_col = enabled ? to_u32(colors.text_primary, colors.text_primary.a)
                                       : to_u32(colors.text_tertiary, colors.text_tertiary.a);

        if (checked)
        {
            ImGui::RenderCheckMark(dl,
                                   ImVec2(rmin.x + pad_x, rmin.y + (item_h - check_w) * 0.5f),
                                   to_u32(colors.accent, enabled ? 1.0f : 0.5f),
                                   check_w);
        }
        if (item.icon != 0 && font_icon_)
        {
            const char* glyph        = ui::icon_str(static_cast<ui::Icon>(item.icon));
            const ImU32 icon_col_u32 = checked
                                           ? to_u32(colors.accent, enabled ? 1.0f : 0.5f)
                                           : to_u32(colors.text_secondary, enabled ? 0.9f : 0.5f);
            dl->AddText(font_icon_,
                        icon_sz * 0.9f,
                        ImVec2(rmin.x + pad_x + check_col, rmin.y + (item_h - icon_sz) * 0.5f),
                        icon_col_u32,
                        glyph);
        }
        dl->AddText(ImVec2(rmin.x + label_x, text_y), text_col, visual_order(row.label).c_str());
        if (is_submenu && font_icon_)
        {
            const char* glyph = ui::icon_str(ui::Icon::ChevronRight);
            const float gsz   = line_h * 0.6f;
            dl->AddText(font_icon_,
                        gsz,
                        ImVec2(rmax.x - pad_x - gsz, rmin.y + (item_h - gsz) * 0.5f),
                        to_u32(colors.text_secondary, 0.9f),
                        glyph);
        }
        else if (!row.shortcut.empty())
        {
            const float sw =
                ImGui::CalcTextSize(row.shortcut.data(), row.shortcut.data() + row.shortcut.size())
                    .x;
            dl->AddText(ImVec2(rmax.x - pad_x - sw, text_y),
                        to_u32(colors.text_tertiary, enabled ? 1.0f : 0.6f),
                        row.shortcut.data(),
                        row.shortcut.data() + row.shortcut.size());
        }

        // Cascading submenu (one level): hovering the row opens it to the right;
        // hovering another row of this menu closes it.
        if (depth == 0)
        {
            if (row_hovered || right_pressed || (is_submenu && clicked))
                open_submenu_label_ = is_submenu ? item.label : std::string();
            if (is_submenu)
            {
                const char* sub_id = "##cascade";
                if (open_submenu_label_ == item.label)
                {
                    if (!ImGui::IsPopupOpen(sub_id))
                        ImGui::OpenPopup(sub_id);
                    ImGui::SetNextWindowPos(ImVec2(rmax.x + gap, rmin.y - gap));
                    if (ImGui::BeginPopup(sub_id))
                    {
                        if (ImGui::IsWindowFocused()
                            && ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false))
                        {
                            ImGui::CloseCurrentPopup();
                            open_submenu_label_.clear();
                            menu_arrow_used_ = true;
                        }
                        if (draw_menu_rows(item.children, depth + 1))
                        {
                            ImGui::CloseCurrentPopup();
                            close_menu = true;
                        }
                        ImGui::EndPopup();
                    }
                }
                else if (ImGui::IsPopupOpen(sub_id) && ImGui::BeginPopup(sub_id))
                {
                    ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                }
            }
        }
        ImGui::PopID();

        if (clicked && enabled && !is_submenu)
        {
            ui::log_ui_action("menu", row.label, "ok");
            item.callback();
            if (!item.keep_open)
            {
                open_menu_label_.clear();
                close_menu = true;
            }
        }
    }

    // A submenu item ran: close the top-level menu too.
    if (depth == 0 && close_menu)
    {
        ImGui::CloseCurrentPopup();
        open_menu_label_.clear();
        open_submenu_label_.clear();
    }

    return close_menu;
}

// ─── Layout-Based Drawing Methods ─────────────────────────────────────────────

bool ImGuiIntegration::menu_button_rect(std::string_view label, Rect& out) const
{
    for (const auto& [name, rect] : menu_button_rects_)
    {
        if (name == label)
        {
            out = rect;
            return true;
        }
    }
    return false;
}

bool ImGuiIntegration::begin_command_bar()
{
    if (!layout_manager_)
    {
        SPECTRA_LOG_WARN("ui", "begin_command_bar called but layout_manager_ is null");
        command_bar_began_ = false;
        return false;
    }

    SPECTRA_LOG_TRACE("ui", "Beginning command bar");

    Rect bounds = layout_manager_->command_bar_rect();
    ImGui::SetNextWindowPos(ImVec2(bounds.x, bounds.y));
    ImGui::SetNextWindowSize(ImVec2(bounds.w, bounds.h));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                             | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings
                             | ImGuiWindowFlags_NoBringToFrontOnFocus
                             | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBackground;

    const float ui_s = theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_5 * ui_s, ui::tokens::SPACE_2 * ui_s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ui::tokens::COMMAND_BAR_ITEM_SPACING * ui_s, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border,
                          ImVec4(theme_colors().border_subtle.r,
                                 theme_colors().border_subtle.g,
                                 theme_colors().border_subtle.b,
                                 0.3f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

    command_bar_began_ = ImGui::Begin("##commandbar", nullptr, flags);
    if (!command_bar_began_)
        return false;

    SPECTRA_LOG_TRACE("ui", "Command bar window began successfully");

    // ── Header surface: subtle top accent line + bottom shadow + hairline ──
    {
        ImDrawList* bar_dl = ImGui::GetWindowDrawList();
        ImVec2      wpos   = ImGui::GetWindowPos();
        ImVec2      wsz    = ImGui::GetWindowSize();
        float       bottom = wpos.y + wsz.y;
        const auto& c      = theme_colors();
        const float glow   = theme_mgr_ ? theme_mgr_->effective_glow_intensity() : 0.0f;

        // Opaque command-bar base FIRST so top accent line & bottom border stay visible.
        bar_dl->AddRectFilled(ImVec2(wpos.x, wpos.y),
                              ImVec2(wpos.x + wsz.x, bottom),
                              IM_COL32(static_cast<uint8_t>(c.bg_primary.r * 255),
                                       static_cast<uint8_t>(c.bg_primary.g * 255),
                                       static_cast<uint8_t>(c.bg_primary.b * 255),
                                       255));

        // Very subtle top accent line (cyan/purple) — restrained, theme-aware.
        ui::Color top_line = c.accent.lerp(ui::Color::from_hex(0x60C0FF), 0.35f);
        int       top_a    = static_cast<int>((18.0f + 24.0f * glow) * c.accent_glow.a);
        bar_dl->AddLine(ImVec2(wpos.x, wpos.y),
                        ImVec2(wpos.x + wsz.x, wpos.y),
                        IM_COL32(static_cast<uint8_t>(top_line.r * 255),
                                 static_cast<uint8_t>(top_line.g * 255),
                                 static_cast<uint8_t>(top_line.b * 255),
                                 std::clamp(top_a, 0, 255)),
                        1.0f);

        // Multi-layer soft shadow below the bar
        float shadow_spread = ui::tokens::ELEVATION_2_SPREAD;
        for (int i = 0; i < 4; ++i)
        {
            float t     = static_cast<float>(i) / 4.0f;
            float alpha = 0.10f * (1.0f - t);
            float off   = shadow_spread * t;
            bar_dl->AddRectFilled(ImVec2(wpos.x, bottom),
                                  ImVec2(wpos.x + wsz.x, bottom + off + 1.0f),
                                  IM_COL32(0, 0, 0, static_cast<int>(alpha * 255)));
        }

        // Crisp hairline border at bottom edge
        bar_dl->AddLine(ImVec2(wpos.x, std::floor(bottom) - 1.0f),
                        ImVec2(wpos.x + wsz.x, std::floor(bottom) - 1.0f),
                        IM_COL32(static_cast<uint8_t>(c.border_subtle.r * 255),
                                 static_cast<uint8_t>(c.border_subtle.g * 255),
                                 static_cast<uint8_t>(c.border_subtle.b * 255),
                                 120),
                        1.0f);

        // Night-only Vision chrome: aurora wash + luminous perimeter.
        if (glow > 0.01f)
        {
            float glow_x0 = wpos.x + wsz.x * 0.55f;
            int   gv_a    = static_cast<int>((38.0f + 26.0f * glow) * glow);
            bar_dl->AddRectFilledMultiColor(ImVec2(glow_x0, wpos.y),
                                            ImVec2(wpos.x + wsz.x, bottom),
                                            IM_COL32(150, 60, 140, 0),
                                            IM_COL32(170, 60, 150, gv_a),
                                            IM_COL32(170, 60, 150, gv_a),
                                            IM_COL32(150, 60, 140, 0));

            const float bx0      = wpos.x;
            const float by0      = wpos.y;
            const float bx1      = wpos.x + wsz.x;
            const float by1      = std::floor(bottom) - 1.0f;
            ui::Color   cool     = c.accent.lerp(ui::Color::from_hex(0x5C8CC0), 0.30f);
            int         cool_a   = static_cast<int>((42.0f + 26.0f * glow) * glow);
            const ImU32 cool_col = IM_COL32(static_cast<uint8_t>(cool.r * 255),
                                            static_cast<uint8_t>(cool.g * 255),
                                            static_cast<uint8_t>(cool.b * 255),
                                            std::clamp(cool_a, 0, 255));
            bar_dl->AddRect(ImVec2(bx0, by0), ImVec2(bx1, by1), cool_col, 0.0f, 0, 1.0f);

            const int   viol_a = static_cast<int>((80.0f + 55.0f * glow) * glow);
            const ImU32 vio    = IM_COL32(175, 105, 195, std::clamp(viol_a, 0, 255));
            const ImU32 vio0   = IM_COL32(165, 95, 180, 0);
            bar_dl->AddRectFilledMultiColor(ImVec2(bx1 - 1.5f, by0),
                                            ImVec2(bx1, by1),
                                            vio,
                                            vio,
                                            vio,
                                            vio);
            bar_dl->AddRectFilledMultiColor(ImVec2(glow_x0, by0),
                                            ImVec2(bx1, by0 + 1.5f),
                                            vio0,
                                            vio,
                                            vio,
                                            vio0);
            bar_dl->AddRectFilledMultiColor(ImVec2(glow_x0, by1 - 1.5f),
                                            ImVec2(bx1, by1),
                                            vio0,
                                            vio,
                                            vio,
                                            vio0);
        }
    }

    return true;
}

void ImGuiIntegration::end_command_bar()
{
    if (command_bar_began_)
    {
        ImGui::End();
        command_bar_began_ = false;
    }
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(2);
}

void ImGuiIntegration::draw_command_bar()
{
    if (!begin_command_bar())
    {
        end_command_bar();
        return;
    }

    {
        const float ui_s = theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f;
        // ── App title/brand on the left — round S icon + clean wordmark ──
        {
            const auto& c      = theme_colors();
            ImDrawList* dl     = ImGui::GetWindowDrawList();
            float       bar_h  = ImGui::GetWindowSize().y;
            ImVec2      cursor = ImGui::GetCursorScreenPos();
            // Center against the true window vertical midline (cursor.y already
            // includes the bar's top padding, which would bias everything down).
            float cy = ImGui::GetWindowPos().y + bar_h * 0.5f;

            // Round Spectra icon, vertically centered in the bar.
            float logo_sz = 26.0f * ui_s;
            float lx      = std::floor(cursor.x);
            float ly      = std::floor(cy - logo_sz * 0.5f);
            float text_x  = lx + logo_sz + ui::tokens::SPACE_3 * ui_s;

            if (corner_logo_texture_id_)
            {
                dl->AddImage(imgui_texture_id_from_u64(corner_logo_texture_id_),
                             ImVec2(lx, ly),
                             ImVec2(lx + logo_sz, ly + logo_sz));
            }

            ImGui::PushFont(font_title_);
            const char* letters = "SPECTRA";
            float       font_sz = font_title_->LegacySize * 0.88f * ui_s;
            float       text_y  = cy - font_sz * 0.5f;
            float       spacing = 1.5f * ui_s;

            float total_w = 0.0f;
            for (const char* p = letters; *p; ++p)
            {
                char ch[2] = {*p, 0};
                total_w += ImGui::CalcTextSize(ch).x + spacing;
            }
            total_w -= spacing;   // no trailing space

            {
                float gx  = text_x;
                int   idx = 0;
                int   len = static_cast<int>(strlen(letters));
                for (const char* p = letters; *p; ++p, ++idx)
                {
                    char  ch[2] = {*p, 0};
                    float cw    = ImGui::CalcTextSize(ch).x;
                    (void)len;
                    (void)idx;
                    dl->AddText(font_title_,
                                font_sz,
                                ImVec2(gx, text_y),
                                IM_COL32(static_cast<uint8_t>(c.text_secondary.r * 255),
                                         static_cast<uint8_t>(c.text_secondary.g * 255),
                                         static_cast<uint8_t>(c.text_secondary.b * 255),
                                         235),
                                ch);
                    gx += cw + spacing;
                }
            }

            // Advance ImGui cursor past the entire brand block (icon + wordmark).
            float brand_w =
                (text_x - cursor.x) + total_w + ui::tokens::COMMAND_BAR_BRAND_TO_HOME_GAP * ui_s;
            ImGui::Dummy(ImVec2(brand_w, font_sz));
            ImGui::PopFont();
        }

        ImGui::SameLine();

        // Home button: dark glass tile, soft cyan halo, single icon (no double-draw).
        {
            const auto& header_colors = theme_colors();
            const float glow          = theme_mgr_ ? theme_mgr_->effective_glow_intensity() : 0.0f;

            const float home_btn = 28.0f * ui_s;
            // As high as the menu buttons next to it (see draw_menubar_menu()).
            ImGui::PushFont(font_menubar_);
            const float home_h = ImGui::GetFontSize() + 2.0f * (ui::tokens::SPACE_2 + 1.0f) * ui_s;
            ImGui::PopFont();
            ImGui::PushFont(font_icon_);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::tokens::RADIUS_MD * ui_s);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0, 0, 0, 0));

            if (ImGui::Button("##home_btn", ImVec2(home_btn, home_h)))
            {
                SPECTRA_LOG_DEBUG("ui_button", "Home button clicked - setting reset_view flag");
                reset_view_ = true;
                SPECTRA_LOG_DEBUG("ui_button", "Reset view flag set successfully");
            }

            ImVec2      mn  = ImGui::GetItemRectMin();
            ImVec2      mx  = ImGui::GetItemRectMax();
            ImDrawList* hdl = ImGui::GetWindowDrawList();
            ImVec2      ctr((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
            const bool  hovered = ImGui::IsItemHovered();

            // Soft light house, faint glow, no tile/border/halo.
            // Only a subtle hover background tile appears on interaction.
            if (hovered)
            {
                ui::Color fill = header_colors.bg_tertiary;
                hdl->AddRectFilled(mn,
                                   mx,
                                   IM_COL32(static_cast<uint8_t>(fill.r * 255),
                                            static_cast<uint8_t>(fill.g * 255),
                                            static_cast<uint8_t>(fill.b * 255),
                                            140),
                                   ui::tokens::RADIUS_MD * ui_s);
            }

            const char* home_icon = ui::icon_str(ui::Icon::Home);
            const float icon_sz   = font_icon_->LegacySize * 0.70f * ui_s;
            ImVec2      isz       = font_icon_->CalcTextSizeA(icon_sz, FLT_MAX, 0.0f, home_icon);
            ImVec2      ipos(ctr.x - isz.x * 0.5f, ctr.y - isz.y * 0.5f);

            if (glow > 0.01f)
            {
                ui::Color halo = header_colors.accent.lerp(ui::Color::from_hex(0x96B4E6), 0.35f);
                hdl->AddText(font_icon_,
                             icon_sz,
                             ImVec2(ipos.x, ipos.y),
                             IM_COL32(static_cast<uint8_t>(halo.r * 255),
                                      static_cast<uint8_t>(halo.g * 255),
                                      static_cast<uint8_t>(halo.b * 255),
                                      static_cast<int>((40.0f + 30.0f * glow) * glow)),
                             home_icon);
            }
            ui::Color icon_col = header_colors.text_secondary;
            hdl->AddText(font_icon_,
                         icon_sz,
                         ipos,
                         IM_COL32(static_cast<uint8_t>(icon_col.r * 255),
                                  static_cast<uint8_t>(icon_col.g * 255),
                                  static_cast<uint8_t>(icon_col.b * 255),
                                  255),
                         home_icon);

            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                deferred_tooltip_ = "Original View (Home)";
            }

            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar(2);
            ImGui::PopFont();
        }

        ImGui::SameLine(0.0f, ui::tokens::COMMAND_BAR_HOME_TO_MENU_GAP * ui_s);

        if (app_shell_)
        {
            app_shell_->sync_before_frame();
            app_shell_->draw_menus_inline();
        }
        else
        {
            // No shell bound (e.g. embedded surfaces): same menu model as the
            // app shell, see SpectraAppShell::populate_core_menus.
            draw_fallback_menus();
        }

        // Axes and Transforms are menus of the app shell (after Plot, before
        // Tools and Help): see SpectraAppShell::populate_core_menus.
        (void)font_heading_;
    }

    end_command_bar();
}

// Axes menu — link/unlink axes across subplots (2D and 3D).  Every item runs
// the axes.* registry command (also in the palette).
std::vector<ImGuiIntegration::MenuItem> ImGuiIntegration::axes_menu_items()
{
    std::vector<MenuItem> axes_items;

    // Commands that act on the current plot (the last one clicked).
    auto command_in = [this](std::vector<MenuItem>& items, const char* label, const char* id)
    {
        const Command* cmd = command_registry_->find(id);
        if (!cmd)
            return;
        const std::string reason = cmd->unavailable_reason();
        MenuItem          item(label, nullptr);
        if (reason.empty())
            item.callback = [this, id]()
            {
                if (command_registry_)
                    command_registry_->execute(id);
            };
        else
            item.tooltip = [reason]() { return reason; };
        if (cmd->checked)
            item.checked = [on = cmd->checked()]() { return on; };
        items.push_back(std::move(item));
    };
    auto command = [&](const char* label, const char* id) { command_in(axes_items, label, id); };
    if (command_registry_ && command_registry_->find("axes.toggle_x_datetime"))
    {
        command("X Axis as Date/Time", "axes.toggle_x_datetime");
        MenuItem zones("Time Zone");
        command_in(zones.children, "As in the Data", "axes.time_zone_data");
        command_in(zones.children, "UTC", "axes.time_zone_utc");
        command_in(zones.children, "Local Time", "axes.time_zone_local");
        zones.children.emplace_back("", nullptr);
        command_in(zones.children, "Other...", "axes.edit_properties");
        axes_items.push_back(std::move(zones));
        command("Log Scale (X Axis)", "axes.toggle_x_log");
        command("Log Scale (Y Axis)", "axes.toggle_y_log");
        command("Add Subplot Below", "figure.add_subplot_below");
        command("Add Subplot Right", "figure.add_subplot_right");
        axes_items.emplace_back("", nullptr);
    }

    std::vector<Axes*>   axes2d;
    std::vector<Axes3D*> axes3d;
    if (current_figure_)
    {
        for (auto& ax : current_figure_->axes_mut())
            if (ax)
                axes2d.push_back(ax.get());
        for (auto& ab : current_figure_->all_axes_mut())
            if (auto* a3 = dynamic_cast<Axes3D*>(ab.get()))
                axes3d.push_back(a3);
    }
    const size_t n3d         = axes3d.size();
    const bool   can_link    = axis_link_mgr_ && (axes2d.size() >= 2 || n3d >= 2);
    const bool   can_link_3d = axis_link_mgr_ && n3d >= 2;

    auto link_item = [&](const char* label, const char* id, LinkAxis axis, bool enabled)
    {
        MenuItem item(label,
                      enabled ? std::function<void()>(
                                    [this, id]()
                                    {
                                        if (command_registry_)
                                            command_registry_->execute(id);
                                    })
                              : nullptr);
        if (shortcut_manager_ && command_registry_)
            item.shortcut = menu_shortcut_text(shortcut_manager_, command_registry_, id);
        const bool linked =
            axis_link_mgr_ && subplots_all_linked(*axis_link_mgr_, axes2d, axes3d, axis);
        item.checked = [linked]() { return linked; };
        if (!enabled)
            item.tooltip = [axis]() -> std::string
            {
                return axis == LinkAxis::Z ? "Needs two or more 3D subplots in the figure"
                                           : "Needs two or more subplots in the figure";
            };
        axes_items.push_back(std::move(item));
    };
    link_item("Link X Axes", "axes.link_x", LinkAxis::X, can_link);
    link_item("Link Y Axes", "axes.link_y", LinkAxis::Y, can_link);
    link_item("Link Z Axes", "axes.link_z", LinkAxis::Z, can_link_3d);
    link_item("Link All Axes", "axes.link_all", LinkAxis::All, can_link);
    axes_items.emplace_back("", nullptr);
    {
        MenuItem item("Link X Across All Figures",
                      [this]()
                      {
                          if (command_registry_)
                              command_registry_->execute("axes.link_x_all_figures");
                      });
        axes_items.push_back(std::move(item));
    }
    {
        const bool any_links =
            axis_link_mgr_
            && (axis_link_mgr_->group_count() > 0 || n3d >= 2
                || std::ranges::any_of(axes2d,
                                       [](const Axes* a)
                                       { return shares_axis(*a, LinkAxis::Both); }));
        MenuItem item("Unlink All",
                      any_links ? std::function<void()>(
                                      [this]()
                                      {
                                          if (command_registry_)
                                              command_registry_->execute("axes.unlink_all");
                                      })
                                : nullptr);
        axes_items.push_back(std::move(item));
    }

    return axes_items;
}

ImGuiIntegration::MenuItem ImGuiIntegration::command_menu_item(const std::string&    label,
                                                               const std::string&    command_id,
                                                               std::function<void()> direct,
                                                               bool                  enabled)
{
    MenuItem item(label);
    if (!command_registry_ || !command_registry_->find(command_id))
    {
        if (enabled)
            item.callback = std::move(direct);
        return item;
    }
    if (enabled)
        item.callback = [this, command_id]() { command_registry_->execute(command_id); };
    if (shortcut_manager_)
        item.shortcut = menu_shortcut_text(shortcut_manager_, command_registry_, command_id);
    return item;
}

void ImGuiIntegration::run_filter(data::FilterKind kind)
{
    if (!current_figure_)
        return;
    if (!filter_asks(kind))
    {
        const auto           targets = transform_targets();
        data::FilterSettings settings;
        settings.kind = kind;
        if (!targets.needs_selection())
            apply_filter(targets.targets, settings);
        return;
    }
    FilterDialog::Host host;
    host.targets = [this]() { return transform_targets(); };
    host.select  = [this](const auto& targets) { select_transform_targets(targets); };
    host.apply   = [this](const auto& targets, const data::FilterSettings& settings)
    { return apply_filter(targets, settings); };
    host.output        = [this]() { return transform_output_; };
    host.set_output    = [this](SeriesTransformMode m) { set_transform_output(m); };
    host.time_unit     = [this]() { return spectrum_time_unit_; };
    host.set_time_unit = [this](SpectrumTimeUnit u) { spectrum_time_unit_ = u; };
    filter_dialog_.set_host(std::move(host));
    filter_dialog_.open(kind);
}

std::string ImGuiIntegration::apply_filter(const std::vector<SeriesTransformTarget>& targets,
                                           const data::FilterSettings&               settings)
{
    const auto          refusal = std::make_shared<FilterRefusal>();
    SeriesTransformSpec spec    = filter_transform_spec(settings, refusal);
    spec.x_unit                 = spectrum_time_unit_;
    const auto result           = apply_series_transform(targets,
                                               spec,
                                               transform_output_,
                                               undo_manager_,
                                               series_transform_hooks());
    if (refusal->why.empty())
    {
        tell_transform(result, spec, transform_output_, filter_info(settings.kind).name);
        return {};
    }
    const std::string name = targets.size() > 1 && refusal->applied < targets.size()
                                 ? targets[refusal->applied].series->label()
                                 : "";
    return name.empty() ? refusal->why : name + ": " + refusal->why;
}

void ImGuiIntegration::open_fit(Series* series)
{
    FitDialog::Host host;
    host.figure       = [this]() { return current_figure_; };
    host.cursor_range = [this](const Figure& figure)
    { return data_interaction_ ? data_interaction_->cursor_range(figure) : std::nullopt; };
    host.added = [this](const std::string& equation, const std::string& text)
    {
        if (!toasts_)
            return;
        const auto id = toasts_->success("Curve added", equation);
        toasts_->set_action(id, "Copy", [text]() { ImGui::SetClipboardText(text.c_str()); });
    };
    host.undo = undo_manager_;
    fit_dialog_.set_host(std::move(host));
    fit_dialog_.open(series);
}

void ImGuiIntegration::select_transform_targets(const std::vector<SeriesTransformTarget>& targets)
{
    selection_ctx_.clear();
    if (!current_figure_)
        return;
    for (const auto& t : targets)
    {
        int ax_idx = 0;
        int s_idx  = 0;
        for (size_t a = 0; a < current_figure_->axes().size(); ++a)
            if (const Axes* own = current_figure_->axes()[a].get();
                own && (own == t.axes || own->twin() == t.axes))
                ax_idx = static_cast<int>(a);
        for (size_t k = 0; k < t.axes->series().size(); ++k)
            if (t.axes->series()[k].get() == t.series)
                s_idx = static_cast<int>(k);
        selection_ctx_.add_series(current_figure_, t.axes, t.axes, ax_idx, t.series, s_idx);
    }
}

void ImGuiIntegration::sync_transform_commands()
{
    if (!command_registry_)
        return;
    std::vector<std::string> names = TransformRegistry::instance().available_transforms();
    if (transform_commands_in_ == command_registry_ && names == transform_command_names_)
        return;

    TransformCommandActions actions;
    actions.apply             = [this](const std::string& name) { apply_menu_transform(name); };
    actions.apply_unavailable = [this]() -> std::string
    {
        if (!current_figure_)
            return "No figure is open";
        const auto targets = transform_targets();
        if (targets.targets.empty())
            return "No line or scatter series in the current plot";
        return targets.needs_selection() ? "Select a series first" : "";
    };
    actions.combine             = [this](SeriesCombineOp op) { apply_menu_combine(op); };
    actions.combine_unavailable = [this](SeriesCombineOp op) -> std::string
    {
        if (!current_figure_)
            return "No figure is open";
        const auto targets = transform_targets();
        const auto entries = combine_menu_entries(
            targets.from_selection ? targets.targets : std::vector<SeriesTransformTarget>{});
        for (const auto& entry : entries)
            if (entry.op == op && !entry.enabled)
                return entry.tooltip;
        return {};
    };
    actions.filter             = [this](data::FilterKind kind) { run_filter(kind); };
    actions.custom_formula     = [this]() { open_transform_dialog(); };
    actions.dialog_unavailable = [this]() -> std::string
    { return current_figure_ ? "" : "No figure is open"; };
    spectra::sync_transform_commands(*command_registry_, names, actions);
    transform_command_names_ = std::move(names);
    transform_commands_in_   = command_registry_;
}

std::vector<ImGuiIntegration::MenuItem> ImGuiIntegration::transforms_menu_items()
{
    sync_transform_commands();

    // Target and mode are shown at the top so the user knows what a
    // click changes; every apply is one undoable step.
    const auto targets =
        resolve_transform_targets(selection_ctx_, current_figure_, transform_current_plot());

    // With nothing selected a transform applies only when the plot has one
    // series; with several, the menu asks for a selection (S2-08).
    const bool has_targets = !targets.targets.empty() && !targets.needs_selection();

    std::vector<MenuItem> xform_items;
    auto                  names = TransformRegistry::instance().available_transforms();
    xform_items.reserve(names.size() + 6);

    xform_items.emplace_back(describe_transform_targets(targets), nullptr);
    if (targets.needs_selection())
    {
        const std::string label =
            "Select All " + std::to_string(targets.targets.size()) + " Series in Plot";
        MenuItem select_all(label,
                            [this, list = targets.targets]() { select_transform_targets(list); });
        select_all.keep_open = true;
        xform_items.push_back(std::move(select_all));
    }

    // Where every transform below puts its result; clicking keeps the menu open.
    {
        MenuItem heading("Put Result In", nullptr);
        heading.heading = true;
        xform_items.push_back(std::move(heading));
        struct Output
        {
            SeriesTransformMode mode;
            const char*         label;
            const char*         tooltip;
        };
        static constexpr Output OUTPUTS[] = {
            {SeriesTransformMode::Copy,
             "Same Plot",
             "Adds the result to the plot; the source stays"},
            {SeriesTransformMode::NewSubplot,
             "New Subplot",
             "Puts the result in a new subplot below; the source stays"},
            {SeriesTransformMode::Overwrite,
             "Replace Source",
             "Changes the data of the source series (Ctrl+Z undoes)"},
        };
        for (const auto& o : OUTPUTS)
        {
            MenuItem item(o.label, [this, mode = o.mode]() { set_transform_output(mode); });
            item.checked   = [this, mode = o.mode]() { return transform_output_ == mode; };
            item.tooltip   = [tip = o.tooltip]() -> std::string { return tip; };
            item.keep_open = true;
            xform_items.push_back(std::move(item));
        }
    }
    xform_items.emplace_back("", nullptr);

    // One series from several selected ones.
    {
        const std::vector<SeriesTransformTarget> selected =
            targets.from_selection ? targets.targets : std::vector<SeriesTransformTarget>{};
        MenuItem combine("Combine Selected Series");
        for (const auto& entry : combine_menu_entries(selected))
        {
            MenuItem item = command_menu_item(
                entry.label,
                combine_command_id(entry.op),
                [this, op = entry.op]() { apply_menu_combine(op); },
                entry.enabled);
            item.tooltip = [tip = entry.tooltip]() { return tip; };
            combine.children.push_back(std::move(item));
        }
        xform_items.push_back(std::move(combine));
    }

    // Grouped under headings (Math, Scale, Calculus, Signal, Plugins), each
    // item saying what it does on hover (S5-23).
    for (const auto& group : transform_menu_groups(names))
    {
        MenuItem heading(group.heading, nullptr);
        heading.heading = true;
        xform_items.push_back(std::move(heading));
        for (const auto& entry : group.entries)
        {
            MenuItem item = command_menu_item(
                entry.label,
                transform_command_id(entry.name),
                [this, name = entry.name]() { apply_menu_transform(name); },
                has_targets);
            if (targets.needs_selection())
                item.tooltip = []() -> std::string
                { return "Select the series to transform first (click a line)"; };
            else
                item.tooltip = [tip = entry.tooltip]() { return tip; };
            xform_items.push_back(std::move(item));
        }
    }
    {
        MenuItem heading("Filter", nullptr);
        heading.heading = true;
        xform_items.push_back(std::move(heading));
        for (const FilterInfo& info : filter_infos())
        {
            const bool asks = filter_asks(info.kind);
            MenuItem   item = command_menu_item(
                std::string(info.name) + (asks ? "..." : ""),
                info.command,
                [this, kind = info.kind]() { run_filter(kind); },
                asks || has_targets);
            item.tooltip = [tip = std::string(info.tooltip)]() { return tip; };
            xform_items.push_back(std::move(item));
        }
    }

    xform_items.emplace_back("", nullptr);
    xform_items.push_back(command_menu_item("Custom Formula...",
                                            TRANSFORM_FORMULA_COMMAND,
                                            [this]() { open_transform_dialog(); }));

    // Spectrum / spectrogram of the one target in a new figure (S5-14).
    if (command_registry_ && command_registry_->find("data.show_spectrum"))
    {
        const bool one_target = targets.targets.size() == 1;
        xform_items.emplace_back("", nullptr);
        static constexpr const char* SPECTRUM_IDS[] = {"data.show_spectrum",
                                                       "data.show_spectrogram"};
        for (const char* id : SPECTRUM_IDS)
        {
            const Command* cmd = command_registry_->find(id);
            if (!cmd)
                continue;
            MenuItem item(cmd->label,
                          one_target
                              ? std::function<void()>([this, cmd_id = std::string(id)]()
                                                      { command_registry_->execute(cmd_id); })
                              : nullptr);
            if (!one_target)
                item.tooltip = []() -> std::string
                { return "Select one line or scatter series first (click a line)"; };
            xform_items.push_back(std::move(item));
        }
        // On a spectrum tab: read its source again (a live series grew, S5-32).
        if (spectrum_is_active_ && spectrum_is_active_()
            && command_registry_->find("data.refresh_spectrum"))
            xform_items.emplace_back("Refresh Spectrum",
                                     [this]()
                                     { command_registry_->execute("data.refresh_spectrum"); });
    }

    return xform_items;
}

void ImGuiIntegration::set_settings_store(ui::settings::SettingsStore* store)
{
    recent_.recheck();
    settings_store_ = store;
    if (!settings_store_)
        return;
    transform_output_ = settings_store_->data().transform_output;
    plugin_scan_dirs_ = settings_store_->data().plugin_scan_dirs;
    // Saved Custom Formula presets are back in the Transforms menu (S5-33).
    for (const auto& p : settings_store_->data().formula_presets)
        ui::register_formula_preset(p.name, p.formula, p.to_x);
    inspector_.set_new_figure_style(
        [store](Figure& fig) { ui::settings::apply_plot_defaults(fig, store->data().plot); });
}

void ImGuiIntegration::save_plugin_scan_dirs()
{
    if (!settings_store_ || settings_store_->data().plugin_scan_dirs == plugin_scan_dirs_)
        return;
    settings_store_->data_mut().plugin_scan_dirs = plugin_scan_dirs_;
    settings_store_->notify_change();
}

void ImGuiIntegration::save_plugin_switch(const std::string& path, bool enabled)
{
    if (!settings_store_)
        return;
    auto& off = settings_store_->data_mut().disabled_plugins;
    std::erase(off, path);
    if (!enabled)
        off.push_back(path);
    settings_store_->notify_change();
}

void ImGuiIntegration::set_transform_output(SeriesTransformMode mode)
{
    transform_output_ = mode;
    if (settings_store_ && settings_store_->data().transform_output != mode)
    {
        settings_store_->data_mut().transform_output = mode;
        settings_store_->notify_change();
    }
}

SeriesTransformTargets ImGuiIntegration::transform_targets() const
{
    return resolve_transform_targets(selection_ctx_, current_figure_, transform_current_plot());
}

Axes* ImGuiIntegration::transform_current_plot() const
{
    if (!input_handler_)
        return nullptr;
    // Hovering clears active_axes() once the mouse leaves the plots for the
    // menu bar, so the plot clicked last is the "current plot".
    if (Axes* ax = input_handler_->last_pressed_axes())
        return ax;
    return input_handler_->active_axes();
}

SeriesTransformHooks ImGuiIntegration::series_transform_hooks()
{
    SeriesTransformHooks hooks;
    // Undo of a copy removes it at the frame's safe point, like Delete Series.
    hooks.remove_series = [this](AxesBase* owner, Series* s) { defer_series_removal(owner, s); };
    // The figure that owns the target axes: the step is recorded on it.
    hooks.figure_of = [this](Axes* ax) -> Figure*
    {
        const series_ops::Host&   host = series_ops_host();
        const series_ops::AxesRef ref  = series_ops::find_axes(host, ax);
        if (Figure* fig = ref.axes && host.figure ? host.figure(ref.figure) : nullptr)
            return fig;
        // A host without a figure registry (headless): the figure on screen.
        if (current_figure_)
            for (const auto& own : current_figure_->axes())
                if (own && (own.get() == ax || own->twin() == ax))
                    return current_figure_;
        return nullptr;
    };
    return hooks;
}

void ImGuiIntegration::run_transform(const std::vector<SeriesTransformTarget>& targets,
                                     SeriesTransformSpec                       spec,
                                     SeriesTransformMode                       mode,
                                     const std::string&                        name)
{
    spec.x_unit = spectrum_time_unit_;
    const auto result =
        apply_series_transform(targets, spec, mode, undo_manager_, series_transform_hooks());
    tell_transform(result, spec, mode, name);
}

void ImGuiIntegration::tell_transform(const SeriesTransformResult& result,
                                      const SeriesTransformSpec&   spec,
                                      SeriesTransformMode          mode,
                                      const std::string&           name)
{
    SPECTRA_LOG_INFO("transform", "{}: applied to {} series", spec.description, result.applied);
    if (!toasts_)
        return;
    if (result.applied == 0 && mode == SeriesTransformMode::NewSubplot)
        toasts_->warning(
            "No subplot added",
            "The result has no samples, or the figure has 3D plots, which take no subplot");
    // The view the user chose is kept, and cuts off a part of the result.
    if (!result.outside_view.empty() && input_handler_)
    {
        const auto id =
            toasts_->info("Part of the result is outside the view", "The zoom was kept");
        toasts_->set_action(id,
                            "Fit",
                            [this, ax = LivePtr<Axes>(result.outside_view.front())]()
                            {
                                if (input_handler_ && ax)
                                    input_handler_->fit_axes_with_links(ax, "Auto-fit axes");
                            });
    }
    // Samples without a value (Log10 of values <= 0) are gaps: say so (S5-22).
    if (const auto gaps = transform_gaps_message(result, name); !gaps.empty())
        toasts_->warning(
            (spec.series_name.empty() ? name : spec.series_name) + ": some samples have no value",
            gaps);
}

void ImGuiIntegration::apply_menu_combine(SeriesCombineOp op)
{
    if (!current_figure_)
        return;
    const auto targets =
        resolve_transform_targets(selection_ctx_, current_figure_, transform_current_plot());
    SeriesTransformSpec spec;
    if (!targets.from_selection || !make_combine_spec(targets.targets, op, spec))
        return;   // the menu item is disabled
    run_transform(targets.targets, spec, transform_output_, "Combine");
}

void ImGuiIntegration::apply_menu_transform(const std::string& name)
{
    if (!current_figure_)
        return;
    const auto targets =
        resolve_transform_targets(selection_ctx_, current_figure_, transform_current_plot());
    if (targets.needs_selection())
        return;   // the menu item is disabled; never guess which series
    if (transform_asks_parameters(name))
    {
        xform_param_name_ = name;
        xform_param_open_ = true;
        return;
    }
    SeriesTransformSpec spec;
    if (!make_registry_transform_spec(name, spec))
        return;
    run_transform(targets.targets, spec, transform_output_, name);
}

void ImGuiIntegration::open_transform_dialog()
{
    if (custom_transform_dialog_.is_open())
        return;
    custom_transform_dialog_.set_fonts(font_body_, font_heading_, font_title_);
    custom_transform_dialog_.set_undo_manager(undo_manager_);
    custom_transform_dialog_.set_output_binding([this]() { return transform_output_; },
                                                [this](SeriesTransformMode m)
                                                { set_transform_output(m); });
    custom_transform_dialog_.set_time_unit_binding([this]() { return spectrum_time_unit_; },
                                                   [this](SpectrumTimeUnit u)
                                                   { spectrum_time_unit_ = u; });
    custom_transform_dialog_.set_series_transform_hooks(series_transform_hooks());
    custom_transform_dialog_.set_settings_store(settings_store_);
    custom_transform_dialog_.set_toast_queue(toasts_);
    custom_transform_dialog_.open(current_figure_);
    custom_transform_dialog_.preselect(
        resolve_transform_targets(selection_ctx_, current_figure_, transform_current_plot()));
}

void ImGuiIntegration::draw_plugins_panel()
{
    if (!show_plugins_panel_)
        return;

    ImGui::SetNextWindowPos(ui::shell::floating_panel_pos(2), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(760.0f * ui::overlay_scale(), 520.0f * ui::overlay_scale()),
                             ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Plugins", &show_plugins_panel_))
    {
        ImGui::End();
        return;
    }

    // The panel is narrow when it is docked: buttons go on in the next row.
    const auto same_line_if_fits = [](const char* label)
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        const float       width = ImGui::CalcTextSize(label).x + 2.0f * style.FramePadding.x;
        const float       right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
        if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= right)
            ImGui::SameLine();
    };

    if (!plugin_manager_)
    {
        ImGui::TextUnformatted("Plugin manager is not available in this runtime.");
        ImGui::End();
        return;
    }

    ImGui::TextWrapped("Manage runtime plugins and extension points.");
    ImGui::Separator();

    if (ImGui::Button("Load Plugin...") && native_dialogs_enabled())
    {
    #ifdef _WIN32
        const char* pattern = "*.dll";
    #elif defined(__APPLE__)
        const char* pattern = "*.dylib";
    #else
        const char* pattern = "*.so";
    #endif
        ask_open_path_async("Load Plugin",
                            {pattern},
                            "Plugins",
                            PluginManager::default_plugin_dir(),
                            [this](const std::string& path)
                            {
                                std::string why;
                                plugin_panel_status_ =
                                    plugin_manager_ && plugin_manager_->load_plugin(path, &why)
                                        ? "Loaded: " + path
                                        : "Failed to load: " + path + "\n" + why;
                            });
    }

    const auto scan = [this](const char* what, const std::vector<std::string>& dirs)
    {
        const auto result =
            plugin_manager_->load_from(dirs,
                                       settings_store_ ? settings_store_->data().disabled_plugins
                                                       : std::vector<std::string>{});
        plugin_panel_status_ = std::string(what) + ": loaded " + std::to_string(result.loaded)
                               + ", failed " + std::to_string(result.failures.size());
        for (const std::string& failure : result.failures)
            plugin_panel_status_ += "\n" + failure;
    };
    same_line_if_fits("Scan Plugin Dirs");
    if (ImGui::Button("Scan Plugin Dirs"))
    {
        std::vector<std::string> dirs = {PluginManager::default_plugin_dir()};
        dirs.insert(dirs.end(), plugin_scan_dirs_.begin(), plugin_scan_dirs_.end());
        scan("Scan complete", dirs);
    }

    same_line_if_fits("Rescan Default");
    if (ImGui::Button("Rescan Default"))
        scan("Default scan", {PluginManager::default_plugin_dir()});

    if (!plugin_panel_status_.empty())
    {
        ImGui::Spacing();
        ImGui::TextWrapped("%s", plugin_panel_status_.c_str());
    }

    ImGui::Separator();

    // Native plugins: loaded at start-up only, shown with why one is not.
    if (native_status_provider_)
    {
        const std::vector<NativePluginStatus> native = native_status_provider_();
        if (!native.empty())
        {
            ImGui::SeparatorText("Native plugins");
            const auto&  c     = ui::theme();
            const ImVec4 muted = ImVec4(c.text_secondary.r,
                                        c.text_secondary.g,
                                        c.text_secondary.b,
                                        c.text_secondary.a);
            const auto   rows  = plugins_panel_native_rows(native);
            for (size_t i = 0; i < native.size(); ++i)
            {
                ImGui::PushID(static_cast<int>(i));
                if (native_enable_handler_)
                {
                    // Off: detached from every window now, not loaded on the
                    // next start.
                    bool enabled = native[i].enabled;
                    if (ui::widgets::checkbox_field("##native_enabled", enabled))
                        native_enable_handler_(native[i].name, enabled);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s",
                                          enabled ? "Enabled: uncheck to turn this plugin off"
                                                  : "Disabled: check to turn this plugin on");
                    ImGui::SameLine();
                }
                // Reasons can be long (a dlopen error with its path): wrap them.
                const bool dim = !native[i].loaded || !native[i].enabled;
                if (dim)
                    ImGui::PushStyleColor(ImGuiCol_Text, muted);
                ImGui::TextWrapped("%s", rows[i].c_str());
                if (dim)
                    ImGui::PopStyleColor();
                if (!native[i].path.empty() && ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", native[i].path.c_str());
                ImGui::PopID();
            }
            ImGui::Separator();
        }
    }

    auto plugins = plugin_manager_->plugins();

    // Files that a scan leaves out, with the box that brings them back.
    const std::vector<std::string> switched_off =
        settings_store_ ? settings_store_->data().disabled_plugins : std::vector<std::string>{};
    bool any_off = false;
    for (const std::string& path : switched_off)
    {
        std::error_code ec;
        if (std::any_of(plugins.begin(),
                        plugins.end(),
                        [&path](const PluginEntry& p) { return p.path == path; })
            || !std::filesystem::exists(path, ec))
            continue;
        if (!std::exchange(any_off, true))
            ImGui::SeparatorText("Switched off");
        ImGui::PushID(path.c_str());
        bool enabled = false;
        if (ImGui::Checkbox("##plugin_enabled", &enabled))
        {
            save_plugin_switch(path, true);
            std::string why;
            plugin_panel_status_ = plugin_manager_->load_plugin(path, &why)
                                       ? "Loaded: " + path
                                       : "Failed to load: " + path + "\n" + why;
        }
        ImGui::SetItemTooltip("Disabled: check to load this plugin");
        ImGui::SameLine();
        ImGui::TextWrapped("%s", path.c_str());
        ImGui::PopID();
    }

    if (plugins.empty())
    {
        ImGui::SeparatorText("Your plugins");
        ImGui::TextWrapped("None yet. Press Load Plugin..., or put a plugin into the default "
                           "folder and press Rescan Default.");
    }

    std::string unload_name;
    for (const auto& plugin : plugins)
    {
        ImGui::PushID(plugin.name.c_str());
        ImGui::SeparatorText(plugin.name.c_str());
        ImGui::Text("Version: %s", plugin.version.empty() ? "(unknown)" : plugin.version.c_str());
        ImGui::Text("Author: %s", plugin.author.empty() ? "(unknown)" : plugin.author.c_str());
        ImGui::TextWrapped("Description: %s",
                           plugin.description.empty() ? "(none)" : plugin.description.c_str());
        ImGui::TextWrapped("Path: %s", plugin.path.c_str());
        ImGui::TextWrapped("%s", plugin_manager_->contributions(plugin).c_str());

        const auto& pc = theme_colors();
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImVec4(pc.warning.r, pc.warning.g, pc.warning.b, 1.0f));
        for (const std::string& notice : plugin_manager_->notices(plugin))
            ImGui::TextWrapped("%s", notice.c_str());
        ImGui::PopStyleColor();
        if (plugin.diagnostics.quarantined)
        {
            ImGui::TextColored(ImVec4(pc.error.r, pc.error.g, pc.error.b, 1.0f),
                               "QUARANTINED (%zu faults): %s",
                               plugin.diagnostics.fault_count,
                               plugin.diagnostics.last_fault_reason.empty()
                                   ? "Repeated callback errors"
                                   : plugin.diagnostics.last_fault_reason.c_str());
        }
        else if (plugin.diagnostics.fault_count > 0)
        {
            ImGui::TextColored(ImVec4(pc.warning.r, pc.warning.g, pc.warning.b, 1.0f),
                               "Warnings: %zu fault(s) — %s",
                               plugin.diagnostics.fault_count,
                               plugin.diagnostics.last_fault_reason.c_str());
        }

        bool enabled = plugin.enabled;
        if (ui::widgets::checkbox_field("Enabled", enabled))
        {
            plugin_manager_->set_plugin_enabled(plugin.name, enabled);
            save_plugin_switch(plugin.path, enabled);
        }

        ImGui::SameLine();
        if (ImGui::Button("Unload"))
            unload_name = plugin.name;

        ImGui::PopID();
    }

    if (!unload_name.empty())
    {
        if (plugin_manager_->unload_plugin(unload_name))
            plugin_panel_status_ = "Unloaded: " + unload_name;
        else
            plugin_panel_status_ = "Failed to unload: " + unload_name;
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Plugin folders"))
    {
        // Where "Rescan Default" looks (S5-30): plugins are found only there and
        // in the folders added below, at start too.
        ImGui::TextWrapped("Default folder: %s", PluginManager::default_plugin_dir().c_str());

        ImGui::Spacing();
        ImGui::TextUnformatted("Custom scan directories:");
        // A side panel is narrow: the folder keeps a readable width, its buttons go
        // under it.
        const float room = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(
            room > 420.0f * ui::overlay_scale() ? room - 200.0f * ui::overlay_scale() : room);
        ImGui::InputText("##plugin_scan_dir", plugin_scan_dir_buf_, sizeof(plugin_scan_dir_buf_));
        same_line_if_fits("Browse...");
        const bool add_dir = std::exchange(plugin_scan_dir_chosen_, false);
        if (ImGui::Button("Browse...") && native_dialogs_enabled())
            ask_open_folder_async("Plugin folder to scan",
                                  PluginManager::default_plugin_dir(),
                                  [this](const std::string& path)
                                  {
                                      std::snprintf(plugin_scan_dir_buf_,
                                                    sizeof(plugin_scan_dir_buf_),
                                                    "%s",
                                                    path.c_str());
                                      plugin_scan_dir_chosen_ = true;
                                  });
        same_line_if_fits("Add Dir");
        if (ImGui::Button("Add Dir") || add_dir)
        {
            std::string dir = plugin_scan_dir_buf_;
            if (!dir.empty())
            {
                if (std::find(plugin_scan_dirs_.begin(), plugin_scan_dirs_.end(), dir)
                    == plugin_scan_dirs_.end())
                {
                    plugin_scan_dirs_.push_back(dir);
                    save_plugin_scan_dirs();
                }
                plugin_scan_dir_buf_[0] = '\0';
            }
        }

        for (size_t i = 0; i < plugin_scan_dirs_.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            ImGui::TextWrapped("%s", plugin_scan_dirs_[i].c_str());
            same_line_if_fits("Remove");
            if (ImGui::SmallButton("Remove"))
            {
                plugin_scan_dirs_.erase(plugin_scan_dirs_.begin() + static_cast<long>(i));
                save_plugin_scan_dirs();
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
    }

    ImGui::End();
}

void ImGuiIntegration::draw_chrome_backdrops()
{
    if (!layout_manager_ || !theme_mgr_)
        return;

    ImDrawList*                   bg    = ImGui::GetBackgroundDrawList();
    const auto&                   c     = theme_colors();
    const ui::ThemeGlassSettings& glass = theme_mgr_->glass();
    const float                   glow  = theme_mgr_->effective_glow_intensity();

    // Outer halo + shell frame (strokes only — never fill the canvas rect).
    if (ImGuiViewport* vp = ImGui::GetMainViewport())
    {
        ImVec2 vp_min = vp->Pos;
        ImVec2 vp_max = ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y);
        ui::glass_draw::draw_window_edge_glow(bg, vp_min, vp_max, glow);

        ImVec2 win_min = ImVec2(vp->Pos.x + 1.0f, vp->Pos.y + 1.0f);
        ImVec2 win_max = ImVec2(vp->Pos.x + vp->Size.x - 1.0f, vp->Pos.y + vp->Size.y - 1.0f);
        ui::glass_draw::draw_app_shell_frame(bg, win_min, win_max, glow);
    }

    auto draw_zone = [&](const Rect& zone, ui::GlassSurface surface, float rounding)
    {
        if (zone.w < 1.0f || zone.h < 1.0f)
            return;
        ui::glass_draw::draw_glass_rect(bg,
                                        ImVec2(zone.x, zone.y),
                                        ImVec2(zone.x + zone.w, zone.y + zone.h),
                                        rounding,
                                        c,
                                        glass,
                                        surface,
                                        glow);
    };

    if (command_bar_visible_)
        draw_zone(layout_manager_->command_bar_rect(), ui::GlassSurface::Toolbar, 0.0f);

    if (show_nav_rail_)
    {
        Rect nr = layout_manager_->nav_rail_rect();
        if (glow <= 0.01f)
        {
            // Dark/light: flush rail panel — no floating glass inset.
            draw_zone(nr, ui::GlassSurface::Toolbar, 0.0f);
        }
        else
        {
            const float inset = LayoutManager::NAV_RAIL_FRAME_INSET * ui::overlay_scale();
            if (nr.w > inset * 2.0f + 8.0f && nr.h > inset * 2.0f + 8.0f)
            {
                draw_zone(
                    Rect{nr.x + inset, nr.y + inset, nr.w - inset * 2.0f, nr.h - inset * 2.0f},
                    ui::GlassSurface::Toolbar,
                    ui::tokens::RADIUS_LG * ui::overlay_scale());
            }
            else
            {
                draw_zone(nr, ui::GlassSurface::Toolbar, ui::tokens::RADIUS_LG);
            }
        }
    }

    if (layout_manager_->left_panel_rect().w >= 1.0f)
        draw_zone(layout_manager_->left_panel_rect(), ui::GlassSurface::Panel, 0.0f);

    if (layout_manager_->is_inspector_visible())
        draw_zone(layout_manager_->inspector_rect(),
                  ui::GlassSurface::Panel,
                  ui::tokens::RADIUS_LG);

    // Status bar uses its own Vision navy + cyan top line in draw_status_bar().
}

void ImGuiIntegration::draw_nav_rail()
{
    // A host with an extra draw callback draws its own nav rail there.
    // show_nav_rail_ still reserves layout width for the rail zone.
    if (extra_draw_cb_)
        return;

    if (app_shell_)
    {
        app_shell_->draw_nav_rail();
        return;
    }

    if (!layout_manager_ || !show_nav_rail_)
        return;

    Rect bounds = layout_manager_->nav_rail_rect();
    if (bounds.w < 1.0f || bounds.h < 1.0f)
        return;

    // Wheel-scrollable (no scrollbar) so short windows can reach every item.
    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing
        | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground;

    float rail_w = bounds.w;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, ui::tokens::SPACE_3));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));

    ImGui::SetNextWindowPos(ImVec2(bounds.x, bounds.y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(rail_w, bounds.h), ImGuiCond_Always);

    if (ImGui::Begin("##navrail", nullptr, flags))
    {
        // Rail container: subtle right-edge shadow + hairline separator.
        {
            ImDrawList* dl            = ImGui::GetWindowDrawList();
            float       right_edge    = bounds.x + rail_w;
            float       shadow_spread = ui::tokens::ELEVATION_1_SPREAD;
            for (int i = 0; i < 4; ++i)
            {
                float t     = static_cast<float>(i) / 4.0f;
                float alpha = 0.09f * (1.0f - t);
                float off   = shadow_spread * t;
                dl->AddRectFilled(ImVec2(right_edge, bounds.y),
                                  ImVec2(right_edge + off + 1.0f, bounds.y + bounds.h),
                                  IM_COL32(0, 0, 0, static_cast<int>(alpha * 255)));
            }

            // Hairline border on right edge
            dl->AddLine(ImVec2(right_edge - 1.0f, bounds.y),
                        ImVec2(right_edge - 1.0f, bounds.y + bounds.h),
                        ImGui::ColorConvertFloat4ToU32(ImVec4(theme_colors().border_subtle.r,
                                                              theme_colors().border_subtle.g,
                                                              theme_colors().border_subtle.b,
                                                              0.52f)),
                        1.0f);
        }

        ImFont* label_font = font_heading_;   // 12.5px — compact labels
        float   btn_w      = rail_w;
        float   btn_scale =
            layout_manager_->nav_rail_cell_scale(LayoutManager::NAV_RAIL_FALLBACK_BUTTON_COUNT,
                                                 LayoutManager::NAV_RAIL_SEPARATOR_COUNT);

        // Separator: subtle hairline with spacing tokens.
        auto draw_separator = [&]()
        {
            ImGui::Dummy(ImVec2(0, ui::tokens::SPACE_2 * btn_scale));
            float  sep_inset = ui::tokens::SPACE_4 * btn_scale;
            ImVec2 p0        = ImVec2(ImGui::GetWindowPos().x + sep_inset,
                               std::floor(ImGui::GetCursorScreenPos().y));
            ImVec2 p1        = ImVec2(ImGui::GetWindowPos().x + rail_w - sep_inset, p0.y);
            ImGui::GetWindowDrawList()->AddLine(p0,
                                                p1,
                                                IM_COL32(theme_colors().border_subtle.r * 255,
                                                         theme_colors().border_subtle.g * 255,
                                                         theme_colors().border_subtle.b * 255,
                                                         32),
                                                1.0f);
            ImGui::Dummy(ImVec2(0, ui::tokens::SPACE_2 * btn_scale));
        };

        // ── Tool mode helper ──
        const bool only_3d  = only_3d_plots();
        auto       tool_btn = [&](ui::Icon icon, const char* label, ToolMode mode)
        {
            const bool  is_2d_only = only_3d && !ui::tool_works_in_3d(mode);
            const bool  is_active  = shown_tool() == mode;
            std::string tip        = tool_tooltip(label, mode);
            if (is_2d_only)
                tip += " (2D plots only — 3D uses drag to orbit, Shift+drag to pan)";
            else if (only_3d && mode == ToolMode::Pan)
                tip = "3D Orbit / Pan (drag to orbit, Shift+drag or middle-drag to pan)";
            if (is_2d_only)
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.42f);
            if (icon_label_button(ui::icon_str(icon),
                                  label,
                                  is_active,
                                  font_icon_,
                                  label_font,
                                  btn_w,
                                  btn_scale,
                                  tip.c_str())
                && !is_2d_only)
            {
                set_interaction_mode(mode);
            }
            if (is_2d_only)
                ImGui::PopStyleVar();
        };

        // ── Toggle helper (for panel/feature toggles) ──
        auto toggle_btn = [&](ui::Icon                     icon,
                              const char*                  label,
                              bool                         is_active,
                              const std::function<void()>& on_click)
        {
            if (icon_label_button(ui::icon_str(icon),
                                  label,
                                  is_active,
                                  font_icon_,
                                  label_font,
                                  btn_w,
                                  btn_scale,
                                  label))
            {
                on_click();
            }
        };

        // ── Group 1: Navigation tools ──
        tool_btn(ui::Icon::MousePointer, "Select", ToolMode::Select);
        tool_btn(ui::Icon::Hand, "Pan", ToolMode::Pan);
        tool_btn(ui::Icon::ZoomIn, "Zoom", ToolMode::BoxZoom);

        draw_separator();

        // ── Group 2: Analysis tools ──
        tool_btn(ui::Icon::Ruler, "Measure", ToolMode::Measure);
        tool_btn(ui::Icon::Cursors, "Cursors", ToolMode::Cursors);
        tool_btn(ui::Icon::Comment, "Annotate", ToolMode::Annotate);
        tool_btn(ui::Icon::VectorSquare, "ROI", ToolMode::ROI);

        draw_separator();

        // ── Group 3: Data tools ──
        toggle_btn(ui::Icon::MapPin,
                   "Data Tips",
                   (data_interaction_ != nullptr) && !data_interaction_->markers().empty(),
                   [this]()
                   {
                       if (data_interaction_)
                           data_interaction_->clear_markers();
                   });
        toggle_btn(ui::Icon::MagicWand,
                   "Transform",
                   custom_transform_dialog_.is_open(),
                   [this]() { open_transform_dialog(); });

        draw_separator();

        // ── Group 4: Panels ──
        toggle_btn(ui::Icon::Database,
                   "Data",
                   panel_open_ && active_section_ == Section::DataEditor,
                   [this]()
                   {
                       bool was_active = panel_open_ && active_section_ == Section::DataEditor;
                       if (was_active)
                       {
                           panel_open_ = false;
                           layout_manager_->set_inspector_visible(false);
                       }
                       else
                       {
                           active_section_ = Section::DataEditor;
                           panel_open_     = true;
                           layout_manager_->set_inspector_visible(true);
                       }
                   });
        toggle_btn(ui::Icon::Timeline,
                   "Timeline",
                   show_timeline_,
                   [this]() { show_timeline_ = !show_timeline_; });

        draw_separator();

        // ── Group 5: Utilities ──
        toggle_btn(ui::Icon::Broadcast,
                   "Topics",
                   (topics_panel_ != nullptr) && topics_panel_->is_visible(),
                   [this]()
                   {
                       if (command_registry_)
                           command_registry_->execute("panel.toggle_topics");
                   });
        toggle_btn(ui::Icon::Help,
                   "Help",
                   false,
                   [this]()
                   {
                       if (command_registry_)
                           command_registry_->execute("help.shortcuts");
                   });
    }
    ImGui::End();
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(5);
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
