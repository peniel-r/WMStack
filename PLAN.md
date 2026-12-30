# WMStack Roadmap

Everything on this list is implemented. Sections 1–9 keep the original reason and design sketch of each feature, so they describe WMStack as it was before; where the result differs, a note says so. The [README](README.md) describes how WMStack works now.

| # | Feature | Effort | Depends on |
| --- | --- | --- | --- |
| 1 | [Watch the config file and reload automatically (implemented)](#1-watch-the-config-file-and-reload-automatically) | — | — |
| 2 | [Float / fullscreen toggle (implemented)](#2-float--fullscreen-toggle) | — | — |
| 3 | [Move windows across monitors (implemented)](#3-move-windows-across-monitors) | — | — |
| 4 | [Remember layouts per monitor (implemented)](#4-remember-layouts-per-monitor) | — | — |
| 5 | [Auto-tile new windows and per-app rules (implemented)](#5-auto-tile-new-windows-and-per-app-rules) | — | — |
| 6 | [Stack indicator (implemented)](#6-stack-indicator) | — | — |
| 7 | [Resize zones from the keyboard (implemented)](#7-resize-zones-from-the-keyboard) | — | — |
| 8 | [Command line and IPC (implemented)](#8-command-line-and-ipc) | — | — |
| 9 | [Virtual desktop awareness (implemented)](#9-virtual-desktop-awareness) | — | — |
| 10 | [Motion (implemented)](#10-motion) | — | — |
| 11 | [Mouse and stacks (implemented)](#11-mouse-and-stacks) | — | — |
| 12 | [Pickers, tray and layout editor (implemented)](#12-pickers-tray-and-layout-editor) | — | — |
| 13 | [Responsiveness and diagnostics (implemented)](#13-responsiveness-and-diagnostics) | — | — |

---

## 1. Watch the config file and reload automatically

**Why:** Today you have to choose **Reload Config** from the tray menu after every edit.

**Design**
- Watch the folder that contains the active config (`config_get_path()`) with `ReadDirectoryChangesW` (`FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME`) on a worker thread, or with `FindFirstChangeNotificationW` plus a wait in the message loop (`MsgWaitForMultipleObjects`).
- Editors often save in several steps (write a temp file, then rename), so wait about 300 ms after the last change before reloading. Post a message to the tray window and call `reload_config_live()` on the main thread. Zone state must never be touched from the worker thread.
- If the reload fails, keep the current config (this already happens) and show a notification only once per failure, not on every save.
- New option: `[general] watch_config = true`.

**Done when:** saving `wmstack.toml` applies the change within about a second, a file with a syntax error leaves the running config unchanged and shows one notification, and the watcher stops cleanly on exit.

---

## 2. Float / fullscreen toggle

**Why:** You sometimes need to take a window out of tiling for a moment, for a video or a large dialog, without adding a permanent exclusion.

**Design**
- New actions: `toggle_float` (default `Win+Alt+F`) and `toggle_fullscreen` (default `Win+Alt+Enter`). Add them to `HotkeyAction`, `g_keybinding_map` and the defaults. The `static_assert`s will catch anything missed.
- `zones.c` keeps a small set of floating windows. `zones_is_manageable_window()` returns false for them, so drag, auto-arrange and auto-tile all skip them.
- Floating removes the window from its stack (`remove_window_from_all_zones_ex`) and restores the size and position it had before it was tiled. That requires storing the original `RECT` when a window first joins a stack.
- Fullscreen maximizes the window to the monitor's `rcMonitor`. Toggling again puts it back in its zone.
- Remove a window from the set when it's destroyed (`zones_on_window_destroyed`).

**Done when:** a floating window ignores every tiling action until it's toggled back, and toggling back returns it to the zone it left.

---

## 3. Move windows across monitors

**Implemented:** <kbd>Win</kbd>+arrows move through zones on the current monitor, then cross to a monitor in the requested direction. Zone selection (<kbd>Win</kbd>+<kbd>Alt</kbd>+arrows) uses the same navigation and focuses the destination's active window without moving windows. The destination is an opposite-edge zone in the closest row or column. With no monitor in that direction, both keep the existing wrap-around behavior. No configuration option is required.

---

## 4. Remember layouts per monitor

**Why:** Every monitor starts with `default_layout` after a restart, so layouts picked with <kbd>Win</kbd>+<kbd>Alt</kbd>+<kbd>L</kbd> are lost.

**Design**
- Save `{ device_name → layout name }` to `%APPDATA%\wmstack\state.toml` whenever `zones_set_layout()` changes a monitor's layout. Use the layout name, not its index, so the saved state survives custom layouts being reordered.
- Write it the same way as `hidden-windows.bin`: to a temp file, then `MoveFileExW`.
- When `enum_monitors_proc` allocates a slot, use the saved layout if there is one, otherwise `g_default_layout`.
- `MONITORINFOEXW.szDevice` (`\\.\DISPLAY1`) can change when cables are swapped. Look into the stable monitor ID from `EnumDisplayDevicesW(..., EDD_GET_DEVICE_INTERFACE_NAME)` as a better key.
- New option: `[general] remember_layouts = true`.

**Done when:** you set different layouts on two monitors, restart WMStack, and both layouts come back.

---

## 5. Auto-tile new windows and per-app rules

**Why:** Today only windows that already exist get arranged (`zones_arrange_existing_windows`). New windows open wherever the app puts them.

**Design**
- Add a WinEvent hook for `EVENT_OBJECT_SHOW`, and `EVENT_OBJECT_UNCLOAKED` for UWP apps, in `hooks.c`. Filter on `OBJID_WINDOW`/`CHILDID_SELF` and `zones_is_manageable_window()`.
- Many apps show a window before giving it its final size or title. Wait about 150 ms before placing it, with a timer per window (or one timer with a pending queue), and check again that the window is still manageable when the timer fires.
- Place the window using the first matching rule, otherwise the least-populated zone on the monitor the window opened on (reuse the logic in `zones_arrange_existing_windows`).
- Windows that WMStack itself shows (`stack_show`) also raise `EVENT_OBJECT_SHOW`. Ignore any window that is already in a stack (`zones_find_window`).
- Config:
  ```toml
  [general]
  auto_tile_new = true

  [[rules]]
  process = "Code.exe"      # match on any of process / class / title (case-insensitive)
  zone    = 1               # 1-based zone index, optional
  monitor = 2               # 1-based monitor index, optional
  layout  = "main_60_40"    # switch that monitor to this layout first, optional
  float   = false           # true = never tile (uses #2)
  ```
- Matching can reuse `get_window_process_basename()` and `wcs_icontains()` from the exclusion code.

**Done when:** opening a new window puts it in a zone without flicker, a rule sends a chosen app to its zone every time, and dialogs, popups and excluded apps stay untouched.

---

## 6. Stack indicator

**Differs from the sketch:** the styles are `"pill"` (default, on the left) and `"tabs"`. The indicator appears when a stack changes and then hides, unless `autohide = false` keeps it on the selected zone. Tabs can be clicked.

**Why:** Hidden windows are out of sight, out of mind: nothing tells you a zone holds five windows.

**Design**
- Draw a small layered, click-through badge (`WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW`) in a corner of each zone that holds more than one window, showing `active/count` (e.g. `2/5`). Use the same rendering approach as the selection border in `overlay.c`.
- Optional "tabs" style: a thin strip along the top of the zone with one segment per window and the active one highlighted, with app icons from `WM_GETICON` / `GCLP_HICONSM`.
- Update it wherever stacks change. All of those paths already call `overlay_update_selection_border()`, so add a single `overlay_update_stack_badges()` next to it.
- Register each badge with `zones_add_internal_window()` so it's never tiled. `MAX_INTERNAL_WINDOWS` (currently 8) must grow to at least `MAX_MONITORS × MAX_ZONES_PER_LAYOUT`, or use one badge window per monitor.
- Config:
  ```toml
  [stack_indicator]
  enabled  = true
  style    = "badge"   # "badge" | "tabs"
  position = "top-right"
  ```

**Done when:** zones with more than one window show an accurate count that updates on cycle, move, close and layout change; the badge never takes focus or clicks; and it hides while a fullscreen app is focused.

---

## 7. Resize zones from the keyboard

**Why:** Layouts are fixed fractions, so you can't make the main zone of `main_60_40` a little wider without editing TOML.

**Design**
- New actions: `grow_left/right/up/down` and `shrink_*` (defaults `Win+Alt+Shift+Arrows`, with `Ctrl` added for shrink), plus `reset_layout`.
- Resizing moves the shared edge between the selected zone and its neighbor in that direction by a step (`[general] resize_step = 0.05`). Every zone whose edge lies on that line moves with it, so the layout stays gap-free.
- Store per-monitor overrides of the zone rects in `MonitorZones`, separate from the `g_layouts` presets, so other monitors and the built-in presets stay unchanged. `reset_layout` clears the overrides.
- Keep zones at least about 10% wide or tall.
- Save the overrides together with #4.

**Done when:** resizing moves the edge, re-snaps the active window on both sides, survives a layout cycle (overrides are per layout), and `reset_layout` restores the preset.

---

## 8. Command line and IPC

**Why:** To control WMStack from scripts, AutoHotkey, Stream Deck or a status bar, and to let status bars show the current layout.

**Design**
- A named pipe server `\\.\pipe\wmstack-<session-id>`, readable only by the current user. Restrict it with a security descriptor that grants access only to the current user's SID.
- One JSON-line command per request, one JSON-line reply:
  ```text
  wmstack msg layout grid_2x2
  wmstack msg snap 3
  wmstack msg cycle next
  wmstack msg reload
  wmstack msg query            # {"monitors":[{"device":"\\\\.\\DISPLAY1","layout":"2x2 Grid","zones":[{"count":2,"active":"..."}]}]}
  ```
- When `wmstack.exe msg ...` finds a running instance (the single-instance mutex already exists), it connects as a client, prints the reply and exits.
- The pipe thread posts each command to the main thread (as with `WM_WMSTACK_HOTKEY`). All zone changes stay on the main thread.
- `subscribe` mode for status bars. **Implemented:** it sends the full `query` line on every change instead of separate events.

**Done when:** every keyboard action can also be triggered through `wmstack msg`, `query` returns valid JSON, and the pipe rejects other users.

---

## 9. Virtual desktop awareness

**Implemented:** `[general] virtual_desktops = true` is the default. Each Windows virtual desktop keeps its own monitor layouts, stacks, active stack windows and zone selection while WMStack runs. Switching desktops, including an empty desktop or a switch with the same foreground window, does not show, hide, focus or reposition another desktop's windows. Cloaked windows remain tracked rather than being treated as closed.

Task View window transfers and desktop deletion detach windows from their old stacks without moving them back. With `auto_arrange` enabled, transferred windows can join the destination's own layout; otherwise they remain floating. WMStack uses the public Windows virtual desktop API, not undocumented desktop-management interfaces. If the current desktop cannot be identified, managed actions pause until it can be identified again.

Set `virtual_desktops = false` for the shared-state behavior. Reloading a change to this option restores hidden windows without activation, clears stack memberships and resets layouts to the configured default. Desktop state is in-memory only and is not persisted across restarts. Explicit restore and exit restore hidden windows from every desktop without taking focus.

---

## 10. Motion

**Implemented:** windows, the selection border and the zone highlight move with spring animations paced by the Windows compositor. A window gets its final size at once and then only moves. `[general] animations` turns this off, and so does the Windows "Animation effects" setting.

---

## 11. Mouse and stacks

**Implemented:**
- Dragging an edge of a tiled window moves the split, using the same per-monitor overrides as #7.
- `[general] drag_without_modifier` decides what a plain drag does: `"snap_back"` (default), `"float"` or `"ignore"`.
- `[general] stacked_windows = "behind"` keeps inactive stack windows in Alt+Tab and on the taskbar. The default stays `"hidden"`, because windows behind the active one can show through transparent windows or around apps that refuse to fill their zone.
- New actions: `swap_left/right/up/down` and `last_window`. Grow and shrink repeat while the keys are held.

---

## 12. Pickers, tray and layout editor

**Implemented:**
- `stack_picker` lists the windows of the current stack.
- Clicking the tray icon opens a layout picker with thumbnails. The tray menu follows the dark theme.
- `edit_layout` opens an on-screen editor. It only ever appends a `[[layouts]]` entry to `wmstack.toml`, so comments and formatting in the rest of the file are kept.

---

## 13. Responsiveness and diagnostics

**Implemented:**
- The keyboard hook runs on its own thread.
- Window events and a registry notification for desktop switches replace the 80 ms poll. A check once per second remains as a fallback.
- The hidden-window journal is written in batches, but always before a window is hidden.
- A notification names unknown settings and unusable values in `wmstack.toml`.
- The IPC server accepts several clients and drops those that send nothing for 2 seconds.

---

## Testing still owed

These have not been tested by hand in the running app:

- [ ] **Recovery notification:** after WMStack was ended in Task Manager, the next start should say "Showed 1 window…". That the windows come back is tested (see below).
- [ ] **Start menu shortcut:** run `build.ps1 -Install`. A **WMStack** entry should appear in the Start menu, and `-NoShortcut` should skip it.
- [ ] **Hotkey failure notification:** bind a shortcut that another app has already registered and check that the notification names it.
- [ ] **Work-area refresh:** move or resize the taskbar, then drag a window with <kbd>Shift</kbd>. The zone overlay should match the new work area.
- [ ] **Motion:** move windows quickly and change direction midway. Nothing should jump or be left in the wrong place.
- [ ] **Edge and plain drags:** drag edges and title bars of everyday apps, including ones with a minimum size.
- [ ] **`stacked_windows = "behind"`:** switch to a stacked window with Alt+Tab and from the taskbar.
- [ ] **Pickers, tabs, tray and editor:** use them with the mouse and with the keyboard.
- [ ] **Administrator windows:** they should stay untiled, and the backup hotkeys should work while one has focus.

Tested automatically, with the real `wmstack.exe` on Windows 11:

- **Recovery** (`zig build test-recovery`): ended in Task Manager, crashed, and with an app that does not respond. Windows and Windows Snap come back.
- **Several monitors** (`zig build test-displays`): new windows, swapping, dragging, the layout editor and turning a monitor off and on, with monitors at 100% and 200%.

Not planned for now: testing on Windows 10, and CI. Releases are built and published locally with `build.ps1 -Release`.
