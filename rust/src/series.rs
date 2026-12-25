//! Series: one plotted data set (line, scatter, bars, surface, ...).

use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};

use crate::axes::{grid_values, image_levels, rgba_values, Axes};
use crate::codec;
use crate::color::{Color, ColorSpec, IntoColor};
use crate::data::{self, Values};
use crate::doc_state::change_fields;
use crate::error::{Error, Result};
use crate::generated::fb::PropertyNode;
use crate::props::{
    builtin_colormap, check, AnySeriesProp, Colormap, ContourProp, ImageProp, Line3dProp, LineProp,
    Scatter3dProp, ScatterProp, SeriesProp, SurfaceProp,
};
use crate::protocol as p;
use crate::samples;
use crate::session::lock;
use crate::style::{DenseMode, DrawStyle, Format, LineStyle, Marker};

/// What kind of series this is (the backend's series type).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum SeriesKind {
    /// Connected 2D line.
    Line,
    /// 2D markers.
    Scatter,
    /// Bars (vertical or horizontal).
    Bar,
    /// Histogram (bins computed by the renderer).
    Histogram,
    /// Filled band between two curves.
    Band,
    /// Stems with heads.
    Stem,
    /// Box-and-whisker plot.
    Box,
    /// Violin plot.
    Violin,
    /// 3D line.
    Line3d,
    /// 3D markers.
    Scatter3d,
    /// 3D surface.
    Surface,
    /// Grid drawn as an image: imshow, heatmap or filled contours.
    Image,
    /// Contour lines of a grid.
    Contour,
}

/// `props` of the table of `$s`'s type, when that is one with a colormap (the
/// other types have none: no properties).
macro_rules! colormap_props {
    ($s:expr, $($name:ident($value:expr)),+) => {
        match $s.kind() {
            SeriesKind::Scatter => vec![$(ScatterProp::$name($value).into()),+],
            SeriesKind::Scatter3d => vec![$(Scatter3dProp::$name($value).into()),+],
            SeriesKind::Surface => vec![$(SurfaceProp::$name($value).into()),+],
            SeriesKind::Image => vec![$(ImageProp::$name($value).into()),+],
            SeriesKind::Contour => vec![$(ContourProp::$name($value).into()),+],
            _ => Vec::<AnySeriesProp>::new(),
        }
    };
}

impl SeriesKind {
    /// Backend series type name.
    pub fn wire_name(self) -> &'static str {
        match self {
            SeriesKind::Line => "line",
            SeriesKind::Scatter => "scatter",
            SeriesKind::Bar => "bar",
            SeriesKind::Histogram => "histogram",
            SeriesKind::Band => "band",
            SeriesKind::Stem => "stem",
            SeriesKind::Box => "box",
            SeriesKind::Violin => "violin",
            SeriesKind::Line3d => "line3d",
            SeriesKind::Scatter3d => "scatter3d",
            SeriesKind::Surface => "surface",
            SeriesKind::Image => "image",
            SeriesKind::Contour => "contour",
        }
    }

    /// Whether the series lives in a 3D axes.
    pub fn is_3d(self) -> bool {
        matches!(
            self,
            SeriesKind::Line3d | SeriesKind::Scatter3d | SeriesKind::Surface
        )
    }

    /// Whether the data is a structured statistics payload (not x/y points).
    pub fn is_statistical(self) -> bool {
        matches!(
            self,
            SeriesKind::Bar
                | SeriesKind::Histogram
                | SeriesKind::Band
                | SeriesKind::Stem
                | SeriesKind::Box
                | SeriesKind::Violin
                | SeriesKind::Image
                | SeriesKind::Contour
        )
    }
}

/// Split `len` bytes into pieces of at most `chunk` bytes, as `(start, end)`
/// byte ranges; never empty (a zero-length buffer is one empty range).
fn chunks(len: usize, chunk: usize) -> Vec<(usize, usize)> {
    let n = len.div_ceil(chunk).max(1);
    (0..n)
        .map(|i| (i * chunk, ((i + 1) * chunk).min(len)))
        .collect()
}

/// `values` as offsets from `origin` (the `interleave` shift, uninterleaved).
fn shifted(values: &[f64], origin: f64) -> Vec<f64> {
    values.iter().map(|&v| v - origin).collect()
}

