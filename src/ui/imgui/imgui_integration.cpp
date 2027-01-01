#ifdef SPECTRA_USE_IMGUI

    #include "imgui_integration_internal.hpp"
    #include "core/axis_scale.hpp"
    #include "core/bidi.hpp"

    #include <filesystem>
    #include <algorithm>
    #include <cmath>
    #include <cstdio>
    #include <format>
    #include <limits>
    #include <span>
    #include <utility>

    #define GLFW_INCLUDE_NONE
    #define GLFW_INCLUDE_VULKAN
    #ifdef SPECTRA_USE_GLFW
        #include <GLFW/glfw3.h>
        #include <cmath>

        #include "platform/text_clipboard.hpp"
    #endif
    #ifdef SPECTRA_USE_SDL3
        #include <SDL3/SDL.h>
        #include <SDL3/SDL_vulkan.h>
    #endif

    // Compressed Inter font data
    #include "../../../third_party/inter_font.hpp"
    #include "../../../third_party/inter_semibold_font.hpp"

    // Embedded Font Awesome 6 Free Solid icon font data
    #include "../../../third_party/fa_solid_900.hpp"

    // stb_image for decoding embedded PNG (implementation in stb_impl.cpp)
    #include "stb_image.h"

    // Embedded Spectra logo icon
    #include "spectra_icon_embedded.hpp"

    #include "ui/figures/subplot_ops.hpp"
    #include "ui/data/csv_runs.hpp"
    #include "ui/data/table_file.hpp"
    #include "ui/imgui/nav_request.hpp"
    #include "ui/imgui/panel_focus.hpp"
    #include "ui/imgui/platform_windows.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/overlay/measure_math.hpp"
    #include "ui/overlay/submenu_placement.hpp"
    #include "ui/theme/glass_draw.hpp"
    #include "ui/theme/theme_imgui.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/overlay/view_cube.hpp"
    #include "ui/ui_interaction_log.hpp"
    #include "render/vulkan/imgui_descriptor_pool.hpp"

    #include "../../../third_party/tinyfiledialogs.h"
    #include "../dialog_env_guard.hpp"
    #include "../native_dialog_policy.hpp"
    #include "../data_sidebar/builtin_providers.hpp"
    #include "../data_sidebar/data_sidebar.hpp"
    #include "../logs/log_browser_panel.hpp"
    #include "../topics/topics_panel.hpp"
    #include "../workspace/layout_session.hpp"
    #include "../settings/settings_panel.hpp"
    #include "../overlay/export_options_dialog.hpp"
    #include "../overlay/csv_export_dialog.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/shell/floating_panel.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/commands/welcome_actions.hpp"
    #include "ui/app/launch_files.hpp"
    #include "ui/app/stdin_spool.hpp"
    #include "ui/app/update_check.hpp"
    #include "../settings/settings_store.hpp"

    #ifndef M_PI
        #define M_PI 3.14159265358979323846
    #endif

static bool register_backend_texture(spectra::VulkanBackend& backend,
                                     spectra::TextureHandle  texture,
                                     uint64_t*               out_id)
{
    if (!texture)
        return false;

    VkSampler   sampler = VK_NULL_HANDLE;
    VkImageView view    = VK_NULL_HANDLE;
    if (!backend.texture_vulkan_handles(texture, &sampler, &view))
        return false;

    VkDescriptorSet ds =
        ImGui_ImplVulkan_AddTexture(sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (ds == VK_NULL_HANDLE)
        return false;
    if (out_id)
        *out_id = vk_rp_to_u64(ds);
    return true;
}

static bool load_embedded_texture(spectra::VulkanBackend& backend,
                                  const unsigned char*    bytes,
                                  unsigned int            size,
                                  spectra::TextureHandle* out_texture,
                                  uint64_t*               out_id,
                                  int*                    out_w,
                                  int*                    out_h,
                                  const char*             label)
{
    int            w        = 0;
    int            h        = 0;
    int            channels = 0;
    unsigned char* pixels =
        stbi_load_from_memory(bytes, static_cast<int>(size), &w, &h, &channels, 4);
    if (!pixels)
    {
        SPECTRA_LOG_WARN("imgui", std::string("Failed to decode embedded ") + label + " PNG");
        return false;
    }

    spectra::TextureHandle texture =
        backend.create_texture(static_cast<uint32_t>(w), static_cast<uint32_t>(h), pixels);
    stbi_image_free(pixels);
    if (!texture)
    {
        SPECTRA_LOG_WARN("imgui", std::string("Failed to create ") + label + " Vulkan texture");
        return false;
    }

    uint64_t id = 0;
    if (!register_backend_texture(backend, texture, &id))
    {
        backend.destroy_texture(texture);
        SPECTRA_LOG_WARN("imgui",
                         std::string("Failed to register ") + label + " texture with ImGui");
        return false;
    }

    if (out_texture)
        *out_texture = texture;
    if (out_id)
        *out_id = id;
    if (out_w)
        *out_w = w;
    if (out_h)
        *out_h = h;
    return true;
}

// The red boxes about an id used twice are for the author of a panel, not for its user.
static void no_developer_messages(ImGuiIO& io)
{
    #ifdef NDEBUG
    io.ConfigDebugHighlightIdConflicts = false;
    #else
    (void)io;
    #endif
}

namespace spectra
{
std::unique_ptr<ImGuiIntegration> make_imgui_integration()
{
    return std::make_unique<ImGuiIntegration>();
}

// ─── Lifecycle ──────────────────────────────────────────────────────────────

ImGuiIntegration::ImGuiIntegration() = default;

ImGuiIntegration::~ImGuiIntegration()
{
    shutdown();
}

const ui::ThemeColors& ImGuiIntegration::theme_colors() const
{
    if (theme_mgr_)
        return theme_mgr_->colors();
    return ui::theme();
}

// A panel outside the window has a swapchain of its own.  The colours are the
// same only with the format of the main one (sRGB).
void ImGuiIntegration::use_main_format_for_panels(const VulkanBackend&       backend,
                                                  ImGui_ImplVulkan_InitInfo& ii)
{
    #ifdef IMGUI_IMPL_VULKAN_HAS_DYNAMIC_RENDERING
    const auto* window = backend.active_window();
    if (!window)
        return;
    const auto format     = std::make_shared<const VkFormat>(window->swapchain.image_format);
    panel_surface_format_ = format;
    ii.PipelineInfoForViewports.PipelineRenderingCreateInfo.colorAttachmentCount    = 1;
    ii.PipelineInfoForViewports.PipelineRenderingCreateInfo.pColorAttachmentFormats = format.get();
    #else
    (void)backend;
    (void)ii;
    #endif
}

void ImGuiIntegration::route_panel_window_input()
{
    ui::set_platform_window_events({.created = [this](void* window)
                                    {
                                        if (window_manager_)
                                            window_manager_->adopt_panel_window(window, window_id_);
                                    }});
}

    #ifdef SPECTRA_USE_GLFW
bool ImGuiIntegration::init(VulkanBackend& backend, GLFWwindow* window, bool install_callbacks)
{
    if (initialized_)
        return true;
    if (!window)
        return false;

    glfw_window_    = window;
    layout_manager_ = std::make_unique<LayoutManager>();
    apply_startup_panels();

    IMGUI_CHECKVERSION();
    // In ImGui 1.92.x with RendererHasTextures the atlas must be owned by
    // the context (OwnerContext == ctx). Pass nullptr so CreateContext creates
    // its own atlas. The old shared-atlas workaround is not needed in 1.92.x.
    imgui_context_ = ImGui::CreateContext(nullptr);
    // CreateContext() restores the previous context if one exists (ImGui 1.90+).
    // We must explicitly switch to the new context so load_fonts() and
    // backend init operate on the correct context/atlas.
    ImGui::SetCurrentContext(imgui_context_);

    // Disable ImGui's automatic imgui.ini persistence for this window.  Spectra
    // handles layout/workspace persistence via WorkspaceData (JSON) rather than
    // imgui.ini, so letting ImGui write/read its own .ini file only causes
    // conflicts.
    ImGui::GetIO().IniFilename = nullptr;
    no_developer_messages(ImGui::GetIO());

    // Initialize theme system
    if (theme_mgr_)
        theme_mgr_->ensure_initialized();

    load_fonts();

    // Initialize icon font system (must be AFTER load_fonts so the atlas
    // contains merged FA6 glyphs when IconFont caches font pointers)
    ui::IconFont::instance().initialize();

    apply_modern_style();

    // Wire inspector fonts
    inspector_.set_fonts(font_body_, font_heading_, font_title_);
    data_editor_.set_fonts(font_body_, font_heading_, font_title_);

    ImGui_ImplGlfw_InitForVulkan(window, install_callbacks);
    // Large copies need INCR on X11 to paste into other apps (GLFW has none).
    ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text)
    { platform::set_clipboard_text(text); };

    // ImGui has no crosshair cursor; GLFW does.  Applied by hand over the plot
    // for the zoom / measure / ROI tools (see apply_os_cursor_after_backend).
    // Silence the error callback like ImGui's backend does for its cursors:
    // some platforms lack the shape and return nullptr.
    {
        GLFWerrorfun prev_error_cb = glfwSetErrorCallback(nullptr);
        crosshair_cursor_          = glfwCreateStandardCursor(GLFW_CROSSHAIR_CURSOR);
        arrow_cursor_              = glfwCreateStandardCursor(GLFW_ARROW_CURSOR);
        glfwSetErrorCallback(prev_error_cb);
        #ifndef __EMSCRIPTEN__
        // Emscripten's GLFW port has no glfwGetError.
        (void)glfwGetError(nullptr);
        #endif
    }

    ImGui_ImplVulkan_InitInfo ii{};
    ii.Instance       = backend.instance();
    ii.PhysicalDevice = backend.physical_device();
    ii.Device         = backend.device();
    ii.QueueFamily    = backend.graphics_queue_family();
    ii.Queue          = backend.graphics_queue();
    use_private_imgui_descriptor_pool(ii);
    ii.MinImageCount                = backend.min_image_count();
    ii.ImageCount                   = backend.image_count();
    ii.PipelineInfoMain.RenderPass  = backend.render_pass();
    ii.PipelineInfoMain.MSAASamples = static_cast<VkSampleCountFlagBits>(backend.msaa_samples());

    use_main_format_for_panels(backend, ii);
    ImGui_ImplVulkan_Init(&ii);
    ui::init_platform_windows();
    route_panel_window_input();

    cached_render_pass_ = vk_rp_to_u64(ii.PipelineInfoMain.RenderPass);
    initialized_        = true;
    backend_            = &backend;

    load_logo_textures(backend);

    return true;
}
    #endif   // SPECTRA_USE_GLFW

    #ifdef SPECTRA_USE_SDL3
bool ImGuiIntegration::init_sdl3(VulkanBackend& backend, SDL_Window* window)
{
    if (initialized_)
        return true;
    if (!window)
        return false;

    glfw_window_    = window;
    layout_manager_ = std::make_unique<LayoutManager>();
    apply_startup_panels();

    IMGUI_CHECKVERSION();
    imgui_context_ = ImGui::CreateContext(nullptr);
    ImGui::SetCurrentContext(imgui_context_);
    ImGui::GetIO().IniFilename = nullptr;
    no_developer_messages(ImGui::GetIO());

    if (theme_mgr_)
        theme_mgr_->ensure_initialized();

    load_fonts();
    ui::IconFont::instance().initialize();
    apply_modern_style();

    inspector_.set_fonts(font_body_, font_heading_, font_title_);
    data_editor_.set_fonts(font_body_, font_heading_, font_title_);

    ImGui_ImplSDL3_InitForVulkan(window);

    ImGui_ImplVulkan_InitInfo ii{};
    ii.Instance       = backend.instance();
    ii.PhysicalDevice = backend.physical_device();
    ii.Device         = backend.device();
    ii.QueueFamily    = backend.graphics_queue_family();
    ii.Queue          = backend.graphics_queue();
    use_private_imgui_descriptor_pool(ii);
    ii.MinImageCount                = backend.min_image_count();
    ii.ImageCount                   = backend.image_count();
    ii.PipelineInfoMain.RenderPass  = backend.render_pass();
    ii.PipelineInfoMain.MSAASamples = static_cast<VkSampleCountFlagBits>(backend.msaa_samples());

    use_main_format_for_panels(backend, ii);
    ImGui_ImplVulkan_Init(&ii);
    ui::init_platform_windows();
    route_panel_window_input();

    cached_render_pass_ = vk_rp_to_u64(ii.PipelineInfoMain.RenderPass);
    initialized_        = true;
    backend_            = &backend;

    load_logo_textures(backend);

    return true;
}
    #endif   // SPECTRA_USE_SDL3

bool ImGuiIntegration::init_headless(VulkanBackend& backend, uint32_t width, uint32_t height)
{
    if (initialized_)
        return true;

    headless_       = true;
    layout_manager_ = std::make_unique<LayoutManager>();
    apply_startup_panels();

    IMGUI_CHECKVERSION();
    imgui_context_ = ImGui::CreateContext(nullptr);
    ImGui::SetCurrentContext(imgui_context_);

    // Configure IO for headless operation
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.DeltaTime   = 1.0f / 60.0f;
    io.ConfigFlags |= ImGuiConfigFlags_NavNoCaptureKeyboard;
    // No ini file for headless
    io.IniFilename = nullptr;
    no_developer_messages(io);

    // Initialize theme system
    if (theme_mgr_)
        theme_mgr_->ensure_initialized();

    load_fonts();

    // Initialize icon font system (must be AFTER load_fonts so the atlas
    // contains merged FA6 glyphs when IconFont caches font pointers)
    ui::IconFont::instance().initialize();

    apply_modern_style();

    // Wire inspector fonts
    inspector_.set_fonts(font_body_, font_heading_, font_title_);
    data_editor_.set_fonts(font_body_, font_heading_, font_title_);

    // Skip ImGui_ImplGlfw_* — no GLFW window in headless mode.
    // Only init the Vulkan rendering backend.
    ImGui_ImplVulkan_InitInfo ii{};
    ii.Instance       = backend.instance();
    ii.PhysicalDevice = backend.physical_device();
    ii.Device         = backend.device();
    ii.QueueFamily    = backend.graphics_queue_family();
    ii.Queue          = backend.graphics_queue();
    use_private_imgui_descriptor_pool(ii);
    // ImGui Vulkan backend asserts MinImageCount >= 2. The headless backend
    // uses a single offscreen framebuffer (image_count=1), so clamp to 2.
    ii.MinImageCount                = std::max(backend.min_image_count(), 2u);
    ii.ImageCount                   = std::max(backend.image_count(), 2u);
    ii.PipelineInfoMain.RenderPass  = backend.render_pass();
    ii.PipelineInfoMain.MSAASamples = static_cast<VkSampleCountFlagBits>(backend.msaa_samples());

    ImGui_ImplVulkan_Init(&ii);

    cached_render_pass_ = vk_rp_to_u64(ii.PipelineInfoMain.RenderPass);
    initialized_        = true;
    backend_            = &backend;
    load_logo_textures(backend);
    return true;
}

void ImGuiIntegration::enable_docking()
{
    #ifdef IMGUI_HAS_DOCK
    if (imgui_context_)
    {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(imgui_context_);
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        ImGui::SetCurrentContext(prev);
    }
    #endif
}

void ImGuiIntegration::shutdown()
{
    if (!initialized_)
        return;

    // Switch to this integration's context before tearing down backends,
    // then restore the previous context so the caller is not left with a
    // dangling current context (fixes crash when closing secondary windows).
    ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
    ImGuiContext* this_ctx = imgui_context_;
    if (this_ctx)
        ImGui::SetCurrentContext(this_ctx);

    FileDialogService::instance().cancel_for_context(this_ctx);
    destroy_logo_textures();
    ui::shutdown_platform_windows();
    ImGui_ImplVulkan_Shutdown();
    if (!headless_)
    {
    #ifdef SPECTRA_USE_GLFW
        if (crosshair_cursor_)
        {
            // GLFW resets any window still showing it to the default cursor.
            glfwDestroyCursor(static_cast<GLFWcursor*>(crosshair_cursor_));
            crosshair_cursor_  = nullptr;
            crosshair_applied_ = false;
        }
        if (arrow_cursor_)
        {
            glfwDestroyCursor(static_cast<GLFWcursor*>(arrow_cursor_));
            arrow_cursor_ = nullptr;
        }
        ImGui_ImplGlfw_Shutdown();
    #elif defined(SPECTRA_USE_SDL3)
        ImGui_ImplSDL3_Shutdown();
    #endif
    }
    ImGui::DestroyContext(this_ctx);
    imgui_context_ = nullptr;

    // Restore previous context (if it was a different context)
    if (prev_ctx && prev_ctx != this_ctx)
        ImGui::SetCurrentContext(prev_ctx);
    else
        ImGui::SetCurrentContext(nullptr);

    layout_manager_.reset();
    backend_     = nullptr;
    initialized_ = false;
}

void ImGuiIntegration::on_swapchain_recreated(VulkanBackend& backend)
{
    if (!initialized_)
        return;

    // A host with several canvases calls this between their frames.
    if (imgui_context_)
        ImGui::SetCurrentContext(imgui_context_);
    ImGui_ImplVulkan_SetMinImageCount(backend.min_image_count());

    // Section 3F constraint 5: If the render pass handle changed (e.g. format
    // change on multi-monitor), ImGui holds a stale VkRenderPass.  Re-init the
    // Vulkan backend to pick up the new render pass.  This is a no-op in the
    // common case where recreate_swapchain reuses the render pass handle.
    VkRenderPass current_rp      = backend.render_pass();
    auto         current_rp_bits = vk_rp_to_u64(current_rp);
    if (current_rp_bits != cached_render_pass_ && current_rp != VK_NULL_HANDLE)
    {
        SPECTRA_LOG_WARN(
            "imgui",
            "Render pass changed after swapchain recreation — reinitializing ImGui Vulkan backend");
        ImGui_ImplVulkan_InitInfo ii{};
        ii.Instance       = backend.instance();
        ii.PhysicalDevice = backend.physical_device();
        ii.Device         = backend.device();
        ii.QueueFamily    = backend.graphics_queue_family();
        ii.Queue          = backend.graphics_queue();
        use_private_imgui_descriptor_pool(ii);
        use_main_format_for_panels(backend, ii);
        ii.MinImageCount               = backend.min_image_count();
        ii.ImageCount                  = backend.image_count();
        ii.PipelineInfoMain.RenderPass = current_rp;
        ii.PipelineInfoMain.MSAASamples =
            static_cast<VkSampleCountFlagBits>(backend.msaa_samples());

        ui::rebuild_renderer_backend(
            [&ii]()
            {
                ImGui_ImplVulkan_Shutdown();
                ImGui_ImplVulkan_Init(&ii);
            });

        // Re-register the single shared logo texture after ImGui reinit
        // (corner is an alias — no separate remove/register needed).  Its old
        // descriptor set went away with the backend's private pool in
        // ImGui_ImplVulkan_Shutdown(), so there is nothing to free here.
        welcome_logo_texture_id_ = 0;
        corner_logo_texture_id_  = 0;
        register_backend_texture(backend, welcome_logo_texture_, &welcome_logo_texture_id_);
        corner_logo_texture_id_ = welcome_logo_texture_id_;

        cached_render_pass_ = current_rp_bits;
    }
}

void ImGuiIntegration::set_display_scale(float scale)
{
    // Never smaller than at 96 dpi: the setting is there for that.
    display_scale_ = std::isfinite(scale) ? std::clamp(scale, 1.0f, 4.0f) : 1.0f;
    if (imgui_context_)
        ui::ThemeManager::set_display_scale(*imgui_context_, &display_scale_);
}

// Panels whose lists take the arrow keys.
static bool has_own_keys(ImGuiID panel)
{
    return panel == ImHashStr("##data_sidebar") || panel == ImHashStr(ui::TablePanel::TITLE);
}

void ImGuiIntegration::update_layout(float window_width, float window_height, float dt)
{
    if (layout_manager_)
    {
        if (theme_mgr_)
            layout_manager_->set_ui_scale(theme_mgr_->ui_scale());
        layout_manager_->update(window_width, window_height, dt);
    }
}

bool ImGuiIntegration::close_focused_tool_window()
{
    const ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g || !g->NavWindow)
        return false;
    const std::string_view name = g->NavWindow->RootWindow->Name;
    if (statistics_panel_.is_open() && name == ui::StatisticsPanel::TITLE)
        statistics_panel_.set_open(false);
    else if (cursor_panel_.is_open() && name == ui::CursorPanel::TITLE)
        cursor_panel_.close_by_user();
    else if (limits_panel_.is_open() && name == ui::LimitsPanel::TITLE)
        limits_panel_.set_open(false);
    else if (events_panel_.is_open() && name == ui::EventsPanel::TITLE)
        events_panel_.set_open(false);
    else if (time_shift_panel_.is_open() && name == ui::TimeShiftPanel::TITLE)
        time_shift_panel_.set_open(false);
    else if (layout_session_ && layout_session_->is_visible() && name == LayoutSession::TITLE)
        layout_session_->set_visible(false);
    else
        return false;
    return true;
}

