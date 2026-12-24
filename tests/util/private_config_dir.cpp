// Linked into every GoogleTest program of tests/CMakeLists.txt.  Before main()
// it points SPECTRA_CONFIG_DIR (src/core/config_paths.hpp) at a new, empty
// folder, and it removes the folder at the end.  So no test reads or writes
// the settings of the person who runs it, whether ctest starts it or not, and
// no two runs share a folder.  A SPECTRA_CONFIG_DIR that is already set is
// replaced too: it may be the folder that person works with.

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <gtest/gtest.h>
#include <random>
#include <string>
#include <system_error>
#ifndef _WIN32
    #include <unistd.h>
#endif

#include "env_guard.hpp"

namespace
{

namespace fs = std::filesystem;

class PrivateConfigDir
{
   public:
    PrivateConfigDir()
    {
        std::random_device random;
        std::error_code    ec;
        const fs::path     temp = fs::temp_directory_path(ec);
        for (int i = 0; i < 100 && !ec && dir_.empty(); ++i)
        {
            const fs::path dir = temp / ("spectra_test_config_" + std::to_string(random()));
            // False when the folder exists already: another program's.
            if (fs::create_directory(dir, ec))
                dir_ = dir;
        }
        if (dir_.empty())
        {
            std::fprintf(stderr,
                         "No private settings folder for this test in the temporary folder: %s\n",
                         ec.message().c_str());
            std::abort();
        }
        spectra::test::set_env("SPECTRA_CONFIG_DIR", dir_.string().c_str());
    }
    ~PrivateConfigDir() { remove(); }
    PrivateConfigDir(const PrivateConfigDir&)            = delete;
    PrivateConfigDir& operator=(const PrivateConfigDir&) = delete;

    void remove()
    {
#ifndef _WIN32
        // Not from a forked child that ends before the test does.
        if (::getpid() != owner_)
            return;
#endif
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

   private:
    fs::path dir_;
#ifndef _WIN32
    pid_t owner_ = ::getpid();
#endif
};

PrivateConfigDir private_config_dir;

// The golden image tests and test_multi_window leave through _exit(), which
// destroys nothing.
class RemoveAtProgramEnd : public ::testing::EmptyTestEventListener
{
    void OnTestProgramEnd(const ::testing::UnitTest&) override { private_config_dir.remove(); }
};

[[maybe_unused]] const bool remove_at_program_end = []
{
    ::testing::UnitTest::GetInstance()->listeners().Append(new RemoveAtProgramEnd);
    return true;
}();

}   // namespace
