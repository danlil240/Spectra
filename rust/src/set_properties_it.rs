//! The setters that send `REQ_SET_PROPERTIES` against a real backend: a 1.2
//! backend gets the new message, an older one the old requests, and both
//! leave the backend's figure the same.  Runs only when
//! `SPECTRA_BACKEND_PATH` names a backend binary, like `tests/backend.rs`.

use crate::generated::fb;
use crate::protocol as p;
use crate::session::SessionOptions;
use crate::Session;

fn session() -> Option<Session> {
    std::env::var_os("SPECTRA_BACKEND_PATH")?;
    let sock = std::env::temp_dir().join(format!("spectra-rust-unit-{}.sock", std::process::id()));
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

/// The backend's figure `id`, as its snapshot has it.
fn seen(s: &Session, id: u64) -> (Vec<AxesSeen>, Vec<SeriesSeen>) {
    let resp = s.request(p::REQ_GET_SNAPSHOT, &[]).unwrap();
    assert_eq!(resp.payload[0], p::PAYLOAD_FORMAT_FLATBUFFERS);
    let snap = flatbuffers::root::<fb::StateSnapshotPayload>(&resp.payload[1..]).unwrap();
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

type Seen = (
    (Vec<AxesSeen>, Vec<SeriesSeen>),
    (Vec<AxesSeen>, Vec<SeriesSeen>),
);

/// The same changes, on a 2D figure (two axes and a twin) and a figure with
/// a 2D axes and a 3D box; the message types sent.
fn make(s: &Session) -> (Vec<u16>, Seen) {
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
    // No width: a 1.2 backend gets nothing, an older one ignored it.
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
    (kinds, (seen(s, fig.id()), seen(s, fig3.id())))
}

#[test]
fn set_properties_matches_the_old_requests() {
    let Some(s) = session() else {
        eprintln!("SPECTRA_BACKEND_PATH not set: skipping");
        return;
    };
    assert!(s.backend_protocol() >= (1, 2));
    let (kinds, new) = make(&s);
    assert_eq!(kinds, vec![p::REQ_SET_PROPERTIES]);

    s.set_backend_protocol((1, 1));
    let (kinds, old) = make(&s);
    assert_eq!(kinds, vec![p::REQ_UPDATE_PROPERTY]);
    assert_eq!(new, old);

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
