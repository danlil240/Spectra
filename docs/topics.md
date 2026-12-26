# Spectra Topics

Spectra Topics are ROS-style named data streams managed by the running
`spectra-backend` daemon. A publisher pushes samples to a topic at any time,
whether or not a UI window is open. When a UI agent (`spectra-window`) is
attached, users can see live topics in the **Topics panel** and drag them
onto an axes to plot them in real time.

This document covers the publish/subscribe API, the Topics panel, and the
wire protocol used between publishers and the backend.

![Topics publish and subscribe flow](images/diagrams/topics-flow.png)

Full-size version: [diagrams gallery](diagrams.html)

---

## Concepts

| Concept | Description |
|---------|-------------|
| **Topic** | A bounded ring of `(x, y)` or `(x, y, z)` double samples keyed by a string name (e.g. `"imu/accel_x"`). Survives client disconnect. |
| **Publisher** | A process that creates a topic via `declare()` and pushes samples via `publish()`. |
| **Subscription** | A binding from a topic to a concrete `(figure_id, axes_index, series_index)` triple inside the daemon's figure model. Receives fan-out of every sample. |
| **Topic kind** | `Scalar2D` (default — `(x, y)` pairs) or `Scalar3D` (`(x, y, z)` triples). |
| **Pending subscription** | A subscription queued before the topic is declared. Promotes automatically when the matching `declare()` arrives. Used when a [layout file](layouts.md) is opened before its publishers start (in-process app). |

---

## C++ Publisher

```cpp
#include <spectra/topic.hpp>

spectra::Publisher::Options opts;
opts.kind = spectra::Publisher::Kind::Scalar2D;
opts.unit = "m/s^2";

auto pub = spectra::Publisher::create("imu/accel_x", opts);
if (!pub) return 1;

for (int i = 0; i < 1000; ++i)
{
    pub->publish(t, a);            // single sample
}
```

The publisher connects to a running Spectra socket when one is available. If
Spectra is not open yet, `publish()` drops samples and retries in the
background. It never owns a `Figure` and never blocks the UI thread.

### Daemon discovery

`Publisher::create()` resolves the daemon socket in this order:

1. `Options::socket_path` if provided.
2. The `SPECTRA_SOCKET` environment variable.
3. Discovery: scans `$XDG_RUNTIME_DIR` (or `/tmp`; on Windows
   `%TEMP%\spectra`) for `spectra-*.sock` files and tries each, newest first.
4. The default socket path for the current process as a last resort.

If `Options::socket_path` or `SPECTRA_SOCKET` is set, the publisher is pinned
to that exact path. Leave them unset for publisher-first workflows so the
publisher can discover a Spectra app that opens later.

See [`examples/topic_publisher.cpp`](../examples/topic_publisher.cpp).

### Docker publisher-first workflow

When publishing from Docker to a host Spectra app, share the host runtime
directory and pass it through as `XDG_RUNTIME_DIR`:

```bash
docker run --rm \
  --user "$(id -u):$(id -g)" \
  -v "$XDG_RUNTIME_DIR:$XDG_RUNTIME_DIR" \
  -e XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
  spectra-topic-publisher:local
```

Then start Spectra on the host:

```bash
spectra
```

Do not set `SPECTRA_SOCKET` in this mode. Leaving it unset lets the publisher
scan `$XDG_RUNTIME_DIR` and reconnect to the newest live `spectra-*.sock`.

## Python Publisher

```python
import spectra as sp

pub = sp.Publisher("imu/accel_x", kind="2d", unit="m/s^2")
pub.publish(t, a)                  # single sample
pub.publish([t0, t1], [a0, a1])    # batched: one sequence per component
```

`kind` is `"2d"` (x, y — the default) or `"3d"` (x, y, z).

`dropped` counts the samples that were lost because no Spectra app or backend took them (`pub.dropped` in Python,
`dropped()` in C++). NumPy arrays are sent as they are, so publish batches at high rates.

To plot a topic from a script instead of dragging it from the Topics panel
(a publisher must have declared the topic already):

