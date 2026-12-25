#include "plugin_api.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <set>
#include <stdexcept>

#include "adapters/data_source_registry.hpp"
#include "core/config_paths.hpp"
#include "io/export_registry.hpp"
#include "math/data_transform.hpp"
#include "render/backend.hpp"
#include "render/series_type_registry.hpp"
#include "spectra/logger.hpp"
#include "spectra/version.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/commands/shortcut_manager.hpp"
#include "ui/workspace/plugin_ui_registry.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/overlay/overlay_registry.hpp"
#include "ui/theme/theme.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <dlfcn.h>
#endif

namespace spectra
{

namespace
{

// Pack a theme colour in the overlay colour layout (ImGui IM_COL32: red in the low byte).
uint32_t pack_overlay_color(const ui::Color& c)
{
    auto channel = [](float v) -> uint8_t
    { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return spectra_overlay_pack_rgba(channel(c.r), channel(c.g), channel(c.b), channel(c.a));
}

void fill_overlay_theme(const ui::ThemeColors& t, SpectraOverlayTheme& out)
{
    out.canvas_bg      = pack_overlay_color(t.bg_canvas);
    out.crosshair      = pack_overlay_color(t.crosshair);
    out.text           = pack_overlay_color(t.text_primary);
    out.text_secondary = pack_overlay_color(t.text_secondary);
    out.label_bg       = pack_overlay_color(t.tooltip_bg);
    out.label_border   = pack_overlay_color(t.tooltip_border);
    out.accent         = pack_overlay_color(t.accent);
    out.axis_line      = pack_overlay_color(t.axis_line);
    out.grid_major     = pack_overlay_color(t.grid_major);
}

// SpectraOverlayContext::measure_text — sizes text in the host's current UI font.
void overlay_measure_text(const SpectraOverlayContext* /*ctx*/,
                          const char* text,
                          float*      out_w,
                          float*      out_h)
{
    float w = 0.0f;
    float h = 0.0f;
#ifdef SPECTRA_USE_IMGUI
    if (text && ImGui::GetCurrentContext())
    {
        const ImVec2 size = ImGui::CalcTextSize(text);
        w                 = size.x;
        h                 = size.y;
    }
#else
    (void)text;
#endif
    if (out_w)
        *out_w = w;
    if (out_h)
        *out_h = h;
}

// Ownership token for a registration: the base of the loaded module (shared
// library or executable) containing `addr`, or nullptr if it is in none.
//
// Every C ABI registration records the module that holds its callback, so a
// plugin's registrations can be found and removed (or disabled) whenever they
// were made — during init or later from one of its callbacks — and however the
// plugin reached these functions (the host's copy or one linked into it).
// PluginManager derives the same token from the plugin's init function.
const void* module_owner_of_address(const void* addr)
{
    if (!addr)
        return nullptr;
#ifdef _WIN32
    HMODULE module = nullptr;
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCSTR>(addr),
            &module))
        return module;
    return nullptr;
#else
    Dl_info info{};
    if (dladdr(addr, &info) != 0)
        return info.dli_fbase;
    return nullptr;
#endif
}

template <typename Fn>
const void* module_owner_of(Fn fn)
{
    return fn ? module_owner_of_address(reinterpret_cast<const void*>(fn)) : nullptr;
}

// The command @p sc runs when that is neither @p command_id nor another command
// of the same plugin; nullptr otherwise.
const Command* other_command_of_shortcut(const ShortcutManager& shortcuts,
                                         const CommandRegistry* commands,
                                         const Shortcut&        sc,
                                         const std::string&     command_id)
{
    const std::string bound = shortcuts.command_for_shortcut(sc);
    if (!commands || bound.empty() || bound == command_id)
        return nullptr;
    const Command* other = commands->find(bound);
    const Command* own   = commands->find(command_id);
    if (other && own && own->owner && own->owner == other->owner)
        return nullptr;
    return other;
}

}   // namespace

// ─── C ABI host functions ────────────────────────────────────────────────────

