#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace spectra
{

// File types that plugins open, by extension (lower case, no dot), and
// optionally directories (a ROS 2 bag folder).  Every window's open path
// (File > Open, drag and drop, the start page, the command line) asks these
// before the built-in types.  Process level: lives on the App.
class FileOpenHandlers
{
   public:
    // Returns true when the handler opened the path; false lets the next
    // handler, then the app, try it.
    using Fn = std::function<bool(uint32_t window_id, const std::string& path)>;

    uint64_t add(std::vector<std::string> extensions, bool directories, Fn fn);
    bool     remove(uint64_t id);

    // Offers @p path to the handlers that match it, newest first.
    bool open(uint32_t window_id, const std::string& path) const;
    // True when some handler matches @p path (a directory, or its extension).
    bool handles(const std::string& path) const;

   private:
    struct Entry
    {
        uint64_t                 id = 0;
        std::vector<std::string> extensions;
        bool                     directories = false;
        Fn                       fn;
    };
    bool matches(const Entry& e, const std::string& path, bool is_dir) const;

    std::vector<Entry> entries_;
    uint64_t           next_id_ = 1;
};

}   // namespace spectra
