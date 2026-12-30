#pragma once

#include <optional>
#include <string>

#include "platform/file_lock.hpp"
#include "ui/window/window_placement.hpp"

namespace spectra
{

struct WindowContext;
struct WindowUIContext;
class WindowManager;

namespace ui::settings
{
class SettingsStore;
}

// Opens the first window of the Spectra app as the last one was left, with its
// panels (AppConfig::remember_window, Settings > Startup Panels).
class WindowMemory
{
   public:
    // @p addon: the add-on that Spectra was started for, which has a window of its
    // own ("" for Spectra itself).
    explicit WindowMemory(ui::settings::SettingsStore& store, std::string addon = {});

    // How the window was left; null when nothing is remembered.
    const WindowPlacement* left_at() const;
    // Spectra programs that opened before this one and still run.
    int others() const { return others_; }

    // After the first window opened: @p placed is where the adapter put it.
    void opened(WindowManager& windows, WindowContext& first, const WindowPlacement& placed);
    // When the panels of the add-ons are there too, before the first frame.
    void restore_panels(WindowContext& first) const;
    // Before a window closes.
    void remember(WindowManager& windows, WindowContext& closing);

   private:
    ui::settings::SettingsStore&      store_;
    std::string                       addon_;
    std::optional<platform::FileLock> turn_;
    int                               others_ = 0;
    std::optional<WindowPlacement>    opened_at_;
};

// View > Reset Layout: the panels as in a new installation, or as the startup
// panels of the settings say.
void reset_window_layout(WindowUIContext& ui);

}   // namespace spectra