/// The distinct `values` ascending; one that is at most `tolerance` above the
/// value before it is dropped.
fn grid_lines(values: &[f64], tolerance: f64) -> Vec<f64> {
    let mut sorted = values.to_vec();
    sorted.sort_by(f64::total_cmp);
    let mut out: Vec<f64> = Vec::new();
    for (k, &v) in sorted.iter().enumerate() {
        if k == 0 || v - sorted[k - 1] > tolerance {
            out.push(v);
        }
    }
    out
}

/// A raveled meshgrid (all x, all y, row-major z — the `surface_mesh` form)
/// as the grids `samples::surface` sends: the distinct x values ascending
/// (`cols`), the distinct y values ascending (`rows`), and z row-major, NaN in
/// a cell without a point. Where they give more cells than there are points,
/// values that differ by a rounding error (1e-9 of the span) are one. Points
/// that fill less than half of the cells are no grid.
fn surface_grid(x: &[f64], y: &[f64], z: &[f64]) -> Result<(Vec<f64>, Vec<f64>, Vec<f64>)> {
    let (mut ux, mut uy) = (grid_lines(x, 0.0), grid_lines(y, 0.0));
    if ux.len() * uy.len() > z.len() {
        ux = grid_lines(x, 1e-9 * (ux[ux.len() - 1] - ux[0]));
        uy = grid_lines(y, 1e-9 * (uy[uy.len() - 1] - uy[0]));
    }
    let (ncols, nrows) = (ux.len(), uy.len());
    if ncols * nrows > 1 && ncols * nrows >= 2 * z.len() {
        return Err(Error::invalid(format!(
            "a surface needs points on a grid of x columns and y rows; these {} have {ncols} \
             different x and {nrows} different y values (scatter3d takes loose points)",
            z.len()
        )));
    }
    let mut zg = vec![f64::NAN; nrows * ncols];
    for k in 0..z.len() {
        let ci = ux.partition_point(|&v| v <= x[k]).saturating_sub(1);
        let ri = uy.partition_point(|&v| v <= y[k]).saturating_sub(1);
        zg[ri * ncols + ci] = z[k];
    }
    Ok((ux, uy, zg))
}

/// The grid of an image or contour series, for [`Series::set_grid`].
pub(crate) struct Grid {
    pub cols: usize,
    pub rows: usize,
    /// Values per cell: 1, or 4 (RGBA).
    pub channels: usize,
    /// Node coordinates of contour lines, relative to `origin`.
    pub coords: Option<(Vec<f32>, Vec<f32>)>,
    pub origin: (f64, f64),
    /// Filled contours with about this many levels over the range of the data.
    pub level_count: Option<f32>,
}

pub(crate) struct SeriesState {
    /// Figure-wide index; shifts down when an earlier series is removed.
    pub index: AtomicU32,
    pub kind: SeriesKind,
    pub label: Mutex<String>,
    /// Double-precision (x, y) origin; values are sent as offsets from it.
    pub origin: Mutex<(f64, f64)>,
    /// The per-point colour values `set_color_values` last sent, for the next
    /// `set_data` whose point count matches (cleared with empty values).
    pub colors: Mutex<Option<Vec<f32>>>,
    pub has_data: AtomicBool,
    /// `set_max_points()`; 0: no limit.
    pub max_points: AtomicU32,
    pub removed: AtomicBool,
    pub topic: Mutex<Option<String>>,
    pub grid: Mutex<Option<Grid>>,
}

impl SeriesState {
    pub fn new(index: u32, kind: SeriesKind, label: &str) -> Self {
        SeriesState {
            index: AtomicU32::new(index),
            kind,
            label: Mutex::new(label.to_string()),
            origin: Mutex::new((0.0, 0.0)),
            colors: Mutex::new(None),
            has_data: AtomicBool::new(false),
            max_points: AtomicU32::new(0),
            removed: AtomicBool::new(false),
            topic: Mutex::new(None),
            grid: Mutex::new(None),
        }
    }
}

