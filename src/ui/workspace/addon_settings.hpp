#pragma once

// addon_settings.hpp — what add-ons (native plugins) store in a window's file:
// one text per add-on, under the add-on's name (WorkspaceData::addon_settings).
//
// An add-on registers how to save and restore its settings when it is attached
// to the window.  Settings of an add-on that is not there (not installed, or
// switched off) are kept as they are and saved again; it gets them when it is
// attached later.

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace spectra
{

class AddonSettings
{
   public:
    using Map = std::map<std::string, std::string>;   // add-on name -> its text
    // Where the settings go: a layout is made to be given to others.
    enum class Target
    {
        File,     // the user's own file (File > Save, autosave)
        Layout,   // no personal details: paths, hosts, devices
    };
    // The add-on's settings now; "" stores nothing.
    using SaveFn = std::function<std::string(Target)>;
    // Text an earlier SaveFn returned, maybe by another version of the add-on.
    using RestoreFn = std::function<void(const std::string&)>;

    // Calls @p restore at once when settings for @p addon are waiting.
    void add(const std::string& addon, SaveFn save, RestoreFn restore);
    // Keeps what the add-on would save now.  Unknown names are ignored.
    void remove(const std::string& addon);

    // Everything to write.  Settings kept for a missing add-on go into files
    // only: what they contain is not known here.
    Map capture(Target target) const;
    // The window was filled from a file: hands each add-on its settings and
    // keeps the rest, in place of those kept before.  An add-on the file does
    // not name keeps its current settings.
    void restore(const Map& settings);
    // Add-ons with settings here that are not attached.
    std::vector<std::string> missing() const;

   private:
    struct Hooks
    {
        SaveFn    save;
        RestoreFn restore;
    };
    std::map<std::string, Hooks> hooks_;
    Map                          kept_;
};

}   // namespace spectra
