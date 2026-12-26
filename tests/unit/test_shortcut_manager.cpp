#include <gtest/gtest.h>
#include <string>

#include "ui/commands/command_registry.hpp"
#include "ui/commands/shortcut_manager.hpp"
#include "ui/window/alt_tap.hpp"
#ifdef SPECTRA_USE_IMGUI
    #include "ui/commands/command_palette.hpp"
#endif

using namespace spectra;

// ─── Shortcut string conversion ──────────────────────────────────────────────

TEST(Shortcut, ToStringSimpleKey)
{
    Shortcut s;
    s.key  = 65;   // 'A'
    s.mods = KeyMod::None;
    EXPECT_EQ(s.to_string(), "A");
}

TEST(Shortcut, ToStringWithCtrl)
{
    Shortcut s;
    s.key  = 75;   // 'K'
    s.mods = KeyMod::Control;
    EXPECT_EQ(s.to_string(), "Ctrl+K");
}

TEST(Shortcut, ToStringWithCtrlShift)
{
    Shortcut s;
    s.key  = 90;   // 'Z'
    s.mods = KeyMod::Control | KeyMod::Shift;
    EXPECT_EQ(s.to_string(), "Ctrl+Shift+Z");
}

TEST(Shortcut, ToStringSpecialKey)
{
    Shortcut s;
    s.key  = 256;   // Escape
    s.mods = KeyMod::None;
    EXPECT_EQ(s.to_string(), "Escape");
}

TEST(Shortcut, FromStringSimple)
{
    Shortcut s = Shortcut::from_string("A");
    EXPECT_EQ(s.key, 65);
    EXPECT_EQ(s.mods, KeyMod::None);
}

TEST(Shortcut, FromStringCtrlK)
{
    Shortcut s = Shortcut::from_string("Ctrl+K");
    EXPECT_EQ(s.key, 75);
    EXPECT_TRUE(has_mod(s.mods, KeyMod::Control));
}

TEST(Shortcut, FromStringCtrlShiftZ)
{
    Shortcut s = Shortcut::from_string("Ctrl+Shift+Z");
    EXPECT_EQ(s.key, 90);
    EXPECT_TRUE(has_mod(s.mods, KeyMod::Control));
    EXPECT_TRUE(has_mod(s.mods, KeyMod::Shift));
}

TEST(Shortcut, FromStringEscape)
{
    Shortcut s = Shortcut::from_string("Escape");
    EXPECT_EQ(s.key, 256);
}

TEST(Shortcut, FromStringF1)
{
    Shortcut s = Shortcut::from_string("F1");
    EXPECT_EQ(s.key, 290);
}

TEST(Shortcut, RoundTrip)
{
    Shortcut original;
    original.key  = 83;   // 'S'
    original.mods = KeyMod::Control | KeyMod::Shift;

    std::string str    = original.to_string();
    Shortcut    parsed = Shortcut::from_string(str);

    EXPECT_EQ(parsed.key, original.key);
    EXPECT_EQ(parsed.mods, original.mods);
}

TEST(Shortcut, ValidCheck)
{
    Shortcut empty;
    EXPECT_FALSE(empty.valid());

    Shortcut valid;
    valid.key = 65;
    EXPECT_TRUE(valid.valid());
}

TEST(Shortcut, Equality)
{
    Shortcut a{65, KeyMod::Control};
    Shortcut b{65, KeyMod::Control};
    Shortcut c{66, KeyMod::Control};

    EXPECT_EQ(a, b);
    EXPECT_NE(a, c);
}

// ─── ShortcutManager binding ─────────────────────────────────────────────────

TEST(ShortcutManager, InitiallyEmpty)
{
    ShortcutManager mgr;
    EXPECT_EQ(mgr.count(), 0u);
}

TEST(ShortcutManager, BindIncrementsCount)
{
    ShortcutManager mgr;
    mgr.bind({65, KeyMod::None}, "test.cmd");
    EXPECT_EQ(mgr.count(), 1u);
}

TEST(ShortcutManager, BindInvalidShortcutIgnored)
{
    ShortcutManager mgr;
    mgr.bind({0, KeyMod::None}, "test.cmd");
    EXPECT_EQ(mgr.count(), 0u);
}

TEST(ShortcutManager, CommandForShortcut)
{
    ShortcutManager mgr;
    mgr.bind({65, KeyMod::Control}, "test.cmd");
    EXPECT_EQ(mgr.command_for_shortcut({65, KeyMod::Control}), "test.cmd");
}

