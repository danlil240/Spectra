#include <algorithm>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <string>
#include <gtest/gtest.h>
#include <spectra/app.hpp>
#include <vector>

#include "core/text_metrics.hpp"
#include "render/backend.hpp"
#include "render/font_fallback.hpp"
#include "render/text_renderer.hpp"

using namespace spectra;

// ─── Helper: load Inter-Regular.ttf from disk ────────────────────────────────

#ifndef SPECTRA_SOURCE_DIR
    #define SPECTRA_SOURCE_DIR "."
#endif

static std::vector<uint8_t> load_font()
{
    std::string abs_path = std::string(SPECTRA_SOURCE_DIR) + "/third_party/Inter-Regular.ttf";
    const char* paths[]  = {
        abs_path.c_str(),
        "third_party/Inter-Regular.ttf",
        "../third_party/Inter-Regular.ttf",
        "../../third_party/Inter-Regular.ttf",
    };
    for (const char* p : paths)
    {
        std::ifstream f(p, std::ios::binary | std::ios::ate);
        if (!f.is_open())
            continue;
        auto sz = f.tellg();
        if (sz <= 0)
            continue;
        std::vector<uint8_t> data(static_cast<size_t>(sz));
        f.seekg(0);
        f.read(reinterpret_cast<char*>(data.data()), sz);
        if (f)
            return data;
    }
    return {};
}

// ─── CPU-only tests (no GPU) ─────────────────────────────────────────────────

class TextRendererCPUTest : public ::testing::Test
{
   protected:
    std::vector<uint8_t> font_data_;

    void SetUp() override { font_data_ = load_font(); }
};

TEST_F(TextRendererCPUTest, FontDataLoaded)
{
    ASSERT_FALSE(font_data_.empty()) << "Could not load Inter-Regular.ttf";
}

TEST_F(TextRendererCPUTest, DefaultState)
{
    TextRenderer tr;
    EXPECT_FALSE(tr.is_initialized());
}

TEST_F(TextRendererCPUTest, InitRequiresValidFont)
{
    // Cannot test init without a Backend, but we can verify the class is constructible
    TextRenderer tr;
    EXPECT_FALSE(tr.is_initialized());
}

TEST_F(TextRendererCPUTest, FontSizeEnumValues)
{
    EXPECT_EQ(static_cast<int>(FontSize::Tick), 0);
    EXPECT_EQ(static_cast<int>(FontSize::Label), 1);
    EXPECT_EQ(static_cast<int>(FontSize::Title), 2);
    EXPECT_EQ(static_cast<int>(FontSize::TitleBold), 5);
    EXPECT_EQ(static_cast<int>(FontSize::Count), 6);
}

TEST_F(TextRendererCPUTest, TextAlignEnumValues)
{
    EXPECT_EQ(static_cast<int>(TextAlign::Left), 0);
    EXPECT_EQ(static_cast<int>(TextAlign::Center), 1);
    EXPECT_EQ(static_cast<int>(TextAlign::Right), 2);
}

TEST_F(TextRendererCPUTest, TextVAlignEnumValues)
{
    EXPECT_EQ(static_cast<int>(TextVAlign::Top), 0);
    EXPECT_EQ(static_cast<int>(TextVAlign::Middle), 1);
    EXPECT_EQ(static_cast<int>(TextVAlign::Bottom), 2);
}

TEST_F(TextRendererCPUTest, TextVertexLayout)
{
    // TextVertex must be 24 bytes: 3 floats pos (x,y,z) + 2 floats uv + 1 uint32 color
    EXPECT_EQ(sizeof(TextVertex), 24u);

    // Verify offsets
    TextVertex v{};
    auto       base = reinterpret_cast<uintptr_t>(&v);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(&v.x) - base, 0u);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(&v.y) - base, 4u);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(&v.z) - base, 8u);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(&v.u) - base, 12u);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(&v.v) - base, 16u);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(&v.col) - base, 20u);
}

