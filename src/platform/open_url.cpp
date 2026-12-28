#include "platform/open_url.hpp"

#include <spectra/logger.hpp>

#include <cstdlib>
#include <thread>

#ifdef __unix__
    #include <sys/types.h>
    #include <unistd.h>
#endif

namespace spectra::platform
{

#ifdef __unix__
namespace
{

void clean_environment()
{
    constexpr const char* vars_to_unset[] = {"LD_LIBRARY_PATH",
                                             "LD_PRELOAD",
                                             "GIO_EXTRA_MODULES",
                                             "GIO_MODULE_DIR",
                                             "GTK_PATH",
                                             "GTK_EXE_PREFIX",
                                             "GTK_DATA_PREFIX",
                                             "GSETTINGS_SCHEMA_DIR",
                                             "GI_TYPELIB_PATH",
                                             "SNAP",
                                             "SNAP_NAME",
                                             "SNAP_REVISION",
                                             "SNAP_ARCH",
                                             "SNAP_INSTANCE_NAME",
                                             "SNAP_USER_DATA",
                                             "SNAP_USER_COMMON",
                                             "SNAP_LIBRARY_PATH"};

    for (const char* var : vars_to_unset)
    {
        unsetenv(var);
    }

    setenv("XDG_DATA_DIRS", "/usr/local/share:/usr/share", 1);
}

}   // namespace
#endif

void open_url(const std::string& url)
{
#if defined(_WIN32)
    std::thread([url]() { std::system(("start \"\" \"" + url + "\"").c_str()); }).detach();
#elif defined(__APPLE__)
    std::thread([url]() { std::system(("open \"" + url + "\"").c_str()); }).detach();
#elif defined(__unix__)
    pid_t pid = fork();
    if (pid == 0)
    {
        clean_environment();
        execlp("xdg-open", "xdg-open", url.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    else if (pid < 0)
    {
        SPECTRA_LOG_ERROR("help", "fork() failed — cannot open browser");
        return;
    }
#else
    SPECTRA_LOG_WARN("help", "Opening a browser is not supported on this platform; see " + url);
    return;
#endif
    SPECTRA_LOG_INFO("help", "Opening in the browser: " + url);
}

}   // namespace spectra::platform