TEST(ShortcutManager, CommandForUnboundShortcut)
{
    ShortcutManager mgr;
    EXPECT_EQ(mgr.command_for_shortcut({65, KeyMod::None}), "");
}

TEST(ShortcutManager, ShortcutForCommand)
{
    ShortcutManager mgr;
    mgr.bind({75, KeyMod::Control}, "app.palette");

    Shortcut sc = mgr.shortcut_for_command("app.palette");
    EXPECT_EQ(sc.key, 75);
    EXPECT_TRUE(has_mod(sc.mods, KeyMod::Control));
}

TEST(ShortcutManager, ShortcutForUnboundCommand)
{
    ShortcutManager mgr;
    Shortcut        sc = mgr.shortcut_for_command("nonexistent");
    EXPECT_FALSE(sc.valid());
}

TEST(ShortcutManager, UnbindRemoves)
{
    ShortcutManager mgr;
    Shortcut        sc{65, KeyMod::None};
    mgr.bind(sc, "test.cmd");
    EXPECT_EQ(mgr.count(), 1u);

    mgr.unbind(sc);
    EXPECT_EQ(mgr.count(), 0u);
    EXPECT_EQ(mgr.command_for_shortcut(sc), "");
}

TEST(ShortcutManager, UnbindCommand)
{
    ShortcutManager mgr;
    mgr.bind({65, KeyMod::None}, "test.cmd");
    mgr.bind({66, KeyMod::None}, "test.cmd");
    mgr.bind({67, KeyMod::None}, "other.cmd");
    EXPECT_EQ(mgr.count(), 3u);

    mgr.unbind_command("test.cmd");
    EXPECT_EQ(mgr.count(), 1u);
}

TEST(ShortcutManager, BindOverwritesExisting)
{
    ShortcutManager mgr;
    Shortcut        sc{65, KeyMod::Control};
    mgr.bind(sc, "cmd.a");
    mgr.bind(sc, "cmd.b");

    EXPECT_EQ(mgr.count(), 1u);
    EXPECT_EQ(mgr.command_for_shortcut(sc), "cmd.b");
}

TEST(ShortcutManager, AllBindings)
{
    ShortcutManager mgr;
    mgr.bind({65, KeyMod::None}, "cmd.a");
    mgr.bind({66, KeyMod::None}, "cmd.b");

    auto bindings = mgr.all_bindings();
    EXPECT_EQ(bindings.size(), 2u);
}

TEST(ShortcutManager, Clear)
{
    ShortcutManager mgr;
    mgr.bind({65, KeyMod::None}, "cmd.a");
    mgr.bind({66, KeyMod::None}, "cmd.b");
    mgr.clear();
    EXPECT_EQ(mgr.count(), 0u);
}

// ─── Key dispatch ────────────────────────────────────────────────────────────

TEST(ShortcutManager, OnKeyExecutesCommand)
{
    CommandRegistry reg;
    int             value = 0;
    reg.register_command("test.cmd", "Test", [&value]() { value = 42; });

    ShortcutManager mgr;
    mgr.set_command_registry(&reg);
    mgr.bind({65, KeyMod::None}, "test.cmd");

    // action=1 is GLFW_PRESS
    bool handled = mgr.on_key(65, 1, 0);
    EXPECT_TRUE(handled);
    EXPECT_EQ(value, 42);
}

TEST(ShortcutManager, OnKeyIgnoresRelease)
{
    CommandRegistry reg;
    int             value = 0;
    reg.register_command("test.cmd", "Test", [&value]() { value = 42; });

    ShortcutManager mgr;
    mgr.set_command_registry(&reg);
    mgr.bind({65, KeyMod::None}, "test.cmd");

    // action=0 is GLFW_RELEASE
    bool handled = mgr.on_key(65, 0, 0);
    EXPECT_FALSE(handled);
    EXPECT_EQ(value, 0);
}

TEST(ShortcutManager, OnKeyWithModifiers)
{
    CommandRegistry reg;
    int             value = 0;
    reg.register_command("test.cmd", "Test", [&value]() { value = 42; });

    ShortcutManager mgr;
    mgr.set_command_registry(&reg);
    mgr.bind({75, KeyMod::Control}, "test.cmd");   // Ctrl+K

    // mods=0x02 is GLFW_MOD_CONTROL
    bool handled = mgr.on_key(75, 1, 0x02);
    EXPECT_TRUE(handled);
    EXPECT_EQ(value, 42);
}

