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
export SPECTRA_MCP_TOKEN="$(openssl rand -hex 32)"
export SPECTRA_CAPTURE_DIR="$PWD/spectra-shots"     # screenshots can only be written here
SPECTRA_AUTOMATION=1 spectra data.csv &              # files are optional
```

| Setting | Meaning |
|---|---|
| `SPECTRA_AUTOMATION=1` | Starts the server. In C++: `AppConfig{.enable_automation = true}` |
| `SPECTRA_MCP_TOKEN` | Bearer token. If unset, a random one is made for each run |
| `SPECTRA_MCP_PORT` | Port, default 8765. If it is taken, the next free one up to 8780 is used |
| `SPECTRA_MCP_BIND` | Address, default 127.0.0.1. Keep it local |
| `SPECTRA_CAPTURE_DIR` | Screenshot folder. Default `$XDG_RUNTIME_DIR/spectra-captures` |

The app writes `spectra-mcp-<pid>.json` with the endpoint and token to `$XDG_RUNTIME_DIR` (or
the temp folder). Read it when you do not know the port or token. The app needs a display; on a
server run it under `xvfb-run -a`.

## Connect

In Claude Code:

```bash
claude mcp add --transport http spectra http://127.0.0.1:8765/mcp \
  --header "Authorization: Bearer $SPECTRA_MCP_TOKEN"
```

Other MCP clients need the same URL and header over streamable HTTP. A client that loads its
tools only at startup needs a restart after this. Without an MCP client, plain HTTP works:

```python
import itertools, json, os, urllib.request

URL = "http://127.0.0.1:8765/mcp"
ids = itertools.count(1)

def call(tool, **arguments):
    body = {"jsonrpc": "2.0", "id": next(ids), "method": "tools/call",
            "params": {"name": tool, "arguments": arguments}}
    request = urllib.request.Request(URL, json.dumps(body).encode(), {
        "Authorization": "Bearer " + os.environ["SPECTRA_MCP_TOKEN"],
        "Content-Type": "application/json"})          # both headers are required
    result = json.load(urllib.request.urlopen(request, timeout=30))["result"]
    if result.get("isError"):
        raise RuntimeError(result["content"][0]["text"])
    return result.get("structuredContent", {})

