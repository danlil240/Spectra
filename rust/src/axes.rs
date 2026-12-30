//! Axes: one subplot (2D or 3D) holding series and annotations.

use std::sync::atomic::Ordering;
use std::sync::{Arc, Mutex, Weak};

use crate::annotation::{
    arrow_to, beside, beside_arrow, change_with, AnnotationState, TextAnnotation, TextOptions,
};
use crate::codec;
use crate::color::Color;
use crate::data::{self, Values};
use crate::doc_state::{self, change_fields, NodeChange};
use crate::error::{Error, Result};
use crate::figure::Figure;
use crate::generated::fb::PropertyNode;
use crate::props::*;
use crate::protocol as p;
use crate::samples;
use crate::series::{Grid, Series, SeriesKind, SeriesState};
use crate::session::{lock, Session};
use crate::style::{BarMode, DrawStyle, Format, LightMode, Scale, Share};

/// Span of [`Axes::hline`] / [`Axes::vline`] (excluded from automatic limits).
const REF_SPAN: f64 = 1e12;

// ─── Automatic limits ────────────────────────────────────────────────────────

#[derive(Clone)]
struct BarRec {
    pos: Vec<f64>,
    heights: Vec<f64>,
    bottom: f64,
    horizontal: bool,
    width: f64,
}

/// Client-side automatic limits: the backend draws exactly the limits it is
/// given, so the client fits them to the data (like the Python easy API).
#[derive(Clone)]
struct Fit {
    /// Automatic limits on for x, y, z (turned off by an explicit `set_*lim`).
    auto: [bool; 3],
    /// The window fits this axis itself ([`Axes::follow_data`]).
    follows: [bool; 3],
    /// Accumulated data bounds per axis.
    bounds: [Option<(f64, f64)>; 3],
    /// Smallest positive value per axis (for log scales).
    pos: [Option<f64>; 2],
    /// Sticky edges (bar baselines) per axis: padding never crosses them.
    sticky: [Option<(f64, f64)>; 2],
    scales: [Scale; 2],
    bars: Vec<BarRec>,
    /// Limits last sent, to skip redundant sends.
    sent: [Option<(f64, f64)>; 3],
}

impl Default for Fit {
    fn default() -> Self {
        Fit {
            auto: [true; 3],
            follows: [false; 3],
            bounds: [None; 3],
            pos: [None; 2],
            sticky: [None; 2],
            scales: [Scale::Linear; 2],
            bars: Vec::new(),
            sent: [None; 3],
        }
    }
}

fn merge(a: Option<(f64, f64)>, lo: f64, hi: f64) -> (f64, f64) {
    match a {
        Some((l, h)) => (l.min(lo), h.max(hi)),
        None => (lo, hi),
    }
}

fn min_opt(a: Option<f64>, b: Option<f64>) -> Option<f64> {
    match (a, b) {
        (Some(x), Some(y)) => Some(x.min(y)),
        (x, None) => x,
        (None, y) => y,
    }
}

/// Padded limits for data spanning `[lo, hi]` on a `scale` axis.
fn fit_range(lo: f64, hi: f64, pos: Option<f64>, scale: Scale) -> Option<(f64, f64)> {
    match scale {
        Scale::Log | Scale::Log2 => {
            let lo = pos?;
            if hi <= 0.0 {
                return None;
            }
            let span = hi.log10() - lo.log10();
            let f = if span > 0.0 {
                10f64.powf(span * 0.05)
            } else {
                2.0
            };
            Some((lo / f, hi * f))
        }
        _ => {
            let pad = if hi != lo { (hi - lo) * 0.05 } else { 0.5 };
            let mut out = (lo - pad, hi + pad);
            if scale == Scale::Sqrt {
                out.0 = out.0.max(0.0);
            }
            Some(out)
        }
    }
}

/// Stop linear padding at a sticky edge that bounds the data (bars stand on their baseline).
fn stick(
    rng: (f64, f64),
    lo: f64,
    hi: f64,
    sticky: Option<(f64, f64)>,
    scale: Scale,
) -> (f64, f64) {
    let Some((s_lo, s_hi)) = sticky else {
        return rng;
    };
    if scale != Scale::Linear {
        return rng;
    }
    let (mut r_lo, mut r_hi) = rng;
    if lo >= s_lo && r_lo < s_lo {
        r_lo = s_lo;
    }
    if hi <= s_hi && r_hi > s_hi && s_hi > r_lo {
        r_hi = s_hi;
    }
    (r_lo, r_hi)
}

/// Values the bars of one orientation must show, and their baselines
/// (mirrors `Axes::sync_bar_layout()`: stacked bars stack from the first
/// series' bottom, positives and negatives separately).
fn bar_extent(bars: &[&BarRec], mode: BarMode) -> (Vec<f64>, Vec<f64>) {
    if mode != BarMode::Stacked || bars.len() < 2 {
        let mut ext: Vec<f64> = bars
            .iter()
            .flat_map(|b| b.heights.iter().copied())
            .collect();
        ext.extend(bars.iter().map(|b| b.bottom));
        let mut origins: Vec<f64> = bars.iter().map(|b| b.bottom).collect();
        origins.sort_by(f64::total_cmp);
        origins.dedup();
        return (ext, origins);
    }
    let origin = bars[0].bottom;
    let mut tops: Vec<(f64, f64, f64)> = Vec::new(); // (position, positive top, negative top)
    let mut ext = vec![origin];
    for b in bars {
        for (&p, &h) in b.pos.iter().zip(&b.heights) {
            if !(p.is_finite() && h.is_finite()) {
                continue;
            }
            let slot = match tops.iter().position(|t| t.0 == p) {
                Some(i) => i,
                None => {
                    tops.push((p, origin, origin));
                    tops.len() - 1
                }
            };
            if h >= 0.0 {
                tops[slot].1 += h;
                ext.push(tops[slot].1);
            } else {
                tops[slot].2 += h;
                ext.push(tops[slot].2);
            }
        }
    }
    (ext, vec![origin])
}

/// Property `$name` of `$ax`, a 2D or a 3D axes.
macro_rules! axes_prop {
    ($ax:expr, $name:ident, $value:expr) => {
        if $ax.is_3d() {
            AnyAxesProp::Axes3d(Axes3dProp::$name($value))
        } else {
            AnyAxesProp::Axes2d(AxesProp::$name($value))
        }
    };
}

/// The x (`axis` 0), y (1) or, on a 3D axes, z (2) limits of an axes.
fn limits(is_3d: bool, axis: usize, lim: impl Into<Option<(f64, f64)>>) -> AnyAxesProp {
    let lim = lim.into();
    match (is_3d, axis) {
        (false, 0) => AxesProp::XLimits(lim).into(),
        (false, _) => AxesProp::YLimits(lim).into(),
        (true, 0) => Axes3dProp::XLimits(lim).into(),
        (true, 1) => Axes3dProp::YLimits(lim).into(),
        (true, _) => Axes3dProp::ZLimits(lim).into(),
    }
}

/// [`limits`] as a change.  For the automatic ones, which [`Axes::set`] would
/// take for limits of the caller's.
fn limits_change(is_3d: bool, axis: usize, lim: impl Into<Option<(f64, f64)>>) -> NodeChange {
    change_fields(PropertyNode::AXES, [limits(is_3d, axis, lim).field()])
}

pub(crate) struct ShareGroup {
    members: Mutex<Vec<Weak<AxesState>>>,
}

pub(crate) struct AxesState {
    pub figure_id: u64,
    pub index: u32,
    pub is_3d: bool,
    pub series: Mutex<Vec<Arc<SeriesState>>>,
    pub annotations: Mutex<Vec<Arc<Mutex<AnnotationState>>>>,
    pub bar_mode: Mutex<BarMode>,
    fit: Mutex<Fit>,
    share: Mutex<[Option<Arc<ShareGroup>>; 2]>,
    /// twinx(): index of the host axes, -1 for an ordinary axes.
    pub twin_of: i32,
    /// twinx(): the twin of this axes, once made.
    pub twin: Mutex<Option<Arc<AxesState>>>,
}

impl AxesState {
    pub fn new(figure_id: u64, index: u32, is_3d: bool) -> Self {
        AxesState {
            figure_id,
            index,
            is_3d,
            series: Mutex::new(Vec::new()),
            annotations: Mutex::new(Vec::new()),
            bar_mode: Mutex::new(BarMode::Grouped),
            fit: Mutex::new(Fit::default()),
            share: Mutex::new([None, None]),
            twin_of: -1,
            twin: Mutex::new(None),
        }
    }

    fn group(self: &Arc<Self>, axis: usize) -> Vec<Arc<AxesState>> {
        let g = lock(&self.share)[axis].clone();
        match g {
            Some(g) => lock(&g.members).iter().filter_map(Weak::upgrade).collect(),
            None => vec![self.clone()],
        }
    }
}

/// Link the limits of a subplot grid (row-major) like `subplots(sharex=...)`.
pub(crate) fn link_shared(axes: &[Axes], cols: usize, sharex: Share, sharey: Share) {
    for (axis, mode) in [(0usize, sharex), (1usize, sharey)] {
        let mut groups: Vec<(usize, Arc<ShareGroup>)> = Vec::new();
        for (i, ax) in axes.iter().enumerate() {
            let part = match mode {
                Share::None => {
                    lock(&ax.state.share)[axis] = None;
                    continue;
                }
                Share::All => 0,
                Share::Row => i / cols,
                Share::Col => i % cols,
            };
            let g = match groups.iter().find(|(k, _)| *k == part) {
                Some((_, g)) => g.clone(),
                None => {
                    let g = Arc::new(ShareGroup {
                        members: Mutex::new(Vec::new()),
                    });
                    groups.push((part, g.clone()));
                    g
                }
            };
            lock(&g.members).push(Arc::downgrade(&ax.state));
            lock(&ax.state.share)[axis] = Some(g);
        }
    }
    for ax in axes {
        let _ = ax.apply_fit();
    }
}

// ─── Options ─────────────────────────────────────────────────────────────────

/// Fill styling shared by bars, histograms, box and violin plots.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct FillStyle {
    /// Fill opacity (default 0.88).
    pub fill_alpha: Option<f32>,
    /// Edge width in pixels (default 1).
    pub edge_width: Option<f32>,
    /// Edge colour (default: a theme-aware shade of the fill).
    pub edge_color: Option<Color>,
}

impl FillStyle {
    fn check(&self) -> Result<Self> {
        if self.edge_width.is_some_and(|w| w < 0.0) {
            return Err(Error::invalid("edge_width must be >= 0"));
        }
        Ok(*self)
    }
}

/// The parts of a [`FillStyle`] that are given, as properties of `$table`.
macro_rules! fill_props {
    ($table:ident, $fill:expr) => {{
        let fill: FillStyle = $fill.check()?;
        [
            fill.fill_alpha.map($table::FillAlpha),
            fill.edge_width.map($table::EdgeWidth),
            fill.edge_color.map(|c| $table::EdgeColor(Some(c))),
        ]
        .into_iter()
        .flatten()
    }};
}

/// Options for [`Axes::bar_with`].
#[derive(Debug, Clone, PartialEq)]
pub struct BarOptions {
    /// Bar width in data units (default 0.8).
    pub width: f64,
    /// Baseline the bars stand on (default 0).
    pub bottom: f64,
    /// Bars along x instead of y.
    pub horizontal: bool,
    /// Legend label.
    pub label: String,
    /// Fill styling.
    pub fill: FillStyle,
    /// Radius of the corners at the end of each bar, in pixels (default 0: square).
    pub corner_radius: f32,
}