extern "C"
{
    int spectra_register_command(SpectraCommandRegistry registry, const SpectraCommandDesc* desc)
    {
        if (!registry || !desc || !desc->id || !desc->label)
            return -1;

        auto*   reg = static_cast<CommandRegistry*>(registry);
        Command cmd;
        cmd.id       = desc->id;
        cmd.label    = desc->label;
        cmd.category = desc->category ? desc->category : "Plugin";
        cmd.shortcut = desc->shortcut_hint ? desc->shortcut_hint : "";
        cmd.owner    = module_owner_of(desc->callback);

        // Wrap the C callback in a std::function, capturing user_data
        auto cb = desc->callback;
        auto ud = desc->user_data;
        if (cb)
        {
            // A plugin that throws or crashes must not take the app along.
            auto diag    = std::make_shared<PluginDiagnostics>();
            cmd.callback = [cb, ud, diag, id = cmd.id]()
            { plugin_guard_invoke(id.c_str(), [&]() { cb(ud); }, diag.get()); };
        }

        reg->target().register_command(std::move(cmd));
        return 0;
    }

    int spectra_unregister_command(SpectraCommandRegistry registry, const char* command_id)
    {
        if (!registry || !command_id)
            return -1;
        auto* reg = static_cast<CommandRegistry*>(registry);
        reg->target().unregister_command(command_id);
        return 0;
    }

    int spectra_execute_command(SpectraCommandRegistry registry, const char* command_id)
    {
        if (!registry || !command_id)
            return -1;
        auto* reg = static_cast<CommandRegistry*>(registry);
        return reg->target().execute(command_id) ? 0 : -1;
    }

    int spectra_bind_shortcut(SpectraShortcutManager manager,
                              const char*            shortcut_str,
                              const char*            command_id)
    {
        if (!manager || !shortcut_str || !command_id)
            return -1;
        auto*    mgr = static_cast<ShortcutManager*>(manager);
        Shortcut sc  = Shortcut::from_string(shortcut_str);
        if (!sc.valid())
            return -1;
        ShortcutManager& to = mgr->target();
        if (const Command* other =
                other_command_of_shortcut(to, to.command_registry(), sc, command_id))
        {
            SPECTRA_LOG_WARN("plugin",
                             "Command '{}' does not get the shortcut {}: '{}' has it",
                             command_id,
                             sc.to_string(),
                             other->id);
            return -3;
        }
        mgr->bind(sc, command_id);
        if (&to != mgr)
            to.bind_default(sc, command_id);
        return 0;
    }

    int spectra_push_undo(SpectraUndoManager     manager,
                          const char*            description,
                          SpectraCommandCallback undo_fn,
                          void*                  undo_data,
                          SpectraCommandCallback redo_fn,
                          void*                  redo_data)
    {
        if (!manager || !description)
            return -1;
        auto* undo = static_cast<UndoManager*>(manager);

        UndoAction action;
        action.description = description;
        action.owner       = module_owner_of(undo_fn ? undo_fn : redo_fn);
        if (undo_fn)
        {
            action.undo_fn = [undo_fn, undo_data]() { undo_fn(undo_data); };
        }
        if (redo_fn)
        {
            action.redo_fn = [redo_fn, redo_data]() { redo_fn(redo_data); };
        }
        undo->target().push(std::move(action));
        return 0;
    }

    int spectra_register_panel(SpectraPanelRegistry registry, const SpectraPanelDesc* desc)
    {
        if (!registry || !desc)
            return -1;
        return static_cast<PluginUiRegistry*>(registry)->add_panel(desc,
                                                                   module_owner_of(desc->draw));
    }

    int spectra_register_menu_item(SpectraMenuRegistry registry,
                                   const char*         menu_path,
                                   const char*         command_id)
    {
        if (!registry)
            return -1;
        // The plugin's own string literal places it; a path built at run time
        // does not, so fall back to the module of the command it runs.
        return static_cast<PluginUiRegistry*>(registry)->add_menu_item(
            menu_path,
            command_id,
            module_owner_of_address(menu_path));
    }

    // ─── Transform registration (API v1.1) ───────────────────────────────────

    int spectra_register_transform(SpectraTransformRegistry registry,
                                   const char*              name,
                                   SpectraTransformCallback callback,
                                   void*                    user_data,
                                   const char*              description)
    {
        if (!registry || !name || !callback)
            return -1;

        auto* reg = static_cast<TransformRegistry*>(registry);
        auto  cb  = callback;
        auto  ud  = user_data;

        reg->register_transform(
            name,
            [cb, ud](float v) { return cb(v, ud); },
            description ? description : "",
            module_owner_of(cb));
        return 0;
    }

    int spectra_register_xy_transform(SpectraTransformRegistry   registry,
                                      const char*                name,
                                      SpectraXYTransformCallback callback,
                                      void*                      user_data,
                                      const char*                description)
    {
        if (!registry || !name || !callback)
            return -1;

        auto* reg = static_cast<TransformRegistry*>(registry);
        auto  cb  = callback;
        auto  ud  = user_data;

        reg->register_xy_transform(
            name,
            [cb, ud](std::span<const float> x_in,
                     std::span<const float> y_in,
                     std::vector<float>&    x_out,
                     std::vector<float>&    y_out)
            {
                size_t count     = x_in.size();
                size_t out_count = count;
                x_out.resize(count);
                y_out.resize(count);
                cb(x_in.data(), y_in.data(), count, x_out.data(), y_out.data(), &out_count, ud);
                // Caught by the transform, which fails then.
                if (out_count > count)
                    throw std::length_error("it wrote " + std::to_string(out_count)
                                            + " values, there is room for "
                                            + std::to_string(count));
                x_out.resize(out_count);
                y_out.resize(out_count);
            },
            description ? description : "",
            module_owner_of(cb));
        return 0;
    }

    int spectra_unregister_transform(SpectraTransformRegistry registry, const char* name)
    {
        if (!registry || !name)
            return -1;

        auto* reg = static_cast<TransformRegistry*>(registry);
        reg->unregister_transform(name);
        return 0;
    }

    // ─── Overlay registration (API v1.2) ──────────────────────────────────────

    int spectra_register_overlay(SpectraOverlayRegistry registry,
                                 const char*            name,
                                 SpectraOverlayCallback callback,
                                 void*                  user_data)
    {
        if (!registry || !name || !callback)
            return -1;

        auto* reg = static_cast<OverlayRegistry*>(registry);
        auto  cb  = callback;
        auto  ud  = user_data;

        reg->register_overlay(
            name,
            [cb, ud](const OverlayDrawContext& draw_ctx)
            {
                SpectraOverlayContext c{};
                c.viewport_x   = draw_ctx.viewport_x;
                c.viewport_y   = draw_ctx.viewport_y;
                c.viewport_w   = draw_ctx.viewport_w;
                c.viewport_h   = draw_ctx.viewport_h;
                c.mouse_x      = draw_ctx.mouse_x;
                c.mouse_y      = draw_ctx.mouse_y;
                c.is_hovered   = draw_ctx.is_hovered ? 1 : 0;
                c.figure_id    = draw_ctx.figure_id;
                c.axes_index   = draw_ctx.axes_index;
                c.series_count = draw_ctx.series_count;
                c.reserved_    = draw_ctx.draw_list;
                // API v2.1 appearance fields
                c.struct_size  = sizeof(SpectraOverlayContext);
                c.ui_scale     = draw_ctx.ui_scale > 0.0f ? draw_ctx.ui_scale : 1.0f;
                c.font_size    = draw_ctx.font_size;
                c.measure_text = overlay_measure_text;
                if (draw_ctx.theme)
                {
                    fill_overlay_theme(*draw_ctx.theme, c.theme);
                    c.flags |= SPECTRA_OVERLAY_FLAG_HAS_THEME;
                }
                cb(&c, ud);
            },
            module_owner_of(cb));
        return 0;
    }

    int spectra_unregister_overlay(SpectraOverlayRegistry registry, const char* name)
    {
        if (!registry || !name)
            return -1;
        auto* reg = static_cast<OverlayRegistry*>(registry);
        reg->unregister_overlay(name);
        return 0;
    }

    // ─── Overlay drawing helpers (API v1.2) ──────────────────────────────────

    void spectra_overlay_draw_line(const SpectraOverlayContext* ctx,
                                   float                        x1,
                                   float                        y1,
                                   float                        x2,
                                   float                        y2,
                                   uint32_t                     color_rgba,
                                   float                        thickness)
    {
#ifdef SPECTRA_USE_IMGUI
        if (!ctx || !ctx->reserved_)
            return;
        auto* dl = static_cast<ImDrawList*>(ctx->reserved_);
        dl->AddLine(ImVec2(x1, y1), ImVec2(x2, y2), color_rgba, thickness);
#else
        (void)ctx;
        (void)x1;
        (void)y1;
        (void)x2;
        (void)y2;
        (void)color_rgba;
        (void)thickness;
#endif
    }

    void spectra_overlay_draw_rect(const SpectraOverlayContext* ctx,
                                   float                        x,
                                   float                        y,
                                   float                        w,
                                   float                        h,
                                   uint32_t                     color_rgba,
                                   float                        thickness)
    {
#ifdef SPECTRA_USE_IMGUI
        if (!ctx || !ctx->reserved_)
            return;
        auto* dl = static_cast<ImDrawList*>(ctx->reserved_);
        dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), color_rgba, 0.0f, 0, thickness);
#else
        (void)ctx;
        (void)x;
        (void)y;
        (void)w;
        (void)h;
        (void)color_rgba;
        (void)thickness;
#endif
    }

    void spectra_overlay_draw_rect_filled(const SpectraOverlayContext* ctx,
                                          float                        x,
                                          float                        y,
                                          float                        w,
                                          float                        h,
                                          uint32_t                     color_rgba)
    {
#ifdef SPECTRA_USE_IMGUI
        if (!ctx || !ctx->reserved_)
            return;
        auto* dl = static_cast<ImDrawList*>(ctx->reserved_);
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), color_rgba);
#else
        (void)ctx;
        (void)x;
        (void)y;
        (void)w;
        (void)h;
        (void)color_rgba;
