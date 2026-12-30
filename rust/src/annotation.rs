//! Text annotations on 2D axes.

use std::sync::{Arc, Mutex};

use crate::axes::Axes;
use crate::color::{Color, IntoColor};
use crate::data::beside_f32;
use crate::doc_state::{self, NodeChange};
use crate::error::{Error, Result};
use crate::generated::doc;
use crate::props::{check, AnnotationProp, Field, Prop, Value};
use crate::session::lock;
use crate::style::{HAlign, VAlign};

/// Background box behind annotation text.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TextBox {
    /// Padding around the text in pixels.
    pub pad: f32,
    /// Fill colour (`None` = theme default).
    pub face: Option<Color>,
    /// Border colour (`None` = theme default).
    pub edge: Option<Color>,
    /// Border width in pixels (0 = no border).
    pub edge_width: f32,
}

impl Default for TextBox {
    fn default() -> Self {
        TextBox {
            pad: 4.0,
            face: None,
            edge: None,
            edge_width: 1.0,
        }
    }
}

/// Glyph outline drawn around annotation text so it reads over data.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Halo {
    /// Outline colour (`None` = the theme background).
    pub color: Option<Color>,
    /// Outline width in pixels.
    pub width: f32,
}

impl Default for Halo {
    fn default() -> Self {
        Halo {
            color: None,
            width: 2.0,
        }
    }
}

/// Options for [`Axes::text_with`] and [`Axes::annotate_with`].
#[derive(Debug, Clone, PartialEq)]
pub struct TextOptions {
    /// Text colour (`None` = theme text colour).
    pub color: Option<Color>,
    /// Font size in pixels (0 = axis label size).
    pub font_size: f32,
    /// Horizontal alignment relative to the anchor.
    pub halign: HAlign,
    /// Vertical alignment relative to the anchor.
    pub valign: VAlign,
    /// Background box.
    pub bbox: Option<TextBox>,
    /// Glyph outline.
    pub halo: Option<Halo>,
    /// Rotation in degrees, counter-clockwise about the anchor.
    pub rotation: f32,
    /// Cut off at the edge of the plot area; `false` lets it reach into the margins.
    pub clip: bool,
    /// Draw the text in bold.
    pub bold: bool,
}

impl Default for TextOptions {
    fn default() -> Self {
        TextOptions {
            color: None,
            font_size: 0.0,
            halign: HAlign::Left,
            valign: VAlign::Bottom,
            bbox: None,
            halo: None,
            rotation: 0.0,
            clip: true,
            bold: false,
        }
    }
}

impl TextOptions {
    /// Set the text colour from any colour value.
    pub fn color(mut self, color: impl IntoColor) -> Result<Self> {
        self.color = Some(color.into_color_spec()?.to_color());
        Ok(self)
    }
}

impl TextOptions {
    /// The options as properties; a colour only when set.
    pub(crate) fn props(&self) -> Vec<AnnotationProp> {
        let mut props = vec![
            AnnotationProp::FontSize(self.font_size.max(0.0)),
            AnnotationProp::Halign(self.halign),
            AnnotationProp::Valign(self.valign),
            AnnotationProp::Box(self.bbox),
            AnnotationProp::Rotation(self.rotation),
            AnnotationProp::Clip(self.clip),
            AnnotationProp::Bold(self.bold),
        ];
        props.extend(self.color.map(|c| AnnotationProp::Color(Some(c))));
        props.extend(halo_props(self.halo));
        props
    }
}

/// A halo as properties: without a colour the one set before stays.
fn halo_props(halo: Option<Halo>) -> Vec<AnnotationProp> {
    let Halo { color, width } = halo.unwrap_or_default();
    let mut props = vec![
        AnnotationProp::Halo(halo.is_some()),
        AnnotationProp::HaloWidth(width),
    ];
    props.extend(color.map(|c| AnnotationProp::HaloColor(Some(c))));
    props
}

#[derive(Debug, Clone)]
pub(crate) struct AnnotationState {
    /// Position within the axes' annotation list; -1 once cleared.
    pub index: i64,
    pub x: f64,
    pub y: f64,
    pub text: String,
}

/// A text annotation on a 2D axes.
#[derive(Clone)]
pub struct TextAnnotation {
    pub(crate) axes: Axes,
    pub(crate) state: Arc<Mutex<AnnotationState>>,
}

impl std::fmt::Debug for TextAnnotation {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let s = lock(&self.state);
        f.debug_struct("TextAnnotation")
            .field("index", &s.index)
            .field("text", &s.text)
            .field("x", &s.x)
            .field("y", &s.y)
            .finish()
    }
}

impl TextAnnotation {
    /// Set any of the annotation's properties, several in one message: see
    /// [`props`](crate::props).
    ///
    /// ```no_run
    /// # use spectra_plot::{props::*, *};
    /// # fn f(note: &TextAnnotation) -> Result<()> {
    /// note.set([AnnotationProp::Rotation(30.0), AnnotationProp::Halo(true)])?;
    /// # Ok(()) }
    /// ```
    pub fn set(&self, props: impl IntoIterator<Item = AnnotationProp>) -> Result<&Self> {
        self.set_with(props, &[])
    }

