# Changelog

All notable changes to Spectra are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).
Spectra is in a 0.x public preview: minor releases may contain breaking API changes.

Entries for 0.3.0 and earlier were reconstructed from the git history and GitHub releases and
summarise the main changes rather than listing every commit.

## [Unreleased]

### Added

- **From 3D to 2D and back.** Right-click a 3D plot of lines or points > **Show in 2D** > **XY**, **XZ** or **YZ**: the view
  turns until it looks straight on, and what is left is a real 2D plot, with cursors, transforms and everything else.
  **Show in 3D** turns it back, also after saving and opening the file. Both are in the View menu and the command
  palette too.
- **Show in 3D** for any 2D plot with two curves over one x (x, first, second) or three curves (first, second, third).
  With more curves, select the ones to use.
- A field of a log dropped on a plot of one field over another is the z, and the plot turns to 3D: drag x and y onto a
  plot with the right button, then drop z on it. Plots over time go on stacking what you drop.
- **Install or update the app with one line** on Linux and macOS: `curl -fsSL https://danlil240.github.io/Spectra/install.sh | sh`.
  On Ubuntu it sets up the APT repository; elsewhere the app goes into `~/.local`, without `sudo`.
- **The same on Windows**, in PowerShell: `irm https://danlil240.github.io/Spectra/install.ps1 | iex`. The app goes into the
  folder, the Start menu and the `PATH` of your user, without administrator rights, and is listed in Settings > Apps.
- **Python: save an animation as a video** with `sp.record("wave.mp4", update, duration=10)`, or `fig.record(...)` for a
  figure of a session. `update(t)` changes the plot before each frame, like the callback of `sp.live`. It writes `.mp4`,
  `.mov`, `.mkv`, `.webm` and `.gif` without a window, and no frame is lost when drawing is slow. It needs ffmpeg:
  `pip install "spectra-plot[video]"` brings one.
- **Ctrl+K** finds the fields of the Inspector and of Settings too: type "line width", "x range" or "ui scale" and press
  **Enter**. The panel opens, scrolls to the field and the field has the keyboard.

### Changed

- **The web site has a new look**, easier on the eyes and with figures that Spectra drew from the code beside them. All
  addresses and links into the pages stay the same. The guides (using the app, live topics, layouts, plugins and more)
  are pages of the site instead of Markdown files, the diagrams are drawn again, and tables can be read on a phone.
- **Cursors** window: type an exact position for A or B. It also lists the standard deviation and the RMS between them,
  and "Copy as TSV" has both before the number of samples. Short times and high frequencies read `5 µs` and `200 kHz`,
  not `5e-06 s`. A long name, such as that of a fit, is shortened there and no longer hides the numbers.
- **Custom Formula** is near the top of the Transforms menu. Its fields keep their place while you type, the preview also
  shows the RMS of the result, and in a figure with several plots the result can go into another of them. A long formula
  gives its curve a short name, so the legend stays small; a name you type is never shortened.
- **Fit** keeps still while you type a formula, shows the samples beside the curve, and remembers the last eight formulas
  you added a curve with.
- The CSV column picker is as high as its columns need (up to ten rows), shows the first rows of Excel files too, and no
  longer moves while you use it. Typing in the x formula replaces the column it starts with.
- **Limits**, **Events**, **Statistics**, **Shift in Time** and **Data Bindings** open at the upper right of the plot,
  beside the legend, and no longer over the start of a recording.
- **Limits** asks for a curve when none is selected and several could be meant. It took the first one.
- **Ctrl+click** on a legend entry selects its curve; with **Shift** it is added to the selection.
- A narrow zoom box over the whole height of a plot zooms to that slice of x, and one over the whole width to that
  slice of y.
- A second tab of the same file is called "heater (2)", so the two can be told apart.
- All dialogs have the same title bar with a close button, and **Esc** closes each of them as **Cancel** does. The list
  of shortcuts closes with **Esc** too, renaming a tab is a dialog like the others, and questions ("Unsaved changes")
  can be moved away from what they are about.
- A 3D surface needs a twelfth of the memory once it is drawn: 4 bytes for each point of the grid instead of 52, and
  4 instead of 94 with its edges shown. For 2000 x 2000 points that makes 17 MB instead of 208 MB. What it takes on
  the graphics card is the same. Translucent surfaces go from 148 to 124 bytes, because they are sorted for each view.
- The web site has a sitemap, page titles that say what each page is about, and a picture when you share a link to it.
- **Show Spectrum** and **Show Spectrogram** use the samples in view when the plot is zoomed in, and the title says which:
  "Spectrum of gyro (x 12 to 18)". Asked again for the same curve, they go to the tab that has it instead of opening
  another one.
- The **View** menu fits on a low screen: zoom steps, pane commands and the options of Compare are in submenus.

### Fixed

- Windows of the embed API show all of the tool bar. **Help**, its last button, was cut off at the bottom.
- The Windows app and the PX4 add-on start on a PC without Microsoft's Visual C++ runtime. The installers and the `.zip`
  files now bring its DLLs along; before, Windows only showed the name of a missing one, such as `MSVCP140.dll`.
- A curve that you move to another plot, copy, paste or duplicate stays with its file: **Reload**, **Follow** and layouts
  give it the new data like the other curves. It kept the old data without a word. To keep a run for comparison, save it
  under another name and open both files.
- When a CSV file is read again or grows, or a file or log is replaced with another one, the message names the curves in
  the same figure that stay as they are, such as a fit, or a formula whose curve was deleted: "Not updated: fit of temp".
- The result of **Custom Formula** or **Combine** is computed again when its curves get new data: with **Reload**,
  **Replace File...**, **Follow** and a live pipe. It kept the old data. One undo step takes back the new data and the
  results.
- CSV files with a row of units under the column names, as oscilloscopes and loggers write them, open without a
  warning or a gap at the start. The units show in the axis labels and the Cursors panel.
- The x formula in the CSV column picker can compare a text column with a word, such as `state == "STABLE" ? t : nan`.
- A filter that no column matches no longer puts a red error message over the CSV column picker.
- **Shift in Time**, opened with nothing selected, takes a curve of the plot in front instead of one in another tab.
- The list in the **Events** window keeps at least four rows when its options are open.
- **Move to** or **Copy to > New Subplot Below** keeps the x label, and zooms and pans together with the plot the
  curve came from. So does the new subplot of a transform or a formula, unless its x is another one, such as frequency.
- **Enter** plots as soon as the CSV column picker is open. It did nothing until you clicked somewhere.
- **Show Spectrum** and **Show Spectrogram** say which curve they used when several are selected.
- **Find Events** shows the highest or lowest value of what the condition compares: for `abs(a - b) > 1` that of
  `abs(a - b)`, not of `a`.
- The parts of a curve beyond its limits can be told from the curve also when it is orange or red: they get a lighter
  or darker shade of the warning or alarm colour.
- Automation: `key_press` goes to the dialog, list or text field that has the keyboard, with its modifiers, and no
  longer to the plot behind it.
- Automation: closing the app while a client waits for an answer no longer hangs for up to 30 seconds. The client gets
  the error "The app is closing".
- An animation goes on when its tab is dragged out into a new window or into another one, from where it was. It stood
  still until you pressed play. A paused one stays paused, and loop and speed go along.
- C++ programs that open several windows at once: the animation in front plays in each of them, not only in the first.
- A bracket in a text no longer breaks the reading of a file: `{`, `}`, `[` or `]` in the name of a formula, of a linked
  axes group or in a shortcut made Spectra skip what came after it.
- A plugin manifest with a number in a list no longer hangs Spectra at the start, and a damaged automation request no
  longer hangs the automation server.
- Native Wayland (`SPECTRA_WAYLAND_NATIVE=1`, or a system without XWayland): Spectra no longer crashes when the only
  mouse is unplugged, or a remote desktop session ends, while the mouse is over the window. The bug is in GLFW, which
  Spectra's own packages now build with a small patch. Packages that use the GLFW of the system (AUR, Homebrew) get
  the fix when GLFW has it.
- `tools/bench_compare/bench_compare.py` runs with the `spectra-plot` package from PyPI. It stopped with
  "Cannot find libspectra_embed" unless you had built Spectra yourself. It also says which Spectra it measured.
- Zooming in with a box, the keyboard or the menu stops where the numbers on the axis would no longer differ, as the
  mouse wheel does, and a message says so.
- A log with times of day plotted beside one that counts from the start of the system, or the other way round, no longer
  lands decades away from it: both start at their own beginning.
- The limits of a right-hand y axis are kept in saved files.
- **Pause** in the Timeline panel, or a clock that stands still, shows as "Paused" for plots that are fed by it. The label
  and the status bar said "Following" and "Live". **Space** and the label start the clock again.
- **Compare at X** lists a curve that has a gap there, as "NaN", instead of leaving it out.
- On a sample the status bar shows the same digits as the tooltip, and the lowest and highest value of a selected region
  have the same number of decimals.
- The spectrum of a field from a log is named after its file, as it is for a CSV file.
- New figures in two windows of the app no longer get the same name, such as "Figure 2".
- When the file dialog of the system fails, the message no longer shows the raw output of its helper program. That goes to
  the log.
- **Custom Formula** shows the result of **Save Preset** above its buttons, where it can be seen without scrolling.
- A new subplot joins the x link of the others when they are all linked, and an empty one shows their range.
- ROS 2: the second plot of a topic in a figure is linked to the time axis of the first one.
- ROS 2: the history in **Service Caller** shows the names of the services in a narrow panel too, and scrolls sideways.
- PX4: the preview of a derived signal in the log panel shows its unit.

### Removed

- Python: `Session.blob_store`. It belonged to a transfer of arrays through shared memory that was never used: every
  array goes through the socket, as before. The protocol and its message numbers are unchanged.

## [0.10.0] - 2026-12-30

The tools for PX4 and ROS 2 are now plugins that you switch on, so Spectra itself has only what everyone needs. The
packages for Linux and Windows are much smaller, and there is bold text and bars with round corners. Files of 0.9.2
open as before; the versions of the file formats, the IPC protocol (2.0) and the plugin API (2.3) are the same.

**Before you update:** programs that use the C++ library must be compiled again. If you compile them with Spectra from
the `.deb` or `.rpm` package, also install the new package `spectra-dev` (`.rpm`: `spectra-devel`). On Windows, unpack
`spectra-dev-<version>-win64.zip`.

On Windows and macOS, `spectra-px4` now needs Spectra of the same version: install both packages.

**After you update:** if you use the PX4 or ROS 2 tools in Spectra itself, and not through `spectra-px4` or
`spectra-ros`, switch them on once in the new version: **View > Panels > Plugins**, check **PX4** or **ROS 2**, and
restart Spectra.

### Added

- Bold text, drawn with the bold face of Inter and not with a thickened regular one: `title("...", bold=True)` and
  `text(..., bold=True)` in Python, `fontweight="bold"` in `spectra.pyplot`, `TextAnnotation::bold()` and
  `AxisStyle::title_bold` in C++, `TextOptions::bold` in Rust. Also **Bold Title** in the inspector. It is the same on
  the screen and in PNG, SVG, PDF and HTML files. Axis labels, tick labels and the title of a whole figure stay regular.
- Bars with round corners: `bar(..., corner_radius=6)` in Python, `BarSeries::corner_radius()` in C++,
  `BarOptions::corner_radius` in Rust, and **Corner Radius** in the inspector. The radius is in pixels and stays the same
  when you zoom. The end away from the baseline is round, of stacked bars only the outermost one. A bar with a start of
  its own (`bottoms`) is round at both ends.

### Changed

- **Spectra has no PX4 tools unless you add them.** The flight-log view, flight modes, events, presets and the MAVLink
  panel are off in `spectra` until you check **PX4** in the Plugins panel, also with the `spectra-px4` package
  installed. In the AppImage and in the windows of Python programs, where they were always on, they are off as well.
  The windows of Python programs have the switch in their Plugins panel too; it is the same one, and counts for the
  windows opened after it.
  Spectra still opens and plots ULog files, and `spectra-px4` works as before. `spectra --export` still draws every
  curve of a layout that was made with PX4.
- **On Windows and macOS, PX4 is a plugin of its own**, as on Linux, and no longer in the Spectra download. It comes
  with `spectra-px4`, which starts the installed Spectra instead of holding a second copy of it.
- **Spectra has no ROS 2 tools unless you add them** either: with `spectra-ros` installed, the ROS menu shows in
  `spectra` once you check **ROS 2** in the Plugins panel. `spectra-ros` works as before.
- Native plugins load on Windows and macOS too.
- `spectra-px4` and `spectra-ros` remember a window and panels of their own. They shared them with Spectra, so each
  opened with the panels of the one closed last. They start once with their usual panels; if Spectra still shows
  panels of theirs, **View > Reset Layout** puts them away.
- **The Linux packages are much smaller**: the download of `spectra` for Ubuntu 24.04 is 9 MB instead of 52 MB, and
  it takes up 25 MB instead of 137 MB. The AppImage has 14 MB instead of 51 MB. `spectra`, `spectra-backend` and
  `spectra-window` share one library instead of each holding all of Spectra, and the C++ library (static libraries,
  headers and CMake package) is now in `spectra-dev`. `.tar.gz` archives still hold everything.
- **The Windows installer is about half as large** (15 MB instead of 32 MB) and takes up 44 MB instead of 197 MB. The
  C++ library is no longer in it or in the `.zip`, but in `spectra-dev-<version>-win64.zip`.
- `cmake --install build --component Unspecified` no longer installs the C++ library; it is in the component `dev`.
  `cmake --install build` installs both, as before.

### Fixed

- macOS on Apple Silicon: Spectra opens its window with the Vulkan loader of Homebrew. It stopped with "Vulkan not
  supported".
- Linux: the desktop shows `spectra-px4` and `spectra-ros` as apps of their own in the dock and the window list, not as
  Spectra.
- `pkg-config --libs spectra` works with the Linux packages. It named the folder `/usr/local` and left out zstd and
  lz4, so programs did not link.

## [0.9.2] - 2026-12-29

Spectra plots one field of a log over another, such as a track from above, and the app says when there is a
newer version. The rest is mostly fixes: logarithmic grids, linked axes of flight logs, menus of floating panels,
and animations on Windows. Files of 0.9.1 open as before; the versions of the file formats, the IPC protocol
(2.0) and the plugin API (2.3) are the same.

**Before you update:** programs that use the C++ library must be compiled again. The Spectra app now asks GitHub
once a day for the newest version; the first section below says how to switch that off.

### Added

- **One field of a flight log or recording over another**, such as a track from above: select two fields in the Data
  panel (Ctrl + click) and drag them onto a plot with the right button. The one selected first is x. **Plot ... vs ...**
  in their right-click menu does the same, for either order. Fields of topics with different rates are matched by time,
  and x and y of one position have the same scale, also in an exported picture. Layouts and workspaces keep both fields.
- Right-click a point of a series > **Copy Point Data** copies its X, Y or Z, or all of them, with all their digits.
- The Spectra app asks GitHub once a day whether there is a newer version, and says so in the window. It installs
  nothing. **Settings > UI Defaults > Check for new versions once a day** switches it off, and **Help > Check for
  Updates** asks at once. Programs that use the library do not check, unless they set
  `AppConfig::check_for_updates`.
- `savefig("plot.svg", embed_font=True)` puts the letters it uses into the file, so that the text looks the same where
  the Inter font is not installed. Also in `spectra.pyplot`, C++ and Rust (`ExportOptions`).
- Text and arrows can leave the plot area, such as a subtitle above the plot: `text(..., clip=False)` in Python,
  `clip_on=False` in `spectra.pyplot`, `TextAnnotation::clip(false)` in C++ and `TextOptions::clip` in Rust.
- `sudo apt install spectra-ros` also works on Ubuntu 26.04 with ROS 2 Lyrical. Until now there was a package only for
  ROS 2 Jazzy on Ubuntu 24.04.

### Fixed

- Logarithmic axes: grid lines and tick marks at 2, 3, 5, 20 and so on are no longer darker than the ones at 1, 10
  and 100. A minor line was drawn under each of them. This showed with ticks of your own and on axes of less than two
  decades, on the screen and in all files.
- A drop-down list or menu of a panel in its own window, such as the connections of the MAVLink panel, is always
  above the panel. With some window managers it opened behind it.
- The plots of a flight log, and others that share an axis, can be unlinked. **Axes > Link X Axes** shows a check
  mark for them and choosing it unlinks them; **Unlink All** and **Unlink This Subplot** (right-click > **Link Axes**)
  work for them too. Before, only links made in the menu could be removed.
- Python and Rust: closing the window of a figure from the program ends its animation at once. Before, it went on until
  the window had started and closed, which took seconds on a slow computer.
- A curve that a right-click selected can be deselected with the mouse in Pan mode: leaving the menu without a choice
  drops the selection it made, and a click on the empty plot deselects. Before, that took Esc or the Select tool.
- A `.spectra` file that does not say whether the Inspector is open or the navigation rail expanded, such as a layout
  written by a script or an AI agent, leaves them as you had them. Before, it opened the Inspector and collapsed the
  rail, and Spectra then opened that way the next time too.
- Windows: a program can rename or delete a CSV file that is plotted, for example to rotate its logs. Before, that
  failed when Spectra was just looking at the file, which it does once a second.
- Windows: animations and live plots go on in all windows from the moment a title bar is pressed. They stood still for
  up to half a second, and as long as the minimize, maximize or close button was held.

## [0.9.1] - 2026-12-27

Spectra now finds things in recordings: places where a condition holds, signals beyond their limits, and what
lies between two cursors. It also opens Excel, NumPy and MATLAB files, follows files that grow, fits curves, and
writes figures as interactive HTML pages. Files of 0.9.0 open as before; the versions of the file formats, the
IPC protocol (2.0) and the plugin API (2.3) are the same.

**Before you update:** programs that use the C++ library must be compiled again, and `Animator` and `Keyframe`
are gone from it. An animation that sets no rate runs as fast as the display, so its callback should use the
time it gets and not count its calls.

### Added

- The command palette (Ctrl+K) finds the signals of the open files and live topics, with their file and
  unit. Enter plots a signal in the plot clicked last, Shift+Enter in a new subplot, and with Ctrl the
  palette stays open for the next one. `@` shows signals only.
- Every transform, the two-series combinations, Low-Pass Filter and Custom Formula are commands: the palette
  finds them, **Settings > Shortcuts** gives them a key and automation can run them.
- Menus and panels without a mouse: a tap of Alt or F10 opens the menu bar, Left and Right go to the menu
  next to the open one, and F6 / Shift+F6 give the keyboard to the next or previous panel. Esc gives it back
  to the plot. The switches, section headers and colour fields of the Inspector and of dialogs can be
  reached with Tab.
- Two cursors, A and B, through every plot over the same x axis (**X**, or **Cursors** in the toolbar). They show the
  time between them and its frequency, and for each visible curve the value at both, the change, and the
  minimum, maximum and mean between them. The arrow keys step a cursor by a sample or to the next peak.
  Statistics and the CSV export can take only the samples between the cursors.
- Limits on a signal: right-click it > **Limits...** and set a low and high warning and alarm. The curve has the
  warning or alarm colour beyond them, the legend and the Topics panel mark a signal that is out of its limits,
  and the **Limits** window lists each violation with its time, duration and peak. Layouts keep the limits.
- **Spectrum Options** has the scale **Amplitude (unit)**, on which the peak of a sine is its amplitude, and
  **Remove first** takes the mean, a linear trend or nothing off every segment.
- A series is renamed by typing over its name at the top of the inspector.
- Closing a log in the Data sidebar can be undone with Ctrl+Z, as closing a CSV file can. A ULog gets
  its plots back, with their flight modes and time origin.
- `get_figure_info` of the automation server marks event lines and flight-mode bands with
  `"reference_line": true`.
- Columns of words (OK, WARN, FAULT) in CSV, ULog and MCAP files are drawn as strips of coloured bands over
  the time axis. **Plot as > States** does this for whole numbers and booleans, formulas can compare words
  (`state == "FAULT" ? speed : 0`), and C++ has `Axes::states()`.
- **Find Events** (Ctrl+F) lists every place where a condition such as `current_a > 8 && speed < 1400` holds,
  or where a curve crosses a value, peaks or has a gap. F3 and Shift+F3 go through them.
- Marked events: a range of the ROI tool, two cursors, a hit of Find Events or a limit violation can be kept
  with a name, a note and a color, as a band in every plot over the same x axis. In Python:
  `ax.set(marked_ranges=[...])`. The ROI tool also exports the samples of its range.
- **Shift in Time...** lines up recordings that started at different times: type a shift, or let Spectra find
  it from a value, the shapes of the curves, the cursors or two data tips. All curves of the file move.
- Flight logs (ULog) and MCAP recordings can be replaced and compared like CSV files: **Replace File...**,
  **Add to These Plots**, **Plot of All Files in New Subplot**, and `spectra --layout flight.spectra
  today.ulg`.
- Spectra says when a plotted CSV file grew or was written again. **Follow** shows new rows about once a
  second, **Reload** reads the file again. `my_program | spectra -` plots CSV from standard input.
- Excel workbooks (.xlsx), NumPy files (.npy, .npz) and MATLAB files (.mat, version 5 to 7) open in the column
  picker. Text with columns opens whatever its name is, also in UTF-16 and with a header written as a comment.
- A Data Table panel lists the samples of the figure or of a file: sort, filter with a condition, go to a time
  (Ctrl+G), see sum, mean, minimum and maximum of the selected cells, and copy them.
- Several signals can be selected in the Data panel (Ctrl or Shift+click, Ctrl+A) and plotted at once.
- **Transforms > Filter**: moving average, median, Gaussian, exponential, low-pass, high-pass and band-stop
  with a live preview, and Detrend. They work with uneven times and gaps.
- Formulas can look back in time: `mean(y, 2)`, `median`, `rmin`, `rmax`, `rstd`, `delay`, `cummax`, `cummin`,
  `hold`, `since`, `highpass`, `bandstop`, and combine conditions with `&&` and `||`.
- **Fit Curve...**: line, polynomial, exponential, power, sine or an own formula, with standard errors, R² and
  RMSE, and a subplot of the residuals.
- **Fit Y to Visible** (Shift+A) fits the y axes to the samples in view; **Keep Y Fitted** does it after every
  zoom and pan (`ax.keep_y_fitted`).
- Date axes can show UTC, local time or another time zone: Axes > Time Zone, or `fig.time_zone =
  "Europe/Berlin"`.
- Data tips can be copied as a table or exported as CSV.
- Spectra opens with the window and panels as they were left. View > Reset Layout goes back, and Settings > UI
  Defaults > Remember window and panels turns it off.
- PX4: the events of a log are in the Messages tab and on the plots, a failsafe names its reason, *Failsafe /
  Arming* is a new preset, and *GPS / EKF Health* shows jamming, spoofing and EKF resets. In preset files a
  `field` that ends in `*` stands for the fields that change, and `"steps": true` draws steps.
- **Interactive HTML export.** File > Export > Interactive HTML..., or `savefig("plot.html")` in Python and
  C++, writes a figure as one page that opens in any browser, also offline: zoom, pan, values at the pointer,
  linked plots, legend clicks, touch. The page holds the data of the curves it shows; hidden ones
  are left out. 3D plots are pictures in it.
- **Reports without a window.** `spectra --layout dash.spectra --export report.pdf today.csv` (or `today.ulg`)
  writes the figures of a layout as PNG, SVG, PDF or interactive HTML with new data. `--size`, `--dpi` and
  `--theme` go with it; what is missing is an error with exit code 1. There is a man page for `spectra`.

### Changed

- With the arrow keys the choice in a menu passes over a submenu; Right or Enter opens it and Left closes it.
- F1 to F12 work while a text field has the caret.
- With two ULogs compared, the lines of the second log are dashed and have the colours of the lines they are
  compared with.
- The same field of two logs in one plot is named by its file: `gps/alt (flight1)`, `gps/alt (flight2)`. In
  the Log Browser of the PX4 add-on, that of the second log starts with `B:` as before.
- From the 41st series on, the colours are new hues instead of those of series 11 to 40 again.
- Legends beside a plot show longer names where there is room, and in narrow plots shorten the names instead
  of moving onto the curves.
- `Spectrum` in the Rust client has the new fields `amplitude` and `detrend`.
- **Transforms > Low-pass...** no longer delays the curve. The first-order `lowpass(y, 5)` is still in Custom
  Formula.
- The PX4 add-on's **Time > Shift left (s)** is now **Shift in Time...**.
- The Data panel's "CSV files" are now "Table files".
- ULog fields of whole numbers or booleans are drawn as steps, and a y axis with only whole numbers has
  whole-number ticks.
- Date axes made from Unix times or from dates with a time zone say "UTC", and a live topic with Unix time
  starts with a date axis.
- `Figure::save_png("plot.html")` is refused with a message; it wrote a PNG under that name.
- An animation that sets no rate runs as fast as the display its window is on, for example at 120 fps
  instead of 60, so its callback is called more often: use the time it gets, not the number of calls.
  `fps()` and `on_update(fps, callback)` set another rate. Recordings without a rate stay at 60 fps, and so
  do animations of programs that show their figures through a `spectra-backend` (Python, Rust, `SPECTRA_SOCKET`).
- The AppImage for all distributions with glibc 2.35 or newer is now `Spectra-<version>-x86_64.AppImage`, without
  `_ubuntu22.04` in its name. The builds for Ubuntu 24.04 and 26.04 keep their suffix.

### Fixed

- A `{` or `}` in a title, an axis label or a series name no longer makes figures, subplots or lines
  disappear when a layout is opened, and a text that ends with a backslash comes back as it was.
- Settings: names of themes and palettes that contain quotes or backslashes are read as they were saved.
- Replacing the data of a long line (`set_x`, `set_y`, `set_data`) with `float32` values is as fast as in
  0.5.1 again: 10 million points with `EmbedSurface` in Python, set and drawn, take 7 ms instead of 23 ms.
  Python no longer makes `float64` arrays of `float32` ones (since 0.8.1), the new samples go into the
  memory of the old ones, and the renderer prepares a line for panning only when it is drawn again.
- Clicking a plotted field in the Data sidebar removes its curve only from the figure on screen, not from a
  hidden one, and Ctrl+Z brings it back.
- Adding a ULog field keeps the zoom, and one of the compared log no longer makes the linked plots jump to
  the time range of both logs.
- Topic Echo gets every message of a bag that is played while the panel is behind another tab.
- Alt+Left returns to the 3D view before **Original View** or **Fit All Axes**.
- The Log Browser says when a log is not there, with its full path.
- A plot with automatic limits is fitted again when its file is opened in a window of another size.
- The frame rate at the top of the window counts the frames of the last half second. It showed up to
  999 fps on a display of 120 Hz, because it averaged the times between frames, and two of them often come
  right after each other.
