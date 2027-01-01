#include "ui/settings/settings_fields.hpp"

namespace spectra::ui::settings
{

namespace
{

struct Row
{
    const char* name;
    int         tab;   // SettingsPanel::select_tab()
    const char* section;
    const char* label;
    const char* keywords;
};

constexpr const char* TABS[]  = {"Appearance", "Shortcuts", "UI Defaults"};
constexpr const char* GLASS   = "Glass / Transparency";
constexpr const char* NUMBERS = "Numbers on Axes (All Figures)";

// Section and label are the texts SettingsPanel draws.
constexpr Row ROWS[] = {
    {"Theme", 0, "Theme", "Theme", "dark light night high contrast color colour mode"},
    {"Data Palette", 0, "Data Palette", "Data Palette", "series colors colours cycle colorblind"},
    {"Color Vision Preview",
     0,
     "Color Vision Preview",
     "Color Vision Preview",
     "colour blind colorblind deficiency protanopia deuteranopia tritanopia accessibility"},
    {"UI Scale", 0, "UI Scale", "UI Scale", "zoom size dpi font text bigger smaller"},
    {"Motion", 0, "Motion", "Motion", "animations reduce reduced accessibility"},
    {"Glass Intensity", 0, GLASS, "Master Glass Intensity", "master transparency blur"},
    {"Panel Transparency", 0, GLASS, "Panel Transparency", "glass opacity alpha"},
    {"Plot Background Transparency", 0, GLASS, "Plot Background Transparency", "glass opacity"},
    {"Toolbar Transparency", 0, GLASS, "Toolbar Transparency", "glass opacity alpha"},
    {"Glow Strength", 0, GLASS, "Glow Strength", "glass"},
    {"Keyboard Shortcuts", 1, "", "Filter", "hotkeys keys binding keyboard rebind"},
    {"Check for New Versions",
     2,
     "Startup",
     "Check for new versions once a day",
     "updates release github internet"},
    {"Remember Window and Panels",
     2,
     "Startup",
     "Remember window and panels",
     "size position maximized layout"},
    {"Show Inspector at Startup", 2, "Startup", "Show Inspector by default", "panel open"},
    {"Show Navigation Rail at Startup",
     2,
     "Startup",
     "Show Navigation Rail by default",
     "panel open"},
    {"Show Timeline at Startup", 2, "Startup", "Show Timeline by default", "panel open"},
    {"Default Line Width", 2, "Plot Defaults", "Line width", "new figures thickness"},
    {"Default Marker Size", 2, "Plot Defaults", "Marker size", "new figures points"},
    {"Default Plot Text Size", 2, "Plot Defaults", "Plot text size", "new figures font label tick"},
    {"Default Legend Position", 2, "Plot Defaults", "Legend position", "new figures"},
    {"Default Time Zone",
     2,
     "Plot Defaults",
     "Time zone of dates",
     "new figures utc local date clock"},
    {"Default Grid", 2, "Plot Defaults", "Show grid", "new figures"},
    {"Tick Number Format",
     2,
     NUMBERS,
     "Tick number format",
     "scientific exponent plain notation axes"},
    {"Decimal Separator", 2, NUMBERS, "Decimal separator", "comma point numbers"},
};

}   // namespace

std::vector<PaletteField> list_settings_fields()
{
    std::vector<PaletteField> fields;
    for (const Row& row : ROWS)
    {
        PaletteField f;
        f.name     = row.name;
        f.where    = std::string("Settings, ") + TABS[row.tab];
        f.keywords = row.keywords;
        f.panel    = PaletteField::Panel::Settings;
        f.tab      = row.tab;
        f.section  = row.section;
        f.label    = row.label;
        fields.push_back(std::move(f));
    }
    return fields;
}

}   // namespace spectra::ui::settings