void ImGuiIntegration::draw_cursor_panel()
{
    if (!data_interaction_ || !current_figure_ || !layout_manager_)
        return;
    if (data_interaction_->take_cursor_placed())
        cursor_panel_.cursor_placed();
    const Rect canvas = layout_manager_->canvas_rect();
    const auto action = cursor_panel_.draw(current_figure_,
                                           data_interaction_->cursors_of(*current_figure_),
                                           data_interaction_->axis_link_manager(),
                                           data_interaction_->compare_mode(),
                                           canvas.x + canvas.w - ui::tokens::SPACE_3,
                                           canvas.y + canvas.h - ui::tokens::SPACE_3);
    if (const auto typed = cursor_panel_.take_typed())
        data_interaction_->set_cursor(*current_figure_, typed->id, typed->x);
    switch (action)
    {
        case ui::CursorPanel::Action::None:
            break;
        case ui::CursorPanel::Action::ZoomTo:
            if (command_registry_)
                command_registry_->execute("view.zoom_to_cursors");
            break;
        case ui::CursorPanel::Action::Clear:
            data_interaction_->clear_cursors(*current_figure_);
            break;
        case ui::CursorPanel::Action::Copied:
            if (toasts_)
                toasts_->success(
                    "Copied the cursors",
                    std::to_string(cursor_panel_.table().rows().size()) + " series, tab-separated");
            break;
    }
}

void ImGuiIntegration::set_topics_panel(ui::topics::TopicsPanel* p)
{
    topics_panel_ = p;
    if (topics_panel_)
        topics_panel_->set_level_callback([this](const std::string& topic)
                                          { return limit_monitor_.topic_level(topic); });
}

void ImGuiIntegration::update_limits(const Figure& shown)
{
    limit_monitor_.update(get_figures_ ? get_figures_() : std::vector<const Figure*>{&shown});
    if (data_interaction_)
        data_interaction_->legend().set_limit_monitor(&limit_monitor_);
}

namespace
{

// It takes up the middle third of the plot, or is a twentieth of the view long.
AxisLimits view_of_range(const Axes& axes, double start, double end)
{
    const AxisLimits view    = axes.x_limits();
    const double     least   = std::abs(view.max - view.min) / 20.0;
    const double     missing = std::max(0.0, least - (end - start)) * 0.5;
    const ScaleType  scale   = axes.xscale();
    AxisLimits       x{start - missing, end + missing};
    if (is_log_scale(scale) && x.min <= 0.0)
        x.min = start * 0.9;
    return zoom_limits_centered(scale, x, std::numeric_limits<double>::quiet_NaN(), 3.0);
}

}   // namespace

void ImGuiIntegration::draw_limits_panel()
{
    if (!limits_panel_.is_open() || !current_figure_)
        return;
    place_tool_window(ui::LimitsPanel::TITLE, ui::LimitsPanel::first_size());
    const auto go = limits_panel_.draw(current_figure_, limit_monitor_, undo_manager_);
    if (limits_panel_.take_copied() && toasts_)
        toasts_->success("Copied the violations", "Tab-separated");
    if (go && go->keep)
        events_panel_.ask_to_keep(*go->axes, go->start, go->end);
    if (!go || go->keep || !input_handler_)
        return;
    const AxisLimits x = view_of_range(*go->axes, go->start, go->end);
    input_handler_->zoom_x({go->axes}, x.min, x.max, "Zoom to violation");
}

void ImGuiIntegration::draw_events_panel()
{
    if (events_panel_.is_open())
        place_tool_window(ui::EventsPanel::TITLE, ui::EventsPanel::first_size());
    AxisLinkManager* const links =
        data_interaction_ ? data_interaction_->axis_link_manager() : nullptr;
    const auto action = events_panel_.draw(current_figure_, links, undo_manager_, theme_mgr_);
    if (current_figure_)
        events_panel_.draw_marks(*current_figure_, links, *ui::canvas_overlay_draw_list());
    if (const size_t rows = events_panel_.take_copied(); rows > 0 && toasts_)
        toasts_->success("Copied the list",
                         std::to_string(rows) + (rows == 1 ? " row" : " rows") + ", tab-separated");
    if (events_panel_.take_kept() && data_interaction_)
        data_interaction_->dismiss_region_select();
    if (action && current_figure_)
        run_event_action(*action);
}

void ImGuiIntegration::run_event_action(const ui::EventsPanel::Action& action)
{
    using Kind = ui::EventsPanel::Action::Kind;
    if (action.kind == Kind::ExportList)
    {
        if (csv_export_dialog_)
            csv_export_dialog_->export_list(action.name, action.text);
        return;
    }
    if (!action.axes)
        return;
    AxisLinkManager* const links =
        data_interaction_ ? data_interaction_->axis_link_manager() : nullptr;
    const std::vector<Axes*> plots = events::plots_with_x_of(*current_figure_, *action.axes, links);
    if (action.kind == Kind::CopyData || action.kind == Kind::ExportData)
    {
        if (!csv_export_dialog_)
            return;
        const std::vector<const Axes*> of =
            action.all_plots ? std::vector<const Axes*>(plots.begin(), plots.end())
                             : std::vector<const Axes*>{action.axes};
        if (action.kind == Kind::ExportData)
            csv_export_dialog_->export_region(*current_figure_,
                                              of,
                                              action.start,
                                              action.end,
                                              action.name);
        else
            csv_export_dialog_->copy_region(*current_figure_, of, action.start, action.end);
        return;
    }
    if (!input_handler_)
        return;
    if (action.kind == Kind::ZoomTo)
    {
        const AxisLimits x = view_of_range(*action.axes, action.start, action.end);
        input_handler_->zoom_x(plots, x.min, x.max, "Zoom to event");
        return;
    }
    // Shown as wide as the view is, in the plots that show the same.
    const AxisLimits view = action.axes->x_limits();
    const auto       x    = events::view_with(*action.axes, action.start, action.end);
    if (!x)
        return;
    std::vector<Axes*> same;
    for (Axes* ax : plots)
        if (ax->x_limits().min == view.min && ax->x_limits().max == view.max
            && ax->xscale() == action.axes->xscale())
            same.push_back(ax);
    input_handler_->zoom_x(same, x->min, x->max, "Go to event");
}

void ImGuiIntegration::draw_table_panel()
{
    if (!table_panel_.is_visible())
        return;
    ui::TablePanel::Input in;
    in.figure = current_figure_;
    in.files  = data_sidebar_ ? data_sidebar_->csv_provider() : nullptr;
    if (data_interaction_)
    {
        in.links = data_interaction_->axis_link_manager();
        in.mode  = data_interaction_->compare_mode();
        if (data_interaction_->crosshair_active() && data_interaction_->last_cursor().valid)
        {
            in.crosshair_axes = data_interaction_->active_axes();
            in.crosshair_x    = data_interaction_->crosshair_cursor().data_x;
        }
    }
    const ui::TablePanel::Output out = table_panel_.draw(in);
    if (toasts_ && out.copied > 0)
        toasts_->success(
            "Copied " + std::to_string(out.copied) + (out.copied == 1 ? " cell" : " cells"),
            "Tab-separated");
    if (toasts_ && out.too_much)
        toasts_->warning("Too many cells to copy",
                         "Select fewer of them, or export the figure as CSV.");

    // With the cursors in use a row moves cursor A, else it is marked (draw_overlays()).
    if (const auto& row = out.chosen;
        row && row->axes && data_interaction_ && current_figure_ && row_moves_cursor())
        data_interaction_->put_cursor_a(*current_figure_,
                                        *row->axes.get(),
                                        row->x,
                                        row->series.get());
    if (const auto& row = out.show; row && input_handler_ && current_figure_)
        for (const auto& axes : current_figure_->axes())
        {
            if (!axes || axes.get() != row->axes.get())
                continue;
            const AxisLimits view = axes->x_limits();
            if (row->x >= std::min(view.min, view.max) && row->x <= std::max(view.min, view.max))
                continue;
            const AxisLimits to = zoom_limits_centered(axes->xscale(), view, row->x, 1.0);
            input_handler_->zoom_x({axes.get()}, to.min, to.max, "Go to row");
        }
}

bool ImGuiIntegration::row_moves_cursor() const
{
    return data_interaction_ && current_figure_
           && (data_interaction_->cursors_of(*current_figure_)
               || (input_handler_ && input_handler_->tool_mode() == ToolMode::Cursors));
}

bool ImGuiIntegration::panel_uses_key(int key, int glfw_mods) const
{
    if (!initialized_ || !table_panel_.has_keys())
        return false;
    constexpr int DELETE_KEY = 261;   // GLFW key codes
    return key == DELETE_KEY
           || (key == 'C'
               && Shortcut::platform_mods(glfw_mods, Shortcut::is_mac_platform())
                      == KeyMod::Control);
}

std::vector<Figure*> ImGuiIntegration::figures_shown_first() const
{
    std::vector<Figure*> figures =
        inspector_.live_figures() ? inspector_.live_figures()() : std::vector<Figure*>{};
    std::ranges::stable_partition(figures,
                                  [this](const Figure* f) { return f == current_figure_; });
    if (figures.empty() && current_figure_)
        figures.push_back(current_figure_);
    return figures;
}

Series* ImGuiIntegration::curve_of_file(const std::string& path) const
{
    const ShiftGroup group = shift_group_of_file(figures_shown_first(), path);
    return group ? group.curves.front().series : nullptr;
}

void ImGuiIntegration::open_time_shift_of_file(const std::string& path)
{
    if (Series* const curve = curve_of_file(path))
        open_time_shift(curve);
}

void ImGuiIntegration::draw_time_shift_panel()
{
    if (!time_shift_panel_.is_open() || !current_figure_)
        return;
    place_tool_window(ui::TimeShiftPanel::TITLE, ui::TimeShiftPanel::first_size());
    const auto                  figures = figures_shown_first();
    ui::TimeShiftPanel::Context context{.figure = current_figure_, .figures = figures};
    if (data_interaction_)
    {
        context.cursors = data_interaction_->cursors_of(*current_figure_);
        context.tips    = data_interaction_->markers();
        context.links   = data_interaction_->axis_link_manager();
    }
    context.undo = undo_manager_;
    time_shift_panel_.draw(context);
}

void ImGuiIntegration::place_tool_window(const char* title, ImVec2 size) const
{
    if (!layout_manager_ || ImGui::FindWindowByName(title))
        return;
    std::vector<Rect> taken;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
        if (const std::string_view name = w->Name;
            w->WasActive && (name.starts_with("##legend_") || name == ui::CursorPanel::TITLE))
            taken.push_back({w->Pos.x, w->Pos.y, w->Size.x, w->Size.y});
    const float gap    = ui::tokens::SPACE_3;
    const float tabs   = SplitPane::PANE_TAB_HEIGHT * (theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f);
    const Rect  canvas = layout_manager_->canvas_rect();
    const Rect  area{canvas.x + gap,
                    canvas.y + tabs + gap,
                    canvas.w - 2.0f * gap,
                    canvas.h - tabs - 2.0f * gap};
    ImGui::SetNextWindowPos(ui::shell::tool_window_pos(area, size, taken), ImGuiCond_FirstUseEver);
}

void ImGuiIntegration::draw_layout_session()
{
    if (!layout_session_)
        return;
    layout_session_->poll();
    if (layout_session_->is_visible())
        place_tool_window(LayoutSession::TITLE, LayoutSession::first_size());
    layout_session_->draw();
}

float ImGuiIntegration::timeline_target_height() const
{
    return show_timeline_ && timeline_editor_ && layout_manager_
               ? timeline_panel_height(timeline_height_)
               : 0.0f;
}

bool ImGuiIntegration::timeline_needs_frames(bool figure_is_animated) const
{
    return timeline_editor_
           && (timeline_editor_->is_recording()
               || (timeline_editor_->is_playing() && show_timeline_ && !figure_is_animated));
}

bool ImGuiIntegration::has_active_chrome_animations(bool with_timeline) const
{
    if (layout_manager_ && layout_manager_->is_animating())
        return true;
    if (app_shell_ && app_shell_->panels_settling())
        return true;
    if (pane_tabs_moving_)
        return true;
    if (ui::widgets::any_section_animations_active())
        return true;
    if (theme_mgr_ && theme_mgr_->is_transitioning())
        return true;
    if (mode_transition_ && mode_transition_->is_active())
        return true;
    if (dimension_transition_ && dimension_transition_->is_active())
        return true;
    // Timeline playback moves the playhead (and the panel) every frame.
    if (with_timeline && timeline_editor_
        && (timeline_editor_->is_playing() || timeline_editor_->is_recording()))
        return true;
    // A CSV file parsing on the worker thread: the progress bar moves and the
    // result is picked up on a frame.
    if (csv_load_ || csv_runs_plot_ || !pending_csv_replacements_.empty())
        return true;
    // The same for a large file of a layout, and for a large log.
    if (layout_session_ && layout_session_->loading())
        return true;
    if (log_browser_panel_ && log_browser_panel_->loading())
        return true;
    // Export dialog: the preview debounce and the background render are only
    // picked up on a frame, so keep frames coming until the preview lands.
    if (export_dialog_ && export_dialog_->wants_frames())
        return true;
    // Its numbers follow once the view rests.
    if (statistics_panel_.is_open() && statistics_panel_.waiting())
        return true;
    if (cursor_panel_.wants_frame() || fit_dialog_.wants_frames())
        return true;
    if (table_panel_.wants_frame())
        return true;
    // A long series is read in parts, one per frame.
    if (limit_monitor_.behind())
        return true;
    if (events_panel_.wants_frame())
        return true;
    // The best match of two curves is searched for on another thread.
    if (time_shift_panel_.searching())
        return true;
    // A native file dialog runs as a child process polled once per frame.
    if (FileDialogService::instance().active())
        return true;
    // A press and a release that came together are handled in two frames; what
    // the second one opened (a context menu) needs frames to appear.
    if (frames_due_ > 0)
        return true;
    // The hover tooltip, crosshair, legend rows or region fading: an idle app
    // would keep them half drawn.
    if (data_interaction_ && data_interaction_->fading())
        return true;
    // Modal scrim fading in/out (Settings): ImGui advances the
    // dim ratio per frame, so keep frames coming until it settles.
    if (const ImGuiContext* g = ImGui::GetCurrentContext();
        g && g->DimBgRatio > 0.0f && g->DimBgRatio < 1.0f)
        return true;
    // The FPS badge still reads live after rendering stopped: draw one more
    // frame so it can settle to "Idle".
    if (fps_badge_.needs_settle_frame(ui::FpsBadgeState::Clock::now()))
        return true;
    // Shown on a frame.
    if (toasts_ && UpdateCheck::instance().has_result(*toasts_))
        return true;
    // Toasts age (and fade) per frame; export watches poll the file per frame.
    if (toasts_ && toasts_->needs_frames())
        return true;
    return false;
}