#endif
    }

    void spectra_overlay_draw_text(const SpectraOverlayContext* ctx,
                                   float                        x,
                                   float                        y,
                                   const char*                  text,
                                   uint32_t                     color_rgba)
    {
#ifdef SPECTRA_USE_IMGUI
        if (!ctx || !ctx->reserved_ || !text)
            return;
        auto* dl = static_cast<ImDrawList*>(ctx->reserved_);
        dl->AddText(ImVec2(x, y), color_rgba, text);
#else
        (void)ctx;
        (void)x;
        (void)y;
        (void)text;
        (void)color_rgba;
#endif
    }

    void spectra_overlay_draw_circle(const SpectraOverlayContext* ctx,
                                     float                        cx,
                                     float                        cy,
                                     float                        radius,
                                     uint32_t                     color_rgba,
                                     float                        thickness,
                                     int                          num_segments)
    {
#ifdef SPECTRA_USE_IMGUI
        if (!ctx || !ctx->reserved_)
            return;
        auto* dl = static_cast<ImDrawList*>(ctx->reserved_);
        dl->AddCircle(ImVec2(cx, cy), radius, color_rgba, num_segments, thickness);
#else
        (void)ctx;
        (void)cx;
        (void)cy;
        (void)radius;
        (void)color_rgba;
        (void)thickness;
        (void)num_segments;
#endif
    }

    void spectra_overlay_draw_circle_filled(const SpectraOverlayContext* ctx,
                                            float                        cx,
                                            float                        cy,
                                            float                        radius,
                                            uint32_t                     color_rgba,
                                            int                          num_segments)
    {
#ifdef SPECTRA_USE_IMGUI
        if (!ctx || !ctx->reserved_)
            return;
        auto* dl = static_cast<ImDrawList*>(ctx->reserved_);
        dl->AddCircleFilled(ImVec2(cx, cy), radius, color_rgba, num_segments);
#else
        (void)ctx;
        (void)cx;
        (void)cy;
        (void)radius;
        (void)color_rgba;
        (void)num_segments;
#endif
    }

    // ─── Data source registration (API v1.3) ─────────────────────────────────

    // ─── Export format registration (API v1.3) ────────────────────────────────

    int spectra_register_export_format(SpectraExportFormatRegistry registry,
                                       const char*                 name,
                                       const char*                 extension,
                                       SpectraExportCallback       callback,
                                       void*                       user_data)
    {
        if (!registry || !name || !extension || !callback)
            return -1;

        auto* reg = static_cast<ExportFormatRegistry*>(registry);
        auto  cb  = callback;
        auto  ud  = user_data;

        reg->register_format(
            name,
            extension,
            [cb, ud](const ExportContext& ctx) -> bool
            {
                SpectraExportContext c{};
                c.figure_json     = ctx.figure_json;
                c.figure_json_len = ctx.figure_json_len;
                c.rgba_pixels     = ctx.rgba_pixels;
                c.pixel_width     = ctx.pixel_width;
                c.pixel_height    = ctx.pixel_height;
                c.output_path     = ctx.output_path;
                return cb(&c, ud) == 0;
            },
            module_owner_of(cb));
        return 0;
    }

    int spectra_unregister_export_format(SpectraExportFormatRegistry registry, const char* name)
    {
        if (!registry || !name)
            return -1;
        auto* reg = static_cast<ExportFormatRegistry*>(registry);
        reg->unregister_format(name);
        return 0;
    }

    // Thin C-callback-driven DataSourceAdapter implementation.
    class CDataSourceAdapter : public DataSourceAdapter
    {
       public:
        explicit CDataSourceAdapter(const SpectraDataSourceDesc& desc) : desc_(desc) {}

        // The registry guards start(), stop() and poll(); these are guarded here.
        [[nodiscard]] const char* name() const override
        {
            const char* name = desc_.name;
            if (desc_.name_fn)
                guarded([&]() { name = desc_.name_fn(desc_.user_data); });
            return name ? name : "Unknown";
        }

        void start() override
        {
            if (desc_.start_fn)
                desc_.start_fn(desc_.user_data);
        }

        void stop() override
        {
            if (desc_.stop_fn)
                desc_.stop_fn(desc_.user_data);
        }

        [[nodiscard]] bool is_running() const override
        {
            int running = 0;
            if (desc_.is_running_fn)
                guarded([&]() { running = desc_.is_running_fn(desc_.user_data); });
            return running != 0;
        }

        std::vector<DataPoint> poll() override
        {
            std::vector<DataPoint> out;
            if (!desc_.poll_fn)
                return out;

            // Use a small stack buffer; plugins write up to max_points.  A full buffer
            // means that there may be more: ask again, but not for ever.
            constexpr size_t kBatch      = 256;
            constexpr int    kMaxBatches = 16;
            SpectraDataPoint buf[kBatch];
            for (int batch = 0; batch < kMaxBatches; ++batch)
            {
                const size_t n = std::min(desc_.poll_fn(buf, kBatch, desc_.user_data), kBatch);
                for (size_t i = 0; i < n; ++i)
                {
                    DataPoint dp;
                    dp.series_label = buf[i].series_label ? buf[i].series_label : "";
                    dp.timestamp    = buf[i].timestamp;
                    dp.value        = buf[i].value;
                    out.push_back(std::move(dp));
                }
                if (n < kBatch)
                    break;
            }
            return out;
        }

        void build_ui() override
        {
            if (desc_.build_ui_fn)
                guarded([&]() { desc_.build_ui_fn(desc_.user_data); });
        }

       private:
        // Not called again after some faults (PluginDiagnostics::quarantined).
        void guarded(const std::function<void()>& fn) const
        {
            plugin_guard_invoke(desc_.name ? desc_.name : "data source", [&fn]() { fn(); }, &diag_);
        }

        SpectraDataSourceDesc     desc_;
        mutable PluginDiagnostics diag_;
    };

    int spectra_register_data_source(SpectraDataSourceRegistry    registry,
                                     const SpectraDataSourceDesc* desc)
    {
        if (!registry || !desc)
            return -1;
        if (!desc->start_fn || !desc->stop_fn || !desc->is_running_fn || !desc->poll_fn)
            return -1;
        if (!desc->name && !desc->name_fn)
            return -1;

        auto* reg     = static_cast<DataSourceRegistry*>(registry);
        auto  adapter = std::make_unique<CDataSourceAdapter>(*desc);
        reg->register_source(std::move(adapter), module_owner_of(desc->start_fn));
        return 0;
    }

    int spectra_unregister_data_source(SpectraDataSourceRegistry registry, const char* name)
    {
        if (!registry || !name)
            return -1;
        auto* reg = static_cast<DataSourceRegistry*>(registry);
        reg->unregister_source(name);
        return 0;
    }

    // ─── Custom series type registration (API v2.0) ──────────────────────────

    // The C ABI topology enum and the backend-neutral CustomTopology share values.
    static_assert(SPECTRA_TOPOLOGY_TRIANGLE_LIST
                  == static_cast<uint32_t>(CustomTopology::TriangleList));
    static_assert(SPECTRA_TOPOLOGY_LINE_LIST == static_cast<uint32_t>(CustomTopology::LineList));
    static_assert(SPECTRA_TOPOLOGY_LINE_STRIP == static_cast<uint32_t>(CustomTopology::LineStrip));
    static_assert(SPECTRA_TOPOLOGY_TRIANGLE_LIST_VULKAN
                  == static_cast<uint32_t>(CustomTopology::TriangleListVulkan));
    static_assert(SPECTRA_TOPOLOGY_TRIANGLE_STRIP
                  == static_cast<uint32_t>(CustomTopology::TriangleStrip));
    static_assert(SPECTRA_TOPOLOGY_TRIANGLE_FAN
                  == static_cast<uint32_t>(CustomTopology::TriangleFan));
    static_assert(SPECTRA_TOPOLOGY_POINT_LIST == static_cast<uint32_t>(CustomTopology::PointList));

    int spectra_register_series_type(void* registry, const SpectraSeriesTypeDesc* desc)
    {
        if (!registry || !desc || !desc->type_name)
            return -1;
        if (!desc->upload_fn || !desc->draw_fn || !desc->bounds_fn)
            return -1;

        auto* reg = static_cast<SeriesTypeRegistry*>(registry);

        // Build CustomPipelineDesc from the C ABI descriptor.
        CustomPipelineDesc pd;
        pd.vert_spirv         = desc->vert_spirv;
        pd.vert_spirv_size    = desc->vert_spirv_size;
        pd.frag_spirv         = desc->frag_spirv;
        pd.frag_spirv_size    = desc->frag_spirv_size;
        pd.topology           = desc->topology;
        pd.enable_depth_test  = (desc->flags & SPECTRA_SERIES_FLAG_3D) != 0;
        pd.enable_depth_write = (desc->flags & SPECTRA_SERIES_FLAG_3D) != 0
                                && (desc->flags & SPECTRA_SERIES_FLAG_TRANSPARENT) == 0;
        pd.enable_backface_cull = (desc->flags & SPECTRA_SERIES_FLAG_BACKFACE_CULL) != 0;
        pd.enable_blending      = true;

        // Convert vertex bindings/attributes via the pointer-compatible layout.
        static_assert(sizeof(CustomPipelineDesc::VertexBinding) == sizeof(SpectraVertexBinding));
        static_assert(sizeof(CustomPipelineDesc::VertexAttribute)
                      == sizeof(SpectraVertexAttribute));
        pd.vertex_bindings =
            reinterpret_cast<const CustomPipelineDesc::VertexBinding*>(desc->vertex_bindings);
        pd.vertex_binding_count = desc->vertex_binding_count;
        pd.vertex_attributes =
            reinterpret_cast<const CustomPipelineDesc::VertexAttribute*>(desc->vertex_attributes);
        pd.vertex_attribute_count = desc->vertex_attribute_count;

        // Capture C callbacks + user_data into std::function wrappers.
        auto upload_cb  = desc->upload_fn;
        auto draw_cb    = desc->draw_fn;
        auto bounds_cb  = desc->bounds_fn;
        auto cleanup_cb = desc->cleanup_fn;
        auto ud         = desc->user_data;

        // gpu_state convention (C ABI): every callback receives a pointer to the
        // host-owned per-series `void*` slot (pointer-to-pointer).  The plugin
        // allocates its state on the first upload by writing *slot, reads it in
        // draw, and frees it (and resets *slot) in cleanup.
        auto upload_fn =
            [upload_cb,
             ud](Backend& backend, const void* data, void*& gpu_state, size_t count) -> int
        {
            SpectraBackendHandle bh;
            bh.id = reinterpret_cast<uint64_t>(&backend);
            return upload_cb(bh, data, static_cast<void*>(&gpu_state), count, ud);
        };

        auto draw_fn = [draw_cb, ud](Backend&                   backend,
                                     PipelineHandle             pipeline,
                                     const void*                gpu_state,
                                     const float*               viewport_xywh,
                                     const SeriesPushConstants& pc) -> int
        {
            SpectraBackendHandle bh;
            bh.id = reinterpret_cast<uint64_t>(&backend);
            SpectraPipelineHandle ph;
            ph.id = pipeline.id;
            SpectraViewport vp;
            vp.x      = viewport_xywh[0];
            vp.y      = viewport_xywh[1];
            vp.width  = viewport_xywh[2];
            vp.height = viewport_xywh[3];

            // Copy push constants to C ABI layout.
            static_assert(sizeof(SpectraSeriesPushConst) == sizeof(SeriesPushConstants),
                          "Push constant layout mismatch");
            auto cpc = std::bit_cast<SpectraSeriesPushConst>(pc);

            // Same pointer-to-slot convention as upload/cleanup.
            const void* state_slot = gpu_state;
            return draw_cb(bh, ph, static_cast<const void*>(&state_slot), &vp, &cpc, ud);
        };

        CustomBoundsFn bounds_fn;
        if (bounds_cb)
        {
            bounds_fn = [bounds_cb, ud](const void* data, size_t count, float* bounds_out) -> int
            {
                SpectraRect rect;
                int         result = bounds_cb(data, count, &rect, ud);
                if (result == 0 && bounds_out)
                {
                    bounds_out[0] = rect.x_min;
                    bounds_out[1] = rect.x_max;
                    bounds_out[2] = rect.y_min;
                    bounds_out[3] = rect.y_max;
                }
                return result;
            };
        }

        CustomCleanupFn cleanup_fn;
        if (cleanup_cb)
        {
            cleanup_fn = [cleanup_cb, ud](Backend& backend, void*& gpu_state)
            {
                SpectraBackendHandle bh;
                bh.id = reinterpret_cast<uint64_t>(&backend);
                cleanup_cb(bh, static_cast<void*>(&gpu_state), ud);
            };
        }

        reg->register_type(desc->type_name,
                           pd,
                           std::move(upload_fn),
                           std::move(draw_fn),
                           std::move(bounds_fn),
                           std::move(cleanup_fn),
                           module_owner_of(upload_cb));
        return 0;
    }

    int spectra_unregister_series_type(void* registry, const char* type_name)
    {
        if (!registry || !type_name)
            return -1;
        auto* reg = static_cast<SeriesTypeRegistry*>(registry);
        reg->unregister_type(type_name);
        return 0;
    }

    // ─── Vector export of custom series (API v2.2) ───────────────────────────

    int spectra_register_series_vector_export(void*                       registry,
                                              const char*                 type_name,
                                              SpectraSeriesVectorExportFn export_fn,
                                              void*                       user_data)
    {
        if (!registry || !type_name || !export_fn)
            return -1;
        auto* reg = static_cast<SeriesTypeRegistry*>(registry);

        // Adapts the host sink to the C ABI table of function pointers.
        struct SinkAdapter
        {
            static void fill_polygon(void* host, const float* xy, uint32_t n, const float* rgba)
            {
                if (host && xy && rgba)
                    static_cast<CustomVectorSink*>(host)->fill_polygon(xy, n, rgba);
            }
            static void stroke_polyline(void*        host,
                                        const float* xy,
                                        uint32_t     n,
                                        const float* rgba,
                                        float        width_px)
            {
                if (host && xy && rgba)
                    static_cast<CustomVectorSink*>(host)->stroke_polyline(xy, n, rgba, width_px);
            }
            static void fill_rect(void*        host,
                                  float        x0,
                                  float        y0,
                                  float        x1,
                                  float        y1,
                                  const float* rgba)
            {
                if (host && rgba)
                    static_cast<CustomVectorSink*>(host)->fill_rect(x0, y0, x1, y1, rgba);
            }
        };

        auto fn = [export_fn, user_data](const void*       data,
                                         size_t            count,
                                         const float*      series_rgba,
                                         float             opacity,
                                         CustomVectorSink& sink) -> int
        {
            SpectraVectorSink c{};
            c.struct_size = sizeof(SpectraVectorSink);
            c.host        = &sink;
            for (int i = 0; i < 4; ++i)
                c.series_color[i] = series_rgba ? series_rgba[i] : 1.0f;
            c.opacity         = opacity;
            c.fill_polygon    = &SinkAdapter::fill_polygon;
            c.stroke_polyline = &SinkAdapter::stroke_polyline;
            c.fill_rect       = &SinkAdapter::fill_rect;
            return export_fn(data, count, &c, user_data);
        };
        return reg->set_vector_export(type_name, std::move(fn)) ? 0 : -1;
    }

    // ─── Backend C ABI helpers (API v2.0) ────────────────────────────────────

    SpectraBufferHandle spectra_backend_create_buffer(SpectraBackendHandle backend,
                                                      uint32_t             usage,
                                                      size_t               size_bytes)
    {
        auto* b = reinterpret_cast<Backend*>(backend.id);
        auto  u = static_cast<BufferUsage>(usage);
        auto  h = b->create_buffer(u, size_bytes);
        return SpectraBufferHandle{h.id};
    }

    void spectra_backend_destroy_buffer(SpectraBackendHandle backend, SpectraBufferHandle buffer)
    {
        auto* b = reinterpret_cast<Backend*>(backend.id);
        b->destroy_buffer(BufferHandle{buffer.id});
    }

    void spectra_backend_upload_buffer(SpectraBackendHandle backend,
                                       SpectraBufferHandle  buffer,
                                       const void*          data,
                                       size_t               size_bytes,
                                       size_t               offset)
    {
        auto* b = reinterpret_cast<Backend*>(backend.id);
        b->upload_buffer(BufferHandle{buffer.id}, data, size_bytes, offset);
    }

    void spectra_backend_bind_pipeline(SpectraBackendHandle backend, SpectraPipelineHandle pipeline)
    {
        auto* b = reinterpret_cast<Backend*>(backend.id);
        b->bind_pipeline(PipelineHandle{pipeline.id});
    }

    void spectra_backend_bind_buffer(SpectraBackendHandle backend,
                                     SpectraBufferHandle  buffer,
                                     uint32_t             binding)
    {
        auto* b = reinterpret_cast<Backend*>(backend.id);
        b->bind_buffer(BufferHandle{buffer.id}, binding);
    }

    void spectra_backend_bind_index_buffer(SpectraBackendHandle backend, SpectraBufferHandle buffer)
    {
        auto* b = reinterpret_cast<Backend*>(backend.id);
        b->bind_index_buffer(BufferHandle{buffer.id});
    }

    void spectra_backend_push_constants(SpectraBackendHandle          backend,
                                        const SpectraSeriesPushConst* pc)
    {
        if (!pc)
            return;
        auto*               b = reinterpret_cast<Backend*>(backend.id);
        SeriesPushConstants spc;
        static_assert(sizeof(SpectraSeriesPushConst) == sizeof(SeriesPushConstants),
                      "Push constant layout mismatch");
        spc = std::bit_cast<SeriesPushConstants>(*pc);
        b->push_constants(spc);
    }

    void spectra_backend_draw(SpectraBackendHandle backend,
                              uint32_t             vertex_count,
                              uint32_t             first_vertex)
    {
        auto* b = reinterpret_cast<Backend*>(backend.id);
        b->draw(vertex_count, first_vertex);
    }

    void spectra_backend_draw_instanced(SpectraBackendHandle backend,
                                        uint32_t             vertex_count,
                                        uint32_t             instance_count,
                                        uint32_t             first_vertex,
                                        uint32_t             first_instance)
    {
        auto* b = reinterpret_cast<Backend*>(backend.id);
        b->draw_instanced(vertex_count, instance_count, first_vertex, first_instance);
    }

    void spectra_backend_draw_indexed(SpectraBackendHandle backend,
                                      uint32_t             index_count,
                                      uint32_t             first_index,
                                      int32_t              vertex_offset)
    {
        auto* b = reinterpret_cast<Backend*>(backend.id);
        b->draw_indexed(index_count, first_index, vertex_offset);
    }

}   // extern "C"

