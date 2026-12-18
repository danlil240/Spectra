"""IPC payload codec mirroring src/ipc/codec.hpp.

All encode_* functions emit FlatBuffers (0x01 prefix) via _codec_fb.
PayloadEncoder remains for a few legacy write paths (chunked set-data, anim).
Decode functions auto-detect FlatBuffers vs legacy TLV and delegate to _codec_fb.
"""

import struct
from typing import List, Optional, Tuple

from . import _protocol as P
from . import _codec_fb as fb_codec


# ─── Encoder ──────────────────────────────────────────────────────────────────

class PayloadEncoder:
    """Builds a TLV byte buffer."""

    __slots__ = ("_buf",)

    def __init__(self) -> None:
        self._buf = bytearray()

    def put_u16(self, tag: int, val: int) -> None:
        self._buf.append(tag & 0xFF)
        self._buf.extend(struct.pack("<I", 2))
        self._buf.extend(struct.pack("<H", val & 0xFFFF))

    def put_u32(self, tag: int, val: int) -> None:
        self._buf.append(tag & 0xFF)
        self._buf.extend(struct.pack("<I", 4))
        self._buf.extend(struct.pack("<I", val & 0xFFFFFFFF))

    def put_u64(self, tag: int, val: int) -> None:
        self._buf.append(tag & 0xFF)
        self._buf.extend(struct.pack("<I", 8))
        self._buf.extend(struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF))

    def put_string(self, tag: int, val: str) -> None:
        raw = val.encode("utf-8")
        self._buf.append(tag & 0xFF)
        self._buf.extend(struct.pack("<I", len(raw)))
        self._buf.extend(raw)

    def put_float(self, tag: int, val: float) -> None:
        bits = struct.pack("<f", val)
        u32 = struct.unpack("<I", bits)[0]
        self.put_u32(tag, u32)

    def put_double(self, tag: int, val: float) -> None:
        bits = struct.pack("<d", val)
        u64 = struct.unpack("<Q", bits)[0]
        self.put_u64(tag, u64)

    def put_bool(self, tag: int, val: bool) -> None:
        self.put_u16(tag, 1 if val else 0)

    def put_blob(self, tag: int, data: bytes) -> None:
        self._buf.append(tag & 0xFF)
        self._buf.extend(struct.pack("<I", len(data)))
        self._buf.extend(data)

    def put_float_array(self, tag: int, arr: List[float]) -> None:
        """Encode as [count_u32][float0][float1]... wrapped in a blob."""
        count = len(arr)
        raw = struct.pack("<I", count)
        if count > 0:
            raw += struct.pack(f"<{count}f", *arr)
        self.put_blob(tag, raw)

    def take(self) -> bytes:
        return bytes(self._buf)


# ─── Decoder ──────────────────────────────────────────────────────────────────

class PayloadDecoder:
    """Reads TLV fields from a byte buffer."""

    __slots__ = ("_data", "_pos", "_tag", "_len", "_val_offset")

    def __init__(self, data: bytes) -> None:
        self._data = data
        self._pos = 0
        self._tag = 0
        self._len = 0
        self._val_offset = 0

    def next(self) -> bool:
        if self._pos + 5 > len(self._data):
            return False
        self._tag = self._data[self._pos]
        self._len = struct.unpack_from("<I", self._data, self._pos + 1)[0]
        self._val_offset = self._pos + 5
        if self._val_offset + self._len > len(self._data):
            return False
        self._pos = self._val_offset + self._len
        return True

    @property
    def tag(self) -> int:
        return self._tag

    @property
    def field_len(self) -> int:
        return self._len

    def as_u16(self) -> int:
        if self._len < 2:
            return 0
        return struct.unpack_from("<H", self._data, self._val_offset)[0]

    def as_u32(self) -> int:
        if self._len < 4:
            return 0
        return struct.unpack_from("<I", self._data, self._val_offset)[0]

    def as_u64(self) -> int:
        if self._len < 8:
            return 0
        return struct.unpack_from("<Q", self._data, self._val_offset)[0]

    def as_string(self) -> str:
        return self._data[self._val_offset:self._val_offset + self._len].decode("utf-8", errors="replace")

    def as_blob(self) -> bytes:
        return bytes(self._data[self._val_offset:self._val_offset + self._len])

    def as_float(self) -> float:
        bits = self.as_u32()
        return struct.unpack("<f", struct.pack("<I", bits))[0]

    def as_double(self) -> float:
        bits = self.as_u64()
        return struct.unpack("<d", struct.pack("<Q", bits))[0]

    def as_bool(self) -> bool:
        return self.as_u16() != 0

    def as_float_array(self) -> List[float]:
        raw = self.as_blob()
        if len(raw) < 4:
            return []
        count = struct.unpack_from("<I", raw, 0)[0]
        if len(raw) < 4 + count * 4:
            return []
        return list(struct.unpack_from(f"<{count}f", raw, 4))


