# Shareable layouts

A **layout file** saves a dashboard — figures, subplot grid, axes limits and
labels, series styles, colours and limits, transform presets and how the window is split
between them — together with **where each series' data comes from**, but not the
data itself. A teammate opens the same file against their own CSV files or
their own live system.

| Action | Where |
|--------|-------|
| Save the current window as a layout | **File > Export > Shareable Layout (no data)...** |
| Open a layout (adds its figures as tabs) | **File > Open...** (or drop the file on the window) |
| Reopen a recent layout | **File > Open Recent** |
| Open a layout at startup | `spectra --layout dashboard.spectra` |
| Open a layout with new data | `spectra --layout dashboard.spectra today.csv`, or `today.ulg`, `today.mcap` |
| Write its figures to files, without a window | `spectra --layout dashboard.spectra --export report.pdf today.csv` |
| Put another file in place of one | right-click it in the Data panel > **Replace File...** |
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

A series with [limits](using_the_app.md#limits-and-alarms) also has the ones that are set: `"warning_low"`,
`"warning_high"`, `"alarm_low"` and `"alarm_high"`, as numbers. One that is
[shifted in time](using_the_app.md#line-up-two-recordings) has `"time_shift"`, in the unit of its x axis.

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
| `csv://<file>?xformula=<formula>#<column>` | Same, with an x computed from several columns, e.g. `csv://imu.csv?xformula=sec + nanosec / 1e9#ax` ([the names of the columns](getting_started.md#an-x-axis-from-several-csv-columns)) |
| `ulog://<topic>.<field>` | Field of the PX4 ULog that is open, e.g. `ulog://vehicle_attitude.q[0]`; another instance of a topic: `ulog://sensor_gps/1.alt` |
| `log://<topic>.<field>` | Field of another recording that is open (MCAP, ROS 2 bag), e.g. `log:///imu.angular_velocity.x` |
| `ulog://<topic>.<field>?x=<topic>.<field>` | Field of a log over another field of it instead of over time, e.g. `ulog://vehicle_local_position.x?x=vehicle_local_position.y`; also for `log://`. 0.9.1 and older leave such a curve empty |
| `ulog://<topic>.<field>?x=<topic>.<field>&z=<topic>.<field>` | The same with the third coordinate of a [plot that can be shown in 3D](using_the_app.md#between-2d-and-3d); `z=time` is the time of the log. 0.10.0 and older leave such a curve empty |

When the plots show several logs, each `ulog://` and `log://` binding also names its own,
relative to the layout file: `ulog://sensor_gps.alt?file=flights/monday.ulg`. Without
`?file=` the field is read from the log that is open.

A series that was changed with the **Transforms** menu, or made by it, has the
transforms in its binding, and the layout applies them again to the data it
loads: `csv://flight.csv?x=time&steps=Scale:2;Abs#alt`,
`ulog://sensor_gps.alt?steps=Offset:-120`. Steps are the transforms' names with
their parameters: `Scale:<factor>`, `Offset:<value>`, `Clamp:<min>:<max>`,
`FFT:<sample rate, 0 = automatic>` followed by `:db`, `:hann` and `:dc` for the
options that are on. A filter is `Filter:<name>` with its window in seconds or samples or its
frequency in Hz, and the seconds that one unit of x is: `Filter:Median:0.5:0.001`,
`Filter:MovingAverage:11:samples`, `Filter:LowPass:5:1:both`, `Filter:BandStop:50:2:1:forward`,
`Filter:Detrend` (`both`: without delay). The result of a custom formula or of a combination of
several series has no binding, and neither has an x computed with `xformula` when
it is drawn as a curve itself.

`xformula` is new in Spectra 0.9.0: older versions draw such a curve against the
row number. Filters are new in Spectra 0.9.1: older versions list such
a curve as unresolved.

Import options chosen when the CSV file was opened are in the binding too:
`csv://scope.csv?x=TIME&read=header:6;separator:tab;decimal:comma#CH1`. The
column names stand in line 6 (`header:0`: the file has none), and the separator is
`comma`, `semicolon`, `tab`, `pipe` or `space`.

Excel, NumPy and MATLAB files have `csv://` bindings too, with the names that the
column picker shows: `csv://run.npz?x=t#pos[:,0]`. The sheet of a workbook with
several, or the table of a file with arrays of several lengths, is one of these options:
`csv://tests.xlsx?x=time&read=table:Run 2#speed`.

A layout is not a saved document: **File > Save** (`Ctrl+S`) writes a
workspace that contains the data; a layout only says where the data comes
from. Exporting a layout warns when a figure has no data source and would
open empty. Both use the `.spectra` extension; **Open Recent** and the start
page label each file as *Workspace* or *Layout*.

CSV files are stored by file name only. The layout also records the folders
those files were in, relative to the layout file (`data_dirs_rel`), so nothing
of your own folders goes into a file you share. Only a folder that has no
relative path, on another Windows drive, is recorded as it is (`data_dirs`).
When a layout is opened a CSV file is searched for next to the layout, in these
folders, in the working directory and in the folders of recently opened data
files; anything still missing can be picked in **File > Data Bindings**. If
this search would find another file of the same name first, or when the layout
uses two files of one name (`run1/imu.csv` and `run2/imu.csv`), the layout
stores the file with its path from the layout's folder, e.g.
`csv://../day2/flight.csv#alt`. `%`, `#`, `?`, `&`, `=` and control characters
in names are percent-encoded (`%23` for `#`). Scheme names are
case-insensitive.

A layout whose curves come from a log records which one that was
(`data_logs`, also relative to the layout file). It does not open the log
itself: the curves are drawn from the log that is open, so one dashboard serves
every flight. Event lines, flight modes and other reference lines are not
stored; those of a flight log are drawn from the open log.

The CSV files that were followed while they grow are in `followed_files`, as the
bindings call them, and are followed again when the layout is opened. Spectra
0.9.0 and older ignore it.

Bindings are recorded when a series is created: dropping a topic on a plot or
pressing **Plot** in the Topics panel records `topic://<name>`, plotting
columns from **Load CSV** records `csv://<file>?x=<x column>#<y column>` (with
`xformula=` when x was made from several columns), and
plotting a field of a log records `ulog://<topic>.<field>` or
`log://<topic>.<field>`, with `?x=` for a field over another.
Series created from code have no binding unless you set one with
`Series::set_data_binding()`.

## Opening a layout

Each series is created empty with its saved style, then its binding is
resolved:

- **topic://** — subscribes to the topic. If no publisher has declared it yet,
  the subscription is *pending* and starts receiving samples as soon as the
  publisher appears (status *Waiting*). Axes with a live topic follow the data
  until you pan or zoom, as with a dropped topic.
- **csv://** — the file is looked up as described above, and the column is
  matched by header name (`Column N` for a column without one). The transform
  steps of the binding are applied to the loaded data.
- **ulog://**, **log://** — read from the open log that has the field. Without
  one the **Data Bindings** window says so and has **Open log...**; the plots
  fill as soon as a log is open, whichever way that happens. **Replace log...**
  draws all of them from another one.

A plot that showed all its data when the layout was saved shows all of the data
that it gets now. A zoomed plot keeps its view, unless the new data is outside
of it.

A series whose binding cannot be resolved stays empty and its legend shows
`<label> [unresolved: <uri>]`. The **Data Bindings** window opens and lists
every binding with its status; select one to type a replacement URI, pick a
live topic, or **Locate file...** for a missing CSV. All series bound to the same file
name then use the file you picked, and their bindings name it, so a layout exported
afterwards opens with it. The window also lists curves that were plotted from CSV files
without a layout. Saving the layout again writes the original labels, not the
`[unresolved: ...]` text.

### The same plots with new data

`spectra --layout dashboard.spectra today.csv` draws the layout from `today.csv`
instead of the file it was made with. With several files, each one takes the place of
the layout's file whose columns it has; a file of the same name comes first, then the
order on the command line decides. If a file has only some of the columns, the curves of
the others stay empty and are listed in **Data Bindings**. A file that has none of them
opens in the column picker, as it does without a layout. A saved workspace after
`--layout` gets the new data in the same way.

Logs work the same way: `spectra --layout flight.spectra today.ulg`. A ULog takes the
place of a ULog and an MCAP recording that of a recording: the one of the same name
first, then in order. Fields are matched by topic and field name.

**Replace File...** does this for plots that are open, with or without a layout:
right-click a CSV file or a log in the Data panel. Every curve of that file, in all open
figures, then shows the column or field of the same name of the new file, and keeps its
style and transforms. An x computed with a formula is computed again. Curves whose column
or field the new file does not have keep their data, and a message names them. A log that
no curve shows any more is closed. It is one undo step. **Replace file...** and
**Replace log...** in the **Data Bindings** window do the same.

Curves that the PX4 add-on computes from a log, such as formulas and spectrograms, stay with
the log they were made from, and a message says so.

### Reports without a window

```bash
spectra --layout dashboard.spectra --export report.pdf --export report.html today.csv
```

writes the figures of the layout to files and exits. No window opens and no display is needed, so it
runs in a script, a cron job or CI. Like the rest of Spectra it needs a Vulkan driver. On a computer without
a GPU a software driver will do (`mesa-vulkan-drivers` on Ubuntu).

- The end of the name says what the file is: `.png`, `.svg`, `.pdf`, or `.html` for an interactive page that
  opens in any browser. `--export` can be given more than once. If the layout has several figures,
  `report.pdf` becomes `report-1.pdf`, `report-2.pdf` and so on.
- `--size 3.5x2.5in` sets the size of the figure (in `px`, `in`, `cm` or `mm`), `--dpi 600` the resolution of a PNG
  (300 for a size in inches, cm or mm, else 96), and `--theme dark` the theme (light without it).
- CSV, Excel, NumPy or MATLAB files, ULogs and MCAP recordings after the layout take the place of its own, as
  above. Without them the layout finds its own files. With the PX4 add-on, the curves that it computes, such as
  the roll in degrees, are in these files too; the flight modes and events that it draws are not.
- A curve without data is an error here, not an empty plot: the command says on stderr what is missing, for example
  `no column 'alt' in today.csv`, returns 1 and leaves files from earlier runs as they are. It returns 0 when
  every file is written, and 2 for a mistake in the command line.
- Curves of live topics have no data here, so a layout with them is refused.
- A workspace or figure that was saved with its data works in place of the layout. Curves in it that no file is
  given for, such as a fit, keep the data that they were saved with; the command names them on stderr. Results of
  formulas are computed again from the new data.

When a layout is opened in an empty window it also restores the data palette,
whether the Inspector is open and the navigation rail expanded, and how the
window was split between figures. The theme and the other panels stay as they
are. So do the Inspector and the rail when the file does not have
`inspector_visible` or `nav_rail_expanded` in its `"panels"`, such as one
written by a script. Opened next to existing figures it only adds tabs.

## Limitations

- Topic bindings resolve in the in-process app (`spectra`, the default when no
  daemon is running). `spectra --layout` stays in-process; in a multi-process
  `spectra-window`, topic bindings are reported as unresolved.
- Only 2D line and scatter series are rebuilt; 3D, surface, mesh and bar
  series in a layout are skipped. Show a 3D plot of a log in 2D before you save the
  layout: its curves keep the third field, and **Show in 3D** works after opening.
- Transforms are saved for data from CSV files and logs, not for live topics: a transformed
  topic opens with its values as they are published.
- The ROS2 app keeps its own session format (`ros_session.hpp`); it does not
  read or write layout bindings yet.
