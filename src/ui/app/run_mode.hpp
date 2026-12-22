#pragma once

#include <spectra/app.hpp>

#include <cstdlib>

namespace spectra
{

// Whether App::run() works through a backend process (multiproc) rather than
// in this one: when a socket is given by AppConfig::socket_path or the
// SPECTRA_SOCKET environment variable.  The variable does not count for an
// add-on's command line: window processes do not take one.
inline bool runs_through_backend(const AppConfig& config)
{
    if (!config.socket_path.empty())
        return true;
    if (!config.addon_args.empty())
        return false;
    const char* env = std::getenv("SPECTRA_SOCKET");
    return env != nullptr && env[0] != '\0';
}

}   // namespace spectra
