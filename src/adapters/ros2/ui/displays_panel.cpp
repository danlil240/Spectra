#include "ui/displays_panel.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cstring>
#include <format>
#include <memory>
#include <unordered_set>

#include "topic_discovery.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/theme/theme_imgui.hpp"
    #include "ui/toolbar_wrap.hpp"
#endif

namespace spectra::adapters::ros2
{

namespace
{

std::vector<TopicInfo> collect_available_topics(const DisplayContext& context)
{
    std::vector<TopicInfo>          merged;
    std::unordered_set<std::string> seen;

    if (context.topic_discovery)
    {
        for (const auto& topic : context.topic_discovery->topics())
        {
            if (topic.name.empty() || !seen.insert(topic.name).second)
                continue;
            merged.push_back(topic);
        }
    }

    for (const auto& [name, type] : context.bag_topics)
    {
        if (name.empty() || !seen.insert(name).second)
            continue;
        TopicInfo info;
        info.name = name;
        if (!type.empty())
            info.types.push_back(type);
        merged.push_back(std::move(info));
    }

    return merged;
}

std::vector<TopicInfo> matching_topics(const DisplayPlugin& display, const DisplayContext& context)
{
    const auto compatible_types = display.compatible_message_types();
    if (compatible_types.empty())
        return {};

    const auto             topics = collect_available_topics(context);
    std::vector<TopicInfo> matches;
    matches.reserve(topics.size());
    for (const auto& topic : topics)
    {
        if (topic.types.empty())
            continue;
        const auto& type_name = topic.types.front();
        if (std::find(compatible_types.begin(), compatible_types.end(), type_name)
            != compatible_types.end())
        {
            matches.push_back(topic);
        }
    }

    std::sort(matches.begin(),
              matches.end(),
              [](const TopicInfo& a, const TopicInfo& b) { return a.name < b.name; });
    return matches;
}

const char* type_leaf(const std::string& type_name)
{
    const auto slash = type_name.rfind('/');
    return slash == std::string::npos ? type_name.c_str() : type_name.c_str() + slash + 1;
}

}   // namespace

std::string initial_topic(const DisplayPlugin& display, const DisplayContext& context)
{
    const std::string wanted  = display.topic();
    const auto        matches = matching_topics(display, context);
    if (matches.empty() || std::ranges::find(matches, wanted, &TopicInfo::name) != matches.end())
        return wanted;

    // A robot has one description; other strings are not one.
    if (display.compatible_message_types().front() == "std_msgs/msg/String" && !wanted.empty())
        return wanted;

    const std::string leaf = wanted.substr(std::min(wanted.rfind('/'), wanted.size()));
    if (!leaf.empty())
    {
        const auto same_name = std::ranges::find_if(matches,
                                                    [&leaf](const TopicInfo& topic)
                                                    { return topic.name.ends_with(leaf); });
        if (same_name != matches.end())
            return same_name->name;
    }
    return matches.front().name;
}

std::vector<TopicDisplay> displays_for_topics(
    const DisplayRegistry&                             registry,
    const DisplayContext&                              context,
    const std::vector<std::unique_ptr<DisplayPlugin>>& displays)
{
    std::vector<TopicDisplay> entries;
    const auto                types  = registry.list_types();
    bool                      has_tf = false;
    for (const auto& topic : collect_available_topics(context))
    {
        if (topic.types.empty() || is_hidden_name(topic.name))
            continue;
        for (const auto& type : types)
        {
            if (std::ranges::find(type.compatible_types, topic.types.front())
                == type.compatible_types.end())
                continue;
            if (topic.types.front() == "std_msgs/msg/String"
                && !topic.name.ends_with("robot_description"))
                continue;
            // Its display shows the frames of all TF topics.
            const bool tf = type.type_id == "tf";
            if (tf && has_tf)
                continue;
            has_tf = has_tf || tf;

            TopicDisplay entry{tf ? "/tf" : topic.name, type.type_id, type.display_name};
            const auto   shown =
                std::ranges::find_if(displays,
                                     [&](const auto& display) {
                                         return display->type_id() == entry.type_id
                                                && (tf || display->topic() == entry.topic);
                                     });
            if (shown != displays.end())
                entry.shown_by = static_cast<int>(shown - displays.begin());
            entries.push_back(std::move(entry));
        }
    }
    std::ranges::stable_sort(entries, {}, &TopicDisplay::topic);
    return entries;
}

#ifdef SPECTRA_USE_IMGUI
namespace
{

bool draw_topic_selector(DisplayPlugin& display, const DisplayContext& context)
{
    const auto matches = matching_topics(display, context);
    // The label is above the fields: topic names need the width of a narrow panel.
    ImGui::TextUnformatted("Topic");
    if (!matches.empty())
    {
        std::string current_label = display.topic().empty() ? "(choose topic)" : display.topic();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##topic", current_label.c_str()))
        {
            const bool none_selected = display.topic().empty();
            if (ImGui::Selectable("(none)", none_selected))
                display.set_topic("");
            if (none_selected)
                ImGui::SetItemDefaultFocus();

            for (const auto& topic : matches)
            {
                const bool  selected = display.topic() == topic.name;
                std::string label    = topic.name;
                if (!topic.types.empty())
                    label += "  [" + std::string(type_leaf(topic.types.front())) + "]";
                if (ImGui::Selectable(label.c_str(), selected))
                    display.set_topic(topic.name);
                if (selected)
                    ImGui::SetItemDefaultFocus();
            }

            ImGui::EndCombo();
        }
    }

    // Always provide a manual topic input fallback so users can type a topic before
    // publishers appear or when playing a bag without matching live discovery.
    static const DisplayPlugin*  last_display = nullptr;
    static std::string           last_topic;
    static std::array<char, 256> manual_buf{};
    if (last_display != &display || last_topic != display.topic())
    {
        last_display   = &display;
        last_topic     = display.topic();
        const size_t n = std::min(last_topic.size(), manual_buf.size() - 1);
        std::memcpy(manual_buf.data(), last_topic.data(), n);
        manual_buf[n] = '\0';
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##custom_topic",
                                 "/topic/name (Enter to apply)",
                                 manual_buf.data(),
                                 manual_buf.size(),
                                 ImGuiInputTextFlags_EnterReturnsTrue))
    {
        display.set_topic(manual_buf.data());
        last_topic = display.topic();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Type any topic name and press Enter");
    return !matches.empty();
}

void add_display_instance(const DisplayRegistry&                       registry,
                          const DisplayContext&                        context,
                          std::vector<std::unique_ptr<DisplayPlugin>>& displays,
                          int&                                         selected_index,
                          const std::string&                           type_id,
                          const std::string&                           topic = {})
{
    if (auto display = registry.create(type_id))
    {
        display->set_topic(topic.empty() ? initial_topic(*display, context) : topic);
        if (display->enabled())
            display->on_enable(context);
        displays.push_back(std::move(display));
        selected_index = static_cast<int>(displays.size()) - 1;
    }
}

}   // namespace
#endif

void DisplaysPanel::draw(bool*                                        p_open,
                         const DisplayRegistry&                       registry,
                         const DisplayContext&                        context,
                         std::vector<std::unique_ptr<DisplayPlugin>>& displays)
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;
    if (!ImGui::Begin(title_.c_str(), p_open))
    {
        ImGui::End();
        return;
    }

