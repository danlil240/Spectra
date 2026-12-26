# Using the Spectra App

What you can do in a Spectra window: arrange plots and panels, read values, edit data, compute new curves
and export. It is for the `spectra` app, also when it runs as `spectra-px4` or `spectra-ros`. Windows that
a script opens have the same tools for the plots.

Opening and saving files, comparing CSV files and recovering unsaved work are in
[Getting Started](getting_started.md#files-saving-and-recovery). Layouts are in [layouts.md](layouts.md),
live topics in [topics.md](topics.md).

**Find anything:** **Ctrl+K** opens the command palette. Type what you want ("grid", "screenshot", "statistics").
A command that cannot run now says what is missing. **F1** lists every key and mouse gesture.

The palette also finds the signals of the open files and live topics: type part of a name ("speed"), or `@` first to
see signals only. **Enter** plots the signal in the plot you clicked last, **Shift+Enter** in a new subplot, and with
**Ctrl** the palette stays open for the next one. A filled dot marks a signal that is already plotted.

**Without a mouse:** a tap of **Alt**, or **F10**, opens the menus; the arrows walk through them and **Enter** runs
the chosen row. **F6** gives the keyboard to the next panel and **Shift+F6** to the one before; there **Tab** and the
arrows go from control to control. **Esc** gives it back to the plot. On macOS only F10 opens the menus.

## Move around in a plot

| Action | 2D plot | 3D plot |
|---|---|---|
| Drag | Pan (Pan tool) | Orbit |
| Middle-drag | Pan with any tool | Pan (also Shift + drag) |
| Wheel | Zoom at the pointer | Zoom at the pointer |
| Shift + wheel | Zoom X only | Zoom the axis ranges |
| Ctrl + wheel | Zoom Y only | |
| Ctrl + drag | Zoom to a box | |
| Right-drag | Zoom | Along an axis: zoom the range of that axis |
| Double-click | Fit the view to the data (Pan tool) | Fit the view to the data |
| Drag, wheel or double-click on an axis | Pan, zoom or fit that axis only | |

- **A** fits the active plot and **R** all plots. **Home** goes back to the original view.
- The arrow keys pan, **+** and **-** zoom.
- A figure with more subplots than fit the window scrolls: turn the wheel beside the plots, or press **PageUp**
  and **PageDown**.
- **End** follows live data again after you panned away.

## Tabs and windows

Every figure is a tab.

- Double-click a tab to rename it. Right-click it to duplicate, split, move or close it.
- When the tabs do not all fit, turn the wheel over them. The button at the right shows how many are hidden,
  and lists them.
- **Split the window:** drag a tab into the plot area and drop it at a side, or use **View > Split Right**
  (Ctrl+\\) and **Split Down** (Ctrl+Shift+\\). **View > Arrange Figures** places all figures side by side,
  stacked or in a grid.
- **Move a figure to a window of its own:** drag its tab out of the window. Drop it on another Spectra window to
  move it there. **Escape** cancels. If it is the only tab, the whole window moves with its panels.
- **Closed a figure by mistake?** Choose **Reopen** in the message, or **Reopen Closed Figure** in the menu of a
  tab.

Closing a window closes its figures. Unsaved changes are asked about first.

## Panels

The buttons at the left of the window and **View > Panels** open the panels: Data, Inspector, Timeline, Topics,
Log Browser, Plugins and Settings, and those of the add-ons.

Topics, Log Browser, Plugins and the panels of add-ons can be moved:

- **Drag the header** of a panel out of the Spectra window, also to another monitor. Drag it back to dock it:
  a side of the window lights up where the panel would go.
- Drop a panel **on the header of another panel** to make it a tab there.
- **Double-click the header** to take the panel out, and again to dock it.
- **Right-click the header** for **Open in Own Window**, **Dock Left**, **Dock Right** and **Dock at Bottom**.

Fields can be dragged from a panel outside the window onto a plot. On native Wayland and in the browser a panel
floats inside the Spectra window instead of leaving it.

In a small window, opening a panel can close the side panel that was opened first, so that the plots keep
enough room.

## Read values

- **Data tip:** click a curve. **Left** and **Right** step the selected tip by one sample, **Ctrl+Left** and
  **Ctrl+Right** jump to the next peak or trough. **Shift + click** another point for a second tip with the
  difference to the first. **D** adds a tip in the middle of the view, **Shift+Escape** removes all tips.
- **Crosshair:** **C**. Subplots with linked axes show it at the same place.
- **Compare at X:** **Shift+C** lists the value of every curve at the pointer.
- **Measure:** **M**, then drag between two points.
- **Two cursors across the plots:** **X**, see [below](#two-cursors-across-the-plots).
- **Statistics:** **Tools > Statistics...**
- **Find when something happened:** **Ctrl+F**, see [below](#find-events).

### Two cursors across the plots

Press **X** and click twice: the first click places cursor **A**, the second **B**. Both are lines through
every plot over the same x axis, so you can click a peak in one plot and its answer in another. The top plot
shows the time between them, and its frequency when the axis is in seconds, milliseconds or another unit of
time. The **Cursors** window lists every visible curve with its value at A and at B, the change, and the
minimum, maximum and mean between them.

| To | Do this |
|---|---|
| Move a cursor | Drag its line, or click somewhere else to move the one you used last |
| Place it off the samples | Hold **Alt**. Without it a cursor goes to the nearest sample of a curve under the pointer |
| Step it by one sample | **Left**, **Right** (with **Shift** ten samples) |
| Go to the next peak or trough | **Ctrl+Left**, **Ctrl+Right** |
| Show only what is between them | **Zoom to** in the window |
| Take the numbers along | **Copy as TSV** in the window |
| Remove them | **Esc** while the tool is on, or **View > Remove Cursors** |

The cursors stay when you pick another tool. **Tools > Statistics...** and **File > Export > CSV Data** have a
choice for the samples between them. A plot over something else, such as the spectrum of a signal, has no
cursors unless you link its x axis. They are not saved with the figure and are not in exported images.

### Limits and alarms

Right-click a line or a scatter > **Limits...**, or pick **Tools > Limits and Alarms...**, and type any of the four
levels: low alarm, low warning, high warning, high alarm. An empty field is no limit. A value on a limit is
still within it.

- **In the plot** the parts of the curve beyond a limit have the warning or the alarm colour, also in exported
  images.
- **In the legend** the name has that colour while the last sample is beyond a limit. A dot on the line sample
  stays when the signal was beyond one earlier. The **Topics** panel colours the topic in the same way.
- **The Limits window** lists every violation in the figure, the newest first: the signal, the level, when it
  started, how long it lasted and the peak. Click one to zoom to it. Right-click one to keep it as an
  [event](#mark-events). **Copy as TSV** copies the list.

Live signals are checked as their samples arrive, also in tabs that are not in front. Violations stay in the list
when a live plot has dropped their samples; the newest 1000 of each signal are kept. The list is made
again when the data or the limits change, and it is not saved. The limits are saved with the figure and in
[layouts](layouts.md), and undo takes a change back.

### Find events

Press **Ctrl+F** and type a condition over the curves of the figure, such as `current_a > 8` or
`speed > 1400 && current_a < 2`. The **Events** window lists every time it is true, with the start, the end, the
duration and the highest value (the lowest, for a condition such as `speed < 300`). Names, numbers and functions
are those of [Custom Formula](#custom-formula); **Insert curve** lists the names. Combine conditions with `&&`
(and) and `||` (or).

The list above the field has more to look for:

| Choice | What it finds |
|---|---|
| **Rises through**, **Falls through** | From where a curve goes through a value until it is back |
| **Peaks above** | The tops of a curve that are higher than a value |
| **Gaps longer than** | Where a curve has no samples for longer than a time. Empty: 10 times the usual time between two samples |

- **F3** and **Shift+F3** go to the next and the previous hit, and a click on a row goes to that one. The view
  moves only when the hit is not in it, and keeps its zoom. Right-click a row for **Zoom To**.
- A mark on the x axis of each plot shows where the hits are, as long as the window is open.
- **Options** leaves out short hits and joins those that are close together. When noise cuts a hit into many,
  **Join close hits** sets that for you. For the choices with a value, changes smaller than the noise of the curve
  do not count; you can type another size there.
- **Copy as TSV** and **Export CSV...** take the list along.

The list follows live data and edits. A missing sample neither starts nor ends a hit.

### Mark events

Give a stretch of the x axis a name, such as "Take-off" or "Motor 3 failed":

- Drag a box with the ROI tool (**I**) and choose **Keep as Event...**, or
- right-click a hit in the **Events** window or a violation in the **Limits** window > **Keep as Event...**, or
- place two cursors and pick **Tools > Keep Range as Event...**

The event is a band with its name behind the data, in every plot over the same x axis. It is saved with the
figure and in [layouts](layouts.md), and is in exported images.

| To | Do this |
|---|---|
| Move its start or end | Drag that edge in the plot, with the Pan, Select or ROI tool |
| Change the name, note or color | Right-click the band > **Event: ... > Edit...**, or double-click its row |
| See all events | **Tools > Marked Events**. A click on a row shows the event |
| Zoom to it, copy or export its samples, remove it | The same right-click menu, on the band or on the row |

**Copy Data** and **Export CSV** take the samples of one subplot or of all. Undo takes every change back.

### A region of the plot (ROI)

Press **I** and drag a box. It shows the statistics of the samples in the box, with these buttons:

| Button | What it does |
|---|---|
| **Copy Stats** | Copies the statistics as text |
| **Zoom to ROI** | Zooms the plot to the box |
| **Copy x range**, **Export x range...** | Copies the samples, or saves them as CSV. They take **every** series over the x range of the box, also samples above or below it. With several plots over the same x axis, the export asks for this one or all |
| **Keep as Event...** | Names the x range of the box and [marks it](#mark-events) in the plots |
| **Dismiss** | Removes the box |

## Edit data

**View > Data Editor** shows the samples of the active figure as a table.

- Click a cell to edit it. **Enter** goes to the cell below, **Tab** to the next one, **Up** and **Down** to the
  rows above and below. Ctrl+Z takes an edit back.
- **An empty cell makes a gap** in the curve. This works for the values, not for the first column.
- Click a sample in the plot, and the table goes to its row.

Editing changes the curve in Spectra, not the file it came from.

### When a CSV file changed

The Data panel marks a CSV file that is newer than its curves. Open the file again: the column picker then has a
**Reload the 3 curves** button, which gives the curves the data that the file has now. Styles, transforms and x formulas
stay. If you zoomed in and the new data has nothing in that view, the plot moves to where the data is.

To load a *different* file into the same plots, right-click the file in the Data panel and choose
**Replace File...** ([more about it](layouts.md)).

## Compute new curves

Select one or more curves first: choose the Select tool (**S**) and click a curve, and **Shift + click** to add
others. If a plot has only one curve, you need not select it. The **Transforms** menu shows at its top what it will work on.

**Put Result In** in the same menu sets where every result goes:

| Choice | Result |
|---|---|
| **Same Plot** | A new curve beside the source |
| **New Subplot** | A new curve in a subplot below the source |
| **Replace Source** | The data of the source changes. Ctrl+Z gives back exactly the samples there were |

The menu has:

- **Math:** absolute value, negate, logarithms, exponential, root, square, reciprocal, sine, cosine
- **Scale:** Normalize 0-1, Standardize, Scale, Offset, Clamp
- **Calculus:** Derivative (`dy/dx`), **Step Difference** (each sample minus the one before, without dividing by the
  time between them), Cumulative Sum
- **Signal:** FFT. **Filter:** Low-pass
- **Show Spectrum** and **Show Spectrogram**, in a new figure

Where a function has no value, such as the logarithm of 0, the curve gets a gap.

### Combine curves

**Combine Selected Series** makes one curve from several: difference, ratio, sum, mean, minimum, maximum, product or
magnitude (the length of an x, y, z vector). Difference and ratio take exactly two curves, in the order you selected them.

The curves need not have the same timestamps. The result has the timestamps of all of them, and values in between are
interpolated.

### Custom Formula

**Transforms > Custom Formula...** computes anything else. A plot shows the result while you type.

- **`y`** is the curve that the formula is applied to, and `x` its time: `y * 2`, `deriv(y)`, `integ(y)`,
  `lowpass(y, 5)` (cutoff in Hz). With several curves chosen under **Apply to**, each gets a result.
- **Curves by name:** click a curve to put its name in, for example `speed - target`. A formula that names curves and does not use
  `y` gives one result, at the timestamps of all of them. A curve whose name cannot stand in a formula is called `s0_y`,
  `s1_y` and so on.
- **Functions and variables** lists everything a formula can use.
- **Save Preset** adds a named formula to the Transforms menu.

**Gaps:** if a curve that is read stops for more than 10 times its usual sample spacing, Combine and formulas leave a gap
there instead of drawing a line through missing data.

## Export

| Key | What it does |
|---|---|
| **Ctrl+Shift+E** | Export Figure: format (PNG, SVG, PDF), theme, style, size, DPI and a preview |
| **Ctrl+E** | Repeats the last export of the figure; the first time it opens the dialog |
| **Ctrl+Shift+C** | Copies the figure as an image |
| **Ctrl+Shift+D** | Copies the data for a spreadsheet |

**Large series in SVG and PDF:** a series with more than 100,000 shapes is put into the file as a picture, because
most viewers open such a file slowly or not at all. Tick **Large series as shapes** to keep the shapes. In code this is
`vectors_only`, in C++ (`ExportOptions`), Python and Rust.

**CSV** (**File > Export > CSV Data...**) has three options:

- **Visible x-range only** leaves out what is not in view.
- **Shared x column** writes one x column for all series that have the same x values. Series with other x values
  get their own.
- **Selected series only**.

If the x axis shows dates, the file has dates as well.

## Settings

**Ctrl+,** or **Tools > Settings...** opens the settings. The box at the top searches them.

- **Appearance:** theme, data palette, a preview of colour-vision deficiencies, the size of the interface, theme files
  ([own themes](getting_started.md#own-themes)).
- **Motion:** *As the system asks*, *Full* or *Reduced*. With *Reduced*, views and panels go to their end at once
  instead of gliding.
- **Shortcuts:** change any key.
- **UI Defaults:** the panels that open at the start; line width, text size, legend position and number format of new plots.

**Undo:** Ctrl+Z takes back changes to plots, data and layout; Ctrl+Y or Ctrl+Shift+Z does them again.
**Edit** names the step. Choosing a theme or palette is not an undo step.

**Slow graphics hardware:** start Spectra with `SPECTRA_MSAA=1`. It turns off the smoothing of outlines, which takes 4
samples per pixel by default (1 in windows on a computer without a GPU).

## Start with files or an add-on

```bash
spectra data.csv flight.ulg                       # open files
spectra run1.csv run2.csv                         # compare files with the same columns
spectra --layout dashboard.spectra today.csv      # a saved layout with new data
spectra --addon PX4 flight.ulg                    # the same as spectra-px4 flight.ulg
spectra --addon "ROS 2" --topics /cmd_vel:linear.x   # the same as spectra-ros --topics ...
```

`--addon NAME` takes the rest of the line: everything after the name goes to the add-on. `spectra --help` lists all
options. The add-ons have their own pages: [PX4](https://danlil240.github.io/Spectra/px4-adapter.html) and
[ROS 2](https://danlil240.github.io/Spectra/ros2-adapter.html).
