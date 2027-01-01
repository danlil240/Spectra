#ifdef SPECTRA_USE_IMGUI

    #include "widgets.hpp"

    #include <algorithm>
    #include <cctype>
    #include <cfloat>
    #include <cmath>
    #include <cstdio>
    #include <cstdlib>
    #include <cstring>
    #include <format>
    #include <imgui.h>
    #include <imgui_internal.h>
    #include <iterator>
    #include <span>
    #include <unordered_map>
    #include <vector>

    #include "core/bidi.hpp"
    #include "core/time_zone.hpp"
    #include "field_focus.hpp"
    #include "field_layout.hpp"
    #include "popup_keys.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme_imgui.hpp"
    #include "ui/ui_interaction_log.hpp"

    #include <spectra/animator.hpp>

namespace spectra::ui::widgets
{

std::string name_label(std::string_view name)
{
    std::string text = visual_order(name);
    for (std::size_t at = 0; (at = text.find("##", at)) != std::string::npos; at += 2)
        text.insert(at + 1, 1, ' ');
    return text;
}

// ─── Section Animation State ─────────────────────────────────────────────────

static const char* current_animated_section_id_       = nullptr;
static bool        current_section_invisible_measure_ = false;

static float measure_section_content_height()
{
    const float  cursor_h    = ImGui::GetCursorPosY();
    const ImVec2 content_max = ImGui::GetWindowContentRegionMax();
    const ImVec2 content_min = ImGui::GetWindowContentRegionMin();
    const float  region_h    = content_max.y - content_min.y;
    return std::max(cursor_h, region_h);
}

static void begin_section_open_anim(SectionAnimState& anim)
{
    anim.anim_t              = 0.001f;
    anim.remeasure_on_expand = true;
    anim.clip_height         = 0.0f;
}

static std::unordered_map<std::string, SectionAnimState>& section_anim_map()
{
    static std::unordered_map<std::string, SectionAnimState> map;
    return map;
}

SectionAnimState& get_section_anim(const char* id)
{
    return section_anim_map()[id];
}

void update_section_animations(float dt, bool at_once)
{
    for (auto& [key, state] : section_anim_map())
    {
        const float target = state.target_open ? 1.0f : 0.0f;
        if (at_once || std::abs(state.anim_t - target) <= 0.001f)
        {
            state.anim_t = target;
            if (state.target_open)
                state.clip_height = state.content_height;
            continue;
        }

        const float     duration         = (target > state.anim_t) ? tokens::DURATION_SECTION_EXPAND
                                                                   : tokens::DURATION_SECTION_COLLAPSE;
        constexpr float kMaxProgressStep = 0.35f;
        const float     step             = std::min(dt / duration, kMaxProgressStep);
        if (target > state.anim_t)
            state.anim_t = std::min(target, state.anim_t + step);
        else
            state.anim_t = std::max(target, state.anim_t - step);
    }
}

bool any_section_animations_active()
{
    for (auto& [key, state] : section_anim_map())
    {
        const float target = state.target_open ? 1.0f : 0.0f;
        if (std::abs(state.anim_t - target) > 0.001f)
            return true;
    }
    return false;
}

// ─── Section Header ─────────────────────────────────────────────────────────

bool section_header(const char* label, bool* open, ImFont* font, bool as_written)
{
    const auto& c = theme();

    ImGui::PushID(label);

    const float  avail  = ImGui::GetContentRegionAvail().x;
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    const float  s      = overlay_scale();
    const float  hdr_h  = tokens::INSPECTOR_HEADER_H * s;

    begin_field_section(label);
    if (open && field_section_requested(label))
        *open = true;   // opened below, as when it changed externally

    // Invisible hit target — avoids ImGui Header colors that render an opaque accent bar.
    ImGui::InvisibleButton("##hdr", ImVec2(avail, hdr_h), ImGuiButtonFlags_EnableNav);
    const bool hovered = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked() || item_pressed_with_key();
    if (clicked && open)
    {
        log_ui_action("widget", label, "ok", "section_header");
        *open            = !*open;
        auto& anim       = get_section_anim(label);
        anim.target_open = *open;
        if (*open)
            begin_section_open_anim(anim);
        else
        {
            anim.clip_height         = anim.content_height;
            anim.remeasure_on_expand = false;
        }
    }

    // Subtle band behind the header row (rest / hover / pressed).
    {
        float bg_alpha = c.section_header_bg.a;
        if (hovered)
            bg_alpha = std::min(1.0f, bg_alpha + 0.08f);
        if (ImGui::IsItemActive())
            bg_alpha = std::min(1.0f, bg_alpha + 0.12f);

        const ImVec2 hdr_min = cursor;
        const ImVec2 hdr_max(cursor.x + avail, cursor.y + hdr_h);
        ImDrawList*  dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(hdr_min,
                          hdr_max,
                          IM_COL32(static_cast<uint8_t>(c.section_header_bg.r * 255),
                                   static_cast<uint8_t>(c.section_header_bg.g * 255),
                                   static_cast<uint8_t>(c.section_header_bg.b * 255),
                                   static_cast<uint8_t>(bg_alpha * 255)),
                          tokens::RADIUS_SM * s);
        if (hovered || ImGui::IsItemActive())
        {
            dl->AddRect(hdr_min,
                        hdr_max,
                        IM_COL32(static_cast<uint8_t>(c.border_subtle.r * 255),
                                 static_cast<uint8_t>(c.border_subtle.g * 255),
                                 static_cast<uint8_t>(c.border_subtle.b * 255),
                                 hovered ? 90 : 60),
                        tokens::RADIUS_SM * s);
        }
    }

    // Sync animation state if open changed externally
    if (open)
    {
        auto& anim = get_section_anim(label);
        if (*open != anim.was_open)
        {
            anim.target_open = *open;
            if (*open)
                begin_section_open_anim(anim);
            else
            {
                anim.clip_height         = anim.content_height;
                anim.remeasure_on_expand = false;
            }
            anim.was_open = *open;
        }
    }

    // Chevron + label vertically centered in the header band.
    const float text_h = ImGui::GetTextLineHeight();
    const float row_y  = cursor.y + std::max(0.0f, (hdr_h - text_h) * 0.5f);
    const float row_x  = cursor.x + tokens::SPACE_2 * s;
    ImGui::SetCursorScreenPos(ImVec2(row_x, row_y));

    float chevron_t = 1.0f;
    if (open)
    {
        auto& anim = get_section_anim(label);
        chevron_t  = anim.anim_t;
    }
    const char* chevron =
        (chevron_t > 0.5f) ? icon_str(Icon::ChevronDown) : icon_str(Icon::ChevronRight);
    ImFont* icon_f = icon_font(tokens::ICON_SM);
    if (icon_f)
        ImGui::PushFont(icon_f);
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, 0.8f));
    ImGui::TextUnformatted(chevron);
    ImGui::PopStyleColor();
    if (icon_f)
        ImGui::PopFont();

    ImGui::SameLine(0.0f, tokens::SPACE_2 * s);

    char upper_buf[128];
    {
        size_t i = 0;
        for (; label[i] && i < sizeof(upper_buf) - 1; ++i)
        {
            // Strip ImGui "##" ID suffix before rendering visible header text.
            if (label[i] == '#' && label[i + 1] == '#')
                break;
            upper_buf[i] =
                as_written ? label[i]
                           : static_cast<char>(std::toupper(static_cast<unsigned char>(label[i])));
        }
        upper_buf[i] = '\0';
    }
    if (font)
        ImGui::PushFont(font);
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, c.text_secondary.a));
    ImGui::TextUnformatted(upper_buf);
    ImGui::PopStyleColor();
    if (font)
        ImGui::PopFont();

    // Advance past the header band, then leave a gap before section content.
    ImGui::SetCursorScreenPos(ImVec2(cursor.x, cursor.y + hdr_h));
    ImGui::Dummy(ImVec2(0.0f, tokens::SPACE_1 * s));

    ImGui::PopID();

    if (!open)
        return true;
    auto& anim = get_section_anim(label);
    return *open || anim.anim_t > 0.001f;
}

bool begin_animated_section(const char* id)
{
    auto&       anim                   = get_section_anim(id);
    const float t                      = anim.anim_t;
    current_animated_section_id_       = id;
    current_section_invisible_measure_ = false;

    if (t <= 0.001f)
    {
        current_animated_section_id_ = nullptr;
        return false;
    }

    const float eased = ease::ease_in_out(t);
    const bool  animating =
        std::abs(t - (anim.target_open ? 1.0f : 0.0f)) > 0.001f || anim.remeasure_on_expand;

    if (anim.remeasure_on_expand)
    {
        // One-frame layout at 1px height (invisible) — captures ContentSize without
        // reserving the full expanded height in the parent layout.
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.0f);
        current_section_invisible_measure_ = true;
        set_field_section_settled(false);
        ImGui::BeginChild(id,
                          ImVec2(0.0f, 1.0f),
                          ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
        return true;
    }

    set_field_section_settled(!animating);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * eased);

    const float basis = anim.content_height > 1.0f ? anim.content_height : anim.clip_height;
    if (animating && basis > 1.0f)
    {
        const float visible_h = std::max(1.0f, basis * eased);
        ImGui::BeginChild(id,
                          ImVec2(0.0f, visible_h),
                          ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
    }
    else
    {
        ImGui::BeginChild(id,
                          ImVec2(0.0f, 0.0f),
                          ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
    }

    return true;
}

void end_animated_section()
{
    const char* id = current_animated_section_id_;
    if (id)
    {
        auto&       anim     = get_section_anim(id);
        const float measured = measure_section_content_height();
        if (measured > 1.0f)
        {
            anim.content_height = measured;
            if (anim.remeasure_on_expand)
            {
                anim.clip_height         = measured;
                anim.remeasure_on_expand = false;
            }
            else if (!anim.target_open)
            {
                anim.clip_height = measured;
            }
        }
    }

    ImGui::EndChild();

    if (current_section_invisible_measure_)
    {
        ImGui::PopStyleVar();   // Alpha (invisible measure)
        current_section_invisible_measure_ = false;
    }
    else
    {
        ImGui::PopStyleVar();   // Alpha (eased fade)
    }

    current_animated_section_id_ = nullptr;
    begin_field_section("");
    set_field_section_settled(true);
}

// ─── Separator ──────────────────────────────────────────────────────────────

void separator()
{
    const auto& c = theme();
    ImGui::PushStyleColor(ImGuiCol_Separator,
                          ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, 0.3f));
    ImGui::Separator();
    ImGui::PopStyleColor();
}

// ─── Info Row ───────────────────────────────────────────────────────────────

