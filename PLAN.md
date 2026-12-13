# WMStack Roadmap

This file lists planned features for WMStack, each with the reason for it, a design sketch based on the current code, and how to know it's done. The order is a suggestion: earlier items are small, carry little risk, or unlock later ones.

Effort: **S** about a day, **M** a few days, **L** a week or more.

| # | Feature | Effort | Depends on |
| --- | --- | --- | --- |
| 1 | [Watch the config file and reload automatically](#1-watch-the-config-file-and-reload-automatically) | S | — |
| 2 | [Float / fullscreen toggle](#2-float--fullscreen-toggle) | S | — |
| 3 | [Move windows across monitors](#3-move-windows-across-monitors) | S | — |
| 4 | [Remember layouts per monitor](#4-remember-layouts-per-monitor) | S | — |
| 5 | [Auto-tile new windows and per-app rules](#5-auto-tile-new-windows-and-per-app-rules) | M | 2 |
| 6 | [Stack indicator](#6-stack-indicator) | M | — |
| 7 | [Resize zones from the keyboard](#7-resize-zones-from-the-keyboard) | M | 4 |
| 8 | [Command line and IPC](#8-command-line-and-ipc) | M | — |
| 9 | [Virtual desktop awareness](#9-virtual-desktop-awareness) | L | — |
| 10 | [CI and release automation](#10-ci-and-release-automation) | S | — |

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

**Why:** `find_neighbor_zone()` wraps around to the opposite edge of the same monitor, so you can't move a window to another monitor from the keyboard.

**Design**
- When `zones_move_window_direction()` finds no zone in the requested direction, look for a monitor next to the current one (compare the `monitor_area` rects of connected monitors) and move the window to the nearest edge zone there (`find_edge_zone(mon, -dx, -dy)`).
- Keep the wrap-around as the fallback when there is no monitor in that direction.
- Apply the same rule to `zones_select_direction()` so zone selection also crosses monitors.
- New option: `[general] cross_monitor = true` (set it to `false` to keep today's behavior).

**Done when:** with two monitors side by side, <kbd>Win</kbd>+<kbd>→</kbd> from the right-most zone of the left monitor moves the window to the left-most zone of the right monitor at the right DPI, and a single-monitor setup still wraps around.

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
- Later: `subscribe` mode that sends events (layout changed, focus moved) for status bars.

**Done when:** every keyboard action can also be triggered through `wmstack msg`, `query` returns valid JSON, and the pipe rejects other users.

---

## 9. Virtual desktop awareness

**Why:** Windows on other virtual desktops are DWM-cloaked, so `zones_is_manageable_window()` rejects them. Today's stacks mix desktops or drop windows when you switch desktops.

**Design**
- Use the documented `IVirtualDesktopManager` (`IsWindowOnCurrentVirtualDesktop`, `GetWindowDesktopId`) to tag each stacked window with its desktop GUID.
- Keep separate `MonitorZones` state for each desktop and monitor. Detect desktop switches through `EVENT_SYSTEM_FOREGROUND` together with a check of the current desktop ID (there is no public "desktop switched" event).
- When the current desktop changes, swap in that desktop's stacks. Never show or hide windows that belong to another desktop.
- Pruning must not treat windows that are merely cloaked as dead. Keep `IsWindow` as the only test for a dead window, and use the cloak state only to decide whether a window is eligible.
- Risk: undocumented internal interfaces (`IVirtualDesktopManagerInternal`) change between Windows builds. Use only the public interface.

**Done when:** each desktop keeps its own stacks and layouts through switches, and no window from another desktop is ever shown, hidden or moved.

---

## 10. CI and release automation

**Why:** Releases are built by hand today, and nothing checks for compiler warnings on each push.

**Design**
- `.github/workflows/ci.yml` on pushes and pull requests: run `windows-latest`, install Zig 0.17.1 (pin the version, check the tarball's SHA), run `pwsh -File ./build.ps1 -Optimize Debug -Sanitize $true` and `-Optimize ReleaseFast`, and fail on any warning (add `-Werror` behind a `-Dstrict=true` option in `build.zig`).
- `.github/workflows/release.yml` on `v*` tags: run `build.ps1 -Release` and upload `dist\*.zip` and `*.sha256` to a GitHub Release with notes generated from the commit log.
- Check that the version in `build.zig.zon`, the hard-coded version in `build.zig` and the tag all match. Better still, make `build.zig` read the version from `build.zig.zon` so there's a single source of truth.

**Done when:** pull requests show a build check, and pushing a tag produces a release with the zip and its checksum without manual steps.

---

## Testing still owed from the latest fixes

These were built and compiled but not tested in the running app:

- [ ] **Recovering hidden windows:** put two windows in one zone, end `wmstack.exe` in Task Manager, start it again. The hidden window should reappear with a "Showed 1 window…" notification, and `%APPDATA%\wmstack\hidden-windows.bin` should be gone.
- [ ] **Start menu shortcut:** run `build.ps1 -Install`. A **WMStack** entry should appear in the Start menu, and `-NoShortcut` should skip it.
- [ ] **Hotkey failure notification:** bind a shortcut that another app has already registered and check that the notification names it.
- [ ] **Work-area refresh:** move or resize the taskbar, then drag a window with <kbd>Shift</kbd>. The zone overlay should match the new work area.
