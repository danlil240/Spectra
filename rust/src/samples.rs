//! Series samples writers for `REQ_SET_SAMPLES`: each function returns one
//! finished `SeriesData` FlatBuffers buffer (root table `SeriesData`, no file
//! identifier; schema `src/doc/schema/doc_state.fbs`), carrying the double
//! origins `x_offset`/`y_offset` (value = origin + sample) and the samples
//! union member of the series' type. The line/scatter/3D senders are wired in
//! `series`, the statistical ones in `axes`.

use flatbuffers::{FlatBufferBuilder, UnionWIPOffset, WIPOffset};

use crate::generated::doc as fb;

/// One box of a box plot, as the client computed it (schema `BoxStats`).
pub(crate) struct BoxStatsIn {
    pub position: f32,
    pub median: f32,
    pub q1: f32,
    pub q3: f32,
    pub whisker_low: f32,
    pub whisker_high: f32,
    pub outliers: Vec<f32>,
    pub count: u32,
}

/// Wrap a finished sample table as the `samples` union of a `SeriesData` root.
fn finish(
    mut fbb: FlatBufferBuilder<'_>,
    samples_type: fb::SeriesSamples,
    samples: WIPOffset<UnionWIPOffset>,
    x_offset: f64,
    y_offset: f64,
) -> Vec<u8> {
    let root = fb::SeriesData::create(
        &mut fbb,
        &fb::SeriesDataArgs {
            x_offset,
            y_offset,
            samples_type,
            samples: Some(samples),
        },
    );
    fbb.finish_minimal(root);
    fbb.finished_data().to_vec()
}

type Vector<'a, T> = Option<WIPOffset<flatbuffers::Vector<'a, T>>>;

/// The vectors of a field pair such as `x` and `x64`: the values as `f32`, or
/// as `f64` when that would round one.
pub(crate) fn axis<'a>(
    fbb: &mut FlatBufferBuilder<'a>,
    values: &[f64],
) -> (Vector<'a, f32>, Vector<'a, f64>) {
    if crate::data::fits_f32(values) {
        let floats: Vec<f32> = values.iter().map(|&v| v as f32).collect();
        (Some(fbb.create_vector(&floats)), None)
    } else {
        (None, Some(fbb.create_vector(values)))
    }
}

