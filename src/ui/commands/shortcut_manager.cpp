#include "shortcut_manager.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iterator>
#include <spectra/logger.hpp>
#include <sstream>

#include "command_registry.hpp"

namespace spectra
{

// ─── Shortcut string conversion ──────────────────────────────────────────────

// GLFW key codes (subset needed for string conversion)
namespace glfw_keys
{
constexpr int KEY_SPACE         = 32;
constexpr int KEY_APOSTROPHE    = 39;
constexpr int KEY_COMMA         = 44;
constexpr int KEY_MINUS         = 45;
constexpr int KEY_PERIOD        = 46;
constexpr int KEY_SLASH         = 47;
constexpr int KEY_0             = 48;
constexpr int KEY_9             = 57;
constexpr int KEY_SEMICOLON     = 59;
constexpr int KEY_EQUAL         = 61;
constexpr int KEY_A             = 65;
constexpr int KEY_Z             = 90;
constexpr int KEY_LEFT_BRACKET  = 91;
constexpr int KEY_BACKSLASH     = 92;
constexpr int KEY_RIGHT_BRACKET = 93;
constexpr int KEY_GRAVE_ACCENT  = 96;
constexpr int KEY_ESCAPE        = 256;
constexpr int KEY_ENTER         = 257;
constexpr int KEY_TAB           = 258;
constexpr int KEY_BACKSPACE     = 259;
constexpr int KEY_INSERT        = 260;
constexpr int KEY_DELETE        = 261;
constexpr int KEY_RIGHT         = 262;
constexpr int KEY_LEFT          = 263;
constexpr int KEY_DOWN          = 264;
constexpr int KEY_UP            = 265;
constexpr int KEY_PAGE_UP       = 266;
constexpr int KEY_PAGE_DOWN     = 267;
constexpr int KEY_HOME          = 268;
constexpr int KEY_END           = 269;
constexpr int KEY_F1            = 290;
constexpr int KEY_F12           = 301;
constexpr int KEY_KP_0          = 320;
constexpr int KEY_KP_9          = 329;
constexpr int KEY_KP_DECIMAL    = 330;
constexpr int KEY_KP_DIVIDE     = 331;
constexpr int KEY_KP_MULTIPLY   = 332;
constexpr int KEY_KP_SUBTRACT   = 333;
constexpr int KEY_KP_ADD        = 334;
constexpr int KEY_KP_ENTER      = 335;
constexpr int KEY_KP_EQUAL      = 336;

// Named aliases for readability in register_defaults()
constexpr int KEY_B = 66;
constexpr int KEY_C = 67;
constexpr int KEY_D = 68;
constexpr int KEY_E = 69;
constexpr int KEY_F = 70;
constexpr int KEY_G = 71;
constexpr int KEY_I = 73;
constexpr int KEY_K = 75;
constexpr int KEY_L = 76;
constexpr int KEY_M = 77;
constexpr int KEY_N = 78;
constexpr int KEY_O = 79;
constexpr int KEY_P = 80;
constexpr int KEY_R = 82;
constexpr int KEY_S = 83;
constexpr int KEY_T = 84;
constexpr int KEY_V = 86;
constexpr int KEY_W = 87;
constexpr int KEY_X = 88;
constexpr int KEY_Y = 89;
}   // namespace glfw_keys

static std::string key_to_string(int key)
{
    using namespace glfw_keys;
    if (key >= KEY_A && key <= KEY_Z)
    {
        return std::string(1, static_cast<char>(key));
    }
    if (key >= KEY_0 && key <= KEY_9)
    {
        return std::string(1, static_cast<char>(key));
    }
    if (key >= KEY_F1 && key <= KEY_F12)
    {
        std::string result("F");
        result += std::to_string(key - KEY_F1 + 1);
        return result;
    }
    if (key >= KEY_KP_0 && key <= KEY_KP_9)
    {
        return "KP" + std::to_string(key - KEY_KP_0);
    }
    switch (key)
    {
        case KEY_SPACE:
            return "Space";
        case KEY_ESCAPE:
            return "Escape";
        case KEY_ENTER:
            return "Enter";
        case KEY_TAB:
            return "Tab";
        case KEY_BACKSPACE:
            return "Backspace";
        case KEY_INSERT:
            return "Insert";
        case KEY_DELETE:
            return "Delete";
        case KEY_RIGHT:
            return "Right";
        case KEY_LEFT:
            return "Left";
        case KEY_DOWN:
            return "Down";
        case KEY_UP:
            return "Up";
        case KEY_PAGE_UP:
            return "PageUp";
        case KEY_PAGE_DOWN:
            return "PageDown";
        case KEY_HOME:
            return "Home";
        case KEY_END:
            return "End";
        case KEY_MINUS:
            return "-";
        case KEY_EQUAL:
            return "=";
        case KEY_LEFT_BRACKET:
            return "[";
        case KEY_RIGHT_BRACKET:
            return "]";
        case KEY_SEMICOLON:
            return ";";
        case KEY_APOSTROPHE:
            return "'";
        case KEY_COMMA:
            return ",";
        case KEY_PERIOD:
            return ".";
        case KEY_SLASH:
            return "/";
        case KEY_BACKSLASH:
            return "\\";
        case KEY_GRAVE_ACCENT:
            return "`";
        case KEY_KP_DECIMAL:
            return "KP.";
        case KEY_KP_DIVIDE:
            return "KP/";
        case KEY_KP_MULTIPLY:
            return "KP*";
        case KEY_KP_SUBTRACT:
            return "KP-";
        case KEY_KP_ADD:
            return "KP+";
        case KEY_KP_ENTER:
            return "KPEnter";
        case KEY_KP_EQUAL:
            return "KP=";
        default:
            return "Key" + std::to_string(key);
    }
}

static int string_to_key(const std::string& str)
{
    using namespace glfw_keys;
    if (str.size() == 1)
    {
        char c = static_cast<char>(std::toupper(static_cast<unsigned char>(str[0])));
        if (c >= 'A' && c <= 'Z')
            return c;
        if (c >= '0' && c <= '9')
            return c;
        switch (c)
        {
            case '-':
                return KEY_MINUS;
            case '=':
                return KEY_EQUAL;
            case '[':
                return KEY_LEFT_BRACKET;
            case ']':
                return KEY_RIGHT_BRACKET;
            case ';':
                return KEY_SEMICOLON;
            case '\'':
                return KEY_APOSTROPHE;
            case ',':
                return KEY_COMMA;
            case '.':
                return KEY_PERIOD;
            case '/':
                return KEY_SLASH;
            case '\\':
                return KEY_BACKSLASH;
            case '`':
                return KEY_GRAVE_ACCENT;
            case '+':
                return KEY_EQUAL;
        }
    }

    std::string lower;
    lower.reserve(str.size());
    for (char c : str)
        lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (lower == "space")
        return KEY_SPACE;
    if (lower == "escape" || lower == "esc")
        return KEY_ESCAPE;
    if (lower == "enter" || lower == "return")
        return KEY_ENTER;
    if (lower == "tab")
        return KEY_TAB;
    if (lower == "backspace")
        return KEY_BACKSPACE;
    if (lower == "insert")
        return KEY_INSERT;
    if (lower == "delete" || lower == "del")
        return KEY_DELETE;
    if (lower == "right")
        return KEY_RIGHT;
    if (lower == "left")
        return KEY_LEFT;
    if (lower == "down")
        return KEY_DOWN;
    if (lower == "up")
        return KEY_UP;
    if (lower == "pageup")
        return KEY_PAGE_UP;
    if (lower == "pagedown")
        return KEY_PAGE_DOWN;
    if (lower == "home")
        return KEY_HOME;
    if (lower == "end")
        return KEY_END;
    if (lower == "plus")
        return KEY_EQUAL;
    if (lower == "kp." || lower == "kpdecimal")
        return KEY_KP_DECIMAL;
    if (lower == "kp/" || lower == "kpdivide")
        return KEY_KP_DIVIDE;
    if (lower == "kp*" || lower == "kpmultiply")
        return KEY_KP_MULTIPLY;
    if (lower == "kp-" || lower == "kpsubtract")
        return KEY_KP_SUBTRACT;
    if (lower == "kp+" || lower == "kpadd")
        return KEY_KP_ADD;
    if (lower == "kpenter")
        return KEY_KP_ENTER;
    if (lower == "kp=" || lower == "kpequal")
        return KEY_KP_EQUAL;
    if (lower.size() == 3 && lower[0] == 'k' && lower[1] == 'p' && lower[2] >= '0'
        && lower[2] <= '9')
        return KEY_KP_0 + (lower[2] - '0');

    // F-keys
    if (lower.size() >= 2 && lower[0] == 'f')
    {
        int n = std::atoi(lower.c_str() + 1);
        if (n >= 1 && n <= 12)
            return KEY_F1 + n - 1;
    }

    return 0;
}

std::string Shortcut::to_string() const
{
    std::string result;
    if (has_mod(mods, KeyMod::Control))
        result += "Ctrl+";
    if (has_mod(mods, KeyMod::Shift))
        result += "Shift+";
    if (has_mod(mods, KeyMod::Alt))
        result += "Alt+";
    if (has_mod(mods, KeyMod::Super))
        result += "Super+";
    result += key_to_string(key);
    return result;
}

bool Shortcut::is_mac_platform()
{
#ifdef __APPLE__
    return true;
#else
    return false;
#endif
}

std::string Shortcut::display_string(bool mac) const
{
    if (!mac)
        return to_string();
    // macOS order: Ctrl, Alt (Option), Shift, Cmd.
    std::string result;
    if (has_mod(mods, KeyMod::Super))
        result += "Ctrl+";   // only reachable from a hand-written "Super+" binding
    if (has_mod(mods, KeyMod::Alt))
        result += "Option+";
    if (has_mod(mods, KeyMod::Shift))
        result += "Shift+";
    if (has_mod(mods, KeyMod::Control))
        result += "Cmd+";
    result += key_to_string(key);
    return result;
}

KeyMod Shortcut::platform_mods(int glfw_mods, bool mac)
{
    int mods = glfw_mods & 0x0F;   // our modifier bits
    if (mac && (mods & static_cast<int>(KeyMod::Super)))
    {
        mods &= ~static_cast<int>(KeyMod::Super);
        mods |= static_cast<int>(KeyMod::Control);
    }
    return static_cast<KeyMod>(mods);
}

Shortcut Shortcut::from_string(const std::string& str)
{
    Shortcut s;

    // Trim surrounding whitespace first so trailing "+" (e.g. "+" or "Ctrl++")
    // or "KP+" is preserved as the key token instead of dropped by splitting on '+'.
    size_t first = 0;
    while (first < str.size() && std::isspace(static_cast<unsigned char>(str[first])))
        ++first;
    size_t last = str.size();
    while (last > first && std::isspace(static_cast<unsigned char>(str[last - 1])))
        --last;
    std::string trimmed = str.substr(first, last - first);
    if (trimmed.empty())
        return s;

    std::string key_override;
    if (trimmed == "+")
    {
        key_override = "+";
        trimmed.clear();
    }
    else if (trimmed.size() >= 2 && trimmed.back() == '+')
    {
        if (trimmed.size() >= 3
            && (trimmed[trimmed.size() - 3] == 'K' || trimmed[trimmed.size() - 3] == 'k')
            && (trimmed[trimmed.size() - 2] == 'P' || trimmed[trimmed.size() - 2] == 'p'))
        {
            key_override = "KP+";
            trimmed.resize(trimmed.size() - 3);
            if (!trimmed.empty() && trimmed.back() == '+')
                trimmed.pop_back();
        }
        else if (trimmed[trimmed.size() - 2] == '+')
        {
            key_override = "+";
            trimmed.resize(trimmed.size() - 2);
        }
    }

    std::istringstream       iss(trimmed);
    std::string              token;
    std::vector<std::string> parts;

    // Split by '+'
    while (std::getline(iss, token, '+'))
    {
        // Trim whitespace
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front())))
            token.erase(token.begin());
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back())))
            token.pop_back();
        if (!token.empty())
            parts.push_back(token);
    }

    if (!key_override.empty())
        parts.push_back(key_override);

    if (parts.empty())
        return s;

    // Last part is the key, everything before is modifiers
    for (size_t i = 0; i + 1 < parts.size(); ++i)
    {
        std::string lower;
        lower.reserve(parts[i].size());
        for (char c : parts[i])
            lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        if (lower == "ctrl" || lower == "control")
            s.mods = s.mods | KeyMod::Control;
        else if (lower == "shift")
            s.mods = s.mods | KeyMod::Shift;
        else if (lower == "alt")
            s.mods = s.mods | KeyMod::Alt;
        else if (lower == "super" || lower == "meta" || lower == "cmd")
            s.mods = s.mods | KeyMod::Super;
    }

    s.key = string_to_key(parts.back());
    return s;
}