impl Default for BarOptions {
    fn default() -> Self {
        BarOptions {
            width: 0.8,
            bottom: 0.0,
            horizontal: false,
            label: String::new(),
            fill: FillStyle::default(),
            corner_radius: 0.0,
        }
    }
}

/// Options for [`Axes::imshow_with`].
#[derive(Debug, Clone, PartialEq, Default)]
pub struct ImageOptions {
    /// Outer cell edges in data space, `[x0, x1, y0, y1]` (default: cell
    /// `(c, r)` centred on `(c, r)`).
    pub extent: Option<[f64; 4]>,
    /// Draw row 0 at the bottom (default: at the top, like a picture).
    pub origin_lower: bool,
    /// Interpolate between cells (default: flat cells).
    pub bilinear: bool,
    /// Legend label.
    pub label: String,
}

/// Options for [`Axes::heatmap_with`].
#[derive(Debug, Clone, PartialEq)]
pub struct HeatmapOptions {
    /// One name per column, shown on the x axis (empty: numeric ticks).
    pub col_names: Vec<String>,
    /// One name per row (row 0 at the top), shown on the y axis.
    pub row_names: Vec<String>,
    /// Decimals of the values printed in the cells (default 2).
    pub decimals: u32,
    /// Legend label.
    pub label: String,
}

impl Default for HeatmapOptions {
    fn default() -> Self {
        HeatmapOptions {
            col_names: Vec::new(),
            row_names: Vec::new(),
            decimals: 2,
            label: String::new(),
        }
    }
}

/// Options for [`Axes::contour_with`] and [`Axes::contourf_with`].
#[derive(Debug, Clone, PartialEq)]
pub struct ContourOptions {
    /// About this many "nice" levels (default 8), unless `level_values` is set.
    pub levels: u32,
    /// Explicit level values (contourf: at least 2, the band edges).
    pub level_values: Vec<f64>,
    /// Node x coordinates (`cols` values; default `0..cols`).  Filled contours
    /// use the first and last value as the extent.
    pub x: Option<Vec<f64>>,
    /// Node y coordinates (`rows` values; default `0..rows`).
    pub y: Option<Vec<f64>>,
    /// Line width in pixels (contour lines only; default 1.5).
    pub line_width: f64,
    /// Legend label.
    pub label: String,
}

impl Default for ContourOptions {
    fn default() -> Self {
        ContourOptions {
            levels: 8,
            level_values: Vec::new(),
            x: None,
            y: None,
            line_width: 1.5,
            label: String::new(),
        }
    }
}

/// Options for [`Axes::hist_with`].
#[derive(Debug, Clone, PartialEq)]
pub struct HistOptions {
    /// Number of equal-width bins (default 30).
    pub bins: u32,
    /// Normalise to a probability density.
    pub density: bool,
    /// Accumulate the bins (a CDF with `density`).
    pub cumulative: bool,
    /// Legend label.
    pub label: String,
    /// Fill styling.
    pub fill: FillStyle,
}

impl Default for HistOptions {
    fn default() -> Self {
        HistOptions {
            bins: 30,
            density: false,
            cumulative: false,
            label: String::new(),
            fill: FillStyle::default(),
        }
    }
}

/// Options for [`Axes::fill_between_with`].
#[derive(Debug, Clone, PartialEq)]
pub struct BandOptions {
    /// Fill opacity (default 0.25).
    pub alpha: f32,
    /// Edge line width (default 1).
    pub edge_width: f32,
    /// Draw the edge lines (default `true`).
    pub edges: bool,
    /// Legend label.
    pub label: String,
}

impl Default for BandOptions {
    fn default() -> Self {
        BandOptions {
            alpha: 0.25,
            edge_width: 1.0,
            edges: true,
            label: String::new(),
        }
    }
}

/// Options for [`Axes::stem_with`].
#[derive(Debug, Clone, PartialEq)]
pub struct StemOptions {
    /// Value the stems start from (default 0).
    pub baseline: f64,
    /// Stem line width (default 1.5).
    pub stem_width: f32,
    /// Draw round heads (default `true`).
    pub heads: bool,
    /// Legend label.
    pub label: String,
}

impl Default for StemOptions {
    fn default() -> Self {
        StemOptions {
            baseline: 0.0,
            stem_width: 1.5,
            heads: true,
            label: String::new(),
        }
    }
}

/// Options for [`Axes::boxplot_with`].
#[derive(Debug, Clone, PartialEq)]
pub struct BoxOptions {
    /// Box centres (default 1, 2, 3, ...).
    pub positions: Option<Vec<f64>>,
    /// Box width (default 0.6).
    pub width: f32,
    /// Draw points beyond the whiskers (default `true`).
    pub outliers: bool,
    /// Notch the boxes around the median.
    pub notched: bool,
    /// Legend label.
    pub label: String,
    /// Fill styling.
    pub fill: FillStyle,
}

impl Default for BoxOptions {
    fn default() -> Self {
        BoxOptions {
            positions: None,
            width: 0.6,
            outliers: true,
            notched: false,
            label: String::new(),
            fill: FillStyle::default(),
        }
    }
}

/// Options for [`Axes::violin_with`].
#[derive(Debug, Clone, PartialEq)]
pub struct ViolinOptions {
    /// Violin centres (default 1, 2, 3, ...).
    pub positions: Option<Vec<f64>>,
    /// Violin width (default 0.8).
    pub width: f32,
    /// Density samples along each violin (default 50).
    pub resolution: u32,
    /// Draw a box plot inside (default `true`).
    pub show_box: bool,
    /// Legend label.
    pub label: String,
    /// Fill styling.
    pub fill: FillStyle,
}

impl Default for ViolinOptions {
    fn default() -> Self {
        ViolinOptions {
            positions: None,
            width: 0.8,
            resolution: 50,
            show_box: true,
            label: String::new(),
            fill: FillStyle::default(),
        }
    }
}

/// Error bar sizes: the same value everywhere, one per point, or separate
/// lower and upper values per point.
#[derive(Debug, Clone, PartialEq)]
pub enum ErrorSpec {
    /// The same error for every point.
    Scalar(f64),
    /// One symmetric error per point.
    Symmetric(Vec<f64>),
    /// `(lower, upper)` errors per point.
    Asymmetric(Vec<f64>, Vec<f64>),
}

impl ErrorSpec {
    fn expand(&self, n: usize, name: &str) -> Result<(Vec<f64>, Vec<f64>)> {
        let (lo, hi) = match self {
            ErrorSpec::Scalar(v) => (vec![v.abs(); n], vec![v.abs(); n]),
            ErrorSpec::Symmetric(v) => (v.clone(), v.clone()),
            ErrorSpec::Asymmetric(l, h) => (l.clone(), h.clone()),
        };
        if lo.len() != n || hi.len() != n {
            return Err(Error::invalid(format!(
                "{name} has {} values but the data has {n}",
                lo.len().max(hi.len())
            )));
        }
        Ok((
            lo.iter().map(|v| v.abs()).collect(),
            hi.iter().map(|v| v.abs()).collect(),
        ))
    }
}

/// How [`Axes::errorbar_with`] draws the data points.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum ErrorBarStyle {
    /// A line through the points (default).
    #[default]
    Line,
    /// Markers at the points.
    Markers,
    /// Only the error bars.
    None,
}

/// Options for [`Axes::errorbar_with`].
#[derive(Debug, Clone, PartialEq, Default)]
pub struct ErrorBarOptions {
    /// Vertical errors.
    pub yerr: Option<ErrorSpec>,
    /// Horizontal errors.
    pub xerr: Option<ErrorSpec>,
    /// How the data points are drawn.
    pub style: ErrorBarStyle,
    /// Full cap width in data units (0 = no caps).
    pub capsize: f64,
    /// Colour of points and bars (default: the next palette colour).
    pub color: Option<String>,
    /// Legend label.
    pub label: String,
}

/// The series created by [`Axes::errorbar_with`].
#[derive(Debug, Clone)]
pub struct ErrorBar {
    /// Line or markers through the points (`None` with [`ErrorBarStyle::None`]).
    pub data: Option<Series>,
    /// The error bars.
    pub bars: Option<Series>,
}

// ─── Axes ────────────────────────────────────────────────────────────────────

/// One subplot. Cheap to clone; clones refer to the same axes.
#[derive(Clone)]
pub struct Axes {
    pub(crate) figure: Figure,
    pub(crate) state: Arc<AxesState>,
}

impl std::fmt::Debug for Axes {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Axes")
            .field("figure_id", &self.figure_id())
            .field("index", &self.index())
            .field("is_3d", &self.is_3d())
            .finish()
    }
}

impl PartialEq for Axes {
    fn eq(&self, other: &Self) -> bool {
        Arc::ptr_eq(&self.state, &other.state)
    }
}

impl Axes {
    pub(crate) fn from_state(figure: Figure, state: Arc<AxesState>) -> Self {
        Axes { figure, state }
    }

    /// Axes index within the figure.
    pub fn index(&self) -> u32 {
        self.state.index
    }

    /// Id of the owning figure.
    pub fn figure_id(&self) -> u64 {
        self.state.figure_id
    }

    /// The owning figure.
    pub fn figure(&self) -> &Figure {
        &self.figure
    }

    /// The session.
    pub fn session(&self) -> &Session {
        &self.figure.session
    }

    /// Whether this is a 3D axes.
    pub fn is_3d(&self) -> bool {
        self.state.is_3d
    }

    /// Series in this axes, in creation order.
    pub fn series(&self) -> Vec<Series> {
        lock(&self.state.series)
            .iter()
            .map(|s| Series {
                axes: self.clone(),
                state: s.clone(),
            })
            .collect()
    }

    fn need_2d(&self, what: &str) -> Result<()> {
        if self.is_3d() {
            Err(Error::invalid(format!("{what} needs a 2D axes")))
        } else {
            Ok(())
        }
    }

    fn need_3d(&self, what: &str) -> Result<()> {
        if self.is_3d() {
            Ok(())
        } else {
            Err(Error::invalid(format!(
                "{what} needs a 3D axes (Figure::subplot3d)"
            )))
        }
    }

    fn add_series(&self, kind: SeriesKind, label: &str) -> Result<Series> {
        let payload =
            codec::encode_add_series(self.figure_id(), self.index(), kind.wire_name(), label);
        let resp = self.session().request(p::REQ_ADD_SERIES, &payload)?;
        let idx = codec::decode_series_added(&resp.payload)?;
        let state = Arc::new(SeriesState::new(idx, kind, label));
        lock(&self.state.series).push(state.clone());
        Ok(Series {
            axes: self.clone(),
            state,
        })
    }

    // ─── 2D series ──────────────────────────────────────────────────────

    /// Add a line through `(x[i], y[i])`.
    pub fn line(&self, x: &(impl Values + ?Sized), y: &(impl Values + ?Sized)) -> Result<Series> {
        self.xy_series(SeriesKind::Line, x, y)
    }

    /// Add markers at `(x[i], y[i])`.
    pub fn scatter(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
    ) -> Result<Series> {
        self.xy_series(SeriesKind::Scatter, x, y)
    }

    fn xy_series(
        &self,
        kind: SeriesKind,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
    ) -> Result<Series> {
        self.need_2d(kind.wire_name())?;
        let (x, y) = (x.as_f64(), y.as_f64());
        if x.len() != y.len() {
            return Err(Error::invalid(format!(
                "x has {} values but y has {}",
                x.len(),
                y.len()
            )));
        }
        let s = self.add_series(kind, "")?;
        s.set_data_f64(&x, &y)?;
        self.fit_points(&x, &y)?;
        Ok(s)
    }

