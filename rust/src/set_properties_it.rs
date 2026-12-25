//! The setters that send `REQ_SET_PROPERTIES` against a real backend: they
//! leave the backend's figures as the old requests did (`tests/data`).  Runs
//! only when
//! `SPECTRA_BACKEND_PATH` names a backend binary, like `tests/backend.rs`.

use crate::generated::fb;
use crate::protocol as p;
use crate::session::SessionOptions;
use crate::Session;

/// A backend of its own for test `tag` (tests run in parallel).
pub(crate) fn session(tag: &str) -> Option<Session> {
    std::env::var_os("SPECTRA_BACKEND_PATH")?;
    let sock = std::env::temp_dir().join(format!(
        "spectra-rust-unit-{}-{tag}.sock",
        std::process::id()
    ));
    Some(
        Session::with_options(SessionOptions {
            socket: Some(sock.display().to_string()),
            auto_launch: true,
            client_name: "rust-unit".into(),
        })
        .expect("connect to spectra-backend"),
    )
}

/// The reply to a `REQ_GET_DOCUMENT` with samples for figure `id`.
pub(crate) fn get_document(s: &Session, id: u64) -> Vec<u8> {
    let mut fbb = flatbuffers::FlatBufferBuilder::with_capacity(32);
    let root = fb::ReqGetDocumentPayload::create(
        &mut fbb,
        &fb::ReqGetDocumentPayloadArgs {
            figure_id: id,
            samples: true,
        },
    );
    fbb.finish_minimal(root);
    let mut req = vec![p::PAYLOAD_FORMAT_FLATBUFFERS];
    req.extend_from_slice(fbb.finished_data());
    let resp = s.request(p::REQ_GET_DOCUMENT, &req).unwrap();
    assert_eq!(resp.header.msg_type, p::RESP_DOCUMENT);
    assert_eq!(resp.payload[0], p::PAYLOAD_FORMAT_FLATBUFFERS);
    resp.payload[1..].to_vec()
}

/// Figure `id` as the backend holds it: its `FigureDoc`, then each samples
/// block, as Debug text.
fn document(s: &Session, id: u64) -> String {
    use crate::generated::doc;
    let resp = get_document(s, id);
    let reply = flatbuffers::root::<fb::RespDocumentPayload>(&resp).unwrap();
    assert_eq!(reply.figure_id(), id);
    // Verified: the document must pass Rust's strict union checks too.
    let figure = flatbuffers::root::<doc::FigureDoc>(reply.doc().unwrap().bytes()).unwrap();
    let mut out = format!("{figure:#?}\n");
    for block in reply.samples().into_iter().flatten() {
        let data = flatbuffers::root::<doc::SeriesData>(block.data().unwrap().bytes()).unwrap();
        out += &format!(
            "samples {} append {}: {data:#?}\n",
            block.series_index(),
            block.append()
        );
    }
    out
}