void ImGuiIntegration::set_nav_rail_visible(bool v)
{
    show_nav_rail_ = v;
    if (layout_manager_)
        layout_manager_->set_nav_rail_visible(v);
}

void ImGuiIntegration::set_startup_inspector_visible(bool v)
{
    startup_inspector_visible_ = v;
    apply_startup_panels();
}

void ImGuiIntegration::apply_startup_panels()
{
    if (!layout_manager_)
        return;
    layout_manager_->set_nav_rail_visible(show_nav_rail_);
    layout_manager_->set_inspector_visible(startup_inspector_visible_);
    panel_open_ = startup_inspector_visible_;
}

void ImGuiIntegration::new_frame()
{
    if (!initialized_)
        return;
    pane_tabs_moving_ = false;   // set when the strips are drawn
    ui::finish_undrawn_frame();
    ImGui_ImplVulkan_NewFrame();
    if (mouse_passthrough_)   // the backend sets it from this, on every frame
        ImGui::GetMainViewport()->Flags |= ImGuiViewportFlags_NoInputs;
    #ifdef SPECTRA_USE_GLFW
    apply_os_cursor_before_backend();
    ImGui_ImplGlfw_NewFrame();
    apply_os_cursor_after_backend();
    #elif defined(SPECTRA_USE_SDL3)
    ImGui_ImplSDL3_NewFrame();
    #endif
    restyle_if_theme_changed();
    enable_docking_for_panels();
    ui::update_popup_navigation(panel_keys_ != 0 && !has_own_keys(panel_keys_));
    ui::platform_windows_new_frame();
    {
        const ui::shell::PanelDocking::HostStyle panel_headers;
        ImGui::NewFrame();
    }
    update_panel_keys();
    ui::keep_windows_in_main();
    frames_due_ = ui::frames_due_after_input(*ImGui::GetCurrentContext(), frames_due_);
    if (export_dialog_)
        export_dialog_->poll_exports();

    // Update layout with current window size and delta time
    ImGuiIO& io = ImGui::GetIO();
    update_layout(io.DisplaySize.x, io.DisplaySize.y, io.DeltaTime);
}

// Double-click on a drawn axes title / axis label edits it where it is.
void ImGuiIntegration::draw_plot_label_edit(Figure& figure)
{
    auto find_axes = [&](const Axes* target) -> Axes*
    {
        for (auto& ax : figure.axes_mut())
        {
            if (ax.get() == target)
                return ax.get();
            if (ax && ax->twin() == target)
                return ax->twin();
        }
        return nullptr;
    };
    PlotLabelEdit& edit = plot_label_edit_;

    if (!edit.axes && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)
        && !ImGui::IsAnyItemActive() && !ImGui::IsAnyItemHovered()
        && !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow)
        && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        for (const auto& region : plot_label_regions_)
        {
            const Rect& r = region.rect;
            if (mouse.x < r.x || mouse.x >= r.x + r.w || mouse.y < r.y || mouse.y >= r.y + r.h)
                continue;
            Axes* ax = find_axes(region.axes);
            if (!ax)
                continue;
            edit.axes  = ax;
            edit.kind  = region.kind;
            edit.rect  = r;
            edit.focus = true;
            edit.text  = region.kind == PlotLabelKind::Title    ? ax->get_title()
                         : region.kind == PlotLabelKind::XLabel ? ax->get_xlabel()
                                                                : ax->get_ylabel();
            break;
        }
    }
    if (!edit.axes)
        return;
    // The axes may be gone (figure switched, axes removed) while editing.
    if (find_axes(edit.axes) != edit.axes)
    {
        edit = {};
        return;
    }

    // A text box centred on the label (the Y label is vertical: the box sits
    // on its centre, horizontal, kept inside the window).
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float  scale   = theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f;
    const float  text_w  = ImGui::CalcTextSize(edit.text.c_str()).x;
    const float  box_w   = std::clamp(text_w + 48.0f * scale, 180.0f * scale, 480.0f * scale);
    const float  box_h   = ImGui::GetFrameHeight();
    float        x       = edit.rect.x + edit.rect.w * 0.5f - box_w * 0.5f;
    float        y       = edit.rect.y + edit.rect.h * 0.5f - box_h * 0.5f;
    x                    = std::clamp(x, 4.0f, std::max(4.0f, display.x - box_w - 4.0f));
    y                    = std::clamp(y, 4.0f, std::max(4.0f, display.y - box_h - 4.0f));

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                                   | ImGuiWindowFlags_NoSavedSettings
                                   | ImGuiWindowFlags_AlwaysAutoResize;
    bool commit = false;
    bool cancel = false;
    if (ImGui::Begin("##plot_label_edit", nullptr, flags))
    {
        char buf[512];
        std::snprintf(buf, sizeof(buf), "%s", edit.text.c_str());
        ImGui::SetNextItemWidth(box_w);
        if (edit.focus)
            ImGui::SetKeyboardFocusHere();
        const bool entered = ImGui::InputText(
            "##label",
            buf,
            sizeof(buf),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        edit.text = buf;
        if (entered)
            commit = true;
        else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            cancel = true;
        else if (!edit.focus && !ImGui::IsItemActive())
            commit = true;   // clicked elsewhere: keep the text, like a spreadsheet cell
        edit.focus = false;
    }
    ImGui::End();
    ImGui::PopStyleVar(2);

    if (commit)
    {
        Axes&                    ax     = *edit.axes;
        const ui::AxesPropsState before = ui::capture_axes_props(ax);
        if (edit.kind == PlotLabelKind::Title)
            ax.title(edit.text);
        else if (edit.kind == PlotLabelKind::XLabel)
            ax.xlabel(edit.text);
        else
            ax.ylabel(edit.text);
        ui::push_axes_props_undo(undo_manager_, figure, ax, before, ui::capture_axes_props(ax));
    }
    if (commit || cancel)
        edit = {};
}

// Every theme change goes through ThemeManager (set_theme, transitions, glass,
// UI scale), which bumps theme_version().  ThemeManager can only style the
// ImGui context that is current at that moment, so each window re-applies the
// style before its own frame when the version or the UI scale moved: a theme
// chosen in another window, by undo, by a file or by automation never leaves
// this window with the old widget colours (dark text on a dark panel).
void ImGuiIntegration::restyle_if_theme_changed()
{
    if (!theme_mgr_)
        return;
    const uint32_t version = theme_mgr_->theme_version();
    if (version == applied_theme_version_
        && ImGui::GetStyle().FontScaleMain == theme_mgr_->ui_scale())
        return;
    theme_mgr_->apply_to_imgui();
    applied_theme_version_ = version;
}

// Dear ImGui wants docking on before the frame that docks: a window whose first
// frame already shows a docked panel aborted on its second one.
void ImGuiIntegration::enable_docking_for_panels()
{
    if (app_shell_ && app_shell_->wants_dock_space())
        enable_docking();
}

void ImGuiIntegration::new_frame_headless(const HeadlessFrameInput& input)
{
    if (!initialized_)
        return;

    ImGui::SetCurrentContext(imgui_context_);

    // Manually populate IO — replaces ImGui_ImplGlfw_NewFrame()
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(input.display_w, input.display_h);
    io.DeltaTime   = (input.dt > 0.0f) ? input.dt : (1.0f / 60.0f);

    // Mouse state
    io.MousePos = ImVec2(input.mouse_x, input.mouse_y);
    for (int i = 0; i < 5; ++i)
        io.MouseDown[i] = input.mouse_down[i];
    io.MouseWheel  = input.mouse_wheel;
    io.MouseWheelH = input.mouse_wheel_h;

    // Display scaling
    io.DisplayFramebufferScale = ImVec2(input.dpi_scale, input.dpi_scale);

    ImGui_ImplVulkan_NewFrame();
    restyle_if_theme_changed();
    enable_docking_for_panels();
    ui::update_popup_navigation(panel_keys_ != 0 && !has_own_keys(panel_keys_));
    ImGui::NewFrame();
    update_panel_keys();
    frames_due_ = ui::frames_due_after_input(*ImGui::GetCurrentContext(), frames_due_);
    if (export_dialog_)
        export_dialog_->poll_exports();

    // Update layout with current display size and delta time
    update_layout(input.display_w, input.display_h, io.DeltaTime);
}

void ImGuiIntegration::add_headless_key_event(int key, bool down, int mods)
{
    if (!initialized_ || !imgui_context_)
        return;

    ImGui::SetCurrentContext(imgui_context_);
    ImGuiIO& io = ImGui::GetIO();

    // Sync modifier flags (GLFW_MOD_SHIFT=1, CTRL=2, ALT=4, SUPER=8).
    io.AddKeyEvent(ImGuiMod_Shift, (mods & 1) != 0);
    io.AddKeyEvent(ImGuiMod_Ctrl, (mods & 2) != 0);
    io.AddKeyEvent(ImGuiMod_Alt, (mods & 4) != 0);
    io.AddKeyEvent(ImGuiMod_Super, (mods & 8) != 0);

    ImGuiKey ik = ImGuiKey_None;
    if (key >= 'A' && key <= 'Z')
        ik = static_cast<ImGuiKey>(ImGuiKey_A + (key - 'A'));
    else if (key >= '0' && key <= '9')
        ik = static_cast<ImGuiKey>(ImGuiKey_0 + (key - '0'));
    else
    {
        switch (key)
        {
            case 256:
                ik = ImGuiKey_Escape;
                break;
            case 257:
                ik = ImGuiKey_Enter;
                break;
            case 258:
                ik = ImGuiKey_Tab;
                break;
            case 259:
                ik = ImGuiKey_Backspace;
                break;
            case 260:
                ik = ImGuiKey_Insert;
                break;
            case 261:
                ik = ImGuiKey_Delete;
                break;
            case 262:
                ik = ImGuiKey_RightArrow;
                break;
            case 263:
                ik = ImGuiKey_LeftArrow;
                break;
            case 264:
                ik = ImGuiKey_DownArrow;
                break;
            case 265:
                ik = ImGuiKey_UpArrow;
                break;
            case 266:
                ik = ImGuiKey_PageUp;
                break;
            case 267:
                ik = ImGuiKey_PageDown;
                break;
            case 268:
                ik = ImGuiKey_Home;
                break;
            case 269:
                ik = ImGuiKey_End;
                break;
            case 32:
                ik = ImGuiKey_Space;
                break;
            case 39:
                ik = ImGuiKey_Apostrophe;
                break;
            case 44:
                ik = ImGuiKey_Comma;
                break;
            case 45:
                ik = ImGuiKey_Minus;
                break;
            case 46:
                ik = ImGuiKey_Period;
                break;
            case 47:
                ik = ImGuiKey_Slash;
                break;
            case 59:
                ik = ImGuiKey_Semicolon;
                break;
            case 61:
                ik = ImGuiKey_Equal;
                break;
            case 91:
                ik = ImGuiKey_LeftBracket;
                break;
            case 92:
                ik = ImGuiKey_Backslash;
                break;
            case 93:
                ik = ImGuiKey_RightBracket;
                break;
            case 96:
                ik = ImGuiKey_GraveAccent;
                break;
            case 340:
                ik = ImGuiKey_LeftShift;
                break;
            case 341:
                ik = ImGuiKey_LeftCtrl;
                break;
            case 342:
                ik = ImGuiKey_LeftAlt;
                break;
            case 343:
                ik = ImGuiKey_LeftSuper;
                break;
            case 344:
                ik = ImGuiKey_RightShift;
                break;
            case 345:
                ik = ImGuiKey_RightCtrl;
                break;
            case 346:
                ik = ImGuiKey_RightAlt;
                break;
            case 347:
                ik = ImGuiKey_RightSuper;
                break;
            default:
                if (key >= 290 && key <= 301)   // F1 to F12
                    ik = static_cast<ImGuiKey>(ImGuiKey_F1 + (key - 290));
                else if (key >= 320 && key <= 336)   // keypad 0 to keypad =
                    ik = static_cast<ImGuiKey>(ImGuiKey_Keypad0 + (key - 320));
                break;
        }
    }
    if (ik != ImGuiKey_None)
        io.AddKeyEvent(ik, down);
}

void ImGuiIntegration::add_headless_char(unsigned int codepoint)
{
    if (!initialized_ || !imgui_context_ || codepoint == 0)
        return;

    ImGui::SetCurrentContext(imgui_context_);
    ImGui::GetIO().AddInputCharacter(codepoint);
}

namespace
{

// The view cube of every 3D axes of `figure` (geometry: ui/overlay/view_cube.hpp;
// clicks are handled by InputHandler).
void draw_view_cubes(Figure& figure, ImDrawList* dl, ImFont* font, float ui_scale)
{
    if (!dl)
        return;
    const auto&  c     = ui::theme();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    ImFont*      f     = font ? font : ImGui::GetFont();
    const float  s     = std::clamp(ui_scale, 0.5f, 3.0f);
    for (auto& ax_base : figure.all_axes_mut())
    {
        const auto* ax3d = dynamic_cast<const Axes3D*>(ax_base.get());
        if (!ax3d)
            continue;
        const view_cube::Layout layout = view_cube::compute_layout(*ax3d, s);
        if (!layout.valid)
            continue;
        const view_cube::Hit hit = view_cube::hit_test(layout, mouse.x, mouse.y);

        const char* hovered_face_label = nullptr;
        for (int i = 0; i < layout.visible_count; ++i)
        {
            const view_cube::Face& face =
                layout.faces[static_cast<size_t>(layout.order[static_cast<size_t>(i)])];
            const bool hovered = hit.kind == view_cube::HitKind::Face && hit.preset == face.preset;
            if (hovered)
                hovered_face_label = face.label;
            ImVec2 pts[4];
            float  min_fx = face.x[0];
            float  max_fx = face.x[0];
            for (int k = 0; k < 4; ++k)
            {
                pts[k] = ImVec2(face.x[static_cast<size_t>(k)], face.y[static_cast<size_t>(k)]);
                min_fx = std::min(min_fx, pts[k].x);
                max_fx = std::max(max_fx, pts[k].x);
            }
            // Faces turned away from the viewer are drawn fainter.
            const float shade = 0.55f + 0.45f * std::clamp(face.facing, 0.0f, 1.0f);
            const auto  fill  = hovered ? c.accent_muted.with_alpha(0.6f)
                                        : c.bg_elevated.lerp(c.bg_tertiary, 1.0f - shade);
            dl->AddConvexPolyFilled(pts, 4, ui::to_imu32(fill, hovered ? 0.6f : 0.88f));
            dl->AddPolyline(pts,
                            4,
                            ui::to_imu32(hovered ? c.accent : c.border_strong, 0.9f),
                            ImDrawFlags_Closed,
                            1.0f);

            // Label faces seen head-on enough to fit the word; scale down to
            // prevent longer labels (RIGHT, BACK, BOTTOM) from overflowing.
            const float face_w = max_fx - min_fx;
            if (face.facing > 0.35f && face_w > 10.0f * s)
            {
                float       size        = 10.5f * s * std::clamp(face.facing, 0.8f, 1.0f);
                ImVec2      ts          = f->CalcTextSizeA(size, FLT_MAX, 0.0f, face.label);
                const float max_label_w = face_w * 0.86f;
                if (ts.x > max_label_w && ts.x > 1.0f)
                {
                    size = std::max(7.0f * s, size * (max_label_w / ts.x));
                    ts   = f->CalcTextSizeA(size, FLT_MAX, 0.0f, face.label);
                }
                dl->AddText(f,
                            size,
                            ImVec2(face.center_x - ts.x * 0.5f, face.center_y - ts.y * 0.5f),
                            // Primary ink, at most slightly faded on oblique faces, so the
                            // labels stay readable (secondary ink at facing alpha was ~3:1).
                            ui::to_imu32(c.text_primary, 0.8f + 0.2f * face.facing),
                            face.label);
            }
        }

        if (hovered_face_label)
            ImGui::SetTooltip("Snap to %s view (or drag to orbit)", hovered_face_label);

        // Projection toggle under the cube — uses exact layout.toggle rect.
        const Rect&  t       = layout.toggle;
        const bool   t_hover = hit.kind == view_cube::HitKind::ProjectionToggle;
        const bool   ortho = ax3d->camera().projection_mode == Camera::ProjectionMode::Orthographic;
        const char*  text  = ortho ? "ORTHO" : "PERSP";
        const ImVec2 t0(t.x, t.y);
        const ImVec2 t1(t.x + t.w, t.y + t.h);
        dl->AddRectFilled(t0,
                          t1,
                          ui::to_imu32(t_hover ? c.accent_muted : c.bg_elevated, 0.88f),
                          4.0f * s);
        dl->AddRect(t0,
                    t1,
                    ui::to_imu32(t_hover ? c.accent : c.border_default, 0.9f),
                    4.0f * s,
                    0,
                    1.0f);
        const float  size = 9.5f * s;
        const ImVec2 ts   = f->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        dl->AddText(f,
                    size,
                    ImVec2(t.x + (t.w - ts.x) * 0.5f, t.y + (t.h - ts.y) * 0.5f),
                    ui::to_imu32(t_hover ? c.text_primary : c.text_secondary),
                    text);
        if (t_hover)
            ImGui::SetTooltip("%s",
                              ortho ? "Orthographic projection (click for perspective)"
                                    : "Perspective projection (click for orthographic)");
    }
}

}   // namespace

