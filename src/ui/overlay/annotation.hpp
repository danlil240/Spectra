#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <functional>
    #include <optional>
    #include <spectra/color.hpp>
    #include <spectra/series.hpp>
    #include <string>
    #include <vector>

    #include "axis_mapping.hpp"
    #include "core/live_objects.hpp"

struct ImDrawList;
struct ImFont;

namespace spectra::ui
{
class ThemeManager;
}   // namespace spectra::ui

namespace spectra
{

class Axes;

// A persistent text annotation pinned to a data coordinate on the plot.
struct Annotation
{
    double              data_x = 0.0;            // Data-space X coordinate (anchor point)
    double              data_y = 0.0;            // Data-space Y coordinate (anchor point)
    std::string         text;                    // User-entered annotation text
    Color               color = colors::white;   // Accent color (left bar)
    Color               text_color{0.0f, 0.0f, 0.0f, 0.0f};   // a==0 -> use theme text_primary
    AxesRef<const Axes> axes;                                 // Owning axes (for multi-subplot)
    float               offset_x = 0.0f;     // Screen-space drag offset from anchor (px)
    float               offset_y = -40.0f;   // Default: above the anchor point
    bool                editing  = false;    // True while inline text editing is active
};

// Manages a collection of text annotations on the plot canvas.
// Annotations are placed in Annotate tool mode by clicking on the plot,
// entering text via an inline ImGui input, and persist across pan/zoom.
class AnnotationManager
{
   public:
    AnnotationManager() = default;

    // Set fonts for annotation rendering
    void set_fonts(ImFont* body, ImFont* heading);
    void set_theme_manager(ui::ThemeManager* tm) { theme_mgr_ = tm; }

    // Add a new annotation at the given data coordinates.
    // Returns the index of the newly created annotation.
    size_t add(double data_x, double data_y, const Axes* axes);

    // Insert a previously captured annotation at index (clamped to end) for Undo.
    void insert(size_t index, Annotation ann);

    // Begin inline editing on an existing annotation (populates edit buffer).
    void begin_edit(size_t index);

    // Remove an annotation by index.
    void remove(size_t index);

    // Remove all annotations belonging to the given axes.
    void remove_for_axes(const Axes* axes);
    // Drop annotations whose axes no longer exists.
    void prune();

    // Clear all annotations.
    void clear();

    // End the text entry with @p text; an empty one removes the annotation.
    void commit_edit(const std::string& text);
    // End it with what was typed so far.
    void commit_edit() { commit_edit(std::string(edit_buf_)); }

    // Called when a text entry changed something: the annotation at @p index
    // before (none: it is new) and after (none: it was removed).
    using EditedCallback = std::function<void(size_t                           index,
                                              const std::optional<Annotation>& before,
                                              const std::optional<Annotation>& after)>;
    void set_on_edited(EditedCallback cb) { on_edited_ = std::move(cb); }

    // Cancel any active editing (Esc).
    void cancel_editing();

    // Draw all annotations. Converts data coords to screen coords through @p map
    // (viewport, limits and axis scales of the owning axes).
    // When filter_axes is non-null, only annotations belonging to that axes are drawn.
    // When dl is non-null, draws into the given draw list instead of GetForegroundDrawList().
    void draw(const AxisMapping& map,
              float              opacity     = 1.0f,
              const Axes*        filter_axes = nullptr,
              ImDrawList*        dl          = nullptr);

    // Hit-test: returns index of annotation near screen position, or -1.
    // When filter_axes is non-null, only annotations belonging to that axes are tested.
    int hit_test(float              screen_x,
                 float              screen_y,
                 const AxisMapping& map,
                 float              radius_px   = 10.0f,
                 const Axes*        filter_axes = nullptr) const;

    // Begin dragging annotation at the given index.
    void begin_drag(size_t index, float screen_x, float screen_y);

    // Update drag position.
    void update_drag(float screen_x, float screen_y);

    // End drag.
    void end_drag();

    // Abort the drag: the annotation goes back to where the drag started.
    void cancel_drag();

    // Is a drag currently in progress?
    bool is_dragging() const { return drag_active_; }

    // The annotation being dragged, nullptr when none.
    const Annotation* dragged() const
    {
        return drag_active_ && drag_index_ < annotations_.size() ? &annotations_[drag_index_]
                                                                 : nullptr;
    }

    // Check if any annotation is currently being edited.
    bool is_editing() const;

    const std::vector<Annotation>& annotations() const { return annotations_; }
    std::vector<Annotation>&       annotations_mut() { return annotations_; }
    size_t                         count() const { return annotations_.size(); }

   private:
    std::vector<Annotation> annotations_;

    // Fonts (not owned)
    ImFont* font_body_    = nullptr;
    ImFont* font_heading_ = nullptr;

    ui::ThemeManager* theme_mgr_ = nullptr;

    // Drag state
    bool   drag_active_         = false;
    size_t drag_index_          = 0;
    float  drag_start_mouse_x_  = 0.0f;
    float  drag_start_mouse_y_  = 0.0f;
    float  drag_start_offset_x_ = 0.0f;
    float  drag_start_offset_y_ = 0.0f;

    // Erases the annotations @p gone picks, keeping the drag on the one it
    // holds (its index moves down); a drag whose annotation goes ends.
    template <typename Pred>
    void erase_keeping_drag(Pred gone);

    // Inline edit buffer
    char        edit_buf_[512] = {};
    std::string edit_original_text_;
    bool        edit_just_opened_ = false;

    std::optional<Annotation> edit_before_;   // none while a new one gets its text
    EditedCallback            on_edited_;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