// Read-only "label   value" row.  The value starts at `fraction` of the row
// (or after a longer label); on a row too narrow for both it goes on its own
// line below, slightly indented, instead of being drawn over the label.
static void text_row(const char* label, const char* value, float fraction)
{
    const auto& c       = theme();
    const float row_x   = ImGui::GetCursorPosX();
    const float avail   = ImGui::GetContentRegionAvail().x;
    const float label_w = ImGui::CalcTextSize(label).x + ImGui::GetStyle().ItemSpacing.x;
    const float value_w = ImGui::CalcTextSize(value).x;

    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, c.text_secondary.a));
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();

    const RowLayout row = text_row_layout(avail, label_w, value_w, fraction);
    if (row.stacked)
        ImGui::SetCursorPosX(row_x + tokens::INSPECTOR_STACK_INDENT * overlay_scale());
    else
        ImGui::SameLine(row_x + row.value_x);

    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, c.text_primary.a));
    ImGui::TextUnformatted(value);
    ImGui::PopStyleColor();
}

void info_row(const char* label, const char* value)
{
    text_row(label, value, 0.45f);
}

// End of the visible part of an ImGui label ("Text##id" -> "Text").
static const char* visible_label_end(const char* label)
{
    const char* id = std::strstr(label, "##");
    return id ? id : label + std::strlen(label);
}

// ─── Field Label ────────────────────────────────────────────────────────────

// Label column for side-by-side "label | value" rows.  The value column starts
// INSPECTOR_LABEL_WIDTH after the label's own start (so section indentation does
// not eat into it) and grows for a label longer than the column, so a value
// field never overdraws its label.
//
// Below INSPECTOR_MIN_VALUE_WIDTH of value column (a narrow inspector) the row
// stacks: the label on its own line and the field full-width underneath.
static void field_label(const char* label)
{
    const auto& c       = theme();
    const float start_x = ImGui::GetCursorScreenPos().x;
    const float avail   = ImGui::GetContentRegionAvail().x;
    const float label_w =
        ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().ItemSpacing.x;
    const RowLayout row = field_row_layout(avail, label_w, overlay_scale());

    if (!row.stacked)
        ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, c.text_secondary.a));
    ImGui::TextUnformatted(label, visible_label_end(label));
    ImGui::PopStyleColor();
    if (row.stacked)
    {
        ImGui::SetCursorScreenPos(ImVec2(start_x, ImGui::GetCursorScreenPos().y));
        return;
    }
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(start_x + row.value_x, ImGui::GetCursorScreenPos().y));
}

// ─── Outline of an input ────────────────────────────────────────────────────

// The fill of a field, list or button is ~1.1:1 on the panel: without an edge
// a number reads as plain text.  The same 3:1 outline as a checkbox's, also
// inside panels that clear ImGuiCol_Border for their window (the Inspector).
static void push_input_outline()
{
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, to_imvec4(checkbox_border_color(theme())));
}

static void pop_input_outline()
{
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// ─── Color Field ────────────────────────────────────────────────────────────

bool color_field(const char* label, spectra::Color& color)
{
    const auto& c = theme();
    ImGui::PushID(label);

    bool changed = false;

    // 28×28 color swatch button, centred on the row like the label beside it
    const float s         = overlay_scale();
    const float swatch_sz = 28.0f * s;
    const float row_h     = std::max(ImGui::GetFrameHeight(), swatch_sz);
    ImVec2      cursor    = ImGui::GetCursorScreenPos();
    ImU32 col_u32  = ImGui::ColorConvertFloat4ToU32(ImVec4(color.r, color.g, color.b, color.a));
    ImDrawList* dl = ImGui::GetWindowDrawList();

    offer_field_focus(label);
    // Invisible button for interaction
    if (ImGui::InvisibleButton("##swatch", ImVec2(swatch_sz, row_h), ImGuiButtonFlags_EnableNav))
    {
        log_ui_action("widget", label, "ok", "color_swatch");
        ImGui::OpenPopup("##color_popover");
    }

    // Draw swatch (checkerboard alpha hint + filled rounded rect)
    cursor.y     = std::floor(cursor.y + (row_h - swatch_sz) * 0.5f);
    float radius = tokens::RADIUS_MD * s;
    if (color.a < 1.0f)
    {
        // Checkerboard behind translucent colors
        ImU32 ch_a = ImGui::ColorConvertFloat4ToU32(ImVec4(0.4f, 0.4f, 0.4f, 1.0f));
        ImU32 ch_b = ImGui::ColorConvertFloat4ToU32(ImVec4(0.6f, 0.6f, 0.6f, 1.0f));
        dl->AddRectFilled(cursor, ImVec2(cursor.x + swatch_sz, cursor.y + swatch_sz), ch_a, radius);
        float half = swatch_sz * 0.5f;
        dl->AddRectFilled(ImVec2(cursor.x + half, cursor.y),
                          ImVec2(cursor.x + swatch_sz, cursor.y + half),
                          ch_b,
                          radius,
                          ImDrawFlags_RoundCornersTopRight);
        dl->AddRectFilled(ImVec2(cursor.x, cursor.y + half),
                          ImVec2(cursor.x + half, cursor.y + swatch_sz),
                          ch_b,
                          radius,
                          ImDrawFlags_RoundCornersBottomLeft);
    }
    dl->AddRectFilled(cursor, ImVec2(cursor.x + swatch_sz, cursor.y + swatch_sz), col_u32, radius);
    // Border
    dl->AddRect(cursor,
                ImVec2(cursor.x + swatch_sz, cursor.y + swatch_sz),
                ImGui::ColorConvertFloat4ToU32(
                    ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, 0.5f)),
                radius);

    // Hover highlight
    if (ImGui::IsItemHovered())
    {
        dl->AddRect(
            ImVec2(cursor.x - 1, cursor.y - 1),
            ImVec2(cursor.x + swatch_sz + 1, cursor.y + swatch_sz + 1),
            ImGui::ColorConvertFloat4ToU32(ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.6f)),
            radius + 1,
            0,
            1.5f);
    }

    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);

    // Popover
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, tokens::RADIUS_LG * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(tokens::SPACE_3 * s, tokens::SPACE_3 * s));
    ImGui::PushStyleColor(ImGuiCol_PopupBg,
                          ImVec4(c.bg_elevated.r, c.bg_elevated.g, c.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border,
                          ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, 0.5f));

    if (ImGui::BeginPopup("##color_popover"))
    {
        float col[4] = {color.r, color.g, color.b, color.a};

        // Enter accepts and closes (Esc closes through app.cancel); while the
        // hex / RGB field is being typed in, Enter belongs to that field.
        if (!ImGui::IsAnyItemActive()
            && (ImGui::IsKeyPressed(ImGuiKey_Enter, false)
                || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
            ImGui::CloseCurrentPopup();

        // Hue wheel color picker with alpha bar
        if (ImGui::ColorPicker4("##picker",
                                col,
                                ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_AlphaBar
                                    | ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_InputRGB
                                    | ImGuiColorEditFlags_AlphaPreviewHalf))
        {
            color   = spectra::Color{col[0], col[1], col[2], col[3]};
            changed = true;
        }

        // Palette swatches from the current data palette, as auto series draw
        // them on the canvas (contrast-adjusted, ink slots in the theme
        // foreground).  Clicking one assigns exactly the colour shown.
        const auto palette = ThemeManager::instance().displayed_data_palette();
        if (!palette.colors.empty())
        {
            ImGui::Spacing();
            ImGui::PushStyleColor(
                ImGuiCol_Text,
                ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, c.text_tertiary.a));
            ImGui::TextUnformatted("Palette");
            ImGui::PopStyleColor();

            const float sw_sz  = 16.0f * s;
            const float sw_gap = 3.0f * s;
            size_t      count  = std::min(palette.colors.size(), size_t(10));
            for (size_t i = 0; i < count; ++i)
            {
                ImGui::PushID(static_cast<int>(i));
                const auto& pc    = palette.colors[i];
                ImVec4      pcv   = ImVec4(pc.r, pc.g, pc.b, pc.a);
                bool        click = ImGui::ColorButton("##pal", pcv, 0, ImVec2(sw_sz, sw_sz));
                if (click)
                {
                    color   = spectra::Color{pc.r, pc.g, pc.b, color.a};
                    changed = true;
                }
                ImGui::PopID();
                if (i + 1 < count)
                    ImGui::SameLine(0.0f, sw_gap);
            }
        }

        ImGui::EndPopup();
    }

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    ImGui::PopID();
    return changed;
}

// ─── Slider Field ───────────────────────────────────────────────────────────

// ─── Typed numbers ──────────────────────────────────────────────────────────

// A drag or slider turns into a text box on double-click / Ctrl+click (ImGui's
// "temp input").  Unlike InputFloat, that box takes any character, and text
// that is not a number is dropped on Enter without a word (QA S4-03).  While
// such a box is active, keep only the characters of a number (digits, sign,
// decimal point, exponent), as InputFloat does: "abc" cannot be typed, and
// "120 px" becomes 120.  Call before the widget that may own the box.
static void filter_typed_number_input()
{
    const ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g || g->ActiveId == 0 || g->TempInputId != g->ActiveId)
        return;
    auto& queue = ImGui::GetIO().InputQueueCharacters;
    int   kept  = 0;
    for (int i = 0; i < queue.Size; ++i)
    {
        const ImWchar ch = queue[i];
        if ((ch >= '0' && ch <= '9') || ch == '.' || ch == '+' || ch == '-' || ch == 'e'
            || ch == 'E')
            queue[kept++] = ch;
    }
    queue.resize(kept);
}

static std::string format_slider_value(const char* fmt, float value)
{
    if (std::strcmp(fmt, "%.2f") == 0)
        return std::format("{:.2f}", value);
    if (std::strcmp(fmt, "%.1f px") == 0)
        return std::format("{:.1f} px", value);
    if (std::strcmp(fmt, "%.0f %%") == 0)
        return std::format("{:.0f} %", value);
    return std::format("{:.2f}", value);
}

