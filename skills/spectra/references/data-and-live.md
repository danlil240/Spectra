# Files, layouts, live topics and plugins

## Files the app opens

`spectra [OPTIONS] [FILE...]` opens each file as if it were dropped on the window.

| File | What happens |
|---|---|
| `.csv`, `.tsv`, any text with rows of numbers | Column picker: choose the x column, the y columns and the plot type |
| `.xlsx`, `.npy`, `.npz`, `.mat` (up to version 7) | The same column picker. A workbook has a list of its sheets, a file with arrays of several lengths a list of tables |
| `.mcap` | Log browser: drag fields onto plots. JSON and ROS 2 CDR messages, no ROS needed |
| `.ulg` | Log browser |
| `.spectra` | Workspace (with data) or layout (without data) |

`--layout FILE` opens a layout, `--export FILE` with it writes its figures to files without a window,
`--version` prints the version, and `--` ends the options.

## Workspaces and layouts

- **Workspace** (File > Save): every figure in the window with its data. Send this to someone
  who has no access to the data.
- **Layout** (File > Export > Shareable Layout): the arrangement, limits, styles and where each
  series comes from, but no data. Reopen it on new data:

  ```bash
  spectra --layout dashboard.spectra
  spectra --layout dashboard.spectra today.ulg   # from this CSV file, ULog or MCAP recording
  ```

A layout is JSON. Each entry in `figures[].series[]` has a `binding`, which you can add or edit to
point at other data:

| Binding | Source |
|---|---|
| `topic://imu/accel_x` | A live topic. It waits if the publisher has not started |
| `csv://run.csv?x=time#alt` | Column `alt` against column `time` |
| `csv://run.csv#alt` | Column `alt` against the row number |
| `csv://run.npz?x=t#pos[:,0]` | First column of the matrix `pos` in a NumPy file. In a `.mat` file it is `pos(:,1)`, a field of a struct is `log.gyro` |
| `csv://tests.xlsx?x=time&read=table:Run 2#speed` | A column of the sheet `Run 2` |
| `csv://run.csv?xformula=sec + nanosec / 1e9#alt` | Column `alt` against an x computed from columns; `.` and spaces in names become `_` |

CSV files are looked up next to the layout first. File > Data Bindings lists each binding and
its status. Only 2D line and scatter series are restored. Series made from code have no
binding unless the C++ code calls `series.set_data_binding(uri)`.

## Write a .spectra file from a script

This writes one tab per scenario with a 2x3 grid, one CSV per tab, and the layout that ties them
together. No window or running app is needed.

```python
import json
from pathlib import Path
import numpy as np

out = Path("figure"); out.mkdir(exist_ok=True)
panels = ["x", "y", "z", "vx", "vy", "vz"]
colors = {"truth": (0.6, 0.6, 0.6), "filter A": (0.12, 0.47, 0.71), "filter B": (0.17, 0.63, 0.17)}

figures = []
for sc in (1, 2):                                             # one tab each
    t = np.linspace(0, 60, 2000)
    columns, axes, series = {"t": t}, [], []
    for i, panel in enumerate(panels):
        for k, (label, (r, g, b)) in enumerate(colors.items()):
            column = f"{panel}_{k}"
            columns[column] = np.sin(t / (3 + i) + sc) + 0.1 * k     # your data here
            series.append({
                "name": label, "type": "line", "axes_index": i,      # which subplot, from 0
                "color_r": r, "color_g": g, "color_b": b, "color_a": 1,
                "line_width": 2, "line_style": 1, "visible": True, "opacity": 1,
                "binding": f"csv://sc{sc}.csv?x=t#{column}",
            })
        ys = np.concatenate([columns[f"{panel}_{k}"] for k in range(len(colors))])
        pad = 0.05 * (np.nanmax(ys) - np.nanmin(ys)) or 1
        axes.append({"title": panel, "x_label": "t (s)", "grid_visible": True,
                     "x_min": float(t[0]), "x_max": float(t[-1]),
                     "y_min": float(np.nanmin(ys) - pad), "y_max": float(np.nanmax(ys) + pad)})
    np.savetxt(out / f"sc{sc}.csv", np.column_stack(list(columns.values())),
               delimiter=",", header=",".join(columns), comments="")
    figures.append({"custom_tab_title": f"Scenario {sc}", "width": 1440, "height": 864,
                    "grid_rows": 2, "grid_cols": 3, "axes": axes, "series": series})

layout = {"version": 4, "layout_only": True, "layout_version": 1,
          "active_figure_index": 0, "figures": figures}
(out / "compare.spectra").write_text(json.dumps(layout, indent=1))
```

Open it with `spectra --layout figure/compare.spectra`. Keep the CSV files beside it.

- Always set the colours: a series without them is white. The app is dark by default, so avoid
  black lines.
- Always set the limits: a layout does not fit itself to the data.
- `"type": "scatter"` with `"marker_style": 1` and `"marker_size": 6` draws points. Other types
  are not restored from a layout.

**One file with the data inside:** open the layout with automation on, save it as a workspace, and
give the user only the new file. `call` comes from the script in [app-control.md](app-control.md#call-it).

```bash
SPECTRA_AUTOMATION=1 spectra --layout figure/compare.spectra &
```

```text
call("get_state")                                        # every tab and series is listed
call("execute_command", command_id="file.save")
call("wait_frames", count=10)
call("key_press", key=65, modifiers=2)                   # select the suggested path
call("text_input", text="/absolute/path/compare_full.spectra")
call("wait_frames", count=5)
call("key_press", key=257)                               # Enter
call("wait_frames", count=20)
```

Check that the file exists, then `spectra compare_full.spectra` opens it anywhere.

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
| `SPECTRA_MSAA=1`, `2`, `4` or `8` | Samples per pixel of windows and exports. Default 4 (windows on a computer without a GPU: 1); 1 is fastest |
| `SPECTRA_CONFIG_DIR` | Settings folder. An empty folder gives default settings |
| `SPECTRA_LOG_LEVEL`, `SPECTRA_LOG_FILE` | Logging in the app and backend |
| `SPECTRA_LOG` | Logging in the Python client |
| `SPECTRA_NO_NATIVE_DIALOGS=1` | Path box in the window instead of system file dialogs |
