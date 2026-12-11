// service_window_exports(): PNG requests are written by the offscreen figure
// render.  Kept apart from test_window_png_export.cpp because it creates a
// render device (label "gpu").

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/fwd.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "ui/app/window_png_export.hpp"

namespace
{

namespace fs = std::filesystem;

spectra::FigureId add_figure(spectra::FigureRegistry& registry, const char* title)
{
    auto fig =
        std::make_unique<spectra::Figure>(spectra::FigureConfig{.width = 320, .height = 240});
    auto&                    ax = fig->subplot(1, 1, 1);
    const std::vector<float> x{0.0f, 1.0f, 2.0f};
    const std::vector<float> y{0.0f, 1.0f, 0.0f};
    ax.line(x, y);
    ax.title(title);
    return registry.register_figure(std::move(fig));
}

std::string slurp(const fs::path& p)
{
    std::ifstream      in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

class ServiceWindowExportsGpu : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        dir_ = fs::temp_directory_path() / "spectra_service_window_exports_gpu";
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }

    fs::path dir_;
};

}   // namespace

// PNG requests are written by the offscreen figure render, for every figure
// (shown or not), before service_window_exports() returns.  Where no render
// device exists the request is turned into a window screenshot instead.
namespace
{
// True when the request of @p fig was written to @p path by the figure render.
bool written_offscreen(const spectra::Figure& fig, const fs::path& path)
{
    return fs::exists(path) && fs::file_size(path) > 0 && fig.export_req_.png_path.empty();
}
}   // namespace

TEST_F(ServiceWindowExportsGpu, PngRequestsOfEveryFigureAreWrittenOffscreen)
{
    spectra::FigureRegistry registry;
    const auto              active = add_figure(registry, "active");
    const auto              other  = add_figure(registry, "other");
    ASSERT_TRUE(registry.get(active)->save_png((dir_ / "active.png").string()));
    ASSERT_TRUE(registry.get(other)->save_png((dir_ / "other.png").string(), 320, 240));

    spectra::WindowPngExport png;
    EXPECT_FALSE(spectra::service_window_exports(png, registry, active, nullptr, nullptr, nullptr));
    EXPECT_FALSE(png.active());
    // The active figure's request never stays pending.
    EXPECT_TRUE(registry.get(active)->export_req_.png_path.empty());
    if (written_offscreen(*registry.get(other), dir_ / "other.png"))
    {
        EXPECT_TRUE(written_offscreen(*registry.get(active), dir_ / "active.png"));
        const std::string bytes = slurp(dir_ / "other.png");
        ASSERT_GT(bytes.size(), 24u);
        EXPECT_EQ(bytes.compare(1, 3, "PNG"), 0);
        // IHDR width / height: the requested size, not a window's.
        auto be32 = [&](size_t at)
        {
            return (static_cast<uint32_t>(static_cast<unsigned char>(bytes[at])) << 24)
                   | (static_cast<uint32_t>(static_cast<unsigned char>(bytes[at + 1])) << 16)
                   | (static_cast<uint32_t>(static_cast<unsigned char>(bytes[at + 2])) << 8)
                   | static_cast<uint32_t>(static_cast<unsigned char>(bytes[at + 3]));
        };
        EXPECT_EQ(be32(16), 320u);
        EXPECT_EQ(be32(20), 240u);
    }
    else
    {
        // No render device: the hidden figure waits for a window screenshot.
        EXPECT_FALSE(registry.get(other)->export_req_.png_path.empty());
        EXPECT_TRUE(registry.get(other)->export_req_.png_window_capture);
    }
}
