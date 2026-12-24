#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/plugin_guard.hpp"
#include "plugin_manifest.hpp"

// Cross-platform symbol export macro for plugin entry points.
// Plugins must use SPECTRA_PLUGIN_API on spectra_plugin_init / spectra_plugin_shutdown.
#ifdef _WIN32
    #define SPECTRA_PLUGIN_API __declspec(dllexport)
#else
    #define SPECTRA_PLUGIN_API __attribute__((visibility("default")))
#endif

namespace spectra
{

class CommandRegistry;
class ShortcutManager;
class UndoManager;
class OverlayRegistry;
class ExportFormatRegistry;
class DataSourceRegistry;
class PluginUiRegistry;
class SeriesTypeRegistry;
struct SeriesTypeEntry;
class Backend;

// ─── Stable C ABI for plugins ────────────────────────────────────────────────
//
// Plugins are shared libraries (.so / .dll / .dylib) that export a single
// entry point: spectra_plugin_init(). The host calls this with a PluginContext
// that provides access to command registration, shortcuts, and undo.
//
// The C ABI ensures binary compatibility across compiler versions.
//
// Ownership: every registration (command, transform, overlay, export format,
// data source, custom series type, undo action) is attributed to the module
// that contains its callback.  When the plugin is unloaded the host removes all
// of them before calling spectra_plugin_shutdown() and closing the library, and
// disabling the plugin deactivates all of them (see PluginManager).  Plugins
// may still unregister their own registrations; it is not required.

extern "C"
{
// Plugin API version — bump major on breaking changes.
#define SPECTRA_PLUGIN_API_VERSION_MAJOR 2
#define SPECTRA_PLUGIN_API_VERSION_MINOR 3

    // Opaque handles (pointers cast to void* for C ABI stability)
    typedef void* SpectraCommandRegistry;
    typedef void* SpectraShortcutManager;
    typedef void* SpectraUndoManager;
    typedef void* SpectraTransformRegistry;
    typedef void* SpectraOverlayRegistry;
    typedef void* SpectraExportFormatRegistry;
    typedef void* SpectraDataSourceRegistry;
    typedef void* SpectraSeriesTypeRegistry;
    typedef void* SpectraPanelRegistry;   // v2.3
    typedef void* SpectraMenuRegistry;    // v2.3

    // Plugin context passed to plugin_init.
    struct SpectraPluginContext
    {
        uint32_t               api_version_major;
        uint32_t               api_version_minor;
        SpectraCommandRegistry command_registry;
        SpectraShortcutManager shortcut_manager;
        SpectraUndoManager     undo_manager;

        // Added in API v1.1
        SpectraTransformRegistry transform_registry;   // nullptr for v1.0 plugins

        // Added in API v1.2
        SpectraOverlayRegistry overlay_registry;   // nullptr for v1.0/v1.1 plugins

        // Added in API v1.3
        SpectraExportFormatRegistry export_format_registry;   // nullptr for v1.0-v1.2 plugins
        SpectraDataSourceRegistry   data_source_registry;     // nullptr for v1.0-v1.2 plugins

        // Added in API v2.0
        SpectraSeriesTypeRegistry series_type_registry;   // nullptr for v1.x plugins
        void*                     backend_handle;         // opaque Backend* for C ABI wrappers

        // Added in API v2.3 (check spectra_plugin_api_at_least(ctx, 2, 3))
        SpectraPanelRegistry panel_registry;   // panels in the host window
        SpectraMenuRegistry  menu_registry;    // menu items in the host window
    };

    // Returns non-zero when the host context provides at least API v{major}.{minor}.
    //
    // Compare the version as a (major, minor) pair: the minor number restarts at
    // 0 on each major bump, so a v2.0 host provides every v1.x feature even
    // though its minor number is lower.  Testing api_version_minor alone (e.g.
    // `ctx->api_version_minor >= 2`) silently skips registration on newer
    // hosts.  Still null-check the registry pointer before using it.
    static inline int spectra_plugin_api_at_least(const SpectraPluginContext* ctx,
                                                  uint32_t                    major,
                                                  uint32_t                    minor)
    {
        if (!ctx)
            return 0;
        if (ctx->api_version_major != major)
            return ctx->api_version_major > major ? 1 : 0;
        return ctx->api_version_minor >= minor ? 1 : 0;
    }

    // Plugin info returned by plugin_init.
    struct SpectraPluginInfo
    {
        const char* name;                // Human-readable plugin name
        const char* version;             // Plugin version string
        const char* author;              // Author name
        const char* description;         // Short description
        uint32_t    api_version_major;   // API version the plugin was built against
        uint32_t    api_version_minor;
    };

    // C ABI functions for command registration
    typedef void (*SpectraCommandCallback)(void* user_data);

    struct SpectraCommandDesc
    {
        const char*            id;
        const char*            label;
        const char*            category;
        const char*            shortcut_hint;
        SpectraCommandCallback callback;
        void*                  user_data;
    };

    // ─── Transform callback signatures (added in API v1.1) ─────────────────────

    // Scalar transform: applied per Y element.
    typedef float (*SpectraTransformCallback)(float value, void* user_data);

    // XY transform: can change both axes and output length.
    typedef void (*SpectraXYTransformCallback)(const float* x_in,
                                               const float* y_in,
                                               size_t       count,
                                               float*       x_out,
                                               float*       y_out,
                                               size_t*      out_count,
                                               void*        user_data);

    // Plugin entry point signature.
    // Returns 0 on success, non-zero on failure.
    typedef int (*SpectraPluginInitFn)(const SpectraPluginContext* ctx,
                                       SpectraPluginInfo*          info_out);

    // Plugin cleanup signature (optional).
    typedef void (*SpectraPluginShutdownFn)(void);

    // ─── C ABI host functions (called by plugins) ────────────────────────────────

    // Register a command via C ABI.
    int spectra_register_command(SpectraCommandRegistry registry, const SpectraCommandDesc* desc);

    // Unregister a command via C ABI.
    int spectra_unregister_command(SpectraCommandRegistry registry, const char* command_id);

    // Execute a command via C ABI.
    int spectra_execute_command(SpectraCommandRegistry registry, const char* command_id);

    // Bind a shortcut via C ABI.
    int spectra_bind_shortcut(SpectraShortcutManager manager,
                              const char*            shortcut_str,
                              const char*            command_id);

    // Push an undo action via C ABI.
    int spectra_push_undo(SpectraUndoManager     manager,
                          const char*            description,
                          SpectraCommandCallback undo_fn,
                          void*                  undo_data,
                          SpectraCommandCallback redo_fn,
                          void*                  redo_data);

    // ─── Panels and menu items (added in API v2.3) ───────────────────────────────
    //
    // They appear in the host window (the window whose commands the plugin
    // registers into) and move to the next window when it closes.  Both are
    // removed when the plugin is unloaded and hidden or greyed out while it is
    // disabled.  They take effect at the host window's next frame.
    //
    // Return codes: 0 ok, -1 bad argument, -2 ImGui version mismatch (the
    // panel's imgui_version is not the host's IMGUI_VERSION_NUM), -3 duplicate
    // id or menu path, -4 unknown command.

    // Draws the panel's contents between the host's ImGui::Begin() and End():
    // call ImGui::SetCurrentContext(imgui_context) first if the plugin carries
    // its own copy of ImGui.
    typedef void (*SpectraPanelDrawFn)(void* user_data, void* imgui_context);

    typedef enum
    {
        SPECTRA_DOCK_FLOATING = 0,
        SPECTRA_DOCK_LEFT     = 1,
        SPECTRA_DOCK_RIGHT    = 2,
        SPECTRA_DOCK_BOTTOM   = 3
    } SpectraDockSlot;

    typedef struct SpectraPanelDesc
    {
        const char*        id;                // unique, e.g. "myplugin.stats"
        const char*        title;             // window title, also the View menu entry
        const char*        category;          // nullptr: "Plugins"
        SpectraDockSlot    slot;              // where it docks the first time it opens
        int                default_visible;   // non-zero: open when registered
        int                imgui_version;     // IMGUI_VERSION_NUM the plugin was built with
        SpectraPanelDrawFn draw;
        void*              user_data;
    } SpectraPanelDesc;

    int spectra_register_panel(SpectraPanelRegistry registry, const SpectraPanelDesc* desc);

    // @p menu_path is "Menu/Item" or "Menu/Submenu/Item"; the last part is the
    // label.  @p command_id must already be registered.
    int spectra_register_menu_item(SpectraMenuRegistry registry,
                                   const char*         menu_path,
                                   const char*         command_id);

    // ─── Overlay colours ─────────────────────────────────────────────────────────
    //
    // Every overlay colour — the `color_rgba` argument of the spectra_overlay_draw_*
    // helpers and each SpectraOverlayTheme field — is a packed 32-bit value with
    // RED in the LOW byte (ImGui's IM_COL32 layout):
    //
    //     bits  0..7  = R      bits 16..23 = B
    //     bits  8..15 = G      bits 24..31 = A
    //
    // Written as a hex literal that reads 0xAABBGGRR, not 0xRRGGBBAA: opaque yellow
    // is 0xFF00FFFF, and 0xFFFFFF00 is opaque CYAN.  Build colours with
    // SPECTRA_OVERLAY_COLOR(r, g, b, a) / spectra_overlay_pack_rgba() instead of
    // writing literals by hand, and prefer the host theme colours in
    // SpectraOverlayContext::theme (API v2.1+) so overlays read on every theme.

#define SPECTRA_OVERLAY_COLOR(r, g, b, a)                                         \
    ((uint32_t)((((uint32_t)(a) & 0xFFu) << 24) | (((uint32_t)(b) & 0xFFu) << 16) \
                | (((uint32_t)(g) & 0xFFu) << 8) | ((uint32_t)(r) & 0xFFu)))

    // Pack 8-bit channels into an overlay colour (see layout above).
    static inline uint32_t spectra_overlay_pack_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        return SPECTRA_OVERLAY_COLOR(r, g, b, a);
    }