    /// `set()` with the doubles beside its coordinates (see [`beside`]).
    fn set_with(
        &self,
        props: impl IntoIterator<Item = AnnotationProp>,
        doubles: &[Field<'static>],
    ) -> Result<&Self> {
        let props: Vec<AnnotationProp> = props.into_iter().collect();
        check(props.iter().map(Prop::field))?;
        let mut change = change_with(&props, doubles);
        change.annotation = u32::try_from(self.index())
            .map_err(|_| Error::invalid("annotation was removed by clear_annotations()"))?;
        if !props.is_empty() {
            let (figure_id, axes) = (self.axes.figure_id(), self.axes.index());
            let session = self.axes.session();
            session.set_properties(figure_id, axes, &change)?;
        }
        let mut s = lock(&self.state);
        for p in props {
            match p {
                AnnotationProp::X(x) => s.x = x.into(),
                AnnotationProp::Y(y) => s.y = y.into(),
                AnnotationProp::Text(text) => s.text = text,
                _ => {}
            }
        }
        drop(s);
        Ok(self)
    }

    /// Position in the axes' annotation list.
    pub fn index(&self) -> i64 {
        lock(&self.state).index
    }

    /// Current text.
    pub fn text(&self) -> String {
        lock(&self.state).text.clone()
    }

    /// Anchor position in data coordinates.
    pub fn position(&self) -> (f64, f64) {
        let s = lock(&self.state);
        (s.x, s.y)
    }

    /// Replace the text.
    pub fn set_text(&self, text: &str) -> Result<&Self> {
        self.set([AnnotationProp::Text(text.into())])
    }

    /// Move the anchor.
    pub fn set_position(&self, x: f64, y: f64) -> Result<&Self> {
        self.set_with(
            [AnnotationProp::X(x as f32), AnnotationProp::Y(y as f32)],
            &beside((x, y)),
        )?;
        let mut s = lock(&self.state);
        (s.x, s.y) = (x, y); // as given, not as the backend's floats
        drop(s);
        Ok(self)
    }

    /// Text colour.
    pub fn set_color(&self, color: impl IntoColor) -> Result<&Self> {
        let c = color.into_color_spec()?.to_color();
        self.set([AnnotationProp::Color(Some(c))])
    }

    /// Font size in pixels (0 = axis label size).
    pub fn set_font_size(&self, px: f32) -> Result<&Self> {
        self.set([AnnotationProp::FontSize(px.max(0.0))])
    }

    /// Alignment relative to the anchor.
    pub fn set_alignment(&self, halign: HAlign, valign: VAlign) -> Result<&Self> {
        self.set([
            AnnotationProp::Halign(halign),
            AnnotationProp::Valign(valign),
        ])
    }

    /// Point an arrow from the text to `(x, y)`; `None` removes it.
    pub fn set_arrow(&self, target: Option<(f64, f64)>) -> Result<&Self> {
        self.set_with([arrow_to(target)], &beside_arrow(target))
    }

    /// Show or hide the annotation.
    pub fn set_visible(&self, visible: bool) -> Result<&Self> {
        self.set([AnnotationProp::Visible(visible)])
    }

    /// Background box (`None` removes it).
    pub fn set_bbox(&self, bbox: Option<TextBox>) -> Result<&Self> {
        self.set([AnnotationProp::Box(bbox)])
    }

    /// Glyph outline (`None` removes it).
    pub fn set_halo(&self, halo: Option<Halo>) -> Result<&Self> {
        self.set(halo_props(halo))
    }

    /// Rotation in degrees, counter-clockwise about the anchor.
    pub fn set_rotation(&self, degrees: f32) -> Result<&Self> {
        self.set([AnnotationProp::Rotation(degrees)])
    }
}

pub(crate) fn arrow_to(target: Option<(f64, f64)>) -> AnnotationProp {
    AnnotationProp::ArrowTo(target.map(|(x, y)| (x as f32, y as f32)))
}

/// The change setting `props` and the doubles beside them.
pub(crate) fn change_with(props: &[AnnotationProp], doubles: &[Field<'static>]) -> NodeChange {
    let fields = props.iter().map(Prop::field);
    doc_state::change_fields(AnnotationProp::NODE, fields.chain(doubles.iter().copied()))
}

/// What goes beside the anchor's floats: the doubles, where a float rounds one.
pub(crate) fn beside((x, y): (f64, f64)) -> [Field<'static>; 2] {
    [
        double("x64", doc::AnnotationState::VT_X64, x),
        double("y64", doc::AnnotationState::VT_Y64, y),
    ]
}

/// The same for the point of the arrow.
pub(crate) fn beside_arrow(target: Option<(f64, f64)>) -> [Field<'static>; 2] {
    let (x, y) = target.unwrap_or_default();
    [
        double("arrow_x64", doc::AnnotationState::VT_ARROW_X64, x),
        double("arrow_y64", doc::AnnotationState::VT_ARROW_Y64, y),
    ]
}

fn double(name: &'static str, vt: flatbuffers::VOffsetT, v: f64) -> Field<'static> {
    Field::new(name, vt, Value::Double(beside_f32(v)), None)
}
