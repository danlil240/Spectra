// commands_theme.cpp — Theme and data palette command descriptors.
//
// One "theme.<id>" command per registered theme and one "palette.<id>"
// command per registered data palette, so the command palette lists them all,
// plus "theme.toggle", which switches between the last-used dark and light
// themes.  Theme commands change only the active choice (undoable); the
// startup default stays a Settings decision.  "view.cvd.<type>" commands set
// the colour vision deficiency preview (a view-only setting, not undoable).

#include <cmath>
#include <iterator>
#include "command_context.hpp"
#include "command_descriptor.hpp"

#include "ui/app/window_ui_context.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/settings/settings_store.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme.hpp"
#endif

#include <string>

namespace spectra
{

#ifdef SPECTRA_USE_IMGUI
namespace
{

uint16_t theme_icon(const ui::ThemeManager& tm, const std::string& id)
{
    switch (tm.theme_kind(id))
    {
        case ui::ThemeKind::Light:
            return static_cast<uint16_t>(ui::Icon::Sun);
        case ui::ThemeKind::HighContrast:
            return static_cast<uint16_t>(ui::Icon::Contrast);
        case ui::ThemeKind::Dark:
            break;
    }
    return static_cast<uint16_t>(ui::Icon::Moon);
}

// Switch to @p theme and push an undo entry restoring the previous theme.
void switch_theme(ui::ThemeManager&  tm,
                  UndoManager&       undo_mgr,
                  const std::string& theme,
                  const std::string& description)
{
    const std::string old_theme = tm.current_theme_name();
    tm.set_theme(theme);
    if (tm.current_theme_name() == old_theme)
        return;
    tm.apply_to_imgui();
    // The theme is the app's, in no figure's document: the step keeps its
    // callbacks (UI_STATE_OWNER), and the ThemeManager outlives every window.
    ui::ThemeManager* tm_ptr = &tm;
    undo_mgr.push(UndoAction{description,
                             [old_theme, tm_ptr]()
                             {
                                 tm_ptr->set_theme(old_theme);
                                 tm_ptr->apply_to_imgui();
                             },
                             [theme, tm_ptr]()
                             {
                                 tm_ptr->set_theme(theme);
                                 tm_ptr->apply_to_imgui();
                             },
                             &UI_STATE_OWNER});
}

}   // namespace
#endif

std::vector<CommandDescriptor> make_theme_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto& ui_ctx = ctx.ui_ctx;
    auto* tm_ptr = ui_ctx.theme_mgr;
    if (!tm_ptr)
        return cmds;
    auto& tm = *tm_ptr;
    tm.ensure_initialized();
    UndoManager* undo_ptr = &ui_ctx.undo_mgr;
    // WindowUIContext::settings_store may be attached after the commands are
    // built, so look it up when a command runs.
    WindowUIContext* ui_ptr = &ui_ctx;

    for (const std::string& id : tm.available_themes())
    {
        const std::string name = tm.display_name(id);
        cmds.push_back({"theme." + id,
                        "Switch to " + name + " Theme",
                        "",
                        "Theme",
                        theme_icon(tm, id),
                        [tm_ptr, undo_ptr, id, name]()
                        { switch_theme(*tm_ptr, *undo_ptr, id, "Switch to " + name + " theme"); }});
    }

    cmds.push_back({"theme.toggle",
                    "Toggle Dark/Light Theme",
                    "",
                    "Theme",
                    static_cast<uint16_t>(ui::Icon::Contrast),
                    [tm_ptr, undo_ptr, ui_ptr]()
                    {
                        const std::string target = tm_ptr->toggle_theme_target();
                        switch_theme(*tm_ptr, *undo_ptr, target, "Toggle theme");
                        // Remember the dark/light pair across restarts.
                        if (ui_ptr->settings_store)
                            ui::settings::remember_toggle_themes(*tm_ptr, *ui_ptr->settings_store);
                    }});

    for (const std::string& id : tm.available_data_palettes())
    {
        const std::string name = tm.data_palette_label(id);
        cmds.push_back({"palette." + id,
                        "Use " + name + " Data Palette",
                        "",
                        "Theme",
                        static_cast<uint16_t>(ui::Icon::Palette),
                        [tm_ptr, undo_ptr, id, name]()
                        {
                            const std::string old_palette = tm_ptr->current_data_palette_name();
                            tm_ptr->set_data_palette(id);
                            if (tm_ptr->current_data_palette_name() == old_palette)
                                return;
                            undo_ptr->push(UndoAction{
                                "Use " + name + " data palette",
                                [old_palette, tm_ptr]() { tm_ptr->set_data_palette(old_palette); },
                                [id, tm_ptr]() { tm_ptr->set_data_palette(id); },
                                &UI_STATE_OWNER});
                        }});
    }

    // UI scale steps (the Settings -> Appearance list); saved like a choice there.
    {
        auto step_scale = [tm_ptr, ui_ptr](int direction)
        {
            static constexpr int k_scales[] = {75, 90, 100, 110, 125, 150, 175, 200};
            const int            cur = static_cast<int>(std::lround(tm_ptr->ui_scale() * 100.0f));
            int                  pct = 100;
            if (direction > 0)
            {
                pct = k_scales[std::size(k_scales) - 1];
                for (int v : k_scales)
                    if (v > cur)
                    {
                        pct = v;
                        break;
                    }
            }
            else if (direction < 0)
            {
                pct = k_scales[0];
                for (int v : k_scales)
                    if (v < cur)
                        pct = v;
            }
            tm_ptr->set_ui_scale(static_cast<float>(pct) / 100.0f);
            if (ui_ptr->settings_store)
            {
                ui_ptr->settings_store->data_mut().ui_scale = tm_ptr->ui_scale();
                ui_ptr->settings_store->notify_change();
            }
            ui_ptr->toasts.info_replacing("ui_scale", "UI scale " + std::to_string(pct) + "%");
        };
        cmds.push_back({"view.ui_scale_increase",
                        "Increase UI Scale",
                        "Ctrl+=",
                        "View",
                        static_cast<uint16_t>(ui::Icon::ZoomIn),
                        [step_scale]() { step_scale(+1); }});
        cmds.push_back({"view.ui_scale_decrease",
                        "Decrease UI Scale",
                        "Ctrl+-",
                        "View",
                        static_cast<uint16_t>(ui::Icon::ZoomIn),
                        [step_scale]() { step_scale(-1); }});
        cmds.push_back({"view.ui_scale_reset",
                        "Reset UI Scale (100%)",
                        "Ctrl+0",
                        "View",
                        static_cast<uint16_t>(ui::Icon::ZoomIn),
                        [step_scale]() { step_scale(0); }});
    }

    // Colour vision deficiency preview (view only; never exported).
    for (ui::CVDType type : {ui::CVDType::None,
                             ui::CVDType::Protanopia,
                             ui::CVDType::Deuteranopia,
                             ui::CVDType::Tritanopia,
                             ui::CVDType::Achromatopsia})
    {
        const std::string label = type == ui::CVDType::None
                                      ? std::string("Color Vision Preview: Off")
                                      : std::string("Preview as ") + ui::cvd_type_label(type);
        cmds.push_back({std::string("view.cvd.") + ui::cvd_type_id(type),
                        label,
                        "",
                        "View",
                        static_cast<uint16_t>(ui::Icon::Eye),
                        [tm_ptr, type]() { tm_ptr->set_cvd_preview(type); }});
    }
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