    /// Add a line styled by a MATLAB / matplotlib format string such as
    /// `"r--o"` (red, dashed, circles) or `"g^"` (green triangles, no line).
    /// `""` keeps the defaults.
    pub fn plot(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        fmt: &str,
    ) -> Result<Series> {
        let f = Format::parse(fmt)?;
        let s = self.line(x, y)?;
        if f != Format::default() {
            s.apply_format(&f)?;
        }
        Ok(s)
    }

    /// Plot `y` against `0, 1, 2, ...`.
    pub fn plot_y(&self, y: &(impl Values + ?Sized), fmt: &str) -> Result<Series> {
        let x = data::arange(y.len());
        self.plot(&x, y, fmt)
    }

    /// Step plot: the value changes in steps (`DrawStyle::StepsPre` holds
    /// each y over the interval ending at its x, `StepsPost` until the next x).
    pub fn step(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        style: DrawStyle,
    ) -> Result<Series> {
        let s = self.line(x, y)?;
        s.set_draw_style(style)?;
        Ok(s)
    }

    /// Stairs: `values[i]` holds from `edges[i]` to `edges[i + 1]`.
    pub fn stairs(
        &self,
        values: &(impl Values + ?Sized),
        edges: &(impl Values + ?Sized),
    ) -> Result<Series> {
        let v = values.as_f64();
        let e = edges.as_f64();
        if v.is_empty() || e.len() != v.len() + 1 {
            return Err(Error::invalid(
                "stairs needs values and len(edges) == len(values) + 1",
            ));
        }
        let mut y = v.to_vec();
        y.push(*v.last().unwrap());
        self.step(e.as_ref(), &y, DrawStyle::StepsPost)
    }

    /// Plot `y = f(x)` at `n` points over `[xmin, xmax]`.
    pub fn fplot(&self, f: impl Fn(f64) -> f64, xmin: f64, xmax: f64, n: usize) -> Result<Series> {
        let xmax = if xmin == xmax { xmin + 1.0 } else { xmax };
        let xs = data::linspace(xmin, xmax, n.max(2));
        let ys: Vec<f64> = xs.iter().map(|&x| f(x)).collect();
        self.line(&xs, &ys)
    }

    /// Horizontal reference line at `y` (does not affect automatic limits).
    pub fn hline(&self, y: f64) -> Result<Series> {
        self.need_2d("hline")?;
        let s = self.add_series(SeriesKind::Line, "")?;
        s.set_data_f64(&[-REF_SPAN, REF_SPAN], &[y, y])?;
        s.set_color("gray")?.set_line_width(1.0)?;
        s.set([
            SeriesProp::ReferenceLine(true),
            SeriesProp::ExcludedFromAutoscale(true),
        ])?;
        Ok(s)
    }

    /// Vertical reference line at `x` (does not affect automatic limits).
    pub fn vline(&self, x: f64) -> Result<Series> {
        self.need_2d("vline")?;
        let s = self.add_series(SeriesKind::Line, "")?;
        s.set_data_f64(&[x, x], &[-REF_SPAN, REF_SPAN])?;
        s.set_color("gray")?.set_line_width(1.0)?;
        s.set([
            SeriesProp::ReferenceLine(true),
            SeriesProp::ExcludedFromAutoscale(true),
        ])?;
        Ok(s)
    }

    fn stats_series<P: Into<AnySeriesProp>>(
        &self,
        kind: SeriesKind,
        label: &str,
        props: Vec<P>,
        samples: Vec<u8>,
    ) -> Result<Series> {
        self.need_2d(kind.wire_name())?;
        let props: Vec<AnySeriesProp> = props.into_iter().map(Into::into).collect();
        // Before the series is made: a wrong value leaves nothing behind.
        check(props.iter().map(AnySeriesProp::field))?;
        let s = self.add_series(kind, label)?;
        s.set_props(props)?;
        s.set_samples(&samples)?;
        Ok(s)
    }

    /// Vertical bars of `heights` centred at `x`.
    pub fn bar(
        &self,
        x: &(impl Values + ?Sized),
        heights: &(impl Values + ?Sized),
    ) -> Result<Series> {
        self.bar_with(x, heights, &BarOptions::default())
    }

    /// Horizontal bars of `widths` centred at `y`.
    pub fn barh(
        &self,
        y: &(impl Values + ?Sized),
        widths: &(impl Values + ?Sized),
    ) -> Result<Series> {
        self.bar_with(
            y,
            widths,
            &BarOptions {
                horizontal: true,
                ..Default::default()
            },
        )
    }

    /// Bars with options (width, baseline, orientation, fill style).
    ///
    /// Several bar series at the same positions are grouped side by side;
    /// see [`Axes::set_bar_mode`] to stack or overlay them.
    pub fn bar_with(
        &self,
        x: &(impl Values + ?Sized),
        heights: &(impl Values + ?Sized),
        opts: &BarOptions,
    ) -> Result<Series> {
        let (x, h) = (x.as_f64(), heights.as_f64());
        self.bar_impl(&x, &h, opts, None)
    }

    /// Bars at `0, 1, 2, ...` labelled with category names.
    pub fn bar_categories(
        &self,
        names: &[&str],
        heights: &(impl Values + ?Sized),
        opts: &BarOptions,
    ) -> Result<Series> {
        let x = data::arange(names.len());
        self.bar_impl(&x, &heights.as_f64(), opts, Some(names))
    }

    fn bar_impl(
        &self,
        x: &[f64],
        h: &[f64],
        opts: &BarOptions,
        names: Option<&[&str]>,
    ) -> Result<Series> {
        if x.len() != h.len() {
            return Err(Error::invalid(format!(
                "x has {} values but heights has {}",
                x.len(),
                h.len()
            )));
        }
        let (xf, origin) = data::offsets_f32(x);
        let hf: Vec<f32> = h.iter().map(|&v| v as f32).collect();
        let (x_offset, y_offset) = if opts.horizontal {
            (0.0, origin)
        } else {
            (origin, 0.0)
        };
        let mut props = vec![
            BarProp::BarWidth(opts.width as f32),
            BarProp::Baseline(opts.bottom as f32),
            BarProp::Orientation(if opts.horizontal {
                BarOrientation::Horizontal
            } else {
                BarOrientation::Vertical
            }),
        ];
        props.extend(fill_props!(BarProp, opts.fill));
        if opts.corner_radius > 0.0 {
            props.push(BarProp::CornerRadius(opts.corner_radius));
        }
        props.extend(names.map(|ns| BarProp::Categories(names_of(ns))));
        let s = self.stats_series(
            SeriesKind::Bar,
            &opts.label,
            props,
            samples::bar(&xf, &hf, x_offset, y_offset),
        )?;
        lock(&self.state.fit).bars.push(BarRec {
            pos: x.to_vec(),
            heights: h.to_vec(),
            bottom: opts.bottom,
            horizontal: opts.horizontal,
            width: opts.width,
        });
        self.refit_bars()?;
        Ok(s)
    }

    /// How several bar series at the same positions are drawn.
    pub fn set_bar_mode(&self, mode: BarMode) -> Result<&Self> {
        self.set([AxesProp::BarMode(mode)])
    }

    /// The current bar mode.
    pub fn bar_mode(&self) -> BarMode {
        *lock(&self.state.bar_mode)
    }

    fn refit_bars(&self) -> Result<()> {
        let mode = self.bar_mode();
        let bars = lock(&self.state.fit).bars.clone();
        for horizontal in [false, true] {
            let same: Vec<&BarRec> = bars.iter().filter(|b| b.horizontal == horizontal).collect();
            if same.is_empty() {
                continue;
            }
            let (ext, origins) = bar_extent(&same, mode);
            let pos: Vec<f64> = same
                .iter()
                .flat_map(|b| {
                    b.pos
                        .iter()
                        .flat_map(move |p| [p - b.width / 2.0, p + b.width / 2.0])
                })
                .collect();
            let sticky = (
                origins.first().copied().unwrap_or(0.0),
                origins.last().copied().unwrap_or(0.0),
            );
            if horizontal {
                self.accumulate(&ext, &pos, Some(sticky), None);
            } else {
                self.accumulate(&pos, &ext, None, Some(sticky));
            }
        }
        self.apply_fit()
    }

    // ─── Grid series: images, heatmaps, contours ────────────────────────

    /// Show a `cols` x `rows` grid (row-major, `values[row * cols + col]`)
    /// as a colormapped image, row 0 at the top.  Colour it with
    /// [`Series::set_colormap`] / [`Series::set_colormap_range`]; NaN cells
    /// are transparent.  The axes fit the image tightly.
    pub fn imshow(
        &self,
        values: &(impl Values + ?Sized),
        cols: usize,
        rows: usize,
    ) -> Result<Series> {
        self.imshow_with(values, cols, rows, &ImageOptions::default())
    }

    /// [`Axes::imshow`] with an extent, origin and interpolation.
    pub fn imshow_with(
        &self,
        values: &(impl Values + ?Sized),
        cols: usize,
        rows: usize,
        opts: &ImageOptions,
    ) -> Result<Series> {
        let v = grid_values(&values.as_f64(), cols, rows, 1)?;
        self.image_impl(v, cols, rows, 1, opts, None, &[], &[], None)
    }

    /// Show RGB(A) pixels (`channels` = 3 or 4 floats in 0..1 per cell,
    /// row-major, row 0 at the top) as an image, without a colormap.
    pub fn imshow_rgba(
        &self,
        pixels: &(impl Values + ?Sized),
        cols: usize,
        rows: usize,
        channels: usize,
        opts: &ImageOptions,
    ) -> Result<Series> {
        if channels != 3 && channels != 4 {
            return Err(Error::invalid("channels must be 3 (RGB) or 4 (RGBA)"));
        }
        let rgba = rgba_values(&pixels.as_f64(), cols, rows, channels)?;
        self.image_impl(rgba, cols, rows, 4, opts, None, &[], &[], None)
    }

    /// Heatmap: [`Axes::imshow`] with each cell's value printed in it.
    pub fn heatmap(
        &self,
        values: &(impl Values + ?Sized),
        cols: usize,
        rows: usize,
    ) -> Result<Series> {
        self.heatmap_with(values, cols, rows, &HeatmapOptions::default())
    }

    /// [`Axes::heatmap`] with column / row names and the printed precision.
    pub fn heatmap_with(
        &self,
        values: &(impl Values + ?Sized),
        cols: usize,
        rows: usize,
        opts: &HeatmapOptions,
    ) -> Result<Series> {
        let v = grid_values(&values.as_f64(), cols, rows, 1)?;
        for (names, n, what) in [
            (&opts.col_names, cols, "col_names"),
            (&opts.row_names, rows, "row_names"),
        ] {
            if !names.is_empty() && names.len() != n {
                return Err(Error::invalid(format!(
                    "{what} has {} names but the grid has {n}",
                    names.len()
                )));
            }
        }
        let image = ImageOptions {
            label: opts.label.clone(),
            ..Default::default()
        };
        let xs: Vec<&str> = opts.col_names.iter().map(String::as_str).collect();
        let ys: Vec<&str> = opts.row_names.iter().map(String::as_str).collect();
        self.image_impl(
            v,
            cols,
            rows,
            1,
            &image,
            Some(opts.decimals.min(9)),
            &xs,
            &ys,
            None,
        )
    }