TEST(ShortcutManager, OnKeyUnboundReturnsFalse)
{
    CommandRegistry reg;
    ShortcutManager mgr;
    mgr.set_command_registry(&reg);

    EXPECT_FALSE(mgr.on_key(65, 1, 0));
}

TEST(ShortcutManager, OnKeyWithoutRegistryReturnsFalse)
{
    ShortcutManager mgr;
    mgr.bind({65, KeyMod::None}, "test.cmd");
    EXPECT_FALSE(mgr.on_key(65, 1, 0));
}

// ─── Register defaults ──────────────────────────────────────────────────────

TEST(ShortcutManager, RegisterDefaultsPopulatesBindings)
{
    ShortcutManager mgr;
    mgr.register_defaults();
    EXPECT_GT(mgr.count(), 20u);   // Should have 20+ default bindings

    // Check a few specific defaults
    EXPECT_EQ(mgr.command_for_shortcut({75, KeyMod::Control}), "app.command_palette");
    EXPECT_EQ(mgr.command_for_shortcut({90, KeyMod::Control}), "edit.undo");       // Ctrl+Z
    EXPECT_EQ(mgr.command_for_shortcut({89, KeyMod::Control}), "edit.redo");       // Ctrl+Y
    EXPECT_EQ(mgr.command_for_shortcut({82, KeyMod::None}), "view.reset");         // R
    EXPECT_EQ(mgr.command_for_shortcut({71, KeyMod::None}), "view.toggle_grid");   // G
}

// QA S3-05: Shift+Left / Shift+Right reach the data-tip step (10 samples)
// on the canvas; they were unbound, so nothing happened.
TEST(ShortcutManager, ShiftArrowsStepDataTipsCoarse)
{
    ShortcutManager mgr;
    mgr.register_defaults();
    EXPECT_EQ(mgr.command_for_shortcut({263, KeyMod::Shift}), "view.pan_left");    // Shift+Left
    EXPECT_EQ(mgr.command_for_shortcut({262, KeyMod::Shift}), "view.pan_right");   // Shift+Right
    EXPECT_EQ(mgr.command_for_shortcut({262, KeyMod::Control}), "view.tip_next_extremum");
}

// QA 2026-12: no macOS mapping -- menus said Ctrl and Cmd+S did nothing.
TEST(ShortcutPlatform, MacUsesCommandForControlBindings)
{
    const Shortcut save{83 /* S */, KeyMod::Control | KeyMod::Shift};
    EXPECT_EQ(save.to_string(), "Ctrl+Shift+S");   // stored form is portable
    EXPECT_EQ(save.display_string(false), "Ctrl+Shift+S");
    EXPECT_EQ(save.display_string(true), "Shift+Cmd+S");
    const Shortcut pdf{69 /* E */, KeyMod::Control | KeyMod::Alt};
    EXPECT_EQ(pdf.display_string(true), "Option+Cmd+E");

    // GLFW: Shift 1, Control 2, Alt 4, Super 8.
    EXPECT_EQ(Shortcut::platform_mods(8, true), KeyMod::Control);
    EXPECT_EQ(Shortcut::platform_mods(8 | 1, true), KeyMod::Control | KeyMod::Shift);
    EXPECT_EQ(Shortcut::platform_mods(2, true), KeyMod::Control);
    EXPECT_EQ(Shortcut::platform_mods(8, false), KeyMod::Super);
    EXPECT_EQ(Shortcut::platform_mods(0x10 | 2, false), KeyMod::Control);   // caps lock ignored
}

TEST(Shortcut, FromStringPlusAndNumPad)
{
    Shortcut plus = Shortcut::from_string("+");
    EXPECT_EQ(plus.key, 61);
    Shortcut ctrl_plus = Shortcut::from_string("Ctrl++");
    EXPECT_EQ(ctrl_plus.key, 61);
    EXPECT_TRUE(has_mod(ctrl_plus.mods, KeyMod::Control));

    Shortcut kp_add = Shortcut::from_string("KP+");
    EXPECT_EQ(kp_add.key, 334);
    EXPECT_EQ(kp_add.to_string(), "KP+");

    Shortcut kp_sub = Shortcut::from_string("Ctrl+KP-");
    EXPECT_EQ(kp_sub.key, 333);
    EXPECT_TRUE(has_mod(kp_sub.mods, KeyMod::Control));
    EXPECT_EQ(kp_sub.to_string(), "Ctrl+KP-");
}

