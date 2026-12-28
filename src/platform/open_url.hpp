#pragma once

#include <string>

namespace spectra::platform
{

// Opens @p url in the browser of the user.  It goes through a shell on Windows
// and macOS: only for links that Spectra makes itself.
void open_url(const std::string& url);

}   // namespace spectra::platform