- A playing animation is drawn at its own rate, and a window whose animated tab was dragged out rests. Both
  were drawn as often as the display allows.
- Animations in two windows no longer slow each other down when the display is late with an image for one of
  them. On Linux both fell from 120 to 96 fps for seconds at a time.
- Windows: animations keep their rate, up to that of the display, while a window is moved or held by its
  title bar. Every message of the drag drew all windows, and Windows held the app up until the display had
  shown the frames that waited for it. This needs a graphics driver with the MAILBOX present mode.
- Windows: with a panel in its own window, animations run at full rate instead of about two thirds of it, and
  the hangs of up to 5 s that came with it on NVIDIA are gone.
- Windows: docking or closing a panel that had its own window could crash the app.

### Removed

- C++: `Animator` and `Keyframe` (`spectra/animator.hpp`), which did nothing. The easing functions stay in
  that header; animate with `Figure::animate()`.

## [0.9.0] - 2026-12-26

Panels leave the window and come back, a CSV file can be replaced by another one or compared with others,
and several hundred faults are fixed, among them crashes and damaged GIF recordings. Files of 0.8.1 open
as before; the file formats, the IPC protocol (2.0) and the plugin API (2.3) are the same.

**Before you update:** programs that use the C++ library must be compiled again. `spectra.pyplot.imshow`
now has row `i` at `y = i`, like matplotlib. In the ROS Parameter Editor a value is sent only when you press
**Apply**.

### Added

- Panels leave the window: drag the header of Topics, Log Browser, Plugins or an add-on's panel out of
  the Spectra window, also to another monitor, and drag it back. A side of the window lights up where the
  panel would dock; dropped on the header of another panel it becomes a tab. A double-click on the header
  takes the panel out or docks it, a right-click lists the places. Fields can be dragged from a panel
  outside onto a plot. On native Wayland and in the browser panels float inside the window.
- `show_axes(false)` leaves only the data and the title of a 2D or 3D plot: no frame, grid, ticks, labels
  or 3D arrows, and in 2D the plot takes their room. In C++, Python and Rust, in the inspector as **Show
  Axes**, and in SVG and PDF files. `plt.axis("off")` in `spectra.pyplot` does the same; before, it only
  warned.

#### Using plots

- PageUp and PageDown scroll a page of subplots.

#### Files, layouts and data

- The CSV column picker has import options: header line, separator and decimal sign.
- The CSV column picker makes the x axis from several columns: **Seconds + fraction** adds a seconds column and
  a column of milli-, micro- or nanoseconds, and **Formula** computes x from any columns
  (`sec + nanosec / 1e9`). Layouts save the formula, and the Data panel plots more columns against the same x.
- **Replace File...** on a CSV file in the Data panel loads another file into every plot that used it. Styles,
  transforms and x formulas stay, and one Ctrl+Z takes it back.
- CSV files with the same columns are plotted together: drop `run1.csv` ... `run5.csv`, or start
  `spectra run1.csv run2.csv`, and one column picker is for all of them (**Apply to all 5 files**). Each column gets
  a subplot with a line per file, and a file has the same colour in every subplot. One Ctrl+Z takes them back.
- The column picker adds a file to the plots that show its columns already: **Plot into > Plots with the same
  columns**.
- **Hide run2.csv in all plots** in the right-click menu of a curve or legend entry hides a file in every subplot.
- `spectra --layout dashboard.spectra today.csv` opens the layout with the data of `today.csv`. The column picker
  opens only for a file that has none of the layout's columns.
- The Data Bindings window also lists curves plotted from CSV files without a layout, and the Data panel lists
  the CSV files of an opened layout.

#### Windows, tabs and panels

- The mouse wheel scrolls the figure tabs when they do not all fit, and the button at the right shows how many
  are hidden.
- A reopened workspace lists the data files it was made from in the Data panel; one click opens a file to plot
  more from it.

#### Python and Rust

- Bar series have a property `bottoms`: where each bar starts (Python `bar(..., bottoms=[...])`, C++
  `BarSeries::bottoms()`, Rust `BarProp::Bottoms`).
- Marker styles `_` and `|` (horizontal and vertical stroke).
- Python: `spectra.pyplot` has 3D axes (`projection="3d"`: `plot`, `scatter`, `plot_surface`, `view_init`),
  `bar_label`, `stackplot`, `rcParams` for sizes, and colormaps that return colours (`plt.cm.viridis(0.5)`).
- Rust: `Figure::knob()` reads a slider of one figure.

### Changed

- Topics, Log Browser and Plugins open docked at a side of the window, no longer over the plot.
- A tab dragged out of its window opens with the tab under the cursor. The card on the cursor has the
  shape of the window, is held by its title, and shows over other Spectra windows too.
- ROS: the Parameter Editor sends a value only when you press **Apply**, unless you switch on Live-edit,
  which is remembered. Before, dragging the mouse over a number changed the robot at once. Numbers with a
  range have a slider with its ends, others an input field.
- Zooming out stops at a very wide view (10^15, or far around the data if it needs more).
- `spectra.pyplot.imshow` puts row `i` at `y = i`, like matplotlib: with row 0 at the top, the y axis runs
  downwards. Points, lines and texts drawn on an image are now on the right row. If your code turned the
  rows round to make up for this, remove that. `spectra.imshow` is unchanged.
- `plt.axis("on")` in `spectra.pyplot` shows the axes and keeps the limits, like matplotlib. Before, it
  fitted the limits to the data.

#### Using plots

- The ROI panel's buttons are called Copy x range and Export x range, because they take every series over the
  box's x range.
- Moving a legend can be undone.

#### Files, layouts and data

- An exported layout names your data folders only relative to the layout file, so it no longer shows your user
  name to the people you share it with.
- Large CSV files open several times faster: 10 million rows of 5 columns take 0.45 s instead of 3.7 s.
- MCAP logs open almost twice as fast.
- The Log Browser opens wider, and messages and parameters of a flight log can be read in it; the tabs are
  Topics, Messages, Parameters and Info.
- Opening a CSV file again after it changed offers to reload its curves; the Data panel shows when a file is
  newer than its curves.
- In the Data Editor a click anywhere in a cell edits it, and Enter, Tab and the arrow keys go on to the next
  cell.
- An empty cell in the Data Editor makes a gap in the curve.
- The Data Editor goes to the sample that is clicked in the plot.
- Plotting a large file takes less time and memory: four columns of 10 million rows appear in 0.6 s instead of
  2 s, with 1.4 GB less at the peak.

#### Windows, tabs and panels

- Subplots that share their time axis stand closer together, and rows get as low as 90 px before the page
  scrolls, so five plots fit a normal window.
- A panel dragged out of the side of the window keeps most of its height and is wider.
- On a small window, opening a panel beside the plots closes the side panel that was opened first when there
  is no room for both and the plots.
- Dragging the only tab out of a window moves the window with its panels, instead of making a new one.
- After a crash with several windows each workspace comes back in its own window with its own file.
- Save As and Save Layout suggest the name of the tab.

#### Look, settings and keyboard

- Number fields, lists and buttons in the Inspector have a visible outline in every theme.
- Bar Width in the Inspector is a percentage of the distance between the bars, so it works for any data.
- The command palette finds more everyday words (help, version, rename, sync, print, clear, max), and says
  where to look when nothing matches.
- Dialogs have Cancel and then the main button at the right, in every dialog.
- Some labels have the same name everywhere: Color, Date/Time Axis, Fit Now, Column Gap, Row Gap, Min Row
  Height, Hide Top/Right Border. Tools has a Settings... entry.

#### Drawing

- Markers on lines ("-o", "-s", ...) are larger and filled with the background, so that they stand out from
  the line.
- Scatter plots, markers and 3D points need about half the memory.
- Replacing the data of a long line (`set_x`, `set_y`) is up to three times as fast.

#### Transforms, formulas and statistics

- The result of Scale, Offset or a formula of y is named after the formula, such as "a * -3 + 10.5". Long
  chains of transforms are shortened in the legend.
- Check boxes and radio buttons have the same size and outline in all dialogs.
- CSV export and Copy Data write the x column of a date axis as dates instead of seconds since 1970.
- File > Data Bindings is available only while a layout is open.
- HistogramSeries has bin_range(), the range its bins cover (`bin_range` in Python and Rust).

#### Export and recording

- With "Shared x column", one series with other x values no longer turns the option off for the whole CSV
  file: series with the same x share a column, the others get their own.
- Python: `savefig()` is about ten times faster from the second file on (a small plot takes 20 instead of 220
  ms as PNG).
- Text in SVG and PDF files has the same size as on screen and in PNG. It was 21 % larger.
- Lines in high-resolution PNG files are as wide as on screen and in SVG. They were up to 25 % thinner.
- Recording a GIF no longer needs memory for its whole length and slows the app down much less. Spectra ROS
  records GIFs with 15 pictures per second at half size unless you change it.

#### Python and Rust

- Python: a script that saves several figures without `sp.show()` opens windows for the first two only and
  closes them at its end. New: `sp.figure(show=False)`.
- Python: `xlim`, `ylim` and `set_xlim`/`set_ylim`/`set_zlim` also take one pair, `xlim((0, 5))`.
- Python: `Publisher.publish()` sends NumPy arrays about ten times as fast.

#### Backend, C++ and C APIs, plugins and automation

- A second program that publishes a topic with a name already in use is refused with the reason. The app used
  to mix both streams in one plot.
- The Topics panel shows more of each name, keeps the end of a long one, and sorts the topics.
- The Topics panel and the log say what the UDP bridge received and what it could not read.
- The programs are about 5 MB smaller and start a little faster, as the logo is stored once.

#### ROS 2

- "New file after" in Record Bag begins a new file inside the same bag, as ros2 bag record does, so the
  recording opens and plays as a whole.
- spectra-ros shows its own panels first in the navigation rail, with names that fit.
- Topic Echo and Log Viewer open high enough to read.
- Add Display lists topics and can add all of them; scans, clouds and paths have different colours; labels in
  the 3D scene have an outline.
- The Topic Monitor shows more than twice as many topics in a narrow panel and leaves out hidden ones.

#### PX4 and MAVLink

- Restored tabs keep their names instead of being called "Last session".
- On a narrow window the plots of a flight preset stand in one column and are two to three times as wide.
- The Messages tab of a flight log shows the text of a message first and its module after it.
- With several flight logs open, the Log Browser unfolds the one whose plots are on screen.
- Parameters are exported through the save dialog only; the field for a typed path is gone.
- The names of the flight modes stand above the first plot in view instead of over its curves.
- The Timeline of a flight log shows the flight modes and events, has its ticks at round times of the plots,
  and plays at up to 20x.

### Removed

- C++: `App::render_secondary_window`, which nothing used. Every window has the full interface.
- The packages no longer install the SpectraIcons font files, which the app did not use.

### Fixed

- Linux: dragging a tab out of its window works on a busy GNOME desktop. The drag ended as soon as the
  tab left the window: no preview, and the new window opened at the window's edge.
- The same in native Wayland (`SPECTRA_WAYLAND_NATIVE=1`, or a system without XWayland). There the
  desktop chooses where the new window opens.
- The card on the cursor is drawn at the right size on displays scaled above 100 %.
- The skill for AI agents finds the running app on any port and never shows its access token to the
  agent or saves it in Claude Code's settings. It installs with pip first, and asks before `sudo`.
- The same skill explains 3D views, light and transparency, hidden axes, very large data, plots inside other
  programs and web pages, Python errors, and what to do about the question to restore unsaved changes.
- Links between 3D subplots are saved with workspaces and layouts, and linking them marks the file as
  changed. Before, they were gone after opening the file again.
- A workspace or layout opened next to other figures brings its axis links along. Links also come back
  when one figure of a workspace is damaged.
- **Link X/Y/Z Axes** in a figure with only 3D subplots shows a check mark while they are linked, and
  choosing it again unlinks them.
- Dragging a docked panel loose could crash the app: it used a part of the layout that was just freed.
- The packages for Ubuntu 26.04 are built with the standard libraries of Ubuntu, so they do not need a
  processor with AVX2.
- Closing a window no longer asks to save an empty figure, or a saved figure, workspace or layout that was
  only opened. A file added to the window of another file still asks, because Save writes both.
- Native Wayland (`SPECTRA_WAYLAND_NATIVE=1`) on a display with a scale, such as 150 or 200 %: the
  interface has its normal size, plots fill the canvas and follow the mouse, and a tab torn out gets a
  window of the right size.
- On a scaled display under X11, XWayland and Windows, the small texts, icons and logo of the start page,
  the title bar of detached panels, and the lines, markers and arrowheads of plots are as large, compared
  to the rest, as at 100 %. Lines in exported images and files keep their width.
- On the same displays, annotations, texts of shapes, numbers in heatmaps, colorbars, menus, the status bar,
  the handle of the inspector, the hint in a plot without data, and lines and labels in 3D ROS scenes are as
  large as at 100 % too, and axes no longer get about twice as many ticks. Exported files are unchanged.
- Dragging the tab of a figure with a 3D plot first and a 2D plot after it out of the window ended the
  program; so did adding a series to it through automation. In such figures reference lines, Edit Axes,
  Paste Series and dropped fields could do nothing, and a CSV could be drawn over the 3D plot.
- Undoing or closing a pane while dragging the divider between split panes could crash the app.
- Zooming far out on a chart with named categories no longer fills all memory.
- ROS: a loop in the TF tree crashed the TF Tree panel. The panel now names the frames of the loop.
- GIF recordings open again: every GIF of a window was damaged, and viewers showed an error or a black
  picture.
- ROS: bags recorded in Spectra keep the QoS of every topic, so `ros2 bag play` delivers `/tf_static`, `/map`
  and `/robot_description` to late subscribers.
- After you delete a live topic line, its samples no longer go on into the next line you add. The live
  window also no longer stays at the time of the deleted topic.
- A split view comes back with the right plot in each pane from a saved file, a layout or crash recovery.
  Files saved wrong by earlier versions open correctly too.
- A layout exported after **Replace file...** in Data Bindings opens with the new file, not the old one.
- 14-digit numbers in a CSV file, such as nanosecond counters, are no longer turned into dates.
- Double-clicking a cell in the Data Editor and typing replaces the whole value. Before, only part of it was
  replaced, so 5 could become 50699.
- A formula preset that names a series gives the same values as Apply when the series has a large offset,
  such as a pressure or a latitude.
- A 3D surface with gaps (NaN) in its first or last cell is no longer drawn flat in an empty box, and
  infinite values no longer spoil the automatic limits of 3D plots.
- An axis that runs from high to low, such as `ylim(100, 0)`, shows all its labels; before, only one was
  left. Zooming it with the wheel, a right-drag or a box works, and fitting the view keeps its direction.
  Before, one notch of the wheel collapsed the view, and a box or a fit turned the axis round.
- Python: dates without a time zone are drawn at the time given. Before, `datetime` values were moved by the
  time zone of the PC, so they did not match the same times as NumPy dates. Limits, ticks, reference lines
  and texts take dates too.
- Python: `pyplot.plot(x, y, marker="o")` draws the line with its markers, not only the markers.

#### Using plots

- Undo and Previous View also bring the right Y axis back.
- Ctrl+Z after zooming or panning several plots in a row brings all of them back, not only the first.
- Undo and Previous View move linked 3D plots together.
- Home and Fit of linked 3D plots return to the original ranges.
- Zooming out the ranges of a 3D plot stops at a useful width.
- Fit of linked axes that run backwards covers the data of all of them.
- A double-click on the Y tick labels fits bars, stems, images and every other series type.
- At a large UI scale the whole tick label reacts to the wheel, drags and double-clicks.
- A box zoom dragged past the plot ends at its edge.
- The Measure tool snaps to series on the right Y axis and shows their values in their own units.
- An ROI dragged past the plot ends at its edge, also for its statistics and Zoom to ROI.
- An ROI and a measurement stay with their figure and no longer lie over another tab.
- The ROI statistics follow the data: hidden, edited, removed and live series are counted as they are now.
- The text of a note is kept when you pick another tool or window while typing; only Esc cancels.
- The wheel and the first drag work on a plot while a text field has the focus, and each click with the
  Annotate tool places a note.
- Data Tip: Next Peak or Trough skips the steps of a stepped signal.
- The arrows of "No data in view" show clearly where the data is.
- A data tip on a series of the right Y axis is drawn on its curve and can be clicked and dragged.
- The hover box no longer covers the data tip you just placed or moved with the keys.
- The dy/dx of a data tip no longer changes with the zoom, and its label says over which X range it is fitted.
- A data tip on a live plot stays on its sample while old samples are dropped, and goes with it.
- Box plots, violins and bands can be selected in the plot and show their values on hover.
- A series that was hidden when a workspace was saved shows its name in the legend.
- Hovering a legend entry brings its series to the front; with many series the others fade further.
- A legend at the Best position moves off the data a few seconds after a zoom, pan or undo, also when nothing
  else happens.
- One Ctrl+Z takes back a double-click on a legend entry.
- A legend beside the plot can be dragged into the plot.
- Tab also selects series on the right Y axis and in the other plots, skips hidden ones, and Shift+Tab goes
  back.
- Ctrl+V pastes series into the plot you clicked last.
- A series dragged, moved or copied to another plot gets a colour that is free there.
- A series pasted into its own plot gets a number and a colour of its own.
- Play in the timeline starts at the playhead, also after a stop.
- Tools that work on 2D plots only are faded in a 3D figure, and the status bar shows the 3D mouse gestures.
- Shift with the selection box adds series, and the box can start in the margin.
- The wheel scrolls a page of subplots over its scrollbar and between the plots.
- The shortcut sheet lists all mouse gestures, also those of 3D plots.

#### Files, layouts and data

- Two CSV files with the same name in different folders are no longer mixed up in the Data panel, the legend
  and exported layouts.
- A layout opened after another one no longer takes a CSV file of the same name from the first layout's
  folder.
- Layouts that plot against the unnamed first column of a pandas CSV open again.
- Long file and topic names in the Data panel are shortened in the middle, and a tooltip shows the whole name,
  and the path, rows and size of a CSV file.
- Redo after undoing back past the first plot brings back all later steps, and the tab keeps its name.
- Exported layouts keep the transforms of a series: Scale, Clamp, FFT and the others are applied again to the
  data the layout loads.
- A layout with linked subplots no longer counts as modified just because it was opened.
- Replacing the file of a layout shows the new data in every subplot. Before, plots kept the old limits and
  stayed empty.
- A layout keeps the zoomed view of a time axis.
- CSV dates with one digit (2024-1-5 9:30), with a month name (15 Jan 2024) or with "UTC" at the end are read.
  Rows before 10:00 no longer vanish.
- CSV files with settings above the table (oscilloscopes, loggers) open with the right columns.
- A CSV file without a header keeps its first row when that row contains a word or "NA".
- A CSV file with a very long header over short rows no longer fills all memory; it is refused with the
  reason.
- A damaged ULog file with an impossible message format no longer fills all memory; the topic is named in a
  warning and the rest of the log opens.
- A small damaged ULog file could keep Spectra busy for minutes or without end.
- A damaged MCAP log no longer ends the app or fills all memory; it is refused with the reason.
- An MCAP log with a very deeply nested JSON message no longer crashes the app.
- A small damaged MCAP file could keep Spectra busy without end.
- An MCAP topic recorded on several channels is listed once with all its samples; before, its fields appeared
  twice under the same name.
- A damaged figure file (.spectra) no longer ends the app or fills all memory; it is refused with a message.
- A layout file that was cut off (a broken copy, a full disk) is refused with a message; before, it opened
  with figures missing.
- A field plotted from a log by double-click or drag can be stored in a shareable layout; before, the layout
  opened empty even with that log open.
- The layout of a flight log fills when the log is opened after it, says which log it was made from, and can
  be used with another log.
- The layout of a flight log no longer stores its event lines and messages as dozens of unresolved rows.
- A recording that was cut off, or has arrays too long to list, says so when it is opened.
- A log file that cannot be opened no longer opens the Data panel.
- The number of parameters adds up when two flight logs are compared.
- Double-clicking the X column in the Data panel no longer squeezes the plotted curves.
- The Data Editor no longer stores 7 when 7,5 is typed; text that is not a number is refused with the reason.
- The Data Editor lists the series on the right Y axis.
- The Data Editor shows the values of bar charts and stems.
- The Data Editor shows series names as they are written and names its columns after the data.
- The path prompt always opens with its path selected, so typing replaces it.
- A shared layout keeps the 2D plots of a figure that also has a 3D plot.
- A shared layout keeps the title and all axis labels of a 3D plot.
- A column plotted into a figure with a 3D plot gets its own plot below it instead of being drawn over it.
- Times in milli-, micro- or nanoseconds stay on the time axis of the plot when another column of the CSV file
  is added, the file is loaded again or a layout is opened.

#### Windows, tabs and panels

- In a split view, subplots that do not fit a pane are no longer drawn over the pane next to it; every pane
  has its own scrollbar and scrolls with the wheel.
- The end of a scrolling page of subplots, with its x-axis title, can be reached.
- The scrollbar of a page of subplots no longer covers the button that opens the Inspector.
- The faint lines between subplots no longer cut through the plots.
- A panel that floats over the window no longer covers dialogs, menus and the command palette.
- The mouse pointer changes over panels outside the window as it does inside: arrows at the edges, a text
  cursor in fields.
- On Linux, all windows and panels of Spectra are grouped under its icon in the dock and in Alt-Tab.
- A docked panel that was closed opens at the same place again, instead of floating over the plot.
- A docked panel can be dragged out by any part of its header, Escape during the drag puts it back, and the
  highlighted place is the one it gets.
- A panel window closed with its title bar or Alt+F4 no longer stays on the screen as an empty window.
- Dragging the edge of a docked panel no longer squeezes the plots away; a double-click on the edge gives the
  usual width.
- Tooltips of the tab strip, the status bar and the Timeline no longer touch the edge of their box.
- A figure tab that is dragged along the tab strip lands where the insertion mark shows, also when not all
  tabs fit.
- After switching tabs with the keyboard the previous tab no longer keeps a grey background and part of its
  underline.
- The x of a figure tab closes the figure when the mouse button is released, so a press can be taken back.
- The dot for unsaved changes is the same in the window title and on the tab. A data file that was only opened
  and plotted is not an unsaved change, so quitting does not ask about it.
- Opening or closing the Timeline no longer stops half way until the mouse moves.
- At a larger UI scale the Timeline opens high enough to show its ruler and playhead.
- Ctrl+B closes the Data sidebar again, and other shortcuts with Ctrl work while a text field has the focus.
- Opening a workspace with several figures into a split view gives each of them a tab.
- A workspace with one damaged figure keeps the pane layout of the others.
- After a tab is dragged out of a split view the figure that is visible there is the active one, not a hidden
  one.
- Live data in a tab that is not shown no longer keeps the window drawing at the full frame rate.
- Undo and redo show the tab they change and name it. The steps of a closed figure no longer do nothing: they
  leave with it and return with Reopen Closed Figure. Duplicate and Reopen keep notes, data tips and legend
  positions.
- Unsaved changes made just before a log-out, shutdown or closing the terminal are offered at the next start.
  Recovery also works in containers and after a restart. Quitting with several windows keeps their recovery
  copies until the windows close.
- Saving no longer replaces a read-only workspace, and a private file (mode 600) stays private.
- Open Recent keeps the workspaces that another window or another Spectra added.
- The Motion setting is no longer reset when another Spectra saves its settings.
- A workspace or layout with a damaged pane arrangement opens with its figures as tabs instead of ending the
  app.
- The text in an empty plot is centred also when it takes two lines.
- The start page is laid out in the part of the window that no panel covers.
- The picture of a dragged tab shows its data instead of an empty plot or an invented wave.

#### Look, settings and keyboard

- Typing a new axis range in the Inspector works for any pair of numbers: both are applied together on Enter
  or when you leave the fields, and an impossible range is marked instead of being ignored.
- Very small and very large axis limits keep their exponent in the narrow number fields of the Inspector.
- The Inspector is drawn at the right size on scaled displays and at a larger UI scale; before, only its text
  grew.
- Camera angles and the field of view set in the Inspector can be undone.
- The Inspector has a switch for the dots of a stem plot, and no longer offers a color for series that take
  their colors from a colormap.
- The preview curve in the Inspector shows single spikes of long series.
- "Reset to Defaults" in the Inspector undoes a style preset completely: grid, borders and text too.
- Statistics in the Inspector show enough digits for epoch times and other large values, and counts have
  thousands separators.
- The series list shows all series of a figure that has 2D and 3D plots.
- The command palette has the right size on scaled displays and stays inside small windows.
- Notifications no longer cover an open menu, and their close button is inside the card.
- Dialogs, notifications and the timeline have the right size on scaled displays, and the Plot button of the
  column picker stays visible in small windows.
- The timeline opens fully at once, its controls are in one line and none is cut off in a narrow window.
- The Data sidebar has its full width and icon size on scaled displays.
- The text cursor is visible in the Light theme; sliders and selected text have the theme's accent color.
- Dialogs can be used with the keyboard: Tab goes from control to control, Space presses it, and Enter runs
  the main button.
- Settings marks the active data palette and changed shortcuts, a changed shortcut can be reset alone, "Reset
  all settings" resets Motion too, and the search lists options before shortcuts.
- A figure with its own page color (for example the Paper style) fills the whole canvas; a strip at the right
  kept the theme's color.
- On a low window the arrows of the navigation rail no longer cover an icon, and a click on them scrolls. The
  Topics icon is a broadcast mast. In the Light theme the lower part of the side panels no longer turns grey.
- A theme file with only some colors, or with colors as "#rrggbb", no longer makes the interface black; the
  other colors come from Night or Light. An exported built-in theme can be edited and loaded again.
- A theme chosen from the command palette gets its own transparency values, as one chosen in Settings; own
  values stay when the theme's card is clicked again.
- Pressing Ctrl+Z several times shows one message instead of a stack over the plot, and the messages about a
  closed figure and full screen go away when they no longer apply.
- Commands that need a figure, such as Add Subplot or the styles, are grey in the command palette while no
  figure is open.
- Grid, Legend, Log Scale, X Axis as Date/Time and Fullscreen Canvas show a check mark in the menus while they
  are on, and grey entries of the Edit menu say why. Axes > Log Scale changes the plot that was clicked last,
  not always the first one.
- The menu on a curve has even rows, keeps Color, Width, Style and Plot as together, and has its spectrum
  entries in one submenu. Plot menus have the right size on scaled displays.
- The Plugins panel no longer says "No plugins loaded" below a loaded plugin; the folder settings are in a
  fold at the end. An empty Topics panel says how topics get there.

#### Drawing

- A sample with a blank or NaN before and after it is drawn as a dot. A file whose sensors write in different
  rows used to give an empty plot.
- Heatmaps, images and spectrograms on a log or square root axis are drawn where their values are, on screen
  and in PNG, SVG and PDF files. A spectrogram on a log frequency axis used to be one flat colour.
