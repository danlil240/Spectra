//! Every property of a figure, its axes, series and text annotations.
//!
//! The setters with a name ([`Axes::set_xlim`](crate::Axes::set_xlim),
//! [`Series::set_line_width`](crate::Series::set_line_width), ...) cover the
//! usual ones.  `set()` takes any, several in one message:
//!
//! ```no_run
//! # use spectra_plot::*;
//! use spectra_plot::props::*;
//! # fn f(fig: &Figure, ax: &Axes, line: &Series) -> Result<()> {
//! fig.set([FigureProp::LegendPosition(LegendPosition::TopLeft), FigureProp::MarginLeft(90.0)])?;
//! ax.set([AxesProp::MinorGrid(false), AxesProp::TickLength(8.0)])?;
//! line.set([LineProp::Width(3.0)])?.set([SeriesProp::ShowInLegend(false)])?;
//! # Ok(()) }
//! ```
//!
//! There is one enum per kind of object: [`FigureProp`], [`AxesProp`] and
//! [`Axes3dProp`], [`AnnotationProp`], and for a series [`SeriesProp`] with
//! what every type has and the enum of its type ([`LineProp`], [`BarProp`],
//! ...).  They are generated from Spectra's document schema, so a property
//! the window can save is here; each says its default.  To send properties
//! of both a series' enums in one message, convert them:
//! `line.set::<AnySeriesProp>([LineProp::Width(3.0).into(), SeriesProp::Opacity(0.5).into()])`.
//!
//! A value the backend cannot take, or a property the object does not have,
//! is an error and nothing is sent.

use std::str::FromStr;

use flatbuffers::VOffsetT;

use crate::annotation::TextBox;
use crate::color::{Color, ColorSpec};
use crate::error::{Error, Result};
use crate::generated::fb;
pub use crate::generated::props::*;

/// Fixed tick marks of an axis.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Ticks {
    /// Where the ticks are, in data coordinates.
    pub positions: Vec<f64>,
    /// One label per position; empty: the formatted values.
    pub labels: Vec<String>,
}

/// How a spectrum figure was made, for the window's Spectrum Options and
/// Refresh Spectrum.
#[derive(Debug, Clone, PartialEq)]
pub struct Spectrum {
    /// 0 spectrum, 1 spectrogram.
    pub view: u8,
    /// 0 Hann, 1 Hamming, 2 rectangular.
    pub window: u8,
    /// Samples per segment; 0 = automatic.
    pub nperseg: u64,
    /// Overlap of the segments, as a fraction of one.
    pub overlap: f64,
    /// Units squared per Hz instead of dB.
    pub linear: bool,
    /// The source's x unit: 1 s, 2 ms, 3 us, 4 ns.
    pub unit: u8,
    /// The source series' name.
    pub source: String,
    /// Read from a live series: a snapshot.
    pub live: bool,
    /// Clock time the snapshot was taken.
    pub taken: String,
    /// Amplitude of a sine, in units, instead of a power density.
    pub amplitude: bool,
    /// Taken off every segment: 0 its mean, 1 a straight line, 2 nothing.
    pub detrend: u8,
}

impl Default for Spectrum {
    fn default() -> Self {
        Spectrum {
            view: 0,
            window: 0,
            nperseg: 0,
            overlap: 0.5,
            linear: false,
            unit: 1,
            source: String::new(),
            live: false,
            taken: String::new(),
            amplitude: false,
            detrend: 0,
        }
    }
}

/// The colours values are mapped to.
#[derive(Debug, Clone, PartialEq)]
pub enum Colormap {
    /// A built-in one; also `"viridis".parse()`.
    Builtin(ColormapType),
    /// 1 to 256 colours spread evenly over the value range.
    Colors(Vec<Color>),
}

impl FromStr for Colormap {
    type Err = Error;
    /// By name, in any case.  A reversed one (`"viridis_r"`) is two
    /// properties: the colormap and `ColormapReversed(true)`.
    fn from_str(name: &str) -> Result<Self> {
        match builtin_colormap(name) {
            Some((t, false)) => Ok(Colormap::Builtin(t)),
            Some((_, true)) => Err(Error::invalid(format!(
                "{name:?}: set the colormap without \"_r\", and ColormapReversed(true)"
            ))),
            None => Err(Error::invalid(format!("unknown colormap {name:?}"))),
        }
    }
}

/// A built-in colormap and whether it runs reversed, as `Colormap::from_name`
/// in C++ reads the name: case is ignored, an `"_r"` suffix reverses.
pub(crate) fn builtin_colormap(name: &str) -> Option<(ColormapType, bool)> {
    use ColormapType as T;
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
    Some((t, reversed))
}

// ─── A property as the encoder sees it ───────────────────────────────────────