bool slider_field(const char* label, float& value, float min, float max, const char* fmt)
{
    const auto& c = theme();
    ImGui::PushID(label);

    // Side-by-side label-value layout: label column | remaining width input
    field_label(label);

    const float frame_padding_y = ImGui::GetStyle().FramePadding.y;

    // Slider visual: 4px track height via reduced frame padding, pill-shaped thumb
    const float s         = overlay_scale();
    const float track_pad = 2.0f * s;   // ~4px track height
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_PILL);
    ImGui::PushStyleVar(ImGuiStyleVar_GrabRounding, tokens::RADIUS_PILL);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, track_pad));
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 14.0f * s);   // 14px thumb diameter

    // Smooth hover transition: lerp track background over 80ms
    ImGuiID wid = ImGui::GetID("##slider");
    float   ht  = widget_hover_t(wid);
    float   hr  = c.bg_tertiary.r + 0.03f * ht;
    float   hg  = c.bg_tertiary.g + 0.03f * ht;
    float   hb  = c.bg_tertiary.b + 0.03f * ht;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive,
                          ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.18f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab,
                          ImVec4(c.accent.r, c.accent.g, c.accent.b, c.accent.a));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive,
                          ImVec4(c.accent_hover.r, c.accent_hover.g, c.accent_hover.b, 1.0f));
    // Track and value box are one item for the caller (item rect, hover,
    // active state of the whole field).
    ImGui::BeginGroup();
    // Track on the left, editable value box on the right.  The track is
    // thinner than a normal frame, so it is centred on the row to share the
    // label's and the box's baseline.
    const float scale     = ImGui::GetFontSize() / 16.0f;
    const float box_w     = 68.0f * scale;
    const float gap       = ImGui::GetStyle().ItemInnerSpacing.x;
    const float avail_w   = ImGui::GetContentRegionAvail().x;
    const bool  with_box  = avail_w > box_w * 2.0f;
    const float track_w   = with_box ? avail_w - box_w - gap : avail_w;
    const float row_y     = ImGui::GetCursorPosY();
    const float row_x_end = ImGui::GetCursorPosX() + track_w + gap;
    const float slider_h  = ImGui::GetFontSize() + 2.0f * track_pad;
    const float full_h    = ImGui::GetFontSize() + 2.0f * frame_padding_y;
    ImGui::SetCursorPosY(row_y + std::max(0.0f, (full_h - slider_h) * 0.5f));
    ImGui::PushItemWidth(track_w);

    // The value is shown in the box, not over the 4 px track.
    // Ctrl+click turns the track into a text box: typed values are clamped
    // like the value box's.
    filter_typed_number_input();
    if (!with_box)
        offer_field_focus(label);
    bool changed = ImGui::SliderFloat("##slider",
                                      &value,
                                      min,
                                      max,
                                      with_box ? "" : fmt,
                                      ImGuiSliderFlags_ClampOnInput);

    update_widget_hover(wid, ImGui::IsItemHovered());

    // Draw accent fill bar from min to current value position
    if (max > min)
    {
        ImVec2      frame_min = ImGui::GetItemRectMin();
        ImVec2      frame_max = ImGui::GetItemRectMax();
        float       t         = std::clamp((value - min) / (max - min), 0.0f, 1.0f);
        float       fill_w    = (frame_max.x - frame_min.x) * t;
        float       track_h   = 4.0f * s;
        float       center_y  = (frame_min.y + frame_max.y) * 0.5f;
        ImDrawList* dl        = ImGui::GetWindowDrawList();
        dl->AddRectFilled(
            ImVec2(frame_min.x, center_y - track_h * 0.5f),
            ImVec2(frame_min.x + fill_w, center_y + track_h * 0.5f),
            ImGui::ColorConvertFloat4ToU32(ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.6f)),
            tokens::RADIUS_PILL);

        // Floating value label above the thumb while dragging
        if (ImGui::IsItemActive())
        {
            float             thumb_x = frame_min.x + fill_w;
            const std::string val_buf = format_slider_value(fmt, value);

            ImVec2 val_sz = ImGui::CalcTextSize(val_buf.c_str());
            float  lbl_w  = val_sz.x + tokens::SPACE_2 * 2.0f * s;
            float  lbl_h  = val_sz.y + tokens::SPACE_1 * 2.0f * s;
            float  lbl_x  = thumb_x - lbl_w * 0.5f;
            float  lbl_y  = frame_min.y - lbl_h - 4.0f * s;

            // Clamp horizontally to frame bounds
            lbl_x = std::clamp(lbl_x, frame_min.x, frame_max.x - lbl_w);

            ImU32 lbl_bg = ImGui::ColorConvertFloat4ToU32(
                ImVec4(c.bg_elevated.r, c.bg_elevated.g, c.bg_elevated.b, 1.0f));
            ImU32 lbl_fg = ImGui::ColorConvertFloat4ToU32(
                ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, 1.0f));
            ImU32 lbl_border = ImGui::ColorConvertFloat4ToU32(
                ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, 0.3f));

            dl->AddRectFilled(ImVec2(lbl_x, lbl_y),
                              ImVec2(lbl_x + lbl_w, lbl_y + lbl_h),
                              lbl_bg,
                              tokens::RADIUS_SM);
            dl->AddRect(ImVec2(lbl_x, lbl_y),
                        ImVec2(lbl_x + lbl_w, lbl_y + lbl_h),
                        lbl_border,
                        tokens::RADIUS_SM);
            dl->AddText(ImVec2(lbl_x + tokens::SPACE_2 * s, lbl_y + tokens::SPACE_1 * s),
                        lbl_fg,
                        val_buf.c_str());
        }
    }

    draw_focus_ring_if_needed();

    ImGui::PopItemWidth();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(4);

    if (with_box)
    {
        ImGui::SetCursorPos(ImVec2(row_x_end, row_y));
        ImGui::SetNextItemWidth(box_w);
        float typed = value;
        offer_field_focus(label);
        push_input_outline();
        const bool typing = ImGui::InputFloat("##value", &typed, 0.0f, 0.0f, fmt);
        pop_input_outline();
        if (typing && ImGui::IsItemDeactivatedAfterEdit() == false)
        {
            // Applied while typing only when in range; the final value is
            // clamped when the box loses focus (below).
            if (typed >= min && typed <= max)
            {
                value   = typed;
                changed = true;
            }
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
        {
            const float clamped = std::clamp(typed, min, max);
            if (clamped != value)
            {
                value   = clamped;
                changed = true;
            }
        }
    }
    ImGui::EndGroup();
    ImGui::PopID();
    return changed;
}

// ─── Drag Field ─────────────────────────────────────────────────────────────

bool drag_field(const char* label, float& value, float speed, float min, float max, const char* fmt)
{
    const auto& c = theme();
    ImGui::PushID(label);

    // Side-by-side label-value layout
    field_label(label);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());

    ImGuiID wid = ImGui::GetID("##drag");
    float   ht  = widget_hover_t(wid);
    float   hr  = c.bg_tertiary.r + 0.03f * ht;
    float   hg  = c.bg_tertiary.g + 0.03f * ht;
    float   hb  = c.bg_tertiary.b + 0.03f * ht;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushItemWidth(-1);

    // A typed value (double-click or Ctrl+click) is clamped to [min, max]
    // like a dragged one; ImGui leaves typed values unclamped by default.
    filter_typed_number_input();
    offer_field_focus(label);
    push_input_outline();
    bool changed =
        ImGui::DragFloat("##drag", &value, speed, min, max, fmt, ImGuiSliderFlags_ClampOnInput);
    pop_input_outline();

    update_widget_hover(wid, ImGui::IsItemHovered());
    draw_focus_ring_if_needed();

    ImGui::PopItemWidth();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    ImGui::PopID();
    return changed;
}

// ─── Range Field ────────────────────────────────────────────────────────────

// "%g" with as many digits as fit @p width, at most @p digits: a number that
// is too long for its box lost its exponent at the right edge.
static const char* number_format_fitting(double value, int digits, float width)
{
    static constexpr const char* formats[] =
        {"%.1g", "%.2g", "%.3g", "%.4g", "%.5g", "%.6g", "%.7g", "%.8g"};
    int  i = std::clamp(digits - 1, 0, static_cast<int>(std::size(formats)) - 1);
    char buf[64];
    for (; i > 0; --i)
    {
        std::snprintf(buf, sizeof(buf), formats[i], value);
        if (ImGui::CalcTextSize(buf).x <= width)
            break;
    }
    return formats[i];
}

// The pair being typed in.  Both numbers are kept until the focus leaves the
// pair: applied one by one, "200" and "300" could not replace 0..100 (200 is
// above the old maximum), and the plot jumped with every digit.
struct RangeEdit
{
    ImGuiID owner     = 0;
    double  value[2]  = {0.0, 0.0};
    bool    edited[2] = {false, false};
    bool    refused   = false;        // left with a minimum that is not below the maximum
    double  shown[2]  = {0.0, 0.0};   // the range it was refused for
    int     frame     = 0;            // last frame the pair was drawn in
};

static RangeEdit& range_edit()
{
    static RangeEdit edit;
    return edit;
}

bool range_field(const char* label, double& v0, double& v1, bool* active)
{
    const auto& c = theme();
    ImGui::PushID(label);
    field_label(label);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());
    ImGui::PushStyleColor(
        ImGuiCol_FrameBg,
        ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, c.bg_tertiary.a));

    RangeEdit&    edit = range_edit();
    const ImGuiID id   = ImGui::GetID("##range");
    // The axis was moved by other means (pan, zoom): the refused numbers are
    // not about this range.  Nor are numbers left behind when the page closed.
    if (edit.owner == id
        && ((edit.refused && (edit.shown[0] != v0 || edit.shown[1] != v1))
            || edit.frame < ImGui::GetFrameCount() - 1))
        edit = {};
    if (edit.owner == id)
        edit.frame = ImGui::GetFrameCount();
    const bool refused = edit.owner == id && edit.refused;

    const float gap        = ImGui::GetStyle().ItemInnerSpacing.x;
    const float box_w      = std::max(1.0f, (ImGui::GetContentRegionAvail().x - gap) * 0.5f);
    const float text_w     = box_w - ImGui::GetStyle().FramePadding.x * 2.0f;
    const float row_x      = ImGui::GetCursorPosX();
    double      v[2]       = {v0, v1};
    bool        any_active = false;
    push_input_outline();
    if (refused)
        ImGui::PushStyleColor(ImGuiCol_Border, to_imvec4(c.error, 1.0f));
    for (int i = 0; i < 2; ++i)
    {
        if (i == 1)
            ImGui::SameLine(0.0f, gap);
        if (edit.owner == id && edit.edited[i])
            v[i] = edit.value[i];
        const char* fmt = number_format_fitting(v[i], 6, text_w);
        ImGui::SetNextItemWidth(box_w);
        if (i == 0)
            offer_field_focus(label);
        // (ImGui also reports the text of a field that vanished while active,
        // when it is drawn again.)
        if (ImGui::InputDouble(i == 0 ? "##min" : "##max", &v[i], 0.0, 0.0, fmt)
            && (ImGui::IsItemActive() || edit.owner == id))
        {
            if (edit.owner != id)
                edit = {};
            // Esc, or the same digits typed again: the axis keeps its exact limit.
            const double limit = i == 0 ? v0 : v1;
            char         same[64];
            std::snprintf(same, sizeof(same), number_format_fitting(limit, 6, text_w), limit);
            edit.owner     = id;
            edit.frame     = ImGui::GetFrameCount();
            edit.value[i]  = v[i];
            edit.edited[i] = v[i] != std::strtod(same, nullptr);
            if (!edit.edited[i])
                v[i] = limit;
        }
        if (std::strcmp(fmt, "%.6g") != 0 && !ImGui::IsItemActive()
            && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("%.10g", v[i]);
        any_active |= ImGui::IsItemActive();
        draw_focus_ring_if_needed();
    }
    if (refused)
        ImGui::PopStyleColor();
    pop_input_outline();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::PopID();
    if (active)
        *active = any_active;
    bool changed = false;
    if (!any_active && edit.owner == id && !refused)
    {
        // Enter, or a click or Tab out of the pair.  A reversed axis (minimum
        // above maximum) keeps its direction.
        const bool reversed = v0 > v1;
        if (std::isfinite(v[0]) && std::isfinite(v[1]) && (reversed ? v[0] != v[1] : v[0] < v[1]))
        {
            changed = v[0] != v0 || v[1] != v1;
            v0      = v[0];
            v1      = v[1];
            edit    = {};
        }
        else
        {
            edit.refused  = true;
            edit.shown[0] = v0;
            edit.shown[1] = v1;
        }
    }
    else if (any_active && refused)
    {
        edit.refused = false;   // being corrected
    }
    if (refused)
    {
        ImGui::SetCursorPosX(row_x);
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(c.error, 1.0f));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted("The minimum must be below the maximum");
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
    return changed;
}

