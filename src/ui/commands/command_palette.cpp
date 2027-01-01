#ifdef SPECTRA_USE_IMGUI

    #include "command_palette.hpp"

    #include <algorithm>
    #include <cstring>
    #include <imgui.h>
    #include <imgui_internal.h>
    #include <cmath>
    #include <spectra/logger.hpp>

    #include "command_registry.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/overlay_text_fit.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/icons.hpp"
    #include "shortcut_manager.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra
{

namespace
{

// The modifiers held when `key` went down in this frame.  io.KeyMods is their
// state after all of the frame's events, so without the Shift of a quick
// Shift+Enter that is let go before the next frame.
ImGuiKeyChord mods_at_press(ImGuiKey key)
{
    ImGuiKeyChord mods  = ImGui::GetIO().KeyMods;
    const auto&   trail = ImGui::GetCurrentContext()->InputEventsTrail;
    // Back from the end of the frame to the press, undoing each change.
    for (int i = trail.Size - 1; i >= 0; --i)
    {
        const ImGuiInputEvent& e = trail[i];
        if (e.Type != ImGuiInputEventType_Key)
            continue;
        if (e.Key.Key == key && e.Key.Down)
            return mods;
        if ((e.Key.Key & ImGuiMod_Mask_) != 0)
            mods = e.Key.Down ? (mods & ~e.Key.Key) : (mods | e.Key.Key);
    }
    return ImGui::GetIO().KeyMods;
}

}   // namespace

// ─── Open / Close ────────────────────────────────────────────────────────────

void CommandPalette::open()
{
    SPECTRA_LOG_TRACE("ui", "Command palette opened");
    open_          = true;
    focus_input_   = true;
    search_buf_[0] = '\0';
    last_query_.clear();
    selected_index_ = 0;
    results_.clear();
    scroll_offset_   = 0.0f;
    scroll_target_   = 0.0f;
    scroll_velocity_ = 0.0f;
    content_height_  = 0.0f;
    if (before_open_)
        before_open_();
    load_signals();
    fields_ = field_source_ ? field_source_() : std::vector<PaletteField>{};
    update_search();
}

void CommandPalette::close()
{
    SPECTRA_LOG_TRACE("ui", "Command palette closed");
    open_          = false;
    search_buf_[0] = '\0';
    last_query_.clear();
    results_.clear();
    signals_.clear();
    fields_.clear();
    signals_found_   = 0;
    signals_listed_  = 0;
    scroll_offset_   = 0.0f;
    scroll_target_   = 0.0f;
    scroll_velocity_ = 0.0f;
}

void CommandPalette::load_signals()
{
    signals_ = signal_source_ ? signal_source_() : std::vector<PaletteSignal>{};
}

std::string CommandPalette::shortcut_text(const std::string& command_id) const
{
    return shortcut_list_text(shortcuts_, registry_, command_id);
}

std::string CommandPalette::result_id(size_t i) const
{
    if (i >= results_.size())
        return {};
    if (results_[i].command)
        return results_[i].command->id;
    if (const PaletteField* field = results_[i].field)
        return "field:" + field->where + "/" + field->name;
    const PaletteSignal& signal = signals_[results_[i].signal];
    return "signal:" + signal.source + "/" + signal.name;
}

void CommandPalette::toggle()
{
    if (open_)
        close();
    else
        open();
}

// ─── Search ──────────────────────────────────────────────────────────────────

namespace
{

constexpr size_t MAX_COMMANDS = 50;
// Between commands a few signals are enough; "@" lists more.
constexpr size_t MAX_SIGNALS_AMONG_COMMANDS = 30;
constexpr size_t MAX_SIGNALS                = 200;
constexpr size_t MAX_FIELDS                 = 20;

// Takes the result's section, or its command's category.  Signals and fields
// are never listed under a heading.
template <typename Result>
std::string_view group_label(const Result& result)
{
    if (!result.section.empty() || !result.command)
        return result.section;
    return result.command->category;
}

}   // namespace

CommandListingOptions CommandPalette::default_listing_options(bool has_figure)
{
    CommandListingOptions options;
    if (has_figure)
        options.featured_ids = {"view.autofit",
                                "view.reset",
                                "view.toggle_grid",
                                "view.toggle_legend",
                                "file.export_png",
                                "panel.open_settings"};
    else
        // The start page (QA S1-33): view commands would do nothing.
        options.featured_ids = {"file.open",
                                "file.recent.0",
                                "file.recent.1",
                                "file.recent.2",
                                "file.open_log",
                                "figure.new",
                                "file.open_layout",
                                "panel.open_settings"};
    options.recent_exclude_ids = {"app.command_palette", "app.cancel"};
    // A recent-file item names another file once the list changes.
    for (int i = 0; i < 16; ++i)
        options.recent_exclude_ids.push_back("file.recent." + std::to_string(i));
    options.max_recent = 5;
    return options;
}

void CommandPalette::update_search()
{
    if (!registry_)
        return;

    std::string query(search_buf_);
    if (query == last_query_ && !results_.empty())
        return;
    last_query_     = query;
    signals_found_  = 0;
    signals_listed_ = 0;
    results_.clear();

    if (query.empty())
    {
        for (const CommandSearchResult& r : registry_->default_listing(
                 default_listing_options(has_figure_fn_ ? has_figure_fn_() : true)))
            results_.push_back({r.command, nullptr, 0, r.score, r.section});
    }
    else if (query.front() == '@')
        search_signals_only(std::string_view(query).substr(1));
    else
        search_all(query);

    // Clamp selected index
    if (selected_index_ >= static_cast<int>(results_.size()))
    {
        selected_index_ = results_.empty() ? 0 : static_cast<int>(results_.size()) - 1;
    }
}

void CommandPalette::search_signals_only(std::string_view query)
{
    const std::vector<size_t> found = search_palette_signals(signals_, query);
    signals_found_                  = found.size();
    signals_listed_                 = std::min(found.size(), MAX_SIGNALS);
    for (size_t i = 0; i < signals_listed_; ++i)
        results_.push_back({nullptr, nullptr, found[i], 0, {}});
}

void CommandPalette::search_all(const std::string& query)
{
    // Best match first; each row names its category or file.
    for (const CommandSearchResult& r : registry_->search(query, MAX_COMMANDS))
        results_.push_back({r.command, nullptr, 0, r.score, r.section});

    const std::vector<size_t> found = search_palette_signals(signals_, query);
    signals_found_                  = found.size();
    signals_listed_                 = std::min(found.size(), MAX_SIGNALS_AMONG_COMMANDS);
    for (size_t i = 0; i < signals_listed_; ++i)
        results_.push_back(
            {nullptr, nullptr, found[i], palette_signal_score(signals_[found[i]], query), {}});

    const std::vector<size_t> fields = search_palette_fields(fields_, query);
    for (size_t i = 0; i < std::min(fields.size(), MAX_FIELDS); ++i)
    {
        const PaletteField& field = fields_[fields[i]];
        results_.push_back({nullptr, &field, 0, palette_field_score(field, query), {}});
    }
    // Stable: a command stays before a signal found equally well, and both before a field.
    std::stable_sort(results_.begin(),
                     results_.end(),
                     [](const Result& a, const Result& b) { return a.score > b.score; });
}

bool CommandPalette::lists_signals() const
{
    return signals_listed_ > 0;
}

bool CommandPalette::activate(size_t i, int mods)
{
    if (i >= results_.size())
        return false;
    if (const Command* cmd = results_[i].command)
    {
        if (!cmd->callback || !cmd->enabled)
            return false;
        const std::string cmd_id = cmd->id;
        close();
        registry_->execute(cmd_id);
        return true;
    }

    if (results_[i].field)
    {
        if (!field_opener_)
            return false;
        // A copy: closing clears the list.
        const PaletteField field = *results_[i].field;
        close();
        field_opener_(field);
        return true;
    }

    // A copy: plotting may change what the list points at.
    const PaletteSignal signal = signals_[results_[i].signal];
    if (!signal.disabled.empty() || !signal_plotter_)
        return false;
    const PaletteSignalPlace place = (mods & ImGuiMod_Shift) != 0 ? PaletteSignalPlace::NewSubplot
                                                                  : PaletteSignalPlace::ActivePlot;
    if ((mods & ImGuiMod_Ctrl) == 0)
    {
        close();
        signal_plotter_(signal, place);
        return true;
    }
    signal_plotter_(signal, place);
    // Ready for the next one: the marks are up to date, and typing replaces
    // the query (Enter took the focus from the field, which selects its text
    // when it comes back).
    load_signals();
    results_.clear();
    update_search();
    focus_input_ = true;
    return true;
}

// ─── Keyboard ────────────────────────────────────────────────────────────────

bool CommandPalette::handle_keyboard()
{
    if (ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        close();
        return false;
    }

    const int n = static_cast<int>(results_.size());
    if (n > 0)
    {
        const int page_step =
            std::max(1, static_cast<int>(visible_height_ / RESULT_ITEM_HEIGHT) - 1);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
        {
            selected_index_     = (selected_index_ <= 0) ? (n - 1) : (selected_index_ - 1);
            scroll_to_selected_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
        {
            selected_index_     = (selected_index_ + 1) % n;
            scroll_to_selected_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp))
        {
            selected_index_     = std::max(0, selected_index_ - page_step);
            scroll_to_selected_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_PageDown))
        {
            selected_index_     = std::min(n - 1, selected_index_ + page_step);
            scroll_to_selected_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Home) && !ImGui::GetIO().WantTextInput)
        {
            selected_index_     = 0;
            scroll_to_selected_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_End) && !ImGui::GetIO().WantTextInput)
        {
            selected_index_     = n - 1;
            scroll_to_selected_ = true;
        }
    }

    // Not while it is held: Ctrl+Enter would plot a signal many times.
    for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter})
        if (selected_index_ >= 0 && ImGui::IsKeyPressed(key, false))
            return activate(static_cast<size_t>(selected_index_), mods_at_press(key));

    return false;
}