# ─── Header encode/decode ─────────────────────────────────────────────────────

def encode_header(
    msg_type: int,
    payload_len: int,
    seq: int = 0,
    request_id: int = 0,
    session_id: int = 0,
    window_id: int = 0,
) -> bytes:
    return struct.pack(
        P.HEADER_FMT,
        P.MAGIC,
        msg_type,
        payload_len,
        seq,
        request_id,
        session_id,
        window_id,
    )


def decode_header(data: bytes) -> Optional[dict]:
    if len(data) < P.HEADER_SIZE:
        return None
    magic, msg_type, payload_len, seq, request_id, session_id, window_id = (
        struct.unpack_from(P.HEADER_FMT, data, 0)
    )
    if magic != P.MAGIC:
        return None
    return {
        "type": msg_type,
        "payload_len": payload_len,
        "seq": seq,
        "request_id": request_id,
        "session_id": session_id,
        "window_id": window_id,
    }


# ─── Convenience: encode specific payloads ────────────────────────────────────

def encode_hello(client_type: str = "python", build: str = "") -> bytes:
    return fb_codec.encode_fb_hello(client_type=client_type, build=build)

def decode_welcome(data: bytes) -> dict:
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_welcome(data)
    result = {"session_id": 0, "window_id": 0, "process_id": 0, "heartbeat_ms": 5000, "mode": ""}
    dec = PayloadDecoder(data)
    while dec.next():
        t = dec.tag
        if t == P.TAG_SESSION_ID:
            result["session_id"] = dec.as_u64()
        elif t == P.TAG_WINDOW_ID:
            result["window_id"] = dec.as_u64()
        elif t == P.TAG_PROCESS_ID:
            result["process_id"] = dec.as_u64()
        elif t == P.TAG_HEARTBEAT_MS:
            result["heartbeat_ms"] = dec.as_u32()
        elif t == P.TAG_MODE:
            result["mode"] = dec.as_string()
    return result


def encode_req_create_figure(
    title: str = "", width: int = P.DEFAULT_WINDOW_WIDTH, height: int = P.DEFAULT_WINDOW_HEIGHT
) -> bytes:
    return fb_codec.encode_fb_req_create_figure(title=title, width=width, height=height)

def encode_req_create_axes(figure_id: int, rows: int, cols: int, index: int, is_3d: bool = False,
                           twin_of: int = -1) -> bytes:
    return fb_codec.encode_fb_req_create_axes(figure_id=figure_id, rows=rows, cols=cols, index=index, is_3d=is_3d,
                                              twin_of=twin_of)

def encode_req_add_series(figure_id: int, axes_index: int, series_type: str, label: str = "") -> bytes:
    return fb_codec.encode_fb_req_add_series(figure_id=figure_id, axes_index=axes_index, series_type=series_type, label=label)

def encode_req_set_data(figure_id: int, series_index: int, data: List[float], dtype: int = 0) -> bytes:
    return fb_codec.encode_fb_req_set_data(figure_id=figure_id, series_index=series_index, data=data, dtype=dtype)

def encode_req_set_data_raw(figure_id: int, series_index: int, raw_bytes: bytes, count: int, dtype: int = 0) -> bytes:
    """Encode REQ_SET_DATA with pre-packed float array bytes for zero-copy from numpy."""
    enc = PayloadEncoder()
    enc.put_u64(P.TAG_FIGURE_ID, figure_id)
    enc.put_u32(P.TAG_SERIES_INDEX, series_index)
    enc.put_u16(P.TAG_DTYPE, dtype)
    # Build the float_array blob: [count_u32][raw float bytes]
    blob = struct.pack("<I", count) + raw_bytes
    enc.put_blob(P.TAG_BLOB_INLINE, blob)
    return enc.take()


