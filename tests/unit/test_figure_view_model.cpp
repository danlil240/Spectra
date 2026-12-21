#include <gtest/gtest.h>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <memory>
#include <vector>

#include "ui/commands/undo_manager.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/viewmodel/figure_view_model.hpp"

namespace spectra
{

// ─── Basic Construction ──────────────────────────────────────────────────────

TEST(FigureViewModelTest, DefaultConstruction)
{
    FigureViewModel vm;
    EXPECT_EQ(vm.figure_id(), INVALID_FIGURE_ID);
    EXPECT_EQ(vm.model(), nullptr);
    EXPECT_TRUE(vm.axes_snapshots().empty());
    EXPECT_EQ(vm.selected_series_index(), -1);
    EXPECT_EQ(vm.selected_axes_index(), -1);
    EXPECT_FLOAT_EQ(vm.inspector_scroll_y(), 0.0f);
    EXPECT_FALSE(vm.is_modified());
    EXPECT_TRUE(vm.custom_title().empty());
}

TEST(FigureViewModelTest, ConstructWithIdAndModel)
{
    Figure          fig;
    FigureViewModel vm(42, &fig);
    EXPECT_EQ(vm.figure_id(), 42u);
    EXPECT_EQ(vm.model(), &fig);
}

// ─── Model Binding ───────────────────────────────────────────────────────────

TEST(FigureViewModelTest, SetModel)
{
    FigureViewModel vm;
    EXPECT_EQ(vm.model(), nullptr);

    Figure fig;
    vm.set_model(&fig);
    EXPECT_EQ(vm.model(), &fig);

    vm.set_model(nullptr);
    EXPECT_EQ(vm.model(), nullptr);
}

// ─── Save / Restore Axes State ───────────────────────────────────────────────

TEST(FigureViewModelTest, SaveAxesStateSnapshotsLimits)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlim(-5.0, 5.0);
    ax.ylim(0.0, 100.0);

    FigureViewModel vm(1, &fig);
    vm.save_axes_state();

    ASSERT_EQ(vm.axes_snapshots().size(), 1u);
    EXPECT_DOUBLE_EQ(vm.axes_snapshots()[0].x_limits.min, -5.0);
    EXPECT_DOUBLE_EQ(vm.axes_snapshots()[0].x_limits.max, 5.0);
    EXPECT_DOUBLE_EQ(vm.axes_snapshots()[0].y_limits.min, 0.0);
    EXPECT_DOUBLE_EQ(vm.axes_snapshots()[0].y_limits.max, 100.0);
}

TEST(FigureViewModelTest, RestoreAxesStateAppliesLimits)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlim(-5.0, 5.0);
    ax.ylim(0.0, 100.0);

    FigureViewModel vm(1, &fig);
    vm.save_axes_state();

    // Change limits on the model
    ax.xlim(0.0, 1.0);
    ax.ylim(-1.0, 1.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 0.0);

    // Restore should bring back the original limits
    vm.restore_axes_state();
    EXPECT_DOUBLE_EQ(ax.x_limits().min, -5.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 5.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 100.0);
}

TEST(FigureViewModelTest, SaveWithNoModelIsNoop)
{
    FigureViewModel vm;
    vm.save_axes_state();
    EXPECT_TRUE(vm.axes_snapshots().empty());
}

TEST(FigureViewModelTest, RestoreWithNoModelIsNoop)
{
    FigureViewModel               vm;
    FigureViewModel::AxesSnapshot snap;
    snap.x_limits = {-10.0, 10.0};
    snap.y_limits = {-10.0, 10.0};
    vm.axes_snapshots_mut().push_back(snap);

    // Should not crash
    vm.restore_axes_state();
}

// ─── Multiple Axes ───────────────────────────────────────────────────────────

