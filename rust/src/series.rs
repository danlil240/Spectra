//! Series: one plotted data set (line, scatter, bars, surface, ...).

use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};

use crate::axes::Axes;
use crate::codec;
use crate::color::{Color, ColorSpec, IntoColor};
use crate::data::{self, Values};
use crate::doc_state::{self, CmapSource, CmapTable, NodeChange};
use crate::error::{Error, Result};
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

/// A built-in colormap's `ColormapType` value and whether it runs reversed,
/// as `Colormap::from_name` reads the name: case is ignored, an `"_r"`
/// suffix reverses.
fn builtin_colormap(name: &str) -> Option<(u8, bool)> {
    use crate::generated::doc::ColormapType as T;
    let lower = name.to_ascii_lowercase();
    let (base, reversed) = match lower.strip_suffix("_r") {
        Some(b) if !b.is_empty() => (b, true),
        _ => (lower.as_str(), false),
    };
    let t = match base {
        "none" => T::None,
        "viridis" => T::Viridis,
        "plasma" => T::Plasma,
        "inferno" => T::Inferno,
        "magma" => T::Magma,
        "cividis" => T::Cividis,
        "gray" | "grey" | "grayscale" | "greyscale" => T::Grayscale,
        "coolwarm" => T::Coolwarm,
        "rdbu" => T::RdBu,
        "puor" => T::PuOr,
        "twilight" => T::Twilight,
        "turbo" => T::Turbo,
        "jet" => T::Jet,
        "hot" => T::Hot,
        _ => return None,
    };
    Some((t.0, reversed))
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

/// `values` as f32, for the 3D series (their samples are floats).
fn floats(values: &[f64]) -> Vec<f32> {
    values.iter().map(|&v| v as f32).collect()
}

/// `values` sorted ascending, with values within 1e-6 of the last kept one
/// dropped (a meshgrid's repeated coordinate collapses to one).
fn dedupe_sorted(values: &[f32]) -> Vec<f32> {
    let mut sorted = values.to_vec();
    sorted.sort_by(f32::total_cmp);
    let mut out: Vec<f32> = Vec::with_capacity(sorted.len());
    for &v in &sorted {
        if out.last().map_or(true, |&last| (v - last).abs() >= 1e-6) {
            out.push(v);
        }
    }
    out
}

/// A raveled meshgrid (all x, all y, row-major z — the `surface_mesh` form)
/// as the grids `samples::surface` sends: the unique x values ascending
/// (`cols`), the unique y values ascending (`rows`), and z row-major. A point
/// within 1e-6 of an already kept coordinate lands in that coordinate's cell;
/// cells no point lands in stay 0.
fn surface_grid(x: &[f32], y: &[f32], z: &[f32]) -> (Vec<f32>, Vec<f32>, Vec<f32>) {
    let ux = dedupe_sorted(x);
    let uy = dedupe_sorted(y);
    let (ncols, nrows) = (ux.len(), uy.len());
    let mut zg = vec![0.0f32; nrows * ncols];
    for k in 0..z.len() {
        let ci = ux
            .partition_point(|&v| v < x[k] - 1e-6)
            .min(ncols.saturating_sub(1));
        let ri = uy
            .partition_point(|&v| v < y[k] - 1e-6)
            .min(nrows.saturating_sub(1));
        zg[ri * ncols + ci] = z[k];
    }
    (ux, uy, zg)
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
    pub draw: Mutex<(DrawStyle, DenseMode)>,
    pub removed: AtomicBool,
    pub topic: Mutex<Option<String>>,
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
            draw: Mutex::new((DrawStyle::Default, DenseMode::Auto)),
            removed: AtomicBool::new(false),
            topic: Mutex::new(None),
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

    /// Send `change` by property ID.
    fn set_change(&self, change: NodeChange) -> Result<&Self> {
        self.check_alive()?;
        self.axes
            .session()
            .set_properties(self.axes.figure_id(), self.index(), &change)?;
        Ok(self)
    }

    /// [`Series::set_change`] for a property of the series type's own table:
    /// `None` when this type has no such property, and then nothing is sent.
    pub(crate) fn set_kind_change(&self, change: Option<NodeChange>) -> Result<&Self> {
        match change {
            Some(change) => self.set_change(change),
            None => {
                self.check_alive()?;
                Ok(self)
            }
        }
    }

    /// This series type's table, when it has a colormap.
    fn cmap_table(&self) -> Option<CmapTable> {
        Some(match self.kind() {
            SeriesKind::Scatter => CmapTable::Scatter,
            SeriesKind::Scatter3d => CmapTable::Scatter3d,
            SeriesKind::Surface => CmapTable::Surface,
            SeriesKind::Image => CmapTable::Image,
            SeriesKind::Contour => CmapTable::Contour,
            _ => return None,
        })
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
        self.axes.session().request(
            p::REQ_APPEND_DATA,
            &codec::encode_append_data(self.axes.figure_id(), self.index(), &flat),
        )?;
        self.axes.fit_points(&x, &y)?;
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
        let (xs, ys, zs) = (floats(&x), floats(&y), floats(&z));
        let buf = match self.kind() {
            SeriesKind::Scatter3d => samples::scatter3d(&xs, &ys, &zs, 0.0, 0.0),
            SeriesKind::Surface => {
                let (ux, uy, zg) = surface_grid(&xs, &ys, &zs);
                samples::surface(&ux, &uy, &zg, 0.0, 0.0)
            }
            _ => samples::line3d(&xs, &ys, &zs, 0.0, 0.0),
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
        self.axes.session().request(
            p::REQ_APPEND_DATA,
            &codec::encode_append_data(self.axes.figure_id(), self.index(), &flat),
        )?;
        self.state.has_data.store(true, Ordering::SeqCst);
        self.axes.fit_points3(&x, &y, &z)?;
        Ok(self)
    }

    // ─── Appearance ─────────────────────────────────────────────────────

    /// Set the legend label.
    pub fn set_label(&self, label: &str) -> Result<&Self> {
        self.set_change(doc_state::series_label(label))?;
        *lock(&self.state.label) = label.to_string();
        Ok(self)
    }

    /// Colour the series: a name (`"r"`, `"steelblue"`, `"#ff8800"`, `"C2"`,
    /// `"tab:blue"`), a [`Color`], a [`ColorSpec`] or an RGB(A) tuple/array.
    ///
    /// Letters and `"C<n>"` palette slots follow the window's theme.
    pub fn set_color(&self, color: impl IntoColor) -> Result<&Self> {
        let spec = color.into_color_spec()?;
        self.set_change(doc_state::series_color(&spec))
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
        match self.kind() {
            SeriesKind::Line | SeriesKind::Line3d => {
                let change = doc_state::line_width(self.kind() == SeriesKind::Line3d, width);
                self.set_change(change)
            }
            // Other types have no width: nothing is sent.
            _ => {
                self.check_alive()?;
                Ok(self)
            }
        }
    }

    /// Marker size in pixels.
    pub fn set_marker_size(&self, size: f32) -> Result<&Self> {
        if !(size >= 0.0 && size.is_finite()) {
            return Err(Error::invalid("marker size must be >= 0"));
        }
        // A scatter's point size is its own table's; other types have a marker size.
        match self.kind() {
            SeriesKind::Scatter | SeriesKind::Scatter3d => {
                let is_3d = self.kind() == SeriesKind::Scatter3d;
                self.set_change(doc_state::scatter_size(is_3d, size))
            }
            _ => self.set_change(doc_state::series_marker_size(size)),
        }
    }

    /// Line dash style.
    pub fn set_line_style(&self, style: LineStyle) -> Result<&Self> {
        self.set_change(doc_state::series_line_style(style.doc_id()))
    }

    /// Marker shape.
    pub fn set_marker(&self, marker: Marker) -> Result<&Self> {
        self.set_change(doc_state::series_marker_style(marker.doc_id()))
    }

    /// Apply a MATLAB / matplotlib format string such as `"r--o"` or `"g^"`.
    pub fn set_format(&self, fmt: &str) -> Result<&Self> {
        let f = Format::parse(fmt)?;
        self.apply_format(&f)
    }

    pub(crate) fn apply_format(&self, f: &Format) -> Result<&Self> {
        let mut changes = Vec::new();
        if let Some(c) = f.color {
            changes.push(doc_state::series_color(&ColorSpec::Letter(c)));
        }
        if let Some(l) = f.line {
            changes.push(doc_state::series_line_style(l.doc_id()));
        }
        if let Some(m) = f.marker {
            changes.push(doc_state::series_marker_style(m.doc_id()));
        }
        self.check_alive()?;
        let (figure_id, index) = (self.axes.figure_id(), self.index());
        let changes: Vec<_> = changes.iter().map(|c| (figure_id, index, c)).collect();
        self.axes.session().set_properties_batch(&changes)?;
        Ok(self)
    }

    /// How a line connects its points (steps), line series only.
    pub fn set_draw_style(&self, style: DrawStyle) -> Result<&Self> {
        lock(&self.state.draw).0 = style;
        self.send_draw()
    }

    /// How a line with far more points than pixels is drawn, line series only.
    pub fn set_dense_mode(&self, mode: DenseMode) -> Result<&Self> {
        lock(&self.state.draw).1 = mode;
        self.send_draw()
    }

    fn send_draw(&self) -> Result<&Self> {
        if self.kind() != SeriesKind::Line {
            return Err(Error::invalid("draw style applies to line series only"));
        }
        let (d, m) = *lock(&self.state.draw);
        // DrawStyle and DenseMode are in the document enums' order.
        self.set_change(doc_state::line_draw(d.wire(), m.wire()))
    }

    /// Show or hide the series.
    pub fn set_visible(&self, visible: bool) -> Result<&Self> {
        self.set_change(doc_state::series_visible(visible))
    }

    /// Overall opacity, `0.0..=1.0`.
    pub fn set_opacity(&self, opacity: f32) -> Result<&Self> {
        if !(0.0..=1.0).contains(&opacity) {
            return Err(Error::invalid("opacity must be in [0, 1]"));
        }
        self.set_change(doc_state::series_opacity(opacity))
    }

    /// 3D scatter / line: fade parts farther from the camera (on by default for 3D scatter).
    pub fn set_depth_shade(&self, enabled: bool) -> Result<&Self> {
        let change = match self.kind() {
            SeriesKind::Line3d => Some(doc_state::depth_shade(false, enabled)),
            SeriesKind::Scatter3d => Some(doc_state::depth_shade(true, enabled)),
            _ => None,
        };
        self.set_kind_change(change)
    }

    /// Surface: draw the grid edge lines over the faces, optionally in `color`.
    pub fn set_show_edges(&self, enabled: bool, color: Option<Color>) -> Result<&Self> {
        let mut rgba = None;
        if let Some(c) = color {
            let c = match c.into_color_spec()? {
                ColorSpec::Rgba(c) => c,
                other => other.to_color(),
            };
            let a = c.to_array();
            if a.iter().any(|v| !v.is_finite()) {
                return Err(Error::invalid("edge colour components must be finite"));
            }
            // As the backend clamped it.
            rgba = Some(a.map(|v| v.clamp(0.0, 1.0)));
        }
        let change =
            (self.kind() == SeriesKind::Surface).then(|| doc_state::surface_edges(enabled, rgba));
        self.set_kind_change(change)
    }

    /// Surface: project `levels` contour lines onto the floor of the 3D box (MATLAB `surfc`).
    pub fn set_contour_projection(&self, enabled: bool, levels: u32) -> Result<&Self> {
        if enabled && levels < 1 {
            return Err(Error::invalid("levels must be at least 1"));
        }
        // The backend keeps at most MAX_CONTOUR_LEVELS (1000).
        let count = enabled.then(|| levels.min(1000) as i32);
        let change = (self.kind() == SeriesKind::Surface)
            .then(|| doc_state::surface_contours(enabled, count));
        self.set_kind_change(change)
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
        let change = self
            .cmap_table()
            .map(|t| doc_state::colormap(t, CmapSource::Builtin(kind), reversed));
        self.set_kind_change(change)
    }

    /// Colormap from 1 to 256 colours spread evenly over the value range.
    pub fn set_colormap_colors<C: IntoColor + Clone>(&self, colors: &[C]) -> Result<&Self> {
        if colors.is_empty() || colors.len() > 256 {
            return Err(Error::invalid(
                "a colour list colormap needs 1 to 256 colours",
            ));
        }
        let mut rgba = Vec::with_capacity(colors.len());
        for c in colors {
            rgba.push(c.clone().into_color_spec()?.to_color().to_array());
        }
        let change = self
            .cmap_table()
            .map(|t| doc_state::colormap(t, CmapSource::Custom(&rgba), false));
        self.set_kind_change(change)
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
        // Absent: the data range.
        let range = range.map(|(lo, hi)| (lo as f32, hi as f32));
        let change = self
            .cmap_table()
            .map(|t| doc_state::colormap_range(t, range));
        self.set_kind_change(change)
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
        let xg = [0.0f32, 1.0, 2.0, 3.0];
        let yg = [10.0f32, 20.0, 30.0];
        let mut x = Vec::new();
        let mut y = Vec::new();
        let mut z = Vec::new();
        for (r, &yr) in yg.iter().enumerate() {
            for (c, &xc) in xg.iter().enumerate() {
                x.push(xc);
                y.push(yr);
                z.push((r * 4 + c) as f32 + 1.0);
            }
        }
        let order = [5, 0, 11, 2, 7, 1, 9, 3, 8, 4, 10, 6];
        let (x, y, z) = (
            order.iter().map(|&k| x[k]).collect::<Vec<_>>(),
            order.iter().map(|&k| y[k]).collect::<Vec<_>>(),
            order.iter().map(|&k| z[k]).collect::<Vec<_>>(),
        );
        let (ux, uy, zg) = surface_grid(&x, &y, &z);
        assert_eq!(ux, xg);
        assert_eq!(uy, yg);
        assert_eq!(zg, (1..=12).map(|v| v as f32).collect::<Vec<_>>());
    }

    #[test]
    fn surface_grid_dedupes_near_coordinates() {
        // Five points; x's 1e-7 and 2.0000005 collapse into 0 and 2, and the
        // cell no point lands in stays 0.
        let (ux, uy, zg) = surface_grid(
            &[0.0, 1e-7, 1.0, 2.0, 2.0 + 5e-7],
            &[0.0, 1.0, 0.0, 1.0, 0.0],
            &[7.0, 8.0, 9.0, 10.0, 11.0],
        );
        assert_eq!(ux, vec![0.0, 1.0, 2.0]);
        assert_eq!(uy, vec![0.0, 1.0]);
        assert_eq!(zg, vec![7.0, 9.0, 11.0, 8.0, 0.0, 10.0]);
    }
}
