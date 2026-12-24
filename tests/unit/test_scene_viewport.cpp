#include <algorithm>
#include <cmath>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include <spectra/camera.hpp>
#include <spectra/series.hpp>

#include "adapters/ros2/scene/scene_manager.hpp"
#include "adapters/ros2/ui/scene_viewport.hpp"

#if defined(SPECTRA_USE_IMGUI) && __has_include(<imgui.h>)
    #define SPECTRA_SCENE_VIEWPORT_IMGUI_TESTS 1
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "adapters/ros2/display/config_blob.hpp"
    #include "adapters/ros2/display/image_display.hpp"
    #include "ui/theme/theme.hpp"
#endif

namespace ros2 = spectra::adapters::ros2;

TEST(SceneViewportTest, DefaultCameraUsesZUpAxis)
{
    ros2::SceneViewport viewport;

    EXPECT_EQ(viewport.camera().up_axis, spectra::Camera::UpAxis::Z);
    EXPECT_FLOAT_EQ(viewport.camera().up.x, 0.0f);
    EXPECT_FLOAT_EQ(viewport.camera().up.y, 0.0f);
    EXPECT_FLOAT_EQ(viewport.camera().up.z, 1.0f);
}

TEST(SceneViewportTest, SetCameraNormalizesRestoredCameraToZUp)
{
    ros2::SceneViewport viewport;

    // Camera defaults to Z-up; simulate a camera restored from a Y-up session.
    spectra::Camera restored;
    restored.set_up_axis(spectra::Camera::UpAxis::Y);
    restored.reset();
    restored.set_azimuth(90.0f);
    restored.set_elevation(30.0f);
    restored.set_distance(12.0f);
    restored.set_target({1.0f, 2.0f, 3.0f});
    restored.set_projection(spectra::Camera::ProjectionMode::Orthographic);
    restored.set_fov(55.0f);

    ASSERT_EQ(restored.up_axis, spectra::Camera::UpAxis::Y);

    viewport.set_camera(restored);

    const spectra::Camera& camera = viewport.camera();
    EXPECT_EQ(camera.up_axis, spectra::Camera::UpAxis::Z);
    EXPECT_FLOAT_EQ(camera.azimuth, 90.0f);
    EXPECT_FLOAT_EQ(camera.elevation, 30.0f);
    EXPECT_FLOAT_EQ(camera.distance, 12.0f);
    EXPECT_FLOAT_EQ(camera.target.x, 1.0f);
    EXPECT_FLOAT_EQ(camera.target.y, 2.0f);
    EXPECT_FLOAT_EQ(camera.target.z, 3.0f);
    EXPECT_EQ(camera.projection_mode, spectra::Camera::ProjectionMode::Orthographic);
    EXPECT_FLOAT_EQ(camera.fov, 55.0f);
    EXPECT_FLOAT_EQ(camera.up.x, 0.0f);
    EXPECT_FLOAT_EQ(camera.up.y, 0.0f);
    EXPECT_FLOAT_EQ(camera.up.z, 1.0f);

    EXPECT_NEAR(camera.position.x, 1.0f, 1e-4f);
    EXPECT_NEAR(camera.position.y, 2.0f + 12.0f * std::cos(spectra::deg_to_rad(30.0f)), 1e-4f);
    EXPECT_NEAR(camera.position.z, 3.0f + 12.0f * std::sin(spectra::deg_to_rad(30.0f)), 1e-4f);
}

TEST(SceneViewportTest, SoftwarePreviewPaintsCanvasWithoutGpuRenderer)
{
    constexpr ros2::SceneCanvasPaint paint = ros2::scene_canvas_paint(false);
    EXPECT_TRUE(paint.opaque_window_bg);
    EXPECT_TRUE(paint.fill_canvas_background);
    EXPECT_TRUE(paint.draw_preview_geometry);
}

TEST(SceneViewportTest, GpuRendererLeavesCanvasTransparent)
{
    constexpr ros2::SceneCanvasPaint paint = ros2::scene_canvas_paint(true);
    EXPECT_FALSE(paint.opaque_window_bg);
    EXPECT_FALSE(paint.fill_canvas_background);
    EXPECT_FALSE(paint.draw_preview_geometry);
}