TEST(FigureViewModelTest, SaveRestoreMultipleAxes)
{
    Figure fig;
    auto&  ax1 = fig.subplot(2, 1, 1);
    auto&  ax2 = fig.subplot(2, 1, 2);
    ax1.xlim(0.0, 10.0);
    ax1.ylim(0.0, 20.0);
    ax2.xlim(-1.0, 1.0);
    ax2.ylim(-2.0, 2.0);

    FigureViewModel vm(1, &fig);
    vm.save_axes_state();

    ASSERT_EQ(vm.axes_snapshots().size(), 2u);

    // Mutate
    ax1.xlim(100.0, 200.0);
    ax2.xlim(100.0, 200.0);

    // Restore
    vm.restore_axes_state();
    EXPECT_DOUBLE_EQ(ax1.x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(ax2.x_limits().min, -1.0);
}

// ─── Backward Compatibility (FigureState alias) ─────────────────────────────

TEST(FigureViewModelTest, FigureStateAliasWorks)
{
    // FigureState is a type alias for FigureViewModel
    FigureState st;
    st.set_custom_title("Test Figure");
    st.set_is_modified(true);
    st.set_selected_series_index(3);

    // Should compile and work as FigureViewModel
    FigureViewModel& vm_ref = st;
    EXPECT_EQ(vm_ref.custom_title(), "Test Figure");
    EXPECT_TRUE(vm_ref.is_modified());
    EXPECT_EQ(vm_ref.selected_series_index(), 3);
}

// ─── Change Notification (Phase 3) ──────────────────────────────────────────

TEST(FigureViewModelTest, ChangeCallbackFiresOnSetters)
{
    FigureViewModel              vm;
    int                          call_count = 0;
    FigureViewModel::ChangeField last_field{};
    vm.set_on_changed(
        [&](FigureViewModel&, FigureViewModel::ChangeField f)
        {
            ++call_count;
            last_field = f;
        });

    vm.set_selected_series_index(5);
    EXPECT_EQ(call_count, 1);
    EXPECT_EQ(last_field, FigureViewModel::ChangeField::SelectedSeriesIndex);

    vm.set_selected_axes_index(2);
    EXPECT_EQ(call_count, 2);
    EXPECT_EQ(last_field, FigureViewModel::ChangeField::SelectedAxesIndex);

    vm.set_inspector_scroll_y(42.0f);
    EXPECT_EQ(call_count, 3);
    EXPECT_EQ(last_field, FigureViewModel::ChangeField::InspectorScrollY);

    vm.set_is_modified(true);
    EXPECT_EQ(call_count, 4);
    EXPECT_EQ(last_field, FigureViewModel::ChangeField::IsModified);

    vm.set_custom_title("Hello");
    EXPECT_EQ(call_count, 5);
    EXPECT_EQ(last_field, FigureViewModel::ChangeField::CustomTitle);
}

TEST(FigureViewModelTest, NoCallbackOnSameValue)
{
    FigureViewModel vm;
    int             call_count = 0;
    vm.set_on_changed([&](FigureViewModel&, FigureViewModel::ChangeField) { ++call_count; });

    vm.set_selected_series_index(-1);   // default is -1 — no change
    EXPECT_EQ(call_count, 0);

    vm.set_is_modified(false);   // default is false
    EXPECT_EQ(call_count, 0);

    vm.set_custom_title("");   // default is empty
    EXPECT_EQ(call_count, 0);
}

TEST(FigureViewModelTest, ZoomCacheAccessors)
{
    FigureViewModel vm;
    EXPECT_FALSE(vm.zoom_cache_valid());

    vm.set_zoom_cache(-100.0f, 100.0f, 5);
    EXPECT_TRUE(vm.zoom_cache_valid());
    EXPECT_FLOAT_EQ(vm.cached_data_min(), -100.0f);
    EXPECT_FLOAT_EQ(vm.cached_data_max(), 100.0f);
    EXPECT_EQ(vm.cached_zoom_series_count(), 5u);

    vm.invalidate_zoom_cache();
    EXPECT_FALSE(vm.zoom_cache_valid());
}

TEST(FigureViewModelTest, HomeCameraRestoresOrientationAndProjection)
{
    Figure  fig;
    Axes3D& ax                  = fig.subplot3d(1, 1, 1);
    ax.camera().azimuth         = 120.0f;
    ax.camera().elevation       = 10.0f;
    ax.camera().projection_mode = Camera::ProjectionMode::Orthographic;

    FigureViewModel vm(1, &fig);
    vm.set_home_camera(&ax, ax.camera());

    // The user orbits, zooms and switches projection.
    ax.camera().azimuth         = -30.0f;
    ax.camera().elevation       = 80.0f;
    ax.camera().distance        = 42.0f;
    ax.camera().projection_mode = Camera::ProjectionMode::Perspective;

    vm.restore_home_camera(ax);
    EXPECT_FLOAT_EQ(ax.camera().azimuth, 120.0f);
    EXPECT_FLOAT_EQ(ax.camera().elevation, 10.0f);
    EXPECT_EQ(ax.camera().projection_mode, Camera::ProjectionMode::Orthographic);
    // Framing is not part of the stored orientation.
    EXPECT_FLOAT_EQ(ax.camera().distance, 42.0f);
}

TEST(FigureViewModelTest, HomeCameraDefaultsToStartOrientation)
{
    Figure      fig;
    Axes3D&     ax       = fig.subplot3d(1, 1, 1);
    const float start_az = ax.camera().azimuth;
    const float start_el = ax.camera().elevation;

    FigureViewModel vm(1, &fig);
    ax.camera().azimuth   = 200.0f;
    ax.camera().elevation = -45.0f;
    vm.restore_home_camera(ax);
    EXPECT_FLOAT_EQ(ax.camera().azimuth, start_az);
    EXPECT_FLOAT_EQ(ax.camera().elevation, start_el);
}

TEST(FigureViewModelTest, HomeLimitAccessor)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlim(0.0, 10.0);
    ax.ylim(-5.0, 5.0);

    FigureViewModel vm(1, &fig);
    Axes*           ax_ptr = fig.axes()[0].get();
    vm.set_home_limit(ax_ptr, {ax_ptr->x_limits(), ax_ptr->y_limits()});

    const auto* lim = vm.home_limits_for(ax_ptr);
    ASSERT_NE(lim, nullptr);
    EXPECT_FLOAT_EQ(lim->x.min, 0.0f);
    EXPECT_FLOAT_EQ(lim->x.max, 10.0f);
    EXPECT_FLOAT_EQ(lim->y.min, -5.0f);
    EXPECT_FLOAT_EQ(lim->y.max, 5.0f);

    vm.forget_home(ax_ptr);
    EXPECT_EQ(vm.home_limits_for(ax_ptr), nullptr);
}