    /// Contour lines of `z` (`cols` x `rows`, row-major, row 0 at the
    /// bottom: `z[row * cols + col]` is the value at node `(col, row)`) at
    /// about `levels` nice levels, coloured per level through the colormap.
    pub fn contour(
        &self,
        z: &(impl Values + ?Sized),
        cols: usize,
        rows: usize,
        levels: u32,
    ) -> Result<Series> {
        self.contour_with(
            z,
            cols,
            rows,
            &ContourOptions {
                levels,
                ..Default::default()
            },
        )
    }

    /// [`Axes::contour`] with node coordinates, explicit levels and a line width.
    pub fn contour_with(
        &self,
        z: &(impl Values + ?Sized),
        cols: usize,
        rows: usize,
        opts: &ContourOptions,
    ) -> Result<Series> {
        let zv = grid_values(&z.as_f64(), cols, rows, 1)?;
        if cols < 2 || rows < 2 {
            return Err(Error::invalid(
                "contour needs a grid of at least 2 x 2 values",
            ));
        }
        let coords = node_coords(opts, cols, rows)?;
        let explicit: Vec<f32> = opts
            .level_values
            .iter()
            .filter(|v| v.is_finite())
            .map(|&v| v as f32)
            .collect();
        let mut props = vec![
            ContourProp::Width(opts.line_width as f32),
            ContourProp::LevelCount(opts.levels.clamp(1, 256) as i32),
        ];
        if !explicit.is_empty() {
            props.push(ContourProp::Levels(explicit));
        }
        let mut origin = (0.0, 0.0);
        let coord_f32 = coords.as_ref().map(|(xs, ys)| {
            let (x, x0) = data::offsets_f32(xs);
            let (y, y0) = data::offsets_f32(ys);
            origin = (x0, y0);
            (x, y)
        });
        let data = samples::contour(
            cols as u32,
            rows as u32,
            &zv,
            coord_f32
                .as_ref()
                .map(|(xs, ys)| (xs.as_slice(), ys.as_slice())),
            origin.0,
            origin.1,
        );
        let s = self.stats_series(SeriesKind::Contour, &opts.label, props, data)?;
        *lock(&s.state.grid) = Some(Grid {
            cols,
            rows,
            channels: 1,
            coords: coord_f32,
            origin,
            level_count: None,
        });
        let (x0, x1, y0, y1) = match &coords {
            Some((xs, ys)) => {
                let bx = data::finite_bounds(xs).unwrap_or((0.0, 0.0, None));
                let by = data::finite_bounds(ys).unwrap_or((0.0, 0.0, None));
                (bx.0, bx.1, by.0, by.1)
            }
            None => (0.0, (cols - 1) as f64, 0.0, (rows - 1) as f64),
        };
        self.fit_grid(x0, x1, y0, y1)?;
        Ok(s)
    }

    /// Filled contours of `z` (layout as [`Axes::contour`]): colour bands
    /// between about `levels` nice levels covering the data range.
    pub fn contourf(
        &self,
        z: &(impl Values + ?Sized),
        cols: usize,
        rows: usize,
        levels: u32,
    ) -> Result<Series> {
        self.contourf_with(
            z,
            cols,
            rows,
            &ContourOptions {
                levels,
                ..Default::default()
            },
        )
    }

    /// [`Axes::contourf`] with an extent (from `x` / `y`) or explicit band edges.
    pub fn contourf_with(
        &self,
        z: &(impl Values + ?Sized),
        cols: usize,
        rows: usize,
        opts: &ContourOptions,
    ) -> Result<Series> {
        let zv = grid_values(&z.as_f64(), cols, rows, 1)?;
        if cols < 2 || rows < 2 {
            return Err(Error::invalid(
                "contourf needs a grid of at least 2 x 2 values",
            ));
        }
        let mut levels: Vec<f32> = opts
            .level_values
            .iter()
            .filter(|v| v.is_finite())
            .map(|&v| v as f32)
            .collect();
        if !opts.level_values.is_empty() && levels.len() < 2 {
            return Err(Error::invalid("contourf needs at least 2 finite levels"));
        }
        levels.sort_by(f32::total_cmp);
        if levels.is_empty() {
            levels.push(opts.levels.clamp(1, 256) as f32); // one value = a level count
        }
        let extent = node_coords(opts, cols, rows)?
            .map(|(xs, ys)| [xs[0], xs[cols - 1], ys[0], ys[rows - 1]]);
        let image = ImageOptions {
            extent,
            origin_lower: true,
            bilinear: true,
            label: opts.label.clone(),
        };
        self.image_impl(zv, cols, rows, 1, &image, None, &[], &[], Some(&levels))
    }

    #[allow(clippy::too_many_arguments)]
    fn image_impl(
        &self,
        values: Vec<f32>,
        cols: usize,
        rows: usize,
        channels: usize,
        opts: &ImageOptions,
        decimals: Option<u32>,
        col_names: &[&str],
        row_names: &[&str],
        levels: Option<&[f32]>,
    ) -> Result<Series> {
        let node_aligned = levels.is_some();
        let ext = opts.extent.unwrap_or([0.0; 4]);
        if !ext.iter().all(|v| v.is_finite()) {
            return Err(Error::invalid("extent must be 4 finite numbers"));
        }
        let mut props = vec![
            ImageProp::Interpolation(if opts.bilinear {
                Interpolation::Bilinear
            } else {
                Interpolation::Nearest
            }),
            ImageProp::Origin(if opts.origin_lower {
                ImageOrigin::Lower
            } else {
                ImageOrigin::Upper
            }),
            ImageProp::NodeAligned(node_aligned),
            ImageProp::ShowValues(decimals.is_some()),
        ];
        props.extend(decimals.map(|d| ImageProp::ValueDecimals(d as i32)));
        props.extend(opts.extent.map(|e| ImageProp::Extent(Some(e))));
        let level_count = match levels {
            Some([count]) => Some(*count),
            _ => None,
        };
        let levels = image_levels(levels, channels, &values);
        if !levels.is_empty() {
            props.push(ImageProp::Levels(levels));
        }
        if !col_names.is_empty() {
            props.push(ImageProp::XCategories(names_of(col_names)));
        }
        if !row_names.is_empty() {
            props.push(ImageProp::YCategories(names_of(row_names)));
        }
        let s = self.stats_series(
            SeriesKind::Image,
            &opts.label,
            props,
            samples::image(cols as u32, rows as u32, channels as u8, &values, 0.0, 0.0),
        )?;
        *lock(&s.state.grid) = Some(Grid {
            cols,
            rows,
            channels,
            coords: None,
            origin: (0.0, 0.0),
            level_count,
        });
        let [x0, x1, y0, y1] = match opts.extent {
            Some(e) => e,
            None if node_aligned => [0.0, (cols - 1) as f64, 0.0, (rows - 1) as f64],
            None => [-0.5, cols as f64 - 0.5, -0.5, rows as f64 - 0.5],
        };
        self.fit_grid(x0, x1, y0, y1)?;
        Ok(s)
    }

    /// Fit the axes to a grid's extent, tight (its edges are sticky).
    fn fit_grid(&self, x0: f64, x1: f64, y0: f64, y1: f64) -> Result<()> {
        let (xa, xb) = (x0.min(x1), x0.max(x1));
        let (ya, yb) = (y0.min(y1), y0.max(y1));
        self.accumulate(&[xa, xb], &[ya, yb], Some((xa, xb)), Some((ya, yb)));
        self.apply_fit()
    }

    /// Histogram of `values` in `bins` equal-width bins over their range.
    pub fn hist(&self, values: &(impl Values + ?Sized), bins: u32) -> Result<Series> {
        self.hist_with(
            values,
            &HistOptions {
                bins,
                ..Default::default()
            },
        )
    }

    /// Histogram with options (density, cumulative, fill style).
    pub fn hist_with(&self, values: &(impl Values + ?Sized), opts: &HistOptions) -> Result<Series> {
        if opts.bins < 1 {
            return Err(Error::invalid("bins must be >= 1"));
        }
        let vals: Vec<f64> = values
            .as_f64()
            .iter()
            .copied()
            .filter(|v| v.is_finite())
            .collect();
        if vals.is_empty() {
            return Err(Error::invalid("hist needs at least one finite value"));
        }
        let mut props = vec![
            HistogramProp::Bins(opts.bins as i32),
            HistogramProp::Cumulative(opts.cumulative),
            HistogramProp::Density(opts.density),
        ];
        props.extend(fill_props!(HistogramProp, opts.fill));
        let (vf, origin) = data::offsets_f32(&vals);
        let s = self.stats_series(
            SeriesKind::Histogram,
            &opts.label,
            props,
            samples::histogram(&vf, origin, 0.0),
        )?;
        let (lo, hi, counts) =
            histogram_counts(&vals, opts.bins as usize, opts.density, opts.cumulative);
        let top = counts.iter().copied().fold(0.0, f64::max);
        self.accumulate(&[lo, hi], &[0.0, top], None, Some((0.0, 0.0)));
        self.apply_fit()?;
        Ok(s)
    }

    /// Fill between `lower` and `upper` over `x` (matplotlib `fill_between`).
    pub fn fill_between(
        &self,
        x: &(impl Values + ?Sized),
        lower: &(impl Values + ?Sized),
        upper: &(impl Values + ?Sized),
    ) -> Result<Series> {
        self.fill_between_with(x, lower, upper, &BandOptions::default())
    }

    /// [`Axes::fill_between`] with options.
    pub fn fill_between_with(
        &self,
        x: &(impl Values + ?Sized),
        y1: &(impl Values + ?Sized),
        y2: &(impl Values + ?Sized),
        opts: &BandOptions,
    ) -> Result<Series> {
        let (x, a, b) = (x.as_f64(), y1.as_f64(), y2.as_f64());
        let b: Vec<f64> = if b.len() == 1 && x.len() != 1 {
            vec![b[0]; x.len()]
        } else {
            b.to_vec()
        };
        if !(x.len() == a.len() && a.len() == b.len()) {
            return Err(Error::invalid(format!(
                "x, y1 and y2 must have the same length ({}, {}, {})",
                x.len(),
                a.len(),
                b.len()
            )));
        }
        let lo: Vec<f64> = a.iter().zip(&b).map(|(p, q)| p.min(*q)).collect();
        let hi: Vec<f64> = a.iter().zip(&b).map(|(p, q)| p.max(*q)).collect();
        let (xf, origin) = data::offsets_f32(&x);
        let lof: Vec<f32> = lo.iter().map(|v| *v as f32).collect();
        let hif: Vec<f32> = hi.iter().map(|v| *v as f32).collect();
        let props = vec![
            BandProp::FillOpacity(opts.alpha),
            BandProp::EdgeWidth(opts.edge_width),
            BandProp::ShowEdges(opts.edges),
        ];
        let s = self.stats_series(
            SeriesKind::Band,
            &opts.label,
            props,
            samples::band(&xf, &lof, &hif, origin, 0.0),
        )?;
        // A constant edge (fill down to a baseline) is sticky, like a bar baseline.
        let sticky = [&lo, &hi]
            .iter()
            .filter(|e| !e.is_empty() && e.iter().all(|v| *v == e[0]))
            .map(|e| e[0])
            .fold(None, |acc: Option<(f64, f64)>, v| Some(merge(acc, v, v)));
        let xx: Vec<f64> = x.iter().chain(x.iter()).copied().collect();
        let yy: Vec<f64> = lo.iter().chain(hi.iter()).copied().collect();
        self.accumulate(&xx, &yy, None, sticky);
        self.apply_fit()?;
        Ok(s)
    }

    /// Stems from 0 to `y` with round heads.
    pub fn stem(&self, x: &(impl Values + ?Sized), y: &(impl Values + ?Sized)) -> Result<Series> {
        self.stem_with(x, y, &StemOptions::default())
    }

