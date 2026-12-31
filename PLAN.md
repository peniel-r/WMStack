# WMStack Roadmap

Everything on this list is implemented. #14 is built for 0.6.0 and passes its automatic tests; the checks by hand are still owed, see its section and "Testing still owed". Sections 1–9 keep the original reason and design sketch of each feature, so they describe WMStack as it was before; where the result differs, a note says so. The [README](README.md) describes how WMStack works now.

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
| 14 | [Session restore (implemented, testing owed)](#14-session-restore) | — | #4, #9 |
| 15 | [Settings window (implemented)](#15-settings-window) | — | #1, #12 |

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

## 14. Session restore

**Why:** Only each monitor's layout and zone sizes survive a restart (#4, #7). Everything else is rebuilt from the Z-order: `zones_arrange_existing_windows()` drops windows into the least-populated zones, so stacks, the order inside them, the active window of each stack, the workspace each window was on, floating windows and the selected zone are lost every time WMStack quits, crashes, is updated with `build.ps1 -Install` or the user signs out. The README says so today: "The windows of a workspace are not remembered after WMStack quits".

**Two cases, in this order**

1. **WMStack restarts, the apps keep running** (quit, crash, kill, update). The windows still exist with the same handles. This is cheap, exact and covers most restarts. It is the 0.6.0 goal.
2. **The apps are gone too** (sign-out, reboot). Windows come back with new handles, minutes apart, if the app or Windows reopens them. WMStack can only guess which new window was which. Proposed as opt-in in 0.6.0 (see open questions). WMStack never starts apps itself.

**What is saved**

For each virtual desktop (`DesktopState`, keyed by its GUID), monitor (`monitor_id`, falling back to `device_name`, as `state.toml` does) and workspace:
- the layout name, and for dynamic layouts the zone rects (`Workspace.rects` already holds them for workspaces that are not shown)
- each zone's windows in stack order, and which one is active
- the focused window of the workspace, which workspace is shown and the selected zone

For each window: the handle, process ID and class (the journal's identity check, because Windows reuses handles), the process name (`zones_get_process_name()`), the AppUserModelID for UWP windows (all of them are `ApplicationFrameHost.exe`), and the title (see open questions). Plus its own state from `WindowState`: floating with its `original_rect`, a title bar chosen with `toggle_title_bar`, and `detached` with its last place, so a minimized window still goes back to its zone. Fullscreen, maximized and always on top are not restored: the first two belong to the app, the last is undone on quit on purpose.

**File**

- `%APPDATA%\wmstack\session.toml`, separate from `state.toml`, which keeps its format and its job. A `version = 1` line at the top; another version, or a file that does not parse, is ignored and the start falls back to today's behavior.
- Read with tomlc17, which already parses `wmstack.toml`, instead of a third hand-written parser. Written by hand like `state.toml`: temp file, then `MoveFileExW(..., MOVEFILE_WRITE_THROUGH)`.
- Written about 2 s after the last change (one timer, like the journal's `JOURNAL_DELAY_MS`), and always once on quit and on `WM_ENDSESSION` **before** `restore_all_windows()`, which shows every hidden window and empties the away list. After a crash or a kill the last timed write is what comes back.
- Capped at 1024 windows (`MAX_AWAY`). Windows that are excluded, elevated or not manageable are never written.

**Restoring, case 1**

- Runs once at start, after `zones_recover_orphaned_windows()` has shown last run's hidden windows. It has to come inside the first `zones_apply_config(&cfg, true)`: that call sets each monitor's layout through `zones_set_layout_ex()`, which arranges every untracked window at once. So for each monitor the session's layout is set first (it wins over `state.toml`), the session's windows are placed, and only then does `zones_arrange_existing_windows()` take the rest by Z-order as today.
- A saved window counts only if `IsWindow`, process ID and class still match. Its desktop must be the same GUID (`desktops_get_window_id()`); WMStack still never moves a window between desktops.
- Only the current desktop's state exists at start. The saved state of every other desktop waits, keyed by GUID, and is used when `zones_sync_virtual_desktop()` first switches to that desktop, before its windows are arranged.
- Windows of the shown workspace are placed with `zones_add_window()` in stack order, then `active_idx` is set and the rest hidden through the journal (journal on disk before any hide, as now). Windows of other workspaces become away windows (`put_away()`) and are hidden the same way.
- Dynamic layouts: the saved rects are used only if they still tile the work area (`tiles_*` checks); a saved window that is gone closes its zone the way a closed window does. If the rects do not fit, the windows join in saved order with `join_tiles()`.
- A layout that no longer exists, or a zone number past the layout's zones, falls back to the saved layout name lookup (`try_resolve_layout_by_name()`), then the default layout, then the last zone, as rules do now.
- A saved monitor that is not connected: its windows are arranged as today. Keeping them parked until it returns, as unplugging does now (`parked`), is left for later.
- Windows are placed at once, without motion: there is no "from" to show (DESIGN V-rules), and dozens of springs at login would break W5.
- One notification, only if something was restored and nothing else is shown: "Put 14 windows back where they were." It joins the existing order in `main.c` after config problems and recovery.

**Restoring, case 2 (if accepted)**

- Saved windows that did not match at start wait in a list of pending places for `restore_session_wait` seconds (proposed 120).
- `zones_on_window_shown()` asks that list before rules and auto-tile. A new window matches a pending one when process name and class (and AUMID, if any) are equal; the title picks among several (equal, then one containing the other), and saved order breaks ties. Each pending place is used once.
- The window then goes to that desktop, monitor, workspace and zone. If its saved workspace is not shown, it becomes an away window at once.
- When the wait ends, the list is dropped and everything works as today.

**Rules and other settings**

- A `float = true` rule always wins; a floating window from the session stays floating.
- Otherwise the session wins over a rule's `zone`, `monitor` and `layout` for windows it knows, because it is what the user last chose. (Open question.)
- With `virtual_desktops = false`, only the shared state is saved and the desktop GUID is not checked.
- `Restore All Windows` and quitting still restore every window as today. The session file is not changed by `Restore All Windows`, so the next start can still put them back.

**Config and IPC**

```toml
[general]
restore_session      = "running"  # "off" | "running" (case 1) | "reopened" (cases 1 and 2)
restore_session_wait = 120        # seconds to wait for reopened windows, case 2 only
```

- `wmstack msg session save` writes the file now, `wmstack msg session forget` deletes it. Both are for scripts and for the live test.
- README: the line about workspaces not being remembered changes; `session.toml` joins the files listed under troubleshooting, with how to delete it.

**Done when:** after quitting and starting WMStack again, every still-open window is on the same desktop, monitor, workspace, zone and stack position, with the same active windows and floats; the same holds after it was ended in Task Manager, from the last save; a missing window, monitor or layout never leaves a window hidden or a zone empty; and a damaged `session.toml` changes nothing but a fallback to today's behavior.

### Open questions

Chosen for now, each easy to change, until the questions below are answered:

- **1:** case 2 is in, but only with `restore_session = "reopened"`.
- **2:** the default is `"off"` (`config_set_defaults()` and the config template).
- **3:** titles and AUMIDs are written only with `"reopened"`.
- **4:** the session wins over a rule's `zone`, `monitor` and `layout`; `float = true` still wins. The check is `float_rule()` in `zones.c`.

1. **Reopened windows (case 2):** in 0.6.0 as opt-in, or later? It needs titles on disk and will sometimes guess wrong for apps with many alike windows (browsers, Explorer, terminals).
2. **Default:** `"running"` on by default, or `"off"` until it has been used for a while?
3. **Titles on disk:** window titles can hold document names or mail subjects. Save them only with `"reopened"`, and otherwise keep only handle, process ID, class and process name?
4. **Rules or session:** should a rule's `zone`/`monitor` win over where the user last put the window?

### Tests

Automatic, in the existing style:

- **`test-session`** (new, `tests/session.c`, includes `zones.c` like `tests/dynamic_layouts.c`, windows on a desktop that is never shown, its own `%APPDATA%`):
  - round trip: stacks, order, active window, floats with `original_rect`, toggled title bars, detached windows, selected zone, workspaces and their focused window
  - a window whose handle was reused (other process ID or class) is not restored
  - a removed or renamed layout, a zone number past the end, an unknown monitor and an unknown desktop all fall back without stranding a window hidden
  - dynamic layouts: saved rects restored; one saved window missing closes its zone; rects that no longer tile fall back to `join_tiles()` in order
  - windows of another workspace are journaled before they are hidden (the file shows them before `ShowWindow(SW_HIDE)` runs)
  - an empty, truncated, oversized or wrong-version `session.toml` is ignored
  - the saved state of a second desktop is used on the first switch to it, and not before
  - the save on quit happens before `restore_all_windows()`, so the file still has the workspaces
  - case 2 matching: process plus class plus title, two windows of one app with different titles, two alike windows by saved order, the AUMID of two UWP apps, and nothing matched after `restore_session_wait`
- **`test-recovery`** gains a step: after the kill, the next start shows the hidden windows **and** puts them back in their stacks.
- **`live_app session`** (new mode of `tests/live_app.c`, real `wmstack.exe`): build stacks on two workspaces, float one window, cycle a stack, quit with the quit action, start again and compare `wmstack msg query` before and after; then the same with `TerminateProcess`; with `"reopened"`, close the test windows, restart, reopen them and check their places, and check that a window opened after the wait is tiled as today.
- **`test-displays`** gains: restart with one monitor turned off; its windows are arranged on the others, none stays hidden.
- `zig build test-compile`, `test-desktops`, `test-features`, `test-events`, `test-dynamic` and `test-look` still pass.

By hand on Windows 11 (add to "Testing still owed" until done):

- [ ] Sign out and in, and restart the PC, with Windows' "restart apps" on: which windows come back, and where
- [ ] Apps with many alike windows: Chrome or Edge, Explorer, Windows Terminal, VS Code
- [ ] UWP windows: Settings, Calculator
- [ ] An administrator window stays untiled and is not written to the file
- [ ] Two virtual desktops: their GUIDs and windows after a restart of WMStack and after a reboot
- [ ] Monitors at 100%, 150% and 200%, and a different monitor arrangement than when saved
- [ ] The notification: light, dark and a contrast theme, as DESIGN.md asks
- [ ] Start time with about 50 windows: nothing animates and nothing flashes

---

## 15. Settings window

**Why:** Every option was only in `wmstack.toml`, so you had to know its name and look up its values.

- One window lists every key that `config.c` knows. The list is in `settings_table.h`, and `test-desktops` fails if a key or a shortcut is missing from it.
- `config_edit.c` replaces a single value in the text of the file and checks the result before writing it, so comments and order stay. A file with an error is never written to.
- Saving waits for the last click of a series (150 to 420 ms), because applying settings can move windows. The change is visible at once.
- WMStack compares a hash of the file, so the watcher does not apply a second time what Settings has just saved.
- The default layout only counts for monitors without a remembered one, so choosing a layout also switches the monitor the window is on.
- <kbd>Ctrl</kbd>+<kbd>,</kbd> would have been taken away from every other app, so the shortcut is <kbd>Win</kbd>+<kbd>Alt</kbd>+<kbd>,</kbd>.
- Without modal dialogs: while one is open, WMStack would miss shortcuts and commands. Removing something needs a second click instead.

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
- [ ] **Session restore (#14):** the checks by hand listed in section 14. The automatic ones (`zig build test-session`, `test-restart`, `test-recovery` and `test-displays`) pass on Windows 11.

Tested automatically, with the real `wmstack.exe` on Windows 11:

- **Recovery** (`zig build test-recovery`): ended in Task Manager, crashed, and with an app that does not respond. Windows and Windows Snap come back.
- **Several monitors** (`zig build test-displays`): new windows, swapping, dragging, the layout editor and turning a monitor off and on, with monitors at 100% and 200%.

Not planned for now: testing on Windows 10, and CI. Releases are built and published locally with `build.ps1 -Release`.
