//! Node state tables for `REQ_SET_PROPERTIES` (protocol 1.2).
//!
//! A request names a node of a figure (an axes, a series, the series type's
//! own table, ...), the IDs of the properties to set, and a buffer of the
//! node's state table (`src/doc/schema/doc_state.fbs`, generated in
//! `generated/doc_state_generated.rs`) that holds their values.  A
//! property's ID is its field's slot in the table; the node's other
//! properties keep their values.

use flatbuffers::{FlatBufferBuilder, VOffsetT, WIPOffset};

use crate::color::ColorSpec;
use crate::generated::{doc, fb};

/// The ID of the property whose vtable offset is `vt` (a `VT_*` constant of a
/// generated table): its slot.
pub(crate) const fn prop(vt: VOffsetT) -> u16 {
    (vt - 4) / 2
}

/// One `REQ_SET_PROPERTIES`: which node, the property IDs, and a buffer of
/// the node's state table with their values.
#[derive(Debug, Clone, PartialEq, Eq)]
pub(crate) struct NodeChange {
    pub node: fb::PropertyNode,
    pub props: Vec<u16>,
    pub state: Vec<u8>,
}

fn change<T>(
    node: fb::PropertyNode,
    props: Vec<u16>,
    mut fbb: FlatBufferBuilder<'_>,
    root: WIPOffset<T>,
) -> NodeChange {
    fbb.finish_minimal(root);
    NodeChange {
        node,
        props,
        state: fbb.finished_data().to_vec(),
    }
}

/// An axes' text.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum AxesText {
    Title,
    XLabel,
    YLabel,
}

/// Title or label of a 2D or 3D axes.
pub(crate) fn axes_text(is_3d: bool, which: AxesText, text: &str) -> NodeChange {
    let mut fbb = FlatBufferBuilder::with_capacity(64 + text.len());
    let s = Some(fbb.create_string(text));
    let n = fb::PropertyNode::AXES;
    if is_3d {
        let (vt, args) = match which {
            AxesText::Title => (
                doc::Axes3DState::VT_TITLE,
                doc::Axes3DStateArgs {
                    title: s,
                    ..Default::default()
                },
            ),
            AxesText::XLabel => (
                doc::Axes3DState::VT_XLABEL,
                doc::Axes3DStateArgs {
                    xlabel: s,
                    ..Default::default()
                },
            ),
            AxesText::YLabel => (
                doc::Axes3DState::VT_YLABEL,
                doc::Axes3DStateArgs {
                    ylabel: s,
                    ..Default::default()
                },
            ),
        };
        let root = doc::Axes3DState::create(&mut fbb, &args);
        change(n, vec![prop(vt)], fbb, root)
    } else {
        let (vt, args) = match which {
            AxesText::Title => (
                doc::AxesState::VT_TITLE,
                doc::AxesStateArgs {
                    title: s,
                    ..Default::default()
                },
            ),
            AxesText::XLabel => (
                doc::AxesState::VT_XLABEL,
                doc::AxesStateArgs {
                    xlabel: s,
                    ..Default::default()
                },
            ),
            AxesText::YLabel => (
                doc::AxesState::VT_YLABEL,
                doc::AxesStateArgs {
                    ylabel: s,
                    ..Default::default()
                },
            ),
        };
        let root = doc::AxesState::create(&mut fbb, &args);
        change(n, vec![prop(vt)], fbb, root)
    }
}

/// The x (`axis` 0) or y (1) limits of a 2D or 3D axes.
pub(crate) fn axes_limits(is_3d: bool, axis: usize, lo: f64, hi: f64) -> NodeChange {
    let mut fbb = FlatBufferBuilder::with_capacity(64);
    let lim = doc::Limits::new(lo, hi);
    let n = fb::PropertyNode::AXES;
    if is_3d {
        let mut args = doc::Axes3DStateArgs::default();
        let vt = if axis == 0 {
            args.x_limits = Some(&lim);
            doc::Axes3DState::VT_X_LIMITS
        } else {
            args.y_limits = Some(&lim);
            doc::Axes3DState::VT_Y_LIMITS
        };
        let root = doc::Axes3DState::create(&mut fbb, &args);
        change(n, vec![prop(vt)], fbb, root)
    } else {
        let mut args = doc::AxesStateArgs::default();
        let vt = if axis == 0 {
            args.x_limits = Some(&lim);
            doc::AxesState::VT_X_LIMITS
        } else {
            args.y_limits = Some(&lim);
            doc::AxesState::VT_Y_LIMITS
        };
        let root = doc::AxesState::create(&mut fbb, &args);
        change(n, vec![prop(vt)], fbb, root)
    }
}