// ─── PluginManager ───────────────────────────────────────────────────────────

namespace
{

// Series type names present in `after` but not in `before`.
std::vector<std::string> new_series_types(const std::vector<std::string>& before,
                                          const std::vector<std::string>& after)
{
    std::vector<std::string> added;
    for (const auto& name : after)
    {
        if (std::find(before.begin(), before.end(), name) == before.end())
            added.push_back(name);
    }
    return added;
}

// Registry entries for `names`, captured right after the plugin's init so
// later unloads remove exactly these entries.
std::vector<std::weak_ptr<SeriesTypeEntry>> series_type_entries(
    SeriesTypeRegistry*             reg,
    const std::vector<std::string>& names)
{
    std::vector<std::weak_ptr<SeriesTypeEntry>> out;
    if (!reg)
        return out;
    for (const auto& name : names)
    {
        if (auto e = reg->find_shared(name))
            out.push_back(e);
    }
    return out;
}

// Remove series types a plugin registered, so no std::function wrapper keeps
// pointing into the plugin's code once the library is closed.  Must run
// before dlclose/FreeLibrary.  Only the plugin's own entries are removed: a
// type the plugin already unregistered and another plugin re-registered under
// the same name is left alone.
void unregister_series_types(SeriesTypeRegistry*                                reg,
                             const std::vector<std::weak_ptr<SeriesTypeEntry>>& entries)
{
    if (!reg)
        return;
    for (const auto& weak : entries)
    {
        if (auto e = weak.lock())
            reg->unregister_entry(e);
    }
}

}   // namespace

