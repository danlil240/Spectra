#ifdef _WIN32

    #include "win32_process.hpp"

    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
    // After windows.h.
    #include <shobjidl.h>

    #include <algorithm>
    #include <cstddef>
    #include <spectra/logger.hpp>
    #include <vector>

    #include "core/utf8_path.hpp"

namespace spectra::platform
{

std::filesystem::path program_directory()
{
    std::wstring self(32768, L'\0');
    self.resize(::GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    return std::filesystem::path(self).parent_path();
}

std::filesystem::path find_on_path(const std::wstring& name)
{
    std::wstring path(::GetEnvironmentVariableW(L"PATH", nullptr, 0), L'\0');
    path.resize(::GetEnvironmentVariableW(L"PATH", path.data(), static_cast<DWORD>(path.size())));
    if (path.empty())
        return {};
    // With the directories given, it does not look in the current one.
    std::wstring found(32768, L'\0');
    found.resize(::SearchPathW(path.c_str(),
                               name.c_str(),
                               nullptr,
                               static_cast<DWORD>(found.size()),
                               found.data(),
                               nullptr));
    return found;
}

std::wstring quoted_argument(const std::wstring& arg)
{
    std::wstring out         = L"\"";
    size_t       backslashes = 0;
    for (const wchar_t c : arg)
    {
        // Backslashes are only special before a quote.
        if (c == L'"')
            out.append(backslashes + 1, L'\\');
        backslashes = c == L'\\' ? backslashes + 1 : 0;
        out += c;
    }
    out.append(backslashes, L'\\');
    return out + L'"';
}

void set_taskbar_identity(const std::string& id)
{
    ::SetCurrentProcessExplicitAppUserModelID(path_from_utf8(id).c_str());
}

ChildProcess start_program(const std::filesystem::path& program, std::span<const std::string> args)
{
    std::wstring command = quoted_argument(program.wstring());
    for (const std::string& arg : args)
        command += L' ' + quoted_argument(path_from_utf8(arg).wstring());

    // Only stdout and stderr: files the C runtime opens can be inherited too,
    // and nobody could delete them while the child runs.
    std::vector<HANDLE> inherited;
    const auto          std_handle = [&inherited](DWORD which) -> HANDLE
    {
        HANDLE h = ::GetStdHandle(which);
        if (h == nullptr || h == INVALID_HANDLE_VALUE
            || !::SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT))
            return nullptr;
        if (std::find(inherited.begin(), inherited.end(), h) == inherited.end())
            inherited.push_back(h);
        return h;
    };

    STARTUPINFOEXW si{};
    si.StartupInfo.cb         = sizeof(si);
    si.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdOutput = std_handle(STD_OUTPUT_HANDLE);
    si.StartupInfo.hStdError  = std_handle(STD_ERROR_HANDLE);

    SIZE_T size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<std::byte> storage(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!::InitializeProcThreadAttributeList(attributes, 1, 0, &size))
    {
        SPECTRA_LOG_ERROR("process",
                          "Cannot start {}: {}",
                          path_to_utf8(program),
                          ::GetLastError());
        return {};
    }
    if (!inherited.empty()
        && !::UpdateProcThreadAttribute(attributes,
                                        0,
                                        PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                        inherited.data(),
                                        inherited.size() * sizeof(HANDLE),
                                        nullptr,
                                        nullptr))
        inherited.clear();
    si.lpAttributeList = attributes;

    PROCESS_INFORMATION pi{};
    // CREATE_NO_WINDOW: a console program started from one without a console
    // would open a console window.
    const BOOL  started = ::CreateProcessW(program.c_str(),
                                          command.data(),
                                          nullptr,
                                          nullptr,
                                          inherited.empty() ? FALSE : TRUE,
                                          CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                                          nullptr,
                                          nullptr,
                                          &si.StartupInfo,
                                          &pi);
    const DWORD error   = started ? ERROR_SUCCESS : ::GetLastError();
    ::DeleteProcThreadAttributeList(attributes);
    if (!started)
    {
        SPECTRA_LOG_ERROR("process", "Cannot start {}: {}", path_to_utf8(program), error);
        return {};
    }
    ::CloseHandle(pi.hThread);
    return {static_cast<int>(pi.dwProcessId),
            std::shared_ptr<void>(pi.hProcess, [](void* h) { ::CloseHandle(h); })};
}

bool has_ended(const ChildProcess& child)
{
    return ::WaitForSingleObject(child.handle.get(), 0) == WAIT_OBJECT_0;
}

int wait_for_exit(const ChildProcess& child)
{
    DWORD code = 1;
    ::WaitForSingleObject(child.handle.get(), INFINITE);
    ::GetExitCodeProcess(child.handle.get(), &code);
    return static_cast<int>(code);
}

void end_program(const ChildProcess& child)
{
    ::TerminateProcess(child.handle.get(), 1);
}

}   // namespace spectra::platform

#endif   // _WIN32