/// A data series in an axes. Cheap to clone; clones refer to the same series.
///
/// Setters return `Result<&Self>` so they chain:
///
/// ```no_run
/// # use spectra_plot::*;
/// # fn f(ax: &Axes) -> Result<()> {
/// ax.line(&[0.0, 1.0, 2.0], &[1.0, 3.0, 2.0])?
///     .set_label("measured")?
///     .set_color("tab:orange")?
///     .set_line_width(2.5)?;
/// # Ok(()) }
/// ```
#[derive(Clone)]
pub struct Series {
    pub(crate) axes: Axes,
    pub(crate) state: Arc<SeriesState>,
}

impl std::fmt::Debug for Series {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Series")
            .field("figure_id", &self.axes.figure_id())
            .field("index", &self.index())
            .field("kind", &self.kind())
            .field("label", &self.label())
            .finish()
    }
}

impl PartialEq for Series {
    fn eq(&self, other: &Self) -> bool {
        Arc::ptr_eq(&self.state, &other.state)
    }
}

impl Series {
    /// Figure-wide series index used by the backend.
    pub fn index(&self) -> u32 {
        self.state.index.load(Ordering::SeqCst)
    }

    /// The series type.
    pub fn kind(&self) -> SeriesKind {
        self.state.kind
    }

    /// Legend label.
    pub fn label(&self) -> String {
        lock(&self.state.label).clone()
    }

    /// The axes holding this series.
    pub fn axes(&self) -> &Axes {
        &self.axes
    }

    fn check_alive(&self) -> Result<()> {
        if self.state.removed.load(Ordering::SeqCst) {
            Err(Error::invalid("this series was removed"))
        } else {
            Ok(())
        }
    }

    /// Set any of the series' properties, several in one message: those every
    /// series has ([`SeriesProp`]) or those of its type ([`LineProp`], ...);
    /// see [`props`](crate::props).
    ///
    /// ```no_run
    /// # use spectra_plot::{props::*, *};
    /// # fn f(line: &Series) -> Result<()> {
    /// line.set([LineProp::Width(3.0)])?.set([SeriesProp::ShowInLegend(false)])?;
    /// # Ok(()) }
    /// ```
    pub fn set<P: Into<AnySeriesProp>>(&self, props: impl IntoIterator<Item = P>) -> Result<&Self> {
        self.set_props(props.into_iter().map(Into::into).collect())
    }

    pub(crate) fn set_props(&self, props: Vec<AnySeriesProp>) -> Result<&Self> {
        self.check_alive()?;
        for p in &props {
            if let Some(kind) = p.kind().filter(|k| *k != self.kind()) {
                return Err(Error::invalid(format!(
                    "{}: a property of {} series, and this is a {}",
                    p.field().name,
                    kind.wire_name(),
                    self.kind().wire_name()
                )));
            }
        }
        check(props.iter().map(AnySeriesProp::field))?;
        // What every series has is one table, what its type adds another.
        let (own, common): (Vec<_>, Vec<_>) = props.iter().partition(|p| p.kind().is_some());
        let changes: Vec<_> = [
            (PropertyNode::SERIES, common),
            (PropertyNode::SERIES_KIND, own),
        ]
        .into_iter()
        .filter(|(_, props)| !props.is_empty())
        .map(|(node, props)| change_fields(node, props.into_iter().map(AnySeriesProp::field)))
        .collect();
        let (figure_id, index) = (self.axes.figure_id(), self.index());
        let changes: Vec<_> = changes.iter().map(|c| (figure_id, index, c)).collect();
        self.axes.session().set_properties_batch(&changes)?;
        for p in props {
            if let AnySeriesProp::Series(SeriesProp::Label(label)) = p {
                *lock(&self.state.label) = label;
            }
        }
        Ok(self)
    }

    // ─── Data ───────────────────────────────────────────────────────────

    /// Replace the x/y data of a 2D line or scatter series.
    ///
    /// The values keep their double precision; those too large for `f32` (e.g.
    /// Unix timestamps) are sent as offsets from an origin that the backend
    /// keeps.
    pub fn set_data(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
    ) -> Result<&Self> {
        let (x, y) = (x.as_f64(), y.as_f64());
        self.set_data_f64(&x, &y)?;
        self.axes.fit_points(&x, &y)?;
        Ok(self)
    }