```python
fig = sp.figure()
ax = fig.subplot(1, 1, 1)
series = ax.subscribe_topic("imu/accel_x")   # new series fed by the topic
sp.show()
```

See [`python/examples/topic_publisher.py`](../python/examples/topic_publisher.py)
and [`python/examples/topic_subscriber.py`](../python/examples/topic_subscriber.py).

---

## Bridges: UDP JSON / CSV

Publishers that cannot link the Spectra client or reach the local Unix socket
(microcontrollers, another machine, Node, a shell script) can send plain UDP
datagrams. A **topic bridge** inside `spectra-backend` decodes each datagram
and publishes it into the same topic store as `REQ_PUBLISH_TOPIC_SAMPLES`, so
the topics show up in the Topics panel, keep recording with no window open,
and are plotted by dragging them onto an axes.

Start the backend with the bridge enabled:

```bash
spectra-backend --udp-bridge 9870                 # listens on 127.0.0.1:9870
spectra-backend --udp-bridge 0.0.0.0:9870         # other hosts too (see Security)
SPECTRA_UDP_BRIDGE=9870 spectra                   # env var; also read by in-process apps
```

| Option | Env var | Default | Meaning |
|--------|---------|---------|---------|
| `--udp-bridge [HOST:]PORT` | `SPECTRA_UDP_BRIDGE` | off | Enable the bridge. `HOST` is an IPv4 address; default `127.0.0.1`. |
| `--udp-bridge-prefix NAME` | `SPECTRA_UDP_BRIDGE_PREFIX` | `udp` | Prefix of every topic the bridge creates. |

The command line overrides the environment. In-process apps (`App::run()`
without a daemon) read the same environment variables and publish into their
built-in topic server.

### Message formats

