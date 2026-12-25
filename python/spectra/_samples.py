"""Series samples as SeriesData buffers for REQ_SET_SAMPLES (protocol 2.0).

One function per series type writes the doc_state.fbs SeriesData table by
hand: the double-precision x/y origins (slots 0 and 1; a sample's value is
origin + sample) and the samples union (type byte in slot 2, the member
table in slot 3).  The union type values follow the SeriesSamples
declaration order: LineData = 1 ... MeshData = 16.

Values may be lists or NumPy arrays; 2-D arrays flatten row-major.  The
buffers have no file identifier: they are the ``samples`` payload of
REQ_SET_SAMPLES (0x0516), chunked as the protocol describes.
"""

import math
import struct
from typing import List

import flatbuffers


def _r32(v: float) -> float:
    """``v`` rounded to float32, as NumPy does (out of range -> +-inf)."""
    v = float(v)
    try:
        return struct.unpack("<f", struct.pack("<f", v))[0]
    except OverflowError:   # beyond float32 range, before rounding
        return math.copysign(math.inf, v)


def _flat(values) -> List[float]:
    """Nested lists / tuples flattened row-major, as floats."""
    out: List[float] = []
    stack = [iter(values)]
    while stack:
        for v in stack[-1]:
            if isinstance(v, (list, tuple)):
                stack.append(iter(v))
                break
            out.append(float(v))
        else:
            stack.pop()
    return out


