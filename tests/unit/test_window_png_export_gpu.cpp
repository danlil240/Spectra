// service_window_exports(): PNG requests are written by the offscreen figure
// render.  Kept apart from test_window_png_export.cpp because it creates a
// render device (label "gpu").

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/fwd.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>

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

// The way a window does it: the image shows the figure as it was at the
// request, whatever happens to the figure while it is rendered.
TEST_F(ServiceWindowExportsGpu, AnImageIsRenderedInTheBackground)
{
    spectra::FigureRegistry registry;
    const auto              id = add_figure(registry, "figure");
    ASSERT_TRUE(registry.get(id)->save_png((dir_ / "background.png").string()));

    spectra::WindowPngExport png;
    bool                     woken = false;
    png.render_offscreen(*registry.get(id), id, nullptr, nullptr, [&]() { woken = true; });
    EXPECT_TRUE(registry.get(id)->export_req_.png_path.empty());
    if (png.finish_offscreen(registry) == 1)
    {
        EXPECT_TRUE(written_offscreen(*registry.get(id), dir_ / "background.png"));
    }
    else
    {
        // No render device: the figure waits for a window screenshot.
        EXPECT_FALSE(registry.get(id)->export_req_.png_path.empty());
        EXPECT_TRUE(registry.get(id)->export_req_.png_window_capture);
    }
    EXPECT_TRUE(woken);
}

// The copy shares the samples with the figure, which goes on changing them while
// the image is rendered.
TEST_F(ServiceWindowExportsGpu, AnImageShowsTheValuesOfTheMomentItWasAskedFor)
{
    spectra::FigureRegistry registry;
    const auto              id = registry.register_figure(
        std::make_unique<spectra::Figure>(spectra::FigureConfig{.width = 480, .height = 360}));
    auto& fig = *registry.get(id);

    const std::vector<float> ramp{0.0f, 1.0f, 2.0f, 3.0f};
    const std::vector<float> zeros(4, 0.0f);
    std::vector<float>       pixels(64 * 64);
    for (size_t i = 0; i < pixels.size(); ++i)
        pixels[i] = static_cast<float>(i % 64);
    auto& line_axes    = fig.subplot(2, 2, 1);
    auto& line         = line_axes.line(ramp, ramp);
    auto& scatter_axes = fig.subplot(2, 2, 2);
    auto& scatter      = scatter_axes.scatter(ramp, ramp);
    auto& image        = fig.subplot(2, 2, 3).imshow(pixels, 64, 64);
    auto& space        = fig.subplot3d(2, 2, 4);
    auto& path         = space.line3d(ramp, ramp, ramp);
    for (auto* ax : {&line_axes, &scatter_axes})
    {
        ax->xlim(0.0, 4.0);
        ax->ylim(0.0, 4.0);
    }
    space.xlim(0.0, 4.0);
    space.ylim(0.0, 4.0);
    space.zlim(0.0, 4.0);
    image.colormap_range(0.0f, 64.0f);

    spectra::WindowPngExport png;
    const auto               ask = [&](const char* name)
    {
        fig.save_png((dir_ / name).string());
        png.render_offscreen(fig, id, nullptr, nullptr, {});
    };
    ask("alone.png");
    if (png.finish_offscreen(registry) != 1)
        GTEST_SKIP() << "no render device";

    ask("moment.png");
    line.append(4.0f, 0.0f);
    line.set_y(std::vector<float>(5, 2.0f));
    scatter.set_y(zeros);
    image.set_data(std::vector<float>(pixels.size(), 1.0f), 64, 64);
    path.set_y(zeros);
    ask("changed.png");
    EXPECT_EQ(png.finish_offscreen(registry), 2u);

    const std::string alone = slurp(dir_ / "alone.png");
    ASSERT_FALSE(alone.empty());
    EXPECT_TRUE(slurp(dir_ / "moment.png") == alone);
    EXPECT_FALSE(slurp(dir_ / "changed.png") == alone);
}

// Nobody is left to ask for a window screenshot: the program is told.
TEST_F(ServiceWindowExportsGpu, AnImageThatCannotBeWrittenIsReported)
{
    spectra::FigureRegistry registry;
    const auto              id   = add_figure(registry, "figure");
    const fs::path          gone = dir_ / "gone";
    fs::create_directories(gone);
    const std::string path = (gone / "image.png").string();
    ASSERT_TRUE(registry.get(id)->save_png(path));
    fs::remove_all(gone);
    {
        std::ofstream in_the_way(gone);   // so that the folder is not made again
        in_the_way << "a file";
    }

    spectra::WindowPngExport png;
    png.render_offscreen(*registry.get(id), id, nullptr, nullptr, {});
    registry.unregister_figure(id);
    EXPECT_EQ(png.finish_offscreen(registry), 0u);
    EXPECT_EQ(png.failed_saves(), std::vector<std::string>{path});
}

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