    /// [`Axes::stem`] with options.
    pub fn stem_with(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        opts: &StemOptions,
    ) -> Result<Series> {
        let (x, y) = (x.as_f64(), y.as_f64());
        if x.len() != y.len() {
            return Err(Error::invalid(format!(
                "x has {} values but y has {}",
                x.len(),
                y.len()
            )));
        }
        let (xf, origin) = data::offsets_f32(&x);
        let yf: Vec<f32> = y.iter().map(|v| *v as f32).collect();
        let props = vec![
            StemProp::Baseline(opts.baseline as f32),
            StemProp::StemWidth(opts.stem_width.max(0.0)),
            StemProp::ShowHeads(opts.heads),
        ];
        let s = self.stats_series(
            SeriesKind::Stem,
            &opts.label,
            props,
            samples::stem(&xf, &yf, origin, 0.0),
        )?;
        let mut yy = y.to_vec();
        yy.push(opts.baseline);
        self.accumulate(&x, &yy, None, Some((opts.baseline, opts.baseline)));
        self.apply_fit()?;
        Ok(s)
    }

    /// Box-and-whisker plot of each data set (quartiles, 1.5 IQR whiskers, outliers).
    pub fn boxplot<V: Values>(&self, datasets: &[V]) -> Result<Series> {
        self.boxplot_with(datasets, &BoxOptions::default())
    }

    /// [`Axes::boxplot`] with options.
    pub fn boxplot_with<V: Values>(&self, datasets: &[V], opts: &BoxOptions) -> Result<Series> {
        let positions = positions_for(datasets.len(), opts.positions.as_deref())?;
        let (at, origin) = data::offsets_f32(&positions);
        let mut boxes: Vec<samples::BoxStatsIn> = Vec::new();
        let (mut ys, mut xs) = (Vec::new(), Vec::new());
        for ((pos, at), d) in positions.iter().zip(at).zip(datasets) {
            let st = box_stats(&d.as_f64());
            let Some(st) = st else { continue };
            boxes.push(samples::BoxStatsIn {
                position: at,
                median: st.median as f32,
                q1: st.q1 as f32,
                q3: st.q3 as f32,
                whisker_low: st.whisker_low as f32,
                whisker_high: st.whisker_high as f32,
                outliers: st.outliers.iter().map(|v| *v as f32).collect(),
                count: st.count as u32,
            });
            ys.extend([st.whisker_low, st.whisker_high]);
            if opts.outliers {
                ys.extend(st.outliers.iter().copied());
            }
            xs.extend([pos - opts.width as f64 / 2.0, pos + opts.width as f64 / 2.0]);
        }
        let mut props = vec![
            BoxPlotProp::BoxWidth(opts.width),
            BoxPlotProp::ShowOutliers(opts.outliers),
            BoxPlotProp::Notched(opts.notched),
        ];
        props.extend(fill_props!(BoxPlotProp, opts.fill));
        let s = self.stats_series(
            SeriesKind::Box,
            &opts.label,
            props,
            samples::boxplot(&boxes, origin, 0.0),
        )?;
        self.accumulate(&xs, &ys, None, None);
        self.apply_fit()?;
        Ok(s)
    }

    /// Violin plot (mirrored density estimate) of each data set.
    pub fn violin<V: Values>(&self, datasets: &[V]) -> Result<Series> {
        self.violin_with(datasets, &ViolinOptions::default())
    }

    /// [`Axes::violin`] with options.
    pub fn violin_with<V: Values>(&self, datasets: &[V], opts: &ViolinOptions) -> Result<Series> {
        let positions = positions_for(datasets.len(), opts.positions.as_deref())?;
        let (at, origin) = data::offsets_f32(&positions);
        let mut violins: Vec<(f32, Vec<f32>)> = Vec::new();
        let (mut xs, mut ys) = (Vec::new(), Vec::new());
        for ((pos, at), d) in positions.iter().zip(at).zip(datasets) {
            let vals: Vec<f64> = d
                .as_f64()
                .iter()
                .copied()
                .filter(|v| v.is_finite())
                .collect();
            if vals.is_empty() {
                continue;
            }
            violins.push((at, vals.iter().map(|v| *v as f32).collect()));
            ys.extend_from_slice(&vals);
            xs.extend([pos - opts.width as f64 / 2.0, pos + opts.width as f64 / 2.0]);
        }
        let mut props = vec![
            ViolinProp::ViolinWidth(opts.width),
            ViolinProp::Resolution(opts.resolution.clamp(2, 10_000) as i32),
            ViolinProp::ShowBox(opts.show_box),
        ];
        props.extend(fill_props!(ViolinProp, opts.fill));
        let s = self.stats_series(
            SeriesKind::Violin,
            &opts.label,
            props,
            samples::violin(&violins, origin, 0.0),
        )?;
        self.accumulate(&xs, &ys, None, None);
        self.apply_fit()?;
        Ok(s)
    }

    /// Line through the points with symmetric vertical error bars.
    pub fn errorbar(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        yerr: &(impl Values + ?Sized),
    ) -> Result<ErrorBar> {
        let e = yerr.as_f64();
        let spec = if e.len() == 1 {
            ErrorSpec::Scalar(e[0])
        } else {
            ErrorSpec::Symmetric(e.to_vec())
        };
        self.errorbar_with(
            x,
            y,
            &ErrorBarOptions {
                yerr: Some(spec),
                ..Default::default()
            },
        )
    }

    /// Error bars with options (x and/or y errors, caps, point style, colour).
    pub fn errorbar_with(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        opts: &ErrorBarOptions,
    ) -> Result<ErrorBar> {
        self.need_2d("errorbar")?;
        let (xv, yv) = (x.as_f64(), y.as_f64());
        if xv.len() != yv.len() {
            return Err(Error::invalid(format!(
                "x has {} values but y has {}",
                xv.len(),
                yv.len()
            )));
        }
        let n = xv.len();
        let nan = f64::NAN;
        let half_cap = opts.capsize.abs() / 2.0;
        let (mut bx, mut by) = (Vec::new(), Vec::new());
        if let Some(spec) = &opts.yerr {
            let (lo, hi) = spec.expand(n, "yerr")?;
            for i in 0..n {
                let (xi, yi) = (xv[i], yv[i]);
                bx.extend([xi, xi, nan]);
                by.extend([yi - lo[i], yi + hi[i], nan]);
                if half_cap > 0.0 {
                    for yc in [yi - lo[i], yi + hi[i]] {
                        bx.extend([xi - half_cap, xi + half_cap, nan]);
                        by.extend([yc, yc, nan]);
                    }
                }
            }
        }
        if let Some(spec) = &opts.xerr {
            let (lo, hi) = spec.expand(n, "xerr")?;
            for i in 0..n {
                let (xi, yi) = (xv[i], yv[i]);
                bx.extend([xi - lo[i], xi + hi[i], nan]);
                by.extend([yi, yi, nan]);
                if half_cap > 0.0 {
                    for xc in [xi - lo[i], xi + hi[i]] {
                        bx.extend([xc, xc, nan]);
                        by.extend([yi - half_cap, yi + half_cap, nan]);
                    }
                }
            }
        }
        let color = match &opts.color {
            Some(c) => c.clone(),
            None => {
                // The slot that the data series gets by itself, for both.
                format!("C{}", lock(&self.state.series).len())
            }
        };
        let data = match opts.style {
            ErrorBarStyle::Line => Some(self.line(xv.as_ref(), yv.as_ref())?),
            ErrorBarStyle::Markers => {
                let s = self.scatter(xv.as_ref(), yv.as_ref())?;
                s.set_marker_size(6.0)?;
                Some(s)
            }
            ErrorBarStyle::None => None,
        };
        if let Some(s) = &data {
            s.set_color(color.as_str())?;
            if !opts.label.is_empty() {
                s.set_label(&opts.label)?;
            }
        }
        let bars = if bx.is_empty() {
            None
        } else {
            let s = self.line(&bx, &by)?;
            s.set_color(color.as_str())?;
            if data.is_none() && !opts.label.is_empty() {
                s.set_label(&opts.label)?;
            }
            Some(s)
        };
        Ok(ErrorBar { data, bars })
    }

    // ─── 3D series ──────────────────────────────────────────────────────

    /// 3D line through `(x[i], y[i], z[i])`.
    pub fn line3d(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        z: &(impl Values + ?Sized),
    ) -> Result<Series> {
        self.xyz_series(SeriesKind::Line3d, x, y, z)
    }

    /// 3D markers at `(x[i], y[i], z[i])`.
    pub fn scatter3d(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        z: &(impl Values + ?Sized),
    ) -> Result<Series> {
        self.xyz_series(SeriesKind::Scatter3d, x, y, z)
    }

    fn xyz_series(
        &self,
        kind: SeriesKind,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        z: &(impl Values + ?Sized),
    ) -> Result<Series> {
        self.need_3d(kind.wire_name())?;
        if x.len() != y.len() || x.len() != z.len() {
            return Err(Error::invalid(format!(
                "x, y and z must have the same length ({}, {}, {})",
                x.len(),
                y.len(),
                z.len()
            )));
        }
        let s = self.add_series(kind, "")?;
        s.set_data_xyz(x, y, z)?;
        Ok(s)
    }

    /// Surface over a grid: `x` has `nx` values, `y` has `ny`, and `z` holds
    /// `ny * nx` heights row by row (`z[r * nx + c]` is the height at
    /// `(x[c], y[r])`). With the `ndarray` feature `z` can be an `(ny, nx)` array.
    pub fn surface(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        z: &(impl Values + ?Sized),
    ) -> Result<Series> {
        let (xg, yg, zv) = (x.as_f64(), y.as_f64(), z.as_f64());
        let (nx, ny) = (xg.len(), yg.len());
        if nx < 2 || ny < 2 || zv.len() != nx * ny {
            return Err(Error::invalid(format!(
                "surface needs x (nx >= 2), y (ny >= 2) and nx * ny = {} heights, got {}",
                nx * ny,
                zv.len()
            )));
        }
        let mut xx = Vec::with_capacity(nx * ny);
        let mut yy = Vec::with_capacity(nx * ny);
        for r in 0..ny {
            for c in 0..nx {
                xx.push(xg[c]);
                yy.push(yg[r]);
            }
        }
        self.surface_mesh(&xx, &yy, zv.as_ref())
    }

    /// Surface from raveled meshgrid arrays (equal length; like
    /// `np.meshgrid(...)` flattened).
    pub fn surface_mesh(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        z: &(impl Values + ?Sized),
    ) -> Result<Series> {
        self.need_3d("surface")?;
        let s = self.add_series(SeriesKind::Surface, "surface")?;
        s.set_data_xyz(x, y, z)?;
        Ok(s)
    }

    // ─── Topics ─────────────────────────────────────────────────────────

    /// Plot a live topic (see [`crate::Publisher`]): the broker feeds a new
    /// series in this axes with every sample published on `name`.
    pub fn subscribe_topic(&self, name: &str) -> Result<Series> {
        let payload = codec::encode_subscribe_topic(
            name,
            self.figure_id(),
            self.index(),
            p::SUBSCRIBE_NEW_SERIES,
        );
        let resp = self.session().request(p::REQ_SUBSCRIBE_TOPIC, &payload)?;
        let idx = codec::decode_subscribe_topic(&resp.payload)?;
        let kind = if self.is_3d() {
            SeriesKind::Line3d
        } else {
            SeriesKind::Line
        };
        let state = Arc::new(SeriesState::new(idx, kind, name));
        *lock(&state.topic) = Some(name.to_string());
        state.has_data.store(true, Ordering::SeqCst);
        lock(&self.state.series).push(state.clone());
        Ok(Series {
            axes: self.clone(),
            state,
        })
    }