// ─── ShortcutManager ─────────────────────────────────────────────────────────

void ShortcutManager::bind(Shortcut shortcut, const std::string& command_id)
{
    if (!shortcut.valid())
        return;
    std::lock_guard lock(mutex_);
    bindings_[shortcut] = command_id;
}

void ShortcutManager::bind_default(Shortcut shortcut, const std::string& command_id)
{
    if (!shortcut.valid())
        return;
    bind(shortcut, command_id);
    std::lock_guard lock(mutex_);
    if (has_defaults_snapshot_)
        default_bindings_[shortcut] = command_id;
}

void ShortcutManager::unbind(const Shortcut& shortcut)
{
    std::lock_guard lock(mutex_);
    bindings_.erase(shortcut);
}

void ShortcutManager::unbind_command(const std::string& command_id)
{
    std::lock_guard lock(mutex_);
    std::erase_if(bindings_, [&](const auto& pair) { return pair.second == command_id; });
}

std::string ShortcutManager::command_for_shortcut(const Shortcut& shortcut) const
{
    std::lock_guard lock(mutex_);
    auto            it = bindings_.find(shortcut);
    return it != bindings_.end() ? it->second : "";
}

Shortcut ShortcutManager::shortcut_for_command(const std::string& command_id) const
{
    std::lock_guard lock(mutex_);
    for (const auto& [sc, id] : bindings_)
    {
        if (id == command_id)
            return sc;
    }
    return {};
}

