#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include <array>
    #include <optional>
    #include <spectra/figure.hpp>
    #include <string>
    #include <unordered_map>
    #include <vector>

    #include "ui/shell/panel.hpp"

struct ImGuiDockNode;
struct ImGuiWindow;
struct ImGuiWindowClass;

namespace spectra::ui::shell
{
// The side of `workspace` a panel docks at when it is dropped with the pointer at
// (x, y); none away from the edges.  Beyond the edge counts too: the pointer
// passes the nav rail on its way out.
std::optional<DockSlot> edge_zone(float x, float y, const Rect& workspace, float scale);

// The part of `workspace` a panel takes at `slot` with `share` of it.
Rect side_rect(DockSlot slot, float share, const Rect& workspace);

// Share of a workspace of this size for a side that asks for `ratio` of it: wide
// enough for a panel's content (`width` pixels at scale 1, 0 = the usual), and
// never most of the window.
float comfortable_share(DockSlot    slot,
                        float       ratio,
                        const Rect& workspace,
                        float       scale,
                        float       width = 0.0f);

// How panels are docked, dragged out and brought back.  One per Spectra window.
//
// A panel dragged near a side of the canvas shows the place it would take there;
// dropped on the header of another panel it becomes a tab of it; dropped anywhere
// else it floats, inside or outside the Spectra window.
class PanelDocking
{
   public:
    // The header and frame of floating panels, which Dear ImGui draws in
    // ImGui::NewFrame(): keep one alive around that call.
    class HostStyle
    {
       public:
        HostStyle();
        ~HostStyle();
        HostStyle(const HostStyle&)            = delete;
        HostStyle& operator=(const HostStyle&) = delete;

       private:
        float                rounding_;
        float                border_;
        std::array<float, 8> title_{};
    };

    // Panels dock with each other and with the canvas, dialogs with neither.
    static ImGuiWindowClass window_class();

    // Before and after ImGui::DockSpace(), inside its window.
    void before_dock_space(unsigned int dockspace_id, const Rect& workspace);
    void after_dock_space();

    // Once a frame: how many panels are shown.  When one opens or closes, the
    // others and the canvas take its place over the next frames.
    void panels_shown(int count);

    // Docks the panel's window with the next dock space.
    void dock(const std::string& title, DockSlot slot, float share);
    // Gives the panel an OS window, or a floating one where that is not possible.
    void undock(const std::string& title);
    // Takes every side away with the next dock space: the next dock() makes it
    // anew, as large as at first.
    void reset();
    bool is_docked(const std::string& title) const;
    // The side of the canvas where the panel is docked.
    std::optional<DockSlot> side_of(const std::string& title) const;

    // True while a panel moves to its new place: that takes a few frames, also
    // for what is drawn beside it.  Do not go idle.
    bool settling() const;

    // Around the panel's own drawing.
    void before_panel() const;
    // True when the user chose Close in the menu of its header.
    [[nodiscard]] bool after_panel(Panel& panel);

   private:
    struct Request
    {
        std::string title;
        DockSlot    slot;
        float       share;
    };
    struct Size
    {
        float w = 0.0f;
        float h = 0.0f;
    };
    // The panels of a docked header when the mouse button went down on it.
    struct Pressed
    {
        std::vector<std::string> titles;
        DockSlot                 slot   = DockSlot::Left;
        float                    share  = 0.0f;
        unsigned int             header = 0;   // the node, pressed beside its tabs
    };

    unsigned int side_node(DockSlot slot, float share);
    // `share` of the workspace, as a part of the canvas, which is what is split.
    float canvas_share(DockSlot slot, float share) const;
    void  remember_press(const ImGuiWindow& window);
    // The part beside the canvas that has the window's node in it.
    const ImGuiDockNode* part_of(const ImGuiWindow& window) const;
    void                 settle();
    void                 track_drag();
    bool                 header_actions(Panel& panel, ImGuiWindow* window);
    Size                 floating_size(const ImGuiWindow& window) const;

    unsigned int                          dockspace_id_ = 0;
    Rect                                  workspace_{};
    Rect                                  canvas_{};   // the part without panels
    std::vector<Request>                  requests_;
    std::array<unsigned int, 3>           sides_{};   // nodes: left, right, bottom
    std::unordered_map<std::string, Size> floating_sizes_;
    int                                   settled_at_ = 0;   // ImGui frame
    int                                   shown_      = 0;
    bool                                  reset_      = false;
    Pressed                               pressed_;

    // The panel that is dragged, and where it would dock.
    unsigned int            dragged_ = 0;
    std::optional<DockSlot> zone_;
    float                   zone_shown_ = 0.0f;   // 0..1
};
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