    // ─── Limits, labels, scales ─────────────────────────────────────────

    /// Set any of the axes' properties, several in one message:
    /// [`AxesProp`] on a 2D axes, [`Axes3dProp`] on a 3D one; see
    /// [`props`](crate::props).
    ///
    /// Limits set here, or an [`AutoscaleMode`], turn the automatic limits
    /// off like [`Axes::set_xlim`] does ([`Axes::autoscale`] turns them on):
    /// with `XLimits(None)` the window finds them.  On a twin the title, the
    /// x label and the x limits are its host's.
    ///
    /// ```no_run
    /// # use spectra_plot::{props::*, *};
    /// # fn f(ax: &Axes) -> Result<()> {
    /// ax.set([AxesProp::MinorGrid(false), AxesProp::TickLength(8.0)])?;
    /// # Ok(()) }
    /// ```
    pub fn set<P: Into<AnyAxesProp>>(&self, props: impl IntoIterator<Item = P>) -> Result<&Self> {
        self.set_props(props.into_iter().map(Into::into).collect())
    }

    fn set_props(&self, props: Vec<AnyAxesProp>) -> Result<&Self> {
        for p in &props {
            let (name, for_3d) = (p.field().name, matches!(p, AnyAxesProp::Axes3d(_)));
            if for_3d != self.is_3d() {
                let (this, takes) = match self.is_3d() {
                    true => ("3D", "Axes3dProp"),
                    false => ("2D", "AxesProp"),
                };
                return Err(Error::invalid(format!(
                    "{name}: this is a {this} axes, whose properties are those of {takes}"
                )));
            }
        }
        check(props.iter().map(AnyAxesProp::field))?;
        let host = self.twin_host();
        let (hosts, own): (Vec<_>, Vec<_>) = props.into_iter().partition(|p| {
            use AxesProp::{Title, XLimits, Xlabel};
            let shared = matches!(p, AnyAxesProp::Axes2d(Title(_) | Xlabel(_) | XLimits(_)));
            host.is_some() && shared
        });
        let parts = [(host.as_ref().unwrap_or(self), hosts), (self, own)];
        let changes: Vec<_> = parts
            .iter()
            .filter(|(_, props)| !props.is_empty())
            .map(|(ax, props)| {
                let fields = props.iter().map(AnyAxesProp::field);
                (ax.index(), change_fields(PropertyNode::AXES, fields))
            })
            .collect();
        let figure_id = self.figure_id();
        let changes: Vec<_> = changes.iter().map(|(i, c)| (figure_id, *i, c)).collect();
        self.session().set_properties_batch(&changes)?;
        for (ax, props) in &parts {
            ax.follow(props)?;
        }
        Ok(self)
    }

    /// Bring the automatic limits in line with `props`, now set.
    fn follow(&self, props: &[AnyAxesProp]) -> Result<()> {
        use AnyAxesProp::{Axes2d, Axes3d};
        let (mut scaled, mut bars) = (false, false);
        for p in props {
            let mut fit = lock(&self.state.fit);
            match p {
                Axes2d(AxesProp::XLimits(_)) | Axes3d(Axes3dProp::XLimits(_)) => {
                    fit.auto[0] = false
                }
                Axes2d(AxesProp::YLimits(_)) | Axes3d(Axes3dProp::YLimits(_)) => {
                    fit.auto[1] = false
                }
                Axes3d(Axes3dProp::ZLimits(_)) => fit.auto[2] = false,
                Axes2d(AxesProp::AutoscaleMode(_)) => fit.auto = [false; 3],
                Axes2d(AxesProp::Xscale(s)) => (fit.scales[0], scaled) = (*s, true),
                Axes2d(AxesProp::Yscale(s)) => (fit.scales[1], scaled) = (*s, true),
                Axes2d(AxesProp::BarMode(m)) => {
                    bars |= std::mem::replace(&mut *lock(&self.state.bar_mode), *m) != *m;
                }
                _ => {}
            }
        }
        if bars {
            self.refit_bars() // and applies the fit
        } else if scaled {
            self.apply_fit()
        } else {
            Ok(())
        }
    }

    fn set_lim(&self, axis: usize, lo: f64, hi: f64) -> Result<&Self> {
        self.set([limits(self.is_3d(), axis, (lo, hi))])
    }

    /// A second y axis on the right of this axes, sharing its x axis
    /// (matplotlib's `twinx`).
    ///
    /// Series added to the returned axes use its own y limits, ticks, scale
    /// and label (drawn on the right), while x limits, pan and zoom follow
    /// this axes.  Its series join this axes' legend and continue its colour
    /// cycle.  Calling it again returns the same twin; on a twin it returns
    /// that twin.
    pub fn twinx(&self) -> Result<Axes> {
        self.need_2d("twinx")?;
        if self.state.twin_of >= 0 {
            return Ok(self.clone());
        }
        if let Some(t) = lock(&self.state.twin).clone() {
            return Ok(Axes::from_state(self.figure.clone(), t));
        }
        let twin = self
            .figure
            .request_axes(1, 1, 1, false, self.index() as i32)?;
        *lock(&self.state.twin) = Some(twin.state.clone());
        // The twin's x axis is fitted with its host's (and the host's share group).
        let existing = lock(&self.state.share)[0].clone();
        let g = match existing {
            Some(g) => g,
            None => {
                let g = Arc::new(ShareGroup {
                    members: Mutex::new(vec![Arc::downgrade(&self.state)]),
                });
                lock(&self.state.share)[0] = Some(g.clone());
                g
            }
        };
        lock(&g.members).push(Arc::downgrade(&twin.state));
        lock(&twin.state.share)[0] = Some(g);
        self.apply_fit()?;
        Ok(twin)
    }

    /// The host of a twin made by [`Axes::twinx`], if this axes is one.
    fn twin_host(&self) -> Option<Axes> {
        if self.state.twin_of < 0 {
            return None;
        }
        lock(&self.figure.state.axes)
            .iter()
            .find(|a| a.index as i32 == self.state.twin_of)
            .map(|a| Axes::from_state(self.figure.clone(), a.clone()))
    }

    /// Fix the x limits (turns automatic x limits off; see [`Axes::autoscale`]).
    /// On a twin this sets its host's x limits.
    pub fn set_xlim(&self, lo: f64, hi: f64) -> Result<&Self> {
        self.set_lim(0, lo, hi)
    }

    /// Fix the y limits.
    pub fn set_ylim(&self, lo: f64, hi: f64) -> Result<&Self> {
        self.set_lim(1, lo, hi)
    }

    /// Fix the z limits (3D).
    pub fn set_zlim(&self, lo: f64, hi: f64) -> Result<&Self> {
        self.need_3d("set_zlim")?;
        self.set_lim(2, lo, hi)
    }

    /// Turn automatic limits on (fit all data plotted so far, 5% padding) or off.
    pub fn autoscale(&self, enabled: bool) -> Result<&Self> {
        {
            let mut fit = lock(&self.state.fit);
            fit.auto = [enabled; 3];
            fit.sent = [None; 3];
        }
        if enabled {
            self.apply_fit()?;
        }
        Ok(self)
    }

    /// X axis label (on a twin: its host's).
    pub fn set_xlabel(&self, label: &str) -> Result<&Self> {
        self.set([axes_prop!(self, Xlabel, label.into())])
    }

    /// Y axis label.
    pub fn set_ylabel(&self, label: &str) -> Result<&Self> {
        self.set([axes_prop!(self, Ylabel, label.into())])
    }

    /// Title above the axes (on a twin: its host's).
    pub fn set_title(&self, title: &str) -> Result<&Self> {
        self.set([axes_prop!(self, Title, title.into())])
    }

    /// X axis scale.
    pub fn set_xscale(&self, scale: Scale) -> Result<&Self> {
        self.set([AxesProp::Xscale(scale)])
    }

    /// Y axis scale.
    pub fn set_yscale(&self, scale: Scale) -> Result<&Self> {
        self.set([AxesProp::Yscale(scale)])
    }

    /// Show x tick labels as dates/times (x values are Unix epoch seconds, UTC).
    pub fn set_xaxis_datetime(&self, enabled: bool) -> Result<&Self> {
        self.set([AxesProp::XDatetime(enabled)])
    }

    /// Show y tick labels as dates/times.
    pub fn set_yaxis_datetime(&self, enabled: bool) -> Result<&Self> {
        self.set([AxesProp::YDatetime(enabled)])
    }

    /// Show or hide the grid.
    pub fn grid(&self, visible: bool) -> Result<&Self> {
        self.set([axes_prop!(self, Grid, visible)])
    }

    /// Show or hide all that is drawn around the data: grid, border or 3D box,
    /// ticks, axis labels and 3D arrows. The title and the legend stay.
    pub fn show_axes(&self, visible: bool) -> Result<&Self> {
        self.set([axes_prop!(self, AxesVisible, visible)])
    }

    /// Fixed x ticks at `ticks` (inside the limits), labelled with `labels`
    /// (same length) or the formatted values; `Some(&[])` hides the ticks and
    /// `None` goes back to automatic ticks.
    pub fn set_xticks(&self, ticks: Option<&[f64]>, labels: Option<&[&str]>) -> Result<&Self> {
        self.set([AxesProp::Xticks(ticks_of(ticks, labels))])
    }

    /// Fixed y ticks; see [`Axes::set_xticks`].
    pub fn set_yticks(&self, ticks: Option<&[f64]>, labels: Option<&[&str]>) -> Result<&Self> {
        self.set([AxesProp::Yticks(ticks_of(ticks, labels))])
    }

    /// Show or hide a colorbar for the axes' colormapped series.
    pub fn colorbar(&self, visible: bool) -> Result<&Self> {
        self.set([axes_prop!(self, ColorbarVisible, visible)])
    }

    /// Text along the colorbar, e.g. `"Temperature (K)"` (empty removes it).
    pub fn colorbar_label(&self, label: &str) -> Result<&Self> {
        self.set([axes_prop!(self, ColorbarLabel, label.into())])
    }

    /// matplotlib-style name for [`Axes::violin`].
    pub fn violinplot<V: Values>(&self, datasets: &[V]) -> Result<Series> {
        self.violin(datasets)
    }

    /// Show or hide the legend. A figure has one switch for the legends of all
    /// its axes.
    pub fn legend(&self, visible: bool) -> Result<&Self> {
        let figure = self.figure_id();
        let change = doc_state::change(&[FigureProp::LegendVisible(visible)]);
        self.session().set_properties(figure, 0, &change)?;
        Ok(self)
    }

    /// 3D light placement.
    pub fn set_light_mode(&self, mode: LightMode) -> Result<&Self> {
        self.set([Axes3dProp::LightMode(mode)])
    }

    /// 3D fixed light direction: azimuth (degrees from +X towards +Y) and
    /// elevation (degrees above the XY plane).
    pub fn set_light_angles(&self, azimuth: f64, elevation: f64) -> Result<&Self> {
        if !(azimuth.is_finite() && elevation.is_finite()) {
            return Err(Error::invalid("light angles must be finite"));
        }
        // As Axes3D::light_angles(float, float) turns them into a direction.
        let az = (azimuth as f32 as f64).to_radians();
        let el = (elevation as f32 as f64).to_radians();
        let dir = [el.cos() * az.cos(), el.cos() * az.sin(), el.sin()];
        self.set([Axes3dProp::LightDir(Some(dir))])
    }