/// A property's value, by the type of its field in the schema.  `None` is
/// absent: the ID is sent and the field is not written.
#[derive(Debug, Clone, Copy)]
pub(crate) enum Value<'a> {
    Bool(bool),
    UByte(u8),
    Int(i32),
    UInt(u32),
    Float(f32),
    Double(f64),
    Str(&'a str),
    Strs(&'a [String]),
    Floats(&'a [f32]),
    Doubles(&'a [f64]),
    Color(Option<Color>),
    Limits(Option<(f64, f64)>),
    Range(Option<(f32, f32)>),
    Coordinate(Option<f64>),
    Vec2(Option<(f32, f32)>),
    Vec3(Option<[f64; 3]>),
    Extent(Option<[f64; 4]>),
    Ticks(Option<&'a Ticks>),
    TextBox(Option<&'a TextBox>),
    SpectrumState(Option<&'a Spectrum>),
    ColorSource(ColorSpec),
    Colormap(&'a Colormap),
}

/// A property as its field in the node's table.
#[derive(Debug, Clone, Copy)]
pub(crate) struct Field<'a> {
    pub name: &'static str,
    /// Its vtable offset (a `VT_*` constant of the generated table).
    pub vt: VOffsetT,
    pub value: Value<'a>,
    /// The lowest and highest value the backend takes.
    range: Option<(f64, f64)>,
}

/// A property enum: one node table's.
pub(crate) trait Prop {
    const NODE: fb::PropertyNode;
    fn field(&self) -> Field<'_>;
}

impl<'a> Field<'a> {
    pub(crate) const fn new(
        name: &'static str,
        vt: VOffsetT,
        value: Value<'a>,
        range: Option<(f64, f64)>,
    ) -> Self {
        Field {
            name,
            vt,
            value,
            range,
        }
    }

    /// The property's ID: its slot.
    pub(crate) fn id(&self) -> u16 {
        (self.vt - 4) / 2
    }

    /// Whether the backend can take the value.
    fn check(&self) -> std::result::Result<(), String> {
        self.value.check()?;
        let number = match self.value {
            Value::UByte(v) => v.into(),
            Value::Int(v) => v.into(),
            Value::UInt(v) => v.into(),
            Value::Float(v) => v.into(),
            Value::Double(v) => v,
            _ => return Ok(()),
        };
        match self.range {
            Some((lo, hi)) if !(lo..=hi).contains(&number) => {
                Err(format!("must be {lo} to {hi}, got {number}"))
            }
            _ => Ok(()),
        }
    }
}

fn need(ok: bool, what: &str) -> std::result::Result<(), String> {
    ok.then_some(()).ok_or_else(|| what.to_string())
}

fn finite(values: &[f64]) -> std::result::Result<(), String> {
    need(values.iter().all(|v| v.is_finite()), "must be finite")
}

fn colors(all: &[Color]) -> std::result::Result<(), String> {
    let ok = |c: &Color| c.to_array().iter().all(|v| (0.0..=1.0).contains(v));
    need(all.iter().all(ok), "colour components must be 0 to 1")
}

impl Value<'_> {
    fn check(&self) -> std::result::Result<(), String> {
        match *self {
            Value::Float(v) => finite(&[v.into()]),
            Value::Double(v) | Value::Coordinate(Some(v)) => finite(&[v]),
            Value::Floats(v) => need(v.iter().all(|v| v.is_finite()), "must be finite"),
            Value::Doubles(v) => finite(v),
            Value::Color(Some(c)) => colors(&[c]),
            Value::Limits(Some((lo, hi))) => {
                finite(&[lo, hi])?;
                need(lo != hi, "needs two different values")
            }
            Value::Range(Some((lo, hi))) => {
                finite(&[lo.into(), hi.into()])?;
                need(lo < hi, "the first value must be less than the second")
            }
            Value::Vec2(Some((x, y))) => finite(&[x.into(), y.into()]),
            Value::Vec3(Some(v)) => finite(&v),
            Value::Extent(Some(v)) => finite(&v),
            Value::Ticks(Some(t)) => {
                finite(&t.positions)?;
                let labels = t.labels.len();
                need(
                    labels == 0 || labels == t.positions.len(),
                    "labels are one per position, or none",
                )
            }
            Value::TextBox(Some(b)) => {
                finite(&[b.pad.into(), b.edge_width.into()])?;
                colors(&[b.face, b.edge].map(Option::unwrap_or_default))
            }
            Value::SpectrumState(Some(s)) => finite(&[s.overlap]),
            Value::ColorSource(ColorSpec::Rgba(c)) => colors(&[c]),
            Value::ColorSource(ColorSpec::Letter(l)) => {
                need("rgbcmykw".contains(l), "a colour letter is one of rgbcmykw")
            }
            Value::Colormap(Colormap::Colors(c)) => {
                need((1..=256).contains(&c.len()), "needs 1 to 256 colours")?;
                colors(c)
            }
            _ => Ok(()),
        }
    }
}

/// An error naming the first of `fields` whose value the backend cannot take.
pub(crate) fn check<'a>(fields: impl IntoIterator<Item = Field<'a>>) -> Result<()> {
    for f in fields {
        f.check()
            .map_err(|why| Error::invalid(format!("{}: {why}", f.name)))?;
    }
    Ok(())
}
