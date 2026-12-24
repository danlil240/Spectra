// field_drag_drop.cpp — FieldDragDrop implementation.

#include "field_drag_drop.hpp"

#include <cstring>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

namespace
{

// Copy a FieldDragPayload into a fixed-size buffer for ImGui's drag payload
// mechanism.  ImGui stores a memcpy of the data we pass in SetDragDropPayload,
// so we use a flat struct with fixed-length char arrays.

constexpr size_t PATH_MAX_LEN  = 256;
constexpr size_t TYPE_MAX_LEN  = 128;
constexpr size_t LABEL_MAX_LEN = 320;

struct RawPayload
{
    char topic_name[PATH_MAX_LEN]{};
    char field_path[PATH_MAX_LEN]{};
    char type_name[TYPE_MAX_LEN]{};
    char label[LABEL_MAX_LEN]{};
};

RawPayload to_raw(const FieldDragPayload& p)
{
    RawPayload raw{};
    auto       safe_copy = [](char* dst, size_t n, const std::string& src)
    {
        size_t len = src.size() < n - 1 ? src.size() : n - 1;
        src.copy(dst, len);
        dst[len] = '\0';
    };
    safe_copy(raw.topic_name, PATH_MAX_LEN, p.topic_name);
    safe_copy(raw.field_path, PATH_MAX_LEN, p.field_path);
    safe_copy(raw.type_name, TYPE_MAX_LEN, p.type_name);
    safe_copy(raw.label, LABEL_MAX_LEN, p.label);
    return raw;
}

FieldDragPayload from_raw(const RawPayload& raw)
{
    FieldDragPayload p;
    p.topic_name = raw.topic_name;
    p.field_path = raw.field_path;
    p.type_name  = raw.type_name;
    p.label      = raw.label;
    return p;
}

}   // anonymous namespace

std::vector<unsigned char> FieldDragDrop::encode_payload(const FieldDragPayload& payload)
{
    const RawPayload           raw = to_raw(payload);
    std::vector<unsigned char> bytes(sizeof(raw));
    std::memcpy(bytes.data(), &raw, sizeof(raw));
    return bytes;
}

bool FieldDragDrop::parse_payload_bytes(const void* data, size_t size, FieldDragPayload& out)
{
    if (!data || size < sizeof(RawPayload))
        return false;
    RawPayload raw;
    std::memcpy(&raw, data, sizeof(raw));
    // Terminated whatever the sender put there.
    raw.topic_name[PATH_MAX_LEN - 1] = '\0';
    raw.field_path[PATH_MAX_LEN - 1] = '\0';
    raw.type_name[TYPE_MAX_LEN - 1]  = '\0';
    raw.label[LABEL_MAX_LEN - 1]     = '\0';
    out                              = from_raw(raw);
    return out.valid();
}

// ---------------------------------------------------------------------------
// FieldDragDrop::begin_drag_source
// ---------------------------------------------------------------------------

bool FieldDragDrop::begin_drag_source(const FieldDragPayload& payload)
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return false;
    if (!ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
        return false;

    RawPayload raw = to_raw(payload);
    ImGui::SetDragDropPayload(DRAG_TYPE, &raw, sizeof(raw));

    // Tooltip shown while dragging.
    const std::string& lbl =
        payload.label.empty() ? FieldDragPayload::make_label(payload.topic_name, payload.field_path)
                              : payload.label;

    ImGui::TextUnformatted("Plot:");
    ImGui::SameLine();
    ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().accent), "%s", lbl.c_str());

    ImGui::EndDragDropSource();
    return true;
#else
    (void)payload;
    return false;
#endif
}

// ---------------------------------------------------------------------------
// FieldDragDrop::show_context_menu
// ---------------------------------------------------------------------------

void FieldDragDrop::draw_context_menu_items(const FieldDragPayload& payload)
{
#ifdef SPECTRA_USE_IMGUI
    const std::string& lbl =
        payload.label.empty() ? FieldDragPayload::make_label(payload.topic_name, payload.field_path)
                              : payload.label;

    // Header — non-interactive label showing what will be plotted.
    ImGui::TextDisabled("Plot: %s", lbl.c_str());
    ImGui::Separator();

    if (ImGui::MenuItem("Plot in current axes"))
    {
        pending_         = true;
        pending_payload_ = payload;
        pending_target_  = PlotTarget::CurrentAxes;
    }

    if (ImGui::MenuItem("Plot in new subplot"))
    {
        pending_         = true;
        pending_payload_ = payload;
        pending_target_  = PlotTarget::NewSubplot;
    }
#else
    (void)payload;
#endif
}

void FieldDragDrop::show_context_menu(const FieldDragPayload& payload, const char* popup_id)
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;
    if (!ImGui::BeginPopupContextItem(popup_id))
        return;

    draw_context_menu_items(payload);
    ImGui::EndPopup();
#else
    (void)payload;
    (void)popup_id;
#endif
}

// ---------------------------------------------------------------------------
// FieldDragDrop::consume_pending_request
// ---------------------------------------------------------------------------

bool FieldDragDrop::consume_pending_request(FieldDragPayload& payload_out, PlotTarget& target_out)
{
    if (!pending_)
        return false;

    payload_out = pending_payload_;
    target_out  = pending_target_;
    pending_    = false;
    return true;
}

}   // namespace spectra::adapters::ros2
