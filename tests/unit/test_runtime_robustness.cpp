// Runtime robustness tests that need no GPU: export request validation,
// README easy-API snippet compilation, IPC socket directory / path handling.

#include <gtest/gtest.h>

#include <spectra/easy.hpp>
#include <spectra/figure.hpp>

#include "env_guard.hpp"
#include "ipc/transport.hpp"

#include <chrono>
#include <filesystem>
#include <string>

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
// clang-format off
    #include <windows.h>
    #include <aclapi.h>
    #include <sddl.h>
// clang-format on
#else
    #include <sys/stat.h>
    #include <unistd.h>
#endif

namespace fs = std::filesystem;
using spectra::test::EnvGuard;

namespace
{

fs::path make_temp_dir(const std::string& tag)
{
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path   dir =
        fs::temp_directory_path() / ("spectra_robust_" + tag + "_" + std::to_string(stamp));
    fs::create_directories(dir);
    return dir;
}

// ── README "5-Second Demo" snippet ──────────────────────────────────────────
// Compiled (never executed: calling it would create the global App and need
// a GPU) to guarantee the documented braced-list form stays valid C++20.
[[maybe_unused]] void readme_first_example()
{
    spectra::plot({0.f, 1.f, 2.f, 3.f, 4.f}, {0.f, 1.f, 0.5f, 1.5f, 2.f}, "c-o");
    spectra::title("Hello Spectra");
    // spectra::show();  -- intentionally not called

    // Other braced-list entry points.
    spectra::scatter({1.f, 2.f}, {3.f, 4.f});
    spectra::bar({1.f, 2.f}, {3.f, 4.f});
    spectra::histogram({1.f, 2.f, 2.f, 3.f}, 3);
    spectra::plot3({0.f, 1.f}, {0.f, 1.f}, {0.f, 1.f});
    spectra::scatter3({0.f, 1.f}, {0.f, 1.f}, {0.f, 1.f});

    // Existing span-based call sites must remain unambiguous.
    std::vector<float> x{0.f, 1.f}, y{1.f, 2.f};
    spectra::plot(x, y);
    spectra::plot(x, y, "r--");
    spectra::scatter(x, y);
    spectra::histogram(x);
    [[maybe_unused]] bool queued = spectra::save_png("out.png");
}

}   // namespace

// The same calls as constraints, so a regression fails at compile time with a
// clear message even if the function above were optimized away.
static_assert(requires { spectra::plot({0.f, 1.f}, {0.f, 1.f}, "c-o"); });
static_assert(requires { spectra::plot({0.f, 1.f}, {0.f, 1.f}); });
static_assert(requires { spectra::scatter({0.f, 1.f}, {0.f, 1.f}); });

// ── Figure export validation ────────────────────────────────────────────────

TEST(FigureExport, SavePngRejectsMissingDirectory)
{
    spectra::Figure fig;
    const auto      bogus = fs::temp_directory_path() / "spectra_no_such_dir_xyz" / "a" / "b.png";
    EXPECT_FALSE(fig.save_png(bogus.string()));
    EXPECT_TRUE(fig.export_req_.png_path.empty());
    EXPECT_FALSE(fig.save_png(bogus.string(), 640, 480));
    EXPECT_TRUE(fig.export_req_.png_path.empty());
}

TEST(FigureExport, SavePngRejectsEmptyPathAndDirectory)
{
    spectra::Figure fig;
    EXPECT_FALSE(fig.save_png(""));
    EXPECT_FALSE(fig.save_png(fs::temp_directory_path().string()));
    EXPECT_TRUE(fig.export_req_.png_path.empty());
}

TEST(FigureExport, SaveRejectsNameOfAnotherFormat)
{
    // "plot.jpg" given to save_png() would be PNG bytes under a .jpg name.
    const std::string dir = fs::temp_directory_path().string();
    spectra::Figure   fig;
    EXPECT_FALSE(fig.save_png(dir + "/spectra_ext_test.jpg"));
    EXPECT_FALSE(fig.save_png(dir + "/spectra_ext_test.JPEG"));
    EXPECT_FALSE(fig.save_png(dir + "/spectra_ext_test.svg"));
    EXPECT_TRUE(fig.export_req_.png_path.empty());
    EXPECT_FALSE(fig.save_svg(dir + "/spectra_ext_test.png"));
    EXPECT_TRUE(fig.export_req_.svg_path.empty());
    EXPECT_FALSE(fig.save_pdf(dir + "/spectra_ext_test.svg"));
    EXPECT_TRUE(fig.export_req_.pdf_path.empty());
    // The right extension in any case, no extension and unknown ones are fine.
    EXPECT_TRUE(fig.save_png(dir + "/spectra_ext_test.PNG"));
    EXPECT_TRUE(fig.save_png(dir + "/spectra_ext_test"));
    EXPECT_TRUE(fig.save_png(dir + "/spectra_ext_test.tmp"));
}

