// transform_smooth.cpp — Example Spectra plugin: centred moving-average smoothing transform
//
// Build as a shared library:
//   g++ -shared -fPIC -std=c++20 -I<spectra>/include -I<spectra>/src -o libtransform_smooth.so
//   transform_smooth.cpp
//
// Place the resulting .so in ~/.config/spectra/plugins/ or load via View → Plugins.

#include "ui/workspace/plugin_api.hpp"

using namespace spectra;

#include <algorithm>
#include <cstddef>

using namespace spectra;

// ─── Smoothing state ─────────────────────────────────────────────────────────

struct SmoothConfig
{
    size_t window_size = 5;
};

static SmoothConfig g_config;

// ─── Moving-average XY transform ─────────────────────────────────────────────
//
// A centred moving average of Y: each output sample is the mean of the
// window_size samples around it (window_size / 2 on each side), so the result
// has no time shift against the input.  A trailing average (the last
// window_size samples) would delay the signal by (window_size - 1) / 2
// samples.  Near the ends the window holds the samples there are.  X values
// pass through unchanged; the output length equals the input length.

static void smooth_xy(const float* x_in,
                      const float* y_in,
                      size_t       count,
                      float*       x_out,
                      float*       y_out,
                      size_t*      out_count,
                      void*        user_data)
{
    auto*        cfg  = static_cast<SmoothConfig*>(user_data);
    const size_t half = std::max<size_t>(cfg->window_size, 1) / 2;

    *out_count = count;

    // Copy X unchanged
    for (size_t i = 0; i < count; ++i)
        x_out[i] = x_in[i];

    for (size_t i = 0; i < count; ++i)
    {
        const size_t lo  = i >= half ? i - half : 0;
        const size_t hi  = std::min(i + half, count - 1);
        double       sum = 0.0;
        for (size_t k = lo; k <= hi; ++k)
            sum += y_in[k];
        y_out[i] = static_cast<float>(sum / static_cast<double>(hi - lo + 1));
    }
}

// ─── Plugin entry point ──────────────────────────────────────────────────────

extern "C"
{
    SPECTRA_PLUGIN_API int spectra_plugin_init(const SpectraPluginContext* ctx,
                                               SpectraPluginInfo*          info)
    {
        // Fill plugin info
        info->name              = "Transform: Moving Average";
        info->version           = "1.0.0";
        info->author            = "Spectra Examples";
        info->description       = "Registers a centred 5-sample moving-average XY transform";
        info->api_version_major = SPECTRA_PLUGIN_API_VERSION_MAJOR;
        info->api_version_minor = SPECTRA_PLUGIN_API_VERSION_MINOR;

        // Register the smoothing transform (requires API v1.1+)
        if (spectra_plugin_api_at_least(ctx, 1, 1) && ctx->transform_registry)
        {
            spectra_register_xy_transform(ctx->transform_registry,
                                          "Moving Average (5-pt)",
                                          smooth_xy,
                                          &g_config,
                                          "Centred 5-sample moving average (no time shift)");
        }

        return 0;
    }

    SPECTRA_PLUGIN_API void spectra_plugin_shutdown()
    {
        // Nothing to clean up
    }
}