// ─── Per-Figure View State ───────────────────────────────────────────────────

TEST(FigureViewModelTest, DefaultPerFigureViewState)
{
    FigureViewModel vm;
    Figure          fig;
    auto&           ax = fig.subplot(1, 1, 1);
    EXPECT_EQ(vm.home_limits_for(&ax), nullptr);
    EXPECT_FLOAT_EQ(vm.cached_data_min(), 0.0f);
    EXPECT_FLOAT_EQ(vm.cached_data_max(), 0.0f);
    EXPECT_EQ(vm.cached_zoom_series_count(), 0u);
    EXPECT_FALSE(vm.zoom_cache_valid());
}

TEST(FigureViewModelTest, ModelPointerWiredOnConstruction)
{
    Figure          fig;
    FigureViewModel vm(42, &fig);

    EXPECT_EQ(vm.figure_id(), 42u);
    EXPECT_EQ(vm.model(), &fig);

    // set_figure_id / set_model update independently
    vm.set_figure_id(99);
    EXPECT_EQ(vm.figure_id(), 99u);
    EXPECT_EQ(vm.model(), &fig);

    Figure fig2;
    vm.set_model(&fig2);
    EXPECT_EQ(vm.model(), &fig2);
    EXPECT_EQ(vm.figure_id(), 99u);
}

// ─── Undo Integration (Phase 3) ─────────────────────────────────────────────

TEST(FigureViewModelTest, UndoCustomTitle)
{
    UndoManager     undo;
    FigureViewModel vm(1, nullptr);
    vm.set_undo_manager(&undo);

    vm.set_custom_title("Original");
    EXPECT_EQ(vm.custom_title(), "Original");
    EXPECT_TRUE(undo.can_undo());

    vm.set_custom_title("Changed");
    EXPECT_EQ(vm.custom_title(), "Changed");

    undo.undo();
    EXPECT_EQ(vm.custom_title(), "Original");

    undo.redo();
    EXPECT_EQ(vm.custom_title(), "Changed");
}

