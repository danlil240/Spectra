//! Every property of every enum in `props`: written by the encoder and read
//! through flatc's own accessors, then set with `set()` on a real backend and
//! read back from the figure's document.  The samples are generated from the
//! schema (`generated/props_test.rs`), so a property added there is tested
//! here.  The backend tests run only when `SPECTRA_BACKEND_PATH` names one.

use std::fmt::Debug;

use flatbuffers::{ForwardsUOffset, Vector};

use crate::doc_state::change;
use crate::generated::props_test::{each_series_table, style_values};
use crate::generated::{doc, fb};
use crate::props::*;
use crate::set_properties_it::{get_document, session};
use crate::{
    Axes, BandOptions, BarOptions, BoxOptions, Color, ColorSpec, ContourOptions, Figure, FillStyle,
    HeatmapOptions, HistOptions, ImageOptions, Result, Series, SeriesKind, Session, Share,
    StemOptions, TextBox, ViolinOptions,
};

/// A property enum with a sample of each of its properties.
pub(crate) trait Sampled: Prop + Clone + Debug {
    type State<'a>;
    /// (ID in the schema, a value other than the default)
    fn samples() -> Vec<(u16, Self)>;
    /// Whether node state `s` has this value.
    fn is_in(&self, s: &Self::State<'_>) -> bool;
    fn root(state: &[u8]) -> Self::State<'_>;
    /// The state in `d`: of the figure, its first axes or its last series.
    fn read<'a>(d: &doc::FigureDoc<'a>) -> Option<Self::State<'a>>;
}

/// Equal to what a generated accessor read, numbers at `f32` precision.
pub(crate) trait Same<R> {
    fn same(&self, read: R) -> bool;
}

fn near(a: &[f64], b: &[f64]) -> bool {
    let close = |(a, b): (&f64, &f64)| (a - b).abs() <= 1e-6 * a.abs().max(1.0);
    a.len() == b.len() && a.iter().zip(b).all(close)
}

fn components(c: &Color) -> Vec<f64> {
    c.to_array().iter().map(|&v| v.into()).collect()
}

macro_rules! same {
    ($($t:ty: $r:ty, |$v:ident, $s:ident| $is:expr;)+) => {
        $(impl Same<$r> for $t {
            fn same(&self, $s: $r) -> bool {
                let $v = self;
                $is
            }
        })+
    };
}

same! {
    bool: bool, |v, s| *v == s;
    u8: u8, |v, s| *v == s;
    i32: i32, |v, s| *v == s;
    u32: u32, |v, s| *v == s;
    f32: f32, |v, s| near(&[(*v).into()], &[s.into()]);
    f64: f64, |v, s| near(&[*v], &[s]);
    f64: &doc::Coordinate, |v, s| near(&[*v], &[s.value()]);
    (f64, f64): &doc::Limits, |v, s| near(&[v.0, v.1], &[s.lower(), s.upper()]);
    (f32, f32): &doc::Range, |v, s| v.0.same(s.lower()) && v.1.same(s.upper());
    (f32, f32): &doc::Vec2, |v, s| v.0.same(s.x()) && v.1.same(s.y());
    [f64; 3]: &doc::Vec3, |v, s| near(v, &[s.x(), s.y(), s.z()]);
    [f64; 4]: &doc::Extent, |v, s| near(v, &[s.x0(), s.x1(), s.y0(), s.y1()]);
    Color: &doc::Color, |v, s| {
        near(&components(v), &[s.r(), s.g(), s.b(), s.a()].map(f64::from))
    };
    String: Option<&str>, |v, s| s == Some(v.as_str());
    Vec<f32>: Option<Vector<'_, f32>>, |v, s| {
        s.is_some_and(|s| s.iter().eq(v.iter().copied()))
    };
    Vec<f64>: Option<Vector<'_, f64>>, |v, s| {
        s.is_some_and(|s| s.iter().eq(v.iter().copied()))
    };
    Vec<String>: Option<Vector<'_, ForwardsUOffset<&str>>>, |v, s| {
        s.is_some_and(|s| s.iter().eq(v.iter().map(String::as_str)))
    };
    Ticks: doc::Ticks<'_>, |v, s| {
        let positions: Vec<f64> = s.positions().into_iter().flatten().collect();
        near(&v.positions, &positions) && v.labels.same(s.labels())
    };
    TextBox: doc::TextBox<'_>, |v, s| {
        v.pad.same(s.pad()) && v.edge_width.same(s.edge_width())
            && v.face.same(s.fill()) && v.edge.same(s.edge())
    };
    Spectrum: doc::SpectrumState<'_>, |v, s| {
        *v == Spectrum {
            view: s.view(),
            window: s.window(),
            nperseg: s.nperseg(),
            overlap: s.overlap(),
            linear: s.linear(),
            unit: s.unit(),
            source: s.source().unwrap_or_default().into(),
            live: s.live(),
            taken: s.taken().unwrap_or_default().into(),
            amplitude: s.amplitude(),
            detrend: s.detrend(),
        }
    };
    ColorSpec: Option<u8>, |v, s| {
        matches!(v, ColorSpec::Letter(l) if s == Some(*l as u8))
    };
    Colormap: Option<u8>, |v, s| {
        matches!(v, Colormap::Builtin(t) if s == Some(t.wire()))
    };
}

