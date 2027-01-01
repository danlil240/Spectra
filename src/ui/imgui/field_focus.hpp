#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <cstdint>
    #include <string>

// field_focus.hpp — "go to this field": brings one field of a panel into view and gives it the
// keyboard.  Used by the command palette (ui/commands/palette_field.hpp).
//
// The panel may still be closed, sliding in, or showing another section when the field is asked
// for.  The request therefore waits until the field is drawn and stands still; the widgets of
// widgets.hpp offer themselves, other controls call offer_field_focus() just before they are
// drawn.  A field that never comes is given up after FIELD_FOCUS_FRAMES.
namespace spectra::ui
{

enum class FieldPanel : uint8_t
{
    None,
    Inspector,
    Settings,
};

struct FieldPlace
{
    FieldPanel  panel = FieldPanel::None;
    std::string section;   // the heading above the field, "" before the first one
    std::string label;     // as given to the widget, or to offer_field_focus()
};

constexpr int FIELD_FOCUS_FRAMES = 120;

// For the current ImGui context (one per window); replaces an older request.
void request_field_focus(FieldPlace place);
// A request waits for its field: the window has to keep drawing.
bool field_focus_pending();
// True once after a field of @p panel was given the keyboard.
bool take_field_focused(FieldPanel panel);

// The widgets drawn while it lives belong to @p panel.
class FieldPanelScope
{
   public:
    explicit FieldPanelScope(FieldPanel panel);
    ~FieldPanelScope();
    FieldPanelScope(const FieldPanelScope&)            = delete;
    FieldPanelScope& operator=(const FieldPanelScope&) = delete;
};

// The fields that follow stand under the heading @p title ("" = under none).
void begin_field_section(const char* title);
// Whether the section being drawn is at rest, not opening or closing.
void set_field_section_settled(bool settled);
// The requested field is under the heading @p title: open it.
bool field_section_requested(const char* title);

// Call just before the control of a field is drawn.
void offer_field_focus(const char* label);

// Every field offered from now on is reported to @p seen (nullptr: stop).  For tests.
using FieldSeenFn = void (*)(void* user, const FieldPlace& place);
void watch_fields(FieldSeenFn seen, void* user);

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