fig = call("create_figure", width=1280, height=720)["figure_id"]
call("add_series", figure_id=fig, x=[0, 1, 2, 3], y=[0, 1, 4, 9], label="x^2")
call("execute_command", command_id="view.autofit")
call("wait_frames", count=10)
print(call("get_figure_info", figure_id=fig))
print(call("capture_screenshot", path="plot.png")["path"])   # open this file and look at it
```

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

## Files and dialogs

Under automation the system file dialogs are replaced by a path box inside the window, which
an agent can fill in:

1. `execute_command` with `file.save`, `file.save_layout`, `file.open` or
   `data.export_html_table`, then `wait_frames`.
2. `key_press` key 65 with modifiers 2 (select all), then `text_input` with an absolute path.
3. `key_press` key 257 (Enter), `wait_frames`, and check that the file exists.

After the first save, `file.save` writes to the same file without asking.

- `file.export_png`, `file.export_svg`, `file.export_pdf` and `file.export_csv` first show an
  options dialog. Take a `capture_window`, click **Export...**, then fill in the path box. For a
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

## Commands

`list_commands` is the authority. These are the ones in 0.8.1, without the add-on commands.

| Area | Command ids |
|---|---|
| Files | `file.open`, `file.open_log`, `file.open_layout`, `file.load_figure`, `file.save`, `file.save_as`, `file.save_figure`, `file.save_layout`, `file.data_bindings` |
| Export | `file.export_dialog`, `file.export_again`, `file.export_png`, `file.export_svg`, `file.export_pdf`, `file.export_csv`, `file.copy_to_clipboard`, `data.copy_to_clipboard`, `data.export_html_table`, `tools.screenshot_window` |
| Older session state | `file.save_workspace`, `file.load_workspace` (window state only, no data: use `file.save`) |
| Figures | `figure.new`, `figure.close`, `figure.reopen_closed`, `figure.next_tab`, `figure.prev_tab`, `figure.tab_1` to `figure.tab_9`, `figure.move_to_window`, `figure.add_subplot_right`, `figure.add_subplot_below` |
| App | `app.new_window`, `app.close_window`, `app.quit`, `app.cancel`, `app.command_palette` |
| Panes | `view.split_right`, `view.split_down`, `view.close_split`, `view.reset_splits`, `view.equalize_splits`, `view.focus_next_pane`, `view.focus_prev_pane`, `view.arrange_grid`, `view.arrange_side_by_side`, `view.arrange_stacked` |
| View | `view.autofit` (active axes), `view.reset` (all axes), `view.home`, `view.back`, `view.forward`, `view.zoom_in`, `view.zoom_out`, `view.pan_left`, `view.pan_right`, `view.pan_up`, `view.pan_down`, `view.follow_live`, `view.fullscreen` |
| Show or hide | `view.toggle_grid`, `view.toggle_legend`, `view.toggle_border`, `view.toggle_crosshair`, `view.toggle_spikes_3d` |
| Read values | `view.add_data_tip`, `view.tip_next_extremum`, `view.tip_prev_extremum`, `view.clear_data_tips`, `view.toggle_compare_at_x`, `view.compare_toggle_nearest`, `view.compare_toggle_sort` |
| 3D | `view.3d_front`, `view.3d_back`, `view.3d_left`, `view.3d_right`, `view.3d_top`, `view.3d_bottom`, `view.3d_iso`, `view.3d_toggle_projection`, `view.3d_equal_aspect` |
| Axes | `axes.edit_properties`, `axes.toggle_x_log`, `axes.toggle_y_log`, `axes.toggle_x_datetime`, `axes.link_x`, `axes.link_y`, `axes.link_z`, `axes.link_all`, `axes.link_x_all_figures`, `axes.unlink_all` |
| Plot | `plot.as_line`, `plot.as_scatter`, `plot.as_bar`, `plot.as_histogram`, `plot.function`, `plot.hline`, `plot.vline`, `plot.hline_zero`, `plot.vline_zero` |
| Series | `series.cycle_selection`, `series.deselect`, `series.edit_style`, `series.copy`, `series.cut`, `series.paste`, `series.delete` |
| Analysis | `data.statistics`, `data.show_spectrum`, `data.show_spectrogram`, `data.spectrum_options`, `data.refresh_spectrum` |
| Mouse tools | `tool.pan`, `tool.box_zoom`, `tool.select`, `tool.measure`, `tool.annotate`, `tool.roi` |
| Look | `theme.night`, `theme.dark`, `theme.light`, `theme.high_contrast`, `theme.toggle`, `style.default`, `style.paper`, `style.talk`, `style.minimal`, `style.dark-paper` |
| Palettes | `palette.default`, `palette.colorblind`, `palette.ibm`, `palette.wong`, `palette.tol_bright`, `palette.tol_muted`, `palette.viridis`, `palette.monochrome` |
| Accessibility | `accessibility.copy_summary`, `accessibility.sonify_series` (WAV), `view.cvd.none`, `view.cvd.protanopia`, `view.cvd.deuteranopia`, `view.cvd.tritanopia`, `view.cvd.achromatopsia`, `view.ui_scale_increase`, `view.ui_scale_decrease`, `view.ui_scale_reset` |
| Panels | `panel.toggle_data`, `panel.toggle_data_editor`, `panel.toggle_inspector`, `panel.toggle_topics`, `panel.toggle_logs`, `panel.toggle_timeline`, `panel.toggle_plugins`, `panel.toggle_nav_rail`, `panel.open_settings`, `panel.open_appearance` |
| Animation | `anim.toggle_play`, `anim.stop`, `anim.step_back`, `anim.step_forward`, `anim.go_to_start`, `anim.go_to_end` |
| Edit and help | `edit.undo`, `edit.redo`, `help.shortcuts`, `help.show`, `help.about` |

`series.*`, `plot.as_*` and the spectrum commands act on the selected series, so run
`series.cycle_selection` first. Transforms (scale, offset, derivative, normalize and so on)
have no commands: use the **Transforms** menu with the mouse, or transform the data in code.
