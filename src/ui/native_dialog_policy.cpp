#include "ui/native_dialog_policy.hpp"

#include "ui/automation/automation_security.hpp"

#include <spectra/logger.hpp>

#include <atomic>
#include <cstring>

namespace spectra
{

namespace
{

// Seeded from the environment on first use, so every program linking Spectra
// (examples, embedders, the QA agent), not only those that call
// init_native_dialog_policy(), honours SPECTRA_NO_NATIVE_DIALOGS.
std::atomic<bool>& enabled_flag()
{
    static std::atomic<bool> flag{!native_dialogs_disabled_by_env()};
    return flag;
}

}   // namespace

bool native_dialogs_disabled_by_env()
{
    // The same parser as the automation switch: 1/true/yes/on, so "false",
    // "no" or "off" keep the dialogs (QA S1-34).
    return automation_security::env_flag_enabled("SPECTRA_NO_NATIVE_DIALOGS")
           || automation_security::env_flag_enabled("SPECTRA_AUTOMATION");
}

bool native_dialogs_enabled()
{
    return enabled_flag().load(std::memory_order_relaxed);
}

void set_native_dialogs_enabled(bool enabled)
{
    enabled_flag().store(enabled, std::memory_order_relaxed);
}

void init_native_dialog_policy(int& argc, char** argv)
{
    if (native_dialogs_disabled_by_env())
        set_native_dialogs_enabled(false);

    int write_idx = 1;
    for (int read_idx = 1; read_idx < argc; ++read_idx)
    {
        if (std::strcmp(argv[read_idx], "--no-native-dialogs") == 0)
        {
            set_native_dialogs_enabled(false);
            continue;
        }
        argv[write_idx++] = argv[read_idx];
    }
    argc            = write_idx;
    argv[write_idx] = nullptr;

    if (!native_dialogs_enabled())
    {
        SPECTRA_LOG_INFO("app",
                         "Native file dialogs disabled (automation mode — "
                         "SPECTRA_NO_NATIVE_DIALOGS / SPECTRA_AUTOMATION / --no-native-dialogs)");
    }
}

}   // namespace spectra
