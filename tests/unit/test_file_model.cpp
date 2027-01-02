// test_file_model.cpp — File menu model: workspace documents (Save / Save As /
// Open), unsaved-changes tracking, the close prompt, autosave and recovery,
// toasts, CSV export and the File menu / shortcut wiring.

#include <gtest/gtest.h>

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <atomic>
    #include <chrono>
    #include <cstdlib>
    #include <filesystem>
    #include <fstream>
    #include <functional>
    #include <iterator>
    #include <memory>
    #include <optional>
    #include <semaphore>
    #include <spectra/annotation.hpp>
    #include <spectra/axes.hpp>
    #include <spectra/axes3d.hpp>
    #include <spectra/camera.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/figure_registry.hpp>
    #include <spectra/series.hpp>
    #include <spectra/series3d.hpp>
    #include <spectra/series_shapes.hpp>
    #include <spectra/series_shapes3d.hpp>
    #include <sstream>
    #include <string>
    #include <thread>
    #include <vector>

    #include "io/logs/log_reader_registry.hpp"
    #include "render/backend.hpp"
    #include "render/renderer.hpp"
    #include "ui/app/commands/command_groups.hpp"
    #include "ui/app/csv_follow_host.hpp"
    #include "ui/data/axis_link_state.hpp"
    #include "ui/app/session_runtime.hpp"
    #include "ui/app/stdin_spool.hpp"
    #include "ui/data_sidebar/builtin_providers.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/docking/dock_arrange.hpp"
    #include "ui/app/window_runtime.hpp"
    #include "ui/app/window_ui_context.hpp"
    #include "ui/app/window_ui_context_builder.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/ops_undo.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/data/clipboard_export.hpp"
    #include "ui/data/csv_plot.hpp"
    #include "ui/figures/figure_manager.hpp"
    #include "ui/imgui/axes_context_menu_model.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/native_dialog_policy.hpp"
    #include "ui/overlay/csv_export_dialog.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/window/window_manager.hpp"
    #include "ui/window/window_placement.hpp"
    #include "shortcut_consistency.hpp"
    #include "ui/workspace/view_state.hpp"
    #include "ui/workspace/document_session.hpp"
    #include "ui/workspace/document_tracker.hpp"
    #include "ui/workspace/figure_serializer.hpp"
    #include "ui/workspace/workspace.hpp"
    #include "ui/workspace/workspace_document.hpp"

    #ifdef _WIN32
        #include <process.h>
    #else
        #include <unistd.h>
    #endif

using namespace spectra;
namespace fs = std::filesystem;

namespace
{

// Menu text for a stored binding: "Ctrl+S" here, "Cmd+S" on macOS.
[[maybe_unused]] std::string shown(const char* binding)
{
    return spectra::Shortcut::from_string(binding).display_string();
}

int64_t own_pid()
{
    #ifdef _WIN32
    return static_cast<int64_t>(_getpid());
    #else
    return static_cast<int64_t>(::getpid());
    #endif
}

fs::path fresh_dir(const std::string& name)
{
    fs::path dir = fs::temp_directory_path() / ("spectra_file_model_" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

// Removes the folder after the sessions declared behind it: a session keeps its
// lock file open, and Windows does not delete an open file.
struct RemoveAtEnd
{
    fs::path dir;
    ~RemoveAtEnd()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

std::unique_ptr<Figure> figure_with_line()
{
    auto                     fig = std::make_unique<Figure>();
    auto&                    ax  = fig->subplot(1, 1, 1);
    const std::vector<float> x{0.0f, 1.0f, 2.0f};
    const std::vector<float> y{1.0f, 4.0f, 9.0f};
    ax.line(x, y).label("squares");
    return fig;
}

DocumentTracker::Snapshot snapshot_of(const std::vector<std::pair<FigureId, Figure*>>& figs)
{
    DocumentTracker::Snapshot s;
    for (const auto& [id, f] : figs)
        s.figures.emplace_back(id, figure_fingerprint(*f));
    s.structure = figs.size();
    return s;
}

}   // namespace

// ─── Fingerprint and tracker ─────────────────────────────────────────────────

TEST(FigureFingerprint, ChangesWithContentNotWithView)
{
    auto           fig  = figure_with_line();
    const uint64_t base = figure_fingerprint(*fig);
    EXPECT_EQ(base, figure_fingerprint(*fig));

    // Zooming is view state, not a document change.
    fig->axes()[0]->xlim(-5.0, 5.0);
    EXPECT_EQ(base, figure_fingerprint(*fig));

    auto* line = dynamic_cast<LineSeries*>(fig->axes()[0]->series()[0].get());
    ASSERT_NE(line, nullptr);
    const std::vector<float> y2{2.0f, 3.0f, 4.0f};
    line->set_y(y2);   // data edit
    const uint64_t after_data = figure_fingerprint(*fig);
    EXPECT_NE(base, after_data);

    line->width(5.0f);   // style
    const uint64_t after_style = figure_fingerprint(*fig);
    EXPECT_NE(after_data, after_style);

    line->label("cubes");   // label
    EXPECT_NE(after_style, figure_fingerprint(*fig));

    const uint64_t before_title = figure_fingerprint(*fig);
    fig->axes()[0]->title("Title");   // axes text
    EXPECT_NE(before_title, figure_fingerprint(*fig));

    const uint64_t before_add = figure_fingerprint(*fig);
    fig->axes()[0]->line();   // series added
    EXPECT_NE(before_add, figure_fingerprint(*fig));
}

// A log scale, a hidden border or a surface's material was lost on close
// without a question.  test_doc_state.cpp checks every saved property.
TEST(FigureFingerprint, AxisAndMaterialSettingsAreEdits)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 2, 1);
    auto&  a3 = fig.subplot3d(1, 2, 2);
    ax.text(0.0f, 0.0f, "note");
    auto& mesh = a3.mesh(std::vector<float>(18, 0.0f), std::vector<uint32_t>{0, 1, 2});

    uint64_t   last  = figure_fingerprint(fig);
    const auto edits = [&](const char* what)
    {
        const uint64_t now = figure_fingerprint(fig);
        EXPECT_NE(last, now) << what;
        last = now;
    };
    ax.yscale(ScaleType::Log10);
    edits("log scale");
    ax.show_border(false);
    edits("border");
    ax.show_axes(false);
    edits("hidden axes");
    a3.show_axes(false);
    edits("hidden 3D axes");
    ax.axis_style().grid_width = 3.0f;
    edits("grid width");
    ax.annotations()[0]->rotation(45.0f);
    edits("annotation");
    ax.autoscale_mode(AutoscaleMode::Tight);
    edits("autoscale mode");
    ax.presented_buffer(30.0f);
    edits("live window");
    ax.presented_buffer(10.0f);
    edits("live window length");
    ax.set_presented_buffer_right_edge(4.0);
    ax.xlim(0.0, 1.0);
    ax.ylim(0.0, 1.0);
    ax.resume_follow();
    EXPECT_EQ(last, figure_fingerprint(fig)) << "panning a live view is not an edit";
    fig.legend().font_size = 20.0f;
    edits("legend font");
    a3.fog(0.5f);
    edits("fog");
    mesh.shininess(8.0f);
    edits("material");

    // Shapes are properties too, but count through the series' generation.
    auto& flat = ax.shapes();
    flat.rect(0.0f, 0.0f, 1.0f, 1.0f);
    edits("shape");
    flat.fill_opacity(0.3f);
    edits("shape opacity");
    flat.clear_shapes();
    edits("shapes removed");
    auto& solid = a3.shapes3d();
    solid.add_shape(ShapeDef3D{});
    edits("3D shape");
    solid.clear_shapes();
    edits("3D shapes removed");

    a3.camera().azimuth += 10.0f;
    a3.camera().update_position_from_orbit();
    EXPECT_EQ(last, figure_fingerprint(fig)) << "orbiting is not an edit";
}

TEST(FigureFingerprint, ThemeColourResolutionIsNotAnEdit)
{
    // A Light startup theme resolves palette and letter colours that differ
    // from the default (dark) shades while the UI is built; that must not
    // mark the figure modified (QA H5).
    auto fig = figure_with_line();
    fig->axes()[0]
        ->line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f})
        .format("r--");
    auto&          auto_line   = *fig->axes()[0]->series()[0];
    auto&          letter_line = *fig->axes()[0]->series()[1];
    const uint64_t base        = figure_fingerprint(*fig);
    const uint64_t gen         = auto_line.change_generation();
    auto_line.clear_dirty();
    letter_line.clear_dirty();

    EXPECT_TRUE(auto_line.resolve_auto_color(Color{0.1f, 0.2f, 0.3f, 1.0f}));
    EXPECT_TRUE(letter_line.resolve_letter_color(Color{0.7f, 0.1f, 0.1f, 1.0f}));
    EXPECT_TRUE(auto_line.is_dirty());   // still re-uploaded
    EXPECT_TRUE(letter_line.is_dirty());
    EXPECT_EQ(gen, auto_line.change_generation());
    EXPECT_EQ(base, figure_fingerprint(*fig));
}

// Laying out linked subplots hides the inner tick labels.  A layout that was
// only opened counted as modified by that.
TEST(FigureFingerprint, LayingOutLinkedSubplotsIsNoChange)
{
    Figure fig;
    for (int i = 1; i <= 3; ++i)
        fig.subplot(3, 1, i).line(std::vector<float>{0, 1}, std::vector<float>{0, 1});
    fig.share_x(ShareAxes::All);
    const uint64_t opened = figure_fingerprint(fig);
    fig.compute_layout();
    EXPECT_FALSE(fig.axes()[0]->x_tick_labels_visible());
    EXPECT_EQ(figure_fingerprint(fig), opened);
}

TEST(DocumentTracker, DetectFlagsUserChangesAbsorbKeepsProgramChanges)
{
    auto            fig = figure_with_line();
    DocumentTracker t;
    t.detect(snapshot_of({{1, fig.get()}}));   // first call = baseline
    EXPECT_FALSE(t.is_modified());

    // Program change (on_frame / IPC): absorbed.
    fig->axes()[0]->title("animated");
    t.absorb(snapshot_of({{1, fig.get()}}));
    EXPECT_FALSE(t.detect(snapshot_of({{1, fig.get()}})));
    EXPECT_FALSE(t.is_modified());

    // User change: detected and sticky, even across absorb().
    fig->axes()[0]->title("edited");
    EXPECT_TRUE(t.detect(snapshot_of({{1, fig.get()}})));
    EXPECT_TRUE(t.is_modified());
    EXPECT_TRUE(t.is_figure_modified(1));
    t.absorb(snapshot_of({{1, fig.get()}}));
    EXPECT_TRUE(t.is_modified());
    EXPECT_EQ(t.modified_figure_count(), 1u);

    t.mark_saved(snapshot_of({{1, fig.get()}}));
    EXPECT_FALSE(t.is_modified());

    // Adding a tab changes the structure, and what is in it is not saved.
    auto fig2 = figure_with_line();
    EXPECT_TRUE(t.detect(snapshot_of({{1, fig.get()}, {2, fig2.get()}})));
    EXPECT_TRUE(t.is_modified());
    EXPECT_TRUE(t.is_figure_modified(2));

    t.mark_saved(snapshot_of({{1, fig.get()}}));
    EXPECT_FALSE(t.is_figure_modified(1));
    t.mark_modified();
    EXPECT_TRUE(t.is_modified());
    EXPECT_TRUE(t.is_figure_modified(1));   // document-wide mark covers each figure
    EXPECT_FALSE(t.is_figure_modified(99));
}

// Live data that arrives in a figure with an unsaved edit is still a program
// change: detect() must report only what the user did.  It reported every new
// sample, and each report restarted the autosave's debounce.
TEST(DocumentTracker, ProgramChangesOfAModifiedFigureAreNotUserChanges)
{
    auto            fig  = figure_with_line();
    auto&           ax   = *fig->axes()[0];
    auto&           live = ax.line(std::vector<float>{0.0f}, std::vector<float>{0.0f});
    DocumentTracker t;
    const auto      now = [&]() { return snapshot_of({{1, fig.get()}}); };
    t.detect(now());
    ax.title("edited");
    ASSERT_TRUE(t.detect(now()));

    for (int i = 1; i <= 3; ++i)
    {
        live.append(static_cast<float>(i), 1.0f);
        t.absorb(now());
        EXPECT_FALSE(t.detect(now())) << "sample " << i;
        EXPECT_TRUE(t.is_figure_modified(1));
    }

    // The next edit counts again.
    ax.title("edited again");
    EXPECT_TRUE(t.detect(now()));
    EXPECT_TRUE(t.is_figure_modified(1));
}

// QA S2-32: Ctrl+V into a new figure, then Ctrl+Z back to the empty figure,
// left the tab's modified dot on.  A figure that is back in its saved state
// is not modified.
TEST(DocumentTracker, UndoingBackToTheSavedStateClearsModified)
{
    auto            fig = figure_with_line();
    DocumentTracker t;
    t.detect(snapshot_of({{1, fig.get()}}));
    auto& ax = *fig->axes()[0];

    // Paste a series: modified.
    ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{1.0f, 2.0f}).label("pasted");
    EXPECT_TRUE(t.detect(snapshot_of({{1, fig.get()}})));
    EXPECT_TRUE(t.is_figure_modified(1));

    // Undo removes it again: back to the saved state.
    ax.remove_series(ax.series().size() - 1);
    EXPECT_TRUE(t.detect(snapshot_of({{1, fig.get()}})));
    EXPECT_FALSE(t.is_figure_modified(1));
    EXPECT_FALSE(t.is_modified());

    // Same for an edit that is typed back.
    const std::string title = ax.get_title();
    ax.title("edited");
    t.detect(snapshot_of({{1, fig.get()}}));
    EXPECT_TRUE(t.is_modified());
    ax.title(title);
    t.detect(snapshot_of({{1, fig.get()}}));
    EXPECT_FALSE(t.is_modified());

    // A new tab closed again: the tab set is as saved.
    auto fig2 = figure_with_line();
    t.detect(snapshot_of({{1, fig.get()}, {2, fig2.get()}}));
    EXPECT_TRUE(t.is_modified());
    t.detect(snapshot_of({{1, fig.get()}}));
    EXPECT_FALSE(t.is_modified());
}

// ─── Quit / close prompt state machine ───────────────────────────────────────

TEST(UnsavedChangesPrompt, UnmodifiedProceedsImmediately)
{
    UnsavedChangesPrompt p;
    int                  ran = 0;
    EXPECT_TRUE(p.request(UnsavedChangesPrompt::Reason::Quit, false, [&]() { ++ran; }));
    EXPECT_EQ(ran, 1);
    EXPECT_FALSE(p.is_open());
}

TEST(UnsavedChangesPrompt, ChoicesDecideWhetherTheActionRuns)
{
    using Choice = UnsavedChangesPrompt::Choice;
    UnsavedChangesPrompt p;
    int                  ran = 0;

    // Cancel
    EXPECT_FALSE(p.request(UnsavedChangesPrompt::Reason::Quit, true, [&]() { ++ran; }));
    EXPECT_TRUE(p.is_open());
    EXPECT_EQ(p.reason(), UnsavedChangesPrompt::Reason::Quit);
    // A second request while open is ignored.
    EXPECT_FALSE(p.request(UnsavedChangesPrompt::Reason::CloseFigure, true, [&]() { ran += 10; }));
    EXPECT_FALSE(p.resolve(Choice::Cancel));
    EXPECT_FALSE(p.is_open());
    EXPECT_EQ(ran, 0);

    // Don't Save
    p.request(UnsavedChangesPrompt::Reason::CloseFigure, true, [&]() { ++ran; });
    EXPECT_EQ(p.reason(), UnsavedChangesPrompt::Reason::CloseFigure);
    EXPECT_TRUE(p.resolve(Choice::DontSave));
    EXPECT_EQ(ran, 1);

    // Save that fails (dialog cancelled / write error): nothing happens.
    p.request(UnsavedChangesPrompt::Reason::Quit, true, [&]() { ++ran; });
    EXPECT_FALSE(p.resolve(Choice::Save, []() { return false; }));
    EXPECT_FALSE(p.is_open());
    EXPECT_EQ(ran, 1);

    // Save that succeeds: the action runs after it.
    int saves = 0;
    p.request(UnsavedChangesPrompt::Reason::Quit, true, [&]() { ++ran; });
    EXPECT_TRUE(p.resolve(Choice::Save,
                          [&]()
                          {
                              ++saves;
                              return true;
                          }));
    EXPECT_EQ(saves, 1);
    EXPECT_EQ(ran, 2);

    // Resolving with nothing open does nothing.
    EXPECT_FALSE(p.resolve(Choice::DontSave));
}

// ─── Workspace document format ───────────────────────────────────────────────

TEST(WorkspaceDocument, EncodeDecodeRoundTripAndSniff)
{
    WorkspaceDocumentContents c;
    c.workspace_json        = "{\"version\": 4}";
    c.figure_blobs          = {"abc", std::string("\0\1\2", 3)};
    const std::string bytes = WorkspaceDocument::encode(c);
    EXPECT_EQ(WorkspaceDocument::sniff(bytes), SpectraFileKind::WorkspaceDocument);

    WorkspaceDocumentContents out;
    ASSERT_TRUE(WorkspaceDocument::decode(bytes, out));
    EXPECT_EQ(out.workspace_json, c.workspace_json);
    EXPECT_EQ(out.figure_blobs, c.figure_blobs);

    // Truncated or foreign data is rejected, never read past the end.
    for (size_t n = 0; n < bytes.size(); ++n)
        EXPECT_FALSE(WorkspaceDocument::decode(std::string_view(bytes).substr(0, n), out)) << n;
    EXPECT_FALSE(WorkspaceDocument::decode("{\"a\":1}", out));

    EXPECT_EQ(WorkspaceDocument::sniff("  {\"theme\": 1}"), SpectraFileKind::Json);
    EXPECT_EQ(WorkspaceDocument::sniff("hello"), SpectraFileKind::Unknown);
    auto               fig = figure_with_line();
    std::ostringstream os(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(os, *fig));
    EXPECT_EQ(WorkspaceDocument::sniff(os.str()), SpectraFileKind::Figure);
    EXPECT_EQ(WorkspaceDocument::sniff_file("/nonexistent/x.spectra"), SpectraFileKind::Missing);
}

TEST(WorkspaceDocument, WriteFileReportsFailures)
{
    const fs::path dir = fresh_dir("write");
    std::string    error;
    EXPECT_TRUE(WorkspaceDocument::write_file((dir / "a.spectra").string(), "SPWSxx", &error));
    std::string back;
    ASSERT_TRUE(WorkspaceDocument::read_file((dir / "a.spectra").string(), back));
    EXPECT_EQ(back, "SPWSxx");
    EXPECT_FALSE(fs::exists(dir / "a.spectra.tmp"));

    EXPECT_FALSE(
        WorkspaceDocument::write_file((dir / "missing" / "b.spectra").string(), "x", &error));
    EXPECT_NE(error.find("does not exist"), std::string::npos);
    fs::remove_all(dir);
}

// A file the user protected stays as it is, and a private one stays private.
TEST(WorkspaceDocument, WriteFileKeepsThePermissions)
{
    const fs::path dir  = fresh_dir("write_mode");
    const fs::path file = dir / "a.spectra";
    std::string    error;
    ASSERT_TRUE(WorkspaceDocument::write_file(file.string(), "old", &error));

    #ifndef _WIN32
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
    ASSERT_TRUE(WorkspaceDocument::write_file(file.string(), "private", &error)) << error;
    EXPECT_EQ(fs::status(file).permissions(), fs::perms::owner_read | fs::perms::owner_write);
    if (::geteuid() == 0)
        GTEST_SKIP() << "root may write everything";
    #endif

    fs::permissions(file, fs::perms::owner_read);
    EXPECT_FALSE(WorkspaceDocument::write_file(file.string(), "new", &error));
    EXPECT_NE(error.find("read-only"), std::string::npos) << error;
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
    std::string back;
    ASSERT_TRUE(WorkspaceDocument::read_file(file.string(), back));
    EXPECT_NE(back, "new");
    fs::remove_all(dir);
}

TEST(FigureSerializerStream, RoundTripsThroughMemory)
{
    auto               fig = figure_with_line();
    std::ostringstream os(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(os, *fig));
    Figure             loaded;
    std::istringstream is(os.str(), std::ios::binary);
    ASSERT_TRUE(FigureSerializer::load(is, loaded));
    ASSERT_EQ(loaded.axes().size(), 1u);
    ASSERT_EQ(loaded.axes()[0]->series().size(), 1u);
    auto* line = dynamic_cast<LineSeries*>(loaded.axes()[0]->series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->label(), "squares");
    ASSERT_EQ(line->point_count(), 3u);
    EXPECT_FLOAT_EQ(line->y_data()[2], 9.0f);
}

// ─── DocumentSession: save, close guard, autosave, recovery ──────────────────

TEST(DocumentSession, SaveWritesTheDocumentAndClearsModified)
{
    const fs::path dir = fresh_dir("save");
    auto           fig = figure_with_line();

    ui::ToastQueue  toasts;
    DocumentSession doc;
    doc.set_toasts(&toasts);
    doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
    doc.set_encode_fn(
        [&]()
        {
            WorkspaceDocumentContents c;
            std::ostringstream        os(std::ios::binary);
            FigureSerializer::save(os, *fig);
            c.figure_blobs.push_back(os.str());
            return WorkspaceDocument::encode(c);
        });
    std::vector<std::string> saved;
    doc.set_on_saved([&](const std::string& p) { saved.push_back(p); });

    doc.detect_changes();
    EXPECT_FALSE(doc.is_modified());
    EXPECT_EQ(doc.display_name(), "Untitled");

    fig->axes()[0]->title("changed");
    doc.detect_changes();
    EXPECT_TRUE(doc.is_modified());

    // Save with no path asks (Save As); a cancelled dialog saves nothing.
    std::string suggested;
    doc.set_ask_save_path_fn(
        [&](const std::string& s)
        {
            suggested = s;
            return std::optional<std::string>{};
        });
    EXPECT_FALSE(doc.save());
    EXPECT_EQ(suggested, "untitled.spectra");
    EXPECT_TRUE(doc.is_modified());
    doc.set_suggest_name_fn([] { return std::string("live"); });
    EXPECT_FALSE(doc.save());
    EXPECT_EQ(suggested, "live.spectra");

    // The extension is added when the user leaves it out.
    const std::string target = (dir / "analysis").string();
    doc.set_ask_save_path_fn([&](const std::string&)
                             { return std::optional<std::string>(target); });
    ASSERT_TRUE(doc.save());
    EXPECT_EQ(doc.path(), target + ".spectra");
    EXPECT_EQ(doc.display_name(), "analysis.spectra");
    EXPECT_FALSE(doc.is_modified());
    EXPECT_EQ(WorkspaceDocument::sniff_file(doc.path()), SpectraFileKind::WorkspaceDocument);
    ASSERT_EQ(saved.size(), 1u);
    ASSERT_FALSE(toasts.empty());
    EXPECT_EQ(toasts.toasts().back().kind, ui::ToastKind::Success);

    // Save with a path does not ask again.
    doc.set_ask_save_path_fn(
        [](const std::string&) -> std::optional<std::string>
        {
            ADD_FAILURE() << "Save asked for a path";
            return std::nullopt;
        });
    fig->axes()[0]->title("again");
    doc.detect_changes();
    EXPECT_TRUE(doc.save());
    EXPECT_FALSE(doc.is_modified());

    // A failing write leaves the document modified and shows a persistent error.
    fig->axes()[0]->title("third");
    doc.detect_changes();
    EXPECT_FALSE(doc.save_to((dir / "nope" / "x.spectra").string()));
    EXPECT_TRUE(doc.is_modified());
    EXPECT_EQ(toasts.toasts().back().kind, ui::ToastKind::Error);
    EXPECT_EQ(doc.path(), target + ".spectra");
    fs::remove_all(dir);
}