struct PluginManager::HostHandles
{
    CommandRegistry commands;
    ShortcutManager shortcuts;   // also keeps what the plugins bound
    UndoManager     undo;
};

PluginManager::PluginManager() : handles_(std::make_unique<HostHandles>()) {}

PluginManager::~PluginManager()
{
    unload_all();
}

void PluginManager::set_command_registry(CommandRegistry* reg)
{
    registry_ = reg;
    handles_->commands.set_forward(reg);
}

void PluginManager::set_shortcut_manager(ShortcutManager* mgr)
{
    shortcut_mgr_ = mgr;
    handles_->shortcuts.set_forward(mgr);
}

void PluginManager::set_undo_manager(UndoManager* undo)
{
    undo_mgr_ = undo;
    handles_->undo.set_forward(undo);
}

void PluginManager::move_to_window(CommandRegistry* reg,
                                   ShortcutManager* shortcuts,
                                   UndoManager*     undo)
{
    std::lock_guard        lock(mutex_);
    CommandRegistry* const old_reg       = registry_;
    ShortcutManager* const old_shortcuts = shortcut_mgr_;
    UndoManager* const     old_undo      = undo_mgr_;
    // From here on a plugin's own thread reaches the new window.
    set_command_registry(reg);
    set_shortcut_manager(shortcuts);
    set_undo_manager(undo);
    for (const auto& p : plugins_)
    {
        if (old_reg && old_reg != reg)
        {
            for (const auto& id : old_reg->ids_owned_by(p.owner))
            {
                if (const Command* cmd = old_reg->find(id))
                    reg->register_command(*cmd);
                old_reg->unregister_command(id);
            }
        }
        if (old_undo && old_undo != undo)
            old_undo->remove_owned(p.owner);
    }
    if (old_shortcuts && old_shortcuts != shortcuts)
    {
        // Not one the user has given to something else since.
        for (const auto& b : handles_->shortcuts.all_bindings())
            if (old_shortcuts->command_for_shortcut(b.shortcut) == b.command_id
                && reg->find(b.command_id))
                shortcuts->bind_default(b.shortcut, b.command_id);
    }
}

