#pragma once

// settings_fields.hpp — the fields of Settings that the command palette goes to.

#include <vector>

#include "ui/commands/palette_field.hpp"

namespace spectra::ui::settings
{

std::vector<PaletteField> list_settings_fields();

}   // namespace spectra::ui::settings