// ─── Draw ────────────────────────────────────────────────────────────────────

void CommandPalette::draw_signal_row(const PaletteSignal& signal,
                                     float                left,
                                     float                right,
                                     float                top,
                                     float                height) const
{
    const auto& colors = ui::theme();
    const float s      = ui::overlay_scale();
    ImDrawList* dl     = ImGui::GetWindowDrawList();
    const float text_y = top + (height - ImGui::GetTextLineHeight()) * 0.5f;
    const bool  usable = signal.disabled.empty();

    // A dot in the colour of its series when it is plotted, else a ring: this
    // is a signal, not a command.
    const float  radius = 4.0f * s;
    const ImVec2 centre(left + radius, top + height * 0.5f);
    const auto   ring = ui::ensure_contrast(colors.text_tertiary, colors.bg_elevated, 3.0f);
    if (signal.plotted)
        dl->AddCircleFilled(centre,
                            radius,
                            ImGui::ColorConvertFloat4ToU32(
                                ImVec4(signal.color.r, signal.color.g, signal.color.b, 1.0f)));
    else
        dl->AddCircle(centre, radius - 0.5f * s, ui::to_imu32(ring, 1.0f), 0, s);

    const float name_x = left + radius * 2.0f + ui::tokens::SPACE_2 * s;
    std::string name   = signal.name;
    if (!usable)
        name += " (" + signal.disabled + ")";
    // The file and the unit.
    std::string from = signal.source;
    if (!signal.unit.empty())
        from += (from.empty() ? "" : ", ") + signal.unit;
    draw_name_and_place(name, from, name_x, right, text_y, usable);
}

