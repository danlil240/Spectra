#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include <functional>
    #include <string>
    #include <utility>
    #include "ui/theme/icons.hpp"

namespace spectra::ui::shell
{
enum class DockSlot
{
    Center,
    Left,
    Right,
    Bottom,
    Floating
};

struct PanelInfo
{
    std::string id;
    std::string title;
    Icon        icon            = Icon::WindowIcon;
    std::string category        = "General";
    DockSlot    slot            = DockSlot::Floating;
    bool        closable        = true;
    bool        default_visible = false;
    // The user can dock it at any side of the canvas and drag it out of the
    // Spectra window.  Panels of add-ons always can.
    bool movable = false;
    // Least share of the workspace for the panel's side when the panel first
    // appears there; 0 is the usual share of the slot.
    float share = 0.0f;
    // Shorter name for the narrow navigation rail; empty for the title.
    std::string rail_label;
    // Least width there in pixels at UI scale 1, as far as the canvas keeps
    // most of the room; 0 is the usual one.
    float width = 0.0f;
};

class Panel
{
   public:
    explicit Panel(PanelInfo info) : info_(std::move(info)), visible_(info_.default_visible) {}
    virtual ~Panel() = default;

    Panel(const Panel&)            = delete;
    Panel& operator=(const Panel&) = delete;

    const std::string& id() const { return info_.id; }
    const std::string& title() const { return info_.title; }
    const std::string& rail_label() const
    {
        return info_.rail_label.empty() ? info_.title : info_.rail_label;
    }
    Icon               icon() const { return info_.icon; }
    const std::string& category() const { return info_.category; }
    DockSlot           default_slot() const { return info_.slot; }
    bool               closable() const { return info_.closable; }
    float              default_share() const { return info_.share; }
    float              default_width() const { return info_.width; }
    bool               movable() const { return info_.movable; }

    // Docks the panel's window at `slot` (Left, Right or Bottom) with `share`
    // of the workspace when it is next shown, whatever the panel is by default
    // (Spectra's own panels float or have a fixed place).  The user can move it
    // from there.
    void dock_at(DockSlot slot, float share)
    {
        info_.slot  = slot;
        dock_share_ = share;
    }
    // The share of dock_at(); 0 when it was not called.
    float dock_share() const { return dock_share_; }

    bool  visible() const { return visible_; }
    void  set_visible(bool v) { visible_ = v; }
    bool* visible_ptr() { return &visible_; }

    virtual void draw() = 0;

   protected:
    PanelInfo info_;
    bool      visible_    = false;
    float     dock_share_ = 0.0f;
};

class CallbackPanel final : public Panel
{
   public:
    using DrawFn = std::function<void(bool* p_open)>;
    CallbackPanel(PanelInfo info, DrawFn fn) : Panel(std::move(info)), fn_(std::move(fn)) {}
    void draw() override
    {
        if (fn_)
            fn_(closable() ? &visible_ : nullptr);
    }

   private:
    DrawFn fn_;
};
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