TEST(SceneViewportTest, GpuSceneRenderingFlagSelectsCanvasPaint)
{
    ros2::SceneViewport viewport;
    EXPECT_FALSE(viewport.gpu_scene_rendering());
    EXPECT_TRUE(viewport.canvas_paint().fill_canvas_background);

    viewport.set_gpu_scene_rendering(true);
    EXPECT_TRUE(viewport.gpu_scene_rendering());
    EXPECT_FALSE(viewport.canvas_paint().fill_canvas_background);
    EXPECT_FALSE(viewport.canvas_paint().opaque_window_bg);
    EXPECT_FALSE(viewport.canvas_paint().draw_preview_geometry);

    viewport.set_gpu_scene_rendering(false);
    EXPECT_TRUE(viewport.canvas_paint().fill_canvas_background);
}

#ifdef SPECTRA_SCENE_VIEWPORT_IMGUI_TESTS
TEST(SceneViewportTest, TheBackgroundFollowsTheThemeUntilOneIsPicked)
{
    ImGui::CreateContext();
    {
        spectra::ui::ThemeManager themes;
        spectra::ui::ThemeManager::set_current(&themes);
        ros2::SceneViewport viewport;

        themes.set_theme("light");
        EXPECT_GT(viewport.shown_background_rgba()[0], 0.7f);
        themes.set_theme("dark");
        EXPECT_EQ(viewport.shown_background_rgba(), viewport.background_rgba());

        const std::array<float, 4> picked{0.3f, 0.1f, 0.2f, 1.0f};
        viewport.set_background_rgba(picked);
        themes.set_theme("light");
        EXPECT_EQ(viewport.shown_background_rgba(), picked);
        spectra::ui::ThemeManager::set_current(nullptr);
    }
    ImGui::DestroyContext();
}

namespace
{

struct CoverageProbe
{
    bool covered{false};          // an opaque ImGui triangle covers the canvas centre
    bool margin_covered{false};   // ... and the window padding left of the canvas
    bool canvas_valid{false};
};

bool triangle_contains(const ImVec2& p, const ImVec2& a, const ImVec2& b, const ImVec2& c)
{
    const auto cross = [](const ImVec2& o, const ImVec2& u, const ImVec2& v)
    { return (u.x - o.x) * (v.y - o.y) - (u.y - o.y) * (v.x - o.x); };
    const float d1      = cross(a, b, p);
    const float d2      = cross(b, c, p);
    const float d3      = cross(c, a, p);
    const bool  has_neg = d1 < 0.0f || d2 < 0.0f || d3 < 0.0f;
    const bool  has_pos = d1 > 0.0f || d2 > 0.0f || d3 > 0.0f;
    return !(has_neg && has_pos);
}

bool point_covered_by_opaque_triangle(const ImDrawData& data, const ImVec2& p)
{
    for (const ImDrawList* list : data.CmdLists)
    {
        const auto& vtx = list->VtxBuffer;
        for (const ImDrawCmd& cmd : list->CmdBuffer)
        {
            if (cmd.UserCallback != nullptr)
                continue;
            for (unsigned int i = 0; i + 2 < cmd.ElemCount; i += 3)
            {
                const ImDrawVert& a = vtx[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + i]];
                const ImDrawVert& b = vtx[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + i + 1]];
                const ImDrawVert& c = vtx[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + i + 2]];
                const auto        opaque = [](const ImDrawVert& v)
                { return ((v.col >> IM_COL32_A_SHIFT) & 0xFFu) == 0xFFu; };
                if (opaque(a) && opaque(b) && opaque(c)
                    && triangle_contains(p, a.pos, b.pos, c.pos))
                    return true;
            }
        }
    }
    return false;
}

// Draws one Scene Viewport frame with a single marker at the origin (which the
// software preview renders as a centre dot) and reports whether the canvas
// centre ends up covered by opaque ImGui geometry.
CoverageProbe probe_canvas_center(bool gpu_scene_rendering)
{
    spectra::ui::ThemeManager theme_manager;
    spectra::ui::ThemeManager::set_current(&theme_manager);
    theme_manager.ensure_initialized();

    IMGUI_CHECKVERSION();
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGuiIO&      io  = ImGui::GetIO();
    io.IniFilename    = nullptr;
    io.DisplaySize    = ImVec2(800.0f, 600.0f);
    io.DeltaTime      = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    ros2::SceneManager scene;
    ros2::SceneEntity  marker;
    marker.type  = "marker";
    marker.label = "cube";
    scene.add_entity(marker);

    ros2::SceneViewport viewport;
    viewport.set_gpu_scene_rendering(gpu_scene_rendering);

    CoverageProbe probe;
    // Two frames so the window has a stable size and layout.
    for (int frame = 0; frame < 2; ++frame)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(800.0f, 600.0f));
        viewport.draw(nullptr, "map", 1, scene);
        ImGui::Render();
    }

    const spectra::Rect rect = viewport.canvas_rect();
    probe.canvas_valid       = rect.w > 8.0f && rect.h > 8.0f;
    if (probe.canvas_valid)
    {
        const ImDrawData& data  = *ImGui::GetDrawData();
        const float       mid_y = rect.y + rect.h * 0.5f;
        probe.covered =
            point_covered_by_opaque_triangle(data, ImVec2(rect.x + rect.w * 0.5f, mid_y));
        probe.margin_covered = point_covered_by_opaque_triangle(data, ImVec2(rect.x - 2.0f, mid_y));
    }
    ImGui::DestroyContext(ctx);
    spectra::ui::ThemeManager::set_current(nullptr);
    return probe;
}

}   // namespace