TEST_F(TextRendererCPUTest, DecodeUtf8)
{
    uint32_t cp = 0;
    EXPECT_EQ(TextRenderer::decode_utf8("A", 0, cp), 1u);
    EXPECT_EQ(cp, 0x41u);
    EXPECT_EQ(TextRenderer::decode_utf8("\xC2\xB0", 0, cp), 2u);   // degree sign
    EXPECT_EQ(cp, 0xB0u);
    EXPECT_EQ(TextRenderer::decode_utf8("\xE2\x80\x94", 0, cp), 3u);   // em dash
    EXPECT_EQ(cp, 0x2014u);
    EXPECT_EQ(TextRenderer::decode_utf8("\xCE\xBC", 0, cp), 2u);   // Greek mu
    EXPECT_EQ(cp, 0x03BCu);
    EXPECT_EQ(TextRenderer::decode_utf8("\xF0\x9F\x98\x80", 0, cp), 4u);
    EXPECT_EQ(cp, 0x1F600u);
    // Malformed input never stalls and yields U+FFFD.
    EXPECT_EQ(TextRenderer::decode_utf8("\x80", 0, cp), 1u);
    EXPECT_EQ(cp, 0xFFFDu);
    EXPECT_EQ(TextRenderer::decode_utf8("\xE2\x80", 0, cp), 1u);   // truncated
    EXPECT_EQ(cp, 0xFFFDu);
    EXPECT_EQ(TextRenderer::decode_utf8("\xC0\x80", 0, cp), 2u);   // overlong NUL
    EXPECT_EQ(cp, 0xFFFDu);
}

// ─── GPU tests (headless backend) ────────────────────────────────────────────

class TextRendererGPUTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        AppConfig config;
        config.headless = true;
        app_            = std::make_unique<App>(config);
        font_data_      = load_font();
    }

    void TearDown() override { app_.reset(); }

    std::unique_ptr<App> app_;
    std::vector<uint8_t> font_data_;
};

TEST_F(TextRendererGPUTest, PipelineTypeTextExists)
{
    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    auto pipeline = backend->create_pipeline(PipelineType::Text);
    EXPECT_TRUE(pipeline);
}

TEST_F(TextRendererGPUTest, InitAndShutdown)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";

    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    EXPECT_FALSE(tr.is_initialized());

    bool ok = tr.init(*backend, font_data_.data(), font_data_.size());
    EXPECT_TRUE(ok);
    EXPECT_TRUE(tr.is_initialized());
    EXPECT_TRUE(tr.pipeline());

    tr.shutdown(*backend);
    EXPECT_FALSE(tr.is_initialized());
}

TEST_F(TextRendererGPUTest, InitFromFile)
{
    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    const char*  paths[] = {
        "third_party/Inter-Regular.ttf",
        "../third_party/Inter-Regular.ttf",
        "../../third_party/Inter-Regular.ttf",
        "../../../third_party/Inter-Regular.ttf",
    };
    bool ok = false;
    for (const char* p : paths)
    {
        if (tr.init_from_file(*backend, p))
        {
            ok = true;
            break;
        }
    }
    if (!ok)
        GTEST_SKIP() << "Font file not found";

    EXPECT_TRUE(tr.is_initialized());
    tr.shutdown(*backend);
}

TEST_F(TextRendererGPUTest, InitFailsWithNullData)
{
    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    EXPECT_FALSE(tr.init(*backend, nullptr, 0));
    EXPECT_FALSE(tr.is_initialized());
}

TEST_F(TextRendererGPUTest, InitFailsWithGarbage)
{
    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    uint8_t      garbage[64] = {};
    TextRenderer tr;
    EXPECT_FALSE(tr.init(*backend, garbage, sizeof(garbage)));
    EXPECT_FALSE(tr.is_initialized());
}

