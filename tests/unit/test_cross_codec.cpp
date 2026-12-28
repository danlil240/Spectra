#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include <spectra/series3d.hpp>

#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/message.hpp"

using namespace spectra::ipc;
namespace fs = std::filesystem;

// ─── Helpers ─────────────────────────────────────────────────────────────────

static std::string cross_dir()
{
    const char* env = std::getenv("SPECTRA_CROSS_DIR");
    if (env && *env)
        return env;
    return "/tmp/spectra_cross";
}

static std::vector<uint8_t> read_bin(const std::string& name)
{
    auto          path = fs::path(cross_dir()) / name;
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return {};
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

static void write_bin(const std::string& name, const std::vector<uint8_t>& data)
{
    auto dir = fs::path(cross_dir());
    fs::create_directories(dir);
    auto          path = dir / name;
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

// ─── Phase 1: C++ writes payloads for Python to decode ───────────────────────

class CrossCodecCppWrite : public ::testing::Test
{
   protected:
    void SetUp() override { fs::create_directories(cross_dir()); }
};

TEST_F(CrossCodecCppWrite, WriteHello)
{
    HelloPayload hp;
    hp.protocol_major = PROTOCOL_MAJOR;
    hp.protocol_minor = PROTOCOL_MINOR;
    hp.agent_build    = "test-cross-cpp";
    hp.capabilities   = 0;
    hp.client_type    = "agent";
    write_bin("cpp_hello.bin", encode_hello(hp));
}

TEST_F(CrossCodecCppWrite, WriteRespFigureCreated)
{
    RespFigureCreatedPayload rp;
    rp.request_id = 7;
    rp.figure_id  = 42;
    write_bin("cpp_resp_figure_created.bin", encode_resp_figure_created(rp));
}

TEST_F(CrossCodecCppWrite, WriteRespAxesCreated)
{
    RespAxesCreatedPayload rp;
    rp.request_id = 8;
    rp.axes_index = 3;
    write_bin("cpp_resp_axes_created.bin", encode_resp_axes_created(rp));
}

TEST_F(CrossCodecCppWrite, WriteRespSeriesAdded)
{
    RespSeriesAddedPayload rp;
    rp.request_id   = 9;
    rp.series_index = 5;
    write_bin("cpp_resp_series_added.bin", encode_resp_series_added(rp));
}

TEST_F(CrossCodecCppWrite, WriteRespErr)
{
    RespErrPayload rp;
    rp.request_id = 10;
    rp.code       = 404;
    rp.message    = "Figure not found";
    write_bin("cpp_resp_err.bin", encode_resp_err(rp));
}

TEST_F(CrossCodecCppWrite, WriteRespFigureList)
{
    RespFigureListPayload rp;
    rp.request_id = 11;
    rp.figure_ids = {100, 200, 300};
    write_bin("cpp_resp_figure_list.bin", encode_resp_figure_list(rp));
}

TEST_F(CrossCodecCppWrite, WriteWelcome)
{
    WelcomePayload wp;
    wp.session_id   = 12345;
    wp.window_id    = 0;
    wp.process_id   = 67890;
    wp.heartbeat_ms = 5000;
    wp.mode         = "multiproc";
    write_bin("cpp_welcome.bin", encode_welcome(wp));
}

TEST_F(CrossCodecCppWrite, WriteReqCreateFigure)
{
    ReqCreateFigurePayload rp;
    rp.title  = "Cross Test";
    rp.width  = 1024;
    rp.height = 768;
    write_bin("cpp_req_create_figure.bin", encode_req_create_figure(rp));
}

// ─── Phase 2: C++ reads Python-encoded payloads ──────────────────────────────

class CrossCodecCppRead : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        // Skip if Python hasn't written the files yet
        if (!fs::exists(fs::path(cross_dir()) / "hello.bin"))
            GTEST_SKIP() << "Python payloads not found in " << cross_dir()
                         << ". Run: python tests/test_cross_codec.py --write " << cross_dir();
    }
};

TEST_F(CrossCodecCppRead, DecodeHello)
{
    auto data = read_bin("hello.bin");
    ASSERT_FALSE(data.empty());
    auto hello = decode_hello(data);
    ASSERT_TRUE(hello.has_value());
    EXPECT_EQ(hello->client_type, "python");
    EXPECT_EQ(hello->agent_build, "test-cross-1.0");
    EXPECT_EQ(hello->protocol_major, PROTOCOL_MAJOR);
    EXPECT_EQ(hello->protocol_minor, PROTOCOL_MINOR);
}