/// The same changes, on a 2D figure (two axes and a twin) and a figure with
/// a 2D axes and a 3D box; the message types sent, and both figures'
/// documents.
fn make(s: &Session) -> (Vec<u16>, String) {
    let fig = s.figure("by id").unwrap();
    let ax = fig.subplot(1, 2, 1).unwrap();
    let right = fig.subplot(1, 2, 2).unwrap();
    let x = [0.0, 1.0];
    let a = ax.line(&x, &[0.0, 1.0]).unwrap();
    let b = ax.line(&x, &[1.0, 2.0]).unwrap();
    let c = ax.line(&x, &[2.0, 3.0]).unwrap();
    let dots = ax.scatter(&x, &[0.5, 0.5]).unwrap();
    let twin = ax.twinx().unwrap();
    let tw = twin.line(&x, &[5.0, 6.0]).unwrap();
    let d = right.line(&x, &[3.0, 1.0]).unwrap();
    let stem = right.stem(&x, &[1.0, 2.0]).unwrap();
    let band = right.fill_between(&x, &[0.0, 0.0], &[1.0, 1.0]).unwrap();
    let bars = right.bar(&x, &[2.0, 1.0]).unwrap();
    let grid = [0.0, 1.0, 1.0, 0.0, 0.5, 0.2, 0.3, 0.9, 0.4];
    let iso = right.contour(&grid, 3, 3, 4).unwrap();
    let fig3 = s.figure("by id, 3D").unwrap();
    let flat = fig3.subplot(1, 2, 1).unwrap();
    let m = flat.line(&x, &x).unwrap();
    let box3 = fig3.subplot3d(1, 2, 2).unwrap();
    let l3 = box3.line3d(&x, &x, &x).unwrap();
    let p3 = box3.scatter3d(&x, &x, &x).unwrap();
    let surf = box3.surface(&x, &x, &[0.0, 1.0, 1.0, 0.0]).unwrap();

    s.record_requests();
    ax.set_xlabel("x").unwrap();
    ax.set_ylabel("y").unwrap();
    ax.set_title("t").unwrap();
    ax.grid(false).unwrap();
    ax.set_xlim(-2.0, 8.5).unwrap();
    ax.set_ylim(-1.0, 3.0).unwrap();
    twin.set_ylim(4.0, 7.0).unwrap();
    twin.set_ylabel("twin y").unwrap();
    twin.set_title("on the host").unwrap(); // a twin's title is its host's
    tw.set_label("on the twin").unwrap();
    right.set_title("right").unwrap();
    right.set_xlim(0.5, 1.5).unwrap();
    right.set_ylim(-5.0, 5.0).unwrap();
    d.set_label("right line").unwrap();
    d.set_color("g").unwrap();
    a.set_label("first").unwrap();
    a.set_color_rgba(0.25, 0.5, 0.75, 1.0).unwrap();
    b.set_color("r").unwrap();
    c.set_color("C3").unwrap();
    b.set_visible(false).unwrap();
    c.set_opacity(0.5).unwrap();
    a.set_line_width(3.5).unwrap();
    for no_width in [&dots, &stem, &band, &bars, &iso, &p3, &surf] {
        assert!(no_width.set_line_width(4.0).is_err());
    }
    flat.set_title("flat").unwrap();
    m.set_label("flat line").unwrap();
    box3.set_title("box").unwrap();
    box3.set_xlim(-4.0, 4.0).unwrap();
    box3.set_ylim(-3.0, 3.0).unwrap();
    box3.grid(false).unwrap();
    l3.set_line_width(5.5).unwrap();
    l3.set_label("in the box").unwrap();
    let mut kinds = s.recorded_requests();
    kinds.sort_unstable();
    kinds.dedup();
    let docs = document(s, fig.id()) + "---\n" + &document(s, fig3.id());
    (kinds, docs)
}

