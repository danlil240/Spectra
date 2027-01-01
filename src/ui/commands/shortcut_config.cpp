#include "shortcut_config.hpp"
#include "core/config_paths.hpp"
#include "core/json_read.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

#include "shortcut_manager.hpp"
#include "ui/workspace/workspace_document.hpp"

namespace spectra
{

// ─── Override management ─────────────────────────────────────────────────────

void ShortcutConfig::set_override(const std::string& command_id, const std::string& shortcut_str)
{
    {
        std::lock_guard lock(mutex_);
        // Update existing or add new
        for (auto& o : overrides_)
        {
            if (o.command_id == command_id)
            {
                o.shortcut_str = shortcut_str;
                o.removed      = shortcut_str.empty();
                goto changed;
            }
        }
        BindingOverride bo;
        bo.command_id   = command_id;
        bo.shortcut_str = shortcut_str;
        bo.removed      = shortcut_str.empty();
        overrides_.push_back(std::move(bo));
    }
changed:
    notify_change();
}

void ShortcutConfig::remove_override(const std::string& command_id)
{
    {
        std::lock_guard lock(mutex_);
        std::erase_if(overrides_,
                      [&](const BindingOverride& o) { return o.command_id == command_id; });
    }
    notify_change();
}

bool ShortcutConfig::has_override(const std::string& command_id) const
{
    std::lock_guard lock(mutex_);
    for (const auto& o : overrides_)
    {
        if (o.command_id == command_id)
            return true;
    }
    return false;
}

std::vector<ShortcutConfig::BindingOverride> ShortcutConfig::overrides() const
{
    std::lock_guard lock(mutex_);
    return overrides_;
}

size_t ShortcutConfig::override_count() const
{
    std::lock_guard lock(mutex_);
    return overrides_.size();
}

void ShortcutConfig::reset_all()
{
    {
        std::lock_guard lock(mutex_);
        overrides_.clear();
    }
    notify_change();
}

void ShortcutConfig::apply_overrides()
{
    ShortcutManager*             mgr = nullptr;
    std::vector<BindingOverride> snapshot;
    {
        std::lock_guard lock(mutex_);
        mgr      = manager_;
        snapshot = overrides_;
    }
    if (!mgr)
        return;

    // Restore snapshotted defaults first so removing/resetting an override
    // immediately takes effect in-session without requiring a restart.
    mgr->restore_defaults();

    for (const auto& o : snapshot)
    {
        if (o.removed || o.shortcut_str.empty())
        {
            // Unbind the command's current shortcut
            mgr->unbind_command(o.command_id);
        }
        else
        {
            // Unbind old shortcut for this command first
            mgr->unbind_command(o.command_id);
            // Bind the new shortcut
            Shortcut sc = Shortcut::from_string(o.shortcut_str);
            if (sc.valid())
            {
                mgr->bind(sc, o.command_id);
            }
        }
    }
}

// ─── JSON serialization ──────────────────────────────────────────────────────

static std::string escape_json(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s)
    {
        switch (c)
        {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                out += c;
                break;
        }
    }
    return out;
}

std::string ShortcutConfig::serialize() const
{
    std::lock_guard    lock(mutex_);
    std::ostringstream os;
    os << "{\n";
    os << "  \"version\": 1,\n";
    os << "  \"bindings\": [\n";
    for (size_t i = 0; i < overrides_.size(); ++i)
    {
        const auto& o = overrides_[i];
        os << "    {\n";
        os << R"(      "command": ")" << escape_json(o.command_id) << "\",\n";
        os << R"(      "shortcut": ")" << escape_json(o.shortcut_str) << "\",\n";
        os << "      \"removed\": " << (o.removed ? "true" : "false") << "\n";
        os << "    }";
        if (i + 1 < overrides_.size())
            os << ",";
        os << "\n";
    }
    os << "  ]\n";
    os << "}\n";
    return os.str();
}

bool ShortcutConfig::deserialize(const std::string& json)
{
    if (json.empty())
        return false;

    const JsonValue root = read_json(json);
    if (root.number("version", 1.0) >= 2.0)
        return false;   // Future version

    std::lock_guard lock(mutex_);
    overrides_.clear();
    for (const JsonValue& obj : root.objects("bindings"))
    {
        BindingOverride bo;
        bo.command_id   = obj.text("command");
        bo.shortcut_str = obj.text("shortcut");
        bo.removed      = obj.flag("removed", false);
        if (!bo.command_id.empty())
            overrides_.push_back(std::move(bo));
    }
    return true;
}

// ─── File I/O ────────────────────────────────────────────────────────────────

bool ShortcutConfig::save(const std::string& path) const
{
    // Create parent directories
    try
    {
        auto dir = std::filesystem::path(path).parent_path();
        if (!dir.empty())
        {
            std::filesystem::create_directories(dir);
        }
    }
    catch (...)
    {
        // Ignore directory creation errors
    }

    return WorkspaceDocument::write_file(path, serialize());
}

bool ShortcutConfig::load(const std::string& path)
{
    std::ifstream f(path);
    if (!f.is_open())
        return false;
    std::string json((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return deserialize(json);
}

bool ShortcutConfig::edit_file(const std::string&                          path,
                               const std::function<void(ShortcutConfig&)>& change)
{
    std::error_code ec;
    if (!load(path) && std::filesystem::exists(path, ec))
    {
        // Written by a newer version: keep it before it is replaced.
        std::filesystem::copy_file(path,
                                   path + ".bak",
                                   std::filesystem::copy_options::overwrite_existing,
                                   ec);
    }
    change(*this);
    apply_overrides();
    return save(path);
}

std::string ShortcutConfig::default_path()
{
    const std::filesystem::path dir = user_config_dir();
    if (dir.empty())
        return "keybindings.json";
    return (dir / "keybindings.json").string();
}

void ShortcutConfig::notify_change()
{
    ChangeCallback cb;
    {
        std::lock_guard lock(mutex_);
        cb = on_change_;
    }
    if (cb)
        cb();
}

}   // namespace spectra
