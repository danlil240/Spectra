# Using the Spectra App

What you can do in a Spectra window: arrange plots and panels, read values, edit data, compute new curves
and export. It is for the `spectra` app, also when it runs as `spectra-px4` or `spectra-ros`. Windows that
a script opens have the same tools for the plots.

Opening and saving files, comparing CSV files and recovering unsaved work are in
[Getting Started](getting_started.md#files-saving-and-recovery). Other guides:
[shareable layouts](layouts.md) and [live topics](topics.md).

**Find anything:** **Ctrl+K** opens the command palette. Type what you want ("grid", "screenshot", "statistics").
A command that cannot run now says what is missing. **F1** lists every key and mouse gesture.

The palette also finds the signals of the open files and live topics: type part of a name ("speed"), or `@` first to
see signals only. **Enter** plots the signal in the plot you clicked last, **Shift+Enter** in a new subplot, and with
**Ctrl** the palette stays open for the next one. A filled dot marks a signal that is already plotted.

And it finds the fields of the Inspector and of Settings ("line width", "x range", "font size", "ui scale"): **Enter**
opens the panel, scrolls to the field and gives it the keyboard. Fields of a plot are those of the plot you clicked
last, or of the curve that is selected.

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
| Ctrl + drag | Zoom to a box; a narrow one over the whole height of the plot zooms X only | |
| Right-drag | Zoom | Along an axis: zoom the range of that axis |
| Double-click | Fit the view to the data (Pan tool) | Fit the view to the data |
| Drag, wheel or double-click on an axis | Pan, zoom or fit that axis only | |

- A click on a legend entry hides the curve, and **Ctrl+click** selects it (with **Shift** too: adds it to the selection).
- **A** fits the active plot and **R** all plots. **Home** goes back to the original view.
- **Shift+A** fits only the y axes, to what is in view: zoom in on a moment, press it, and every plot with a linked
  x axis uses its whole height. Turn on **View > Keep Y Fitted** and it happens after each zoom and pan. Setting the
  y range of an axis by hand takes that axis out of it. The setting is saved with the figure.
- The arrow keys pan, **+** and **-** zoom.
- A figure with more subplots than fit the window scrolls: turn the wheel beside the plots, or press **PageUp**
  and **PageDown**.
- **End** follows live data again after you panned away.

### Between 2D and 3D

A 3D plot of lines or points can be shown from the side as a real 2D plot, and a 2D plot in 3D. The view turns from the
one to the other, and everything of the new kind of plot is there: in 2D the cursors, transforms, annotations, export.

- **3D to 2D:** right-click the plot > **Show in 2D** > **XY**, **XZ** or **YZ**. The curves keep the third coordinate, also
  in a saved file, so **Show Another Plane** and **Show in 3D** are there in the same menu.
- **2D to 3D:** right-click the plot > **Show in 3D**. A plot that was 3D before gets its view back. In another one, two
  curves over one x become a line of x and both of them, and three curves a line of the three. With more
  curves, select the two or three first. When it cannot be done, the menu says why.
- Both are in the View menu and the command palette (**Ctrl+K**) as well. **Ctrl+Z** goes back.

Annotations, reference lines and marked ranges have no place in 3D: they go, and only Ctrl+Z brings them back. With
reduced motion on, the plot changes at once.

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

## Updates

When it starts, Spectra asks GitHub for its latest version, at most once a day. A message in the window tells you when
there is a newer one, and **Release Page** opens its page. Spectra does not download or install it. When it was installed
from the apt repository or with pip, the message has the command that updates it.

**Help > Check for Updates** asks at once. **Settings > UI Defaults > Check for new versions once a day** switches the
daily check off. The request is made with `curl`, or with `wget` when there is no `curl`, and sends nothing about you
or your data. A window that belongs to a running `spectra-backend` checks only when you ask.

## Panels

The buttons at the left of the window and **View > Panels** open the panels: Data, Inspector, Timeline, Topics,
Log Browser, Plugins, [Data Table](#data-table) and Settings, and those of the add-ons.

Topics, Log Browser, Plugins, Data Table and the panels of add-ons can be moved:

- **Drag the header** of a panel out of the Spectra window, also to another monitor. Drag it back to dock it:
  a side of the window lights up where the panel would go.
- Drop a panel **on the header of another panel** to make it a tab there.
- **Double-click the header** to take the panel out, and again to dock it.
- **Right-click the header** for **Open in Own Window**, **Dock Left**, **Dock Right** and **Dock at Bottom**.

Fields can be dragged from a panel outside the window onto a plot. On native Wayland and in the browser a panel
floats inside the Spectra window instead of leaving it.

Spectra opens as you left it: the size and place of the window, the open panels, their sides and widths. When the
monitor it was on is gone, the window opens on one that is there. A second Spectra opens a little beside the first.
On native Wayland the desktop decides where a window goes. **View > Reset Layout** puts the panels back at their
usual places, and **Settings > UI Defaults > Remember window and panels** switches all of this off.

In a small window, opening a panel can close the side panel that was opened first, so that the plots keep
enough room.

### Plot several signals at once

In the Data panel, **Ctrl + click** and **Shift + click** select more fields, and so do **Shift+Up** and
**Shift+Down**. **Ctrl+A** selects all shown fields of the file. Then:

- **Enter** plots them all in the active plot. When all of them are plotted already, it removes them.
- **Drag** one of them onto a plot to put them all there. Hold **Shift** at the drop to get a new subplot for each.
- **Right-click** one of them for the same and more, such as **Plot in New Figure**.

One **Ctrl+Z** takes all of it back. **Esc** ends the selection.

Two fields of a flight log or a recording can also be drawn **one over the other** instead of over time, for example
the track of a vehicle from above:

- Select the field for x, then **Ctrl + click** the one for y, and drag them onto a plot with the **right** button.
- Or right-click them > **Plot ... vs ...**, which is there for either order.

They get a new subplot when the plot has curves over time. If the fields are of two topics, x is interpolated at the
times of y; a whole number, such as a mode, keeps the value logged last. Fields named `x`, `y` and `z` of one position
are drawn to scale until you zoom. For a CSV file, right-click the column for x > **Use as X**.

Drop **one field more** on that plot and it is the z: the plot turns to 3D. [Any plane of it](#between-2d-and-3d) is a
2D plot again whenever you want one. With several curves in the plot, those of the topic of the field get it, or all of
them when it is of another topic; it is matched by time like x. A curve without a z lies at 0 until you drop one for it on
the 3D plot. On a plot over time a field stays one curve more, and **Shift** at the drop always makes a new subplot.

## States: columns of words

A column of words (`OK`, `WARN`, `FAULT`) is plotted as a strip of coloured bands: a band lasts until the word changes,
an empty cell is a gap, and the word stands in the band when it fits. Point at a band to read the word and how long it lasts.

- **Plot it** like any other column, from the column picker or the Data panel. Next to curves the strip stands at the
  bottom of the plot. For a low plot of its own under the curves, right-click the column in the Data panel >
  **Plot in New Subplot**.
- **Numbers that mean a state**, such as a mode, a flag or a counter with few values: right-click the curve >
  **Plot as > States**, or pick the column in the Data panel > **Plot as > States**. In a ROS recording the bands have the
  names that the message type gives to the numbers. **Plot as > Line** goes back.
- The same word has the same colour in every strip.
- **Logs:** texts in ULog and MCAP files are in the list too.
- A column with more than 64 different words cannot be plotted as states.

Statistics, transforms and tools that need numbers leave strips out. A [formula](#custom-formula) can use them:
`state == "FAULT"`.

## Read values

- **Data tip:** click a curve. **Left** and **Right** step the selected tip by one sample, **Ctrl+Left** and
  **Ctrl+Right** jump to the next peak or trough. **Shift + click** another point for a second tip with the
  difference to the first. **D** adds a tip in the middle of the view, **Shift+Escape** removes all tips.
  The **Data Tips** button at the left lists them. **Copy as TSV** and **Export CSV...** there give the series, x and
  y of each tip, and its difference to the first tip or to the one you choose at **Differences from**.
- **Copy a point:** right-click it > **Copy Point Data** > **Copy X**, **Copy Y** or **Copy All**. In a 3D plot, on an
  image cell and on a contour there is **Copy Z** too. The menu shows the values, which are copied with all their digits;
  **Copy All** puts a tab between them, so a spreadsheet takes them as cells of a row. Between two samples of a line you
  get the value on the line, marked *(interp.)*, as in the tooltip.
- **Crosshair:** **C**. Subplots with linked axes show it at the same place.
- **Compare at X:** **Shift+C** lists the value of every curve at the pointer.
- **Measure:** **M**, then drag between two points.
- **Two cursors across the plots:** **X**, see [below](#two-cursors-across-the-plots).
- **Statistics:** **Tools > Statistics...**
- **Find when something happened:** **Ctrl+F**, see [below](#find-events).
- **All numbers:** the [Data Table](#data-table).

### Dates and time zones

An x axis with dates says which time it shows: **UTC**, or for example **UTC+2**. Nothing there means that the file has
no time zone; the dates are then as in the file.

- **Axes > Time Zone** (or right-click a plot) switches the figure to local time, to UTC or back to the times of the
  data. **Time Zone** in the Inspector has all time zones. The choice is saved with the figure, so it looks the same on
  another computer.
- The tooltip, cursors, data tips, the status bar, copied tables and exported images have the same zone. A **CSV** file
  has it too, so that Spectra reads the same moments again.
- When the clocks go back, an hour comes twice: the tick where the second one starts says its offset, as in
  **02:00 UTC+1**.
- **Settings > UI Defaults > Time zone of dates** is for figures without a choice of their own.

A live plot starts with a date axis when the time of its samples is Unix time. **Axes > X Axis as Date/Time** switches it off.

### Two cursors across the plots

Press **X** and click twice: the first click places cursor **A**, the second **B**. Both are lines through
every plot over the same x axis, so you can click a peak in one plot and its answer in another. The top plot
shows the time between them, and its frequency when the axis is in seconds, milliseconds or another unit of
time. The **Cursors** window lists every visible curve with its value at A and at B, the change, and the
minimum, maximum, mean, standard deviation and RMS between them.

| To | Do this |
|---|---|
| Move a cursor | Drag its line, or click somewhere else to move the one you used last |
| Place it off the samples | Hold **Alt**. Without it a cursor goes to the nearest sample of a curve under the pointer |
| Put it at an exact place | Type the number in the window (not on a date axis) |
| Step it by one sample | **Left**, **Right** (with **Shift** ten samples) |
| Go to the next peak or trough | **Ctrl+Left**, **Ctrl+Right** |
| Show only what is between them | **Zoom to** in the window |
| Take the numbers along | **Copy as TSV** in the window |
| Remove them | **Esc** while the tool is on, or **View > Remove Cursors** |

The cursors stay when you pick another tool. **Tools > Statistics...** and **File > Export > CSV Data** have a
choice for the samples between them. A plot over something else, such as the spectrum of a signal, has no
cursors unless you link its x axis. They are not saved with the figure and are not in exported images.

### Data Table

**View > Panels > Data Table** lists the samples of the figure on screen, with a column for each curve. For a CSV
file right-click it in the Data panel and choose **Show as Table**; it need not be plotted. The table only shows values:
change them in the [Data Editor](#edit-data).

- **Rows:** a row is a sample of the first curve. Curves with the same timestamps show their own samples. A curve with
  other timestamps shows its value at the time of the row, in grey, read the way the cursors read it. **Rows** at the top
  takes the timestamps of another curve. Curves over something else, such as a spectrum, are left out.
- **States:** a [strip of states](#states-columns-of-words) and a text column of a file show their words. In a row with
  another time a strip shows, in grey, the state since its last sample. Sorting follows the alphabet.
- **Go to a time:** **Ctrl+G**, then a number, a time of day or a date and time.
- **Dates** are in the time zone of the figure, which the header names, as in the plot.
- **Click a row** to mark its time in the plots. While the two cursors are in use, the row moves cursor **A** instead.
  **Double-click** it, or press **Enter**, to move the plot there when that time is out of view.
- **Crosshair:** with the crosshair on (**C**), the table follows the pointer in the plot.
- **Sort:** click a header; click again for the other direction, and once more for the order of the samples.
- **Filter:** type a condition, such as `current > 8` or `abs(roll) > 0.5`. The names are those of the columns; `t` is the
  time and `i` the number of the sample. The end of a long name is enough when no other column ends the same.
  `a > 8 && b < 2` means that both are true, `||` that one of them is. States are compared by name, such as
  `state == "FAULT"` or `state != "OK" && speed > 2`.
- **Select cells** by dragging, or with **Shift** and the arrow keys. Below the table you see their count, sum, mean,
  minimum and maximum. **Ctrl+C** copies them for a spreadsheet; the right-click menu can add the names of the columns.
- **Columns:** drag the edge of a header to change the width and the header itself to move the column. Right-click a
  header to hide columns.

Filter the rows, click one of them and clear the filter again to see what was before and after it.

### Limits and alarms

Right-click a line or a scatter > **Limits...**, or pick **Tools > Limits and Alarms...** (and choose the curve there
if none is selected). Type any of the four levels: low alarm, low warning, high warning, high alarm. An empty field is
no limit. A value on a limit is still within it.

- **In the plot** the parts of the curve beyond a limit have the warning or the alarm colour, in a lighter or darker
  shade when the curve has nearly that colour, also in exported images.
- **In the legend** the name has the warning or the alarm colour while the last sample is beyond a limit. A dot on the line sample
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
duration and the highest value of what the condition compares, such as `abs(a - b)` in `abs(a - b) > 1` (the
lowest, for a condition such as `speed < 300`). Names, numbers and functions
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

### Files with a table

Tables open in the column picker, whatever they are written in:

| File | What becomes a column |
|---|---|
| CSV, TSV and other text | A column of the text. The name of the file does not matter: `.dat`, `.log`, `.asc`, `.out` or none is fine when there are rows of numbers in it |
| Excel (`.xlsx`, `.xlsm`) | A column of a sheet. Formulas have the value that Excel saved, cells with an error are gaps, and cells that Excel shows as dates are dates |
| NumPy (`.npy`, `.npz`) | An array, a column of a matrix (`pos[:,0]`) or a field of a structured array. `datetime64` is a date, complex numbers are two columns |
| MATLAB (`.mat`, versions 5 to 7) | An array, a column of a matrix (`pos(:,1)`) or a field of a struct (`log.gyro`) |

A workbook with several sheets has a **Sheet** list at the top of the picker. Arrays of one length are one table; when a file
has arrays of several lengths, choose which under **Table**. Each sheet or table that you open gets its own entry in the
Data panel, and a layout remembers which one a curve is from. What cannot be plotted, such as a single number (`fs = 1000`) or an array with
three dimensions, is named below the name of the file.

If a file does not open, the message says what it is. MATLAB files of version 7.3, HDF5 and Parquet are not read: save them
as `-v7` in MATLAB, or with `numpy.savez` in Python.

Spectra finds out how a CSV file is written: the separator, the decimal sign, dates, and where the names of the
columns are. They are in the row above the numbers, or in a comment above them, as `numpy.savetxt(header="time,a,b")`
writes it: `# time,a,b`. A row of units directly under the names, such as `s,V` or `(s),(V)`, is not data: the axis
labels show the units. The text can be UTF-8, UTF-16 with a byte order mark (**Unicode Text** in Excel, `>` in
Windows PowerShell) or Windows-1252. If something was read wrong, choose it under **Import options...** in the column
picker.

### When a CSV file grows or changed

Spectra looks at the files of the open plots once a second, and says so when one has new rows or was written again.
Nothing in the plot changes by itself.

- **Follow** shows new rows within about a second, for as long as it is on. It is in that message, in the menu of the file
  in the Data panel (right-click it), and in the command palette as *Follow CSV Files*. A plot that shows all of its data goes
  on showing all of it, and one that shows its newest samples moves along with them. If you look at an older part, the
  view stays there. **End** goes back to the newest samples, as with [live topics](getting_started.md). A curve whose x also
  goes back gets its new rows, but the view does not move along.
- **Reload** gives the curves the data that the file has now. It is in the message about a file that was written again,
  and in the menu of the file. Styles, transforms and x formulas stay. If you zoomed in and the new data has nothing in that
  view, the plot moves to where the data is. One undo step takes it back.

A followed file that starts over, such as a log that is rotated, is reloaded by itself, also as one undo step. New rows are
not undo steps. Only complete lines are read. A followed file keeps at most its newest 5 million rows and 100 million
values, or as many as it had at first when these are more.

Saving the figure or exporting a [layout](layouts.md) keeps which files are followed. A curve that you move, copy, paste or
duplicate stays with its file. The results of custom formulas and of **Combine** are computed again when their curves get
new data, and strips of states grow too. Histograms, bars, 3D plots and fits do neither: make them again for the new
data. The same goes for a result that you edited or moved, whose curve is gone, or that was saved by an older version of
Spectra. The message about the file names those in the same figure: "Not updated: fit of temp".
Excel, NumPy and MATLAB files cannot be followed, only reloaded, as their new rows are not at the end.

To load a *different* file into the same plots, right-click the file in the Data panel and choose
**Replace File...** ([more about it](layouts.md#the-same-plots-with-new-data)). This works for CSV files, ULog
flight logs and MCAP recordings.

## Compare several recordings

- **CSV files with the same columns:** open them together (`spectra run1.csv run2.csv`, or drop them on the window).
  Each column gets a subplot with a curve per file.
- **Flight logs and MCAP recordings:** plot what you want to see of the first one and open the others. Then right-click
  each of those in the Data panel > **Add to These Plots**: every plot gets the same field of that log beside the curve
  that it has. For a single field, right-click it > **Plot of All Files in New Subplot**.

Each file has one color in all plots. When a plot shows several fields of a log, each added log gets one line style
instead: dashed, then dotted.
Right-click a curve > **Hide run2.ulg in all plots** hides a whole file.

## Line up two recordings

Each recording starts its clock when it was switched on, so the same maneuver is at 6.7 s in one file and at
8.4 s in the next. Right-click a curve > **Shift in Time...**, or the file in the Data panel, and move it. All
curves and strips of states of the file move, in every plot and figure; a curve that is from no file moves alone.

Type the shift into **Shift**, or let Spectra find it with **Line up by**:

| Choice | It puts at the same time |
|---|---|
| **First rise through a value**, **First fall through a value** | the first time that each curve passes the number under **Value** |
| **Best match of the shapes** | the shapes of the two curves. **Match** says how alike they are then: 100 % is the same shape. The curves may have different sample rates |
| **First sample** | the starts of the two files |
| **Cursors A and B** | what you put the [two cursors](#two-cursors-across-the-plots) on: A on one curve, B on the other |
| **Data tips** | what the last two data tips are on |

**With** is the curve that stays where it is. **0 s** in that list puts the found point at 0. The window shows the
shift before you press **Apply**.

- The legend says it: `speed (run2), +1.70 s`.
- Data tips, cursors, statistics, computed curves and exported data use the shifted times.
- The file and the samples stay as they are. **Reset** brings back the original times exactly, and undo works.
- The shift is saved with the figure and in [layouts](layouts.md). When the file changed and you load it again,
  it stays. **Replace File...** drops it, because another recording starts at another time.

In the PX4 add-on this is the same shift that **Align both at arming** sets, and the flight modes move along.

## Compute new curves

Select one or more curves first: choose the Select tool (**S**) and click a curve, and **Shift + click** to add
others. If a plot has only one curve, you need not select it. The **Transforms** menu shows at its top what it will work on.

**Put Result In** in the same menu sets where every result goes:

| Choice | Result |
|---|---|
| **Same Plot** | A new curve beside the source |
| **New Subplot** | A new curve in a subplot below the source, which zooms and pans in x together with it, unless its x is another one (frequency, or a formula that computes x) |
| **Replace Source** | The data of the source changes. Ctrl+Z gives back exactly the samples there were |

The menu has:

- **Math:** absolute value, negate, logarithms, exponential, root, square, reciprocal, sine, cosine
- **Scale:** Normalize 0-1, Standardize, Scale, Offset, Clamp
- **Calculus:** Derivative (`dy/dx`), **Step Difference** (each sample minus the one before, without dividing by the
  time between them), Cumulative Sum
- **Signal:** FFT
- **Filter:** smooths a curve or takes frequencies out, see below
- **Show Spectrum** and **Show Spectrogram**, in a figure of their own. When the plot is zoomed in they use the samples
  in view, and the title says which

Where a function has no value, such as the logarithm of 0, the curve gets a gap.

### Filters

**Transforms > Filter** has these filters. Each opens a window with a preview of what the plot shows; **Detrend** asks
nothing.

| Filter | What it does | Delay |
|---|---|---|
| **Moving Average** | The mean of the samples in a window around each one | none |
| **Median** | The median of that window: takes single spikes out and keeps steps | none |
| **Gaussian** | A mean in which near samples count more. The width is its standard deviation | none |
| **Exponential** | Follows the signal with a time constant, from the past only | about the time constant |
| **Low-pass**, **High-pass** | Keep what is slower, or faster, than the cutoff (second order) | none, or as in a real-time filter |
| **Band-stop** | Takes one frequency out, such as 50 Hz hum. The width says how much around it goes too | none, or as in a real-time filter |
| **Detrend** | Takes off the straight line that fits the curve best | none |

- The window is a number of samples or of seconds. In seconds it works for samples at uneven times too.
- **No delay** runs a low-pass, high-pass or band-stop forwards and backwards over the samples, so that peaks stay where
  they are. Switch it off to see what a filter in a real-time system gives.
- A gap stays a gap, and the samples on both sides of a long one do not mix.
- A frequency must be below 0.45 times the sampling rate. The window says so when it is not.
- The time axis can be in milliseconds or another unit: Spectra reads it from the axis label, and **x is in**
  changes it.
- A CSV file that is reloaded, and a layout, get the filter again. On a live topic the result has the samples up to now, as
  with every transform: a formula with the functions over time below goes on with the topic.

### Combine curves

**Combine Selected Series** makes one curve from several: difference, ratio, sum, mean, minimum, maximum, product or
magnitude (the length of an x, y, z vector). Difference and ratio take exactly two curves, in the order you selected them.

The curves need not have the same timestamps. The result has the timestamps of all of them, and values in between are
interpolated.

### Custom Formula

**Transforms > Custom Formula...** computes anything else. A plot shows the result while you type, with
its lowest and highest value and its RMS. In a figure with several plots, the list beside **Same plot** picks the plot
that gets the result.

- **`y`** is the curve that the formula is applied to, and `x` its time: `y * 2`, `deriv(y)`, `integ(y)`,
  `lowpass(y, 5)` (cutoff in Hz). With several curves chosen under **Apply to**, each gets a result.
- **Curves by name:** click a curve to put its name in, for example `speed - target`. A formula that names curves and does not use
  `y` gives one result, at the timestamps of all of them. A curve whose name cannot stand in a formula is called `s0_y`,
  `s1_y` and so on.
- **Functions over time** look back from each sample, with the time in seconds:

  | Function | Gives |
  |---|---|
  | `mean(y, 2)`, `median(y, 2)`, `rmin(y, 2)`, `rmax(y, 2)`, `rstd(y, 2)` | The mean, median, lowest, highest value and standard deviation of the last 2 seconds |
  | `delay(y, 0.5)` | The value 0.5 seconds before |
  | `cummax(y)`, `cummin(y)` | The highest and lowest value so far |
  | `hold(y)` | The last value, also where `y` has a gap |
  | `since(y > 0)` | The seconds since the condition last became true; a gap before the first time |
  | `highpass(y, 5)`, `bandstop(y, 50, 5)` | What is faster than 5 Hz; everything but 50 Hz and 5 Hz around it |

  `deriv(y) - mean(deriv(y), 1)` and `delay(speed, 0.2) - target` work too. In formulas on live topics they give the same as
  on a recording, and the samples need not come at even times. They use the past only, so a mean is late by half its window:
  a [filter](#filters) is not.
- **States:** `state == "FAULT"` is 1 while the strip `state` shows that word and 0 otherwise, `!=` is the opposite.
  `state == "RUN" ? speed : nan` keeps the speed only while it runs.
- **Functions and variables** lists everything a formula can use.
- **Save Preset** adds a named formula to the Transforms menu.

**Gaps:** if a curve that is read stops for more than 10 times its usual sample spacing, Combine and formulas leave a gap
there instead of drawing a line through missing data.

## Fit a curve

Right-click a line or a scatter > **Fit...**, or pick **Tools > Fit Curve...**. The window shows the curve over the samples
while you choose, and its numbers:

- **Curve:** a line, a polynomial of degree 2 to 5, an exponential `a·e^(b·x) + c`, a power `a·x^b`, a sine, or your own
  formula. In a formula of `x` every other name is a number to find: `a * exp(-x / tau) + c`. If the search does not find
  them, type values that are near under **Start at**. The arrow beside the field lists the formulas you used before.
- **Samples:** all, those in view, or those between the two cursors.
- **The numbers** have their standard errors (±). **R²** is the part of the variation that the curve explains, and **RMSE**
  how far the samples are from it, in the unit of y. **Copy** copies the equation and the numbers with all digits.
- **Residuals in a new subplot** plots each sample minus the curve.

**Add Curve** puts the curve in the plot, named after its equation. When x is a date, or far from 0, the equation counts from
the start of the samples, as `t`. Samples without a value are left out. If no curve of the kind fits, the window says so and adds
nothing. The curve does not change when the samples do: fit again.

## Export

| Key | What it does |
|---|---|
| **Ctrl+Shift+E** | Export Figure: format (PNG, SVG, PDF, Interactive HTML), theme, style, size, DPI and a preview |
| **Ctrl+E** | Repeats the last export of the figure; the first time it opens the dialog |
| **Ctrl+Shift+C** | Copies the figure as an image |
| **Ctrl+Shift+D** | Copies the data for a spreadsheet |

**Large series in SVG and PDF:** a series with more than 100,000 shapes is put into the file as a picture, because
most viewers open such a file slowly or not at all. Tick **Large series as shapes** to keep the shapes. In code this is
`vectors_only`, in C++ (`ExportOptions`), Python and Rust.

**Fonts in SVG:** the text uses the Inter font where it is installed, and Helvetica or Arial elsewhere. From code,
`embed_font` puts the letters it uses into the file, in C++ (`ExportOptions`), Python and Rust.

**Interactive HTML** (**File > Export > Interactive HTML...**) writes the figure as one page that opens in any browser,
also without a network connection. Nobody needs Spectra to look at it:

- Drag to move, turn the wheel or pinch to zoom, **Ctrl + drag** for a zoom box, double-click for the first view. Linked
  plots move together.
- The page shows the values at the pointer. A click on a legend entry hides that curve.
- Marked ranges and strips of states are in it, and dates are in the time zone of the figure wherever the page is
  opened. The page has the names of marked ranges, not their notes.
- A y axis that stays fitted to the visible data does so in the page too.
- **The page contains the data** of the curves it shows, also outside the visible range. Whoever has the file has the
  data. Curves that are hidden when you export, and their data tips, are left out: show a curve first to have it in the
  page.
- A series with more than 200,000 points is thinned out: the page keeps the lowest and the highest point of every
  stretch and says so at the bottom. A strip with more than 200,000 bands keeps the longest ones, and puts short ones
  together that follow each other.
- 3D plots are pictures in the page: they do not turn or zoom.

In code: `save_html()` or a name that ends in `.html` in C++, `savefig("name.html")` in Python.

Without a window, for example every night in a script: `spectra --layout dashboard.spectra --export report.pdf today.csv`
([Reports without a window](layouts.md#reports-without-a-window)).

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
- **UI Defaults:** whether Spectra opens as it was left; the panels that more windows open with; line width, text size,
  legend position and number format of new plots; the time zone of dates.

**Undo:** Ctrl+Z takes back changes to plots, data and layout; Ctrl+Y or Ctrl+Shift+Z does them again.
**Edit** names the step. Choosing a theme or palette is not an undo step.

**Slow graphics hardware:** start Spectra with `SPECTRA_MSAA=1`. It turns off the smoothing of outlines, which takes 4
samples per pixel by default (1 in windows on a computer without a GPU).

## Start with files or an add-on

```bash
spectra data.csv flight.ulg                       # open files
spectra run1.csv run2.csv                         # compare files with the same columns
spectra --layout dashboard.spectra today.csv      # a saved layout with new data
tail -f -n +1 log.csv | spectra -                 # plot what a program writes, while it does
spectra --layout flight.spectra today.ulg         # also for flight logs and MCAP recordings
spectra --layout dashboard.spectra --export report.pdf today.csv   # written to a file, no window
spectra --addon PX4 flight.ulg                    # the same as spectra-px4 flight.ulg
spectra --addon "ROS 2" --topics /cmd_vel:linear.x   # the same as spectra-ros --topics ...
```

`-` stands for standard input: `my_program | spectra -` and `spectra - < data.csv` work too. The first line should have the
names of the columns, so give `tail` the option `-n +1`: without it, it leaves out the start of the file. The column
picker opens as soon as there is a row, and the plot goes on until the input ends. The data stays then; save the figure
to keep it. With `--layout`, the layout's curves show the input.

`--addon NAME` takes the rest of the line: everything after the name goes to the add-on. `spectra --help` lists all
options. The add-ons have their own pages: [PX4](https://danlil240.github.io/Spectra/px4-adapter.html) and
[ROS 2](https://danlil240.github.io/Spectra/ros2-adapter.html).
