#pragma once

// csv_follow_host.hpp — CsvFollow in the app: the figures of all its windows, their
// Data panels, and the notifications about files that grew, were written again or
// cannot be read.  One per process, used on the main thread.

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "ui/workspace/csv_follow.hpp"

namespace spectra
{

class FigureRegistry;
class StdinSpool;
struct WindowUIContext;

class CsvFollowHost
{
   public:
    // `windows`: the open windows that have figures.  `wake`: see CsvFollow::Host.
    CsvFollowHost(FigureRegistry&                                figures,
                  std::function<std::vector<WindowUIContext*>()> windows,
                  std::function<void()>                          wake);
    ~CsvFollowHost();
    CsvFollowHost(const CsvFollowHost&)            = delete;
    CsvFollowHost& operator=(const CsvFollowHost&) = delete;

    // Called whenever the main loop runs.  True when the windows have something new to show.
    bool update();

    bool follows(const std::string& path) const { return follow_.follows(path); }
    // The user turns following on or off.
    void choose(const std::string& path, bool on);
    // The user read the file again.
    void read_again(const std::string& path);
    // The text files that the curves of a figure come from; others cannot be followed.
    std::vector<std::string> files_of(const Figure& figure);
    // The ones of a window's figures that are followed, to save with them.
    std::vector<std::string> followed_files(const WindowUIContext& ui);

    // Shows standard input: `open` opens its file once the first rows are there.
    void read_input(std::shared_ptr<StdinSpool>                  input,
                    std::function<void(const std::string& path)> open);

    CsvFollow& files() { return follow_; }

   private:
    void             join_windows();
    bool             is_text(const std::string& path);
    WindowUIContext* window_of(const Figure& figure) const;
    // The windows with a curve of the file, or that list it.
    std::vector<WindowUIContext*> windows_with(const std::string& path);
    void                          tell(const CsvFollowEvent& event);

    FigureRegistry&                                figures_;
    std::function<std::vector<WindowUIContext*>()> windows_;
    CsvFollow                                      follow_;
    bool                                           changed_ = false;   // curves or views
    std::map<std::string, bool>                    text_;              // is_text() by path
    std::shared_ptr<StdinSpool>                    input_;
    std::function<void(const std::string&)>        open_input_;   // null once it is open
};

}   // namespace spectra