def encode_req_set_data_chunked(
    figure_id: int,
    series_index: int,
    raw_bytes: bytes,
    count: int,
    chunk_index: int,
    chunk_count: int,
    total_count: int,
    dtype: int = 0,
) -> bytes:
    """Encode a single chunk of a chunked REQ_SET_DATA transfer.

    For arrays exceeding CHUNK_SIZE, the caller splits the data and sends
    multiple messages with chunk_index in [0, chunk_count).
    The backend reassembles chunks before applying to FigureModel.
    """
    enc = PayloadEncoder()
    enc.put_u64(P.TAG_FIGURE_ID, figure_id)
    enc.put_u32(P.TAG_SERIES_INDEX, series_index)
    enc.put_u16(P.TAG_DTYPE, dtype)
    enc.put_u32(P.TAG_CHUNK_INDEX, chunk_index)
    enc.put_u32(P.TAG_CHUNK_COUNT, chunk_count)
    enc.put_u32(P.TAG_TOTAL_COUNT, total_count)
    blob = struct.pack("<I", count) + raw_bytes
    enc.put_blob(P.TAG_BLOB_INLINE, blob)
    return enc.take()


def encode_req_append_data(figure_id: int, series_index: int, data: List[float]) -> bytes:
    return fb_codec.encode_fb_req_append_data(figure_id=figure_id, series_index=series_index, data=data)

def encode_req_append_data_raw(figure_id: int, series_index: int, raw_bytes: bytes, count: int) -> bytes:
    """Encode REQ_APPEND_DATA with pre-packed float array bytes for zero-copy from numpy."""
    enc = PayloadEncoder()
    enc.put_u64(P.TAG_FIGURE_ID, figure_id)
    enc.put_u32(P.TAG_SERIES_INDEX, series_index)
    blob = struct.pack("<I", count) + raw_bytes
    enc.put_blob(P.TAG_BLOB_INLINE, blob)
    return enc.take()


def encode_req_update_property(
    figure_id: int,
    axes_index: int = 0,
    series_index: int = 0,
    prop: str = "",
    f1: float = 0.0,
    f2: float = 0.0,
    f3: float = 0.0,
    f4: float = 0.0,
    bool_val: bool = False,
    str_val: str = "",
    data: Optional[List[float]] = None,
) -> bytes:
    return fb_codec.encode_fb_req_update_property(figure_id=figure_id, axes_index=axes_index, series_index=series_index, prop=prop, f1=f1, f2=f2, f3=f3, f4=f4, bool_val=bool_val, str_val=str_val, data=data)

def encode_req_show(figure_id: int, window_id: int = 0) -> bytes:
    return fb_codec.encode_fb_req_show(figure_id=figure_id, window_id=window_id)

def encode_req_destroy_figure(figure_id: int) -> bytes:
    return fb_codec.encode_fb_req_destroy_figure(figure_id=figure_id)

def encode_req_remove_series(figure_id: int, series_index: int) -> bytes:
    return fb_codec.encode_fb_req_remove_series(figure_id=figure_id, series_index=series_index)

def encode_req_close_figure(figure_id: int) -> bytes:
    return fb_codec.encode_fb_req_close_figure(figure_id=figure_id)

def encode_req_export_figure(
    figure_id: int, path: str, fmt: str = "", width: int = 0, height: int = 0, theme: str = ""
) -> bytes:
    """REQ_EXPORT_FIGURE (FlatBuffers only; there is no legacy TLV form)."""
    return fb_codec.encode_fb_req_export_figure(
        figure_id=figure_id, path=path, fmt=fmt, width=width, height=height, theme=theme
    )

def decode_req_export_figure(data: bytes) -> dict:
    return fb_codec.decode_fb_req_export_figure(data)