std::vector<ShortcutBinding> ShortcutManager::all_bindings() const
{
    std::lock_guard              lock(mutex_);
    std::vector<ShortcutBinding> result;
    result.reserve(bindings_.size());
    for (const auto& [sc, id] : bindings_)
    {
        result.push_back({sc, id});
    }
    return result;
}

void ShortcutManager::set_key_gate(KeyGate gate)
{
    std::lock_guard lock(mutex_);
    key_gate_ = std::move(gate);
}

static bool is_repeatable_command(const std::string& cmd_id)
{
    return cmd_id.starts_with("view.pan_") || cmd_id == "view.zoom_in" || cmd_id == "view.zoom_out"
           || cmd_id == "anim.step_back" || cmd_id == "anim.step_forward" || cmd_id == "edit.undo"
           || cmd_id == "edit.redo";
}

int layout_shortcut_key(int key, const char* printed, const char* printed_by_a)
{
    // One ASCII character, or 0.
    const auto single = [](const char* s) { return s && s[0] > 0 && s[1] == '\0' ? s[0] : '\0'; };
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };

    constexpr int first_printable = 39;   // GLFW_KEY_APOSTROPHE
    constexpr int last_printable  = 96;   // GLFW_KEY_GRAVE_ACCENT
    const bool    digit           = key >= '0' && key <= '9';
    if (key < first_printable || key > last_printable || digit || !letter(single(printed_by_a)))
        return key;
    const char c = single(printed);
    if (letter(c))
        return c >= 'a' ? c - 'a' + 'A' : c;
    // GLFW's codes for these are their ASCII values.
    if (c != '\0' && std::strchr("`-=[]\\,;'./", c))
        return c;
    return key;
}

