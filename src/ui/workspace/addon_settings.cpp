#include "ui/workspace/addon_settings.hpp"

#include <utility>

namespace spectra
{

void AddonSettings::add(const std::string& addon, SaveFn save, RestoreFn restore)
{
    Hooks& hooks = hooks_[addon] = Hooks{std::move(save), std::move(restore)};
    if (auto it = kept_.find(addon); it != kept_.end())
    {
        const std::string text = std::move(it->second);
        kept_.erase(it);
        if (hooks.restore)
            hooks.restore(text);
    }
}

void AddonSettings::remove(const std::string& addon)
{
    auto it = hooks_.find(addon);
    if (it == hooks_.end())
        return;
    if (std::string text = it->second.save ? it->second.save(Target::File) : std::string();
        !text.empty())
        kept_[addon] = std::move(text);
    hooks_.erase(it);
}

AddonSettings::Map AddonSettings::capture(Target target) const
{
    Map out;
    if (target == Target::File)
        out = kept_;
    for (const auto& [addon, hooks] : hooks_)
    {
        if (std::string text = hooks.save ? hooks.save(target) : std::string(); !text.empty())
            out[addon] = std::move(text);
    }
    return out;
}

void AddonSettings::restore(const Map& settings)
{
    kept_.clear();
    for (const auto& [addon, text] : settings)
    {
        auto it = hooks_.find(addon);
        if (it == hooks_.end())
            kept_[addon] = text;
        else if (it->second.restore)
            it->second.restore(text);
    }
}

std::vector<std::string> AddonSettings::missing() const
{
    std::vector<std::string> out;
    for (const auto& [addon, text] : kept_)
        out.push_back(addon);
    return out;
}

}   // namespace spectra