def decode_req_update_batch(data: bytes) -> list:
    """Decode REQ_UPDATE_BATCH. Returns a list of update dicts."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_req_update_batch(data)
    updates = []
    dec = PayloadDecoder(data)
    while dec.next():
        if dec.tag == P.TAG_BATCH_ITEM:
            updates.append(decode_req_update_property(dec.as_blob()))
    return updates


def encode_req_update_batch(updates: list) -> bytes:
    """Encode REQ_UPDATE_BATCH — multiple property updates in one message.

    Each item in `updates` is a dict with keys matching encode_req_update_property kwargs:
        figure_id, axes_index, series_index, prop, f1..f4, bool_val, str_val
    """
    return fb_codec.encode_fb_req_update_batch(updates)


def encode_req_set_properties(
    figure_id: int, node: int, index: int, props: List[int], state: bytes, annotation: int = 0
) -> bytes:
    """Encode REQ_SET_PROPERTIES (protocol 1.2): set properties @p props (IDs
    of the node's state table) of one node to their values in @p state, a
    buffer of that table (_doc_encode.encode_state)."""
    return fb_codec.encode_fb_req_set_properties([(figure_id, node, index, annotation, props, state)])


def encode_req_set_properties_batch(changes: list) -> bytes:
    """Encode REQ_SET_PROPERTIES with several changes, applied in order:
    @p changes holds (figure_id, node, index, annotation, props, state)."""
    return fb_codec.encode_fb_req_set_properties(changes)


# Protocol 1.2, FlatBuffers only: what REQ_UPDATE_PROPERTY did that is not a
# property of the document.

def encode_req_set_color_values(figure_id: int, series_index: int, values: List[float]) -> bytes:
    """A scatter's per-point colormap values (empty clears them)."""
    return fb_codec.encode_fb_req_set_color_values(figure_id, series_index, values)


def encode_req_set_data_origin(figure_id: int, series_index: int, x: float, y: float) -> bytes:
    """A 2D series' double-precision origins: its data are offsets from them."""
    return fb_codec.encode_fb_req_set_data_origin(figure_id, series_index, x, y)


def encode_req_apply_style(figure_id: int, style: str) -> bytes:
    """A built-in plot style over a whole figure."""
    return fb_codec.encode_fb_req_apply_style(figure_id, style)


def encode_req_add_annotation(figure_id: int, axes_index: int, props: List[int], state: bytes) -> bytes:
    """A new annotation of a 2D axes: AnnotationState properties @p props
    (IDs) with their values in @p state (_doc_encode.state_and_ids)."""
    return fb_codec.encode_fb_req_add_annotation(figure_id, axes_index, props, state)


def encode_req_clear_annotations(figure_id: int, axes_index: int) -> bytes:
    return fb_codec.encode_fb_req_clear_annotations(figure_id, axes_index)


def encode_req_add_knob(figure_id: int, name: str, value: float, lower: float, upper: float) -> bytes:
    return fb_codec.encode_fb_req_add_knob(figure_id, name, value, lower, upper)


def encode_req_reconnect(session_id: int, session_token: str = "") -> bytes:
    return fb_codec.encode_fb_req_reconnect(session_id=session_id, session_token=session_token)

def encode_req_list_figures() -> bytes:
    return b""


def encode_req_disconnect() -> bytes:
    return b""


# ─── Request payload decoders (round-trip validation / testing) ───────────────

def decode_req_append_data(data: bytes) -> dict:
    """Decode REQ_APPEND_DATA payload (FlatBuffers). Returns dict with figure_id, series_index, data."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_req_append_data(data)
    # TLV fallback (legacy)
    result: dict = {"figure_id": 0, "series_index": 0, "data": []}
    dec = PayloadDecoder(data)
    while dec.next():
        if dec.tag == P.TAG_FIGURE_ID:
            result["figure_id"] = dec.as_u64()
        elif dec.tag == P.TAG_SERIES_INDEX:
            result["series_index"] = dec.as_u32()
        elif dec.tag == P.TAG_BLOB_INLINE:
            result["data"] = dec.as_float_array()
    return result


def decode_req_remove_series(data: bytes) -> dict:
    """Decode REQ_REMOVE_SERIES payload. Returns dict with figure_id, series_index."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_req_remove_series(data)
    result: dict = {"figure_id": 0, "series_index": 0}
    dec = PayloadDecoder(data)
    while dec.next():
        if dec.tag == P.TAG_FIGURE_ID:
            result["figure_id"] = dec.as_u64()
        elif dec.tag == P.TAG_SERIES_INDEX:
            result["series_index"] = dec.as_u32()
    return result


def decode_req_close_figure(data: bytes) -> dict:
    """Decode REQ_CLOSE_FIGURE payload. Returns dict with figure_id."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_req_close_figure(data)
    result: dict = {"figure_id": 0}
    dec = PayloadDecoder(data)
    while dec.next():
        if dec.tag == P.TAG_FIGURE_ID:
            result["figure_id"] = dec.as_u64()
    return result


def decode_req_reconnect(data: bytes) -> dict:
    """Decode REQ_RECONNECT payload. Returns dict with session_id, session_token."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_req_reconnect(data)
    result: dict = {"session_id": 0, "session_token": ""}
    dec = PayloadDecoder(data)
    while dec.next():
        if dec.tag == P.TAG_SESSION_ID:
            result["session_id"] = dec.as_u64()
        elif dec.tag == P.TAG_SESSION_TOKEN:
            result["session_token"] = dec.as_string()
    return result


def decode_req_update_property(data: bytes) -> dict:
    """Decode REQ_UPDATE_PROPERTY payload. Returns dict with all fields."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_req_update_property(data)
    result: dict = {"figure_id": 0, "axes_index": 0, "series_index": 0,
                    "prop": "", "f1": 0.0, "f2": 0.0, "f3": 0.0, "f4": 0.0,
                    "bool_val": False, "str_val": ""}
    dec = PayloadDecoder(data)
    while dec.next():
        if dec.tag == P.TAG_FIGURE_ID:
            result["figure_id"] = dec.as_u64()
        elif dec.tag == P.TAG_AXES_INDEX:
            result["axes_index"] = dec.as_u32()
        elif dec.tag == P.TAG_SERIES_INDEX:
            result["series_index"] = dec.as_u32()
        elif dec.tag == P.TAG_PROPERTY_NAME:
            result["prop"] = dec.as_string()
        elif dec.tag == P.TAG_F1:
            result["f1"] = dec.as_float()
        elif dec.tag == P.TAG_F2:
            result["f2"] = dec.as_float()
        elif dec.tag == P.TAG_F3:
            result["f3"] = dec.as_float()
        elif dec.tag == P.TAG_F4:
            result["f4"] = dec.as_float()
        elif dec.tag == P.TAG_BOOL_VAL:
            result["bool_val"] = dec.as_bool()
        elif dec.tag == P.TAG_STR_VAL:
            result["str_val"] = dec.as_string()
    return result

def encode_req_anim_start(figure_id: int, fps: float = 60.0, duration: float = 0.0) -> bytes:
    """Encode REQ_ANIM_START — start backend-driven animation.

    fps: target frames per second
    duration: total duration in seconds (0 = infinite)
    """
    enc = PayloadEncoder()
    enc.put_u64(P.TAG_FIGURE_ID, figure_id)
    enc.put_float(P.TAG_F1, fps)
    enc.put_float(P.TAG_F2, duration)
    return enc.take()


def encode_req_anim_stop(figure_id: int) -> bytes:
    """Encode REQ_ANIM_STOP — stop backend-driven animation."""
    enc = PayloadEncoder()
    enc.put_u64(P.TAG_FIGURE_ID, figure_id)
    return enc.take()


def decode_anim_tick(data: bytes) -> dict:
    """Decode ANIM_TICK from backend. Returns {figure_id, frame_num, t, dt}."""
    result = {"figure_id": 0, "frame_num": 0, "t": 0.0, "dt": 0.0}
    dec = PayloadDecoder(data)
    while dec.next():
        t = dec.tag
        if t == P.TAG_FIGURE_ID:
            result["figure_id"] = dec.as_u64()
        elif t == P.TAG_F1:
            result["frame_num"] = dec.as_u32()
        elif t == P.TAG_F2:
            result["t"] = dec.as_float()
        elif t == P.TAG_F3:
            result["dt"] = dec.as_float()
    return result


def decode_blob_release(data: bytes) -> str:
    """Decode BLOB_RELEASE — returns the shm blob name to unlink."""
    dec = PayloadDecoder(data)
    while dec.next():
        if dec.tag == P.TAG_BLOB_SHM:
            return dec.as_string()
    return ""


# ─── Convenience: decode response payloads ────────────────────────────────────

def decode_resp_err(data: bytes) -> Tuple[int, int, str]:
    """Returns (request_id, code, message)."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_resp_err(data)
    request_id = 0
    code = 0
    message = ""
    dec = PayloadDecoder(data)
    while dec.next():
        t = dec.tag
        if t == P.TAG_REQUEST_ID:
            request_id = dec.as_u64()
        elif t == P.TAG_ERROR_CODE:
            code = dec.as_u32()
        elif t == P.TAG_ERROR_MESSAGE:
            message = dec.as_string()
    return request_id, code, message


def decode_resp_figure_created(data: bytes) -> Tuple[int, int]:
    """Returns (request_id, figure_id)."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_resp_figure_created(data)
    request_id = 0
    figure_id = 0
    dec = PayloadDecoder(data)
    while dec.next():
        t = dec.tag
        if t == P.TAG_REQUEST_ID:
            request_id = dec.as_u64()
        elif t == P.TAG_FIGURE_ID:
            figure_id = dec.as_u64()
    return request_id, figure_id


def decode_resp_axes_created(data: bytes) -> Tuple[int, int]:
    """Returns (request_id, axes_index)."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_resp_axes_created(data)
    request_id = 0
    axes_index = 0
    dec = PayloadDecoder(data)
    while dec.next():
        t = dec.tag
        if t == P.TAG_REQUEST_ID:
            request_id = dec.as_u64()
        elif t == P.TAG_AXES_INDEX:
            axes_index = dec.as_u32()
    return request_id, axes_index


def decode_resp_series_added(data: bytes) -> Tuple[int, int]:
    """Returns (request_id, series_index)."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_resp_series_added(data)
    request_id = 0
    series_index = 0
    dec = PayloadDecoder(data)
    while dec.next():
        t = dec.tag
        if t == P.TAG_REQUEST_ID:
            request_id = dec.as_u64()
        elif t == P.TAG_SERIES_INDEX:
            series_index = dec.as_u32()
    return request_id, series_index


def decode_resp_figure_list(data: bytes) -> Tuple[int, List[int]]:
    """Returns (request_id, [figure_ids])."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_resp_figure_list(data)
    request_id = 0
    figure_ids: List[int] = []
    dec = PayloadDecoder(data)
    while dec.next():
        t = dec.tag
        if t == P.TAG_REQUEST_ID:
            request_id = dec.as_u64()
        elif t == P.TAG_FIGURE_IDS:
            figure_ids.append(dec.as_u64())
    return request_id, figure_ids


def decode_resp_ok(data: bytes) -> int:
    """Returns request_id."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_resp_ok(data)
    request_id = 0
    dec = PayloadDecoder(data)
    while dec.next():
        if dec.tag == P.TAG_REQUEST_ID:
            request_id = dec.as_u64()
    return request_id


def decode_evt_window_closed(data: bytes) -> Tuple[int, int, str]:
    """Returns (figure_id, window_id, reason)."""
    if fb_codec._is_fb(data):
        return fb_codec.decode_fb_evt_window_closed(data)
    figure_id = 0
    window_id = 0
    reason = ""
    dec = PayloadDecoder(data)
    while dec.next():
        t = dec.tag
        if t == P.TAG_FIGURE_ID:
            figure_id = dec.as_u64()
        elif t == P.TAG_WINDOW_ID:
            window_id = dec.as_u64()
        elif t == P.TAG_REASON:
            reason = dec.as_string()
    return figure_id, window_id, reason


# ─── Topics ───────────────────────────────────────────────────────────────────

def encode_req_declare_topic(name: str, kind: int = 0, unit: str = "",
                             ring_capacity: int = 4096) -> bytes:
    return fb_codec.encode_fb_req_declare_topic(name, kind, unit, ring_capacity)


def encode_req_publish_topic_samples(name: str, samples: List[float]) -> bytes:
    return fb_codec.encode_fb_req_publish_topic_samples(name, samples)


def encode_req_subscribe_topic(name: str, figure_id: int, axes_index: int,
                               series_index: int = 0xFFFFFFFF) -> bytes:
    return fb_codec.encode_fb_req_subscribe_topic(name, figure_id, axes_index, series_index)


def encode_req_unsubscribe_topic(name: str, figure_id: int, axes_index: int,
                                 series_index: int) -> bytes:
    return fb_codec.encode_fb_req_unsubscribe_topic(name, figure_id, axes_index, series_index)


def encode_req_list_topics() -> bytes:
    return fb_codec.encode_fb_req_list_topics()


def decode_resp_topic_list(data: bytes):
    return fb_codec.decode_fb_resp_topic_list(data)


def decode_resp_subscribe_topic(data: bytes):
    return fb_codec.decode_fb_resp_subscribe_topic(data)
