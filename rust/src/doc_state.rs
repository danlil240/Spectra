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
    /// The annotation of the axes, for node ANNOTATION.
    pub annotation: u32,
    pub props: Vec<u16>,
    pub state: Vec<u8>,
}

pub(crate) fn change<T>(
    node: fb::PropertyNode,
    props: Vec<u16>,
    mut fbb: FlatBufferBuilder<'_>,
    root: WIPOffset<T>,
) -> NodeChange {
    fbb.finish_minimal(root);
    NodeChange {
        node,
        annotation: 0,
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

/// The x (`axis` 0), y (1) or, on a 3D axes, z (2) limits of an axes.
pub(crate) fn axes_limits(is_3d: bool, axis: usize, lo: f64, hi: f64) -> NodeChange {
    let mut fbb = FlatBufferBuilder::with_capacity(64);
    let lim = doc::Limits::new(lo, hi);
    let n = fb::PropertyNode::AXES;
    if is_3d {
        let mut args = doc::Axes3DStateArgs::default();
        let vt = match axis {
            0 => {
                args.x_limits = Some(&lim);
                doc::Axes3DState::VT_X_LIMITS
            }
            1 => {
                args.y_limits = Some(&lim);
                doc::Axes3DState::VT_Y_LIMITS
            }
            _ => {
                args.z_limits = Some(&lim);
                doc::Axes3DState::VT_Z_LIMITS
            }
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

// One function per node table: the change setting the fields `vts` of `args`.
macro_rules! node_table {
    ($name:ident, $node:ident, $table:ident, $args:ty) => {
        fn $name(vts: &[VOffsetT], mut fbb: FlatBufferBuilder<'_>, args: &$args) -> NodeChange {
            let root = doc::$table::create(&mut fbb, args);
            let props = vts.iter().map(|&vt| prop(vt)).collect();
            change(fb::PropertyNode::$node, props, fbb, root)
        }
    };
}

node_table!(figure_node, FIGURE, FigureState, doc::FigureStateArgs<'_>);
node_table!(axes_node, AXES, AxesState, doc::AxesStateArgs<'_>);
node_table!(axes3d_node, AXES, Axes3DState, doc::Axes3DStateArgs<'_>);
node_table!(series_node, SERIES, SeriesState, doc::SeriesStateArgs<'_>);
node_table!(line_node, SERIES_KIND, LineState, doc::LineStateArgs);
node_table!(line3d_node, SERIES_KIND, Line3DState, doc::Line3DStateArgs);
node_table!(
    scatter_node,
    SERIES_KIND,
    ScatterState,
    doc::ScatterStateArgs<'_>
);
node_table!(
    scatter3d_node,
    SERIES_KIND,
    Scatter3DState,
    doc::Scatter3DStateArgs<'_>
);
node_table!(
    surface_node,
    SERIES_KIND,
    SurfaceState,
    doc::SurfaceStateArgs<'_>
);
node_table!(bar_node, SERIES_KIND, BarState, doc::BarStateArgs<'_>);
node_table!(image_node, SERIES_KIND, ImageState, doc::ImageStateArgs<'_>);
node_table!(
    histogram_node,
    SERIES_KIND,
    HistogramState,
    doc::HistogramStateArgs<'_>
);
node_table!(
    boxplot_node,
    SERIES_KIND,
    BoxPlotState,
    doc::BoxPlotStateArgs<'_>
);
node_table!(
    violin_node,
    SERIES_KIND,
    ViolinState,
    doc::ViolinStateArgs<'_>
);
node_table!(band_node, SERIES_KIND, BandState, doc::BandStateArgs);
node_table!(stem_node, SERIES_KIND, StemState, doc::StemStateArgs);
node_table!(
    contour_node,
    SERIES_KIND,
    ContourState,
    doc::ContourStateArgs<'_>
);

fn builder() -> FlatBufferBuilder<'static> {
    FlatBufferBuilder::with_capacity(64)
}

type Strings<'a> = WIPOffset<flatbuffers::Vector<'a, flatbuffers::ForwardsUOffset<&'a str>>>;

fn strings<'a>(fbb: &mut FlatBufferBuilder<'a>, items: &[String]) -> Strings<'a> {
    let offsets: Vec<_> = items.iter().map(|s| fbb.create_string(s)).collect();
    fbb.create_vector(&offsets)
}

/// The figure's tab title, or (`suptitle`) the title above its subplots.
pub(crate) fn figure_text(suptitle: bool, text: &str) -> NodeChange {
    let mut fbb = builder();
    let s = Some(fbb.create_string(text));
    if suptitle {
        let args = doc::FigureStateArgs {
            suptitle: s,
            ..Default::default()
        };
        figure_node(&[doc::FigureState::VT_SUPTITLE], fbb, &args)
    } else {
        let args = doc::FigureStateArgs {
            tab_title: s,
            ..Default::default()
        };
        figure_node(&[doc::FigureState::VT_TAB_TITLE], fbb, &args)
    }
}

/// Constrained layout and axis sharing (`ShareAxes` values).
pub(crate) fn figure_layout(constrained: bool, share_x: u8, share_y: u8) -> NodeChange {
    let args = doc::FigureStateArgs {
        constrained_layout: constrained,
        share_x: doc::ShareAxes(share_x),
        share_y: doc::ShareAxes(share_y),
        ..Default::default()
    };
    let vts = [
        doc::FigureState::VT_CONSTRAINED_LAYOUT,
        doc::FigureState::VT_SHARE_X,
        doc::FigureState::VT_SHARE_Y,
    ];
    figure_node(&vts, builder(), &args)
}

/// A 2D axes' x (`axis` 0) or y (1) scale (`ScaleType` value).
pub(crate) fn axes_scale(axis: usize, scale: u8) -> NodeChange {
    let s = doc::ScaleType(scale);
    if axis == 0 {
        let args = doc::AxesStateArgs {
            xscale: s,
            ..Default::default()
        };
        axes_node(&[doc::AxesState::VT_XSCALE], builder(), &args)
    } else {
        let args = doc::AxesStateArgs {
            yscale: s,
            ..Default::default()
        };
        axes_node(&[doc::AxesState::VT_YSCALE], builder(), &args)
    }
}

/// Date/time tick labels on a 2D axes' x (`axis` 0) or y (1) axis.
pub(crate) fn axes_datetime(axis: usize, on: bool) -> NodeChange {
    if axis == 0 {
        let args = doc::AxesStateArgs {
            x_datetime: on,
            ..Default::default()
        };
        axes_node(&[doc::AxesState::VT_X_DATETIME], builder(), &args)
    } else {
        let args = doc::AxesStateArgs {
            y_datetime: on,
            ..Default::default()
        };
        axes_node(&[doc::AxesState::VT_Y_DATETIME], builder(), &args)
    }
}

/// A 2D axes' bar mode (`BarMode` value).
pub(crate) fn axes_bar_mode(mode: u8) -> NodeChange {
    let args = doc::AxesStateArgs {
        bar_mode: doc::BarMode(mode),
        ..Default::default()
    };
    axes_node(&[doc::AxesState::VT_BAR_MODE], builder(), &args)
}

/// Fixed ticks on a 2D axes' x (`axis` 0) or y (1) axis: positions and their
/// labels (empty: the formatted values); `None` = automatic ticks.
pub(crate) fn axes_ticks(axis: usize, ticks: Option<(&[f64], &[String])>) -> NodeChange {
    let mut fbb = builder();
    let t = match ticks {
        Some((positions, labels)) => {
            let positions = Some(fbb.create_vector(positions));
            let labels = Some(strings(&mut fbb, labels));
            Some(doc::Ticks::create(
                &mut fbb,
                &doc::TicksArgs { positions, labels },
            ))
        }
        None => None,
    };
    if axis == 0 {
        let args = doc::AxesStateArgs {
            xticks: t,
            ..Default::default()
        };
        axes_node(&[doc::AxesState::VT_XTICKS], fbb, &args)
    } else {
        let args = doc::AxesStateArgs {
            yticks: t,
            ..Default::default()
        };
        axes_node(&[doc::AxesState::VT_YTICKS], fbb, &args)
    }
}

/// The colorbar of a 2D or 3D axes shown or hidden.
pub(crate) fn axes_colorbar(is_3d: bool, visible: bool) -> NodeChange {
    if is_3d {
        let args = doc::Axes3DStateArgs {
            colorbar_visible: visible,
            ..Default::default()
        };
        axes3d_node(&[doc::Axes3DState::VT_COLORBAR_VISIBLE], builder(), &args)
    } else {
        let args = doc::AxesStateArgs {
            colorbar_visible: visible,
            ..Default::default()
        };
        axes_node(&[doc::AxesState::VT_COLORBAR_VISIBLE], builder(), &args)
    }
}

/// The text along the colorbar of a 2D or 3D axes.
pub(crate) fn axes_colorbar_label(is_3d: bool, label: &str) -> NodeChange {
    let mut fbb = builder();
    let s = Some(fbb.create_string(label));
    if is_3d {
        let args = doc::Axes3DStateArgs {
            colorbar_label: s,
            ..Default::default()
        };
        axes3d_node(&[doc::Axes3DState::VT_COLORBAR_LABEL], fbb, &args)
    } else {
        let args = doc::AxesStateArgs {
            colorbar_label: s,
            ..Default::default()
        };
        axes_node(&[doc::AxesState::VT_COLORBAR_LABEL], fbb, &args)
    }
}

/// A 3D axes' light: from the camera (`headlight`) or a fixed direction.
pub(crate) fn axes3d_light_mode(headlight: bool) -> NodeChange {
    let mode = if headlight {
        doc::LightMode::Headlight
    } else {
        doc::LightMode::Fixed
    };
    let args = doc::Axes3DStateArgs {
        light_mode: mode,
        ..Default::default()
    };
    axes3d_node(&[doc::Axes3DState::VT_LIGHT_MODE], builder(), &args)
}

/// A 3D axes' fixed light direction.
pub(crate) fn axes3d_light_dir(dir: [f64; 3]) -> NodeChange {
    let v = doc::Vec3::new(dir[0], dir[1], dir[2]);
    let args = doc::Axes3DStateArgs {
        light_dir: Some(&v),
        ..Default::default()
    };
    axes3d_node(&[doc::Axes3DState::VT_LIGHT_DIR], builder(), &args)
}

/// A 3D axes' fog strength.
pub(crate) fn axes3d_fog(fog: f32) -> NodeChange {
    let args = doc::Axes3DStateArgs {
        fog,
        ..Default::default()
    };
    axes3d_node(&[doc::Axes3DState::VT_FOG], builder(), &args)
}

/// A series' marker size (types other than scatter; see [`scatter_size`]).
pub(crate) fn series_marker_size(size: f32) -> NodeChange {
    let args = doc::SeriesStateArgs {
        marker_size: size,
        ..Default::default()
    };
    series_node(&[doc::SeriesState::VT_MARKER_SIZE], builder(), &args)
}

/// A series' line style (`LineStyle` value).
pub(crate) fn series_line_style(style: u8) -> NodeChange {
    let args = doc::SeriesStateArgs {
        line_style: doc::LineStyle(style),
        ..Default::default()
    };
    series_node(&[doc::SeriesState::VT_LINE_STYLE], builder(), &args)
}

/// A series' marker (`MarkerStyle` value).
pub(crate) fn series_marker_style(marker: u8) -> NodeChange {
    let args = doc::SeriesStateArgs {
        marker_style: doc::MarkerStyle(marker),
        ..Default::default()
    };
    series_node(&[doc::SeriesState::VT_MARKER_STYLE], builder(), &args)
}

/// The point size of a 2D or 3D scatter.
pub(crate) fn scatter_size(is_3d: bool, size: f32) -> NodeChange {
    if is_3d {
        let args = doc::Scatter3DStateArgs {
            size,
            ..Default::default()
        };
        scatter3d_node(&[doc::Scatter3DState::VT_SIZE], builder(), &args)
    } else {
        let args = doc::ScatterStateArgs {
            size,
            ..Default::default()
        };
        scatter_node(&[doc::ScatterState::VT_SIZE], builder(), &args)
    }
}

/// A 2D line's draw style and dense mode (`DrawStyle`, `DenseLineMode` values).
pub(crate) fn line_draw(draw: u8, dense: u8) -> NodeChange {
    let args = doc::LineStateArgs {
        draw_style: doc::DrawStyle(draw),
        dense_mode: doc::DenseLineMode(dense),
        ..Default::default()
    };
    let vts = [doc::LineState::VT_DRAW_STYLE, doc::LineState::VT_DENSE_MODE];
    line_node(&vts, builder(), &args)
}

/// Depth shading of a 3D scatter (`scatter`) or 3D line.
pub(crate) fn depth_shade(scatter: bool, on: bool) -> NodeChange {
    if scatter {
        let args = doc::Scatter3DStateArgs {
            depth_shade: on,
            ..Default::default()
        };
        scatter3d_node(&[doc::Scatter3DState::VT_DEPTH_SHADE], builder(), &args)
    } else {
        let args = doc::Line3DStateArgs {
            depth_shade: on,
            ..Default::default()
        };
        line3d_node(&[doc::Line3DState::VT_DEPTH_SHADE], builder(), &args)
    }
}

/// A surface's edge lines, and their colour when `color` is given.
pub(crate) fn surface_edges(show: bool, color: Option<[f32; 4]>) -> NodeChange {
    let c = color.map(|c| doc::Color::new(c[0], c[1], c[2], c[3]));
    let args = doc::SurfaceStateArgs {
        show_edges: show,
        edge_color: c.as_ref(),
        ..Default::default()
    };
    let mut vts = vec![doc::SurfaceState::VT_SHOW_EDGES];
    if c.is_some() {
        vts.push(doc::SurfaceState::VT_EDGE_COLOR);
    }
    surface_node(&vts, builder(), &args)
}

/// A surface's contour lines on the floor of the box, and their count when
/// `levels` is given.
pub(crate) fn surface_contours(on: bool, levels: Option<i32>) -> NodeChange {
    let mut args = doc::SurfaceStateArgs {
        contour_projection: on,
        ..Default::default()
    };
    let mut vts = vec![doc::SurfaceState::VT_CONTOUR_PROJECTION];
    if let Some(n) = levels {
        args.contour_levels = n;
        vts.push(doc::SurfaceState::VT_CONTOUR_LEVELS);
    }
    surface_node(&vts, builder(), &args)
}

/// Fill styling of the bar, histogram, box and violin state tables: only the
/// fields the caller gave are sent.
#[derive(Default)]
pub(crate) struct FillProps {
    pub fill_alpha: Option<f32>,
    pub edge_width: Option<f32>,
    pub edge_color: Option<[f32; 4]>,
}

// Set the given fill scalars on `$args` and note their IDs in `$vts`.
macro_rules! fill_scalars {
    ($args:expr, $vts:expr, $fill:expr, $table:ident) => {{
        if let Some(a) = $fill.fill_alpha {
            $args.fill_alpha = a;
            $vts.push(doc::$table::VT_FILL_ALPHA);
        }
        if let Some(w) = $fill.edge_width {
            $args.edge_width = w;
            $vts.push(doc::$table::VT_EDGE_WIDTH);
        }
    }};
}

/// A bar series' state: size, orientation, fill and category names.
pub(crate) fn bar_state(
    width: f32,
    baseline: f32,
    horizontal: bool,
    fill: &FillProps,
    categories: Option<&[String]>,
) -> NodeChange {
    let mut fbb = builder();
    let edge = fill
        .edge_color
        .map(|c| doc::Color::new(c[0], c[1], c[2], c[3]));
    let mut args = doc::BarStateArgs {
        bar_width: width,
        baseline,
        orientation: if horizontal {
            doc::BarOrientation::Horizontal
        } else {
            doc::BarOrientation::Vertical
        },
        edge_color: edge.as_ref(),
        ..Default::default()
    };
    let mut vts = vec![
        doc::BarState::VT_BAR_WIDTH,
        doc::BarState::VT_BASELINE,
        doc::BarState::VT_ORIENTATION,
    ];
    fill_scalars!(args, vts, fill, BarState);
    if edge.is_some() {
        vts.push(doc::BarState::VT_EDGE_COLOR);
    }
    if let Some(names) = categories {
        args.categories = Some(strings(&mut fbb, names));
        vts.push(doc::BarState::VT_CATEGORIES);
    }
    bar_node(&vts, fbb, &args)
}

/// A histogram's state: bin count, mode and fill.
pub(crate) fn histogram_state(
    bins: i32,
    cumulative: bool,
    density: bool,
    fill: &FillProps,
) -> NodeChange {
    let fbb = builder();
    let edge = fill
        .edge_color
        .map(|c| doc::Color::new(c[0], c[1], c[2], c[3]));
    let mut args = doc::HistogramStateArgs {
        bins,
        cumulative,
        density,
        edge_color: edge.as_ref(),
        ..Default::default()
    };
    let mut vts = vec![
        doc::HistogramState::VT_BINS,
        doc::HistogramState::VT_CUMULATIVE,
        doc::HistogramState::VT_DENSITY,
    ];
    fill_scalars!(args, vts, fill, HistogramState);
    if edge.is_some() {
        vts.push(doc::HistogramState::VT_EDGE_COLOR);
    }
    histogram_node(&vts, fbb, &args)
}

/// A box plot's state: size, features and fill.
pub(crate) fn boxplot_state(
    box_width: f32,
    show_outliers: bool,
    notched: bool,
    fill: &FillProps,
) -> NodeChange {
    let fbb = builder();
    let edge = fill
        .edge_color
        .map(|c| doc::Color::new(c[0], c[1], c[2], c[3]));
    let mut args = doc::BoxPlotStateArgs {
        box_width,
        show_outliers,
        notched,
        edge_color: edge.as_ref(),
        ..Default::default()
    };
    let mut vts = vec![
        doc::BoxPlotState::VT_BOX_WIDTH,
        doc::BoxPlotState::VT_SHOW_OUTLIERS,
        doc::BoxPlotState::VT_NOTCHED,
    ];
    fill_scalars!(args, vts, fill, BoxPlotState);
    if edge.is_some() {
        vts.push(doc::BoxPlotState::VT_EDGE_COLOR);
    }
    boxplot_node(&vts, fbb, &args)
}

/// A violin's state: size, resolution, inner box and fill.
pub(crate) fn violin_state(
    violin_width: f32,
    resolution: i32,
    show_box: bool,
    fill: &FillProps,
) -> NodeChange {
    let fbb = builder();
    let edge = fill
        .edge_color
        .map(|c| doc::Color::new(c[0], c[1], c[2], c[3]));
    let mut args = doc::ViolinStateArgs {
        violin_width,
        resolution,
        show_box,
        edge_color: edge.as_ref(),
        ..Default::default()
    };
    let mut vts = vec![
        doc::ViolinState::VT_VIOLIN_WIDTH,
        doc::ViolinState::VT_RESOLUTION,
        doc::ViolinState::VT_SHOW_BOX,
    ];
    fill_scalars!(args, vts, fill, ViolinState);
    if edge.is_some() {
        vts.push(doc::ViolinState::VT_EDGE_COLOR);
    }
    violin_node(&vts, fbb, &args)
}

/// A band's state: fill opacity, edge width and edge visibility.
pub(crate) fn band_state(fill_opacity: f32, edge_width: f32, show_edges: bool) -> NodeChange {
    let args = doc::BandStateArgs {
        fill_opacity,
        edge_width,
        show_edges,
    };
    let vts = [
        doc::BandState::VT_FILL_OPACITY,
        doc::BandState::VT_EDGE_WIDTH,
        doc::BandState::VT_SHOW_EDGES,
    ];
    band_node(&vts, builder(), &args)
}

/// Stems from a baseline: their width and heads.
pub(crate) fn stem_state(baseline: f32, stem_width: f32, show_heads: bool) -> NodeChange {
    let args = doc::StemStateArgs {
        baseline,
        stem_width,
        show_heads,
    };
    let vts = [
        doc::StemState::VT_BASELINE,
        doc::StemState::VT_STEM_WIDTH,
        doc::StemState::VT_SHOW_HEADS,
    ];
    stem_node(&vts, builder(), &args)
}

/// Everything an image series' state table carries.
#[derive(Default)]
pub(crate) struct ImageProps {
    pub bilinear: bool,
    pub origin_lower: bool,
    pub node_aligned: bool,
    pub show_values: bool,
    pub value_decimals: Option<u32>,
    pub extent: Option<[f64; 4]>,
    pub levels: Vec<f32>,
    pub x_categories: Vec<String>,
    pub y_categories: Vec<String>,
}

/// An image's state: interpolation, origin, value printing, extent, levels
/// and category names.
pub(crate) fn image_state(p: &ImageProps) -> NodeChange {
    let mut fbb = builder();
    let extent = p.extent.map(|e| doc::Extent::new(e[0], e[1], e[2], e[3]));
    let mut args = doc::ImageStateArgs {
        interpolation: if p.bilinear {
            doc::Interpolation::Bilinear
        } else {
            doc::Interpolation::Nearest
        },
        origin: if p.origin_lower {
            doc::ImageOrigin::Lower
        } else {
            doc::ImageOrigin::Upper
        },
        node_aligned: p.node_aligned,
        show_values: p.show_values,
        extent: extent.as_ref(),
        ..Default::default()
    };
    let mut vts = Vec::new();
    if extent.is_some() {
        vts.push(doc::ImageState::VT_EXTENT);
    }
    vts.push(doc::ImageState::VT_INTERPOLATION);
    vts.push(doc::ImageState::VT_ORIGIN);
    vts.push(doc::ImageState::VT_NODE_ALIGNED);
    if !p.levels.is_empty() {
        args.levels = Some(fbb.create_vector(&p.levels));
        vts.push(doc::ImageState::VT_LEVELS);
    }
    vts.push(doc::ImageState::VT_SHOW_VALUES);
    if let Some(d) = p.value_decimals {
        args.value_decimals = d.clamp(0, 9) as i32;
        vts.push(doc::ImageState::VT_VALUE_DECIMALS);
    }
    if !p.x_categories.is_empty() {
        args.x_categories = Some(strings(&mut fbb, &p.x_categories));
        vts.push(doc::ImageState::VT_X_CATEGORIES);
    }
    if !p.y_categories.is_empty() {
        args.y_categories = Some(strings(&mut fbb, &p.y_categories));
        vts.push(doc::ImageState::VT_Y_CATEGORIES);
    }
    image_node(&vts, fbb, &args)
}

/// A contour's state: line width, level count, explicit levels and extent.
pub(crate) fn contour_state(
    width: f32,
    level_count: i32,
    levels: &[f32],
    extent: Option<[f32; 4]>,
) -> NodeChange {
    let mut fbb = builder();
    let ext = extent.map(|e| doc::Extent::new(e[0] as f64, e[1] as f64, e[2] as f64, e[3] as f64));
    let mut args = doc::ContourStateArgs {
        width,
        level_count,
        extent: ext.as_ref(),
        ..Default::default()
    };
    let mut vts = Vec::new();
    if ext.is_some() {
        vts.push(doc::ContourState::VT_EXTENT);
    }
    vts.push(doc::ContourState::VT_LEVEL_COUNT);
    if !levels.is_empty() {
        args.levels = Some(fbb.create_vector(levels));
        vts.push(doc::ContourState::VT_LEVELS);
    }
    vts.push(doc::ContourState::VT_WIDTH);
    contour_node(&vts, fbb, &args)
}

/// The series types with a colormap: their own state tables.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum CmapTable {
    Scatter,
    Scatter3d,
    Surface,
    Image,
    Contour,
}

/// Where a colormap comes from.
#[derive(Debug, Clone, Copy, PartialEq)]
pub(crate) enum CmapSource<'a> {
    /// A `ColormapType` value.
    Builtin(u8),
    /// Colours spread evenly over the value range.
    Custom(&'a [[f32; 4]]),
}

// The change setting `fields` (a colormap table's) of the table `table` names.
macro_rules! cmap_change {
    ($fbb:ident, $table:expr, [$($vt:ident),+], { $($field:ident: $value:expr),+ $(,)? }) => {{
        macro_rules! one {
            ($t:ident, $a:ident) => {{
                let args = doc::$a { $($field: $value,)+ ..Default::default() };
                let root = doc::$t::create(&mut $fbb, &args);
                let props = vec![$(prop(doc::$t::$vt)),+];
                change(fb::PropertyNode::SERIES_KIND, props, $fbb, root)
            }};
        }
        match $table {
            CmapTable::Scatter => one!(ScatterState, ScatterStateArgs),
            CmapTable::Scatter3d => one!(Scatter3DState, Scatter3DStateArgs),
            CmapTable::Surface => one!(SurfaceState, SurfaceStateArgs),
            CmapTable::Image => one!(ImageState, ImageStateArgs),
            CmapTable::Contour => one!(ContourState, ContourStateArgs),
        }
    }};
}

/// A series' colormap and whether it runs reversed.
pub(crate) fn colormap(table: CmapTable, source: CmapSource<'_>, reversed: bool) -> NodeChange {
    let mut fbb = builder();
    let (ty, value) = match source {
        CmapSource::Builtin(t) => {
            let args = doc::BuiltinColormapArgs {
                type_: doc::ColormapType(t),
            };
            let o = doc::BuiltinColormap::create(&mut fbb, &args);
            (doc::ColormapSource::BuiltinColormap, o.as_union_value())
        }
        CmapSource::Custom(colors) => {
            let c: Vec<doc::Color> = colors
                .iter()
                .map(|c| doc::Color::new(c[0], c[1], c[2], c[3]))
                .collect();
            let colors = Some(fbb.create_vector(&c));
            let o = doc::CustomColormap::create(&mut fbb, &doc::CustomColormapArgs { colors });
            (doc::ColormapSource::CustomColormap, o.as_union_value())
        }
    };
    cmap_change!(fbb, table, [VT_COLORMAP, VT_COLORMAP_REVERSED], {
        colormap_type: ty,
        colormap: Some(value),
        colormap_reversed: reversed,
    })
}

/// The values a series' colormap spans; `None` = the data range.
pub(crate) fn colormap_range(table: CmapTable, range: Option<(f32, f32)>) -> NodeChange {
    let mut fbb = builder();
    let r = range.map(|(lo, hi)| doc::Range::new(lo, hi));
    cmap_change!(fbb, table, [VT_COLORMAP_RANGE], { colormap_range: r.as_ref() })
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

    #[test]
    fn more_properties() {
        // Absent values: the ID is sent, the field is not written.
        let c = axes_ticks(1, None);
        assert_eq!(c.props, vec![prop(doc::AxesState::VT_YTICKS)]);
        assert!(root::<doc::AxesState>(&c.state).unwrap().yticks().is_none());
        let c = colormap_range(CmapTable::Surface, None);
        assert_eq!(c.props, vec![prop(doc::SurfaceState::VT_COLORMAP_RANGE)]);
        assert!(root::<doc::SurfaceState>(&c.state)
            .unwrap()
            .colormap_range()
            .is_none());

        let names = ["a".to_string(), " ".to_string()];
        let c = axes_ticks(0, Some((&[0.0, 2.5], &names)));
        let t = root::<doc::AxesState>(&c.state).unwrap().xticks().unwrap();
        assert_eq!(
            t.positions().unwrap().iter().collect::<Vec<_>>(),
            vec![0.0, 2.5]
        );
        assert_eq!(
            t.labels().unwrap().iter().collect::<Vec<_>>(),
            vec!["a", " "]
        );

        let c = colormap(
            CmapTable::Image,
            CmapSource::Builtin(doc::ColormapType::RdBu.0),
            true,
        );
        assert_eq!(c.node, fb::PropertyNode::SERIES_KIND);
        assert_eq!(
            c.props,
            vec![
                prop(doc::ImageState::VT_COLORMAP),
                prop(doc::ImageState::VT_COLORMAP_REVERSED)
            ]
        );
        let s = root::<doc::ImageState>(&c.state).unwrap();
        assert_eq!(
            s.colormap_as_builtin_colormap().unwrap().type_(),
            doc::ColormapType::RdBu
        );
        assert!(s.colormap_reversed());
        let colors = [[1.0, 0.0, 0.0, 1.0], [0.0, 0.0, 1.0, 1.0]];
        let c = colormap(CmapTable::Scatter, CmapSource::Custom(&colors), false);
        let s = root::<doc::ScatterState>(&c.state).unwrap();
        let v = s.colormap_as_custom_colormap().unwrap().colors().unwrap();
        assert_eq!((v.len(), v.get(1).b()), (2, 1.0));

        let c = figure_layout(false, 3, 0);
        assert_eq!(c.node, fb::PropertyNode::FIGURE);
        assert_eq!(c.props.len(), 3);
        let f = root::<doc::FigureState>(&c.state).unwrap();
        assert_eq!(
            (f.constrained_layout(), f.share_x()),
            (false, doc::ShareAxes::Col)
        );

        let c = surface_contours(false, None);
        assert_eq!(
            c.props,
            vec![prop(doc::SurfaceState::VT_CONTOUR_PROJECTION)]
        );
        let c = image_state(&ImageProps {
            x_categories: names[..1].to_vec(),
            y_categories: names[1..].to_vec(),
            ..Default::default()
        });
        let s = root::<doc::ImageState>(&c.state).unwrap();
        assert_eq!(s.y_categories().unwrap().get(0), " ");
        let c = axes_limits(true, 2, -1.0, 1.0);
        assert_eq!(c.props, vec![prop(doc::Axes3DState::VT_Z_LIMITS)]);
    }

    #[test]
    fn stats_kind_tables() {
        let fill = FillProps {
            fill_alpha: Some(0.5),
            edge_width: Some(2.0),
            edge_color: Some([0.1, 0.2, 0.3, 0.4]),
        };
        let c = bar_state(
            1.0,
            -2.0,
            true,
            &fill,
            Some(&["a".to_string(), "b".to_string()]),
        );
        assert_eq!(c.node, fb::PropertyNode::SERIES_KIND);
        assert_eq!(
            c.props,
            vec![
                prop(doc::BarState::VT_BAR_WIDTH),
                prop(doc::BarState::VT_BASELINE),
                prop(doc::BarState::VT_ORIENTATION),
                prop(doc::BarState::VT_FILL_ALPHA),
                prop(doc::BarState::VT_EDGE_WIDTH),
                prop(doc::BarState::VT_EDGE_COLOR),
                prop(doc::BarState::VT_CATEGORIES),
            ]
        );
        let b = root::<doc::BarState>(&c.state).unwrap();
        assert_eq!(b.bar_width(), 1.0);
        assert_eq!(b.baseline(), -2.0);
        assert_eq!(b.orientation(), doc::BarOrientation::Horizontal);
        assert_eq!(b.fill_alpha(), 0.5);
        assert_eq!(b.edge_width(), 2.0);
        let ec = b.edge_color().unwrap();
        assert_eq!((ec.r(), ec.g(), ec.b(), ec.a()), (0.1, 0.2, 0.3, 0.4));
        assert_eq!(
            b.categories().unwrap().iter().collect::<Vec<_>>(),
            ["a", "b"]
        );

        // The default fill and no categories: only the core fields are listed.
        let c = bar_state(0.8, 0.0, false, &FillProps::default(), None);
        assert_eq!(
            c.props,
            vec![
                prop(doc::BarState::VT_BAR_WIDTH),
                prop(doc::BarState::VT_BASELINE),
                prop(doc::BarState::VT_ORIENTATION),
            ]
        );

        let c = image_state(&ImageProps {
            bilinear: true,
            origin_lower: true,
            node_aligned: true,
            show_values: true,
            value_decimals: Some(12),
            extent: Some([0.0, 3.0, -1.0, 2.0]),
            levels: vec![0.5, 1.5],
            x_categories: vec!["c".to_string()],
            ..Default::default()
        });
        let i = root::<doc::ImageState>(&c.state).unwrap();
        assert_eq!(i.interpolation(), doc::Interpolation::Bilinear);
        assert_eq!(i.origin(), doc::ImageOrigin::Lower);
        assert!(i.node_aligned());
        assert!(i.show_values());
        assert_eq!(i.value_decimals(), 9);
        let e = i.extent().unwrap();
        assert_eq!((e.x0(), e.x1(), e.y0(), e.y1()), (0.0, 3.0, -1.0, 2.0));
        assert_eq!(i.levels().unwrap().iter().collect::<Vec<_>>(), [0.5, 1.5]);
        assert_eq!(i.x_categories().unwrap().iter().collect::<Vec<_>>(), ["c"]);
        assert!(i.y_categories().is_none());

        let c = contour_state(2.0, 5, &[0.25], None);
        assert_eq!(
            c.props,
            vec![
                prop(doc::ContourState::VT_LEVEL_COUNT),
                prop(doc::ContourState::VT_LEVELS),
                prop(doc::ContourState::VT_WIDTH),
            ]
        );
        let k = root::<doc::ContourState>(&c.state).unwrap();
        assert_eq!(k.width(), 2.0);
        assert_eq!(k.level_count(), 5);
        assert_eq!(k.levels().unwrap().iter().collect::<Vec<_>>(), [0.25]);
        assert!(k.extent().is_none());
    }
}