    pub(crate) fn set_data_f64(&self, x: &[f64], y: &[f64]) -> Result<()> {
        self.check_alive()?;
        let kind = self.kind();
        if kind.is_3d() || kind.is_statistical() {
            return Err(Error::invalid(format!(
                "set_data(x, y) is for line and scatter series; use the {} series' own call",
                kind.wire_name()
            )));
        }
        if x.len() != y.len() {
            return Err(Error::invalid(format!(
                "x and y must have the same length ({} vs {})",
                x.len(),
                y.len()
            )));
        }
        let origin = (data::choose_data_origin(x), data::choose_data_origin(y));
        let (xs, ys) = (shifted(x, origin.0), shifted(y, origin.1));
        let colors = {
            let cached = lock(&self.state.colors);
            match cached.as_ref() {
                Some(c) if c.len() == x.len() => Some(c.clone()),
                _ => None,
            }
        };
        let buf = match kind {
            SeriesKind::Scatter => {
                samples::scatter(&xs, &ys, colors.as_deref(), origin.0, origin.1)
            }
            _ => samples::line(&xs, &ys, origin.0, origin.1),
        };
        self.set_samples(&buf)?;
        *lock(&self.state.origin) = origin;
        self.state.has_data.store(!x.is_empty(), Ordering::SeqCst);
        Ok(())
    }

    /// Replace the values of an image, heatmap or contour series in place, for
    /// video or a live map: row after row, in as many columns and rows as
    /// before. An RGB(A) image takes 3 or 4 values per pixel.
    pub fn set_grid(&self, values: &(impl Values + ?Sized)) -> Result<&Self> {
        self.check_alive()?;
        let grid = lock(&self.state.grid);
        let Some(g) = grid.as_ref() else {
            return Err(Error::invalid(format!(
                "set_grid is for image and contour series, not {}",
                self.kind().wire_name()
            )));
        };
        let v = values.as_f64();
        let v = if g.channels == 4 {
            let channels = if v.len() == g.cols * g.rows * 3 { 3 } else { 4 };
            rgba_values(&v, g.cols, g.rows, channels)?
        } else {
            grid_values(&v, g.cols, g.rows, 1)?
        };
        let (cols, rows) = (g.cols as u32, g.rows as u32);
        let buf = match self.kind() {
            SeriesKind::Contour => {
                let coords = g.coords.as_ref();
                let coords = coords.map(|(xs, ys)| (xs.as_slice(), ys.as_slice()));
                samples::contour(cols, rows, &v, coords, g.origin.0, g.origin.1)
            }
            _ => {
                if let Some(count) = g.level_count {
                    let levels = image_levels(Some(&[count]), g.channels, &v);
                    self.set([ImageProp::Levels(levels)])?;
                }
                samples::image(cols, rows, g.channels as u8, &v, 0.0, 0.0)
            }
        };
        self.set_samples(&buf)?;
        Ok(self)
    }

    /// Send one finished `SeriesData` buffer ([`samples`]), chunked when it
    /// exceeds the protocol limit.
    pub(crate) fn set_samples(&self, buf: &[u8]) -> Result<()> {
        let session = self.axes.session();
        let fid = self.axes.figure_id();
        let idx = self.index();
        let total = buf.len() as u64;
        let plan = chunks(buf.len(), p::CHUNK_SIZE);
        let count = plan.len() as u32;
        for (i, (a, b)) in plan.into_iter().enumerate() {
            let payload = codec::encode_set_samples(fid, idx, &buf[a..b], i as u32, count, total);
            session.request(p::REQ_SET_SAMPLES, &payload)?;
        }
        Ok(())
    }