/// Grid on or off, 2D or 3D axes.
pub(crate) fn axes_grid(is_3d: bool, visible: bool) -> NodeChange {
    let mut fbb = FlatBufferBuilder::with_capacity(64);
    let n = fb::PropertyNode::AXES;
    if is_3d {
        let args = doc::Axes3DStateArgs {
            grid: visible,
            ..Default::default()
        };
        let root = doc::Axes3DState::create(&mut fbb, &args);
        change(n, vec![prop(doc::Axes3DState::VT_GRID)], fbb, root)
    } else {
        let args = doc::AxesStateArgs {
            grid: visible,
            ..Default::default()
        };
        let root = doc::AxesState::create(&mut fbb, &args);
        change(n, vec![prop(doc::AxesState::VT_GRID)], fbb, root)
    }
}

/// A SeriesState of scalars only.
fn series(vt: VOffsetT, args: &doc::SeriesStateArgs<'_>) -> NodeChange {
    let mut fbb = FlatBufferBuilder::with_capacity(64);
    let root = doc::SeriesState::create(&mut fbb, args);
    change(fb::PropertyNode::SERIES, vec![prop(vt)], fbb, root)
}

/// A series' legend label.
pub(crate) fn series_label(label: &str) -> NodeChange {
    let mut fbb = FlatBufferBuilder::with_capacity(64 + label.len());
    let args = doc::SeriesStateArgs {
        label: Some(fbb.create_string(label)),
        ..Default::default()
    };
    let root = doc::SeriesState::create(&mut fbb, &args);
    change(
        fb::PropertyNode::SERIES,
        vec![prop(doc::SeriesState::VT_LABEL)],
        fbb,
        root,
    )
}

/// A series' colour: explicit RGBA, a format-string letter, or a palette slot.
pub(crate) fn series_color(spec: &ColorSpec) -> NodeChange {
    let mut fbb = FlatBufferBuilder::with_capacity(64);
    let (color_type, color) = match spec {
        ColorSpec::Rgba(c) => {
            let rgba = doc::Color::new(c.r, c.g, c.b, c.a);
            let t =
                doc::ExplicitColor::create(&mut fbb, &doc::ExplicitColorArgs { rgba: Some(&rgba) });
            (doc::ColorSource::ExplicitColor, t.as_union_value())
        }
        ColorSpec::Letter(l) => {
            let t = doc::LetterColor::create(&mut fbb, &doc::LetterColorArgs { letter: *l as u8 });
            (doc::ColorSource::LetterColor, t.as_union_value())
        }
        ColorSpec::Palette(n) => {
            let t = doc::PaletteColor::create(
                &mut fbb,
                &doc::PaletteColorArgs {
                    slot: i32::try_from(*n).unwrap_or(i32::MAX),
                },
            );
            (doc::ColorSource::PaletteColor, t.as_union_value())
        }
    };
    let args = doc::SeriesStateArgs {
        color_type,
        color: Some(color),
        ..Default::default()
    };
    let root = doc::SeriesState::create(&mut fbb, &args);
    change(
        fb::PropertyNode::SERIES,
        vec![prop(doc::SeriesState::VT_COLOR)],
        fbb,
        root,
    )
}

/// A series shown or hidden.
pub(crate) fn series_visible(visible: bool) -> NodeChange {
    series(
        doc::SeriesState::VT_VISIBLE,
        &doc::SeriesStateArgs {
            visible,
            ..Default::default()
        },
    )
}

/// A series' opacity.
pub(crate) fn series_opacity(opacity: f32) -> NodeChange {
    series(
        doc::SeriesState::VT_OPACITY,
        &doc::SeriesStateArgs {
            opacity,
            ..Default::default()
        },
    )
}