// A window without figures has nothing to save: Save must not ask for a file
// and must never replace one with a document that cannot be opened again.
TEST(DocumentSession, AnEmptyWindowIsNeverSaved)
{
    const fs::path    dir  = fresh_dir("save_empty");
    const std::string path = (dir / "run.spectra").string();
    std::ofstream(path, std::ios::binary) << "the user's file";

    ui::ToastQueue  toasts;
    DocumentSession doc;
    doc.set_toasts(&toasts);
    doc.set_snapshot_fn([]() { return DocumentTracker::Snapshot{}; });
    doc.set_encode_fn([]() { return WorkspaceDocument::encode(WorkspaceDocumentContents{}); });
    int asked = 0;
    doc.set_ask_save_path_fn(
        [&](const std::string&)
        {
            ++asked;
            return std::optional<std::string>(path);
        });

    EXPECT_FALSE(doc.save());
    EXPECT_FALSE(doc.save_as());
    EXPECT_FALSE(doc.save_to(path));
    EXPECT_EQ(asked, 0);
    ASSERT_FALSE(toasts.empty());
    EXPECT_EQ(toasts.toasts().back().kind, ui::ToastKind::Info);

    std::ifstream     in(path, std::ios::binary);
    const std::string kept{std::istreambuf_iterator<char>(in), {}};
    EXPECT_EQ(kept, "the user's file");
    in.close();
    fs::remove_all(dir);
}

// The file belongs to its figures: with all of them closed the window is
// untitled again, whether it is empty or shows a figure made since.
TEST(DocumentSession, ClosingTheFiguresOfAFileForgetsTheFile)
{
    auto                                      first  = figure_with_line();
    auto                                      second = figure_with_line();
    auto                                      other  = figure_with_line();
    std::vector<std::pair<FigureId, Figure*>> shown{{1, first.get()}, {2, second.get()}};
    DocumentSession                           doc;
    doc.set_snapshot_fn([&]() { return snapshot_of(shown); });

    doc.adopt_opened("a.spectra");
    doc.detect_changes();
    EXPECT_EQ(doc.path(), "a.spectra");

    // One figure of the file is left: still that file, now with a change.
    shown = {{2, second.get()}, {3, other.get()}};
    doc.detect_changes();
    EXPECT_EQ(doc.path(), "a.spectra");

    // Only the new figure is left.
    shown = {{3, other.get()}};
    doc.detect_changes();
    EXPECT_EQ(doc.path(), "");
    EXPECT_TRUE(doc.is_modified());

    // Closed without a change.
    doc.adopt_opened("b.spectra");
    shown.clear();
    doc.detect_changes();
    EXPECT_EQ(doc.path(), "");
    EXPECT_FALSE(doc.is_modified());

    // Closed and saved before the next frame.
    shown = {{1, first.get()}};
    doc.adopt_opened("c.spectra");
    shown     = {{3, other.get()}};
    int asked = 0;
    doc.set_ask_save_path_fn(
        [&](const std::string&)
        {
            ++asked;
            return std::optional<std::string>{};
        });
    EXPECT_FALSE(doc.save());
    EXPECT_EQ(asked, 1);
}

// The view of a figure has its 2D plots too when one of its plots is 3D.
TEST(DocumentSession, TheViewOfA2DPlotNextToA3DPlotIsKept)
{
    const auto make = []
    {
        auto fig = std::make_unique<Figure>();
        fig->subplot3d(1, 2, 1);
        fig->subplot(1, 2, 2).xlim(0.0, 1.0);
        return fig;
    };
    const auto     fig    = make();
    const uint64_t before = view_fingerprint({fig.get()});
    fig->axes()[1]->xlim(3.0, 4.0);
    EXPECT_NE(view_fingerprint({fig.get()}), before);
    const auto reopened = make();
    ASSERT_TRUE(apply_view_state(capture_view_state({fig.get()}), {reopened.get()}));
    EXPECT_DOUBLE_EQ(reopened->axes()[1]->x_limits().min, 3.0);
}

// An axis that follows its data does so in the reopened file too: strips of states need
// more of a small plot than of a large one.
TEST(DocumentSession, TheViewKeepsAutomaticLimitsAutomatic)
{
    const auto saved = figure_with_line();
    saved->axes()[0]->xlim(1.0, 2.0);
    const auto reopened = figure_with_line();
    reopened->axes()[0]->ylim(-100.0, 100.0);
    ASSERT_TRUE(apply_view_state(capture_view_state({saved.get()}), {reopened.get()}));
    EXPECT_DOUBLE_EQ(reopened->axes()[0]->x_limits().max, 2.0);
    EXPECT_FALSE(reopened->axes()[0]->explicit_ylim().has_value());
}

// QA S6-09: the right Y axis has limits of its own, and they come back as well.
TEST(DocumentSession, TheViewKeepsTheLimitsOfTheRightAxis)
{
    const auto make = []
    {
        auto  fig = figure_with_line();
        Axes& ax  = *fig->axes_mut()[0];
        ax.ylim(0.0, 10.0);
        Axes& right = ax.twinx();
        right.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{100.0f, 200.0f});
        right.ylim(0.0, 1000.0);
        fig->compute_layout();
        ax.sync_twin_y();   // as every frame does
        return fig;
    };
    const auto     saved  = make();
    const uint64_t before = view_fingerprint({saved.get()});
    saved->axes()[0]->twin()->ylim(50.0, 75.0);
    EXPECT_NE(view_fingerprint({saved.get()}), before);
    saved->axes()[0]->ylim(2.0, 4.0);
    saved->axes()[0]->twin()->ylim(50.0, 75.0);
    const std::string view = capture_view_state({saved.get()});

    const auto reopened = make();
    ASSERT_TRUE(apply_view_state(view, {reopened.get()}));
    reopened->axes_mut()[0]->sync_twin_y();   // the next frame does not scale it again
    EXPECT_DOUBLE_EQ(reopened->axes()[0]->y_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(reopened->axes()[0]->y_limits().max, 4.0);
    EXPECT_DOUBLE_EQ(reopened->axes()[0]->twin()->y_limits().min, 50.0);
    EXPECT_DOUBLE_EQ(reopened->axes()[0]->twin()->y_limits().max, 75.0);

    // A right axis that follows its data still does.
    saved->axes()[0]->twin()->clear_ylim();
    ASSERT_TRUE(apply_view_state(capture_view_state({saved.get()}), {reopened.get()}));
    EXPECT_FALSE(reopened->axes()[0]->twin()->explicit_ylim().has_value());

    // A figure without one takes the rest of the view.
    const auto plain = figure_with_line();
    ASSERT_TRUE(apply_view_state(view, {plain.get()}));
    EXPECT_DOUBLE_EQ(plain->axes()[0]->y_limits().max, 4.0);
}

// Pan / zoom is not an edit: no modified flag, no prompt.  The view of a
// saved document is kept beside it and comes back when the file is reopened.
TEST(DocumentSession, ViewChangeIsKeptWithoutModifyingTheDocument)
{
    const fs::path dir  = fresh_dir("view_state");
    const fs::path file = dir / "doc.spectra";
    auto           fig  = figure_with_line();

    auto make_doc = [&](DocumentSession& doc, Figure* f)
    {
        doc.set_snapshot_fn([f]() { return snapshot_of({{1, f}}); });
        doc.set_encode_fn(
            [f]()
            {
                WorkspaceDocumentContents c;
                std::ostringstream        os(std::ios::binary);
                FigureSerializer::save(os, *f);
                c.figure_blobs.push_back(os.str());
                return WorkspaceDocument::encode(c);
            });
        doc.set_view_state_fns([f]() { return view_fingerprint({f}); },
                               [f]() { return capture_view_state({f}); });
        doc.enable_view_state((dir / "views").string());
        doc.set_view_state_debounce(std::chrono::milliseconds(0));
    };

    const double big = 1765432100.123456;   // epoch seconds: needs double precision
    {
        DocumentSession doc;
        make_doc(doc, fig.get());
        ASSERT_TRUE(doc.save_to(file.string()));
        EXPECT_TRUE(doc.load_view_state(file.string()).empty());

        fig->axes()[0]->xlim(big, big + 0.25);
        fig->axes()[0]->ylim(-3.5, 7.25);
        doc.detect_changes();
        EXPECT_FALSE(doc.is_modified());
        // Closing does not ask, and stores the view.
        EXPECT_TRUE(doc.confirm_close_window({}));
        EXPECT_FALSE(doc.prompt().is_open());
        EXPECT_FALSE(doc.load_view_state(file.string()).empty());
    }

    // "Reopen": a figure with the file's limits gets the stored view.
    auto reopened = figure_with_line();
    {
        DocumentSession doc;
        make_doc(doc, reopened.get());
        const std::string view = doc.load_view_state(file.string());
        ASSERT_FALSE(view.empty());
        ASSERT_TRUE(apply_view_state(view, {reopened.get()}));
        EXPECT_DOUBLE_EQ(reopened->axes()[0]->x_limits().min, big);
        EXPECT_DOUBLE_EQ(reopened->axes()[0]->x_limits().max, big + 0.25);
        EXPECT_DOUBLE_EQ(reopened->axes()[0]->y_limits().min, -3.5);
        EXPECT_DOUBLE_EQ(reopened->axes()[0]->y_limits().max, 7.25);
        doc.adopt_opened(file.string());
        EXPECT_FALSE(doc.is_modified());

        // The debounced tick writes a later view change too.
        reopened->axes()[0]->ylim(0.0, 1.0);
        doc.tick_autosave();   // sees the change
        doc.tick_autosave();   // at rest: written
        Figure probe({.width = 320, .height = 240});
        probe.subplot(1, 1, 1);
        ASSERT_TRUE(apply_view_state(doc.load_view_state(file.string()), {&probe}));
        EXPECT_DOUBLE_EQ(probe.axes()[0]->y_limits().max, 1.0);

        // A view of other figures (count / axes mismatch) is not applied.
        Figure two({.width = 320, .height = 240});
        two.subplot(1, 2, 1);
        two.subplot(1, 2, 2);
        EXPECT_FALSE(apply_view_state(doc.load_view_state(file.string()), {&two}));
        EXPECT_FALSE(apply_view_state("garbage", {&probe}));

        // Saving puts the view in the file: the stored one is dropped.
        ASSERT_TRUE(doc.save_to(file.string()));
        EXPECT_TRUE(doc.load_view_state(file.string()).empty());
    }

    // A stored view of an older version of the file is ignored.
    {
        DocumentSession doc;
        make_doc(doc, fig.get());
        doc.adopt_opened(file.string());
        fig->axes()[0]->ylim(10.0, 20.0);
        doc.flush_view_state();
        ASSERT_FALSE(doc.load_view_state(file.string()).empty());
        std::ofstream(file, std::ios::binary | std::ios::app) << "more";
        EXPECT_TRUE(doc.load_view_state(file.string()).empty());
    }
    fs::remove_all(dir);
}

TEST(DocumentSession, CloseWindowAsksOnlyWhenModified)
{
    auto            fig = figure_with_line();
    DocumentSession doc;
    doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
    doc.detect_changes();

    int closes = 0;
    EXPECT_TRUE(doc.confirm_close_window([&]() { ++closes; }));
    EXPECT_FALSE(doc.prompt().is_open());

    fig->axes()[0]->title("edited");
    doc.detect_changes();
    EXPECT_FALSE(doc.confirm_close_window([&]() { ++closes; }));
    EXPECT_TRUE(doc.prompt().is_open());

    // Cancel keeps the window.
    EXPECT_FALSE(doc.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel));
    EXPECT_EQ(closes, 0);

    // Don't Save closes, and the close that follows is let through.
    EXPECT_FALSE(doc.confirm_close_window([&]() { ++closes; }));
    EXPECT_TRUE(doc.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave));
    EXPECT_EQ(closes, 1);
    EXPECT_TRUE(doc.confirm_close_window([&]() { ++closes; }));
}

// A Save / Don't Save answer counts for the close or quit attempt it was
// given in.  Don't Save in one window and Cancel in another during Exit left
// the first window approved for good: a later close skipped its prompt and
// lost its changes, even after more edits.
TEST(DocumentSession, CloseAnswerCountsOnlyForItsAttempt)
{
    auto            fig = figure_with_line();
    DocumentSession doc;
    doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
    doc.detect_changes();
    fig->axes()[0]->title("edited");
    doc.detect_changes();

    int closes = 0;
    EXPECT_FALSE(doc.confirm_close_window([&]() { ++closes; }, 7));
    EXPECT_TRUE(doc.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave));
    EXPECT_EQ(closes, 1);
    EXPECT_TRUE(doc.confirm_close_window({}, 7));   // the same attempt goes on

    // That attempt was cancelled elsewhere; the next close asks again.
    EXPECT_FALSE(doc.confirm_close_window([&]() { ++closes; }, 8));
    EXPECT_TRUE(doc.prompt().is_open());
}

TEST(DocumentSession, AViewerAsksOnlyAboutItsFile)
{
    const fs::path  dir = fresh_dir("viewer_close");
    auto            fig = figure_with_line();
    DocumentSession doc;
    doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
    doc.set_encode_fn([]() { return WorkspaceDocument::encode({"{}", {}}); });
    doc.set_ask_untitled(false);
    doc.detect_changes();
    fig->axes()[0]->title("looked at");
    doc.detect_changes();
    ASSERT_TRUE(doc.is_modified());
    EXPECT_TRUE(doc.confirm_close_window({}));
    EXPECT_FALSE(doc.prompt().is_open());

    ASSERT_TRUE(doc.save_to((dir / "flight.spectra").string()));
    fig->axes()[0]->title("changed after saving");
    doc.detect_changes();
    EXPECT_FALSE(doc.confirm_close_window([] {}));
    EXPECT_TRUE(doc.prompt().is_open());
    fs::remove_all(dir);
}

// What a viewer shows comes back from its own session: a plain exit must not
// leave a file that the next start offers to recover.
TEST(DocumentSession, AViewerLeavesNoRecoveryFile)
{
    const fs::path dir    = fresh_dir("viewer_autosave");
    const auto     copies = [&]
    {
        return std::count_if(fs::directory_iterator(dir),
                             fs::directory_iterator(),
                             [](const auto& e) { return e.path().extension() != ".lock"; });
    };
    for (const bool viewer : {false, true})
    {
        auto fig = figure_with_line();
        {
            DocumentSession doc;
            doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
            doc.set_encode_fn([]() { return WorkspaceDocument::encode({"{}", {}}); });
            doc.enable_autosave(dir.string());
            doc.autosave().set_interval(std::chrono::milliseconds(0));
            doc.autosave().set_debounce(std::chrono::milliseconds(0));
            doc.detect_changes();
            fig->axes()[0]->title("looked at");
            doc.detect_changes();
            doc.tick_autosave();
            EXPECT_GT(copies(), 0);
            doc.set_ask_untitled(!viewer);
            EXPECT_EQ(copies() == 0, viewer);
            fig->axes()[0]->title("and again");
            doc.detect_changes();
            doc.tick_autosave();
            EXPECT_EQ(copies() == 0, viewer);
        }
        EXPECT_EQ(copies() == 0, viewer);
        fs::remove_all(dir);
        fs::create_directories(dir);
    }
    fs::remove_all(dir);
}

TEST(DocumentSession, AutosaveFolderIsPerProgram)
{
    // One program's crash must not make an unrelated program offer to
    // restore its work (QA H4): each program autosaves into its own folder.
    const fs::path a = DocumentSession::autosave_dir_for("basic_line");
    const fs::path b = DocumentSession::autosave_dir_for("spectra-px4");
    EXPECT_NE(a, b);
    EXPECT_EQ(a.parent_path(), b.parent_path());
    EXPECT_EQ(a.filename(), "basic_line");
    EXPECT_EQ(a.parent_path().filename(), "autosave");
    EXPECT_EQ(fs::path(DocumentSession::autosave_dir_for("a/b:c")).filename(), "a_b_c");
    EXPECT_EQ(fs::path(DocumentSession::autosave_dir_for("..")).filename(), "spectra");
    EXPECT_EQ(fs::path(DocumentSession::autosave_dir_for("")).filename(), "spectra");
    EXPECT_EQ(fs::path(DocumentSession::default_autosave_dir()).filename(),
              DocumentSession::current_program_name());
    EXPECT_EQ(DocumentSession::current_program_name(), "unit_test_file_model");
}

TEST(DocumentSession, AutosaveWritesWhileModifiedAndCleansUp)
{
    const fs::path dir = fresh_dir("autosave");
    auto           fig = figure_with_line();
    std::string    autosave_path;
    {
        DocumentSession doc;
        doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
        doc.set_encode_fn([]() { return WorkspaceDocument::encode({"{}", {}}); });
        doc.enable_autosave(dir.string());
        doc.autosave().set_debounce(std::chrono::seconds(0));
        doc.autosave().set_interval(std::chrono::seconds(0));
        autosave_path = doc.autosave().autosave_path();
        EXPECT_EQ(DocumentSession::autosave_pid(fs::path(autosave_path).filename().string()),
                  DocumentSession::autosave_pid(fs::path(autosave_path).filename().string()));
        EXPECT_GT(DocumentSession::autosave_pid(fs::path(autosave_path).filename().string()), 0);

        doc.detect_changes();
        doc.tick_autosave();
        EXPECT_FALSE(fs::exists(autosave_path));   // nothing to protect yet

        fig->axes()[0]->title("edited");
        doc.detect_changes();
        doc.tick_autosave();
        ASSERT_TRUE(fs::exists(autosave_path));
        EXPECT_EQ(WorkspaceDocument::sniff_file(autosave_path), SpectraFileKind::WorkspaceDocument);

        // Our own (running) process's file is never offered for recovery.
        EXPECT_TRUE(DocumentSession::find_orphan_autosaves(dir.string()).empty());

        // Discarding (Don't Save / saved) removes it.
        doc.discard_autosave();
        EXPECT_FALSE(fs::exists(autosave_path));

        fig->axes()[0]->title("edited again");
        doc.detect_changes();
        doc.tick_autosave();
        ASSERT_TRUE(fs::exists(autosave_path));
    }
    // Destroyed while modified (signal, crash path): the file stays for recovery.
    EXPECT_TRUE(fs::exists(autosave_path));

    {
        DocumentSession clean;
        clean.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
        clean.set_encode_fn([]() { return WorkspaceDocument::encode({"{}", {}}); });
        clean.enable_autosave(dir.string());
        clean.detect_changes();
    }
    // A clean close leaves only the earlier orphan, its info sidecar and the
    // lock file that nobody holds now.
    size_t files = 0;
    for (const auto& e : fs::directory_iterator(dir))
        files += e.is_regular_file() ? 1 : 0;
    EXPECT_EQ(files, 3u);
    EXPECT_TRUE(fs::exists(DocumentSession::recovery_info_path(autosave_path)));
    fs::remove_all(dir);
}

