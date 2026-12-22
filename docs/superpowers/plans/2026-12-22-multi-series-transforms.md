# Multi-series transforms Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Combine several series into one, send any transform's output to a new subplot, and make multi-series formulas easy to write.

**Architecture:** `apply_series_transform()` stays the one place that changes a figure. It gains a third mode (`NewSubplot`) and specs that make one named result. Combine and single-result formulas are such specs. The menu, the parameter dialogs and the formula dialog share one remembered output choice.

**Tech Stack:** C++20, Dear ImGui, GoogleTest.

**Spec:** docs/superpowers/specs/2026-12-22-multi-series-transforms-design.md

## Global Constraints

- clang-format 18, 100 columns. Menu labels in Title Case.
- No change to the plugin API or the formula language; registry name "Diff" stays.
- One action is one undo step, by node ID (`edit_structure`).

## Review Focus

- Series that do not overlap in time: gaps, and a message saying so.
- Unnamed, equally named or oddly named series ("x", "pi", "[deg]"): inserted name must resolve to that series.
- Datetime series with a large x offset: matched on absolute time.
- One of the series is long (1M points) or live: the dialog preview must not stall the frame.
- Settings file from an older version with `transform_overwrite: true`: still replaces.

### Task 1: Output to a new subplot, and the setting

**Files:** `src/ui/commands/series_transform.{hpp,cpp}`, `src/ui/settings/settings_store.{hpp,cpp}`, `tests/unit/test_series_transform.cpp`

**Interfaces (produces):**
- `enum class SeriesTransformMode : uint8_t { Copy, Overwrite, NewSubplot }`
- `SeriesTransformSpec::series_name` (non-empty: one result on the first target's samples, with this whole name, added last; Overwrite acts as Copy), `x_label`, `y_label` (for the new subplot)
- `SeriesTransformResult::subplot` (`Axes*`)
- `SettingsData::transform_output` (`SeriesTransformMode`, JSON `transform_output`: "same_plot" | "replace" | "new_subplot")

- [ ] Tests: `NewSubplotHoldsAllResultsAndLeavesTheSource`, `NewSubplotIsOneUndoStep`, `NewSubplotKeepsTheGridColumn`, `NamedResultIsOneSeriesAndNeverReplaces`, `SettingReadsTheOldOverwriteKey`
- [ ] Run, see them fail; implement; `./build/tests/unit_test_series_transform` passes; commit

### Task 2: Combine

**Files:** `src/ui/commands/series_combine.{hpp,cpp}` (new), `src/math/expression_points.{hpp,cpp}`, `CMakeLists.txt`, tests as above

**Interfaces (produces):**
- `std::vector<double> values_at_times(const ExpressionSeriesData& series, std::span<const float> x, double x_offset)`
- `enum class SeriesCombineOp { Sum, Mean, Min, Max, Product, Magnitude, Difference, ReverseDifference, Ratio }`
- `std::vector<CombineMenuEntry> combine_menu_entries(const std::vector<SeriesTransformTarget>&)` with `op, label, tooltip, enabled`
- `bool make_combine_spec(const std::vector<SeriesTransformTarget>&, SeriesCombineOp, SeriesTransformSpec&)`

- [ ] Tests: values of every op; different rates; no overlap leaves gaps; datetime offsets; Difference needs exactly two; result names
- [ ] Fail, implement, pass, commit

### Task 3: Formula dialog logic

**Files:** `src/ui/overlay/custom_transform_dialog.{hpp,cpp}`, `src/math/expression_points.{hpp,cpp}`, tests as above

**Interfaces (produces):**
- `ExpressionPoints::reads_target_y()`, `ExpressionPoints::series_read()` (indices, order of first use)
- Dialog: `gives_one_result()`, `insert_name(size_t k)`, `starters()`, `insert_at_cursor(text)`, `set_cursor(begin, end)`, `preview()`; targets are a set of chosen series; `set_output_binding(get, set)` replaces `set_overwrite_binding`

- [ ] Tests: one result for `speed - accel`; per-series for `y - accel`; insert names resolve for unnamed, duplicate, `x`, `pi`, `[deg]`; insertion in the middle and over a selection; preselect keeps exactly the selected series; preview equals the applied result and is bounded for a long series
- [ ] Fail, implement, pass, commit

### Task 4: Menu, parameter dialogs and the formula dialog's look

**Files:** `src/ui/imgui/imgui_command_bar.cpp`, `imgui_dialogs.cpp`, `imgui_integration.hpp`, `custom_transform_dialog.cpp`, `tests/unit/test_ui_shell_welcome_gpu.cpp`, `docs/plugin_developer_guide.md`, `docs/features.html`, `CHANGELOG.md`

- [ ] Tests: menu has the output choices and Combine, enabled only with two selected; Combine from the menu makes one series; FFT goes below the plot in a multi-column figure
- [ ] Implement, look at screenshots of the menu and the dialog, full test run, commit