/// The width of a 2D or 3D line (the series type's own table).
pub(crate) fn line_width(is_3d: bool, width: f32) -> NodeChange {
    let mut fbb = FlatBufferBuilder::with_capacity(64);
    let n = fb::PropertyNode::SERIES_KIND;
    if is_3d {
        let args = doc::Line3DStateArgs {
            width,
            ..Default::default()
        };
        let root = doc::Line3DState::create(&mut fbb, &args);
        change(n, vec![prop(doc::Line3DState::VT_WIDTH)], fbb, root)
    } else {
        let args = doc::LineStateArgs {
            width,
            ..Default::default()
        };
        let root = doc::LineState::create(&mut fbb, &args);
        change(n, vec![prop(doc::LineState::VT_WIDTH)], fbb, root)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::color::Color;
    use flatbuffers::root;

    // The IDs are the fields' slots in doc_state.fbs, as the C++ backend and
    // the Python client number them.
    #[test]
    fn ids_are_the_schema_slots() {
        assert_eq!(axes_text(false, AxesText::Title, "t").props, vec![0]);
        assert_eq!(axes_text(false, AxesText::XLabel, "x").props, vec![1]);
        assert_eq!(axes_text(false, AxesText::YLabel, "y").props, vec![2]);
        assert_eq!(axes_limits(false, 0, 0.0, 1.0).props, vec![3]);
        assert_eq!(axes_limits(false, 1, 0.0, 1.0).props, vec![4]);
        assert_eq!(series_label("a").props, vec![0]);
        assert_eq!(series_color(&ColorSpec::Palette(1)).props, vec![2]);
        assert_eq!(series_visible(true).props, vec![3]);
        assert_eq!(series_opacity(0.5).props, vec![7]);
        // 3D tables have zlabel after ylabel: their limits sit one slot on.
        assert_eq!(axes_limits(true, 0, 0.0, 1.0).props, vec![4]);
        assert_eq!(axes_limits(true, 1, 0.0, 1.0).props, vec![5]);
    }

    #[test]
    fn buffers_hold_the_values() {
        let c = axes_text(false, AxesText::Title, "hello");
        assert_eq!(c.node, fb::PropertyNode::AXES);
        assert_eq!(
            root::<doc::AxesState>(&c.state).unwrap().title(),
            Some("hello")
        );

        let c = axes_limits(true, 1, -2.0, 3.5);
        let lim = root::<doc::Axes3DState>(&c.state)
            .unwrap()
            .y_limits()
            .copied()
            .unwrap();
        assert_eq!((lim.lower(), lim.upper()), (-2.0, 3.5));
        assert!(root::<doc::Axes3DState>(&c.state)
            .unwrap()
            .x_limits()
            .is_none());

        let c = axes_grid(false, false);
        assert!(!root::<doc::AxesState>(&c.state).unwrap().grid());

        let c = series_color(&ColorSpec::Rgba(Color::rgba(0.25, 0.5, 0.75, 1.0)));
        assert_eq!(c.node, fb::PropertyNode::SERIES);
        let s = root::<doc::SeriesState>(&c.state).unwrap();
        let rgba = *s.color_as_explicit_color().unwrap().rgba().unwrap();
        assert_eq!(
            (rgba.r(), rgba.g(), rgba.b(), rgba.a()),
            (0.25, 0.5, 0.75, 1.0)
        );

        let c = series_color(&ColorSpec::Letter('r'));
        let s = root::<doc::SeriesState>(&c.state).unwrap();
        assert_eq!(s.color_as_letter_color().unwrap().letter(), b'r');

        let c = series_color(&ColorSpec::Palette(3));
        let s = root::<doc::SeriesState>(&c.state).unwrap();
        assert_eq!(s.color_as_palette_color().unwrap().slot(), 3);

        let c = line_width(false, 3.5);
        assert_eq!(c.node, fb::PropertyNode::SERIES_KIND);
        assert_eq!(c.props, vec![prop(doc::LineState::VT_WIDTH)]);
        assert_eq!(root::<doc::LineState>(&c.state).unwrap().width(), 3.5);
        let c = line_width(true, 4.5);
        assert_eq!(root::<doc::Line3DState>(&c.state).unwrap().width(), 4.5);

        let c = series_opacity(0.25);
        assert_eq!(root::<doc::SeriesState>(&c.state).unwrap().opacity(), 0.25);
        let c = series_visible(false);
        assert!(!root::<doc::SeriesState>(&c.state).unwrap().visible());
    }
}
