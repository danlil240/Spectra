#ifdef SPECTRA_USE_IMGUI

    #include "annotation.hpp"

    #include <algorithm>
    #include <cfloat>
    #include <cmath>
    #include <cstring>
    #include <format>
    #include <imgui.h>
    #include <spectra/axes.hpp>
    #include <utility>

    #include "core/bidi.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/overlay/overlay_scale.hpp"

namespace spectra
{

void AnnotationManager::set_fonts(ImFont* body, ImFont* heading)
{
    font_body_    = body;
    font_heading_ = heading;
}

size_t AnnotationManager::add(double data_x, double data_y, const Axes* axes)
{
    Annotation a;
    a.data_x           = data_x;
    a.data_y           = data_y;
    a.axes             = axes;
    a.text             = "";
    a.editing          = true;
    const auto& accent = ui::theme().accent;
    a.color            = Color(accent.r, accent.g, accent.b, accent.a);
    a.offset_x         = 0.0f;
    a.offset_y         = -40.0f;

    // Cancel any other active edits
    for (auto& ann : annotations_)
        ann.editing = false;

    annotations_.push_back(std::move(a));
    size_t idx = annotations_.size() - 1;

    // Prepare edit buffer
    std::memset(edit_buf_, 0, sizeof(edit_buf_));
    edit_original_text_.clear();
    edit_before_.reset();
    edit_just_opened_ = true;

    return idx;
}

void AnnotationManager::insert(size_t index, Annotation ann)
{
    if (index > annotations_.size())
        index = annotations_.size();
    annotations_.insert(annotations_.begin() + static_cast<std::ptrdiff_t>(index), std::move(ann));
}

void AnnotationManager::begin_edit(size_t index)
{
    if (index >= annotations_.size())
        return;
    for (auto& ann : annotations_)
        ann.editing = false;
    auto& a             = annotations_[index];
    edit_before_        = a;
    a.editing           = true;
    edit_original_text_ = a.text;
    std::memset(edit_buf_, 0, sizeof(edit_buf_));
    std::strncpy(edit_buf_, a.text.c_str(), sizeof(edit_buf_) - 1);
    edit_just_opened_ = true;
}

template <typename Pred>
void AnnotationManager::erase_keeping_drag(Pred gone)
{
    size_t kept = 0;
    for (size_t i = 0; i < annotations_.size(); ++i)
    {
        if (gone(annotations_[i]))
        {
            if (drag_active_ && i == drag_index_)
                drag_active_ = false;
            continue;
        }
        if (drag_active_ && i == drag_index_)
            drag_index_ = kept;
        if (kept != i)
            annotations_[kept] = std::move(annotations_[i]);
        ++kept;
    }
    annotations_.resize(kept);
}

void AnnotationManager::remove(size_t index)
{
    if (index >= annotations_.size())
        return;
    const Annotation* const target = &annotations_[index];
    erase_keeping_drag([target](const Annotation& a) { return &a == target; });
}

void AnnotationManager::remove_for_axes(const Axes* axes)
{
    // @p axes may already be destroyed (is() never reads it); annotations
    // whose axes is gone are dropped too.
    erase_keeping_drag([axes](const Annotation& a)
                       { return a.axes.is(axes) || (a.axes.id() != 0 && !a.axes.get()); });
}

void AnnotationManager::prune()
{
    erase_keeping_drag([](const Annotation& a) { return a.axes.id() != 0 && !a.axes.get(); });
}

void AnnotationManager::clear()
{
    annotations_.clear();
    drag_active_ = false;
}

void AnnotationManager::commit_edit(const std::string& text)
{
    const auto it = std::find_if(annotations_.begin(),
                                 annotations_.end(),
                                 [](const Annotation& a) { return a.editing; });
    if (it == annotations_.end())
        return;
    const auto                index  = static_cast<size_t>(it - annotations_.begin());
    std::optional<Annotation> before = std::exchange(edit_before_, std::nullopt);
    std::optional<Annotation> after;
    it->text    = text;
    it->editing = false;
    if (text.empty())
        remove(index);
    else
        after = *it;
    std::memset(edit_buf_, 0, sizeof(edit_buf_));
    const bool changed = before ? before->text != text : after.has_value();
    if (changed && on_edited_)
        on_edited_(index, before, after);
}

void AnnotationManager::cancel_editing()
{
    for (size_t i = 0; i < annotations_.size();)
    {
        if (annotations_[i].editing)
        {
            // If the annotation has no text, remove it
            if (annotations_[i].text.empty())
            {
                annotations_.erase(annotations_.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            annotations_[i].editing = false;
        }
        ++i;
    }
}

bool AnnotationManager::is_editing() const
{
    for (const auto& a : annotations_)
    {
        if (a.editing)
            return true;
    }
    return false;
}

void AnnotationManager::begin_drag(size_t index, float screen_x, float screen_y)
{
    if (index >= annotations_.size())
        return;
    drag_active_         = true;
    drag_index_          = index;
    drag_start_mouse_x_  = screen_x;
    drag_start_mouse_y_  = screen_y;
    drag_start_offset_x_ = annotations_[index].offset_x;
    drag_start_offset_y_ = annotations_[index].offset_y;
}

void AnnotationManager::update_drag(float screen_x, float screen_y)
{
    if (!drag_active_ || drag_index_ >= annotations_.size())
        return;
    annotations_[drag_index_].offset_x = drag_start_offset_x_ + (screen_x - drag_start_mouse_x_);
    annotations_[drag_index_].offset_y = drag_start_offset_y_ + (screen_y - drag_start_mouse_y_);
}

void AnnotationManager::end_drag()
{
    drag_active_ = false;
}

void AnnotationManager::cancel_drag()
{
    if (drag_active_ && drag_index_ < annotations_.size())
    {
        annotations_[drag_index_].offset_x = drag_start_offset_x_;
        annotations_[drag_index_].offset_y = drag_start_offset_y_;
    }
    drag_active_ = false;
}

namespace
{
// Widest annotation text, unscaled: longer notes wrap.
constexpr float MAX_ANNOTATION_TEXT_W = 400.0f;

// The box of an annotation's text, kept inside the plot.
struct AnnotationBox
{
    float left = 0.0f, top = 0.0f, width = 0.0f, height = 0.0f;
    float wrap = 0.0f;   // width its text wraps at
};

AnnotationBox annotation_box(const char* text,
                             float       cx,
                             float       cy,
                             ImFont*     font,
                             float       font_size,
                             float       pad_x,
                             float       pad_y,
                             const Rect& plot)
{
    AnnotationBox b;
    b.wrap             = std::max(font_size * 4.0f,
                      std::min(MAX_ANNOTATION_TEXT_W * ui::overlay_scale(), plot.w - pad_x * 2.0f));
    const ImVec2 size  = font->CalcTextSizeA(font_size, FLT_MAX, b.wrap, text);
    b.width            = size.x + pad_x * 2.0f;
    b.height           = size.y + pad_y * 2.0f;
    const float room_x = std::max(plot.x, plot.x + plot.w - b.width);
    const float room_y = std::max(plot.y, plot.y + plot.h - b.height);
    b.left             = std::clamp(cx - b.width * 0.5f, plot.x, room_x);
    b.top              = std::clamp(cy - b.height * 0.5f, plot.y, room_y);
    return b;
}
}   // namespace

int AnnotationManager::hit_test(float              screen_x,
                                float              screen_y,
                                const AxisMapping& map,
                                float              radius_px,
                                const Axes*        filter_axes) const
{
    ImFont*     font  = font_body_ ? font_body_ : ImGui::GetFont();
    const float scale = ui::overlay_scale();
    const float fs    = ui::overlay_font_size(font);
    const float pad_x = 10.0f * scale;
    const float pad_y = 6.0f * scale;
    radius_px *= scale;

    for (size_t i = 0; i < annotations_.size(); ++i)
    {
        const auto& a = annotations_[i];
        // An annotation whose axes is gone is never hit-tested.
        if (a.axes.id() != 0 && !a.axes.get())
            continue;
        if (filter_axes && !a.axes.is(filter_axes))
            continue;

        // Anchors a log axis cannot draw (x or y <= 0) have no screen position.
        if (!map.x_drawable(a.data_x) || !map.y_drawable(a.data_y))
            continue;
        const auto sx = static_cast<float>(map.to_screen_x(a.data_x));
        const auto sy = static_cast<float>(map.to_screen_y(a.data_y));

        // Not drawn while its anchor is outside the viewport.
        const Rect& viewport = map.viewport();
        if (sx < viewport.x || sx > viewport.x + viewport.w || sy < viewport.y
            || sy > viewport.y + viewport.h)
            continue;

        // Annotation box position
        float box_cx = sx + a.offset_x;
        float box_cy = sy + a.offset_y;

        // Compute box size from text
        const char*         display_text = a.text.empty() ? "Click to type..." : a.text.c_str();
        const AnnotationBox box =
            annotation_box(display_text, box_cx, box_cy, font, fs, pad_x, pad_y, viewport);
        const float box_left  = box.left;
        const float box_right = box.left + box.width;
        const float box_top   = box.top;
        const float box_bot   = box.top + box.height;

        // Hit test the box
        constexpr float hit_margin = 4.0f;
        if (screen_x >= box_left - hit_margin && screen_x <= box_right + hit_margin
            && screen_y >= box_top - hit_margin && screen_y <= box_bot + hit_margin)
        {
            return static_cast<int>(i);
        }

        // Also hit test the anchor dot
        float dx = screen_x - sx;
        float dy = screen_y - sy;
        if (dx * dx + dy * dy <= radius_px * radius_px)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void AnnotationManager::draw(const AxisMapping& map,
                             float              opacity,
                             const Axes*        filter_axes,
                             ImDrawList*        dl)
{
    const Rect& viewport = map.viewport();
    if (annotations_.empty())
        return;

    const auto& colors   = theme_mgr_->colors();
    ImDrawList* fg       = dl ? dl : ImGui::GetForegroundDrawList();
    ImFont*     font     = font_body_ ? font_body_ : ImGui::GetFont();
    const float scale    = ui::overlay_scale();
    const float fs       = ui::overlay_font_size(font);
    const float pad_x    = 10.0f * scale;
    const float pad_y    = 6.0f * scale;
    const float corner_r = 8.0f * scale;
    const float dot_r    = 3.5f * scale;

    for (size_t i = 0; i < annotations_.size(); ++i)
    {
        auto& a = annotations_[i];

        // An annotation whose axes is gone is never drawn.
        if (a.axes.id() != 0 && !a.axes.get())
            continue;
        if (filter_axes && !a.axes.is(filter_axes))
            continue;

        // Anchors a log axis cannot draw (x or y <= 0) have no screen position.
        if (!map.x_drawable(a.data_x) || !map.y_drawable(a.data_y))
            continue;
        const auto sx = static_cast<float>(map.to_screen_x(a.data_x));
        const auto sy = static_cast<float>(map.to_screen_y(a.data_y));

        // Skip if anchor is outside viewport
        if (sx < viewport.x || sx > viewport.x + viewport.w || sy < viewport.y
            || sy > viewport.y + viewport.h)
            continue;

        // Box position (anchor + offset)
        float box_cx = sx + a.offset_x;
        float box_cy = sy + a.offset_y;

        // ── Inline editing via ImGui InputText ──────────────────────────
        if (a.editing)
        {
            // Copy current text to buffer if first frame
            if (edit_buf_[0] == '\0' && !a.text.empty())
            {
                std::strncpy(edit_buf_, a.text.c_str(), sizeof(edit_buf_) - 1);
            }

            // Draw anchor dot
            ImU32 dot_col = ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, opacity));
            fg->AddCircleFilled(ImVec2(sx, sy), dot_r + 1.0f, dot_col);

            // Draw leader line from anchor to box
            ImU32 line_col = ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.5f * opacity));
            fg->AddLine(ImVec2(sx, sy), ImVec2(box_cx, box_cy), line_col, 1.0f);

            // Draw ImGui input at the box position
            ImGui::SetNextWindowPos(ImVec2(box_cx - 100.0f * scale, box_cy - 14.0f * scale),
                                    ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(220.0f * scale, 0.0f), ImGuiCond_Always);

            const std::string win_id = std::format("##ann_edit_{}", i);

            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, corner_r);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
            ImGui::PushStyleColor(
                ImGuiCol_WindowBg,
                ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Border,
                                  ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.6f));

            ImGuiWindowFlags win_flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                                         | ImGuiWindowFlags_NoSavedSettings
                                         | ImGuiWindowFlags_AlwaysAutoResize
                                         | ImGuiWindowFlags_NoFocusOnAppearing;

            if (ImGui::Begin(win_id.c_str(), nullptr, win_flags))
            {
                ImGui::PushFont(font);
                ImGui::PushItemWidth(200.0f * scale);

                const std::string input_id = std::format("##ann_input_{}", i);

                // Auto-focus on first frame of editing
                if (edit_just_opened_ || ImGui::IsWindowAppearing())
                {
                    ImGui::SetKeyboardFocusHere();
                    edit_just_opened_ = false;
                }

                bool committed = ImGui::InputText(
                    input_id.c_str(),
                    edit_buf_,
                    sizeof(edit_buf_),
                    ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);

                const bool esc_pressed = ImGui::IsKeyPressed(ImGuiKey_Escape);
                const bool deactivated = ImGui::IsItemDeactivated();

                // Escape restores the previous text (a new, empty annotation
                // goes); Enter or clicking away takes the new one.
                if (esc_pressed || committed || deactivated)
                {
                    const size_t      count = annotations_.size();
                    const std::string text  = esc_pressed ? edit_original_text_ : edit_buf_;
                    commit_edit(text);
                    if (annotations_.size() < count)
                        --i;
                }

                ImGui::PopItemWidth();
                ImGui::PopFont();
            }
            ImGui::End();
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(3);
            continue;
        }