    /// Append x/y points to a 2D line or scatter series (streaming).
    ///
    /// Automatic axis limits grow to include the new points.
    pub fn append(&self, x: &(impl Values + ?Sized), y: &(impl Values + ?Sized)) -> Result<&Self> {
        self.check_alive()?;
        let kind = self.kind();
        if kind.is_3d() || kind.is_statistical() {
            return Err(Error::invalid(format!(
                "append(x, y) is not supported for {} series",
                kind.wire_name()
            )));
        }
        let (x, y) = (x.as_f64(), y.as_f64());
        if x.len() != y.len() {
            return Err(Error::invalid(format!(
                "x and y must have the same length ({} vs {})",
                x.len(),
                y.len()
            )));
        }
        if x.is_empty() {
            return Ok(self);
        }
        if !self.state.has_data.load(Ordering::SeqCst) {
            let origin = (
                data::choose_stream_origin(x[0]),
                data::choose_stream_origin(y[0]),
            );
            if origin != (0.0, 0.0) {
                // The series starts empty: tell the backend the origin with
                // one empty-sample buffer of the series' type.
                let buf = match kind {
                    SeriesKind::Scatter => samples::scatter(&[], &[], None, origin.0, origin.1),
                    _ => samples::line(&[], &[], origin.0, origin.1),
                };
                self.set_samples(&buf)?;
            }
            *lock(&self.state.origin) = origin;
            self.state.has_data.store(true, Ordering::SeqCst);
        }
        let origin = *lock(&self.state.origin);
        let flat = data::interleave(&[(&x, origin.0), (&y, origin.1)]);
        if self.append_flat(&flat)? {
            self.axes.follow_data()?;
        } else {
            self.axes.fit_points(&x, &y)?;
        }
        Ok(self)
    }

    /// Append interleaved points; true when old ones may have gone.
    fn append_flat(&self, flat: &[f64]) -> Result<bool> {
        let max_points = self.state.max_points.load(Ordering::SeqCst);
        self.axes.session().request(
            p::REQ_APPEND_DATA,
            &codec::encode_append_data(self.axes.figure_id(), self.index(), flat, max_points),
        )?;
        Ok(max_points > 0)
    }

    /// Keep only the newest `max_points` points while [`Series::append`] and
    /// [`Series::append_xyz`] stream into the series, so that a stream that
    /// runs for hours needs no more and more memory. `None` keeps all.
    ///
    /// Automatic axis limits then follow the points that are kept.
    pub fn set_max_points(&self, max_points: impl Into<Option<u32>>) -> Result<&Self> {
        let max_points = max_points.into();
        if max_points == Some(0) {
            return Err(Error::invalid("max_points must be at least 1, or None"));
        }
        self.state
            .max_points
            .store(max_points.unwrap_or(0), Ordering::SeqCst);
        Ok(self)
    }

    /// Replace the x/y/z data of a 3D line or scatter series.
    pub fn set_data_xyz(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        z: &(impl Values + ?Sized),
    ) -> Result<&Self> {
        self.check_alive()?;
        if !self.kind().is_3d() {
            return Err(Error::invalid("set_data_xyz is for 3D series"));
        }
        let (x, y, z) = (x.as_f64(), y.as_f64(), z.as_f64());
        if x.len() != y.len() || x.len() != z.len() {
            return Err(Error::invalid(format!(
                "x, y and z must have the same length ({}, {}, {})",
                x.len(),
                y.len(),
                z.len()
            )));
        }
        let buf = match self.kind() {
            SeriesKind::Scatter3d => samples::scatter3d(&x, &y, &z, 0.0, 0.0),
            SeriesKind::Surface => {
                let (ux, uy, zg) = surface_grid(&x, &y, &z)?;
                samples::surface(&ux, &uy, &zg, 0.0, 0.0)
            }
            _ => samples::line3d(&x, &y, &z, 0.0, 0.0),
        };
        self.set_samples(&buf)?;
        self.state.has_data.store(!x.is_empty(), Ordering::SeqCst);
        self.axes.fit_points3(&x, &y, &z)?;
        Ok(self)
    }

    /// Append x/y/z points to a 3D line or scatter series.
    pub fn append_xyz(
        &self,
        x: &(impl Values + ?Sized),
        y: &(impl Values + ?Sized),
        z: &(impl Values + ?Sized),
    ) -> Result<&Self> {
        self.check_alive()?;
        if !matches!(self.kind(), SeriesKind::Line3d | SeriesKind::Scatter3d) {
            return Err(Error::invalid(
                "append_xyz is for 3D line and scatter series",
            ));
        }
        let (x, y, z) = (x.as_f64(), y.as_f64(), z.as_f64());
        if x.len() != y.len() || x.len() != z.len() {
            return Err(Error::invalid("x, y and z must have the same length"));
        }
        let flat = data::interleave(&[(&x, 0.0), (&y, 0.0), (&z, 0.0)]);
        let rolling = self.append_flat(&flat)?;
        self.state.has_data.store(true, Ordering::SeqCst);
        if rolling {
            self.axes.follow_data()?;
        } else {
            self.axes.fit_points3(&x, &y, &z)?;
        }
        Ok(self)
    }