TEST_F(TextRendererGPUTest, MeasureText)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";

    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));

    // Empty string should have zero width
    auto ext0 = tr.measure_text("", FontSize::Tick);
    EXPECT_FLOAT_EQ(ext0.width, 0.0f);

    // Non-empty string should have positive width and height
    auto ext1 = tr.measure_text("Hello", FontSize::Tick);
    EXPECT_GT(ext1.width, 0.0f);
    EXPECT_GT(ext1.height, 0.0f);

    // Longer string should be wider
    auto ext2 = tr.measure_text("Hello World", FontSize::Tick);
    EXPECT_GT(ext2.width, ext1.width);

    // Larger font size should produce taller text
    auto ext_label = tr.measure_text("Test", FontSize::Label);
    auto ext_title = tr.measure_text("Test", FontSize::Title);
    EXPECT_GT(ext_title.height, ext_label.height);

    tr.shutdown(*backend);
}

TEST_F(TextRendererGPUTest, BoldTextHasItsOwnGlyphs)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";

    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));
    const auto regular = TextRenderer::scaled_font(18.0f);
    const auto bold    = TextRenderer::scaled_font(18.0f, true);
    EXPECT_EQ(bold.preset, FontSize::TitleBold);
    EXPECT_EQ(bold.scale, regular.scale);
    EXPECT_EQ(TextRenderer::preset_pixel_size(bold.preset), 18.0f);
    EXPECT_EQ(TextRenderer::nearest_font_size(100.0f), FontSize::Title);

    const float plain = tr.measure_text("Revenue", regular.preset).width;
    EXPECT_FLOAT_EQ(tr.measure_text("Revenue", bold.preset).width, plain) << "no bold font yet";
    const auto font = embedded_inter_font(true);
    if (font.empty())
        GTEST_SKIP() << "no bold font in this build";
    ASSERT_TRUE(tr.set_bold_font(font.data(), font.size()));
    const auto ext = tr.measure_text("Revenue", bold.preset);
    EXPECT_NEAR(ext.width, inter_text_width("Revenue", inter_em_px(18.0f), true), 0.5f);
    EXPECT_GT(ext.width, plain + 1.0f);
    EXPECT_FLOAT_EQ(ext.height, tr.measure_text("Revenue", regular.preset).height);
    EXPECT_FLOAT_EQ(tr.measure_text("Revenue", regular.preset).width, plain);

    uint8_t garbage[64] = {};
    EXPECT_FALSE(tr.set_bold_font(garbage, sizeof(garbage)));
    EXPECT_FLOAT_EQ(tr.measure_text("Revenue", bold.preset).width, plain);
    tr.shutdown(*backend);
}

TEST_F(TextRendererGPUTest, DrawTextQueuesVertices)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";

    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));

    // draw_text on empty string should not crash
    tr.draw_text("", 0, 0, FontSize::Tick, 0xFFFFFFFF);

    // draw_text on non-empty string should queue vertices
    // (we can't directly inspect the vertex count, but we can verify no crash)
    tr.draw_text("Hello", 100, 200, FontSize::Tick, 0xFFFFFFFF);
    tr.draw_text("World", 100, 220, FontSize::Label, 0xFF0000FF, TextAlign::Center);
    tr.draw_text("Title",
                 400,
                 50,
                 FontSize::Title,
                 0x00FF00FF,
                 TextAlign::Right,
                 TextVAlign::Bottom);

    // draw_text_rotated should not crash
    tr.draw_text_rotated("Rotated", 50, 300, -1.5707963f, FontSize::Label, 0xFFFFFFFF);

    tr.shutdown(*backend);
}

TEST_F(TextRendererGPUTest, FlushWithNoText)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";

    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));

    // Flush with no queued text should be a no-op (no crash)
    // Note: flush requires an active render pass, so we can't call it here
    // without setting up a full render pass. This test just verifies init/shutdown.

    tr.shutdown(*backend);
}