void PluginManager::detach_host()
{
    std::lock_guard lock(mutex_);
    set_command_registry(nullptr);
    set_shortcut_manager(nullptr);
    set_undo_manager(nullptr);
    transform_reg_     = nullptr;
    overlay_reg_       = nullptr;
    export_format_reg_ = nullptr;
    data_source_reg_   = nullptr;
    series_type_reg_   = nullptr;
    backend_           = nullptr;
    ui_reg_            = nullptr;
}

SpectraPluginContext PluginManager::make_context(uint32_t minor_version) const
{
    SpectraPluginContext ctx{};
    ctx.api_version_major = SPECTRA_PLUGIN_API_VERSION_MAJOR;
    ctx.api_version_minor = minor_version;
    ctx.command_registry =
        registry_ ? static_cast<SpectraCommandRegistry>(&handles_->commands) : nullptr;
    ctx.shortcut_manager =
        shortcut_mgr_ ? static_cast<SpectraShortcutManager>(&handles_->shortcuts) : nullptr;
    ctx.undo_manager       = undo_mgr_ ? static_cast<SpectraUndoManager>(&handles_->undo) : nullptr;
    ctx.transform_registry = static_cast<SpectraTransformRegistry>(transform_reg_);
    ctx.overlay_registry   = static_cast<SpectraOverlayRegistry>(overlay_reg_);
    ctx.export_format_registry = static_cast<SpectraExportFormatRegistry>(export_format_reg_);
    ctx.data_source_registry   = static_cast<SpectraDataSourceRegistry>(data_source_reg_);
    ctx.series_type_registry   = static_cast<SpectraSeriesTypeRegistry>(series_type_reg_);
    ctx.backend_handle         = static_cast<void*>(backend_);
    ctx.panel_registry         = static_cast<SpectraPanelRegistry>(ui_reg_);
    ctx.menu_registry          = static_cast<SpectraMenuRegistry>(ui_reg_);
    return ctx;
}

bool PluginManager::load_plugin(const std::string& path, std::string* error)
{
    std::lock_guard lock(mutex_);

    const auto fail = [&](const std::string& why)
    {
        SPECTRA_LOG_WARN("plugin", "Could not load plugin '{}': {}", path, why);
        if (error)
            *error = why;
        return false;
    };

    // Check if already loaded
    for (const auto& p : plugins_)
    {
        if (p.path == path && p.loaded)
        {
            if (error)
                *error = "it is already loaded";
            return false;
        }
    }

    // Manifest pre-check before opening the shared library
    PluginManifest manifest;
    std::string    manifest_path = find_plugin_manifest_path(path);
    if (!manifest_path.empty())
    {
        manifest = load_plugin_manifest(manifest_path);
        if (manifest.is_valid())
        {
            if (!manifest.is_api_compatible(SPECTRA_PLUGIN_API_VERSION_MAJOR,
                                            SPECTRA_PLUGIN_API_VERSION_MINOR))
            {
                return fail("it needs plugin API " + manifest.api_version + ", this Spectra has "
                            + std::to_string(SPECTRA_PLUGIN_API_VERSION_MAJOR) + "."
                            + std::to_string(SPECTRA_PLUGIN_API_VERSION_MINOR));
            }
            SPECTRA_LOG_INFO("plugin",
                             "Loading plugin '{}' v{} by {} (API v{})",
                             manifest.name,
                             manifest.version,
                             manifest.author.empty() ? "unknown" : manifest.author,
                             manifest.api_version);
        }
        if (manifest.needs_newer_spectra(SPECTRA_VERSION_STRING))
            SPECTRA_LOG_WARN("plugin",
                             "Plugin '{}' is made for Spectra {} or newer, this is {}",
                             manifest.name.empty() ? path : manifest.name,
                             manifest.min_spectra_version,
                             SPECTRA_VERSION_STRING);
    }

    if (const std::string why = incomplete_library_reason(path); !why.empty())
        return fail(why);
    // Before the library's own code runs: the last line of a log that ends here.
    SPECTRA_LOG_INFO("plugin", "Opening plugin {}", path);

    void*                   handle      = nullptr;
    SpectraPluginInitFn     init_fn     = nullptr;
    SpectraPluginShutdownFn shutdown_fn = nullptr;

#ifdef _WIN32
    handle = LoadLibraryA(path.c_str());
    if (!handle)
        return fail(std::system_category().message(static_cast<int>(GetLastError())));
    init_fn = reinterpret_cast<SpectraPluginInitFn>(
        GetProcAddress(static_cast<HMODULE>(handle), "spectra_plugin_init"));
    shutdown_fn = reinterpret_cast<SpectraPluginShutdownFn>(
        GetProcAddress(static_cast<HMODULE>(handle), "spectra_plugin_shutdown"));
#else
    handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle)
    {
        const char* why = dlerror();
        return fail(why ? why : "the system could not open it");
    }
    init_fn = reinterpret_cast<SpectraPluginInitFn>(dlsym(handle, "spectra_plugin_init"));
    shutdown_fn =
        reinterpret_cast<SpectraPluginShutdownFn>(dlsym(handle, "spectra_plugin_shutdown"));