TEST_F(CrossCodecCppRead, DecodeReqCreateFigure)
{
    auto data = read_bin("req_create_figure.bin");
    ASSERT_FALSE(data.empty());
    auto req = decode_req_create_figure(data);
    ASSERT_TRUE(req.has_value());
    EXPECT_EQ(req->title, "Cross Test");
    EXPECT_EQ(req->width, 1024u);
    EXPECT_EQ(req->height, 768u);
}

TEST_F(CrossCodecCppRead, DecodeReqCreateAxes)
{
    auto data = read_bin("req_create_axes.bin");
    ASSERT_FALSE(data.empty());
    auto req = decode_req_create_axes(data);
    ASSERT_TRUE(req.has_value());
    EXPECT_EQ(req->figure_id, 42u);
    EXPECT_EQ(req->grid_rows, 2);
    EXPECT_EQ(req->grid_cols, 3);
    EXPECT_EQ(req->grid_index, 5);
}

TEST_F(CrossCodecCppRead, DecodeReqAddSeries)
{
    auto data = read_bin("req_add_series.bin");
    ASSERT_FALSE(data.empty());
    auto req = decode_req_add_series(data);
    ASSERT_TRUE(req.has_value());
    EXPECT_EQ(req->figure_id, 42u);
    EXPECT_EQ(req->axes_index, 0u);
    EXPECT_EQ(req->series_type, "line");
    EXPECT_EQ(req->label, "cross-data");
}

TEST_F(CrossCodecCppRead, DecodeReqShow)
{
    auto data = read_bin("req_show.bin");
    ASSERT_FALSE(data.empty());
    auto req = decode_req_show(data);
    ASSERT_TRUE(req.has_value());
    EXPECT_EQ(req->figure_id, 42u);
}

TEST_F(CrossCodecCppRead, DecodeReqExportFigure)
{
    auto data = read_bin("req_export_figure.bin");
    if (data.empty())
        GTEST_SKIP() << "req_export_figure.bin not written (older Python payload set)";
    auto req = decode_req_export_figure(data);
    ASSERT_TRUE(req.has_value());
    EXPECT_EQ(req->figure_id, 42u);
    EXPECT_EQ(req->path, "/tmp/cross/plot.svg");
    EXPECT_EQ(req->format, "svg");
    EXPECT_EQ(req->width, 640u);
    EXPECT_EQ(req->height, 480u);
    EXPECT_EQ(req->theme, "light");
    EXPECT_FALSE(req->transparent);
    EXPECT_TRUE(req->vectors_only);
    EXPECT_TRUE(req->embed_font);
}

// Series samples (SeriesData): doubles of 3D series.
TEST_F(CrossCodecCppRead, ReadSamplesOf3DSeries)
{
    const auto line = read_bin("samples_line3d.bin");
    ASSERT_FALSE(line.empty());
    spectra::LineSeries3D l;
    ASSERT_TRUE(spectra::doc::client_samples_ok(line));
    ASSERT_TRUE(spectra::doc::apply_samples(line, l));
    ASSERT_EQ(l.point_count(), 2u);
    EXPECT_EQ(l.y_samples()[1], 5250000.02);
    EXPECT_EQ(l.z_samples()[1], 2.0);

    spectra::SurfaceSeries s;
    ASSERT_TRUE(spectra::doc::apply_samples(read_bin("samples_surface.bin"), s));
    EXPECT_EQ(s.y_grid_samples()[1], 5250000.02);
    EXPECT_EQ(s.z_samples()[3], 0.4);
}

TEST_F(CrossCodecCppRead, DecodeReqDestroyFigure)
{
    auto data = read_bin("req_destroy_figure.bin");
    ASSERT_FALSE(data.empty());
    auto req = decode_req_destroy_figure(data);
    ASSERT_TRUE(req.has_value());
    EXPECT_EQ(req->figure_id, 99u);
}

TEST(CrossCodecRoundTrip, AppendDataMaxPoints)
{
    ReqAppendDataPayload p;
    p.figure_id  = 7;
    p.data       = {1.0, 2.0};
    p.max_points = 500;
    auto r       = decode_req_append_data(encode_req_append_data(p));
    ASSERT_TRUE(r);
    EXPECT_EQ(r->max_points, 500u);
    p.max_points = 0;
    r            = decode_req_append_data(encode_req_append_data(p));
    ASSERT_TRUE(r);
    EXPECT_EQ(r->max_points, 0u);
}