    // Return `color` with its alpha multiplied by `alpha_scale` (clamped to [0, 1]).
    static inline uint32_t spectra_overlay_color_scale_alpha(uint32_t color, float alpha_scale)
    {
        if (!(alpha_scale > 0.0f))   // also catches NaN
            alpha_scale = 0.0f;
        if (alpha_scale > 1.0f)
            alpha_scale = 1.0f;
        const float a = (float)((color >> 24) & 0xFFu) * alpha_scale + 0.5f;
        return (color & 0x00FFFFFFu) | ((uint32_t)a << 24);
    }

    // ─── Overlay context + drawing helpers (added in API v1.2) ─────────────────────

    // Host theme colours handed to overlays (added in API v2.1).  Packed as described
    // above, so they can be passed straight to the spectra_overlay_draw_* helpers.
    typedef struct SpectraOverlayTheme
    {
        uint32_t canvas_bg;        // plot area background
        uint32_t crosshair;        // cursor guide lines (same colour as the built-in crosshair)
        uint32_t text;             // primary text
        uint32_t text_secondary;   // secondary / dimmer text
        uint32_t label_bg;         // tooltip / readout label background
        uint32_t label_border;     // tooltip / readout label border
        uint32_t accent;           // theme accent (highlights, markers)
        uint32_t axis_line;        // axis spine colour
        uint32_t grid_major;       // major grid line colour
    } SpectraOverlayTheme;

