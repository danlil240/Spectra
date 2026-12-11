// A native plugin that cannot load: it needs a symbol nobody defines.
#include "ui/workspace/plugin_api.hpp"

extern "C" int spectra_missing_symbol_for_test();

extern "C" SPECTRA_PLUGIN_API int mock_native_bad_value()
{
    return spectra_missing_symbol_for_test();
}
