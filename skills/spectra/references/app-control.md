# Driving a live Spectra window (MCP)

The `spectra` app, and any C++ program that opens Spectra windows itself, has a built-in MCP
server. Through it an agent can create figures, add data, run any of about 175 app commands,
use the mouse and keyboard, and take screenshots.

Windows opened by Python or Rust scripts belong to `spectra-window` and have no MCP server.
Control those from the script, and use `savefig` to look at them.

## Turn it on

It is off by default and gives full control of the app. Start your own instance when the user
asks you to drive Spectra. Do not switch it on inside the user's other programs without asking.

```bash
SPECTRA_AUTOMATION=1 SPECTRA_CAPTURE_DIR="$PWD/spectra-shots" spectra data.csv &   # files are optional
```

| Setting | Meaning |
|---|---|
| `SPECTRA_AUTOMATION=1` | Starts the server. In C++: `AppConfig{.enable_automation = true}` |
| `SPECTRA_MCP_PORT` | Port, default 8765. If it is taken, the next free one up to 8780 is used |
| `SPECTRA_MCP_BIND` | Address, default 127.0.0.1. Keep it local |
| `SPECTRA_CAPTURE_DIR` | Screenshots can only be written here. Default `$XDG_RUNTIME_DIR/spectra-captures` |

The app needs a display; on a server run it under `xvfb-run -a`. The MCP server works on Linux and
macOS, not on Windows.

## Call it

Use [scripts/spectra_mcp.py](../scripts/spectra_mcp.py) from this skill's folder. It needs only
Python 3, finds the running app, whatever its port, and signs in by itself:

```bash
python3 scripts/spectra_mcp.py                               # running apps: pid and URL
python3 scripts/spectra_mcp.py get_state
python3 scripts/spectra_mcp.py wait_frames '{"count": 10}'   # tool name, then arguments as JSON
python3 scripts/spectra_mcp.py --pid 1234 get_state          # when several apps run
```

The list is empty (`[]`) until the app has started: wait a few seconds and ask again.

For more than a few calls, import it:

```python
import sys
sys.path.insert(0, "/path/to/this/skill/scripts")
from spectra_mcp import call

fig = call("create_figure", width=1280, height=720)["figure_id"]
call("add_series", figure_id=fig, x=[0, 1, 2, 3], y=[0, 1, 4, 9], label="x^2")
call("execute_command", command_id="view.autofit")
call("wait_frames", count=10)
print(call("get_figure_info", figure_id=fig))
print(call("capture_screenshot", path="plot.png")["path"])   # open this file and look at it
```

Each start of the app makes a new access token, in a file that only the user can read. The script
handles it. Never open that file, print the token or put it in a command.

## Add it to Claude Code as an MCP server

Only when the user wants the Spectra tools in Claude Code itself; the script above needs no setup.
Start the app, take the URL from `python3 scripts/spectra_mcp.py`, and use the script's full path:

```bash
claude mcp add-json spectra '{"type": "http", "url": "http://127.0.0.1:8765/mcp",
  "headersHelper": "python3 /path/to/this/skill/scripts/spectra_mcp.py headers"}'
```

Claude Code runs `headers` each time it connects, so its settings hold no token. The tools appear in
the next session. After the app restarts, choose **Reconnect** in `/mcp`. The app must be running on
the same port, and the user must have trusted the project folder in Claude Code.

Other MCP clients need the same URL over streamable HTTP and the token as a bearer header. The user
sets that up: https://github.com/danlil240/Spectra/blob/main/SECURITY.md.

## Tools