bool drag_field2(const char* label, double& v0, double& v1, float speed, const char* fmt)
{
    const auto& c = theme();
    ImGui::PushID(label);

    field_label(label);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());

    ImGuiID wid = ImGui::GetID("##drag2d");
    float   ht  = widget_hover_t(wid);
    float   hr  = c.bg_tertiary.r + 0.03f * ht;
    float   hg  = c.bg_tertiary.g + 0.03f * ht;
    float   hb  = c.bg_tertiary.b + 0.03f * ht;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushItemWidth(-1);

    float eff_speed = speed;
    if (eff_speed <= 0.0f)
    {
        const double span = std::abs(v1 - v0);
        eff_speed         = (span > 0.0 && std::isfinite(span))
                                ? static_cast<float>(std::max(span * 0.005, 1e-9))
                                : 0.01f;
    }

    // Fewer digits when a number does not fit its half of the row.  Dragging
    // must not round to them.
    const float text_w =
        (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemInnerSpacing.x) * 0.5f
        - ImGui::GetStyle().FramePadding.x * 2.0f;
    const char* shown_fmt = fmt;
    char        buf[64];
    for (const double value : {v0, v1})
    {
        std::snprintf(buf, sizeof(buf), shown_fmt, value);
        if (ImGui::CalcTextSize(buf).x > text_w)
            shown_fmt = number_format_fitting(value, 7, text_w);
    }

    filter_typed_number_input();
    double v[2] = {v0, v1};
    offer_field_focus(label);
    push_input_outline();
    bool changed = ImGui::DragScalarN(
        "##drag2d",
        ImGuiDataType_Double,
        v,
        2,
        eff_speed,
        nullptr,
        nullptr,
        shown_fmt,
        shown_fmt == fmt ? ImGuiSliderFlags_None : ImGuiSliderFlags_NoRoundToFormat);
    pop_input_outline();
    if (changed)
    {
        v0 = v[0];
        v1 = v[1];
    }

    update_widget_hover(wid, ImGui::IsItemHovered());
    draw_focus_ring_if_needed();

    ImGui::PopItemWidth();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    ImGui::PopID();
    return changed;
}

// ─── Checkbox Field ─────────────────────────────────────────────────────────

// ImGui sizes the box from FramePadding; the app-wide padding is tuned for text
// inputs and makes a bare checkbox as large as a button, so use a compact one.
// The box fill is close to the panel colour: an outline of its own shows an
// unchecked box, also inside panels that clear ImGuiCol_Border for their window
// (the Inspector).
static void push_check_style()
{
    const auto& c = theme();
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());
    ImGui::PushStyleVar(
        ImGuiStyleVar_FramePadding,
        ImVec2(ImGui::GetStyle().FramePadding.x, tokens::SPACE_1 * overlay_scale()));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(
        ImGuiCol_FrameBg,
        ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, c.bg_tertiary.a));
    ImGui::PushStyleColor(ImGuiCol_CheckMark,
                          ImVec4(c.accent.r, c.accent.g, c.accent.b, c.accent.a));
    ImGui::PushStyleColor(ImGuiCol_Border, to_imvec4(checkbox_border_color(c)));
}

static void pop_check_style()
{
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(3);
}

bool checkbox_field(const char* label, bool& value)
{
    ImGui::PushID(label);
    push_check_style();

    offer_field_focus(label);
    bool changed = ImGui::Checkbox(label, &value);
    if (changed)
        log_ui_action("widget", label, "ok", "checkbox");

    draw_focus_ring_if_needed(tokens::SPACE_1);

    pop_check_style();
    ImGui::PopID();
    return changed;
}

bool radio_field(const char* label, bool active)
{
    ImGui::PushID(label);
    push_check_style();

    const bool clicked = ImGui::RadioButton(label, active);
    if (clicked)
        log_ui_action("widget", label, "ok", "radio");

    draw_focus_ring_if_needed(tokens::SPACE_1);

    pop_check_style();
    ImGui::PopID();
    return clicked;
}

float check_box_size()
{
    return ImGui::GetFontSize() + 2.0f * tokens::SPACE_1 * overlay_scale();
}

void draw_check_box(ImDrawList* dl, const ImVec2& min, bool checked, bool enabled)
{
    const auto&  c    = theme();
    const float  size = check_box_size();
    const ImVec2 max(min.x + size, min.y + size);
    dl->AddRectFilled(min, max, to_imu32(c.bg_tertiary), tokens::RADIUS_MD);
    dl->AddRect(min,
                max,
                to_imu32(enabled ? checkbox_border_color(c) : c.border_subtle),
                tokens::RADIUS_MD);
    if (checked)
    {
        // The proportions of ImGui::Checkbox().
        const float pad = std::max(1.0f, std::floor(size / 6.0f));
        ImGui::RenderCheckMark(dl,
                               ImVec2(min.x + pad, min.y + pad),
                               to_imu32(c.accent),
                               size - pad * 2.0f);
    }
}

// ─── Toggle Field ───────────────────────────────────────────────────────────

bool toggle_field(const char* label, bool& value)
{
    const auto& c = theme();
    ImGui::PushID(label);

    const float s      = overlay_scale();
    float       height = 18.0f * s;
    float       width  = 34.0f * s;

    // Side-by-side label-value layout; a label too long for a narrow row
    // puts the switch on the next line (right-aligned) instead of under it.
    const float row_x = ImGui::GetCursorPosX();
    const float avail = ImGui::GetContentRegionAvail().x;
    const float label_w =
        ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().ItemSpacing.x;
    const RowLayout row = toggle_row_layout(avail, label_w, width + 2.0f * s);
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, c.text_secondary.a));
    ImGui::TextUnformatted(label, visible_label_end(label));
    ImGui::PopStyleColor();
    if (row.stacked)
    {
        ImGui::SetCursorPosX(row_x + row.value_x);
    }
    else
    {
        ImGui::SameLine(row_x + row.value_x);
        // Centre the switch on the label: the label sits at frame-padding
        // height, the switch is shorter than a frame (QA S4-07).
        ImGui::SetCursorPosY(ImGui::GetCursorPosY()
                             + std::max(0.0f, (ImGui::GetFrameHeight() - height) * 0.5f));
    }

    // Draw a toggle switch using ImGui draw list
    ImVec2      pos    = ImGui::GetCursorScreenPos();
    ImDrawList* draw   = ImGui::GetWindowDrawList();
    float       radius = height * 0.5f;

    offer_field_focus(label);
    // Invisible button for interaction
    bool clicked =
        ImGui::InvisibleButton("##toggle", ImVec2(width, height), ImGuiButtonFlags_EnableNav);
    if (clicked)
    {
        log_ui_action("widget", label, "ok", "toggle");
        value = !value;
    }

    // Smooth animation: track knob position with hover system
    ImGuiID wid = ImGui::GetID("##toggle_anim");
    float   t   = widget_hover_t(wid);
    update_widget_hover(wid, value);

    // Background: lerp between off (tertiary) and on (accent) colors
    float bg_r   = c.bg_tertiary.r + (c.accent.r - c.bg_tertiary.r) * t;
    float bg_g   = c.bg_tertiary.g + (c.accent.g - c.bg_tertiary.g) * t;
    float bg_b   = c.bg_tertiary.b + (c.accent.b - c.bg_tertiary.b) * t;
    float bg_a   = c.bg_tertiary.a + (c.accent.a - c.bg_tertiary.a) * t;
    ImU32 bg_col = ImGui::ColorConvertFloat4ToU32(ImVec4(bg_r, bg_g, bg_b, bg_a));
    draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), bg_col, radius);

    // Knob: smoothly slide between left and right positions
    float knob_off = pos.x + radius;
    float knob_on  = pos.x + width - radius;
    float knob_x   = knob_off + (knob_on - knob_off) * t;
    draw->AddCircleFilled(ImVec2(knob_x, pos.y + radius),
                          radius - 2.0f * s,
                          ImGui::ColorConvertFloat4ToU32(ImVec4(1, 1, 1, 1)));

    ImGui::PopID();
    return clicked;
}

// ─── Combo Field ────────────────────────────────────────────────────────────

bool combo_field(const char* label, int& current, const char* const* items, int count)
{
    const auto& c = theme();
    ImGui::PushID(label);

    // Side-by-side label-value layout
    field_label(label);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, tokens::RADIUS_LG * overlay_scale());

    ImGuiID wid = ImGui::GetID("##combo");
    float   ht  = widget_hover_t(wid);
    float   hr  = c.bg_tertiary.r + 0.03f * ht;
    float   hg  = c.bg_tertiary.g + 0.03f * ht;
    float   hb  = c.bg_tertiary.b + 0.03f * ht;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushItemWidth(-1);

    offer_field_focus(label);
    push_input_outline();
    bool changed = ImGui::Combo("##combo", &current, items, count);
    pop_input_outline();

    update_widget_hover(wid, ImGui::IsItemHovered());
    draw_focus_ring_if_needed();

    ImGui::PopItemWidth();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    ImGui::PopID();
    return changed;
}

