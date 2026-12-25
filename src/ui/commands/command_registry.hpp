#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace spectra
{

// A single command that can be executed, searched, and bound to shortcuts.
struct Command
{
    std::string           id;         // Unique identifier, e.g. "view.reset"
    std::string           label;      // Display label, e.g. "Reset View"
    std::string           category;   // Category for grouping, e.g. "View"
    std::string           shortcut;   // Human-readable shortcut, e.g. "Ctrl+R"
    std::function<void()> callback;
    bool                  enabled = true;

    // Icon hint (maps to ui::Icon enum value, 0 = none)
    uint16_t icon = 0;

    // Opaque owner token (e.g. the plugin module that registered the command);
    // nullptr for host commands.  Used to remove a plugin's commands on unload.
    const void* owner = nullptr;

    // Why the command would do nothing right now ("No series is selected"),
    // "" when it works.  Unset: it always works.  Cheap: the palette asks it
    // for every visible row on every frame.
    std::function<std::string()> unavailable;

    std::string unavailable_reason() const { return unavailable ? unavailable() : std::string(); }

    // Set for a command that switches something on and off: whether it is on.
    // Menus show it as a check mark.
    std::function<bool()> checked;
};

// Result from a fuzzy search query.
struct CommandSearchResult
{
    const Command* command = nullptr;
    int            score   = 0;   // Higher = better match
    // Display group override (e.g. "Recent"). Empty = group under command->category.
    // Always points at static storage.
    std::string_view section;
};

// Options for the default (empty-query) command listing.
struct CommandListingOptions
{
    std::vector<std::string> featured_ids;         // Common actions, listed in this order
    std::vector<std::string> recent_exclude_ids;   // Never listed under "Recent"
    size_t                   max_recent = 5;
};

// Central registry for all application commands.
// Thread-safe: register/unregister/search/execute may be called from any thread.
class CommandRegistry
{
   public:
    CommandRegistry()  = default;
    ~CommandRegistry() = default;

    CommandRegistry(const CommandRegistry&)            = delete;
    CommandRegistry& operator=(const CommandRegistry&) = delete;

    // Register a command. Overwrites if id already exists.
    void register_command(Command cmd);

    // Register a simple command with minimal args.
    void register_command(const std::string&    id,
                          const std::string&    label,
                          std::function<void()> callback,
                          const std::string&    shortcut = "",
                          const std::string&    category = "General",
                          uint16_t              icon     = 0);

    // Unregister a command by id.
    void unregister_command(const std::string& id);

    // Execute a command by id. Returns false if not found or disabled.  A
    // command that is unavailable is not run; the handler below hears why.
    bool execute(const std::string& id);

    // Fuzzy search across all commands. Returns results sorted by score (descending).
    // Empty query returns all commands (sorted by category, then label).
    std::vector<CommandSearchResult> search(const std::string& query,
                                            size_t             max_results = 50) const;

    // Listing shown for an empty palette query: recently executed commands
    // (section "Recent"), then the featured commands that exist (section "Suggested"),
    // then every other command sorted by category, then label. No command appears twice.
    static constexpr std::string_view RECENT_SECTION    = "Recent";
    static constexpr std::string_view SUGGESTED_SECTION = "Suggested";
    std::vector<CommandSearchResult>  default_listing(const CommandListingOptions& options) const;

    // Get a command by id. Returns nullptr if not found.
    const Command* find(const std::string& id) const;

    // Get all registered commands.
    std::vector<const Command*> all_commands() const;

    // Get commands in a specific category.
    std::vector<const Command*> commands_in_category(const std::string& category) const;

    // Get all category names.
    std::vector<std::string> categories() const;

    // Total number of registered commands.
    size_t count() const;

    // Enable/disable a command.
    void set_enabled(const std::string& id, bool enabled);

    // Sets Command::unavailable of a registered command (no-op otherwise).
    void set_unavailable(const std::string& id, std::function<std::string()> reason);
    // Sets Command::checked of a registered command (no-op otherwise).
    void set_checked(const std::string& id, std::function<bool()> checked);
    // Called instead of the command when it is unavailable, with the reason.
    using UnavailableHandler = std::function<void(const Command&, const std::string& reason)>;
    void set_on_unavailable(UnavailableHandler handler);

    // Ids of all commands whose Command::owner is `owner` (empty for nullptr).
    std::vector<std::string> ids_owned_by(const void* owner) const;

    // Track recent commands (for "recent" section in palette).
    void                        record_execution(const std::string& id);
    std::vector<const Command*> recent_commands(size_t max_count = 10) const;
    void                        clear_recent();

    // Match score of one text: higher = better, 0 = no match (see the .cpp
    // for the scale).  Queries of 3+ characters need a substring or
    // every-word match; shorter ones also match scattered letters.
    static int fuzzy_score(const std::string& query, const std::string& text);

    // The registry calls on this one go to; this one itself by default.  Plugins keep one
    // handle for as long as they are loaded, while the window it stands for may change
    // (PluginManager::move_to_window()).
    CommandRegistry& target()
    {
        CommandRegistry* to = forward_to_.load();
        return to ? *to : *this;
    }
    void set_forward(CommandRegistry* to) { forward_to_.store(to); }

   private:
    std::atomic<CommandRegistry*>            forward_to_{nullptr};
    mutable std::mutex                       mutex_;
    std::unordered_map<std::string, Command> commands_;
    std::vector<std::string>                 recent_ids_;   // Most recent first
    UnavailableHandler                       on_unavailable_;
    static constexpr size_t                  MAX_RECENT = 20;
};

}   // namespace spectra