    // SpectraOverlayContext::flags bits (API v2.1+).
#define SPECTRA_OVERLAY_FLAG_HAS_THEME 0x1u   // `theme` holds the host's current theme colours

    struct SpectraOverlayContext;

    // Measures `text` in the host UI font; writes its size in pixels (API v2.1+).
    typedef void (*SpectraOverlayMeasureTextFn)(const struct SpectraOverlayContext* ctx,
                                                const char*                         text,
                                                float*                              out_w,
                                                float*                              out_h);

    // Context passed to overlay draw callbacks.
    //
    // All coordinates are in host window pixels (the same space as the draw helpers).
    // The struct only grows at the end.  Fields after `reserved_` exist only when the
    // host reported API v2.1 or newer to spectra_plugin_init (major > 2, or major == 2
    // and minor >= 1); an older host passes a shorter struct, so do not read them
    // otherwise.  Newer hosts may append more fields: `struct_size` is the size the
    // host filled in.
    struct SpectraOverlayContext
    {
        float    viewport_x;
        float    viewport_y;
        float    viewport_w;
        float    viewport_h;
        float    mouse_x;
        float    mouse_y;
        int      is_hovered;   // bool as int for C ABI
        uint32_t figure_id;
        int      axes_index;
        int      series_count;
        void*    reserved_;   // internal draw list — do not use from plugins

        // Added in API v2.1.  ui_scale is the UI scale factor (1.0 = 100%): multiply
        // pixel constants such as thicknesses, radii and gaps by it.  font_size is the
        // current UI font height in pixels (already scaled).
        uint32_t                    struct_size;    // sizeof(SpectraOverlayContext), host build
        uint32_t                    flags;          // SPECTRA_OVERLAY_FLAG_* bits
        float                       ui_scale;       // see above
        float                       font_size;      // see above
        SpectraOverlayTheme         theme;          // valid if flags & ..._FLAG_HAS_THEME
        SpectraOverlayMeasureTextFn measure_text;   // may be NULL
    };

    // Position a label_w x label_h label beside an anchor point (e.g. the cursor) so it
    // stays inside the context's viewport.  The preferred spot is up-and-right of the
    // anchor, `gap` pixels away; the label flips to the left / below when it would cross
    // the right / top edge, and is finally clamped `pad` pixels inside the viewport
    // (left/top edges win when the label is larger than the viewport).  Writes the
    // label's top-left corner.  Uses only API v1.2 fields.
    static inline void spectra_overlay_place_label(const struct SpectraOverlayContext* ctx,
                                                   float                               anchor_x,
                                                   float                               anchor_y,
                                                   float                               label_w,
                                                   float                               label_h,
                                                   float                               gap,
                                                   float                               pad,
                                                   float*                              out_x,
                                                   float*                              out_y)
    {
        if (!ctx || !out_x || !out_y)
            return;
        const float left   = ctx->viewport_x + pad;
        const float top    = ctx->viewport_y + pad;
        const float right  = ctx->viewport_x + ctx->viewport_w - pad;
        const float bottom = ctx->viewport_y + ctx->viewport_h - pad;

        float x = anchor_x + gap;
        if (x + label_w > right)
            x = anchor_x - gap - label_w;
        float y = anchor_y - gap - label_h;
        if (y < top)
            y = anchor_y + gap;

        if (x + label_w > right)
            x = right - label_w;
        if (x < left)
            x = left;
        if (y + label_h > bottom)
            y = bottom - label_h;
        if (y < top)
            y = top;
        *out_x = x;
        *out_y = y;
    }