void ImGuiIntegration::build_ui(Figure& figure, FigureViewModel* vm)
{
    selection_ctx_.prune();
    if (!initialized_)
    {
        SPECTRA_LOG_WARN("ui", "build_ui called but ImGui is not initialized");
        return;
    }

    current_figure_ = &figure;
    // Another window may have changed the shared tool (S2-27).
    if (shared_tool_mode_ && *shared_tool_mode_ != interaction_mode_)
        set_interaction_mode(*shared_tool_mode_);
    // A series selection belongs to the figure it was made on.  Once another
    // figure is active it is dropped, so Show Spectrum, Delete Series and the
    // other selection actions never reach a series on a hidden tab or pane.
    if (selection_ctx_.type == ui::SelectionType::Series && selection_ctx_.figure != &figure)
        selection_ctx_.clear();
    if (pending_log_reveal_)
    {
        // The log file's fields are in the Data sidebar: make sure it shows.
        pending_log_reveal_ = false;
        get_layout_manager().set_left_panel_visible(true);
        if (app_shell_)
            app_shell_->set_panel_visible("core.data", true);
    }
    sync_transform_commands();   // a plugin was loaded, or a formula saved
    inspector_.set_figure_view_model(vm);
    inspector_.set_command_registry(command_registry_);
    inspector_.set_input_handler(input_handler_);
    if (!inspector_.has_plot_as_fn())
        inspector_.set_plot_as_fn([this](Series& s, PlotKind kind)
                                  { plot_inspected_series_as(s, kind); });
    if (input_handler_)
        input_handler_->set_ui_scale(theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f);

    if (app_shell_)
        app_shell_->set_current_figure(&figure);

    if (app_shell_)
        app_shell_->ensure_initialized();

    float dt = ImGui::GetIO().DeltaTime;
    if (theme_mgr_)
    {
        theme_mgr_->update(dt);
        // Resolve palette colours before the legend / inspector read them, for
        // the same plot surface the renderer uses (background override aware).
        const ui::ThemeColors surface = theme_mgr_->plot_surface_colors(figure.style());
        ui::resolve_auto_series_colors(figure,
                                       theme_mgr_->plot_surface_data_palette(figure.style()),
                                       ui::is_light_plot_background(surface),
                                       ui::effective_figure_background(figure.style(), surface));
    }
    ui::widgets::update_section_animations(dt, reduced_motion_);

    update_dock_space();

    // Sync panel_open_ from layout manager so external toggles (commands, undo)
    // that only call set_inspector_visible() also open the panel content.
    if (layout_manager_)
        panel_open_ = layout_manager_->is_inspector_visible();

    // Fade tracks the slide animation so open/close feel cohesive.
    if (layout_manager_)
        panel_anim_ = layout_manager_->inspector_open_amount();

    // Update bottom panel height so canvas shrinks when timeline is open
    if (layout_manager_)
        layout_manager_->slide_bottom_panel(timeline_target_height(), reduced_motion_ ? 0.0f : dt);

    // Opaque chrome backdrops cover the plot clear color in UI zones during
    // live resize when layout briefly lags the swapchain extent.
    draw_chrome_backdrops();

    // Draw all zones using layout manager.
    // An embedding host can turn the command bar, rail and status bar off.
    if (command_bar_visible_)
        draw_command_bar();
    draw_nav_rail();
    // Overlays of open logs follow the plots' Y ranges.
    if (log_browser_panel_)
        log_browser_panel_->update_figure(figure);
    // Plugins: new samples of live series, their overlays.  A copy: an update
    // may add or remove updates.
    if (!frame_updates_.empty())
    {
        const auto updates = frame_updates_;
        for (const auto& [id, fn] : updates)
            if (fn)
                fn(figure);
    }
    // Where each figure is visible, as in the layout of the plots.
    if (layout_manager_)
    {
        const SplitPane* root = dock_system_ ? dock_system_->split_view().root() : nullptr;
        ui::set_figure_area(
            &figure,
            root && root->is_leaf() ? root->content_bounds() : layout_manager_->canvas_rect());
        if (dock_system_ && dock_system_->is_split() && get_figure_ptr_)
            for (const auto& pane : dock_system_->get_pane_infos())
                if (const Figure* shown = get_figure_ptr_(pane.figure_index))
                    ui::set_figure_area(shown, pane.bounds);
    }
    draw_canvas(figure);
    draw_plot_overlays(figure);
    draw_axis_link_indicators(figure);
    draw_axes_context_menu(figure);
    draw_series_rename_popup(figure);
    draw_topic_drop_target(figure);
    draw_log_field_drop_target(figure);
    draw_data_field_drop_target(figure);
    draw_series_drop_target();
    draw_plugin_drop_targets(figure);
    if (app_shell_)
        app_shell_->draw_registered_panels();
    else if (layout_manager_->inspector_animated_width() >= 1.0f)
        draw_inspector(figure);
    draw_inspector_toggle(figure);
    // An edit made in the inspector is recorded when the inspector draws
    // after its widget was released; hidden (or showing the data editor) it
    // does not draw, so record it here.
    inspector_.end_frame(figure);
    if (status_bar_visible_)
        draw_status_bar();
    if (export_dialog_)
        export_dialog_->draw(&figure);
    if (csv_export_dialog_)
        csv_export_dialog_->draw(&figure);
    draw_pane_tab_headers();   // Must run before splitters so pane_tab_hovered_ is set
    draw_split_view_splitters();

    // Draw the timeline via shell panel registry when available.
    if (!app_shell_ && show_timeline_ && timeline_editor_)
        draw_timeline_panel();

    draw_plot_label_edit(figure);

    // Full text of an ellipsized plot title / axis label under the cursor.
    if (!deferred_tooltip_ && !ImGui::IsAnyItemActive() && !ImGui::IsAnyItemHovered()
        && !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow))
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        for (const auto& region : truncated_text_regions_)
        {
            const Rect& r = region.rect;
            if (mouse.x >= r.x && mouse.x < r.x + r.w && mouse.y >= r.y && mouse.y < r.y + r.h)
            {
                deferred_tooltip_ = region.full_text.c_str();
                break;
            }
        }
    }

    // Draw deferred tooltip (command bar, ellipsized plot labels) on top of everything
    if (deferred_tooltip_)
    {
        // Clamp tooltip position to stay within window bounds
        {
            ImVec2 mouse   = ImGui::GetIO().MousePos;
            ImVec2 display = ImGui::GetIO().DisplaySize;
            float  margin  = 8.0f;
            float  est_tip_w =
                ImGui::CalcTextSize(deferred_tooltip_).x + ui::tokens::SPACE_3 * 2.0f + 4.0f;
            float est_tip_h =
                ImGui::GetTextLineHeight() + (ui::tokens::SPACE_2 + 1.0f) * 2.0f + 6.0f;

            // Default: tooltip floats above the cursor (anchored by its bottom).
            // If there isn't room above (e.g. command-bar controls at the top of
            // the screen), drop it below the cursor so it never clips off-screen.
            bool  place_below = (mouse.y - est_tip_h - 4.0f) < margin;
            float pivot_y     = place_below ? 0.0f : 1.0f;
            float tip_y       = place_below ? (mouse.y + 24.0f) : (mouse.y - 4.0f);
            tip_y             = std::clamp(tip_y, margin, display.y - margin);

            // If tooltip would clip right edge, anchor from right side
            if (mouse.x + est_tip_w * 0.5f > display.x - margin)
            {
                float tip_x = display.x - margin;
                ImGui::SetNextWindowPos(ImVec2(tip_x, tip_y),
                                        ImGuiCond_Always,
                                        ImVec2(1.0f, pivot_y));
            }
            else if (mouse.x - est_tip_w * 0.5f < margin)
            {
                float tip_x = margin;
                ImGui::SetNextWindowPos(ImVec2(tip_x, tip_y),
                                        ImGuiCond_Always,
                                        ImVec2(0.0f, pivot_y));
            }
            else
            {
                ImGui::SetNextWindowPos(ImVec2(mouse.x, tip_y),
                                        ImGuiCond_Always,
                                        ImVec2(0.5f, pivot_y));
            }
        }
        ImGui::BeginTooltip();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(ui::tokens::SPACE_3 + 2.0f, ui::tokens::SPACE_2 + 1.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::tokens::RADIUS_MD);
        // Transparent popup bg — frosted glass card is drawn manually below.
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImVec4(theme_colors().text_primary.r,
                                     theme_colors().text_primary.g,
                                     theme_colors().text_primary.b,
                                     theme_colors().text_primary.a));
        {
            ImDrawList* tdl = ImGui::GetWindowDrawList();
            ImVec2      tp0 = ImGui::GetWindowPos();
            ImVec2      tsz = ImGui::GetWindowSize();
            ImVec2      tp1 = ImVec2(tp0.x + tsz.x, tp0.y + tsz.y);
            tdl->PushClipRectFullScreen();
            ui::glass_draw::draw_glass_card(tdl,
                                            tp0,
                                            tp1,
                                            ui::tokens::RADIUS_MD,
                                            theme_colors(),
                                            1.0f,   // opaque: tooltips sit over plot curves
                                            theme_colors().glow_intensity);
            tdl->PopClipRect();
        }
        ImGui::TextUnformatted(deferred_tooltip_);
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);
        ImGui::EndTooltip();
        deferred_tooltip_ = nullptr;   // Clear for next frame
    }

    // Draw data interaction overlays (tooltip, crosshair, markers) into a regular
    // ImGui window so they render behind menus/popups in z-order.
    ImDrawList* overlay_dl = nullptr;
    {
        ImGuiIO& io = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGuiWindowFlags overlay_flags =
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus
            | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBackground
            | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
            | ImGuiWindowFlags_NoInputs;
        if (ImGui::Begin("##overlay_host", nullptr, overlay_flags))
            overlay_dl = ImGui::GetWindowDrawList();
        ImGui::End();
        ImGui::PopStyleVar(2);
    }
    update_limits(figure);
    draw_events_panel();   // its marks go below the overlays
    if (data_interaction_)
    {
        ImGuiIO& io = ImGui::GetIO();
        // Measure turns the crosshair on for its own readout: no compare tooltip.
        data_interaction_->set_compare_suppressed(
            input_handler_ && input_handler_->tool_mode() == ToolMode::Measure);
        data_interaction_->set_cursors_editing(input_handler_
                                               && input_handler_->tool_mode() == ToolMode::Cursors);
        const auto row = row_moves_cursor() ? std::nullopt : table_panel_.marked();
        data_interaction_->mark_x(row ? row->axes.get() : nullptr, row ? row->x : 0.0);
        // The legend marks the rows of the series selected on the canvas.
        std::vector<const Series*> selected;
        if (selection_ctx_.type == ui::SelectionType::Series)
            for (const auto& entry : selection_ctx_.selected_series)
            {
                const Series* s = entry.series;
                if (s)
                    selected.push_back(s);
            }
        data_interaction_->legend().set_selected_series(std::move(selected));
        data_interaction_->draw_overlays(io.DisplaySize.x, io.DisplaySize.y, &figure, overlay_dl);
        const float cube_scale = theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f;
        draw_view_cubes(figure, overlay_dl, font_heading_, cube_scale);

        // In split mode, draw_overlays only draws the active figure's legend,
        // data tips and annotations.  Draw those of every other pane's
        // *visible* figure as well — not of figures behind another tab in a
        // pane, whose stale axes viewports would put ghosts over the visible
        // plots.
        if (dock_system_ && dock_system_->is_split() && get_figure_ptr_)
        {
            auto panes = dock_system_->split_view().all_panes();
            for (auto* pane : panes)
            {
                if (!pane || !pane->is_leaf())
                    continue;
                Figure* fig = get_figure_ptr_(pane->figure_index());
                if (fig && fig != &figure)
                {
                    data_interaction_->draw_legend_for_figure(*fig);
                    data_interaction_->draw_pinned_overlays(*fig, overlay_dl);
                    draw_view_cubes(*fig,
                                    overlay_dl,
                                    font_heading_,
                                    theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f);
                    // An empty figure keeps its "No data yet" hint in any pane.
                    draw_empty_axes_hints(*fig);
                    draw_page_scrollbar(*fig);
                }
            }
        }
    }

    // Draw box zoom overlay — on top of data overlays
    if (box_zoom_overlay_)
    {
        box_zoom_overlay_->update(dt);
        ImGuiIO& io = ImGui::GetIO();
        box_zoom_overlay_->draw(io.DisplaySize.x, io.DisplaySize.y);
    }

    // Draw select rectangle overlay (Select tool rubber-band)
    if (input_handler_ && input_handler_->is_select_rect_active())
    {
        const auto& sr = input_handler_->select_rect();
        auto        x0 = static_cast<float>(std::min(sr.x0, sr.x1));
        auto        y0 = static_cast<float>(std::min(sr.y0, sr.y1));
        auto        x1 = static_cast<float>(std::max(sr.x0, sr.x1));
        auto        y1 = static_cast<float>(std::max(sr.y0, sr.y1));

        ImDrawList* fg     = ui::canvas_overlay_draw_list();
        const auto& colors = theme_colors();
        ImU32       fill   = IM_COL32(static_cast<uint8_t>(colors.selection_fill.r * 255),
                              static_cast<uint8_t>(colors.selection_fill.g * 255),
                              static_cast<uint8_t>(colors.selection_fill.b * 255),
                              40);
        ImU32       border = IM_COL32(static_cast<uint8_t>(colors.selection_border.r * 255),
                                static_cast<uint8_t>(colors.selection_border.g * 255),
                                static_cast<uint8_t>(colors.selection_border.b * 255),
                                200);
        fg->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), fill);
        fg->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), border, 0.0f, 0, 1.0f);
    }

    // Draw measure overlay (Measure tool mode)
    // Crosshair is handled by data_interaction (auto-enabled when entering Measure mode)
    if (input_handler_ && input_handler_->tool_mode() == ToolMode::Measure)
    {
        draw_measure_overlay(figure);
    }

    process_pending_opens();

    // Draw CSV load dialog if open
    if (csv_dialog_open_)
    {
        draw_csv_dialog();
    }

    // Requested layout opens (startup --layout, File > Recent Layouts) and
    // the Data Bindings window.
    draw_layout_session();

    // Draw custom transform dialog if open
    if (custom_transform_dialog_.is_open())
    {
        draw_custom_transform_dialog();
    }

    if (plot_overlay_dialog_.is_open())
    {
        draw_plot_overlay_dialog();
    }

    // Scale / Offset / Clamp / FFT parameters (Transforms menu).  Drawn on its
    // own: it must not depend on another dialog being open.
    if (xform_param_open_)
    {
        draw_transform_params_dialog();
    }

    if (spectrum_options_open_)
        draw_spectrum_options_dialog();
    filter_dialog_.draw();
    fit_dialog_.draw();

    draw_cursor_panel();
    draw_limits_panel();
    draw_time_shift_panel();

    // Statistics of the selection (when it is in this figure) or of every
    // visible series (S5-27).
    if (statistics_panel_.is_open())
    {
        std::vector<const Series*> selected;
        if (selection_ctx_.figure == current_figure_)
        {
            for (const auto& e : selection_ctx_.selected_series)
            {
                const Series* s = e.series;
                if (s)
                    selected.push_back(s);
            }
            if (selected.empty() && selection_ctx_.type == ui::SelectionType::Series
                && selection_ctx_.series)
                selected.push_back(selection_ctx_.series);
        }
        place_tool_window(ui::StatisticsPanel::TITLE, ui::StatisticsPanel::first_size());
        const auto between = data_interaction_ && current_figure_
                                 ? data_interaction_->cursor_range(*current_figure_)
                                 : std::nullopt;
        if (statistics_panel_.draw(current_figure_, selected, between ? &*between : nullptr)
            && toasts_)
        {
            const size_t rows = statistics_panel_.rows().size();
            toasts_->success(
                "Copied statistics",
                std::to_string(rows) + (rows == 1 ? " row" : " rows") + ", tab-separated");
        }
    }

    if (shortcut_sheet_open_)
        draw_shortcut_sheet();
    if (about_open_)
        draw_about_window();

    // Draw plugin / topics panels (legacy path when shell registry is unavailable).
    if (!app_shell_)
    {
        if (show_plugins_panel_)
            draw_plugins_panel();

        if (topics_panel_)
            topics_panel_->draw(current_figure_);
        if (log_browser_panel_)
            log_browser_panel_->draw(current_figure_);
        draw_table_panel();
    }

    // Colour vision preview indicator (only while a preview is on).
    draw_cvd_preview_badge();

    // Draw Settings panel.
    if (settings_panel_)
    {
        settings_panel_->draw();
    }

    // Draw directional dock highlight overlay when another window is dragging a tab over this one
    if (window_manager_ && window_id_ != 0 && window_manager_->drag_target_window() == window_id_)
    {
        auto&       theme     = theme_colors();
        auto        drop_info = window_manager_->cross_window_drop_info();
        ImDrawList* dl        = ui::canvas_overlay_draw_list();

        if (drop_info.zone >= 1 && drop_info.zone <= 5)
        {
            // Draw highlight rect for the active drop zone
            ImU32 highlight_color  = IM_COL32(static_cast<int>(theme.accent.r * 255),
                                             static_cast<int>(theme.accent.g * 255),
                                             static_cast<int>(theme.accent.b * 255),
                                             40);
            ImU32 highlight_border = IM_COL32(static_cast<int>(theme.accent.r * 255),
                                              static_cast<int>(theme.accent.g * 255),
                                              static_cast<int>(theme.accent.b * 255),
                                              160);

            float hx = drop_info.hx;
            float hy = drop_info.hy;
            float hw = drop_info.hw;
            float hh = drop_info.hh;

            dl->AddRectFilled(ImVec2(hx, hy), ImVec2(hx + hw, hy + hh), highlight_color, 4.0f);
            dl->AddRect(ImVec2(hx, hy), ImVec2(hx + hw, hy + hh), highlight_border, 4.0f, 0, 2.0f);

            // Draw a label indicating the action
            const char* label = nullptr;
            switch (drop_info.zone)
            {
                case 1:
                    label = "Split Left";
                    break;
                case 2:
                    label = "Split Right";
                    break;
                case 3:
                    label = "Split Up";
                    break;
                case 4:
                    label = "Split Down";
                    break;
                case 5:
                    label = "Add Tab";
                    break;
                default:
                    break;
            }
            if (label)
            {
                ImVec2 lsz = ImGui::CalcTextSize(label);
                float  lx  = hx + (hw - lsz.x) * 0.5f;
                float  ly  = hy + (hh - lsz.y) * 0.5f;
                float  pad = 10.0f;
                dl->AddRectFilled(ImVec2(lx - pad, ly - pad),
                                  ImVec2(lx + lsz.x + pad, ly + lsz.y + pad),
                                  ui::to_imu32(theme.bg_elevated, 0.92f),
                                  6.0f);
                dl->AddText(ImVec2(lx, ly),
                            IM_COL32(static_cast<int>(theme.accent.r * 255),
                                     static_cast<int>(theme.accent.g * 255),
                                     static_cast<int>(theme.accent.b * 255),
                                     220),
                            label);
            }
        }
    }

    // Extra draw callback: panels of the host
    if (extra_draw_cb_)
        extra_draw_cb_();

    // Draw knobs panel last (above all other windows, user-moveable)
    if (knob_manager_ && !knob_manager_->empty())
    {
        draw_knobs_panel();
    }

    // Toasts, unsaved-changes and recovery prompts (imgui_file_model.cpp).
    draw_file_model_overlays();

    // Draw command palette overlay — must be last to render on top
    if (command_palette_)
    {
        ImGuiIO& io = ImGui::GetIO();
        command_palette_->draw(io.DisplaySize.x, io.DisplaySize.y);
    }

    // After every widget had its say on the cursor this frame.
    update_plot_cursor();

    ui::log_imgui_frame_activations();
}