// An edited figure that keeps receiving live data was never autosaved: each
// sample restarted the debounce, so a crash lost the edit.
TEST(DocumentSession, AutosaveRunsWhileAnEditedFigureStreams)
{
    const fs::path    dir = fresh_dir("autosave_live");
    const RemoveAtEnd cleanup{dir};
    auto              fig  = figure_with_line();
    auto&             ax   = *fig->axes()[0];
    auto&             live = ax.line(std::vector<float>{0.0f}, std::vector<float>{0.0f});
    DocumentSession   doc;
    doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
    doc.set_encode_fn([]() { return WorkspaceDocument::encode({"{}", {}}); });
    doc.enable_autosave(dir.string());
    doc.autosave().set_debounce(std::chrono::milliseconds(50));
    doc.autosave().set_interval(std::chrono::milliseconds(0));
    const std::string path = doc.autosave().autosave_path();
    doc.detect_changes();
    ax.title("edited");
    doc.detect_changes();

    // A sample every 5 ms for ten times the debounce, as WindowRuntime does it.
    for (int i = 1; i <= 100 && !fs::exists(path); ++i)
    {
        doc.detect_changes();
        live.append(static_cast<float>(i), 1.0f);
        doc.absorb_external_changes();
        doc.tick_autosave();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(fs::exists(path));
    doc.discard_autosave();
}

// A figure that cannot be encoded fails the save: the old file, the modified
// state and the autosave are all kept.
TEST(DocumentSession, FailedEncodeKeepsFileStateAndAutosave)
{
    const fs::path    dir = fresh_dir("encode_fails");
    const RemoveAtEnd cleanup{dir};
    const fs::path    path = dir / "kept.spectra";
    auto              fig  = figure_with_line();
    {
        std::ofstream f(path, std::ios::binary);
        f << "old contents";
    }

    bool            fail = false;
    ui::ToastQueue  toasts;
    DocumentSession doc;
    doc.set_toasts(&toasts);
    doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
    doc.set_encode_fn(
        [&]() -> std::optional<std::string>
        {
            if (fail)
                return std::nullopt;
            return WorkspaceDocument::encode({"{}", {}});
        });
    doc.enable_autosave((dir / "autosave").string());
    doc.autosave().set_debounce(std::chrono::seconds(0));
    doc.autosave().set_interval(std::chrono::seconds(0));
    const std::string autosave_path = doc.autosave().autosave_path();

    doc.detect_changes();
    fig->axes()[0]->title("edited");
    doc.detect_changes();
    doc.tick_autosave();
    ASSERT_TRUE(fs::exists(autosave_path));
    const auto autosave_size = fs::file_size(autosave_path);

    fail = true;
    EXPECT_FALSE(doc.save_to(path.string()));
    EXPECT_TRUE(doc.is_modified());
    EXPECT_TRUE(fs::exists(autosave_path));
    {
        // Closed again before the next save: Windows cannot rename over an open file.
        std::ifstream in(path, std::ios::binary);
        std::string   contents((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
        EXPECT_EQ(contents, "old contents");
    }
    EXPECT_NE(doc.display_name(), "kept.spectra");

    // A later autosave that cannot encode keeps the last good one.
    fig->axes()[0]->title("edited again");
    doc.detect_changes();
    doc.tick_autosave();
    ASSERT_TRUE(fs::exists(autosave_path));
    EXPECT_EQ(fs::file_size(autosave_path), autosave_size);
    EXPECT_EQ(WorkspaceDocument::sniff_file(autosave_path), SpectraFileKind::WorkspaceDocument);

    fail = false;
    EXPECT_TRUE(doc.save_to(path.string()));
    EXPECT_FALSE(doc.is_modified());
}

TEST(DocumentSession, RecoveryOffersOrphansOfDeadProcessesOnly)
{
    const fs::path    dir = fresh_dir("recovery");
    const RemoveAtEnd cleanup{dir};
    const auto        write = [&](const std::string& name)
    { std::ofstream(dir / name, std::ios::binary) << WorkspaceDocument::encode({"{}", {}}); };
    write("autosave-999999-aaaa.spectra");   // dead
    // Another window of this process, which runs.
    auto            fig = figure_with_line();
    DocumentSession other;
    other.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
    other.set_encode_fn([]() { return WorkspaceDocument::encode({"{}", {}}); });
    other.enable_autosave(dir.string());
    other.detect_changes();
    other.mark_modified();
    other.flush_autosave();
    const fs::path alive = other.autosave().autosave_path();
    ASSERT_TRUE(fs::exists(alive));
    write("recovering-888888-cccc.spectra");   // claimed by a process that died too
    write("notes.txt");
    write("autosave-x-dddd.spectra");   // malformed

    EXPECT_EQ(DocumentSession::autosave_pid("autosave-999999-aaaa.spectra"), 999999);
    EXPECT_EQ(DocumentSession::autosave_pid("recovering-888888-cccc.spectra"), 888888);
    EXPECT_EQ(DocumentSession::autosave_pid("autosave-x-dddd.spectra"), -1);
    EXPECT_EQ(DocumentSession::autosave_pid("autosave-12.spectra"), -1);
    EXPECT_EQ(DocumentSession::autosave_pid("notes.txt"), -1);

    const auto orphans =
        DocumentSession::find_orphan_autosaves(dir.string(),
                                               [](int64_t pid) { return pid == 888888; });
    EXPECT_EQ(orphans.size(), 1u);

    // Restore: each claimed file is opened, marked unsaved and deleted.
    // (A live pid 999999 / 888888 is unlikely; the real check is used here.)
    if (DocumentSession::process_alive(999999) || DocumentSession::process_alive(888888))
        GTEST_SKIP() << "test pids are in use";
    ui::ToastQueue  toasts;
    DocumentSession doc;
    doc.set_toasts(&toasts);
    std::vector<std::string> opened;
    doc.set_open_fn(
        [&](const std::string& p, size_t&)
        {
            opened.push_back(p);
            return true;
        });
    doc.enable_autosave(dir.string());
    // This process is alive, so only the two dead ones are claimed.
    EXPECT_TRUE(doc.check_recovery());
    EXPECT_EQ(doc.recovery_files().size(), 2u);
    EXPECT_TRUE(doc.check_recovery());   // checked once; stays pending
    for (const auto& f : doc.recovery_files())
        EXPECT_EQ(fs::path(f).filename().string().rfind("recovering-", 0), 0u);

    EXPECT_EQ(doc.restore_recovery(), 2u);
    EXPECT_EQ(opened.size(), 2u);
    EXPECT_FALSE(doc.recovery_pending());
    EXPECT_TRUE(doc.is_modified());
    EXPECT_EQ(toasts.toasts().back().kind, ui::ToastKind::Success);
    EXPECT_TRUE(fs::exists(alive));
    // Saved (or Don't Save): the restored files are not offered again.
    doc.discard_autosave();
    for (const auto& f : opened)
        EXPECT_FALSE(fs::exists(f));
}

// A process number is given out again: after a restart by chance, in a
// container at every start.  Recovery was not offered then.
TEST(DocumentSession, RecoveryDoesNotTrustTheProcessNumber)
{
    const fs::path dir   = fresh_dir("recovery_pid");
    const auto     write = [&](const std::string& name)
    { std::ofstream(dir / name, std::ios::binary) << WorkspaceDocument::encode({"{}", {}}); };
    const std::string pid = std::to_string(own_pid());
    write("autosave-" + pid + "-aaaa.spectra");   // by an older version
    write("autosave-" + pid + "-bbbb.spectra");
    write("autosave-999999-cccc.spectra");
    for (const auto* lock : {"-bbbb.lock", "-dddd.lock"})
        std::ofstream(dir / (pid + lock)) << "";
    std::ofstream(dir / "999999-cccc.lock") << "";
    const auto every_pid_runs = [](int64_t) { return true; };
    EXPECT_EQ(DocumentSession::find_orphan_autosaves(dir.string(), every_pid_runs).size(), 3u);

    std::vector<std::string> claimed;
    {
        DocumentSession doc;
        doc.enable_autosave(dir.string());
        ASSERT_TRUE(doc.check_recovery());
        claimed = doc.recovery_files();
        EXPECT_EQ(claimed.size(), 3u);
        // Theirs are gone, this one's is held.
        const auto locks = [&]
        {
            size_t n = 0;
            for (const auto& e : fs::directory_iterator(dir))
                n += e.path().extension() == ".lock" ? 1 : 0;
            return n;
        };
        EXPECT_EQ(locks(), 1u);
        EXPECT_TRUE(DocumentSession::find_orphan_autosaves(dir.string()).empty());
        DocumentSession second;   // a window next to it
        second.enable_autosave(dir.string());
        EXPECT_FALSE(second.check_recovery());
    }
    // Not answered: the next start offers them again.
    EXPECT_EQ(DocumentSession::find_orphan_autosaves(dir.string()).size(), 3u);
    {
        DocumentSession doc;
        doc.enable_autosave(dir.string());
        ASSERT_TRUE(doc.check_recovery());
        doc.discard_recovery();
    }
    EXPECT_TRUE(fs::is_empty(dir)) << "nothing is left behind";
    fs::remove_all(dir);
}

// Log-out or kill: nobody is asked, so what the autosave does not have yet is
// written on the way out.
TEST(DocumentSession, TheLastEditsAreFlushedIntoTheAutosave)
{
    const fs::path dir = fresh_dir("autosave_flush");
    auto           fig = figure_with_line();
    for (const bool background : {false, true})
    {
        SCOPED_TRACE(background);
        std::string     content = "first";
        DocumentSession doc;
        doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
        doc.set_encode_fn([&]() { return WorkspaceDocument::encode({content, {}}); });
        if (background)
            doc.set_background_saves([] {});
        doc.enable_autosave(dir.string());
        const std::string file = doc.autosave().autosave_path();
        doc.flush_autosave();
        EXPECT_FALSE(fs::exists(file)) << "nothing to protect";
        doc.mark_modified();
        doc.flush_autosave();
        EXPECT_TRUE(fs::exists(file));
        // Seconds later, long before the next autosave.
        content = "second";
        fig->axes()[0]->title(background ? "two" : "one");
        doc.flush_autosave();
        std::string bytes;
        ASSERT_TRUE(WorkspaceDocument::read_file(file, bytes));
        EXPECT_NE(bytes.find("second"), std::string::npos);
        // Not once the user chose not to save.
        doc.closing();
        doc.mark_modified();
        doc.flush_autosave();
        EXPECT_FALSE(fs::exists(file));
    }
    fs::remove_all(dir);
}

// QA S6-11: Restore deleted the recovery file at once, so a crash or SIGTERM
// before the next autosave (5 s later) lost the restored work for good.
TEST(DocumentSession, RestoredWorkSurvivesACrashBeforeTheNextAutosave)
{
    const fs::path dir = fresh_dir("recovery_kept");
    if (DocumentSession::process_alive(999999))
        GTEST_SKIP() << "test pid is in use";
    std::ofstream(dir / "autosave-999999-aaaa.spectra", std::ios::binary)
        << WorkspaceDocument::encode({"{}", {}});
    auto                     fig = figure_with_line();
    std::vector<std::string> opened;
    std::string              autosave_path;
    {
        DocumentSession doc;
        doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
        doc.set_encode_fn([]() { return WorkspaceDocument::encode({"{}", {}}); });
        doc.set_open_fn(
            [&](const std::string& p, size_t&)
            {
                opened.push_back(p);
                return true;
            });
        doc.enable_autosave(dir.string());
        autosave_path = doc.autosave().autosave_path();
        ASSERT_TRUE(doc.check_recovery());
        ASSERT_EQ(doc.restore_recovery(), 1u);
        ASSERT_EQ(opened.size(), 1u);
        // Until this window's autosave holds the work, the restored file stays.
        doc.tick_autosave();   // still inside the debounce
        EXPECT_TRUE(fs::exists(opened.front()));
        EXPECT_FALSE(fs::exists(autosave_path));
    }
    // Gone without a prompt (crash, SIGTERM): the work is still on disk, as a
    // file the next launch offers once this process is gone.
    EXPECT_TRUE(fs::exists(opened.front()));
    EXPECT_EQ(DocumentSession::autosave_pid(fs::path(opened.front()).filename().string()),
              own_pid());

    // Once the autosave is written, the restored file is no longer needed.
    const fs::path kept = opened.front();
    opened.clear();
    {
        DocumentSession doc;
        doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
        doc.set_encode_fn([]() { return WorkspaceDocument::encode({"{}", {}}); });
        doc.set_open_fn(
            [&](const std::string& p, size_t&)
            {
                opened.push_back(p);
                return true;
            });
        doc.enable_autosave(dir.string());
        doc.autosave().set_debounce(std::chrono::seconds(0));
        doc.autosave().set_interval(std::chrono::seconds(0));
        // The previous file carries this test's (live) pid: claim it as the
        // next launch would.
        fs::rename(kept, dir / "autosave-999999-bbbb.spectra");
        ASSERT_TRUE(doc.check_recovery());
        ASSERT_EQ(doc.restore_recovery(), 1u);
        doc.tick_autosave();
        EXPECT_TRUE(fs::exists(doc.autosave().autosave_path()));
        EXPECT_FALSE(fs::exists(opened.front()));
        doc.discard_autosave();
    }
    fs::remove_all(dir);
}

// An autosave that does not open, or only in part, may still hold work: it is
// kept and named, and a part of a file is never saved over the whole one.
TEST(DocumentSession, ADamagedAutosaveIsKeptAndNeverReplacesTheFile)
{
    if (DocumentSession::process_alive(999999))
        GTEST_SKIP() << "test pid is in use";
    for (const bool opens : {false, true})
    {
        const fs::path    dir = fresh_dir("recovery_damaged");
        const RemoveAtEnd cleanup{dir};
        const std::string original = (dir / "run.spectra").string();
        const std::string orphan   = (dir / "autosave-999999-aaaa.spectra").string();
        std::ofstream(orphan, std::ios::binary) << "half of a file";
        DocumentSession::RecoveryInfo info;
        info.original_path = original;
        info.figures       = 2;
        ASSERT_TRUE(DocumentSession::write_recovery_info(orphan, info));

        ui::ToastQueue  toasts;
        DocumentSession doc;
        doc.set_toasts(&toasts);
        doc.set_open_fn(
            [&](const std::string&, size_t& damaged)
            {
                damaged = opens ? 1 : 0;
                return opens;
            });
        doc.enable_autosave(dir.string());
        ASSERT_TRUE(doc.check_recovery());
        EXPECT_EQ(doc.restore_recovery(), opens ? 1u : 0u);
        EXPECT_EQ(doc.path(), "") << "Save would drop the figure that did not load";
        EXPECT_EQ(doc.is_modified(), opens);

        std::vector<fs::path> kept;
        for (const auto& e : fs::directory_iterator(dir / "damaged"))
            if (e.path().extension() == ".spectra")
                kept.push_back(e.path());
        ASSERT_EQ(kept.size(), 1u);
        std::ifstream in(kept[0], std::ios::binary);
        EXPECT_EQ((std::string{std::istreambuf_iterator<char>(in), {}}), "half of a file");
        EXPECT_EQ(DocumentSession::read_recovery_info(kept[0].string()).original_path, original);
        ASSERT_FALSE(toasts.empty());
        EXPECT_NE(toasts.toasts().back().detail.find(kept[0].string()), std::string::npos)
            << toasts.toasts().back().detail;
        EXPECT_NE(toasts.toasts().back().title.find("run.spectra"), std::string::npos);

        // The next start does not offer it again.
        EXPECT_TRUE(DocumentSession::find_orphan_autosaves(dir.string()).empty());
        in.close();
    }
}

// Save must not silently undo what another window or program wrote.
TEST(DocumentSession, SaveAsksWhenTheFileChangedOnDisk)
{
    using Overwrite            = DocumentSession::Overwrite;
    const fs::path    dir      = fresh_dir("changed_on_disk");
    const std::string path     = (dir / "run.spectra").string();
    auto              fig      = figure_with_line();
    const auto        contents = [](const std::string& p)
    {
        std::ifstream in(p, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>(in), {}};
    };
    std::ofstream(path, std::ios::binary) << "as opened";

    DocumentSession doc;
    doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
    doc.set_encode_fn([]() -> std::string { return "mine"; });
    std::string other = (dir / "other.spectra").string();
    doc.set_ask_save_path_fn([&](const std::string&) { return std::optional<std::string>(other); });
    doc.adopt_opened(path);
    fig->axes()[0]->title("changed");
    doc.detect_changes();

    std::ofstream(path, std::ios::binary) << "someone else's work";
    EXPECT_FALSE(doc.save());
    ASSERT_TRUE(doc.overwrite_pending());
    EXPECT_EQ(contents(path), "someone else's work");

    doc.resolve_overwrite(Overwrite::Cancel);
    EXPECT_FALSE(doc.overwrite_pending());
    EXPECT_EQ(contents(path), "someone else's work");
    EXPECT_TRUE(doc.is_modified());

    // Closing with Save goes on only once the file is written.
    int closed = 0;
    EXPECT_FALSE(doc.confirm_close_window([&]() { ++closed; }));
    EXPECT_FALSE(doc.resolve_prompt(UnsavedChangesPrompt::Choice::Save));
    ASSERT_TRUE(doc.overwrite_pending());
    EXPECT_EQ(closed, 0);
    doc.resolve_overwrite(Overwrite::Replace);
    EXPECT_EQ(closed, 1);
    EXPECT_EQ(contents(path), "mine");
    EXPECT_FALSE(doc.is_modified());

    // Its own save is no change; the next one is, and goes to another file.
    EXPECT_TRUE(doc.save());
    std::ofstream(path, std::ios::binary) << "someone else again";
    EXPECT_FALSE(doc.save());
    doc.resolve_overwrite(Overwrite::SaveAs);
    EXPECT_EQ(contents(path), "someone else again");
    EXPECT_EQ(contents(other), "mine");
    EXPECT_EQ(doc.path(), other);

    // A deleted file is written again without a question.
    fs::remove(other);
    EXPECT_TRUE(doc.save());
    EXPECT_EQ(contents(other), "mine");
    fs::remove_all(dir);
}

// ─── Saving on another thread ────────────────────────────────────────────────

namespace
{

// A session that writes in the background.  The file gets the title of the axes
// at the time the save took the state; the writer waits until it is let go.
struct BackgroundSaves
{
    explicit BackgroundSaves(const std::string& name) : dir(fresh_dir(name))
    {
        doc.set_toasts(&toasts);
        doc.set_snapshot_fn(
            [this]()
            {
                auto now      = snapshot_of({{id, fig.get()}});
                now.structure = id;   // which figures there are, as in the app
                return now;
            });
        doc.set_capture_fn(
            [this]() -> std::optional<WorkspaceDocument::Writer>
            {
                ++captures;
                return [this, title = title()](std::ostream& out, std::string& error)
                {
                    go.acquire();
                    out << title;
                    if (fails)
                        error = "no space left";
                    return !fails;
                };
            });
        doc.set_background_saves([this]() { ++wakes; });
        doc.detect_changes();
    }
    // The writers must not wait for a test that gave up.
    ~BackgroundSaves() { go.release(100); }

    std::string title() const { return fig->axes()[0]->get_title(); }
    void        edit(const std::string& to)
    {
        fig->axes()[0]->title(to);
        doc.detect_changes();
    }
    // Lets one writer go and runs the frames until it is taken in.
    void write_one()
    {
        const int before = wakes;
        go.release();
        while (wakes == before)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        doc.tick_autosave();
    }
    std::string file(const std::string& name) const
    {
        std::ifstream in(dir / name, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }
    std::string path(const std::string& name) const { return (dir / name).string(); }

    fs::path                  dir;
    RemoveAtEnd               cleanup{dir};
    std::unique_ptr<Figure>   fig = figure_with_line();
    FigureId                  id  = 1;
    ui::ToastQueue            toasts;
    std::counting_semaphore<> go{0};
    std::atomic<int>          wakes    = 0;
    std::atomic<bool>         fails    = false;
    int                       captures = 0;
    DocumentSession           doc;   // last: its thread uses the others
};

}   // namespace

TEST(DocumentSession, ABackgroundSaveCountsOnceTheFileIsWritten)
{
    BackgroundSaves  s("background_save");
    std::vector<int> outcomes;
    s.edit("one");
    EXPECT_FALSE(s.doc.save_to(s.path("a.spectra"), [&](bool ok) { outcomes.push_back(ok); }));
    EXPECT_TRUE(s.doc.saving());
    s.doc.tick_autosave();   // not done yet
    s.doc.detect_changes();
    EXPECT_TRUE(s.doc.is_modified());
    EXPECT_TRUE(s.doc.path().empty());
    EXPECT_FALSE(fs::exists(s.dir / "a.spectra"));
    EXPECT_TRUE(outcomes.empty());
    EXPECT_TRUE(s.toasts.empty());

    s.write_one();
    EXPECT_FALSE(s.doc.saving());
    EXPECT_FALSE(s.doc.is_modified());
    EXPECT_EQ(s.doc.path(), s.path("a.spectra"));
    EXPECT_EQ(s.file("a.spectra"), "one");
    EXPECT_EQ(outcomes, std::vector<int>{1});
    ASSERT_EQ(s.toasts.toasts().size(), 1u);
    EXPECT_EQ(s.toasts.toasts().back().kind, ui::ToastKind::Success);
    s.doc.detect_changes();
    EXPECT_FALSE(s.doc.is_modified());
}

TEST(DocumentSession, EditsDuringABackgroundSaveStayUnsaved)
{
    BackgroundSaves s("background_edit");
    s.doc.save_to(s.path("a.spectra"));
    s.edit("later");
    s.write_one();
    EXPECT_EQ(s.file("a.spectra"), "");   // the title it had when the save began
    EXPECT_EQ(s.doc.path(), s.path("a.spectra"));
    EXPECT_TRUE(s.doc.is_modified());

    // Data that arrives by itself is no edit, then as always.
    s.doc.save();
    dynamic_cast<LineSeries&>(*s.fig->axes()[0]->series()[0]).append(3.0f, 3.0f);
    s.doc.absorb_external_changes();
    s.write_one();
    EXPECT_EQ(s.file("a.spectra"), "later");
    EXPECT_FALSE(s.doc.is_modified());
}

TEST(DocumentSession, AFailedBackgroundSaveStaysUnsaved)
{
    BackgroundSaves s("background_fail");
    s.edit("one");
    s.fails = true;
    std::optional<bool> outcome;
    s.doc.save_to(s.path("a.spectra"), [&](bool ok) { outcome = ok; });
    s.write_one();
    EXPECT_EQ(outcome, false);
    EXPECT_TRUE(s.doc.is_modified());
    EXPECT_TRUE(s.doc.path().empty());
    EXPECT_TRUE(fs::is_empty(s.dir));
    ASSERT_EQ(s.toasts.toasts().size(), 1u);
    EXPECT_EQ(s.toasts.toasts().back().kind, ui::ToastKind::Error);
    EXPECT_NE(s.toasts.toasts().back().detail.find("no space left"), std::string::npos);
}

TEST(DocumentSession, ASaveDuringASaveTakesTheNewestState)
{
    BackgroundSaves s("background_twice");
    int             done = 0;
    s.edit("one");
    s.doc.save_to(s.path("a.spectra"), [&](bool ok) { done += ok; });
    s.edit("two");
    // Neither asks for a name nor about a file that changed on the disk.
    s.doc.save([&](bool ok) { done += ok; });
    s.doc.save([&](bool ok) { done += ok; });
    s.edit("three");
    s.write_one();
    EXPECT_EQ(s.file("a.spectra"), "one");
    EXPECT_EQ(done, 1);
    EXPECT_TRUE(s.doc.saving());
    s.write_one();
    EXPECT_FALSE(s.doc.saving());
    EXPECT_EQ(s.file("a.spectra"), "three");
    EXPECT_EQ(done, 3);
    EXPECT_EQ(s.captures, 2);
    EXPECT_FALSE(s.doc.is_modified());
    EXPECT_FALSE(s.doc.overwrite_pending());
}

// The figures of a file closed while it was written: what the window shows now
// is another document.
TEST(DocumentSession, ASaveDuringASaveDoesNotReplaceTheFileWithOtherFigures)
{
    BackgroundSaves s("background_other");
    int             asked = 0;
    s.doc.set_ask_save_path_fn(
        [&](const std::string&) -> std::optional<std::string>
        {
            ++asked;
            return std::nullopt;
        });
    s.edit("one");
    s.doc.save_to(s.path("a.spectra"));
    s.fig = figure_with_line();
    s.id  = 2;
    s.edit("other");
    s.go.release();
    EXPECT_FALSE(s.doc.save());
    EXPECT_EQ(asked, 1);
    EXPECT_EQ(s.file("a.spectra"), "one");
    EXPECT_TRUE(s.doc.is_modified());

    // The same for one that waits already.
    s.doc.save_to(s.path("b.spectra"));
    s.write_one();
    ASSERT_EQ(s.doc.path(), s.path("b.spectra"));
    s.edit("other edited");
    s.doc.save();
    s.doc.save();
    s.fig = figure_with_line();
    s.id  = 3;
    s.edit("third");
    s.write_one();
    EXPECT_FALSE(s.doc.saving());
    EXPECT_EQ(s.file("b.spectra"), "other edited");
}

TEST(DocumentSession, ClosingWaitsForABackgroundSave)
{
    BackgroundSaves s("background_close");
    s.edit("one");
    s.doc.save_to(s.path("a.spectra"));
    s.go.release();
    EXPECT_TRUE(s.doc.confirm_close_window({}));
    EXPECT_EQ(s.file("a.spectra"), "one");

    // One that fails is asked about.
    s.edit("two");
    s.fails = true;
    s.doc.save();
    s.go.release();
    EXPECT_FALSE(s.doc.confirm_close_window({}));
    EXPECT_TRUE(s.doc.prompt().is_open());
    EXPECT_EQ(s.file("a.spectra"), "one");

    // Save in that question: it closes once the file is written.  An edit made
    // meanwhile is not in the file, so it asks again.
    s.fails    = false;
    int closes = 0;
    s.doc.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel);
    EXPECT_FALSE(s.doc.confirm_close_window([&] { ++closes; }));
    EXPECT_FALSE(s.doc.resolve_prompt(UnsavedChangesPrompt::Choice::Save));
    s.edit("three");
    s.write_one();
    EXPECT_EQ(closes, 0);
    EXPECT_TRUE(s.doc.prompt().is_open());
    s.doc.resolve_prompt(UnsavedChangesPrompt::Choice::Save);
    s.write_one();
    EXPECT_EQ(closes, 1);
    EXPECT_EQ(s.file("a.spectra"), "three");
}

TEST(DocumentSession, AutosavesInTheBackground)
{
    BackgroundSaves s("background_autosave");
    s.doc.enable_autosave(s.path("auto"));
    s.doc.autosave().set_debounce(std::chrono::seconds(0));
    s.doc.autosave().set_interval(std::chrono::seconds(0));
    const std::string file = s.doc.autosave().autosave_path();
    s.edit("one");
    s.doc.tick_autosave();
    EXPECT_EQ(s.captures, 1);
    EXPECT_FALSE(s.doc.saving());   // nothing the user waits for
    s.write_one();
    EXPECT_TRUE(fs::exists(file));
    EXPECT_TRUE(fs::exists(DocumentSession::recovery_info_path(file)));
    s.doc.tick_autosave();
    EXPECT_EQ(s.captures, 1);

    // A save waits for the autosave.  Both done: no autosave stays behind.
    s.edit("two");
    s.doc.tick_autosave();
    EXPECT_EQ(s.captures, 2);
    s.doc.save_to(s.path("a.spectra"));
    EXPECT_TRUE(s.doc.saving());
    s.write_one();
    s.write_one();
    EXPECT_EQ(s.file("a.spectra"), "two");
    EXPECT_FALSE(fs::exists(file));

    // Discarded while it is written: gone once it is, but an edit made since
    // is autosaved.
    s.edit("three");
    s.doc.tick_autosave();
    EXPECT_EQ(s.captures, 4);
    s.doc.discard_autosave();
    s.edit("four");
    s.go.release();
    s.doc.autosave().set_debounce(std::chrono::hours(1));
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (s.wakes < 4 && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    s.doc.tick_autosave();
    EXPECT_FALSE(fs::exists(file));
    s.doc.autosave().set_debounce(std::chrono::seconds(0));
    EXPECT_TRUE(s.doc.autosave().due());
}

// "Don't Save" while the autosave is written, and the window is gone before the
// next frame: nothing is offered at the next start.
TEST(DocumentSession, ADiscardedAutosaveGoesWithItsWindow)
{
    const fs::path dir = fresh_dir("background_discard");
    std::string    file;
    {
        BackgroundSaves s("background_discard_saves");
        s.doc.enable_autosave(dir.string());
        s.doc.autosave().set_debounce(std::chrono::seconds(0));
        s.doc.autosave().set_interval(std::chrono::seconds(0));
        file = s.doc.autosave().autosave_path();
        s.edit("one");
        s.doc.tick_autosave();
        EXPECT_FALSE(s.doc.confirm_close_window([&] { s.doc.closing(); }));
        s.doc.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave);
        EXPECT_TRUE(s.doc.is_modified());
    }
    EXPECT_FALSE(fs::exists(file));
    EXPECT_FALSE(fs::exists(DocumentSession::recovery_info_path(file)));
    fs::remove_all(dir);
}

// A user who relies on the autosave must hear that there is none.
TEST(DocumentSession, AFailingAutosaveIsSaidOnce)
{
    const fs::path    dir = fresh_dir("autosave_failing");
    const RemoveAtEnd cleanup{dir};
    auto              fig = figure_with_line();
    ui::ToastQueue    toasts;
    DocumentSession   doc;
    doc.set_toasts(&toasts);
    doc.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
    bool fails = true;
    doc.set_encode_fn([&]() -> std::optional<std::string>
                      { return fails ? std::nullopt : std::optional<std::string>("bytes"); });
    doc.enable_autosave(dir.string());
    doc.autosave().set_debounce(std::chrono::seconds(0));
    doc.autosave().set_interval(std::chrono::seconds(0));
    doc.mark_modified();
    for (int i = 0; i < 5; ++i)
        doc.tick_autosave();
    ASSERT_EQ(toasts.toasts().size(), 1u);
    EXPECT_EQ(toasts.toasts().back().kind, ui::ToastKind::Warning);

    fails = false;
    doc.tick_autosave();
    fails = true;
    doc.mark_modified();
    doc.tick_autosave();
    EXPECT_EQ(toasts.toasts().size(), 2u);
}

// The half-written file of a process that ended while it saved is removed;
// that of a running one is left alone.
TEST(DocumentSession, UnfinishedAutosavesOfDeadProcessesAreRemoved)
{
    if (DocumentSession::process_alive(999999))
        GTEST_SKIP() << "test pid is in use";
    const fs::path    dir = fresh_dir("autosave_tmp");
    const RemoveAtEnd cleanup{dir};
    const fs::path    dead  = dir / "autosave-999999-aaaa.spectra.tmp";
    const fs::path    other = dir / "notes.tmp";
    auto              fig   = figure_with_line();
    DocumentSession   running;
    running.set_snapshot_fn([&]() { return snapshot_of({{1, fig.get()}}); });
    running.set_encode_fn([]() { return WorkspaceDocument::encode({"{}", {}}); });
    running.enable_autosave(dir.string());
    running.detect_changes();
    running.mark_modified();
    running.flush_autosave();
    const fs::path live = running.autosave().autosave_path() + ".tmp";
    for (const auto& p : {dead, live, other})
        std::ofstream(p, std::ios::binary) << "x";
    DocumentSession doc;
    doc.enable_autosave(dir.string());
    EXPECT_FALSE(doc.check_recovery());
    EXPECT_FALSE(fs::exists(dead));
    EXPECT_TRUE(fs::exists(live));
    EXPECT_TRUE(fs::exists(other));
}

// QA 2026-12: a recovered workspace forgot which file it was and the prompt
// could not say what it would restore.
TEST(DocumentSession, RecoveryRemembersTheFileAndNamesIt)
{
    const fs::path    dir = fresh_dir("recovery_info");
    const RemoveAtEnd cleanup{dir};
    if (DocumentSession::process_alive(999999))
        GTEST_SKIP() << "test pid is in use";
    const std::string orphan = (dir / "autosave-999999-aaaa.spectra").string();
    std::ofstream(orphan, std::ios::binary) << WorkspaceDocument::encode({"{}", {}});
    DocumentSession::RecoveryInfo info;
    info.original_path = (dir / "session 1.spectra").string();
    info.figures       = 2;
    ASSERT_TRUE(DocumentSession::write_recovery_info(orphan, info));
    // The sidecar is not itself an autosave.
    EXPECT_EQ(DocumentSession::find_orphan_autosaves(dir.string()).size(), 1u);

    const auto back = DocumentSession::read_recovery_info(orphan);
    EXPECT_EQ(back.original_path, info.original_path);
    EXPECT_EQ(back.figures, 2u);
    EXPECT_GT(back.saved_unix, 0);

    ui::ToastQueue  toasts;
    DocumentSession doc;
    doc.set_toasts(&toasts);
    doc.set_open_fn([](const std::string&, size_t&) { return true; });
    doc.enable_autosave(dir.string());
    ASSERT_TRUE(doc.check_recovery());
    ASSERT_EQ(doc.recovery_infos().size(), 1u);
    const std::string q = doc.recovery_question();
    EXPECT_EQ(q.rfind("Restore unsaved changes to session 1.spectra (2 figures, autosaved ", 0), 0u)
        << q;
    EXPECT_EQ(q.back(), '?');

    // Restored into an empty window it is that file again, with unsaved changes.
    EXPECT_EQ(doc.restore_recovery(), 1u);
    EXPECT_EQ(doc.path(), info.original_path);
    EXPECT_TRUE(doc.is_modified());
    doc.discard_autosave();   // saved / Don't Save
    size_t files = 0;
    for (const auto& e : fs::directory_iterator(dir))
        files += e.is_regular_file() && e.path().extension() != ".lock" ? 1 : 0;
    EXPECT_EQ(files, 0u);   // autosave and sidecar are gone

    // Wording for the other cases.
    EXPECT_EQ(DocumentSession::recovery_question({}), "Restore unsaved changes?");
    DocumentSession::RecoveryInfo untitled;
    untitled.figures = 1;
    EXPECT_EQ(DocumentSession::recovery_question({untitled}),
              "Restore unsaved changes to an untitled workspace (1 figure)?");
    EXPECT_EQ(DocumentSession::recovery_question({untitled, untitled}),
              "Restore unsaved changes to 2 workspaces?");
}

// ─── Toasts ──────────────────────────────────────────────────────────────────

TEST(ToastQueue, AutoDismissErrorsStayLongerAndCap)
{
    ui::ToastQueue q;
    const uint64_t ok  = q.success("Saved");
    uint64_t       err = q.error("Could not export", "permission denied");
    EXPECT_EQ(q.size(), 2u);
    EXPECT_NE(ok, err);

    q.update(ui::ToastQueue::DEFAULT_LIFETIME + 0.1f);
    ASSERT_EQ(q.size(), 1u);   // the error stays
    EXPECT_EQ(q.toasts().front().id, err);
    // The same error again is one card, which starts anew.
    q.update(ui::ToastQueue::ERROR_LIFETIME - 5.0f);
    EXPECT_EQ(q.error("Could not export", "permission denied"), err);
    q.update(ui::ToastQueue::ERROR_LIFETIME - 1.0f);
    EXPECT_EQ(q.size(), 1u);
    q.update(2.0f);
    EXPECT_TRUE(q.empty());

    err = q.error("Could not export", "permission denied");
    EXPECT_TRUE(q.dismiss(err));   // click
    EXPECT_TRUE(q.empty());
    EXPECT_FALSE(q.dismiss(err));

    // More than MAX_VISIBLE: the oldest self-dismissing toast goes first.
    const uint64_t first_err = q.error("e1");
    for (int i = 0; i < 10; ++i)
        q.info("i" + std::to_string(i));
    EXPECT_EQ(q.size(), ui::ToastQueue::MAX_VISIBLE);
    EXPECT_EQ(q.toasts().front().id, first_err);

    int      acted = 0;
    uint64_t id    = q.warning("with action");
    EXPECT_TRUE(q.set_action(id, "Show", [&]() { ++acted; }));
    EXPECT_TRUE(q.activate(id));
    EXPECT_EQ(acted, 1);
    EXPECT_FALSE(q.activate(id));
}

// Stepping a value (Ctrl+= three times) shows one toast with the last value.
TEST(ToastQueue, ReplacingToastKeepsOneEntryPerKey)
{
    ui::ToastQueue q;
    q.info("Saved a.spectra");
    const uint64_t first = q.info_replacing("ui_scale", "UI scale 110%");
    q.update(3.0f);
    const uint64_t second = q.info_replacing("ui_scale", "UI scale 125%");
    EXPECT_EQ(first, second);
    ASSERT_EQ(q.size(), 2u);
    EXPECT_EQ(q.toasts()[1].title, "UI scale 125%");
    // The countdown restarts: the replaced toast outlives the older one.
    q.update(2.0f);
    ASSERT_EQ(q.size(), 1u);
    EXPECT_EQ(q.toasts()[0].title, "UI scale 125%");
    q.update(ui::ToastQueue::DEFAULT_LIFETIME);
    EXPECT_TRUE(q.empty());
    // Once gone, the key starts a new toast; other keys do not collide.
    EXPECT_NE(q.info_replacing("ui_scale", "UI scale 100%"), second);
    q.info_replacing("zoom", "Zoom 200%");
    EXPECT_EQ(q.size(), 2u);
}

TEST(ToastQueue, HoverPausesAutoDismiss)
{
    ui::ToastQueue q;
    const uint64_t id = q.info("Hover me");
    q.set_paused(id, true);
    q.update(ui::ToastQueue::DEFAULT_LIFETIME * 2.0f);
    ASSERT_EQ(q.size(), 1u);
    EXPECT_EQ(q.toasts().front().id, id);

    q.set_paused(id, false);
    q.update(ui::ToastQueue::DEFAULT_LIFETIME + 0.1f);
    EXPECT_TRUE(q.empty());
}

// A message that opened under the pointer stayed invisible.
TEST(ToastQueue, FadesInUnderAPointer)
{
    ui::ToastQueue q;
    const uint64_t id = q.info("hovered");
    q.set_paused(id, true);
    for (int i = 0; i < 30; ++i)
        q.update(1.0f / 60.0f);
    ASSERT_EQ(q.size(), 1u);
    EXPECT_FLOAT_EQ(q.toasts()[0].age, ui::ToastQueue::FADE_IN);
}

TEST(ToastQueue, NeedsFramesOnlyWhileSomethingMoves)
{
    ui::ToastQueue q;
    EXPECT_FALSE(q.needs_frames());
    q.success("Saved");
    EXPECT_TRUE(q.needs_frames());   // counting down to dismissal
    q.update(ui::ToastQueue::DEFAULT_LIFETIME + 0.1f);
    EXPECT_FALSE(q.needs_frames());

    q.error("Could not save");
    EXPECT_TRUE(q.needs_frames());   // fading in
    q.update(ui::ToastQueue::ERROR_LIFETIME + 0.1f);
    EXPECT_FALSE(q.needs_frames());

    q.watch_file_write("/nonexistent/spectra_toast.png", "ok", "fail");
    EXPECT_TRUE(q.needs_frames());

    EXPECT_EQ(ui::ToastQueue::folder_detail("/data/runs/a.spectra"), "in /data/runs");
    EXPECT_EQ(ui::ToastQueue::folder_detail("a.spectra"), "a.spectra");
    const std::string long_dir = "/" + std::string(80, 'x') + "/tail";
    const std::string detail   = ui::ToastQueue::folder_detail(long_dir + "/a.png");
    EXPECT_EQ(detail.rfind("in ...", 0), 0u);
    EXPECT_EQ(detail.substr(detail.size() - 5), "/tail");
}

TEST(ToastQueue, WatchedFileWriteBecomesSuccessOrError)
{
    const fs::path dir = fresh_dir("toast_watch");
    ui::ToastQueue q;
    const auto     png = (dir / "a.png").string();
    q.watch_file_write(png, "Exported a.png", "Could not export PNG");
    q.update(0.1f);
    EXPECT_TRUE(q.empty());
    EXPECT_EQ(q.watched_count(), 1u);
    std::ofstream(png) << "x";
    q.update(0.1f);
    ASSERT_EQ(q.size(), 1u);
    EXPECT_EQ(q.toasts().front().kind, ui::ToastKind::Success);
    EXPECT_EQ(q.watched_count(), 0u);

    q.clear();
    q.watch_file_write((dir / "never.png").string(), "ok", "Could not export PNG");
    q.update(ui::ToastQueue::WRITE_TIMEOUT + 0.1f);
    ASSERT_EQ(q.size(), 1u);
    EXPECT_EQ(q.toasts().front().kind, ui::ToastKind::Error);
    fs::remove_all(dir);
}

// ─── CSV export and window title ─────────────────────────────────────────────

TEST(ToastQueue, StackStaysOffAnOpenDialog)
{
    // 1500 px wide window, picker centred (450..1050 x 170..730), a 340 x 140
    // stack wanted at the bottom right of a narrow canvas (over the
    // picker's buttons, S4-20).
    const float margin = 16.0f;
    auto        o = ui::toast_stack_clear_of(744, 690, 340, 140, 450, 170, 1050, 730, 1500, margin);
    EXPECT_FLOAT_EQ(o.x, 1050.0f + margin);   // beside the picker, same height
    EXPECT_FLOAT_EQ(o.y, 690.0f);

    // No room on the right: on the left.
    o = ui::toast_stack_clear_of(744, 690, 340, 140, 450, 170, 1250, 730, 1300, margin);
    EXPECT_FLOAT_EQ(o.x, 450.0f - margin - 340.0f);

    // No room either side: above the picker.
    o = ui::toast_stack_clear_of(300, 690, 340, 140, 100, 300, 900, 730, 1000, margin);
    EXPECT_FLOAT_EQ(o.x, 300.0f);
    EXPECT_FLOAT_EQ(o.y, 300.0f - margin - 140.0f);

    // Clear of the picker: unchanged.
    o = ui::toast_stack_clear_of(1144, 900, 340, 140, 450, 170, 1050, 730, 1500, margin);
    EXPECT_FLOAT_EQ(o.x, 1144.0f);
    EXPECT_FLOAT_EQ(o.y, 900.0f);
}

TEST(ExportFigureCsv, WritesLineSeriesAndRefusesEmptyFigures)
{
    const fs::path dir = fresh_dir("csv");
    auto           fig = figure_with_line();
    fig->axes()[0]->series()[0]->label("a,b");
    std::string error;
    ASSERT_TRUE(export_figure_csv(*fig, (dir / "d.csv").string(), &error)) << error;
    {
        // Scoped: Windows cannot remove the folder while the file is open.
        std::ifstream in(dir / "d.csv");
        std::string   header;
        std::getline(in, header);
        EXPECT_EQ(header, "\"a,b_x\",\"a,b_y\"");
        std::string row;
        std::getline(in, row);
        EXPECT_EQ(row, "0,1");
    }

    Figure empty;
    empty.subplot(1, 1, 1);
    EXPECT_FALSE(export_figure_csv(empty, (dir / "e.csv").string(), &error));
    EXPECT_FALSE(error.empty());
    fs::remove_all(dir);
}

// The ROI tool copies / exports one subplot's rows inside the rectangle's x-range.
TEST(ExportFigureCsv, RegionKeepsOneAxesAndItsXRange)
{
    Figure             fig({.width = 320, .height = 240});
    std::vector<float> xs = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
    std::vector<float> ya = {10.0f, 11.0f, 12.0f, 13.0f, 14.0f};
    std::vector<float> yb = {20.0f, 21.0f, 22.0f, 23.0f, 24.0f};
    fig.subplot(1, 2, 1).line(xs, ya).label("a");
    fig.subplot(1, 2, 2).line(xs, yb).label("b");

    CsvExportOptions o;
    o.only_axes   = {fig.axes()[1].get()};
    o.x_range_set = true;
    o.x_min       = 2.5;   // given in either order
    o.x_max       = 0.5;
    SeriesTableStats  stats;
    const std::string csv = figure_series_table(fig, o, ',', &stats);
    EXPECT_EQ(stats.series, 1u);
    EXPECT_EQ(stats.rows, 2u);
    EXPECT_NE(csv.find("1,21"), std::string::npos) << csv;
    EXPECT_NE(csv.find("2,22"), std::string::npos) << csv;
    EXPECT_EQ(csv.find("23"), std::string::npos) << csv;
    EXPECT_EQ(csv.find("11"), std::string::npos) << csv;   // the other subplot

    // Nothing inside the range: refused with the reason.
    o.x_min = 100.0;
    o.x_max = 200.0;
    std::string    error;
    const fs::path dir = fresh_dir("csv_roi");
    EXPECT_FALSE(export_figure_csv(fig, (dir / "r.csv").string(), o, nullptr, &error));
    EXPECT_NE(error.find("selected x-range"), std::string::npos) << error;
    fs::remove_all(dir);
}

// A large copy is served with INCR on X11, so it pastes everywhere (S6-17):
// no "some apps cannot paste this" note any more.
TEST(CopyTable, LargeCopyIsAPlainCopy)
{
    Figure             fig({.width = 320, .height = 240});
    std::vector<float> xs(40000);
    std::vector<float> ys(40000);
    for (size_t i = 0; i < xs.size(); ++i)
    {
        xs[i] = static_cast<float>(i) * 0.001f;
        ys[i] = 1000.0f + static_cast<float>(i) * 0.123f;
    }
    fig.subplot(1, 1, 1).line(xs, ys).label("big");

    ui::ToastQueue toasts;
    std::string    copied;
    const auto     set_clip = [&copied](const char* text) { copied = text; };
    ASSERT_TRUE(CsvExportDialog::copy_table(fig, CsvExportOptions{}, &toasts, set_clip));
    ASSERT_GT(copied.size(), 256u * 1024u);
    ASSERT_FALSE(toasts.empty());
    EXPECT_EQ(toasts.toasts().back().kind, ui::ToastKind::Success);
    EXPECT_EQ(toasts.toasts().back().detail, "All rows, tab-separated");

    // A small copy keeps the short message.
    Figure             small({.width = 320, .height = 240});
    std::vector<float> sx = {0.0f, 1.0f};
    std::vector<float> sy = {2.0f, 3.0f};
    small.subplot(1, 1, 1).line(sx, sy).label("s");
    ASSERT_TRUE(CsvExportDialog::copy_table(small, CsvExportOptions{}, &toasts, set_clip));
    EXPECT_EQ(toasts.toasts().back().detail.find("File > Export"), std::string::npos);
}

TEST(WindowTitle, ShowsDocumentAndModifiedMarker)
{
    EXPECT_EQ(window_title_for_document("Figure 1", "", false), "Figure 1 — Spectra");
    EXPECT_EQ(window_title_for_document("Figure 1", "a.spectra", false),
              "Figure 1 — a.spectra — Spectra");
    EXPECT_EQ(window_title_for_document("Figure 1", "a.spectra", true),
              "• Figure 1 — a.spectra — Spectra");
    EXPECT_EQ(window_title_for_document("", "", true), "• Spectra");
}

// S7-39 follow-up: spectra-px4 and spectra-ros were titled "Figure 1 —
// Spectra".  They name themselves and what they have open.
TEST(WindowTitle, AdapterAppsNameThemselvesAndTheirDocument)
{
    spectra::test::MainAppWindow app;
    EXPECT_EQ(WindowManager::os_title(*app.ui), "Figure 1 — Spectra");

    std::string open_log;
    app.ui->title_app_name = "Spectra PX4";
    app.ui->title_document = [&open_log]() { return open_log; };
    EXPECT_EQ(WindowManager::os_title(*app.ui), "Spectra PX4");
    open_log = "flight.ulg";
    EXPECT_EQ(WindowManager::os_title(*app.ui), "flight.ulg — Spectra PX4");
}

// ─── File menu / command wiring through a real window context ────────────────

namespace
{

class NullBackend : public Backend
{
   public:
    bool           init(bool) override { return true; }
    void           shutdown() override {}
    void           wait_idle() override {}
    bool           create_surface(void*) override { return true; }
    bool           create_swapchain(uint32_t, uint32_t) override { return true; }
    bool           recreate_swapchain(uint32_t, uint32_t) override { return true; }
    bool           create_offscreen_framebuffer(uint32_t, uint32_t) override { return true; }
    PipelineHandle create_pipeline(PipelineType) override { return PipelineHandle{1}; }
    BufferHandle   create_buffer(BufferUsage, size_t) override { return BufferHandle{1}; }
    void           destroy_buffer(BufferHandle) override {}
    void           upload_buffer(BufferHandle, const void*, size_t, size_t) override {}
    TextureHandle  create_texture(uint32_t, uint32_t, const uint8_t*) override
    {
        return TextureHandle{1};
    }
    void     destroy_texture(TextureHandle) override {}
    bool     begin_frame(FrameProfiler*) override { return true; }
    void     end_frame(FrameProfiler*) override {}
    void     begin_render_pass(const Color&) override {}
    void     end_render_pass() override {}
    void     bind_pipeline(PipelineHandle) override {}
    void     bind_buffer(BufferHandle, uint32_t) override {}
    void     bind_index_buffer(BufferHandle) override {}
    void     bind_texture(TextureHandle, uint32_t) override {}
    void     push_constants(const SeriesPushConstants&) override {}
    void     set_viewport(float, float, float, float) override {}
    void     set_scissor(int32_t, int32_t, uint32_t, uint32_t) override {}
    void     set_line_width(float) override {}
    void     draw(uint32_t, uint32_t) override {}
    void     draw_instanced(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void     draw_indexed(uint32_t, uint32_t, int32_t) override {}
    bool     readback_framebuffer(uint8_t*, uint32_t, uint32_t) override { return false; }
    uint32_t swapchain_width() const override { return 0; }
    uint32_t swapchain_height() const override { return 0; }
};

class FileModelFixture : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        // Recent files and autosaves go to a private config dir.
        if (const char* v = std::getenv("SPECTRA_CONFIG_DIR"))
            old_config_dir_ = v;
        config_dir_ = fresh_dir("config");
    #ifdef _WIN32
        _putenv_s("SPECTRA_CONFIG_DIR", config_dir_.string().c_str());
    #else
        setenv("SPECTRA_CONFIG_DIR", config_dir_.string().c_str(), 1);
    #endif
        ui::ThemeManager::set_current(&theme_mgr_);
        theme_mgr_.ensure_initialized();
        renderer_ = std::make_unique<Renderer>(backend_, theme_mgr_);
        session_  = std::make_unique<SessionRuntime>(backend_, *renderer_, registry_);
    }
    void TearDown() override
    {
        ui_ctx_.reset();
        session_.reset();
        renderer_.reset();
        ui::ThemeManager::set_current(nullptr);
    #ifdef _WIN32
        _putenv_s("SPECTRA_CONFIG_DIR", old_config_dir_.c_str());
    #else
        if (old_config_dir_.empty())
            unsetenv("SPECTRA_CONFIG_DIR");
        else
            setenv("SPECTRA_CONFIG_DIR", old_config_dir_.c_str(), 1);
    #endif
        fs::remove_all(config_dir_);
    }

    WindowUIContext& build(FigureId initial, bool with_imgui = false)
    {
        WindowUIContextBuildOptions options;
        options.registry                 = &registry_;
        options.theme_mgr                = &theme_mgr_;
        options.initial_figure_id        = initial;
        options.active_figure            = &active_figure_;
        options.active_figure_id         = &active_figure_id_;
        options.session                  = session_.get();
        options.on_window_close_request  = [this]() { ++window_close_requests_; };
        options.create_imgui_integration = with_imgui;
        ui_ctx_                          = build_window_ui_context(options);
        return *ui_ctx_;
    }

    // How the frame loop tracks changes: the user's, then the program's.
    static void frame(WindowUIContext& ui)
    {
        ui.document.detect_changes();
        ui.document.absorb_external_changes();
    }

    // What WindowRuntime does after a frame: series and axes leave now.
    static void end_frame(WindowUIContext& ui)
    {
        ui.imgui_ui->flush_deferred_series_removals();
        if (ui.ops_undo)
            ui.ops_undo->apply_deferred();
    }

    NullBackend                      backend_;
    ui::ThemeManager                 theme_mgr_;
    FigureRegistry                   registry_;
    std::unique_ptr<Renderer>        renderer_;
    std::unique_ptr<SessionRuntime>  session_;
    std::unique_ptr<WindowUIContext> ui_ctx_;
    Figure*                          active_figure_         = nullptr;
    FigureId                         active_figure_id_      = INVALID_FIGURE_ID;
    int                              window_close_requests_ = 0;
    fs::path                         config_dir_;
    std::string                      old_config_dir_;
};

}   // namespace

TEST_F(FileModelFixture, FileCommandsAndShortcuts)
{
    auto& ui = build(INVALID_FIGURE_ID);
    struct Expect
    {
        const char* id;
        const char* shortcut;
    };
    const Expect expected[] = {
        {"file.open", "Ctrl+O"},
        {"file.save", "Ctrl+S"},
        {"file.save_as", "Ctrl+Shift+S"},
        {"file.export_again", "Ctrl+E"},
        {"file.export_dialog", "Ctrl+Shift+E"},
        {"file.export_png", ""},
        {"file.export_svg", ""},
        {"file.export_pdf", "Ctrl+Alt+E"},
        {"file.export_html", ""},
        {"file.export_csv", ""},
        {"figure.close", "Ctrl+W"},
    };
    for (const auto& e : expected)
    {
        const Command* cmd = ui.cmd_registry.find(e.id);
        ASSERT_NE(cmd, nullptr) << e.id;
        EXPECT_EQ(cmd->category, std::string(e.id).rfind("file.", 0) == 0 ? "File" : "Figure");
        if (*e.shortcut)
        {
            EXPECT_EQ(ui.shortcut_mgr.command_for_shortcut(Shortcut::from_string(e.shortcut)), e.id)
                << e.shortcut;
        }
    }
    // Ctrl+S no longer exports a PNG.
    EXPECT_NE(ui.shortcut_mgr.command_for_shortcut(Shortcut::from_string("Ctrl+S")),
              "file.export_png");
}

TEST_F(FileModelFixture, FileMenuHasOpenSaveAndExportSubmenu)
{
    auto& ui = build(INVALID_FIGURE_ID, true);
    ASSERT_NE(ui.app_shell, nullptr);
    ui.app_shell->ensure_initialized();
    auto& bar = ui.app_shell->menu_bar();
    ui::shell::SpectraAppShell::sync_recent_layouts_menu(bar, ui.imgui_ui.get());

    std::vector<std::string>     labels;
    const ui::shell::MenuAction* exp    = nullptr;
    const ui::shell::MenuAction* recent = nullptr;
    for (const auto& item : bar.menu("File").items())
    {
        labels.push_back(item.label);
        if (item.label == ui::shell::SpectraAppShell::EXPORT_MENU)
            exp = &item;
        if (item.label == ui::shell::SpectraAppShell::RECENT_LAYOUTS_MENU)
            recent = &item;
    }
    // One save concept: no Save Workspace / Save Figure / Load Workspace items.
    for (const char* gone :
         {"Save Workspace", "Load Workspace", "Save Figure...", "Load Figure...", "Export PNG"})
        EXPECT_EQ(std::find(labels.begin(), labels.end(), gone), labels.end()) << gone;
    for (const char* want :
         {"Open...", "Open Log...", "Open Recent", "Save", "Save As...", "Export", "Exit"})
        EXPECT_NE(std::find(labels.begin(), labels.end(), want), labels.end()) << want;
    EXPECT_LT(std::find(labels.begin(), labels.end(), "Open...") - labels.begin(),
              std::find(labels.begin(), labels.end(), "Save") - labels.begin());

    ASSERT_NE(recent, nullptr);
    EXPECT_TRUE(recent->cascade);
    ASSERT_FALSE(recent->submenu.empty());
    EXPECT_EQ(recent->submenu.front().label, "No Recent Files");

    ASSERT_NE(exp, nullptr);
    EXPECT_TRUE(exp->cascade);
    std::vector<std::string> export_ids;
    for (const auto& sub : exp->submenu)
        export_ids.push_back(sub.command_id);
    for (const char* id : {"file.export_dialog",
                           "file.export_again",
                           "file.export_png",
                           "file.export_svg",
                           "file.export_pdf",
                           "file.export_html",
                           "file.export_csv"})
        EXPECT_NE(std::find(export_ids.begin(), export_ids.end(), id), export_ids.end()) << id;
    // The dialog with size / DPI / theme / style comes first.
    ASSERT_FALSE(exp->submenu.empty());
    EXPECT_EQ(exp->submenu.front().command_id, "file.export_dialog");
    // The empty window (start page) has nothing to export: every item is
    // greyed, the layout too (QA S6-28); run anyway, the layout says why.
    for (const auto& sub : exp->submenu)
    {
        if (!sub.separator)
        {
            EXPECT_TRUE(sub.enabled && !sub.enabled()) << sub.command_id;
        }
    }
    ASSERT_TRUE(ui.cmd_registry.execute("file.save_layout"));
    ASSERT_FALSE(ui.toasts.empty());
    EXPECT_EQ(ui.toasts.toasts().back().title, "Nothing to export");

    // The command bar draws Export as a cascading submenu with shortcuts.
    const auto items =
        ui::shell::to_imgui_menu_items(bar.menu("File").items(), bar.shortcut_resolver());
    const ImGuiIntegration::MenuItem* exp_item  = nullptr;
    const ImGuiIntegration::MenuItem* save_item = nullptr;
    for (const auto& it : items)
    {
        if (it.label == "Export")
            exp_item = &it;
        if (it.label == "Save")
            save_item = &it;
    }
    ASSERT_NE(exp_item, nullptr);
    ASSERT_GE(exp_item->children.size(), 4u);
    EXPECT_EQ(exp_item->children[0].label, "Export Figure...");
    EXPECT_EQ(exp_item->children[0].shortcut, shown("Ctrl+Shift+E"));
    EXPECT_EQ(exp_item->children[1].label, "Export Again");
    EXPECT_EQ(exp_item->children[1].shortcut, shown("Ctrl+E"));
    ASSERT_NE(save_item, nullptr);
    EXPECT_EQ(save_item->shortcut, shown("Ctrl+S"));

    // Open Recent lists saved files once there are some.
    const fs::path dir = fresh_dir("menu_recent");
    std::ofstream(dir / "a.spectra") << "{}";
    ui.layout_session.recent().push((dir / "a.spectra").string());
    ui::shell::SpectraAppShell::sync_recent_layouts_menu(bar, ui.imgui_ui.get());
    for (const auto& item : bar.menu("File").items())
    {
        if (item.label == ui::shell::SpectraAppShell::RECENT_LAYOUTS_MENU)
        {
            ASSERT_FALSE(item.submenu.empty());
            EXPECT_EQ(item.submenu.front().label, "a.spectra");
        }
    }
    ui.layout_session.recent().clear();
    fs::remove_all(dir);
}

// One name per command (QA S6-24): the plot's right-click menu, the menu bar
// and the command palette called the same command "Copy as Image" / "Copy
// Figure to Clipboard" / "Copy Image", "Fit Active Axes" / "Autoscale Axes",
// "Previous View" / "Back (Previous View)", "Link X Axes" / "Link X-Axis".
TEST_F(FileModelFixture, CommandsHaveOneNameInMenusPaletteAndContextMenu)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id, true);
    ASSERT_NE(ui.app_shell, nullptr);
    ui.app_shell->ensure_initialized();
    auto label_of = [&ui](const char* cmd_id) -> std::string
    {
        const Command* c = ui.cmd_registry.find(cmd_id);
        return c ? c->label : std::string();
    };
    const std::vector<const char*> ids = {"view.autofit",
                                          "view.back",
                                          "view.forward",
                                          "file.copy_to_clipboard"};

    AxesContextMenuState state;
    state.has_multiple_axes = true;
    const auto items        = build_axes_context_menu(state, &ui.cmd_registry);
    for (const char* cmd_id : ids)
    {
        bool found = false;
        for (const auto& it : items)
        {
            if (it.kind == AxesMenuItemKind::Command && it.command_id == cmd_id)
            {
                found = true;
                EXPECT_EQ(it.label, label_of(cmd_id)) << cmd_id;
            }
        }
        EXPECT_TRUE(found) << cmd_id << " is not in the plot's context menu";
    }
    for (const auto& it : items)
    {
        if (it.kind == AxesMenuItemKind::LinkX)
        {
            EXPECT_EQ(it.label, label_of("axes.link_x"));
        }
        if (it.kind == AxesMenuItemKind::LinkY)
        {
            EXPECT_EQ(it.label, label_of("axes.link_y"));
        }
        if (it.kind == AxesMenuItemKind::LinkBoth)
        {
            EXPECT_EQ(it.label, label_of("axes.link_all"));
        }
    }

    auto& bar = ui.app_shell->menu_bar();
    for (const auto& menu : bar.menu_names())
    {
        for (const auto& action : bar.menu(menu).items())
        {
            for (const char* cmd_id : ids)
            {
                if (action.command_id == cmd_id)
                {
                    EXPECT_EQ(action.label, label_of(cmd_id)) << menu << " > " << cmd_id;
                }
            }
        }
    }
}