bool is_function_key(int key)
{
    return key >= glfw_keys::KEY_F1 && key <= glfw_keys::KEY_F12;
}

bool is_shortcut_in_panel(int key, int glfw_mods, bool mac)
{
    constexpr int escape = 256;
    return key == escape || is_function_key(key)
           || has_mod(Shortcut::platform_mods(glfw_mods, mac), KeyMod::Control);
}

bool is_shortcut_in_text_field(int key, int glfw_mods, bool mac)
{
    constexpr int escape = 256;   // GLFW key codes
    if (key == escape || is_function_key(key))
        return true;
    const KeyMod mods = Shortcut::platform_mods(glfw_mods, mac);
    if (!has_mod(mods, KeyMod::Control) || has_mod(mods, KeyMod::Alt))
        return false;
    // Select all, copy, paste, cut, undo, redo; Enter (257), Backspace, Insert,
    // Delete and the arrows (259 to 265), Home, End.
    static constexpr int used[] =
        {'A', 'C', 'V', 'X', 'Y', 'Z', 257, 259, 260, 261, 262, 263, 264, 265, 268, 269};
    return std::find(std::begin(used), std::end(used), key) == std::end(used);
}

bool ShortcutManager::on_key(int key, int action, int mods)
{
    if (action != kGlfwPress && action != kGlfwRepeat)
        return false;
    if (!registry_)
        return false;

    Shortcut sc;
    sc.key  = key;
    sc.mods = Shortcut::platform_mods(mods, Shortcut::is_mac_platform());

    std::string cmd_id;
    KeyGate     gate;
    {
        std::lock_guard lock(mutex_);
        auto            it = bindings_.find(sc);
        if (it == bindings_.end())
            return false;
        cmd_id = it->second;
        gate   = key_gate_;
    }

    if (action == kGlfwRepeat && !is_repeatable_command(cmd_id))
        return false;

    if (gate && !gate(sc, cmd_id))
        return true;

    SPECTRA_LOG_TRACE("input", "Shortcut {} -> command '{}'", sc.to_string(), cmd_id);
    return registry_->execute(cmd_id);
}