void CommandPalette::draw_name_and_place(const std::string& name,
                                         const std::string& place,
                                         float              left,
                                         float              right,
                                         float              text_y,
                                         bool               usable) const
{
    const auto& colors = ui::theme();
    ImDrawList* dl     = ImGui::GetWindowDrawList();
    const auto  width  = [](std::string_view t)
    { return ImGui::CalcTextSize(t.data(), t.data() + t.size()).x; };

    const std::string shown = ui::overlay_fit::ellipsize(name, right - left, width);
    dl->AddText(ImVec2(left, text_y),
                ui::to_imu32(colors.text_primary, usable ? 1.0f : 0.55f),
                shown.c_str());

    const float gap  = ui::tokens::SPACE_3 * ui::overlay_scale();
    const float room = right - (left + width(shown) + gap);
    if (place.empty() || room < width("..."))
        return;
    const std::string from = ui::overlay_fit::ellipsize(place, room, width);
    const auto        ink  = ui::ensure_contrast(colors.text_tertiary, colors.bg_elevated, 4.5f);
    dl->AddText(ImVec2(right - width(from), text_y), ui::to_imu32(ink, 1.0f), from.c_str());
}

void CommandPalette::draw_signal_footer() const
{
    const auto& colors = ui::theme();
    const float s      = ui::overlay_scale();
    // ImGui reads Cmd as its Ctrl on macOS.
    std::string text = std::string("Enter plots a signal, +Shift in a new subplot, ")
                       + (ImGui::GetIO().ConfigMacOSXBehaviors ? "+Cmd" : "+Ctrl") + " stays open";
    if (signals_listed_ < signals_found_)
        text = std::to_string(signals_listed_) + " of " + std::to_string(signals_found_)
               + " signals. " + text;
    text = ui::overlay_fit::ellipsize(
        text,
        ImGui::GetContentRegionAvail().x - ui::tokens::SPACE_3 * s,
        [](std::string_view t) { return ImGui::CalcTextSize(t.data(), t.data() + t.size()).x; });
    const auto ink = ui::ensure_contrast(colors.text_tertiary, colors.bg_elevated, 4.5f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ui::tokens::SPACE_3 * s);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(ink));
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopStyleColor();
}