impl<T: Same<R>, R> Same<Option<R>> for Option<T> {
    fn same(&self, read: Option<R>) -> bool {
        match (self, read) {
            (Some(v), Some(r)) => v.same(r),
            (None, None) => true,
            _ => false,
        }
    }
}

/// Each sample alone, then all of them, in a node's buffer.
fn encodes<P: Sampled>() {
    let all = P::samples();
    for (id, p) in &all {
        let c = change(std::slice::from_ref(p));
        assert_eq!((c.node, c.props.as_slice()), (P::NODE, &[*id][..]), "{p:?}");
        let state = P::root(&c.state);
        for (other_id, other) in &all {
            assert_eq!(other.is_in(&state), other_id == id, "{other:?} in {p:?}");
        }
    }
    let props: Vec<P> = all.iter().map(|(_, p)| p.clone()).collect();
    let c = change(&props);
    let state = P::root(&c.state);
    assert_eq!(c.props, all.iter().map(|(id, _)| *id).collect::<Vec<_>>());
    assert!(all.iter().all(|(_, p)| p.is_in(&state)));
}

#[test]
fn every_property_is_written_where_the_schema_has_it() {
    encodes::<FigureProp>();
    encodes::<AxesProp>();
    encodes::<Axes3dProp>();
    encodes::<AnnotationProp>();
    encodes::<SeriesProp>();
    macro_rules! table {
        ($kind:ident, $props:ty) => {
            encodes::<$props>();
        };
    }
    each_series_table!(table);
}

#[test]
fn the_style_enums_have_the_schema_s_values() {
    for (name, here, schema) in style_values() {
        assert_eq!(here, schema, "{name}");
    }
}

#[test]
fn the_values_a_sample_does_not_cover() {
    let colors = [Color::rgb(1.0, 0.0, 0.0), Color::rgb(0.0, 0.0, 1.0)];
    let c = change(&[ScatterProp::Colormap(Colormap::Colors(colors.into()))]);
    let s = ScatterProp::root(&c.state).colormap_as_custom_colormap();
    assert_eq!(s.unwrap().colors().unwrap().len(), 2);

    let c = change(&[SeriesProp::Color(ColorSpec::Rgba(colors[1]))]);
    let s = SeriesProp::root(&c.state).color_as_explicit_color();
    assert!(colors[1].same(s.unwrap().rgba().unwrap()));
    let c = change(&[SeriesProp::Color(ColorSpec::Palette(3))]);
    let s = SeriesProp::root(&c.state).color_as_palette_color();
    assert_eq!(s.unwrap().slot(), 3);

    // Absent: the ID without a value.
    let c = change(&[AxesProp::XLimits(None), AxesProp::Xticks(None)]);
    let s = AxesProp::root(&c.state);
    assert_eq!(c.props.len(), 2);
    assert!(s.x_limits().is_none() && s.xticks().is_none());

    // Given twice: the last value.
    let c = change(&[LineProp::Width(1.0), LineProp::Width(4.0)]);
    assert_eq!(c.props.len(), 1);
    assert_eq!(LineProp::root(&c.state).width(), 4.0);
}