- RGBA images with clear pixels and smooth interpolation fade out cleanly instead of showing grey edges.
- Bars, bands (fill_between), stems, histograms, box plots and text annotations on a date axis are drawn at
  their exact time instead of up to a minute off, in C++, Python and Rust.
- "X axis as date/time" also works for Unix times in milliseconds, microseconds and nanoseconds.
- A curve added after another was removed, or to a flight log plot, no longer gets the colour of a curve that
  is already there.
- Zooming with the wheel keeps the time under the pointer; before, the plot changed its width between steps
  and the point drifted out of view.
- Reference lines added in the app follow the theme; they were nearly invisible on a light plot.
- The date below a time axis is that of the last tick, under which it stands, not of the first.
- The names of 3D axes stand beside the numbers of their own axis; before, X and Y could be read the wrong way
  round.
- 3D axis arrows no longer cover their names or tick labels, and the vertical one no longer floats inside the
  plot.
- Tick labels of 3D axes that do not all fit are thinned out evenly.
- Zoomed into a 3D plot, the axis numbers move to the grid lines instead of leaving the screen.
- 3D axes accept limits from high to low (a depth axis): the axis is mirrored instead of breaking the plot,
  and it can be moved and zoomed.
- In 3D plots, markers are no longer half covered by the line through them, and lines and markers that lie on
  a surface are visible.
- 3D lines are drawn with their line style and markers, and single samples between gaps are shown.
- Dense lines with gaps keep their highest and lowest values when the values are large.
- Horizontal and vertical reference lines cross the plot on any axis, also on times in milliseconds and in
  very narrow views.
- Contour lines and shapes keep their form at time stamps and other large coordinates.
- `spectra::xlim()`, `ylim()`, `zlim()` and the shape functions of the easy interface take doubles, so time
  stamps keep their seconds; `fplot()` is smooth far from zero.
- A new tick number format or decimal separator shows in all open plots at once.
- Automatic limits of 3D axes no longer show rounding noise.
- A column name with thousands of nested braces no longer crashes the program.
- Dashed, dotted and dash-dot lines can be told apart in the legend, on scaled displays and in exported
  pictures.
- Column names with dollar signs, such as "Price ($), Fee ($)", are shown as they are written.
- Texts of shapes and turned annotations end at the edge of their plot.
- The 3D tooltip shows the values of the samples, and says so when a value is interpolated.
- Dense bar plots and histograms have the colour of their series instead of the outline's.
- Hidden tick labels stay hidden, and 3D axes use the grid, label and tick colours that are set.
- Plots without a window (headless and embedded) no longer collect memory when their series are replaced in
  every frame.
- Live plots in the browser no longer collect GPU objects with every frame.
- Reversed limits of a log axis that end at 0 or below, such as `xlim(100, 0)`, show the data instead of 1 to
  10.

#### Transforms, formulas and statistics

- Transforms, Refresh Spectrum and the Custom Formula dialog work on series of the right Y axis. With such a
  series selected, they used another series or none.
- A transform no longer throws away the zoom. The y range changes only when the result would not be visible;
  when a part of it is outside the view, a message offers to fit it.
- The FFT transform and `lowpass`, `deriv` and `integ` in formulas read x in its real unit, such as
  milliseconds. The dialogs show the unit and let you change it. Before, x was always taken as seconds.
- In a formula, `x`, `t` and `s0_x` are the values of the x axis (epoch seconds on a date axis). They were
  counted from a hidden origin.
- Scale, Offset and Clamp use their numbers exactly. They were rounded to 7 digits.
- The transforms Square, Square Root, Reciprocal, Exp, Sin and Cos are exact for large numbers.
- The Clamp dialog keeps the numbers you type in any order. It says when Min is not below Max, instead of
  making a flat line.
- Enter applies the FFT parameters and the Spectrum Options.
- The header of the Custom Formula dialog has round corners.
- The number of the Overlap slider in Spectrum Options is no longer covered by the slider.
- Show Spectrum and Show Spectrogram work without a selection when the plot has only one series.
- Sonify Active Series plays the selected series and names it. Time follows x, gaps are silent and short
  spikes are heard.
- Show Spectrum, Show Spectrogram and the FFT transform show the right frequencies for times that are rounded
  to milliseconds.
- Spectra of logs with lost samples have the right frequencies, also in the PX4 Vibration preset, which says
  when the sampling is uneven.
- Show Spectrum uses the whole series when it has short pauses, and its title says how many seconds were used
  and how many pauses there are.
- Spectrograms of long series no longer lose short events: a column shows the maximum of all its segments, and
  the title says how many there are.
- min() and max() in a formula keep gaps, whichever argument has them.
- deriv() in a formula gives no value across a gap, as the Derivative transform.
- The Derivative transform no longer shows 0 where two samples have the same time.
- A formula with thousands of nested brackets or signs shows an error instead of crashing the app.
- The Inspector and the Statistics table show the right numbers for stem plots, histograms, bands, box plots,
  violins and 3D series.
- Panning and zooming a plot with millions of points stays smooth while the Statistics window is open.
- Statistics show dates on a date axis and enough digits to tell values apart, and copy them with full
  precision.
- The Statistics and Data Bindings windows open inside the plot area and close with Esc; Copy as TSV confirms.
- Histogram bins count past 16,777,216 values.
- Histograms of values that are close together and far from zero (GPS coordinates, timestamps) have even bins,
  and the hover text shows their edges with enough digits.
- Histograms of several columns in one plot have the same bins, so their bars can be compared, and the x axis
  is no longer named after the first column.
- Plot Function takes as many samples as the curve needs and warns when a typed number is too low, so fast
  functions no longer show a false beat.

#### Export and recording

- Export CSV Data, Copy Data and the accessible HTML table also hold the series on the right y axis.
- An export of CSV data, an HTML table, a sound or a theme that fails, for example on a full disk, leaves the
  old file as it was.
- Export CSV Data no longer proposes the name of the recording that is plotted, and does not write over it.
- Copy Accessible Figure Summary describes 3D axes, the right y axis and every kind of series, writes dates as
  dates and shows enough digits to tell the ends of a range apart.
- The accessible HTML table has a table for bars, histograms, box and violin plots, stems, bands, images,
  contours and surfaces, uses the axis labels as column names and writes dates as dates. What has no table is
  named in the file and in the message.
- An export through a plugin says in the window whether the file was written and which series the format does
  not hold. The plugin also gets the series on the right axis and chunked lines.
- Keys pressed in the Export dialogs and the CSV column picker no longer act on the plot behind them.
- Python: any number of figures can be saved or rendered on an NVIDIA card. After about 20 it used to fail or
  to go on with another GPU.
- An export that runs out of GPU memory and goes on without smoothing frees the memory of the first attempt.
- A PNG larger than the GPU can draw is refused with a message that names the limit. It used to be written
  with an empty part.
- Python: `savefig()` of a figure with a very large `figsize` says that the size is in inches and too large.
  It used to fill the memory and could end the backend.
- Exporting a figure with more subplots than fit the window gives each the height it has on screen, instead of
  squeezing all into the window's height. The x label below a tall stack is no longer cut.
- Notes and data tips placed in the window are in exported PNG, SVG and PDF files. The Export dialog has an
  option to leave them out.
- The legend in an exported file is in the corner where the window shows it, also after it was dragged.
- The legend and boxes of annotations cover the text under them in PNG files and videos, as in SVG and PDF.
- Text in high-resolution PNG files, in large font sizes and at interface sizes above 100 % has sharp edges.
- Dash-dot lines in exported SVG files keep their dots in viewers based on librsvg (GNOME, ImageMagick).
- SVG files open when a label holds bytes that are not UTF-8.
- Several exported SVG files can be put into one HTML page. The second plot lost its lines and markers.
- Zoomed filled contours and smooth images are sharp in SVG and PDF files, and the files are small.
- Markers have sharp edges in high-resolution PNG files and on scaled displays.
- `record()` also writes GIF and WebM files. It left an empty file.
- A video that cannot be recorded no longer ends the program. `App::recording_failed()` tells whether the
  recording worked.
- Colours in recorded videos are those of the plot.
- Recording a GIF says at once when the file cannot be written, and "Video saved" is no longer shown when the
  disk was full.
- Recorded GIFs play at the right speed and show colours that appear after the first picture.
- Record Video in Spectra ROS no longer replaces an existing file; the new one gets a number.
- Recording a video of the Spectra ROS window no longer slows it down by about 40 ms per frame at large window
  sizes.
- `savefig(theme=...)` with a theme that does not exist gives an error that names the known ones. It used to
  write the file in another theme. New in C++: `App::themes()`.

#### Python and Rust

- Python: `sp.gca()` after a 3D plot returns its 3D axes. It added an empty 2D plot to the figure, and the
  next calls went there.
- Python: after a 3D and then a 2D plot in one figure, `sp.title()`, the labels, the limits and `sp.gca()` go
  to the 2D plot. They stayed on the 3D one, also after `sp.subplots()`.
- Python: `pyplot.bar(bottom=[...])` and `barh(left=[...])` start each bar at its own value, so waterfall and
  Gantt charts are right (also with dates).
- Python and Rust: `surf()` draws surfaces over polar, rotated and parametric grids (Python), keeps every line
  of very fine grids and refuses loose points instead of drawing values that are not in the data.
- Python: a plot from `sp.live()` can be zoomed, panned and scrolled back while it runs, and small signals
  fill the plot. New argument `window=` sets the seconds that are shown.
- Python: `fig.colorbar(im)` of `spectra.pyplot` puts the colorbar beside the axes of `im`, not beside the
  current axes.
- Python: `errorbar()` draws the whole format string (`"-o"`, `"--s"`), `ecolor=` colours only the error bars,
  and caps of `spectra.pyplot` are `capsize` big instead of a third of the x spacing; without a colour the
  plot takes the next colour of the palette (Rust too).
- Python: `plt.fill_between(..., where=..., interpolate=..., facecolor=...)` fills only the chosen parts, in
  the given colour and without edge lines; `sp.fill_between` has `where=` and `interpolate=` as well.
- Python: `spectra.pyplot` warns for every argument it drops, and honours `boxplot(whis=)`,
  `contourf(alpha=)`, `hist(histtype="step")` and `violinplot(points=)`.
- Python: more matplotlib scripts run unchanged: colour names as formats (`"tab:red"`), arrays from
  `plt.hist`, `fig.autofmt_xdate()`, `plt.style.use("ggplot")` (warns). The limits of a 3D axes hold every
  plot on it.
- Python: `fig.show()` followed by `sp.show()` opens one window; before, a second, empty one stayed open.
- Python: `sp.plot(table)` and `plt.plot(x, table)` with a 2-D array draw one line per column instead of one
  zigzag line.
- Python: `plt.figure(1)` / `plt.figure("A")` return to the existing figure and `plt.close(1)` closes that
  one; new `plt.get_fignums()`, `plt.fignum_exists()`, `fig.number`.
- Python: plotting in `multiprocessing` workers (start method "fork") and forked processes that exit no longer
  break the session of the parent.
- Python: after the backend has ended (crash, update), the next plot call starts a new one instead of failing
  with "Not connected to backend" for good.
- Python: using an axes or a series after `EmbedSurface.close()` raises an error instead of crashing the
  interpreter.
- `spectra.embed`: `save="plot.png"` writes a PNG also when Pillow is not installed (it was a PPM file with
  the wrong name).
- `spectra.embed.render()` and `scatter()` draw time stamps exactly (they lost everything below 128 s).
- `sp.ihline()`, `sp.ivline()` and `sp.ifplot()`: each line has its own slider, also in several scripts and
  tabs, and sliders disappear with their figure.
- Python Qt widget: the Zoom button zooms to the dragged rectangle.
- Python Qt widget: works with PySide6 when PyQt6 is installed too, and shows its icons with PySide6 alone.
- Python Qt widget: Back returns to the first view, also with subplots, and the toolbar shows the coordinates
  under the mouse.
- Linux and macOS: without `XDG_RUNTIME_DIR` the Python, Rust and C++ clients no longer connect to a backend
  socket that another account made in /tmp.
- Python and Rust: a topic publisher starts without a wait of 50 ms.
- Python: `label=None` gives no legend entry instead of one named "None".
- Python: a call that raises, such as `imshow(z, cmap="nope")`, no longer leaves its series in the figure and
  the legend.
- Python and Rust: `legend(False)` hides the legend (of the whole figure).
- Python: clearer messages for `figure(700, 450)`, wrong `figsize`, empty subplot grids and unknown colormaps.
- Pandas backend: `df.plot.area()` stacks its columns, and `stacked=True` works for bars and lines.
- `spectra.pyplot.contour(colors="w")` draws white lines.

#### Backend, C++ and C APIs, plugins and automation

- C++: samples that a line or scatter series gave out (`x_chunk()`) can be passed to its `set_x()` and
  `set_y()`. They were read after they were freed.
- A damaged message or file with an empty typed value is refused. It used to end the backend and every window.
- Closing one figure from Python keeps its window open when other figures are tabs in it.
- Figures of finished scripts no longer stay in the backend's memory after their windows are closed.
- One stalled program no longer holds up the backend, the live topics or the exit of the app.
- A publisher that starts again no longer draws a straight line back across the live plot.
- Undo of a deleted live line brings it back live.
- The UDP bridge keeps the other fields of a JSON message that contains NaN or Infinity.
- `erase_before()` and `erase_after()` work on scatter series, and `erase_after()` and `trim_to_max_points()`
  on chunked line series.
- `set_thread_safe(true)` works on a chunked line series, so other threads can append to it.
- A thread-safe scatter keeps its colour map when old points are dropped.
- A chunked line series given x and y of different length no longer reads foreign memory.
- `load_binary_columns()` loads everything when the count is 0.
- A chunked line series with a small memory budget keeps a steady rolling window instead of losing its whole
  history from time to time.
- `spectra_series_set_scatter_colors()` with NULL no longer crashes the program that embeds a plot.
- Embedding from C: functions that cannot do what they are asked say why in `spectra_last_error()`. Titles,
  labels, limits and grid can be set on 3D axes.
- An embedded plot survives a resize for which there is no graphics memory.
- A program that embeds Spectra from C or Python can show any figure of a surface, not only the first.
- A plugin can be built against an installed Spectra (`#include <spectra/plugin_api.hpp>`).
- An incomplete plugin file no longer ends Spectra when its folder is scanned.
- A plugin's transform, undo step or data source that fails no longer ends Spectra; a message says what
  failed.
- The Plugins panel says what a plugin adds.
- The Plugins panel says when a plugin is made for a newer Spectra. The plugin guide describes custom series
  types.
- A plugin no longer takes a shortcut that is in use, and its shortcuts stay when another shortcut is changed.
- Plugins in the plugins folder and in the folders added in the Plugins panel are loaded at start. A plugin
  that was switched off stays off; `spectra --no-plugins` starts without them.
- Wrong arguments in MCP and automation calls are answered with an error. They could end Spectra or fill the
  memory, or drew something else than was asked for.
- Automation clients can type text with accents and other scripts.
- A malformed request can no longer keep the MCP server busy for ever and Spectra from closing.
- The MCP server answers ping and notifications as the protocol asks, so clients keep the connection.
- The automation tool `get_figure_info` names every kind of series, also in 3D axes.
- A figure or series that an automation (MCP) client adds to an idle app is drawn at once, not at the next
  mouse move, and `wait_frames` waits for frames that were really drawn.
- `capture_screenshot` answers when the picture is written, with its size, and reports a picture that could
  not be saved.
- The debug log shows CPU, memory and frame time as numbers. It printed the format text.
- `spectra` ends with exit code 1 when there is no display.
- The start time in the log covers the whole start, and the app handles input sooner after it opens.
- The value of a slider in the Parameters panel is no longer hidden by the handle.

#### ROS 2

- Recording a bag onto a disk that fills up ends with a message while there are still 100 MB free, and the bag
  can be opened. Before, every message was counted as recorded and the bag was unreadable.
- The plot of a ROS topic that sends no more goes on with the clock and says "No data for 5 s". Before, it
  stood still under a green "Following".
- spectra-ros --sim-time without a running /clock says so, instead of drawing all samples on one vertical
  line.
- A saved file with ROS plots no longer opens as "Following". A message offers to reconnect the plots, and
  Undo brings the recorded samples back.
- Messages that open under the mouse pointer are visible.
- No more red "conflicting ID" box over the window when the pointer rests on Inspector in the navigation rail
  with the ROS 2 add-on.
- The Inspector of the 3D scene no longer empties the scene.
- A TF transform with NaN or a rotation of zeros no longer makes the frame vanish; the TF Tree tells which
  frame it came from.
- PointCloud2 messages with padded rows are read correctly.
- A latched map moves with its frame when the fixed frame is base_link or odom.
- See-through markers over a map keep their colour in the 3D scene.
- A click in the 3D scene selects what is under the pointer, also inside a point cloud or on a map.
- A service request with a misspelt field, a fraction in an integer or too many values is reported instead of
  sent.
- Long lists and texts in the Service Caller are no longer cut.
- The Service Caller shows the response under the button, marks a call that the node refused, and fits a
  narrow panel.
- Record Bag with "All topics" leaves out hidden topics, which stored images, point clouds and markers twice
  on ROS 2 Lyrical.
- NaN in a ROS expression cuts the line, and an invalid sample is not replaced by the last valid one.
- Plots of a ROS bag have gaps where samples are NaN or nothing was recorded.
- Compressed ROS 2 bags (ros2 bag record --compression-mode message or file) can be played and plotted.
- Opening or plotting a damaged ROS bag says so, with the number of messages that could be read.
- A ROS bag recorded with another version of a message type opens with a warning instead of silently showing
  wrong values.
- The Data panel lists the topics of an open ROS bag, Topic Stats shows their messages and rate, and the Topic
  Monitor's rate of a bag topic is that of its messages (5.00 instead of 5.21 Hz for a short bag).
- spectra-ros-analyze writes the recorded times to the nanosecond, and exits with an error when the CSV file
  could not be written.
- spectra-ros-analyze takes time in proportion to the messages of the bag.
- Opening a ROS session switches to the bag it was saved with, and says so when that bag was not found.
- Log Viewer and Diagnostics show what the open ROS bag recorded instead of live messages.
- The list of fields in the Expression Editor works with the keyboard and in the middle of an expression:
  Enter or Tab takes a field, Escape closes the list and keeps the text.
- Presets of the Expression Editor and the Parameter Editor can be deleted; the "x" loaded them instead.
- Undo in the Parameter Editor takes back every edit, Apply and preset, not only the last value; Ctrl+Z works
  while the panel has the focus.
- A disk that fails while a bag is recorded ends the recording. On ROS 2 Jazzy it ended the app.

#### PX4 and MAVLink

- Plots that share their time axis, such as those of a flight log preset, are still linked after the figure
  was saved and opened again. The file no longer counts as changed as soon as it is open.
- The attitude of a tailsitter in forward flight is turned by 90 degrees of pitch, as in Flight Review, so
  roll, pitch, yaw and their errors match the setpoint.
- Formulas over flight logs keep the last logged value of states, flags and counters instead of interpolating
  them, and angles no longer run through zero where they wrap.
- The preset Attitude Tracking gives signals and setpoints the same colours as the other flight presets.
- Flight log warnings that repeat with another number are marked once, and warning lines are fainter than
  arming, failsafe and error lines.
- A CSV export of a flight log to a full disk reports the error and removes the cut-off file.
- Spectra for PX4 restores the plots of every tab, not only those of the last one.
- A full disk no longer replaces the saved PX4 session with an incomplete file.
- A trajectory or spectrum added below plots over the time of day has a plain X axis.
- Comparing two flight logs shows spectra and trajectories of both.
- A double-click on a field in the Log Browser adds it to the plot you clicked last, and the status line names
  that plot.
- A flight log opened in Spectra shows its overview in the empty figure of the window.
- A new subplot of a flight log fills a free place first, and the page scrolls to it.
- Lines of a flight preset without a single value in the log are named in the status line.
- The message you click in the Messages tab is marked with a clear line and its time; a double-click zooms the
  plots to it.
- In a small window the Log Browser keeps its buttons in one row, shows all tabs of a flight log and leaves
  room for the tables.
- Live MAVLink values that the vehicle does not know show as n/a and as a gap in plots, no longer as 65.535 V,
  655.35 deg or -1 %.
- CPU load and packet loss from SYS_STATUS are shown in percent.
- Message rates no longer jump to thousands of Hz when a MAVLink link is lost or comes back.
- Live data of several batteries, sensors, motor outputs or named values has a channel for each, for example
  BATTERY_STATUS/1 or NAMED_VALUE_FLOAT/alpha, instead of one mixed line.
- A live MAVLink field you plotted can be undone, and a new live plot starts at 0 s instead of at a negative
  time.

## [0.8.1] - 2026-12-24

This release is about smoothness: nothing that takes long holds a window any more, and several hundred
small faults in plots, windows, files and the add-ons are gone. Saved files of 0.8.0 open as before.
Programs that use the C++ library must be compiled again.

### Added

- Settings, Appearance, Motion: follow the system, full or reduced motion.
- Topics panel: a time window (5 s to 5 min, or all data) for topic plots, and Pause / Resume.
- SVG and PDF: a series of more than 100 000 shapes is embedded as a picture, so that viewers can open
  the file. A box in the export dialog, `ExportOptions::vectors_only`, and `vectors_only` in Python and
  Rust keep the shapes.
- Python `set_data(z)` and Rust `set_grid` give an image, heatmap or contour new values in place.
- `set_max_points(n)` keeps only the newest points of a stream (Python, Rust, C++); Python `append_xyz`
  adds points to a 3D series.
- `savefig` without a background (`transparent`) from Python and Rust.
- Publishers count the samples that they dropped (`dropped`).
- C++: `line3d`, `scatter3d`, `surface` and `mesh` take doubles. C API: calls with doubles for 2D and 3D
  series (`..._f64`), and a message for wrong arguments.
- `AppConfig::msaa` and `SPECTRA_MSAA` set the edge smoothing: 4 samples, or 1 in the windows of a
  computer without a GPU. `SPECTRA_MSAA=1` helps slow graphics hardware.
- Qt: a host can be told when a canvas needs a repaint, and that the graphics device was lost.

### Changed

- **A plotted topic shows its latest 10 seconds and follows them,** instead of all its samples. So Space,
  End and the live pill pause and resume it. *All data* in the Topics panel gives the old view; topics
  whose x is not a time still have it.
- **A window stays open when a figure's animation with a duration ends.** Before, the app closed.
  Without a window it still ends.
- **With windows open, the file of `Figure::save_png()` is written in the background:** it may not exist
  yet when the next frame starts. `App::flush_exports()` and closing the app wait for it.
- **Python: unknown keywords of `plot`, `step`, `scatter`, `fplot` and `ifplot` raise `TypeError`,** and
  `linewidth`, `markersize`, `alpha` and their short forms work. A line width on a series without one, a
  wrong palette index, x, y and z of different lengths, and limits that are NaN or infinite are errors
  too. C++ ignores such limits.
- **Closing a window closes its figure.** It no longer goes to another window unseen.
- **ROS: a click in a bag plot no longer moves the playhead,** because it also placed a data tip. Drag the
  playhead or click on the time axis. The plot shows the values at the playhead.
- Pans glide on briefly; wheel zoom, right-drag zoom and every way to fit a view move smoothly, in 3D as
  well.
- Plot text is sharper and a little thinner. Surfaces, meshes, 3D boxes and filled shapes have smooth
  outlines, in windows and in exported images. 3D plots use the whole plot area.
- Panning and zooming large plots is much faster (10 million points: from 116 to 1 ms of work per
  frame), and so are long 3D lines, large surfaces and point clouds, stem plots, live images, histograms,
  and the layout of many plots with shared axes.
- Saving and autosaving happen in the background, also for large images, surfaces and 3D plots.
- Resizing a window is smoother: a step no longer waits for the GPU, and most steps need no new images.
- Pan and zoom follow the pointer more closely. A window is drawn only for what happens in it, and a slow
  monitor no longer slows the windows on a faster one.
- In a split view every pane keeps its data tips and notes; the tooltip and crosshair work in the pane
  under the mouse, and the crosshair shows its place on linked plots.
- Commands that cannot work say what is missing, and the palette lists the best match first.
- Tabs are named after the opened file, a file added to another one can move to a window of its own, and
  a closed or replaced figure can be reopened from the message. Figures kept for this use at most 256 MB.
- `Ctrl+Shift+Z` redoes and `Ctrl+,` opens Settings. A theme or palette chosen by command is remembered
  and is no undo step.
- When the dates of a CSV read both ways (03/04/2024), the column picker offers day first or month first,
  and a saved layout keeps the choice. The dialog says how many cells it could not read.
- MCAP logs take about a quarter of the memory, and a ULog opens faster and with less memory.
- `VideoExporter::finish()` returns false when the file is missing or broken.
- `sp.tab()` opens in front.
- PX4: the plots of a long log, flight modes and events are read in the background. UTC plots show the
  time of day, the Timeline runs over the open log and the plots follow it, and a MAVLink link that
  receives nothing says what to try.
- ROS: Add Display starts on a topic of the right type that exists, and displays name the problem (wrong
  type, missing topic or transform, no data for N seconds). Front looks at the robot from +X, Side from
  +Y, and Top is a true top view.
- ROS: parameter presets show the changes and ask before writing, and the rest of a recording is written
  in the background when it is stopped.

### Fixed

**Plots**

- Lines stay on their data when you zoom in far between two samples, and dashes no longer slide along
  them. Curves, bars and heatmaps reach the right and bottom border.
- 3D plots far from zero (map coordinates, epoch time) keep their shape in every window, export, saved
  file and client.
- 3D markers and lines have no dark outline in front of others, the same width near and far, and no
  notches at bends. Translucent meshes of any size are drawn in the right order.
- Heatmaps and images with more cells than pixels no longer flicker or hide narrow peaks.
- Tick labels show their digits at steps of 1e-6 and below and at tiny or huge values, are exact to the
  millisecond on time axes, and move together with ticks and grid lines. Colour bars with large or small
  values show different numbers on different ticks.
- A live plot with a right axis, or with shared x axes, scrolls as one, and the plot area no longer jumps
  after a pan or zoom.
- Legends keep their corner while data streams in, stay in the plot while you zoom, no longer cover small
  plots, and long names with the same start keep their ends.
- Running out of GPU memory no longer closes the app: what does not fit is not drawn, and the log says so.
- WebGPU: figures with very many series no longer draw some of them with the settings of others.

**Mouse, tabs and windows**

- "Close Others" and "Close to the Right" no longer crash, close the tabs you see in the pane, and ask
  once before closing unsaved figures.
- A plain click no longer switches off autoscale or live follow, and neither does fitting the view.
- A double-click on a curve fits the view and no longer leaves a data tip. Fits, box zooms and Home move
  smoothly from the first frame, also on time and log axes and on linked plots.