    // Overlay draw callback signature.
    typedef void (*SpectraOverlayCallback)(const SpectraOverlayContext* ctx, void* user_data);

    // ─── Transform registration (added in API v1.1) ──────────────────────────────

    // Register a scalar transform (applied to each Y value independently).
    int spectra_register_transform(SpectraTransformRegistry registry,
                                   const char*              name,
                                   SpectraTransformCallback callback,
                                   void*                    user_data,
                                   const char*              description);

    // Register an XY transform (can change both X and Y arrays and their length).
    int spectra_register_xy_transform(SpectraTransformRegistry   registry,
                                      const char*                name,
                                      SpectraXYTransformCallback callback,
                                      void*                      user_data,
                                      const char*                description);

    // Unregister a scalar/XY transform previously registered by name.
    int spectra_unregister_transform(SpectraTransformRegistry registry, const char* name);

    // ─── Overlay registration (added in API v1.2) ────────────────────────────────

    // Register an overlay that will be drawn on every axes viewport.
    int spectra_register_overlay(SpectraOverlayRegistry registry,
                                 const char*            name,
                                 SpectraOverlayCallback callback,
                                 void*                  user_data);

    // Unregister a previously registered overlay.
    int spectra_unregister_overlay(SpectraOverlayRegistry registry, const char* name);

    // ─── Export format types + registration (added in API v1.3) ──────────────────

    // Export callback context — passed to the plugin's export function.
    struct SpectraExportContext
    {
        const char*    figure_json;       // JSON description of axes/series/labels/limits
        size_t         figure_json_len;   // Length of the JSON string
        const uint8_t* rgba_pixels;       // Raw RGBA pixel buffer (may be NULL)
        uint32_t       pixel_width;       // Pixel buffer width
        uint32_t       pixel_height;      // Pixel buffer height
        const char*    output_path;       // Destination file path
    };

    // Export callback signature.  Return 0 on success, non-zero on failure.
    typedef int (*SpectraExportCallback)(const SpectraExportContext* ctx, void* user_data);

    // Register a plugin-provided export format.
    int spectra_register_export_format(SpectraExportFormatRegistry registry,
                                       const char*                 name,
                                       const char*                 extension,
                                       SpectraExportCallback       callback,
                                       void*                       user_data);

    // Unregister a previously registered export format.
    int spectra_unregister_export_format(SpectraExportFormatRegistry registry, const char* name);

    // ─── Overlay drawing helpers (added in API v1.2) ─────────────────────────────
    // Plugins call these inside their overlay callback to draw shapes.
    // Using helpers avoids plugins linking ImGui directly.
    // `color_rgba` is a packed overlay colour with red in the LOW byte (0xAABBGGRR as a
    // hex literal) — see "Overlay colours" above and SPECTRA_OVERLAY_COLOR().

    void spectra_overlay_draw_line(const SpectraOverlayContext* ctx,
                                   float                        x1,
                                   float                        y1,
                                   float                        x2,
                                   float                        y2,
                                   uint32_t                     color_rgba,
                                   float                        thickness);

    void spectra_overlay_draw_rect(const SpectraOverlayContext* ctx,
                                   float                        x,
                                   float                        y,
                                   float                        w,
                                   float                        h,
                                   uint32_t                     color_rgba,
                                   float                        thickness);

    void spectra_overlay_draw_rect_filled(const SpectraOverlayContext* ctx,
                                          float                        x,
                                          float                        y,
                                          float                        w,
                                          float                        h,
                                          uint32_t                     color_rgba);

    void spectra_overlay_draw_text(const SpectraOverlayContext* ctx,
                                   float                        x,
                                   float                        y,
                                   const char*                  text,
                                   uint32_t                     color_rgba);

    void spectra_overlay_draw_circle(const SpectraOverlayContext* ctx,
                                     float                        cx,
                                     float                        cy,
                                     float                        radius,
                                     uint32_t                     color_rgba,
                                     float                        thickness,
                                     int                          num_segments);

    void spectra_overlay_draw_circle_filled(const SpectraOverlayContext* ctx,
                                            float                        cx,
                                            float                        cy,
                                            float                        radius,
                                            uint32_t                     color_rgba,
                                            int                          num_segments);

    // ─── Data source adapter (added in API v1.3) ────────────────────────────────

    // A single data point returned by a data source poll callback.
    struct SpectraDataPoint
    {
        const char* series_label;   // Which series this point belongs to
        double      timestamp;      // Timestamp (seconds, source-defined epoch)
        float       value;          // Data value
    };