TEST_F(FileModelFixture, SaveThenOpenRestoresFiguresWithData)
{
    const fs::path dir = fresh_dir("roundtrip");
    auto           fig = figure_with_line();
    fig->axes()[0]->title("Pressure");
    fig->axes()[0]->presented_buffer(1.5f);   // a live plot keeps its time window
    const FigureId id = registry_.register_figure(std::move(fig));
    auto&          ui = build(id);
    ASSERT_EQ(ui.fig_mgr->count(), 1u);
    ui.fig_mgr->set_title(id, "Run 7");

    const std::string path = (dir / "run.spectra").string();
    ui.document.adopt_opened(path);
    ASSERT_TRUE(ui.cmd_registry.execute("file.save"));
    ASSERT_EQ(WorkspaceDocument::sniff_file(path), SpectraFileKind::WorkspaceDocument);
    EXPECT_FALSE(ui.document.is_modified());
    ASSERT_FALSE(ui.layout_session.recent().empty());
    EXPECT_EQ(fs::path(ui.layout_session.recent().entries().front()).filename(), "run.spectra");

    // A second, empty window opens it: figure, data and tab title come back,
    // and the window adopts the file (clean, same path).
    ui_ctx_.reset();
    auto& ui2 = build(INVALID_FIGURE_ID);
    ASSERT_EQ(ui2.fig_mgr->count(), 0u);
    ASSERT_TRUE(ui2.open_file_fn);
    ASSERT_TRUE(ui2.open_file_fn(path));
    ASSERT_EQ(ui2.fig_mgr->count(), 1u);
    const FigureId new_id = ui2.fig_mgr->figure_ids()[0];
    EXPECT_EQ(ui2.fig_mgr->get_title(new_id), "Run 7");
    Figure* back = registry_.get(new_id);
    ASSERT_NE(back, nullptr);
    ASSERT_EQ(back->axes().size(), 1u);
    EXPECT_EQ(back->axes()[0]->get_title(), "Pressure");
    EXPECT_TRUE(back->axes()[0]->is_presented_buffer_following());
    EXPECT_FLOAT_EQ(back->axes()[0]->presented_buffer_seconds(), 1.5f);
    ASSERT_EQ(back->axes()[0]->series().size(), 1u);
    auto* line = dynamic_cast<LineSeries*>(back->axes()[0]->series()[0].get());
    ASSERT_NE(line, nullptr);
    ASSERT_EQ(line->point_count(), 3u);
    EXPECT_FLOAT_EQ(line->y_data()[1], 4.0f);
    EXPECT_EQ(ui2.document.path(), path);
    ui2.document.detect_changes();
    EXPECT_FALSE(ui2.document.is_modified());
    EXPECT_EQ(ui2.toasts.toasts().back().kind, ui::ToastKind::Success);

    // Opening a missing file fails with an error toast.
    EXPECT_FALSE(ui2.open_file_fn((dir / "gone.spectra").string()));
    EXPECT_EQ(ui2.toasts.toasts().back().kind, ui::ToastKind::Error);
    fs::remove_all(dir);
}