    /// 3D fog: fade series towards the background with distance, 0 (off) to 1.
    pub fn set_fog(&self, strength: f64) -> Result<&Self> {
        self.set([Axes3dProp::Fog(strength as f32)])
    }

    /// Send several axes settings in one message.
    ///
    /// ```no_run
    /// # use spectra_plot::*;
    /// # fn f(ax: &Axes) -> Result<()> {
    /// ax.batch(|b| {
    ///     b.xlabel("time (s)").ylabel("volts").title("Scope").grid(true).xlim(0.0, 10.0);
    /// })?;
    /// # Ok(()) }
    /// ```
    pub fn batch(&self, build: impl FnOnce(&mut AxesBatch)) -> Result<&Self> {
        let mut b = AxesBatch {
            axes: self.clone(),
            props: Vec::new(),
            legend: None,
        };
        build(&mut b);
        self.set_props(b.props)?;
        match b.legend {
            Some(visible) => self.legend(visible),
            None => Ok(self),
        }
    }

    // ─── Annotations ────────────────────────────────────────────────────

    /// Text with its anchor at data coordinates `(x, y)` (2D axes).
    pub fn text(&self, x: f64, y: f64, text: &str) -> Result<TextAnnotation> {
        self.text_with(x, y, text, &TextOptions::default())
    }

    /// [`Axes::text`] with colour, size, alignment, box, halo and rotation.
    pub fn text_with(
        &self,
        x: f64,
        y: f64,
        text: &str,
        opts: &TextOptions,
    ) -> Result<TextAnnotation> {
        self.add_annotation(x, y, text, opts.clone(), None)
    }

    /// Text centred at `text_at` with an arrow pointing to `target`.
    pub fn annotate(
        &self,
        text: &str,
        target: (f64, f64),
        text_at: (f64, f64),
    ) -> Result<TextAnnotation> {
        self.annotate_with(text, target, text_at, &TextOptions::default())
    }

    /// [`Axes::annotate`] with options (alignment is centred).
    pub fn annotate_with(
        &self,
        text: &str,
        target: (f64, f64),
        text_at: (f64, f64),
        opts: &TextOptions,
    ) -> Result<TextAnnotation> {
        let mut o = opts.clone();
        o.halign = crate::style::HAlign::Center;
        o.valign = crate::style::VAlign::Middle;
        self.add_annotation(text_at.0, text_at.1, text, o, Some(target))
    }

    fn add_annotation(
        &self,
        x: f64,
        y: f64,
        text: &str,
        opts: TextOptions,
        arrow: Option<(f64, f64)>,
    ) -> Result<TextAnnotation> {
        self.need_2d("text annotations")?;
        let mut props = opts.props();
        props.extend([
            AnnotationProp::X(x as f32),
            AnnotationProp::Y(y as f32),
            AnnotationProp::Text(text.into()),
            arrow_to(arrow),
        ]);
        check(props.iter().map(Prop::field))?;
        let mut list = lock(&self.state.annotations);
        let doubles = [beside((x, y)), beside_arrow(arrow)].concat();
        let change = change_with(&props, &doubles);
        let payload = codec::encode_add_annotation(self.figure_id(), self.index(), &change);
        self.session().request(p::REQ_ADD_ANNOTATION, &payload)?;
        let state = Arc::new(Mutex::new(AnnotationState {
            index: list.len() as i64,
            x,
            y,
            text: text.to_string(),
        }));
        list.push(state.clone());
        Ok(TextAnnotation {
            axes: self.clone(),
            state,
        })
    }

    /// Text annotations of this axes.
    pub fn annotations(&self) -> Vec<TextAnnotation> {
        lock(&self.state.annotations)
            .iter()
            .map(|s| TextAnnotation {
                axes: self.clone(),
                state: s.clone(),
            })
            .collect()
    }

    /// Remove every text annotation.
    pub fn clear_annotations(&self) -> Result<&Self> {
        let payload = codec::encode_clear_annotations(self.figure_id(), self.index());
        self.session().request(p::REQ_CLEAR_ANNOTATIONS, &payload)?;
        for a in lock(&self.state.annotations).drain(..) {
            lock(&a).index = -1;
        }
        Ok(self)
    }

    // ─── Removal ────────────────────────────────────────────────────────

    /// Remove every series from this axes (automatic limits start over).
    pub fn clear(&self) -> Result<&Self> {
        let mut idx: Vec<u32> = lock(&self.state.series)
            .iter()
            .map(|s| s.index.load(Ordering::SeqCst))
            .collect();
        idx.sort_unstable_by(|a, b| b.cmp(a));
        for i in idx {
            self.session().request(
                p::REQ_REMOVE_SERIES,
                &codec::encode_remove_series(self.figure_id(), i),
            )?;
            self.on_series_removed(i);
        }
        let mut fit = lock(&self.state.fit);
        fit.bounds = [None; 3];
        fit.pos = [None; 2];
        fit.sticky = [None; 2];
        fit.bars.clear();
        Ok(self)
    }

    /// Mirror the backend after removing figure-wide series `index`: later
    /// series in every axes of the figure shift down by one.
    pub(crate) fn on_series_removed(&self, index: u32) {
        for ax in lock(&self.figure.state.axes).iter() {
            let mut list = lock(&ax.series);
            list.retain(|s| {
                if s.index.load(Ordering::SeqCst) == index {
                    s.removed.store(true, Ordering::SeqCst);
                    false
                } else {
                    true
                }
            });
            for s in list.iter() {
                let i = s.index.load(Ordering::SeqCst);
                if i > index {
                    s.index.store(i - 1, Ordering::SeqCst);
                }
            }
        }
    }

    // ─── Automatic limits ───────────────────────────────────────────────

    fn accumulate(
        &self,
        x: &[f64],
        y: &[f64],
        sticky_x: Option<(f64, f64)>,
        sticky_y: Option<(f64, f64)>,
    ) {
        let mut fit = lock(&self.state.fit);
        for (axis, st) in [(0usize, sticky_x), (1usize, sticky_y)] {
            if let Some((lo, hi)) = st {
                fit.sticky[axis] = Some(merge(fit.sticky[axis], lo, hi));
            }
        }
        let (Some(bx), Some(by)) = (data::finite_bounds(x), data::finite_bounds(y)) else {
            return;
        };
        fit.bounds[0] = Some(merge(fit.bounds[0], bx.0, bx.1));
        fit.bounds[1] = Some(merge(fit.bounds[1], by.0, by.1));
        fit.pos[0] = min_opt(fit.pos[0], bx.2);
        fit.pos[1] = min_opt(fit.pos[1], by.2);
    }

    pub(crate) fn fit_points(&self, x: &[f64], y: &[f64]) -> Result<()> {
        if self.is_3d() {
            return Ok(());
        }
        self.accumulate(x, y, None, None);
        self.apply_fit()
    }

    pub(crate) fn fit_points3(&self, x: &[f64], y: &[f64], z: &[f64]) -> Result<()> {
        let (Some(bx), Some(by), Some(bz)) = (
            data::finite_bounds(x),
            data::finite_bounds(y),
            data::finite_bounds(z),
        ) else {
            return Ok(());
        };
        let (figure_id, index) = (self.state.figure_id, self.state.index);
        let changes = {
            let mut fit = lock(&self.state.fit);
            let mut changes = Vec::new();
            for (axis, b) in [(0usize, bx), (1, by), (2, bz)] {
                let (lo, hi) = merge(fit.bounds[axis], b.0, b.1);
                fit.bounds[axis] = Some((lo, hi));
                let pad = if hi != lo { (hi - lo) * 0.05 } else { 0.5 };
                let lim = (lo - pad, hi + pad);
                if fit.auto[axis] && !fit.follows[axis] && fit.sent[axis] != Some(lim) {
                    fit.sent[axis] = Some(lim);
                    let change = limits_change(true, axis, lim);
                    changes.push((figure_id, index, change));
                }
            }
            changes
        };
        self.send_limits(&changes)
    }

    /// Leave the automatic limits to the window, which fits them to the data
    /// it has: for data of which old points go.
    pub(crate) fn follow_data(&self) -> Result<()> {
        let mut changes = Vec::new();
        for axis in 0..if self.is_3d() { 3 } else { 2 } {
            let targets = match axis {
                2 => vec![self.state.clone()],
                _ => self.state.group(axis),
            };
            for t in &targets {
                let mut fit = lock(&t.fit);
                if fit.auto[axis] && !std::mem::replace(&mut fit.follows[axis], true) {
                    let change = limits_change(t.is_3d, axis, None);
                    changes.push((t.figure_id, t.index, change));
                }
            }
        }
        if changes.is_empty() {
            return Ok(());
        }
        self.send_limits(&changes)
    }

    /// Limits in one message: `changes`, each on `(figure, axes)`, by
    /// property ID.
    fn send_limits(&self, changes: &[(u64, u32, NodeChange)]) -> Result<()> {
        let changes: Vec<_> = changes.iter().map(|(f, i, c)| (*f, *i, c)).collect();
        self.session().set_properties_batch(&changes)?;
        Ok(())
    }

    /// Send automatic x/y limits for this axes and its share groups.
    pub(crate) fn apply_fit(&self) -> Result<()> {
        if self.is_3d() {
            return Ok(());
        }
        let mut changes = Vec::new();
        for axis in [0usize, 1usize] {
            let targets = self.state.group(axis);
            let (mut b, mut pos, mut sticky) = (None, None, None);
            let mut scale = Scale::Linear;
            for t in &targets {
                let f = lock(&t.fit);
                if let Some((lo, hi)) = f.bounds[axis] {
                    b = Some(merge(b, lo, hi));
                }
                pos = min_opt(pos, f.pos[axis]);
                if let Some((lo, hi)) = f.sticky[axis] {
                    sticky = Some(merge(sticky, lo, hi));
                }
                if Arc::ptr_eq(t, &self.state) {
                    scale = f.scales[axis];
                }
            }
            let Some((lo, hi)) = b else { continue };
            let Some(rng) = fit_range(lo, hi, pos, scale) else {
                continue;
            };
            let rng = stick(rng, lo, hi, sticky, scale);
            for t in &targets {
                let mut f = lock(&t.fit);
                if f.auto[axis] && !f.follows[axis] && f.sent[axis] != Some(rng) {
                    f.sent[axis] = Some(rng);
                    let change = limits_change(t.is_3d, axis, rng);
                    changes.push((t.figure_id, t.index, change));
                }
            }
        }
        self.send_limits(&changes)
    }
}

/// Collects axes settings for [`Axes::batch`].
pub struct AxesBatch {
    axes: Axes,
    props: Vec<AnyAxesProp>,
    legend: Option<bool>,
}