    if (header_)
        header_();

    if (displays.empty())
    {
        ImGui::TextWrapped("No displays yet. Click Add Display to visualize 3D topics.");
    }

    if (ImGui::Button("Add Display"))
        ImGui::OpenPopup("##add_display_popup");
    same_line_if_fits(button_width("Remove Selected"));
    const bool can_remove =
        selected_index_ >= 0 && selected_index_ < static_cast<int>(displays.size());
    if (ImGui::Button("Remove Selected") && can_remove)
    {
        displays[static_cast<size_t>(selected_index_)]->on_destroy();
        displays.erase(displays.begin() + selected_index_);
        if (selected_index_ >= static_cast<int>(displays.size()))
            selected_index_ = static_cast<int>(displays.size()) - 1;
    }

    if (ImGui::BeginPopup("##add_display_popup"))
    {
        const auto entries = displays_for_topics(registry, context, displays);
        const auto missing = std::ranges::count(entries, -1, &TopicDisplay::shown_by);
        const auto add     = [&](const TopicDisplay& entry)
        {
            add_display_instance(registry,
                                 context,
                                 displays,
                                 selected_index_,
                                 entry.type_id,
                                 entry.type_id == "tf" ? std::string() : entry.topic);
        };
        if (!entries.empty())
        {
            ImGui::TextDisabled("Topics");
            if (missing > 1 && ImGui::Selectable(std::format("Add all ({})", missing).c_str()))
            {
                for (const auto& entry : entries)
                {
                    if (entry.shown_by < 0)
                        add(entry);
                }
            }
            ImGui::Separator();
            for (const auto& entry : entries)
            {
                ImGui::PushID(entry.type_id.c_str());
                if (ImGui::MenuItem(entry.topic.c_str(),
                                    entry.display_name.c_str(),
                                    entry.shown_by >= 0))
                {
                    // One that is shown is selected in the list, not added again.
                    if (entry.shown_by >= 0)
                        selected_index_ = entry.shown_by;
                    else
                        add(entry);
                }
                ImGui::PopID();
            }
            ImGui::Spacing();
        }

        ImGui::TextDisabled("Other displays, no topic yet");
        ImGui::Separator();
        for (const auto& type : registry.list_types())
        {
            if (std::ranges::find(entries, type.type_id, &TopicDisplay::type_id) != entries.end())
                continue;
            const std::string label =
                type.icon.empty() ? type.display_name : type.icon + "  " + type.display_name;
            if (ImGui::Selectable(label.c_str()))
                add_display_instance(registry, context, displays, selected_index_, type.type_id);
        }

        ImGui::EndPopup();
    }