TEST(SceneViewportTest, SoftwarePreviewCoversCanvasCenter)
{
    const CoverageProbe probe = probe_canvas_center(false);
    ASSERT_TRUE(probe.canvas_valid);
    EXPECT_TRUE(probe.covered);
    EXPECT_TRUE(probe.margin_covered);
}

TEST(SceneViewportTest, GpuSceneRenderingLeavesCanvasCenterUncovered)
{
    const CoverageProbe probe = probe_canvas_center(true);
    ASSERT_TRUE(probe.canvas_valid);
    EXPECT_FALSE(probe.covered);
    // The window background is still painted around the canvas.
    EXPECT_TRUE(probe.margin_covered);
}

namespace
{

// An ImGui context of its own with the theme, for tests that need several frames.
struct UiFixture
{
    UiFixture()
    {
        spectra::ui::ThemeManager::set_current(&theme);
        theme.ensure_initialized();
        ctx            = ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1600.0f, 900.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    }
    ~UiFixture()
    {
        ImGui::DestroyContext(ctx);
        spectra::ui::ThemeManager::set_current(nullptr);
    }

    spectra::ui::ThemeManager theme;
    ImGuiContext*             ctx{nullptr};
};

struct ViewportUi : UiFixture
{
    ViewportUi()
    {
        ros2::SceneEntity marker;
        marker.type  = "marker";
        marker.label = "cube";
        scene.add_entity(marker);
        draw();
        draw();
    }
    void draw(float width = 1600.0f)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(width, 900.0f));
        viewport.draw(nullptr, "map", 1, scene);
        ImGui::Render();
    }
    void move(float dx, float dy)
    {
        const spectra::Rect rect = viewport.canvas_rect();
        ImGui::GetIO().AddMousePosEvent(rect.x + 40.0f + dx, rect.y + 40.0f + dy);
        draw();
    }
    void button(bool down)
    {
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        draw();
    }

    ros2::SceneManager  scene;
    ros2::SceneViewport viewport;
};

}   // namespace

TEST(SceneViewportTest, TurningTheViewKeepsTheSelection)
{
    ViewportUi ui;
    ui.scene.set_selected_index(0);
    ui.move(0.0f, 0.0f);
    const float azimuth = ui.viewport.camera().azimuth;
    ui.button(true);
    ui.move(30.0f, 0.0f);
    // Beyond the edge of the canvas the drag goes on.
    ui.move(-60.0f, 0.0f);
    const float at_edge = ui.viewport.camera().azimuth;
    ui.move(-80.0f, 0.0f);
    EXPECT_NE(ui.viewport.camera().azimuth, at_edge);
    ui.move(30.0f, 0.0f);
    ui.button(false);

    EXPECT_NE(ui.viewport.camera().azimuth, azimuth);
    EXPECT_TRUE(ui.scene.selected_index().has_value());
}

TEST(SceneViewportTest, AClickBesideEverythingClearsTheSelection)
{
    ViewportUi ui;
    ui.scene.set_selected_index(0);
    ui.move(0.0f, 0.0f);
    ui.button(true);
    ui.button(false);
    EXPECT_FALSE(ui.scene.selected_index().has_value());
}

TEST(SceneViewportTest, TheToolbarWrapsInANarrowPanel)
{
    // Wide enough for the longest control, far too narrow for all of them on two lines.
    ViewportUi  ui;
    const float one_line = ui.viewport.canvas_rect().y;
    ui.draw(500.0f);
    ui.draw(500.0f);
    EXPECT_GT(ui.viewport.canvas_rect().y, one_line + 2.0f * ImGui::GetTextLineHeight());
}