#[test]
fn wrong_values_are_refused() {
    let nan = f32::NAN;
    let gray = Color::rgb(0.5, 0.5, 0.5);
    let bad: Vec<AnySeriesProp> = vec![
        LineProp::Width(nan).into(),
        BarProp::FillAlpha(1.5).into(),
        HistogramProp::Bins(0).into(),
        ImageProp::ColormapRange(Some((2.0, 2.0))).into(),
        ImageProp::Extent(Some([0.0, f64::INFINITY, 0.0, 1.0])).into(),
        ContourProp::Levels(vec![1.0, nan]).into(),
        ScatterProp::Colormap(Colormap::Colors(vec![])).into(),
        SeriesProp::Color(ColorSpec::Rgba(gray.with_alpha(2.0))).into(),
        SeriesProp::Color(ColorSpec::Letter('z')).into(),
    ];
    for p in &bad {
        assert!(check([p.field()]).is_err(), "{p:?}");
    }
    let ticks = |labels: &[&str]| Ticks {
        positions: vec![0.0, 1.0],
        labels: labels.iter().map(|l| l.to_string()).collect(),
    };
    let bad: Vec<AnyAxesProp> = vec![
        Axes3dProp::Fog(1.5).into(),
        Axes3dProp::LightDir(Some([0.0, f64::NAN, 1.0])).into(),
        AxesProp::XLimits(Some((1.0, 1.0))).into(),
        AxesProp::Xticks(Some(ticks(&["one"]))).into(),
    ];
    for p in &bad {
        assert!(check([p.field()]).is_err(), "{p:?}");
    }
    let good: Vec<AnyAxesProp> = vec![
        AxesProp::XLimits(Some((5.0, 1.0))).into(), // inverted
        AxesProp::Xticks(Some(ticks(&[]))).into(),
        AxesProp::Xticks(Some(ticks(&["one", "two"]))).into(),
    ];
    check(good.iter().map(AnyAxesProp::field)).unwrap();
    let e = check([bad[0].field()]).unwrap_err().to_string();
    assert!(e.contains("fog: must be 0 to 1, got 1.5"), "{e}");
}

#[test]
fn colormaps_have_names() {
    let plasma = Colormap::Builtin(ColormapType::Plasma);
    assert_eq!("Plasma".parse::<Colormap>().unwrap(), plasma);
    assert!("plasma_r".parse::<Colormap>().is_err());
    assert!("plasmatic".parse::<Colormap>().is_err());
}

// ─── On a backend ────────────────────────────────────────────────────────────

