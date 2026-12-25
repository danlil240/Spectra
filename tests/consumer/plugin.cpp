// A plugin as docs/plugin_developer_guide.md shows it: the installed header is
// all it needs from Spectra.
#include <spectra/plugin_api.hpp>

using namespace spectra;

static float twice(float value, void*)
{
    return 2.0f * value;
}

extern "C" SPECTRA_PLUGIN_API int spectra_plugin_init(const SpectraPluginContext* ctx,
                                                      SpectraPluginInfo*          info)
{
    info->name              = "Consumer Plugin";
    info->version           = "1.0.0";
    info->author            = "Spectra Tests";
    info->description       = "Doubles the values of a series";
    info->api_version_major = SPECTRA_PLUGIN_API_VERSION_MAJOR;
    info->api_version_minor = SPECTRA_PLUGIN_API_VERSION_MINOR;
    if (spectra_plugin_api_at_least(ctx, 1, 1) && ctx->transform_registry)
        spectra_register_transform(ctx->transform_registry, "Twice", twice, nullptr, "y * 2");
    return 0;
}