/// Every other setter that sets a document property, on a 2D and a 3D
/// figure; the message types sent, and both figures' documents.
fn make_more(s: &Session) -> (Vec<u16>, String) {
    use crate::annotation::{Halo, TextBox, TextOptions};
    use crate::axes::{BarOptions, HeatmapOptions};
    use crate::style::{BarMode, DenseMode, DrawStyle, LightMode, LineStyle, Marker, Scale, Share};
    use crate::Color;

    let fig = s.figure("more").unwrap();
    let ax = fig.subplot(1, 2, 1).unwrap();
    let other = fig.subplot(1, 2, 2).unwrap();
    let x = [0.0, 1.0, 2.0];
    let line = ax.line(&x, &[0.0, 1.0, 0.5]).unwrap();
    let fmt = ax.line(&x, &[1.0, 0.0, 1.0]).unwrap();
    let dots = ax.scatter(&x, &[1.0, 2.0, 0.0]).unwrap();
    let bars = ax
        .bar_categories(&["a", "b"], &[1.0, 2.0], &BarOptions::default())
        .unwrap();
    let names = HeatmapOptions {
        col_names: vec!["c1".into(), "c2".into()],
        row_names: vec!["r1".into(), "r2".into()],
        ..Default::default()
    };
    let heat = other
        .heatmap_with(&[1.0, 2.0, 3.0, 4.0], 2, 2, &names)
        .unwrap();
    let fig3 = s.figure("more 3D").unwrap();
    let box3 = fig3.subplot3d(1, 1, 1).unwrap();
    let l3 = box3.line3d(&[0.0, 1.0], &[0.0, 1.0], &[0.0, 1.0]).unwrap();
    let p3 = box3
        .scatter3d(&[0.0, 1.0], &[1.0, 0.0], &[0.5, 0.5])
        .unwrap();
    let surf = box3
        .surface(&[0.0, 1.0], &[0.0, 1.0], &[0.0, 1.0, 1.0, 2.0])
        .unwrap();

    s.record_requests();
    fig.set_title("tab").unwrap();
    fig.suptitle("sup").unwrap();
    fig.set_layout(Some(false), Some(Share::Col), None).unwrap();
    ax.set_xscale(Scale::Log).unwrap();
    ax.set_yscale(Scale::Sqrt).unwrap();
    ax.set_bar_mode(BarMode::Stacked).unwrap();
    ax.set_xaxis_datetime(true).unwrap();
    ax.set_yaxis_datetime(false).unwrap();
    ax.set_xticks(Some(&[0.0, 2.5, 5.0]), Some(&["lo", "mid", ""]))
        .unwrap();
    ax.set_yticks(Some(&[]), None).unwrap();
    other.set_yticks(Some(&[1.0]), None).unwrap();
    other.set_yticks(None, None).unwrap();
    ax.colorbar(true).unwrap();
    ax.colorbar_label("cb").unwrap();
    ax.legend(true).unwrap();
    line.set_marker_size(7.5).unwrap();
    line.set_line_style(LineStyle::Dashed).unwrap();
    line.set_marker(Marker::Circle).unwrap();
    line.set_draw_style(DrawStyle::StepsMid).unwrap();
    line.set_dense_mode(DenseMode::Exact).unwrap();
    fmt.set_format("r:^").unwrap();
    dots.set_marker_size(3.0).unwrap();
    dots.set_colormap("RdBu_r").unwrap();
    dots.set_colormap_range(Some((0.0, 2.0))).unwrap();
    dots.set_colormap_colors(&["red", "blue"]).unwrap();
    bars.set_line_style(LineStyle::Dotted).unwrap();
    heat.set_colormap("Grey").unwrap();
    box3.set_zlim(-1.0, 1.0).unwrap();
    box3.set_light_mode(LightMode::Headlight).unwrap();
    box3.set_light_angles(30.0, 45.0).unwrap();
    box3.set_fog(0.4).unwrap();
    box3.colorbar(true).unwrap();
    box3.colorbar_label("height").unwrap();
    l3.set_depth_shade(true).unwrap();
    p3.set_depth_shade(false).unwrap();
    p3.set_marker_size(2.0).unwrap();
    surf.set_show_edges(true, Some(Color::rgb(1.0, 0.0, 0.0)))
        .unwrap();
    surf.set_contour_projection(true, 12).unwrap();
    surf.set_colormap("plasma").unwrap();
    surf.set_colormap_range(Some((-1.0, 1.0))).unwrap();
    surf.set_colormap_range(None).unwrap();
    other
        .batch(|b| {
            b.xlim(-1.0, 3.0)
                .ylim(0.0, 2.0)
                .xlabel("bx")
                .ylabel("by")
                .title("bt")
                .grid(true)
                .legend(false);
        })
        .unwrap();
    // Not properties: a style sheet, annotations, samples beside the
    // document, a knob.
    fig3.apply_style(crate::style::PlotStyle::Paper).unwrap();
    let opts = TextOptions {
        color: Some(Color::rgb(0.1, 0.2, 0.3)),
        halign: crate::style::HAlign::Center,
        ..Default::default()
    };
    let note = ax.text_with(1.0, 2.0, "note", &opts).unwrap();
    note.set_arrow(Some((1.5, 0.5))).unwrap();
    note.set_bbox(Some(TextBox {
        pad: 6.0,
        edge: Some(Color::rgb(1.0, 0.0, 0.0)),
        ..Default::default()
    }))
    .unwrap();
    note.set_halo(Some(Halo {
        color: Some(Color::rgb(0.0, 0.0, 0.0)),
        width: 3.0,
    }))
    .unwrap();
    note.set_rotation(30.0).unwrap();
    note.set_text("edited").unwrap();
    let plain = ax.text(0.5, 0.5, "plain").unwrap();
    plain.set_font_size(14.0).unwrap();
    plain.set_halo(Some(Halo::default())).unwrap(); // no colour: the one set before stays
    plain.set_visible(false).unwrap();
    other.text(0.0, 0.0, "gone").unwrap();
    other.clear_annotations().unwrap();
    other.text(0.2, 0.3, "after clear").unwrap();
    dots.set_color_values(&[0.5, 1.5, 1.0]).unwrap();
    line.set_data(&[1.7e9, 1.7e9 + 1.0, 1.7e9 + 2.0], &[0.0, 1.0, 0.5])
        .unwrap(); // sends an origin, inside the samples buffer
    fig.add_knob("gain", 0.5, 0.0, 1.0).unwrap();
    // A 2D axes' property on a 3D one is refused before anything is sent.
    assert!(box3.set_xscale(Scale::Log).is_err());
    let mut kinds = s.recorded_requests();
    kinds.sort_unstable();
    kinds.dedup();
    let docs = document(s, fig.id()) + "---\n" + &document(s, fig3.id());
    (kinds, docs)
}