namespace
{
std::vector<const ImGuiWindow*> image_windows()
{
    std::vector<const ImGuiWindow*> windows;
    for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
    {
        if (window->Active && std::string_view(window->Name).starts_with("Image ["))
            windows.push_back(window);
    }
    return windows;
}
}   // namespace

TEST(ImageWindow, TwoDisplaysOfOneTopicHaveAWindowEach)
{
    UiFixture          ui;
    ros2::ImageDisplay a;
    ros2::ImageDisplay b;
    a.set_topic("/camera");
    b.set_topic("/camera");
    ImGui::NewFrame();
    a.draw_auxiliary_ui();
    b.draw_auxiliary_ui();
    ImGui::Render();
    EXPECT_EQ(image_windows().size(), 2u);
}

TEST(ImageWindow, StaysInPlaceWhenTheTopicChanges)
{
    UiFixture          ui;
    ros2::ImageDisplay display;
    display.set_topic("/camera");
    const auto draw = [&]
    {
        ImGui::NewFrame();
        display.draw_auxiliary_ui();
        ImGui::Render();
    };
    draw();
    ASSERT_EQ(image_windows().size(), 1u);
    ImGui::SetWindowPos(image_windows()[0]->Name, ImVec2(700.0f, 200.0f));
    draw();
    display.set_topic("/other_camera");
    draw();
    ASSERT_EQ(image_windows().size(), 1u);
    EXPECT_FLOAT_EQ(image_windows()[0]->Pos.x, 700.0f);
    EXPECT_FLOAT_EQ(image_windows()[0]->Pos.y, 200.0f);

    // ... and after a restart.
    ros2::ImageDisplay restored;
    restored.deserialize_config_blob(display.serialize_config_blob());
    ImGui::NewFrame();
    restored.draw_auxiliary_ui();
    ImGui::Render();
    ASSERT_EQ(image_windows().size(), 1u);
    EXPECT_FLOAT_EQ(image_windows()[0]->Pos.x, 700.0f);
    EXPECT_FLOAT_EQ(image_windows()[0]->Pos.y, 200.0f);
}

namespace
{
// A run of the app: a dock space with a panel on the left, and image windows.
struct DockedRun : UiFixture
{
    explicit DockedRun(const std::vector<std::string>& saved, bool dock_space = true)
        : dock_space(dock_space)
    {
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        for (const std::string& blob : saved)
            images.emplace_back().deserialize_config_blob(blob);
        draw(20);
    }

    void draw(int frames)
    {
        for (int i = 0; i < frames; ++i)
        {
            ImGui::NewFrame();
            if (dock_space)
            {
                const ImGuiID space = ImGui::DockSpaceOverViewport();
                if (panel_node == 0)
                {
                    panel_node =
                        ImGui::DockBuilderSplitNode(ImGui::DockBuilderGetCentralNode(space)->ID,
                                                    ImGuiDir_Left,
                                                    0.2f,
                                                    nullptr,
                                                    nullptr);
                }
                ImGui::SetNextWindowDockID(panel_node, ImGuiCond_FirstUseEver);
                ImGui::Begin("Topics");
                ImGui::End();
            }
            for (ros2::ImageDisplay& image : images)
                image.draw_auxiliary_ui();
            ImGui::Render();
        }
    }

    static ImGuiWindow* window(std::string_view name)
    {
        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
        {
            if (std::string_view(window->Name).starts_with(name))
                return window;
        }
        return nullptr;
    }

    // As a user drops the window.
    void drop(std::string_view name, std::string_view target, ImGuiDir side, float share)
    {
        ImGuiWindow*   onto = target.empty() ? nullptr : window(target);
        ImGuiDockNode* node = onto ? onto->DockNode : nullptr;
        if (!onto)
        {
            node = ImGui::DockBuilderGetCentralNode(
                ImGui::DockNodeGetRootNode(window("Topics")->DockNode)->ID);
            onto = node->HostWindow;
        }
        const bool first = side == ImGuiDir_Left || side == ImGuiDir_Up;
        ImGui::DockContextQueueDock(ctx,
                                    onto,
                                    node,
                                    window(name),
                                    side,
                                    first ? share : 1.0f - share,
                                    false);
        draw(3);
    }

    std::vector<std::string> save() const
    {
        std::vector<std::string> out;
        for (const ros2::ImageDisplay& image : images)
            out.push_back(image.serialize_config_blob());
        return out;
    }

