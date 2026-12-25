# Shareable layouts

A **layout file** saves a dashboard — figures, subplot grid, axes limits and
labels, series styles and colours, transform presets, the dock arrangement and
the theme — together with **where each series' data comes from**, but not the
data itself. A teammate opens the same file against their own CSV files or
their own live system.

| Action | Where |
|--------|-------|
| Save the current window as a layout | **File > Export > Shareable Layout (no data)...** |
| Open a layout (adds its figures as tabs) | **File > Open...** (or drop the file on the window) |
| Reopen a recent layout | **File > Open Recent** |
| Open a layout at startup | `spectra --layout dashboard.spectra` |
| See / fix bindings | **File > Data Bindings** |

## File format

A layout is a workspace JSON file (`.spectra`, format version 4) with two
extra top-level keys:

```json
{
  "version": 4,
  "layout_only": true,
  "layout_version": 1,
  ...
  "series": [
    {
      "name": "accel_x",
      "type": "line",
      "axes_index": 0,
      "binding": "topic://imu/accel_x",
      "point_count": 0,
      ...
    }
  ]
}
```

The keys are optional, so older builds open a layout as an ordinary
workspace, and existing v1–v4 workspaces still load. Layouts leave out
per-user and per-session state: data tips (markers), undo counts, modified
flags, shortcut overrides, plugin state and the last export directory. Dock
panes refer to figures by position in the file, not by this session's ids.

## Binding URIs

| URI | Meaning |
|-----|---------|
| `topic://<name>` | Live [Spectra topic](topics.md), e.g. `topic://imu/accel_x` |
| `csv://<file>#<column>` | Column of a CSV file; x is the row index |
| `csv://<file>?x=<column>#<column>` | Same, with an x column, e.g. `csv://flight.csv?x=time#alt` |
| `csv://<file>?x=<column>&dates=dmy#<column>` | Same, when the dates of the x column read both ways (03/04/2024): `dmy` day first, `mdy` month first |
| `ulog://<topic>.<field>` | Field of the open PX4 ULog, e.g. `ulog://vehicle_attitude.q[0]`; `ulog://sensor_gps/1.<field>` for the second instance of a topic |

A layout is not a saved document: **File > Save** (`Ctrl+S`) writes a
workspace that contains the data; a layout only says where the data comes
from. Exporting a layout warns when a figure has no data source and would
open empty. Both use the `.spectra` extension; **Open Recent** and the start
page label each file as *Workspace* or *Layout*.

CSV files are stored by file name only. The layout also records the folders
those files were in, absolute and relative to the layout file (`data_dirs`,
`data_dirs_rel`). When a layout is opened a CSV file is searched for next to
the layout, in the relative folders, in the absolute folders, in the working
directory and in the folders of recently opened data files; anything still
missing can be picked in **File > Data Bindings**. If this search would find
another file of the same name first, the layout stores the file with its path
from the layout's folder, e.g. `csv://../day2/flight.csv#alt`. `%`, `#`, `?`,
`&`, `=` and control characters in names are percent-encoded (`%23` for `#`).
Scheme names are case-insensitive.

Bindings are recorded when a series is created: dropping a topic on a plot or
pressing **Plot** in the Topics panel records `topic://<name>`, plotting
columns from **Load CSV** records `csv://<file>?x=<x column>#<y column>`.
Series created from code have no binding unless you set one with
`Series::set_data_binding()`.

## Opening a layout

Each series is created empty with its saved style, then its binding is
resolved:

- **topic://** — subscribes to the topic. If no publisher has declared it yet,
  the subscription is *pending* and starts receiving samples as soon as the
  publisher appears (status *Waiting*). Axes with a live topic follow the data
  until you pan or zoom, as with a dropped topic.
- **csv://** — the file is looked up next to the layout file, then in the
  working directory, and the column is matched by header name (`Column N` for
  files without a header row). The axes' saved transform steps (scale, offset,
  abs, ...) are applied to the loaded data.
- **ulog://** — read from the ULog that is open in the window. Open the log
  first, then the layout; without an open log the series is unresolved.

A series whose binding cannot be resolved stays empty and its legend shows
`<label> [unresolved: <uri>]`. The **Data Bindings** window opens and lists
every binding with its status; select one to type a replacement URI, pick a
live topic, or **Locate file...** for a missing CSV (**Replace file...** for one
that was found). All series bound to the same file name then use the file you
picked, and their bindings name it, so a layout exported afterwards opens with
it. Saving the layout again writes the original labels, not the
`[unresolved: ...]` text.

When a layout is opened in an empty window it also restores the data palette,
panel visibility and dock arrangement; opened next to existing figures it only
adds tabs. The theme stays the one of your settings.

## Limitations

- Topic bindings resolve in the in-process app (`spectra`, the default when no
  daemon is running). `spectra --layout` stays in-process; in a multi-process
  `spectra-window`, topic bindings are reported as unresolved.
- Only 2D line and scatter series are rebuilt; 3D, surface, mesh and bar
  series in a layout are skipped.
- Transform steps are applied to CSV data, not yet to live topics.
- The ROS2 app keeps its own session format (`ros_session.hpp`); it does not
  read or write layout bindings yet.