/// A 2D line: the samples' x and y values.
pub(crate) fn line(x: &[f64], y: &[f64], x_offset: f64, y_offset: f64) -> Vec<u8> {
    let mut fbb = FlatBufferBuilder::with_capacity(128 + 8 * (x.len() + y.len()));
    let (x, x64) = axis(&mut fbb, x);
    let (y, y64) = axis(&mut fbb, y);
    let data = fb::LineData::create(
        &mut fbb,
        &fb::LineDataArgs {
            x,
            y,
            x64,
            y64,
            ..Default::default()
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::LineData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// A 2D scatter: the samples' x and y values, with their colour values
/// (omit when none were set).
pub(crate) fn scatter(
    x: &[f64],
    y: &[f64],
    color_values: Option<&[f32]>,
    x_offset: f64,
    y_offset: f64,
) -> Vec<u8> {
    let mut fbb = FlatBufferBuilder::with_capacity(128 + 8 * (x.len() + y.len()));
    let (x, x64) = axis(&mut fbb, x);
    let (y, y64) = axis(&mut fbb, y);
    let colors = color_values.map(|c| fbb.create_vector(c));
    let data = fb::ScatterData::create(
        &mut fbb,
        &fb::ScatterDataArgs {
            x,
            y,
            color_values: colors,
            x64,
            y64,
            ..Default::default()
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::ScatterData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// The vectors of a 3D axis: always the values as `f32`, and beside them as `f64`
/// when that rounds one.
fn axis_3d<'a>(
    fbb: &mut FlatBufferBuilder<'a>,
    values: &[f64],
) -> (Vector<'a, f32>, Vector<'a, f64>) {
    let floats: Vec<f32> = values.iter().map(|&v| v as f32).collect();
    let doubles = (!crate::data::fits_f32(values)).then(|| fbb.create_vector(values));
    (Some(fbb.create_vector(&floats)), doubles)
}

/// A 3D line: the samples' x, y and z values.
pub(crate) fn line3d(x: &[f64], y: &[f64], z: &[f64], x_offset: f64, y_offset: f64) -> Vec<u8> {
    let mut fbb = FlatBufferBuilder::with_capacity(128 + 12 * (x.len() + y.len() + z.len()));
    let (x, x64) = axis_3d(&mut fbb, x);
    let (y, y64) = axis_3d(&mut fbb, y);
    let (z, z64) = axis_3d(&mut fbb, z);
    let data = fb::Line3DData::create(
        &mut fbb,
        &fb::Line3DDataArgs {
            x,
            y,
            z,
            x64,
            y64,
            z64,
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::Line3DData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// A 3D scatter: the samples' x, y and z values.
pub(crate) fn scatter3d(x: &[f64], y: &[f64], z: &[f64], x_offset: f64, y_offset: f64) -> Vec<u8> {
    let mut fbb = FlatBufferBuilder::with_capacity(128 + 12 * (x.len() + y.len() + z.len()));
    let (x, x64) = axis_3d(&mut fbb, x);
    let (y, y64) = axis_3d(&mut fbb, y);
    let (z, z64) = axis_3d(&mut fbb, z);
    let data = fb::Scatter3DData::create(
        &mut fbb,
        &fb::Scatter3DDataArgs {
            x,
            y,
            z,
            color_values: None,
            sizes: None,
            x64,
            y64,
            z64,
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::Scatter3DData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// A surface: the grid's x values, its y values, and the row-major z
/// (`z[row * cols + col]`, cols = x_grid size).
pub(crate) fn surface(
    x_grid: &[f64],
    y_grid: &[f64],
    z: &[f64],
    x_offset: f64,
    y_offset: f64,
) -> Vec<u8> {
    let mut fbb =
        FlatBufferBuilder::with_capacity(128 + 12 * (x_grid.len() + y_grid.len() + z.len()));
    let (x_grid, x_grid64) = axis_3d(&mut fbb, x_grid);
    let (y_grid, y_grid64) = axis_3d(&mut fbb, y_grid);
    let (z, z64) = axis_3d(&mut fbb, z);
    let data = fb::SurfaceData::create(
        &mut fbb,
        &fb::SurfaceDataArgs {
            x_grid,
            y_grid,
            z,
            x_grid64,
            y_grid64,
            z64,
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::SurfaceData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// Bars: each position with its height.
pub(crate) fn bar(positions: &[f32], heights: &[f32], x_offset: f64, y_offset: f64) -> Vec<u8> {
    let mut fbb = FlatBufferBuilder::with_capacity(128 + 4 * (positions.len() + heights.len()));
    let positions = fbb.create_vector(positions);
    let heights = fbb.create_vector(heights);
    let data = fb::BarData::create(
        &mut fbb,
        &fb::BarDataArgs {
            positions: Some(positions),
            heights: Some(heights),
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::BarData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// A histogram: the raw values (the bin count is a property).
pub(crate) fn histogram(values: &[f32], x_offset: f64, y_offset: f64) -> Vec<u8> {
    let mut fbb = FlatBufferBuilder::with_capacity(128 + 4 * values.len());
    let values = fbb.create_vector(values);
    let data = fb::HistogramData::create(
        &mut fbb,
        &fb::HistogramDataArgs {
            values: Some(values),
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::HistogramData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// A band: the x positions with their lower and upper bounds.
pub(crate) fn band(
    x: &[f32],
    lower: &[f32],
    upper: &[f32],
    x_offset: f64,
    y_offset: f64,
) -> Vec<u8> {
    let mut fbb = FlatBufferBuilder::with_capacity(128 + 4 * (x.len() + lower.len() + upper.len()));
    let xv = fbb.create_vector(x);
    let lo = fbb.create_vector(lower);
    let hi = fbb.create_vector(upper);
    let data = fb::BandData::create(
        &mut fbb,
        &fb::BandDataArgs {
            x: Some(xv),
            lower: Some(lo),
            upper: Some(hi),
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::BandData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// Stems: the x positions with their y values.
pub(crate) fn stem(x: &[f32], y: &[f32], x_offset: f64, y_offset: f64) -> Vec<u8> {
    let mut fbb = FlatBufferBuilder::with_capacity(128 + 4 * (x.len() + y.len()));
    let xv = fbb.create_vector(x);
    let yv = fbb.create_vector(y);
    let data = fb::StemData::create(
        &mut fbb,
        &fb::StemDataArgs {
            x: Some(xv),
            y: Some(yv),
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::StemData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// Box plots: one [`BoxStatsIn`] per box.
pub(crate) fn boxplot(boxes: &[BoxStatsIn], x_offset: f64, y_offset: f64) -> Vec<u8> {
    let cap = 128
        + boxes
            .iter()
            .map(|b| 64 + 4 * b.outliers.len())
            .sum::<usize>();
    let mut fbb = FlatBufferBuilder::with_capacity(cap);
    let offsets: Vec<_> = boxes
        .iter()
        .map(|b| {
            let outliers = fbb.create_vector(&b.outliers);
            fb::BoxStats::create(
                &mut fbb,
                &fb::BoxStatsArgs {
                    position: b.position,
                    median: b.median,
                    q1: b.q1,
                    q3: b.q3,
                    whisker_low: b.whisker_low,
                    whisker_high: b.whisker_high,
                    outliers: Some(outliers),
                    count: b.count,
                },
            )
        })
        .collect();
    let boxes = fbb.create_vector(&offsets);
    let data = fb::BoxPlotData::create(&mut fbb, &fb::BoxPlotDataArgs { boxes: Some(boxes) });
    finish(
        fbb,
        fb::SeriesSamples::BoxPlotData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// Violins: one `(position, values)` pair per violin.
pub(crate) fn violin(violins: &[(f32, Vec<f32>)], x_offset: f64, y_offset: f64) -> Vec<u8> {
    let cap = 128 + violins.iter().map(|(_, v)| 32 + 4 * v.len()).sum::<usize>();
    let mut fbb = FlatBufferBuilder::with_capacity(cap);
    let offsets: Vec<_> = violins
        .iter()
        .map(|(position, values)| {
            let values = fbb.create_vector(values);
            fb::ViolinValues::create(
                &mut fbb,
                &fb::ViolinValuesArgs {
                    position: *position,
                    values: Some(values),
                },
            )
        })
        .collect();
    let violins = fbb.create_vector(&offsets);
    let data = fb::ViolinData::create(
        &mut fbb,
        &fb::ViolinDataArgs {
            violins: Some(violins),
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::ViolinData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// An image: `cols * rows * channels` values, row-major, RGBA interleaved
/// when channels = 4.
pub(crate) fn image(
    cols: u32,
    rows: u32,
    channels: u8,
    values: &[f32],
    x_offset: f64,
    y_offset: f64,
) -> Vec<u8> {
    let mut fbb = FlatBufferBuilder::with_capacity(128 + 4 * values.len());
    let values = fbb.create_vector(values);
    let data = fb::ImageData::create(
        &mut fbb,
        &fb::ImageDataArgs {
            cols,
            rows,
            channels,
            values: Some(values),
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::ImageData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// Contours: the row-major `z` (`z[row * cols + col]`), with explicit
/// rectilinear coordinates when `coords` is `Some((x_coords, y_coords))`.
pub(crate) fn contour(
    cols: u32,
    rows: u32,
    z: &[f32],
    coords: Option<(&[f32], &[f32])>,
    x_offset: f64,
    y_offset: f64,
) -> Vec<u8> {
    let mut fbb = FlatBufferBuilder::with_capacity(128 + 4 * z.len());
    let zv = fbb.create_vector(z);
    let (x_coords, y_coords) = match coords {
        Some((xs, ys)) => (Some(fbb.create_vector(xs)), Some(fbb.create_vector(ys))),
        None => (None, None),
    };
    let data = fb::ContourData::create(
        &mut fbb,
        &fb::ContourDataArgs {
            cols,
            rows,
            z: Some(zv),
            x_coords,
            y_coords,
        },
    );
    finish(
        fbb,
        fb::SeriesSamples::ContourData,
        data.as_union_value(),
        x_offset,
        y_offset,
    )
}

/// Nice contour levels over `[zmin, zmax]`: an exact port of the C++
/// `contour::auto_levels` (`src/core/contour.cpp`, double math inside, f32
/// out). With `cover_range`, the levels cover the whole range; otherwise they
/// sit strictly inside it.
pub(crate) fn auto_levels(mut zmin: f32, mut zmax: f32, n: i32, cover_range: bool) -> Vec<f32> {
    let mut out: Vec<f32> = Vec::new();
    if !zmin.is_finite() || !zmax.is_finite() || n < 1 {
        return out;
    }
    if zmax < zmin {
        std::mem::swap(&mut zmin, &mut zmax);
    }
    let lo = zmin as f64;
    let hi = zmax as f64;
    let range = hi - lo;
    if range <= lo.abs().max(hi.abs()) * 1e-12 {
        if cover_range {
            let pad = (lo.abs() * 0.05).max(0.5);
            out = vec![(lo - pad) as f32, (lo + pad) as f32];
        }
        return out;
    }
    let raw = range / n as f64;
    let mag = 10.0f64.powf(raw.log10().floor());
    let mut step = 10.0 * mag;
    for m in [1.0, 2.0, 2.5, 5.0, 10.0] {
        if m * mag >= raw * (1.0 - 1e-9) {
            step = m * mag;
            break;
        }
    }
    let eps = step * 1e-9;
    let k0 = if cover_range {
        (lo / step + 1e-9).floor()
    } else {
        (lo / step - 1e-9).ceil()
    };
    let k1 = if cover_range {
        (hi / step - 1e-9).ceil()
    } else {
        (hi / step + 1e-9).floor()
    };
    let mut k = k0;
    while k <= k1 + 0.5 {
        let mut v = k * step;
        if v.abs() < eps {
            v = 0.0;
        }
        if !cover_range && (v <= lo + eps || v >= hi - eps) {
            k += 1.0;
            continue;
        }
        out.push(v as f32);
        if out.len() > 1000 {
            break;
        }
        k += 1.0;
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use flatbuffers::root;

    fn series(buf: &[u8]) -> fb::SeriesData<'_> {
        root::<fb::SeriesData>(buf).unwrap()
    }

    #[test]
    fn line_roundtrips() {
        let buf = line(&[0.0, 1.0, 2.0], &[3.0, 4.0, 5.0], 1.5, -2.5);
        let s = series(&buf);
        assert_eq!(s.samples_type(), fb::SeriesSamples::LineData);
        assert_eq!((s.x_offset(), s.y_offset()), (1.5, -2.5));
        let d = s.samples_as_line_data().unwrap();
        assert_eq!(
            d.x().unwrap().iter().collect::<Vec<_>>(),
            vec![0.0, 1.0, 2.0]
        );
        assert_eq!(
            d.y().unwrap().iter().collect::<Vec<_>>(),
            vec![3.0, 4.0, 5.0]
        );
    }

    #[test]
    fn doubles_only_where_f32_rounds() {
        let buf = line(&[0.1, 2.0], &[0.5, f64::NAN], 0.0, 0.0);
        let d = series(&buf).samples_as_line_data().unwrap();
        assert!(d.x().is_none() && d.y64().is_none());
        assert_eq!(d.x64().unwrap().iter().collect::<Vec<_>>(), vec![0.1, 2.0]);
        assert_eq!(d.y().unwrap().len(), 2);

        let buf = scatter(&[1.0, 2.0], &[0.1, 0.2], Some(&[0.1, 0.2]), 0.0, 0.0);
        let d = series(&buf).samples_as_scatter_data().unwrap();
        assert!(d.x64().is_none() && d.y().is_none());
        assert_eq!(d.x().unwrap().iter().collect::<Vec<_>>(), vec![1.0, 2.0]);
        assert_eq!(d.y64().unwrap().iter().collect::<Vec<_>>(), vec![0.1, 0.2]);
        assert_eq!(d.color_values().unwrap().len(), 2);
    }

    #[test]
    fn bar_roundtrips() {
        let buf = bar(&[0.0, 1.0], &[0.5, 1.5], 0.0, 0.0);
        let s = series(&buf);
        assert_eq!(s.samples_type(), fb::SeriesSamples::BarData);
        let d = s.samples_as_bar_data().unwrap();
        assert_eq!(
            d.positions().unwrap().iter().collect::<Vec<_>>(),
            vec![0.0, 1.0]
        );
        assert_eq!(
            d.heights().unwrap().iter().collect::<Vec<_>>(),
            vec![0.5, 1.5]
        );
    }

    #[test]
    fn boxplot_roundtrips() {
        let boxes = [
            BoxStatsIn {
                position: 1.0,
                median: 2.0,
                q1: 1.5,
                q3: 2.5,
                whisker_low: 0.5,
                whisker_high: 3.5,
                outliers: vec![4.5],
                count: 10,
            },
            BoxStatsIn {
                position: 2.0,
                median: 3.0,
                q1: 2.5,
                q3: 3.5,
                whisker_low: 2.0,
                whisker_high: 4.0,
                outliers: vec![],
                count: 0,
            },
        ];
        let buf = boxplot(&boxes, 0.25, 0.75);
        let s = series(&buf);
        assert_eq!(s.samples_type(), fb::SeriesSamples::BoxPlotData);
        assert_eq!((s.x_offset(), s.y_offset()), (0.25, 0.75));
        let d = s.samples_as_box_plot_data().unwrap();
        let got: Vec<_> = d.boxes().unwrap().iter().collect();
        assert_eq!(got.len(), 2);
        for (g, b) in got.iter().zip(&boxes) {
            assert_eq!(g.position(), b.position);
            assert_eq!(g.median(), b.median);
            assert_eq!(g.q1(), b.q1);
            assert_eq!(g.q3(), b.q3);
            assert_eq!(g.whisker_low(), b.whisker_low);
            assert_eq!(g.whisker_high(), b.whisker_high);
            assert_eq!(g.outliers().unwrap().iter().collect::<Vec<_>>(), b.outliers);
            assert_eq!(g.count(), b.count);
        }
    }

    #[test]
    fn violin_roundtrips() {
        let violins = [(1.0, vec![0.1, 0.2, 0.3]), (2.0, vec![0.4])];
        let buf = violin(&violins, 0.0, 0.0);
        let s = series(&buf);
        assert_eq!(s.samples_type(), fb::SeriesSamples::ViolinData);
        let d = s.samples_as_violin_data().unwrap();
        let got: Vec<_> = d.violins().unwrap().iter().collect();
        assert_eq!(got.len(), 2);
        for (g, (position, values)) in got.iter().zip(&violins) {
            assert_eq!(g.position(), *position);
            assert_eq!(g.values().unwrap().iter().collect::<Vec<_>>(), *values);
        }
    }

    #[test]
    fn image_roundtrips() {
        let buf = image(2, 3, 4, &[0.1, 0.2, 0.3, 0.4, 0.5, 0.6], 1.0, 2.0);
        let s = series(&buf);
        assert_eq!(s.samples_type(), fb::SeriesSamples::ImageData);
        assert_eq!((s.x_offset(), s.y_offset()), (1.0, 2.0));
        let d = s.samples_as_image_data().unwrap();
        assert_eq!((d.cols(), d.rows(), d.channels()), (2, 3, 4));
        assert_eq!(
            d.values().unwrap().iter().collect::<Vec<_>>(),
            vec![0.1, 0.2, 0.3, 0.4, 0.5, 0.6]
        );
    }

    #[test]
    fn contour_roundtrips() {
        let z = [1.0, 2.0, 3.0, 4.0];
        let buf = contour(2, 2, &z, None, 0.0, 0.0);
        let s = series(&buf);
        assert_eq!(s.samples_type(), fb::SeriesSamples::ContourData);
        let d = s.samples_as_contour_data().unwrap();
        assert_eq!((d.cols(), d.rows()), (2, 2));
        assert_eq!(d.z().unwrap().iter().collect::<Vec<_>>(), z);
        assert!(d.x_coords().is_none());
        assert!(d.y_coords().is_none());

        let buf = contour(2, 2, &z, Some((&[0.0, 1.0], &[-1.0, 1.0])), 0.5, 0.5);
        let s = series(&buf);
        let d = s.samples_as_contour_data().unwrap();
        assert_eq!((s.x_offset(), s.y_offset()), (0.5, 0.5));
        assert_eq!(d.z().unwrap().iter().collect::<Vec<_>>(), z);
        assert_eq!(
            d.x_coords().unwrap().iter().collect::<Vec<_>>(),
            vec![0.0, 1.0]
        );
        assert_eq!(
            d.y_coords().unwrap().iter().collect::<Vec<_>>(),
            vec![-1.0, 1.0]
        );
    }

    #[test]
    fn doubles_of_3d_series() {
        let north = [5_250_000.01, 5_250_000.02];
        let buf = line3d(&[0.5, 1.0], &north, &[0.1, 0.2], 0.0, 0.0);
        let d = series(&buf).samples_as_line_3_ddata().unwrap();
        // Floats for every backend, doubles beside those that floats round.
        assert_eq!(d.x().unwrap().get(0), 0.5);
        assert!(d.x64().is_none());
        assert_eq!(d.y().unwrap().get(0), north[0] as f32);
        assert_eq!(d.y64().unwrap().iter().collect::<Vec<_>>(), north);
        assert_eq!(d.z64().unwrap().get(1), 0.2);

        let buf = surface(&[0.0, 1.0], &north, &[0.1, 0.2, 0.3, 0.4], 0.0, 0.0);
        let d = series(&buf).samples_as_surface_data().unwrap();
        assert_eq!(d.y_grid64().unwrap().get(1), north[1]);
        assert_eq!(d.z64().unwrap().get(3), 0.4);
    }

    #[test]
    fn surface_roundtrips() {
        let buf = surface(&[0.0, 1.0], &[-1.0, 1.0], &[1.0, 2.0, 3.0, 4.0], 0.0, 0.0);
        let s = series(&buf);
        assert_eq!(s.samples_type(), fb::SeriesSamples::SurfaceData);
        let d = s.samples_as_surface_data().unwrap();
        assert_eq!(
            d.x_grid().unwrap().iter().collect::<Vec<_>>(),
            vec![0.0, 1.0]
        );
        assert_eq!(
            d.y_grid().unwrap().iter().collect::<Vec<_>>(),
            vec![-1.0, 1.0]
        );
        assert_eq!(
            d.z().unwrap().iter().collect::<Vec<_>>(),
            vec![1.0, 2.0, 3.0, 4.0]
        );
    }

    #[test]
    fn auto_levels_matches_the_cpp() {
        assert_eq!(
            auto_levels(0.0, 1.0, 5, true),
            vec![0.0, 0.2, 0.4, 0.6, 0.8, 1.0]
        );
        assert_eq!(auto_levels(0.0, 10.0, 4, false), vec![2.5, 5.0, 7.5]);
        assert_eq!(auto_levels(3.0, 3.0, 5, true), vec![2.5, 3.5]);
        assert!(auto_levels(f32::NAN, 1.0, 5, true).is_empty());
    }
}
