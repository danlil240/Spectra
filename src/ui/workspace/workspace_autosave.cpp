#include "workspace_autosave.hpp"

#include <algorithm>
#include <filesystem>

#include "core/config_paths.hpp"
#include "spectra/logger.hpp"
#include "ui/workspace/workspace_document.hpp"

namespace spectra
{

WorkspaceAutosave::WorkspaceAutosave()
{
    autosave_path_   = default_autosave_path();
    last_save_time_  = Clock::now();
    last_dirty_time_ = Clock::now();
}

void WorkspaceAutosave::set_interval(Duration interval)
{
    interval_ = interval;
}

WorkspaceAutosave::Duration WorkspaceAutosave::interval() const
{
    return interval_;
}

void WorkspaceAutosave::set_debounce(Duration debounce)
{
    debounce_ = debounce;
}

WorkspaceAutosave::Duration WorkspaceAutosave::debounce() const
{
    return debounce_;
}

void WorkspaceAutosave::set_autosave_path(const std::string& path)
{
    autosave_path_ = path;
}

const std::string& WorkspaceAutosave::autosave_path() const
{
    return autosave_path_;
}

void WorkspaceAutosave::set_serialize_fn(std::function<std::string()> fn)
{
    serialize_fn_ = std::move(fn);
}

void WorkspaceAutosave::mark_dirty()
{
    last_dirty_time_ = Clock::now();
    if (!dirty_)
        first_dirty_time_ = last_dirty_time_;
    dirty_ = true;
}

void WorkspaceAutosave::tick()
{
    if (!serialize_fn_ || !due())
        return;
    if (!save_now())
        last_failure_ = Clock::now();
}

bool WorkspaceAutosave::due() const
{
    if (!dirty_)
        return false;
    const auto now = Clock::now();

    // Check debounce: enough time since last mark_dirty?  Changes that never
    // pause do not hold the save back for longer than one interval.
    if (now - last_dirty_time_ < debounce_
        && now - first_dirty_time_ < std::max(debounce_, interval_))
        return false;

    // Check interval: enough time since the last save, or the last try that
    // failed?  A full disk must not cost an encode on every frame.
    if (ever_saved_ && now - last_save_time_ < interval_)
        return false;
    return !last_failure_ || now - *last_failure_ >= interval_;
}

void WorkspaceAutosave::begin()
{
    dirty_ = false;
    begun_ = Clock::now();
}

void WorkspaceAutosave::finish(bool ok, const std::string& why)
{
    if (!ok)
    {
        SPECTRA_LOG_WARN("workspace", "Autosave failed: {}", why);
        last_error_   = why;
        last_failure_ = Clock::now();
        if (!dirty_)
            first_dirty_time_ = begun_;
        dirty_ = true;
        return;
    }
    last_failure_.reset();
    last_error_.clear();
    ever_saved_     = true;
    last_save_time_ = begun_;
    SPECTRA_LOG_DEBUG("workspace", "Autosaved workspace to {}", autosave_path_);
}

bool WorkspaceAutosave::save_now()
{
    if (!serialize_fn_)
        return false;

    auto fail = [this](std::string why)
    {
        SPECTRA_LOG_WARN("workspace", "Autosave failed: {}", why);
        last_error_ = std::move(why);
        return false;
    };
    if (autosave_path_.empty())
        return fail("no autosave path");

    // Ensure directory exists
    std::filesystem::path p(autosave_path_);
    if (p.has_parent_path())
    {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        if (ec)
            return fail("cannot create the folder " + p.parent_path().string());
    }

    std::string json;
    try
    {
        json = serialize_fn_();
    }
    catch (const std::exception& e)
    {
        return fail(e.what());
    }

    // Replaces the last good copy only once the new one is complete.
    std::string why;
    if (!WorkspaceDocument::write_file(autosave_path_, json, &why, true))
        return fail(why);

    dirty_ = false;
    last_failure_.reset();
    last_error_.clear();
    ever_saved_     = true;
    last_save_time_ = Clock::now();
    SPECTRA_LOG_DEBUG("workspace", "Autosaved workspace to {}", autosave_path_);
    return true;
}

bool WorkspaceAutosave::has_unsaved_changes() const
{
    return dirty_;
}

WorkspaceAutosave::Duration WorkspaceAutosave::time_since_last_save() const
{
    if (!ever_saved_)
        return Duration::max();
    return Clock::now() - last_save_time_;
}

std::string WorkspaceAutosave::last_saved_path() const
{
    if (!ever_saved_)
        return {};
    return autosave_path_;
}

bool WorkspaceAutosave::has_autosave() const
{
    if (autosave_path_.empty())
        return false;
    return std::filesystem::exists(autosave_path_);
}

bool WorkspaceAutosave::autosave_is_newer_than(const std::string& reference_path) const
{
    if (!has_autosave())
        return false;

    std::error_code ec;
    auto            autosave_time = std::filesystem::last_write_time(autosave_path_, ec);
    if (ec)
        return false;

    auto reference_time = std::filesystem::last_write_time(reference_path, ec);
    if (ec)
        return true;   // Reference doesn't exist, autosave is "newer"

    return autosave_time > reference_time;
}

std::string WorkspaceAutosave::default_autosave_path()
{
    std::filesystem::path dir = user_config_dir();
    if (dir.empty())
        dir = std::filesystem::path(".") / ".config" / "spectra";
    return (dir / "autosave.spectra").string();
}

}   // namespace spectra