// ─── Measure tool overlay ───────────────────────────────────────────────────

void ImGuiIntegration::draw_measure_overlay(const Figure& figure)
{
    auto*       dl     = ui::canvas_overlay_draw_list();
    const auto& colors = theme_colors();
    const ImU32 accent = ui::to_imu32(colors.accent, 1.0f);

    // Snap ring: hollow circle around a point that sits on a data sample.
    auto snap_ring = [&](float x, float y)
    {
        dl->AddCircle(ImVec2(x, y), 7.5f, ui::to_imu32(colors.bg_primary, 0.9f), 0, 3.5f);
        dl->AddCircle(ImVec2(x, y), 7.5f, accent, 0, 1.75f);
    };

    Axes*      ax         = input_handler_->measure_axes();
    const bool dragging   = input_handler_->is_measure_dragging();
    const bool has_result = input_handler_->has_measure_result();

    // Hover preview before the first point: show where a press would snap.
    if (!ax && !dragging && !has_result)
    {
        Axes*       hover  = input_handler_->active_axes();
        const auto& cursor = input_handler_->cursor_readout();
        if (hover && cursor.valid)
        {
            double            px      = 0.0;
            double            py      = 0.0;
            Axes*             side    = nullptr;
            const bool        snapped = input_handler_->measure_point_at(cursor.screen_x,
                                                                  cursor.screen_y,
                                                                  px,
                                                                  py,
                                                                  false,
                                                                  &side);
            const AxisMapping map(side ? *side : *hover);
            if (snapped && map.x_drawable(px) && map.y_drawable(py))
                snap_ring(static_cast<float>(map.to_screen_x(px)),
                          static_cast<float>(map.to_screen_y(py)));
        }
        return;
    }
    const Axes* start_axes = input_handler_->measure_start_axes();
    const Axes* end_axes   = input_handler_->measure_end_axes();
    if (!ax || !start_axes || !end_axes || !(dragging || has_result))
        return;
    const auto shows = [ax](const Figure* f)
    {
        return f
               && std::any_of(f->axes().begin(),
                              f->axes().end(),
                              [ax](const auto& a) { return a.get() == ax; });
    };
    const Figure* shown = shows(&figure) ? &figure : nullptr;
    if (!shown && dock_system_ && dock_system_->is_split() && get_figure_ptr_)
        for (const auto& pane : dock_system_->get_pane_infos())
            if (const Figure* f = get_figure_ptr_(pane.figure_index); shows(f))
                shown = f;
    if (!shown)
        return;   // its tab is not in front
    const Rect pane = ui::figure_area(shown);
    dl->PushClipRect(ImVec2(pane.x, pane.y), ImVec2(pane.x + pane.w, pane.y + pane.h), true);
    struct PopClip
    {
        ImDrawList* dl;
        ~PopClip() { dl->PopClipRect(); }
    } const pop_clip{dl};

    // Measure in data space, draw in axis space (log axes stay straight).
    const AxisMapping map(*start_axes);
    const AxisMapping end_map(*end_axes);
    const double      sx = input_handler_->measure_start_data_x();
    const double      sy = input_handler_->measure_start_data_y();
    const double      ex = input_handler_->measure_end_data_x();
    const double      ey = input_handler_->measure_end_data_y();
    if (!map.x_drawable(sx) || !map.y_drawable(sy) || !end_map.x_drawable(ex)
        || !end_map.y_drawable(ey))
        return;
    // Screen positions in double, clipped to the plot before drawing: zoomed
    // far in, an endpoint can sit millions of pixels off screen.
    const Rect&  vp     = ax->viewport();
    const double ax0    = map.to_screen_x(sx);
    const double ay0    = map.to_screen_y(sy);
    const double bx0    = end_map.to_screen_x(ex);
    const double by0    = end_map.to_screen_y(ey);
    auto         inside = [&](double x, double y)
    { return x >= vp.x && x <= vp.x + vp.w && y >= vp.y && y <= vp.y + vp.h; };
    // Draws the visible part of a segment; returns its midpoint when drawn.
    auto clipped_line =
        [&](double x0, double y0, double x1, double y1, ImU32 col, float w, ImVec2* mid = nullptr)
    {
        if (!measure::clip_segment(vp, x0, y0, x1, y1))
            return false;
        dl->AddLine(ImVec2(static_cast<float>(x0), static_cast<float>(y0)),
                    ImVec2(static_cast<float>(x1), static_cast<float>(y1)),
                    col,
                    w);
        if (mid)
            *mid = ImVec2(static_cast<float>((x0 + x1) * 0.5), static_cast<float>((y0 + y1) * 0.5));
        return true;
    };

    if (inside(ax0, ay0))
    {
        dl->AddCircleFilled(ImVec2(static_cast<float>(ax0), static_cast<float>(ay0)), 4.0f, accent);
        if (input_handler_->measure_start_snapped())
            snap_ring(static_cast<float>(ax0), static_cast<float>(ay0));
    }
    if (std::hypot(bx0 - ax0, by0 - ay0) < 1.0)
        return;   // first point only (two-click mode, before moving)

    // Δx / Δy legs (dashed by alpha) and the measurement line.
    const ImU32 leg = ui::to_imu32(colors.accent, 0.45f);
    clipped_line(ax0, ay0, bx0, ay0, leg, 1.0f);
    clipped_line(bx0, ay0, bx0, by0, leg, 1.0f);
    ImVec2 mid;
    if (!clipped_line(ax0, ay0, bx0, by0, ui::to_imu32(colors.accent, 0.86f), 2.0f, &mid))
        return;   // the measurement is entirely off screen
    if (inside(bx0, by0))
    {
        dl->AddCircleFilled(ImVec2(static_cast<float>(bx0), static_cast<float>(by0)), 4.0f, accent);
        if (input_handler_->measure_end_snapped())
            snap_ring(static_cast<float>(bx0), static_cast<float>(by0));
    }

    DataInteraction::draw_measurement_label(
        dl,
        mid.x,
        mid.y,
        measure::measure_tool_lines({start_axes, sx, sy, input_handler_->measure_start_snapped()},
                                    {end_axes, ex, ey, input_handler_->measure_end_snapped()}),
        colors);
}

// ─── Tool mode and plot cursor ──────────────────────────────────────────────

void ImGuiIntegration::set_interaction_mode(ToolMode mode)
{
    interaction_mode_ = mode;
    if (shared_tool_mode_)
        *shared_tool_mode_ = mode;
    if (input_handler_)
        input_handler_->set_tool_mode(mode);
    if (mode == ToolMode::Cursors)
        cursor_panel_.tool_picked();
}

void ImGuiIntegration::set_shared_tool_mode(std::shared_ptr<ToolMode> cell)
{
    shared_tool_mode_ = std::move(cell);
    if (shared_tool_mode_)
        set_interaction_mode(*shared_tool_mode_);
}

void ImGuiIntegration::set_settings_panel(ui::settings::SettingsPanel* p)
{
    settings_panel_ = p;
    if (settings_panel_)
        settings_panel_->set_fonts(font_section_);
}

bool ImGuiIntegration::is_theme_settings_visible() const
{
    return settings_panel_ && settings_panel_->is_visible() && settings_panel_->active_tab() == 0;
}

bool ImGuiIntegration::only_3d_plots() const
{
    return current_figure_ && !first_plot(*current_figure_) && first_axes(*current_figure_);
}

bool ImGuiIntegration::plot_is_3d() const
{
    if (!current_figure_)
        return false;
    // Only compared until the figure is seen to own it: it can be stale after a
    // window closed.
    if (const AxesBase* active = input_handler_ ? input_handler_->active_axes_base() : nullptr)
        for (const auto& ax : current_figure_->all_axes())
            if (ax.get() == active)
                return dynamic_cast<const Axes3D*>(ax.get()) != nullptr;
    return only_3d_plots();
}

std::string ImGuiIntegration::tool_tooltip(const char* label, ToolMode mode) const
{
    const std::string key =
        menu_shortcut_text(shortcut_manager_, command_registry_, tool_command_id(mode));
    if (key.empty())
        return label;
    return std::string(label) + " (" + key + ")";
}

void ImGuiIntegration::update_plot_cursor()
{
    plot_cursor_ = PlotCursor::Default;
    if (!input_handler_)
        return;

    const bool   panning = plot_is_panning(*input_handler_);
    const ImVec2 mouse   = ImGui::GetIO().MousePos;
    bool         over    = false;
    if (!panning && ImGui::IsMousePosValid(&mouse) && !wants_capture_mouse()
        && ImGui::GetMouseCursor() == ImGuiMouseCursor_Arrow)
    {
        over = input_handler_->hit_test_all_axes(mouse.x, mouse.y) != nullptr;
    }
    plot_cursor_ = plot_cursor_for(input_handler_->tool_mode(), over, panning);

    // Axis gutters (tick labels): wheel / drag there acts on that axis only.
    AxisGutter gutter = input_handler_->gutter_drag_axis();
    if (gutter == AxisGutter::None && !panning && !over && ImGui::IsMousePosValid(&mouse)
        && !wants_capture_mouse() && ImGui::GetMouseCursor() == ImGuiMouseCursor_Arrow)
    {
        gutter = input_handler_->hit_test_gutter(mouse.x, mouse.y);
    }
    if (input_handler_->tool_mode() == ToolMode::Cursors && data_interaction_ && current_figure_)
    {
        // Over a line, or with one in hand.
        const auto* plot =
            over ? dynamic_cast<const Axes*>(input_handler_->hit_test_all_axes(mouse.x, mouse.y))
                 : nullptr;
        const double reach =
            InputHandler::MEASURE_SNAP_PX * 0.5 * std::max(1.0f, ui::overlay_scale());
        if (data_interaction_->is_cursor_dragging()
            || (plot && data_interaction_->cursor_at(*current_figure_, *plot, mouse.x, reach)))
        {
            plot_cursor_ = PlotCursor::Default;
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            return;
        }
    }
    if (!panning
        && input_handler_->on_event_edge(
            over ? dynamic_cast<const Axes*>(input_handler_->hit_test_all_axes(mouse.x, mouse.y))
                 : nullptr,
            mouse.x,
            mouse.y))
    {
        plot_cursor_ = PlotCursor::Default;
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        return;
    }
    if (gutter != AxisGutter::None)
    {
        plot_cursor_ = PlotCursor::Default;
        ImGui::SetMouseCursor(gutter == AxisGutter::X ? ImGuiMouseCursor_ResizeEW
                                                      : ImGuiMouseCursor_ResizeNS);
        return;
    }

    switch (plot_cursor_)
    {
        case PlotCursor::Default:
            break;
        case PlotCursor::OpenHand:
            // GLFW/ImGui have no open-hand shape: the hand (pointer) is closest.
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            break;
        case PlotCursor::Grabbing:
            // No grab shape either: the four-way move cursor reads as "dragging".
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            break;
        case PlotCursor::Crosshair:
            // With a GLFW crosshair the backend keeps the arrow and the
            // crosshair is set on the window after it (new_frame).  Without
            // one (SDL3, headless hosts) the arrow is the closest ImGui shape:
            // ResizeAll looks like a cross but already means "dragging".
            ImGui::SetMouseCursor(ImGuiMouseCursor_Arrow);
            break;
        case PlotCursor::Text:
            ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
            break;
    }
}

void ImGuiIntegration::apply_os_cursor_before_backend()
{
    #ifdef SPECTRA_USE_GLFW
    // Leaving the crosshair: restore the arrow (what ImGui's backend believes
    // is set) *before* the backend runs, so a shape it sets this frame (hand,
    // resize) wins.  An explicit arrow, not nullptr: the window's default
    // cursor is inherited from the root window and need not be an arrow.
    if (crosshair_applied_ && plot_cursor_ != PlotCursor::Crosshair && glfw_window_)
    {
        glfwSetCursor(static_cast<GLFWwindow*>(glfw_window_),
                      static_cast<GLFWcursor*>(arrow_cursor_));
        crosshair_applied_ = false;
    }
    #endif
}

void ImGuiIntegration::apply_os_cursor_after_backend()
{
    #ifdef SPECTRA_USE_GLFW
    // ImGui asked for the arrow (update_plot_cursor), which its backend may
    // have just set; put the crosshair over it.  Re-applied every frame since
    // the backend only sets a cursor when ImGui's shape changes.
    if (plot_cursor_ == PlotCursor::Crosshair && crosshair_cursor_ && glfw_window_ && !headless_
        && !(ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_NoMouseCursorChange))
    {
        glfwSetCursor(static_cast<GLFWwindow*>(glfw_window_),
                      static_cast<GLFWcursor*>(crosshair_cursor_));
        crosshair_applied_ = true;
    }
    #endif
}

uint64_t ImGuiIntegration::add_scene_render_callback(SceneRenderCallback cb)
{
    const uint64_t id = next_scene_render_cb_id_++;
    scene_render_cbs_.emplace_back(id, std::move(cb));
    return id;
}

bool ImGuiIntegration::remove_scene_render_callback(uint64_t id)
{
    return std::erase_if(scene_render_cbs_, [id](const auto& e) { return e.first == id; }) > 0;
}

void ImGuiIntegration::for_each_scene_render_callback(
    const std::function<void(const SceneRenderCallback&)>& fn) const
{
    for (const auto& [id, cb] : scene_render_cbs_)
    {
        if (cb)
            fn(cb);
    }
}

uint64_t ImGuiIntegration::add_canvas_drop_target(std::string payload_type, CanvasDropFn fn)
{
    const uint64_t id        = next_canvas_drop_id_++;
    std::string    window_id = "##plugin_drop_" + std::to_string(id);
    canvas_drop_targets_.push_back(
        {id, std::move(payload_type), std::move(window_id), std::move(fn)});
    return id;
}

bool ImGuiIntegration::remove_canvas_drop_target(uint64_t id)
{
    return std::erase_if(canvas_drop_targets_, [id](const auto& t) { return t.id == id; }) > 0;
}

uint64_t ImGuiIntegration::add_welcome_drop_target(std::string payload_type, WelcomeDropFn fn)
{
    // Same id sequence as the canvas targets: an id names one target.
    const uint64_t id = next_canvas_drop_id_++;
    welcome_drop_targets_.push_back({id, std::move(payload_type), std::move(fn)});
    return id;
}

bool ImGuiIntegration::remove_welcome_drop_target(uint64_t id)
{
    return std::erase_if(welcome_drop_targets_, [id](const auto& t) { return t.id == id; }) > 0;
}

uint64_t ImGuiIntegration::add_frame_update(FrameUpdateFn fn)
{
    const uint64_t id = next_scene_render_cb_id_++;
    frame_updates_.emplace_back(id, std::move(fn));
    return id;
}

bool ImGuiIntegration::remove_frame_update(uint64_t id)
{
    return std::erase_if(frame_updates_, [id](const auto& u) { return u.first == id; }) > 0;
}

void ImGuiIntegration::update_dock_space(bool home_screen)
{
    if (!app_shell_ || !layout_manager_)
        return;
    app_shell_->follow_shown_panels();
    if (!app_shell_->wants_dock_space())
    {
        if (dock_canvas_override_)
        {
            layout_manager_->clear_canvas_override();
            dock_canvas_override_ = false;
        }
        return;
    }
    if (dock_canvas_override_)
        layout_manager_->clear_canvas_override();   // dock over the whole workspace
    Rect workspace = layout_manager_->workspace_rect();
    if (home_screen)   // without the nav rail and the sidebar
        workspace = Rect{0.0f, workspace.y, workspace.x + workspace.w, workspace.h};
    const auto central    = app_shell_->submit_dock_space(workspace);
    dock_canvas_override_ = central.has_value();
    if (central)
        layout_manager_->set_canvas_override(*central);
}

