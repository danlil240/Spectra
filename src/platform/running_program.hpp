#pragma once

#include <filesystem>

namespace spectra::platform
{

// The program this process runs, links resolved.  Empty when it is not known.
std::filesystem::path running_program();

}   // namespace spectra::platform
