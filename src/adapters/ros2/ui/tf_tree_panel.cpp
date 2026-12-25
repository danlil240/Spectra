// tf_tree_panel.cpp — TF transform tree viewer implementation

#include "ui/tf_tree_panel.hpp"

#include "ui/floating_window_placement.hpp"
#include "ui/toolbar_wrap.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <unordered_map>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

TfTreePanel::TfTreePanel()
    : owned_listener_(std::make_unique<TfListener>()), listener_(owned_listener_.get())
{
}

TfTreePanel::TfTreePanel(TfListener& shared) : listener_(&shared) {}

TfTreePanel::~TfTreePanel()
{
    stop();
}

#ifdef SPECTRA_USE_ROS2
void TfTreePanel::set_node(rclcpp::Node::SharedPtr node)
{
    if (owned_listener_)
        owned_listener_->set_node(std::move(node));
}
#endif

void TfTreePanel::start()
{
    if (owned_listener_)
        owned_listener_->start();
}

void TfTreePanel::stop()
{
    if (owned_listener_)
        owned_listener_->stop();
}

void TfTreePanel::set_stale_threshold_ms(uint64_t ms)
{
    buffer().set_stale_threshold_ms(ms);
}

uint64_t TfTreePanel::stale_threshold_ms() const
{
    return buffer().stale_threshold_ms();
}

void TfTreePanel::set_hz_window_ms(uint64_t ms)
{
    buffer().set_hz_window_ms(ms);
}

uint64_t TfTreePanel::hz_window_ms() const
{
    return buffer().hz_window_ms();
}

void TfTreePanel::set_title(const std::string& title)
{
    title_ = title;
}

const std::string& TfTreePanel::title() const
{
    return title_;
}

TfTreeSnapshot TfTreePanel::snapshot() const
{
    return buffer().snapshot();
}

size_t TfTreePanel::frame_count() const
{
    return buffer().frame_count();
}

bool TfTreePanel::has_frame(const std::string& frame_id) const
{
    return buffer().has_frame(frame_id);
}

TransformResult TfTreePanel::lookup_transform(const std::string& source_frame,
                                              const std::string& target_frame) const
{
    return buffer().lookup_transform(source_frame, target_frame);
}

bool TfTreePanel::can_transform(const std::string& source_frame,
                                const std::string& target_frame) const
{
    return buffer().can_transform(source_frame, target_frame);
}

