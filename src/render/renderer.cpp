#include "renderer.hpp"

#include "render/line_geometry.hpp"

#include <cmath>

#include <algorithm>
#include <cstring>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>
#include <vector>

#include "core/axes3d_box.hpp"
#include "core/axis_scale.hpp"
#include "draw/series/modules.hpp"
#include "io/text_metrics.hpp"
#include "ui/imgui/axes3d_renderer.hpp"
#include "ui/theme/theme.hpp"
#include "ui/viewmodel/axes_view_model.hpp"
#include "ui/viewmodel/figure_view_model.hpp"
#include "ui/viewmodel/series_view_model.hpp"
#include "ui/workspace/plugin_guard.hpp"
#include "render/shape3d_sort.hpp"

namespace spectra
{

namespace
{

// Centroid (data space) of the vertices referenced by one ShapeSeries3D index
// block (a shape or a draw range).  Each shape owns a contiguous vertex block,
// so the referenced vertex span [min, max] covers exactly the block's shapes.
vec3 shape3d_block_centroid(const ShapeSeries3D& series, uint32_t first_index, uint32_t index_count)
{
    const auto indices  = series.indices();
    const auto vertices = series.vertices();
    const auto end =
        std::min<size_t>(indices.size(), static_cast<size_t>(first_index) + index_count);
    if (first_index >= end)
        return series.compute_centroid();

    uint32_t vmin = indices[first_index];
    uint32_t vmax = vmin;
    for (size_t i = first_index; i < end; ++i)
    {
        vmin = std::min(vmin, indices[i]);
        vmax = std::max(vmax, indices[i]);
    }
    const size_t vcount = vertices.size() / 6;
    if (vmax >= vcount)
        return series.compute_centroid();

    float sx = 0.0f;
    float sy = 0.0f;
    float sz = 0.0f;
    for (size_t v = vmin; v <= vmax; ++v)
    {
        sx += vertices[v * 6 + 0];
        sy += vertices[v * 6 + 1];
        sz += vertices[v * 6 + 2];
    }
    const auto n = static_cast<float>(vmax - vmin + 1);
    return {sx / n, sy / n, sz / n};
}

}   // namespace

Renderer::Renderer(Backend& backend, ui::ThemeManager& theme_mgr)
    : backend_(backend), theme_mgr_(theme_mgr)
{
}

std::vector<double> Renderer::triangle_sort_key(const SeriesGpuData& gpu,
                                                const mat4&          model,
                                                const Camera&        cam,
                                                size_t               index_count,
                                                float                series_alpha,
                                                float                style_opacity)
{
    const bool ortho   = cam.projection_mode == Camera::ProjectionMode::Orthographic;
    const vec3 forward = vec3_normalize(cam.target - cam.position);

    std::vector<double> key;
    key.reserve(30);
    for (float v : model.m)
        key.push_back(v);
    for (double v :
         {cam.position.x, cam.position.y, cam.position.z, forward.x, forward.y, forward.z})
        key.push_back(v);
    key.push_back(ortho ? 1.0 : 0.0);
    key.push_back(series_alpha);
    key.push_back(style_opacity);
    key.push_back(static_cast<double>(gpu.geometry_serial));
    key.push_back(static_cast<double>(index_count));
    return key;
}

void Renderer::upload_sorted_indices(SeriesGpuData& gpu)
{
    const uint32_t slot = backend_.current_flight_frame() % FRAME_BUFFER_SLOTS;
    if (gpu.sorted_slot_version[slot] != gpu.sorted_version || !gpu.sorted_index_buffer[slot])
    {
        const size_t bytes = gpu.sorted_indices.size() * sizeof(uint32_t);
        if (!gpu.sorted_index_buffer[slot] || gpu.sorted_index_capacity[slot] < bytes)
        {
            // destroy_buffer defers the release until the slot's frame retires.
            if (gpu.sorted_index_buffer[slot])
                backend_.destroy_buffer(gpu.sorted_index_buffer[slot]);
            gpu.sorted_index_buffer[slot]   = backend_.create_buffer(BufferUsage::Index, bytes);
            gpu.sorted_index_capacity[slot] = gpu.sorted_index_buffer[slot] ? bytes : 0;
        }
        if (!gpu.sorted_index_buffer[slot])
            return;
        backend_.upload_buffer(gpu.sorted_index_buffer[slot], gpu.sorted_indices.data(), bytes);
        gpu.sorted_slot_version[slot] = gpu.sorted_version;
    }
    gpu.sorted_ready_slot   = static_cast<int>(slot);
    gpu.sorted_ready_serial = render_pass_serial_;
}

void Renderer::prepare_shape3d_sorted_indices(SeriesGpuData&       gpu,
                                              const ShapeSeries3D& series,
                                              const mat4&          model,
                                              const Camera&        cam,
                                              float                series_alpha,
                                              float                style_opacity)
{
    const auto indices = series.indices();
    if (indices.empty() || indices.size() != gpu.index_count)
        return;   // not uploaded yet (or stale): draw unsorted this frame

    auto key = triangle_sort_key(gpu, model, cam, indices.size(), series_alpha, style_opacity);
    if (key != gpu.sort_key)
    {
        const bool ortho   = cam.projection_mode == Camera::ProjectionMode::Orthographic;
        const vec3 forward = vec3_normalize(cam.target - cam.position);
        gpu.sorted_indices.assign(indices.begin(), indices.end());
        const auto vertices = series.vertices();
        const auto shapes   = series.shape_ranges();
        // Sort each translucent shape on its own: the 3D pass orders (and may
        // draw) translucent shapes individually, so a shape's index block must
        // stay intact, exactly as if it were its own series.
        for (const auto& r : series.draw_ranges())
        {
            if (!shape3d_range_transparent(r, series_alpha, style_opacity))
                continue;
            const size_t shape_end =
                std::min<size_t>(shapes.size(), static_cast<size_t>(r.first_shape) + r.shape_count);
            for (size_t si = r.first_shape; si < shape_end; ++si)
                sort_triangles_back_to_front(gpu.sorted_indices,
                                             shapes[si].first_index,
                                             shapes[si].index_count,
                                             vertices,
                                             model,
                                             cam.position,
                                             forward,
                                             ortho);
        }
        gpu.sort_key = std::move(key);
        ++gpu.sorted_version;
    }
    upload_sorted_indices(gpu);
}

void Renderer::prepare_mesh_sorted_indices(SeriesGpuData&            gpu,
                                           std::span<const uint32_t> indices,
                                           std::span<const float>    vertices,
                                           const mat4&               model,
                                           const Camera&             cam,
                                           float                     series_alpha,
                                           float                     style_opacity)
{
    if (indices.empty() || indices.size() != gpu.index_count)
        return;   // not uploaded yet (or stale): draw unsorted this frame
    if (indices.size() / 3 > kMaxSortedMeshTriangles)
        return;   // too large to re-sort per camera move: draw in generation order

    auto key = triangle_sort_key(gpu, model, cam, indices.size(), series_alpha, style_opacity);
    if (key != gpu.sort_key)
    {
        const bool ortho   = cam.projection_mode == Camera::ProjectionMode::Orthographic;
        const vec3 forward = vec3_normalize(cam.target - cam.position);
        gpu.sorted_indices.assign(indices.begin(), indices.end());
        sort_triangles_back_to_front(gpu.sorted_indices,
                                     0,
                                     gpu.sorted_indices.size(),
                                     vertices,
                                     model,
                                     cam.position,
                                     forward,
                                     ortho);
        gpu.sort_key = std::move(key);
        ++gpu.sorted_version;
    }
    upload_sorted_indices(gpu);
}

void Renderer::store_line_points(SeriesGpuData& gpu,
                                 const Series&  series,
                                 const float*   xy,
                                 size_t         n)
{
    const LineStyle ls = series.plot_style().line_style;
    if (ls == LineStyle::Solid || ls == LineStyle::None)
    {
        std::vector<float>().swap(gpu.line_points);
        return;
    }
    gpu.line_points.assign(xy, xy + n * 2);
    ++gpu.line_points_serial;
}

BufferHandle Renderer::prepare_dash_phase_buffer(SeriesGpuData& gpu, float dash_total)
{
    // Stepped lines hold their line vertices first, then marker points.
    const size_t n = gpu.line_transformed ? gpu.line_vertex_count : gpu.uploaded_count;
    if (n < 2 || gpu.line_points.size() != n * 2 || !(dash_total > 0.0f))
        return {};

    const SeriesGpuData::DashPhaseKey key{gpu.line_points_serial,
                                          line_px_per_unit_x_,
                                          line_px_per_unit_y_,
                                          static_cast<double>(dash_total)};
    const uint32_t                    slot = backend_.current_flight_frame() % FRAME_BUFFER_SLOTS;
    auto&                             buf  = gpu.dash_phase_buffer[slot];
    if (buf && gpu.dash_phase_key[slot] == key)
        return buf;

    build_line_dash_phase(gpu.line_points, key.px_x, key.px_y, key.period, dash_phase_scratch_);
    const size_t bytes = dash_phase_scratch_.size() * sizeof(float);
    if (!buf || gpu.dash_phase_capacity[slot] < bytes)
    {
        if (buf)
            backend_.destroy_buffer(buf);
        buf                           = backend_.create_buffer(BufferUsage::Storage, bytes * 2);
        gpu.dash_phase_capacity[slot] = buf ? bytes * 2 : 0;
    }
    if (!buf)
        return {};
    backend_.upload_buffer(buf, dash_phase_scratch_.data(), bytes);
    gpu.dash_phase_key[slot] = key;
    return buf;
}

void Renderer::destroy_series_buffers(SeriesGpuData& gpu)
{
    if (gpu.ssbo)
        backend_.destroy_buffer(gpu.ssbo);
    if (gpu.index_buffer)
        backend_.destroy_buffer(gpu.index_buffer);
    if (gpu.fill_buffer)
        backend_.destroy_buffer(gpu.fill_buffer);
    if (gpu.outlier_buffer)
        backend_.destroy_buffer(gpu.outlier_buffer);
    if (gpu.aux_index_buffer)
        backend_.destroy_buffer(gpu.aux_index_buffer);
    if (gpu.aux_vertex_buffer)
        backend_.destroy_buffer(gpu.aux_vertex_buffer);
    for (auto& b : gpu.sorted_index_buffer)
        if (b)
            backend_.destroy_buffer(b);
    for (auto& b : gpu.dash_phase_buffer)
        if (b)
            backend_.destroy_buffer(b);
    if (gpu.image_texture)
        backend_.destroy_texture(gpu.image_texture);
    if (gpu.lut_texture)
        backend_.destroy_texture(gpu.lut_texture);
    if (gpu.density_texture)
        backend_.destroy_texture(gpu.density_texture);

    // Clean up plugin GPU state for custom series types.
    if (gpu.type == SeriesType::Custom && gpu.plugin_gpu_state && series_type_registry_)
    {
        // Owning lookup keeps the callbacks alive for the duration of the call.
        auto entry = series_type_registry_->find_shared(gpu.custom_type_name);
        if (entry && entry->cleanup_fn)
        {
            auto result =
                plugin_guard_invoke(entry->type_name.c_str(),
                                    [&]() { entry->cleanup_fn(backend_, gpu.plugin_gpu_state); });
            if (result != PluginCallResult::Success)
            {
                entry->faulted = true;
            }
        }
        gpu.plugin_gpu_state = nullptr;
    }
}

void Renderer::set_series_type_registry(SeriesTypeRegistry* reg)
{
    if (reg == series_type_registry_)
        return;
    if (series_type_registry_)
    {
        series_type_registry_->remove_unregister_listener(series_type_listener_id_);
        series_type_listener_id_ = 0;
        // Plugins whose types live in the old registry may be unloaded once we
        // detach: release their per-series state while their code is loaded.
        release_all_custom_state();
    }
    series_type_registry_ = reg;
    if (series_type_registry_)
    {
        series_type_listener_id_ = series_type_registry_->add_unregister_listener(
            [this](SeriesTypeEntry& entry) { release_custom_type_state(entry); });
    }
}

void Renderer::release_custom_type_state(std::string_view type_name)
{
    if (!series_type_registry_)
        return;
    auto entry = series_type_registry_->find_shared(std::string(type_name));
    if (entry)
        release_custom_type_state(*entry);
}

void Renderer::release_custom_type_state(SeriesTypeEntry& entry)
{
    auto release = [&](SeriesGpuData& gpu)
    {
        if (gpu.plugin_gpu_state && entry.cleanup_fn)
        {
            auto result =
                plugin_guard_invoke(entry.type_name.c_str(),
                                    [&]() { entry.cleanup_fn(backend_, gpu.plugin_gpu_state); });
            if (result != PluginCallResult::Success)
                entry.faulted = true;
        }
        gpu.plugin_gpu_state = nullptr;
    };
    auto matches = [&](const SeriesGpuData& gpu)
    { return gpu.type == SeriesType::Custom && gpu.custom_type_name == entry.type_name; };

    for (auto& [series, gpu] : series_gpu_data_)
    {
        if (!matches(gpu))
            continue;
        release(gpu);
        // Host-owned buffers (if any) go through the deferred deletion ring.
        if (gpu.ssbo || gpu.index_buffer || gpu.fill_buffer || gpu.outlier_buffer)
        {
            SeriesGpuData retired;
            retired.ssbo           = gpu.ssbo;
            retired.index_buffer   = gpu.index_buffer;
            retired.fill_buffer    = gpu.fill_buffer;
            retired.outlier_buffer = gpu.outlier_buffer;
            deletion_ring_[deletion_ring_write_].push_back(std::move(retired));
            gpu.ssbo                 = BufferHandle{};
            gpu.index_buffer         = BufferHandle{};
            gpu.fill_buffer          = BufferHandle{};
            gpu.outlier_buffer       = BufferHandle{};
            gpu.ssbo_capacity        = 0;
            gpu.uploaded_count       = 0;
            gpu.index_count          = 0;
            gpu.fill_vertex_count    = 0;
            gpu.fill_vertex_capacity = 0;
            gpu.outlier_count        = 0;
            gpu.outlier_capacity     = 0;
        }
        gpu.plugin_state_released = true;
    }

    // Series removed earlier whose state is still waiting in the deletion
    // ring: their cleanup must run now too.  Otherwise the flush would run
    // after the plugin is unloaded (leak), or would hand this plugin's state
    // to a different plugin that registered the same type name.
    for (auto& slot : deletion_ring_)
    {
        for (auto& gpu : slot)
        {
            if (matches(gpu))
                release(gpu);
        }
    }
}

void Renderer::release_all_custom_state()
{
    if (!series_type_registry_)
        return;
    for (const auto& name : series_type_registry_->type_names())
        release_custom_type_state(name);
}

void Renderer::destroy_axes_buffers(AxesGpuData& gpu)
{
    for (uint32_t s = 0; s < FRAME_BUFFER_SLOTS; ++s)
    {
        if (gpu.grid_buffer[s])
            backend_.destroy_buffer(gpu.grid_buffer[s]);
        if (gpu.minor_grid_buffer[s])
            backend_.destroy_buffer(gpu.minor_grid_buffer[s]);
        if (gpu.bbox_buffer[s])
            backend_.destroy_buffer(gpu.bbox_buffer[s]);
        if (gpu.tick_buffer[s])
            backend_.destroy_buffer(gpu.tick_buffer[s]);
        if (gpu.arrow_tri_buffer[s])
            backend_.destroy_buffer(gpu.arrow_tri_buffer[s]);
        if (gpu.annotation_buffer[s])
            backend_.destroy_buffer(gpu.annotation_buffer[s]);
    }
    if (gpu.border_buffer)
        backend_.destroy_buffer(gpu.border_buffer);
    if (gpu.arrow_line_buffer)
        backend_.destroy_buffer(gpu.arrow_line_buffer);
}

void Renderer::notify_series_removed(const Series* series)
{
    auto it = series_gpu_data_.find(series);
    if (it != series_gpu_data_.end())
    {
        // Move GPU resources into the current ring slot.  They will be
        // destroyed DELETION_RING_SIZE frames later, after the GPU has
        // finished all command buffers that might reference them.
        deletion_ring_[deletion_ring_write_].push_back(std::move(it->second));
        series_gpu_data_.erase(it);
    }
}

void Renderer::notify_axes_removed(const AxesBase* axes)
{
    auto it = axes_gpu_data_.find(axes);
    if (it != axes_gpu_data_.end())
    {
        // Axes GPU buffers (grid, bbox, ticks, arrows) are not referenced by
        // in-flight command buffers once the frame has been submitted — they
        // are re-uploaded every frame and never held across frames by the GPU.
        // It is safe to destroy them immediately (no deferred deletion needed).
        destroy_axes_buffers(it->second);
        axes_gpu_data_.erase(it);
    }
    legend_best_corner_.erase(axes);
}

void Renderer::notify_axes_destroyed(const AxesBase* axes)
{
    if (!axes)
        return;
    // ~AxesBase is running: its series are still listed and go with it.
    for (const auto& s : axes->series())
        if (s)
            notify_series_removed(s.get());
    notify_axes_removed(axes);
}

void Renderer::watch_axes(AxesBase& axes)
{
    const auto& cb   = axes.destroyed_callback();
    const auto* hook = cb.target<AxesDestroyedHook>();
    // Keep a hook of a live renderer (or another owner's callback).
    if (cb && !(hook && hook->renderer.expired()))
        return;
    axes.set_destroyed_callback(AxesDestroyedHook{self_token_});
}

void Renderer::notify_figure_removed(const Figure* figure)
{
    // Drop "Best" legend hysteresis for the figure's 2D axes too, so a later
    // axes allocated at a recycled address does not inherit a stale corner.
    if (figure)
    {
        for (const auto& axes_ptr : figure->axes())
            legend_best_corner_.erase(axes_ptr.get());
    }
    auto it = figure_gpu_data_.find(figure);
    if (it != figure_gpu_data_.end())
    {
        destroy_figure_buffers(it->second);
        figure_gpu_data_.erase(it);
    }
}

void Renderer::destroy_figure_buffers(FigureGpuData& gpu)
{
    for (uint32_t i = 0; i < FRAME_BUFFER_SLOTS; ++i)
    {
        for (BufferHandle* b : {&gpu.overlay_line_buffer[i],
                                &gpu.annotation_vertex_buffer[i],
                                &gpu.annotation_point_buffer[i],
                                &gpu.background_buffer[i]})
        {
            if (*b)
                backend_.destroy_buffer(*b);
            *b = BufferHandle{};
        }
    }
}

void Renderer::flush_pending_deletions()
{
    // Release the oldest slot.  Frames of other windows may still use these
    // resources; the backend frees them once every such frame has completed.
    uint32_t destroy_slot = (deletion_ring_write_ + 1) % DELETION_RING_SIZE;
    auto&    slot         = deletion_ring_[destroy_slot];
    for (auto& gpu : slot)
    {
        destroy_series_buffers(gpu);
    }
    slot.clear();

    auto& pipeline_slot = pipeline_deletion_ring_[destroy_slot];
    for (auto& pipeline : pipeline_slot)
        backend_.destroy_pipeline(pipeline);
    pipeline_slot.clear();

    // Advance write pointer to the slot we just freed.
    deletion_ring_write_ = destroy_slot;

    // Custom-series pipelines retired since the last flush may still be
    // referenced by in-flight command buffers: queue them in the new write
    // slot so they are destroyed DELETION_RING_SIZE - 1 frames from now.
    if (series_type_registry_)
    {
        for (auto& pipeline : series_type_registry_->take_retired_pipelines())
            pipeline_deletion_ring_[deletion_ring_write_].push_back(pipeline);
    }
}

void Renderer::render_text(float screen_width, float screen_height)
{
    if (!text_renderer_.is_initialized())
        return;

    // Set full-screen viewport and scissor for text rendering
    backend_.set_viewport(0, 0, screen_width, screen_height);
    backend_.set_scissor(0,
                         0,
                         static_cast<uint32_t>(screen_width),
                         static_cast<uint32_t>(screen_height));

    // Flush depth-tested 3D text first (uses depth buffer from 3D geometry)
    text_renderer_.flush_depth(backend_, screen_width, screen_height);

    // Then flush 2D text (no depth test, always on top)
    text_renderer_.flush(backend_, screen_width, screen_height);
}

Renderer::~Renderer() noexcept
{
    // Axes destroyed from now on must not call back into this renderer.
    self_token_.reset();
    try
    {
        // Wait for GPU to finish using all resources before destroying them
        backend_.wait_idle();

        // Stop receiving unregister notifications (the registry may outlive us).
        if (series_type_registry_ && series_type_listener_id_ != 0)
        {
            series_type_registry_->remove_unregister_listener(series_type_listener_id_);
            series_type_listener_id_ = 0;
        }

        // Shutdown text renderer
        text_renderer_.shutdown(backend_);

        // Flush ALL deferred deletion ring slots
        for (auto& slot : deletion_ring_)
        {
            for (auto& gpu : slot)
                destroy_series_buffers(gpu);
            slot.clear();
        }
        for (auto& slot : pipeline_deletion_ring_)
        {
            for (auto& pipeline : slot)
                backend_.destroy_pipeline(pipeline);
            slot.clear();
        }

        // Clean up per-series GPU data
        for (auto& [ptr, data] : series_gpu_data_)
            destroy_series_buffers(data);
        series_gpu_data_.clear();

        // Clean up per-axes GPU data (grid + border + bbox + tick buffers)
        for (auto& [ptr, data] : axes_gpu_data_)
            destroy_axes_buffers(data);
        axes_gpu_data_.clear();

        // Clean up per-figure overlay buffers
        for (auto& [ptr, data] : figure_gpu_data_)
            destroy_figure_buffers(data);
        figure_gpu_data_.clear();

        // Destroy custom series type pipelines
        if (series_type_registry_)
        {
            series_type_registry_->destroy_pipelines(backend_);
        }

        if (frame_ubo_buffer_)
        {
            backend_.destroy_buffer(frame_ubo_buffer_);
        }

    }   // try
    catch (const std::exception& e)
    {
        // Swallow exceptions during renderer cleanup.
        // On CI with lavapipe (software Vulkan), non-deterministic
        // std::system_error can occur during Vulkan resource teardown.
        (void)e;
    }
    catch (...)
    {
    }
}

bool Renderer::init()
{
    // Create pipelines for each series type
    line_pipeline_             = backend_.create_pipeline(PipelineType::Line);
    scatter_pipeline_          = backend_.create_pipeline(PipelineType::Scatter);
    scatter_colormap_pipeline_ = backend_.create_pipeline(PipelineType::ScatterColormap);
    grid_pipeline_             = backend_.create_pipeline(PipelineType::Grid);
    overlay_pipeline_          = backend_.create_pipeline(PipelineType::Overlay);
    stat_fill_pipeline_        = backend_.create_pipeline(PipelineType::StatFill);
    image2d_pipeline_          = backend_.create_pipeline(PipelineType::Image2D);

    // Create 3D pipelines
    line3d_pipeline_         = backend_.create_pipeline(PipelineType::Line3D);
    scatter3d_pipeline_      = backend_.create_pipeline(PipelineType::Scatter3D);
    mesh3d_pipeline_         = backend_.create_pipeline(PipelineType::Mesh3D);
    surface3d_pipeline_      = backend_.create_pipeline(PipelineType::Surface3D);
    grid3d_pipeline_         = backend_.create_pipeline(PipelineType::Grid3D);
    grid_overlay3d_pipeline_ = backend_.create_pipeline(PipelineType::GridOverlay3D);
    arrow3d_pipeline_        = backend_.create_pipeline(PipelineType::Arrow3D);

    // Create wireframe 3D pipelines (line topology)
    surface_wireframe3d_pipeline_ = backend_.create_pipeline(PipelineType::SurfaceWireframe3D);
    surface_wireframe3d_transparent_pipeline_ =
        backend_.create_pipeline(PipelineType::SurfaceWireframe3D_Transparent);

    // Create transparent 3D pipelines (depth test ON, depth write OFF)
    line3d_transparent_pipeline_    = backend_.create_pipeline(PipelineType::Line3D_Transparent);
    scatter3d_transparent_pipeline_ = backend_.create_pipeline(PipelineType::Scatter3D_Transparent);
    mesh3d_transparent_pipeline_    = backend_.create_pipeline(PipelineType::Mesh3D_Transparent);
    surface3d_transparent_pipeline_ = backend_.create_pipeline(PipelineType::Surface3D_Transparent);

    // Create pipelines for custom plugin series types
    if (series_type_registry_)
    {
        series_type_registry_->create_pipelines(backend_);
    }

    // Create frame UBO buffer
    frame_ubo_buffer_ = backend_.create_buffer(BufferUsage::Uniform, sizeof(FrameUBO));

    // Initialize text renderer — prefer embedded font data (zero file dependencies),
    // fall back to disk paths for development builds.
    // The embedded copy lives in spectra-core (shared with the SVG exporter's text metrics).
    if (const auto font = embedded_inter_font(); !font.empty())
    {
        if (text_renderer_.init(backend_, font.data(), font.size()))
        {
            SPECTRA_LOG_INFO("renderer", "TextRenderer initialized from embedded font data");
        }
        else
        {
            SPECTRA_LOG_WARN("renderer",
                             "TextRenderer init from embedded data failed — trying disk");
        }
    }
    if (!text_renderer_.is_initialized())
    {
        const char* font_paths[] = {
            "third_party/Inter-Regular.ttf",
            "../third_party/Inter-Regular.ttf",
            "../../third_party/Inter-Regular.ttf",
            "../../../third_party/Inter-Regular.ttf",
        };
        for (const char* path : font_paths)
        {
            if (text_renderer_.init_from_file(backend_, path))
            {
                SPECTRA_LOG_INFO("renderer", std::string("TextRenderer initialized from ") + path);
                break;
            }
        }
    }
    if (!text_renderer_.is_initialized())
    {
        SPECTRA_LOG_WARN("renderer", "TextRenderer init failed — plot text will not be rendered");
    }

    return true;
}

void Renderer::begin_render_pass()
{
    // NOTE: flush_pending_deletions() is called from App::run() right after
    // begin_frame() succeeds, NOT here.  This ensures the fence wait has
    // completed before any GPU resources are freed.

    text_renderer_.begin_frame_recording(backend_.current_flight_frame());
    truncated_text_regions_.clear();
    plot_label_regions_.clear();
    ++render_pass_serial_;

    // The clear is the theme canvas every plot without a background override
    // shows, so it follows the colour vision deficiency preview too.
    const ui::Color canvas =
        ui::simulate_cvd(theme_mgr_.colors().bg_canvas, theme_mgr_.cvd_preview());
    Color bg_color(canvas.r, canvas.g, canvas.b, canvas.a);
    if (transparent_background_)
        bg_color = Color(0.0f, 0.0f, 0.0f, 0.0f);
    backend_.begin_render_pass(bg_color);
    backend_.set_line_width(1.0f);   // Set default for VK_DYNAMIC_STATE_LINE_WIDTH
}

void Renderer::begin_render_pass(const Color& clear_color)
{
    text_renderer_.begin_frame_recording(backend_.current_flight_frame());
    truncated_text_regions_.clear();
    plot_label_regions_.clear();
    ++render_pass_serial_;
    backend_.begin_render_pass(clear_color);
    backend_.set_line_width(1.0f);
}

void Renderer::render_figure_content(Figure& figure)
{
    render_figure_content(figure, nullptr);
}

void Renderer::render_figure_content(Figure& figure, FigureViewModel* fig_vm)
{
    figure_vm_ = fig_vm;
    unsupported_series_.clear();

    // Everything below is drawn on the figure's plot surface: its background
    // override when set, otherwise the theme canvas (see plot_colors()).
    // A colour vision deficiency preview (view only, suspended for exports)
    // simulates the surface, ink and series colours (see series_view_color()).
    cvd_preview_                         = theme_mgr_.cvd_preview();
    const ui::ThemeColors actual_surface = theme_mgr_.plot_surface_colors(figure.style());
    const ui::ThemeColors surface_colors = ui::simulate_cvd(actual_surface, cvd_preview_);
    plot_colors_                         = &surface_colors;

    // Auto-coloured series follow the active theme's data palette (P0-6) and
    // format-letter colours ("r--") its dark / light shade set (P1-5), both
    // chosen for the plot surface.  Auto colours are kept visible on the canvas
    // the plot area renders with (S07).  Resolved against the real surface:
    // the preview only simulates what is drawn.
    ui::resolve_auto_series_colors(figure,
                                   theme_mgr_.plot_surface_data_palette(figure.style()),
                                   ui::is_light_plot_background(actual_surface),
                                   ui::effective_figure_background(figure.style(), actual_surface));

    uint32_t w = figure.width();
    uint32_t h = figure.height();

    // Set full-figure viewport and scissor
    backend_.set_viewport(0, 0, static_cast<float>(w), static_cast<float>(h));
    backend_.set_scissor(0, 0, w, h);

    // A figure that overrides the theme canvas colour paints its own region
    // before any axes content.
    render_figure_background(figure);

    // 2D grid below every series (built-in and plugin): opaque data covers it.
    render_grid_2d(figure);

    // Wire up deferred-deletion callback on every axes so that
    // clear_series() / remove_series() safely defer GPU cleanup.
    // Only install the renderer-only fallback if no callback is already set;
    // WindowRuntime::wire_series_callbacks() installs a richer callback that
    // also notifies DataInteraction and ImGuiIntegration, and we must not
    // overwrite it — doing so would leave stale Series* pointers in the UI.
    const SeriesRemovedFallback removal_cb{this};

    // Render each 2D axes
    for (auto& axes_ptr : figure.axes())
    {
        if (!axes_ptr)
            continue;
        auto& ax = *axes_ptr;
        if (!ax.has_series_removed_callback())
            ax.set_series_removed_callback(removal_cb);
        // Grouped / stacked bars: lay out before their geometry is uploaded.
        ax.sync_bar_layout();
        const auto& vp = ax.viewport();

        render_axes(ax, vp, w, h);
        // twinx(): the twin's series over the same plot area, in its own y range.
        if (Axes* twin = ax.twin())
        {
            // Pan / zoom of the host moves the twin's y axis along.
            ax.sync_twin_y();
            if (!twin->has_series_removed_callback())
                twin->set_series_removed_callback(ax.series_removed_callback());
            twin->sync_bar_layout();
            render_axes(*twin, twin->viewport(), w, h);
        }
    }

    // Render each 3D axes (stored in all_axes_)
    for (auto& axes_ptr : figure.all_axes())
    {
        if (!axes_ptr)
            continue;
        auto& ax = *axes_ptr;
        if (!ax.has_series_removed_callback())
            ax.set_series_removed_callback(removal_cb);
        const auto& vp = ax.viewport();

        // Box, grid and ticks of a 3D axes need the 3D grid pipeline.  Its
        // axis arrows may reach into the margins of its subplot cell.
        if (dynamic_cast<Axes3D*>(&ax))
        {
            require_pipeline(grid3d_pipeline_, "3D axes");
            const Rect cell = axes3d_cell_rect(vp,
                                               figure.style(),
                                               static_cast<float>(w),
                                               static_cast<float>(h),
                                               ax.text_scale());
            render_axes(ax, vp, w, h, &cell);
            continue;
        }

        render_axes(ax, vp, w, h);
    }

    // Queue all plot text (tick labels, axis labels, titles) via Vulkan TextRenderer.
    // Flushed later by render_text().
    render_plot_text(figure);
    render_unsupported_notice(figure);

    // Render screen-space plot geometry (border, tick marks, annotation arrows) via Vulkan grid
    // pipeline; the 2D grid was drawn by render_grid_2d() before the series.
    // 3D arrows are rendered inside render_axes() with depth testing.
    render_plot_geometry(figure);

    // Legends and colorbars on top of everything else (text is queued for
    // render_text()).
    render_annotations(figure);

    plot_colors_ = nullptr;
    cvd_preview_ = ui::CVDType::None;
}

Color Renderer::series_view_color(const Color& c) const
{
    if (cvd_preview_ == ui::CVDType::None)
        return c;
    const ui::Color s = ui::simulate_cvd(ui::Color(c.r, c.g, c.b, c.a), cvd_preview_);
    return Color{s.r, s.g, s.b, s.a};
}

const ui::ThemeColors& Renderer::plot_colors() const
{
    return plot_colors_ ? *plot_colors_ : theme_mgr_.colors();
}

bool Renderer::require_pipeline(PipelineHandle pipeline, std::string_view kind)
{
    if (pipeline)
        return true;
    note_unsupported(kind);
    return false;
}

void Renderer::note_unsupported(std::string_view kind)
{
    if (std::find(unsupported_series_.begin(), unsupported_series_.end(), kind)
        == unsupported_series_.end())
        unsupported_series_.push_back(kind);

    if (std::find(unsupported_warned_.begin(), unsupported_warned_.end(), kind)
        == unsupported_warned_.end())
    {
        unsupported_warned_.push_back(kind);
        SPECTRA_LOG_WARN("renderer",
                         "{} not supported by this render backend (no pipeline); "
                         "see the in-canvas notice",
                         kind);
    }
}

std::string Renderer::format_unsupported_notice(std::span<const std::string_view> kinds)
{
    if (kinds.empty())
        return {};
    std::string text = "Not supported by this render backend: ";
    for (size_t i = 0; i < kinds.size(); ++i)
    {
        if (i > 0)
            text += ", ";
        text += kinds[i];
    }
    return text;
}

void Renderer::render_unsupported_notice(Figure& figure)
{
    if (unsupported_series_.empty() || !text_renderer_.is_initialized())
        return;

    const auto& c = theme_mgr_.colors().warning;
    auto        r = static_cast<uint8_t>(std::clamp(c.r, 0.0f, 1.0f) * 255.0f);
    auto        g = static_cast<uint8_t>(std::clamp(c.g, 0.0f, 1.0f) * 255.0f);
    auto        b = static_cast<uint8_t>(std::clamp(c.b, 0.0f, 1.0f) * 255.0f);
    uint32_t    rgba =
        r | (static_cast<uint32_t>(g) << 8) | (static_cast<uint32_t>(b) << 16) | (0xFFu << 24);

    // Bottom-left corner of the figure, clear of titles and axis labels.
    constexpr float margin = 8.0f;
    text_renderer_.draw_text(format_unsupported_notice(unsupported_series_),
                             margin,
                             static_cast<float>(figure.height()) - margin,
                             FontSize::Label,
                             rgba,
                             TextAlign::Left,
                             TextVAlign::Bottom);
}

// render_plot_text() — moved to render_geometry.cpp
// render_plot_geometry() — moved to render_geometry.cpp

void Renderer::end_render_pass()
{
    backend_.end_render_pass();
}

void Renderer::render_figure(Figure& figure)
{
    // Convenience: starts render pass, draws content, ends render pass.
    // Use begin_render_pass / render_figure_content / end_render_pass
    // separately when ImGui or other overlays need to render inside the
    // same render pass.
    // Nothing else draws into this pass, so the legend comes from the renderer
    // even if the interactive window's ImGui overlay normally provides it.
    // It is also an image, never a hover state: no "+N more" tooltip.
    const bool overlay_legend = legend_overlay_active_;
    const bool pointer        = pointer_valid_;
    legend_overlay_active_    = false;
    pointer_valid_            = false;
    // The figure is the whole image here: a background override fills all of
    // it, not just the axes-plus-margins region render_figure_background()
    // paints (the rest would keep the theme canvas: a two-tone export).
    if (figure.style().background_override && !transparent_background_)
        begin_render_pass(series_view_color(figure.style().background));
    else
        begin_render_pass();
    render_figure_content(figure);
    render_text(static_cast<float>(figure.width()), static_cast<float>(figure.height()));
    end_render_pass();
    legend_overlay_active_ = overlay_legend;
    pointer_valid_         = pointer;
}

vec3 shader_light_dir(const Axes3D& axes)
{
    if (!axes.lighting_enabled())
        return {0.0f, 0.0f, 0.0f};
    if (axes.light_mode() == LightMode::Headlight)
    {
        // Towards the camera in box space, mapped back through the model's
        // per-axis scale (the shaders apply mat3(model) to the direction).
        Camera cam = axes.camera();
        cam.apply_orbit_changes();
        const vec3  to_cam = cam.position - cam.target;
        const mat4  model  = axes.data_to_normalized_matrix();
        const auto& m      = model.m;
        const vec3  d{std::fabs(m[0]) > 1e-30f ? to_cam.x / m[0] : 0.0,
                     std::fabs(m[5]) > 1e-30f ? to_cam.y / m[5] : 0.0,
                     std::fabs(m[10]) > 1e-30f ? to_cam.z / m[10] : 0.0};
        if (vec3_length_sq(d) > 1e-12)
            return vec3_normalize(d);
        return {0.5f, 0.7f, 1.0f};
    }
    const vec3 ld = axes.light_dir();
    if (!(vec3_length_sq(ld) > 1e-6))   // also catches NaN
        return {0.5f, 0.7f, 1.0f};
    return ld;
}

void Renderer::set_depth_cue(FrameUBO& ubo, const Axes3D& axes)
{
    // Far fragments fade towards the plot surface the axes sit on.
    const ui::Color& bg = plot_colors().bg_canvas;
    if (theme_mgr_.current().linearize_colors)
    {
        auto lin = [](float c)
        { return (c <= 0.04045f) ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
        ubo.depth_cue_color[0] = lin(bg.r);
        ubo.depth_cue_color[1] = lin(bg.g);
        ubo.depth_cue_color[2] = lin(bg.b);
    }
    else
    {
        ubo.depth_cue_color[0] = bg.r;
        ubo.depth_cue_color[1] = bg.g;
        ubo.depth_cue_color[2] = bg.b;
    }
    ubo.fog = axes.fog();
    mat4 view_m;
    std::memcpy(view_m.m, ubo.view, sizeof(ubo.view));
    axes3d_box::depth_cue_range(view_m, ubo.depth_cue_near, ubo.depth_cue_far);
}

Rect axes3d_cell_rect(const Rect&        vp,
                      const FigureStyle& style,
                      float              fig_w,
                      float              fig_h,
                      float              margin_scale)
{
    auto grow = [margin_scale](float margin, float size)
    { return std::clamp(margin * margin_scale, 0.0f, size * 0.25f); };
    const float x0 = std::max(0.0f, vp.x - grow(style.margin_left, vp.w));
    const float y0 = std::max(0.0f, vp.y - grow(style.margin_top, vp.h));
    const float x1 = std::min(fig_w, vp.x + vp.w + grow(style.margin_right, vp.w));
    const float y1 = std::min(fig_h, vp.y + vp.h + grow(style.margin_bottom, vp.h));
    return Rect{x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
}

void unpremultiply_rgba(uint8_t* rgba, size_t pixel_count)
{
    if (!rgba)
        return;
    for (size_t i = 0; i < pixel_count; ++i)
    {
        uint8_t*       p = rgba + i * 4;
        const unsigned a = p[3];
        if (a == 0 || a == 255)
            continue;
        for (int c = 0; c < 3; ++c)
            p[c] = static_cast<uint8_t>(std::min(255u, (p[c] * 255u + a / 2) / a));
    }
}

ExportViewport compute_export_viewport(uint32_t figure_width,
                                       uint32_t figure_height,
                                       uint32_t export_width,
                                       uint32_t export_height)
{
    ExportViewport ev{export_width, export_height, 1.0f};
    if (figure_width == 0 || figure_height == 0 || export_width == 0 || export_height == 0)
        return ev;

    const float scale = std::min(static_cast<float>(export_width) / figure_width,
                                 static_cast<float>(export_height) / figure_height);
    if (scale <= 1.0f)
        return ev;

    ev.pixel_scale   = scale;
    ev.layout_width  = std::max(1u, static_cast<uint32_t>(std::lround(export_width / scale)));
    ev.layout_height = std::max(1u, static_cast<uint32_t>(std::lround(export_height / scale)));
    return ev;
}

// upload_series_data() — moved to render_upload.cpp

void Renderer::render_axes(AxesBase&   axes,
                           const Rect& viewport,
                           uint32_t    fig_width,
                           uint32_t    fig_height,
                           const Rect* scissor)
{
    watch_axes(axes);
    // Skip axes entirely outside the framebuffer (scrolled off-screen)
    if (viewport.y + viewport.h < 0.0f || viewport.y > static_cast<float>(fig_height))
        return;
    if (viewport.x + viewport.w < 0.0f || viewport.x > static_cast<float>(fig_width))
        return;
    // Skip degenerate (collapsed) axes: a zero-size VkViewport is invalid usage
    // and a zero height makes the 3D aspect ratio inf/NaN.  Nothing would be
    // visible anyway since the scissor is empty.
    if (!(viewport.w >= 1.0f) || !(viewport.h >= 1.0f))
        return;

    // Clamp scissor to framebuffer bounds to avoid negative offsets
    const Rect& clip = scissor ? *scissor : viewport;
    float       sx   = std::max(0.0f, clip.x);
    float       sy   = std::max(0.0f, clip.y);
    float       sx2  = std::min(static_cast<float>(fig_width), clip.x + clip.w);
    float       sy2  = std::min(static_cast<float>(fig_height), clip.y + clip.h);
    float       sw   = std::max(0.0f, sx2 - sx);
    float       sh   = std::max(0.0f, sy2 - sy);

    // Set scissor to clamped axes viewport
    backend_.set_scissor(static_cast<int32_t>(sx),
                         static_cast<int32_t>(sy),
                         static_cast<uint32_t>(sw),
                         static_cast<uint32_t>(sh));

    // Set viewport (Vulkan viewport can have negative origin for proper rendering)
    backend_.set_viewport(viewport.x, viewport.y, viewport.w, viewport.h);

    FrameUBO ubo{};

    // Check if this is a 3D axes
    if (auto* axes3d = dynamic_cast<Axes3D*>(&axes))
    {
        // 3D projection with camera
        // Build perspective projection
        float aspect = viewport.w / viewport.h;
        // Pick up azimuth/elevation/distance assigned directly on the camera.
        axes3d->camera().apply_orbit_changes();
        const auto& cam = axes3d->camera();
        // Widen the view so the box, arrows and labels fit this viewport.
        const float fit = axes3d->projection_fit_scale(viewport);

        if (cam.projection_mode == Camera::ProjectionMode::Perspective)
        {
            // Perspective projection matrix
            float fov_rad      = cam.fov * 3.14159265f / 180.0f;
            float f            = 1.0f / (tanf(fov_rad * 0.5f) * fit);
            float y_sign       = backend_.clip_y_down() ? -1.0f : 1.0f;
            ubo.projection[0]  = f / aspect;
            ubo.projection[5]  = y_sign * f;
            ubo.projection[10] = cam.far_clip / (cam.near_clip - cam.far_clip);
            ubo.projection[11] = -1.0f;
            ubo.projection[14] = (cam.far_clip * cam.near_clip) / (cam.near_clip - cam.far_clip);
        }
        else
        {
            // Orthographic projection with proper near/far depth
            // Must match Camera::projection_matrix() convention:
            // half_w = ortho_size * aspect, half_h = ortho_size (times the fit)
            float half_w = cam.ortho_size * aspect * fit;
            float half_h = cam.ortho_size * fit;
            build_ortho_projection_3d(-half_w,
                                      half_w,
                                      -half_h,
                                      half_h,
                                      cam.near_clip,
                                      cam.far_clip,
                                      ubo.projection);
        }

        // Camera view matrix
        const mat4& view = cam.view_matrix();
        std::memcpy(ubo.view, view.m, 16 * sizeof(float));

        // Model matrix maps data coordinates into fixed-size normalized cube
        mat4 model = axes3d->data_to_normalized_matrix();
        std::memcpy(ubo.model, model.m, 16 * sizeof(float));

        ubo.near_plane = cam.near_clip;
        ubo.far_plane  = cam.far_clip;

        // Camera position for lighting
        ubo.camera_pos[0] = cam.position.x;
        ubo.camera_pos[1] = cam.position.y;
        ubo.camera_pos[2] = cam.position.z;

        // Light direction from Axes3D; zero tells the shaders to skip lighting.
        const vec3 ld    = shader_light_dir(*axes3d);
        ubo.light_dir[0] = ld.x;
        ubo.light_dir[1] = ld.y;
        ubo.light_dir[2] = ld.z;

        set_depth_cue(ubo, *axes3d);
    }
    else if (auto* axes2d = dynamic_cast<Axes*>(&axes))
    {
        // 2D orthographic projection — camera-relative rendering.
        // Build projection centered at the view midpoint so that the
        // translation terms (m[12], m[13]) are zero (or near-zero).
        // Data on the GPU is stored relative to a per-series origin,
        // and the small gap between origin and view center is bridged
        // by the data_offset push constants.

        // Read limits via AxesViewModel when available,
        // enabling per-view overrides and validation.
        AxisLimits xlim;
        AxisLimits ylim;
        if (figure_vm_)
        {
            auto& axes_vm = figure_vm_->get_or_create_axes_vm(axes2d);
            xlim          = axes_vm.visual_xlim();
            ylim          = axes_vm.visual_ylim();
        }
        else
        {
            xlim = axes2d->x_limits();
            ylim = axes2d->y_limits();
        }

        // The projection works in axis space (log10/log2 of the data on log
        // axes) so a log axis is drawn in evenly spaced decades.
        const ScaleType  xscale  = axes2d->xscale();
        const ScaleType  yscale  = axes2d->yscale();
        const AxisLimits ax_x    = axis_space_limits(xscale, xlim);
        const AxisLimits ax_y    = axis_space_limits(yscale, ylim);
        double           view_cx = (ax_x.min + ax_x.max) * 0.5;
        double           view_cy = (ax_y.min + ax_y.max) * 0.5;
        double           half_rx = (ax_x.max - ax_x.min) * 0.5;
        double           half_ry = (ax_y.max - ax_y.min) * 0.5;

        // Cache limits and view center for all sub-functions this frame.
        // Reading x_limits()/y_limits() only once prevents mid-frame
        // inconsistency when external threads modify series data.
        auto& axes_gpu             = axes_gpu_data_[&axes];
        axes_gpu.view_center_x     = view_cx;
        axes_gpu.view_center_y     = view_cy;
        axes_gpu.cached_xlim_min   = xlim.min;
        axes_gpu.cached_xlim_max   = xlim.max;
        axes_gpu.cached_ylim_min   = ylim.min;
        axes_gpu.cached_ylim_max   = ylim.max;
        axes_gpu.xscale            = xscale;
        axes_gpu.yscale            = yscale;
        axes_gpu.axis_half_range_x = half_rx;
        axes_gpu.axis_half_range_y = half_ry;

        // Centered projection: maps [-half_range, +half_range] → NDC.
        // Translation term m[12] = 0 exactly, avoiding catastrophic cancellation.
        build_ortho_projection(-half_rx, half_rx, -half_ry, half_ry, ubo.projection);
        line_px_per_unit_x_ = half_rx > 0.0 ? viewport.w / (2.0 * half_rx) : 0.0;
        line_px_per_unit_y_ = half_ry > 0.0 ? viewport.h / (2.0 * half_ry) : 0.0;

        // Identity view matrix (2D)
        ubo.view[0]  = 1.0f;
        ubo.view[5]  = 1.0f;
        ubo.view[10] = 1.0f;
        ubo.view[15] = 1.0f;
        // Identity model matrix (2D)
        ubo.model[0]  = 1.0f;
        ubo.model[5]  = 1.0f;
        ubo.model[10] = 1.0f;
        ubo.model[15] = 1.0f;

        ubo.near_plane = 0.01f;
        ubo.far_plane  = 1000.0f;

        // Default camera position and light for 2D
        ubo.camera_pos[0] = 0.0f;
        ubo.camera_pos[1] = 0.0f;
        ubo.camera_pos[2] = 1.0f;
        ubo.light_dir[0]  = 0.0f;
        ubo.light_dir[1]  = 0.0f;
        ubo.light_dir[2]  = 1.0f;
    }

    ubo.viewport_width  = viewport.w;
    ubo.viewport_height = viewport.h;
    ubo.time            = 0.0f;
    ubo.viewport_x      = viewport.x;
    ubo.viewport_y      = viewport.y;
    ubo.pixel_scale     = backend_.pixel_scale();

    backend_.upload_buffer(frame_ubo_buffer_, &ubo, sizeof(FrameUBO));
    backend_.bind_buffer(frame_ubo_buffer_, 0);

    // 2D border is now rendered in screen-space by render_plot_geometry()
    // to avoid a GPU buffer race condition (the per-axes border vertex buffer
    // could be overwritten by a later flight frame while a previous frame's
    // GPU work was still reading it, causing border misalignment during fast zoom).

    // Render the 3D back-pane grid first (depth-tested, no depth write), then
    // the bounding box, tick marks and axis arrows (all depth-tested), then the
    // series, so nothing in front of the back panes is covered by the grid.
    // 2D grid is rendered in screen-space by render_plot_geometry().
    if (auto* axes3d = dynamic_cast<Axes3D*>(&axes))
    {
        render_grid(axes, viewport);
        render_bounding_box(*axes3d, viewport);
        render_tick_marks(*axes3d, viewport);
        render_arrows(*axes3d, viewport);
    }

    // For 3D axes, sort series by distance from camera for correct transparency.
    // Opaque series render first (front-to-back for early-Z benefit),
    // then transparent series render back-to-front (painter's algorithm).
    if (auto* axes3d = dynamic_cast<Axes3D*>(&axes))
    {
        const auto& cam       = axes3d->camera();
        vec3        cam_pos   = cam.position;
        mat4        model_mat = axes3d->data_to_normalized_matrix();

        // Surface contour projections lie on the back z pane (the floor seen
        // from above), nudged inside the box so the box clip keeps them.
        {
            const auto   zl    = axes3d->z_limits();
            const double lo[3] = {0.0, 0.0, zl.min};
            const double hi[3] = {0.0, 0.0, zl.max};
            const double fz = axes3d_box::back_plane(axes3d_box::compute_faces(*axes3d), 2, lo, hi);
            const double inset = (zl.max - zl.min) * 1e-3 * (fz <= zl.min ? 1.0 : -1.0);
            contour_floor_z_   = static_cast<float>(fz + inset);
        }

        // Collect visible series with their distances.
        struct SortEntry
        {
            Series*  series;
            float    distance;
            int      shape3d_range = kShape3DAllRanges;
            uint32_t first_shape   = 0;   // translucent shape run within shape3d_range
            uint32_t shape_count   = 0;   // 0 = the whole range
        };
        std::vector<SortEntry> opaque_entries;
        std::vector<SortEntry> transparent_entries;
        const size_t           series_count = axes.series().size();
        opaque_entries.reserve(series_count);
        transparent_entries.reserve(series_count);

        for (auto& series_ptr : axes.series())
        {
            if (!series_ptr)
                continue;

            // Check visibility via SeriesViewModel when available.
            bool             visible = false;
            SeriesViewModel* svm_ptr = nullptr;
            if (figure_vm_)
            {
                auto& svm = figure_vm_->get_or_create_series_vm(series_ptr.get());
                visible   = svm.effective_visible();
                svm_ptr   = &svm;
            }
            else
            {
                visible = series_ptr->visible();
            }
            if (!visible)
                continue;

            auto gpu_it = series_gpu_data_.find(series_ptr.get());
            if (series_ptr->is_dirty() || gpu_it == series_gpu_data_.end()
                || gpu_it->second.type == SeriesType::Unknown
                || gpu_it->second.plugin_state_released)
            {
                upload_series_data(*series_ptr);
                gpu_it = series_gpu_data_.find(series_ptr.get());
            }

            // Centroid for the distance from the camera, by cached series type.  It
            // scans every point, so it is recomputed only when the series changed.
            vec3 centroid{0.0f, 0.0f, 0.0f};
            if (gpu_it != series_gpu_data_.end())
            {
                SeriesGpuData& gpu        = gpu_it->second;
                const uint64_t generation = series_ptr->change_generation();
                if (gpu.type != SeriesType::Unknown && gpu.centroid_generation != generation)
                {
                    gpu.centroid = {0.0f, 0.0f, 0.0f};
                    switch (gpu.type)
                    {
                        case SeriesType::Line3D:
                            gpu.centroid =
                                static_cast<LineSeries3D*>(series_ptr.get())->compute_centroid();
                            break;
                        case SeriesType::Scatter3D:
                            gpu.centroid =
                                static_cast<ScatterSeries3D*>(series_ptr.get())->compute_centroid();
                            break;
                        case SeriesType::Surface3D:
                            gpu.centroid =
                                static_cast<SurfaceSeries*>(series_ptr.get())->compute_centroid();
                            break;
                        case SeriesType::Mesh3D:
                            gpu.centroid =
                                static_cast<MeshSeries*>(series_ptr.get())->compute_centroid();
                            break;
                        case SeriesType::Shape3D:
                            gpu.centroid =
                                static_cast<ShapeSeries3D*>(series_ptr.get())->compute_centroid();
                            break;
                        default:
                            break;
                    }
                    gpu.centroid_generation = generation;
                }
                centroid = gpu.centroid;
            }

            // Transform centroid to world space via model matrix
            vec4 world_c   = mat4_mul_vec4(model_mat, {centroid.x, centroid.y, centroid.z, 1.0f});
            vec3 world_pos = {world_c.x, world_c.y, world_c.z};
            auto dist      = static_cast<float>(vec3_length(world_pos - cam_pos));

            // Read color/opacity via SeriesViewModel when available.
            float effective_alpha = NAN;
            if (svm_ptr)
            {
                Color eff_color = svm_ptr->effective_color();
                effective_alpha = eff_color.a * svm_ptr->effective_opacity();
            }
            else
            {
                effective_alpha = series_ptr->color().a * series_ptr->opacity();
            }
            // A shape series may mix opaque and translucent per-shape colours.
            // Its opaque ranges draw with the other opaque geometry (depth
            // write on).  Every translucent shape joins the sorted transparent
            // pass at its own centroid, even when same-colour shapes share one
            // range, so other series can interleave between them exactly as if
            // each shape were submitted separately.
            if (gpu_it != series_gpu_data_.end() && gpu_it->second.type == SeriesType::Shape3D)
            {
                const auto* sh3d          = static_cast<ShapeSeries3D*>(series_ptr.get());
                const float style_opacity = series_ptr->plot_style().opacity;
                const auto  ranges        = sh3d->draw_ranges();
                const auto  shapes        = sh3d->shape_ranges();
                bool        has_opaque    = false;
                bool        has_blended   = false;
                for (const auto& r : ranges)
                    has_blended =
                        has_blended || shape3d_range_transparent(r, effective_alpha, style_opacity);
                gpu_it->second.sorted_ready_slot = -1;
                if (has_blended)
                    prepare_shape3d_sorted_indices(gpu_it->second,
                                                   *sh3d,
                                                   model_mat,
                                                   cam,
                                                   effective_alpha,
                                                   style_opacity);
                for (size_t ri = 0; ri < ranges.size(); ++ri)
                {
                    if (!shape3d_range_transparent(ranges[ri], effective_alpha, style_opacity))
                    {
                        has_opaque = true;
                        continue;
                    }
                    const auto&  r = ranges[ri];
                    const size_t shape_end =
                        std::min<size_t>(shapes.size(),
                                         static_cast<size_t>(r.first_shape) + r.shape_count);
                    for (size_t si = r.first_shape; si < shape_end; ++si)
                    {
                        const vec3 sc = shape3d_block_centroid(*sh3d,
                                                               shapes[si].first_index,
                                                               shapes[si].index_count);
                        const vec4 sw = mat4_mul_vec4(model_mat, {sc.x, sc.y, sc.z, 1.0f});
                        const auto sd =
                            static_cast<float>(vec3_length(vec3{sw.x, sw.y, sw.z} - cam_pos));
                        transparent_entries.push_back({series_ptr.get(),
                                                       sd,
                                                       static_cast<int>(ri),
                                                       static_cast<uint32_t>(si),
                                                       1u});
                    }
                }
                if (has_opaque)
                    opaque_entries.push_back({series_ptr.get(), dist, kShape3DOpaqueRanges});
                continue;
            }

            bool is_transparent = effective_alpha < 0.99f;
            // Colormap alpha, or a translucent user colormap, makes a surface
            // translucent per vertex.
            const bool cmap_alpha =
                gpu_it != series_gpu_data_.end() && gpu_it->second.type == SeriesType::Surface3D
                && static_cast<SurfaceSeries*>(series_ptr.get())->is_transparent();
            is_transparent = is_transparent || cmap_alpha;
            // A translucent solid surface or mesh draws its own triangles back
            // to front, so its far folds do not blend over its near ones.
            if (gpu_it != series_gpu_data_.end())
            {
                auto&       gd            = gpu_it->second;
                const float style_opacity = series_ptr->plot_style().opacity;
                gd.sorted_ready_slot      = -1;
                const bool blends         = effective_alpha * style_opacity < 0.99f || cmap_alpha;
                if (blends && gd.type == SeriesType::Surface3D)
                {
                    auto* surf = static_cast<SurfaceSeries*>(series_ptr.get());
                    if (!surf->wireframe() && surf->is_mesh_generated())
                        prepare_mesh_sorted_indices(gd,
                                                    surf->mesh().indices,
                                                    surf->mesh().vertices,
                                                    model_mat,
                                                    cam,
                                                    effective_alpha,
                                                    style_opacity);
                }
                else if (blends && gd.type == SeriesType::Mesh3D
                         && !static_cast<MeshSeries*>(series_ptr.get())->wireframe())
                {
                    auto* mesh = static_cast<MeshSeries*>(series_ptr.get());
                    prepare_mesh_sorted_indices(gd,
                                                mesh->indices(),
                                                mesh->vertices(),
                                                model_mat,
                                                cam,
                                                effective_alpha,
                                                style_opacity);
                }
            }
            if (is_transparent)
            {
                transparent_entries.push_back({series_ptr.get(), dist});
            }
            else
            {
                opaque_entries.push_back({series_ptr.get(), dist});
            }
        }

        // Sort opaque front-to-back (for early-Z optimization)
        // stable_sort preserves insertion order for equal-distance series, ensuring
        // deterministic rendering when opaque series share the same centroid depth.
        std::stable_sort(opaque_entries.begin(),
                         opaque_entries.end(),
                         [](const SortEntry& a, const SortEntry& b)
                         { return a.distance < b.distance; });

        // Sort transparent back-to-front (painter's algorithm)
        std::stable_sort(transparent_entries.begin(),
                         transparent_entries.end(),
                         [](const SortEntry& a, const SortEntry& b)
                         { return a.distance > b.distance; });

        // Consecutive translucent shapes of one range whose index blocks are
        // adjacent in draw order collapse into one draw (e.g. shapes already
        // added far to near), keeping draw calls low without changing order.
        size_t merged = 0;
        for (size_t i = 0; i < transparent_entries.size(); ++i)
        {
            const SortEntry& e = transparent_entries[i];
            if (merged > 0)
            {
                SortEntry& last = transparent_entries[merged - 1];
                if (e.shape_count > 0 && last.shape_count > 0 && last.series == e.series
                    && last.shape3d_range == e.shape3d_range
                    && last.first_shape + last.shape_count == e.first_shape)
                {
                    last.shape_count += e.shape_count;
                    continue;
                }
            }
            transparent_entries[merged++] = e;
        }
        transparent_entries.resize(merged);

        // Render opaque first, then transparent
        for (auto& entry : opaque_entries)
        {
            render_series(*entry.series, viewport, nullptr, 0.0, 0.0, entry.shape3d_range);
        }
        for (auto& entry : transparent_entries)
        {
            render_series(*entry.series,
                          viewport,
                          nullptr,
                          0.0,
                          0.0,
                          entry.shape3d_range,
                          entry.first_shape,
                          entry.shape_count);
        }

        // Selection highlight on top of all 3D series
        render_selection_highlight(axes, viewport);
    }
    else
    {
        // 2D: render in order (no sorting needed)
        // Camera-relative rendering: use the cached view center and limits
        // from projection setup for re-uploads and data_offset push constants.
        auto*     axes2d  = dynamic_cast<Axes*>(&axes);
        double    view_cx = 0.0;
        double    view_cy = 0.0;
        double    half_rx = 0.0;
        double    half_ry = 0.0;
        ScaleType xscale  = ScaleType::Linear;
        ScaleType yscale  = ScaleType::Linear;
        if (axes2d)
        {
            auto& agpu = axes_gpu_data_[&axes];
            view_cx    = agpu.view_center_x;
            view_cy    = agpu.view_center_y;
            half_rx    = agpu.axis_half_range_x;
            half_ry    = agpu.axis_half_range_y;
            xscale     = agpu.xscale;
            yscale     = agpu.yscale;
        }

        // Pass visible x-range for draw-call culling on large series.
        // Uses the cached limits for consistency within this frame.
        VisibleRange        vis{};
        const VisibleRange* vis_ptr = nullptr;
        if (axes2d)
        {
            auto& agpu = axes_gpu_data_[&axes];
            vis.x_min  = agpu.cached_xlim_min;
            vis.x_max  = agpu.cached_xlim_max;
            vis_ptr    = &vis;
        }

        // Re-upload threshold: when the series' upload origin drifts more
        // than this factor × view range from the current view center,
        // re-upload to prevent float precision loss in the data_offset sum.
        constexpr double ORIGIN_DRIFT_THRESHOLD = 100.0;

        // Pixel columns of the plot area: dense lines are M4-decimated to them
        // (Auto) or drawn translucently by the points per column (Density).
        line_view_ = LineView{};
        if (axes2d)
        {
            const float cols = std::ceil(viewport.w * std::max(backend_.pixel_scale(), 1.0f));
            line_view_.valid = std::isfinite(vis.x_min) && std::isfinite(vis.x_max)
                               && vis.x_max > vis.x_min && cols >= 1.0f;
            line_view_.x_min   = vis.x_min;
            line_view_.x_max   = vis.x_max;
            line_view_.columns = line_view_.valid ? static_cast<uint32_t>(cols) : 0;

            const auto& agpu  = axes_gpu_data_[&axes];
            const float rows  = std::ceil(viewport.h * std::max(backend_.pixel_scale(), 1.0f));
            line_view_.y_min  = agpu.cached_ylim_min;
            line_view_.y_max  = agpu.cached_ylim_max;
            line_view_.rows   = rows >= 1.0f ? static_cast<uint32_t>(rows) : 0;
            line_view_.xscale = xscale;
            line_view_.yscale = yscale;
            line_view_.density_valid =
                line_view_.valid && line_view_.rows > 0 && std::isfinite(line_view_.y_min)
                && std::isfinite(line_view_.y_max) && line_view_.y_max > line_view_.y_min;
        }

        // Phase 1 builds the axes' series draws into series_cmds_ (uploads run
        // at once); phase 2 issues them.  Same calls, same order as drawing
        // directly.
        series_cmds_.clear();
        cmd_sink_ = &series_cmds_;
        for (auto& series_ptr : axes.series())
        {
            if (!series_ptr)
                continue;

            // Check visibility via SeriesViewModel when available
            bool visible = false;
            if (figure_vm_)
            {
                auto& svm = figure_vm_->get_or_create_series_vm(series_ptr.get());
                visible   = svm.effective_visible();
            }
            else
            {
                visible = series_ptr->visible();
            }
            if (!visible)
                continue;

            auto& gpu = series_gpu_data_[series_ptr.get()];

            // Determine if camera-relative re-upload is needed
            bool need_upload = series_ptr->is_dirty() || gpu.plugin_state_released
                               || gpu.upload_xscale != xscale || gpu.upload_yscale != yscale;

            // Parts sized in screen pixels (shape arrowheads): rebuild them when
            // the data-per-pixel scale changes (zoom, pan across limits, resize).
            // The entry may be another series' that lived at this address (see
            // upload_series_data), hence the matches().
            const SeriesModule* module =
                gpu.type == SeriesType::Unknown ? find_series_module(*series_ptr) : gpu.module;
            if (axes2d && module && module->set_pixel_scale && module->matches(*series_ptr))
            {
                const auto& agpu = axes_gpu_data_[&axes];
                const auto  dppx =
                    static_cast<float>((agpu.cached_xlim_max - agpu.cached_xlim_min) / viewport.w);
                const auto dppy =
                    static_cast<float>((agpu.cached_ylim_max - agpu.cached_ylim_min) / viewport.h);
                if (module->set_pixel_scale(*series_ptr, dppx, dppy))
                    need_upload = true;
            }
            // A decimated line was built for one view: rebuild it when the
            // view changes, and switch between full and decimated geometry.
            if (!need_upload && gpu.module == &LINE_MODULE && LINE_MODULE.matches(*series_ptr))
            {
                const auto* line = static_cast<const LineSeries*>(series_ptr.get());
                const bool  m4   = line_wants_m4(*line, line_view_);
                if (m4 != gpu.line_decimated
                    || (m4
                        && (gpu.decim_x_min != line_view_.x_min
                            || gpu.decim_x_max != line_view_.x_max
                            || gpu.decim_columns != line_view_.columns)))
                    need_upload = true;
            }
            if (!need_upload && axes2d && gpu.uploaded_count > 0)
            {
                double drift_x  = std::abs(gpu.origin_x - view_cx);
                double drift_y  = std::abs(gpu.origin_y - view_cy);
                double thresh_x = std::max(half_rx, 1e-30) * ORIGIN_DRIFT_THRESHOLD;
                double thresh_y = std::max(half_ry, 1e-30) * ORIGIN_DRIFT_THRESHOLD;
                if (drift_x > thresh_x || drift_y > thresh_y)
                    need_upload = true;
            }

            if (need_upload)
            {
                upload_series_data(*series_ptr, view_cx, view_cy, xscale, yscale);
            }

            // Selection halo under the series, so its own style stays visible.
            if (!selected_series_.empty() && is_series_selected(series_ptr.get()))
                render_selection_halo(axes, *series_ptr);

            render_series(*series_ptr, viewport, vis_ptr, view_cx, view_cy);
        }
        cmd_sink_ = nullptr;
        series_cmds_.replay(backend_);
        // Drop the recorded functions now: a plugin draw holds its registry
        // entry, which must not outlive an unload of the plug-in's module.
        series_cmds_.clear();

        line_view_ = LineView{};
    }

    // Tick labels, axis labels, and titles are now rendered by ImGui
}

// render_grid() — moved to render_geometry.cpp
// render_bounding_box() — moved to render_3d.cpp
// render_tick_marks() — moved to render_3d.cpp
// render_arrows() — moved to render_3d.cpp
// render_axis_border() — moved to render_geometry.cpp
// render_series() — moved to render_2d.cpp
// render_selection_highlight() — moved to render_2d.cpp
// upload_series_data() — moved to render_upload.cpp
// render_plot_text() — moved to render_geometry.cpp
// render_plot_geometry() — moved to render_geometry.cpp

void Renderer::set_selected_series(const std::vector<const Series*>& selected)
{
    selected_series_ = selected;
}

void Renderer::clear_selected_series()
{
    selected_series_.clear();
}

void Renderer::set_dimmed_series(std::vector<const Series*> dimmed)
{
    dimmed_series_ = std::move(dimmed);
}

void Renderer::build_ortho_projection(double left,
                                      double right,
                                      double bottom,
                                      double top,
                                      float* m)
{
    // Column-major 4x4 orthographic projection matrix
    // Maps [left,right] x [bottom,top] to [-1,1] x [-1,1]
    // Computed in double precision to avoid collapse at deep zoom,
    // then stored as float for the GPU.
    std::memset(m, 0, 16 * sizeof(float));

    double rl = right - left;
    double tb = top - bottom;

    if (rl == 0.0)
        rl = 1.0;
    if (tb == 0.0)
        tb = 1.0;

    // Y sign: Vulkan clip Y points down, WebGPU/OpenGL clip Y points up.
    double y_sign = backend_.clip_y_down() ? -1.0 : 1.0;

    m[0]  = static_cast<float>(2.0 / rl);
    m[5]  = static_cast<float>(y_sign * 2.0 / tb);
    m[10] = -1.0f;
    m[12] = static_cast<float>(-(right + left) / rl);
    m[13] = static_cast<float>(-y_sign * (top + bottom) / tb);
    m[15] = 1.0f;
}

void Renderer::build_ortho_projection_3d(float  left,
                                         float  right,
                                         float  bottom,
                                         float  top,
                                         float  near_clip,
                                         float  far_clip,
                                         float* m)
{
    // Column-major 4x4 orthographic projection with proper depth mapping.
    // Maps [left,right] x [bottom,top] x [near,far] to Vulkan clip space.
    std::memset(m, 0, 16 * sizeof(float));

    float rl = right - left;
    float tb = top - bottom;
    float fn = far_clip - near_clip;

    if (rl == 0.0f)
        rl = 1.0f;
    if (tb == 0.0f)
        tb = 1.0f;
    if (fn == 0.0f)
        fn = 1.0f;

    float y_sign = backend_.clip_y_down() ? -1.0f : 1.0f;

    m[0]  = 2.0f / rl;
    m[5]  = y_sign * 2.0f / tb;
    m[10] = -1.0f / fn;   // Maps [near,far] → [0,1] for Vulkan depth
    m[12] = -(right + left) / rl;
    m[13] = -y_sign * (top + bottom) / tb;
    m[14] = -near_clip / fn;   // Depth offset
    m[15] = 1.0f;
}

}   // namespace spectra