bool combo_field_with_samples(const char*          label,
                              int&                 current,
                              const char* const*   items,
                              int                  count,
                              const ComboSampleFn& draw_sample)
{
    const auto& c = theme();
    ImGui::PushID(label);

    field_label(label);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, tokens::RADIUS_LG * overlay_scale());

    ImGuiID wid = ImGui::GetID("##combo");
    float   ht  = widget_hover_t(wid);
    float   hr  = c.bg_tertiary.r + 0.03f * ht;
    float   hg  = c.bg_tertiary.g + 0.03f * ht;
    float   hb  = c.bg_tertiary.b + 0.03f * ht;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushItemWidth(-1);

    // Sample column before each name: wide enough for a dash pattern to repeat.
    const float sample_w = ImGui::GetFontSize() * 2.0f;
    const float gap      = ImGui::GetStyle().ItemInnerSpacing.x;
    const float line_h   = ImGui::GetTextLineHeight();
    // Sample, then the name, from the top-left corner of a text line.
    auto draw_entry = [&](ImDrawList* dl, ImVec2 at, int index)
    {
        const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);
        draw_sample(dl, at, ImVec2(at.x + sample_w, at.y + line_h), index, col);
        dl->AddText(ImVec2(at.x + sample_w + gap, at.y), col, items[index]);
    };

    // The names are drawn, not laid out: size the list for the longest one.
    float list_w = ImGui::CalcItemWidth();
    for (int i = 0; i < count; ++i)
        list_w = std::max(list_w,
                          sample_w + gap + ImGui::CalcTextSize(items[i]).x
                              + ImGui::GetStyle().WindowPadding.x * 2.0f
                              + ImGui::GetStyle().ItemSpacing.x);
    // At most 12 rows high, then the list scrolls.
    const ImGuiStyle& st = ImGui::GetStyle();
    const float       list_h =
        (line_h + st.ItemSpacing.y) * 12.0f - st.ItemSpacing.y + st.WindowPadding.y * 2.0f;
    ImGui::SetNextWindowSizeConstraints(ImVec2(list_w, 0.0f), ImVec2(FLT_MAX, list_h));

    // The closed box shows the current item the same way, drawn over the
    // frame (also while the list is open, when the list is the current window).
    bool         changed  = false;
    const bool   valid    = current >= 0 && current < count;
    ImDrawList*  box_dl   = ImGui::GetWindowDrawList();
    const ImVec2 box_min  = ImGui::GetCursorScreenPos();
    const ImVec2 box_max  = ImVec2(box_min.x + ImGui::CalcItemWidth() - ImGui::GetFrameHeight(),
                                  box_min.y + ImGui::GetFrameHeight());
    const ImVec2 box_text = ImVec2(box_min.x + st.FramePadding.x, box_min.y + st.FramePadding.y);
    offer_field_focus(label);
    push_input_outline();
    const bool open = ImGui::BeginCombo("##combo", "");
    pop_input_outline();
    if (!open)
    {
        update_widget_hover(wid, ImGui::IsItemHovered());
        draw_focus_ring_if_needed();
    }
    if (valid)
    {
        box_dl->PushClipRect(box_min, box_max, true);
        draw_entry(box_dl, box_text, current);
        box_dl->PopClipRect();
    }
    if (open)
    {
        for (int i = 0; i < count; ++i)
        {
            ImGui::PushID(i);
            const bool   selected = (i == current);
            const ImVec2 at       = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##item", selected, 0, ImVec2(0.0f, line_h)))
            {
                changed = (i != current);
                current = i;
            }
            if (selected)
                ImGui::SetItemDefaultFocus();
            draw_entry(ImGui::GetWindowDrawList(), at, i);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }

    ImGui::PopItemWidth();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    ImGui::PopID();
    return changed;
}

static bool draw_search_combo(const char*                     label,
                              std::string&                    value,
                              std::span<const NamedChoice>    first,
                              const std::vector<std::string>& names,
                              bool                            outlined)
{
    // A value that is a name too is shown as that: it is shorter.
    const auto        shown   = std::ranges::find(first, value, &NamedChoice::value);
    const bool        named   = std::ranges::find(names, value) != names.end();
    const std::string preview = shown != first.end() && !named ? shown->label : value;
    const ImGuiStyle& st      = ImGui::GetStyle();
    // At most 14 rows high with the search box, then the list scrolls.
    const float list_h = ImGui::GetTextLineHeightWithSpacing() * 14.0f + st.WindowPadding.y * 2.0f;
    ImGui::SetNextWindowSizeConstraints(ImVec2(ImGui::CalcItemWidth(), 0.0f),
                                        ImVec2(FLT_MAX, list_h));
    if (outlined)
        push_input_outline();
    const bool open = ImGui::BeginCombo(label, preview.c_str());
    if (outlined)
        pop_input_outline();
    if (!open)
        return false;

    // One list is open at a time.
    static ImGuiTextFilter filter;
    if (ImGui::IsWindowAppearing())
    {
        filter.Clear();
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputTextWithHint("##search", "Search", filter.InputBuf, sizeof(filter.InputBuf)))
        filter.Build();

    bool       changed = false;
    bool       any     = false;
    const auto row     = [&](const std::string& name, const std::string& row_value)
    {
        // "new york" finds America/New_York.
        std::string spaced = name;
        std::ranges::replace(spaced, '_', ' ');
        if (!filter.PassFilter(name.c_str()) && !filter.PassFilter(spaced.c_str()))
            return;
        any                 = true;
        const bool selected = row_value == value;
        if (ImGui::Selectable(name.c_str(), selected) && !selected)
        {
            value   = row_value;
            changed = true;
        }
        if (selected && ImGui::IsWindowAppearing())
            ImGui::SetScrollHereY();
    };
    for (const NamedChoice& c : first)
        row(c.label, c.value);
    if (!filter.IsActive())
        ImGui::Separator();
    for (const std::string& name : names)
        row(name, name);
    if (!any)
        ImGui::TextDisabled("Nothing found");
    ImGui::EndCombo();
    return changed;
}

bool search_combo(const char*                     label,
                  std::string&                    value,
                  std::span<const NamedChoice>    first,
                  const std::vector<std::string>& names)
{
    return draw_search_combo(label, value, first, names, false);
}

NamedChoice local_time_choice(std::string value)
{
    return {"Local time (" + TimeZone::local_name() + ")", std::move(value)};
}

bool search_combo_field(const char*                     label,
                        std::string&                    value,
                        std::span<const NamedChoice>    first,
                        const std::vector<std::string>& names)
{
    const auto& c = theme();
    ImGui::PushID(label);
    field_label(label);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, tokens::RADIUS_LG * overlay_scale());
    ImGui::PushStyleColor(ImGuiCol_FrameBg,
                          ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 1.0f));
    ImGui::PushItemWidth(-1);
    offer_field_focus(label);
    const bool changed = draw_search_combo("##combo", value, first, names, true);
    draw_focus_ring_if_needed();
    ImGui::PopItemWidth();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ImGui::PopID();
    return changed;
}

// ─── Text Field ─────────────────────────────────────────────────────────────

bool text_field(const char* label, std::string& value, const char* hint)
{
    const auto& c = theme();
    ImGui::PushID(label);

    // Side-by-side label-value layout
    field_label(label);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());

    ImGuiID wid = ImGui::GetID("##text");
    float   ht  = widget_hover_t(wid);
    float   hr  = c.bg_tertiary.r + 0.03f * ht;
    float   hg  = c.bg_tertiary.g + 0.03f * ht;
    float   hb  = c.bg_tertiary.b + 0.03f * ht;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    // An empty field showed as nothing but a faint rectangle (QA S4-29).
    push_input_outline();
    ImGui::PushItemWidth(-1);

    char buf[256];
    std::strncpy(buf, value.c_str(), sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    offer_field_focus(label);
    bool changed = hint ? ImGui::InputTextWithHint("##text", hint, buf, sizeof(buf))
                        : ImGui::InputText("##text", buf, sizeof(buf));
    if (changed)
    {
        value = buf;
    }

    update_widget_hover(wid, ImGui::IsItemHovered());
    draw_focus_ring_if_needed();

    ImGui::PopItemWidth();
    pop_input_outline();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    ImGui::PopID();
    return changed;
}

bool title_field(const char* id, std::string& value, const char* hint)
{
    const auto&  c   = theme();
    const float  s   = overlay_scale();
    const ImVec2 pad = {tokens::SPACE_1 * s, tokens::SPACE_1 * 0.5f * s};
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, pad);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * s);
    // A title until the pointer is on it, or it is typed in.
    const ImGuiID wid    = ImGui::GetID("##title");
    const bool    active = ImGui::GetActiveID() == wid;
    const ImVec4  field(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, c.bg_tertiary.a);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, active ? field : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, field);
    ImGui::PushItemWidth(-1);

    char buf[256];
    std::strncpy(buf, value.c_str(), sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    const bool changed   = ImGui::InputTextWithHint("##title", hint, buf, sizeof(buf));
    if (changed)
        value = buf;
    draw_focus_ring_if_needed();

    ImGui::PopItemWidth();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    ImGui::PopID();
    return changed;
}

// ─── Button Field ───────────────────────────────────────────────────────────

bool button_field(const char* label)
{
    const auto& c = theme();

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());
    ImGui::PushStyleColor(ImGuiCol_Button,
                          ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.6f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          ImVec4(c.accent_subtle.r, c.accent_subtle.g, c.accent_subtle.b, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          ImVec4(c.accent_muted.r, c.accent_muted.g, c.accent_muted.b, 0.7f));
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, c.text_primary.a));

    offer_field_focus(label);
    push_input_outline();
    bool clicked = ImGui::Button(label, ImVec2(-1, 0));
    pop_input_outline();
    if (clicked)
        log_ui_action("widget", label, "ok", "button");

    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    return clicked;
}