std::unordered_set<std::string> visible_tf_frames(const TfTreeSnapshot& snapshot,
                                                  const std::string&    filter,
                                                  bool                  show_static,
                                                  bool                  show_dynamic)
{
    const auto lowercase = [](std::string text)
    {
        std::transform(text.begin(),
                       text.end(),
                       text.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };

    std::unordered_map<std::string, const TfFrameStats*> by_name;
    for (const auto& frame : snapshot.frames)
        by_name.emplace(frame.frame_id, &frame);

    const std::string               needle = lowercase(filter);
    std::unordered_set<std::string> visible;
    for (const auto& frame : snapshot.frames)
    {
        if (frame.is_static ? !show_static : !show_dynamic)
            continue;
        if (!needle.empty() && lowercase(frame.frame_id).find(needle) == std::string::npos
            && lowercase(frame.parent_frame_id).find(needle) == std::string::npos)
            continue;

        // Add the frame and what is above it; stop at a frame already listed
        // (its ancestors are too), which also ends a loop in broken TF data.
        std::string name = frame.frame_id;
        while (!name.empty() && visible.insert(name).second)
        {
            const auto it = by_name.find(name);
            if (it == by_name.end())
                break;
            name = it->second->parent_frame_id;
        }
    }
    return visible;
}

void TfTreePanel::inject_transform(const TransformStamp& ts)
{
    buffer().inject_transform(ts);
}

void TfTreePanel::clear()
{
    listener_->clear();
}

void TfTreePanel::set_select_callback(FrameSelectCallback cb)
{
    std::lock_guard<std::mutex> lock(callback_mutex_);
    select_cb_ = std::move(cb);
}

#ifdef SPECTRA_USE_IMGUI
namespace
{
// Takes what it draws out of `visible`: a frame is listed once, which also ends a loop.
void draw_tree_node(const std::string&                      frame_id,
                    const TfTreeSnapshot&                   snapshot,
                    std::unordered_set<std::string>&        visible,
                    std::string&                            selected_frame,
                    const TfTreePanel::FrameSelectCallback& callback)
{
    const TfFrameStats* stats = nullptr;
    for (const auto& frame : snapshot.frames)
    {
        if (frame.frame_id == frame_id)
        {
            stats = &frame;
            break;
        }
    }

    if (!stats || visible.erase(frame_id) == 0)
        return;

    const auto children_it = snapshot.children.find(frame_id);
    const bool has_children =
        children_it != snapshot.children.end() && !children_it->second.empty();

    ImGuiTreeNodeFlags flags = has_children
                                   ? ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow
                                   : ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (selected_frame == frame_id)
        flags |= ImGuiTreeNodeFlags_Selected;

    // The name is marked too: in a narrow panel what stands behind it is out of sight.
    const bool refused = !stats->refused.empty();
    if (refused)
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().error));
    const bool opened = ImGui::TreeNodeEx(frame_id.c_str(), flags, "%s", frame_id.c_str());
    if (refused)
    {
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s: refused, the last good transform stays", stats->refused.c_str());
    }
    if (ImGui::IsItemClicked())
    {
        selected_frame = frame_id;
        if (callback)
            callback(frame_id);
    }

    // A root has no transform of its own, so no rate.
    if (stats->is_static)
    {
        ImGui::SameLine();
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().success), "[S]");
    }
    else if (stats->ever_received)
    {
        ImGui::SameLine();
        if (stats->hz > 0.0)
            ImGui::Text("%.1f Hz", stats->hz);
        else
            ImGui::TextDisabled("0 Hz");
    }

    if (stats->stale)
    {
        ImGui::SameLine();
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning), "STALE");
    }
    if (refused)
    {
        ImGui::SameLine();
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error),
                           "%s",
                           stats->refused.c_str());
    }

    if (has_children && opened)
    {
        for (const auto& child : children_it->second)
            draw_tree_node(child, snapshot, visible, selected_frame, callback);
        ImGui::TreePop();
    }
}
}   // namespace

