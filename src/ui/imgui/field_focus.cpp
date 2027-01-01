#ifdef SPECTRA_USE_IMGUI

    #include "ui/imgui/field_focus.hpp"

    #include <imgui_internal.h>
    #include <utility>

namespace spectra::ui
{

namespace
{

// Frames in the same place before the field is taken: a panel slides in, a section opens, and a
// list measures itself in the meantime.
constexpr int STILL_FRAMES = 3;

struct Request
{
    FieldPlace    place;
    ImGuiContext* context  = nullptr;   // nullptr: none
    int           frame    = 0;         // when it was asked for
    ImVec2        at       = {};        // where the field was last frame
    float         width    = 0.0f;
    int           still    = 0;
    bool          scrolled = false;
};

struct State
{
    Request     request;
    FieldPlace  drawing;   // panel and section being drawn
    bool        settled = true;
    FieldPanel  focused = FieldPanel::None;
    FieldSeenFn seen    = nullptr;
    void*       seen_by = nullptr;
};

State& state()
{
    static State s;
    return s;
}

bool waiting(const Request& r)
{
    return r.context && r.context == ImGui::GetCurrentContext()
           && ImGui::GetFrameCount() - r.frame <= FIELD_FOCUS_FRAMES;
}

}   // namespace

void request_field_focus(FieldPlace place)
{
    State& s          = state();
    s.request         = {};
    s.request.place   = std::move(place);
    s.request.context = ImGui::GetCurrentContext();
    s.request.frame   = ImGui::GetFrameCount();
    s.focused         = FieldPanel::None;
}

bool field_focus_pending()
{
    return waiting(state().request);
}

bool take_field_focused(FieldPanel panel)
{
    State& s = state();
    if (s.focused != panel || panel == FieldPanel::None)
        return false;
    s.focused = FieldPanel::None;
    return true;
}

FieldPanelScope::FieldPanelScope(FieldPanel panel)
{
    State& s  = state();
    s.drawing = {panel, {}, {}};
    s.settled = true;
}

FieldPanelScope::~FieldPanelScope()
{
    state().drawing = {};
}

void begin_field_section(const char* title)
{
    state().drawing.section = title;
}

void set_field_section_settled(bool settled)
{
    state().settled = settled;
}

bool field_section_requested(const char* title)
{
    const State& s = state();
    return s.drawing.panel != FieldPanel::None && waiting(s.request)
           && s.request.place.panel == s.drawing.panel && s.request.place.section == title;
}

void offer_field_focus(const char* label)
{
    State& s = state();
    if (s.drawing.panel == FieldPanel::None)
        return;
    if (s.seen)
        s.seen(s.seen_by, {s.drawing.panel, s.drawing.section, label});
    if (!field_section_requested(s.drawing.section.c_str()) || s.request.place.label != label)
        return;

    Request&     r     = s.request;
    const ImVec2 at    = ImGui::GetCursorScreenPos();
    const float  width = ImGui::GetContentRegionAvail().x;
    const bool   still = s.settled && at.x == r.at.x && at.y == r.at.y && width == r.width;
    r.at               = at;
    r.width            = width;
    r.still            = still ? r.still + 1 : 0;
    if (r.still < STILL_FRAMES)
        return;

    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (!r.scrolled)
    {
        r.scrolled = true;
        r.still    = 0;
        ImGui::ScrollToRectEx(g.CurrentWindow,
                              ImRect(at, ImVec2(at.x + 1.0f, at.y + ImGui::GetFrameHeight())),
                              ImGuiScrollFlags_KeepVisibleCenterY);
        return;
    }
    // A greyed field is shown only: the keyboard would go to the next one.
    if ((g.CurrentItemFlags & ImGuiItemFlags_Disabled) == 0)
    {
        ImGui::SetKeyboardFocusHere();
        g.NavCursorVisible = true;
        s.focused          = s.drawing.panel;
    }
    r = {};
}

void watch_fields(FieldSeenFn seen, void* user)
{
    state().seen    = seen;
    state().seen_by = user;
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