    ImGui::Separator();
    if (!displays.empty()
        && ImGui::BeginTable(
            "##displays_list",
            2,
            ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Resizable))
    {
        ImGui::TableSetupColumn("Display", ImGuiTableColumnFlags_WidthStretch, 2.2f);
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch, 1.0f);

        for (int index = 0; index < static_cast<int>(displays.size()); ++index)
        {
            auto& display = displays[static_cast<size_t>(index)];
            ImGui::TableNextRow();
            ImGui::PushID(index);

            ImGui::TableSetColumnIndex(0);
            bool enabled = display->enabled();
            if (ImGui::Checkbox("##enabled", &enabled))
            {
                if (enabled)
                    display->on_enable(context);
                else
                    display->on_disable();
                display->set_enabled(enabled);
            }

            ImGui::SameLine();
            std::string label = display->display_name();
            if (!display->topic().empty())
                label += " [" + display->topic() + "]";
            if (ImGui::Selectable(label.c_str(), selected_index_ == index))
                selected_index_ = index;
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip("%s", label.c_str());

            ImGui::TableSetColumnIndex(1);
            if (display->status() != DisplayStatus::Disabled)
            {
                const auto& theme = spectra::ui::theme();
                const auto& color = display->status() == DisplayStatus::Error  ? theme.error
                                    : display->status() == DisplayStatus::Warn ? theme.warning
                                                                               : theme.success;
                ImGui::TextColored(spectra::ui::to_imvec4(color),
                                   "%s",
                                   display->status_text().c_str());
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                    ImGui::SetTooltip("%s", display->status_text().c_str());
            }
            else
            {
                ImGui::TextDisabled("Disabled");
            }

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    const bool has_selection =
        selected_index_ >= 0 && selected_index_ < static_cast<int>(displays.size());
    if (has_selection)
    {
        ImGui::Separator();
        auto& selected_display = *displays[static_cast<size_t>(selected_index_)];
        if (!selected_display.compatible_message_types().empty())
        {
            const bool has_selector = draw_topic_selector(selected_display, context);
            if (!has_selector)
                ImGui::TextWrapped("No compatible live or bag topics found yet.");
            ImGui::Separator();
        }
        // Room for the labels right of the fields.
        ImGui::PushItemWidth(-ImGui::GetFontSize() * 9.0f);
        selected_display.draw_inspector_ui();
        ImGui::PopItemWidth();
    }

    ImGui::End();
#else
    (void)p_open;
    (void)registry;
    (void)context;
    (void)displays;
#endif
}

}   // namespace spectra::adapters::ros2
