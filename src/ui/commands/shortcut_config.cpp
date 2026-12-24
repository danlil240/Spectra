#include "shortcut_config.hpp"
#include "core/config_paths.hpp"
#include "core/json_key.hpp"

#include <cstdlib>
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

// Minimal JSON parser for our specific format
static std::string read_json_string(const std::string& json, const std::string& key)
{
    std::string search = "\"" + key + "\"";
    auto        pos    = json_find_key(json, key);
    if (pos == std::string::npos)
        return "";
    pos = json.find(':', pos + search.size());
    if (pos == std::string::npos)
        return "";
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos)
        return "";
    std::string out;
    size_t      i = pos + 1;
    while (i < json.size())
    {
        char c = json[i];
        if (c == '\\' && i + 1 < json.size())
        {
            char next = json[i + 1];
            switch (next)
            {
                case '"':
                    out += '"';
                    break;
                case '\\':
                    out += '\\';
                    break;
                case 'n':
                    out += '\n';
                    break;
                case 'r':
                    out += '\r';
                    break;
                case 't':
                    out += '\t';
                    break;
                default:
                    out += next;
                    break;
            }
            i += 2;
            continue;
        }
        if (c == '"')
            break;
        out += c;
        ++i;
    }
    return out;
}

static bool read_json_bool(const std::string& json, const std::string& key, bool def)
{
    std::string search = "\"" + key + "\"";
    auto        pos    = json_find_key(json, key);
    if (pos == std::string::npos)
        return def;
    pos = json.find(':', pos + search.size());
    if (pos == std::string::npos)
        return def;
    auto   rest  = json.substr(pos + 1, 10);
    size_t start = rest.find_first_not_of(" \t\n\r");
    if (start == std::string::npos)
        return def;
    if (rest.substr(start, 4) == "true")
        return true;
    if (rest.substr(start, 5) == "false")
        return false;
    return def;
}

static std::vector<std::string> parse_binding_objects(const std::string& json)
{
    std::vector<std::string> objects;
    std::string              search = "\"bindings\"";
    auto                     pos    = json_find_key(json, "bindings");
    if (pos == std::string::npos)
        return objects;
    pos = json.find('[', pos);
    if (pos == std::string::npos)
        return objects;

    int    depth     = 0;
    size_t obj_start = 0;
    for (size_t i = pos + 1; i < json.size(); ++i)
    {
        if (json[i] == '{')
        {
            if (depth == 0)
                obj_start = i;
            ++depth;
        }
        else if (json[i] == '}')
        {
            --depth;
            if (depth == 0)
            {
                objects.push_back(json.substr(obj_start, i - obj_start + 1));
            }
        }
        else if (json[i] == ']' && depth == 0)
        {
            break;
        }
    }
    return objects;
}

bool ShortcutConfig::deserialize(const std::string& json)
{
    if (json.empty())
        return false;

    // Check version
    std::string search = "\"version\"";
    auto        vpos   = json_find_key(json, "version");
    if (vpos != std::string::npos)
    {
        auto cpos = json.find(':', vpos + search.size());
        if (cpos != std::string::npos)
        {
            int ver = std::atoi(json.c_str() + cpos + 1);
            if (ver > 1)
                return false;   // Future version
        }
    }

    std::lock_guard lock(mutex_);
    overrides_.clear();
    auto objects = parse_binding_objects(json);
    for (const auto& obj : objects)
    {
        BindingOverride bo;
        bo.command_id   = read_json_string(obj, "command");
        bo.shortcut_str = read_json_string(obj, "shortcut");
        bo.removed      = read_json_bool(obj, "removed", false);
        if (!bo.command_id.empty())
        {
            overrides_.push_back(std::move(bo));
        }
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