TEST(FigureExport, SecondSaveIsQueuedNotDropped)
{
    const std::string dir = fs::temp_directory_path().string();
    spectra::Figure   fig;
    ASSERT_TRUE(fig.save_png(dir + "/spectra_q_a.png"));
    ASSERT_TRUE(fig.save_png(dir + "/spectra_q_b.png", 320, 200));
    ASSERT_TRUE(fig.save_svg(dir + "/spectra_q_a.svg"));
    ASSERT_TRUE(fig.save_png(dir + "/spectra_q_a.png"));   // same file again: no new request
    EXPECT_EQ(fig.export_req_.png_path, dir + "/spectra_q_a.png");
    EXPECT_EQ(fig.export_req_.svg_path, dir + "/spectra_q_a.svg");
    ASSERT_EQ(fig.queued_exports_.size(), 1u);
    EXPECT_EQ(fig.queued_exports_[0].png_path, dir + "/spectra_q_b.png");
    EXPECT_EQ(fig.queued_exports_[0].png_width, 320u);

    // Nothing is promoted while a request is still waiting.
    EXPECT_FALSE(fig.promote_queued_export());
    // Written: the next one takes its place.
    EXPECT_TRUE(fig.advance_export_queue());
    EXPECT_EQ(fig.export_req_.png_path, dir + "/spectra_q_b.png");
    EXPECT_TRUE(fig.export_req_.svg_path.empty());
    EXPECT_TRUE(fig.queued_exports_.empty());
    EXPECT_FALSE(fig.advance_export_queue());
    EXPECT_TRUE(fig.export_req_.png_path.empty());
}

TEST(FigureExport, SaveSvgRejectsMissingDirectory)
{
    spectra::Figure fig;
    EXPECT_FALSE(fig.save_svg("/nonexistent_spectra_dir/plot.svg"));
    EXPECT_TRUE(fig.export_req_.svg_path.empty());
}

#ifndef _WIN32
TEST(FigureExport, SavePngRejectsUnwritableDirectory)
{
    if (::geteuid() == 0)
        GTEST_SKIP() << "root bypasses directory permissions";
    auto dir = make_temp_dir("ro");
    fs::permissions(dir, fs::perms::owner_read | fs::perms::owner_exec);
    spectra::Figure fig;
    EXPECT_FALSE(fig.save_png((dir / "x.png").string()));
    fs::permissions(dir, fs::perms::owner_all);
    fs::remove_all(dir);
}
#endif

TEST(FigureExport, SaveAcceptsWritableDirectory)
{
    auto            dir = make_temp_dir("ok");
    spectra::Figure fig;
    const auto      png = (dir / "x.png").string();
    const auto      svg = (dir / "x.svg").string();
    EXPECT_TRUE(fig.save_png(png, 320, 200));
    EXPECT_EQ(fig.export_req_.png_path, png);
    EXPECT_EQ(fig.export_req_.png_width, 320u);
    EXPECT_TRUE(fig.save_svg(svg));
    EXPECT_EQ(fig.export_req_.svg_path, svg);
    fs::remove_all(dir);
}

// ── IPC runtime directory / socket paths ────────────────────────────────────

#ifndef _WIN32
TEST(IpcPaths, RuntimeDirPrefersXdgRuntimeDir)
{
    EnvGuard xdg("XDG_RUNTIME_DIR");
    xdg.set("/run/user/12345");
    EXPECT_EQ(spectra::ipc::runtime_dir(), "/run/user/12345");
    EXPECT_EQ(spectra::ipc::default_socket_path().rfind("/run/user/12345/spectra-", 0), 0u);
}

TEST(IpcPaths, OverlongXdgRuntimeDirFallsBackToTempDirectory)
{
    EnvGuard          xdg("XDG_RUNTIME_DIR");
    const std::string long_dir = "/" + std::string(spectra::ipc::max_socket_path_length(), 'd');
    xdg.set(long_dir);
    EXPECT_NE(spectra::ipc::runtime_dir(), long_dir);
    EXPECT_LE(spectra::ipc::default_socket_path().size(), spectra::ipc::max_socket_path_length());
}
#endif

