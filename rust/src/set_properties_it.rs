//! The setters that send `REQ_SET_PROPERTIES` against a real backend: they
//! leave the backend's figures as the old requests did (`tests/data`).  Runs
//! only when
//! `SPECTRA_BACKEND_PATH` names a backend binary, like `tests/backend.rs`.

use crate::generated::fb;
use crate::protocol as p;
use crate::session::SessionOptions;
use crate::Session;

/// A backend of its own for test `tag` (tests run in parallel).
fn session(tag: &str) -> Option<Session> {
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

#[derive(Debug, PartialEq)]
struct AxesSeen {
    limits: [f64; 4],
    title: String,
    xlabel: String,
    ylabel: String,
    grid: bool,
}

#[derive(Debug, PartialEq)]
struct SeriesSeen {
    name: String,
    rgba: [f32; 4],
    palette: i32,
    letter: u8,
    visible: bool,
    opacity: f32,
    width: f32,
}

/// The backend's snapshot reply.  Not verified: the old snapshot writes an
/// empty `[double]` vector (hidden ticks) only 4-aligned, which the verifier
/// refuses, and reading it is safe (scalars are read byte by byte).
fn snapshot(payload: &[u8]) -> fb::StateSnapshotPayload<'_> {
    assert_eq!(payload[0], p::PAYLOAD_FORMAT_FLATBUFFERS);
    // SAFETY: the backend's own reply, a valid FlatBuffer but for that alignment.
    unsafe { flatbuffers::root_unchecked::<fb::StateSnapshotPayload>(&payload[1..]) }
}

/// The backend's figure `id`, as its snapshot has it.
fn seen(s: &Session, id: u64) -> (Vec<AxesSeen>, Vec<SeriesSeen>) {
    let resp = s.request(p::REQ_GET_SNAPSHOT, &[]).unwrap();
    let snap = snapshot(&resp.payload);
    let fig = snap
        .figures()
        .unwrap()
        .iter()
        .find(|f| f.figure_id() == id)
        .expect("the figure is in the snapshot");
    let axes = fig
        .axes()
        .unwrap()
        .iter()
        .map(|a| AxesSeen {
            limits: [a.x_min(), a.x_max(), a.y_min(), a.y_max()],
            title: a.title().unwrap_or_default().into(),
            xlabel: a.x_label().unwrap_or_default().into(),
            ylabel: a.y_label().unwrap_or_default().into(),
            grid: a.grid_visible(),
        })
        .collect();
    let series = fig
        .series()
        .map(|v| {
            v.iter()
                .map(|s| SeriesSeen {
                    name: s.name().unwrap_or_default().into(),
                    rgba: [s.color_r(), s.color_g(), s.color_b(), s.color_a()],
                    palette: s.color_index(),
                    letter: s.color_letter(),
                    visible: s.visible(),
                    opacity: s.opacity(),
                    width: s.line_width(),
                })
                .collect()
        })
        .unwrap_or_default();
    (axes, series)
}

/// Figure `id` as the backend holds it (`REQ_GET_DOCUMENT` with samples):
/// its `FigureDoc`, then each samples block, as Debug text.
fn document(s: &Session, id: u64) -> String {
    use crate::generated::doc;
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
    let reply = flatbuffers::root::<fb::RespDocumentPayload>(&resp.payload[1..]).unwrap();
    assert_eq!(reply.figure_id(), id);
    // Not verified: the backend writes every default (doc::encode), the type
    // of an absent union too (NONE, no value), which the Rust verifier refuses
    // as inconsistent; reading it is safe.
    // SAFETY: the backend's own document, which its C++ verifier accepts.
    let figure =
        unsafe { flatbuffers::root_unchecked::<doc::FigureDoc>(reply.doc().unwrap().bytes()) };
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

type Seen = (
    (Vec<AxesSeen>, Vec<SeriesSeen>),
    (Vec<AxesSeen>, Vec<SeriesSeen>),
);

/// The same changes, on a 2D figure (two axes and a twin) and a figure with
/// a 2D axes and a 3D box; the message types sent, and both figures'
/// documents.
fn make(s: &Session) -> (Vec<u16>, Seen, String) {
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
    // No width: nothing is sent.
    for no_width in [&dots, &stem, &band, &bars, &iso, &p3, &surf] {
        no_width.set_line_width(4.0).unwrap();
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
    (kinds, (seen(s, fig.id()), seen(s, fig3.id())), docs)
}

/// All the snapshot holds of figure `id` but its id: the figure's own
/// properties, then every axes and series, as Debug text.
fn whole(s: &Session, id: u64) -> Vec<String> {
    let resp = s.request(p::REQ_GET_SNAPSHOT, &[]).unwrap();
    let snap = snapshot(&resp.payload);
    let fig = snap
        .figures()
        .unwrap()
        .iter()
        .find(|f| f.figure_id() == id)
        .expect("the figure is in the snapshot");
    let own = (
        fig.title(),
        fig.suptitle(),
        fig.constrained_layout(),
        fig.share_x(),
        fig.share_y(),
    );
    let mut out = vec![format!("{own:?}")];
    out.extend(fig.axes().unwrap().iter().map(|a| format!("{a:?}")));
    out.extend(fig.series().unwrap().iter().map(|x| format!("{x:?}")));
    out
}

/// Every other setter that sets a document property, on a 2D and a 3D
/// figure; the message types sent, and both figures' documents.
fn make_more(s: &Session) -> (Vec<u16>, (Vec<String>, Vec<String>), String) {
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
        .unwrap(); // sends an origin
    fig.add_knob("gain", 0.5, 0.0, 1.0).unwrap();
    // A 2D axes' property on a 3D one is refused before anything is sent.
    assert!(box3.set_xscale(Scale::Log).is_err());
    let mut kinds = s.recorded_requests();
    kinds.sort_unstable();
    kinds.dedup();
    let docs = document(s, fig.id()) + "---\n" + &document(s, fig3.id());
    (kinds, (whole(s, fig.id()), whole(s, fig3.id())), docs)
}

/// `text` equals `rust/tests/data/<name>`, line by line.  The goldens hold
/// what the old `REQ_UPDATE_PROPERTY` / `REQ_UPDATE_BATCH` requests left in
/// the backend, recorded at protocol 1.2 when both kinds were sent and
/// compared.  With `SPECTRA_UPDATE_GOLDEN=1` the file is rewritten instead.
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
        assert_eq!(g, w, "differs from tests/data/{name}");
    }
}