TEST_F(TextRendererGPUTest, RendererTextRendererIntegration)
{
    // Verify that the Renderer's TextRenderer is accessible
    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    // The App creates a Renderer internally; verify text_renderer is accessible
    // through the renderer. We can't easily access the Renderer from App in
    // headless mode, but we can verify the TextRenderer class works standalone.
    TextRenderer tr;
    if (!font_data_.empty())
    {
        ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));
        EXPECT_TRUE(tr.is_initialized());

        // Measure and draw should work
        auto ext = tr.measure_text("Integration", FontSize::Label);
        EXPECT_GT(ext.width, 0.0f);

        tr.draw_text("Integration", 0, 0, FontSize::Label, 0xFFFFFFFF);

        tr.shutdown(*backend);
    }
}

TEST_F(TextRendererGPUTest, NonAsciiGlyphsAreBaked)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";

    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));

    // Common punctuation / symbols / Greek used in plot titles and units.
    for (uint32_t cp : {0x2014u,
                        0x2013u,
                        0x2018u,
                        0x2019u,
                        0x201Cu,
                        0x201Du,
                        0x2026u,
                        0x00B0u,
                        0x00B1u,
                        0x00B5u,
                        0x03B1u,
                        0x03C0u,
                        0x03A9u,
                        0x2212u})
    {
        for (auto size : {FontSize::Tick, FontSize::Label, FontSize::Title})
            EXPECT_TRUE(tr.has_glyph(cp, size)) << "missing U+" << std::hex << cp;
    }

    // "A — B" must be wider than "A  B": the em dash is no longer dropped.
    auto with_dash = tr.measure_text("A \xE2\x80\x94 B", FontSize::Title);
    auto without   = tr.measure_text("A  B", FontSize::Title);
    EXPECT_GT(with_dash.width, without.width + 5.0f);

    // A multi-byte character advances once, not once per byte.
    auto deg  = tr.measure_text("\xC2\xB0", FontSize::Label);
    auto deg2 = tr.measure_text("\xC2\xB0\xC2\xB0", FontSize::Label);
    EXPECT_NEAR(deg2.width, 2.0f * deg.width, 0.01f);

    tr.shutdown(*backend);
}

// ─── Lazy glyphs / fallback fonts / missing-glyph box ────────────────────────

static std::string first_existing(std::initializer_list<const char*> paths)
{
    for (const char* p : paths)
    {
        std::ifstream f(p, std::ios::binary);
        if (f.is_open())
            return p;
    }
    return {};
}

TEST_F(TextRendererGPUTest, MissingGlyphResolvesToBoxNotQuestionMark)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";
    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    tr.set_fallback_font_paths({});   // primary font only
    ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));

    using GS = TextRenderer::GlyphSource;
    EXPECT_EQ(tr.resolve_glyph('A'), GS::Primary);
    EXPECT_EQ(tr.resolve_glyph(0x222B), GS::Primary);   // ∫ is in Inter
    EXPECT_TRUE(tr.has_glyph(0x222B));
    EXPECT_EQ(tr.resolve_glyph(0x6E29), GS::Missing);   // 温: no CJK font
    EXPECT_FALSE(tr.has_glyph(0x6E29));
    EXPECT_EQ(tr.resolve_glyph(0xE0001), GS::Ignored);   // language tag (invisible)
    EXPECT_EQ(tr.resolve_glyph('\n'), GS::Ignored);

    // The box has its own advance (not that of '?') and is not dropped.
    const float box = tr.measure_text("\xE6\xB8\xA9", FontSize::Label).width;
    EXPECT_GT(box, 0.0f);
    EXPECT_NE(box, tr.measure_text("?", FontSize::Label).width);
    EXPECT_EQ(tr.measure_text("a\xF3\xA0\x80\x81"
                              "b",
                              FontSize::Label)
                  .width,
              tr.measure_text("ab", FontSize::Label).width);

    tr.draw_text("x \xE6\xB8\xA9 \xE2\x88\xAB", 10, 10, FontSize::Title, 0xFFFFFFFF);
    tr.shutdown(*backend);
}

