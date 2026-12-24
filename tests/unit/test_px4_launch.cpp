// Unit tests for the command line of spectra-px4 and of `spectra --addon PX4`
// (parse_px4_args).

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "adapters/px4/px4_launch.hpp"

using namespace spectra::px4;

TEST(Px4LaunchTest, AcceptsUlogAndConnectOptions)
{
    std::string err;
    const char* argv[] = {"spectra-px4",
                          "--ulog",
                          "/tmp/demo.ulg",
                          "--host",
                          "10.0.0.2",
                          "--port",
                          "14550",
                          "--connect",
                          "--window-s",
                          "45.5"};

    Px4AppConfig cfg =
        parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);

    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.ulog_file, "/tmp/demo.ulg");
    EXPECT_EQ(cfg.host, "10.0.0.2");
    EXPECT_EQ(cfg.port, 14550);
    EXPECT_TRUE(cfg.auto_connect);
    EXPECT_DOUBLE_EQ(cfg.time_window_s, 45.5);
}

TEST(Px4LaunchTest, Compare)
{
    {
        std::string  err;
        const char*  argv[] = {"spectra-px4", "/tmp/a.ulg", "--compare", "/tmp/b.ulg"};
        Px4AppConfig cfg =
            parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);
        EXPECT_TRUE(err.empty()) << err;
        EXPECT_EQ(cfg.ulog_file, "/tmp/a.ulg");
        EXPECT_EQ(cfg.compare_file, "/tmp/b.ulg");
    }
    {
        // Nothing to compare with.
        std::string err;
        const char* argv[] = {"spectra-px4", "--compare", "/tmp/b.ulg"};
        parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);
        EXPECT_NE(err.find("--compare"), std::string::npos);
    }
    {
        std::string err;
        const char* argv[] = {"spectra-px4", "/tmp/a.ulg", "--compare"};
        parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);
        EXPECT_NE(err.find("--compare"), std::string::npos);
    }
}

TEST(Px4LaunchTest, Link)
{
    std::string err;
    const char* argv[] = {"spectra-px4",
                          "--link",
                          "tcp:127.0.0.1:5760",
                          "--no-heartbeat",
                          "--no-rate-requests"};
    auto cfg = parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);
    EXPECT_TRUE(err.empty()) << err;
    ASSERT_TRUE(cfg.link.has_value());
    EXPECT_EQ(cfg.link->to_string(), "tcp://127.0.0.1:5760");
    EXPECT_TRUE(cfg.auto_connect);
    EXPECT_FALSE(cfg.send_heartbeat);
    EXPECT_FALSE(cfg.rate_requests);

    const char* plain[] = {"spectra-px4"};
    cfg                 = parse_px4_args(1, const_cast<char**>(plain), err);
    EXPECT_FALSE(cfg.link.has_value());
    EXPECT_FALSE(cfg.send_heartbeat);   // only on request: it holds off a failsafe
    EXPECT_TRUE(cfg.rate_requests);

    const char* with_heartbeat[] = {"spectra-px4", "--heartbeat"};
    cfg                          = parse_px4_args(2, const_cast<char**>(with_heartbeat), err);
    EXPECT_TRUE(cfg.send_heartbeat);
    EXPECT_TRUE(cfg.send_heartbeat_from_cli);

    const char* bad[] = {"spectra-px4", "--link", "tcp://nowhere"};
    parse_px4_args(3, const_cast<char**>(bad), err);
    EXPECT_NE(err.find("tcp://nowhere"), std::string::npos) << err;
}

TEST(Px4LaunchTest, AcceptsChunkedAndBudget)
{
    std::string err;
    const char* argv[] = {"spectra-px4", "--chunked", "--budget", "1024", "a.ulg"};

    Px4AppConfig cfg =
        parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);

    EXPECT_TRUE(err.empty());
    EXPECT_TRUE(cfg.use_chunked);
    EXPECT_EQ(cfg.chunked_memory_budget, 1024u);
    EXPECT_EQ(cfg.ulog_file, "a.ulg");
}

TEST(Px4LaunchTest, RejectsUnknownFlagWithUsage)
{
    std::string err;
    const char* argv[] = {"spectra-px4", "--bogus"};

    parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);

    EXPECT_FALSE(err.empty());
    EXPECT_NE(err.find("Usage"), std::string::npos);
    EXPECT_NE(err.find("--bogus"), std::string::npos);
}

TEST(Px4LaunchTest, AcceptsPositionalUlogInAnyCase)
{
    std::string err;
    const char* upper[] = {"spectra-px4", "FLIGHT.ULG"};
    const char* ulog[]  = {"spectra-px4", "x.ulog"};

    EXPECT_EQ(parse_px4_args(2, const_cast<char**>(upper), err).ulog_file, "FLIGHT.ULG");
    EXPECT_EQ(parse_px4_args(2, const_cast<char**>(ulog), err).ulog_file, "x.ulog");
    EXPECT_TRUE(err.empty());
}

TEST(Px4LaunchTest, WhatItCannotUseIsAnError)
{
    const auto problem = [](std::vector<std::string> args)
    {
        std::string err;
        parse_px4_args(args, err);
        return err;
    };
    EXPECT_NE(problem({"--port", "abc"}).find("--port"), std::string::npos);
    EXPECT_NE(problem({"--port", "70000"}).find("65535"), std::string::npos);
    EXPECT_NE(problem({"--port", "0"}).find("65535"), std::string::npos);
    EXPECT_NE(problem({"--window-s", "ten"}).find("--window-s"), std::string::npos);
    EXPECT_NE(problem({"--window-s", "0"}).find("--window-s"), std::string::npos);
    EXPECT_NE(problem({"notes.txt"}).find("notes.txt"), std::string::npos);
    EXPECT_NE(problem({"a.ulg", "b.ulg"}).find("--compare"), std::string::npos);
    EXPECT_NE(problem({"--ulog", "a.ulg", "b.ulg"}).find("--compare"), std::string::npos);
    EXPECT_EQ(problem({"a.ulg", "--compare", "b.ulg", "--port", "14550"}), "");
}

// QA S7-27: the docs said the --window-s default was 30 while --help and the code use 60.
TEST(Px4LaunchTest, DocsGiveTheWindowDefaultTheCodeUses)
{
    std::ifstream in(std::filesystem::path(SPECTRA_SOURCE_DIR) / "docs/px4-adapter.html");
    ASSERT_TRUE(in.good());
    const std::string html{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const size_t      row = html.find("<code>--window-s SEC</code>");
    ASSERT_NE(row, std::string::npos);
    const size_t row_end = html.find("</tr>", row);
    const size_t cell    = html.rfind("<code>", row_end);
    ASSERT_GT(cell, row);
    const double documented = std::stod(html.substr(cell + 6));
    EXPECT_DOUBLE_EQ(documented, Px4AppConfig{}.time_window_s);
}
