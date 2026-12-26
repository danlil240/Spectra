//! Node state tables for `REQ_SET_PROPERTIES` (protocol 1.2).
//!
//! A request names a node of a figure (an axes, a series, the series type's
//! own table, ...), the IDs of the properties to set, and a buffer of the
//! node's state table (`src/doc/schema/doc_state.fbs`) that holds their
//! values.  A property's ID is its field's slot in the table; the node's
//! other properties keep their values.
//!
//! The properties are the enums of `generated/props.rs`; each names its
//! [`Field`] (`props.rs`), and [`change`] writes any set of them.

use flatbuffers::{FlatBufferBuilder, UnionWIPOffset, VOffsetT, WIPOffset};

use crate::color::{Color, ColorSpec};
use crate::generated::{doc, fb};
use crate::props::{Colormap, Field, Prop, Value};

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

impl Value<'_> {
    /// What the table refers to: written before it is started.
    fn outside(&self, fbb: &mut FlatBufferBuilder<'_>) -> Option<WIPOffset<UnionWIPOffset>> {
        Some(match *self {
            Value::Str(s) => fbb.create_string(s).as_union_value(),
            Value::Strs(s) => strings(fbb, s).as_union_value(),
            Value::Floats(v) => fbb.create_vector(v).as_union_value(),
            Value::Doubles(v) => fbb.create_vector(v).as_union_value(),
            Value::Ticks(Some(t)) => {
                let args = doc::TicksArgs {
                    positions: Some(fbb.create_vector(&t.positions)),
                    labels: Some(strings(fbb, &t.labels)),
                };
                doc::Ticks::create(fbb, &args).as_union_value()
            }
            Value::TextBox(Some(b)) => {
                let (fill, edge) = (b.face.map(rgba), b.edge.map(rgba));
                let args = doc::TextBoxArgs {
                    pad: b.pad,
                    fill: fill.as_ref(),
                    edge: edge.as_ref(),
                    edge_width: b.edge_width,
                };
                doc::TextBox::create(fbb, &args).as_union_value()
            }
            Value::SpectrumState(Some(s)) => {
                let args = doc::SpectrumStateArgs {
                    view: s.view,
                    window: s.window,
                    nperseg: s.nperseg,
                    overlap: s.overlap,
                    linear: s.linear,
                    unit: s.unit,
                    source: Some(fbb.create_string(&s.source)),
                    live: s.live,
                    taken: Some(fbb.create_string(&s.taken)),
                    amplitude: s.amplitude,
                    detrend: s.detrend,
                };
                doc::SpectrumState::create(fbb, &args).as_union_value()
            }
            Value::ColorSource(ColorSpec::Rgba(c)) => {
                let c = rgba(c);
                doc::ExplicitColor::create(fbb, &doc::ExplicitColorArgs { rgba: Some(&c) })
                    .as_union_value()
            }
            Value::ColorSource(ColorSpec::Letter(l)) => {
                let args = doc::LetterColorArgs { letter: l as u8 };
                doc::LetterColor::create(fbb, &args).as_union_value()
            }
            Value::ColorSource(ColorSpec::Palette(n)) => {
                let slot = i32::try_from(n).unwrap_or(i32::MAX);
                doc::PaletteColor::create(fbb, &doc::PaletteColorArgs { slot }).as_union_value()
            }
            Value::Colormap(Colormap::Builtin(t)) => {
                let type_ = doc::ColormapType(t.wire());
                let args = doc::BuiltinColormapArgs { type_ };
                doc::BuiltinColormap::create(fbb, &args).as_union_value()
            }
            Value::Colormap(Colormap::Colors(c)) => {
                let c: Vec<doc::Color> = c.iter().map(|&c| rgba(c)).collect();
                let colors = Some(fbb.create_vector(&c));
                let args = doc::CustomColormapArgs { colors };
                doc::CustomColormap::create(fbb, &args).as_union_value()
            }
            _ => return None,
        })
    }

    /// Write the value (`outside` is what [`Value::outside`] gave) into slot
    /// `vt` of the table being built.
    fn push(
        &self,
        fbb: &mut FlatBufferBuilder<'_>,
        vt: VOffsetT,
        outside: Option<WIPOffset<UnionWIPOffset>>,
    ) {
        match *self {
            Value::Bool(v) => fbb.push_slot_always(vt, v),
            Value::UByte(v) => fbb.push_slot_always(vt, v),
            Value::Int(v) => fbb.push_slot_always(vt, v),
            Value::UInt(v) => fbb.push_slot_always(vt, v),
            Value::Float(v) => fbb.push_slot_always(vt, v),
            Value::Double(v) => fbb.push_slot_always(vt, v),
            Value::Color(Some(c)) => fbb.push_slot_always(vt, rgba(c)),
            Value::Limits(Some((a, b))) => fbb.push_slot_always(vt, doc::Limits::new(a, b)),
            Value::Range(Some((a, b))) => fbb.push_slot_always(vt, doc::Range::new(a, b)),
            Value::Coordinate(Some(v)) => fbb.push_slot_always(vt, doc::Coordinate::new(v)),
            Value::Vec2(Some((x, y))) => fbb.push_slot_always(vt, doc::Vec2::new(x, y)),
            Value::Vec3(Some([x, y, z])) => fbb.push_slot_always(vt, doc::Vec3::new(x, y, z)),
            Value::Extent(Some([x0, x1, y0, y1])) => {
                fbb.push_slot_always(vt, doc::Extent::new(x0, x1, y0, y1));
            }
            _ => {}
        }
        // A union is two slots: what it holds, then the value.
        let holds = match self {
            Value::ColorSource(ColorSpec::Rgba(_)) => Some(doc::ColorSource::ExplicitColor.0),
            Value::ColorSource(ColorSpec::Letter(_)) => Some(doc::ColorSource::LetterColor.0),
            Value::ColorSource(ColorSpec::Palette(_)) => Some(doc::ColorSource::PaletteColor.0),
            Value::Colormap(Colormap::Builtin(_)) => Some(doc::ColormapSource::BuiltinColormap.0),
            Value::Colormap(Colormap::Colors(_)) => Some(doc::ColormapSource::CustomColormap.0),
            _ => None,
        };
        if let Some(member) = holds {
            fbb.push_slot_always(vt - 2, member);
        }
        if let Some(offset) = outside {
            fbb.push_slot_always(vt, offset);
        }
    }
}

