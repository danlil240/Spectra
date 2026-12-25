// A figure that moves to another window takes its unsaved state along, and the
// file too when no other figure of that file stays behind.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "ui/workspace/document_session.hpp"

using namespace spectra;

namespace
{

// One window: its figures and its document.
struct Window
{
    std::vector<std::pair<FigureId, Figure*>> figures;
    DocumentSession                           doc;

    Window()
    {
        doc.set_snapshot_fn(
            [this]()
            {
                DocumentTracker::Snapshot s;
                s.structure = 17;
                for (const auto& [id, fig] : figures)
                {
                    if (is_blank_figure(*fig))
                    {
                        s.figures.emplace_back(id, k_blank_figure);
                        continue;
                    }
                    s.structure = s.structure * 31 + id;
                    s.figures.emplace_back(id, figure_fingerprint(*fig));
                }
                return s;
            });
    }
    void add(FigureId id, Figure& fig) { figures.emplace_back(id, &fig); }
    // What the frame loop does: the user's changes, then the program's.
    void frame()
    {
        doc.detect_changes();
        doc.absorb_external_changes();
    }
};

std::unique_ptr<Figure> make_figure()
{
    auto fig = std::make_unique<Figure>();
    fig->subplot(1, 1, 1).line(std::vector<float>{0, 1}, std::vector<float>{0, 1});
    return fig;
}

void move_figure(Window& from, Window& to, FigureId id)
{
    auto       handed = from.doc.hand_over_figure(id);
    const auto it     = std::find_if(from.figures.begin(),
                                 from.figures.end(),
                                 [id](const auto& f) { return f.first == id; });
    Figure*    fig    = it->second;
    from.figures.erase(it);
    from.doc.hand_over_done();
    to.add(id, *fig);
    to.doc.adopt_figure(id, std::move(handed));
    // The agent absorbs before it checks, the app checks first: neither order
    // may lose the state.
    to.doc.absorb_external_changes();
    from.doc.absorb_external_changes();
    to.frame();
    from.frame();
}

void edit(Figure& fig, const char* title)
{
    fig.axes_mut()[0]->title(title);
}

}   // namespace

TEST(FigureHandover, UnsavedEditGoesWithTheFigure)
{
    auto   a = make_figure(), b = make_figure();
    Window w1, w2;
    w1.add(1, *a);
    w1.add(2, *b);
    w1.frame();
    edit(*b, "mine");   // not even a frame between the edit and the move
    move_figure(w1, w2, 2);
    EXPECT_TRUE(w2.doc.is_modified());
    EXPECT_TRUE(w2.doc.is_figure_modified(2));
    EXPECT_FALSE(w2.doc.confirm_close_window({}));
    EXPECT_FALSE(w1.doc.is_figure_modified(1));

    // Back to the saved state (undo): nothing to lose any more.
    edit(*b, "");
    w2.frame();
    EXPECT_FALSE(w2.doc.is_modified());
}

TEST(FigureHandover, PlotsNobodyChangedDoNotAsk)
{
    auto   a = make_figure(), b = make_figure(), c = make_figure();
    Window w1, w2;
    w1.add(1, *a);
    w1.frame();
    w1.add(2, *b);   // the program adds a tab
    w1.doc.absorb_external_changes();
    w1.frame();
    move_figure(w1, w2, 2);
    EXPECT_FALSE(w1.doc.is_modified());
    EXPECT_FALSE(w2.doc.is_modified());
    // Dropped into a window that already shows something, and back.
    move_figure(w2, w1, 2);
    EXPECT_FALSE(w1.doc.is_modified());
    EXPECT_FALSE(w2.doc.is_modified());
}

TEST(FigureHandover, APlottedDataFileIsAsUnchangedAsBefore)
{
    Window w1, w2;
    auto   a = make_figure(), b = make_figure();
    w1.frame();
    w1.add(1, *a);
    w1.doc.data_file_plotted(1);
    w1.frame();
    w1.add(2, *b);
    w1.doc.data_file_plotted(2);
    w1.frame();
    ASSERT_FALSE(w1.doc.is_modified());
    move_figure(w1, w2, 1);
    EXPECT_FALSE(w2.doc.is_figure_modified(1));
    EXPECT_FALSE(w2.doc.is_modified());
    edit(*a, "mine");
    w2.frame();
    EXPECT_TRUE(w2.doc.is_figure_modified(1));
}

TEST(FigureHandover, ATabTheUserMadeIsUnsavedWork)
{
    auto   a = make_figure(), b = make_figure();
    Window w1, w2;
    w1.add(1, *a);
    w1.frame();
    w1.add(2, *b);
    w1.frame();
    ASSERT_TRUE(w1.doc.is_modified());
    move_figure(w1, w2, 2);
    EXPECT_TRUE(w2.doc.is_modified());
    EXPECT_FALSE(w1.doc.is_modified()) << "the first window is as it was before the new tab";
}

