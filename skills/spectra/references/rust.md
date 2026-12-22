# Rust patterns

Data can be slices, `Vec`s or arrays of `f64`, `f32` or integers; the `ndarray` feature adds
`ndarray` arrays. Use the same release for the crate and the installed backend.

## What an `Axes` can draw

`line`, `plot`, `plot_y`, `scatter`, `step`, `stairs`, `fplot`, `hline`, `vline`, `bar`, `barh`,
`bar_categories`, `hist`, `boxplot`, `violin`, `fill_between`, `stem`, `errorbar`, `imshow`,
`imshow_rgba`, `heatmap`, `contour`, `contourf`, `line3d`, `scatter3d`, `surface`,
`surface_mesh`, `text`, `annotate`, `subscribe_topic`. Many have a `_with` form that takes an
options struct, such as `hist_with` and `HistOptions`.

- Axes: `set_title`, `set_xlabel`, `set_xlim`, `autoscale`, `set_xscale(Scale::Log)`,
  `set_xaxis_datetime`, `set_xticks`, `grid`, `legend`, `colorbar`, `twinx`, `batch`, `clear`.
- Series: `set_data`, `append`, `set_color("tab:orange")`, `set_line_width`, `set_line_style`,
  `set_marker`, `set_colormap`, `set_opacity`, `set_visible`, `remove`.
- Figure: `subplot`, `subplot3d`, `subplots`, `suptitle`, `apply_style(PlotStyle::Paper)`,
  `show_as_tab_of`, `to_png`, `to_svg`, `add_knob`, `animate`.
- Session: `figure`, `figure_sized`, `list_topics`, `knob`, `poll_events`, `show`.

```rust
use spectra_plot::{linspace, PlotStyle, Scale, Session};

fn main() -> spectra_plot::Result<()> {
    let session = Session::new()?;
    let fig = session.figure_sized("Overview", 1400, 500)?;
    fig.apply_style(PlotStyle::Paper)?;
    let x = linspace(1.0, 100.0, 200);
    let y: Vec<f64> = x.iter().map(|v| v * v).collect();
    let left = fig.subplot(1, 2, 1)?;
    left.plot(&x, &y, "g-")?;
    left.set_xscale(Scale::Log)?.set_yscale(Scale::Log)?;
    let right = fig.subplot3d(1, 2, 2)?;
    let g = linspace(-2.0, 2.0, 40);
    let z: Vec<f64> = g.iter().flat_map(|b| g.iter().map(move |a| (-a * a - b * b).exp())).collect();
    right.surface(&g, &g, &z)?.set_colormap("viridis")?;
    fig.savefig("overview.png")?;
    Ok(())
}
```

## Files without a window

```rust
use spectra_plot::{linspace, Session};

fn main() -> spectra_plot::Result<()> {
    let session = Session::new()?;
    let fig = session.figure("Report")?;
    let ax = fig.subplot(1, 1, 1)?;
    let x = linspace(0.0, 10.0, 200);
    let y: Vec<f64> = x.iter().map(|v| v.cos()).collect();
    ax.plot(&x, &y, "b-")?.set_label("cos")?;
    fig.savefig("report.png")?;
    fig.savefig("report.pdf")?;
    Ok(())                         // never shown, so no display is needed
}
```

`savefig` uses the theme saved in the Spectra settings, which is dark by default. For a light
file with a set size:

```rust
use spectra_plot::{ExportOptions, Session};

fn main() -> spectra_plot::Result<()> {
    let session = Session::new()?;
    let fig = session.figure("Light")?;
    fig.subplot(1, 1, 1)?.plot(&[0.0, 1.0, 2.0], &[0.0, 1.0, 4.0], "b-o")?;
    let opts = ExportOptions { width: 1920, height: 1080, theme: "light".into(), ..Default::default() };
    fig.savefig_with("light.png", &opts)?;
    Ok(())
}
```

## Live loop

```rust
use spectra_plot::{FramePacer, Session};

fn main() -> spectra_plot::Result<()> {
    let session = Session::new()?;
    let fig = session.figure("Live")?;
    let ax = fig.subplot(1, 1, 1)?;
    let line = ax.line(&[0.0f64; 0], &[0.0f64; 0])?;
    line.set_label("signal")?;
    fig.show()?;
    let mut pacer = FramePacer::new(60.0);
    let mut t = 0.0;
    while fig.is_visible() {
        t += pacer.pace(&session)?;
        line.append(&[t], &[(t * 2.0).sin()])?;
    }
    Ok(())
}
```

## A slider that drives an animation

```rust
use spectra_plot::{linspace, Session};

fn main() -> spectra_plot::Result<()> {
    let session = Session::new()?;
    let fig = session.figure("Slider")?;
    let ax = fig.subplot(1, 1, 1)?;
    ax.set_xlim(0.0, 10.0)?.set_ylim(-1.5, 1.5)?;
    fig.add_knob("speed", 1.0, 0.0, 5.0)?;               // name, start, min, max
    let x = linspace(0.0, 10.0, 400);
    let wave = ax.line(&x, &x)?;
    let knobs = session.clone();
    let mut phase = 0.0;
    fig.animate(60.0, 0.0, move |frame| {                // fps, duration (0 = until closed)
        let speed = knobs.knob("speed").ok().flatten().unwrap_or(1.0) as f64;
        phase += speed * frame.dt as f64;
        let y: Vec<f64> = x.iter().map(|v| (v - phase).sin()).collect();
        let _ = wave.set_data(&x, &y);
    })?;
    session.show()
}
```

## Topics

```rust
use spectra_plot::{Publisher, Session};

fn main() -> spectra_plot::Result<()> {
    let session = Session::new()?;
    let mut publisher = Publisher::new("imu/accel_x")?;
    for i in 0..100 {
        publisher.publish(i as f64 * 0.01, 9.8)?;
    }
    let ax = session.figure("Topic")?.subplot(1, 1, 1)?;
    ax.subscribe_topic("imu/accel_x")?;
    session.show()
}
```

Examples: https://github.com/danlil240/Spectra/tree/main/rust/examples