TEST_F(TextRendererGPUTest, PrimaryGlyphsOutsideBakedSetLoadLazily)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";
    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    tr.set_fallback_font_paths({});
    ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));

    // Cyrillic is in Inter but not pre-baked.
    EXPECT_FALSE(tr.has_glyph(0x0416, FontSize::Tick));
    EXPECT_EQ(tr.resolve_glyph(0x0416, FontSize::Tick), TextRenderer::GlyphSource::Primary);
    EXPECT_TRUE(tr.has_glyph(0x0416, FontSize::Tick));
    // Only the requested size is rasterised.
    EXPECT_FALSE(tr.has_glyph(0x0416, FontSize::Title));
    tr.shutdown(*backend);
}

TEST_F(TextRendererGPUTest, MathSymbolsComeFromFallbackFont)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";
    const std::string sym = first_existing({"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                            "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                            "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"});
    if (sym.empty())
        GTEST_SKIP() << "DejaVu Sans not installed";
    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    tr.set_fallback_font_paths({"/nonexistent/font.ttf", sym});
    ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));

    using GS = TextRenderer::GlyphSource;
    for (uint32_t cp : {0x2207u, 0x2208u, 0x221Du, 0x2218u})   // ∇ ∈ ∝ ∘ (not in Inter)
    {
        EXPECT_EQ(tr.resolve_glyph(cp, FontSize::Title), GS::Fallback) << std::hex << cp;
        EXPECT_TRUE(tr.has_glyph(cp, FontSize::Title));
    }
    // Primary font still wins where it has the glyph.
    EXPECT_EQ(tr.resolve_glyph(0x2211, FontSize::Title), GS::Primary);   // ∑
    tr.shutdown(*backend);
}

TEST_F(TextRendererGPUTest, CjkFallbackGrowsAtlas)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";
    const std::string cjk =
        first_existing({"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
                        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
                        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
                        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf"});
    if (cjk.empty())
        GTEST_SKIP() << "No CJK font installed";
    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;
    tr.set_fallback_font_paths({cjk});
    ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));

    const uint32_t h0 = tr.atlas_height();
    for (uint32_t cp = 0x4E00; cp < 0x4E00 + 400; ++cp)
    {
        EXPECT_NE(tr.resolve_glyph(cp, FontSize::Title), TextRenderer::GlyphSource::Primary);
    }
    EXPECT_EQ(tr.resolve_glyph(0x4E2D, FontSize::Title), TextRenderer::GlyphSource::Fallback);
    EXPECT_GT(tr.atlas_height(), h0) << "width " << tr.atlas_width();
    EXPECT_LE(tr.atlas_height(), 4096u);
    tr.shutdown(*backend);
}

// Emoji are drawn monochrome from an outline font found on the system (the fixed
// candidate list or fontconfig's per-codepoint choice); colour-only emoji fonts are
// never used.
TEST_F(TextRendererGPUTest, EmojiUseMonochromeSystemFont)
{
    if (font_data_.empty())
        GTEST_SKIP() << "Font not found";
    auto* backend = app_->backend();
    ASSERT_NE(backend, nullptr);

    TextRenderer tr;   // default: discovered fallback fonts + fontconfig lookup
    ASSERT_TRUE(tr.init(*backend, font_data_.data(), font_data_.size()));
    int checked = 0;
    for (uint32_t cp : {0x1F600u, 0x1F680u, 0x1FA70u})   // 😀 🚀 🩰
    {
        SystemFontMatch m;
        if (!find_system_font_for(cp, m))
            continue;   // no outline font on this system has it
        ++checked;
        EXPECT_EQ(tr.resolve_glyph(cp, FontSize::Label), TextRenderer::GlyphSource::Fallback)
            << std::hex << cp << " (system font " << m.path << ")";
        EXPECT_GT(tr.measure_text("\xF0\x9F\x98\x80", FontSize::Label).width, 0.0f);
    }
    if (checked == 0)
        GTEST_SKIP() << "no monochrome emoji font installed";
    tr.shutdown(*backend);
}