// One more column can be plotted after the workspace was opened again, also
// when it moved together with its data.
TEST_F(FileModelFixture, AReopenedWorkspaceListsItsDataFiles)
{
    const fs::path dir     = fresh_dir("sources");
    const fs::path project = dir / "project";
    const fs::path moved   = dir / "moved";
    fs::create_directories(project / "data");
    std::ofstream(project / "data" / "imu.csv") << "t,ax\n0,1\n1,2\n";
    {
        auto& ui = build(registry_.register_figure(figure_with_line()), true);
        ASSERT_NE(ui.data_sidebar.csv_provider(), nullptr);
        ASSERT_NE(
            ui.data_sidebar.csv_provider()->open_file((project / "data" / "imu.csv").string()),
            0u);
        ui.document.adopt_opened((project / "run.spectra").string());
        ASSERT_TRUE(ui.cmd_registry.execute("file.save"));
        ui_ctx_.reset();
    }
    fs::rename(project, moved);

    auto& ui = build(INVALID_FIGURE_ID, true);
    ASSERT_TRUE(ui.open_file_fn((moved / "run.spectra").string()));
    EXPECT_EQ(ui.data_sidebar.files(),
              std::vector<std::string>{(moved / "data" / "imu.csv").string()});
    std::vector<ui::data_sidebar::DataSource> sources;
    ui.data_sidebar.csv_provider()->list_sources(sources);
    ASSERT_EQ(sources.size(), 1u);
    EXPECT_EQ(sources[0].name, "imu.csv");
    EXPECT_EQ(sources[0].state, ui::data_sidebar::DataSource::State::NotLoaded);
    ui_ctx_.reset();
    fs::remove_all(dir);
}