    // Data source callback signatures.
    typedef const char* (*SpectraDataSourceNameFn)(void* user_data);
    typedef void (*SpectraDataSourceStartFn)(void* user_data);
    typedef void (*SpectraDataSourceStopFn)(void* user_data);
    typedef int (*SpectraDataSourceIsRunningFn)(void* user_data);

    // Poll callback: write up to max_points into out_points, return actual count.
    typedef size_t (*SpectraDataSourcePollFn)(SpectraDataPoint* out_points,
                                              size_t            max_points,
                                              void*             user_data);

    // Optional UI callback — called inside the Data Sources panel.
    typedef void (*SpectraDataSourceBuildUIFn)(void* user_data);

    // Descriptor for registering a data source via C ABI.
    struct SpectraDataSourceDesc
    {
        const char*                  name;            // Human-readable name
        SpectraDataSourceNameFn      name_fn;         // Optional dynamic name (overrides name)
        SpectraDataSourceStartFn     start_fn;        // Required
        SpectraDataSourceStopFn      stop_fn;         // Required
        SpectraDataSourceIsRunningFn is_running_fn;   // Required
        SpectraDataSourcePollFn      poll_fn;         // Required
        SpectraDataSourceBuildUIFn   build_ui_fn;     // Optional (may be NULL)
        void*                        user_data;       // Passed to all callbacks
    };

    // Register a data source adapter that appears in the Data Sources panel.
    int spectra_register_data_source(SpectraDataSourceRegistry    registry,
                                     const SpectraDataSourceDesc* desc);

    // Unregister a data source by name.
    int spectra_unregister_data_source(SpectraDataSourceRegistry registry, const char* name);

    // ─── Custom series type plugin API (added in API v2.0) ──────────────────────

    // Opaque handles for custom series GPU interaction.
    typedef struct
    {
        uint64_t id;
    } SpectraBackendHandle;
    typedef struct
    {
        uint64_t id;
    } SpectraPipelineHandle;
    typedef struct
    {
        uint64_t id;
    } SpectraBufferHandle;

    // Primitive topology of a custom series pipeline (SpectraSeriesTypeDesc::topology).
    // These are Spectra ABI values, not VkPrimitiveTopology: the host maps them.
    // 0 (the zero-initialised default) is a triangle list.  1-5 coincide with
    // the Vulkan enum, so 3 (VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST) is accepted
    // as a triangle list too.  Point lists use SPECTRA_TOPOLOGY_POINT_LIST.
    typedef enum SpectraPrimitiveTopology
    {
        SPECTRA_TOPOLOGY_TRIANGLE_LIST        = 0,
        SPECTRA_TOPOLOGY_LINE_LIST            = 1,
        SPECTRA_TOPOLOGY_LINE_STRIP           = 2,
        SPECTRA_TOPOLOGY_TRIANGLE_LIST_VULKAN = 3,   // alias of TRIANGLE_LIST
        SPECTRA_TOPOLOGY_TRIANGLE_STRIP       = 4,
        SPECTRA_TOPOLOGY_TRIANGLE_FAN         = 5,
        SPECTRA_TOPOLOGY_POINT_LIST           = 6,
    } SpectraPrimitiveTopology;

    // Vertex format values (match VkFormat).
    typedef enum SpectraVertexFormat
    {
        SPECTRA_FORMAT_R32_SFLOAT          = 100,
        SPECTRA_FORMAT_R32G32_SFLOAT       = 103,
        SPECTRA_FORMAT_R32G32B32_SFLOAT    = 106,
        SPECTRA_FORMAT_R32G32B32A32_SFLOAT = 109,
    } SpectraVertexFormat;

    typedef struct SpectraVertexBinding
    {
        uint32_t binding;
        uint32_t stride;
        uint32_t input_rate;   // 0 = per-vertex, 1 = per-instance
    } SpectraVertexBinding;

    typedef struct SpectraVertexAttribute
    {
        uint32_t location;
        uint32_t binding;
        uint32_t format;   // SpectraVertexFormat / VkFormat
        uint32_t offset;
    } SpectraVertexAttribute;

    typedef struct SpectraViewport
    {
        float x, y, width, height;
    } SpectraViewport;

    typedef struct SpectraRect
    {
        float x_min, x_max, y_min, y_max;
    } SpectraRect;

    // Stable C ABI mirror of SeriesPushConstants.
    typedef struct SpectraSeriesPushConst
    {
        float    color[4];
        float    line_width;
        float    point_size;
        float    data_offset_x;
        float    data_offset_y;
        uint32_t line_style;
        uint32_t marker_type;
        float    marker_size;
        float    opacity;
        float    dash_pattern[8];
        float    dash_total;
        int32_t  dash_count;
        float    _pad[2];
    } SpectraSeriesPushConst;