    // ─── Appearance ─────────────────────────────────────────────────────

    /// Set the legend label.
    pub fn set_label(&self, label: &str) -> Result<&Self> {
        self.set([SeriesProp::Label(label.into())])
    }

    /// Colour the series: a name (`"r"`, `"steelblue"`, `"#ff8800"`, `"C2"`,
    /// `"tab:blue"`), a [`Color`], a [`ColorSpec`] or an RGB(A) tuple/array.
    ///
    /// Letters and `"C<n>"` palette slots follow the window's theme.
    pub fn set_color(&self, color: impl IntoColor) -> Result<&Self> {
        self.set([SeriesProp::Color(color.into_color_spec()?)])
    }

    /// Colour from RGBA components in `0.0..=1.0`.
    pub fn set_color_rgba(&self, r: f32, g: f32, b: f32, a: f32) -> Result<&Self> {
        self.set_color(Color::rgba(r, g, b, a))
    }

    /// Line width in pixels.
    pub fn set_line_width(&self, width: f32) -> Result<&Self> {
        if !(width >= 0.0 && width.is_finite()) {
            return Err(Error::invalid("line width must be >= 0"));
        }
        self.set_props(match self.kind() {
            SeriesKind::Line => vec![LineProp::Width(width).into()],
            SeriesKind::Line3d => vec![Line3dProp::Width(width).into()],
            kind => {
                return Err(Error::invalid(format!(
                    "a {} series has no line width",
                    kind.wire_name()
                )))
            }
        })
    }

    /// Marker size in pixels.
    pub fn set_marker_size(&self, size: f32) -> Result<&Self> {
        if !(size >= 0.0 && size.is_finite()) {
            return Err(Error::invalid("marker size must be >= 0"));
        }
        // A scatter's point size is its own table's; other types have a marker size.
        self.set_props(vec![match self.kind() {
            SeriesKind::Scatter => ScatterProp::Size(size).into(),
            SeriesKind::Scatter3d => Scatter3dProp::Size(size).into(),
            _ => SeriesProp::MarkerSize(size).into(),
        }])
    }

    /// Line dash style.
    pub fn set_line_style(&self, style: LineStyle) -> Result<&Self> {
        self.set([SeriesProp::LineStyle(style)])
    }

    /// Marker shape.
    pub fn set_marker(&self, marker: Marker) -> Result<&Self> {
        self.set([SeriesProp::MarkerStyle(marker)])
    }

    /// Apply a MATLAB / matplotlib format string such as `"r--o"` or `"g^"`.
    pub fn set_format(&self, fmt: &str) -> Result<&Self> {
        let f = Format::parse(fmt)?;
        self.apply_format(&f)
    }

    pub(crate) fn apply_format(&self, f: &Format) -> Result<&Self> {
        let given = [
            f.color.map(|c| SeriesProp::Color(ColorSpec::Letter(c))),
            f.line.map(SeriesProp::LineStyle),
            f.marker.map(SeriesProp::MarkerStyle),
        ];
        self.set(given.into_iter().flatten())
    }

    /// How a line connects its points (steps), line series only.
    pub fn set_draw_style(&self, style: DrawStyle) -> Result<&Self> {
        self.set([LineProp::DrawStyle(style)])
    }

    /// How a line with far more points than pixels is drawn, line series only.
    pub fn set_dense_mode(&self, mode: DenseMode) -> Result<&Self> {
        self.set([LineProp::DenseMode(mode)])
    }

    /// Show or hide the series.
    pub fn set_visible(&self, visible: bool) -> Result<&Self> {
        self.set([SeriesProp::Visible(visible)])
    }

    /// Overall opacity, `0.0..=1.0`.
    pub fn set_opacity(&self, opacity: f32) -> Result<&Self> {
        if !(0.0..=1.0).contains(&opacity) {
            return Err(Error::invalid("opacity must be in [0, 1]"));
        }
        self.set([SeriesProp::Opacity(opacity)])
    }

