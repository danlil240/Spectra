// Text annotations (Axes::text / Axes::annotate) over IPC: state mapping,
// packed property/diff layout, daemon FigureModel documents and the
// incremental diff helper.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include <vector>

#include "daemon/figure_model.hpp"
#include "ipc/annotation_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
#include "model_edits.hpp"
#include "support/series_samples.hpp"

using namespace spectra;
namespace ipc = spectra::ipc;

namespace
{

ipc::SnapshotAnnotationState make_state(float x, const char* text)
{
    ipc::SnapshotAnnotationState a;
    a.x         = x;
    a.y         = 2.5f;
    a.text      = text;
    a.has_color = true;
    a.color_r   = 0.9f;
    a.color_g   = 0.1f;
    a.color_b   = 0.2f;
    a.color_a   = 0.8f;
    a.font_size = 16.0f;
    a.halign    = 2;
    a.valign    = 0;
    a.has_arrow = true;
    a.arrow_x   = -1.0f;
    a.arrow_y   = 4.0f;
    a.visible   = false;
    return a;
}

}   // namespace

TEST(TextAnnotationIpc, PackUnpackRoundTrip)
{
    const auto a      = make_state(1.5f, "peak");
    const auto packed = ipc::pack_annotation(a);
    ASSERT_EQ(packed.size(), ipc::ANNOTATION_PACKED_FLOATS);

    ipc::SnapshotAnnotationState b;
    ASSERT_TRUE(ipc::unpack_annotation(packed, "peak", b));
    EXPECT_EQ(a, b);
}

TEST(TextAnnotationIpc, UnpackRejectsShortPayload)
{
    std::vector<float>           short_data(ipc::ANNOTATION_PACKED_FLOATS - 1, 0.0f);
    ipc::SnapshotAnnotationState out;
    out.text = "unchanged";
    EXPECT_FALSE(ipc::unpack_annotation(short_data, "x", out));
    EXPECT_EQ(out.text, "unchanged");
}

TEST(TextAnnotationIpc, DiffOpCodecCarriesAnnotationOps)
{
    ipc::StateDiffPayload diff;
    const auto            a = make_state(4.0f, "moved");
    diff.ops.push_back(ipc::make_annotation_op(ipc::DiffOp::Type::SET_ANNOTATION, 9, 0, 1, &a));
    diff.ops.push_back(
        ipc::make_annotation_op(ipc::DiffOp::Type::CLEAR_ANNOTATIONS, 9, 0, 0, nullptr));

    auto decoded = ipc::decode_state_diff(ipc::encode_state_diff(diff));
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->ops.size(), 2u);
    EXPECT_EQ(decoded->ops[0].type, ipc::DiffOp::Type::SET_ANNOTATION);
    EXPECT_EQ(decoded->ops[0].series_index, 1u);
    ipc::SnapshotAnnotationState back;
    ASSERT_TRUE(ipc::unpack_annotation(decoded->ops[0].data, decoded->ops[0].str_val, back));
    EXPECT_EQ(back, a);
    EXPECT_EQ(decoded->ops[1].type, ipc::DiffOp::Type::CLEAR_ANNOTATIONS);
}

TEST(TextAnnotationIpc, AxesAnnotationsMapToState)
{
    Axes ax;
    ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    ax.text(0.5f, 0.25f, "plain");
    ax.annotate("max", 1.0f, 1.0f, 0.2f, 0.9f).color(Color(1.0f, 0.0f, 0.0f)).font_size(18.0f);

    const auto& anns = ax.annotations();
    ASSERT_EQ(anns.size(), 2u);
    const auto a0 = ipc::annotation_to_state(*anns[0]);
    EXPECT_EQ(a0.text, "plain");
    EXPECT_FLOAT_EQ(a0.x, 0.5f);
    EXPECT_FALSE(a0.has_color);
    EXPECT_FALSE(a0.has_arrow);
    const auto a1 = ipc::annotation_to_state(*anns[1]);
    EXPECT_EQ(a1.text, "max");
    EXPECT_TRUE(a1.has_arrow);
    EXPECT_FLOAT_EQ(a1.arrow_x, 1.0f);
    EXPECT_TRUE(a1.has_color);
    EXPECT_FLOAT_EQ(a1.color_r, 1.0f);
    EXPECT_FLOAT_EQ(a1.font_size, 18.0f);
    EXPECT_EQ(a1.halign, static_cast<uint8_t>(TextAnnotation::HAlign::Center));
}