fn rgba(c: Color) -> doc::Color {
    doc::Color::new(c.r, c.g, c.b, c.a)
}

type Strings<'a> = WIPOffset<flatbuffers::Vector<'a, flatbuffers::ForwardsUOffset<&'a str>>>;

fn strings<'a>(fbb: &mut FlatBufferBuilder<'a>, items: &[String]) -> Strings<'a> {
    let offsets: Vec<_> = items.iter().map(|s| fbb.create_string(s)).collect();
    fbb.create_vector(&offsets)
}

/// The change setting `props`, all of one node table.
pub(crate) fn change<P: Prop>(props: &[P]) -> NodeChange {
    change_fields(P::NODE, props.iter().map(P::field))
}

/// The change setting `fields` of `node`; a property given twice gets its
/// last value.
pub(crate) fn change_fields<'a>(
    node: fb::PropertyNode,
    fields: impl IntoIterator<Item = Field<'a>>,
) -> NodeChange {
    let mut given: Vec<Field<'_>> = Vec::new();
    for f in fields {
        given.retain(|g| g.vt != f.vt);
        given.push(f);
    }
    let mut fbb = FlatBufferBuilder::with_capacity(64);
    let outside: Vec<_> = given.iter().map(|f| f.value.outside(&mut fbb)).collect();
    let table = fbb.start_table();
    for (f, outside) in given.iter().zip(outside) {
        f.value.push(&mut fbb, f.vt, outside);
    }
    let root = fbb.end_table(table);
    fbb.finish_minimal(root);
    NodeChange {
        node,
        annotation: 0,
        props: given.iter().map(Field::id).collect(),
        state: fbb.finished_data().to_vec(),
    }
}