bool CommandPalette::draw(float window_width, float window_height)
{
    if (!open_)
    {
        opacity_            = 0.0f;
        scale_              = 0.98f;
        scrollbar_opacity_  = 0.0f;
        scrollbar_hover_t_  = 0.0f;
        scrollbar_dragging_ = false;
        return false;
    }

    float dt = ImGui::GetIO().DeltaTime;
    if (dt <= 0.0f)
        dt = 1.0f / 60.0f;

    // Animate open
    opacity_ = std::min(1.0f, opacity_ + dt * ANIM_SPEED);
    scale_   = scale_ + (1.0f - scale_) * std::min(1.0f, dt * ANIM_SPEED);

    const auto& colors = ui::theme();

    // Everything grows with the UI scale, as the text does.
    const float s             = ui::overlay_scale();
    const float row_h         = RESULT_ITEM_HEIGHT * s;
    const float space_1       = ui::tokens::SPACE_1 * s;
    const float space_2       = ui::tokens::SPACE_2 * s;
    const float space_3       = ui::tokens::SPACE_3 * s;
    const float space_4       = ui::tokens::SPACE_4 * s;
    const float window_margin = space_4;

    // ─── Compute content height ────────────────────────────────────────────
    // Use measured_content_ from previous frame (actual ImGui cursor delta).
    // Fall back to constant-based estimate when no measurement exists yet.
    float total_content_h = NAN;
    if (measured_content_ > 1.0f)
    {
        total_content_h = measured_content_;
    }
    else
    {
        // Estimate from constants + actual ImGui item spacing (first frame only)
        float sp        = ImGui::GetStyle().ItemSpacing.y;
        total_content_h = 0.0f;
        std::string_view prev_cat;
        for (auto& result : results_)
        {
            if (group_label(result) != prev_cat)
            {
                prev_cat = group_label(result);
                // Dummy + text + dummy, each followed by ItemSpacing
                total_content_h += CATEGORY_HEADER_HEIGHT * s + sp * 2;
            }
            total_content_h += row_h + sp;
        }
        if (results_.empty())
            total_content_h = row_h * 1.75f + space_4;   // "No matching commands" and the hint
    }
    content_height_ = total_content_h;

    // Compute palette height: overhead (input + separator + padding) + content, capped at max.
    // measured_overhead_ is updated each frame from GetContentRegionAvail; use conservative
    // fallback on first frame (before we have a measurement).
    float overhead  = (measured_overhead_ > 1.0f) ? measured_overhead_ : 80.0f * s;
    float palette_y = window_height * 0.2f;
    float palette_h =
        std::min({PALETTE_MAX_HEIGHT * s,
                  overhead + total_content_h,
                  std::max(overhead + row_h, window_height - palette_y - window_margin)});
    // visible_height_ is refined later via GetContentRegionAvail; use estimate for scrollbar.
    visible_height_  = palette_h - overhead;
    float max_scroll = std::max(0.0f, content_height_ - visible_height_);
    bool  scrollable = max_scroll > 0.5f;

    // ─── Palette geometry (computed early for scrollbar hit-testing) ─────────
    float palette_w =
        std::min(PALETTE_WIDTH * s, std::max(1.0f, window_width - window_margin * 2.0f)) * scale_;
    float palette_x = (window_width - palette_w) * 0.5f;

    // Scrollbar geometry
    const float SB_WIDTH_THIN = 4.0f * s;
    const float SB_WIDTH_WIDE = 7.0f * s;
    const float SB_MARGIN     = 3.0f * s;
    const float SB_MIN_THUMB  = 28.0f * s;
    const float SB_HIT_PAD    = 8.0f * s;   // Extra hit-test padding

    // Results region screen coords
    float results_top_y = palette_y + INPUT_HEIGHT * s + space_2;
    float results_bot_y = results_top_y + visible_height_;

    float sb_track_top = results_top_y + 4.0f * s;
    float sb_track_bot = results_bot_y - 4.0f * s;
    float sb_track_h   = sb_track_bot - sb_track_top;

    float sb_thumb_h   = 0.0f;
    float sb_thumb_top = 0.0f;
    if (scrollable && sb_track_h > SB_MIN_THUMB)
    {
        float ratio        = visible_height_ / content_height_;
        sb_thumb_h         = std::max(SB_MIN_THUMB, sb_track_h * ratio);
        float scroll_ratio = (max_scroll > 0.0f) ? (scroll_offset_ / max_scroll) : 0.0f;
        sb_thumb_top       = sb_track_top + scroll_ratio * (sb_track_h - sb_thumb_h);
    }

    float sb_width = SB_WIDTH_THIN + (SB_WIDTH_WIDE - SB_WIDTH_THIN) * scrollbar_hover_t_;
    float sb_right = palette_x + palette_w - SB_MARGIN;
    float sb_left  = sb_right - sb_width;

    // ─── Scrollbar drag handling (before scroll physics) ────────────────────
    {
        ImGuiIO& io    = ImGui::GetIO();
        ImVec2   mouse = io.MousePos;

        // Hit-test scrollbar region (wider than visual for easy grab)
        bool mouse_in_sb = scrollable && sb_thumb_h > 0.0f && mouse.x >= (sb_left - SB_HIT_PAD)
                           && mouse.x <= (sb_right + SB_HIT_PAD) && mouse.y >= sb_track_top
                           && mouse.y <= sb_track_bot;

        if (scrollbar_dragging_)
        {
            if (ImGui::IsMouseDown(0))
            {
                float new_thumb_top = mouse.y - scrollbar_drag_offset_;
                float clamped =
                    std::max(sb_track_top, std::min(new_thumb_top, sb_track_bot - sb_thumb_h));
                float ratio      = (sb_track_h > sb_thumb_h)
                                       ? (clamped - sb_track_top) / (sb_track_h - sb_thumb_h)
                                       : 0.0f;
                scroll_target_   = ratio * max_scroll;
                scroll_velocity_ = 0.0f;
            }
            else
            {
                scrollbar_dragging_ = false;
            }
        }
        else if (mouse_in_sb && ImGui::IsMouseClicked(0))
        {
            // Check if click is on thumb or on track
            if (mouse.y >= sb_thumb_top && mouse.y <= sb_thumb_top + sb_thumb_h)
            {
                scrollbar_dragging_    = true;
                scrollbar_drag_offset_ = mouse.y - sb_thumb_top;
            }
            else
            {
                // Click on track — jump to position
                float ratio =
                    (sb_track_h > sb_thumb_h)
                        ? (mouse.y - sb_track_top - sb_thumb_h * 0.5f) / (sb_track_h - sb_thumb_h)
                        : 0.0f;
                ratio            = std::max(0.0f, std::min(1.0f, ratio));
                scroll_target_   = ratio * max_scroll;
                scroll_velocity_ = 0.0f;
            }
        }

        // Animate scrollbar hover
        float sb_hover_target = (mouse_in_sb || scrollbar_dragging_) ? 1.0f : 0.0f;
        scrollbar_hover_t_ += (sb_hover_target - scrollbar_hover_t_) * std::min(1.0f, 15.0f * dt);
    }

    // ─── Smooth scroll physics ──────────────────────────────────────────────
    bool scrolling = false;
    {
        ImGuiIO& io = ImGui::GetIO();
        if (io.MouseWheel != 0.0f)
        {
            float wheel = -io.MouseWheel;
            // Direct target offset — no separate velocity accumulation that causes bounce
            scroll_target_ += wheel * SCROLL_SPEED * s;
            // Give a gentle velocity for momentum (proportional to wheel, not additive)
            scroll_velocity_ = wheel * SCROLL_SPEED * s * 4.0f;
            io.MouseWheel    = 0.0f;
            scrolling        = true;
        }
    }

    // Apply inertial velocity to target
    if (std::abs(scroll_velocity_) > SCROLL_VEL_THRESHOLD)
    {
        scroll_target_ += scroll_velocity_ * dt;
        // Dampen
        scroll_velocity_ *= std::max(0.0f, 1.0f - SCROLL_DECEL * dt);
        scrolling = true;

        // Kill velocity at bounds to prevent bounce
        if (scroll_target_ <= 0.0f)
        {
            scroll_target_   = 0.0f;
            scroll_velocity_ = 0.0f;
        }
        else if (scroll_target_ >= max_scroll)
        {
            scroll_target_   = max_scroll;
            scroll_velocity_ = 0.0f;
        }
    }
    else
    {
        scroll_velocity_ = 0.0f;
    }

    // Hard clamp target
    scroll_target_ = std::max(0.0f, std::min(scroll_target_, max_scroll));

    // Smooth interpolation towards target
    float lerp_t = std::min(1.0f, SCROLL_SMOOTHING * dt);
    scroll_offset_ += (scroll_target_ - scroll_offset_) * lerp_t;

    // Snap when very close
    if (std::abs(scroll_offset_ - scroll_target_) < 0.3f)
    {
        scroll_offset_ = scroll_target_;
    }

    // Hard clamp offset too (safety)
    scroll_offset_ = std::max(0.0f, std::min(scroll_offset_, max_scroll));

    // ─── Scrollbar opacity animation ────────────────────────────────────────
    {
        bool sb_active = scrolling || scrollbar_dragging_ || scrollbar_hover_t_ > 0.05f
                         || std::abs(scroll_offset_ - scroll_target_) > 1.0f;
        // float sb_opacity_target = sb_active ? 1.0f : 0.0f;  // Currently unused
        if (sb_active)
        {
            scrollbar_opacity_ += (1.0f - scrollbar_opacity_) * std::min(1.0f, 20.0f * dt);
        }
        else
        {
            scrollbar_opacity_ += (0.0f - scrollbar_opacity_) * std::min(1.0f, 3.0f * dt);
        }
        if (scrollbar_opacity_ < 0.01f)
            scrollbar_opacity_ = 0.0f;
    }

    // ─── Dimming and shadow, in a window of their own below the palette ─────
    // (on the foreground list they would darken the palette itself, or leave
    // out a square around its round corners).
    ImU32 overlay_col = IM_COL32(static_cast<int>(colors.bg_overlay.r * 255),
                                 static_cast<int>(colors.bg_overlay.g * 255),
                                 static_cast<int>(colors.bg_overlay.b * 255),
                                 static_cast<int>(colors.bg_overlay.a * opacity_ * 0.5f * 255));
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(window_width, window_height));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##command_palette_dim",
                 nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs
                     | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings
                     | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoDocking);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImDrawList* dim = ImGui::GetWindowDrawList();
    dim->AddRectFilled(ImVec2(0, 0), ImVec2(window_width, window_height), overlay_col);
    constexpr int SHADOW_LAYERS = 6;
    for (int i = SHADOW_LAYERS; i >= 1; --i)
    {
        const float spread = 2.0f * s * static_cast<float>(i);
        dim->AddRectFilled(
            ImVec2(palette_x - spread * 0.5f, palette_y),
            ImVec2(palette_x + palette_w + spread * 0.5f, palette_y + palette_h + spread),
            IM_COL32(0, 0, 0, static_cast<int>(14 * opacity_)),
            ui::tokens::RADIUS_LG * s + spread * 0.5f);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);

    // ─── Click outside palette to dismiss (any mouse button) ───────────────
    if (ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1) || ImGui::IsMouseClicked(2))
    {
        ImVec2 mp         = ImGui::GetIO().MousePos;
        bool   on_palette = mp.x >= palette_x && mp.x <= palette_x + palette_w && mp.y >= palette_y
                          && mp.y <= palette_y + palette_h;
        if (!on_palette)
        {
            close();
            return false;
        }
    }

    // ─── Palette window ─────────────────────────────────────────────────────
    ImGui::SetNextWindowPos(ImVec2(palette_x, palette_y));
    ImGui::SetNextWindowSize(ImVec2(palette_w, palette_h));
    ImGui::SetNextWindowFocus();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::tokens::RADIUS_LG * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(space_2, space_2));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(
        ImGuiCol_WindowBg,
        ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, opacity_));
    ImGui::PushStyleColor(ImGuiCol_Border,
                          ImVec4(colors.border_default.r,
                                 colors.border_default.g,
                                 colors.border_default.b,
                                 opacity_ * 0.8f));

    ImGuiWindowFlags palette_flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

    bool executed = false;

    if (ImGui::Begin("##command_palette", nullptr, palette_flags))
    {
        // Search input
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::tokens::RADIUS_SM * s);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(space_3, space_2));
        ImGui::PushStyleColor(
            ImGuiCol_FrameBg,
            ImVec4(colors.bg_tertiary.r, colors.bg_tertiary.g, colors.bg_tertiary.b, 1.0f));
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            ImVec4(colors.text_primary.r, colors.text_primary.g, colors.text_primary.b, 1.0f));

        ImGui::SetNextItemWidth(palette_w - space_4);

        if (focus_input_)
        {
            ImGui::SetKeyboardFocusHere();
            focus_input_ = false;
        }

        if (font_body_)
            ImGui::PushFont(font_body_);

        bool input_changed =
            ImGui::InputTextWithHint("##palette_search",
                                     signals_.empty() ? "Type a command or a setting..."
                                                      : "Type a command, a setting or a signal, "
                                                        "@ for signals only",
                                     search_buf_,
                                     sizeof(search_buf_),
                                     ImGuiInputTextFlags_AutoSelectAll);

        if (font_body_)
            ImGui::PopFont();

        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);

        if (input_changed)
        {
            update_search();
            selected_index_   = 0;
            scroll_offset_    = 0.0f;
            scroll_target_    = 0.0f;
            scroll_velocity_  = 0.0f;
            measured_content_ = 0.0f;   // Force re-measurement for new result set
        }

        executed = handle_keyboard();

        // Separator
        ImGui::PushStyleColor(
            ImGuiCol_Separator,
            ImVec4(colors.border_subtle.r, colors.border_subtle.g, colors.border_subtle.b, 0.5f));
        ImGui::Separator();
        ImGui::PopStyleColor();

        // ─── Results list ───────────────────────────────────────────────
        if (!results_.empty())
        {
            // Measure actual remaining space — and record overhead for next frame's sizing.
            const bool  footer = lists_signals();
            const float footer_h =
                footer ? ImGui::GetTextLineHeight() + ImGui::GetStyle().ItemSpacing.y + space_1
                       : 0.0f;
            float avail        = std::max(1.0f, ImGui::GetContentRegionAvail().y - footer_h);
            measured_overhead_ = palette_h - avail;
            visible_height_    = avail;
            ImGui::BeginChild("##palette_results",
                              ImVec2(0, visible_height_),
                              0,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

            ImGui::SetScrollY(scroll_offset_);

            float            content_start_y = ImGui::GetCursorPosY();
            std::string_view current_category;
            const bool       show_group_headers = last_query_.empty();
            int              clicked            = -1;   // run after the list is drawn
            float            selected_item_y    = 0.0f;
            bool             have_selected_y    = false;

            for (int i = 0; i < static_cast<int>(results_.size()); ++i)
            {
                const Result result = results_[i];

                // Category header (empty query only — search results are score-ranked)
                if (show_group_headers && group_label(result) != current_category)
                {
                    current_category = group_label(result);
                    if (font_heading_)
                        ImGui::PushFont(font_heading_);
                    // text_tertiary sits right at 4.5:1 on bg_elevated in the dark
                    // themes; lift it so the group labels clear WCAG AA with headroom.
                    const ui::Color header_ink =
                        ui::ensure_contrast(colors.text_tertiary, colors.bg_elevated, 4.8f);
                    ImGui::PushStyleColor(ImGuiCol_Text,
                                          ImVec4(header_ink.r, header_ink.g, header_ink.b, 1.0f));
                    ImGui::Dummy(ImVec2(0, space_1));
                    ImGui::TextUnformatted(current_category.data(),
                                           current_category.data() + current_category.size());
                    ImGui::Dummy(ImVec2(0, space_1 * 0.5f));
                    ImGui::PopStyleColor();
                    if (font_heading_)
                        ImGui::PopFont();
                }

                bool is_selected = (i == selected_index_);
                if (is_selected)
                {
                    selected_item_y = ImGui::GetCursorPosY() - content_start_y;
                    have_selected_y = true;
                }
                ImVec2 item_pos = ImGui::GetCursorScreenPos();
                float  item_w   = ImGui::GetContentRegionAvail().x;

                if (is_selected)
                {
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        ImVec2(item_pos.x + 3 * s, item_pos.y + s),
                        ImVec2(item_pos.x + item_w - 3 * s, item_pos.y + row_h - s),
                        IM_COL32(static_cast<int>(colors.accent_muted.r * 255),
                                 static_cast<int>(colors.accent_muted.g * 255),
                                 static_cast<int>(colors.accent_muted.b * 255),
                                 60),
                        ui::tokens::RADIUS_MD * s);
                }

                ImGui::PushID(i);
                if (ImGui::InvisibleButton("##item", ImVec2(item_w, row_h)))
                    clicked = i;

                // Hover selects only when the mouse moves: a pointer resting over
                // the list otherwise pinned the selection and swallowed arrow keys.
                const ImVec2 mouse_delta = ImGui::GetIO().MouseDelta;
                if (ImGui::IsItemHovered() && (mouse_delta.x != 0.0f || mouse_delta.y != 0.0f))
                {
                    selected_index_ = i;
                }

                ImVec2 text_pos(item_pos.x + space_3,
                                item_pos.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f);

                if (font_body_)
                    ImGui::PushFont(font_body_);

                if (!result.command)
                {
                    const float right = item_pos.x + item_w - space_3;
                    if (result.field)
                        draw_name_and_place(result.field->name,
                                            result.field->where,
                                            text_pos.x,
                                            right,
                                            text_pos.y,
                                            true);
                    else
                        draw_signal_row(signals_[result.signal],
                                        text_pos.x,
                                        right,
                                        item_pos.y,
                                        row_h);
                    if (font_body_)
                        ImGui::PopFont();
                    ImGui::PopID();
                    continue;
                }

                std::string       label_text = result.command->label;
                const std::string reason     = result.command->unavailable_reason();
                const bool        usable     = result.command->enabled && reason.empty();
                if (!usable)
                    label_text += reason.empty() ? " (unavailable)" : " (" + reason + ")";
                const std::string live_shortcut = shortcut_text(result.command->id);
                float             right_edge    = item_pos.x + item_w - space_3;
                if (!live_shortcut.empty())
                {
                    ImVec2 shortcut_size = ImGui::CalcTextSize(live_shortcut.c_str());
                    float  badge_x       = item_pos.x + item_w - shortcut_size.x - space_4;
                    float  badge_y       = text_pos.y;

                    ImVec2 badge_min(badge_x - space_2, badge_y - 3 * s);
                    ImVec2 badge_max(badge_x + shortcut_size.x + space_2,
                                     badge_y + shortcut_size.y + 3 * s);
                    right_edge = badge_min.x - space_2;

                    ImGui::GetWindowDrawList()->AddRectFilled(
                        badge_min,
                        badge_max,
                        IM_COL32(static_cast<int>(colors.bg_tertiary.r * 255),
                                 static_cast<int>(colors.bg_tertiary.g * 255),
                                 static_cast<int>(colors.bg_tertiary.b * 255),
                                 255),
                        ui::tokens::RADIUS_SM * s);

                    ImGui::GetWindowDrawList()->AddRect(
                        badge_min,
                        badge_max,
                        IM_COL32(static_cast<int>(colors.border_subtle.r * 255),
                                 static_cast<int>(colors.border_subtle.g * 255),
                                 static_cast<int>(colors.border_subtle.b * 255),
                                 100),
                        ui::tokens::RADIUS_SM * s);

                    // Opaque fill above, so the badge ink only has to clear WCAG AA
                    // against bg_tertiary (with a little headroom for AA sampling).
                    const ui::Color badge_ink =
                        ui::ensure_contrast(colors.text_secondary, colors.bg_tertiary, 4.8f);
                    ImGui::GetWindowDrawList()->AddText(
                        ImVec2(badge_x, badge_y),
                        IM_COL32(static_cast<int>(badge_ink.r * 255),
                                 static_cast<int>(badge_ink.g * 255),
                                 static_cast<int>(badge_ink.b * 255),
                                 255),
                        live_shortcut.c_str());
                }

                // A long reason ends before the keys instead of running below them.
                label_text = ui::overlay_fit::ellipsize(
                    label_text,
                    right_edge - text_pos.x,
                    [](std::string_view t)
                    { return ImGui::CalcTextSize(t.data(), t.data() + t.size()).x; });
                ImGui::GetWindowDrawList()->AddText(
                    text_pos,
                    IM_COL32(static_cast<int>(colors.text_primary.r * 255),
                             static_cast<int>(colors.text_primary.g * 255),
                             static_cast<int>(colors.text_primary.b * 255),
                             usable ? 255 : 140),
                    label_text.c_str());

                // When searching, show the command's category inline as a subtle tag
                // rather than repeating fragmented section headers between rows.
                if (!show_group_headers && !result.command->category.empty())
                {
                    ImVec2 cat_sz = ImGui::CalcTextSize(result.command->category.c_str());
                    float  cat_x  = right_edge - cat_sz.x;
                    float  label_r =
                        text_pos.x + ImGui::CalcTextSize(label_text.c_str()).x + space_3;
                    if (cat_x > label_r)
                    {
                        const ui::Color cat_ink =
                            ui::ensure_contrast(colors.text_tertiary, colors.bg_elevated, 4.5f);
                        ImGui::GetWindowDrawList()->AddText(
                            ImVec2(cat_x, text_pos.y),
                            IM_COL32(static_cast<int>(cat_ink.r * 255),
                                     static_cast<int>(cat_ink.g * 255),
                                     static_cast<int>(cat_ink.b * 255),
                                     255),
                            result.command->category.c_str());
                    }
                }

                if (font_body_)
                    ImGui::PopFont();
                ImGui::PopID();
            }

            // ─── Keyboard scroll-into-view (using actual measured Y) ──────
            if (scroll_to_selected_ && have_selected_y)
            {
                scroll_to_selected_ = false;
                float item_y        = selected_item_y;
                float item_bottom   = item_y + row_h;

                if (item_y < scroll_target_)
                {
                    scroll_target_   = item_y;
                    scroll_velocity_ = 0.0f;
                }
                else if (item_bottom > scroll_target_ + visible_height_)
                {
                    scroll_target_   = item_bottom - visible_height_;
                    scroll_velocity_ = 0.0f;
                }
                scroll_target_ = std::max(0.0f, std::min(scroll_target_, max_scroll));
            }

            // Measure actual content height for next frame's palette sizing
            measured_content_ = ImGui::GetCursorPosY() - content_start_y;

            ImGui::EndChild();
            if (footer)
                draw_signal_footer();
            if (clicked >= 0)
            {
                selected_index_ = clicked;
                executed        = activate(static_cast<size_t>(clicked), ImGui::GetIO().KeyMods);
            }
        }
        else if (open_)
        {
            if (font_body_)
                ImGui::PushFont(font_body_);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + space_4);
            const auto centred = [&](const char* text, const ui::Color& color)
            {
                ImGui::SetCursorPosX((palette_w - ImGui::CalcTextSize(text).x) * 0.5f);
                ImGui::TextColored(ImVec4(color.r, color.g, color.b, 1.0f), "%s", text);
            };
            if (search_buf_[0] == '@')
            {
                centred(signals_.empty() ? "No signals" : "No matching signals",
                        colors.text_primary);
                centred(signals_.empty() ? "Open a CSV file or a log to find its signals here."
                                         : "Words can be of the signal's name and its file's.",
                        colors.text_secondary);
            }
            else
            {
                centred(
                    signals_.empty() ? "No matching commands" : "No matching commands or signals",
                    colors.text_primary);
                // What people look for here and no row does.
                centred("The look of a plot and its series is in the Inspector.",
                        colors.text_secondary);
            }
            if (font_body_)
                ImGui::PopFont();
        }
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);

    // ─── Draw custom scrollbar on foreground (above everything) ─────────────
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    if (scrollable && sb_thumb_h > 0.0f && scrollbar_opacity_ > 0.01f)
    {
        // Recompute thumb position with final scroll_offset_ (may have changed)
        float final_ratio     = (max_scroll > 0.0f) ? (scroll_offset_ / max_scroll) : 0.0f;
        float final_thumb_top = sb_track_top + final_ratio * (sb_track_h - sb_thumb_h);

        // Recalculate width with current hover_t
        float final_sb_w    = SB_WIDTH_THIN + (SB_WIDTH_WIDE - SB_WIDTH_THIN) * scrollbar_hover_t_;
        float final_sb_left = sb_right - final_sb_w;

        int alpha = static_cast<int>(scrollbar_opacity_ * opacity_ * 255);

        // Track (very subtle, only on hover)
        if (scrollbar_hover_t_ > 0.05f)
        {
            int track_alpha = static_cast<int>(scrollbar_hover_t_ * 0.15f * alpha);
            fg->AddRectFilled(ImVec2(final_sb_left, sb_track_top),
                              ImVec2(sb_right, sb_track_bot),
                              IM_COL32(128, 128, 128, track_alpha),
                              final_sb_w * 0.5f);
        }

        // Thumb — pill-shaped
        int thumb_alpha = static_cast<int>((0.35f + 0.35f * scrollbar_hover_t_) * alpha);
        if (scrollbar_dragging_)
            thumb_alpha = static_cast<int>(0.8f * alpha);

        fg->AddRectFilled(ImVec2(final_sb_left, final_thumb_top),
                          ImVec2(sb_right, final_thumb_top + sb_thumb_h),
                          IM_COL32(static_cast<int>(colors.text_secondary.r * 255),
                                   static_cast<int>(colors.text_secondary.g * 255),
                                   static_cast<int>(colors.text_secondary.b * 255),
                                   thumb_alpha),
                          final_sb_w * 0.5f);
    }

    return executed;
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