| Tool | Arguments | Use |
|---|---|---|
| `ping` | | Check the connection |
| `get_state` | | Figures and their ids, active figure, theme, active tool, open panels, undo count |
| `get_figure_info` | `figure_id` | Axes limits (`axes` and `axes_3d`), and each series' label, type, visibility and point count |
| `create_figure` | `width`, `height` | New figure; returns `figure_id` |
| `switch_figure` | `figure_id` | Make a figure active |
| `add_series` | `figure_id`, `type`, `x`, `y`, `label`, `bins` | Add `line`, `scatter`, `bar` or `histogram` data. Histograms use `y`. Always goes to the first axes, so it cannot fill subplots: use a layout for that (see [data-and-live.md](data-and-live.md#write-a-spectra-file-from-a-script)). `x` and `y` need the same length, and `y` alone is plotted against 0, 1, 2, ... Without both it plots a sample sine of `n_points` |
| `list_commands` | | Every command id with its label, shortcut and enabled flag |
| `execute_command` | `command_id` | Run a command on the active figure |
| `list_menus` | | Menu entries and whether they are enabled |
| `capture_screenshot` | `path` | PNG of the active figure alone; answers with `path`, `width` and `height` when the file is written |
| `capture_window` | `path` | PNG of the whole window; answers the same way |
| `get_screenshot_base64` | | Whole window as base64 text. Large, so prefer the two above |
| `wait_frames` | `count` (1 to 600) | Have the app draw that many frames and wait for them. `"waited": false` means that the window is minimised and is not drawn |
| `pump_frames` | `count` (1 to 600) | The same; answers with the number of frames |
| `get_window_size`, `resize_window` | `width`, `height` | Window size in pixels |
| `mouse_move` | `x`, `y` | Move the pointer |
| `mouse_click`, `double_click` | `x`, `y`, `button`, `modifiers` | Button 0 left, 1 right, 2 middle |
| `mouse_drag` | `x1`, `y1`, `x2`, `y2`, `button`, `modifiers`, `steps` | Drag, in at most 1000 `steps` |
| `scroll` | `x`, `y`, `dx`, `dy` | Scroll at a point |
| `key_press` | `key`, `modifiers` | GLFW key code: letters are uppercase ASCII, 256 Escape, 257 Enter, 258 Tab, 261 Delete |
| `text_input` | `text` | Type into the focused field |
| `dismiss_ui_capture` | | Get unstuck from an open menu or a drag |
| `list_methods` | | Parameters of every method |
| `fuzz_step`, `fuzz_reset`, `list_fuzz_actions` | | Random QA input. Never use these on a user's work |

`modifiers` adds up: 1 Shift, 2 Ctrl, 4 Alt, 8 Super.

A call with a wrong argument changes nothing and says why. `tools/list` names the limits.

## How to work

1. Call `get_state` first. Figure ids come from there; do not assume 1.
2. Prefer `execute_command` over the mouse. Use the mouse only for what has no command.
3. After a change, call `wait_frames` (10 is enough), then check with `get_figure_info` or a
   screenshot. `{"executed": ...}` only means the command started; it may have shown a message
   such as "Select a line or scatter series first".
4. For the mouse, take `capture_window` and read positions from that image. Its pixels are the
   coordinates that the mouse tools use.
5. `edit.undo` reverts a mistake.

## Quitting, and work that was not saved

The app keeps a copy of unsaved changes, about 5 seconds after the last one.

- **"Restore unsaved changes …?"** at the start means that Spectra was killed, crashed or was stopped with
  unsaved changes. The box covers the window; when a file is opened at the same time it is a small notice
  instead. This may be the user's work: do not choose **Restore** or **Discard** for them. Press Escape
  (`key_press` 256): the box becomes a notice, the copy is kept, and you can go on. Tell the user about it.
- **Your own test plots** should not cause that question for the user. Give the app its own settings
  folder, which also starts it with default settings and no old question. Leave this out when the user will
  go on working in that window, because their own theme and recent files are missing there:

  ```bash
  SPECTRA_CONFIG_DIR="$(mktemp -d)" SPECTRA_AUTOMATION=1 spectra &
  ```

- **To quit** with changes to keep, run `file.save` first (next section), then `app.quit`. With unsaved
  changes `app.quit` asks "Save changes to … before closing?" and the app stays open until that is answered.

## Files and dialogs

Under automation the system file dialogs are replaced by a path box inside the window, which
an agent can fill in:

1. `execute_command` with `file.save`, `file.save_layout`, `file.open` or
   `data.export_html_table`, then `wait_frames`.
2. `key_press` key 65 with modifiers 2 (select all), then `text_input` with an absolute path.
3. `key_press` key 257 (Enter), `wait_frames`, and check that the file exists.

After the first save, `file.save` writes to the same file without asking.

- `file.export_png`, `file.export_svg`, `file.export_pdf`, `file.export_html` and `file.export_csv`
  first show an options dialog. Take a `capture_window`, click **Export...**, then fill in the path box. For a
  plain PNG, `capture_screenshot` is one call.
- Opening a CSV shows a column picker: take a `capture_window` and click **Plot N series**.
- Close leftover dialogs with their Cancel button; Escape does not close all of them.
- On 0.6.0 and older a value typed into **Add Horizontal/Vertical Line** through `text_input` is ignored
  and the default is used. Add the line with `add_series` and two points instead.

## Live data in the app

A topic published by any process shows up in the running app:

1. Start the publisher (see [data-and-live.md](data-and-live.md)).
2. Make sure a figure exists, with `create_figure`.
3. Run `panel.toggle_topics`, take a `capture_window`, and click **Plot** beside the topic.
4. `view.follow_live` returns to the newest data after a pan or zoom.

The curves of a CSV file that is still being written get its new rows after `data.follow_files`
(new in 0.9.1), which works on the files of the active figure and switches it off again.

## Commands

`list_commands` is the authority. These are the ones in 0.10.0, without the add-on commands.

| Area | Command ids |
|---|---|
| Files | `file.open`, `file.open_log`, `file.open_layout`, `file.load_figure`, `file.save`, `file.save_as`, `file.save_figure`, `file.save_layout`, `file.data_bindings` |
| Export | `file.export_dialog`, `file.export_again`, `file.export_png`, `file.export_svg`, `file.export_pdf`, `file.export_html`, `file.export_csv`, `file.copy_to_clipboard`, `data.copy_to_clipboard`, `data.export_html_table`, `tools.screenshot_window` |
| Older session state | `file.save_workspace`, `file.load_workspace` (window state only, no data: use `file.save`) |
| Figures | `figure.new`, `figure.close`, `figure.reopen_closed`, `figure.next_tab`, `figure.prev_tab`, `figure.tab_1` to `figure.tab_9`, `figure.move_to_window`, `figure.add_subplot_right`, `figure.add_subplot_below` |
| App | `app.new_window`, `app.close_window`, `app.quit`, `app.cancel`, `app.command_palette` |
| Panes | `view.split_right`, `view.split_down`, `view.close_split`, `view.reset_splits`, `view.equalize_splits`, `view.focus_next_pane`, `view.focus_prev_pane`, `view.arrange_grid`, `view.arrange_side_by_side`, `view.arrange_stacked` |
| View | `view.autofit` (active axes), `view.fit_y_visible` (y axes to the samples in view, linked subplots too), `view.keep_y_fitted` (toggle: the same after every zoom and pan), `view.reset` (all axes), `view.home`, `view.back`, `view.forward`, `view.zoom_in`, `view.zoom_out`, `view.pan_left`, `view.pan_right`, `view.pan_up`, `view.pan_down`, `view.page_up`, `view.page_down`, `view.follow_live`, `view.fullscreen` |
| Show or hide | `view.toggle_grid`, `view.toggle_legend`, `view.toggle_border`, `view.toggle_crosshair`, `view.toggle_spikes_3d` |
| Read values | `view.add_data_tip`, `view.tip_next_extremum`, `view.tip_prev_extremum`, `view.clear_data_tips`, `data.copy_data_tips` (as TSV, with dx and dy to the first tip), `data.export_data_tips` (CSV, asks for the file), `view.clear_cursors`, `view.zoom_to_cursors`, `view.toggle_compare_at_x`, `view.compare_toggle_nearest`, `view.compare_toggle_sort`, `table.go_to` (opens the Data Table and puts the keyboard into its field for a time) |
| 3D | `view.3d_front`, `view.3d_back`, `view.3d_left`, `view.3d_right`, `view.3d_top`, `view.3d_bottom`, `view.3d_iso`, `view.3d_toggle_projection`, `view.3d_equal_aspect` |
| Axes | `axes.edit_properties`, `axes.toggle_x_log`, `axes.toggle_y_log`, `axes.toggle_x_datetime`, `axes.time_zone_local`, `axes.time_zone_utc`, `axes.time_zone_data` (times as in the data), `axes.link_x`, `axes.link_y`, `axes.link_z`, `axes.link_all`, `axes.link_x_all_figures`, `axes.unlink_all` |
| Plot | `plot.as_line`, `plot.as_scatter`, `plot.as_bar`, `plot.as_histogram`, `plot.as_states` (a coloured band per value; text columns of a CSV always are), `plot.function`, `plot.hline`, `plot.vline`, `plot.hline_zero`, `plot.vline_zero` |
| Series | `series.cycle_selection`, `series.cycle_selection_back`, `series.deselect`, `series.edit_style`, `series.limits` (opens the Limits window), `series.shift_in_time` (opens the Shift in Time window), `series.copy`, `series.cut`, `series.paste`, `series.delete` |
| Analysis | `data.statistics`, `data.fit` (opens the Fit window), `data.show_spectrum`, `data.show_spectrogram`, `data.spectrum_options`, `data.refresh_spectrum` |
| Events | `events.find` (Ctrl+F, opens the Events window with the condition field in focus: type `current_a > 8` with `text_input`), `events.next`, `events.previous`, `events.marked`, `events.keep_range` (names the range of the ROI or the cursors) |
| Mouse tools | `tool.pan`, `tool.box_zoom`, `tool.select`, `tool.measure`, `tool.cursors`, `tool.annotate`, `tool.roi` |
| Look | `theme.night`, `theme.dark`, `theme.light`, `theme.high_contrast`, `theme.toggle`, `style.default`, `style.paper`, `style.talk`, `style.minimal`, `style.dark-paper` |
| Palettes | `palette.default`, `palette.colorblind`, `palette.ibm`, `palette.wong`, `palette.tol_bright`, `palette.tol_muted`, `palette.viridis`, `palette.monochrome` |
| Accessibility | `accessibility.copy_summary`, `accessibility.sonify_series` (WAV), `view.cvd.none`, `view.cvd.protanopia`, `view.cvd.deuteranopia`, `view.cvd.tritanopia`, `view.cvd.achromatopsia`, `view.ui_scale_increase`, `view.ui_scale_decrease`, `view.ui_scale_reset` |
| Panels | `panel.toggle_data`, `panel.toggle_data_editor`, `panel.toggle_inspector`, `panel.toggle_topics`, `panel.toggle_logs`, `panel.toggle_table`, `panel.toggle_timeline`, `panel.toggle_plugins`, `panel.toggle_nav_rail`, `panel.open_settings`, `panel.open_appearance`, `panel.reset_layout` (usual panels, places and sizes) |
| Animation | `anim.toggle_play`, `anim.stop`, `anim.step_back`, `anim.step_forward`, `anim.go_to_start`, `anim.go_to_end` |
| Edit and help | `edit.undo`, `edit.redo`, `help.shortcuts`, `help.show`, `help.check_updates`, `help.about` |

`series.*`, `plot.as_*` and the spectrum commands act on the selected series, so run
`series.cycle_selection` first. Every entry of the **Transforms** menu is a command too, such as
`transform.derivative` or `transform.detrend`. Those that ask for numbers open a window: `transform.scale`,
`transform.offset`, and the filters `transform.moving_average`, `transform.median`, `transform.gaussian`,
`transform.exponential`, `transform.low_pass`, `transform.high_pass` and `transform.band_stop`.