// The files that are followed are saved with the figures: which ones, in the file and in
// an exported layout.
TEST_F(FileModelFixture, FollowedFilesAreSavedWithTheirFigures)
{
    const fs::path dir = fresh_dir("followed");
    std::ofstream(dir / "log.csv") << "t,ax\n0,1\n1,2\n";
    std::ofstream(dir / "still.csv") << "t,ax\n0,1\n1,2\n";
    const std::string saved  = (dir / "run.spectra").string();
    const std::string log    = (dir / "log.csv").string();
    const auto        follow = [this]
    {
        return std::make_unique<CsvFollowHost>(
            registry_,
            [this]
            {
                return ui_ctx_ ? std::vector<WindowUIContext*>{ui_ctx_.get()}
                               : std::vector<WindowUIContext*>{};
            },
            std::function<void()>{});
    };
    const auto plot = [&](Figure& fig, const std::string& path)
    { ASSERT_NE(plot_csv_column(*fig.axes()[0], parse_csv(path), path, 0, 1), nullptr); };
    {
        const FigureId id   = registry_.register_figure(figure_with_line());
        auto&          ui   = build(id, true);
        active_figure_      = registry_.get(id);
        const auto* command = ui.cmd_registry.find("data.follow_files");
        ASSERT_NE(command, nullptr);
        EXPECT_EQ(command->unavailable_reason(), "Files cannot be followed in this window");
        const auto host = follow();
        EXPECT_EQ(command->unavailable_reason(), "No curve of the figure is from a CSV file");
        plot(*active_figure_, log);
        plot(*active_figure_, (dir / "still.csv").string());
        host->update();
        EXPECT_EQ(command->unavailable_reason(), "");
        EXPECT_FALSE(command->checked());
        ui.document.adopt_opened({});
        ASSERT_FALSE(ui.document.is_modified());
        ASSERT_TRUE(ui.cmd_registry.execute("data.follow_files"));
        EXPECT_FALSE(ui.document.is_modified()) << "there is no file to save it in";
        EXPECT_TRUE(command->checked());
        EXPECT_TRUE(host->follows(log));
        host->choose((dir / "still.csv").string(), false);
        EXPECT_FALSE(command->checked()) << "not all of them";

        // The windows are drawn again for new rows, and only for them.
        const auto idle = [&]
        {
            for (int i = 0; i < 60; ++i)
            {
                host->update();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return !host->update();
        };
        EXPECT_TRUE(idle());
        std::ofstream(log, std::ios::app) << "2,3\n";
        const auto end   = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        bool       drawn = false;
        while (!drawn && std::chrono::steady_clock::now() < end)
        {
            drawn = host->update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        EXPECT_TRUE(drawn);
        const auto& curve = *active_figure_->axes()[0]->series()[1];
        EXPECT_EQ(dynamic_cast<const LineSeries&>(curve).point_count(), 3u);

        // It is a change of the file that the window has, and not of an unsaved one.
        ui.document.adopt_opened(saved);
        frame(ui);
        EXPECT_FALSE(ui.document.is_modified());
        host->choose((dir / "still.csv").string(), true);
        EXPECT_TRUE(ui.document.is_modified());
        host->choose((dir / "still.csv").string(), false);
        ASSERT_TRUE(ui.cmd_registry.execute("file.save"));

        const bool native = native_dialogs_enabled();
        set_native_dialogs_enabled(false);
        auto& dialogs = FileDialogService::instance();
        ASSERT_TRUE(ui.cmd_registry.execute("file.save_layout"));
        dialogs.set_prompt_text((dir / "layout.spectra").string());
        EXPECT_TRUE(dialogs.submit_prompt());
        set_native_dialogs_enabled(native);
        WorkspaceData layout;
        EXPECT_TRUE(Workspace::load((dir / "layout.spectra").string(), layout));
        EXPECT_EQ(layout.followed_files, std::vector<std::string>{"log.csv"});
        ui_ctx_.reset();
    }
    auto& ui   = build(INVALID_FIGURE_ID, true);
    auto  host = follow();
    ASSERT_TRUE(ui.open_file_fn(saved));
    host->update();
    EXPECT_TRUE(host->follows(log));
    EXPECT_FALSE(host->follows((dir / "still.csv").string()));
    EXPECT_FALSE(ui.document.is_modified());
    // Its thread reads the files, and Windows does not delete an open file.
    host.reset();
    ui_ctx_.reset();
    fs::remove_all(dir);
}

// What a formula made of a followed file stays as it is: said by name, not left to be seen.
TEST_F(FileModelFixture, AMessageNamesTheCurvesThatDoNotFollow)
{
    const fs::path    dir = fresh_dir("left_behind");
    const std::string log = (dir / "log.csv").string();
    std::ofstream(log) << "t,ax\n0,1\n1,2\n";
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id, true);
    Axes&          ax = *registry_.get(id)->axes_mut()[0];
    ax.series_mut()[0]->label("ax * 2");
    ASSERT_NE(plot_csv_column(ax, parse_csv(log), log, 0, 1), nullptr);
    {
        CsvFollowHost host(registry_, [&ui] { return std::vector<WindowUIContext*>{&ui}; }, {});
        const auto    told = [&](const std::string& title, const std::string& detail)
        {
            const auto end   = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            const auto shown = [&]
            {
                return std::ranges::any_of(ui.toasts.toasts(),
                                           [&](const ui::Toast& t)
                                           { return t.title == title && t.detail == detail; });
            };
            while (!shown() && std::chrono::steady_clock::now() < end)
            {
                host.update();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return shown();
        };
        host.choose(log, true);
        const auto rows = [&]
        { return dynamic_cast<const LineSeries&>(*ax.series()[1]).point_count(); };
        for (int i = 0; i < 400 && !host.files().rows_of(log, {}); ++i)
        {
            host.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::ofstream(log, std::ios::app) << "2,3\n";
        EXPECT_TRUE(told("Not every curve follows log.csv", "Not updated: ax * 2"));
        EXPECT_EQ(rows(), 3u);
        std::ofstream(log) << "t,ax\n0,7\n";
        EXPECT_TRUE(told("log.csv was written again",
                         "1 curve shows what is in it now\nNot updated: ax * 2"));
    }
    ui_ctx_.reset();
    fs::remove_all(dir);
}

// `my_program | spectra -`: opened once there is a row, and its end is said.
TEST_F(FileModelFixture, StandardInputOpensWithItsFirstRows)
{
    auto&         ui = build(INVALID_FIGURE_ID, true);
    CsvFollowHost host(registry_, [&ui] { return std::vector<WindowUIContext*>{&ui}; }, {});
    EXPECT_EQ(ui.csv_follow, &host) << "for a file that is opened at the start";
    const auto until = [&](const std::function<bool()>& done)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!done() && std::chrono::steady_clock::now() < end)
        {
            host.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return done();
    };
    const auto told = [&](const std::string& title, const std::string& detail)
    {
        return std::ranges::any_of(ui.toasts.toasts(),
                                   [&](const ui::Toast& t)
                                   { return t.title == title && t.detail == detail; });
    };
    // Hands out one text per read, then the end, once `go` allows it.
    struct Input
    {
        std::vector<std::string>  texts;
        std::counting_semaphore<> go{0};
        size_t                    next = 0;
    };
    const auto start = [](const std::shared_ptr<Input>& input)
    {
        std::string error;
        auto        spool = StdinSpool::start(
            [input](char* buffer, std::size_t size) -> std::size_t
            {
                input->go.acquire();
                if (input->next == input->texts.size())
                    return 0;
                return input->texts[input->next++].copy(buffer, size);
            },
            error);
        EXPECT_NE(spool, nullptr) << error;
        return spool;
    };

    std::vector<std::string> opened;
    const auto               open  = [&](const std::string& path) { opened.push_back(path); };
    const auto               input = std::make_shared<Input>();
    input->texts                   = {"t,v\n", "0,1\n1,2\n"};
    const auto spool               = start(input);
    host.read_input(spool, open);
    input->go.release();
    until([end = std::chrono::steady_clock::now() + std::chrono::milliseconds(50)]
          { return std::chrono::steady_clock::now() > end; });
    EXPECT_TRUE(opened.empty()) << "only the names of the columns are there";
    input->go.release();
    ASSERT_TRUE(until([&] { return !opened.empty(); }));
    EXPECT_EQ(opened, std::vector<std::string>{spool->path()});
    EXPECT_TRUE(host.follows(spool->path()));
    EXPECT_EQ(ui.data_sidebar.files(), opened) << "to open it again";
    // The column picker read it before the last row came.
    ui.data_sidebar.csv_provider()->add_file(spool->path(), parse_csv_text("t,v\n0,1\n"));
    host.update();
    EXPECT_EQ(ui.data_sidebar.csv_provider()->file_at(spool->path())->data->num_rows, 2u);
    input->go.release();
    EXPECT_TRUE(until([&] { return told("The input has ended", "It had 2 rows"); }));

    // It is gone with the program: no file remembers it.
    const std::string file = (fresh_dir("input") / "input.spectra").string();
    const FigureId    id   = registry_.register_figure(figure_with_line());
    ui.fig_mgr->add_figure(id, FigureState(id, registry_.get(id)));
    ASSERT_NE(plot_csv_column(*registry_.get(id)->axes()[0],
                              parse_csv(spool->path()),
                              spool->path(),
                              0,
                              1),
              nullptr);
    ui.document.adopt_opened(file);
    ASSERT_TRUE(ui.cmd_registry.execute("file.save"));
    std::string               bytes;
    WorkspaceDocumentContents contents;
    ASSERT_TRUE(WorkspaceDocument::read_file(file, bytes));
    ASSERT_TRUE(WorkspaceDocument::decode(bytes, contents));
    EXPECT_EQ(contents.workspace_json.find("source_files"), std::string::npos);
    EXPECT_EQ(contents.workspace_json.find("followed_files"), std::string::npos);

    // Nothing came.
    opened.clear();
    const auto empty = std::make_shared<Input>();
    empty->go.release();
    host.read_input(start(empty), open);
    EXPECT_TRUE(
        until([&] { return told("There was no data on standard input", "File is empty"); }));
    EXPECT_TRUE(opened.empty());
    fs::remove_all(fs::path(file).parent_path());
}

// The panes of a split view come back with their own figures, whatever ids the
// figures had and get: from a file, a layout, the autosave of a crash and the
// session state.
TEST_F(FileModelFixture, SplitPanesComeBackWithTheirFigures)
{
    if (DocumentSession::process_alive(999999))
        GTEST_SKIP() << "test pid is in use";
    const fs::path dir      = fresh_dir("split_panes");
    const auto     path     = (dir / "split.spectra").string();
    const auto     layout   = (dir / "layout.spectra").string();
    const fs::path recovery = dir / "recovery";
    fs::create_directories(recovery);

    // "Closed" was the first figure.  Of the others, "Left" has a pane, and
    // "Behind" and "Right" are the tabs of the other one.
    const FigureId closed = registry_.register_figure(figure_with_line());
    const FigureId left   = registry_.register_figure(figure_with_line());
    const FigureId behind = registry_.register_figure(figure_with_line());
    const FigureId right  = registry_.register_figure(figure_with_line());
    {
        auto& ui = build(closed);
        for (const FigureId id : {left, behind, right})
            ui.fig_mgr->add_figure(id, FigureState{});
        ui.fig_mgr->remove_figure(closed);
        ui.fig_mgr->set_title(left, "Left");
        ui.fig_mgr->set_title(behind, "Behind");
        ui.fig_mgr->set_title(right, "Right");
        ui.dock_system.split_view().root()->sync_figures(std::vector<FigureId>{left});
        ui.dock_system.set_active_figure_index(left);
        ASSERT_NE(ui.dock_system.split_right(behind), nullptr);
        ui.dock_system.split_view().pane_for_figure(behind)->add_figure(right);
        ui.dock_system.set_active_figure_index(right);
        ASSERT_EQ(ui.fig_mgr->active_index(), right);

        ui.document.enable_autosave(dir.string());
        ui.document.autosave().set_debounce(std::chrono::seconds(0));
        ui.document.autosave().set_interval(std::chrono::seconds(0));
        frame(ui);
        registry_.get(left)->axes()[0]->title("edited");
        ui.document.detect_changes();
        ui.document.tick_autosave();
        fs::copy_file(ui.document.autosave().autosave_path(),
                      recovery / "autosave-999999-aaaa.spectra");

        ASSERT_TRUE(ui.document.save_to(path));
        active_figure_ = registry_.get(right);
        ASSERT_TRUE(ui.cmd_registry.execute("file.save_workspace"));

        std::string               bytes;
        WorkspaceDocumentContents contents;
        WorkspaceData             data;
        ASSERT_TRUE(WorkspaceDocument::read_file(path, bytes));
        ASSERT_TRUE(WorkspaceDocument::decode(bytes, contents));
        ASSERT_TRUE(Workspace::deserialize_json(contents.workspace_json, data));
        Workspace::make_layout(data);
        ASSERT_TRUE(Workspace::save(layout, data));
    }

    const std::pair<const char*, std::function<bool(WindowUIContext&)>> ways[] = {
        {"file", [&](WindowUIContext& ui) { return ui.open_file_fn(path); }},
        {"layout", [&](WindowUIContext& ui) { return ui.open_file_fn(layout); }},
        {"recovery",
         [&](WindowUIContext& ui)
         {
             ui.document.enable_autosave(recovery.string());
             return ui.document.check_recovery() && ui.document.restore_recovery() == 1u;
         }},
        {"session state",
         [&](WindowUIContext& ui) { return ui.cmd_registry.execute("file.load_workspace"); }},
    };
    for (const auto& [name, open] : ways)
    {
        SCOPED_TRACE(name);
        ui_ctx_.reset();
        active_figure_ = nullptr;
        auto& ui       = build(INVALID_FIGURE_ID);
        ASSERT_TRUE(open(ui));
        ui.fig_mgr->process_pending();
        ASSERT_EQ(ui.fig_mgr->count(), 3u);

        const auto title = [&ui](FigureId id)
        { return ui.fig_mgr->get_figure(id) ? ui.fig_mgr->get_title(id) : "not here"; };
        std::vector<std::vector<std::string>> tabs;
        std::vector<std::string>              shown;
        for (const SplitPane* pane : ui.dock_system.split_view().all_panes())
        {
            tabs.emplace_back();
            for (const FigureId id : pane->figure_indices())
                tabs.back().push_back(title(id));
            shown.push_back(title(pane->figure_index()));
        }
        EXPECT_EQ(tabs, (std::vector<std::vector<std::string>>{{"Left"}, {"Behind", "Right"}}));
        EXPECT_EQ(shown, (std::vector<std::string>{"Left", "Right"}));
        EXPECT_EQ(ui.fig_mgr->get_title(ui.fig_mgr->active_index()), "Right");
    }
    ui_ctx_.reset();
    fs::remove_all(dir);
}

// Live samples a plugin appends in its background tick are not the user's
// edit: the title said modified and closing asked about changes nobody made.
TEST_F(FileModelFixture, LiveSamplesOfAPluginAreNotAnEdit)
{
    const FigureId id   = registry_.register_figure(figure_with_line());
    auto&          ui   = build(id);
    auto&          ax   = *registry_.get(id)->axes()[0];
    auto*          line = dynamic_cast<LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    float t = 10.0f;
    ui.add_background_tick(
        [&]()
        {
            line->append(t, t);
            t += 1.0f;
            return true;
        });
    ui.document.detect_changes();   // baseline
    for (int i = 0; i < 3; ++i)
    {
        WindowRuntime::background_tick(ui, nullptr);
        ui.document.detect_changes();
    }
    EXPECT_EQ(line->point_count(), 6u);
    EXPECT_FALSE(ui.document.is_modified());

    // An edit made just before a tick still counts, and stays while data comes.
    ax.title("Pressure");
    WindowRuntime::background_tick(ui, nullptr);
    EXPECT_TRUE(ui.document.is_modified());
    WindowRuntime::background_tick(ui, nullptr);
    ui.document.detect_changes();
    EXPECT_TRUE(ui.document.is_modified());
}

// The window goes on while its file is written: the file has the samples and
// settings of the moment of the save.
TEST_F(FileModelFixture, ASaveInTheBackgroundIsOfOneMoment)
{
    const fs::path    dir   = fresh_dir("one_moment");
    const std::string path  = (dir / "a.spectra").string();
    const FigureId    id    = registry_.register_figure(figure_with_line());
    auto&             ui    = build(id);
    std::atomic<int>  wakes = 0;
    ui.document.set_background_saves([&wakes]() { ++wakes; });
    EXPECT_FALSE(ui.document.save_to(path));

    Axes&       ax   = *registry_.get(id)->axes_mut()[0];
    LineSeries& line = dynamic_cast<LineSeries&>(*ax.series_mut()[0]);
    line.append(3.0f, 16.0f);
    ax.title("later");
    ax.clear_series();
    ui.document.detect_changes();
    ui.document.finish_saves();
    EXPECT_EQ(wakes, 1);
    EXPECT_EQ(ui.document.path(), path);
    EXPECT_TRUE(ui.document.is_modified());

    ui.document.set_background_saves({});
    ui_ctx_.reset();
    auto& ui2 = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui2.open_file_fn(path));
    const Figure* loaded = registry_.get(ui2.fig_mgr->figure_ids().back());
    ASSERT_TRUE(loaded && loaded->axes().size() == 1u);
    EXPECT_EQ(loaded->axes()[0]->get_title(), "");
    ASSERT_EQ(loaded->axes()[0]->series().size(), 1u);
    const auto& saved = dynamic_cast<const LineSeries&>(*loaded->axes()[0]->series()[0]);
    EXPECT_EQ(saved.point_count(), 3u);
    fs::remove_all(dir);
}

// Linked axes are linked again after the file is opened, in the figure they
// were linked in; linking is an edit that Save keeps.
TEST_F(FileModelFixture, AxisLinksAreSavedWithTheFile)
{
    const fs::path dir     = fresh_dir("links");
    const auto     subplot = []()
    {
        auto fig = std::make_unique<Figure>();
        for (int i = 1; i <= 2; ++i)
            fig->subplot(2, 1, i).line(std::vector<float>{0.0f, 1.0f},
                                       std::vector<float>{0.0f, 1.0f});
        return fig;
    };
    const FigureId first  = registry_.register_figure(subplot());
    const FigureId second = registry_.register_figure(subplot());
    auto&          ui     = build(first);
    if (ui.fig_mgr->count() < 2u)
        ui.fig_mgr->add_figure(second, FigureState{});
    ASSERT_EQ(ui.fig_mgr->figure_ids(), (std::vector<FigureId>{first, second}));
    const std::string path = (dir / "links.spectra").string();
    ui.document.adopt_opened(path);
    ASSERT_TRUE(ui.cmd_registry.execute("file.save"));
    ui.document.detect_changes();
    ASSERT_FALSE(ui.document.is_modified());

    ui.fig_mgr->switch_to(second);
    ASSERT_TRUE(ui.cmd_registry.execute("axes.link_x"));
    ASSERT_TRUE(ui.axis_link_mgr.is_linked(registry_.get(second)->axes()[0].get()));
    ui.document.detect_changes();
    EXPECT_TRUE(ui.document.is_modified()) << "linking changes what Save writes";
    ASSERT_TRUE(ui.cmd_registry.execute("file.save"));

    ui_ctx_.reset();
    auto& ui2 = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui2.open_file_fn(path));
    ASSERT_EQ(ui2.fig_mgr->count(), 2u);
    Figure* a = registry_.get(ui2.fig_mgr->figure_ids()[0]);
    Figure* b = registry_.get(ui2.fig_mgr->figure_ids()[1]);
    ASSERT_TRUE(a && b && b->axes().size() == 2u);
    EXPECT_FALSE(ui2.axis_link_mgr.is_linked(a->axes()[0].get()));
    EXPECT_EQ(ui2.axis_link_mgr.linked_peers(b->axes()[0].get()),
              std::vector<Axes*>{b->axes_mut()[1].get()});
    const auto groups = ui2.axis_link_mgr.groups_for(b->axes()[0].get());
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_EQ(ui2.axis_link_mgr.group(groups[0])->axis, LinkAxis::X);
    ui2.document.detect_changes();
    EXPECT_FALSE(ui2.document.is_modified());

    // A layout file brings them back too.
    std::vector<Axes*> all;
    for (Figure* fig : {a, b})
        for (auto& ax : fig->axes_mut())
            all.push_back(ax.get());
    WorkspaceData layout   = Workspace::capture({a, b}, 1, "", true, 0.0f, false);
    layout.axis_link_state = ui2.axis_link_mgr.serialize(
        [&all](const Axes* ax)
        { return static_cast<int>(std::find(all.begin(), all.end(), ax) - all.begin()); });
    Workspace::make_layout(layout);
    const std::string layout_path = (dir / "links_layout.spectra").string();
    ASSERT_TRUE(Workspace::save(layout_path, layout));
    ui_ctx_.reset();
    auto& ui3 = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui3.open_file_fn(layout_path));
    ASSERT_EQ(ui3.fig_mgr->count(), 2u);
    Figure* c = registry_.get(ui3.fig_mgr->figure_ids()[0]);
    Figure* d = registry_.get(ui3.fig_mgr->figure_ids()[1]);
    ASSERT_TRUE(c && d && d->axes().size() == 2u);
    EXPECT_FALSE(ui3.axis_link_mgr.is_linked(c->axes()[0].get()));
    EXPECT_EQ(ui3.axis_link_mgr.linked_peers(d->axes()[0].get()),
              std::vector<Axes*>{d->axes_mut()[1].get()});
    fs::remove_all(dir);
}

namespace
{
// Two 3D subplots side by side, with data (a blank figure is nothing to save).
std::unique_ptr<Figure> figure_with_two_3d()
{
    auto fig = std::make_unique<Figure>();
    for (int i = 1; i <= 2; ++i)
    {
        auto& ax = fig->subplot3d(1, 2, i);
        ax.line3d(std::vector<float>{0.0f, 1.0f},
                  std::vector<float>{0.0f, 1.0f},
                  std::vector<float>{0.0f, 1.0f});
        ax.xlim(0.0, 1.0);
        ax.ylim(0.0, 1.0);
        ax.zlim(0.0, 1.0);
    }
    return fig;
}

Axes3D& axes3d_of(Figure& fig, size_t i)
{
    return dynamic_cast<Axes3D&>(*fig.all_axes_mut()[i]);
}

// Does a Z range set on the first 3D subplot reach the second?  X must not.
bool z_follows(AxisLinkManager& links, Figure& fig, double max)
{
    axes3d_of(fig, 0).zlim(0.0, max);
    links.propagate_from_3d(&axes3d_of(fig, 0));
    return axes3d_of(fig, 1).z_limits().max == max;
}
}   // namespace

// 3D links are saved with the file, and linking counts as an edit.
TEST_F(FileModelFixture, Links3DAreSavedWithTheFile)
{
    const fs::path dir  = fresh_dir("links3d");
    const auto     path = (dir / "links.spectra").string();
    auto&          ui   = build(registry_.register_figure(figure_with_two_3d()));
    ui.document.adopt_opened(path);
    ASSERT_TRUE(ui.cmd_registry.execute("file.save"));
    ui.document.detect_changes();
    ASSERT_FALSE(ui.document.is_modified());

    ASSERT_TRUE(ui.cmd_registry.execute("axes.link_z"));
    ui.document.detect_changes();
    EXPECT_TRUE(ui.document.is_modified()) << "linking changes what Save writes";
    ASSERT_TRUE(ui.cmd_registry.execute("file.save"));

    ui_ctx_.reset();
    auto& ui2 = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui2.open_file_fn(path));
    ASSERT_EQ(ui2.fig_mgr->count(), 1u);
    Figure* fig = registry_.get(ui2.fig_mgr->figure_ids()[0]);
    ASSERT_TRUE(fig && fig->all_axes().size() == 2u);
    EXPECT_TRUE(z_follows(ui2.axis_link_mgr, *fig, 7.0));
    axes3d_of(*fig, 0).xlim(0.0, 9.0);
    ui2.axis_link_mgr.propagate_from_3d(&axes3d_of(*fig, 0));
    EXPECT_EQ(axes3d_of(*fig, 1).x_limits().max, 1.0) << "only Z was linked";

    // A layout file brings them back too.
    WorkspaceData layout   = Workspace::capture({fig}, 0, "", true, 0.0f, false);
    layout.axis_link_state = capture_axis_links(ui2.axis_link_mgr, {fig});
    Workspace::make_layout(layout);
    const std::string layout_path = (dir / "links_layout.spectra").string();
    ASSERT_TRUE(Workspace::save(layout_path, layout));
    ui_ctx_.reset();
    auto& ui3 = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui3.open_file_fn(layout_path));
    ASSERT_EQ(ui3.fig_mgr->count(), 1u);
    Figure* laid = registry_.get(ui3.fig_mgr->figure_ids()[0]);
    ASSERT_TRUE(laid && laid->all_axes().size() == 2u);
    EXPECT_TRUE(z_follows(ui3.axis_link_mgr, *laid, 8.0));
    fs::remove_all(dir);
}

// Choosing Link Z again unlinks a figure that has only 3D subplots.
TEST_F(FileModelFixture, LinkZTwiceUnlinks3DSubplots)
{
    const FigureId id = registry_.register_figure(figure_with_two_3d());
    auto&          ui = build(id);
    ASSERT_TRUE(ui.cmd_registry.execute("axes.link_z"));
    EXPECT_TRUE(z_follows(ui.axis_link_mgr, *registry_.get(id), 5.0));
    ASSERT_TRUE(ui.cmd_registry.execute("axes.link_z"));
    EXPECT_FALSE(z_follows(ui.axis_link_mgr, *registry_.get(id), 6.0));
}

// Plots linked with Axes::sharex(), as those of a flight log are, or by the figure's share mode
// are linked for the user too: Link X shows its check mark and unlinks them.
TEST_F(FileModelFixture, LinkXUnlinksPlotsThatShareX)
{
    for (const bool by_mode : {false, true})
    {
        SCOPED_TRACE(by_mode ? "share_x()" : "sharex()");
        auto made = std::make_unique<Figure>();
        for (int i = 1; i <= 3; ++i)
            made->subplot(3, 1, i).line(std::vector<float>{0.0f, 1.0f},
                                        std::vector<float>{0.0f, 1.0f});
        made->axes_mut()[0]->twinx();
        if (by_mode)
            made->share_x(ShareAxes::All);
        else
            for (int i = 1; i < 3; ++i)
                made->axes_mut()[i]->sharex(*made->axes_mut()[0]);
        const FigureId           id  = registry_.register_figure(std::move(made));
        auto&                    ui  = build(id);
        Figure&                  fig = *registry_.get(id);
        Axes&                    a   = *fig.axes_mut()[0];
        Axes&                    b   = *fig.axes_mut()[1];
        const std::vector<Axes*> all = {&a, &b, fig.axes_mut()[2].get()};
        a.xlim(0.0, 10.0);
        ASSERT_EQ(b.x_limits().max, 10.0);
        EXPECT_TRUE(subplots_all_linked(ui.axis_link_mgr, all, {}, LinkAxis::X));
        EXPECT_FALSE(subplots_all_linked(ui.axis_link_mgr, all, {}, LinkAxis::Y));
        ui.document.detect_changes();
        ASSERT_FALSE(ui.document.is_modified());

        ASSERT_TRUE(ui.cmd_registry.execute("axes.link_x"));
        EXPECT_FALSE(subplots_all_linked(ui.axis_link_mgr, all, {}, LinkAxis::X));
        EXPECT_EQ(ui.axis_link_mgr.group_count(), 0u);
        EXPECT_EQ(fig.share_x(), ShareAxes::None);
        a.xlim(2.0, 3.0);
        EXPECT_EQ(b.x_limits().max, 10.0);
        EXPECT_EQ(a.twin()->x_limits().max, 3.0) << "the right y axis stays on its plot";
        ui.document.detect_changes();
        EXPECT_TRUE(ui.document.is_modified()) << "unlinking changes what Save writes";

        ASSERT_TRUE(ui.cmd_registry.execute("axes.link_x"));
        EXPECT_TRUE(subplots_all_linked(ui.axis_link_mgr, all, {}, LinkAxis::X));
        ui_ctx_.reset();
    }
}

// "Unlink All" too, also where only some of the plots share an axis.
TEST_F(FileModelFixture, UnlinkAllUnlinksPlotsThatShareAnAxis)
{
    auto made = std::make_unique<Figure>();
    for (int i = 1; i <= 3; ++i)
        made->subplot(3, 1, i).line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    made->axes_mut()[1]->sharex(*made->axes_mut()[0]);
    made->axes_mut()[2]->sharey(*made->axes_mut()[0]);
    const FigureId id  = registry_.register_figure(std::move(made));
    auto&          ui  = build(id);
    Figure&        fig = *registry_.get(id);
    ASSERT_TRUE(ui.cmd_registry.execute("axes.unlink_all"));
    for (const auto& ax : fig.axes())
    {
        EXPECT_FALSE(ax->x_shared());
        EXPECT_FALSE(ax->y_shared());
    }
}

// A file opened next to other figures brings its links along and leaves the
// links that are there alone.
TEST_F(FileModelFixture, LinksComeBackNextToOpenFigures)
{
    const fs::path dir     = fresh_dir("links_append");
    const auto     path    = (dir / "links.spectra").string();
    const auto     subplot = []()
    {
        auto fig = std::make_unique<Figure>();
        for (int i = 1; i <= 2; ++i)
            fig->subplot(2, 1, i).line(std::vector<float>{0.0f, 1.0f},
                                       std::vector<float>{0.0f, 1.0f});
        return fig;
    };
    {
        auto& ui = build(registry_.register_figure(subplot()));
        ASSERT_TRUE(ui.cmd_registry.execute("axes.link_y"));
        ASSERT_TRUE(ui.document.save_to(path));
    }
    ui_ctx_.reset();
    const FigureId open = registry_.register_figure(subplot());
    auto&          ui   = build(open);
    ASSERT_TRUE(ui.cmd_registry.execute("axes.link_x"));
    ASSERT_TRUE(ui.open_file_fn(path));
    ASSERT_EQ(ui.fig_mgr->count(), 2u);
    Figure* old    = registry_.get(open);
    Figure* loaded = registry_.get(ui.fig_mgr->figure_ids()[1]);
    ASSERT_TRUE(old && loaded && loaded != old);
    EXPECT_EQ(ui.axis_link_mgr.linked_peers(old->axes()[0].get(), LinkAxis::X),
              std::vector<Axes*>{old->axes_mut()[1].get()});
    EXPECT_EQ(ui.axis_link_mgr.linked_peers(loaded->axes()[0].get(), LinkAxis::Y),
              std::vector<Axes*>{loaded->axes_mut()[1].get()});
    fs::remove_all(dir);
}