#endif

    if (!init_fn)
    {
#ifdef _WIN32
        FreeLibrary(static_cast<HMODULE>(handle));
#else
        dlclose(handle);
#endif
        return fail("it is not a Spectra plugin (no spectra_plugin_init)");
    }

    // Token every registration made with this plugin's callbacks carries
    // (see module_owner_of_address()).
    const void* owner = module_owner_of(init_fn);

    const std::vector<std::string> series_types_before =
        series_type_reg_ ? series_type_reg_->type_names() : std::vector<std::string>{};

    SpectraPluginContext ctx = make_context(SPECTRA_PLUGIN_API_VERSION_MINOR);
    SpectraPluginInfo    info{};
    auto                 t0     = std::chrono::steady_clock::now();
    int                  result = -1;
    PluginDiagnostics    init_diag{};
    const auto           guard_res = plugin_guard_invoke(
        "spectra_plugin_init",
        [&]() { result = init_fn(&ctx, &info); },
        &init_diag);
    if (guard_res != PluginCallResult::Success)
        result = -1;
    auto   t1 = std::chrono::steady_clock::now();
    size_t init_us =
        static_cast<size_t>(std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());

    // Track which custom series types this plugin registered during init.
    std::vector<std::string> plugin_series_types;
    if (series_type_reg_)
        plugin_series_types = new_series_types(series_types_before, series_type_reg_->type_names());
    auto plugin_series_entries = series_type_entries(series_type_reg_, plugin_series_types);

    if (result != 0)
    {
        unregister_series_types(series_type_reg_, plugin_series_entries);
        release_registrations(owner);
        plugin_series_entries.clear();   // see close_plugin()
#ifdef _WIN32
        FreeLibrary(static_cast<HMODULE>(handle));
#else
        dlclose(handle);
#endif
        return fail(guard_res == PluginCallResult::Success
                        ? "its start-up failed with code " + std::to_string(result)
                        : "its start-up crashed: " + init_diag.last_fault_reason);
    }

    // Version compatibility check
    if (info.api_version_major != SPECTRA_PLUGIN_API_VERSION_MAJOR)
    {
        unregister_series_types(series_type_reg_, plugin_series_entries);
        release_registrations(owner);
        plugin_series_entries.clear();   // see close_plugin()
#ifdef _WIN32
        FreeLibrary(static_cast<HMODULE>(handle));
#else
        dlclose(handle);
#endif
        return fail("it was built for plugin API " + std::to_string(info.api_version_major)
                    + ", this Spectra has " + std::to_string(SPECTRA_PLUGIN_API_VERSION_MAJOR));
    }

    // Minor version negotiation
    uint32_t plugin_minor = info.api_version_minor;
    if (plugin_minor > SPECTRA_PLUGIN_API_VERSION_MINOR)
    {
        SPECTRA_LOG_WARN("plugin",
                         "Plugin '{}' requests API v{}.{} but host only supports v{}.{}. "
                         "Some features may not be available.",
                         info.name ? info.name : "Unknown",
                         info.api_version_major,
                         plugin_minor,
                         SPECTRA_PLUGIN_API_VERSION_MAJOR,
                         SPECTRA_PLUGIN_API_VERSION_MINOR);
    }

    PluginEntry entry;
    entry.name                           = info.name ? info.name : "Unknown";
    entry.version                        = info.version ? info.version : "0.0.0";
    entry.author                         = info.author ? info.author : "";
    entry.description                    = info.description ? info.description : "";
    entry.path                           = path;
    entry.loaded                         = true;
    entry.enabled                        = true;
    entry.api_version_minor              = plugin_minor;
    entry.handle                         = handle;
    entry.owner                          = owner;
    entry.shutdown_fn                    = shutdown_fn;
    entry.diagnostics.init_time_us       = init_us;
    entry.manifest                       = std::move(manifest);
    entry.registered_series_types        = std::move(plugin_series_types);
    entry.registered_series_type_entries = std::move(plugin_series_entries);

    plugins_.push_back(std::move(entry));
    return true;
}

void PluginManager::release_registrations(const void* owner)
{
    if (registry_)
    {
        for (const auto& cmd_id : registry_->ids_owned_by(owner))
        {
            registry_->unregister_command(cmd_id);
            handles_->shortcuts.unbind_command(cmd_id);
        }
    }
    // Series types first: unregistering notifies the Renderer, which runs the
    // plugin's cleanup_fn for every live series of those types.
    if (series_type_reg_)
        series_type_reg_->unregister_owner(owner);
    if (transform_reg_)
        transform_reg_->unregister_owner(owner);
    if (overlay_reg_)
        overlay_reg_->unregister_owner(owner);
    if (export_format_reg_)
        export_format_reg_->unregister_owner(owner);
    if (data_source_reg_)
        data_source_reg_->unregister_owner(owner);   // stops running sources first
    if (undo_mgr_)
        undo_mgr_->remove_owned(owner);
    if (ui_reg_)
        ui_reg_->remove_owner(owner);
}

void PluginManager::close_plugin(PluginEntry& p)
{
    // Drop every registration whose callbacks point into the plugin before
    // shutdown and before its code is unmapped.  Series types tracked at init
    // are removed by entry so a same-named type of another plugin is kept.
    // Live custom series of a removed type stay in their figures: their plugin
    // GPU state is released now and they draw nothing until a type of that
    // name is registered again.
    unregister_series_types(series_type_reg_, p.registered_series_type_entries);
    release_registrations(p.owner);

    if (p.shutdown_fn)
        plugin_guard_invoke("spectra_plugin_shutdown", [&]() { p.shutdown_fn(); });

    // Anything the plugin registered from its shutdown function.
    release_registrations(p.owner);

    // A plugin that links spectra statically (Windows) created these entries'
    // shared_ptr control blocks in its own module; releasing the last weak
    // reference after FreeLibrary would call into unmapped code.
    p.registered_series_type_entries.clear();
    p.registered_series_type_entries.shrink_to_fit();

    if (p.handle)
    {
#ifdef _WIN32
        FreeLibrary(static_cast<HMODULE>(p.handle));
#else
        dlclose(p.handle);
#endif
    }
    p.handle = nullptr;
    p.loaded = false;
}

bool PluginManager::unload_plugin(const std::string& name)
{
    std::lock_guard lock(mutex_);

    for (auto it = plugins_.begin(); it != plugins_.end(); ++it)
    {
        if (it->name == name && it->loaded)
        {
            close_plugin(*it);
            plugins_.erase(it);
            return true;
        }
    }
    return false;
}

void PluginManager::unload_all()
{
    std::lock_guard lock(mutex_);

    for (auto& p : plugins_)
    {
        if (p.loaded)
            close_plugin(p);
    }
    plugins_.clear();
}

std::vector<PluginEntry> PluginManager::plugins() const
{
    std::lock_guard lock(mutex_);
    return plugins_;
}

const PluginEntry* PluginManager::find_plugin(const std::string& name) const
{
    std::lock_guard lock(mutex_);
    for (const auto& p : plugins_)
    {
        if (p.name == name)
            return &p;
    }
    return nullptr;
}

const PluginDiagnostics* PluginManager::diagnostics(const std::string& name) const
{
    std::lock_guard lock(mutex_);
    for (const auto& p : plugins_)
    {
        if (p.name == name)
            return &p.diagnostics;
    }
    return nullptr;
}

size_t PluginManager::plugin_count() const
{
    std::lock_guard lock(mutex_);
    return plugins_.size();
}

void PluginManager::set_plugin_enabled(const std::string& name, bool enabled)
{
    std::lock_guard lock(mutex_);
    for (auto& p : plugins_)
    {
        if (p.name == name)
        {
            p.enabled = enabled;
            // Gate every extension the plugin registered, not just commands.
            if (registry_)
            {
                for (const auto& cmd_id : registry_->ids_owned_by(p.owner))
                    registry_->set_enabled(cmd_id, enabled);
            }
            if (series_type_reg_)
                series_type_reg_->set_owner_enabled(p.owner, enabled);
            if (transform_reg_)
                transform_reg_->set_owner_enabled(p.owner, enabled);
            if (overlay_reg_)
                overlay_reg_->set_owner_enabled(p.owner, enabled);
            if (export_format_reg_)
                export_format_reg_->set_owner_enabled(p.owner, enabled);
            if (data_source_reg_)
                data_source_reg_->set_owner_enabled(p.owner, enabled);   // stops running sources
            if (ui_reg_)
                ui_reg_->set_owner_enabled(p.owner, enabled);
            break;
        }
    }
}