void ShortcutManager::register_defaults()
{
    using namespace glfw_keys;

    // View commands
    bind({KEY_R, KeyMod::None}, "view.reset");
    bind({KEY_A, KeyMod::None}, "view.autofit");
    bind({KEY_A, KeyMod::Shift}, "view.fit_y_visible");
    bind({KEY_G, KeyMod::None}, "view.toggle_grid");
    bind({KEY_C, KeyMod::None}, "view.toggle_crosshair");
    bind({KEY_C, KeyMod::Shift}, "view.toggle_compare_at_x");
    bind({KEY_F, KeyMod::None}, "view.fullscreen");
    bind({KEY_HOME, KeyMod::None}, "view.home");
    bind({KEY_END, KeyMod::None}, "view.follow_live");

    // "?" (Shift+/ on a US layout) opens the shortcut sheet, like F1.
    bind({KEY_SLASH, KeyMod::Shift}, "help.shortcuts");

    // Keyboard zoom (+/- keys, including Shift+= and NumPad +/-) — accessible without mouse
    bind({KEY_EQUAL, KeyMod::None}, "view.zoom_in");
    bind({KEY_EQUAL, KeyMod::Shift}, "view.zoom_in");
    bind({KEY_KP_ADD, KeyMod::None}, "view.zoom_in");
    bind({KEY_MINUS, KeyMod::None}, "view.zoom_out");
    bind({KEY_KP_SUBTRACT, KeyMod::None}, "view.zoom_out");

    // Keyboard pan (arrow keys) — accessible without mouse
    bind({KEY_LEFT, KeyMod::None}, "view.pan_left");
    bind({KEY_RIGHT, KeyMod::None}, "view.pan_right");
    bind({KEY_UP, KeyMod::None}, "view.pan_up");
    bind({KEY_LEFT, KeyMod::Control}, "view.tip_prev_extremum");
    bind({KEY_RIGHT, KeyMod::Control}, "view.tip_next_extremum");
    // Shift+Left / Shift+Right: a selected data tip steps 10 samples.
    bind({KEY_LEFT, KeyMod::Shift}, "view.pan_left");
    bind({KEY_RIGHT, KeyMod::Shift}, "view.pan_right");
    bind({KEY_D, KeyMod::None}, "view.add_data_tip");
    bind({KEY_DOWN, KeyMod::None}, "view.pan_down");

    // A page of subplots taller than the window
    bind({KEY_PAGE_UP, KeyMod::None}, "view.page_up");
    bind({KEY_PAGE_DOWN, KeyMod::None}, "view.page_down");

    // Command palette
    bind({KEY_K, KeyMod::Control}, "app.command_palette");

    // The menu bar and the panels without a mouse; a tap of Alt opens the menus too (AltTap)
    bind({KEY_F1 + 9, KeyMod::None}, "app.menu_bar");
    bind({KEY_F1 + 5, KeyMod::None}, "app.next_panel");
    bind({KEY_F1 + 5, KeyMod::Shift}, "app.previous_panel");

    // File operations: Ctrl+S saves the workspace; exports moved to Ctrl+E.
    bind({KEY_O, KeyMod::Control}, "file.open");
    bind({KEY_S, KeyMod::Control}, "file.save");
    bind({KEY_S, KeyMod::Control | KeyMod::Shift}, "file.save_as");
    // Ctrl+Shift+E opens the Export Figure dialog, Ctrl+E repeats the last
    // export (the dialog the first time), Ctrl+Alt+E goes straight to PDF.
    bind({KEY_E, KeyMod::Control}, "file.export_again");
    bind({KEY_E, KeyMod::Control | KeyMod::Shift}, "file.export_dialog");
    bind({KEY_E, KeyMod::Control | KeyMod::Alt}, "file.export_pdf");
    bind({KEY_C, KeyMod::Control | KeyMod::Shift}, "file.copy_to_clipboard");

    // Figure management
    bind({KEY_N, KeyMod::Control}, "figure.new");
    bind({KEY_W, KeyMod::Control}, "figure.close");

    // Undo/redo
    bind({KEY_Z, KeyMod::Control}, "edit.undo");
    bind({KEY_Y, KeyMod::Control}, "edit.redo");
    bind({KEY_Z, KeyMod::Control | KeyMod::Shift}, "edit.redo");

    bind({KEY_COMMA, KeyMod::Control}, "panel.open_settings");

    // Split view (KEY_SLASH for non-US layouts, KEY_BACKSLASH for US layouts)
    bind({KEY_SLASH, KeyMod::Control}, "view.split_right");
    bind({KEY_SLASH, KeyMod::Control | KeyMod::Shift}, "view.split_down");
    bind({KEY_BACKSLASH, KeyMod::Control}, "view.split_right");
    bind({KEY_BACKSLASH, KeyMod::Control | KeyMod::Shift}, "view.split_down");

    // Animation
    bind({KEY_SPACE, KeyMod::None}, "anim.toggle_play");
    bind({KEY_LEFT_BRACKET, KeyMod::None}, "anim.step_back");
    bind({KEY_RIGHT_BRACKET, KeyMod::None}, "anim.step_forward");

    // Timeline panel
    bind({KEY_T, KeyMod::None}, "panel.toggle_timeline");

    // Tab switching (1-9)
    for (int i = 0; i < 9; ++i)
    {
        bind({KEY_0 + 1 + i, KeyMod::None}, "figure.tab_" + std::to_string(i + 1));
    }

    // Series
    bind({KEY_TAB, KeyMod::None}, "series.cycle_selection");
    bind({KEY_TAB, KeyMod::Shift}, "series.cycle_selection_back");

    // Series clipboard
    bind({KEY_C, KeyMod::Control}, "series.copy");
    bind({KEY_X, KeyMod::Control}, "series.cut");
    bind({KEY_V, KeyMod::Control}, "series.paste");
    bind({KEY_DELETE, KeyMod::None}, "series.delete");

    // Data clipboard
    bind({KEY_D, KeyMod::Control | KeyMod::Shift}, "data.copy_to_clipboard");

    // Tool modes
    bind({KEY_P, KeyMod::None}, "tool.pan");
    bind({KEY_S, KeyMod::None}, "tool.select");
    bind({KEY_Z, KeyMod::None}, "tool.box_zoom");
    bind({KEY_M, KeyMod::None}, "tool.measure");
    bind({KEY_X, KeyMod::None}, "tool.cursors");    // X = a place on the x axis
    bind({KEY_N, KeyMod::None}, "tool.annotate");   // N = note
    bind({KEY_I, KeyMod::None}, "tool.roi");        // I = region of interest

    // Legend/border
    bind({KEY_L, KeyMod::None}, "view.toggle_legend");
    bind({KEY_B, KeyMod::None}, "view.toggle_border");

    // Events
    bind({KEY_F, KeyMod::Control}, "events.find");
    bind({KEY_F1 + 2, KeyMod::None}, "events.next");
    bind({KEY_F1 + 2, KeyMod::Shift}, "events.previous");

    // Topics panel
    bind({KEY_T, KeyMod::Control | KeyMod::Shift}, "panel.toggle_topics");

    // Data table
    bind({KEY_G, KeyMod::Control}, "table.go_to");

    // Escape
    bind({KEY_ESCAPE, KeyMod::None}, "app.cancel");
    bind({KEY_ESCAPE, KeyMod::Shift}, "view.clear_data_tips");

    snapshot_defaults();
}

