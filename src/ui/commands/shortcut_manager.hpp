#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace spectra
{

class CommandRegistry;

// Modifier flags (matching GLFW modifier bits)
enum class KeyMod : uint8_t
{
    None    = 0,
    Shift   = 0x01,
    Control = 0x02,
    Alt     = 0x04,
    Super   = 0x08,
};

inline KeyMod operator|(KeyMod a, KeyMod b)
{
    return static_cast<KeyMod>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}
inline KeyMod operator&(KeyMod a, KeyMod b)
{
    return static_cast<KeyMod>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
}
inline bool has_mod(KeyMod mods, KeyMod flag)
{
    return (static_cast<uint8_t>(mods) & static_cast<uint8_t>(flag)) != 0;
}

// A keyboard shortcut: key + modifiers.
struct Shortcut
{
    int    key  = 0;   // GLFW key code
    KeyMod mods = KeyMod::None;

    bool operator==(const Shortcut& o) const { return key == o.key && mods == o.mods; }
    bool operator!=(const Shortcut& o) const { return !(*this == o); }

    // Convert to human-readable string, e.g. "Ctrl+K"
    std::string to_string() const;

    // Parse from human-readable string. Returns empty shortcut on failure.
    static Shortcut from_string(const std::string& str);

    // Text for menus and tooltips.  to_string() is the stored, portable form
    // ("Ctrl+K" everywhere); on macOS the Control modifier is the Command key,
    // so it reads "Cmd+K" there.
    std::string display_string() const { return display_string(is_mac_platform()); }
    std::string display_string(bool mac) const;
    static bool is_mac_platform();
    // GLFW modifier bits -> the modifiers bindings are matched against.  On
    // macOS Command (GLFW Super) acts as Control, so every "Ctrl+" binding is
    // reached with Cmd; the physical Control key keeps working too.
    static KeyMod platform_mods(int glfw_mods, bool mac);

    // Check if this shortcut is valid (has a key)
    bool valid() const { return key != 0; }
};

struct ShortcutHash
{
    size_t operator()(const Shortcut& s) const
    {
        return std::hash<int>()(s.key) ^ (std::hash<uint8_t>()(static_cast<uint8_t>(s.mods)) << 16);
    }
};

// Binding: shortcut → command id.
struct ShortcutBinding
{
    Shortcut    shortcut;
    std::string command_id;
};

// Manages keyboard shortcut bindings and dispatches key events to commands.
// Thread-safe for bind/unbind. on_key should be called from the main thread.
class ShortcutManager
{
   public:
    ShortcutManager()  = default;
    ~ShortcutManager() = default;

    ShortcutManager(const ShortcutManager&)            = delete;
    ShortcutManager& operator=(const ShortcutManager&) = delete;

    // Set the command registry to execute commands through.
    void             set_command_registry(CommandRegistry* registry) { registry_ = registry; }
    CommandRegistry* command_registry() const { return registry_; }

    // Bind a shortcut to a command id. Replaces existing binding for that shortcut.
    void bind(Shortcut shortcut, const std::string& command_id);

    // bind(), and part of what restore_defaults() restores: for commands that come
    // after the snapshot, such as a plugin's.
    void bind_default(Shortcut shortcut, const std::string& command_id);

    // Unbind a shortcut.
    void unbind(const Shortcut& shortcut);

    // Unbind all shortcuts for a command.
    void unbind_command(const std::string& command_id);

    // Get the command id bound to a shortcut. Empty string if unbound.
    std::string command_for_shortcut(const Shortcut& shortcut) const;

    // Get the shortcut bound to a command. Returns invalid shortcut if unbound.
    Shortcut shortcut_for_command(const std::string& command_id) const;

    // Get all bindings.
    std::vector<ShortcutBinding> all_bindings() const;

    // Optional gate consulted by on_key() for bound shortcuts. When it returns
    // false the command does not run, but the key still counts as handled so no
    // fallback key handling acts on it.
    using KeyGate = std::function<bool(const Shortcut&, const std::string& command_id)>;
    void set_key_gate(KeyGate gate);

    // Handle a key event. Returns true if a command was executed or gated off.
    // key: GLFW key code, action: GLFW_PRESS/RELEASE/REPEAT, mods: GLFW modifier bits.
    bool on_key(int key, int action, int mods);

    // Register all default shortcuts (call once at startup).
    void register_defaults();

    // Capture current bindings as the default snapshot for restore_defaults().
    void snapshot_defaults();

    // Restore bindings to the last captured default snapshot. Returns true if a
    // snapshot existed and was restored.
    bool restore_defaults();

    // Total number of bindings.
    size_t count() const;

    // Clear all bindings.
    void clear();

    // The manager calls on this one go to; this one itself by default.  Plugins keep one
    // handle for as long as they are loaded, while the window it stands for may change
    // (PluginManager::move_to_window()).
    ShortcutManager& target()
    {
        ShortcutManager* to = forward_to_.load();
        return to ? *to : *this;
    }
    void set_forward(ShortcutManager* to) { forward_to_.store(to); }

   private:
    std::atomic<ShortcutManager*>                           forward_to_{nullptr};
    CommandRegistry*                                        registry_ = nullptr;
    mutable std::mutex                                      mutex_;
    std::unordered_map<Shortcut, std::string, ShortcutHash> bindings_;
    std::unordered_map<Shortcut, std::string, ShortcutHash> default_bindings_;
    bool                                                    has_defaults_snapshot_ = false;
    KeyGate                                                 key_gate_;

    // GLFW action constants (to avoid including GLFW in header).
    // Named with kGlfw prefix to avoid macro conflicts when GLFW is included.
    static constexpr int kGlfwPress  = 1;
    static constexpr int kGlfwRepeat = 2;
};

// GLFW key codes name positions on a US keyboard.  Returns the key whose US
// label is what this key prints in the current layout, so Ctrl+Z is the key
// labelled Z on AZERTY and QWERTZ too.  @p printed and @p printed_by_a are what
// glfwGetKeyName() says for the key and for GLFW_KEY_A (null = nothing).
// Layouts without Latin letters (Hebrew, Cyrillic: see @p printed_by_a), digits
// and characters without a US key keep the position.
int layout_shortcut_key(int key, const char* printed, const char* printed_by_a);

// F1 to F12.
bool is_function_key(int key);

// Whether a key press is the application's while a panel has the keyboard (F6): Escape, the
// function keys, and Ctrl (Cmd on macOS) with another key.
bool is_shortcut_in_panel(int key, int glfw_mods, bool mac = Shortcut::is_mac_platform());

// Whether a key press is an application shortcut while a text field has the
// focus: Escape, the function keys, and Ctrl (Cmd on macOS) with a key that no
// field uses.  Ctrl+Alt is AltGr on Windows, which types.
bool is_shortcut_in_text_field(int key, int glfw_mods, bool mac = Shortcut::is_mac_platform());

// Shortcut text to show next to a command in a menu, e.g. "Ctrl+Shift+T".
// Uses the command's registered shortcut while `shortcuts` still binds it to the
// command, otherwise the command's live binding (so rebinding updates menus).
// Without a shortcut manager it returns the registered text. Empty = no shortcut.
std::string menu_shortcut_text(const ShortcutManager* shortcuts,
                               const CommandRegistry* registry,
                               const std::string&     command_id);

// Every key bound to a command, for the Settings shortcut list: the menu
// shortcut (menu_shortcut_text) first, then the other bindings, shortest
// first, joined by ", " ("Ctrl+W, Q").  Empty = no shortcut.
std::string shortcut_list_text(const ShortcutManager* shortcuts,
                               const CommandRegistry* registry,
                               const std::string&     command_id);

}   // namespace spectra