    // Series creation flags.
    typedef enum SpectraSeriesFlags
    {
        SPECTRA_SERIES_FLAG_NONE          = 0,
        SPECTRA_SERIES_FLAG_3D            = (1 << 0),
        SPECTRA_SERIES_FLAG_TRANSPARENT   = (1 << 1),
        SPECTRA_SERIES_FLAG_INDEXED       = (1 << 2),
        SPECTRA_SERIES_FLAG_INSTANCED     = (1 << 3),
        SPECTRA_SERIES_FLAG_BACKFACE_CULL = (1 << 4),
    } SpectraSeriesFlags;

    // Buffer usage for spectra_backend_create_buffer.
    typedef enum SpectraBufferUsage
    {
        SPECTRA_BUFFER_USAGE_VERTEX  = 0,
        SPECTRA_BUFFER_USAGE_INDEX   = 1,
        SPECTRA_BUFFER_USAGE_UNIFORM = 2,
        SPECTRA_BUFFER_USAGE_STORAGE = 3,
        SPECTRA_BUFFER_USAGE_STAGING = 4,
    } SpectraBufferUsage;

    // Custom series type descriptor.
    typedef struct SpectraSeriesTypeDesc
    {
        // Identity
        const char* type_name;
        uint32_t    flags;   // SpectraSeriesFlags bitmask

        // Pipeline shaders (pre-compiled SPIR-V)
        const uint8_t* vert_spirv;
        size_t         vert_spirv_size;
        const uint8_t* frag_spirv;
        size_t         frag_spirv_size;
        uint32_t       topology;   // SpectraPrimitiveTopology (0 = TRIANGLE_LIST)

        // Vertex input layout (NULL / 0 = SSBO-only)
        const SpectraVertexBinding*   vertex_bindings;
        uint32_t                      vertex_binding_count;
        const SpectraVertexAttribute* vertex_attributes;
        uint32_t                      vertex_attribute_count;

        // gpu_state convention: upload_fn, draw_fn and cleanup_fn all receive a
        // pointer to the host-owned per-series `void*` slot (initially NULL).
        // Allocate your state in upload_fn (`*(T**)gpu_state = ...`), read it in
        // draw_fn (`*(T* const*)gpu_state`) and free it in cleanup_fn.

        // Upload callback — called when series data is dirty.
        int (*upload_fn)(SpectraBackendHandle backend,
                         const void*          series_data,
                         void*                gpu_state,
                         size_t               data_count,
                         void*                user_data);

        // Draw callback — called once per visible series per frame.
        int (*draw_fn)(SpectraBackendHandle          backend,
                       SpectraPipelineHandle         pipeline,
                       const void*                   gpu_state,
                       const SpectraViewport*        viewport,
                       const SpectraSeriesPushConst* push_constants,
                       void*                         user_data);

        // Bounds callback — compute bounding box for autoscale.
        int (*bounds_fn)(const void*  series_data,
                         size_t       data_count,
                         SpectraRect* bounds_out,
                         void*        user_data);

        // Optional cleanup callback — called when series is removed.
        void (*cleanup_fn)(SpectraBackendHandle backend, void* gpu_state, void* user_data);

        // Opaque pointer passed to all callbacks.
        void* user_data;
    } SpectraSeriesTypeDesc;

    // Register a custom series type.
    int spectra_register_series_type(void* registry, const SpectraSeriesTypeDesc* desc);

    // Unregister a custom series type by name.
    int spectra_unregister_series_type(void* registry, const char* type_name);

    // ─── Vector (SVG) export of custom series (added in API v2.2) ────────────
    //
    // The GPU draw callback cannot reach a vector export, so a series type that
    // wants to appear in SVG exports registers a CPU export callback that
    // describes its geometry through the host's sink.  Coordinates are in data
    // space (before the series' x/y offset, which the host applies, like the
    // data_offset push constants); the host maps them through the axes limits and
    // scales.  Colours are straight (non-premultiplied) RGBA in [0, 1].
    //
    // Series of types without this callback are left out of vector exports; the
    // host writes an XML comment in their place and logs a warning.
    //
    // The struct only grows at the end: check `struct_size` before using a field
    // added after the first release (the v2.2 fields are always present).
    typedef struct SpectraVectorSink
    {
        uint32_t struct_size;       // sizeof(SpectraVectorSink), host build
        void*    host;              // opaque — pass to the functions below
        float    series_color[4];   // the series colour as drawn (theme-adapted)
        float    opacity;           // the series opacity (SpectraSeriesPushConst::opacity)

        // Filled polygon of `point_count` (x, y) pairs (implicitly closed).
        void (*fill_polygon)(void* host, const float* xy, uint32_t point_count, const float* rgba);
        // Open polyline of `point_count` (x, y) pairs, `width_px` wide.
        void (*stroke_polyline)(void*        host,
                                const float* xy,
                                uint32_t     point_count,
                                const float* rgba,
                                float        width_px);
        // Axis-aligned filled rectangle spanning data corners (x0, y0)-(x1, y1).
        void (*fill_rect)(void* host, float x0, float y0, float x1, float y1, const float* rgba);
    } SpectraVectorSink;