void ImGuiIntegration::build_empty_ui()
{
    if (!initialized_)
        return;

    current_figure_ = nullptr;
    limit_monitor_.update(get_figures_ ? get_figures_() : std::vector<const Figure*>{});
    plot_cursor_ = PlotCursor::Default;   // no plot: hand the cursor back
    if (layout_manager_)
        layout_manager_->set_bottom_panel_height(0.0f);   // the Timeline needs a figure

    float dt = ImGui::GetIO().DeltaTime;
    if (theme_mgr_)
        theme_mgr_->update(dt);

    // Draw command bar (menu) so user can create figures / load CSV.
    // Off when an embedding host provides its own menu.
    if (command_bar_visible_)
        draw_command_bar();

    update_dock_space(/*home_screen=*/true);

    // Draw welcome screen with centered logo.  WindowRuntime clears the window
    // to its background colour: a fill here would cover the scene of an add-on.
    const ImGuiIO& io = ImGui::GetIO();
    const float    menu_h =
        ImGui::GetFrameHeight() + 2.0f * (theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f);
    spectra::Rect free_area{0.0f, menu_h, io.DisplaySize.x, io.DisplaySize.y - menu_h};
    if (dock_canvas_override_)
        free_area = layout_manager_->canvas_rect();
    draw_welcome_screen(free_area);

    // CSV files dropped or passed on the command line before any figure exists.
    process_pending_opens();

    // A log file opened from here is browsed in the Data sidebar, which lives
    // next to a figure: give it one to plot into.
    if (pending_log_reveal_ && !log_reveal_figure_requested_)
    {
        log_reveal_figure_requested_ = true;   // build_ui() shows the sidebar
        if (command_registry_)
            command_registry_->execute("figure.new");
        else
            pending_log_reveal_ = false;
    }

    // Draw CSV dialog if open (user may have opened it from the menu)
    if (csv_dialog_open_)
        draw_csv_dialog();

    // A layout may be opened from the welcome screen too (startup --layout).
    draw_layout_session();

    // Panels can be opened while no figure exists: open a log, then drop a field
    // to create one.
    if (app_shell_)
    {
        app_shell_->draw_movable_panels();
    }
    else
    {
        if (show_plugins_panel_)
            draw_plugins_panel();
        if (topics_panel_)
            topics_panel_->draw();
        if (log_browser_panel_)
            log_browser_panel_->draw();
        draw_table_panel();
    }

    // Settings panel can be opened while no figure exists.
    if (settings_panel_)
        settings_panel_->draw();

    // So can the Help menu's shortcut sheet and About window.
    if (shortcut_sheet_open_)
        draw_shortcut_sheet();
    if (about_open_)
        draw_about_window();

    // Welcome-state drop target: allows dragging a topic to auto-create a new figure.
    draw_topic_drop_target_welcome();
    draw_log_field_drop_target_welcome();
    draw_data_field_drop_target_welcome();
    draw_plugin_drop_targets_welcome();

    // Toasts, unsaved-changes and recovery prompts (imgui_file_model.cpp).
    draw_file_model_overlays();

    // Command palette overlay (Ctrl+K / Tools menu) — last so it renders on top.
    if (command_palette_)
        command_palette_->draw(io.DisplaySize.x, io.DisplaySize.y);
}

// ─── Welcome screen logo texture ────────────────────────────────────────────

void ImGuiIntegration::load_logo_textures(VulkanBackend& backend)
{
    if (logo_loaded_)
        return;
    logo_loaded_ = true;   // Don't retry on failure

    const bool welcome_ok = load_embedded_texture(backend,
                                                  SpectraIcon_png_data,
                                                  SpectraIcon_png_size,
                                                  &welcome_logo_texture_,
                                                  &welcome_logo_texture_id_,
                                                  &welcome_logo_width_,
                                                  &welcome_logo_height_,
                                                  "welcome logo");

    // Reuse the same icon for the corner mark (the round dark icon reads well at 24px)
    corner_logo_texture_    = welcome_logo_texture_;
    corner_logo_texture_id_ = welcome_logo_texture_id_;
    corner_logo_width_      = welcome_logo_width_;
    corner_logo_height_     = welcome_logo_height_;
    const bool corner_ok    = welcome_ok;

    if (welcome_ok)
        SPECTRA_LOG_DEBUG("imgui",
                          "Welcome logo texture loaded: {}x{}",
                          welcome_logo_width_,
                          welcome_logo_height_);
    if (corner_ok)
        SPECTRA_LOG_DEBUG("imgui",
                          "Corner logo: reusing welcome texture {}x{}",
                          corner_logo_width_,
                          corner_logo_height_);
}

void ImGuiIntegration::region_action(RegionSelect::Action action,
                                     const Axes&          axes,
                                     double               x_min,
                                     double               x_max)
{
    if (action == RegionSelect::Action::KeepEvent)
    {
        events_panel_.ask_to_keep(axes, x_min, x_max);
        return;
    }
    if (!csv_export_dialog_ || !current_figure_)
        return;
    if (action == RegionSelect::Action::Copy)
    {
        csv_export_dialog_->copy_region(*current_figure_, {&axes}, x_min, x_max);
        return;
    }
    std::vector<const Axes*> plots{&axes};
    if (action == RegionSelect::Action::ExportCsvAll && data_interaction_)
    {
        const auto all =
            events::plots_with_x_of(*current_figure_, axes, data_interaction_->axis_link_manager());
        plots.assign(all.begin(), all.end());
    }
    csv_export_dialog_->export_region(*current_figure_, plots, x_min, x_max);
}

void ImGuiIntegration::open_csv_export_options()
{
    if (csv_export_dialog_ && current_figure_)
        csv_export_dialog_->open(*current_figure_);
}

void ImGuiIntegration::set_export_dialog(ExportOptionsDialog* d)
{
    export_dialog_ = d;
    if (!d)
        return;
    d->set_texture_functions(
        [this](const PreviewImage& img, TextureHandle* out_tex, uint64_t* out_id)
        {
            if (!backend_ || img.rgba.empty())
                return false;
            const TextureHandle tex =
                backend_->create_texture(img.width, img.height, img.rgba.data());
            if (!tex)
                return false;
            uint64_t id = 0;
            if (!register_backend_texture(*backend_, tex, &id))
            {
                backend_->destroy_texture(tex);
                return false;
            }
            *out_tex = tex;
            *out_id  = id;
            return true;
        },
        [this](TextureHandle tex, uint64_t id)
        {
            if (id != 0)
                ImGui_ImplVulkan_RemoveTexture(u64_to_handle<VkDescriptorSet>(id));
            if (backend_ && tex)
                backend_->destroy_texture(tex);
        });
}

void ImGuiIntegration::destroy_logo_textures()
{
    // Corner is an alias of welcome — clear it first without destroying
    corner_logo_texture_id_ = 0;
    corner_logo_texture_    = {};
    corner_logo_width_      = 0;
    corner_logo_height_     = 0;

    if (welcome_logo_texture_id_ != 0)
    {
        ImGui_ImplVulkan_RemoveTexture(u64_to_handle<VkDescriptorSet>(welcome_logo_texture_id_));
        welcome_logo_texture_id_ = 0;
    }

    if (backend_ && welcome_logo_texture_)
    {
        backend_->destroy_texture(welcome_logo_texture_);
        welcome_logo_texture_ = {};
    }

    welcome_logo_width_  = 0;
    welcome_logo_height_ = 0;
}

// Folder the Open dialogs start in: where the most recent data file came from
// (the start page's recent list), else the home folder.
std::string ImGuiIntegration::data_folder() const
{
    if (settings_store_)
    {
        for (const auto& recent : settings_store_->data().recent_files)
        {
            std::error_code ec;
            const auto      dir = std::filesystem::path(recent).parent_path();
            if (!dir.empty() && std::filesystem::is_directory(dir, ec))
                return dir.string();
        }
    }
    return {};
}

void ImGuiIntegration::open_csv_with_dialog()
{
    ask_open_path_async("Open Table",
                        table_file_patterns(),
                        "Tables",
                        data_folder(),
                        [this](const std::string& path) { load_csv_into_dialog(path); });
}

void ImGuiIntegration::open_log_with_dialog(const std::string&                      folder,
                                            std::function<void(const std::string&)> chosen)
{
    if (!log_browser_panel_)
        return;

    // Filters from the registry, e.g. {"*.ulg", "*.mcap"}.
    std::vector<std::string> patterns;
    for (const auto& ext : log_browser_panel_->registry().extensions())
        patterns.push_back("*." + ext);
    ask_open_path_async("Open Log File",
                        std::move(patterns),
                        "Log files",
                        folder.empty() ? data_folder() : folder,
                        [this, chosen = std::move(chosen)](const std::string& path)
                        {
                            if (chosen)
                                chosen(path);
                            open_log_file(path);
                        });
}

bool ImGuiIntegration::open_log_file(const std::string& path)
{
    if (!log_browser_panel_)
        return false;
    // One browser: the Log Browser window when it is on screen, else the
    // docked Data sidebar, which lists the file's fields too ("Log Files").
    // Without a sidebar the window is raised.
    const bool shown      = log_browser_panel_->is_visible();
    const bool in_sidebar = data_sidebar_ && !shown;
    using OpenState       = ui::logs::LogBrowserPanel::OpenState;
    const OpenState state = log_browser_panel_->open(
        path,
        [this, path, in_sidebar](OpenState loaded)
        {
            if (loaded == OpenState::Opened)
                finish_log_open(path, in_sidebar);
            else if (loaded == OpenState::Failed && toasts_)
                toasts_->error("Could not open " + std::filesystem::path(path).filename().string(),
                               log_browser_panel_->status());
        });
    // open() raises the window; panels only change once the file is read.
    log_browser_panel_->set_visible(shown);
    if (state == OpenState::Opened)
        finish_log_open(path, in_sidebar);
    return state != OpenState::Failed;
}

void ImGuiIntegration::finish_log_open(const std::string& path, bool in_sidebar)
{
    if (app_shell_)
        app_shell_->set_panel_visible(in_sidebar ? "core.data" : "core.logs", true);
    pending_log_reveal_          = in_sidebar;
    log_reveal_figure_requested_ = false;
    if (settings_store_)
        settings_store_->add_recent_file(path);
    if (!toasts_ || log_browser_panel_->files().empty())
        return;
    const auto&      file      = log_browser_panel_->files().back();
    const auto&      missing   = file.reader->warnings();
    constexpr size_t MOST_SAID = 3;
    std::string      text;
    for (size_t i = 0; i < missing.size() && i < MOST_SAID; ++i)
        text += (i ? "\n" : "") + missing[i];
    if (missing.size() > MOST_SAID)
        text += "\n" + std::to_string(missing.size() - MOST_SAID) + " more in the Log Browser";
    if (!text.empty())
        toasts_->warning("Not all of " + file.name + " could be read", text);
}

void ImGuiIntegration::open_file_with_dialog()
{
    std::vector<std::string> patterns = table_file_patterns();
    if (log_browser_panel_)
    {
        for (const auto& ext : log_browser_panel_->registry().extensions())
            patterns.push_back("*." + ext);
    }
    patterns.push_back("*.spectra");
    // Non-blocking: zenity / kdialog in a child process, or the in-app path
    // prompt (also under automation).  A failed open toasts in open_path().
    ask_open_path_async("Open File",
                        std::move(patterns),
                        "Data, logs and layouts",
                        data_folder(),
                        [this](const std::string& path) { open_path(path); });
}

bool ImGuiIntegration::open_path(const std::string& path)
{
    csv_drop_points_.erase(path);   // a drop sets its point after this call
    std::error_code ec;
    // A directory is not missing: a plugin may open it (a ROS 2 bag folder).
    if (!std::filesystem::exists(path, ec))
    {
        SPECTRA_LOG_WARN("app", "Cannot open {}: file not found", path);
        if (settings_store_)
            settings_store_->forget_recent_file(path);
        if (open_file_handler_)
            open_file_handler_(path);   // reports it (toast)
        return false;
    }
    if (open_file_handler_)
        return open_file_handler_(path);
    const auto is_log = [this](const std::string& p)
    { return log_browser_panel_ && log_browser_panel_->can_open(p); };
    switch (classify_open_file(path, is_log))
    {
        case OpenFileKind::Csv:
            request_csv_load(path);
            return true;
        case OpenFileKind::Log:
            return open_log_file(path);
        case OpenFileKind::Layout:
            if (!layout_session_)
                return false;
            layout_session_->request_open(path);
            return true;
        case OpenFileKind::Unsupported:
            break;
    }
    SPECTRA_LOG_WARN("app", "Cannot open {}: {}", path, why_not_opened(path));
    return false;
}

void ImGuiIntegration::process_pending_opens()
{
    // Recent-file menu clicks, one frame later.
    if (!pending_open_paths_.empty())
    {
        std::vector<std::string> paths;
        paths.swap(pending_open_paths_);
        for (const auto& p : paths)
            open_path(p);
    }

    // Deferred CSV open request (canvas welcome button).
    if (pending_open_csv_)
    {
        pending_open_csv_ = false;
        open_csv_with_dialog();
    }

    // CSV files dropped via OS drag-and-drop (or given on the command line),
    // one column picker at a time.
    if (csv_load_)
    {
        // Worker finished?  Hand the data to the picker.
        if (csv_load_->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            auto              data     = std::make_shared<const CsvData>(csv_load_->result.get());
            const std::string path     = csv_load_->path;
            const std::string replaces = csv_load_->replaces;
            csv_load_.reset();
            csv_loaded(path, replaces, std::move(data));
        }
    }
    read_csv_runs();
    if (!csv_load_ && !pending_csv_replacements_.empty())
    {
        csv_replacement_ = std::move(pending_csv_replacements_.front());
        pending_csv_replacements_.pop_front();
        start_csv_load(csv_replacement_.to, csv_replacement_.options, csv_replacement_.from);
    }
    draw_csv_loading();
    // The same for a large log.
    if (log_browser_panel_)
    {
        log_browser_panel_->poll_loading();
        if (!csv_load_)
            draw_log_loading();
    }
    if (!csv_dialog_open_ && !csv_load_ && !csv_runs_plot_ && !pending_csv_loads_.empty())
    {
        std::string path = std::move(pending_csv_loads_.front());
        pending_csv_loads_.pop_front();
        load_csv_into_dialog(path);
    }
}

void ImGuiIntegration::show_topics_panel()
{
    if (app_shell_)
        app_shell_->set_panel_visible("core.topics", true);
    if (topics_panel_)
        topics_panel_->set_visible(true);
}

void ImGuiIntegration::run_welcome_action(const std::string& id)
{
    if (id == WELCOME_OPEN_FILE_ID)
        open_file_with_dialog();
    else if (id == WELCOME_TOPICS_ID)
        show_topics_panel();
    else if (command_registry_)
        command_registry_->execute(id);
}

void ImGuiIntegration::request_csv_load(const std::string& path)
{
    // A new batch starts when nothing is open, loading or waiting.
    if (!csv_dialog_open_ && !csv_load_ && !csv_runs_plot_ && pending_csv_loads_.empty())
    {
        csv_batch_total_ = 0;
        csv_batch_index_ = 0;
    }
    ++csv_batch_total_;
    pending_csv_loads_.push_back(path);
    if (csv_dialog_open_)
        find_csv_runs({path});
}

// "imu.csv" of the command line: series remember their file by its path.
static std::string absolute_path(const std::string& file)
{
    std::error_code ec;
    return std::filesystem::path(file).is_relative()
               ? std::filesystem::absolute(file, ec).lexically_normal().string()
               : file;
}

void ImGuiIntegration::find_csv_runs(const std::deque<std::string>& files)
{
    const CsvData* first = csv_picker_.data();
    if (!csv_data_loaded_ || !first)
        return;
    for (const std::string& file : files)
    {
        // The same file again is no other run.
        const std::string path = absolute_path(file);
        const auto        is   = [&](const std::string& f) { return absolute_path(f) == path; };
        if (path != csv_file_path_ && std::ranges::none_of(csv_runs_, is)
            && csv_file_columns(path, first->options) == first->headers)
            csv_runs_.push_back(file);
    }
}

void ImGuiIntegration::leave_csv_picker()
{
    csv_dialog_open_ = false;
    // Cancelled for all of them.
    if (csv_more_files() == 0)
        return;
    csv_batch_index_ += csv_runs_.size();
    for (const std::string& file : csv_runs_)
        std::erase(pending_csv_loads_, file);
    csv_runs_.clear();
}

void ImGuiIntegration::read_csv_runs()
{
    while (csv_runs_plot_ && !csv_load_)
    {
        if (!csv_runs_plot_->files.empty())
        {
            const std::string path = absolute_path(csv_runs_plot_->files.front());
            csv_runs_plot_->files.pop_front();
            const CsvOptions options = csv_runs_plot_->request.data->options;
            start_csv_load(path, options, {}, csv_runs_plot_->large);
            continue;
        }
        CsvRunsPlot done = std::move(*csv_runs_plot_);
        csv_runs_plot_.reset();
        // The plots may have changed while the files were read.
        if (done.request.layout == CsvPlotLayout::MatchByName)
        {
            const auto on = current_figure_ ? csv_axes_with_columns(*current_figure_, done.request)
                                            : std::vector<Axes*>{nullptr};
            if (std::find(on.begin(), on.end(), nullptr) != on.end())
                done.request.layout = CsvPlotLayout::NewFigure;
        }
        plot_csv_request(done.request);
        // Those with other columns than their first rows showed get a picker.
        for (auto it = done.other_columns.rbegin(); it != done.other_columns.rend(); ++it)
            pending_csv_loads_.push_front(*it);
        csv_batch_index_ -= std::min(csv_batch_index_, done.other_columns.size());
        if (toasts_ && done.with_problems > 0)
            toasts_->warning(done.with_problems == 1
                                 ? std::string("One of the files has a problem")
                                 : std::to_string(done.with_problems) + " files have problems",
                             done.problems);
    }
}