TEST(ShortcutManager, UndoRepeatsAndRedoHasBothUsualKeys)
{
    CommandRegistry reg;
    ShortcutManager mgr;
    mgr.set_command_registry(&reg);
    mgr.register_defaults();
    int undone = 0;
    int redone = 0;
    reg.register_command("edit.undo", "Undo", [&]() { ++undone; });
    reg.register_command("edit.redo", "Redo", [&]() { ++redone; });
    mgr.on_key('Z', 1, 0x02);   // press, then held
    mgr.on_key('Z', 2, 0x02);
    EXPECT_EQ(undone, 2);
    mgr.on_key('Z', 1, 0x02 | 0x01);
    mgr.on_key('Y', 1, 0x02);
    EXPECT_EQ(redone, 2);
    EXPECT_EQ(mgr.command_for_shortcut({',', KeyMod::Control}), "panel.open_settings");
}

TEST(ShortcutManager, RepeatTriggersNavigationButNotToggles)
{
    CommandRegistry reg;
    int             pan_calls  = 0;
    int             grid_calls = 0;
    reg.register_command("view.pan_left", "Pan Left", [&]() { ++pan_calls; });
    reg.register_command("view.toggle_grid", "Toggle Grid", [&]() { ++grid_calls; });

    ShortcutManager mgr;
    mgr.set_command_registry(&reg);
    mgr.register_defaults();

    // Key repeat (action = 2) repeats pan, but does not toggle grid.
    EXPECT_TRUE(mgr.on_key(263, 2, 0));   // Left
    EXPECT_FALSE(mgr.on_key(71, 2, 0));   // G
    EXPECT_EQ(pan_calls, 1);
    EXPECT_EQ(grid_calls, 0);
}

// A bare letter must not close a figure: Q closed the active figure with no
// prompt and no undo, and Settings > Shortcuts listed only Ctrl+W (QA S4-35,
// S6-18).  Ctrl+W stays.
TEST(ShortcutManager, NoBareKeyClosesAFigure)
{
    ShortcutManager mgr;
    mgr.register_defaults();
    EXPECT_EQ(mgr.command_for_shortcut({81, KeyMod::None}), "");                  // Q
    EXPECT_EQ(mgr.command_for_shortcut({87, KeyMod::Control}), "figure.close");   // Ctrl+W
    for (const auto& b : mgr.all_bindings())
    {
        if (b.command_id == "figure.close")
        {
            EXPECT_NE(b.shortcut.mods, KeyMod::None) << b.shortcut.to_string();
        }
    }
}

#ifdef SPECTRA_USE_IMGUI
// QA S6-26: the palette showed one key per command, so Ctrl+N (New Figure,
// next to Ctrl+T) and other extra default keys were hidden.  It now lists
// every key, the menu shortcut first.
TEST(ShortcutManager, PaletteShowsEveryKeyOfACommand)
{
    CommandRegistry reg;
    reg.register_command("figure.new", "New Figure", []() {}, "Ctrl+T", "Figure");
    reg.register_command("view.zoom_out", "Zoom Out", []() {}, "", "View");
    ShortcutManager mgr;
    mgr.set_command_registry(&reg);
    mgr.register_defaults();
    mgr.bind(Shortcut::from_string("Ctrl+T"), "figure.new");   // as register_descriptors does

    CommandPalette palette;
    palette.set_command_registry(&reg);
    palette.set_shortcut_manager(&mgr);
    EXPECT_EQ(palette.shortcut_text("figure.new"),
              Shortcut::from_string("Ctrl+T").display_string() + ", "
                  + Shortcut::from_string("Ctrl+N").display_string());
    const std::string zoom_out = palette.shortcut_text("view.zoom_out");
    EXPECT_NE(zoom_out.find(Shortcut::from_string("-").display_string()), std::string::npos)
        << zoom_out;
    EXPECT_NE(zoom_out.find(", "), std::string::npos) << zoom_out;   // and the keypad minus
}
#endif