        // ── Non-editing: render the annotation box ──────────────────────
        const char* display_text = a.text.c_str();
        if (a.text.empty())
            continue;   // Don't render empty annotations

        const AnnotationBox box =
            annotation_box(display_text, box_cx, box_cy, font, fs, pad_x, pad_y, viewport);
        const float box_w    = box.width;
        const float box_h    = box.height;
        const float box_left = box.left;
        const float box_top  = box.top;
        box_cx               = box_left + box_w * 0.5f;
        box_cy               = box_top + box_h * 0.5f;

        // ── Anchor dot ──────────────────────────────────────────────────
        ImU32 dot_bg = ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.bg_primary.r, colors.bg_primary.g, colors.bg_primary.b, opacity));
        fg->AddCircleFilled(ImVec2(sx, sy), dot_r + 1.5f, dot_bg);

        ImU32 dot_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(a.color.r, a.color.g, a.color.b, opacity));
        fg->AddCircleFilled(ImVec2(sx, sy), dot_r, dot_col);

        // ── Leader line from anchor to box center ───────────────────────
        ImU32 line_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(a.color.r, a.color.g, a.color.b, 0.35f * opacity));
        fg->AddLine(ImVec2(sx, sy), ImVec2(box_cx, box_cy), line_col, 1.0f);

        // ── Shadow ──────────────────────────────────────────────────────
        ImU32 shadow_col = ImGui::ColorConvertFloat4ToU32(ImVec4(0, 0, 0, 0.12f * opacity));
        fg->AddRectFilled(ImVec2(box_left + 1.0f, box_top + 2.0f),
                          ImVec2(box_left + box_w + 1.0f, box_top + box_h + 2.0f),
                          shadow_col,
                          corner_r);

        // ── Box background ──────────────────────────────────────────────
        ImU32 bg_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_bg.r,
                                                             colors.tooltip_bg.g,
                                                             colors.tooltip_bg.b,
                                                             colors.tooltip_bg.a * opacity));
        fg->AddRectFilled(ImVec2(box_left, box_top),
                          ImVec2(box_left + box_w, box_top + box_h),
                          bg_col,
                          corner_r);

        // ── Box border ──────────────────────────────────────────────────
        ImU32 box_border =
            ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_border.r,
                                                  colors.tooltip_border.g,
                                                  colors.tooltip_border.b,
                                                  colors.tooltip_border.a * opacity));
        fg->AddRect(ImVec2(box_left, box_top),
                    ImVec2(box_left + box_w, box_top + box_h),
                    box_border,
                    corner_r,
                    0,
                    0.5f);

        // ── Color accent bar on left edge ───────────────────────────────
        ImU32 accent_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(a.color.r, a.color.g, a.color.b, 0.85f * opacity));
        fg->AddRectFilled(ImVec2(box_left, box_top + corner_r),
                          ImVec2(box_left + 2.5f, box_top + box_h - corner_r),
                          accent_col);

        // ── Text ────────────────────────────────────────────────────────
        const ImVec4 tc =
            (a.text_color.a > 0.0f)
                ? ImVec4(a.text_color.r, a.text_color.g, a.text_color.b, a.text_color.a * opacity)
                : ImVec4(colors.text_primary.r,
                         colors.text_primary.g,
                         colors.text_primary.b,
                         opacity);
        ImU32 text_col = ImGui::ColorConvertFloat4ToU32(tc);
        fg->AddText(font,
                    fs,
                    ImVec2(box_left + pad_x, box_top + pad_y),
                    text_col,
                    visual_order(display_text).c_str(),
                    nullptr,
                    box.wrap);
    }
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