#[test]
fn show_axes_reaches_the_figures() {
    let Some(s) = session("show_axes") else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    let fig = s.figure("flat").unwrap();
    let a = fig.subplot(1, 2, 1).unwrap();
    let b = fig.subplot(1, 2, 2).unwrap();
    let fig3 = s.figure("solid").unwrap();
    let box3 = fig3.subplot3d(1, 1, 1).unwrap();
    let hidden = |doc: String| doc.matches("axes_visible: false").count();
    assert_eq!(hidden(document(&s, fig.id())), 0);
    a.show_axes(false).unwrap();
    box3.show_axes(false).unwrap();
    b.batch(|b| {
        b.show_axes(false);
    })
    .unwrap();
    assert_eq!(hidden(document(&s, fig.id())), 2);
    assert_eq!(hidden(document(&s, fig3.id())), 1);
    a.show_axes(true).unwrap();
    assert_eq!(hidden(document(&s, fig.id())), 1);
}

/// `line` with its number, if it ends in one, to 12 digits: the last ones of
/// a sine depend on the platform's maths library.
fn rounded(line: &str) -> String {
    let Some((key, value)) = line.rsplit_once(": ") else {
        return line.to_owned();
    };
    match value.trim_end_matches(',').parse::<f64>() {
        Ok(v) if value.contains('.') => format!("{key}: {v:.11e}"),
        _ => line.to_owned(),
    }
}