    /// 3D scatter / line: fade parts farther from the camera (on by default for 3D scatter).
    pub fn set_depth_shade(&self, enabled: bool) -> Result<&Self> {
        self.set_props(match self.kind() {
            SeriesKind::Line3d => vec![Line3dProp::DepthShade(enabled).into()],
            SeriesKind::Scatter3d => vec![Scatter3dProp::DepthShade(enabled).into()],
            _ => vec![],
        })
    }

    /// Surface: draw the grid edge lines over the faces, optionally in `color`.
    pub fn set_show_edges(&self, enabled: bool, color: Option<Color>) -> Result<&Self> {
        let mut props = vec![SurfaceProp::ShowEdges(enabled)];
        if let Some(c) = color {
            let c = c.into_color_spec()?.to_color();
            props.push(SurfaceProp::EdgeColor(Some(c)));
        }
        self.set_surface(props)
    }

    /// Set `props` on a surface; other types have none of them.
    fn set_surface(&self, props: Vec<SurfaceProp>) -> Result<&Self> {
        let is_surface = self.kind() == SeriesKind::Surface;
        self.set(props.into_iter().filter(|_| is_surface))
    }

    /// Surface: project `levels` contour lines onto the floor of the 3D box (MATLAB `surfc`).
    pub fn set_contour_projection(&self, enabled: bool, levels: u32) -> Result<&Self> {
        if enabled && levels < 1 {
            return Err(Error::invalid("levels must be at least 1"));
        }
        let mut props = vec![SurfaceProp::ContourProjection(enabled)];
        if enabled {
            props.push(SurfaceProp::ContourLevels(levels.min(1000) as i32));
        }
        self.set_surface(props)
    }

    /// Surface, image, contour or colormapped scatter: colour by value through a named
    /// colormap (`"viridis"`, `"plasma"`, `"turbo"`, `"RdBu"`, ...; `"_r"`
    /// reverses; `"none"` turns colormapping off).
    pub fn set_colormap(&self, name: &str) -> Result<&Self> {
        if name.trim().is_empty() {
            return Err(Error::invalid("colormap name must not be empty"));
        }
        let (kind, reversed) = builtin_colormap(name)
            .ok_or_else(|| Error::invalid(format!("unknown colormap {name:?}")))?;
        self.set_colormap_source(Colormap::Builtin(kind), reversed)
    }

    fn set_colormap_source(&self, colors: Colormap, reversed: bool) -> Result<&Self> {
        self.set_props(colormap_props!(
            self,
            Colormap(colors),
            ColormapReversed(reversed)
        ))
    }

    /// Colormap from 1 to 256 colours spread evenly over the value range.
    pub fn set_colormap_colors<C: IntoColor + Clone>(&self, colors: &[C]) -> Result<&Self> {
        if colors.is_empty() || colors.len() > 256 {
            return Err(Error::invalid(
                "a colour list colormap needs 1 to 256 colours",
            ));
        }
        let mut list = Vec::with_capacity(colors.len());
        for c in colors {
            list.push(c.clone().into_color_spec()?.to_color());
        }
        self.set_colormap_source(Colormap::Colors(list), false)
    }

    /// Scatter (2D / 3D): one value per point, coloured through the series
    /// colormap (see [`Series::set_colormap`]); an empty slice clears them.
    pub fn set_color_values(&self, values: &[f64]) -> Result<&Self> {
        let data: Vec<f32> = values.iter().map(|&v| v as f32).collect();
        let session = self.axes.session();
        // Colour values are samples beside the document, not a property.
        self.check_alive()?;
        let payload = codec::encode_set_color_values(self.axes.figure_id(), self.index(), &data);
        session.request(p::REQ_SET_COLOR_VALUES, &payload)?;
        // Kept for the next set_data of the same point count (empty clears).
        *lock(&self.state.colors) = (!data.is_empty()).then(|| data.clone());
        Ok(self)
    }

    /// Values mapped onto the ends of the colormap (`None` = the data range).
    pub fn set_colormap_range(&self, range: Option<(f64, f64)>) -> Result<&Self> {
        if let Some((lo, hi)) = range {
            if !(lo.is_finite() && hi.is_finite() && lo < hi) {
                return Err(Error::invalid("colormap range needs finite vmin < vmax"));
            }
        }
        let range = range.map(|(lo, hi)| (lo as f32, hi as f32));
        self.set_props(colormap_props!(self, ColormapRange(range)))
    }