**One message → many topics.** Every numeric leaf of a message becomes its
own `Scalar2D` topic named `<prefix>/<field path>`, declared on first sight.
All fields of one message share one timestamp (the sample's x): the message's
top-level `t` or `timestamp` field when present, otherwise the receive time in
seconds since the bridge started.

| Datagram | Topics (prefix `udp`) |
|----------|------------------------|
| `{"t": 1.5, "imu": {"accel": {"x": 0.1, "y": 9.8}}}` | `udp/imu/accel/x`, `udp/imu/accel/y` at x = 1.5 |
| `{"joints": [0.1, 0.2], "armed": true}` | `udp/joints/0`, `udp/joints/1`, `udp/armed` (= 1) |
| `ax=0.1,ay=9.8,t=1.5` | `udp/ax`, `udp/ay` at x = 1.5 |
| `0.1,9.8` | `udp/0`, `udp/1` at receive time |

- A datagram starting with `{` or `[` holds one or more JSON values
  (pretty-printed or newline-delimited). Anything else holds one CSV line per
  line, either `name=value` pairs or plain comma-separated values.
- Numbers and booleans (`1` / `0`) become samples; strings, `null`, NaN and
  infinities (also `NaN`, `Infinity` and `-Infinity` as Python's `json.dumps`
  writes them) are ignored.
- A topic already owned by a live socket publisher is not taken over; the
  bridge's samples for that name are dropped.
- Limits: 64 KiB per datagram, nesting depth 32, 1024 fields per message,
  1024 distinct topics per bridge, topic names up to 200 bytes.

### Sending from a script

```python
import json, math, socket, time
sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
for i in range(1000):
    t = i * 0.01
    sock.sendto(json.dumps({"t": t, "imu": {"ax": math.sin(t), "ay": math.cos(t)}}).encode(), ("127.0.0.1", 9870))
    time.sleep(0.01)
```

or from a shell:

```bash
echo '{"temp": 21.5, "rpm": 1200}' | nc -u -w0 127.0.0.1 9870
echo 'temp=21.6,rpm=1210'          | nc -u -w0 127.0.0.1 9870
```

### When nothing arrives

In an in-process app the Topics panel shows the bridge under **Data sources**:
its address, the number of datagrams, how many could not be read (the tooltip
has the last one and the reason) and whether the topic limit is reached. The
log of the app or of `spectra-backend` has the same: the first datagram that
could not be read, then a count at most every 10 s.

### Security

The bridge has no authentication: anyone who can send a datagram to the port
can create and publish topics. It is off by default, binds to `127.0.0.1`
unless you pass another address explicitly, and logs a warning when it listens
on a non-loopback address. See [`SECURITY.md`](../SECURITY.md#udp-topic-bridge).

### Architecture

```
UDP socket ──▶ UdpJsonBridge thread ──▶ TopicIngestQueue (mutex) ──▶ daemon event loop
               decode JSON/CSV            bounded                     TopicRegistry::ensure_declared/publish
               field-path fan-out                                     fan out to subscribed series (STATE_DIFF)
```

Bridges implement `TopicBridge` ([`src/daemon/bridges/topic_bridge.hpp`](../src/daemon/bridges/topic_bridge.hpp))
and only push `TopicIngestBatch`es to a `TopicSink`. The daemon's sink is a
queue drained by its event loop, which alone touches the figure model and
client connections. Each bridge owns its topics under a reserved client id,
so bridge topics never collide with socket publishers.

---

## Plugin data sources as topics

Data sources registered by plugins (`spectra_register_data_source`, see the
[plugin developer guide](plugin_developer_guide.md#data-source-plugins-v13))
are published as topics too. In an in-process app the host polls every running
source once per frame and publishes each `DataPoint` as a `Scalar2D` sample
`(timestamp, value)` on topic `<source name>/<series label>`, for example
`Sine Generator/sine`. The Topics panel lists the registered sources in a
**Data sources** section with Start / Stop buttons; a running source's topics
appear in the topic list and are plotted by dragging them onto an axes, like
any other topic.

Plugins load in the in-process runtime only, so this path does not involve
`spectra-backend`.

---

## UI: Topics panel

Toggle with **Ctrl+Shift+T** or *View → Topics*. The panel lists every topic
the daemon currently knows about, showing:

- Status dot (publisher online / offline)
- Topic name (drag source), sorted; a long one keeps its end (`…/accel_x`), and
  3D topics have a `3D` tag. The tooltip has the full name, unit, rate and
  number of samples
- Estimated rate (Hz, EWMA over inter-arrival times)
- **Plot** button — subscribes to the currently active figure, axes 0

### Time window and pause

A topic plot opens with the latest 10 seconds in view and follows new samples.

- **Window** sets how much is shown: 5 s to 5 min, or *All data*. It changes the
  topic plots of the figure on screen and is used for the next topics you plot.
  The mouse wheel over a followed plot changes the length too. The unit is that
  of the topic's x, normally seconds.
- **Pause** holds the view still while samples keep arriving; **Resume** goes
  back to the newest ones. Space, End, the *Following* pill on the plot and the
  *Live* pill in the status bar do the same.

A plot that already has a live window (`presented_buffer()`) keeps its own, and
y limits set for the plot stay when the topic is within them.
Topics whose x is not a time, such as an XY path or a sweep that is sent again
and again, show all their data: x goes back too far for a window to make sense.
When a publisher starts again and counts x from 0, the window goes with it.

`ax.subscribe_topic()` in Python fits all data; `ax.set(live_window=10)` gives it
a window.

### Drag-and-drop

Each row is an ImGui drag source with payload type `"SPECTRA_TOPIC"`. While
a drag is in progress, the canvas displays an overlay that highlights the
axes currently under the mouse. Dropping commits a subscription to that
axes; the daemon auto-creates a `LineSeries` (or `LineSeries3D` for 3D
topics) and replies with the resolved `series_index`. New samples flow in
via the normal `STATE_DIFF` path.

The drop handler lives in
[`ImGuiIntegration::draw_topic_drop_target`](../src/ui/imgui/imgui_panels.cpp).

---

## Wire protocol

All messages use the existing 40-byte IPC header + FlatBuffers body. They
are additive — older clients that don't know these types remain compatible.

| Type | Direction | Purpose |
|------|-----------|---------|
| `REQ_DECLARE_TOPIC` | client → daemon | Declare a topic (name, kind, unit, ring capacity). |
| `REQ_PUBLISH_TOPIC_SAMPLES` | client → daemon | Push N interleaved samples. |
| `REQ_SUBSCRIBE_TOPIC` | client → daemon | Bind topic → `(figure, axes, series)`. `series_index == UINT32_MAX` auto-creates. `live_window` > 0 shows that many seconds of x and follows. |
| `REQ_UNSUBSCRIBE_TOPIC` | client → daemon | Drop subscription. |
| `REQ_LIST_TOPICS` | client → daemon | Request discovery snapshot. |
| `RESP_TOPIC_LIST` | daemon → client | Discovery reply. |
| `RESP_SUBSCRIBE_TOPIC` | daemon → client | Resolved `series_index`. |
| `EVT_TOPIC_LIST_CHANGED` | daemon → client | Broadcast — clients re-query. |

---

## Lifecycle

```
Publisher.create("imu/accel")
    └─▶ REQ_DECLARE_TOPIC ─────────▶ TopicRegistry::declare()
                                       │
                                       ├─ promote pending subs (if any)
                                       └─ EVT_TOPIC_LIST_CHANGED broadcast

UI drops topic on axes
    └─▶ REQ_SUBSCRIBE_TOPIC ───────▶ TopicRegistry::subscribe()
                                       └─ auto-create LineSeries on (fig, ax)
                                       ◀─ RESP_SUBSCRIBE_TOPIC (series_index)

Publisher.publish(x, y) (batched, 16 ms flush)
    └─▶ REQ_PUBLISH_TOPIC_SAMPLES ▶ TopicRegistry::publish()
                                       └─ fan out append-data ops to subs
                                       └─ STATE_DIFF ──────▶ all agents

Publisher disconnects (TCP close, process exit, ...)
    └─▶ TopicRegistry::on_client_disconnect()
           └─ mark topic offline (publisher_online = false)
           └─ subscriptions kept; topic remains discoverable
           └─ EVT_TOPIC_LIST_CHANGED broadcast

Publisher reconnects, declares again
    └─▶ DeclareResult::ReclaimedByOwner
           └─ subs intact, fan-out resumes
```

---

## Semantics

- **Ownership**: first publisher to declare a name owns it. A second
  declare from a different live publisher is refused with error 409 and the
  reason: Python raises `ConnectionError`, C++ logs a warning and drops the
  samples, Rust returns an error. Samples from a client that did not declare
  the topic are refused too. If the original publisher has disconnected, any
  client may reclaim the topic.
- **Backpressure**: lossy. Ring overflow drops oldest samples. Publishers
  never block.
- **Hz estimator**: EWMA over inter-publish-call intervals (not per
  sample), so coalesced batches read as a single tick.
- **Disconnect cleanup**: topics persist; subscribers retain their last
  data. Re-declare resumes fan-out without UI intervention. When the new
  publisher counts x from an earlier value, a gap (one NaN sample) separates
  its samples from the old ones, so no line joins the two.

---

## Limitations (current)

- 2D / 3D scalar topics only. No vector, string, or compound message types
  (bridges flatten compound messages into one scalar topic per field).
- Network ingest is UDP only (the UDP JSON / CSV bridge). WebSocket, MQTT,
  ZeroMQ and serial bridges are planned.
- In-process runtime mode (`SPECTRA_RUNTIME_MODE=inproc`) does not yet
  expose `Publisher`; multi-process mode required.
- Workspace v3 does not yet persist subscriptions across save/load
  (planned).
- Multi-zone drop target (overlay vs. new subplot vs. new figure) is
  planned but not implemented; current drop overlay subscribes to the
  hovered axes only.

---

## Testing

- Unit tests: `tests/unit/test_topic_registry.cpp`,
  `tests/unit/test_topic_codec.cpp`, `tests/unit/test_topic_bridges.cpp`
  (JSON / CSV decoding, field paths, UDP loopback),
  `tests/unit/test_data_source_topics.cpp` (plugin sources → topics → series).
- Manual smoke test (multi-process):
  ```bash
  # terminal 1
  ./build/spectra-backend
  # terminal 2
  ./build/examples/topic_publisher
  # terminal 3
  ./build/spectra-window      # then Ctrl+Shift+T, drag a topic onto axes
  ```