void ImGuiIntegration::add_csv_run(const std::string& path, std::shared_ptr<const CsvData> data)
{
    CsvRunsPlot&            plot      = *csv_runs_plot_;
    const CsvData&          first     = *plot.request.data;
    static constexpr size_t MOST_SAID = 3;
    const auto              problem   = [&](const std::string& text)
    {
        if (++plot.with_problems <= MOST_SAID)
            plot.problems += (plot.problems.empty() ? "" : "\n")
                             + std::filesystem::path(path).filename().string() + ": " + text;
        else if (plot.with_problems == MOST_SAID + 1)
            plot.problems += "\n...";
    };
    if (!data || !data->error.empty())
    {
        problem(data ? data->error : "could not read the file");
        return;
    }
    // A computed x is a column more.
    const size_t in_file = first.num_cols - (first.x_formula.empty() ? 0 : 1);
    if (!std::ranges::equal(data->headers, std::span(first.headers).first(in_file)))
    {
        plot.other_columns.push_back(path);
        return;
    }
    std::string error;
    data = csv_with_x_like(first, plot.request.x_col, std::move(data), &error);
    if (!data)
    {
        problem(error);
        return;
    }
    plot.request.more.push_back({path, data});
    if (const std::string text = csv_run_problems(plot.request, plot.request.more.back());
        !text.empty())
        problem(text);
    if (settings_store_)
        settings_store_->add_recent_file(path);
    if (auto* csv = data_sidebar_ ? data_sidebar_->csv_provider() : nullptr)
    {
        csv->add_file(path, data);
        csv->replace_data(path, data);
        csv->set_x_column(csv->file_id(path, &data->options.table), plot.request.x_col);
    }
}

const CsvData& ImGuiIntegration::csv_data() const
{
    static const CsvData empty;
    return csv_picker_.data() ? *csv_picker_.data() : empty;
}

std::string ImGuiIntegration::csv_dialog_title() const
{
    const size_t slash = csv_file_path_.find_last_of("/\\");
    std::string  title =
        "Plot columns from "
        + (slash == std::string::npos ? csv_file_path_ : csv_file_path_.substr(slash + 1));
    if (const size_t more = csv_more_files())
        title += " + " + std::to_string(more) + (more == 1 ? " file" : " files");
    else if (csv_batch_total_ > 1 && csv_batch_index_ >= 1)
        title += " (" + std::to_string(csv_batch_index_) + " of " + std::to_string(csv_batch_total_)
                 + ")";
    return visual_order(title);
}

void ImGuiIntegration::load_csv_into_dialog(const std::string& file)
{
    // Chosen in the file dialog while the files of a plot are read: after them.
    if (csv_runs_plot_)
    {
        request_csv_load(file);
        return;
    }
    const std::string path = absolute_path(file);
    // Opened directly (file dialog, automation) rather than from the queue.
    if (csv_batch_total_ == 0 || csv_batch_index_ >= csv_batch_total_)
    {
        csv_batch_total_ = 1;
        csv_batch_index_ = 0;
    }
    ++csv_batch_index_;
    csv_file_path_      = path;
    csv_data_loaded_    = false;
    csv_import_options_ = false;
    csv_reload_count_   = 0;
    csv_listed_         = 0;
    csv_apply_to_all_   = true;
    csv_error_.clear();
    start_csv_load(path, {});
}

void ImGuiIntegration::csv_loaded(const std::string&             path,
                                  const std::string&             replaces,
                                  std::shared_ptr<const CsvData> data)
{
    if (!replaces.empty())
        finish_csv_replacement(std::move(data));
    else if (csv_runs_plot_)
        add_csv_run(path, std::move(data));
    else
        finish_csv_load(path, std::move(data));
}

void ImGuiIntegration::start_csv_load(const std::string& path,
                                      const CsvOptions&  options,
                                      const std::string& replaces,
                                      bool               on_worker)
{
    if (table_work_bytes(path) < CSV_ASYNC_BYTES && !on_worker)
    {
        csv_loaded(path,
                   replaces,
                   std::make_shared<const CsvData>(parse_csv(path, nullptr, nullptr, options)));
        return;
    }
    csv_load_           = std::make_unique<CsvLoadJob>();
    csv_load_->path     = path;
    csv_load_->replaces = replaces;
    csv_load_->result =
        std::async(std::launch::async,
                   [path, options, progress = &csv_load_->progress, cancel = &csv_load_->cancel]()
                   { return parse_csv(path, progress, cancel, options); });
}

void ImGuiIntegration::finish_csv_load(const std::string& path, std::shared_ptr<const CsvData> data)
{
    if (csv_data_loaded_ && data && !data->error.empty())
    {
        // Read again with other options, which do not fit: back to the picker.
        const std::string& table = data->options.table;
        if (toasts_)
            toasts_->error(table != csv_data().options.table
                               ? "Could not load " + table
                               : "These import options do not fit the file",
                           data->error);
        csv_dialog_open_ = true;
        return;
    }
    // Plotted before, and it is another file now, or nobody knows (a layout,
    // or closed in the Data panel): offer to replace its curves.
    if (const auto* csv = data_sidebar_ ? data_sidebar_->csv_provider() : nullptr;
        !csv_data_loaded_ && csv && inspector_.live_figures()
        && (csv->file_id(path) == 0 || csv->curves_outdated(path)))
        csv_reload_count_ = count_csv_series(inspector_.live_figures()(), path);
    csv_file_path_   = path;
    csv_error_       = data ? data->error : "Could not read the file";
    csv_data_loaded_ = csv_error_.empty();
    csv_picker_.reset(csv_data_loaded_ ? data : nullptr);
    csv_runs_.clear();
    find_csv_runs(pending_csv_loads_);
    if (!csv_data_loaded_)
    {
        // Nothing to pick from: say why and move on to the next queued file.
        const size_t      slash = path.find_last_of("/\\");
        const std::string name  = slash == std::string::npos ? path : path.substr(slash + 1);
        if (toasts_)
            toasts_->error("Could not load " + name, csv_error_);
        // Without a toast queue the picker itself shows the error.
        csv_dialog_open_      = toasts_ == nullptr;
        csv_dialog_appearing_ = csv_dialog_open_;
        return;
    }
    if (settings_store_ && !is_stdin_file(path))
        settings_store_->add_recent_file(path);
    csv_dialog_open_      = true;
    csv_dialog_appearing_ = true;
    // Not read as a plain table: the choices are at hand.
    if (!csv_problems(*data).empty()
        || (!data->first_lines.empty() && data->header_line > data->first_lines.front().first
            && !data->names_in_comment))
        csv_import_options_ = true;
    // Loaded files stay browsable in the Data sidebar (same data, not a copy).
    if (auto* csv = data_sidebar_ ? data_sidebar_->csv_provider() : nullptr)
    {
        // Another table of the file was chosen: one that was only looked at goes.
        const uint64_t was = csv->file_id(csv_file_path_, &data->options.table);
        const uint64_t now = csv->add_file(csv_file_path_, std::move(data));
        if (csv_listed_ != 0 && csv_listed_ != was)
            csv->remove_file(csv_listed_);
        csv_listed_ = was == 0 || was == csv_listed_ ? now : 0;
    }
    if (csv_read_cb_)
        csv_read_cb_(csv_file_path_);
}

std::string ImGuiIntegration::csv_match_problem() const
{
    const CsvData* data = csv_picker_.data();
    if (!data || !current_figure_)
        return "There is no plot yet";
    if (csv_picker_.kind() == PlotKind::Histogram)
        return "Histograms get plots of their own";
    const std::vector<int> columns   = csv_picker_.selected_in_column_order();
    const bool             by_column = csv_picker_.x_source() == CsvXSource::Column;
    const auto             on        = csv_axes_with_columns(*current_figure_,
                                          *data,
                                          csv_picker_.x_col(),
                                          by_column ? std::string() : csv_picker_.x_formula(),
                                          columns);
    for (size_t i = 0; i < on.size(); ++i)
        if (!on[i])
            return "No plot shows " + data->header(static_cast<size_t>(columns[i])) + " against "
                   + csv_picker_.x_name();
    return {};
}

std::string ImGuiIntegration::csv_plot_problem() const
{
    std::string problem = csv_picker_.blocked_reason();
    if (problem.empty() && csv_picker_.z_col() < 0
        && csv_picker_.layout(csv_target_has_other_data()) == CsvPlotLayout::MatchByName)
        problem = csv_match_problem();
    return problem;
}

bool ImGuiIntegration::csv_target_has_other_data() const
{
    return current_figure_ && figure_has_other_data(*current_figure_, csv_file_path_);
}

const WelcomeRecent& ImGuiIntegration::recent()
{
    static const std::vector<std::string> none;
    recent_.update(settings_store_ ? settings_store_->data().recent_files : none,
                   layout_session_ ? layout_session_->recent().entries() : none);
    return recent_;
}

void ImGuiIntegration::draw_welcome_screen(const spectra::Rect& area)
{
    namespace tokens   = ui::tokens;
    const auto& colors = theme_colors();
    ImDrawList* bg     = ImGui::GetBackgroundDrawList();

    // Sizes below are for 100 %.
    const float scale = theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f;

    const float content_h = std::max(0.0f, area.h);
    const float cx        = std::floor(area.x + area.w * 0.5f);

    ImFont*     body_font    = ImGui::GetFont();
    const float body_size    = ImGui::GetFontSize();
    ImFont*     title_font   = font_title_ ? font_title_ : body_font;
    const float title_size   = (font_title_ ? font_title_->LegacySize * 1.35f : 24.0f) * scale;
    ImFont*     heading_font = font_heading_ ? font_heading_ : body_font;
    const float heading_size = (font_heading_ ? font_heading_->LegacySize : 12.0f) * scale;
    const float small_size   = 12.0f * scale;

    // Draws `text` centred on cx, measured at the same size it is drawn with.
    auto centered_text = [&](ImFont* font, float size, float y, ImU32 col, const char* text)
    {
        ImVec2 sz = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        bg->AddText(font, size, ImVec2(std::floor(cx - sz.x * 0.5f), y), col, text);
    };
    // `text` shortened with an ellipsis to fit `max_w` at the body font size.
    auto fit_text = [&](const std::string& text, float max_w) -> std::string
    {
        if (max_w <= 0.0f)
            return {};
        if (body_font->CalcTextSizeA(body_size, FLT_MAX, 0.0f, text.c_str()).x <= max_w)
            return text;
        std::string out = text;
        while (!out.empty())
        {
            out.pop_back();
            const std::string candidate = out + "\xE2\x80\xA6";
            if (body_font->CalcTextSizeA(body_size, FLT_MAX, 0.0f, candidate.c_str()).x <= max_w)
                return candidate;
        }
        return {};
    };

    const std::vector<WelcomeAction> actions =
        build_welcome_actions(command_registry_, shortcut_manager_);
    // Coming back to the start page: a file may have been saved as something else.
    if (welcome_frame_ != ImGui::GetFrameCount() - 1)
        recent_.recheck();
    welcome_frame_                        = ImGui::GetFrameCount();
    std::vector<WelcomeRecentItem> recent = this->recent().items();

    // ── Geometry ──
    // Two columns side by side when they fit, otherwise stacked; the logo and
    // then recent rows give way on short windows.
    const float row_h    = std::floor(ImGui::GetFrameHeight() + 6.0f * scale);
    const float header_h = std::floor(heading_size + (tokens::SPACE_3 + 1.0f) * scale);
    const float side     = tokens::SPACE_6 * scale;
    const float col_gap  = tokens::SPACE_12 * scale;
    const float wide_col = 300.0f * scale;
    const bool  two_cols = area.w >= 2.0f * wide_col + col_gap + 2.0f * side;
    const float col_w =
        two_cols ? wide_col
                 : std::max(160.0f * scale, std::min(360.0f * scale, area.w - 2.0f * side));
    const float footer_h      = 64.0f * scale;
    const float avail_h       = std::max(0.0f, content_h - footer_h - tokens::SPACE_4 * scale);
    const float start_h       = header_h + row_h * static_cast<float>(actions.size());
    const float subtitle_size = small_size;
    float       logo_sz       = std::clamp(content_h * 0.16f, 72.0f * scale, 128.0f * scale);
    bool        show_logo     = welcome_logo_texture_id_ != 0;
    bool        show_hero     = true;
    const float hero_gap      = tokens::SPACE_8 * scale;

    auto hero_height = [&]()
    {
        if (!show_hero)
            return 0.0f;
        float h = title_size + tokens::SPACE_1 * scale + subtitle_size + hero_gap;
        if (show_logo)
            h += logo_sz + tokens::SPACE_4 * scale;
        return h;
    };
    auto cols_height = [&](size_t recent_rows)
    {
        const float recent_h =
            header_h + row_h * static_cast<float>(std::max<size_t>(1, recent_rows));
        return two_cols ? std::max(start_h, recent_h)
                        : start_h + tokens::SPACE_6 * scale + recent_h;
    };

    size_t recent_rows = recent.size();
    if (hero_height() + cols_height(recent_rows) > avail_h)
        show_logo = false;
    while (recent_rows > 1 && hero_height() + cols_height(recent_rows) > avail_h)
        --recent_rows;
    if (hero_height() + cols_height(recent_rows) > avail_h)
        show_hero = false;
    recent.resize(std::min(recent.size(), recent_rows));

    const float total_h = hero_height() + cols_height(recent_rows);
    float       y       = area.y + std::max(tokens::SPACE_4 * scale, (avail_h - total_h) * 0.45f);

    // ── Logo, title, subtitle ──
    if (show_hero)
    {
        if (show_logo)
        {
            const float lx = cx - logo_sz * 0.5f;
            bg->AddCircleFilled(ImVec2(cx, y + logo_sz * 0.5f),
                                logo_sz * 0.62f,
                                ui::to_imu32(colors.accent, 0.06f),
                                96);
            bg->AddImage(imgui_texture_id_from_u64(welcome_logo_texture_id_),
                         ImVec2(lx, y),
                         ImVec2(lx + logo_sz, y + logo_sz));
            y += logo_sz + tokens::SPACE_4 * scale;
        }
        centered_text(title_font, title_size, y, ui::to_imu32(colors.text_primary), "Spectra");
        y += title_size + tokens::SPACE_1 * scale;
        centered_text(body_font,
                      subtitle_size,
                      y,
                      ui::to_imu32(colors.text_secondary, 0.86f),
                      "GPU-accelerated plotting of data files, logs and live streams");
        y += subtitle_size + hero_gap;
    }

    // ── Columns ──
    const ImGuiWindowFlags col_flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoBringToFrontOnFocus
        | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollWithMouse;

    // Column header: small upper-case label over a hairline.
    auto column_header = [&](const char* label)
    {
        ImDrawList*  dl  = ImGui::GetWindowDrawList();
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        dl->AddText(heading_font,
                    heading_size,
                    ImVec2(pos.x + tokens::SPACE_2 * scale, pos.y),
                    ui::to_imu32(colors.text_tertiary),
                    label);
        const float line_y = std::floor(pos.y + header_h - tokens::SPACE_2 * scale) + 0.5f;
        dl->AddLine(ImVec2(pos.x, line_y),
                    ImVec2(pos.x + col_w, line_y),
                    ui::to_imu32(colors.border_subtle),
                    scale);
        ImGui::Dummy(ImVec2(col_w, header_h));
    };

    // One clickable row: icon, label, dimmed detail, right-aligned tag/shortcut.
    auto row = [&](const char*        id,
                   uint16_t           icon,
                   bool               accent_icon,
                   const std::string& label,
                   const std::string& detail,
                   const std::string& right) -> bool
    {
        ImDrawList*  dl      = ImGui::GetWindowDrawList();
        const ImVec2 pos     = ImGui::GetCursorScreenPos();
        const bool   clicked = ImGui::InvisibleButton(id, ImVec2(col_w, row_h));
        const bool   hovered = ImGui::IsItemHovered();
        const bool   active  = ImGui::IsItemActive();
        if (hovered)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (hovered || active)
            dl->AddRectFilled(pos,
                              ImVec2(pos.x + col_w, pos.y + row_h),
                              ui::to_imu32(colors.accent, active ? 0.18f : 0.10f),
                              tokens::RADIUS_MD * scale);

        const float pad    = tokens::SPACE_2 * scale;
        const float text_y = std::floor(pos.y + (row_h - body_size) * 0.5f);
        float       x      = pos.x + pad;
        if (icon != 0)
        {
            const float icon_sz = 14.0f * scale;
            if (ImFont* ifont = ui::icon_font(icon_sz))
            {
                const char*  glyph = ui::icon_str(static_cast<ui::Icon>(icon));
                const ImVec2 isz   = ifont->CalcTextSizeA(icon_sz, FLT_MAX, 0.0f, glyph);
                dl->AddText(ifont,
                            icon_sz,
                            ImVec2(std::floor(x + (18.0f * scale - isz.x) * 0.5f),
                                   std::floor(pos.y + (row_h - isz.y) * 0.5f)),
                            accent_icon || hovered ? ui::to_imu32(colors.accent)
                                                   : ui::to_imu32(colors.text_secondary),
                            glyph);
            }
            x += (18.0f + tokens::SPACE_3) * scale;
        }

        float right_w = 0.0f;
        if (!right.empty())
        {
            right_w = body_font->CalcTextSizeA(small_size, FLT_MAX, 0.0f, right.c_str()).x;
            dl->AddText(body_font,
                        small_size,
                        ImVec2(pos.x + col_w - pad - right_w,
                               std::floor(pos.y + (row_h - small_size) * 0.5f)),
                        ui::to_imu32(colors.text_tertiary),
                        right.c_str());
            right_w += tokens::SPACE_3 * scale;
        }

        const float       text_max = pos.x + col_w - pad - right_w;
        const std::string shown    = fit_text(label, text_max - x);
        dl->AddText(body_font,
                    body_size,
                    ImVec2(x, text_y),
                    ui::to_imu32(colors.text_primary),
                    visual_order(shown).c_str());
        if (!detail.empty() && shown == label)
        {
            const float label_w =
                body_font->CalcTextSizeA(body_size, FLT_MAX, 0.0f, label.c_str()).x;
            const float       dx = x + label_w + tokens::SPACE_2 * scale;
            const std::string d  = fit_text(detail, text_max - dx);
            if (!d.empty())
                dl->AddText(body_font,
                            body_size,
                            ImVec2(dx, text_y),
                            ui::to_imu32(colors.text_tertiary),
                            visual_order(d).c_str());
        }
        return clicked;
    };

    const float cols_w   = two_cols ? 2.0f * col_w + col_gap : col_w;
    const float start_x  = std::floor(cx - cols_w * 0.5f);
    const float recent_x = two_cols ? start_x + col_w + col_gap : start_x;
    const float recent_y = two_cols ? y : y + start_h + tokens::SPACE_6 * scale;
    const float recent_h =
        header_h + row_h * static_cast<float>(std::max<size_t>(1, recent.size()));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));

    std::string clicked_action;
    ImGui::SetNextWindowPos(ImVec2(start_x, y));
    ImGui::SetNextWindowSize(ImVec2(col_w, start_h));
    if (ImGui::Begin("##welcome_start", nullptr, col_flags))
    {
        column_header("START");
        for (const WelcomeAction& a : actions)
        {
            if (row(a.id.c_str(), a.icon, a.primary, a.label, {}, a.shortcut))
                clicked_action = a.id;
        }
    }
    ImGui::End();

    int clicked_recent = -1;
    ImGui::SetNextWindowPos(ImVec2(recent_x, recent_y));
    ImGui::SetNextWindowSize(ImVec2(col_w, recent_h));
    if (ImGui::Begin("##welcome_recent", nullptr, col_flags))
    {
        column_header("RECENT");
        if (recent.empty())
        {
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddText(
                body_font,
                body_size,
                ImVec2(pos.x + tokens::SPACE_2 * scale,
                       std::floor(pos.y + (row_h - body_size) * 0.5f)),
                ui::to_imu32(colors.text_tertiary),
                "Files and layouts you open show up here");
            ImGui::Dummy(ImVec2(col_w, row_h));
        }
        for (size_t i = 0; i < recent.size(); ++i)
        {
            const WelcomeRecentItem& item = recent[i];
            ImGui::PushID(static_cast<int>(i));
            const uint16_t icon =
                static_cast<uint16_t>(item.layout ? ui::Icon::Layout : ui::Icon::FileText);
            if (row("##recent", icon, false, item.name, item.folder, item.kind))
                clicked_recent = static_cast<int>(i);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                ui::widgets::tooltip(visual_order(item.path).c_str());
            ImGui::PopID();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(3);

    // Acted on after drawing: opening a file edits the lists drawn above.
    if (!clicked_action.empty())
        run_welcome_action(clicked_action);
    if (clicked_recent >= 0)
    {
        const WelcomeRecentItem& item = recent[static_cast<size_t>(clicked_recent)];
        if (item.layout && layout_session_)
        {
            std::error_code ec;
            if (std::filesystem::is_regular_file(item.path, ec))
                layout_session_->request_open(item.path);
            else
            {
                SPECTRA_LOG_WARN("layout", "Recent layout {} no longer exists", item.path);
                layout_session_->recent().remove(item.path);
            }
        }
        else
        {
            open_path(item.path);
        }
    }

    // ── Footer: drop hint (+ command palette shortcut) and version ──
    std::string       hint = "Drop CSV, Excel, NumPy, ULog or MCAP files anywhere";
    const std::string palette =
        welcome_command_shortcut(command_registry_, shortcut_manager_, "app.command_palette");
    if (!palette.empty())
        hint += "  \xC2\xB7  " + palette + "  Command palette";
    if (body_font->CalcTextSizeA(small_size, FLT_MAX, 0.0f, hint.c_str()).x > area.w - 2.0f * side)
        hint = "Drop CSV, Excel, NumPy, ULog or MCAP files anywhere";
    centered_text(body_font,
                  small_size,
                  area.y + area.h - 52.0f * scale,
                  ui::to_imu32(colors.text_secondary, 0.9f),
                  hint.c_str());
    {
    #ifdef SPECTRA_VERSION_STRING
        const char* ver = "v" SPECTRA_VERSION_STRING;
    #else
        const char* ver = "v0.1.2";
    #endif
        centered_text(body_font,
                      11.0f * scale,
                      area.y + area.h - 28.0f * scale,
                      ui::to_imu32(colors.text_tertiary, 0.86f),
                      ver);
    }
}

void ImGuiIntegration::render(VulkanBackend& backend) const
{
    if (!initialized_)
        return;
    ui::keep_submenus_above_parents();
    ui::platform_windows_end_frame();
    ImGui::Render();
    auto* dd = ImGui::GetDrawData();
    if (!dd)
        return;
    // ImGui counts a texture's unused frames per NewFrame(), including frames
    // whose GPU work was skipped (begin_frame() timed out), and its Vulkan
    // backend frees the descriptor set once that count reaches ImageCount.
    // After skipped frames, earlier submissions sampling the texture can
    // still be executing (VUID-vkFreeDescriptorSets-pDescriptorSets-00309,
    // which ended in VK_ERROR_DEVICE_LOST).  Destroys are rare (font atlas
    // growth), so wait for the GPU whenever one is pending.
    if (dd->Textures)
    {
        for (const ImTextureData* tex : *dd->Textures)
        {
            if (tex && tex->Status == ImTextureStatus_WantDestroy)
            {
                SPECTRA_LOG_DEBUG("imgui",
                                  "texture {} pending destroy (unused {} frames): waiting for GPU",
                                  tex->UniqueID,
                                  tex->UnusedFrames);
                backend.wait_idle();
                break;
            }
        }
    }
    ImGui_ImplVulkan_RenderDrawData(dd, backend.current_command_buffer());
    ui::present_platform_windows();
}

void ImGuiIntegration::after_present() const
{
    if (!initialized_)
        return;
    ImGui::SetCurrentContext(imgui_context_);
    ui::release_platform_windows();
}

namespace
{
// An active item that uses the pointer (a slider being dragged, text being
// selected).  A text field that only has the caret does not: the wheel and a
// press over the plot are the plot's, and the press ends the text entry.
bool active_item_holds_mouse()
{
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    return g.ActiveId != 0 && (g.ActiveId != g.InputTextState.ID || ImGui::IsAnyMouseDown());
}
}   // namespace

bool ImGuiIntegration::wants_capture_mouse() const
{
    return capture_mouse(true);
}

bool ImGuiIntegration::wants_capture_mouse_this_frame() const
{
    return capture_mouse(false);
}

bool ImGuiIntegration::capture_mouse(bool count_last_frame_item) const
{
    if (!initialized_)
        return false;

    // A modal (Settings, export, confirm prompts) owns all pointer input, also
    // over its dimmed surroundings: no wheel zoom or pan of the plot behind it.
    if (ImGui::GetTopMostPopupModal() != nullptr)
        return true;

    bool wants_capture = ImGui::GetIO().WantCaptureMouse;
    // Also a menu whose submenu has the focus: ImGui reports it as not hovered
    // then, and the wheel scrolled the menu and zoomed the plot under it.
    bool any_window_hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow
                                                     | ImGuiHoveredFlags_AllowWhenBlockedByPopup);
    // IsAnyItemHovered() also counts the item hovered last frame.
    bool any_item_hovered = count_last_frame_item ? ImGui::IsAnyItemHovered()
                                                  : ImGui::GetCurrentContext()->HoveredId != 0;

    // If an ImGui item is actively being interacted with (e.g. dragging a slider),
    // always capture — regardless of cursor position.
    if (active_item_holds_mouse())
        return true;

    if (layout_manager_)
    {
        Rect       canvas    = layout_manager_->canvas_rect();
        ImVec2     mouse     = ImGui::GetIO().MousePos;
        const bool in_canvas = mouse.x >= canvas.x && mouse.x < canvas.x + canvas.w
                               && mouse.y >= canvas.y && mouse.y < canvas.y + canvas.h;

        // Outside the plot canvas: never forward pointer events to InputHandler.
        // Chrome windows (command bar, nav rail, status bar, inspector) may not set
        // WantCaptureMouse on empty padding, but they still own the pointer.
        if (!in_canvas)
            return true;

        // Inside canvas: pass through unless an ImGui item/window is hovered
        // (floating panels, inspector toggle, pane tab headers, etc.).
        return any_item_hovered || any_window_hovered;
    }

    return wants_capture && (any_window_hovered || any_item_hovered);
}
bool ImGuiIntegration::wants_capture_mouse_at(float x, float y) const
{
    if (!initialized_)
        return false;
    if (ImGui::GetTopMostPopupModal() != nullptr || active_item_holds_mouse())
        return true;
    if (layout_manager_)
    {
        const Rect canvas = layout_manager_->canvas_rect();
        const bool in_canvas =
            x >= canvas.x && x < canvas.x + canvas.w && y >= canvas.y && y < canvas.y + canvas.h;
        if (!in_canvas)
            return true;
    }
    // The windows of the last frame (an open menu, popup or floating panel),
    // hit-tested at the new point as ImGui will on the next frame.
    ImGuiWindow* hovered              = nullptr;
    ImGuiWindow* hovered_under_moving = nullptr;
    ImGui::FindHoveredWindowEx(ImVec2(x, y), true, &hovered, &hovered_under_moving);
    return hovered != nullptr;
}