    bool                           dock_space;
    ImGuiID                        panel_node{0};
    std::deque<ros2::ImageDisplay> images;
};

void expect_same_place(const ImRect& before, const ImGuiWindow* window)
{
    ASSERT_NE(window, nullptr);
    EXPECT_NE(window->DockNode, nullptr) << window->Name;
    EXPECT_NEAR(window->Pos.x, before.Min.x, 5.0f) << window->Name;
    EXPECT_NEAR(window->Pos.y, before.Min.y, 5.0f) << window->Name;
    EXPECT_NEAR(window->Size.x, before.GetWidth(), 5.0f) << window->Name;
    EXPECT_NEAR(window->Size.y, before.GetHeight(), 5.0f) << window->Name;
}

ImRect rect_of(std::string_view name)
{
    return DockedRun::window(name)->Rect();
}
}   // namespace

TEST(ImageWindow, IsDockedWhereItWasAfterARestart)
{
    const std::vector<std::string> cameras{"topic=/front", "topic=/rear", "topic=/tabbed"};
    std::vector<std::string>       saved;
    ImRect                         front;
    ImRect                         rear;
    {
        DockedRun run(cameras);
        run.drop("Image [/front]", "", ImGuiDir_Right, 0.4f);
        run.drop("Image [/rear]", "Image [/front]", ImGuiDir_Down, 0.3f);
        run.drop("Image [/tabbed]", "Topics", ImGuiDir_None, 0.5f);
        front = rect_of("Image [/front]");
        rear  = rect_of("Image [/rear]");
        ASSERT_GT(front.GetHeight(), rear.GetHeight());
        saved = run.save();
    }
    const auto check = [&]
    {
        expect_same_place(front, DockedRun::window("Image [/front]"));
        expect_same_place(rear, DockedRun::window("Image [/rear]"));
        EXPECT_EQ(DockedRun::window("Image [/tabbed]")->DockNode,
                  DockedRun::window("Topics")->DockNode);
    };
    {
        DockedRun run(saved);
        check();
        EXPECT_EQ(run.save(), saved);
    }
    std::ranges::reverse(saved);
    DockedRun run(saved);
    check();
}

TEST(ImageWindow, ANewPlaceIsNoEdit)
{
    DockedRun         run({"topic=/front;mode=2"});
    const std::string floating = run.save()[0];
    run.drop("Image [/front]", "", ImGuiDir_Right, 0.4f);
    const std::string docked = run.save()[0];
    ASSERT_NE(floating, docked);
    EXPECT_EQ(ros2::without_window_place(floating), ros2::without_window_place(docked));
    EXPECT_TRUE(ros2::without_window_place(docked).starts_with("topic=/front;mode=2;"));
}

TEST(ImageWindow, AFloatingGroupComesBackTogether)
{
    std::vector<std::string> saved;
    {
        DockedRun run({"topic=/left", "topic=/right"}, false);
        run.drop("Image [/right]", "Image [/left]", ImGuiDir_Right, 0.5f);
        ASSERT_NE(DockedRun::window("Image [/right]")->DockNode, nullptr);
        saved = run.save();
    }
    DockedRun          run(saved, false);
    const ImGuiWindow* left  = DockedRun::window("Image [/left]");
    const ImGuiWindow* right = DockedRun::window("Image [/right]");
    ASSERT_NE(left->DockNode, nullptr);
    ASSERT_NE(right->DockNode, nullptr);
    EXPECT_EQ(left->DockNode->ParentNode, right->DockNode->ParentNode);
    EXPECT_LT(left->Pos.x, right->Pos.x);
}

TEST(ImageWindow, FloatsWhenItsPlaceIsGoneOrWasNeverSaved)
{
    std::vector<std::string> saved;
    {
        DockedRun run({"topic=/front"});
        run.drop("Image [/front]", "", ImGuiDir_Right, 0.4f);
        saved = run.save();
    }
    {
        DockedRun run(saved, false);
        EXPECT_EQ(DockedRun::window("Image [/front]")->DockNode, nullptr);
    }
    DockedRun run({"topic=/front;window_x=700;window_y=200;window_width=400;window_height=300"});
    EXPECT_EQ(DockedRun::window("Image [/front]")->DockNode, nullptr);
    EXPECT_FLOAT_EQ(DockedRun::window("Image [/front]")->Pos.x, 700.0f);
}
#endif
