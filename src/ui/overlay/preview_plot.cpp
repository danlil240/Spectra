#ifdef SPECTRA_USE_IMGUI

    #include "ui/overlay/preview_plot.hpp"

    #include <algorithm>
    #include <cfloat>
    #include <cmath>
    #include <imgui_internal.h>
    #include <limits>

    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra::ui
{

namespace
{

struct Range
{
    double lo = std::numeric_limits<double>::infinity();
    double hi = -std::numeric_limits<double>::infinity();

    void add(std::span<const double> values)
    {
        for (double v : values)
            if (std::isfinite(v))
            {
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
    }
    // 0 at the lower end, 1 at the upper; 0.5 when they are the same.
    [[nodiscard]] float at(double v) const
    {
        return hi > lo ? static_cast<float>((v - lo) / (hi - lo)) : 0.5f;
    }
};

// Turns samples into the points of a line, a few for each column of pixels.
class ColumnLine
{
   public:
    ColumnLine(ImDrawList* dl, ImU32 color, float width) : dl_(dl), color_(color), width_(width) {}

    void add(float x, float y)
    {
        x = std::floor(x);
        if (!any_ || x != x_)
        {
            end_column();
            x_   = x;
            low_ = high_ = y;
            any_         = true;
        }
        low_  = std::min(low_, y);
        high_ = std::max(high_, y);
        last_ = y;
    }

    void end()
    {
        end_column();
        if (points_.size() == 1)
            dl_->AddCircleFilled(points_[0], width_, color_);
        else if (points_.size() > 1)
            dl_->AddPolyline(points_.data(), static_cast<int>(points_.size()), color_, 0, width_);
        points_.clear();
    }

   private:
    void end_column()
    {
        if (!any_)
            return;
        // Ends on the side of the last sample, so that a slope stays a slope.
        const bool down = last_ * 2.0f >= low_ + high_;
        points_.emplace_back(x_, down ? low_ : high_);
        if (high_ > low_)
            points_.emplace_back(x_, down ? high_ : low_);
        any_ = false;
    }

    ImDrawList*         dl_;
    ImU32               color_;
    float               width_;
    std::vector<ImVec2> points_;
    bool                any_  = false;
    float               x_    = 0.0f;
    float               low_  = 0.0f;
    float               high_ = 0.0f;
    float               last_ = 0.0f;
};

}   // namespace

void draw_preview_plot(ImVec2 size, std::span<const PreviewCurve> curves)
{
    const float  s   = overlay_scale();
    const float  pad = 8.0f * s;
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + size.x, min.y + size.y);
    ImGui::Dummy(size);
    if (!ImGui::IsItemVisible())
        return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(min, max, to_imu32(theme().bg_primary, 1.0f), tokens::RADIUS_SM * s);

    Range across;
    Range up;
    for (const PreviewCurve& c : curves)
    {
        across.add(c.x);
        if (!c.own_scale)
            up.add(c.y);
    }
    dl->PushClipRect(min, max, true);
    for (const PreviewCurve& c : curves)
    {
        Range height = up;
        if (c.own_scale)
        {
            height = {};
            height.add(c.y);
        }
        ColumnLine line(dl, c.color, c.width * s);
        float      dot_x = -1.0f;
        float      dot_y = -1.0f;
        for (std::size_t i = 0; i < std::min(c.x.size(), c.y.size()); ++i)
        {
            if (!std::isfinite(c.x[i]) || !std::isfinite(c.y[i]))
            {
                line.end();
                continue;
            }
            const float x = min.x + pad + (size.x - 2.0f * pad) * across.at(c.x[i]);
            const float y = max.y - pad - (size.y - 2.0f * pad) * height.at(c.y[i]);
            if (!c.dots)
                line.add(x, y);
            else if (std::abs(x - dot_x) >= 1.0f || std::abs(y - dot_y) >= 1.0f)
            {
                // One of those that would be on the same pixel.
                const float r = c.width * s;
                dl->AddRectFilled(ImVec2(x - r, y - r), ImVec2(x + r, y + r), c.color, r);
                dot_x = x;
                dot_y = y;
            }
        }
        line.end();
    }
    dl->PopClipRect();
}

void begin_dialog_body(const char* id)
{
    // This part has its height a frame after the window has measured it.  A new window is
    // shown when that is known, in the middle; one that grows does not go off the screen.
    ImGuiWindow* window  = ImGui::GetCurrentWindow();
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    int&         placing = *window->StateStorage.GetIntRef(ImHashStr("##placing"));
    float&       height  = *window->StateStorage.GetFloatRef(ImHashStr("##height"));
    if (window->Appearing)
    {
        placing = 3;
        if (window->HiddenFramesCannotSkipItems > 0)
            window->HiddenFramesCannotSkipItems = 3;
    }
    if (placing > 0)
    {
        --placing;
        window->SetWindowPosVal   = ImVec2(display.x * 0.5f, display.y * 0.5f);
        window->SetWindowPosPivot = ImVec2(0.5f, 0.5f);
    }
    else if (window->Size.y > height && window->Pos.y + window->Size.y > 0.98f * display.y)
    {
        window->SetWindowPosVal   = ImVec2(window->Pos.x, 0.98f * display.y);
        window->SetWindowPosPivot = ImVec2(0.0f, 1.0f);
    }
    height = window->Size.y;

    const float  s     = overlay_scale();
    const auto&  style = ImGui::GetStyle();
    const ImVec2 edge(6.0f * s, 4.0f * s);   // for the frame around a control that has the keys
    const float  below =
        2.0f * style.ItemSpacing.y + ImGui::GetFrameHeight() + style.WindowPadding.y;
    const float most = 0.96f * display.y - ImGui::GetCursorPosY() - below - 2.0f * s;
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f),
                                        ImVec2(FLT_MAX, std::max(most, 60.0f * s)));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() - edge.x);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, edge);
    ImGui::BeginChild(id,
                      ImVec2(ImGui::GetContentRegionAvail().x + edge.x, 0.0f),
                      ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened
                          | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
}

void end_dialog_body()
{
    ImGui::EndChild();
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