std::vector<std::string> PluginManager::discover(const std::string& directory) const
{
    std::vector<std::string> paths;
    try
    {
        if (!std::filesystem::exists(directory))
            return paths;
        for (const auto& entry : std::filesystem::directory_iterator(directory))
        {
            if (!entry.is_regular_file())
                continue;
            auto ext = entry.path().extension().string();
#ifdef _WIN32
            if (ext == ".dll")
            {
#elif defined(__APPLE__)
            if (ext == ".dylib")
            {
#else
            if (ext == ".so")
            {
#endif
                paths.push_back(entry.path().string());
            }
        }
    }
    catch (...)
    {
        // Ignore filesystem errors
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}

PluginManager::ScanResult PluginManager::load_from(const std::vector<std::string>& dirs,
                                                   const std::vector<std::string>& skip)
{
    // A folder can be given twice, or reached through a link.
    const auto same_file = [](const std::string& a, const std::string& b)
    {
        std::error_code ec;
        return a == b || std::filesystem::equivalent(a, b, ec);
    };
    ScanResult result;
    for (const auto& dir : dirs)
    {
        for (const auto& path : discover(dir))
        {
            const auto is_path = [&](const std::string& other) { return same_file(path, other); };
            if (std::any_of(skip.begin(), skip.end(), is_path))
                continue;
            const auto loaded = plugins();
            if (std::any_of(loaded.begin(),
                            loaded.end(),
                            [&](const PluginEntry& p) { return is_path(p.path); }))
                continue;
            std::string why;
            if (load_plugin(path, &why))
                ++result.loaded;
            else
                result.failures.push_back(path + ": " + why);
        }
    }
    return result;
}

std::string PluginManager::default_plugin_dir()
{
    const std::filesystem::path dir = user_config_dir();
    if (dir.empty())
        return "plugins";
    return (dir / "plugins").string();
}

std::string PluginManager::contributions(const PluginEntry& plugin) const
{
    std::vector<std::string> parts;
    auto add = [&](size_t n, const char* one, const char* many, const char* where)
    {
        if (n == 0)
            return;
        parts.push_back(std::to_string(n) + " " + (n == 1 ? one : many) + " (" + where + ")");
    };
    const void*                    owner = plugin.owner;
    const std::vector<std::string> menus =
        ui_reg_ ? ui_reg_->menus_of(owner) : std::vector<std::string>();
    std::string menu_names;
    for (const auto& menu : std::set<std::string>(menus.begin(), menus.end()))
        menu_names += (menu_names.empty() ? "" : ", ") + menu;
    add(owner && transform_reg_ ? transform_reg_->count_owned(owner) : 0,
        "transform",
        "transforms",
        "Transforms menu, Plugins");
    add(registry_ ? registry_->ids_owned_by(owner).size() : 0,
        "command",
        "commands",
        "command palette, Ctrl+K");
    add(ui_reg_ ? ui_reg_->panels_of(owner) : 0, "panel", "panels", "rail and View menu");
    add(menus.size(), "menu item", "menu items", menu_names.c_str());
    add(owner && overlay_reg_ ? overlay_reg_->count_owned(owner) : 0,
        "overlay",
        "overlays",
        "drawn on the plots");
    add(owner && export_format_reg_ ? export_format_reg_->count_owned(owner) : 0,
        "export format",
        "export formats",
        "File > Export");
    add(owner && data_source_reg_ ? data_source_reg_->count_owned(owner) : 0,
        "data source",
        "data sources",
        "Topics panel, Data sources");
    add(plugin.registered_series_types.size(), "series type", "series types", "plot types");
    if (parts.empty())
        return "Adds nothing yet";
    std::string out = "Adds ";
    for (size_t i = 0; i < parts.size(); ++i)
        out += (i == 0 ? "" : ", ") + parts[i];
    return out;
}

std::vector<std::string> PluginManager::notices(const PluginEntry& plugin) const
{
    std::vector<std::string> out;
    if (plugin.manifest.needs_newer_spectra(SPECTRA_VERSION_STRING))
        out.push_back("It is made for Spectra " + plugin.manifest.min_spectra_version
                      + " or newer, this is " SPECTRA_VERSION_STRING ": parts of it may not work");
    if (!registry_ || !shortcut_mgr_)
        return out;
    for (const auto& id : registry_->ids_owned_by(plugin.owner))
    {
        const Command* cmd = registry_->find(id);
        const Shortcut sc  = cmd ? Shortcut::from_string(cmd->shortcut) : Shortcut{};
        if (!sc.valid())
            continue;
        if (const Command* other = other_command_of_shortcut(*shortcut_mgr_, registry_, sc, id))
            out.push_back(sc.display_string() + " does not run \"" + cmd->label + "\": \""
                          + other->label + "\" has it (Settings > Shortcuts)");
    }
    return out;
}

// ─── Serialization ───────────────────────────────────────────────────────────

static std::string escape_json(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s)
    {
        switch (c)
        {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            default:
                out += c;
                break;
        }
    }
    return out;
}

std::string PluginManager::serialize_state() const
{
    std::lock_guard lock(mutex_);
    std::string     out = "{\n  \"plugins\": [\n";
    for (size_t i = 0; i < plugins_.size(); ++i)
    {
        const auto& p = plugins_[i];
        out += R"(    {"name": ")" + escape_json(p.name) + R"(", "path": ")" + escape_json(p.path)
               + R"(", "enabled": )" + (p.enabled ? "true" : "false") + "}";
        if (i + 1 < plugins_.size())
            out += ",";
        out += "\n";
    }
    out += "  ]\n}\n";
    return out;
}

bool PluginManager::deserialize_state(const std::string& json)
{
    struct StateEntry
    {
        std::string name;
        std::string path;
        bool        enabled = true;
    };

    auto read_json_string = [&](size_t from_colon) -> std::pair<std::string, size_t>
    {
        auto q1 = json.find('"', from_colon);
        if (q1 == std::string::npos)
            return {"", std::string::npos};
        std::string text;
        for (size_t i = q1 + 1; i < json.size(); ++i)
        {
            if (json[i] == '"')
                return {text, i + 1};
            if (json[i] == '\\' && i + 1 < json.size())
            {
                const char c = json[++i];
                text += c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c;
            }
            else
                text += json[i];
        }
        return {"", std::string::npos};
    };

    std::vector<StateEntry> entries;
    size_t                  pos = 0;
    while ((pos = json.find("\"name\"", pos)) != std::string::npos)
    {
        StateEntry e;

        auto name_colon = json.find(':', pos);
        if (name_colon == std::string::npos)
            break;
        auto [name, after_name] = read_json_string(name_colon + 1);
        if (after_name == std::string::npos)
            break;
        e.name = name;

        auto path_key = json.find("\"path\"", after_name);
        if (path_key == std::string::npos)
            break;
        auto path_colon = json.find(':', path_key);
        if (path_colon == std::string::npos)
            break;
        auto [path, after_path] = read_json_string(path_colon + 1);
        if (after_path == std::string::npos)
            break;
        e.path = path;

        auto enabled_key = json.find("\"enabled\"", after_path);
        if (enabled_key != std::string::npos)
        {
            auto enabled_colon = json.find(':', enabled_key);
            if (enabled_colon != std::string::npos)
            {
                auto rest = json.substr(enabled_colon + 1, 10);
                e.enabled = rest.find("true") != std::string::npos;
            }
        }

        if (!e.path.empty())
            entries.push_back(std::move(e));

        pos = after_path;
    }

    for (const auto& e : entries)
    {
        if (!e.path.empty())
            load_plugin(e.path);

        std::string plugin_name = e.name;
        if (plugin_name.empty())
        {
            auto loaded = plugins();
            for (const auto& p : loaded)
            {
                if (p.path == e.path)
                {
                    plugin_name = p.name;
                    break;
                }
            }
        }

        if (!plugin_name.empty())
            set_plugin_enabled(plugin_name, e.enabled);
    }

    return true;
}

}   // namespace spectra