// QA S4-18: the Settings shortcut list shows every key of a command, the
// menu shortcut first ("Ctrl+Shift+\, Ctrl+Shift+/").
TEST(ShortcutManager, ShortcutListTextShowsEveryBinding)
{
    CommandRegistry reg;
    reg.register_command("view.split_down", "Split Down", []() {}, "Ctrl+Shift+\\", "View");
    reg.register_command("view.home", "Original View", []() {}, "", "View");
    ShortcutManager mgr;
    mgr.set_command_registry(&reg);
    mgr.bind(Shortcut::from_string("Ctrl+Shift+\\"), "view.split_down");
    mgr.bind(Shortcut::from_string("Ctrl+Shift+/"), "view.split_down");
    mgr.bind(Shortcut::from_string("H"), "view.split_down");

    const std::string text = shortcut_list_text(&mgr, &reg, "view.split_down");
    const std::string menu = Shortcut::from_string("Ctrl+Shift+\\").display_string();
    EXPECT_EQ(text, menu + ", H, " + Shortcut::from_string("Ctrl+Shift+/").display_string());
    EXPECT_EQ(menu_shortcut_text(&mgr, &reg, "view.split_down"), menu);
    EXPECT_EQ(shortcut_list_text(&mgr, &reg, "view.home"), "");
}

// GLFW reports the position of a key on a US keyboard: on AZERTY the key
// labelled Z arrives as W, and Ctrl+Z closed the figure.
TEST(ShortcutManager, ShortcutsFollowThePrintedLetter)
{
    // US: nothing changes.
    EXPECT_EQ(layout_shortcut_key('Z', "z", "a"), 'Z');
    EXPECT_EQ(layout_shortcut_key(',', ",", "a"), ',');
    // AZERTY ("a" prints q) and QWERTZ.
    EXPECT_EQ(layout_shortcut_key('W', "z", "q"), 'Z');
    EXPECT_EQ(layout_shortcut_key('Z', "w", "q"), 'W');
    EXPECT_EQ(layout_shortcut_key(';', "m", "q"), 'M');
    EXPECT_EQ(layout_shortcut_key('M', ",", "q"), ',');
    EXPECT_EQ(layout_shortcut_key('Y', "z", "a"), 'Z');
    // Digits stay on their keys, whatever they print without Shift.
    EXPECT_EQ(layout_shortcut_key('1', "&", "q"), '1');
    EXPECT_EQ(layout_shortcut_key('6', "-", "q"), '6');
    // Characters without a US key, and no name at all.
    EXPECT_EQ(layout_shortcut_key(';', "\xc3\xb6", "a"), ';');
    EXPECT_EQ(layout_shortcut_key('Z', nullptr, nullptr), 'Z');
    // Hebrew: the Q key prints '/', but Ctrl+Q stays there.
    EXPECT_EQ(layout_shortcut_key('Q', "/", "\xd7\xa9"), 'Q');
    EXPECT_EQ(layout_shortcut_key('Z', "\xd7\x96", "\xd7\xa9"), 'Z');
    // Keys that print nothing and the keypad.
    EXPECT_EQ(layout_shortcut_key(256, nullptr, "a"), 256);
    EXPECT_EQ(layout_shortcut_key(332, "*", "a"), 332);
    EXPECT_EQ(layout_shortcut_key(333, "-", "a"), 333);
}

// Ctrl+B opened the sidebar with the caret in its search field, and then neither
// Ctrl+B nor any other shortcut worked.
TEST(ShortcutInTextField, WhatTheFieldDoesNotUse)
{
    constexpr int ctrl  = 0x02;
    constexpr int shift = 0x01;
    constexpr int alt   = 0x04;
    constexpr int super = 0x08;
    EXPECT_TRUE(is_shortcut_in_text_field('B', ctrl, false));
    EXPECT_TRUE(is_shortcut_in_text_field('T', ctrl | shift, false));
    EXPECT_TRUE(is_shortcut_in_text_field(258, ctrl, false));   // Ctrl+Tab
    EXPECT_TRUE(is_shortcut_in_text_field(256, 0, false));      // Escape
    for (int key : {int{'A'}, int{'C'}, int{'V'}, int{'X'}, int{'Y'}, int{'Z'}})
        EXPECT_FALSE(is_shortcut_in_text_field(key, ctrl, false)) << key;
    for (int key : {257, 259, 260, 261, 262, 263, 264, 265, 268, 269})
        EXPECT_FALSE(is_shortcut_in_text_field(key, ctrl, false)) << key;
    // Typing, also with AltGr, which Windows reports as Ctrl+Alt.
    EXPECT_FALSE(is_shortcut_in_text_field('B', 0, false));
    EXPECT_FALSE(is_shortcut_in_text_field('B', shift, false));
    EXPECT_FALSE(is_shortcut_in_text_field('E', ctrl | alt, false));
    EXPECT_TRUE(is_shortcut_in_text_field(295, 0, false));       // F6
    EXPECT_TRUE(is_shortcut_in_text_field(295, shift, false));   // Shift+F6
    EXPECT_FALSE(is_shortcut_in_text_field('B', super, false));
    EXPECT_TRUE(is_shortcut_in_text_field('B', super, true));
}