TEST(FigureViewModelTest, UndoSeriesSelection)
{
    UndoManager     undo;
    FigureViewModel vm(1, nullptr);
    vm.set_undo_manager(&undo);

    vm.set_selected_series_index(3);
    EXPECT_EQ(vm.selected_series_index(), 3);

    vm.set_selected_series_index(7);
    EXPECT_EQ(vm.selected_series_index(), 7);

    undo.undo();
    EXPECT_EQ(vm.selected_series_index(), 3);

    undo.redo();
    EXPECT_EQ(vm.selected_series_index(), 7);
}

TEST(FigureViewModelTest, NoUndoWithoutManager)
{
    FigureViewModel vm(1, nullptr);
    EXPECT_EQ(vm.undo_manager(), nullptr);

    // Setters should still work without undo manager
    vm.set_custom_title("Test");
    EXPECT_EQ(vm.custom_title(), "Test");
}

// The title and selection are the view model's own state: their steps keep
// callbacks, which do nothing once the view model is gone.
TEST(FigureViewModelTest, UndoIsANoOpOnceTheViewModelIsGone)
{
    UndoManager undo;
    auto        vm = std::make_unique<FigureViewModel>(1, nullptr);
    vm->set_undo_manager(&undo);
    vm->set_custom_title("A");
    vm->set_selected_series_index(2);
    vm.reset();
    EXPECT_TRUE(undo.undo());   // runs, touches nothing
    EXPECT_TRUE(undo.undo());
    EXPECT_TRUE(undo.redo());
}

// A series' show / hide and rename, and an axes' limits, through the view
// models of a figure are edits of that figure: undo and redo restore them.
TEST(FigureViewModelTest, DocumentPropertiesUndoAsEdits)
{
    Figure      fig;
    auto&       ax = fig.subplot(1, 1, 1);
    auto&       s  = ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    UndoManager undo;
    s.label("a");
    ax.xlim(0.0, 10.0);
    FigureViewModel vm(1, &fig);
    vm.set_undo_manager(&undo);

    SeriesViewModel& svm = vm.get_or_create_series_vm(&s);
    svm.set_visible(false);
    svm.set_label("b");
    vm.get_or_create_axes_vm(&ax).set_visual_xlim(2.0, 5.0);
    EXPECT_EQ(undo.undo_count(), 3u);

    ASSERT_TRUE(undo.undo());
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 10.0);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(s.label(), "a");
    ASSERT_TRUE(undo.undo());
    EXPECT_TRUE(s.visible());

    ASSERT_TRUE(undo.redo());
    EXPECT_FALSE(s.visible());
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(s.label(), "b");
    ASSERT_TRUE(undo.redo());
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 5.0);
}

// The sub-view-model maps are keyed by instance ID, never reused: a destroyed
// axes' or series' entry can never be picked up by a new object, even one at
// the same address, and no remove_*_vm call is needed to keep it correct.
TEST(FigureViewModelTest, DestroyedObjectsGetFreshViewModels)
{
    FigureViewModel vm(1, nullptr);

    auto  ax1         = std::make_unique<Axes>();
    auto& old_axes_vm = vm.get_or_create_axes_vm(ax1.get());
    old_axes_vm.set_is_hovered(true);
    old_axes_vm.set_scroll_y(7.0f);
    ax1.reset();   // destroyed; no remove_axes_vm call

    auto  ax2         = std::make_unique<Axes>();
    auto& new_axes_vm = vm.get_or_create_axes_vm(ax2.get());
    EXPECT_EQ(new_axes_vm.model(), ax2.get());
    EXPECT_FALSE(new_axes_vm.is_hovered());
    EXPECT_FLOAT_EQ(new_axes_vm.scroll_y(), 0.0f);
    // The same live object still maps to its own view model.
    EXPECT_EQ(&vm.get_or_create_axes_vm(ax2.get()), &new_axes_vm);

    auto  s1            = std::make_unique<Series>();
    auto& old_series_vm = vm.get_or_create_series_vm(s1.get());
    old_series_vm.set_is_selected(true);
    s1.reset();   // destroyed; no remove_series_vm call

    auto  s2            = std::make_unique<Series>();
    auto& new_series_vm = vm.get_or_create_series_vm(s2.get());
    EXPECT_EQ(new_series_vm.model(), s2.get());
    EXPECT_FALSE(new_series_vm.is_selected());
    EXPECT_EQ(&vm.get_or_create_series_vm(s2.get()), &new_series_vm);
}

}   // namespace spectra