TEST(IpcPaths, RuntimeDirFallsBackToTempDirectory)
{
    EnvGuard xdg("XDG_RUNTIME_DIR");
    xdg.unset();
    std::string expected = fs::temp_directory_path().string();
    while (expected.size() > 1 && (expected.back() == '/' || expected.back() == '\\'))
        expected.pop_back();
#ifdef _WIN32
    expected += "/spectra";
#endif
    EXPECT_EQ(spectra::ipc::runtime_dir(), expected);
}

TEST(IpcPaths, ServerRejectsOverlongSocketPath)
{
    const size_t max_len = spectra::ipc::max_socket_path_length();
    ASSERT_GT(max_len, 0u);
    std::string path = fs::temp_directory_path().string() + "/" + std::string(max_len, 'x');
    spectra::ipc::Server server;
    EXPECT_FALSE(server.listen(path));
    EXPECT_EQ(spectra::ipc::Client::connect(path), nullptr);
}

#ifdef _WIN32
// The access list of a file and who made it, without the account's own SID.
std::string access_of(const fs::path& path)
{
    HANDLE h = ::CreateFileW(path.c_str(),
                             READ_CONTROL,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr,
                             OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
                             nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return "cannot open";
    PSECURITY_DESCRIPTOR sd = nullptr;
    ::GetSecurityInfo(h,
                      SE_FILE_OBJECT,
                      DACL_SECURITY_INFORMATION,
                      nullptr,
                      nullptr,
                      nullptr,
                      nullptr,
                      &sd);
    ::CloseHandle(h);
    LPSTR text = nullptr;
    ::ConvertSecurityDescriptorToStringSecurityDescriptorA(sd,
                                                           SDDL_REVISION_1,
                                                           DACL_SECURITY_INFORMATION,
                                                           &text,
                                                           nullptr);
    std::string out = text ? text : "";
    ::LocalFree(text);
    ::LocalFree(sd);

    HANDLE token = nullptr;
    ::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token);
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD                    size = 0;
    ::GetTokenInformation(token, TokenUser, user, sizeof(user), &size);
    ::CloseHandle(token);
    LPSTR sid = nullptr;
    ::ConvertSidToStringSidA(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, &sid);
    const std::string own = sid ? sid : "?";
    ::LocalFree(sid);
    // The built-in administrator is written "LA".
    for (const std::string& name : {own, std::string("LA")})
        if (const size_t at = out.find(";;;" + name + ")"); at != std::string::npos)
            out.replace(at + 3, name.size(), "me");
    return out;
}

TEST(IpcPaths, SocketIsOwnerOnly)
{
    auto                 dir  = make_temp_dir("sock");
    const std::string    path = (dir / "s.sock").string();
    spectra::ipc::Server server;
    ASSERT_TRUE(server.listen(path));
    // One entry, for this account, and none taken over from the directory.
    EXPECT_EQ(access_of(path), "D:PAI(A;;FA;;;me)");
    EXPECT_NE(spectra::ipc::Client::connect(path), nullptr);
    server.close();
    fs::remove_all(dir);
}

TEST(IpcPaths, ServerMakesTheRuntimeDirectory)
{
    const fs::path base = make_temp_dir("dir");
    EnvGuard       tmp("TMP");
    tmp.set(base.string());
    ASSERT_EQ(spectra::ipc::runtime_dir(), base.string() + "/spectra");
    EXPECT_FALSE(fs::exists(base / "spectra"));

    spectra::ipc::Server server;
    ASSERT_TRUE(server.listen(spectra::ipc::default_socket_path()));
    EXPECT_NE(spectra::ipc::Client::connect(spectra::ipc::default_socket_path()), nullptr);
    server.close();
    fs::remove_all(base);
}
#else
TEST(IpcPaths, SocketIsOwnerOnly)
{
    auto dir = make_temp_dir("sock");
    // Keep the path short (sun_path is ~104-108 bytes).
    std::string path = (dir / "s.sock").string();
    if (path.size() > spectra::ipc::max_socket_path_length())
        GTEST_SKIP() << "temp dir path too long for a Unix socket";

    spectra::ipc::Server server;
    ASSERT_TRUE(server.listen(path));
    struct stat st
    {
    };
    ASSERT_EQ(::lstat(path.c_str(), &st), 0);
    EXPECT_TRUE(S_ISSOCK(st.st_mode));
    EXPECT_EQ(st.st_mode & 077, 0u) << std::oct << st.st_mode;
    server.close();
    fs::remove_all(dir);
}
#endif