    /// Remove the series from its axes.
    pub fn remove(&self) -> Result<()> {
        self.check_alive()?;
        let idx = self.index();
        self.axes.session().request(
            p::REQ_REMOVE_SERIES,
            &codec::encode_remove_series(self.axes.figure_id(), idx),
        )?;
        self.axes.on_series_removed(idx);
        Ok(())
    }

    /// The topic this series is subscribed to, if any (see [`Axes::subscribe_topic`]).
    pub fn topic(&self) -> Option<String> {
        lock(&self.state.topic).clone()
    }

    /// Stop feeding this series from its topic (the data drawn so far stays).
    pub fn unsubscribe_topic(&self) -> Result<&Self> {
        self.check_alive()?;
        if lock(&self.state.topic).is_none() {
            return Err(Error::invalid("this series is not subscribed to a topic"));
        }
        self.axes.session().request(
            p::REQ_UNSUBSCRIBE_TOPIC,
            &codec::encode_unsubscribe_topic(
                self.axes.figure_id(),
                self.axes.index(),
                self.index(),
            ),
        )?;
        *lock(&self.state.topic) = None;
        Ok(self)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn chunks_split_the_buffer() {
        assert_eq!(chunks(10, 4), vec![(0, 4), (4, 8), (8, 10)]);
        assert_eq!(chunks(8, 4), vec![(0, 4), (4, 8)]);
        assert_eq!(chunks(3, 4), vec![(0, 3)]);
        assert_eq!(chunks(0, 4), vec![(0, 0)]);
    }

    #[test]
    fn surface_grid_from_a_meshgrid() {
        // 3 rows (y) x 4 cols (x), raveled row by row, points in any order.
        let xg = [0.0f64, 1.0, 2.0, 3.0];
        let yg = [10.0f64, 20.0, 30.0];
        let mut x = Vec::new();
        let mut y = Vec::new();
        let mut z = Vec::new();
        for (r, &yr) in yg.iter().enumerate() {
            for (c, &xc) in xg.iter().enumerate() {
                x.push(xc);
                y.push(yr);
                z.push((r * 4 + c) as f64 + 1.0);
            }
        }
        let order = [5, 0, 11, 2, 7, 1, 9, 3, 8, 4, 10, 6];
        let (x, y, z) = (
            order.iter().map(|&k| x[k]).collect::<Vec<_>>(),
            order.iter().map(|&k| y[k]).collect::<Vec<_>>(),
            order.iter().map(|&k| z[k]).collect::<Vec<_>>(),
        );
        let (ux, uy, zg) = surface_grid(&x, &y, &z).unwrap();
        assert_eq!(ux, xg);
        assert_eq!(uy, yg);
        assert_eq!(zg, (1..=12).map(|v| v as f64).collect::<Vec<_>>());
    }

    #[test]
    fn surface_grid_keeps_fine_lines_and_leaves_holes() {
        // Lines 1e-9 apart stay apart; 0.1 + 0.2 and 0.3 are one line.
        let (ux, uy, zg) = surface_grid(
            &[0.0, 1e-9, 0.0, 1e-9],
            &[0.0, 0.0, 1.0, 1.0],
            &[1.0, 2.0, 3.0, 4.0],
        )
        .unwrap();
        assert_eq!((ux, uy), (vec![0.0, 1e-9], vec![0.0, 1.0]));
        assert_eq!(zg, vec![1.0, 2.0, 3.0, 4.0]);
        let x = [0.0, 0.3, 0.0, 0.1 + 0.2, 0.0];
        let (ux, uy, zg) =
            surface_grid(&x, &[0.0, 0.0, 1.0, 1.0, 2.0], &[1.0, 2.0, 3.0, 4.0, 5.0]).unwrap();
        assert_eq!((ux.len(), uy.len()), (2, 3));
        assert_eq!(zg[..5], [1.0, 2.0, 3.0, 4.0, 5.0]);
        assert!(zg[5].is_nan()); // the cell without a point
        assert!(surface_grid(&[0.0, 1.0, 2.0], &[2.0, 0.0, 1.0], &[0.0; 3]).is_err());
        assert_eq!(surface_grid(&[], &[], &[]).unwrap().2.len(), 0);
    }
}