- Changing the tool during a drag, a fast click on a tab or a busy window no longer leaves the plot or a
  tab sticking to the mouse.
- Clicks in dialogs, menus and panels no longer reach the plots, tabs or splitters under them. Arrow
  keys, Enter and Escape work in open lists and menus and no longer move the plot behind them.
- Moving the pointer over a plot no longer slows the window down, whatever the size of the data: a search
  that takes longer runs in the background, and the data tip follows when the pointer rests. The same goes
  for dragged tips, the measure tool and the crosshair readout.
- Panning and zooming where no data is no longer stalls with millions of points, and the arrow to data out
  of view works for chunked lines too.
- Zooming and resizing figures with many subplots is several times faster.
- Undo brings back a deleted heatmap or contour plot with its colour bar, covers data tips, notes, Zoom to
  ROI and CSV imports, and follows a figure to another window.
- Region statistics and box selection count chunked, stem, bar and histogram series.
- The status bar shows the right coordinates over every subplot.
- Dragged tabs keep their order. A tab moved to another window keeps its unsaved changes and its file, and
  a tab flicked quickly out of a window becomes a window (X11).
- New windows appear with their content instead of empty, and a minimised window is no longer drawn.
- New data shows at once in a window at rest.
- Copy as Image and Export no longer stop the window until the image is written, several exports at once
  no longer disturb each other or the window's style, and an export no longer takes Ctrl+C.
- Closing a window while images are written or a large CSV loads is immediate.
- On a scaled display (Windows, X11) the interface and plot text have the right size, each window for the
  display it is on.
- Live plots and animations go on while a window is moved or resized on Windows.
- Legend, data tips and overlays stay with the plot when the layout changes.
- The mouse wheel zooms the plot right after the pointer leaves a panel.
- SDL3 builds: shortcuts no longer act on the plot behind an open dialog.
- The tab strip, data tips, tooltips, crosshair labels and notes follow the UI scale. Docked panels leave
  room for the plot in small windows, the export dialog fits them, and the tool rail keeps Settings and
  Help in view.
- Shortcuts follow the printed letter on French (AZERTY) and German (QWERTZ) keyboards, and a changed
  shortcut works in every window at once.
- Hebrew and Arabic text reads from right to left.

**Files**

- Saving after closing the tabs of an opened file no longer replaces the file with an empty document.
- Save asks when another window or program changed the file, or when a name without extension would
  replace one (Linux). A full disk no longer costs the last autosave, and an autosave that cannot be
  restored in full is kept.
- A change of any saved setting counts as an unsaved change, and live data does not. Autosave also runs
  while data streams.
- File dialogs no longer stop the windows and live data, and closing a window while its dialog is open no
  longer risks a crash.
- Settings are kept when two Spectra programs run.
- CSV: values keep every digit, so long logs at a high rate have even times. Dates such as
  `31.12.2025 10:00`, `2/13/2024 1:05 PM` and times alone are read as time, a quoted field may hold line
  breaks, and numbers do not depend on the locale.
- ULog and MCAP values (GPS positions, 64-bit counters) are plotted exactly. Transforms, formulas and the
  FFT compute with doubles, and the FFT is right for signals with gaps.
- SVG and PDF files of large scatter plots are much smaller. A failed export leaves the old file and says
  so. Lines are as sharp in exports larger than the figure as on screen.
- Video export: a missing or failing ffmpeg no longer ends the program or records forever, and odd figure
  sizes work.

**Python, Rust, C++ and embedding**

- A window that hangs no longer stops the other programs on the same backend, and is no longer closed
  after 15 seconds. A C++ app that joins a shared backend no longer removes the figures of other programs.
- Closing the first of several windows of a program no longer uses freed memory, and a window left open
  after its script ended no longer uses a full core.
- `sp.live()` moves the curve and the axes together and gives the time of the clock, a loop of `clear()`
  and `imshow()` no longer flickers, and saving a figure does not stop the live plots of other programs.
- `append()` and `set_data()` from a thread work while `show()` waits, and `show()` says at once when a
  window cannot open, and why.
- `sp.plot(x, y1, x, y2)` draws every curve, masked values are gaps, and dates have the same unit in every
  call. `append(x, y)` on a 3D series is an error instead of wrong points.
- The view follows data streamed into a line of `sp.plot()`. `is_visible` is false after the user closes a
  tab, and a new tab no longer empties windows that were torn off.
- `subplot` uses the cell that was asked for, and a failed `surf()` or `plot()` leaves nothing behind.
- Ctrl+C during a call does not break the session, and programs with more than 1024 open files work.
- Curves bound to a slider follow it at 60 Hz.
- Thread-safe series apply changes in the order they were made.
- `App::step()` in a program's own loop draws every change at once and never waits longer than a frame.
- Embedding: `background_alpha`, the redraw callback and the tooltip callback work.
- Qt: deleting a window without `detach_window()` is safe, a canvas keeps drawing while it is resized, and
  several canvases no longer share hover and keyboard state. Tick labels, legend and margins follow the
  interface scale a host sets.
- The overlays of plugins are drawn on 2D plots.
- Plugins stay loaded when their window closes, a plugin that fails to load says why, and an error in a
  plugin's command or panel no longer ends the app.

**PX4**

- GPS positions, clocks and large counters keep every digit in plots and CSV files, and "Export CSV"
  writes the times and values of the plot.
- Live plots no longer run ahead or lose their history when a time stamp repeats or after 71.6 minutes of
  vehicle uptime. Pausing keeps up to one hour of what is shown.
- Lines break at data gaps, where an angle wraps and where there is no setpoint; logging dropouts are
  marked, and "not known" values are not drawn.
- The trajectory plot is to scale, Flight Overview shows the commands of all motors, and the estimator
  shown first is the one the vehicle used.
- Plotting a field, a formula or the trajectory can be undone.
- Legends and flight mode names no longer reach over the timeline or the tab strip.
- `spectra-px4` reports arguments that it cannot use.

**ROS 2**

- Removing a 3D display, opening a session or quitting while messages arrive no longer risks a crash.
- Opening a bag, jumping, scrubbing and playback no longer hold the window. Opening can be cancelled, and
  the 3D view shows the right state after a step back.
- A large point cloud or camera picture no longer holds up TF, the log and the other displays.
- Latched topics appear in displays added later, `/tf` from a best effort publisher is received, and the
  log shows messages from before the start.
- Frames move again after a looped bag or a restarted simulation sets the clock back, and live messages no
  longer mix into the 3D view while a bag is open.
- Recordings contain best effort and latched topics, name topics without messages, and end with a message
  at the first write that fails.
- The parameter editor and the service caller no longer block the window. A parameter is written once per
  edit and never to another node, and long texts are kept.
- Topic Monitor stays fluent with hundreds of topics, finds new ones sooner, and shows the recorded rates
  of a bag. 64-bit numbers are exact in Topic Echo.
- Each image display has its own window that keeps its place, and depth images no longer flicker when
  something moves.
- The app uses much less CPU while nothing happens.

**Packages**

- PX4 tracks have the right scale in the packages for Ubuntu 26.04 and in builds with GCC 15 for
  processors with AVX2, where the compiler made wrong code.

## [0.8.0] - 2026-12-23

The PX4 and ROS 2 parts are now add-ons to one app, and Python, C++ and Rust programs open live plot
windows on Windows. **On Linux, `sudo apt install spectra-px4` keeps the PX4 parts:** they are no longer
in the `spectra` package. ROS 2 Jazzy users on Ubuntu 24.04 get a `spectra-ros` package. The IPC
protocol is still 2.0, and the versions of saved files are those of 0.7.0.

### Added

- Python: `set()` on figures, axes, series and text annotations sets any property in one message, also
  those without a method: `ax.set(minor_grid=False, tick_length=8)`. `properties()` lists them, and
  `docs/python_properties.md` has their defaults. A wrong name or value raises `ValueError`.
- The same for plots embedded in a program: `set()` on `EmbedFigure`, `EmbedAxes` and `EmbedSeries`, and
  `EmbedAxes.set_annotation()`. From C: `spectra_set_float(spectra_axes_node(ax), "tick_length", 8)`, with
  `_bool`, `_int`, `_string`, `_color` and `_default` beside it.
- Rust: `set()` on figures, axes, series and text annotations sets any property, several in one message:
  `ax.set([AxesProp::MinorGrid(false), AxesProp::TickLength(8.0)])`. The enums of `spectra_plot::props`
  list the properties with their defaults.
- A `spectra-ros` package for ROS 2 Jazzy on Ubuntu 24.04 with every release (`.deb` asset and APT
  repository): the ROS menu in Spectra, `spectra-ros` with a menu entry, and `spectra-ros-analyze`.
  It installs the ROS packages it needs.
- The installed `spectra-ros` and `spectra-ros-analyze` start in a shell without ROS 2 sourced, and
  name the distro they need when another one is sourced.
- `spectra --addon PX4` starts Spectra for one add-on, with the arguments that follow for it.
- **PX4 add-on, in Spectra itself:** compare two open flight logs and align them at arming, choose what
  time 0 is (boot, start of the log, arming or UTC), plot formulas and trajectories, and save, rename and delete
  your own presets.
- The MAVLink panel shows every channel with its live value to drag or double-click onto a plot, pauses
  the plots while it keeps recording, sets the history window, and asks the vehicle for message rates.
- Large ULog and MCAP files are read in the background, with a progress bar and a Cancel button.
- An add-on can keep its settings in the window's `.spectra` file.
- **Python on Windows:** `pip install spectra-plot` works there, with plot windows, live data, `savefig`
  and notebooks (Windows 10 1803 or newer). The wheel does not contain the app.
- **C++ and Rust on Windows:** C++ apps can show their figures through `spectra-backend`
  (`SPECTRA_SOCKET` or `AppConfig::socket_path`), `spectra` attaches to a backend that already runs,
  topics can be published and plotted between programs, and the Rust client connects.
- The macOS wheels contain the library for `EmbedSurface`, the notebook canvas and
  `Session(transport="local")`.
- **Python without a backend process:** `Session(transport="local")`, or `SPECTRA_TRANSPORT=local` for
  the whole program, draws in the Python process. Saving figures and inline notebook images work as
  before; windows and topics need the backend. It uses `libspectra_embed`, which the wheels
  contain. C programs get the same with `spectra_client_create()` and `spectra_client_request()`.
- Spectra also loads add-ons from `~/.config/spectra/addons`, so an AppImage or an unpacked archive can
  use them (the plugin library and its `.plugin.json` from a package of the same version).
- `spectra --addon "ROS 2" OPTIONS...` starts Spectra for ROS 2 with the options of `spectra-ros`:
  topics to plot (a topic nobody publishes yet is waited for), a bag, a session file, a panel
  layout. The status bar shows the ROS node, the bag and simulated time.
- ROS menu > Panel Layout shows a set of ROS panels at once.
- ROS menu > Live Plots sets the time window and the history of live ROS plots, and the scale and
  offset of each line.
- ROS menu > Record Bag records all or chosen topics into an MCAP or SQLite bag, and Record Video
  the window as MP4, GIF or pictures.
- Layouts and workspaces keep the ROS plots, their clock, the fixed frame and the displays of the 3D
  view. A layout's ROS plots receive data again; for a saved workspace, use ROS menu > Reconnect Saved
  Plots. File > Open also opens the `.spectra-ros-session` files of `spectra-ros`.
- ROS menu > Fixed Frame chooses the frame of the 3D view, which starts with a grid. ROS menu > Export CSV
  with ROS Time writes the ROS plots of a figure with their absolute timestamps.
- `spectra --addon "ROS 2"` brings the last session back; favourite topics are remembered.
- ROS menu > Expression Editor plots a formula over fields of ROS topics, live or from the open bag.
  Live Plots makes XY plots of two fields of a topic, and can place samples by their header stamp.
- Plots of a ROS bag show the playhead: drag it to scrub, click the plot to jump there. While a bag is
  open, Space plays and pauses it, Left and Right step, Home and End go to its ends.
- The time of a message in the ROS Log Viewer shows on the plots, and moves the open bag there.

### Changed

- `spectra-ros` is no longer an application of its own: it checks its options and starts Spectra with the
  ROS 2 add-on. The options are the same; `--window-s` and wrong values are now checked, and an unknown
  option is an error. Its session files and its last session still open. Menus and keys are Spectra's,
  so sessions are saved as layouts or workspaces.
- **Linux packages:** the PX4 parts of Spectra (flight modes, events, parameters and presets for ULog
  files, live MAVLink) moved from the `spectra` package to `spectra-px4`. Install it to keep them:
  `sudo apt install spectra-px4`. Without it Spectra still opens and plots ULog files. The AppImage,
  the Windows and macOS packages and the Python wheels contain the PX4 parts as before.
- `spectra-px4` needs the `spectra` package of the same version, and can be switched off in the
  Plugins panel.
- **`spectra-px4` is now the Spectra app with the PX4 add-on** instead of a program of its own: the same
  menus, keys, start page and saved files, with the flight logs and the MAVLink link docked beside the
  plots. Saved sessions and presets of earlier versions still open. What works differently:
  - A preset, and a second log, opens a new figure instead of replacing the plots.
  - `--chunked` and `--budget` are accepted and do nothing.
- **Building from source:** `SPECTRA_USE_ROS2` is now off by default, so a sourced ROS 2 no longer
  changes a normal build. Pass `-DSPECTRA_USE_ROS2=ON` for `spectra-ros` and the ROS 2 plugin.
- `cmake --install` of a ROS 2 build puts the ROS programs in `lib/spectra/ros`, with launchers in
  `bin`, and no longer installs the static library `libspectra_ros2_adapter.a`.
- Python: replacing the data of a large line or scatter plot takes about a third of the time (1M
  points: 26 ms before, 8 ms now, without a backend). `float32` arrays are sent without conversions.
- Rust: a text annotation's setters send only what they set, so they no longer undo a change made in the
  window. In `Axes::batch()` on a `twinx()` axes the title, x label and x limits go to its host, as with
  the setters.
- Rust: a value the backend cannot take is an error instead of being replaced: colours outside 0 to 1, and
  sizes and angles that are not finite. One bad value in an `Axes::batch()` sends none of the batch.

### Removed

- The animation curve editor (`Shift+T`) and the keyframe tracks of the Timeline: nothing in the app could
  add a keyframe, so they were always empty. The Timeline (`T`) stays the playback clock of animated
  figures and is now one ruler: drag to scrub, Shift+drag to pan, Ctrl+wheel to zoom. The C++ classes
  `KeyframeInterpolator`, `AnimationCurveEditor` and `CameraAnimator`, which `spectra/fwd.hpp` only
  named, and the example `timeline_curve_demo` are gone. `Animator` (`spectra/animator.hpp`) is unchanged.
- What only the old `spectra-ros` window had: a time window per plot, the plot templates (Compare
  Fields, Multi-Axis, Diagnostics View, Rate Monitor), saving `.spectra-ros-session` files, the
  `ros.export.*` commands with `SPECTRA_ROS_EXPORT_DIR`, the "behind by" note on slow plots, the
  series controls in Topic Statistics (use the Inspector), a clock per plot (Live Plots sets it for the
  window), moving a live line to another plot, the scale and offset of lines from a bag, the progress
  of a loading bag, Clear All Plots, Pause All Scroll (End resumes the plots of a figure), and the menus
  Recent Bags and Recent Sessions (the start page lists opened bag files). Importing a session into the open one is
  now File > Open, which adds its plots. Ctrl+Shift+D copies the plotted data, not Ctrl+C.
- Opening a bag in `spectra-ros` no longer turns the plots on screen into plots of the bag, or changes
  the panel layout. Live lines stay live, plots still waiting for their topic are filled from the bag, and
  Bag Playback opens; a bag on the command line still starts with the bag-review layout, unless the
  last session comes back. Closing a bag leaves its lines in the plots; they do not turn back to live data.
- The `ros2_demo` example.

### Fixed

- A C++ app that shows its figures through `spectra-backend` ends when no window shows them any more. Since
  0.5.1 it kept running after its windows were closed, and its backend with it.
- A heatmap shows the value of every cell or of none. When the cells were about as wide as the numbers,
  only the narrower numbers were printed.
- Windows: a program that uses Spectra as a library can save figures under any file name; letters
  outside the system code page (Hebrew on an English Windows, for example) failed.
- A window rests again when a live plot (`sp.live`) or another animation of a program ends. It went on
  drawing at the frame rate: for up to a minute after an animation, and until it was closed after
  `sp.live`.
- Linked X or Y axes of 2D plots stay linked when a workspace or layout is opened again. The links
  were never saved. Linking and unlinking now also marks the file as modified.
- A figure that a Python or Rust program destroys (`Figure.close()` in Python) leaves the screen: its
  window closes, or goes on with its other figures. It stayed open with the old picture.
- `Session.reconnect()` in Python returns the figures of the session. The list was always empty.
- The `msaa` option of the embedded view works, for smoother edges of 3D surfaces and meshes. It did
  nothing. A sample count the device does not have falls back to the next lower one it has.
- The ROS 2 echo panel shows the elements of arrays of messages and strings, for example
  `status[0].name` of a diagnostics message. Such arrays were shown as "0 items". The first 16 messages
  and the first 64 strings of an array are listed.
- The ROS 2 topic list follows changes of a topic's type and of its publisher and subscriber counts.
  They stayed as they were until a topic came or went.
- PX4 add-on: a search in the topic list that finds nothing says so. It said that every topic in the
  log was empty.
- A picture larger than the graphics device can hold is left out, with a warning in the log. Its
  texture counted as made.
- Unsaved edits of a figure that keeps receiving live data are autosaved. Each new sample put the
  autosave off again, so a crash lost the edits.
- A backend that a Rust program started ended only when it was stopped by hand. Now it ends with the
  last window and client, as with Python.
- GIF and PNG recording no longer encodes a picture again that did not change. Recording a window in real
  time could fall further and further behind until the window hung.
- Opening a ROS 2 `.db3` bag in Spectra with the ROS 2 plugin loaded said "Cannot open" while the
  bag was open in the player, and did not list the bag in the Log Browser.
- A split bag recording ended without a word when its next file could not be made. It now says so.
- **Windows:** a file, folder or preset whose name has letters outside the system's code page, for
  example Hebrew, did not open or save (Windows 10 version 1903 and later).
- The folder of a ROS 2 bag recorded as MCAP did not open, only the `.mcap` file in it did.
- The example launch files in `examples/ros2_launch` passed `--window`, which `spectra-ros` does not
  have, and several topics as one argument it could not read. They now plot what they say; their
  `window` argument is gone.
- A line broken by NaN at a jump in time was drawn across the jump when it was zoomed out (lines of
  chunked series, such as live streams and flight logs).
- A ROS bag plot stayed empty when its tab was moved to another window while the bag was still being read.
- Switching the ROS 2 add-on off and on again closed its panels in every window; in `spectra-ros`, in
  every window but the first.
- Spectra ended at the start when `RMW_IMPLEMENTATION` named a ROS middleware that is not installed.
  It now starts without the ROS 2 add-on, and the Plugins panel says what is missing.
- A figure shown in two embedded views at once was drawn in only one of them, or without its latest
  changes.
- A value edited in the data editor, or its undo and redo, could change another sample when a live
  stream dropped old samples at the same moment. It now changes the sample that was meant, or nothing
  when that one is gone.
- Closing the last window of a program no longer writes into freed memory (since 0.4.0, mostly without a
  visible effect).
- CMake stops with an explanation when `SPECTRA_USE_IMGUI` or every window backend is off. Such a build
  never compiled.

## [0.7.0] - 2026-12-22

Samples are kept as `double` where `float` cannot hold them, and plots that grow only cost what the
new samples cost. The IPC protocol is 2.0: update `spectra-backend` and the Python and Rust clients
together. A figure with samples stored as `double` is saved as a version 9 file, which 0.6.0 and
older cannot open; other files stay at version 8.

### Added

- Transforms > Combine Selected Series makes one series from several: A - B, B - A, A / B, sum,
  mean, minimum, maximum, product and magnitude. Series are matched by time: the result has the
  timestamps of all of them, with the others interpolated there, so the order they are selected in
  does not change its detail. Where one has no data the result has a gap.
- Every transform, the Custom Formula dialog included, can put its result in a new subplot below
  the source (Put Result In: Same Plot, New Subplot, Replace Source). It replaces "Overwrite
  current series"; a saved overwrite choice becomes Replace Source.
- A skill for AI coding agents in `skills/spectra` (`npx skills add danlil240/Spectra`): plotting from
  Python, C++ and Rust, data files, live data, export, and driving the app through its MCP server.

### Changed

- Chunked lines (`ChunkedLineSeries`) take about 1 ms per frame while data is appended, also at
  10 million points, where it was 330 ms with level of detail. Level of detail no longer changes
  which points are drawn, only how fast they are found, and is now on by default. It takes about a
  quarter more memory; `enable_lod(false)` turns it off, and 10 million points then take 20 ms.
- Appending to a line or scatter plot sends only the new points to the GPU. A scatter plot of
  10 million points takes about 1 ms of CPU time per frame while data is appended, where it was
  18 ms; drawing that many markers still takes the GPU about as long as before.
- Editing a value in the Data Editor, and undoing it, copies that point instead of the whole series.
  The samples undo steps hold (deleted or replaced series) are limited to 512 MB together: the
  oldest steps are dropped first, and the last edit always undoes.
- Zooming into a chunked line of more than 65,536 points shows the samples themselves instead of
  the points chosen for the whole series.
- Chunked lines keep `double` samples exactly when `float` cannot hold them: a stream of Unix times
  at 1 kHz still has every timestamp after 24 hours, on screen, in exports and in data tips. Such
  samples take twice the memory, so a memory budget holds half as many of them.
- Lines and scatter plots keep `double` samples exactly too, relative to the series' offsets, and
  axis limits, drawing, SVG and PDF, data tips, measuring, box selection, Copy Data, CSV, HTML
  tables and statistics use them. Before, a line at 1 kHz lost timestamps after about 4.6 hours.
  Such samples take twice the memory.
- Saved figures and workspaces, windows, topics and the Python and Rust clients carry `double`
  samples exactly where `float` cannot hold them, instead of rounding them. A file with such samples
  has format version 9, which 0.6.0 and older do not open; other files stay at version 8. Such
  samples take twice the space in the file and on the connection.
- Copy, cut, paste, Duplicate, Plot As, transforms, Custom Formula, Combine, Show Spectrum, the data
  editor and plugin exports read and keep such samples too. A transform keeps the times of its
  source, and undoing Replace Source gives back exactly the samples there were. The y values that a
  transform or formula computes are still stored as `float`.
- `LineSeries` and `ScatterSeries` have `x_at()`, `y_at()`, `x_chunk()` and `y_chunk()`, which read
  the stored samples. `x_data()` and `y_data()` still give one `float` array; for doubles and for
  series of more than about a million points that is a copy, made when it is first asked for.
- `ChunkedLineSeries::x_chunk()` and `y_chunk()` return a `ChunkView` instead of a
  `std::span<const float>`; use `operator[]`, or `floats()` / `doubles()`. New: `append_batch()` for
  doubles, `x_at()`, `y_at()`, `lower_index()` and `visible_points()`.
- Custom Formula dialog: the figure's series are buttons that insert their name at the cursor,
  starters such as `speed - target` are made from them, and a plot shows the result while typing.
  A formula that names series and does not use `y` gives one series, at the timestamps of all of
  them, not one per target. Any set
  of series can be chosen to apply a formula to, and the ones selected in the plot are.
- Formulas and Combine leave a gap where a series they read has stopped for more than 10 times
  its usual sample spacing, instead of drawing a line through the missing data.
- The transform "Difference" (between neighbouring samples) is called "Step Difference".
- FFT puts its subplot below the source plot and keeps the columns of the figure.
- In the app, undoing an inspector or property edit (colour, width, limits, title, labels, axis
  and figure properties) finds its axes and series by ID instead of holding pointers to them, so
  it still reaches a series that was cut and pasted back, and does nothing once its figure is
  closed. Other undo steps work as before.
- Axes and series have IDs that last: `.spectra` files and the documents the backend sends keep
  them (`node_id()` on `Series` and `AxesBase`), so later changes can name a series instead of
  its position. Files stay at version 8 and open in older releases, which ignore the IDs; older
  files get IDs when they are saved again.
- The IPC protocol is 2.0. Clients set properties by ID (`REQ_SET_PROPERTIES` and the messages
  below); the old `REQ_UPDATE_PROPERTY` and `REQ_UPDATE_BATCH` requests are gone, and so is the
  Python `Session.batch_update()` that sent them (use `Axes.batch()`). A 0.6 backend refuses
  these clients with a reason, as it does any other protocol version.
- A C++ app attached to a backend (`AppConfig::socket_path` or `SPECTRA_SOCKET`) sends its figures
  to the windows as their document state, the same one `.spectra` files hold. While it animates,
  a change to any property a `.spectra` file keeps reaches the windows (earlier only axis limits,
  annotations, a few formats and series data did), a series added or removed rebuilds the figure
  in the window, and a window keeps its own pan and zoom when an unrelated property changes.
  WELCOME now names the backend's protocol version.
- The backend sends every figure to its windows as a document, Python's and Rust's too: it keeps
  a figure of its own and sends a window only what changed. A property change sends the
  properties without the samples; a figure style, or new data for a bar, sends no other series.
  Points streamed with `append()` or from a topic go out alone instead of the whole series each
  time: 300 appends of 1000 points to a 1M-point line send the window 2.5 MB instead of 2.8 GB,
  and a topic fed 300 batches of 1000 samples costs the window 3 s of CPU instead of 38 s.
  Adding or removing axes or a series sends the new layout with a map of where each series was:
  the windows keep the samples they have and get only those of the new series.
- The backend keeps one copy of each figure, the same `Figure` the windows draw, so a request
  changes it in place. A request that names a C++ app's figure is refused with a reason (error
  403: the app owns it), and a series on axes the figure does not have with error 400 (it was
  accepted and never drawn).
- The Python and Rust clients set every property their setters reach (series, axes, 3D axes, figure
  and the axes `batch()`: limits, scales, ticks, colorbars, light, styles, colormaps, categories,
  layout and the rest; in Rust also automatic limits and format strings) with one message for every
  property of the document state
  (`REQ_SET_PROPERTIES`: one or more changes, each a node, the property IDs and a state table
  that holds their values). The
  changes are applied in order: a request with a change to an app's figure is refused whole,
  otherwise the backend stops at the first change it refuses and names it.
- The rest of what the clients sent with the old property requests has its own message: a
  scatter's colour values (`REQ_SET_COLOR_VALUES`), a figure style (`REQ_APPLY_STYLE`), a new annotation
  (`REQ_ADD_ANNOTATION`, added whole or not at all), clearing an axes' annotations
  (`REQ_CLEAR_ANNOTATIONS`) and a knob (`REQ_ADD_KNOB`). An edit of an annotation sets its
  properties by ID.