DialogButton dialog_buttons(const char* main_label, bool main_enabled)
{
    const auto&  c     = theme();
    const float  s     = overlay_scale();
    const float  gap   = tokens::SPACE_2 * s;
    const float  pad   = 2.0f * ImGui::GetStyle().FramePadding.x;
    const float  width = std::max({96.0f * s,
                                   ImGui::CalcTextSize("Cancel").x + pad,
                                   ImGui::CalcTextSize(main_label, nullptr, true).x + pad});
    DialogButton hit   = DialogButton::None;

    const float left = ImGui::GetContentRegionAvail().x - 2.0f * width - gap;
    if (left > 0.0f)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + left);
    if (ImGui::Button("Cancel", ImVec2(width, 0.0f)))
        hit = DialogButton::Cancel;
    ImGui::SameLine(0.0f, gap);
    ImGui::PushStyleColor(ImGuiCol_Button, to_imvec4(c.accent));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, to_imvec4(c.accent_hover));
    ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(c.text_inverse));
    ImGui::BeginDisabled(!main_enabled);
    if (ImGui::Button(main_label, ImVec2(width, 0.0f)))
        hit = DialogButton::Main;
    ImGui::EndDisabled();
    ImGui::PopStyleColor(3);
    return hit;
}

// ─── Icon Button Small ──────────────────────────────────────────────────────

bool icon_button_small(const char* icon, const char* tooltip, bool active)
{
    const auto& c = theme();

    if (active)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.15f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(c.accent.r, c.accent.g, c.accent.b, 1.0f));
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, 0.55f));
    }
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.7f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());
    const float s = overlay_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(ui::tokens::SPACE_1 * s, ui::tokens::SPACE_1 * s));

    ImFont* f = icon_font(tokens::ICON_SM);
    if (f)
        ImGui::PushFont(f);

    bool clicked = ImGui::Button(icon, ImVec2(24.0f * s, 24.0f * s));
    if (clicked)
        log_ui_action("widget", tooltip ? tooltip : icon, "ok", "icon_button_small");

    if (f)
        ImGui::PopFont();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(3);

    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(ui::tokens::SPACE_3 * s, ui::tokens::SPACE_2 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, tokens::RADIUS_MD * s);
        ImGui::PushStyleColor(ImGuiCol_PopupBg,
                              ImVec4(c.bg_elevated.r, c.bg_elevated.g, c.bg_elevated.b, 1.0f));
        ImGui::PushStyleColor(
            ImGuiCol_Border,
            ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, 0.3f));
        ImGui::SetTooltip("%s", tooltip);
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }

    return clicked;
}

// ─── Icon Button (32px hitbox) ───────────────────────────────────────────────

bool icon_button(const char* cmdId, ui::Icon icon, const char* tooltip, bool active)
{
    const auto& c = theme();

    ImGui::PushID(cmdId);

    const float s      = overlay_scale();
    const float hitbox = tokens::ICON_BUTTON_HITBOX * s;   // 32px

    // Style: accent pill when active, transparent otherwise
    if (active)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.15f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(c.accent.r, c.accent.g, c.accent.b, 1.0f));
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, 0.7f));
    }
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.7f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.25f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);

    // Use the icon font for the glyph
    ImFont* f = icon_font(tokens::ICON_MD);
    if (f)
        ImGui::PushFont(f);

    const char* glyph   = icon_str(icon);
    bool        clicked = ImGui::Button(glyph, ImVec2(hitbox, hitbox));
    if (clicked)
        log_ui_action("widget", cmdId, "ok", "icon_button");

    if (f)
        ImGui::PopFont();

    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(4);

    // Active indicator: small accent dot below the button
    if (active)
    {
        ImVec2 rmin = ImGui::GetItemRectMin();
        ImVec2 rmax = ImGui::GetItemRectMax();
        float  cx   = (rmin.x + rmax.x) * 0.5f;
        float  by   = rmax.y + 1.0f * s;
        ImU32  dot_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.9f));
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(cx, by + 2.0f * s), 2.0f * s, dot_col);
    }

    // Tooltip
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(tokens::SPACE_3 * s, tokens::SPACE_2 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, tokens::RADIUS_MD * s);
        ImGui::PushStyleColor(ImGuiCol_PopupBg,
                              ImVec4(c.bg_elevated.r, c.bg_elevated.g, c.bg_elevated.b, 1.0f));
        ImGui::PushStyleColor(
            ImGuiCol_Border,
            ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, 0.3f));
        ImGui::SetTooltip("%s", tooltip);
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }

    ImGui::PopID();
    return clicked;
}

// ─── Tooltip above an item ───────────────────────────────────────────────────

void tooltip(const char* text)
{
    const ImGuiContext& g        = *ImGui::GetCurrentContext();
    ImVec2              padding  = g.Style.WindowPadding;
    float               rounding = g.Style.WindowRounding;
    float               border   = g.Style.WindowBorderSize;
    // What the first push of a value replaced is the theme's.
    for (auto it = g.StyleVarStack.end(); it != g.StyleVarStack.begin();)
    {
        --it;
        if (it->VarIdx == ImGuiStyleVar_WindowPadding)
            padding = ImVec2(it->BackupFloat[0], it->BackupFloat[1]);
        else if (it->VarIdx == ImGuiStyleVar_WindowRounding)
            rounding = it->BackupFloat[0];
        else if (it->VarIdx == ImGuiStyleVar_WindowBorderSize)
            border = it->BackupFloat[0];
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, rounding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, border);
    ImGui::SetTooltip("%s", text);
    ImGui::PopStyleVar(3);
}

void item_tooltip_above(const char* text)
{
    const ImVec2         lo  = ImGui::GetItemRectMin();
    const ImVec2         hi  = ImGui::GetItemRectMax();
    const ImGuiStyle&    st  = ImGui::GetStyle();
    const ImGuiViewport* vp  = ImGui::GetWindowViewport();
    const ImVec2         sz  = ImGui::CalcTextSize(text);
    const float          w   = sz.x + st.WindowPadding.x * 2.0f;
    const float          h   = sz.y + st.WindowPadding.y * 2.0f;
    const float          gap = st.ItemSpacing.y;
    const float          x_max =
        std::max(vp->WorkPos.x, vp->WorkPos.x + vp->WorkSize.x - w - st.WindowPadding.x);
    const float x = std::clamp(lo.x, vp->WorkPos.x, x_max);
    // Above the item; below it only when there is no room above.
    const bool above = lo.y - gap - h >= vp->WorkPos.y;
    ImGui::SetNextWindowPos(ImVec2(x, above ? lo.y - gap : hi.y + gap),
                            ImGuiCond_Always,
                            ImVec2(0.0f, above ? 1.0f : 0.0f));
    ImGui::SetTooltip("%s", text);
}

// ─── Card / Sub-panel ─────────────────────────────────────────────────────────

bool begin_card(const char* id, float rounding, float padding)
{
    const auto& c = theme();

    // Surface-2 fill with a subtle hairline border, rounded to match the panel
    // language. AutoResizeY lets the card hug its content so groups never leave
    // dead space.
    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_Border,
                          ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, 0.55f));
    const float s = overlay_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, rounding * s);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, tokens::BORDER_WIDTH_NORMAL);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding * s, padding * s));

    bool visible =
        ImGui::BeginChild(id,
                          ImVec2(0, 0),
                          ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    return visible;
}

void end_card()
{
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}

// ─── Chip / Pill ──────────────────────────────────────────────────────────────

bool chip(const char* label, bool active)
{
    const auto& c = theme();
    ImGui::PushID(label);

    ImVec2      text_sz = ImGui::CalcTextSize(label);
    const float s       = overlay_scale();
    float       w       = text_sz.x + tokens::CHIP_PADDING_H * 2.0f * s;
    float       h       = tokens::CHIP_HEIGHT * s;
    ImVec2      pos     = ImGui::GetCursorScreenPos();

    bool clicked = ImGui::InvisibleButton("##chip", ImVec2(w, h), ImGuiButtonFlags_EnableNav);
    if (clicked)
        log_ui_action("widget", label, "ok", "chip");
    bool hovered = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Fill: accent tint when active, faint surface otherwise; lifts on hover.
    Color fill = active ? c.accent.with_alpha(hovered ? 0.30f : 0.22f)
                        : c.bg_elevated.with_alpha(hovered ? 0.85f : 0.55f);
    Color border =
        active ? c.accent.with_alpha(0.65f) : c.border_subtle.with_alpha(hovered ? 0.7f : 0.45f);
    Color text = active ? c.accent
                        : Color{c.text_secondary.r,
                                c.text_secondary.g,
                                c.text_secondary.b,
                                hovered ? 1.0f : 0.85f};

    dl->AddRectFilled(pos,
                      ImVec2(pos.x + w, pos.y + h),
                      ImGui::ColorConvertFloat4ToU32(ImVec4(fill.r, fill.g, fill.b, fill.a)),
                      h * 0.5f);
    dl->AddRect(pos,
                ImVec2(pos.x + w, pos.y + h),
                ImGui::ColorConvertFloat4ToU32(ImVec4(border.r, border.g, border.b, border.a)),
                h * 0.5f,
                0,
                1.0f);
    dl->AddText(ImVec2(pos.x + tokens::CHIP_PADDING_H * s, pos.y + (h - text_sz.y) * 0.5f),
                ImGui::ColorConvertFloat4ToU32(ImVec4(text.r, text.g, text.b, text.a)),
                label);

    ImGui::PopID();
    return clicked;
}

// ─── Panel Title ──────────────────────────────────────────────────────────────

// ─── Phase ROS UX Primitives ────────────────────────────────────────────────

int empty_state_actions(std::span<const EmptyStateAction> actions, float start_x, float max_w)
{
    if (actions.empty())
        return -1;
    const auto&         c       = theme();
    const float         s       = overlay_scale();
    const float         gap     = tokens::EMPTY_STATE_ACTION_GAP * s;
    int                 clicked = -1;
    float               total_w = 0.0f;
    std::vector<ImVec2> sizes;
    sizes.reserve(actions.size());
    for (const EmptyStateAction& action : actions)
    {
        const ImVec2 text_sz = ImGui::CalcTextSize(action.label ? action.label : "");
        ImVec2       size(std::max(72.0f * s, text_sz.x + tokens::SPACE_4 * 2.0f * s),
                    ImGui::GetFrameHeight());
        sizes.push_back(size);
        total_w += size.x;
    }
    total_w += gap * static_cast<float>(actions.size() - 1);
    const bool stack_actions = total_w > max_w;
    if (!stack_actions)
        ImGui::SetCursorPosX(start_x + std::max(0.0f, (max_w - total_w) * 0.5f));

    for (size_t i = 0; i < actions.size(); ++i)
    {
        const EmptyStateAction& action = actions[i];
        if (stack_actions && i > 0)
        {
            ImGui::SetCursorPosX(start_x + std::max(0.0f, (max_w - sizes[i].x) * 0.5f));
        }
        ImGui::PushID(action.id ? action.id : action.label);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * s);
        // Contrast-checked against the chrome backdrop (welcome screen fill).
        const ActionButtonColors bc       = action_button_colors(c, action.primary, c.bg_primary);
        const bool               bordered = bc.border.a > 0.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, bordered ? 1.0f : 0.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, to_imvec4(bc.fill));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, to_imvec4(bc.hover));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, to_imvec4(bc.active));
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(bc.text));
        ImGui::PushStyleColor(ImGuiCol_Border, to_imvec4(bc.border));
        if (ImGui::Button(action.label ? action.label : "", sizes[i]))
        {
            clicked = static_cast<int>(i);
            log_ui_action("widget",
                          action.label ? action.label : "empty_action",
                          "ok",
                          "empty_state");
        }
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(2);
        ImGui::PopID();
        if (i + 1 < actions.size())
            ImGui::SameLine(0.0f, gap);
    }
    return clicked;
}

