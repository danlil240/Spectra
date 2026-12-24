#pragma once

#include <functional>
#include <memory>

struct GLFWwindow;

namespace spectra::platform
{

// A tab dragged out of a native Wayland window.  There an app cannot put a
// window at the mouse, and sees the mouse only over its own windows.  But while
// a button is held the window it was pressed in is told where the mouse is, also
// outside of it, and a part of that window (a subsurface) can be there too: the
// card on the cursor is one.
//
// Not a drag and drop of the desktop, which would be made for this: GLFW 3.4
// crashes when one crosses the title bar of its window.
class WaylandTabDrag
{
   public:
    // Null when the windows are not native Wayland ones.  Call with a window
    // open; destroy before glfwTerminate().
    static std::unique_ptr<WaylandTabDrag> connect();

    virtual ~WaylandTabDrag() = default;

    // A drag that began with the last press is on.  Its release then counts when
    // the window under the cursor is known, a moment later.
    virtual void set_dragging(bool dragging) = 0;

    // The left button was let go.  Called while GLFW polls events.
    std::function<void()> on_released;
    virtual bool          left_button_down() const = 0;

    // Where the cursor is in the window it is over.  While the button is held
    // that is the window of the press.
    virtual bool cursor_in(GLFWwindow* window, double& x, double& y) const = 0;
    // The same for the window of the last press, as last heard: also outside of it.
    virtual bool cursor_from_pressed(GLFWwindow* window, double& x, double& y) const = 0;

    // Show @p card (hidden, never shown by GLFW) at the cursor, held at
    // (hold_x, hold_y), until hide_card().  False when that is not possible.  The
    // mouse must go through it: it is always under the cursor.
    virtual bool show_card(GLFWwindow* card, int hold_x, int hold_y) = 0;
    virtual void hide_card()                                         = 0;
    // False when @p card has been in another window than that of the press.
    // GNOME 46 leaves it there, and shows nothing in this one: use a new card.
    virtual bool can_show(GLFWwindow* card) const = 0;
    virtual bool card_shown() const               = 0;

    // @p window is about to be destroyed.
    virtual void forget(GLFWwindow* window) = 0;
};

}   // namespace spectra::platform