bool ImGuiIntegration::modal_open() const
{
    return initialized_ && ImGui::GetTopMostPopupModal() != nullptr;
}

bool ImGuiIntegration::popup_open() const
{
    return initialized_ && (ui::list_or_menu_open() || ui::dialog_has_keys());
}

void ImGuiIntegration::toggle_menu_bar()
{
    // Not while the command bar is hidden: nothing would draw the menu.
    if (!initialized_ || ImGui::GetFrameCount() - menu_button_rects_frame_ > 1)
        return;
    menu_move_ = is_menu_open() ? MenuMove::Close : MenuMove::First;
}

void ImGuiIntegration::on_alt_tapped()
{
    // Not in a text field or a dialog, and not over another list.
    if (!initialized_ || modal_open() || ImGui::GetIO().WantTextInput
        || (popup_open() && !is_menu_open()))
        return;
    toggle_menu_bar();
}

void ImGuiIntegration::focus_panel(int step)
{
    panel_step_ = step;
}

bool ImGuiIntegration::leave_panel()
{
    if (!initialized_ || panel_keys_ == 0)
        return false;
    panel_keys_ = 0;
    ImGui::FocusWindow(nullptr);
    return true;
}

void ImGuiIntegration::update_panel_keys()
{
    const int step = std::exchange(panel_step_, 0);
    if (step == 0)
    {
        if (panel_keys_ != 0 && !ui::panel_keeps_keyboard(panel_keys_))
            panel_keys_ = 0;
        return;
    }
    panel_keys_ = ui::focus_next_panel(panel_keys_, step);
    // Its list has keys of its own, which work from the search field.
    if (data_sidebar_ && panel_keys_ == ImHashStr("##data_sidebar"))
        data_sidebar_->focus_search();
}

bool ImGuiIntegration::wants_capture_keyboard() const
{
    return initialized_ && ImGui::GetIO().WantCaptureKeyboard;
}

bool ImGuiIntegration::is_tab_interacting() const
{
    if (pane_tab_hovered_ || pane_tab_drag_.dragging)
        return true;
    if (dock_system_)
    {
        if (dock_system_->is_dragging_splitter())
            return true;
        if (initialized_ && ImGui::GetCurrentContext())
        {
            const ImVec2 mp = ImGui::GetMousePos();
            if (dock_system_->is_over_splitter(mp.x, mp.y))
                return true;
        }
    }
    return false;
}

// ─── Fonts ──────────────────────────────────────────────────────────────────

void ImGuiIntegration::load_fonts()
{
    ImGuiIO& io = ImGui::GetIO();

    // Font Awesome 6 Free Solid — only the codepoints we actually use.
    // Ranges covering our Icon enum values:
    //   U+E473–U+E522  (supplemental: chart-simple, magnifying-glass-chart)
    //   U+F002–U+F698  (main FA6 block — covers nearly all our icons)
    //   U+F7A5         (grip-lines-vertical, the Cursors tool)
    static const ImWchar icon_ranges[] = {0xE473, 0xE522, 0xF002, 0xF698, 0xF7A5, 0xF7A5, 0};

    // Text glyphs baked from Inter: Latin + Latin-1, Greek, General
    // Punctuation (en/em dash, curly quotes, ellipsis, bullet), super/
    // subscripts, letterlike symbols, arrows and common math operators.
    // Must stay in sync (roughly) with TextRenderer's plot-text atlas.
    static const ImWchar text_ranges[] = {
        0x0020,
        0x00FF,   // Basic Latin + Latin-1 Supplement
        0x0391,
        0x03C9,   // Greek
        0x2010,
        0x205E,   // General Punctuation
        0x2070,
        0x209F,   // Superscripts and Subscripts
        0x20AC,
        0x20AC,   // Euro sign
        0x2100,
        0x214F,   // Letterlike Symbols
        0x2190,
        0x21FF,   // Arrows
        0x2200,
        0x22FF,   // Mathematical Operators
        0,
    };

    ImFontConfig cfg;
    cfg.FontDataOwnedByAtlas = false;   // we own the static data
    cfg.OversampleH          = 4;       // sharper horizontal sub-pixel positioning
    cfg.OversampleV          = 2;       // sharper vertical edges
    cfg.PixelSnapH           = true;    // snap glyphs to whole pixels for crispness

    // Helper lambda: add Inter (Regular, or SemiBold for headings) at a given
    // size, then merge FA6 icons
    auto add_font_pair = [&](float size, bool semibold = false) -> ImFont*
    {
        cfg.SizePixels = 0;
        ImFont* font   = io.Fonts->AddFontFromMemoryCompressedTTF(
            semibold ? InterSemiBoldFont_compressed_data : InterFont_compressed_data,
            static_cast<int>(semibold ? InterSemiBoldFont_compressed_size
                                      : InterFont_compressed_size),
            size,
            &cfg,
            text_ranges);

        ImFontConfig icon_cfg;
        icon_cfg.FontDataOwnedByAtlas = false;
        icon_cfg.MergeMode            = true;
        icon_cfg.GlyphMinAdvanceX     = 0.0f;   // natural glyph widths
        icon_cfg.PixelSnapH           = true;

        io.Fonts->AddFontFromMemoryTTF((void*)fa_solid_900_data,
                                       fa_solid_900_size,
                                       size,
                                       &icon_cfg,
                                       icon_ranges);

        // System fallback fonts for glyphs Inter lacks (maths operators,
        // CJK, monochrome emoji, ...).  ImGui 1.92 rasterises glyphs on demand
        // from the first source that has them, so merging costs nothing until
        // used.  No glyph ranges: with IMGUI_USE_WCHAR32 (CMakeLists.txt) this
        // covers the whole Unicode range, including code points above U+FFFF.
        for (const auto& file : fallback_font_files_)
        {
            ImFontConfig fb_cfg;
            fb_cfg.FontDataOwnedByAtlas = false;
            fb_cfg.MergeMode            = true;
            fb_cfg.OversampleH          = 2;
            fb_cfg.OversampleV          = 1;
            fb_cfg.PixelSnapH           = true;
            io.Fonts->AddFontFromMemoryTTF(const_cast<uint8_t*>(file.data()),
                                           static_cast<int>(file.size()),
                                           size,
                                           &fb_cfg);
        }

        // No font has the glyph: show a hollow box (U+25A1, in Inter) rather
        // than '?', which reads as part of the text.
        if (font && font->IsGlyphInFont(0x25A1))
            font->FallbackChar = static_cast<ImWchar>(0x25A1);
        return font;
    };

    fallback_font_files_.clear();
    for (const auto& path : discover_fallback_fonts())
    {
        FontFileData file;
        // Outline fonts only: ImGui's stb_truetype loader cannot use colour
        // bitmap emoji fonts (no glyf/CFF table).
        if (file.load(path) && is_outline_font(file.data(), file.size()))
            fallback_font_files_.push_back(std::move(file));
    }

    // Sizes are the typography tokens (design_tokens.hpp); each font merges FA6
    // icons.  Headings and titles use Inter SemiBold so they read as headings
    // without being smaller than the body text they introduce.
    font_body_    = add_font_pair(ui::tokens::FONT_BODY);
    font_heading_ = add_font_pair(ui::tokens::FONT_SM);   // compact caps labels, rail
    font_icon_    = add_font_pair(ui::tokens::ICON_MD);   // icon bar symbols
    font_title_   = add_font_pair(ui::tokens::FONT_2XL, true);
    font_menubar_ = add_font_pair(ui::tokens::FONT_MD);
    font_section_ = add_font_pair(ui::tokens::FONT_XL, true);
    if (settings_panel_)
        settings_panel_->set_fonts(font_section_);

    io.FontDefault = font_body_;
}

// ─── Style ──────────────────────────────────────────────────────────────────

void ImGuiIntegration::apply_modern_style()
{
    // Apply theme colors through ThemeManager
    if (theme_mgr_)
        theme_mgr_->apply_to_imgui();
}

WidgetCursor ImGuiIntegration::widget_cursor() const
{
    switch (ImGui::GetMouseCursor())
    {
        case ImGuiMouseCursor_TextInput:
            return WidgetCursor::TextInput;
        case ImGuiMouseCursor_ResizeAll:
            return WidgetCursor::ResizeAll;
        case ImGuiMouseCursor_ResizeNS:
            return WidgetCursor::ResizeNS;
        case ImGuiMouseCursor_ResizeEW:
            return WidgetCursor::ResizeEW;
        case ImGuiMouseCursor_ResizeNESW:
            return WidgetCursor::ResizeNESW;
        case ImGuiMouseCursor_ResizeNWSE:
            return WidgetCursor::ResizeNWSE;
        case ImGuiMouseCursor_Hand:
            return WidgetCursor::Hand;
        case ImGuiMouseCursor_NotAllowed:
            return WidgetCursor::NotAllowed;
        default:
            return WidgetCursor::Arrow;
    }
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
