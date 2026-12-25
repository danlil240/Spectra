# CSV X formula Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The CSV column picker makes the X axis from several columns, with a formula or as seconds + fraction.

**Architecture:** `CsvFormula` (new) compiles a formula over the columns with the existing `ExpressionEngine`. `csv_with_x_formula()` appends its result to `CsvData` as one more column, so plotting, sorting and the Data panel need no changes. The binding of a series stores the formula, and the resolver evaluates it again.

**Tech Stack:** C++20, Dear ImGui, GoogleTest.

**Spec:** `docs/superpowers/specs/2026-12-25-csv-x-formula-design.md`

## Global Constraints

- clang-format 18; no warnings with `-Wall -Wextra` (gcc, clang, MSVC); colours from the theme.
- Test first. Builds and test suites through `~/.agents/jobq`; window tests on a private X server.
- The full column is computed when an edit is finished, not on every key (files of 2M rows).

## Review Focus

1. A file read again after a row was added: the Data panel keeps the formula and its X choice.
2. Two columns with one formula name (`a b`, `a-b`): neither name silently takes the wrong one.
3. Headers `col0,col1,col2`: `col1` is the column of that name, not the first one.
4. A layout opened with a file that lacks a column of the formula: it says which one.
5. An empty cell in one of the two columns: a gap, not a wrong time.

---

### Task 1: The computed column

**Files:** Create `src/ui/data/csv_x_formula.{hpp,cpp}`, `tests/unit/test_csv_x_formula.cpp`; modify `CMakeLists.txt`, `tests/CMakeLists.txt`, `src/ui/data/csv_loader.hpp` (`std::string x_formula` in `CsvData`).

**Produces:**
- `std::vector<std::string> csv_formula_names(const CsvData&)`: one per column of the file, what the column list inserts.
- `class CsvFormula { CsvFormula(const CsvData&, const std::string& formula); const std::string& error(); const std::vector<size_t>& columns(); double at(size_t row); std::vector<double> values(); bool is_datetime(); }`
- `CsvData csv_with_x_formula(CsvData, const std::string& formula, const std::string& label, std::string* error)`: unchanged data and `*error` when it does not work.
- `enum class CsvFractionUnit { Seconds, Milliseconds, Microseconds, Nanoseconds }`, `struct CsvSecondsFraction { int seconds, fraction; CsvFractionUnit unit; }`, `std::optional<CsvSecondsFraction> find_seconds_fraction(const CsvData&)`, `CsvFractionUnit guess_fraction_unit(const CsvData&, size_t column)`, `std::string seconds_fraction_formula(const CsvData&, const CsvSecondsFraction&)`.

- [ ] Tests: `sec + nanosec / 1e9` on `1767000000,500000000` is `1767000000.5`; names (`header.stamp.sec`, twins, `col0,col1`, `e`); errors for an unknown name, a text column, no column, `deriv`; an empty cell is NaN; `date + ms / 1e3` is a date; the pair and its unit are found.
- [ ] They fail, implement, they pass, commit.

### Task 2: Plot, save, open, reload

**Files:** Modify `src/core/data_binding.{hpp,cpp}` (`std::string x_formula`, query key `xformula`), `src/ui/data/csv_plot.cpp` (`csv_column_binding`), `src/ui/workspace/binding_resolver.cpp`, `src/ui/overlay/data_editor.cpp`; tests in `test_layout_bindings.cpp`, `test_csv_plot.cpp`.

- [ ] Tests: URI round trip with `?`, `=`, `&`, `#` in the formula; a layout opens with the same x; a missing column is named in the message; `reload_csv` computes it from the new rows; ambiguous dates keep their order.
- [ ] They fail, implement, they pass, commit.

### Task 3: The picker

**Files:** Modify `src/ui/data/csv_picker_model.{hpp,cpp}`, `src/ui/imgui/imgui_dialogs.cpp`, `src/ui/imgui/imgui_integration.hpp`; tests in `test_csv_plot.cpp`.

**Produces:** `enum class CsvXSource { Column, SecondsFraction, Formula }`; in `CsvPickerModel`: `x_source()`, `use_x_formula()`, `use_x_seconds_fraction()`, `set_seconds_fraction()`, `edit_x_formula(std::string)`, `finish_x_formula()`, `x_formula()`, `x_error()`, `x_name()`, `x_at(row)`, `plot_data()`, `plot_x_col()`.

- [ ] Tests: prefilled pair; its columns are deselected and can be selected again; a half-typed name deselects nothing; an error blocks Plot; out of order times offer sorting; the request plots; choosing a column again drops the formula.
- [ ] They fail, implement the model and the rows of the dialog, they pass, commit.

### Task 4: The Data panel

**Files:** Modify `src/ui/data_sidebar/builtin_providers.cpp`, `src/ui/imgui/imgui_dialogs.cpp` (hand over `plot_data()`); tests in `test_data_sidebar.cpp`.

- [ ] Tests: the computed column is listed as x; another column plots against it and counts as plotted; the file read again keeps it.
- [ ] They fail, implement, they pass, commit.

### Task 5: Check and document

- [ ] Window test: the picker with both choices, drawn and plotted. Look at it in the app.
- [ ] `docs/layouts.md`, `docs/getting_started.md`, `CHANGELOG.md`; repository checks; the related test programs and the full suite.
- [ ] Review of the whole branch, fixes, commit.