// A damaged figure does not cost the others their links.
TEST_F(FileModelFixture, LinksSurviveADamagedFigure)
{
    const fs::path dir     = fresh_dir("links_damaged");
    const auto     path    = (dir / "links.spectra").string();
    const auto     subplot = []()
    {
        auto fig = std::make_unique<Figure>();
        for (int i = 1; i <= 2; ++i)
            fig->subplot(2, 1, i).line(std::vector<float>{0.0f, 1.0f},
                                       std::vector<float>{0.0f, 1.0f});
        return fig;
    };
    {
        const FigureId first  = registry_.register_figure(subplot());
        const FigureId second = registry_.register_figure(subplot());
        auto&          ui     = build(first);
        if (ui.fig_mgr->count() < 2u)
            ui.fig_mgr->add_figure(second, FigureState{});
        ASSERT_EQ(ui.fig_mgr->figure_ids(), (std::vector<FigureId>{first, second}));
        ui.fig_mgr->switch_to(second);
        ASSERT_TRUE(ui.cmd_registry.execute("axes.link_x"));
        ASSERT_TRUE(ui.document.save_to(path));
    }
    ui_ctx_.reset();
    std::string               bytes;
    WorkspaceDocumentContents c;
    ASSERT_TRUE(WorkspaceDocument::read_file(path, bytes));
    ASSERT_TRUE(WorkspaceDocument::decode(bytes, c));
    ASSERT_EQ(c.figure_blobs.size(), 2u);
    c.figure_blobs[0].resize(c.figure_blobs[0].size() / 2);
    ASSERT_TRUE(WorkspaceDocument::write_file(path, WorkspaceDocument::encode(c)));

    auto& ui = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui.open_file_fn(path));
    ASSERT_EQ(ui.fig_mgr->count(), 1u);
    Figure* fig = registry_.get(ui.fig_mgr->figure_ids()[0]);
    ASSERT_TRUE(fig && fig->axes().size() == 2u);
    EXPECT_EQ(ui.axis_link_mgr.linked_peers(fig->axes()[0].get()),
              std::vector<Axes*>{fig->axes_mut()[1].get()});
    fs::remove_all(dir);
}

// ... nor their panes.
TEST_F(FileModelFixture, PanesSurviveADamagedFigure)
{
    const fs::path        dir  = fresh_dir("panes_damaged");
    const auto            path = (dir / "panes.spectra").string();
    std::vector<FigureId> ids;
    for (int i = 0; i < 3; ++i)
        ids.push_back(registry_.register_figure(figure_with_line()));
    {
        auto& ui = build(ids[0]);
        for (FigureId id : ids)
            if (std::ranges::count(ui.fig_mgr->figure_ids(), id) == 0)
                ui.fig_mgr->add_figure(id, FigureState{});
        ASSERT_EQ(ui.fig_mgr->figure_ids(), ids);
        dock_arrange::arrange(ui.dock_system, ids, dock_arrange::Mode::SideBySide, ids[2]);
        ui.fig_mgr->switch_to(ids[2]);
        ASSERT_TRUE(ui.document.save_to(path));
    }
    ui_ctx_.reset();
    std::string               bytes;
    WorkspaceDocumentContents c;
    ASSERT_TRUE(WorkspaceDocument::read_file(path, bytes));
    ASSERT_TRUE(WorkspaceDocument::decode(bytes, c));
    ASSERT_EQ(c.figure_blobs.size(), 3u);
    c.figure_blobs[0].resize(c.figure_blobs[0].size() / 2);
    ASSERT_TRUE(WorkspaceDocument::write_file(path, WorkspaceDocument::encode(c)));

    auto& ui = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui.open_file_fn(path));
    ASSERT_EQ(ui.fig_mgr->count(), 2u);
    EXPECT_EQ(ui.dock_system.split_view().all_panes().size(), 2u);
    ui.fig_mgr->process_pending();
    EXPECT_EQ(ui.fig_mgr->active_index(), ui.fig_mgr->figure_ids()[1]);
    fs::remove_all(dir);
}

// Add-on settings come back with the file, before anything else needs them,
// and stay in it when the add-on is not there.
TEST_F(FileModelFixture, AddonSettingsAreSavedWithTheFile)
{
    const fs::path dir  = fresh_dir("addon_settings");
    const auto     path = (dir / "flight.spectra").string();
    {
        auto  fig = figure_with_line();
        auto& ui  = build(registry_.register_figure(std::move(fig)));
        ui.addon_settings.add(
            "PX4",
            [](AddonSettings::Target) { return std::string("bands on"); },
            [](const std::string&) {});
        ASSERT_TRUE(ui.document.save_to(path));
    }
    auto& ui = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui.open_file_fn(path));
    EXPECT_EQ(ui.addon_settings.missing(), std::vector<std::string>{"PX4"});
    const auto& toasts = ui.toasts.toasts();
    EXPECT_TRUE(std::any_of(toasts.begin(),
                            toasts.end(),
                            [](const auto& t)
                            { return t.detail.find("PX4") != std::string::npos; }));

    std::string got;
    ui.addon_settings.add(
        "PX4",
        [](AddonSettings::Target) { return std::string(); },
        [&got](const std::string& text) { got = text; });
    EXPECT_EQ(got, "bands on");
    fs::remove_all(dir);
}

// A damaged figure in a workspace is reported, and the file does not become
// the save target (saving would write it again without that figure).
TEST_F(FileModelFixture, DamagedFigureInWorkspaceIsReportedAndNotAdopted)
{
    const fs::path dir  = fresh_dir("damaged");
    const auto     path = (dir / "partly.spectra").string();
    auto           fig  = figure_with_line();
    {
        WorkspaceDocumentContents c;
        c.workspace_json = "{}";
        std::ostringstream os(std::ios::binary);
        ASSERT_TRUE(FigureSerializer::save(os, *fig));
        c.figure_blobs.push_back(os.str());
        c.figure_blobs.push_back(os.str().substr(0, os.str().size() / 2));   // cut off
        std::string error;
        ASSERT_TRUE(WorkspaceDocument::write_file(path, WorkspaceDocument::encode(c), &error))
            << error;
    }

    auto& ui = build(INVALID_FIGURE_ID);
    ASSERT_EQ(ui.fig_mgr->count(), 0u);
    ASSERT_TRUE(ui.open_file_fn);
    ASSERT_TRUE(ui.open_file_fn(path));
    EXPECT_EQ(ui.fig_mgr->count(), 1u);
    EXPECT_TRUE(ui.document.path().empty());
    EXPECT_EQ(ui.toasts.toasts().back().kind, ui::ToastKind::Warning);
    fs::remove_all(dir);
}

namespace
{
class FakeBagReader : public logs::LogReader
{
   public:
    std::string_view format_name() const override { return "Bag"; }
    bool             open(const std::string& path) override
    {
        path_ = path;
        return true;
    }
    const std::vector<logs::LogField>& fields() const override { return fields_; }
    bool read(size_t, logs::LogSeries&) const override { return fail("empty"); }

   private:
    std::vector<logs::LogField> fields_;
};
}   // namespace

// A .db3 bag opens in the Log Browser when the ROS 2 plugin registered its
// reader; without one the message says which tool opens it.  The message used
// to come up in both cases, beside the plugin's player that had the bag open.
TEST_F(FileModelFixture, Ros2BagOpensInTheLogBrowserWhenAReaderIsThere)
{
    const fs::path dir = fresh_dir("bag");
    const auto     bag = (dir / "imu_0.db3").string();
    std::ofstream(bag) << "x";
    auto& ui = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui.open_file_fn);

    EXPECT_FALSE(ui.open_file_fn(bag));
    ASSERT_FALSE(ui.toasts.toasts().empty());
    EXPECT_EQ(ui.toasts.toasts().back().kind, ui::ToastKind::Error);
    const size_t toasts = ui.toasts.toasts().size();

    logs::LogReaderRegistry readers;
    readers.register_format({"Bag", {"db3"}}, [] { return std::make_unique<FakeBagReader>(); });
    ui.log_browser_panel.set_registry(&readers);
    EXPECT_TRUE(ui.open_file_fn(bag));
    EXPECT_EQ(ui.toasts.toasts().size(), toasts);
    ui.log_browser_panel.set_registry(nullptr);
    fs::remove_all(dir);
}

// Open a file, close its tabs, press Ctrl+S: the file keeps its figures.
TEST_F(FileModelFixture, SavingAfterClosingTheTabsKeepsTheFile)
{
    const fs::path    dir  = fresh_dir("closed_tabs");
    const std::string path = (dir / "run.spectra").string();
    {
        auto& ui = build(registry_.register_figure(figure_with_line()));
        ui.document.adopt_opened(path);
        ASSERT_TRUE(ui.cmd_registry.execute("file.save"));
        ui_ctx_.reset();
    }
    const auto size = fs::file_size(path);

    auto& ui = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui.open_file_fn(path));
    ui.document.detect_changes();
    EXPECT_EQ(ui.document.path(), path);
    ui.fig_mgr->queue_close_keep_window(ui.fig_mgr->figure_ids()[0]);
    ui.fig_mgr->process_pending();
    ASSERT_EQ(ui.fig_mgr->count(), 0u);
    ui.document.detect_changes();
    ui.cmd_registry.execute("file.save");
    EXPECT_EQ(fs::file_size(path), size);
    EXPECT_EQ(ui.document.path(), "");
    ASSERT_TRUE(ui.open_file_fn(path));
    EXPECT_EQ(ui.fig_mgr->count(), 1u);
    fs::remove_all(dir);
}

// Opened files all came up as "Figure 1", and a second one joined the first
// one's file without a word.
TEST_F(FileModelFixture, OpenedFilesNameTheirTabsAndSayWhereTheyGo)
{
    const fs::path dir = fresh_dir("two_files");
    for (const char* name : {"alpha.spectra", "beta.spectra"})
    {
        auto& ui = build(registry_.register_figure(figure_with_line()));
        ui.document.adopt_opened((dir / name).string());
        ASSERT_TRUE(ui.cmd_registry.execute("file.save"));
        ui_ctx_.reset();
    }
    auto& ui = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui.open_file_fn((dir / "alpha.spectra").string()));
    EXPECT_EQ(ui.toasts.toasts().back().title, "Opened alpha.spectra");
    ASSERT_TRUE(ui.open_file_fn((dir / "beta.spectra").string()));
    EXPECT_EQ(ui.toasts.toasts().back().title, "Added beta.spectra to alpha.spectra");
    ASSERT_EQ(ui.fig_mgr->count(), 2u);
    EXPECT_EQ(ui.fig_mgr->get_title(ui.fig_mgr->figure_ids()[0]), "alpha");
    EXPECT_EQ(ui.fig_mgr->get_title(ui.fig_mgr->figure_ids()[1]), "beta");
    fs::remove_all(dir);
}

// New Figure from the start page, then Exit: "Save changes to Untitled?" about
// a figure with nothing in it.
TEST_F(FileModelFixture, AnEmptyFigureIsNothingToSave)
{
    auto& ui = build(INVALID_FIGURE_ID);
    frame(ui);
    const auto new_figure = [&]
    {
        EXPECT_TRUE(ui.cmd_registry.execute("figure.new"));
        ui.fig_mgr->process_pending();
        frame(ui);
        return ui.fig_mgr->active_index();
    };
    const FigureId id = new_figure();
    ASSERT_EQ(ui.fig_mgr->count(), 1u);
    EXPECT_FALSE(ui.document.is_modified());
    EXPECT_TRUE(ui.document.confirm_close_window({}));

    // Its settings and further empty tabs do not make it work to keep.
    Figure& fig = *registry_.get(id);
    fig.axes()[0]->grid(false);
    fig.subplot(2, 1, 2);
    const FigureId other = new_figure();
    EXPECT_FALSE(ui.document.is_modified());
    EXPECT_FALSE(ui.document.is_figure_modified(id));
    ui.fig_mgr->queue_close_keep_window(other);
    ui.fig_mgr->process_pending();
    frame(ui);
    EXPECT_FALSE(ui.document.is_modified());

    // Data is, and so is text that was typed.
    fig.axes()[0]->line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    frame(ui);
    EXPECT_TRUE(ui.document.is_figure_modified(id));
    EXPECT_FALSE(ui.document.confirm_close_window({}));
    ui.document.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel);
    fig.axes()[0]->clear_series();
    frame(ui);
    EXPECT_FALSE(ui.document.is_modified());
    fig.axes()[0]->xlabel("time");
    frame(ui);
    EXPECT_TRUE(ui.document.is_modified());
}

// A plot closed with Don't Save next to an empty tab leaves nothing to save.
TEST_F(FileModelFixture, AnEmptyFigureThatIsLeftIsNothingToSave)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id);
    frame(ui);
    ui.fig_mgr->queue_create();
    ui.fig_mgr->process_pending();
    frame(ui);
    EXPECT_FALSE(ui.document.is_modified());
    ui.fig_mgr->queue_close_keep_window(id);
    ui.fig_mgr->process_pending();
    frame(ui);
    ASSERT_EQ(ui.fig_mgr->count(), 1u);
    EXPECT_FALSE(ui.document.is_modified());
}

// The dot of the window title and that of the tab follow one rule, and so do the
// questions of Ctrl+Q and Ctrl+W: a data file that was only plotted is nothing
// to save (the title had a dot, the tab had none), a change to it is.
TEST_F(FileModelFixture, APlottedDataFileIsNothingToSaveUntilItIsChanged)
{
    for (const bool empty_figure : {false, true})
    {
        SCOPED_TRACE(empty_figure);
        auto& ui = build(INVALID_FIGURE_ID, true);
        frame(ui);
        if (empty_figure)
        {
            EXPECT_TRUE(ui.cmd_registry.execute("figure.new"));
            ui.fig_mgr->process_pending();
            frame(ui);
        }
        CsvPlotRequest request;
        request.path   = "imu.csv";
        request.data   = std::make_shared<const CsvData>(parse_csv_text("t,v,w\n0,1,3\n1,2,2\n"));
        request.x_col  = 0;
        request.y_cols = {1, 2};
        request.layout = CsvPlotLayout::Subplots;
        ui.imgui_ui->csv_plot_callback()(request);
        ASSERT_EQ(ui.fig_mgr->count(), 1u);
        const FigureId id = ui.fig_mgr->active_index();
        registry_.get(id)->compute_layout();   // hides the time labels of the upper plot
        frame(ui);
        EXPECT_FALSE(ui.document.is_modified());
        EXPECT_FALSE(ui.document.is_figure_modified(id));

        Figure& fig = *registry_.get(id);
        fig.axes()[0]->ylabel("m/s");
        frame(ui);
        EXPECT_TRUE(ui.document.is_modified());
        EXPECT_TRUE(ui.document.is_figure_modified(id));
        // Without the plots nothing is left to save.
        for (auto& ax : fig.axes_mut())
        {
            ax->clear_series();
            ax->xlabel("");
            ax->ylabel("");
        }
        frame(ui);
        EXPECT_FALSE(ui.document.is_modified());
        ui_ctx_.reset();
    }
}

// A figure that is made with data in it (a copy, a preset of a log) is unsaved
// as a whole: the title said so, the tab and Ctrl+W did not.
TEST_F(FileModelFixture, ANewFigureWithDataIsUnsaved)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id);
    ASSERT_TRUE(ui.document.save_to((config_dir_ / "one.spectra").string()));
    frame(ui);
    ASSERT_FALSE(ui.document.is_modified());
    const FigureId copy = ui.fig_mgr->duplicate_figure(id);
    ASSERT_NE(copy, INVALID_FIGURE_ID);
    frame(ui);
    EXPECT_TRUE(ui.document.is_modified());
    EXPECT_TRUE(ui.document.is_figure_modified(copy));
    EXPECT_FALSE(ui.document.is_figure_modified(id));
    ASSERT_TRUE(ui.document.save_to((config_dir_ / "one.spectra").string()));
    EXPECT_FALSE(ui.document.is_figure_modified(copy));
}

// Deleting the plots of a file changes that file: this still asks.
TEST_F(FileModelFixture, EmptyingTheFigureOfAFileAsks)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id);
    ASSERT_TRUE(ui.document.save_to((config_dir_ / "run.spectra").string()));
    frame(ui);
    registry_.get(id)->axes()[0]->clear_series();
    frame(ui);
    EXPECT_TRUE(ui.document.is_figure_modified(id));
    EXPECT_FALSE(ui.document.confirm_close_window({}));
}

// The same for a saved figure or layout, whose file the window does not keep as
// its own.
TEST_F(FileModelFixture, EmptyingAnOpenedFigureOrLayoutAsks)
{
    const fs::path    dir    = fresh_dir("emptied");
    const std::string figure = (dir / "figure.spectra").string();
    const std::string layout = (dir / "layout.spectra").string();
    {
        const auto fig = figure_with_line();
        ASSERT_TRUE(FigureSerializer::save(figure, *fig));
        WorkspaceData data = Workspace::capture({fig.get()}, 0, "", false, 0.0f, false);
        Workspace::make_layout(data);
        ASSERT_TRUE(Workspace::save(layout, data));
    }
    for (const std::string& path : {figure, layout})
    {
        SCOPED_TRACE(path);
        auto& ui = build(INVALID_FIGURE_ID);
        frame(ui);
        ASSERT_TRUE(ui.open_file_fn(path));
        frame(ui);
        ASSERT_FALSE(ui.document.is_modified());
        const FigureId id = ui.fig_mgr->figure_ids().back();
        registry_.get(id)->axes()[0]->clear_series();
        for (int i = 0; i < 3; ++i)
            frame(ui);
        EXPECT_TRUE(ui.document.is_figure_modified(id));
        EXPECT_FALSE(ui.document.confirm_close_window({}));
        ui_ctx_.reset();
    }
    fs::remove_all(dir);
}

// A saved figure opened twice is two tabs, which can be told apart.
TEST_F(FileModelFixture, AFigureFileOpenedTwiceGetsANumber)
{
    const fs::path    dir  = fresh_dir("opened_twice");
    const std::string path = (dir / "heater.spectra").string();
    ASSERT_TRUE(FigureSerializer::save(path, *figure_with_line()));
    auto& ui = build(INVALID_FIGURE_ID);
    for (int i = 0; i < 2; ++i)
    {
        frame(ui);
        ASSERT_TRUE(ui.open_file_fn(path));
    }
    frame(ui);
    ASSERT_EQ(ui.fig_mgr->figure_ids().size(), 2u);
    EXPECT_EQ(ui.fig_mgr->get_title(ui.fig_mgr->figure_ids()[0]), "heater");
    EXPECT_EQ(ui.fig_mgr->get_title(ui.fig_mgr->figure_ids()[1]), "heater (2)");
    ui_ctx_.reset();
    fs::remove_all(dir);
}

// A saved figure, workspace or layout that was only opened is in its file:
// closing asks nothing, whether the window was empty or had an empty figure.
TEST_F(FileModelFixture, AFileThatWasOnlyOpenedIsNothingToSave)
{
    const fs::path    dir       = fresh_dir("only_opened");
    const std::string workspace = (dir / "workspace.spectra").string();
    const std::string figure    = (dir / "figure.spectra").string();
    const std::string layout    = (dir / "layout.spectra").string();
    {
        const FigureId id = registry_.register_figure(figure_with_line());
        auto&          ui = build(id);
        ASSERT_TRUE(ui.document.save_to(workspace));
        ASSERT_TRUE(FigureSerializer::save(figure, *registry_.get(id)));
        WorkspaceData data = Workspace::capture({registry_.get(id)}, 0, "", false, 0.0f, false);
        Workspace::make_layout(data);
        ASSERT_TRUE(Workspace::save(layout, data));
        ui_ctx_.reset();
    }
    for (const std::string& path : {workspace, figure, layout})
    {
        for (const bool empty_figure : {false, true})
        {
            SCOPED_TRACE(path + (empty_figure ? " next to an empty figure" : ""));
            auto& ui = build(INVALID_FIGURE_ID);
            frame(ui);
            if (empty_figure)
            {
                ui.fig_mgr->queue_create();
                ui.fig_mgr->process_pending();
                frame(ui);
            }
            ASSERT_TRUE(ui.open_file_fn(path));
            ui.fig_mgr->process_pending();
            frame(ui);
            EXPECT_FALSE(ui.document.is_modified());
            EXPECT_TRUE(ui.document.confirm_close_window({}));

            // An edit asks, as before.
            const FigureId id = ui.fig_mgr->figure_ids().back();
            registry_.get(id)->axes()[0]->title("edited");
            frame(ui);
            EXPECT_TRUE(ui.document.is_figure_modified(id));
            EXPECT_FALSE(ui.document.confirm_close_window({}));
            ui_ctx_.reset();
        }
    }

    // Opening a file does not hide an edit made before it.
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id);
    frame(ui);
    registry_.get(id)->axes()[0]->title("edited");
    ASSERT_TRUE(ui.open_file_fn(figure));
    frame(ui);
    EXPECT_TRUE(ui.document.is_figure_modified(id));
    EXPECT_FALSE(ui.document.is_figure_modified(ui.fig_mgr->figure_ids().back()));
    ui_ctx_.reset();

    // Added to the file of the window: Save would write both, so this asks.
    auto& ui2 = build(INVALID_FIGURE_ID);
    ASSERT_TRUE(ui2.open_file_fn(workspace));
    frame(ui2);
    ASSERT_TRUE(ui2.open_file_fn(figure));
    frame(ui2);
    EXPECT_TRUE(ui2.document.is_modified());
    fs::remove_all(dir);
}

// The data of a layout is read in the background when its file is large: that
// it arrives later is not an edit either.
TEST_F(FileModelFixture, LayoutDataThatArrivesLaterIsNothingToSave)
{
    const fs::path dir = fresh_dir("late_layout");
    {
        std::string text = "t,a\n";
        for (size_t n = 0; text.size() < FileCsvBindingProvider::BACKGROUND_BYTES; ++n)
            text += std::to_string(n) + "," + std::to_string(n) + ".5\n";
        std::ofstream(dir / "large.csv", std::ios::binary) << text;
    }
    const std::string layout = (dir / "layout.spectra").string();
    {
        auto fig = figure_with_line();
        fig->axes()[0]->series()[0]->set_data_binding("csv://large.csv?x=t#a");
        WorkspaceData data = Workspace::capture({fig.get()}, 0, "", false, 0.0f, false);
        Workspace::make_layout(data);
        ASSERT_TRUE(Workspace::save(layout, data));
    }
    auto& ui = build(INVALID_FIGURE_ID);
    frame(ui);
    ASSERT_TRUE(ui.open_file_fn(layout));
    frame(ui);
    ASSERT_TRUE(ui.layout_session.loading().has_value());
    EXPECT_FALSE(ui.document.is_modified());
    for (int i = 0; i < 2000 && ui.layout_session.loading(); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ui.layout_session.poll();
        frame(ui);
    }
    const Figure* fig  = registry_.get(ui.fig_mgr->figure_ids().back());
    const auto*   line = dynamic_cast<LineSeries*>(fig->axes()[0]->series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_GT(line->point_count(), 1000u);
    EXPECT_FALSE(ui.document.is_modified());
    fs::remove_all(dir);
}

// A figure that was never saved closes without a question: the toast brings
// it back.
TEST_F(FileModelFixture, AClosedFigureCanBeReopenedFromItsToast)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id);
    ui.document.detect_changes();
    ui.fig_mgr->set_title(id, "Speed");
    ui.document.absorb_external_changes();
    ASSERT_TRUE(ui.cmd_registry.execute("figure.close"));
    ui.fig_mgr->process_pending();
    ASSERT_EQ(ui.fig_mgr->count(), 0u);
    ASSERT_FALSE(ui.toasts.empty());
    const ui::Toast toast = ui.toasts.toasts().back();
    EXPECT_EQ(toast.title, "Closed Speed");
    EXPECT_EQ(toast.action_label, "Reopen");
    ui.toasts.activate(toast.id);
    ASSERT_EQ(ui.fig_mgr->count(), 1u);
    EXPECT_EQ(ui.fig_mgr->get_title(ui.fig_mgr->figure_ids()[0]), "Speed");
}