- The backend sends a client's changes to a figure's windows at most every 16 ms: a change goes at
  once, and what changes in the next 16 ms follows in one update (at the latest 250 ms later when a
  window is still drawing). A client that changes a figure faster than its window draws no longer
  waits for each frame; the reply still means the backend's figure has the change.
- A client can ask the backend for one figure as it holds it (`REQ_GET_DOCUMENT`): the reply is
  the figure's document, the bytes its windows and a `.spectra` file get, with the samples when
  asked for (error 404 for an unknown figure, 413 when the samples do not fit in one message).
- Python and Rust send a series' data as its samples in the document's own format
  (`REQ_SET_SAMPLES`: one `SeriesData` buffer, split into chunks when large, with the data origin
  inside it); `REQ_SET_DATA` and `REQ_SET_DATA_ORIGIN` are gone. A bar, histogram, band, stem,
  box plot, violin, image or contour gets its parameters (widths, bins, orientation, fill style,
  categories, levels, extent, ...) as properties of its type, then its samples. The backend builds
  the series' real type when it is added, so these properties apply before the data arrives; a
  series no longer stands in as a hidden line until then.
- A state snapshot (`STATE_SNAPSHOT`, and the reply to `REQ_GET_SNAPSHOT`) lists the figures (id,
  title, window group and live rate) and the knobs. A figure's axes and series travel only as its
  document: ask for it with `REQ_GET_DOCUMENT`.

### Fixed

- Undoing an edited value leaves the data alone when, as the app shows it, the series has dropped old
  samples or got new data since. It wrote the old value over whatever sample was there.
- Setting `float` data on a line or scatter plot after `append(double, double)` puts it where it
  says; it was shifted by the first appended value when that was 1000 or more. A live PX4 plot
  could jump the same way when its figure was rebuilt.
- The Inspector's X and Y Extent of a plot include the offset of series with large values, such as
  Unix times.
- Python: `sp.live()` on a 3D plot animates that plot; it no longer adds an empty 2D plot to the
  figure. Returning values to append from the callback works in 2D only and says so.
- Python sliders work again: `sp.ifplot()`, `sp.ihline()` and `sp.ivline()` follow their sliders.
  The thread that reads the sliders stopped on its first pass. A slider added when the figure's
  window is open already (`sp.plot(...)`, then `sp.ihline(...)`) appears in that window too.
- Python `ax.line()` without limits fits the data also with `ax.hline()` / `ax.vline()` on the same
  axes, whose lines no longer count as data, and on the second y axis of `ax.twinx()`, which stayed
  at 0 to 1.
- Add Horizontal Line and Add Vertical Line use the typed value when you click Add. Before, only
  Enter took it, and Add drew the line at the default value.
- Switching an axes to an automatic limits mode now clears the limits of the axes that share an axis
  with it too: a `twinx()` twin's x limits and those of `sharex()`/`sharey()` members. They kept
  them, so shared axes showed different views, and a figure rebuilt from them showed the host at the
  twin's old limits.
- A contour's extent set by property ID reaches the windows with the samples it changes: the extent
  replaces the contour's node coordinates, and a window that rebuilt the figure later brought the
  old coordinates back.
- A `twinx()` twin follows the x scale and date-time setting its host gets after `twinx()`; it
  kept the ones it was created with, so its series were drawn on another x scale.
- SVG and PDF exports draw four things as the screen does: arrowheads are opaque (they were half
  faded), the outline of a translucent bar, histogram, box or violin is no longer faded twice,
  contour levels keep the alpha of a translucent custom colormap, and a contour is drawn at its
  `x_offset()` / `y_offset()`.
- SVG and PDF exports contain chunked lines (`Axes::chunked_line()`), which were missing, with the
  same legend entry as other lines, and fade the markers of a line in density mode as the screen
  does.
- The fill of a bar, histogram, band or shape whose data is emptied disappears, and so does a
  chunked line; they stayed on screen.
- The highlight of a selected chunked line follows the line's width and style, a chunked line of one
  point shows its marker, and zooming far into a chunked line keeps its precision.
- Double values appended to an empty chunked line (`append(t, y)` with a Unix time, for example) pick
  the series' `x_offset()` / `y_offset()`, as in other lines. The times were rounded to 128 seconds.
- The legend shows a series the same way in the window, in PNG images and in SVG and PDF files: a
  stem series has a stem, a scatter series without a marker style a disc (a ring on dark
  backgrounds before, unlike the plot), a wireframe surface or mesh a line, a colormapped scatter
  the middle of its colormap, and filled series the same plain square.
- SVG and PDF exports contain the label of a colorbar.
- `LegendPosition::Best` keeps clear of chunked lines; it did not see them.
- The text of a hidden shape series is hidden on screen too, and follows the series' `x_offset()` /
  `y_offset()`.
- Minor ticks on a `twinx()` axes with a logarithmic x axis no longer add ticks to the x axis the
  two share.
- SVG and PDF exports draw the box of a 3D axes as the screen does: its edges have tick marks, a
  long axis name no longer removes tick labels, labels that do not fit in the subplot are left out,
  a zoomed-in plot fills the subplot's margins, and a surface covers the axis arrows behind it.
- SVG and PDF exports draw the series of a 3D axes as the screen does: a surface has the same
  folds, a wireframe surface is lit, translucent colormaps keep their alpha, and lines, meshes and
  contours are cut where they leave the axes limits, where whole triangles were left out and lines
  drawn on.
- A 3D mesh whose vertices are emptied disappears; it stayed on screen.
- `opacity()` is applied once in windows and PNG images. It was applied twice, so a line, marker,
  bar or surface at 0.5 was drawn at 0.25; SVG and PDF files were right.
- A 3D surface, mesh or shape is lit on screen by the light of its axes: a headlight came from the
  wrong side unless the three axes had the same length in data units, and `light_dir(0, 0, 0)`
  turned the light off instead of giving the default direction. Its highlights have the default
  shininess, 32, unless `shininess()` is set; they took the series' marker size, 6.
- A gap (NaN) in a translucent 3D series no longer mixes up which series is drawn in front.
- Pointing at a legend entry fades images, plugin series and 3D shapes with a colour of their own
  too, like the other series.

## [0.6.0] - 2026-12-18

Figures are saved as version 8 files, which keep every property and series type; 0.5.3 and older
cannot open them. `spectra-backend` refuses clients of another IPC protocol version and says why.

### Added

- Scatter, bar and histogram plots from the GUI: "Plot as" in the CSV column picker, the Plot
  menu, the series and Data panel menus and the command palette, and a series Type switch in the
  Inspector (histograms get a Bins field). All undoable and saved with the workspace.
- A right Y axis in the app: "Move to Right Y Axis" in the series menu and Inspector, with its own
  ticks, range and label; readouts, data tips, ROI stats and exports use its units.
- Tools > Statistics: a table of n, min, max, mean, median, std, RMS and percentiles for every
  series, over the visible range or all data, with Copy as TSV.
- An empty view points to where the data is, with arrows at the plot border.
- Help menu (Keyboard Shortcuts, Documentation, About) in Spectra and spectra-px4.
- `ShapeSeries::add_shape()`, `ShapeSeries3D::shapes()` and `ShapeSeries3D::add_shape()` copy
  shape definitions between series; `ChunkedLineSeries::chunk_size()` reads the storage chunk size.
- `Axes::explicit_xlim()` and `explicit_ylim()` return the fixed limits, or nothing while the
  axis is autoscaled.
- `Axes3D` gets the same getters (`explicit_zlim()` too) and `clear_xlim()` / `clear_ylim()` /
  `clear_zlim()`. `ImageSeries::extent_set()` and `clear_extent()`;
  `ContourSeries::explicit_extent()`, `clear_extent()`, `level_count()`, `explicit_levels()`,
  `explicit_coordinates()` and `clear_colormap_range()`; `Colormap::custom_colors()` returns the colours a custom map was made
  from.
- `AxesBase::adopt_series()` adds a series made elsewhere and keeps its own colour and sizes.

### Changed

- `spectra-backend` refuses a client that speaks another IPC protocol version, with a reason
  that names both versions (error 426), instead of accepting it and failing later. The Python and
  Rust clients, a C++ app and `spectra-window` show that reason; older releases only reported an
  unexpected message type.
- `.spectra` figure files are version 8: every property of the figure, its axes and series in one
  FlatBuffers document (`src/doc/schema/doc_state.fbs`), and the samples of each series beside it.
  Files and workspaces saved now open only in this version and later; files of every older version
  still load. Version 8 keeps what version 7 lost or changed: autoscaled 3D limits, image extents
  and contour levels stay automatic, custom colormaps of scatter and surface series, the camera's
  up axis, and the double offsets of every 2D series type. A plugin series is limited to about
  2 GB of data (version 7: 4 GB). Not kept, as nothing draws them: the border, tick, minor grid
  and despine settings of 3D axes, and the line width of series other than lines.
- Spectra, spectra-px4 and spectra-ros share one menu layout (File, Edit, View, Plot, app menus,
  Tools, Help) and one shortcut table. Moved keys: spectra-ros Save Session is Ctrl+S (was
  Ctrl+Shift+W), Open Session Ctrl+O, Save Session As Ctrl+Shift+S, Screenshot F12; in
  spectra-px4 Ctrl+O is File > Open (ULogs included); in Spectra, Screenshot (Window) is F12.
- Axis labels are 15 px (were 14) so they stand out from tick labels.
- An automatic outside legend takes at most a quarter of the plot width.
- PX4 Auto Plot keeps two columns up to 8 plots.
- Each command has one name in menus, palette and right-click menu.
- A line's right-click menu is about the line; its subplot's commands are one submenu away
  ("Subplot N"), so the menu fits the window.
- PX4 support moved out of core Spectra into the PX4 add-on library (`spectra_px4`), which the
  `spectra` app and the window agent load as a built-in plugin, so the app works as before.
  C++ programs that link `libspectra` directly no longer get the MAVLink panel or the ULog
  flight-log view. Build without PX4 with
  `-DSPECTRA_PX4_PLUGIN=OFF -DSPECTRA_USE_PX4=OFF`.

### Fixed

- A saved streaming plot keeps its live time window (`Axes::presented_buffer()` and a pinned right
  edge); it used to reopen showing all the data. New getter
  `Axes::presented_buffer_right_edge()`.
- Saving and opening no longer lose work silently. File > Save fails with an error, and keeps
  the file, the unsaved state and the autosave, when a figure cannot be saved (it used to write
  the workspace without it and delete the autosave). Save Figure writes a temporary file and
  renames it, so a failed save keeps the old file. A `.spectra` figure cut off before its end, or
  missing a series' data, is refused instead of opening in part. Open Figure checks the file
  before replacing the active figure. A workspace with a damaged figure opens the rest with a
  warning and does not become the save target, so saving cannot overwrite the file without it.
- Saving a figure, `savefig()`, the Export dialog and windowed PNG export kept stem, 2D shape,
  3D shape, chunked line and plugin series and the colorbar label out of the file or image.
  They are saved now; older Spectra versions open the new files and skip what they do not know.
- A saved figure with 2D and 3D subplots reloaded them into the same grid cell, and an empty
  cell before a subplot was dropped; each subplot now loads back into its own cell.
- Duplicate Figure (and Split with a copy) dropped image, contour, stem, 2D shape, 3D shape,
  chunked line and plugin series, twin axes, the colorbar and fixed axis limits. The copy now
  goes through the figure file format, so it keeps everything a saved figure keeps.
- A C++ program in multi-process mode sends chunked line series to the window. Mesh, shape and
  plugin series are still not shown there; a warning names them.
- About 150 findings from the round-2 UI/UX QA (IDs in each commit), among them: large Copy Data
  and Copy as Image work on X11 and XWayland without xclip, xsel or wl-copy; undo puts series
  back at their legend place and removes subplots it created; the unsaved dot no longer appears
  after the first plot; the hover tooltip and crosshair read the same in-view sample; = and - zoom
  are exact inverses; formula errors say where they are; Log10/Ln leave gaps for values <= 0;
  MCAP fields plot on seconds from the start; the ROS 2 adapter builds without warnings.
- Closed figures and removed subplots free their GPU buffers.
- Menus: submenus open beside and above their parent; the mouse wheel over an open menu no
  longer zooms the plot; one right-click on a line selects it and opens its menu, also while
  another menu is open.
- Stacked plots line up when one has a right Y axis, colour bar or outside legend.
- The hover tooltip and status-bar readout show as soon as the pointer moves from a window
  (a dialog, menu or panel) onto the plot, instead of after a second move.