    // Export callback: describe one series (`series_data` / `data_count` as passed to
    // upload_fn) through `sink`.  Return 0 on success; non-zero drops the series.
    typedef int (*SpectraSeriesVectorExportFn)(const void*              series_data,
                                               size_t                   data_count,
                                               const SpectraVectorSink* sink,
                                               void*                    user_data);

    // Attach a vector export callback to an already registered series type.
    // Returns 0 on success, -1 if the type is not registered or an argument is NULL.
    int spectra_register_series_vector_export(void*                       registry,
                                              const char*                 type_name,
                                              SpectraSeriesVectorExportFn export_fn,
                                              void*                       user_data);

    // ─── Backend C ABI helpers (for use in upload_fn / draw_fn callbacks) ────

    SpectraBufferHandle spectra_backend_create_buffer(SpectraBackendHandle backend,
                                                      uint32_t             usage,
                                                      size_t               size_bytes);

    void spectra_backend_destroy_buffer(SpectraBackendHandle backend, SpectraBufferHandle buffer);

    // Draws recorded before this call keep the old contents.  Bind the buffer (again)
    // after uploading to draw with the new ones.
    void spectra_backend_upload_buffer(SpectraBackendHandle backend,
                                       SpectraBufferHandle  buffer,
                                       const void*          data,
                                       size_t               size_bytes,
                                       size_t               offset);

    void spectra_backend_bind_pipeline(SpectraBackendHandle  backend,
                                       SpectraPipelineHandle pipeline);

    void spectra_backend_bind_buffer(SpectraBackendHandle backend,
                                     SpectraBufferHandle  buffer,
                                     uint32_t             binding);

    void spectra_backend_bind_index_buffer(SpectraBackendHandle backend,
                                           SpectraBufferHandle  buffer);

    void spectra_backend_push_constants(SpectraBackendHandle          backend,
                                        const SpectraSeriesPushConst* pc);

    void spectra_backend_draw(SpectraBackendHandle backend,
                              uint32_t             vertex_count,
                              uint32_t             first_vertex);

    void spectra_backend_draw_instanced(SpectraBackendHandle backend,
                                        uint32_t             vertex_count,
                                        uint32_t             instance_count,
                                        uint32_t             first_vertex,
                                        uint32_t             first_instance);

    void spectra_backend_draw_indexed(SpectraBackendHandle backend,
                                      uint32_t             index_count,
                                      uint32_t             first_index,
                                      int32_t              vertex_offset);

}   // extern "C"

// ─── C++ Plugin Manager ──────────────────────────────────────────────────────

// Represents a loaded plugin.
struct PluginEntry
{
    std::string       name;
    std::string       version;
    std::string       author;
    std::string       description;
    std::string       path;   // Path to the shared library
    bool              loaded  = false;
    bool              enabled = true;
    PluginDiagnostics diagnostics;             ///< Lifecycle diagnostics.
    uint32_t          api_version_minor = 0;   // API minor version the plugin was built against
    void*             handle            = nullptr;   // dlopen/LoadLibrary handle
    // Ownership token of the plugin's module.  Every registration made through
    // the C ABI records the module holding its callback; the manager uses this
    // token to remove (unload) or gate (enable/disable) all of them.
    const void*              owner       = nullptr;
    SpectraPluginShutdownFn  shutdown_fn = nullptr;
    std::vector<std::string> registered_commands;       // Commands registered by this plugin
    std::vector<std::string> registered_series_types;   // Custom series types from init
    // The exact registry entries behind registered_series_types: unloading only
    // removes these, never a same-named type registered later by another plugin.
    std::vector<std::weak_ptr<SeriesTypeEntry>> registered_series_type_entries;
    PluginManifest manifest;   // Parsed plugin.json manifest (may be empty if no manifest)
};

// Manages plugin lifecycle: discovery, loading, unloading.
// Thread-safe.
class PluginManager
{
   public:
    PluginManager();
    ~PluginManager();

    PluginManager(const PluginManager&)            = delete;
    PluginManager& operator=(const PluginManager&) = delete;

    // Set the host services that plugins can access.
    void set_command_registry(CommandRegistry* reg);
    void set_shortcut_manager(ShortcutManager* mgr);
    void set_undo_manager(UndoManager* undo);
    void set_transform_registry(class TransformRegistry* reg) { transform_reg_ = reg; }
    void set_overlay_registry(OverlayRegistry* reg) { overlay_reg_ = reg; }
    void set_export_format_registry(ExportFormatRegistry* reg) { export_format_reg_ = reg; }
    void set_data_source_registry(DataSourceRegistry* reg) { data_source_reg_ = reg; }
    // Panels and menu items of v2.3 plugins (the host window's).
    void set_plugin_ui_registry(PluginUiRegistry* reg) { ui_reg_ = reg; }
    void set_series_type_registry(SeriesTypeRegistry* reg) { series_type_reg_ = reg; }
    void set_backend(Backend* backend) { backend_ = backend; }