// An empty tab torn off into a window of its own: nothing to ask there, until
// something is plotted in it.
TEST(FigureHandover, AnEmptyTabIsNoUnsavedWork)
{
    auto   a = make_figure();
    Figure empty;
    empty.subplot(1, 1, 1);
    Window w1, w2;
    w1.add(1, *a);
    w1.doc.adopt_opened("one.spectra");
    w1.frame();
    w1.add(2, empty);
    w1.frame();
    move_figure(w1, w2, 2);
    EXPECT_FALSE(w1.doc.is_modified());
    EXPECT_FALSE(w2.doc.is_modified());
    EXPECT_TRUE(w2.doc.confirm_close_window({}));

    empty.axes_mut()[0]->line(std::vector<float>{0, 1}, std::vector<float>{0, 1});
    w2.frame();
    EXPECT_TRUE(w2.doc.is_figure_modified(2));
}

TEST(FigureHandover, FileGoesAlongOnlyWithItsLastFigure)
{
    auto   a = make_figure(), b = make_figure();
    Window w1, w2, w3;
    w1.add(1, *a);
    w1.add(2, *b);
    w1.doc.adopt_opened("both.spectra");
    w1.frame();

    // Figure 1 is still here: the file stays, and both windows now differ
    // from what is on disk.
    move_figure(w1, w2, 2);
    EXPECT_EQ(w1.doc.path(), "both.spectra");
    EXPECT_EQ(w2.doc.path(), "");
    EXPECT_TRUE(w1.doc.is_modified());
    EXPECT_TRUE(w2.doc.is_modified());

    // Dropped back: as on disk again.
    move_figure(w2, w1, 2);
    EXPECT_FALSE(w1.doc.is_modified());
    EXPECT_FALSE(w2.doc.is_modified());

    // The last figure of the file takes it along; the new tab stays, untitled.
    auto   c = make_figure(), d = make_figure();
    Window w4;
    w4.add(3, *c);
    w4.doc.adopt_opened("one.spectra");
    w4.add(4, *d);
    w4.frame();
    move_figure(w4, w3, 3);
    EXPECT_EQ(w3.doc.path(), "one.spectra");
    EXPECT_FALSE(w3.doc.is_modified());
    EXPECT_EQ(w4.doc.path(), "");
    EXPECT_TRUE(w4.doc.is_modified());
}

// Save writes to the file only while a figure of it is in the window: a figure
// that came with the file counts as one.
TEST(FigureHandover, TheFileStaysWithItsFigureInTheNewWindow)
{
    auto   a = make_figure(), b = make_figure();
    Window w1, w2;
    w1.add(1, *a);
    w1.doc.adopt_opened("one.spectra");
    w1.frame();
    move_figure(w1, w2, 1);
    w2.add(2, *b);
    for (int i = 0; i < 3; ++i)
        w2.frame();
    EXPECT_EQ(w2.doc.path(), "one.spectra");

    w2.figures.erase(w2.figures.begin());   // the figure of the file is closed
    w2.frame();
    EXPECT_EQ(w2.doc.path(), "") << "saving would replace the file with another figure";
}

TEST(FigureHandover, EmptiedWindowHasNothingToAsk)
{
    auto   a = make_figure(), b = make_figure();
    Window w1, w2;
    w1.add(1, *a);
    w1.doc.adopt_opened("one.spectra");
    w1.frame();
    edit(*a, "mine");
    w1.frame();
    w2.add(2, *b);
    w2.doc.adopt_opened("other.spectra");
    w2.frame();

    move_figure(w1, w2, 1);
    EXPECT_FALSE(w1.doc.is_modified());
    EXPECT_EQ(w1.doc.path(), "");
    EXPECT_EQ(w2.doc.path(), "other.spectra") << "a window with a file keeps its own";
    EXPECT_TRUE(w2.doc.is_modified());
}

TEST(FigureHandover, RestoredWorkStaysUnsaved)
{
    auto   a = make_figure(), b = make_figure();
    Window w1, w2;
    w1.add(1, *a);
    w1.add(2, *b);
    w1.frame();
    w1.doc.mark_modified();
    move_figure(w1, w2, 2);
    EXPECT_TRUE(w1.doc.is_modified());
    EXPECT_TRUE(w2.doc.is_modified());
}

TEST(FigureHandover, AViewerWindowStillClosesWithoutAsking)
{
    auto   a = make_figure(), b = make_figure();
    Window w1, w2;
    w1.doc.set_ask_untitled(false);
    w2.doc.set_ask_untitled(false);
    w1.add(1, *a);
    w1.add(2, *b);
    w1.frame();
    edit(*b, "mine");
    move_figure(w1, w2, 2);
    EXPECT_TRUE(w2.doc.confirm_close_window({}));
}