// While a panel has the keyboard (F6) the letters, Tab and Delete are its own.
TEST(ShortcutInPanel, WhatThePanelDoesNotUse)
{
    constexpr int ctrl  = 0x02;
    constexpr int super = 0x08;
    EXPECT_TRUE(is_shortcut_in_panel(256, 0, false));   // Escape
    EXPECT_TRUE(is_shortcut_in_panel(290, 0, false));   // F1
    EXPECT_TRUE(is_shortcut_in_panel(301, 0, false));   // F12
    EXPECT_TRUE(is_shortcut_in_panel('S', ctrl, false));
    EXPECT_TRUE(is_shortcut_in_panel('S', super, true));
    for (int key : {int{'G'}, int{' '}, 257, 258, 261, 262, 265})
        EXPECT_FALSE(is_shortcut_in_panel(key, 0, false)) << key;
}

TEST(ShortcutManager, MenuBarAndPanelsHaveTheUsualKeys)
{
    ShortcutManager mgr;
    mgr.register_defaults();
    EXPECT_EQ(mgr.command_for_shortcut({299, KeyMod::None}), "app.menu_bar");
    EXPECT_EQ(mgr.command_for_shortcut({295, KeyMod::None}), "app.next_panel");
    EXPECT_EQ(mgr.command_for_shortcut({295, KeyMod::Shift}), "app.previous_panel");
}

TEST(AltTap, OnlyAShortPressOfLeftAltAlone)
{
    constexpr int ALT = 342, RIGHT_ALT = 346, SHIFT = 340, TAB = 258;
    constexpr int UP = 0, DOWN = 1, REPEAT = 2;
    constexpr int MOD_SHIFT = 1, MOD_CTRL = 2, MOD_ALT = 4, CAPS_LOCK = 16;

    AltTap tap;
    EXPECT_FALSE(tap.on_key(ALT, DOWN, 0, 1.0));
    EXPECT_TRUE(tap.on_key(ALT, UP, MOD_ALT, 1.1));
    EXPECT_FALSE(tap.on_key(ALT, UP, 0, 1.2)) << "a release alone";
    tap.on_key(ALT, DOWN, MOD_ALT | CAPS_LOCK, 2.0);
    tap.on_key(ALT, REPEAT, MOD_ALT, 2.1);
    EXPECT_TRUE(tap.on_key(ALT, UP, 0, 2.2));

    tap.on_key(ALT, DOWN, 0, 3.0);
    EXPECT_FALSE(tap.on_key(ALT, UP, 0, 4.0)) << "held, as for Measure";

    tap.on_key(ALT, DOWN, 0, 5.0);
    tap.on_key(TAB, DOWN, MOD_ALT, 5.1);
    tap.on_key(TAB, UP, MOD_ALT, 5.15);
    EXPECT_FALSE(tap.on_key(ALT, UP, 0, 5.2)) << "Alt+Tab";

    // The language switch, in either order.
    tap.on_key(ALT, DOWN, 0, 6.0);
    tap.on_key(SHIFT, DOWN, MOD_ALT, 6.05);
    EXPECT_FALSE(tap.on_key(ALT, UP, MOD_SHIFT, 6.1));
    tap.on_key(SHIFT, DOWN, 0, 7.0);
    tap.on_key(ALT, DOWN, MOD_SHIFT, 7.05);
    EXPECT_FALSE(tap.on_key(ALT, UP, MOD_SHIFT, 7.1));
    tap.on_key(ALT, DOWN, MOD_CTRL, 8.0);
    EXPECT_FALSE(tap.on_key(ALT, UP, MOD_CTRL, 8.1));

    tap.on_key(ALT, DOWN, 0, 9.0);
    tap.cancel();   // a click, the wheel, the focus
    EXPECT_FALSE(tap.on_key(ALT, UP, 0, 9.1));

    tap.on_key(RIGHT_ALT, DOWN, 0, 10.0);
    EXPECT_FALSE(tap.on_key(RIGHT_ALT, UP, 0, 10.1)) << "AltGr types";
}