#[test]
fn every_setter_by_id_gives_the_recorded_figures() {
    let Some(s) = session("every") else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    let (kinds, new, docs) = make_more(&s);
    let mut expected = vec![
        p::REQ_SET_DATA,
        p::REQ_SET_PROPERTIES,
        p::REQ_SET_COLOR_VALUES,
        p::REQ_APPLY_STYLE,
        p::REQ_ADD_ANNOTATION,
        p::REQ_CLEAR_ANNOTATIONS,
        p::REQ_ADD_KNOB,
        p::REQ_SET_DATA_ORIGIN,
    ];
    expected.sort_unstable();
    assert_eq!(kinds, expected);
    check_golden(
        "every_setter_golden.txt",
        &format!("{}\n---\n{}\n", new.0.join("\n"), new.1.join("\n")),
    );
    check_golden("every_setter_doc_golden.txt", &docs);
    let flat = &new.0;
    assert!(
        flat[0].contains("\"tab\"") && flat[0].contains("\"sup\""),
        "{}",
        flat[0]
    );
    // The annotations, the origin and the colour values arrived.
    assert!(
        flat[1].contains("\"edited\"") && flat[1].contains("\"plain\""),
        "{}",
        flat[1]
    );
    assert!(flat[2].contains("\"after clear\"") && !flat[2].contains("\"gone\""));
}

#[test]
fn set_properties_gives_the_recorded_figures() {
    let Some(s) = session("some") else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    let (kinds, new, docs) = make(&s);
    assert_eq!(kinds, vec![p::REQ_SET_PROPERTIES]);
    check_golden("set_properties_golden.txt", &format!("{new:#?}\n"));
    check_golden("set_properties_doc_golden.txt", &docs);

    let ((axes, series), (axes3, series3)) = new;
    assert_eq!(
        (axes[0].xlabel.as_str(), axes[0].ylabel.as_str()),
        ("x", "y")
    );
    assert!(!axes[0].grid);
    assert_eq!(axes[0].limits, [-2.0, 8.5, -1.0, 3.0]);
    assert_eq!(series[0].name, "first");
    assert_eq!(series[0].rgba, [0.25, 0.5, 0.75, 1.0]);
    assert_eq!(series[0].width, 3.5);
    assert_eq!(series[1].letter, b'r');
    assert!(!series[1].visible);
    assert_eq!(series[2].palette, 3);
    assert_eq!(series[2].opacity, 0.5);
    // axes: [left, right, twin]; series in the order they were added.
    assert_eq!(axes[1].title, "right");
    assert_eq!(axes[1].limits, [0.5, 1.5, -5.0, 5.0]);
    assert_eq!(axes[2].ylabel, "twin y");
    assert_eq!(&axes[2].limits[2..], &[4.0, 7.0]);
    assert_eq!(axes[0].title, "on the host");
    assert_eq!(series[4].name, "on the twin");
    assert_eq!(
        (series[5].name.as_str(), series[5].letter),
        ("right line", b'g')
    );
    assert_eq!(axes3[0].title, "flat");
    assert_eq!(series3[0].name, "flat line");
    assert_eq!(axes3[1].title, "box");
    assert_eq!(axes3[1].limits, [-4.0, 4.0, -3.0, 3.0]);
    assert!(!axes3[1].grid);
    assert_eq!(
        (series3[1].name.as_str(), series3[1].width),
        ("in the box", 5.5)
    );
}