impl AxesBatch {
    fn push(&mut self, prop: AnyAxesProp) -> &mut Self {
        self.props.push(prop);
        self
    }
    fn lim(&mut self, axis: usize, lo: f64, hi: f64) -> &mut Self {
        self.push(limits(self.axes.is_3d(), axis, (lo, hi)))
    }
    /// See [`Axes::set_xlim`].
    pub fn xlim(&mut self, lo: f64, hi: f64) -> &mut Self {
        self.lim(0, lo, hi)
    }
    /// See [`Axes::set_ylim`].
    pub fn ylim(&mut self, lo: f64, hi: f64) -> &mut Self {
        self.lim(1, lo, hi)
    }
    /// See [`Axes::set_zlim`].
    pub fn zlim(&mut self, lo: f64, hi: f64) -> &mut Self {
        // A 2D axes has no z limits.
        match self.axes.is_3d() {
            true => self.lim(2, lo, hi),
            false => self,
        }
    }
    /// See [`Axes::set_xlabel`].
    pub fn xlabel(&mut self, s: &str) -> &mut Self {
        self.push(axes_prop!(self.axes, Xlabel, s.into()))
    }
    /// See [`Axes::set_ylabel`].
    pub fn ylabel(&mut self, s: &str) -> &mut Self {
        self.push(axes_prop!(self.axes, Ylabel, s.into()))
    }
    /// See [`Axes::set_title`].
    pub fn title(&mut self, s: &str) -> &mut Self {
        self.push(axes_prop!(self.axes, Title, s.into()))
    }
    /// See [`Axes::grid`].
    pub fn grid(&mut self, visible: bool) -> &mut Self {
        self.push(axes_prop!(self.axes, Grid, visible))
    }
    /// See [`Axes::show_axes`].
    pub fn show_axes(&mut self, visible: bool) -> &mut Self {
        self.push(axes_prop!(self.axes, AxesVisible, visible))
    }
    /// See [`Axes::legend`].
    pub fn legend(&mut self, visible: bool) -> &mut Self {
        self.legend = Some(visible);
        self
    }
}

/// Names of categories, without the character that separated them once.
fn names_of(names: &[&str]) -> Vec<String> {
    names
        .iter()
        .map(|n| n.replace(p::CATEGORY_SEPARATOR, " "))
        .collect()
}

/// Ticks at `positions` (`None`: automatic ones) with `labels`; an empty
/// label is drawn as a space.
fn ticks_of(positions: Option<&[f64]>, labels: Option<&[&str]>) -> Option<Ticks> {
    let label = |l: &&str| match l.replace('\u{1f}', " ") {
        l if l.is_empty() => " ".to_string(),
        l => l,
    };
    positions.map(|positions| Ticks {
        positions: positions.to_vec(),
        labels: labels.unwrap_or_default().iter().map(label).collect(),
    })
}

// ─── Statistics helpers ──────────────────────────────────────────────────────

fn positions_for(n: usize, given: Option<&[f64]>) -> Result<Vec<f64>> {
    match given {
        Some(p) if p.len() != n => Err(Error::invalid(format!(
            "{} positions given for {n} data sets",
            p.len()
        ))),
        Some(p) => Ok(p.to_vec()),
        None => Ok((1..=n).map(|i| i as f64).collect()),
    }
}

struct BoxStats {
    median: f64,
    q1: f64,
    q3: f64,
    whisker_low: f64,
    whisker_high: f64,
    count: usize,
    outliers: Vec<f64>,
}

fn percentile(sorted: &[f64], p: f64) -> f64 {
    let idx = p * (sorted.len() - 1) as f64;
    let (lo, hi) = (idx.floor() as usize, idx.ceil() as usize);
    if lo == hi {
        sorted[lo]
    } else {
        let f = idx - lo as f64;
        sorted[lo] * (1.0 - f) + sorted[hi] * f
    }
}

/// The image series' contour levels. A single value with one channel is a
/// level count: expand it to that many automatic levels over the finite
/// values. Two or more values are sent only when finite and ascending.
/// The RGBA values of pixels with 3 or 4 `channels`.
pub(crate) fn rgba_values(
    v: &[f64],
    cols: usize,
    rows: usize,
    channels: usize,
) -> Result<Vec<f32>> {
    let px = grid_values(v, cols, rows, channels)?;
    let mut rgba = Vec::with_capacity(cols * rows * 4);
    for cell in px.chunks(channels) {
        rgba.extend(cell.iter().map(|v| v.clamp(0.0, 1.0)));
        if channels == 3 {
            rgba.push(1.0);
        }
    }
    Ok(rgba)
}

pub(crate) fn image_levels(levels: Option<&[f32]>, channels: usize, values: &[f32]) -> Vec<f32> {
    match levels {
        Some([count]) if channels == 1 => {
            let fin: Vec<f32> = values.iter().copied().filter(|v| v.is_finite()).collect();
            if fin.is_empty() {
                return Vec::new();
            }
            let lo = fin.iter().copied().fold(f32::INFINITY, f32::min);
            let hi = fin.iter().copied().fold(f32::NEG_INFINITY, f32::max);
            samples::auto_levels(lo, hi, count.clamp(1.0, 256.0) as i32, true)
        }
        Some(ls) if ls.len() > 1 => {
            if ls.iter().all(|v| v.is_finite()) && ls.windows(2).all(|w| w[0] < w[1]) {
                ls.to_vec()
            } else {
                Vec::new()
            }
        }
        _ => Vec::new(),
    }
}

/// Port of `BoxPlotSeries::compute_stats` (src/core/series_stats.cpp).
fn box_stats(values: &[f64]) -> Option<BoxStats> {
    let mut v: Vec<f64> = values.iter().copied().filter(|x| x.is_finite()).collect();
    if v.is_empty() {
        return None;
    }
    v.sort_by(f64::total_cmp);
    let (q1, median, q3) = (
        percentile(&v, 0.25),
        percentile(&v, 0.5),
        percentile(&v, 0.75),
    );
    let iqr = q3 - q1;
    let (lf, hf) = (q1 - 1.5 * iqr, q3 + 1.5 * iqr);
    let whisker_low = v.iter().copied().find(|x| *x >= lf).unwrap_or(v[0]);
    let whisker_high = v
        .iter()
        .rev()
        .copied()
        .find(|x| *x <= hf)
        .unwrap_or(v[v.len() - 1]);
    let outliers = v.iter().copied().filter(|x| *x < lf || *x > hf).collect();
    Some(BoxStats {
        median,
        q1,
        q3,
        whisker_low,
        whisker_high,
        count: v.len(),
        outliers,
    })
}

/// `(lo, hi, per-bin heights)` as the native histogram computes them.
fn histogram_counts(
    values: &[f64],
    bins: usize,
    density: bool,
    cumulative: bool,
) -> (f64, f64, Vec<f64>) {
    let lo = values.iter().copied().fold(f64::INFINITY, f64::min);
    let mut hi = values.iter().copied().fold(f64::NEG_INFINITY, f64::max);
    if lo == hi {
        hi = lo + 1f64.max(lo.abs() * 1e-6);
    }
    let w = (hi - lo) / bins as f64;
    let mut counts = vec![0.0; bins];
    for &v in values {
        let t = (v - lo) / w;
        let i = if t.is_nan() || t >= bins as f64 {
            bins - 1
        } else if t <= 0.0 {
            0
        } else {
            t as usize
        };
        counts[i.min(bins - 1)] += 1.0;
    }
    if cumulative {
        for i in 1..bins {
            counts[i] += counts[i - 1];
        }
    }
    if density {
        let div = if cumulative {
            values.len() as f64
        } else {
            values.len() as f64 * w
        };
        counts.iter_mut().for_each(|c| *c /= div);
    }
    (lo, hi, counts)
}

/// Grid values as f32, checking there are `cols * rows * per_cell` of them.
pub(crate) fn grid_values(
    v: &[f64],
    cols: usize,
    rows: usize,
    per_cell: usize,
) -> Result<Vec<f32>> {
    if cols == 0 || rows == 0 {
        return Err(Error::invalid(
            "a grid needs at least one column and one row",
        ));
    }
    let want = cols
        .checked_mul(rows)
        .and_then(|n| n.checked_mul(per_cell))
        .ok_or_else(|| Error::invalid("grid is too large"))?;
    if v.len() != want {
        return Err(Error::invalid(format!(
            "expected {want} values for a {cols} x {rows} grid, got {}",
            v.len()
        )));
    }
    Ok(v.iter().map(|&x| x as f32).collect())
}

/// Contour node coordinates from the options, checked against the grid.
fn node_coords(
    opts: &ContourOptions,
    cols: usize,
    rows: usize,
) -> Result<Option<(Vec<f64>, Vec<f64>)>> {
    match (&opts.x, &opts.y) {
        (None, None) => Ok(None),
        (Some(x), Some(y)) => {
            if x.len() != cols || y.len() != rows {
                return Err(Error::invalid(format!(
                    "expected {cols} x and {rows} y coordinates, got {} and {}",
                    x.len(),
                    y.len()
                )));
            }
            Ok(Some((x.clone(), y.clone())))
        }
        _ => Err(Error::invalid("give both x and y coordinates, or neither")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fit_range_linear_and_log() {
        assert_eq!(
            fit_range(0.0, 10.0, Some(1.0), Scale::Linear),
            Some((-0.5, 10.5))
        );
        assert_eq!(fit_range(3.0, 3.0, None, Scale::Linear), Some((2.5, 3.5)));
        let (lo, hi) = fit_range(-5.0, 100.0, Some(1.0), Scale::Log).unwrap();
        assert!(lo < 1.0 && lo > 0.0 && hi > 100.0);
        assert_eq!(fit_range(-5.0, -1.0, None, Scale::Log), None);
        assert_eq!(fit_range(0.0, 10.0, None, Scale::Sqrt).unwrap().0, 0.0);
    }

    #[test]
    fn sticky_baseline() {
        let r = stick((-0.5, 10.5), 0.0, 10.0, Some((0.0, 0.0)), Scale::Linear);
        assert_eq!(r, (0.0, 10.5));
    }

    #[test]
    fn stacked_extent() {
        let a = BarRec {
            pos: vec![0.0, 1.0],
            heights: vec![1.0, 2.0],
            bottom: 0.0,
            horizontal: false,
            width: 0.8,
        };
        let b = BarRec {
            pos: vec![0.0, 1.0],
            heights: vec![3.0, -1.0],
            bottom: 0.0,
            horizontal: false,
            width: 0.8,
        };
        let (ext, origins) = bar_extent(&[&a, &b], BarMode::Stacked);
        assert_eq!(ext.iter().copied().fold(f64::MIN, f64::max), 4.0);
        assert_eq!(ext.iter().copied().fold(f64::MAX, f64::min), -1.0);
        assert_eq!(origins, vec![0.0]);
        let (ext, _) = bar_extent(&[&a, &b], BarMode::Grouped);
        assert_eq!(ext.iter().copied().fold(f64::MIN, f64::max), 3.0);
    }

    #[test]
    fn box_stats_match_core() {
        let s = box_stats(&[1.0, 2.0, 3.0, 4.0, 100.0]).unwrap();
        assert_eq!(s.median, 3.0);
        assert_eq!(s.q1, 2.0);
        assert_eq!(s.q3, 4.0);
        assert_eq!(s.whisker_high, 4.0);
        assert_eq!(s.outliers, vec![100.0]);
        assert_eq!(s.count, 5);
        assert!(box_stats(&[f64::NAN]).is_none());
    }

    #[test]
    fn histogram_counts_cover_all_values() {
        let (lo, hi, c) = histogram_counts(&[0.0, 1.0, 1.0, 2.0], 2, false, false);
        assert_eq!((lo, hi), (0.0, 2.0));
        assert_eq!(c, vec![1.0, 3.0]);
        let (_, _, c) = histogram_counts(&[0.0, 1.0, 1.0, 2.0], 2, false, true);
        assert_eq!(c, vec![1.0, 4.0]);
    }

    #[test]
    fn error_spec_expand() {
        let (l, h) = ErrorSpec::Scalar(-0.5).expand(2, "yerr").unwrap();
        assert_eq!((l, h), (vec![0.5, 0.5], vec![0.5, 0.5]));
        assert!(ErrorSpec::Symmetric(vec![1.0]).expand(2, "yerr").is_err());
    }
}