TEST(TextAnnotationIpc, SnapshotUsesTabTitle)
{
    daemon::FigureModel model;
    model.create_figure("Telemetry");
    EXPECT_EQ(model.snapshot().figures[0].title, "Telemetry");
}

TEST(TextAnnotationIpc, StateRoundTripsThroughTextAnnotation)
{
    Axes       ax;
    const auto a = make_state(3.0f, "rt");
    ipc::apply_annotation_state(ax.text(0.0f, 0.0f, ""), a);
    ASSERT_EQ(ax.annotations().size(), 1u);
    EXPECT_EQ(ipc::annotation_to_state(*ax.annotations()[0]), a);
}

TEST(TextAnnotationIpc, DiffAnnotationsReproducesTarget)
{
    const std::vector<ipc::SnapshotAnnotationState> before = {make_state(1.0f, "a"),
                                                              make_state(2.0f, "b")};
    auto                                            edited = before;
    edited[1].text                                         = "b2";
    auto appended                                          = edited;
    appended.push_back(make_state(3.0f, "c"));
    const std::vector<ipc::SnapshotAnnotationState> shrunk = {make_state(5.0f, "z")};

    using List = std::vector<ipc::SnapshotAnnotationState>;
    for (const List* target : std::vector<const List*>{&edited, &appended, &shrunk, &before})
    {
        auto ops  = ipc::diff_annotations(before, *target, 1, 0);
        auto list = before;
        for (const auto& op : ops)
            ASSERT_TRUE(ipc::apply_annotation_op(list, op));
        EXPECT_EQ(list, *target);
    }

    // Pure append/edit never clears (cheap for the window).
    auto ops = ipc::diff_annotations(before, appended, 1, 0);
    ASSERT_EQ(ops.size(), 2u);
    EXPECT_EQ(ops[0].type, ipc::DiffOp::Type::SET_ANNOTATION);
    EXPECT_EQ(ops[1].type, ipc::DiffOp::Type::ADD_ANNOTATION);
    EXPECT_TRUE(ipc::diff_annotations(before, before, 1, 0).empty());
}

TEST(TextAnnotationIpc, FigureModelAddSetClear)
{
    daemon::FigureModel model;
    auto                fid = model.create_figure("f");
    model.add_axes(fid);

    std::string why;
    EXPECT_FALSE(model.add_annotation(fid, 5, {}, {}, &why));
    EXPECT_FALSE(model.set_properties(fid, ipc::PropertyNode::Annotation, 0, 0, {}, {}, &why));

    auto rev = model.revision();
    ASSERT_TRUE(test::add_annotation(model, fid, 0, 1.0f, 2.5f, "one"));
    EXPECT_GT(model.revision(), rev);
    ASSERT_TRUE(test::add_annotation(model, fid, 0, 2.0f, 2.5f, "two"));
    EXPECT_EQ(model.annotation_count(fid, 0), 2u);

    ASSERT_TRUE(test::set_annotation(model, fid, 0, 1, 9.0f, 2.5f, "two'"));

    // The document carries the annotations.
    const auto d = test::doc_of(model, fid);
    ASSERT_TRUE(d);
    ASSERT_EQ(d->axes.size(), 1u);
    ASSERT_EQ(d->axes[0]->annotations.size(), 2u);
    EXPECT_EQ(d->axes[0]->annotations[1]->text, "two'");
    EXPECT_FLOAT_EQ(d->axes[0]->annotations[1]->x, 9.0f);

    ipc::DiffOp op;
    ASSERT_TRUE(model.clear_annotations(fid, 0, &op));
    EXPECT_EQ(op.type, ipc::DiffOp::Type::CLEAR_ANNOTATIONS);
    EXPECT_EQ(model.annotation_count(fid, 0), 0u);

    // A document an app pushes keeps its annotations (its live Figure).
    const uint64_t app = model.create_figure("app");
    Figure         fig;
    auto&          fax = fig.subplot(1, 1, 1);
    fax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    fax.text(1.0f, 2.5f, "from app");
    auto cap = ipc::capture_figure_document(fig, app);
    ASSERT_TRUE(cap);
    ASSERT_TRUE(model.attach_document(app, *cap));
    const Figure* app_fig = model.live_figure(app);
    ASSERT_TRUE(app_fig);
    ASSERT_EQ(app_fig->axes().size(), 1u);
    const auto* aax = dynamic_cast<const Axes*>(app_fig->axes()[0].get());
    ASSERT_NE(aax, nullptr);
    EXPECT_EQ(aax->annotations().size(), 1u);
}