void ShortcutManager::snapshot_defaults()
{
    std::lock_guard lock(mutex_);
    default_bindings_      = bindings_;
    has_defaults_snapshot_ = true;
}

bool ShortcutManager::restore_defaults()
{
    std::lock_guard lock(mutex_);
    if (!has_defaults_snapshot_)
        return false;
    bindings_ = default_bindings_;
    return true;
}

size_t ShortcutManager::count() const
{
    std::lock_guard lock(mutex_);
    return bindings_.size();
}

void ShortcutManager::clear()
{
    std::lock_guard lock(mutex_);
    bindings_.clear();
}

std::string menu_shortcut_text(const ShortcutManager* shortcuts,
                               const CommandRegistry* registry,
                               const std::string&     command_id)
{
    if (command_id.empty())
        return {};

    // The command's registered shortcut is its canonical one (the command palette
    // shows it too); use it while it is still bound to this command.
    std::string registered;
    if (registry)
    {
        if (const Command* cmd = registry->find(command_id))
            registered = cmd->shortcut;
    }
    if (!shortcuts)
        return registered;
    if (!registered.empty())
    {
        const Shortcut sc = Shortcut::from_string(registered);
        if (sc.valid() && shortcuts->command_for_shortcut(sc) == command_id)
            return sc.display_string();
    }

    // Otherwise any live binding. Pick deterministically when a command has
    // several (shortest text first) since the binding map is unordered.
    std::string best;
    for (const ShortcutBinding& b : shortcuts->all_bindings())
    {
        if (b.command_id != command_id)
            continue;
        std::string text = b.shortcut.display_string();
        if (best.empty() || text.size() < best.size()
            || (text.size() == best.size() && text < best))
            best = std::move(text);
    }
    return best;
}

std::string shortcut_list_text(const ShortcutManager* shortcuts,
                               const CommandRegistry* registry,
                               const std::string&     command_id)
{
    const std::string first = menu_shortcut_text(shortcuts, registry, command_id);
    if (!shortcuts)
        return first;
    std::vector<std::string> others;
    for (const ShortcutBinding& b : shortcuts->all_bindings())
    {
        if (b.command_id != command_id)
            continue;
        std::string text = b.shortcut.display_string();
        if (!text.empty() && text != first
            && std::find(others.begin(), others.end(), text) == others.end())
            others.push_back(std::move(text));
    }
    std::sort(others.begin(),
              others.end(),
              [](const std::string& a, const std::string& b)
              { return a.size() != b.size() ? a.size() < b.size() : a < b; });
    std::string out = first;
    for (const std::string& text : others)
        out += (out.empty() ? "" : ", ") + text;
    return out;
}

}   // namespace spectra
