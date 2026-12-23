#pragma once

// ImGui widgets for settings that a subscription callback reads too.

#ifdef SPECTRA_USE_IMGUI

    #include <atomic>

    #include <imgui.h>

namespace spectra::adapters::ros2
{

inline bool checkbox(const char* label, std::atomic<bool>& setting)
{
    bool value = setting;
    if (!ImGui::Checkbox(label, &value))
        return false;
    setting = value;
    return true;
}

inline bool slider(const char* label, std::atomic<int>& setting, int low, int high)
{
    int value = setting;
    if (!ImGui::SliderInt(label, &value, low, high))
        return false;
    setting = value;
    return true;
}

inline bool slider(const char*         label,
                   std::atomic<float>& setting,
                   float               low,
                   float               high,
                   const char*         format)
{
    float value = setting;
    if (!ImGui::SliderFloat(label, &value, low, high, format))
        return false;
    setting = value;
    return true;
}

}   // namespace spectra::adapters::ros2

#endif