int empty_state(ui::Icon                          icon,
                const char*                       title,
                const char*                       subtitle,
                std::span<const EmptyStateAction> actions)
{
    const auto& c = theme();

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float s       = overlay_scale();
    const float max_w = std::min(tokens::EMPTY_STATE_MAX_WIDTH * s, std::max(120.0f * s, avail_w));
    const float start_x = ImGui::GetCursorPosX() + std::max(0.0f, (avail_w - max_w) * 0.5f);

    ImGui::PushID(title ? title : "empty_state");
    ImGui::SetCursorPosX(start_x);
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    ImGui::BeginGroup();

    if (ImFont* f = icon_font(tokens::EMPTY_STATE_ICON_SIZE))
        ImGui::PushFont(f);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.85f));
    const char*  glyph   = icon_str(icon);
    const ImVec2 icon_sz = ImGui::CalcTextSize(glyph);
    ImGui::SetCursorPosX(start_x + (max_w - icon_sz.x) * 0.5f);
    ImGui::TextUnformatted(glyph);
    ImGui::PopStyleColor();
    if (ImFont* f = icon_font(tokens::EMPTY_STATE_ICON_SIZE); f)
        ImGui::PopFont();

    ImGui::Dummy(ImVec2(0.0f, tokens::SPACE_2 * s));
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, c.text_primary.a));
    const ImVec2 title_sz = ImGui::CalcTextSize(title ? title : "");
    ImGui::SetCursorPosX(start_x + (max_w - title_sz.x) * 0.5f);
    ImGui::TextUnformatted(title ? title : "");
    ImGui::PopStyleColor();

    if (subtitle && subtitle[0] != '\0')
    {
        ImGui::Dummy(ImVec2(0.0f, tokens::SPACE_1 * s));
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, c.text_tertiary.a));
        // Wrapped by hand: every line is centred, like the title.
        ImGui::BeginGroup();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
        const char* const end = subtitle + std::strlen(subtitle);
        for (const char* line = subtitle; line < end;)
        {
            const char* stop =
                static_cast<const char*>(std::memchr(line, '\n', static_cast<size_t>(end - line)));
            stop = ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(),
                                                          line,
                                                          stop ? stop : end,
                                                          max_w);
            if (stop == line)
                ++stop;
            ImGui::SetCursorPosX(start_x + (max_w - ImGui::CalcTextSize(line, stop).x) * 0.5f);
            ImGui::TextUnformatted(line, stop);
            line = stop;
            while (line < end && (*line == ' ' || *line == '\n'))
                ++line;
        }
        ImGui::PopStyleVar();
        ImGui::EndGroup();
        ImGui::PopStyleColor();
    }

    int clicked = -1;
    if (!actions.empty())
    {
        ImGui::Dummy(ImVec2(0.0f, tokens::SPACE_2 * s));
        clicked = empty_state_actions(actions, start_x, max_w);
    }

    ImGui::EndGroup();
    ImGui::PopID();
    return clicked;
}

bool toolbar_button(ui::Icon icon, const char* tooltip, bool active)
{
    const auto& c = theme();
    ImGui::PushID(tooltip ? tooltip : icon_str(icon));

    if (active)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.18f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(c.accent.r, c.accent.g, c.accent.b, 1.0f));
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Button,
                              ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.35f));
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, 0.95f));
    }
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          ImVec4(c.bg_elevated.r, c.bg_elevated.g, c.bg_elevated.b, 0.85f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.28f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));

    if (ImFont* f = icon_font(tokens::ICON_SM))
        ImGui::PushFont(f);
    const float size    = tokens::TOOLBAR_BUTTON_SIZE * overlay_scale();
    const bool  clicked = ImGui::Button(icon_str(icon), ImVec2(size, size));
    if (ImFont* f = icon_font(tokens::ICON_SM); f)
        ImGui::PopFont();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);

    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("%s", tooltip);
    if (clicked)
        log_ui_action("widget", tooltip ? tooltip : "toolbar_button", "ok", "toolbar_button");

    ImGui::PopID();
    return clicked;
}

void stat_card(const char* label, const char* value, const char* unit, const char* trend)
{
    const auto&  c   = theme();
    const float  s   = overlay_scale();
    const float  h   = tokens::STAT_CARD_HEIGHT * s;
    const float  w   = std::max(tokens::STAT_CARD_MIN_WIDTH * s, ImGui::GetContentRegionAvail().x);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImDrawList*  dl  = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos,
                      ImVec2(pos.x + w, pos.y + h),
                      ImGui::ColorConvertFloat4ToU32(
                          ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.58f)),
                      tokens::RADIUS_MD);
    dl->AddRect(pos,
                ImVec2(pos.x + w, pos.y + h),
                ImGui::ColorConvertFloat4ToU32(
                    ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, 0.45f)),
                tokens::RADIUS_MD);

    ImGui::BeginGroup();
    ImGui::SetCursorScreenPos(ImVec2(pos.x + tokens::SPACE_3 * s, pos.y + tokens::SPACE_2 * s));
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, c.text_tertiary.a));
    ImGui::TextUnformatted(label ? label : "");
    ImGui::PopStyleColor();

    ImGui::SetCursorScreenPos(ImVec2(pos.x + tokens::SPACE_3 * s, pos.y + 29.0f * s));
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, 1.0f));
    ImGui::TextUnformatted(value ? value : "-");
    ImGui::PopStyleColor();
    if (unit && unit[0] != '\0')
    {
        ImGui::SameLine(0.0f, tokens::SPACE_1);
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, c.text_tertiary.a));
        ImGui::TextUnformatted(unit);
        ImGui::PopStyleColor();
    }
    if (trend && trend[0] != '\0')
    {
        ImGui::SetCursorScreenPos(
            ImVec2(pos.x + w - ImGui::CalcTextSize(trend).x - tokens::SPACE_3 * s,
                   pos.y + tokens::SPACE_2 * s));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.9f));
        ImGui::TextUnformatted(trend);
        ImGui::PopStyleColor();
    }
    ImGui::EndGroup();
    ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + h + tokens::STAT_CARD_GAP * s));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

bool search_box(char* buf, size_t buf_size, const char* placeholder, bool* changed)
{
    const auto& c             = theme();
    bool        local_changed = false;
    ImGui::PushID(placeholder ? placeholder : "search_box");
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_MD * overlay_scale());
    const float s = overlay_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(28.0f * s, 5.0f * s));
    ImGui::PushStyleColor(ImGuiCol_FrameBg,
                          ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.72f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,
                          ImVec4(c.bg_elevated.r, c.bg_elevated.g, c.bg_elevated.b, 0.82f));
    ImGui::PushItemWidth(-1.0f);
    local_changed =
        ImGui::InputTextWithHint("##search", placeholder ? placeholder : "", buf, buf_size);
    ImVec2 min = ImGui::GetItemRectMin();
    ImVec2 max = ImGui::GetItemRectMax();
    ImGui::PopItemWidth();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(ImVec2(min.x + tokens::SPACE_2 * s,
                       min.y + (max.y - min.y - ImGui::GetTextLineHeight()) * 0.5f),
                ImGui::ColorConvertFloat4ToU32(
                    ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, 0.85f)),
                icon_str(ui::Icon::Search));

    if (buf && buf[0] != '\0')
    {
        // Not an item of its own: the text field under it keeps the mouse while it is edited.
        const float  btn = tokens::SEARCH_CLEAR_BTN_SIZE * s;
        const ImVec2 btn_min(max.x - btn - tokens::SPACE_1 * s,
                             min.y + (max.y - min.y - btn) * 0.5f);
        const ImVec2 btn_max(btn_min.x + btn, btn_min.y + btn);
        const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                             && ImGui::IsMouseHoveringRect(btn_min, btn_max);
        if (hovered)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Arrow);
            ImGui::SetTooltip("Clear search");
        }
        const char*  icon = icon_str(ui::Icon::Close);
        const ImVec2 size = ImGui::CalcTextSize(icon);
        dl->AddText(ImVec2(btn_min.x + (btn - size.x) * 0.5f, btn_min.y + (btn - size.y) * 0.5f),
                    to_imu32(hovered ? c.text_primary : c.text_secondary),
                    icon);
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            ImGui::ClearActiveID();   // the field would write its text back
            buf[0]        = '\0';
            local_changed = true;
            log_ui_action("widget", "Clear search", "ok", "search_box");
        }
    }

    if (changed)
        *changed = local_changed;
    ImGui::PopID();
    return local_changed;
}

bool filter_chip(const char* label, bool active)
{
    return chip(label, active);
}

void status_pill(const char* label, const Color& color, bool dot)
{
    const auto&  c      = theme();
    const Color  accent = (color.r > 0.0f || color.g > 0.0f || color.b > 0.0f) ? color : c.accent;
    const ImVec2 text   = ImGui::CalcTextSize(label ? label : "");
    const float  s      = overlay_scale();
    const float  dot_w  = dot ? (8.0f + tokens::SPACE_1) * s : 0.0f;
    const float  w      = text.x + dot_w + tokens::STATUS_BAR_PILL_PAD_H * 2.0f * s;
    const float  h      = tokens::STATUS_BAR_PILL_HEIGHT * s;
    const ImVec2 pos    = ImGui::GetCursorScreenPos();
    ImDrawList*  dl     = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos,
                      ImVec2(pos.x + w, pos.y + h),
                      ImGui::ColorConvertFloat4ToU32(
                          ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.62f)),
                      tokens::STATUS_BAR_PILL_RADIUS * s);
    dl->AddRect(pos,
                ImVec2(pos.x + w, pos.y + h),
                ImGui::ColorConvertFloat4ToU32(ImVec4(accent.r, accent.g, accent.b, 0.38f)),
                tokens::STATUS_BAR_PILL_RADIUS * s);
    float x = pos.x + tokens::STATUS_BAR_PILL_PAD_H * s;
    if (dot)
    {
        dl->AddCircleFilled(
            ImVec2(x + 3.0f * s, pos.y + h * 0.5f),
            3.0f * s,
            ImGui::ColorConvertFloat4ToU32(ImVec4(accent.r, accent.g, accent.b, 1.0f)));
        x += dot_w;
    }
    dl->AddText(ImVec2(x, pos.y + (h - text.y) * 0.5f),
                ImGui::ColorConvertFloat4ToU32(
                    ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, 0.95f)),
                label ? label : "");
    ImGui::Dummy(ImVec2(w, h));
}