    // The window whose services plugins use is about to close: moves the plugins to another
    // one's.  They stay loaded and keep their state; their commands (enabled or not) and
    // shortcuts are registered there, and the handles they were given at init go there from
    // now on.  Their undo steps end with the old window.  Move their panels and menu items
    // afterwards, with PluginUiRegistry::set_host().  All three non-null, UI thread.
    void move_to_window(CommandRegistry* reg, ShortcutManager* shortcuts, UndoManager* undo);

    // Forget every host service set above.  Call after unload_all() when a
    // host registry, command registry, undo stack or backend is about to be
    // destroyed while the manager lives on: later unloads (including the one
    // in ~PluginManager) then skip the dead host objects instead of walking
    // freed memory.
    void detach_host();

    // Load a plugin from a shared library path.
    // Returns true on success; otherwise @p error says why not.
    bool load_plugin(const std::string& path, std::string* error = nullptr);

    // Unload a plugin by name.  Before shutdown and before the library is
    // closed, removes everything registered with the plugin's callbacks
    // (commands, custom series types, transforms, overlays, export formats,
    // data sources and undo/redo actions), whether registered during init or
    // later, so no registry keeps a callback into unmapped code.  Running data
    // sources are stopped.  Custom series of a removed type stay in their
    // figures with their plugin GPU state released, drawing nothing until a
    // type with that name is registered again (e.g. by reloading the plugin).
    bool unload_plugin(const std::string& name);

    // Unload all plugins.  Hosts must call this while every service set above
    // is still alive (the destructor calls it too, as a last resort).
    void unload_all();

    // Get list of loaded plugins.
    std::vector<PluginEntry> plugins() const;

    // Get a plugin by name.
    [[nodiscard]] const PluginEntry* find_plugin(const std::string& name) const;

    // Get diagnostics for a plugin by name. Returns nullptr if not found.
    [[nodiscard]] const PluginDiagnostics* diagnostics(const std::string& name) const;

    // Number of loaded plugins.
    size_t plugin_count() const;

    // Enable/disable a plugin.  A disabled plugin stays loaded but none of its
    // extensions is active: its commands are disabled, its overlays are not
    // drawn, its transforms and export formats are neither listed nor callable,
    // its data sources are stopped, hidden and not polled, and series of its
    // custom types are neither uploaded nor drawn (they stay in their figures).
    // Enabling restores all of them (data sources must be restarted).  Undo
    // actions the plugin pushed stay on the undo stack.
    void set_plugin_enabled(const std::string& name, bool enabled);

    // Discover plugins in a directory (scans for .so/.dll/.dylib files).
    std::vector<std::string> discover(const std::string& directory) const;

    // Default plugin directory (<config dir>/plugins/, see core/config_paths.hpp).
    static std::string default_plugin_dir();

    // What a loaded plugin added and where to find it, for the Plugins panel:
    // "Adds 1 transform (Transforms menu, Plugins), 2 commands (command
    // palette)".  "Adds nothing yet" when its registrations are none.
    std::string contributions(const PluginEntry& plugin) const;

    // Serialize plugin state (enabled/disabled) to JSON.
    std::string serialize_state() const;

    // Deserialize plugin state from JSON.
    bool deserialize_state(const std::string& json);

   private:
    CommandRegistry*      registry_          = nullptr;
    ShortcutManager*      shortcut_mgr_      = nullptr;
    UndoManager*          undo_mgr_          = nullptr;
    TransformRegistry*    transform_reg_     = nullptr;
    OverlayRegistry*      overlay_reg_       = nullptr;
    ExportFormatRegistry* export_format_reg_ = nullptr;
    DataSourceRegistry*   data_source_reg_   = nullptr;
    PluginUiRegistry*     ui_reg_            = nullptr;
    SeriesTypeRegistry*   series_type_reg_   = nullptr;
    Backend*              backend_           = nullptr;
    // What plugins hold: stand-ins that forward to the first three services above.
    struct HostHandles;
    std::unique_ptr<HostHandles> handles_;

    mutable std::mutex       mutex_;
    std::vector<PluginEntry> plugins_;

    // Remove the given commands and every registration owned by `owner` from
    // all registries.  Caller holds mutex_.
    void release_registrations(const std::vector<std::string>& command_ids, const void* owner);

    // Remove the plugin's registrations, call its shutdown and close its
    // library.  Caller holds mutex_.
    void close_plugin(PluginEntry& p);

    // Build a plugin context gated to the given minor version.
    // Fields added after that version are set to nullptr.
    SpectraPluginContext make_context(uint32_t minor_version) const;
};

}   // namespace spectra