/// `text` equals `rust/tests/data/<name>`, line by line.  The goldens hold
/// what the old `REQ_UPDATE_PROPERTY` / `REQ_UPDATE_BATCH` requests left in
/// the backend, recorded at protocol 1.2 when both kinds were sent and
/// compared (but for `legend()`, which did nothing then, and newer fields).
/// With `SPECTRA_UPDATE_GOLDEN=1` the file is rewritten instead.
fn check_golden(name: &str, text: &str) {
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("tests/data")
        .join(name);
    if std::env::var_os("SPECTRA_UPDATE_GOLDEN").is_some() {
        std::fs::write(&path, text).unwrap();
        return;
    }
    let golden = std::fs::read_to_string(&path).unwrap();
    let want: Vec<&str> = golden.lines().collect();
    let got: Vec<&str> = text.lines().collect();
    assert_eq!(got.len(), want.len(), "lines of tests/data/{name}");
    for (g, w) in got.iter().zip(&want) {
        assert_eq!(rounded(g), rounded(w), "differs from tests/data/{name}");
    }
}

/// The x values of the figure's only series, a line or scatter of doubles.
fn x_values(s: &Session, id: u64) -> Vec<f64> {
    use crate::generated::doc;
    let resp = get_document(s, id);
    let reply = flatbuffers::root::<fb::RespDocumentPayload>(&resp).unwrap();
    let block = reply.samples().unwrap().get(0).data().unwrap();
    let data = flatbuffers::root::<doc::SeriesData>(block.bytes()).unwrap();
    let x = match data.samples_type() {
        doc::SeriesSamples::LineData => data.samples_as_line_data().unwrap().x64(),
        _ => data.samples_as_scatter_data().unwrap().x64(),
    };
    let origin = data.x_offset();
    x.unwrap().iter().map(|v| origin + v).collect()
}

/// 24 hours after the first sample at 1 kHz: `f32` offsets merged there.
#[test]
fn the_backend_keeps_epoch_milliseconds_exact() {
    let Some(s) = session("epoch") else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    let mut t = vec![1.7e9];
    t.extend((0..200).map(|i| 1.7e9 + 86_400.0 + i as f64 * 1e-3));
    let y: Vec<f64> = (0..t.len()).map(|i| i as f64).collect();

    let set = s.figure("set").unwrap();
    set.subplot(1, 1, 1).unwrap().scatter(&t, &y).unwrap();
    assert_eq!(x_values(&s, set.id()), t);

    let streamed = s.figure("streamed").unwrap();
    let ax = streamed.subplot(1, 1, 1).unwrap();
    let line = ax.line(&[0.0f64; 0], &[0.0f64; 0]).unwrap();
    line.append(&t, &y).unwrap();
    assert_eq!(x_values(&s, streamed.id()), t);
}

#[test]
fn every_setter_by_id_gives_the_recorded_figures() {
    let Some(s) = session("every") else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    let (kinds, docs) = make_more(&s);
    let mut expected = vec![
        p::REQ_SET_SAMPLES,
        p::REQ_SET_PROPERTIES,
        p::REQ_SET_COLOR_VALUES,
        p::REQ_APPLY_STYLE,
        p::REQ_ADD_ANNOTATION,
        p::REQ_CLEAR_ANNOTATIONS,
        p::REQ_ADD_KNOB,
    ];
    expected.sort_unstable();
    assert_eq!(kinds, expected);
    check_golden("every_setter_doc_golden.txt", &docs);
    // The titles and annotations arrived; the cleared annotation is gone.
    for text in [
        "\"tab\"",
        "\"sup\"",
        "\"edited\"",
        "\"plain\"",
        "\"after clear\"",
    ] {
        assert!(docs.contains(text), "{text} is missing");
    }
    assert!(!docs.contains("\"gone\""));
}

#[test]
fn set_properties_gives_the_recorded_figures() {
    let Some(s) = session("some") else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    let (kinds, docs) = make(&s);
    assert_eq!(kinds, vec![p::REQ_SET_PROPERTIES]);
    check_golden("set_properties_doc_golden.txt", &docs);
    for text in [
        "\"first\"",
        "\"on the host\"",
        "\"on the twin\"",
        "\"twin y\"",
        "\"right line\"",
        "\"flat line\"",
        "\"in the box\"",
    ] {
        assert!(docs.contains(text), "{text} is missing");
    }
}
