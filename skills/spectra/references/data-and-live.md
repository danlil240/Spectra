# Files, layouts, live topics and plugins

## Files the app opens

`spectra [OPTIONS] [FILE...]` opens each file as if it were dropped on the window.

| File | What happens |
|---|---|
| `.csv`, `.tsv` | Column picker: choose the x column, the y columns and the plot type |
| `.mcap` | Log browser: drag fields onto plots. JSON and ROS 2 CDR messages, no ROS needed |
| `.ulg` | Log browser |
| `.spectra` | Workspace (with data) or layout (without data) |

`--layout FILE` opens a layout, `--version` prints the version, and `--` ends the options.

## Workspaces and layouts

- **Workspace** (File > Save): every figure in the window with its data. Send this to someone
  who has no access to the data.
- **Layout** (File > Export > Shareable Layout): the arrangement, limits, styles and where each
  series comes from, but no data. Reopen it on new data:

  ```bash
  spectra --layout dashboard.spectra
  ```

A layout is JSON. Each entry in `figures[].series[]` has a `binding`, which you can add or edit to
point at other data:

| Binding | Source |
|---|---|
| `topic://imu/accel_x` | A live topic. It waits if the publisher has not started |
| `csv://run.csv?x=time#alt` | Column `alt` against column `time` |
| `csv://run.csv#alt` | Column `alt` against the row number |

CSV files are looked up next to the layout first. File > Data Bindings lists each binding and
its status. Only 2D line and scatter series are restored. Series made from code have no
binding unless the C++ code calls `series.set_data_binding(uri)`.

## Topics

A topic is a named stream of samples. Publishers find the running app or backend by
themselves, so start them in any order.

```python
import math, time
import spectra as sp

pub = sp.Publisher("imu/accel_x", kind="2d", unit="m/s^2")    # or kind="3d"
start = time.time()
for _ in range(100):
    t = time.time() - start
    pub.publish(t, math.sin(t))                               # lists publish a batch
    time.sleep(0.01)
```

- To see it, use `ax.subscribe_topic("imu/accel_x")` in a script, or the app's Topics panel.
- `SPECTRA_SOCKET` pins a program to one socket. Leave it unset unless discovery picks the
  wrong one.
- In Docker, mount `$XDG_RUNTIME_DIR` into the container and pass the variable through.

## UDP bridge

```bash
spectra-backend --udp-bridge 9870 --udp-bridge-prefix robot
SPECTRA_UDP_BRIDGE=9870 spectra          # the same inside the app
```

Send JSON (`{"t": 1.5, "imu": {"ax": 0.1}}`), named values (`ax=0.1,t=1.5`) or plain CSV
(`0.1,9.8`). Every number becomes a topic such as `robot/imu/ax`; the default prefix is `udp`.
`t` or `timestamp` sets the time, otherwise the arrival time is used. The limit is 64 KiB per
datagram. There is no authentication, so it listens on 127.0.0.1 unless told otherwise.

## Plugins

The app loads plugins, which are shared libraries with a C interface. They can add commands,
transforms, overlays, export formats, data sources, series types and panels.
`SPECTRA_PLUGIN_PATH=DIR[:DIR]` adds folders to search, and `panel.toggle_plugins` shows what
is loaded. To write one, follow
https://github.com/danlil240/Spectra/blob/main/docs/plugin_developer_guide.md and start from
https://github.com/danlil240/Spectra/tree/main/examples/plugins.

## Environment variables

| Variable | Use |
|---|---|
| `SPECTRA_DISPLAY=inline` or `window` | Python: draw offscreen, or open windows |
| `SPECTRA_HEADLESS=1` | C++ Easy API without windows |
| `SPECTRA_SOCKET` | Socket of the backend to use |
| `SPECTRA_BACKEND_PATH` | Where `spectra-backend` is |
| `SPECTRA_NO_DAEMON_DISCOVERY=1` | App: ignore a running backend |
| `SPECTRA_CONFIG_DIR` | Settings folder. An empty folder gives default settings |
| `SPECTRA_LOG_LEVEL`, `SPECTRA_LOG_FILE` | Logging in the app and backend |
| `SPECTRA_LOG` | Logging in the Python client |
| `SPECTRA_NO_NATIVE_DIALOGS=1` | Path box in the window instead of system file dialogs |