void skeleton_rows(int count, float row_height)
{
    const auto& c  = theme();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w  = ImGui::GetContentRegionAvail().x;
    const float t  = static_cast<float>(std::fmod(ImGui::GetTime() * 1.8, 1.0));
    for (int i = 0; i < count; ++i)
    {
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float  alpha =
            0.25f + 0.18f * std::sin((t + static_cast<float>(i) * 0.16f) * 6.28318f);
        dl->AddRectFilled(pos,
                          ImVec2(pos.x + w, pos.y + row_height),
                          ImGui::ColorConvertFloat4ToU32(
                              ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, alpha)),
                          tokens::RADIUS_SM);
        ImGui::Dummy(ImVec2(w, row_height + tokens::SPACE_1));
    }
}

// ─── Group ──────────────────────────────────────────────────────────────────

void begin_group(const char* id)
{
    ImGui::PushID(id);
    ImGui::Indent(tokens::SPACE_3 * overlay_scale());
}

void end_group()
{
    ImGui::Unindent(tokens::SPACE_3 * overlay_scale());
    ImGui::PopID();
}

// ─── Color Swatch ───────────────────────────────────────────────────────────

void color_swatch(const spectra::Color& color, float size)
{
    ImVec2      pos  = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImU32       col  = ImGui::ColorConvertFloat4ToU32(ImVec4(color.r, color.g, color.b, color.a));
    draw->AddRectFilled(pos,
                        ImVec2(pos.x + size, pos.y + size),
                        col,
                        tokens::RADIUS_SM * overlay_scale());
    ImGui::Dummy(ImVec2(size, size));
}

// ─── Spacing Helpers ────────────────────────────────────────────────────────

void small_spacing()
{
    ImGui::Spacing();
}

void section_spacing()
{
    ImGui::Spacing();
    ImGui::Spacing();
}

// ─── Sparkline ──────────────────────────────────────────────────────────────

void sparkline(const char*            id,
               std::span<const float> values,
               float                  width,
               float                  height,
               const spectra::Color&  color)
{
    if (values.empty())
        return;

    const auto& c = theme();
    ImGui::PushID(id);

    float       w    = (width < 0.0f) ? ImGui::GetContentRegionAvail().x : width;
    ImVec2      pos  = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();

    // Find data range
    float vmin = values[0];
    float vmax = values[0];
    for (float v : values)
    {
        if (v < vmin)
            vmin = v;
        if (v > vmax)
            vmax = v;
    }
    float range = (vmax - vmin);
    if (range < 1e-10f)
        range = 1.0f;

    // Determine line color
    spectra::Color line_col = (color.r > 0.0f || color.g > 0.0f || color.b > 0.0f)
                                  ? color
                                  : spectra::Color{c.accent.r, c.accent.g, c.accent.b, c.accent.a};
    ImU32          col32 =
        ImGui::ColorConvertFloat4ToU32(ImVec4(line_col.r, line_col.g, line_col.b, line_col.a));
    ImU32 fill_col =
        ImGui::ColorConvertFloat4ToU32(ImVec4(line_col.r, line_col.g, line_col.b, 0.15f));

    // Draw filled area
    size_t n          = values.size();
    float  step       = w / static_cast<float>(n > 1 ? n - 1 : 1);
    float  baseline_y = pos.y + height;

    // Fill under the curve, one quad (convex) per segment down to the
    // baseline.  The area under a curve is not convex: filled as one convex
    // polygon it was drawn as a fan of streaks across the dips (S2-28).
    // No anti-aliasing fringe, so neighbouring quads leave no seams.
    if (n > 1)
    {
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        draw->PrimReserve(static_cast<int>(n - 1) * 6, static_cast<int>(n - 1) * 4);
        for (size_t i = 0; i + 1 < n; ++i)
        {
            const float x0 = pos.x + static_cast<float>(i) * step;
            const float x1 = pos.x + static_cast<float>(i + 1) * step;
            const float y0 = pos.y + height - ((values[i] - vmin) / range) * height;
            const float y1 = pos.y + height - ((values[i + 1] - vmin) / range) * height;
            draw->PrimQuadUV(ImVec2(x0, baseline_y),
                             ImVec2(x0, y0),
                             ImVec2(x1, y1),
                             ImVec2(x1, baseline_y),
                             uv,
                             uv,
                             uv,
                             uv,
                             fill_col);
        }
    }

    // Draw line
    for (size_t i = 0; i + 1 < n; ++i)
    {
        float x0 = pos.x + static_cast<float>(i) * step;
        float y0 = pos.y + height - ((values[i] - vmin) / range) * height;
        float x1 = pos.x + static_cast<float>(i + 1) * step;
        float y1 = pos.y + height - ((values[i + 1] - vmin) / range) * height;
        draw->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), col32, 1.5f);
    }

    ImGui::Dummy(ImVec2(w, height));
    ImGui::PopID();
}

// ─── Progress Bar ───────────────────────────────────────────────────────────

// ─── Badge ──────────────────────────────────────────────────────────────────

// ─── Separator Label ────────────────────────────────────────────────────────

void separator_label(const char* label, ImFont* font)
{
    const auto& c     = theme();
    float       avail = ImGui::GetContentRegionAvail().x;
    ImVec2      pos   = ImGui::GetCursorScreenPos();

    if (font)
        ImGui::PushFont(font);
    ImVec2 text_size = ImGui::CalcTextSize(label);
    if (font)
        ImGui::PopFont();

    float line_y = std::floor(pos.y + text_size.y * 0.5f);
    float gap    = tokens::SPACE_2 * overlay_scale();
    float text_x = (avail - text_size.x) * 0.5f;

    ImDrawList* draw     = ImGui::GetWindowDrawList();
    ImU32       line_col = ImGui::ColorConvertFloat4ToU32(
        ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, c.border_subtle.a));

    // Left line
    if (text_x > gap)
    {
        draw->AddLine(ImVec2(pos.x, line_y), ImVec2(pos.x + text_x - gap, line_y), line_col);
    }
    // Right line
    float right_start = pos.x + text_x + text_size.x + gap;
    if (right_start < pos.x + avail)
    {
        draw->AddLine(ImVec2(right_start, line_y), ImVec2(pos.x + avail, line_y), line_col);
    }

    // Centered text
    ImGui::SetCursorScreenPos(ImVec2(pos.x + text_x, pos.y));
    if (font)
        ImGui::PushFont(font);
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, c.text_tertiary.a));
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    if (font)
        ImGui::PopFont();
}

// ─── Integer Drag Field ─────────────────────────────────────────────────────

bool int_drag_field(const char* label, int& value, int speed, int min, int max, const char* fmt)
{
    const auto& c = theme();
    ImGui::PushID(label);

    // Side-by-side label-value layout
    field_label(label);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_SM * overlay_scale());

    ImGuiID wid = ImGui::GetID("##idrag");
    float   ht  = widget_hover_t(wid);
    float   hr  = c.bg_tertiary.r + 0.03f * ht;
    float   hg  = c.bg_tertiary.g + 0.03f * ht;
    float   hb  = c.bg_tertiary.b + 0.03f * ht;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(hr, hg, hb, c.bg_tertiary.a));
    ImGui::PushItemWidth(-1);

    auto fspeed = static_cast<float>(speed);
    // Typed values are clamped like dragged ones (see drag_field).
    filter_typed_number_input();
    offer_field_focus(label);
    push_input_outline();
    bool changed =
        ImGui::DragInt("##idrag", &value, fspeed, min, max, fmt, ImGuiSliderFlags_ClampOnInput);
    pop_input_outline();

    update_widget_hover(wid, ImGui::IsItemHovered());
    draw_focus_ring_if_needed();

    ImGui::PopItemWidth();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    ImGui::PopID();
    return changed;
}

// ─── Stat Row ───────────────────────────────────────────────────────────────

void stat_row(const char* label, const char* value, const char* unit)
{
    if (unit)
    {
        const std::string buf = std::format("{} {}", value, unit);
        text_row(label, buf.c_str(), 0.4f);
    }
    else
    {
        text_row(label, value, 0.4f);
    }
}

// ─── Focus Ring ─────────────────────────────────────────────────────────────

// ─── Hover Animation System ──────────────────────────────────────────────────

static std::unordered_map<unsigned int, float>& hover_state_map()
{
    static std::unordered_map<unsigned int, float> map;
    return map;
}

float widget_hover_t(unsigned int id)
{
    auto it = hover_state_map().find(id);
    return (it != hover_state_map().end()) ? it->second : 0.0f;
}

void update_widget_hover(unsigned int id, bool hovered)
{
    float  dt = ImGui::GetIO().DeltaTime;
    float& t  = hover_state_map()[id];
    t         = smooth_hover_state(t, dt, hovered);
}

// ─── Focus Ring ──────────────────────────────────────────────────────────────

void draw_focus_ring_if_needed(float pad_right)
{
    // Only show on keyboard navigation, not mouse.
    if (!ImGui::IsItemFocused() || ImGui::IsItemActive())
        return;

    // Check that focus came from keyboard (Tab / arrow keys)
    ImGuiIO& io = ImGui::GetIO();
    if (io.MouseDown[0] || io.MouseDown[1])
        return;

    const auto& c      = theme();
    ImVec2      r_min  = ImGui::GetItemRectMin();
    ImVec2      r_max  = ImGui::GetItemRectMax();
    const float s      = overlay_scale();
    float       offset = tokens::FOCUS_RING_OFFSET * s;
    float       radius = tokens::RADIUS_MD * s + offset;

    ImU32 ring_col = ImGui::ColorConvertFloat4ToU32(
        ImVec4(c.focus_ring.r, c.focus_ring.g, c.focus_ring.b, c.focus_ring.a));

    ImGui::GetWindowDrawList()->AddRect(ImVec2(r_min.x - offset, r_min.y - offset),
                                        ImVec2(r_max.x + offset + pad_right, r_max.y + offset),
                                        ring_col,
                                        radius,
                                        0,
                                        tokens::FOCUS_RING_WIDTH * s);
}

}   // namespace spectra::ui::widgets

#endif   // SPECTRA_USE_IMGUI