void TfTreePanel::draw_inline()
{
    if (!ImGui::GetCurrentContext())
        return;

    const TfTreeSnapshot snapshot = buffer().snapshot();

    ImGui::PushItemWidth(180.0f);
    ImGui::InputTextWithHint("##tf_filter", "Filter frames...", filter_buf_, sizeof(filter_buf_));
    ImGui::PopItemWidth();
    same_line_if_fits(checkbox_width("Static"));
    ImGui::Checkbox("Static", &show_static_);
    same_line_if_fits(checkbox_width("Dynamic"));
    ImGui::Checkbox("Dynamic", &show_dynamic_);
    same_line_if_fits(button_width("Clear"));
    if (ImGui::Button("Clear##tf_tree"))
        clear();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Forget all frames; those still published come back");

    ImGui::TextWrapped("%u frames | %u static | %u dynamic | %u stale",
                       snapshot.total_frames,
                       snapshot.static_frames,
                       snapshot.dynamic_frames,
                       snapshot.stale_frames);
    ImGui::Separator();

    FrameSelectCallback callback;
    {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        callback = select_cb_;
    }

    auto visible = visible_tf_frames(snapshot, filter_buf_, show_static_, show_dynamic_);
    ImGui::BeginChild("##tf_tree_scroll",
                      ImVec2(0.0f, ImGui::GetContentRegionAvail().y * 0.55f),
                      0);
    if (snapshot.frames.empty())
    {
        ImGui::TextDisabled("No TF frames received yet.");
    }
    // First, so that a loop is seen without scrolling.
    for (const auto& loop : snapshot.loops)
    {
        std::string names;
        for (const auto& frame : loop)
            names += frame + " -> ";
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().warning));
        ImGui::TextWrapped("Loop in the TF tree: %s%s", names.c_str(), loop.front().c_str());
        ImGui::PopStyleColor();
        draw_tree_node(loop.front(), snapshot, visible, selected_frame_, callback);
    }
    for (const auto& root : snapshot.roots)
        draw_tree_node(root, snapshot, visible, selected_frame_, callback);
    ImGui::EndChild();

    ImGui::Separator();
    if (!selected_frame_.empty())
    {
        for (const auto& frame : snapshot.frames)
        {
            if (frame.frame_id != selected_frame_)
                continue;

            ImGui::Text("Selected: %s", frame.frame_id.c_str());
            ImGui::Text("Parent: %s",
                        frame.parent_frame_id.empty() ? "(root)" : frame.parent_frame_id.c_str());
            if (frame.ever_received)
                ImGui::Text("Type: %s", frame.is_static ? "static" : "dynamic");
            if (frame.ever_received)
            {
                ImGui::Text("Age: %llu ms", static_cast<unsigned long long>(frame.age_ms));
                ImGui::Text("Translation: (%.3f, %.3f, %.3f)",
                            frame.last_transform.tx,
                            frame.last_transform.ty,
                            frame.last_transform.tz);
                ImGui::Text("Quaternion: (%.3f, %.3f, %.3f, %.3f)",
                            frame.last_transform.qx,
                            frame.last_transform.qy,
                            frame.last_transform.qz,
                            frame.last_transform.qw);
            }
            break;
        }
        ImGui::Separator();
    }

    if (ImGui::CollapsingHeader("Transform Lookup"))
    {
        ImGui::InputText("Source##tf_lookup", lookup_source_buf_, sizeof(lookup_source_buf_));
        ImGui::InputText("Target##tf_lookup", lookup_target_buf_, sizeof(lookup_target_buf_));
        if (ImGui::Button("Lookup"))
        {
            lookup_source_ = lookup_source_buf_;
            lookup_target_ = lookup_target_buf_;
        }

        if (!lookup_source_.empty() && !lookup_target_.empty())
        {
            const TransformResult result =
                buffer().lookup_transform(lookup_source_, lookup_target_);
            if (result.ok)
            {
                ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().success), "OK");
                ImGui::Text("Translation: (%.3f, %.3f, %.3f)", result.tx, result.ty, result.tz);
                ImGui::Text("Euler: roll %.1f pitch %.1f yaw %.1f",
                            result.roll_deg,
                            result.pitch_deg,
                            result.yaw_deg);
            }
            else
            {
                ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error),
                                   "%s",
                                   result.error.c_str());
            }
        }
    }
}

void TfTreePanel::draw(bool* p_open)
{
    if (!ImGui::GetCurrentContext())
        return;
    const bool open = ImGui::Begin(title_.c_str(), p_open);
    // Opened from View > TF Tree it floats: give it room for the tree and the lookup
    // section instead of the two rows ImGui's default size shows (QA S7-36).
    const ImVec2 first_size(520.0f, 620.0f);
    place_new_floating_window(first_size);
    if (!first_sized_ && ImGui::IsWindowAppearing() && !ImGui::IsWindowDocked())
    {
        const ImVec2 size = ImGui::GetWindowSize();
        if (size.x < first_size.x || size.y < first_size.y)
            ImGui::SetWindowSize(
                ImVec2(std::max(size.x, first_size.x), std::max(size.y, first_size.y)));
        first_sized_ = true;
    }
    if (!open)
    {
        ImGui::End();
        return;
    }
    draw_inline();
    ImGui::End();
}

#else

void TfTreePanel::draw_inline() {}
void TfTreePanel::draw(bool*) {}

#endif

}   // namespace spectra::adapters::ros2