- ROS 2: closing a window could hang the app when the parameter editor was closed right after it opened.
- "Failed to create Vulkan instance" names the VkResult. The App documentation describes why, on
  Linux with the NVIDIA driver, a process can create only about 26 Apps one after another (about
  10 before falling back to llvmpipe when Mesa's Vulkan drivers are installed too).

## [0.5.3] - 2026-12-13

The Python package now includes the desktop app: `pip install spectra-plot`, then run `spectra`.

### Added

- Python wheels now install the `spectra` command to launch the desktop app.

### Changed

- Linux wheels share one bundled library across the desktop app, backend, window agent
  and Python embedding API to reduce download and installation size.

## [0.5.2] - 2026-12-12

Spectra PX4 is now an add-on with its own packages, so Spectra's own downloads hold only Spectra.
Windows gets installers for both, and the Python package ships one wheel per platform.

### Added

- Windows installer (`spectra-X.Y.Z-win64.exe`) next to the .zip, with a Start menu entry for Spectra.
- Spectra PX4 is an add-on with its own packages: `spectra-px4-X.Y.Z-win64.exe` (Start menu entry, `.ulg` flight logs open in it on double-click) and .zip on Windows, a `spectra-px4` .deb and .rpm (an app menu entry offered for `.ulg` files, and `sudo apt install spectra-px4` from the APT repo), and a macOS archive. CI builds both Windows installers, installs each silently and checks its programs, Start menu entry and file association.
- A `spectra-ros` package can be built from a ROS 2 build with `cpack -D SPECTRA_CPACK_FLAVOR=ros`; it depends on the `spectra` package of the same version.

### Changed

- Spectra's own packages (installer, .zip, .deb, .rpm, .tar.gz, AppImage) no longer contain `spectra-px4` or `spectra-ros`; install the add-on package for those. The README presents PX4 and ROS 2 as add-ons, and the PX4 docs page starts with installing the add-on from the downloads instead of building from source.
- The Python package ships one wheel per platform that works with every supported Python version (`py3-none`), instead of one wheel per Python version. The wheel has no Python extension module, so its contents are unchanged; releases build it once per platform and test it on Python 3.9 to 3.13.

## [0.5.1] - 2026-12-12

ROS 2 topics, live MAVLink, PX4 logs and the spectrum and spectrogram views now work in the main
app, not only in `spectra-ros` and `spectra-px4`. Also native plugins, a rebuilt CSV loader, log scale
and undo in the GUI, a figure-only export, and the fixes from a full UI/UX QA pass.

### Added

- Show Spectrum and Show Spectrogram of a line or scatter series in the main app: select one series, then right-click the plot or use the command palette. The result opens in a new figure (frequency in Hz from the series' x in seconds, power in dB). This is the same view as in spectra-px4.
- Formulas in the main app (Custom Transform, the function plot overlay) and the derived channels of spectra-px4 gain `deriv`, `integ`, `lowpass(x, cutoff_hz)`, `norm`, and `roll` / `pitch` / `yaw` of a quaternion, the functions of the spectra-ros Expression Editor. `deriv`, `integ` and `lowpass` take the point's x as its time.
- PX4 logs in the main app: a ULog opened in the Log Browser shows the ULog panel of spectra-px4 (topics with message counts, rates and a filter; metadata; info; parameters with their filters; logged messages by severity), and its fields plot with the derived signals. Plots of a ULog show its flight modes as shaded bands and arming, failsafe, parameter-change and warning events as dashed lines, switched with *Flight modes* and *Events*. *Preset...* draws a built-in or saved spectra-px4 preset in a new figure, *Export CSV...* writes the log's fields plotted in the current figure, and clicking a logged message centres the plots on its time. Fields plotted from the Data sidebar get the flight modes and events too.
- Live MAVLink in the main app: View > Panels > MAVLink (or the command palette) connects to a vehicle or PX4 SITL over UDP, TCP or a serial port, with the connection strings of spectra-px4 (default `udp://:14540`). Each connection appears under *MAVLink* in the Data sidebar as Running, Stopped or, after 3 s without data, as a fault with the time since the link was lost; its messages are listed by channel and field. Drag a field onto a plot or double-click it: the line follows the newest 30 s on the vehicle's time base (seconds since the connection started, double precision) until you pan or zoom, and keeps 10 minutes of history. The panel lists each connection's channels and rates, starts, stops and removes them, and has the same optional ground station heartbeat. Not in the WebAssembly build.
- `spectra-ros`: expressions gain the conditional `c ? a : b`, comparisons (`<`, `<=`, `>`, `>=`, `==`, `!=`), `%`, `cbrt`, `sign`, `sinh` / `cosh` / `tanh`, `log2`, `deg` / `rad`, `pow`, `fmod`, `min` / `max`, `clamp` and the constants `inf` and `nan`.
- Plugins can add panels and menu items (plugin API 2.3): `spectra_register_panel()` adds an ImGui panel that docks in the main window, `spectra_register_menu_item()` a menu item that runs a command. See `examples/plugins/panel_hello.cpp`.
- Native plugins (Linux): a shared library built against the same Spectra build, described by a `*.plugin.json` manifest in `plugins/` next to the executable, in `lib/spectra/plugins` of the install, or in a directory on `SPECTRA_PLUGIN_PATH`. It loads into the main app at start-up and adds panels, menus, commands, Data sidebar sources, log readers and file types to every window. The Plugins panel lists each one found, with why it did not load (another Spectra build, a ROS 2 distribution that is not sourced, a missing library). File types and folders a native plugin opens are accepted on the command line, and the app then stays in its own process instead of attaching to a running Spectra daemon.
- ROS 2 in the main app: with ROS 2 sourced, `spectra` loads its ROS 2 plugin, and every window gets a ROS menu with the panels of spectra-ros (topics, echo, statistics, 3D scene, displays, TF tree, node graph, parameters, services, diagnostics, log viewer, bag info and playback), docked in the window. One node, `/spectra`, serves all windows, and each window's Log Viewer has its own pause, clear and filters. The Data sidebar lists the ROS 2 topics with their numeric fields; a field plots live into the current figure (the newest 30 s, 10 minutes of history), as does a field dragged from the ROS panels onto a plot, and a topic that goes silent shows as a fault. Bags (`.db3`, `.mcap` or a bag folder) opened with File > Open, by drag and drop, on the command line or with ROS > Open Bag play in the 3D scene and the ROS panels, and `.db3` bags open in the Log Browser. While a bag is open, a field of one of its topics plots the whole recording at once (from the ROS panels, a drop or the Data sidebar) and keeps it after the bag closes; other topics plot live. Without ROS 2 sourced the app starts as before, and the Plugins panel says what is missing. spectra-ros still runs as its own app. Linux; built when ROS 2 is sourced at configure time (`SPECTRA_BUILD_ROS_PLUGIN`).
- Plugins panel: a switch for each native plugin (off: removed from every window now and not loaded at the next start), and what went wrong in a loaded plugin.
- CSV: rebuilt Column Picker with filter, shift-range selection, preview table, Enter to plot, and a choice of Same axes / One subplot per column / New figure (3D via a Z column); large files load in the background with progress. Datetime columns give a date/time X axis, with an "X Axis as Date/Time" toggle. New commands Add Subplot Below / Right.
- MCAP: zstd and lz4 compressed files are read, with a clear message when a build lacks them.
- Log scale in the GUI (inspector, axes menu, commands); Plot Defaults in Settings (line width, marker size, text size, grid, legend position, tick number format, decimal separator); `Ctrl+=` / `Ctrl+-` / `Ctrl+0` UI scale; double-click a title or axis label to edit it in place; legend control in the Axes tab; editable slider value boxes.
- Undo for cut, paste, plot, new figure, splits, tab rename and inspector edits; the Edit menu names the step. Panel toggles no longer take undo steps.
- Series menu on legend entries (Solo, Duplicate, Move to, Copy to, colour, width, style); drag a legend entry to another plot. View > Arrange (Side by Side / Stacked / Grid), Equalize Pane Sizes, Split and Close Pane in the View menu.
- `?` / `F1` open an in-app sheet of keyboard shortcuts and mouse gestures; the status bar shows the gestures of the active tool. `Space` pauses or resumes live follow; `Shift+Esc` clears data tips and measurements; `Ctrl+Left` / `Ctrl+Right` jump a data tip to the next peak or trough.
- File > Export > Export Figure… (`Ctrl+Shift+E`) with `Ctrl+E` repeating the last export; CSV export options for visible x-range, shared x column and selected series; ROI toolbar Copy and Export CSV.
- spectra-px4: `--compare FILE`, flight-mode name strip, empty topics hidden behind a toggle, double-click adds to the selected subplot (Shift for a new one).
- Python: real pyplot Axes methods with signatures and many more matplotlib calls, `py.typed`, `savefig` to file objects, category names in `plot` / `bar`, a pandas plotting backend, `sp.live(title=, label=)`, more methods on `spectra.Axes`. C++: `spectra::use_headless()` / `SPECTRA_HEADLESS=1`, `spectra::savefig()`, `hist` / `boxplot` / `violinplot` names, double data for histogram and bar. Colorbar label in C++, Python and Rust. CMake: `spectra.pc`, consumers get C++20 from the target.

### Changed

- Panels that plugins add dock in the main window: left, right or below the plots, the first time they open. The plots take the space that is left. Without such panels the window looks as before.
- The main app, spectra-px4 and spectra-ros evaluate formulas with one expression engine, in double precision (the main app used single precision).
- The built-in spectra-px4 presets are data files (JSON, as saved presets are) instead of code.
- Live plots break the line where the samples stopped (a lost link, a message that paused, a reconnect) instead of drawing it straight across the gap. This applies to spectra-px4 and to the main app's MAVLink fields.
- `spectra-ros`: the Log Viewer's severity buttons hide the levels they name (they hid nothing before), and an error in a ROS callback (a bad message, a failing display) is logged and shown instead of ending the app.
- `spectra-ros`: `-x^2` is now `-(x^2)` as in mathematics (it was `(-x)^2`), and `log` of zero or a negative number is NaN (it was -inf).
- `Ctrl+E` and Copy as Image export the figure only; the window grab is Tools > Screenshot (Window). C++ `save_png()` writes a figure-only image immediately.
- pyplot opens windows only on `show` / `pause` / `draw` / `ion`, honours `show(block=False)`, and an auto-started backend exits when unused. `savefig` to a file defaults to the light theme unless a theme or style is set.
- Selection is a soft halo under the series; legend rows show line, dash and marker samples; the command palette ranks exact and prefix matches first; opening or restoring a file keeps the user's theme; UI scale covers the command bar, tab bar, nav rail, status bar, inspector and legend; the light palette is hue-aligned with the dark one; "Show Inspector by default" is applied at startup and is off unless chosen.
- Split Right / Down move the active tab; `F1` opens the in-app sheet (online docs are linked inside). macOS: the Command key drives the Ctrl bindings.

### Fixed

- CSV: values above 1e6 are plotted correctly; comment and blank lines, `;` / `|` / tab delimiters, quoted headers, missing cells (gaps) and text columns are handled; empty, binary or missing files show a clear toast.
- Axes > Link X / Y / All work on 2D subplots; auto-fit ignores hidden series and re-fits on legend hide or solo; hovering a peak reads the peak sample; tooltips stay off the tab strip; pinned data tips are readable; compare-at-X covers subplots sharing the X range; the auto-placed legend no longer jumps on live data; a fast drag on a slow frame is not taken for a click; Home restores the starting 3D camera.
- Split panes, colorbars, legend position and the last view survive save, autosave, recovery and reopen; crash recovery names the file and keeps its path; layouts find their CSVs in relative, absolute and recent folders.
- Colorbars are included in SVG, PDF and PNG exports; styled raster exports have one background colour; PNG size is exactly inches × dpi × scale and carries its resolution; the export dialog fits 1280×720.
- File dialogs never block the UI and fall back to kdialog and an in-app path prompt; failures always show a toast.
- Tab strip keeps the active tab and "+" visible, lists all tabs in an overflow menu and moves tabs between panes; the Data sidebar no longer shifts rows after plotting; dropping onto an empty figure works; Esc closes Settings, popovers and menus; modals block plot input.
- Crash from stale icon fonts when a second window drew icons; hardened series cut and copy against stale selections.
- Python: `BackendAnimator` ticks and `FramePacer.pace()` works without a session argument; the live recipes and topic docs match the API, and doc snippets run in tests. C++: no display fails fast with a hint instead of spinning; `save_png` rejects a mismatched extension and queues several requests; `subplot` index out of range throws `std::out_of_range`.
- Input & shortcuts: prevent `Delete`, `Ctrl+C`/`X`/`V`/`Z`, and live shortcuts from firing while typing in text fields or capturing keybindings in Settings; fix SDL3 double-firing every shortcut and add NumPad key support; allow key-repeat for pan/zoom/frame-step navigation and bind `Shift+=` and NumPad `+`/`-`.
- Input & overlays: release Select marquee and ROI drags cleanly when released outside plot bounds; prevent open Command Palette and completed Measure overlays from leaking mouse events to the canvas; cancel active drags and modifiers on window focus loss; clamp 1D box-zoom labels and stop triple-click firing double-click auto-fit twice.
- Settings → Shortcuts & Command Palette: show all commands by human label/category, restore defaults immediately on Reset/Revert, warn before replacing conflicting bindings, support punctuation/NumPad capture and `Esc` to close Settings, keep Command Palette shortcuts live, fix scroll-into-view math, and add `PageUp`/`PageDown`/`Home`/`End`/wrap navigation.
- Undo & commands: prune figure-scoped undo entries on figure close/reload to prevent use-after-free, preserve outer actions in nested undo groups, implement redo for `Delete series`, group 2D+3D grid/border toggles, wire `panel.toggle_data_editor` to the Data tab, make `F` toggle shell panels, have `Esc` deselect series and return to Pan mode, and expose accessible figure summary copy with NaN-safe visible-range sonification.
- Multi-window, tabs and split panes: horizontal drag-to-reorder and cross-pane tab drops now commit; `Ctrl+Shift+N` moves the duplicated figure cleanly into the new window instead of stranding a clone; secondary windows now have full peer parity for tab detach, file dialogs and Log Browser; detached panel `X` buttons route through `request_close()`; closing a split pane migrates its tabs to the kept sibling instead of orphaning them; split-pane serialization preserves all per-pane tabs; splitter hit-testing is widened with hover highlight, double-click equalize and narrow-viewport clamp safety; corner dock drop zones pick the nearest edge instead of biasing left/right; OS drag previews only appear when dragging outside all windows; cascade and tear-off windows clamp to the focused/target monitor work area; SDL3 cross-window drag helpers and pure-Wayland / `SPECTRA_WAYLAND_NATIVE=1` fallback are implemented; idle multi-window polling aggregates active ImGui state across all windows and wakes immediately on input.
- Pane tab strip ergonomics: added `Close Others`, `Close to the Right`, double-click inline rename (`AutoSelectAll` + `Esc` cancel), `Ctrl+Alt+Left`/`Right` split-pane focus cycling, muted inactive-pane active tab contrast, and auto-hidden close buttons on narrow inactive tabs.
- Data Editor & Inspector statistics: stripped leaked `##` ImGui IDs in `section_header()`, added persistent accordion state, O(1) in-place point editing with `double` + offset support, single-click auto-focus, Enter/blur commit, Undo support, canvas↔editor point highlight sync, and full-height table sizing; cached Inspector Series Statistics by `(series, generation)` with NaN-safe sorting, offsets, sample Std Dev, RMS, and Copy Stats.
- Built-in transforms & Custom Formula Dialog: hid no-op `Identity`, added parameter dialog for `Scale`, `Offset`, `Clamp`, and `FFT` (dB, Hann window, DC removal, sample rate, dedicated Frequency subplot), made `FFT` / `CumulativeSum` / `sqrt` / `reciprocal` NaN-safe; fixed Custom Formula Quick Insert (append instead of overwrite), 1-indexed Axes and filtered Series combos, target-aware offset-consistent preview, and preset save feedback + `Output to X` + cross-series snapshot capture.
- Reference lines, Plot Function, annotations & pinned markers: targeted `last_pressed_axes()`, added Undo, `double` midpoint defaults, log-safe reference lines, centered `Enter`/`Esc` Plot Overlay dialog with clamped sample counts; fixed unreachable click-to-re-edit annotations, click-away commit, `text_color`, `double` coords, and Undo; scoped `DataInteraction::clear_figure_cache(fig)` strictly to the closed figure (never wiping other tabs' markers/annotations) and closed figure-bound dialogs on figure destroy; added live marker refresh, canvas marker Undo, `Shift+Arrow` coarse stepping, datetime formatting in the Markers popover, and 3D marker + `series_index` serialization.
- ROI, Measure, Crosshair, Compare & Parameters: switched ROI drag threshold to screen pixels (nano-scale friendly), added per-series stats, 0-point Dismiss, `Copy Stats`, `Zoom to ROI`, and HiDPI row sizing; fixed contradictory `Δx 0` + slope and viewport-clamped measurement labels; restricted cross-axes horizontal crosshair lines to Y-linked axes; fixed log-X nearest distance and log-Y NaN skipping in Compare-at-X; added `1e12` upper scientific-notation bound in `format_readout_value()`; fixed `KnobManager::set_value()` clamping/return value, Parameters panel keyboard navigation/formatting, and `OverlayRegistry` fault reset on re-register.
- Toasts & WCAG 2.1 AA theme contrast: made toast action buttons clickable (`SetNextItemAllowOverlap`), anchored toasts inside the plot canvas rect, paused auto-dismiss while hovered, and added a dedicated dismiss `x` button; enabled `FrameBorderSize = 1.0f` across all themes (and `WindowBorderSize = 1.0f` / solid yellow-on-black active tabs in High Contrast), enlarged scrollbars to `10px` with higher thumb contrast, deepened Light theme `accent` for ≥4.5:1 WCAG AA contrast, disabled the dark black canvas vignette on Light themes, and fixed `begin_command_bar()` paint order so top accent and bottom hairline borders remain visible.
- Inspector & Legend ergonomics: dispatched series properties and statistics per concrete series type (bar, histogram, box, violin, band, stem, image, contour, 3D line/scatter/surface); included `twinx()` right-Y series in Series Browser, `LegendSolo`, and `LegendInteraction`; exposed X/Y axis scale (`Linear`/`Log10`/`Log2`/`Sqrt`) and Datetime controls; upgraded Inspector axis range fields to full `double` precision (`DragScalarN`); added Undo support for Series Cut, Series Delete, and Figure Reset to Defaults; clipped series names before action buttons, added subplot headers in multi-subplot lists, renamed `"Suptitle"` to `"Figure Title"`, preserved selection across Inspector tab switches, raised hidden legend opacity to `0.50f`, and enabled legend dragging anywhere on the card after a 4px threshold.
- Shell, Data Bindings, Plugins, Settings & Sidebars: allowed replacing bound CSV files in Data Bindings, pruned stale slots on layout open, and fixed empty-state copy to `File > Open...`; guarded plugin `init_fn` inside `plugin_guard_invoke()` and surfaced quarantine/fault diagnostics in Plugin Manager; capped Settings modal height to keep the top bar clear, removed placebo `"Blur Enabled"`, added two-click confirmation on Settings/Shortcut resets, and added Windows `USERPROFILE` fallback; removed 20px menu hover-out auto-close trap; added click-to-copy cursor coordinates and `"Idle"` tooltip in Status Bar, clear `x` search button in Data Sidebar, case-insensitive filter + double-click to plot + no-match message in Topics Panel, and `RootAndChildWindows` Escape handling in Export Options Dialog.
- 3D camera & navigation: Inspector "Reset Camera" restores `Axes3D`'s reference framing (`distance = 13.2`, azimuth `45°`, elevation `30°`) with Undo; right-click 1D zoom projects unit cube axes via `proj * view` without polluting Undo on plain context-menu clicks; `Shift+Left-drag` and arrow keys pan 3D axes with exact viewport-height scaling; 3D scroll zoom scales proportionally with symmetric `y_offset` exponentiation and coalesced Undo bursts; tab close cancels active 3D camera transitions; `Camera::orbit()` fixes the Y-up pole fallback.
- 3D view cube, picking & menus: View Cube scales with `ui_scale`, aligns the `PERSP/ORTHO` pill hit-box with its rendered width, fits long face labels inside faces, shows tooltips, and snaps on click release so dragging over the cube still orbits; `Axes3D::auto_fit()` skips hidden series, updates `ortho_size`, and preserves `equal_aspect` across zoom/pan; 3D picking clips to the axis box, supports `ShapeSeries3D` and sparse 3D line segments, and depth-tests against surfaces; 3D context and `View` menus expose Legend, View Presets, Projection, and Equal Aspect; 2D-only nav-rail tools dim with explanatory tooltips on 3D plots.
- Timeline, Curve Editor & Animation Recording: Timeline supports interactive keyframe selection, dragging, box-select, `Delete`, double-click add, clickable mute/lock track toggles, `Ctrl+Wheel` zoom, pan, Loop/Snap/Speed/FPS/Duration/Frame header controls, snap-aware scrubbing, resizable top splitter, `CameraAnimator` evaluation during playback, `channel_id` tracking, and full track/keyframe deserialization; Curve Editor restores pre-drag state on `Esc`, preserves extended `Flat` handles, gates tangent hit-testing on `CubicBezier`, drags multi-selections together, renders theme-aware grids with tick labels, and adds easing/tangent/channel controls; `RecordingSession` maps all GIF frames against the shared global palette with LZW compression and optional dithering; `Space` play/pause ignores idle empty closed timelines and pauses all split-view panes; `AnimationController::gc()` prunes finished camera animations.
- `spectra-px4`: removing an individual derived plot (Spectrum, Spectrogram, or Trajectory) now removes only that subplot instead of clearing all derived views; status bar `Fields:` count now reflects plotted fields accurately; nav rail Reset Layout label no longer clips.
- `spectra-px4`: comparison log alignment now syncs time origin automatically, exposes `Comparison Time Origin` and `Manual Time Offset (Δt)` controls in `Plots`, and outer-joins Log B-only parameters in the Parameters table.
- `spectra-px4`: live telemetry panel adds Enter-to-connect, sticky Pause/Freeze + Follow Live + History Window controls, color-coded link health stats, case-insensitive channel filtering, live Hz readout with 2-click Stop confirmation on message rate requests, and a toast when manual pan/zoom pauses follow-live.
- `spectra-px4`: persists flight-mode/event overlays and comparison manual offset in sessions; improves Add Formula dialog (Enter/Esc + Insert Field picker), Save/Delete Preset dialogs, ULog file panel tables (scroll/freeze headers, basename + tooltip, log row copy/seek), adds `File > Export CSV...`, and registers full PX4 command-palette commands.
- `spectra-ros`: preserves explicit `--layout` CLI choice when opening a `--bag`; docks optional tool panels into real leaf dock nodes instead of floating orphans; splits `RVizPlot` side-by-side (`Scene Viewport` + `Plot Area`); places `ROS2 Log` in a wide bottom pane in `Debug` layout and fixes toolbar counter overlap, level column clipping, row IDs, and severity pill reset.
- `spectra-ros`: Displays panel now lists open bag topics, offers a manual topic input fallback, aligns status badges in a 2-column table, and `OccupancyGridDisplay` persists its topic in config blobs; `BagDisplaySync` now feeds `Image`, `CompressedImage`, `Marker`, `MarkerArray`, and `OccupancyGrid` displays and honors LaserScan/PointCloud filter settings.
- `spectra-ros`: Parameter Editor defaults to safe staged editing (`live_edit = false`), fixes the 1-frame preset popup bug, keeps errored parameters editable, and filters case-insensitively.
- `spectra-ros`: fixes Topic Echo hover copy layout and active-message JSON/Raw copy; unifies Topic Monitor right-click menus; adds type-accurate integer/double inputs and unique history row IDs in Service Caller; improves Bag Info compact metadata/filtering, Bag Playback transport button sizing and played/total counter, Plot Toolbar wrapping, Scene Viewport measure-tool priority and visual overlay, Expression Editor Enter/Tab autocomplete, Session dialog Enter/Esc + Recent Sessions menu, Inspector text wrapping, and Diagnostics severity sorting and toolbar layout.
- Daemon & CLI: `spectra-backend` now resolves sibling `spectra-window` via `/proc/self/exe` / `_NSGetExecutablePath` and uses `posix_spawnp` so `$PATH`-installed daemons can spawn windows; `spectra` attaches directly to explicit `SPECTRA_SOCKET`; `App::run_multiproc()` connects to an existing daemon before spawning, reaps spawned children, and avoids shutting down externally managed daemons; idle daemon poll avoids 1,000 Hz spinning and keeps `ClientType::APP` alive under `--idle-exit`.
- CLI ergonomics: `spectra`, `spectra-backend`, and `spectra-window` reject unknown flags / missing arguments with exit code `2`; `spectra` fails fast with exit code `1` on missing/unsupported positional files; `spectra --help` documents `SPECTRA_AUTOMATION=1`, `SPECTRA_MCP_*`, `SPECTRA_AUTO_SOCKET`, and `SPECTRA_SOCKET`.
- Qt6 & PyQt/PySide embed: `QtRuntime::adopt_vulkan_instance()` plumbs external `VkInstance` into `VulkanBackend` without double-creation or double-destruction; adds per-window mouse/wheel/key/char forwarding and schedules a resize-debounce wakeup so event-driven Qt apps never freeze; exports `Spectra::qt_adapter` public include path in CMake; fixes PyQt/PySide `FigureCanvasSpectra` rendering at 60 FPS while idle and wires `nav_back()`/`nav_forward()` + character forwarding.
- Python & Rust SDKs: `sp.append(series, y)` now auto-increments `x` per series and accepts NumPy real scalars; `sp.live()` accepts NumPy scalars and stops after callback exceptions with full traceback; Python and Rust launchers verify `S_ISSOCK` before unlinking `SPECTRA_SOCKET`; `Figure.close()` removes destroyed figures from `Session._figures`; `Axes._add_series()` validates inputs before mutating backend state; `Figure.savefig(..., dpi=...)` scales PNG dimensions and rejects non-positive DPI; `Series` rejects multi-dimensional NumPy arrays instead of flattening; Rust `Session::connect()` disables `auto_launch`, clears animators on window/figure close to prevent `Arc<Inner>` leaks, improves Windows `is_alive()` and install hints.
- MCP & C FFI: `McpServer` accepts body-less `GET`/`HEAD` requests (restoring `GET` health check) and `Transfer-Encoding: chunked`, and replaces flat `std::string::find()` with a depth-1 JSON object scanner for sorted-key payloads; C FFI adds `spectra_last_error()` / `spectra_clear_last_error()`, `spectra_embed_char()`, `spectra_axes_get_xlim()` / `spectra_axes_get_ylim()`, allows `count == 0` empty streaming series, and sets figure `suptitle()` in `spectra_figure_set_title()`.

## [0.5.0] - 2026-12-05

The ROS 2 and PX4 release. `spectra-ros` and `spectra-px4` were reworked after a review of both
apps: live MAVLink over every link type with all common messages, shared ROS subscriptions,
a retained 3D scene with the robot model, precise live plots, spectrograms, and many fixes.
Rendering no longer writes a GPU buffer that a frame in flight still reads.

### Added

- spectra-px4: the live link decodes every message of MAVLink's common, standard, minimal and development definitions (250 messages instead of 11), MAVLink 1 and 2, with extension fields, arrays and text. Values are shown in plain units (V, A, m, m/s, deg) with the unit next to them.
- spectra-px4: live telemetry over UDP (listening or sending to an address), TCP and a serial port. One connection string picks the link, in the Live Connection panel and with `--link`: `udp://:14540`, `udpout://HOST:14550`, `tcp://HOST:5760`, `serial:///dev/ttyACM0:115200`, `serial://COM3:57600`. A link that breaks is opened again by itself. `--port` and `--connect` work as before, and the session remembers the link.
- spectra-px4: several vehicles and components on one link have separate channels. A message that more than one of them sends is listed per sender, for example `ATTITUDE@2:1` (system 2, component 1); with one vehicle the names are as before, so saved sessions and presets keep working. The panel groups channels by sender and shows each message's rate.
- spectra-px4: the live link can send a ground station heartbeat once per second (*Send GCS heartbeat* or `--heartbeat`), which some links wait for before they send telemetry. It is off by default, because a vehicle takes it as a working data link and its data-link-loss failsafe would not trigger while Spectra is connected. Message Rate in the Live Connection panel asks a vehicle for another rate of one message (`SET_MESSAGE_INTERVAL`); `--no-rate-requests` removes it. Nothing else is ever sent.
- Damaged ULog files: the reader skips unreadable blocks and goes on at the next valid record instead of stopping or reading garbage. spectra-px4 shows "This log is damaged" with the number of bytes skipped in the Metadata tab and as a notification; the main app's log browser lists it as a warning.
- ULog: data appended to a log (PX4 writes a crash dump this way) is read.
- `spectra-ros`: the Image display shows the full picture at full resolution, and reads `bgra8`, `mono16`, `32FC1`, `yuv422` / `uyvy`, `yuv422_yuy2` / `yuyv`, 8-bit Bayer and `8UC1` / `8UC3` / `8UC4` images as well as `sensor_msgs/CompressedImage` (JPEG and PNG). Depth images are scaled to their range of valid values.
- `spectra-ros`: the Marker display draws `CUBE_LIST`, `SPHERE_LIST` and `TRIANGLE_LIST` markers and per-point colours of points and lines. Line widths and point sizes of markers are in metres.
- `spectra-ros`: the Robot Model display draws the robot with its meshes. The URDF comes from a `std_msgs/String` topic (default `/robot_description`) or from a parameter of a node you choose, and a new description is picked up while running. Links follow TF, so the robot moves with its base in the fixed frame; links that TF does not have are placed from the joint states. Visuals and collision shapes, alpha and a TF prefix can be set, and a list shows for each link where its pose comes from and whether its mesh loaded.
- `spectra-ros`: STL, OBJ and COLLADA (`.dae`) meshes with their units, up axis and diffuse colours, from `package://`, `file://` and plain paths, for robots and for `MESH_RESOURCE` markers. Files are read in the background and shared; damaged or oversized ones show an error in the display. Addresses on the network are not fetched, textures are not shown.
- `spectra-ros`: new 3D displays for `nav_msgs/Odometry` (pose, trail, covariance ellipsoid), `PoseArray`, `PoseWithCovarianceStamped`, `PolygonStamped`, `TwistStamped`, `WrenchStamped` and `sensor_msgs/Range`, live and from a bag. The Robot Model display works with a bag too, and the Path and Pose displays have a colour picker.
- `spectra-ros`: the Expression Editor plots what you type ("fx" in the plot toolbar). An expression over topic fields, for example `norm($/imu.linear_acceleration.x, $/imu.linear_acceleration.y)`, becomes a series of the plot you choose: one point per message of its first variable, the others held at their latest value. With a bag open it covers the whole bag. New functions: `deriv`, `integ`, `lowpass(x, cutoff_hz)`, `norm`, and `roll` / `pitch` / `yaw` of a quaternion (radians). Expressions are saved with the session.
- `spectra-ros`: array elements can be plotted: `/joint_states:position[3]`, `pose.covariance[35]` and `points[2].x` work in the field tree, `--topics`, bags, expressions and `spectra-ros-analyze`. An element a message does not have gives no sample.
- `spectra-ros`: the Service Caller really calls services (ROS 2 Jazzy or later). Calls run in the background with a timeout, and the history shows request, response and duration. On Humble the Call button stays disabled and says why.
- `spectra-ros`: Plots > Export CSV..., Export CSV (All Plots)... and Copy as TSV (Ctrl+C in the Plot Area), and Tools > Record Bag... with a Record button in the plot toolbar. Recording writes from its own thread; if the disk cannot keep up, messages are dropped and counted next to the button.
- spectra-px4: derived signals appear in the topic tree next to the logged fields: roll, pitch and yaw in degrees from the attitude quaternion and its setpoint, attitude and position tracking errors, ground and 3D speed, and the thrust norm. The Attitude Tracking preset uses them, so it shows Euler angles and their error on real logs.
- spectra-px4: Plots > Add Formula... plots an expression over logged fields, for example `sqrt(vehicle_local_position.vx^2 + vehicle_local_position.vy^2) * 3.6`.
- spectra-px4: spectrum plots. Right-click a logged series and choose Show Spectrum to plot its power spectral density over frequency; the Vibration preset now has gyro and accelerometer spectra.
- spectra-px4: spectrograms. Show Spectrogram in the same menu draws the spectrum of a logged series over time as a colour map with a colorbar, so a vibration can be matched with the throttle or flight mode. It shares the time axis and the time origin with the other plots, leaves gaps in the log empty, and is kept in presets and sessions (`"kind": "spectrogram"`).
- spectra-px4: the filter of the topic tree also finds fields (`temperature`, `local_position.vx`) and opens the topics that hold them, and each topic shows its rate beside its number of messages.
- spectra-px4: the Log tab can show only messages of a severity and worse, has a text filter, and colours warnings and errors.
- `spectra-ros`: the pointer over a curve shows a tooltip with the time, the value and the slope there, live or paused.
- `spectra-ros`: clicking a row of the Log Viewer shows the plots at the time of that message. With a bag open it also moves the playhead there.
- spectra-px4: Plots > Add Trajectory (XY) draws the flown track, North over East, to scale; the Position Tracking preset includes it. Presets and sessions keep both kinds of plot (`"kind": "spectrum"` / `"trajectory"`).
- spectra-px4: the Parameters tab shows each parameter's default and its changes in flight, and its value in the comparison log; it can list only non-default or changed parameters and export the list as a QGroundControl `.params` file.
- spectra-px4: `spectra-px4 --export-csv OUT --topics TOPIC.FIELD ... LOG.ulg` writes logged fields and derived signals to a CSV file without opening a window (`--t0`, `--t1`, `--resample HZ`, `--boot-time`).
- `spectra-ros`: bag plots have a playhead line. Click a plot to seek there, drag the line to scrub (a drag elsewhere still pans and zooms). With a bag open, Space plays and pauses, Left / Right step by 1 % of the visible span, and Home / End go to the start and end of the bag.
- spectra-px4: the plots of a log show the flight mode as coloured bands and mark arming and disarming, failsafe, parameter changes and warnings with vertical lines (Plots > Show Flight Modes / Show Events, both on by default). Clicking a row of the Log tab centres the plots on that time.
- spectra-px4: Plots > Time Origin chooses what X = 0 means on the log plots: boot (as logged), log start, first arming, or UTC time of day from the GPS. The X axis label names the origin, the bands, event lines and Log tab times follow it, the current view stays on the same data, and the choice is saved in the session. An origin the log cannot provide is disabled with the reason in its tooltip (menu items can now carry a tooltip).
- spectra-px4: a second flight can be opened beside the first (File > Open Comparison Log / Close Comparison Log). Its fields are listed as a second root of the topic tree, plot with a `B: ` label prefix and a dashed line, and keep their own time origin; Plots > Align Logs at Arming puts both flights' arming at X = 0 (a toast says so when either has no arming event). Flight-mode bands and events stay the first log's. The session saves the comparison log and which log each series comes from.
- spectra-px4: Plots > Presets lists built-in layouts (Flight Overview, Attitude Tracking, Rate Tracking, Position Tracking, Vibration, Power, GPS / EKF Health) above the presets you saved. Presets are JSON in the session format; a field can name `any_of` alternative topics for names that changed between PX4 versions (`sensor_gps` / `vehicle_gps_position`), a field with `right_axis` is drawn against a second Y axis, signals the log lacks are skipped, and a preset that matches nothing says so with one toast and leaves the plots alone. Auto Plot on open is the Flight Overview preset.
- spectra-px4: a saved layout can bind a series to a log field with `ulog://<topic>[/<instance>].<field>` (for example `ulog://sensor_gps/1.lat`); it loads from the open log, and an unknown topic or field leaves the series empty and shows in the Data Bindings list.

### Changed

- `spectra-ros`: the mouse wheel over a live plot changes only the time window. It used to zoom Y at the same time. Shift + wheel, or the wheel over the Y axis, zooms Y of that plot; on a paused plot the wheel zooms both axes around the pointer.
- `spectra-ros`: one subscription per topic. Plots, expressions, Topic Echo and the topic statistics of a topic share one subscription and one deserialization per message, on a thread of their own, so heavy plot traffic no longer delays services, parameters and graph updates. The subscription follows the QoS the publishers offer, also when a publisher starts later or restarts with another QoS
- `spectra-ros`: the app no longer subscribes to every topic in the graph. The Topic Monitor measures the rows on screen (at most 64 topics; a row keeps its subscription for 3 s after it leaves the screen) and the topics already in use. Images, point clouds and maps are received only after Measure in the Topic Monitor or Receive messages in Topic Echo. A topic that is not measured shows "-" and a hollow dot; a measured, silent one shows 0
- spectra-px4: live `GPS_RAW_INT` values are in plain units like the other messages: `vel` in m/s, `cog` in degrees, `eph` and `epv` as HDOP and VDOP. They were the raw integers before.
- ULog files that use a format feature Spectra does not know are refused with a message saying so, as the format demands.
- `spectra-ros`: the 3D view uploads a point cloud, scan, path, marker list or map once per message instead of once per frame; a moving transform changes only a matrix, and a hidden 3D view costs nothing. Thousands of markers are drawn in a few batches, and transparent ones are blended after everything opaque.
- `spectra-ros`: 3D displays place a message with the transform at its time stamp and keep that pose, so a latched map or path stays when the TF history has moved on. When TF has nothing at the stamp, the nearest transform is used and the display says how far off it is. Changing the fixed frame keeps subscriptions and received data.
- Several open windows are drawn without waiting for the GPU between them. In a test with three windows of two plots each on an Intel UHD 770 without vsync, a frame went from about 10 to 1.4 ms with 2,000 points per line and from 18 to 2.3 ms with 200,000.
- Live updates of very long lines are several times faster. Replacing the data of a dense line used to walk every point twice on one core, once to recompute the autoscale range and once to pick the first / lowest / highest / last point of each pixel column; both passes now use SIMD (SSE2 on x86-64, NEON on arm64), a sorted X reads its range from its ends without scanning, and the column pass finds each column's points with a few lookups instead of one per point. The points kept and the limits computed are unchanged. In `tools/bench_compare` the 10M-point "stream" update went from 114 ms to 35 ms on a 4-core cloud VM with a software Vulkan driver.
- `spectra-ros`: bag plots show the whole recording at once. Opening a bag loads every plotted field on a background thread (adding a field later loads just that one), so scrubbing or seeking never loses data, and playback no longer appends samples; plots of an open bag do not scroll or prune and use the bag clock (a plot set to header stamp places samples by their stamp).
- `spectra-ros`: opening a bag no longer reads it on the UI thread: the activity bands are built by a background scan and appear when it finishes, and `/tf_static` is read once per bag. During bag playback the 3D displays and the TF tree are fed only the new messages since the last frame (not the bag from the start up to the playhead), read only from `/tf` and the topics of enabled displays; nothing is read when no display is enabled and the TF Tree panel is hidden.
- spectra-px4: ULog files are now memory-mapped and each topic stores its records in columns (a timestamp array plus one fixed-stride byte array) instead of one heap allocation per record, which cuts the memory a loaded log needs. `ULogTimeSeries::rows` is now a read-only view; records trimmed short in the log read as zero in the missing bytes, and data records with an unknown message id are counted (`ULogReader::unknown_msg_id_count()`).
- `spectra-ros`: File > Open Bag..., Open Bag Folder..., Recent Bags (last 10; moved or deleted bags are greyed out) and Close Bag (commands `ros.bag.open`, `ros.bag.close`). `spectra-ros my.mcap` opens a bag given as a plain argument (`--bag` still works and wins if both are given).
- `spectra-ros`: Close Bag really closes: it stops playback, clears the plotted bag data and puts the clock back to live, so live plotting works again without a restart. Opening a bag no longer auto-plots the first four topics: your plots stay, and an empty layout shows "Pick fields to plot" with the Bag Review layout. The bag transport bar at the bottom of the window is gone; the Bag Playback panel is the only transport control.
- spectra-px4: the menus now show commands the main app already had: File > Export PNG / Export SVG, Edit > Undo / Redo, and Tools > Crosshair / Measure / Command Palette. The empty canvas mentions Ctrl+K.

### Fixed

- `spectra-ros`: live plots stay precise however long the app runs. Times and values were stored as plain floats, so after an hour the points of a 1 kHz topic began to fall on a few time steps, and a latitude moved in jumps of about 20 cm or more. CSV export and Copy as TSV write the full values too.
- `spectra-ros`: a click, drag or wheel turn in a floating panel or a menu that lies over a plot, or on the splitter beside the Plot Area, no longer pans, pauses or zooms that plot.
- `spectra-ros`: the filter of the TF tree keeps the frames above a match, so a match deep in the tree can be seen. It used to vanish with its parent.
- `spectra-ros`: a plot or Topic Echo opened on a latched topic (for example `/robot_description`) gets its last message, also when something else subscribed to the topic earlier.
- `spectra-ros`: removing a plot while its topic delivers data could freeze the app.
- spectra-px4: notifications about a log given on the command line (opened, not found, damaged) are shown. They were lost because the log is opened before the window.
- `spectra-ros`: several point clouds, scans or paths in one 3D view were all drawn with the geometry of the last one.
- `spectra-ros`: the Robot Model display no longer reads the URDF from a parameter of `spectra-ros` itself, which normal launch files never set, and no longer leaves the robot at the origin of the scene.
- `spectra-ros`: the Pose display shows `PoseStamped` messages of a bag; only odometry worked.
- `spectra-ros`: an occupancy grid is placed by the pose of its lower left corner, as the message defines it, with row 0 at the bottom.
- `spectra-ros`: View > Fixed Frame... opens its list of frames; it did nothing.
- `spectra-ros`: TF frame names and text markers show in the 3D view when no plot is on screen.
- Live and panned plots could show a frame with shifted or mixed-up lines, grid or text on a fast display loop: new data was written into GPU buffers that the previous frame was still drawing. Such a write now goes to a second copy of the buffer.
- Windows keep at most two frames in flight, as the renderer expects, instead of one per swapchain image.
- Missing wait between successive frames that share the depth and MSAA images.
- 3D axes without explicit limits no longer scan all their data about 34 times per frame: the automatic limits are computed once per data change. Orbiting or hovering large 3D plots was slow because of it.
- Hovering a 3D scatter or line plot no longer rebuilds the projection for every point. With automatic limits the cost grew with the square of the point count.
- Live plots (`presented_buffer()`) no longer rescan the whole series each time their X or Y limits are read, which happened many times per frame.
- Assigning one series to another (`a = b`) always marks the target as changed, so it is uploaded again even when the source was already drawn.
- `spectra-ros`: `--topics` together with a bag plots the topic from the bag at once. The plot used to wait until somebody published the topic live.
- `spectra-ros` and `spectra-px4`: the F key and "Axes Properties..." no longer open an empty panel. These apps have no inspector.
- `spectra-ros`: the plot toolbar no longer draws its tool buttons over the first row when a bag is open and the window is narrow, and the Expression Editor, Service Caller, Parameter Editor and Node Graph windows open at a usable size.
- spectra-px4: the colours of a subplot start at the first palette colour again after another preset was shown.
- ULog files: the log start and duration no longer include topics that were published before logging began and are stored with that old time stamp; the start is never earlier than the time in the file header.
- `spectra-ros` and `spectra-px4` no longer ask "Save changes to Untitled before closing?" on quit. Their windows are not `.spectra` documents (each app keeps its own session file), so the prompt had nothing useful to save; they also stop writing crash-recovery copies of the figure.
- spectra-px4: Auto Plot and presets no longer always read instance 0 of a multi-instance topic. A field that names no instance reads the instance with the most messages (for `battery_status`, one that is connected for most of its samples), so the battery and actuator plots show the real data; an instance named in a preset or session is kept. A series from instance N is labelled `topic[N].field`.
- spectra-px4: flight-mode bands always fill the full height of their plot and stay rectangles. They used to be built with a huge fixed height, which left them covering only part of the plot after a resize and skewed them into triangles when zooming in X; they now follow the plot's visible Y range.
- spectra-px4: right-click on a legend entry or on a line opens a menu for that series with Hide/Show, Rename and Remove. Before, the plot menu only offered Delete for a series that was already selected, which the app's pan mode never did, so there was no way to remove, hide or rename a series. A renamed series keeps its name in the session. Flight-mode bands and event markers are not offered.
- spectra-px4: with Link X Axes on, every plot of a log starts with the same X range, covering all plotted data; a plot with no data takes that range too instead of 0 to 1.
- spectra-px4: the status bar no longer cuts its last item mid-word (items are spread over its three columns and whole items are dropped when there is no room); long legend labels are shortened in the middle so the end of the name stays readable; the default left dock is wider so the Metadata and Parameters tab titles fit; the Plots menu has "Time Origin" and "Presets" headings; Duration is the span of the logged data.
- spectra-px4: event markers no longer cover the plots. Logging dropouts are not drawn as markers (a 40 s flight had hundreds per plot), and logged messages show only warnings and worse, with identical consecutive ones merged and at most 30 per plot (the most severe first, then the earliest).
- `spectra-ros`: the Plot Area no longer makes ImGui show a red error box and window outline every frame (the cursor was moved past the content at the end of the window).
- `spectra-ros`: axis labels, tick labels and legends of the plots are no longer drawn over the Scene Viewport (or any other tab) when the Plot Area is a dock tab behind it.
- `spectra-ros`: a bag dropped on the Bag Info panel opens like one from File > Open Bag (player, clock, Bag Review layout). The panel used to load only the metadata, so the bag never played.
- `spectra-ros`: saving the session or the recent lists no longer aborts on a path, topic name or layout text that is not valid UTF-8; such bytes are replaced.
- `spectra-ros`: each plot's header (name and series rows) sits above its axes instead of on top of them, the in-plot legend that duplicated it is gone, and all plots in the column have the same left and right edges. When the panel is too short the plots keep a minimum height and the panel scrolls.
- `spectra-ros`: the docked Topic Monitor keeps the topic name readable: the name column gets the space first, and the other columns and the row icons drop out as the panel narrows.
- `spectra-ros`: dragging the playhead scrubs the bag instead of panning the plot (the grab is tested where the button went down, with a wider grab zone).
- `spectra-ros`: with a bag open the toolbar shows "Bag" instead of Live and the time-window buttons, the status bar shows the bag name, topic count and position, the value next to a series name is the value at the playhead, the live `/tf` subscription is stopped, and Bag Info shows the size on disk. Playback times are rounded, not cut (59.995 s reads 1:00.0).
- `spectra-ros`: double-clicking a topic plots a useful default field (for an IMU `linear_acceleration.x`, for odometry `twist.twist.linear.x`) instead of the first numeric one.
- `spectra-ros`: Close Bag returns to the layout that was active before the bag was opened and re-fits Y to the live data. In live mode a horizontal pan no longer switches Y auto-fit off.
- `spectra-ros`: fields that are still loading from a bag show "Loading ..." with progress in the plot instead of the pick-fields hint.
- `spectra-ros`: Topic Statistics shows the latency of topics whose message starts with a stamped header (it always said "no header").
- `spectra-ros`: pausing a live plot no longer deletes the samples that arrive while it is paused; resuming shows every sample still inside the history buffer, with no straight line across the paused interval.
- spectra-px4: reconnecting to a live source no longer restarts the time axis near zero (the time origin is kept for the whole run, so plotted samples stay in order), and a saved subplot that mixes log and live fields keeps them together when the live link comes up instead of splitting them into two subplots.
- `spectra-ros`: a plot added in the first moments after start-up could stay empty, because the
  ROS bridge reported itself ready only once its spin thread was running.
- `spectra-ros`: bag plots and `spectra-ros-analyze` read field values from the wrong bytes in any
  message that has a string or sequence before the field (every stamped message, for example
  `sensor_msgs/Imu` angular velocity). Messages are now deserialized through the type support, as live
  subscriptions do; messages that cannot be decoded are skipped, counted and logged once per topic.
- `spectra-ros`: adding or removing a field on a live subscription, stopping a subscription and
  removing a plot are now safe while messages are arriving (they could write into freed memory).
- `spectra-ros`: the Topic Monitor's field tree comes from the message type's schema, so idle and
  latched topics list their fields without waiting for a message; the compact card layout has the
  same tree, and the default left dock is wide enough to open as a table. Array fields show as one
  disabled "not plottable yet" row.
- `spectra-ros`: ROS actions are commands in the window's command palette and shortcut table, so one
  key no longer does two things, and the Keyboard Shortcuts list is built from the live bindings.
  Single-key shortcuts act only while the Plot Area is focused and no text field is being edited.
- spectra-px4: "Exit" no longer appears twice in the File menu and the command palette. The app's own quit command (Ctrl+Q) closes the window.

- `spectra-ros`: controls that did nothing are removed or disabled (Service Caller "Call", the
  Expression Editor panel, "Plot in new window", "Connection settings", the statistics "Browse
  topics" button, the duplicate "Add Selected Topic to Plot" item, "Close Bag"), a pinned Topic
  Echo keeps its topic, and the empty plot's "Browse topics" focuses the topic search box. The ROS 2
  docs no longer describe features that are not there.
- `spectra-ros` 3D: a display enabled before its topic exists now subscribes once the topic
  appears (retried once per second).
- `spectra-ros` TF: frame rate, age and STALE use the steady receive time instead of the header
  stamp, and the receive-time history no longer grows for the whole session.
- `spectra-ros` 3D: a failed TF lookup is shown as a display warning with both frame names, and
  the Displays panel colours status by level.
- spectra-px4: Connect and Disconnect in the Live panel now go through the same path as the Connection menu and `--connect`, so live fields plotted after a panel connect receive data, and a failed ULog open no longer detaches the live link. The panel's port field starts from `--port`, and the unused Host field is replaced by a "Listen port" hint (`--host` is still accepted but unused).
- spectra-px4: `--chunked` and `--budget BYTES` are now parsed, unknown options print the usage text instead of being ignored, and a positional `.ulg` / `.ulog` path is accepted in any letter case.
- File > Replace Active Figure from File no longer leaves the status bar and hover readout pointing at the replaced axes, which read freed memory and could throw "Invalid argument" on the next frame.
- `pip install spectra-plot` from source no longer fails on machines with ROS 2 installed (`ModuleNotFoundError: No module named 'ament_package'`). The wheel build now leaves the ROS 2 and PX4 adapters out, since neither is part of the Python package.
- `spectra-ros`: the topic tree now lists topics under deeply nested namespaces, with and without a search term.
- `spectra-ros`: per-topic Hz/bandwidth samples no longer grow without bound while the topic list or statistics panel is hidden.
- `spectra-ros`: Clear, Fit Y, Live and Pause act on the plot you last clicked (marked with an accent ring, named in the toolbar) instead of the last plot the mouse crossed, and on every plot when none is selected (Esc or a click on the empty Plot Area clears the selection). Dragging a plot pauses only that plot, not all of them, and each paused plot shows a "PAUSED · N s behind" chip that resumes it.
- `spectra-ros`: plot samples are now placed by the node clock at receive time by default, so data no longer sits off-screen when a publisher's `header.stamp` is on another clock (sim time, replayed bag, unsynchronised sensor). Each plot has a Time source setting (receive time, header stamp, or auto) that is saved in session files, a plot using header stamps shows "stamp skew N s" when the stamps are more than 1 s from the clock, and `--sim-time` runs the node on `/clock`.
- `spectra-ros`: the app now restores your plots at launch and saves them on exit and whenever the layout changes (`ros_autosave.session.json` in the config directory; `--no-restore` starts empty, `--session FILE` loads that file instead). Exiting no longer overwrites the session file you loaded, including checked-in presets. Session files now also keep rows added with "Add row", the grid size, series colour, width, visibility and label, manual Y limits, Link X and the open bag; older files still load.
- `spectra-ros`: a legend row now styles its series directly: click the colour swatch for a colour picker, right-click the row for line width, line style (solid, dashed, dotted), scale and offset, rename, move to another plot, hide and remove. A scaled series says so in its label (for example `imu.z x 0.1 + 2`), and the scale, offset, line style and label are saved in session files (files without them load unchanged).
- spectra-px4: the plot area is one list of subplot groups. Double-clicking a field adds a new subplot instead of joining the first one, Plots > Auto Plot appends its groups without wiping fields you added (and skips fields already plotted), Close All Plots clears the list, and a series you or a transform added to an axes is no longer deleted on the next frame. Subplot titles you change stay changed.
- spectra-px4: right-clicking a plot now opens the axes context menu, so a series can be removed. A removed series is forgotten (it is not re-created on the next frame, and a subplot left without series is dropped), and a series you rename, recolour or hide keeps those changes. New `ImGuiIntegration::set_axes_context_menu_enabled()` keeps the menu available when an adapter hides the canvas; other apps are unchanged.
- spectra-px4: opening a ULog parses it on a worker thread, so a large log no longer freezes the window. The status bar shows "Loading name.ulg 42 %", opening another log cancels the one in flight, and a log that fails to open leaves the previous log loaded and plotted (before, it was closed first).
- spectra-px4: live plots no longer snap back while you zoom or pan, and X no longer shifts when the buffer wraps. Each frame only the new samples are appended and points older than the history window (default 60 s, `--window-s`) are dropped; X is the message's own boot time on one session time base. Each channel keeps `rate x window` messages (1,000 to 100,000), the Live panel shows lost MAVLink packets (from the sequence numbers) and a LinkLost state after 3 s without a frame, the msg/s figure drops to 0 when packets stop, and the UDP receive buffer is 1 MiB. Plots > Follow Live Data turns off when you pan or zoom and snaps back when turned on.
- spectra-px4: the plots you set up are no longer lost when the app closes. The groups, Plots > Link X Axes, the live history window and the last log are saved to `px4_session.json` (beside `px4_recent.json`) on exit and at most every 2 s while the groups change, and restored at the next launch (the last log is reopened only if it still exists; a file given on the command line is used instead and gets the saved groups). Fields a log does not have are dropped with a "N of M signals not in this log" toast. Plots > Save Layout as Preset... stores the current groups under a name you type in a small popup, and Plots > Apply Preset replaces the groups with a saved one. A corrupt or newer-version session file is ignored with a message. Live fields are saved with a `live` marker and re-added once a MAVLink link is connected.
- `spectra-ros` builds on ROS 2 Lyrical (Ubuntu 26.04, GCC 15).

## [0.4.2] - 2026-11-27

Documentation and packaging release; no library changes.

### Changed

- README, docs site, examples index, CONTRIBUTING and the Rust and Python example READMEs updated for 0.4.x: Rust and matplotlib-style Python quick starts, the features added since 0.3 (images and contours, `twinx`, pandas, `spectra.pyplot` / `savefig`, ULog and MCAP files, layouts, PDF export), a benchmark section on the docs home page and the six-plot recording in place of the mock-up.
- The PyPI page now shows the README's images and links to the docs, source, changelog and issue tracker (absolute links, project URLs, keywords and OS / Jupyter classifiers).
- GitHub release notes start with the version's changelog section and a Rust install line.

### Fixed

- Docs site links to the Markdown guides open them on GitHub instead of as raw text, and wide tables and code blocks no longer make pages scroll sideways on phones.
- Install commands: the editable Python install runs from the repository root, and the Rust crate installs from the Git tag (`cargo add spectra-plot --git https://github.com/danlil240/Spectra --tag v0.4.2`) until it is on crates.io.

## [0.4.1] - 2026-11-27

### Added

- Images, heatmaps and contours from Python and Rust, and in multi-process windows: `ImageSeries` and `ContourSeries` now travel in snapshots as native payloads (`"image"` / `"contour"`, layouts in `figure_snapshot.hpp`) with their colormap. Python `Axes.imshow()` / `heatmap()` / `contour()` / `contourf()`, `sp.imshow()` / `sp.heatmap()` / `sp.contour()` / `sp.contourf()` and pyplot `plt.imshow()` / `contour()` / `contourf()` (RGB(A) arrays, extent, origin, levels, meshgrid coordinates); Rust `Axes::imshow()` / `imshow_rgba()` / `heatmap()` / `contour()` / `contourf()` with `ImageOptions`, `HeatmapOptions` and `ContourOptions`. The axes fit the grid tightly.
- Second y axis (matplotlib's `twinx`): `Axes::twinx()` adds an axes that shares the plot area and x axis (limits, pan, zoom, autoscale, share groups) and draws its own y ticks, tick labels and label on the right. Its series continue the host's colour cycle and join the host's legend; panning or zooming the plot moves both y axes together, and Home refits both. Rendered on screen, in PNG / SVG / PDF export, saved in workspaces and carried to multi-process windows (`twin_of` axes field, `REQ_CREATE_AXES` with `twin_of`). Python `Axes.twinx()`, `sp.twinx()` and pyplot `plt.twinx()` / `ax.twinx()`; Rust `Axes::twinx()`; C++ easy API `spectra::twinx()`. Example: `examples/twinx_demo.cpp`.
- Fixed ticks: `Axes::xticks(positions, labels)` / `yticks()` (and `clear_xticks()`) put tick marks and labels only where given, overriding the automatic, category and date-time ticks; carried to multi-process windows (snapshot fields and `SET_AXIS_TICKS` op). Python `Axes.set_xticks()` / `set_yticks()`, `sp.xticks()` / `sp.yticks()` and pyplot `xticks` / `yticks` / `set_xticklabels`; Rust `Axes::set_xticks()` / `set_yticks()`.
- Python `scatter(x, y, c=values, cmap=, vmin=, vmax=)` (easy API and `spectra.pyplot`) colours each point by value through a colormap in multi-process windows, through a new `color_values` series property and `SET_SERIES_COLOR_VALUES` diff op (Python `Series.set_color_values()`, Rust `Series::set_color_values()`). Colorbars reach multi-process windows too (`Axes.colorbar()` / `sp.colorbar()` in Python, `Axes::colorbar()` in Rust, `SET_COLORBAR_VISIBLE` op, saved in snapshots). `spectra.pyplot` also gains `colorbar`, `axhline` / `axvline`, `cla` / `clf` and `ion` / `ioff` / `draw` / `pause`.

### Fixed

- Plot areas no longer resize slightly while a view scrolls or zooms. The room kept for the outermost x tick label followed its position, and the left margin and offset-label rows followed the current tick labels, so a scrolling plot (and every plot in its grid row or column) shrank and grew by a pixel or two every frame. While an axes' limits keep changing, that room now only grows; 0.4 s after the view comes to rest the layout is exactly the usual one again.
- Agent-driven runs no longer hang on OS file dialogs. A native Save / Export / Open dialog is modal and blocks the main loop, so an agent or QA run that triggered one stalled. `SPECTRA_NO_NATIVE_DIALOGS=1` (and `SPECTRA_AUTOMATION=1`) is now honoured by every program that links Spectra, examples included, not only the `spectra` / `spectra-px4` / `spectra-ros` apps; `spectra_qa_agent` and any process with the automation/MCP server running turn native dialogs off on their own.
- Animations now keep the frame rate they ask for on fast displays. The animation tick slipped a whole refresh whenever a vsync frame landed a moment before its deadline, so a 175 fps animation on a 174 Hz monitor ran at 75 to 85 fps. Ticks now keep a fixed cadence and accept a frame within a quarter period of the deadline.
- Dense lines in density mode (`DenseLineMode::Density`) no longer shift hue on some GPUs: hundreds of faint overlapping segments blended in 8 bits stalled short of the line colour at a driver-dependent level (NVIDIA kept the red channel at the background). The renderer now counts per-pixel coverage on the CPU and draws one texture with alpha `1 - (1 - a)^count`, so every GPU converges to the line colour.
- Opening many windows no longer crashes in the GPU driver: each window's ImGui gets its own descriptor pool instead of sharing (and exhausting) the renderer's.
- Resizing a window no longer destroys a swapchain that a queued present still uses (Vulkan validation error).
- 3D orbit drags are undoable, and grabbing again right after an orbit keeps orbiting instead of auto-fitting the view.
- The `twinx` legend avoids the second axis's data when placed automatically.
- `spectra-px4` no longer crashes on exit on Windows.

## [0.4.0] - 2026-11-21

First public preview: Linux is the supported platform; macOS and Windows are experimental.

### Added

- Rust client: the `spectra-plot` crate (`rust/`) is a pure-Rust client for the Spectra backend with the Python Session API's surface: figures and subplot grids, every 2D and 3D series type, statistical charts, annotations, styles, axis limits/scales/datetime with autoscaling, streaming appends, topic publishing and subscribing, knobs, animation and PNG/SVG export. It finds or launches `spectra-backend` like the Python package. See `rust/README.md`.
- Plot style presets ("default", "paper", "talk", "minimal", "dark-paper") via `Figure::apply_style`, `spectra::style::use`/`style::context`, Python `spectra.style.use()`/`with spectra.style.context()`, an Inspector Style picker and `style.<name>` commands; per-axes minor grid, minor ticks, tick direction and despine options; and an Export options dialog (`file.export_dialog`: format PNG/SVG/PDF, theme, size in px or inches + DPI, scale, transparent background, live preview) whose choices are saved in settings.
- Matplotlib-style mathtext in plot text (titles, axis labels, legend entries, annotations): `$\alpha_1 = 10^{-3}$ s` renders Greek letters, common symbols, function names and sub/superscripts (70% size, baseline-shifted, stacked as in `x_i^2`) on screen and in SVG/PDF export, and text measurement uses the same layout; `\$` is a literal dollar and strings with an odd number of `$` stay plain.
- 3D camera views: commands and shortcuts for front / back / left / right / top / bottom / isometric (Alt+1..7) and a perspective/orthographic toggle (Alt+0), plus a clickable view cube in the corner of every 3D axes; axis views switch to orthographic so ticks stay evenly spaced, and all camera moves are undoable. `Axes3D::equal_aspect()` ("axis equal", Inspector checkbox, saved in workspaces), and 3D scatter per-point colours (`ScatterSeries3D::color_values()` + `colormap()`, with colorbar) and sizes (`sizes()`).
- 3D depth cues and surface styling: 3D scatter points fade with depth by default (`ScatterSeries3D::depth_shade()`, also opt-in for `LineSeries3D`) and `Axes3D::fog()` fades every series; surfaces can draw edge lines over their faces (`show_edges()`, `edge_color()`) and project contour lines onto the box floor (`contour_projection()`, `contour_levels()`, like `surfc`); `Axes3D::light_mode(LightMode::Headlight)` lights from the camera and `light_angles()` sets the light by azimuth / elevation. Hovering a surface or mesh shows a data tip and the status bar reads the picked X / Y / Z over 3D axes; the Inspector shows surface / mesh properties (colormap, edges, contours, wireframe, material) instead of line / marker controls, 3D light mode / angles / fog, and counts 3D axes in the figure summary. Exported to SVG / PDF, saved in workspaces and settable from Python (`set_depth_shade`, `set_show_edges`, `set_contour_projection`, `set_light_mode`, `set_light_angles`, `set_fog`; `surf(edges=, contours=)`, `scatter3(depthshade=)`).
- 3D wireframe meshes and spike lines: `MeshSeries::wireframe(true)` now draws the mesh as its unique triangle edges (depth-tested lines, also in SVG/PDF export and the legend swatch) instead of filled faces, and hover picking follows the edges so points seen through a face stay hoverable; hovering a point on a 3D series draws dashed Plotly-style spike lines to the three back panes of the box (View > 3D Spike Lines, `view.toggle_spikes_3d`, 3D axes context menu; on by default, saved in workspaces and figure files).
- Shareable layout files: File > Save Layout / Open Layout / Recent Layouts and `spectra --layout FILE` save a dashboard with data-binding URIs (`topic://`, `csv://`, reserved `ulog://`) instead of data, and re-resolve them on open (pending topic subscriptions, CSV lookup, Data Bindings window to pick replacements).
- Log browser: open PX4 ULog (`.ulg`) and MCAP (`.mcap`, JSON and ROS 2 CDR messages, no ROS install needed) files in the main `spectra` app by drag-and-drop or File > Open Log..., search their fields in a tree and drag a field onto a plot (double-precision timestamps). New `LogReader`/`LogReaderRegistry` in `src/io/logs/`; the ULog parser moved there from the PX4 adapter. `SPECTRA_USE_MCAP` (default ON) fetches foxglove/mcap.
- Python: `sp.bar`/`barh`, `sp.hist`, `sp.stem` and new `sp.fill_between` draw the native C++ bar, histogram, stem and band series over IPC; `sp.savefig(path, width=, height=)` / `Figure.savefig` render PNG or SVG offscreen in the backend (new `REQ_EXPORT_FIGURE`); `sp.xscale`/`yscale`, `semilogx`/`semilogy`/`loglog`, date-time x axes switched on automatically for datetime x data; and a `spectra.pyplot` matplotlib-compatibility module.
- Topic bridges: `spectra-backend --udp-bridge [HOST:]PORT` (or `SPECTRA_UDP_BRIDGE`) publishes UDP JSON / CSV datagrams as topics, one topic per numeric field (`udp/imu/accel/x`); plugin data sources are published as topics `<source>/<label>` and can be started and stopped from the Topics panel.
- Python: `sp.errorbar(x, y, yerr=, xerr=, fmt=, capsize=)` with scalar, per-point or (lower, upper) errors.
- Python: `sp.plot(df)` draws one line per numeric DataFrame column against its index; a pandas Series plots against its index with its `name` as the label. Datetime/timedelta data (NumPy, pandas, `datetime`) converts to epoch seconds, and any `__array__` object (xarray, CPU tensors) is accepted.
- Image, heatmap and contour plots for 2D axes: `imshow`, `heatmap`, `contour` and `contourf` (GPU colormap lookup, nearest or bilinear sampling, cell value labels, colorbars and SVG export).
- Interactive Jupyter widget: `EmbedSurface` shows as a live, pannable, zoomable canvas in JupyterLab, Notebook 7, VS Code and Colab (`spectra.notebook`, `pip install "spectra-plot[notebook]"`); Linux wheels now bundle `libspectra_embed`.
- `SPECTRA_CONFIG_DIR` overrides the per-user config directory, and `XDG_CONFIG_HOME` is honoured on Linux/macOS, for settings, keybindings, workspaces, autosave, plugins and the default theme.
- Truncated dense legends scroll with the mouse wheel in interactive windows.
- QA: framebuffer contrast tests for plots (4 themes, 1x/2x, simulated colour-vision deficiency) and text-contrast checks in the design review; `--repeat` soak mode with an RSS/heap slope gate (`qa_soak` ctest).
- Date-time axes (`xaxis_datetime(true)`), named category bars (`bar(names, heights)`) and an
  outside-right legend position (`LegendPosition::OutsideRight`).
- `append(double, double)` and `erase_before/after(double)` for full-precision streaming.
- `save_png`/`save_svg` overloads taking `ExportOptions{width, height, theme}`.
- Vector PDF export (`save_pdf`, `PdfExporter`, File > Export PDF): the SVG drawing as PDF 1.4 with an embedded Inter subset (selectable text), one page per figure.
- 3D axes page in the inspector; UI scale setting (75–200%); PX4 Open Recent; File > Exit.
- Text annotations in the multi-process window, Python, workspace files and the C FFI.
- fontconfig font fallback, glyphs above U+FFFF in the UI, monochrome emoji.
- WebGPU ScatterColormap and Heatmap pipelines; Qt and wasm CI jobs.
- `CONTRIBUTING.md`, `CODE_OF_CONDUCT.md`, `CITATION.cff`, this changelog, pull-request and
  issue templates.
- `examples/README.md` and `python/examples/README.md` indexing every example.
- Doxygen `///` documentation for the main public headers (`figure.hpp`, `axes.hpp`,
  `series.hpp`, `app.hpp`, `easy.hpp`).
- `ScaleType::Sqrt` is a real (signed) square-root scale with sqrt-aware ticks.
- SVG `textLength` on Inter text (`SvgStyle::fit_text_length`) and an opt-in embedded Inter
  subset (`SvgStyle::embed_font`); plugin series export to SVG through the optional plugin
  vector-export hook (plugin API 2.2).
- Crowded legends: "+N more" lists hidden entries on hover and opens a full legend on click;
  crowded `Best` legends move outside the plot.
- Design-review QA harness asserts every captured state; plateau-aware memory warnings.

### Changed

- Plot extras: step lines (`LineSeries::draw_style(DrawStyle::StepsPre | StepsMid | StepsPost)`, `Axes::step()` / `stairs()`, Python `drawstyle=` / `where=`, `sp.step()` / `sp.stairs()` and pyplot `step()` / `stairs()`, an Inspector "Draw Style" control); very dense lines are min/max (M4) decimated per pixel column automatically (same picture, picking still on the full data), with an opt-in `DenseLineMode::Density` (Python `dense="density"`) that draws every point translucently so overlaps show where the data is; text annotations take a background box (`bbox`), a glyph halo and a rotation (C++ API, Python `bbox=` / `halo=` / `rotation=`, SVG/PDF export, saved in workspaces).
- App polish: one Appearance screen in Settings (Tools > Appearance...) with live theme previews, palette swatch rows, a settings search box and SemiBold headings (Inter SemiBold, typography tokens); user themes and palettes load from `<config>/themes` and `<config>/palettes` and can be imported/exported from Settings (theme import now keeps its data palette); View > Color Vision Preview simulates protanopia/deuteranopia/tritanopia/achromatopsia on screen only; the nav rail groups tool modes on a tray, pins Settings/Help to the bottom and shows shortcut keys in every tooltip; View > Remove All Data Tips is undoable.
- Notebook and web polish: the Jupyter canvas renders at devicePixelRatio (`EmbedSurface.set_dpi_scale()` now lays the plot out in logical pixels, so it is sharp on Retina without shrinking the text), gets Home / Save PNG buttons, a cursor readout (new `EmbedSurface.cursor_data()` / `spectra_embed_get_cursor_data()`), drag-to-resize, a theme that follows the notebook (light by default instead of night) and re-renders when the plot changes from Python; the browser demo shows a poster and download progress while the wasm loads, keeps the poster with a message when WebGPU is missing, supports pinch zoom, shows both plots and is linked from the docs; new windows are scaled down to fit the screen's work area.
- Live, measure and legend interaction: every live axes gets a pill showing "Following" or "Paused · N s behind" (click or End resumes; a plain click no longer pauses a live plot) plus a status-bar Live pill; the Measure tool snaps to the nearest sample (ring indicator, Alt for a free point), measures in data space on log axes (with ×ratio and decades), reports Δx / Δy / slope with each axis' unit and only shows a distance when both axes share a unit; data tips can be dragged along their series, the selected tip steps with Left / Right, Shift+click selects a second tip for a Δx / Δy / slope readout, Esc deselects; hovering a legend entry fades the other series and double-click solos it (again: restore); the status-bar tool pill opens a tool chooser.
- Small UX fixes: the nav rail "Markers" button opens a data-tip list (go to / remove / clear all, undoable) instead of deleting every tip; "Toggle Dark/Light Theme" switches between the last-used dark and light themes (remembered in settings) and the command palette lists every theme and data palette; Python colours accept `C0`-`C9`, `tab:*`, short hex and CSS4 names and raise `ValueError` with a suggestion for unknown names; sequential palettes (viridis, monochrome) spread a few auto-coloured series across the ramp.
- Subplot spacing: `FigureStyle` margins now surround the whole grid and `subplot_hgap` / `subplot_vgap` (Inspector "H Gap" / "V Gap") separate the plots, and the new constrained layout (`FigureStyle::constrained_layout`, on by default, Inspector "Fit Labels", `Figure::tight_layout()`, pyplot `tight_layout()`) grows them from the measured tick labels, axis labels and titles so labels never overlap a neighbouring subplot or get clipped. New `Figure::share_x()` / `share_y()` (`ShareAxes::All|Row|Col`), `Axes::sharex()` / `sharey()` and pyplot / `sp.subplots(sharex=..., sharey=...)` link axis limits (pan/zoom one, all follow) and hide inner tick labels; `Figure::suptitle()` / `fig.suptitle()` / `plt.suptitle()` draws a title above the grid. All of it is drawn in PNG/SVG/PDF export and saved in workspaces and figure files.
- Axis text follows `AxisStyle`: `tick_size` (new), `label_size`, `title_size`, `tick_color` and `label_color` now change the drawn tick labels, axis labels and titles on screen and in PNG/SVG/PDF exports, margins grow to fit larger text, the Inspector edits them (with undo), and the UI scale setting also scales plot text, tick marks and margins. Unset colours (new default, alpha 0) and sizes (`tick_size` 0) follow the theme; the `title_size` default is now 18 px, the size titles were always drawn at.
- File menu: one save concept. Open... (Ctrl+O) opens .spectra workspaces, figures and layouts and data files (CSV/TSV, ULog, MCAP); Open Recent; Save (Ctrl+S) writes the whole window with its data to a .spectra workspace (Save As... is Ctrl+Shift+S); an Export submenu holds PNG (now Ctrl+E), SVG (Ctrl+Shift+E), PDF, the new CSV Data export and Layout. Dropping a .spectra file on the window opens it. Unsaved changes show a dot in the window title and on the tab, are autosaved to the config directory and offered back after a crash, and closing the window, quitting or closing a modified tab (Ctrl+W, the tab close button, middle click) asks Save / Don't Save / Cancel; Ctrl+W / Q / the close button on the last figure return to the start page instead of quitting. Save, export and open results (and failures) show as toasts in the bottom-right corner.
- Crosshair "compare at X" readout: with the crosshair on (C, or Shift+C / View > Compare at X), one compact tooltip lists every visible series of the hovered plot with its colour, name and value at the cursor X (interpolated, or the nearest sample via View > Compare: Nearest Sample; sorted by value or legend order) and marks each series' point; X-linked plots show the same X. Hover tooltips and data tips now also hit anywhere along a line segment, bars, histogram bins (range and count), image/heatmap cells (value), contour lines (level) and chunked series. Tooltips, data tips, crosshair labels and the status bar format date-time axes as dates and times, and the status bar shows X/Y with the digits the view resolves; its zoom pill only appears when zoomed (click to fit).
- Docked **Data** sidebar (View > Panels > Data, nav rail "Data", `panel.toggle_data` / Ctrl+B): open log files (ULog, MCAP), loaded CSV files, live topics and plugin data sources in one searchable tree with match counts and keyboard navigation (Up/Down/Left/Right, Enter to plot); plot a field by double-click, Enter, the "Plot" context-menu item or by dragging it onto a plot. The Log Browser and Topics windows stay available from each source's context menu.
- View navigation: every completed view change (drag pan, a wheel-zoom burst, box zoom, auto-fit / reset / home, arrow-key pan and +/- zoom, Inspector axis ranges) is one entry in a per-figure view history: Back / Forward with Alt+Left / Alt+Right, mouse buttons 4 / 5, View > Previous / Next View, the plot context menu and the command palette, and Ctrl+Z / Ctrl+Y undo / redo the same steps in order with other edits; linked axes move together. Shift+wheel zooms X only, Ctrl+wheel (or Alt) Y only, wheel or drag over the tick labels of one axis zooms / pans only that axis, horizontal wheel / trackpad swipes pan X, and a thin box-zoom band zooms one axis instead of being dropped (all in axis space on log / sqrt axes).
- The start page now offers New figure, Open file (CSV/TSV, ULog, MCAP, layouts), Open layout and Topics with their shortcuts, lists recent files and layouts, and hints that files can be dropped anywhere; empty axes show a "Drop a file here" hint (never in exports); `spectra data.csv flight.ulg` opens files given on the command line like a drop, unknown options print a warning, and dropped `.spectra` layouts open.
- Bars, histograms, box plots and violins now draw flat, nearly opaque fills (alpha 0.88) with a thin 1 px edge in a theme-aware shade of the fill instead of translucent gradients (opt back in with `gradient(true)`); new `fill_alpha()`, `edge_width()` and `edge_color()` setters (also in Python `bar`/`hist` and pyplot `alpha`/`edgecolor`/`linewidth`), box-plot medians in a contrasting ink, histogram bins separated by edges, and autoscale no longer pads below the baseline of bars, histograms, stems and bands filled to a constant (matplotlib-style sticky edges).
- Colormaps are one 256-entry lookup table per map generated from matplotlib, used by scatter, surfaces, imshow/heatmap, contours, the colorbar and SVG/PDF export, so a value gets the same colour everywhere (scatter viridis/coolwarm previously used a rough 3-stop ramp). New maps `Cividis`, `Turbo`, `Twilight`, `RdBu`, `PuOr`, `Hot`; reversed maps (`colormap_reversed(true)` or `"viridis_r"`), user maps (`Colormap::from_colors`), matplotlib names in `colormap("...")` and the Python embed API, and a Colormap picker with a Reversed toggle in the Inspector.
- 2D lines have round joins and round end caps (no V-notch at vertices), translucent lines are blended once where segments meet, and dash patterns stay continuous on lines of any length (the dash phase is computed once per vertex instead of from the previous 512 segments); dashes have round ends and dotted lines draw round dots, matched in SVG/PDF export.
- Several bar series on one axes are drawn side by side (grouped) instead of on top of each other; `Axes::bar_mode(BarMode::Grouped | Stacked | Overlay)` (Inspector "Bars" section, Python `bar(..., stacked=True)` / `Axes.set_bar_mode()`, matplotlib's `bottom=<array>` idiom) stacks them with negatives stacking downwards, or restores the old overlay; it is saved in workspaces and figure files and used by SVG/PDF export. A stack's origin is a sticky autoscale edge like a bar baseline.
- 3D surfaces map their colormap over the data z range (or `SurfaceSeries::colormap_range()` when set), so zooming or panning no longer recolours them, and `colormap_alpha()` now works; the colorbar and SVG/PDF export use the same range. 3D grid panes sit on the faces farthest from the camera and are depth-tested, and the new `Axes3D::box_style(BoxStyle::Back | Full | None)` (default Back) drops the box edges that crossed in front of the data.
- Transforms menu and Custom Formula dialog: a transform applies to the selected series, else to the visible series of the current (last clicked) plot instead of every plot; by default it adds a "<name> · <transform>" copy next to each source (dashed, same colour), with an "Overwrite current series" toggle (saved in settings) that renames the series instead; every apply is one undoable step (Ctrl+Z / Ctrl+Y), the view autoscales when the range changes a lot, and in overwrite mode a unit-changing transform (derivative, FFT, log) suffixes the y label when it covered the whole plot.
- Python in Jupyter: the Easy API and `spectra.pyplot` draw inline (each cell's figures render offscreen to PNG under it, `show()` no longer blocks the kernel, `Figure` has `_repr_png_`/`to_png()`), switchable with `sp.use_window()` / `sp.use_inline()` / `SPECTRA_DISPLAY`; format strings (`sp.plot(y, "r--o")`, `linestyle=`, `marker=`) now reach the window over IPC (new optional `line_style`/`marker_style` snapshot fields and diff ops); NumPy data is vectorised end to end (5M points: ~1 s instead of 7.6 s) and the IPC reply timeout grows with the payload, raising a friendly `spectra.TimeoutError` instead of a raw `ConnectionError`.
- The browser (WebGPU) demo fills its page, follows resizes and renders at the display's full resolution (devicePixelRatio), so it is no longer small and blurry on HiDPI screens. It also uses the theme's data palette like the native app.
- Dense legends at explicit inside positions are capped to 35% of the plot area (and half its height once summarised), folding the rest into "+N more".
- High Contrast grid is quieter (major alpha 0.26 → 0.20, minor 0.08 → 0.065); Night axis spine and several small UI labels have stronger contrast; theme transitions keep text readable on every frame.
- `default_theme.json` moves from `~/.spectra/` to the config directory; the old location is still read.
- README rewritten for newcomers: screenshots, comparison with other plotting tools, supported
  platforms and project status.
- Runtime-mode documentation now explains that the CMake option `SPECTRA_RUNTIME_MODE` only
  selects which binaries are built, while each app runs in-process unless `SPECTRA_SOCKET`
  (or `AppConfig::socket_path`) is set.
- Interactive UI check programs moved from `examples/` to `tests/manual/`.
- Maintainer-only documentation moved to `docs/dev/`.

### Removed

- Personal and generated files from the repository (vendored `.deb`, CTest output, local
  editor and Docker settings, unused icons).

### Fixed

- Topic subscriptions: an axes fed by a topic now follows its data. Only the backend sees topic samples, so it refits those axes after each publish (5% padding, 2D and 3D) until a client sets limits or the user scrolls the axes. The view used to stay at the 0..1 default.
- Stopping a backend animation (Python `BackendAnimator.stop()`) no longer hangs until the IPC timeout: the backend now handles `REQ_ANIM_STOP` and turns the window's live redraw off.
- Zoomed views of very dense lines drew no line once the view started past the first few thousand points (for example 300 s into a 1 kHz log of a 20 min flight): the draw range of an M4-decimated line was searched only among as many data points as it had decimated vertices. It is now searched over all of the line's points, in the main draw and in the selection highlight.
- Multiproc windows now show series colormaps: surfaces and colormapped scatters (2D/3D) carry their colormap (built-in, reversed or user `from_colors` table), value range and per-point values in the IPC snapshot, and Python can change them at runtime (`Series.set_colormap()`, `set_colormap_range()`, `surf(cmap=..., vmin=..., vmax=...)`; new `SET_SERIES_COLORMAP` diff). The window agent's state cache also keeps live-streaming FPS, so a rebuild no longer stops a live figure.
- WebGPU: every WGSL shader declared the per-series uniform with an `array<f32, 8>` dash pattern, which the WGSL uniform address space forbids (16-byte element stride), so naga and strict WebGPU implementations rejected the shaders. It is now `array<vec4<f32>, 2>` with the same bytes, and a unit test checks that no uniform array in an embedded WGSL shader has a stride below 16.
- Settings -> Appearance glass / transparency changes now survive a restart (inproc and multiproc windows): they are saved in `settings.json` for the theme they were set on (only when they differ from that theme's defaults) instead of the never-read `default_theme.json`, whose glass is migrated once. A startup theme now also gets its own glass defaults instead of Night's, and the in-process app restores the Toggle Dark/Light pair.
- Qt adapter on HiDPI screens (devicePixelRatio > 1): the figure and UI are laid out in device-independent pixels and drawn at framebuffer resolution, so text, toolbar and menus have the right size instead of the scale being applied twice; mouse positions map 1:1 (new `QtRuntime::map_to_layout()`, the demo no longer multiplies them by devicePixelRatio), and a devicePixelRatio change when the window moves to another monitor recreates the swapchain.
- Timeline: the playhead is now the animated figure's clock. Scrubbing or stepping backward while playing, scrubbing while stopped, loop mode / loop region and keyframe tracks while paused all reach the plot; pressing Play on a static plot no longer fades and thickens its lines (start-up figures no longer get demo "Opacity"/"Width"/"Size" keyframe tracks). In the multiproc runtime the window's timeline now drives the app's `on_frame` animation (new `SET_ANIM_PLAYBACK` IPC op).
- Golden image tests use a tight comparison budget (per-channel threshold 2, at most 0.05% of pixels and 5 per 16 px tile may differ, instead of 24 / 0.5% / 10%), print per-scene diff statistics, and accept per-test tolerances; 20 baselines that had silently gone stale (colormap LUT, round line joins/caps) were regenerated.
- Golden image tests resolve their baselines through an absolute path set by CMake, so `ctest` compares images instead of silently skipping every scene (ccache made `__FILE__` relative and ctest runs from `build/tests`); a missing baseline now fails unless `SPECTRA_GOLDEN_STRICT=0`. 22 stale 3D baselines were regenerated for the Back box style.
- Browser builds embed a DejaVu Sans symbol subset as the text fallback font, so symbols Inter lacks (for example ∇, ∮, ⇌) no longer render as boxes.
- The WebGPU backend prefers a UNORM surface format, matching the Vulkan swapchain, so theme colours are not gamma-shifted on native Dawn.
- The browser (WebGPU) demo no longer shows a blank canvas on browsers whose preferred canvas format is RGBA8Unorm (Chrome on Android, Linux and ChromeOS): pipelines are rebuilt whenever the swapchain format changes. The demo page now shows GPU errors, device loss, a missing adapter and wasm aborts as a red status with the error text, and only says "Running" after the first frame rendered without errors.
- Tool shortcuts work again (P pan, Z zoom, S select, M measure, new N annotate and I ROI) and the nav rail follows them and shows each key in its tooltip; Esc cancels the gesture in progress before closing the palette; middle-button pan and arrow/+/- keys pan log axes by ratios and move linked axes (one undo step); the mouse cursor shows the active tool over the plot.
- WebGPU windows, including the browser demo, now respond to the mouse and keyboard (pan, scroll zoom, box zoom, reset). Only Vulkan windows had input wired before.
- Embed / Python / Qt rendering: unchanged series are no longer re-uploaded every frame (render cost no longer grows with point count when data is static), offscreen pixel readback uses host-cached memory (much faster on NVIDIA/AMD), and the Windows `spectra_embed.dll` now exports its C API so `spectra.embed` can load it.
- Autoscaled axes no longer rescan every series on each `x_limits()`/`y_limits()` call; the data extent is cached until a series changes, is added or removed (large autoscaled plots were spending most of each frame rescanning data).
- Use-after-free when playing the demo animation after closing its figure; an ImGui window leaked per figure or split pane ever shown.
- PX4 viewer ignored dropped `.ulg` files; Parameters sort went stale after re-opening a changed log.
- Dropping several CSV files opened only the last; unparsable CSV failed silently.
- Plugin series created before their plugin loaded were never drawn.
- Python: epoch timestamps lost precision (sent as float32); `Axes.remove_series(i)` removed from the wrong subplot.
- Design review: zoom scenes now target the measured axes, and animated states wait for settled geometry.
- WebGPU/Emscripten build with current emsdk.
- Dear ImGui is fetched via git instead of a release archive.
- Stem series are included in autoscale; histograms ignore non-finite samples.
- IPC preserves non-socket paths.
- Broken links in the documentation site.
- Multi-process window: stats series, subplot placement, mixed 2D/3D series, zoom %, titles.
- Log axes: markers, tooltips, selection, annotations, pan and linked zoom use the log mapping.
- Series colours keep following the palette after save, paste and duplicate.
- 3D: lighting toggle, box size, shared ticks, title row. SVG: 3D shading, ShapeSeries3D,
  measured legend width.
- Many UI shell, contrast and Qt theming fixes (issues #102–#112).
- Shutdown with plugins loaded no longer crashes; retained plugin transforms and mixed-owner
  undo groups no longer outlive a disabled or unloaded plugin.
- Translucent 3D shapes, surfaces and meshes blend in correct back-to-front order.
- Early windowed PNG exports are no longer cropped after the first resize; the multi-process
  window exports PNG/SVG/clipboard requests.
- Settings and colour-picker swatches match the plotted ink colour.
- Timeline playback without an animation callback; detaching a figure to another window; ghost
  legends in split view.
- `make check-format` fails on violations and requires clang-format 18.

## [0.3.0] - 2026-07-20

### Added
- Glass-style UI theme with a redesigned shell: registry-driven menu bar, navigation rail with
  search, panel registry, status bar pills and a shared `AppShell` used by the main app, the
  ROS2 app and the PX4 app.
- Interactive reference lines, function plotting and parameter knobs in the Easy API.
- Scientific rendering additions (colormapped scatter, uncertainty bands) and indexed
  interaction.
- Plot annotations overlay; box-select and shortcuts in the animation curve editor.
- Graceful SIGINT/SIGTERM shutdown.
- ROS2 Jazzy support for bags and subscriptions; plot-first `spectra-ros` dock layout and
  reworked ROS2 UI.
- Docker Compose environment and an in-process Docker image.
- UI automation action log and MCP fuzzing tools.

### Fixed
- Data lifetime and bounds hardening for series, Eigen inputs and C API handles.
- GLFW bundled in the install tree and CMake targets exported for consumers.
- Rendering during Win32 window move/resize; swapchain format selection.
- Figure lifecycle and asynchronous clipboard capture.

## [0.2.7] - 2026-06-05

### Added
- 3D axis picking, aligned views and hover tooltips.
- Topic publisher IPC; frame recording for text rendering.
- Embed surface configuration and axes border control.

### Fixed
- macOS/Windows portability (ResourceMonitor, `posix_spawn` environment, `MappedFile`).
- Sanitizer leaks and lavapipe golden-test flakes in CI.

## [0.2.6] - 2026-05-29

### Fixed
- Packaging: generated hicolor icons are installed, GLFW headers no longer land in the `.deb`,
  install export set fixed.
- Python wheel build dependencies and CI Python setup.

## [0.2.5] - 2026-05-25

### Added
- Docker publisher-first workflow for topics.
- `--idle-exit` flag for the backend daemon; `SPECTRA_SOCKET` honoured when auto-spawning.
- Neon default colour cycle for dark themes.

### Fixed
- Snap/GTK environment variables are sanitised before launching `xdg-open`.

## [0.2.4] - 2026-05-24

### Changed
- Performance: faster nearest-point hover scan, no RTTI in 3D series sorting, less CPU spin
  when limiting FPS.

### Fixed
- Topic publisher returns a disconnected publisher instead of `nullptr` when no daemon runs.

## [0.2.3] - 2026-05-19

### Added
- Optional SDL3 windowing backend.
- Copying figures to the clipboard; welcome-screen drop target that creates figures from topics.

## [0.2.2] - 2026-04-13

### Added
- Publish/subscribe topics with continuous auto-zoom for subscribed axes.
- WebGPU/WebAssembly backend with WGSL shaders (experimental, 2D).
- Plugin API expansion: overlays, exporters, data sources, custom series, manifests,
  crash isolation and lifecycle diagnostics.
- Data virtualisation for large datasets (`ChunkedLineSeries`, memory-mapped files, LOD cache).
- IPC protocol v2 based on FlatBuffers; ViewModel layer; thread-safe series.
- Accessibility: keyboard navigation, HTML table export and sonification.
- Middle-click tab closing, user-defined window/tab titles, custom ROS2 plot axes.

### Changed
- Library split into `spectra-core` (headless) and `spectra` (full GPU stack).
- Dear ImGui upgraded to 1.92.6.

## [0.2.1] - 2026-03-22

### Added
- Node graph panel layout and display modes.

### Fixed
- PyPI publishing switched to Trusted Publishing; sdist output path.

## [0.2.0] - 2026-03-21

### Added
- GPG-signed release artifacts and an APT repository for Ubuntu 22.04 / 24.04.
- 2D and 3D shape annotation series with a per-shape Easy API.
- Event-driven rendering and resource monitoring.
- `--version` and `--help` for the main binary.

## [0.1.2] - 2026-03-20

### Added
- PX4 ULog adapter: ULog reader, MAVLink bridge, plot manager and UI panels.
- Detachable panels with OS-level windows; "New Tab" for split panes.
- MCP-compatible automation server embedded in the app.
- Rectangle selection, derivative display and measurement tools; custom transform dialog.

### Fixed
- macOS 14 SDK compatibility (GLFW update).

## [0.1.1] - 2026-03-05

First tagged release.

### Added
- Vulkan 2D/3D plotting core with SDF lines and markers, MSDF text and MATLAB-style format
  strings.
- Easy API, Python package (`spectra-plot`), multi-window and multi-tab UI, animation timeline.
- Headless export to PNG, SVG, GIF and MP4.
- Qt adapter with multi-canvas support; C embedding API and shared library.
- Camera-relative rendering for deep zoom; statistical plots; CSV import.
- Packaging: `.deb`, `.rpm`, AppImage, macOS and Windows installers, man page and shell
  completions.

[Unreleased]: https://github.com/danlil240/Spectra/compare/v0.10.0...HEAD
[0.10.0]: https://github.com/danlil240/Spectra/compare/v0.9.2...v0.10.0
[0.9.2]: https://github.com/danlil240/Spectra/compare/v0.9.1...v0.9.2
[0.9.1]: https://github.com/danlil240/Spectra/compare/v0.9.0...v0.9.1
[0.9.0]: https://github.com/danlil240/Spectra/compare/v0.8.1...v0.9.0
[0.8.1]: https://github.com/danlil240/Spectra/compare/v0.8.0...v0.8.1
[0.8.0]: https://github.com/danlil240/Spectra/compare/v0.7.0...v0.8.0
[0.7.0]: https://github.com/danlil240/Spectra/compare/v0.6.0...v0.7.0
[0.6.0]: https://github.com/danlil240/Spectra/compare/v0.5.3...v0.6.0
[0.5.3]: https://github.com/danlil240/Spectra/compare/v0.5.2...v0.5.3
[0.5.2]: https://github.com/danlil240/Spectra/compare/v0.5.1...v0.5.2
[0.5.1]: https://github.com/danlil240/Spectra/compare/v0.5.0...v0.5.1
[0.5.0]: https://github.com/danlil240/Spectra/compare/v0.4.2...v0.5.0
[0.4.2]: https://github.com/danlil240/Spectra/compare/v0.4.1...v0.4.2
[0.4.1]: https://github.com/danlil240/Spectra/compare/v0.4.0...v0.4.1
[0.4.0]: https://github.com/danlil240/Spectra/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/danlil240/Spectra/compare/v0.2.7...v0.3.0
[0.2.7]: https://github.com/danlil240/Spectra/compare/v0.2.6...v0.2.7
[0.2.6]: https://github.com/danlil240/Spectra/compare/v0.2.5...v0.2.6
[0.2.5]: https://github.com/danlil240/Spectra/compare/v0.2.4...v0.2.5
[0.2.4]: https://github.com/danlil240/Spectra/compare/v0.2.3...v0.2.4
[0.2.3]: https://github.com/danlil240/Spectra/compare/v0.2.2...v0.2.3
[0.2.2]: https://github.com/danlil240/Spectra/compare/v0.2.1...v0.2.2
[0.2.1]: https://github.com/danlil240/Spectra/compare/v0.2.0...v0.2.1
[0.2.0]: https://github.com/danlil240/Spectra/compare/v0.1.2...v0.2.0
[0.1.2]: https://github.com/danlil240/Spectra/compare/v0.1.1...v0.1.2
[0.1.1]: https://github.com/danlil240/Spectra/releases/tag/v0.1.1
