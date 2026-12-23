// Starting a tab drag: a press whose release came in the same frame is a click.

#include <gtest/gtest.h>

#if defined(SPECTRA_USE_IMGUI) && (defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3))

    #include "render/vulkan/window_context.hpp"
    #include "ui/figures/tab_drag_controller.hpp"
    #include "ui/window/window_manager.hpp"

TEST(TabDragStart, AClickThatIsOverAlreadyStartsNoDrag)
{
    // No window reports a held button, as after press and release in one frame.
    spectra::WindowManager     windows;
    spectra::TabDragController drag;
    drag.set_window_manager(&windows);
    drag.on_mouse_down(1, 7, 100.0f, 20.0f);
    EXPECT_FALSE(drag.is_active());
}

TEST(TabDragStart, APressStartsACandidate)
{
    spectra::TabDragController drag;
    drag.on_mouse_down(1, 7, 100.0f, 20.0f);
    EXPECT_TRUE(drag.is_active());
}

#else

TEST(TabDragStart, SkippedWithoutWindows)
{
    GTEST_SKIP() << "ImGui or windowing not enabled";
}

#endif