// A log field dropped onto a plot (or double-clicked in the Log Browser).
TEST_F(FileModelFixture, PlottingALogFieldIsOneUndoStep)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id, true);
    active_figure_    = registry_.get(id);
    auto& panel       = ui.log_browser_panel;
    ASSERT_TRUE(
        panel.open_file(std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg"));
    Axes* ax = active_figure_->axes()[0].get();
    ASSERT_NE(panel.plot_payload({panel.files()[0].id, 0}, ax), nullptr);
    ASSERT_EQ(ax->series().size(), 2u);
    ASSERT_EQ(ui.undo_mgr.undo_count(), 1u);
    ASSERT_TRUE(ui.undo_mgr.undo());
    end_frame(ui);
    EXPECT_EQ(ax->series().size(), 1u);
}

// The palette and the shortcuts offered commands that then did nothing,
// without a word.
TEST_F(FileModelFixture, ACommandThatCannotWorkSaysWhy)
{
    auto&      ui     = build(INVALID_FIGURE_ID, true);
    const auto reason = [&ui](const char* id)
    {
        ui.toasts.clear();
        EXPECT_TRUE(ui.cmd_registry.execute(id)) << id;
        return ui.toasts.empty() ? std::string() : ui.toasts.toasts().back().title;
    };
    EXPECT_EQ(reason("file.export_png"), "No figure is open");
    EXPECT_EQ(reason("file.save"), "No figure is open");
    EXPECT_EQ(reason("view.toggle_grid"), "No figure is open");
    EXPECT_EQ(reason("file.data_bindings"), "No layout is open");
    EXPECT_FALSE(ui.layout_session.is_visible());
    EXPECT_EQ(ui.cmd_registry.find("view.toggle_grid")->unavailable_reason(), "No figure is open");

    // So does every other one, except those that work without a figure.
    const auto works = [](const std::string& id)
    {
        for (const char* group :
             {"app.", "file.", "help.", "palette.", "panel.", "theme.", "tool.", "view.cvd."})
            if (id.starts_with(group))
                return true;
        for (const char* other : {"data.spectrum_options",
                                  "data.statistics",
                                  "figure.new",
                                  "plot.function",
                                  "series.deselect",
                                  "view.ui_scale_decrease",
                                  "view.ui_scale_increase",
                                  "view.ui_scale_reset"})
            if (id == other)
                return true;
        return false;
    };
    std::vector<std::string> ids;
    for (const Command* c : ui.cmd_registry.all_commands())
        if (!works(c->id))
            ids.push_back(c->id);
    for (const std::string& id : ids)
        EXPECT_NE(reason(id.c_str()), "") << id;
    EXPECT_EQ(ui.undo_mgr.undo_count(), 0u);
    // The Data Table may show a file.
    ui.imgui_ui->table_panel().show_file("flight.csv");
    EXPECT_EQ(reason("table.go_to"), "");
    ui.imgui_ui->table_panel().show_file("");

    const FigureId id = registry_.register_figure(figure_with_line());
    ui.fig_mgr->add_figure(id, FigureState{});
    ui.fig_mgr->process_pending();
    active_figure_ = registry_.get(id);
    EXPECT_EQ(reason("view.toggle_grid"), "");
    EXPECT_EQ(reason("table.go_to"), "");
    EXPECT_EQ(reason("series.copy"), "No series is selected");
    EXPECT_EQ(reason("series.paste"), "No series was copied");
    EXPECT_EQ(reason("view.3d_top"), "The figure has no 3D plot");
    EXPECT_EQ(reason("view.equalize_splits"), "The canvas is not split");
    EXPECT_EQ(reason("view.tip_next_extremum"), "No data tip is selected");
    EXPECT_EQ(reason("edit.redo"), "Nothing to redo");

    EXPECT_EQ(reason("tool.measure"), "");

    ui.input_handler.set_visible_height(600.0f);
    active_figure_->set_content_height(600.0f);
    EXPECT_EQ(reason("view.page_down"), "All plots of the figure are in view");
    active_figure_->set_content_height(1000.0f);
    EXPECT_EQ(reason("view.page_down"), "");
    ASSERT_TRUE(ui.cmd_registry.execute("view.page_down"));
    EXPECT_FLOAT_EQ(active_figure_->scroll_offset_y(), 400.0f);
    ASSERT_TRUE(ui.cmd_registry.execute("view.page_up"));
    EXPECT_FLOAT_EQ(active_figure_->scroll_offset_y(), 0.0f);

    Axes& ax = *active_figure_->axes()[0];
    ui.imgui_ui->select_series(active_figure_, &ax, 0, ax.series()[0].get(), 0);
    EXPECT_EQ(reason("series.copy"), "");

    ui.imgui_ui->selection_context().clear();
    active_figure_->axes_mut().clear();
    active_figure_->subplot3d(1, 1, 1);
    EXPECT_EQ(reason("tool.box_zoom"), "This tool works on 2D plots only");
    EXPECT_EQ(reason("tool.pan"), "");
}

// Undo after undo is one message, and a message goes when what it says is over.
TEST_F(FileModelFixture, ToastsOfAStateGoWithIt)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id, true);
    active_figure_    = registry_.get(id);
    for (int i = 0; i < 3; ++i)
        ui.cmd_registry.execute("view.toggle_grid");
    ui.toasts.clear();
    for (int i = 0; i < 3; ++i)
        ui.cmd_registry.execute("edit.undo");
    ui.cmd_registry.execute("edit.redo");
    ASSERT_EQ(ui.toasts.size(), 1u);
    EXPECT_TRUE(ui.toasts.toasts().back().title.starts_with("Redid: "));

    ui.toasts.clear();
    ui.cmd_registry.execute("view.fullscreen");
    EXPECT_EQ(ui.toasts.size(), 1u);
    ui.cmd_registry.execute("view.fullscreen");
    EXPECT_TRUE(ui.toasts.empty());

    ui.toasts.clear();
    ui.document.absorb_external_changes();
    close_figure_reopenable(*ui.fig_mgr, ui.toasts, id);
    ui.fig_mgr->process_pending();
    ASSERT_EQ(ui.toasts.size(), 1u);
    ui.cmd_registry.execute("figure.reopen_closed");
    EXPECT_EQ(ui.fig_mgr->count(), 1u);
    EXPECT_TRUE(ui.toasts.empty());
}

TEST_F(FileModelFixture, CloseLastFigureLeavesStartPageNotQuit)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id);
    ui.document.detect_changes();   // baseline
    ASSERT_EQ(ui.fig_mgr->count(), 1u);

    // Modified: Ctrl+W asks first.
    registry_.get(id)->axes()[0]->title("edited");
    ui.document.detect_changes();
    ASSERT_TRUE(ui.document.is_figure_modified(id));
    ASSERT_TRUE(ui.cmd_registry.execute("figure.close"));
    ui.fig_mgr->process_pending();
    EXPECT_TRUE(ui.document.prompt().is_open());
    EXPECT_EQ(ui.fig_mgr->count(), 1u);

    // Cancel keeps it; Don't Save closes it — and the window stays open.
    ui.document.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel);
    ui.fig_mgr->process_pending();
    EXPECT_EQ(ui.fig_mgr->count(), 1u);
    ui.cmd_registry.execute("figure.close");
    ui.document.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave);
    ui.fig_mgr->process_pending();
    EXPECT_EQ(ui.fig_mgr->count(), 0u);
    EXPECT_EQ(ui.fig_mgr->active_index(), INVALID_FIGURE_ID);
    EXPECT_EQ(window_close_requests_, 0);

    // An empty window has nothing to lose: quitting now goes straight through.
    ui.document.detect_changes();
    EXPECT_FALSE(ui.document.is_modified());
    EXPECT_TRUE(ui.document.confirm_close_window({}));
}

// Commands that cannot do anything here said nothing (QA S6-23): Play and the
// other animation commands on a static plot, Move Figure to Window with one
// figure, and Show Spectrum with nothing selected (a sticky red error).  Each
// now answers with a short info toast.
TEST_F(FileModelFixture, CommandsThatCannotRunSayWhy)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id, true);
    active_figure_    = registry_.get(id);
    auto last_title   = [&ui]() -> std::string
    { return ui.toasts.empty() ? std::string() : ui.toasts.toasts().back().title; };

    for (const char* cmd : {"anim.toggle_play", "anim.stop", "anim.step_forward", "anim.go_to_end"})
    {
        ui.toasts.clear();
        ASSERT_TRUE(ui.cmd_registry.execute(cmd)) << cmd;
        EXPECT_EQ(last_title(), "No animation in this figure") << cmd;
    }

    if (ui.cmd_registry.find("figure.move_to_window"))
    {
        ui.toasts.clear();
        ASSERT_TRUE(ui.cmd_registry.execute("figure.move_to_window"));
        EXPECT_EQ(last_title(), "Nothing to move");
    }

    ui.toasts.clear();
    ASSERT_TRUE(ui.cmd_registry.execute("data.show_spectrum"));
    ASSERT_FALSE(ui.toasts.empty());
    EXPECT_EQ(ui.toasts.toasts().back().kind, ui::ToastKind::Info);
    EXPECT_EQ(last_title(), "No spectrum");
}

// Legacy: Save / Restore Session State were silent, and Restore on the start
// page swapped in an empty figure without a word (QA S6-30).
TEST_F(FileModelFixture, SessionStateSaveAndRestoreSayWhatHappened)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id);
    active_figure_    = registry_.get(id);
    auto last_title   = [&ui]() -> std::string
    { return ui.toasts.empty() ? std::string() : ui.toasts.toasts().back().title; };

    // Nothing saved yet, then saved (with its path), then restored.
    ui.toasts.clear();
    ASSERT_TRUE(ui.cmd_registry.execute("file.load_workspace"));
    EXPECT_EQ(last_title(), "No saved session state");
    ui.toasts.clear();
    ASSERT_TRUE(ui.cmd_registry.execute("file.save_workspace"));
    EXPECT_EQ(last_title(), "Saved session state");
    EXPECT_NE(ui.toasts.toasts().back().detail.find("workspace.spectra"), std::string::npos);
    ui.toasts.clear();
    ASSERT_TRUE(ui.cmd_registry.execute("file.load_workspace"));
    EXPECT_EQ(last_title(), "Restored session state");
    EXPECT_EQ(ui.toasts.toasts().back().detail.rfind("1 figure (layout only, no data)", 0), 0u)
        << ui.toasts.toasts().back().detail;
}

// ─── Review fixes: idle autosave, tab close, overlays ────────────────────────

TEST_F(FileModelFixture, AutosaveRunsWhileTheWindowIsIdle)
{
    const FigureId id  = registry_.register_figure(figure_with_line());
    auto&          ui  = build(id);
    const fs::path dir = fresh_dir("idle_autosave");
    ui.document.enable_autosave(dir.string());
    ui.document.autosave().set_debounce(std::chrono::seconds(0));
    ui.document.autosave().set_interval(std::chrono::seconds(0));
    ui.document.detect_changes();   // baseline

    // An edit seen by the last rendered frame, then the loop goes idle:
    // update() no longer runs, only the per-iteration background tick.
    registry_.get(id)->axes()[0]->title("edited");
    ui.document.detect_changes();
    const std::string path = ui.document.autosave().autosave_path();
    EXPECT_FALSE(fs::exists(path));
    WindowRuntime::background_tick(ui, nullptr);
    EXPECT_TRUE(fs::exists(path));

    ui.document.discard_autosave();
    ui_ctx_.reset();   // closes the lock file
    fs::remove_all(dir);
}

// Plugins add their own background ticks; any of them asking for a redraw
// wakes the window.
TEST_F(FileModelFixture, BackgroundTicksAskForRedraw)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id, true);

    EXPECT_FALSE(WindowRuntime::background_tick(ui, nullptr));
    int        quiet_calls = 0;
    const auto quiet       = ui.add_background_tick(
        [&]
        {
            ++quiet_calls;
            return false;
        });
    const auto busy = ui.add_background_tick([] { return true; });
    EXPECT_NE(quiet, busy);
    EXPECT_TRUE(WindowRuntime::background_tick(ui, nullptr));
    EXPECT_EQ(quiet_calls, 1);

    EXPECT_TRUE(ui.remove_background_tick(busy));
    EXPECT_FALSE(ui.remove_background_tick(busy));
    EXPECT_FALSE(WindowRuntime::background_tick(ui, nullptr));
    EXPECT_EQ(quiet_calls, 2);
}

TEST_F(FileModelFixture, PaneTabCloseAsksForModifiedFigures)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id, true);
    ASSERT_NE(ui.imgui_ui, nullptr);
    const auto& close_tab = ui.imgui_ui->pane_tab_close_cb();
    ASSERT_TRUE(close_tab);
    ui.fig_mgr->queue_create();
    ui.fig_mgr->process_pending();
    ASSERT_EQ(ui.fig_mgr->count(), 2u);
    const FigureId other = ui.fig_mgr->figure_ids()[1];
    ui.document.detect_changes();
    ASSERT_TRUE(ui.document.save_to((config_dir_ / "review.spectra").string()));

    // Unmodified tab: closes without asking.
    close_tab(other);
    ui.fig_mgr->process_pending();
    EXPECT_FALSE(ui.document.prompt().is_open());
    EXPECT_EQ(ui.fig_mgr->count(), 1u);

    // Modified tab (close button / middle click / menu): asks first, and the
    // prompt names the tab being closed.
    registry_.get(id)->axes()[0]->title("edited");
    ui.document.detect_changes();
    close_tab(id);
    ui.fig_mgr->process_pending();
    ASSERT_TRUE(ui.document.prompt().is_open());
    EXPECT_EQ(ui.document.prompt().subject(), "\"" + ui.fig_mgr->get_title(id) + "\"");
    EXPECT_EQ(ui.fig_mgr->count(), 1u);
    ui.document.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel);
    ui.fig_mgr->process_pending();
    EXPECT_EQ(ui.fig_mgr->count(), 1u);

    // Don't Save closes it; the last tab leaves the start page, not the app.
    close_tab(id);
    ui.document.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave);
    ui.fig_mgr->process_pending();
    EXPECT_EQ(ui.fig_mgr->count(), 0u);
    EXPECT_EQ(window_close_requests_, 0);
}

TEST(OverlaySnapshot, CaptureKeepsOnlyTheFiguresOwnOverlays)
{
    ui::ThemeManager theme;   // annotations pick their colour from the theme
    ui::ThemeManager::set_current(&theme);
    theme.ensure_initialized();
    struct ResetTheme
    {
        ~ResetTheme() { ui::ThemeManager::set_current(nullptr); }
    } reset_theme;

    auto fig_a = figure_with_line();
    auto fig_b = figure_with_line();
    fig_b->subplot(1, 1, 1);
    const Axes*   ax_a = fig_a->axes()[0].get();
    const Axes*   ax_b = fig_b->axes()[0].get();
    const Series* s_a  = ax_a->series()[0].get();
    const Series* s_b  = ax_b->series()[0].get();

    DataInteraction di;
    di.add_marker(1.0, 2.0, s_a, 1, ax_a);
    di.add_marker(3.0, 4.0, s_b, 3, ax_b);
    di.add_marker(5.0, 6.0, s_b, 5, ax_b);
    di.annotations().add(1.0f, 1.0f, ax_a);
    di.annotations().annotations_mut().back().text = "peak A";
    di.annotations().add(2.0f, 2.0f, ax_b);
    di.annotations().annotations_mut().back().text = "peak B";
    for (auto& a : di.annotations().annotations_mut())
        a.editing = false;

    const OverlaySnapshot a = di.capture_overlay_snapshot(*fig_a);
    const OverlaySnapshot b = di.capture_overlay_snapshot(*fig_b);
    ASSERT_EQ(a.markers.size(), 1u);
    EXPECT_DOUBLE_EQ(a.markers[0].data_x, 1.0);
    ASSERT_EQ(b.markers.size(), 2u);
    ASSERT_EQ(a.annotations.size(), 1u);
    EXPECT_EQ(a.annotations[0].text, "peak A");
    ASSERT_EQ(b.annotations.size(), 1u);
    EXPECT_EQ(b.annotations[0].text, "peak B");

    // Opening a two-figure workspace appends each figure's overlays.
    DataInteraction opened;
    opened.append_overlay_snapshot(a, *fig_a);
    opened.append_overlay_snapshot(b, *fig_b);
    EXPECT_EQ(opened.capture_overlay_snapshot(*fig_a).markers.size(), 1u);
    EXPECT_EQ(opened.capture_overlay_snapshot(*fig_b).markers.size(), 2u);
    EXPECT_EQ(opened.capture_overlay_snapshot(*fig_b).annotations.size(), 1u);
}

// An overlay whose axes or series is gone belongs to no figure: a figure
// destroyed without remove_for_*() must not leak its annotations and tips into
// another figure's snapshot.
TEST(OverlaySnapshot, AnOverlayWhoseTargetIsGoneBelongsToNoFigure)
{
    ui::ThemeManager theme;   // annotations pick their colour from the theme
    ui::ThemeManager::set_current(&theme);
    theme.ensure_initialized();
    struct ResetTheme
    {
        ~ResetTheme() { ui::ThemeManager::set_current(nullptr); }
    } reset_theme;

    auto fig_a = figure_with_line();
    auto fig_b = figure_with_line();
    fig_b->subplot(1, 1, 1);
    const Axes*   ax_a = fig_a->axes()[0].get();
    const Series* s_a  = ax_a->series()[0].get();

    DataInteraction di;
    di.add_marker(1.0, 2.0, s_a, 1, ax_a);   // tip on F1's axes and series
    di.add_marker(3.0, 4.0, s_a, 2);         // tip on F1's series only
    di.annotations().add(1.0f, 1.0f, ax_a);
    di.annotations().annotations_mut().back().text = "peak A";
    for (auto& a : di.annotations().annotations_mut())
        a.editing = false;

    // F1 is destroyed without remove_for_axes(): its axes and series die.
    fig_a.reset();

    const OverlaySnapshot b = di.capture_overlay_snapshot(*fig_b);
    EXPECT_TRUE(b.annotations.empty()) << "the annotation on the dead axes leaked into F2";
    EXPECT_TRUE(b.markers.empty()) << "the tips of the dead series leaked into F2";
}

TEST_F(FileModelFixture, EditingDataTipsAndAnnotationsMarksTheDocument)
{
    const FigureId id = registry_.register_figure(figure_with_line());
    auto&          ui = build(id);
    ASSERT_TRUE(ui.data_interaction);
    ui.document.detect_changes();   // baseline
    ASSERT_FALSE(ui.document.is_modified());

    Figure*       fig = registry_.get(id);
    const Axes*   ax  = fig->axes()[0].get();
    const Series* s   = ax->series()[0].get();
    ui.data_interaction->add_marker(1.0, 2.0, s, 1, ax);
    ui.document.detect_changes();
    EXPECT_TRUE(ui.document.is_figure_modified(id));

    ASSERT_TRUE(ui.document.save_to((config_dir_ / "review.spectra").string()));
    ASSERT_FALSE(ui.document.is_modified());
    ui.data_interaction->annotations().add(1.0f, 1.0f, ax);
    auto& ann   = ui.data_interaction->annotations().annotations_mut().back();
    ann.text    = "note";
    ann.editing = false;
    ui.document.detect_changes();
    EXPECT_TRUE(ui.document.is_modified());

    // A save writes them, so the saved document is clean again.
    ASSERT_TRUE(ui.document.save_to((config_dir_ / "review.spectra").string()));
    ui.document.detect_changes();
    EXPECT_FALSE(ui.document.is_modified());
}

// ─── Start page (#163) reconciliation ────────────────────────────────────────

TEST_F(FileModelFixture, OpenPathAndOpenRecentShareTheFileModel)
{
    const fs::path dir = fresh_dir("open_path");
    const FigureId id  = registry_.register_figure(figure_with_line());
    auto&          ui  = build(id, true);
    ASSERT_NE(ui.imgui_ui, nullptr);
    ui::settings::SettingsStore store;
    ui.imgui_ui->set_settings_store(&store);

    // Saved workspace: listed by Open Recent next to recent data files.
    const std::string doc_path = (dir / "run.spectra").string();
    ASSERT_TRUE(ui.document.save_to(doc_path));
    const std::string csv_path = (dir / "data.csv").string();
    std::ofstream(csv_path) << "t,v\n0,1\n";
    store.add_recent_file(csv_path);

    auto& bar = ui.app_shell->menu_bar();
    ui.app_shell->ensure_initialized();
    ui::shell::SpectraAppShell::sync_recent_layouts_menu(bar, ui.imgui_ui.get());
    std::vector<std::string> recent_labels;
    for (const auto& item : bar.menu("File").items())
        if (item.label == ui::shell::SpectraAppShell::RECENT_LAYOUTS_MENU)
            for (const auto& sub : item.submenu)
                recent_labels.push_back(sub.label);
    ASSERT_GE(recent_labels.size(), 2u);
    EXPECT_EQ(recent_labels[0], "data.csv");
    EXPECT_EQ(recent_labels[1], "run.spectra");

    // open_path() (start page, command line, drops) goes through the
    // window's handler: a .spectra workspace opens as tabs, with a toast.
    ui.toasts.clear();
    EXPECT_TRUE(ui.imgui_ui->open_path(doc_path));
    EXPECT_EQ(ui.fig_mgr->count(), 2u);
    ASSERT_FALSE(ui.toasts.empty());
    EXPECT_EQ(ui.toasts.toasts().back().kind, ui::ToastKind::Success);

    // A missing file is reported and dropped from the recent list.
    store.add_recent_file((dir / "gone.csv").string());
    ui.toasts.clear();
    EXPECT_FALSE(ui.imgui_ui->open_path((dir / "gone.csv").string()));
    ASSERT_FALSE(ui.toasts.empty());
    EXPECT_EQ(ui.toasts.toasts().back().kind, ui::ToastKind::Error);
    const auto& files = store.data().recent_files;
    EXPECT_EQ(std::find(files.begin(), files.end(), (dir / "gone.csv").string()), files.end());

    // A log given by a relative path: the toast and the Log Browser name the full one.
    const std::string full = fs::absolute("no_such_folder/missing.ulg").string();
    ui.toasts.clear();
    EXPECT_FALSE(ui.imgui_ui->open_path("no_such_folder/missing.ulg"));
    ASSERT_FALSE(ui.toasts.empty());
    EXPECT_NE(ui.toasts.toasts().back().detail.find(full), std::string::npos)
        << ui.toasts.toasts().back().detail;
    EXPECT_TRUE(ui.log_browser_panel.status_is_error());
    EXPECT_NE(ui.log_browser_panel.status().find(full), std::string::npos)
        << ui.log_browser_panel.status();

    ui.imgui_ui->set_settings_store(nullptr);
    fs::remove_all(dir);
}

#endif   // SPECTRA_USE_IMGUI