def _builder(*values) -> flatbuffers.Builder:
    """A builder with room for @p values: growing copies all of it.  float32
    arrays take 4 bytes a value, others up to 8; at the 2 GB a builder can hold
    the guess is cut, since the values may still fit as float32."""
    size = 256
    for v in values:
        if v is not None:
            size += getattr(v, "nbytes", None) or 8 * len(v)
    return flatbuffers.Builder(min(size, flatbuffers.Builder.MAX_BUFFER_SIZE // 2))


def _vec(builder: flatbuffers.Builder, values) -> int:
    """A float32 vector of @p values (2-D arrays flatten row-major).  NumPy is
    optional: without it, the values are written one by one."""
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        with np.errstate(over="ignore"):
            arr = np.ascontiguousarray(np.ravel(values), dtype=np.float32)
        return builder.CreateNumpyVector(arr)
    flat = _flat(values)
    builder.StartVector(4, len(flat), 4)
    for v in reversed(flat):
        builder.PrependFloat32(_r32(v))
    return builder.EndVector()


def fits_float32(values) -> bool:
    """Whether float32 holds every one of @p values (1-D) exactly."""
    try:
        import numpy as np
    except ImportError:
        return all(v != v or _r32(v) == v for v in map(float, values))
    if getattr(values, "dtype", None) == np.float32:
        return True
    arr = np.asarray(values, dtype=np.float64)
    with np.errstate(over="ignore", invalid="ignore"):
        same = arr.astype(np.float32) == arr
        return bool(same.all() or (same | np.isnan(arr)).all())


def vec64(builder: flatbuffers.Builder, values) -> int:
    """A float64 vector of @p values (1-D)."""
    try:
        import numpy as np
    except ImportError:
        builder.StartVector(8, len(values), 8)
        for v in reversed(values):
            builder.PrependFloat64(float(v))
        return builder.EndVector()
    return builder.CreateNumpyVector(np.ascontiguousarray(values, dtype=np.float64))


def _xy(builder: flatbuffers.Builder, x, y):
    """The x and y samples of a line or scatter: ((x, y), (x64, y64)) offsets.
    Each axis is written as float32, or as float64 when that would round it;
    the other offset is 0."""
    pairs = [(_vec(builder, v), 0) if fits_float32(v) else (0, vec64(builder, v))
             for v in (x, y)]
    return tuple(zip(*pairs))


def _add_offsets(builder: flatbuffers.Builder, first_slot: int, offsets) -> None:
    for slot, off in enumerate(offsets, first_slot):
        if off:
            builder.PrependUOffsetTRelativeSlot(slot, off, 0)


def _finish(builder: flatbuffers.Builder, samples_type: int, samples_off: int,
            x_offset: float, y_offset: float) -> bytes:
    """Finish the buffer: SeriesData with its union member at slot 3."""
    builder.StartObject(4)
    builder.PrependFloat64Slot(0, float(x_offset), 0.0)
    builder.PrependFloat64Slot(1, float(y_offset), 0.0)
    builder.PrependUint8Slot(2, samples_type, 0)
    builder.PrependUOffsetTRelativeSlot(3, samples_off, 0)
    builder.Finish(builder.EndObject())
    return bytes(memoryview(builder.Bytes)[builder.Head():])   # one copy, Output() makes two


def line(x, y, x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """LineData {x, y, x64, y64} (union type 1)."""
    builder = _builder(x, y)
    f32, f64 = _xy(builder, x, y)
    builder.StartObject(4)
    _add_offsets(builder, 0, f32)
    _add_offsets(builder, 2, f64)
    return _finish(builder, 1, builder.EndObject(), x_offset, y_offset)


def scatter(x, y, x_offset: float = 0.0, y_offset: float = 0.0,
            color_values=None) -> bytes:
    """ScatterData {x, y, color_values, x64, y64} (union type 2).  color_values
    is omitted unless given; later updates go by REQ_SET_COLOR_VALUES."""
    builder = _builder(x, y, color_values)
    f32, f64 = _xy(builder, x, y)
    c_off = _vec(builder, color_values) if color_values is not None else 0
    builder.StartObject(5)
    _add_offsets(builder, 0, f32)
    _add_offsets(builder, 2, (c_off,))
    _add_offsets(builder, 3, f64)
    return _finish(builder, 2, builder.EndObject(), x_offset, y_offset)


def _floats_and_doubles(builder: flatbuffers.Builder, arrays):
    """The float32 vectors of @p arrays (1-D or 2-D), and a float64 one beside
    each that float32 would round (else 0): ((x, y, z), (x64, y64, z64))."""
    f32, f64 = [], []
    for values in arrays:
        flat = values.ravel() if hasattr(values, "ravel") else _flat(values)
        f32.append(_vec(builder, flat))
        f64.append(0 if fits_float32(flat) else vec64(builder, flat))
    return f32, f64


def _xyz(samples_type: int, first64: int, arrays, x_offset: float, y_offset: float) -> bytes:
    """A table of three float32 vectors from slot 0 and their float64 ones from
    @p first64."""
    builder = _builder(*arrays)
    f32, f64 = _floats_and_doubles(builder, arrays)
    builder.StartObject(first64 + 3)
    _add_offsets(builder, 0, f32)
    _add_offsets(builder, first64, f64)
    return _finish(builder, samples_type, builder.EndObject(), x_offset, y_offset)


def line3d(x, y, z, x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """Line3DData {x, y, z, x64, y64, z64} (union type 13); mesh series use it too."""
    return _xyz(13, 3, (x, y, z), x_offset, y_offset)


def scatter3d(x, y, z, x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """Scatter3DData {x, y, z, color_values, sizes, x64, y64, z64} (union type 14);
    color values and sizes omitted."""
    return _xyz(14, 5, (x, y, z), x_offset, y_offset)


def surface(x_grid, y_grid, z, x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """SurfaceData {x_grid, y_grid, z, x_grid64, y_grid64, z64} (union type 15).
    x_grid holds the cols x values, y_grid the rows y values, z is rows * cols,
    z[row * cols + col]."""
    return _xyz(15, 3, (x_grid, y_grid, z), x_offset, y_offset)


def mesh(vertices, indices) -> bytes:
    """MeshData {vertices, indices, vertices64} (union type 16).  vertices holds
    x, y, z, nx, ny, nz of each vertex, indices three vertices of each triangle."""
    builder = _builder(vertices, indices)
    v_off = _vec(builder, vertices)
    v64_off = 0 if fits_float32(vertices) else vec64(builder, vertices)
    try:
        import numpy as np
    except ImportError:
        builder.StartVector(4, len(indices), 4)
        for k in reversed(indices):
            builder.PrependUint32(k)
        i_off = builder.EndVector()
    else:
        i_off = builder.CreateNumpyVector(np.asarray(indices, dtype=np.uint32))
    builder.StartObject(3)
    _add_offsets(builder, 0, (v_off, i_off, v64_off))
    return _finish(builder, 16, builder.EndObject(), 0.0, 0.0)


def bar(positions, heights, x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """BarData {positions, heights} (union type 10)."""
    builder = flatbuffers.Builder(64)
    pos_off = _vec(builder, positions)
    h_off = _vec(builder, heights)
    builder.StartObject(2)
    builder.PrependUOffsetTRelativeSlot(0, pos_off, 0)
    builder.PrependUOffsetTRelativeSlot(1, h_off, 0)
    return _finish(builder, 10, builder.EndObject(), x_offset, y_offset)


def histogram(values, x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """HistogramData {values} (union type 9); the raw values, bins are a property."""
    builder = flatbuffers.Builder(64)
    values_off = _vec(builder, values)
    builder.StartObject(1)
    builder.PrependUOffsetTRelativeSlot(0, values_off, 0)
    return _finish(builder, 9, builder.EndObject(), x_offset, y_offset)


def band(x, lower, upper, x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """BandData {x, lower, upper} (union type 6)."""
    builder = flatbuffers.Builder(64)
    x_off = _vec(builder, x)
    lo_off = _vec(builder, lower)
    up_off = _vec(builder, upper)
    builder.StartObject(3)
    builder.PrependUOffsetTRelativeSlot(0, x_off, 0)
    builder.PrependUOffsetTRelativeSlot(1, lo_off, 0)
    builder.PrependUOffsetTRelativeSlot(2, up_off, 0)
    return _finish(builder, 6, builder.EndObject(), x_offset, y_offset)


def stem(x, y, x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """StemData {x, y} (union type 11)."""
    builder = flatbuffers.Builder(64)
    x_off = _vec(builder, x)
    y_off = _vec(builder, y)
    builder.StartObject(2)
    builder.PrependUOffsetTRelativeSlot(0, x_off, 0)
    builder.PrependUOffsetTRelativeSlot(1, y_off, 0)
    return _finish(builder, 11, builder.EndObject(), x_offset, y_offset)


def box(boxes, x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """BoxPlotData {boxes} (union type 7).  Each box is a dict with position,
    median, q1, q3, whisker_low, whisker_high, outliers (may be empty) and
    count (0 = unknown)."""
    builder = flatbuffers.Builder(64)
    stats = []
    for b in boxes:
        out_off = _vec(builder, b["outliers"])
        builder.StartObject(8)
        builder.PrependFloat32Slot(0, float(b["position"]), 0.0)
        builder.PrependFloat32Slot(1, float(b["median"]), 0.0)
        builder.PrependFloat32Slot(2, float(b["q1"]), 0.0)
        builder.PrependFloat32Slot(3, float(b["q3"]), 0.0)
        builder.PrependFloat32Slot(4, float(b["whisker_low"]), 0.0)
        builder.PrependFloat32Slot(5, float(b["whisker_high"]), 0.0)
        builder.PrependUOffsetTRelativeSlot(6, out_off, 0)
        builder.PrependUint32Slot(7, int(b.get("count", 0)), 0)
        stats.append(builder.EndObject())
    builder.StartVector(4, len(stats), 4)
    for off in reversed(stats):
        builder.PrependUOffsetTRelative(off)
    boxes_off = builder.EndVector()
    builder.StartObject(1)
    builder.PrependUOffsetTRelativeSlot(0, boxes_off, 0)
    return _finish(builder, 7, builder.EndObject(), x_offset, y_offset)


def violin(violins, x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """ViolinData {violins} (union type 8).  Each violin is (position, values)."""
    builder = flatbuffers.Builder(64)
    items = []
    for position, values in violins:
        values_off = _vec(builder, values)
        builder.StartObject(2)
        builder.PrependFloat32Slot(0, float(position), 0.0)
        builder.PrependUOffsetTRelativeSlot(1, values_off, 0)
        items.append(builder.EndObject())
    builder.StartVector(4, len(items), 4)
    for off in reversed(items):
        builder.PrependUOffsetTRelative(off)
    violins_off = builder.EndVector()
    builder.StartObject(1)
    builder.PrependUOffsetTRelativeSlot(0, violins_off, 0)
    return _finish(builder, 8, builder.EndObject(), x_offset, y_offset)


def image(cols: int, rows: int, channels: int, values,
          x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """ImageData {cols, rows, channels, values} (union type 4).  values are
    rows * cols * channels, row-major, RGBA interleaved when channels = 4."""
    builder = flatbuffers.Builder(64)
    values_off = _vec(builder, values)
    builder.StartObject(4)
    builder.PrependUint32Slot(0, int(cols), 0)
    builder.PrependUint32Slot(1, int(rows), 0)
    builder.PrependUint8Slot(2, int(channels), 1)
    builder.PrependUOffsetTRelativeSlot(3, values_off, 0)
    return _finish(builder, 4, builder.EndObject(), x_offset, y_offset)


def contour(cols: int, rows: int, z, x_coords=None, y_coords=None,
            x_offset: float = 0.0, y_offset: float = 0.0) -> bytes:
    """ContourData {cols, rows, z, x_coords, y_coords} (union type 5).  The
    coord vectors only for explicit rectilinear coordinates; otherwise the
    extent applies."""
    builder = flatbuffers.Builder(64)
    z_off = _vec(builder, z)
    x_off = _vec(builder, x_coords) if x_coords is not None else 0
    y_off = _vec(builder, y_coords) if y_coords is not None else 0
    builder.StartObject(5 if y_off else (4 if x_off else 3))
    builder.PrependUint32Slot(0, int(cols), 0)
    builder.PrependUint32Slot(1, int(rows), 0)
    builder.PrependUOffsetTRelativeSlot(2, z_off, 0)
    if x_off:
        builder.PrependUOffsetTRelativeSlot(3, x_off, 0)
    if y_off:
        builder.PrependUOffsetTRelativeSlot(4, y_off, 0)
    return _finish(builder, 5, builder.EndObject(), x_offset, y_offset)


def auto_levels(zmin: float, zmax: float, n: int, cover_range: bool) -> List[float]:
    """Nice level values over [zmin, zmax]: the C++ contour::auto_levels.

    Steps of 1, 2, 2.5, 5 or 10 times a power of ten; cover_range keeps the
    values in [zmin, zmax] and pads a flat range to +-0.5 at least.  At most
    1000 values."""
    # The C++ takes float bounds: round them the same way.
    zmin = _r32(zmin)
    zmax = _r32(zmax)
    out: List[float] = []
    if not math.isfinite(zmin) or not math.isfinite(zmax) or n < 1:
        return out
    if zmax < zmin:
        zmin, zmax = zmax, zmin
    lo, hi = zmin, zmax
    rng = hi - lo
    if not rng > max(abs(lo), abs(hi)) * 1e-12:
        if cover_range:
            pad = max(abs(lo) * 0.05, 0.5)
            return [_r32(lo - pad), _r32(lo + pad)]
        return out
    raw = rng / float(n)
    mag = 10.0 ** math.floor(math.log10(raw))
    step = 10.0 * mag
    for m in (1.0, 2.0, 2.5, 5.0, 10.0):
        if m * mag >= raw * (1.0 - 1e-9):
            step = m * mag
            break
    eps = step * 1e-9
    k0 = math.floor(lo / step + 1e-9) if cover_range else math.ceil(lo / step - 1e-9)
    k1 = math.ceil(hi / step - 1e-9) if cover_range else math.floor(hi / step + 1e-9)
    k = float(k0)
    while k <= k1 + 0.5:
        v = k * step
        if abs(v) < eps:
            v = 0.0
        if not cover_range and (v <= lo + eps or v >= hi - eps):
            k += 1.0
            continue
        out.append(_r32(v))
        if len(out) > 1000:
            break
        k += 1.0
    return out
