#pragma once

// A text field that edits a std::string of any length in place.

#ifdef SPECTRA_USE_IMGUI

    #include <string>

    #include <imgui.h>

namespace spectra::adapters::ros2
{

inline bool input_text(const char* label, std::string& text, const char* hint = "")
{
    const auto grow = [](ImGuiInputTextCallbackData* data)
    {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize)
        {
            auto* target = static_cast<std::string*>(data->UserData);
            target->resize(static_cast<size_t>(data->BufTextLen));
            data->Buf = target->data();
        }
        return 0;
    };
    return ImGui::InputTextWithHint(label,
                                    hint,
                                    text.data(),
                                    text.capacity() + 1,
                                    ImGuiInputTextFlags_CallbackResize,
                                    grow,
                                    &text);
}

}   // namespace spectra::adapters::ros2

#endif