/// `pick` of figure `id`'s document.
fn read<T>(s: &Session, fig: &Figure, pick: impl FnOnce(&doc::FigureDoc<'_>) -> T) -> T {
    let resp = get_document(s, fig.id());
    let reply = flatbuffers::root::<fb::RespDocumentPayload>(&resp).unwrap();
    pick(&flatbuffers::root::<doc::FigureDoc>(reply.doc().unwrap().bytes()).unwrap())
}

/// The samples of `P` the backend does not have after `set`, each on a
/// figure of its own: properties can depend on others.
fn lost<P: Sampled>(s: &Session, set: impl Fn(&Figure, P)) -> Vec<String> {
    let mut lost = Vec::new();
    for (_, p) in P::samples() {
        let fig = s.figure("f").unwrap();
        set(&fig, p.clone());
        if !read(s, &fig, |d| P::read(d).is_some_and(|state| p.is_in(&state))) {
            lost.push(format!("{p:?}"));
        }
        fig.close().unwrap();
    }
    lost
}

fn a_series(fig: &Figure, kind: SeriesKind) -> Series {
    let (x, y, grid) = ([1.0, 2.0, 3.0], [3.0, 1.0, 2.0], [1.0, 2.0, 3.0, 4.0]);
    if kind.is_3d() {
        let ax = fig.subplot3d(1, 1, 1).unwrap();
        return match kind {
            SeriesKind::Line3d => ax.line3d(&x, &y, &x),
            SeriesKind::Scatter3d => ax.scatter3d(&x, &y, &x),
            _ => ax.surface(&[0.0, 1.0], &[0.0, 1.0], &grid),
        }
        .unwrap();
    }
    let ax = fig.subplot(1, 1, 1).unwrap();
    match kind {
        SeriesKind::Line => ax.line(&x, &y),
        SeriesKind::Scatter => ax.scatter(&x, &y),
        SeriesKind::Bar => ax.bar(&x, &y),
        SeriesKind::Histogram => ax.hist(&y, 5),
        SeriesKind::Band => ax.fill_between(&x, &y, &[4.0]),
        SeriesKind::Stem => ax.stem(&x, &y),
        SeriesKind::Box => ax.boxplot(&[y]),
        SeriesKind::Violin => ax.violin(&[y]),
        SeriesKind::Image => ax.imshow(&grid, 2, 2),
        _ => ax.contour(&grid, 2, 2, 3),
    }
    .unwrap()
}

#[test]
fn every_property_reaches_the_backend() {
    let Some(s) = session("props") else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    let mut all = lost(&s, |fig, p: FigureProp| {
        fig.set([p]).unwrap();
    });
    all.extend(lost(&s, |fig, p: AxesProp| {
        fig.subplot(1, 1, 1).unwrap().set([p]).unwrap();
    }));
    all.extend(lost(&s, |fig, p: Axes3dProp| {
        fig.subplot3d(1, 1, 1).unwrap().set([p]).unwrap();
    }));
    all.extend(lost(&s, |fig, p: AnnotationProp| {
        let note = fig.subplot(1, 1, 1).unwrap().text(1.0, 2.0, "n").unwrap();
        note.set([p]).unwrap();
    }));
    all.extend(lost(&s, |fig, p: SeriesProp| {
        a_series(fig, SeriesKind::Line).set([p]).unwrap();
    }));
    macro_rules! table {
        ($kind:ident, $props:ty) => {
            all.extend(lost(&s, |fig, p: $props| {
                a_series(fig, SeriesKind::$kind).set([p]).unwrap();
            }));
        };
    }
    each_series_table!(table);
    assert!(all.is_empty(), "set, but not in the document: {all:#?}");
}

/// The series `make` adds, labelled "made", has `props` in the document.
fn makes<P: Sampled>(s: &Session, make: impl FnOnce(&Axes) -> Result<Series>, props: &[P]) {
    let fig = s.figure("f").unwrap();
    let series = make(&fig.subplot(1, 1, 1).unwrap()).unwrap();
    assert_eq!(series.label(), "made");
    read(s, &fig, |d| {
        let label = SeriesProp::Label("made".into());
        assert!(label.is_in(&SeriesProp::read(d).unwrap()), "{props:?}");
        let state = P::read(d).unwrap();
        for p in props {
            assert!(p.is_in(&state), "{p:?}");
        }
    });
    fig.close().unwrap();
}

/// No option has its default here, and two of one type have two values.
#[test]
fn the_constructors_send_their_options() {
    let Some(s) = session("options") else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    let (x, y) = ([1.0, 2.0, 3.0], [3.0, 1.0, 2.0]);
    let grid = [1.0, 2.0, 3.0, 4.0, 5.0, 6.0]; // 3 columns, 2 rows
    let names = |ns: &[&str]| ns.iter().map(|n| n.to_string()).collect::<Vec<_>>();
    let label = || "made".to_string();
    let edge = Color::rgb(0.2, 0.4, 0.6);
    let fill = FillStyle {
        fill_alpha: Some(0.5),
        edge_width: Some(2.5),
        edge_color: Some(edge),
    };
    macro_rules! filled {
        ($table:ident: $($prop:expr),+) => {
            [
                $($prop,)+
                $table::FillAlpha(0.5),
                $table::EdgeWidth(2.5),
                $table::EdgeColor(Some(edge)),
            ]
        };
    }

    let bar = |horizontal| BarOptions {
        width: 0.6,
        bottom: 2.0,
        horizontal,
        label: label(),
        fill,
        corner_radius: 6.0,
    };
    for (horizontal, orientation) in [
        (true, BarOrientation::Horizontal),
        (false, BarOrientation::Vertical),
    ] {
        let props = filled!(BarProp: BarProp::BarWidth(0.6), BarProp::Baseline(2.0),
            BarProp::Orientation(orientation), BarProp::CornerRadius(6.0));
        makes(&s, |ax| ax.bar_with(&x, &y, &bar(horizontal)), &props);
    }
    let barh = |ax: &Axes| ax.barh(&x, &y).and_then(|b| b.set_label("made").cloned());
    let sideways = BarProp::Orientation(BarOrientation::Horizontal);
    makes(&s, barh, &[sideways]);
    let months = ["Jan", "Feb", "Mar"];
    let props = [BarProp::Categories(names(&months)), BarProp::BarWidth(0.6)];
    makes(&s, |ax| ax.bar_categories(&months, &y, &bar(false)), &props);

    for (density, cumulative) in [(true, false), (false, true)] {
        let opts = HistOptions {
            bins: 7,
            density,
            cumulative,
            label: label(),
            fill,
        };
        let props = filled!(HistogramProp: HistogramProp::Bins(7),
            HistogramProp::Density(density), HistogramProp::Cumulative(cumulative));
        makes(&s, |ax| ax.hist_with(&y, &opts), &props);
    }
    for (outliers, notched) in [(true, true), (false, false)] {
        let opts = BoxOptions {
            positions: Some(vec![4.0]),
            width: 0.4,
            outliers,
            notched,
            label: label(),
            fill,
        };
        let props = filled!(BoxPlotProp: BoxPlotProp::BoxWidth(0.4),
            BoxPlotProp::ShowOutliers(outliers), BoxPlotProp::Notched(notched));
        makes(&s, |ax| ax.boxplot_with(&[y], &opts), &props);
    }
    let opts = ViolinOptions {
        positions: Some(vec![4.0]),
        width: 0.3,
        resolution: 33,
        show_box: false,
        label: label(),
        fill,
    };
    let props = filled!(ViolinProp: ViolinProp::ViolinWidth(0.3), ViolinProp::Resolution(33),
        ViolinProp::ShowBox(false));
    makes(&s, |ax| ax.violin_with(&[y], &opts), &props);

    let opts = BandOptions {
        alpha: 0.6,
        edge_width: 3.0,
        edges: false,
        label: label(),
    };
    let props = [
        BandProp::FillOpacity(0.6),
        BandProp::EdgeWidth(3.0),
        BandProp::ShowEdges(false),
    ];
    makes(&s, |ax| ax.fill_between_with(&x, &y, &[4.0], &opts), &props);
    let opts = StemOptions {
        baseline: 1.5,
        stem_width: 4.0,
        heads: false,
        label: label(),
    };
    let props = [
        StemProp::Baseline(1.5),
        StemProp::StemWidth(4.0),
        StemProp::ShowHeads(false),
    ];
    makes(&s, |ax| ax.stem_with(&x, &y, &opts), &props);

    let extent = [1.0, 5.0, -2.0, 3.0];
    for (origin_lower, bilinear, origin, interpolation) in [
        (true, false, ImageOrigin::Lower, Interpolation::Nearest),
        (false, true, ImageOrigin::Upper, Interpolation::Bilinear),
    ] {
        let opts = ImageOptions {
            extent: Some(extent),
            origin_lower,
            bilinear,
            label: label(),
        };
        let props = [
            ImageProp::Extent(Some(extent)),
            ImageProp::Origin(origin),
            ImageProp::Interpolation(interpolation),
            ImageProp::NodeAligned(false),
            ImageProp::ShowValues(false),
        ];
        makes(&s, |ax| ax.imshow_with(&grid, 3, 2, &opts), &props);
        let pixels = [0.5; 18]; // RGB
        makes(&s, |ax| ax.imshow_rgba(&pixels, 3, 2, 3, &opts), &props);
    }
    let opts = HeatmapOptions {
        col_names: names(&["a", "b", "c"]),
        row_names: names(&["p", "q"]),
        decimals: 4,
        label: label(),
    };
    let props = [
        ImageProp::ShowValues(true),
        ImageProp::ValueDecimals(4),
        ImageProp::XCategories(names(&["a", "b", "c"])),
        ImageProp::YCategories(names(&["p", "q"])),
    ];
    makes(&s, |ax| ax.heatmap_with(&grid, 3, 2, &opts), &props);

    let opts = ContourOptions {
        levels: 5,
        level_values: vec![2.0, 3.5, 5.0],
        x: Some(vec![10.0, 20.0, 30.0]),
        y: Some(vec![-1.0, 1.0]),
        line_width: 2.5,
        label: label(),
    };
    let props = [
        ContourProp::LevelCount(5),
        ContourProp::Levels(vec![2.0, 3.5, 5.0]),
        ContourProp::Width(2.5),
    ];
    makes(&s, |ax| ax.contour_with(&grid, 3, 2, &opts), &props);
    let props = [
        ImageProp::Levels(vec![2.0, 3.5, 5.0]),
        ImageProp::Extent(Some([10.0, 30.0, -1.0, 1.0])),
        ImageProp::NodeAligned(true),
        ImageProp::Origin(ImageOrigin::Lower),
        ImageProp::Interpolation(Interpolation::Bilinear),
    ];
    makes(&s, |ax| ax.contourf_with(&grid, 3, 2, &opts), &props);
}

/// The x and y limits of the figure's axes `index`.
fn limits(s: &Session, fig: &Figure, index: usize) -> [Option<(f64, f64)>; 2] {
    read(s, fig, |d| {
        let ax = d.axes().unwrap().get(index).axes_as_axes_state().unwrap();
        [ax.x_limits(), ax.y_limits()].map(|l| l.map(|l| (l.lower(), l.upper())))
    })
}

#[test]
fn set_and_the_named_setters_agree() {
    let Some(s) = session("agree") else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    let fig = s.figure("f").unwrap();
    let ax = fig.subplot(1, 1, 1).unwrap();
    let line = ax.line(&[0.0, 1.0], &[0.0, 1.0]).unwrap();

    // Limits that are set stay when data comes; the others follow it.
    ax.set([AxesProp::XLimits(Some((0.0, 1.0)))]).unwrap();
    line.set_data(&[0.0, 100.0], &[0.0, 100.0]).unwrap();
    assert_eq!(limits(&s, &fig, 0), [Some((0.0, 1.0)), Some((-5.0, 105.0))]);
    // Without a value the window finds them: the client sends none.
    ax.set([AxesProp::XLimits(None)]).unwrap();
    line.set_data(&[0.0, 200.0], &[0.0, 100.0]).unwrap();
    assert_eq!(limits(&s, &fig, 0)[0], None);
    ax.autoscale(true).unwrap();
    assert!(limits(&s, &fig, 0)[0].is_some());
    // A scale fits the limits to it, in the same call as others.
    line.set_data(&[1.0, 100.0], &[1.0, 100.0]).unwrap();
    ax.autoscale(true).unwrap();
    ax.set([AxesProp::Yscale(crate::Scale::Log), AxesProp::Grid(false)])
        .unwrap();
    assert!(limits(&s, &fig, 0)[1].unwrap().0 > 0.0);

    // A twin's title, x label and x limits are its host's.
    let twin = ax.twinx().unwrap();
    twin.set([
        AxesProp::Title("host's".into()),
        AxesProp::XLimits(Some((0.0, 2.0))),
        AxesProp::Ylabel("right".into()),
    ])
    .unwrap();
    assert_eq!(limits(&s, &fig, 0)[0], Some((0.0, 2.0)));
    let texts = read(&s, &fig, |d| {
        [0, 1].map(|i| {
            let ax = d.axes().unwrap().get(i).axes_as_axes_state().unwrap();
            let text = |t: Option<&str>| t.unwrap_or_default().to_string();
            (text(ax.title()), text(ax.ylabel()))
        })
    });
    assert_eq!(texts[0], ("host's".into(), String::new()));
    assert_eq!(texts[1], (String::new(), "right".into()));

    // The getters know what set() set; a named setter leaves the rest alone.
    fig.set([
        FigureProp::TabTitle("tab".into()),
        FigureProp::Suptitle("sup".into()),
        FigureProp::StyleName("paper".into()),
        FigureProp::ShareX(Share::All),
    ])
    .unwrap();
    assert_eq!(
        (fig.title(), fig.get_suptitle()),
        ("tab".into(), "sup".into())
    );
    assert_eq!(fig.style(), Some(crate::PlotStyle::Paper));
    fig.set_layout(Some(false), None, None).unwrap();
    assert!(read(&s, &fig, |d| FigureProp::ShareX(Share::All)
        .is_in(&d.figure().unwrap())));
    line.set::<AnySeriesProp>([
        SeriesProp::Label("both tables".into()).into(),
        LineProp::Width(3.0).into(),
    ])
    .unwrap();
    assert_eq!(line.label(), "both tables");
    assert!(read(&s, &fig, |d| {
        LineProp::Width(3.0).is_in(&LineProp::read(d).unwrap())
            && SeriesProp::Label("both tables".into()).is_in(&SeriesProp::read(d).unwrap())
    }));
    let note = ax.text(0.5, 0.5, "note").unwrap();
    note.set([AnnotationProp::Rotation(30.0), AnnotationProp::X(0.25)])
        .unwrap();
    note.set_text("edited").unwrap();
    assert_eq!(
        (note.text(), note.position()),
        ("edited".into(), (0.25, 0.5))
    );
    let kept = [AnnotationProp::Rotation(30.0), AnnotationProp::X(0.25)];
    assert!(read(&s, &fig, |d| {
        let state = AnnotationProp::read(d).unwrap();
        kept.iter().all(|p| p.is_in(&state))
    }));
}

#[test]
fn a_refused_set_sends_nothing() {
    let Some(s) = session("refused") else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    let fig = s.figure("f").unwrap();
    let ax = fig.subplot(1, 2, 1).unwrap();
    let box3 = fig.subplot3d(1, 2, 2).unwrap();
    let line = ax.line(&[0.0, 1.0], &[0.0, 1.0]).unwrap();
    let note = ax.text(0.0, 0.0, "n").unwrap();
    s.record_requests();
    let wide = LineProp::Width(9.0);
    let e = line.set::<AnySeriesProp>([wide.into(), ScatterProp::Size(1.0).into()]);
    let e = e.unwrap_err().to_string();
    assert!(
        e.contains("size: a property of scatter series, and this is a line"),
        "{e}"
    );
    let label = SeriesProp::Label("not sent".into());
    assert!(line.set([label, SeriesProp::Opacity(f32::NAN)]).is_err());
    assert_eq!(line.label(), "");
    let e = ax.set([Axes3dProp::Fog(0.5)]).unwrap_err().to_string();
    assert!(e.contains("fog: this is a 2D axes"), "{e}");
    assert!(box3.set([AxesProp::MinorGrid(false)]).is_err());
    let title = AxesProp::Title("not sent".into());
    assert!(ax.set([title, AxesProp::TickLength(f32::NAN)]).is_err());
    assert!(fig.set([FigureProp::StyleName("papre".into())]).is_err());
    assert!(note
        .set([AnnotationProp::HaloWidth(f32::INFINITY)])
        .is_err());
    fig.set([]).unwrap();
    ax.set::<AxesProp>([]).unwrap();
    line.set::<SeriesProp>([]).unwrap();
    note.set([]).unwrap();
    assert_eq!(s.recorded_requests(), Vec::<u16>::new());

    ax.clear_annotations().unwrap();
    assert!(note.set([AnnotationProp::Halo(true)]).is_err());
    line.remove().unwrap();
    assert!(line.set([LineProp::Width(2.0)]).is_err());
}
