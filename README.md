<div align="center">

# WMStack

**A lightweight, zone-based stacking window manager for Windows 10/11 that lives in your system tray.**

[![Platform](https://img.shields.io/badge/platform-Windows%2010%20%7C%2011-0078D6?logo=windows&logoColor=white)](#requirements)
[![Language](https://img.shields.io/badge/language-C23-A8B9CC?logo=c&logoColor=white)](src)
[![Build](https://img.shields.io/badge/build-Zig%200.17.1-F7A41D?logo=zig&logoColor=white)](build.zig)
[![Version](https://img.shields.io/badge/version-0.7.0-blue)](https://github.com/peniel-r/WMStack/releases)
[![License: MIT](https://img.shields.io/badge/license-MIT-green.svg)](LICENSE)

[Features](#features) •
[Installation](#installation) •
[Usage](#usage) •
[Configuration](#configuration) •
[Building](#building-from-source) •
[FAQ](#troubleshooting--faq)

</div>

---

WMStack splits each monitor into **zones** using a layout (50/50, three columns, 2×2 grid, or one you define yourself). Dynamic layouts make the zones for you, one for each window.
Every zone holds a **stack** of windows: one is shown and the rest stay hidden until you cycle to them.
Hold <kbd>Shift</kbd> while dragging a window to see the zones and drop it into one, or do everything from the keyboard.

It is a single native executable with no runtime dependencies. It runs from the system tray and is configured with one TOML file that you can reload while it runs.

## Features

- **Zone layouts per monitor**: seven built-in layouts and up to 11 custom layouts with up to 8 zones each.
- **Dynamic layouts**: Master-Stack and BSP make room for each window you open, and the others fill the space when it closes.
- **Window stacks**: each zone holds up to 32 windows. Cycle through them with <kbd>Win</kbd>+<kbd>PgUp</kbd> / <kbd>PgDn</kbd>.
- **Drag-to-zone overlay**: hold a modifier while dragging a window to see the zones on that monitor and drop the window into one.
- **Mouse resizing**: drag the edge of a tiled window and the neighboring zones follow.
- **Stack picker and tabs**: choose a stacked window from a list, or click its tab.
- **Layout editor**: split, merge and resize zones on screen and save the result as a new layout.
- **Alt+Tab-friendly stacks** (optional): keep stacked windows behind the active one instead of hiding them.
- **Keyboard driven**: move windows between zones and across monitors, select zones, snap to a zone by number and switch layouts. Every binding can be changed.
- **Multi-monitor and per-monitor DPI aware**: each monitor has its own layout. Windows on a monitor you unplug are shown again, and return to their stacks when you plug it back in.
- **Workspaces**: each monitor has nine, each with its own windows and layout. Switch one monitor and leave the others as they are.
- **Virtual desktop isolation**: each Windows virtual desktop keeps its own monitor layouts, stacks and zone selection while WMStack runs. Switch desktops without pulling other desktops' windows into view.
- **Selection border**: a click-through border around the selected zone, in your Windows accent color or any color you choose.
- **Spring animations**: windows, the border and the zone highlight glide to their place, in step with your display. Follows the Windows "Animation effects" setting.
- **Gaps and padding**: gaps between zones and padding at the screen edges, in pixels or as a percentage.
- **Auto-arrange**: on startup, layout change or config reload, existing windows are placed into zones.
- **Exclusions**: dialogs and popups are ignored automatically. You can also exclude windows by process name, window class or title.
- **Takes over Windows Snap** (optional): turns off Aero Snap and the Windows 11 Snap bar while WMStack runs and turns them back on when it exits.
- **Follows your windows**: minimizing a window or closing it to the tray reveals the next one in its stack; bringing it back returns it to its zone.
- **Safe exit**: hidden windows and Snap settings are restored on quit, crash, logoff or from the tray menu.
- **Session restore** (optional): after WMStack restarts, windows go back to their zones, stacks and workspaces.
- **Live reload**: saving `wmstack.toml` applies it right away. A notification names unknown settings and values that can't be used.
- **Start with Windows**: a tray menu option. No installer or service needed.

## Requirements

- Windows 10 or Windows 11 (x86_64)
- To build from source: [Zig 0.17.1](https://ziglang.org/download/) and PowerShell 7+

## Installation

### Prebuilt release

1. Download `wmstack-<version>-windows-x86_64.zip` from [Releases](https://github.com/peniel-r/WMStack/releases).
2. Optionally check it against the `.sha256` file:
   ```powershell
   (Get-FileHash .\wmstack-0.7.0-windows-x86_64.zip -Algorithm SHA256).Hash
   ```
3. Extract it anywhere and run `wmstack.exe`. A WMStack icon appears in the system tray.
   The zip also contains `wmstack.example.toml`, a fully commented config you can copy to `wmstack.toml`.
4. Optionally turn on **Start with Windows** from the tray menu.

### Build and install from source

```powershell
git clone https://github.com/peniel-r/WMStack.git
cd WMStack
pwsh -File ./build.ps1 -Install
```

This builds a release package, copies it to `%LOCALAPPDATA%\Programs\wmstack`, adds that folder to your user `PATH` and creates a **WMStack** Start menu shortcut. Use `-NoPath` or `-NoShortcut` to skip those steps, or `-InstallDir <path>` to install somewhere else.

## Usage

### Default keybindings

| Shortcut | Action |
| --- | --- |
| <kbd>Shift</kbd> + drag a window | Show the zone overlay on the cursor's monitor; drop to add the window to that zone's stack |
| <kbd>Win</kbd> + <kbd>←</kbd> <kbd>→</kbd> <kbd>↑</kbd> <kbd>↓</kbd> | Move the focused window to the neighboring zone; at an edge, cross to a monitor in that direction |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>←</kbd> <kbd>→</kbd> <kbd>↑</kbd> <kbd>↓</kbd> | Select a neighboring zone and focus its active window; at an edge, cross to a monitor in that direction |
| <kbd>Win</kbd> + <kbd>PgUp</kbd> / <kbd>PgDn</kbd> | Cycle through the windows stacked in the current zone |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>1</kbd> … <kbd>8</kbd> | Snap the focused window into zone 1–8 |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>L</kbd> | Switch to the next layout on the active monitor and re-snap its windows |
| Drag an edge of a tiled window | Resize its zone; the neighboring zones follow |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>S</kbd> | Choose a window of the current stack from a list |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>Backspace</kbd> | Go back to the previously focused tiled window |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>Ctrl</kbd> + <kbd>←</kbd> <kbd>→</kbd> <kbd>↑</kbd> <kbd>↓</kbd> | Swap the windows of the current zone with those of the neighboring zone |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>F</kbd> | Float the focused window, or tile it again |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>Enter</kbd> | Toggle fullscreen for the focused window |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>E</kbd> | Open the [layout editor](#layout-editor) |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>,</kbd> | Open or close [Settings](#settings) |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>Shift</kbd> + <kbd>←</kbd> <kbd>→</kbd> <kbd>↑</kbd> <kbd>↓</kbd> | Grow the selected zone's edge; hold to keep going |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>Ctrl</kbd> + <kbd>Shift</kbd> + <kbd>←</kbd> <kbd>→</kbd> <kbd>↑</kbd> <kbd>↓</kbd> | Shrink the selected zone's edge; hold to keep going |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>R</kbd> | Reset zone sizes on the active monitor to the layout preset |
| <kbd>Win</kbd> + <kbd>Alt</kbd> + <kbd>Q</kbd> | Restore all hidden windows and Windows Snap, then quit |

All of these can be changed in the [`[keybindings]`](#keybindings) section. Closing, minimizing and maximizing a window, keeping it on top, sending it to another monitor and everything about [workspaces](#workspaces) have no shortcut until you give them one there.

Window movement and zone selection enter the opposite edge zone on the destination monitor, keeping the closest row or column. If there is no monitor in that direction, they wrap on the current monitor as before. Selecting an empty zone leaves the focused window unchanged; selection never moves windows between stacks.

### Workspaces

Each monitor has nine workspaces of its own, and shows the first one until you switch. A workspace keeps its tiled and floating windows, its layout and the window that had the focus. Switching one monitor leaves the others alone.

Choose [shortcuts](#keybindings) for the ones you want to use, or switch with **Workspace (Active Monitor)** in the tray menu or `wmstackc workspace 2`. For example:

```toml
[keybindings]
workspace_1         = "Win+Alt+F1"
workspace_2         = "Win+Alt+F2"
send_to_workspace_1 = "Win+Shift+F1"
send_to_workspace_2 = "Win+Shift+F2"
last_workspace      = "Win+Alt+Home"
```

- `send_to_workspace_N` moves the focused window with its dialogs to another workspace of the same monitor, and stays where you are.
- `next_workspace` and `prev_workspace` skip empty workspaces. An empty one that you go to shows its zones for a moment.
- When an app brings one of its windows to the front, for example the browser when you click a link, WMStack shows the workspace of that window.
- Windows on a workspace that is not shown are hidden, also from the taskbar and <kbd>Alt</kbd>+<kbd>Tab</kbd>. **Restore All Windows** brings all of them to the current workspace, and so does quitting.
- Windows that WMStack does not manage, such as excluded apps and apps running as administrator, stay visible on every workspace. Minimized windows that are not tiled stay on the taskbar.
- Each Windows virtual desktop has its own workspaces. With `restore_session` they come back when WMStack starts again, windows included (see [Session restore](#session-restore)). Without it, the windows of a workspace are not remembered after WMStack quits, but its layout is, with `remember_layouts`.

### Windows virtual desktops

Virtual desktop isolation is enabled by default. Switch desktops with Task View or <kbd>Win</kbd>+<kbd>Ctrl</kbd>+<kbd>←</kbd> / <kbd>→</kbd>: WMStack keeps a separate set of layouts, window stacks and selected zones for each desktop. Returning to a desktop restores its state, including the active window in each stack. Without `restore_session`, these desktop states last only until WMStack exits. With it, each desktop gets its state back the first time you switch to it after WMStack starts again.

Normal tiling, cycling and selection act only on the current desktop. Windows hidden by Windows on another desktop remain tracked, and WMStack does not show, focus or reposition them during a desktop switch. Moving a window to another desktop in Task View detaches it from its old stack: with `auto_arrange = true` it can join the destination desktop's layout; otherwise it stays floating at its native position. Deleting a desktop likewise leaves Windows' reassignment in place rather than pulling those windows back into their old stacks.

Set `[general] virtual_desktops = false` to use one shared layout and stack state instead. Reloading after changing this option restores hidden windows without activating them, clears stack memberships and starts from the configured default layout. It does not migrate stacks between the two modes.

If Windows cannot report the current desktop, WMStack pauses managed window actions until it can identify the desktop again, preserving the saved desktop states. If the required Windows desktop service cannot initialize with isolation enabled, WMStack refuses to start rather than managing the wrong desktop. **Restore All Windows** and quitting intentionally restore hidden windows from every desktop without changing focus; Windows still controls which desktop is visible.

### Session restore

Set `[general] restore_session = "running"` and WMStack remembers where your windows are: their virtual desktop, monitor, workspace, zone and place in the stack, which window is in front of each stack, which windows float and which title bars you hid. When WMStack starts again while the apps are still open, after you quit it, it crashed, you ended it in Task Manager or you installed a new version, every window goes back where it was. Windows that WMStack does not know are then arranged as before.

- The places are in `%APPDATA%\wmstack\session.toml`, written a moment after something changes and once more when WMStack quits. After a crash, the last written state comes back.
- A window counts only if it is still the same one: the same handle, process and window class. Windows reuses handles, so a window of another app is never put in the wrong place.
- WMStack never moves a window to another virtual desktop. Other desktops get their places back the first time you switch to them.
- A monitor that is not connected, a layout that no longer exists or a zone that is past the end of a layout leaves no window hidden: the windows are arranged on what there is.
- What a window was last given wins over the `zone`, `monitor` and `layout` of a rule. A rule with `float = true` always wins.
- **Restore All Windows** in the tray menu does not change the file, so the next start can still put the windows back.

`restore_session = "reopened"` also waits for windows that apps open again after you sign out or restart the PC, for `restore_session_wait` seconds (120 by default). A window that opens goes to the place of a window of the same app and kind; the window title decides between several, then the order they were in. That is a guess, and it can be wrong for apps with many alike windows, such as browsers, Explorer or terminals. To be able to tell windows apart, this setting also saves window titles, which can contain document names or mail subjects. WMStack never starts apps itself.

`wmstack msg session save` writes the file right away. `wmstack msg session forget` deletes it, and nothing is written again until WMStack restarts or you save.

### Built-in layouts

| Config name | Display name | Zones |
| --- | --- | --- |
| `split_50_50` | 50/50 Split | Two equal columns |
| `columns_3` | 3-Column | Three equal columns |
| `main_60_40` | 60/40 Main + Stacked Side | A 60% main column and two stacked zones on the right |
| `grid_2x2` | 2x2 Grid | Four equal quadrants |
| `uniwindow` | Uniwindow | One padded full-screen zone |
| `master_stack` | Master-Stack | [Dynamic](#dynamic-layouts): one main window on the left, the others below each other on the right |
| `bsp` | BSP | [Dynamic](#dynamic-layouts): each new window takes half the space of the selected one |

### Dynamic layouts

In `master_stack` and `bsp` every window has a zone of its own. A new window gets one, and when a window closes, is minimized or leaves, the others fill its space. A window that comes back from being minimized or floating returns to its place.

- **Moving** a window with <kbd>Win</kbd>+arrow keys, or dropping it on another one, swaps the two. A window from another monitor, or a floating one, shares the space of the window you drop it on.
- **Stacking** still works: <kbd>Win</kbd>+<kbd>Alt</kbd>+<kbd>1</kbd> … <kbd>8</kbd> adds the window to the stack in that zone, and <kbd>Win</kbd>+arrow key takes it out again.
- **Minimum sizes** are respected. If there is no room for one more window, or there are 8 zones already, it waits in a stack and gets its own zone as soon as there is room.
- **Sizes** change as in other layouts, by dragging an edge or with the keyboard. Master-Stack remembers the width of the main window. In BSP, sizes last as long as the windows do, and <kbd>Win</kbd>+<kbd>Alt</kbd>+<kbd>R</kbd> makes all windows about the same size.
- The `zone` of a [rule](#configuration) is ignored in these layouts, because the zones depend on what is open.

### Layout editor

<kbd>Win</kbd>+<kbd>Alt</kbd>+<kbd>E</kbd> or **Edit Layout** in the tray menu opens the current monitor's zones for editing:

- Click a zone to split it left and right, or <kbd>Shift</kbd>+click to split it top and bottom.
- Drag a line to move it. Lines snap to halves, thirds and quarters.
- Right-click a zone to remove it. Its neighbors take over the space.
- A layout has at most 8 zones, each at least 10% of the screen wide and tall.
- <kbd>Enter</kbd> adds the result to `wmstack.toml` as a new layout and switches to it. <kbd>Esc</kbd> cancels.

### Settings

<kbd>Win</kbd>+<kbd>Alt</kbd>+<kbd>,</kbd> or **Settings** in the tray menu opens a window with everything that `wmstack.toml` can hold: layouts, windows, mouse, appearance, shortcuts, rules and exclusions.

- Every change is saved in `wmstack.toml` and applied at once, also with `watch_config = false`. Only the value itself is replaced, so your comments and the order of the file stay.
- Changes you make in the file show up in the open window. While the file has an error, Settings shows it and saves nothing.
- Choosing a layout makes it the default and switches the monitor that the window is on.
- To change a shortcut, click it and press the new keys. <kbd>Backspace</kbd> removes it, <kbd>Esc</kbd> keeps the old one.
- **Reset** appears next to settings that differ from the default.
- With the keyboard: arrow keys or <kbd>Tab</kbd> to move, <kbd>Enter</kbd> to change, <kbd>←</kbd> / <kbd>→</kbd> for numbers, <kbd>Delete</kbd> to reset or remove, <kbd>Ctrl</kbd>+<kbd>Tab</kbd> for the next page, <kbd>Esc</kbd> to close.

### Tray menu

Click the tray icon to pick a layout from thumbnails, or double-click it for the next layout. Right-click it for:

- **Layout (Active Monitor)**: choose or edit a layout for the monitor you are working on
- **Workspace (Active Monitor)**: switch that monitor to another workspace
- **Override Windows Snap**: turn native Snap suppression on or off, also in `wmstack.toml`
- **Start with Windows**: add or remove WMStack from `HKCU\...\Run`
- **Settings**: open the [Settings](#settings) window
- **Open Config** / **Reload Config**
- **Restore All Windows**: restore hidden windows from every desktop's stacks and workspaces without changing focus
- **Exit WMStack**

### Command-line options & IPC

```text
wmstack.exe [options]

  msg <cmd> [arg]       Send a command to the running instance over its named pipe
                        (layout <name>, layout_picker, edit_layout, settings, snap <1..8>,
                         select_zone [<monitor>:]<1..8>, stack_picker, cycle <prev|next|layout>,
                         move/select/swap/grow/shrink <left|right|up|down>, last,
                         reset, float, fullscreen, close, minimize, maximize, always_on_top, title_bar,
                         send_to_monitor [<monitor>|next|prev],
                         workspace [<monitor>:]<1..9|next|prev|last>, send_to_workspace <1..9>,
                         session <save|forget>, reload, quit, query, yasb, subscribe)
                        Add --window <id> to use another window than the focused one
  --config <path>       Load a specific wmstack.toml
  --keep-windows-snap   Do not disable native Windows Snap / Win+Arrows
  --version, -v         Print the version and exit
  --help,    -h         Print help (including the config path in use) and exit
```

`select_zone 2` selects a zone on the active monitor. Put a monitor in front to select one elsewhere: `primary`, `secondary`, its number or its device name, as in `select_zone secondary:2` or `select_zone \\.\DISPLAY2:2`. `workspace` works the same way: `workspace secondary:2`.

`snap`, `move`, `send_to_monitor`, `send_to_workspace`, `float`, `fullscreen`, `close`, `minimize`, `maximize`, `always_on_top` and `title_bar` act on the focused window, or on the one after `--window`, as in `snap 2 --window 132456`. IDs come from `query`. In your own JSON requests, write `"window": 132456`. The replies to `snap`, `move`, `send_to_monitor` and `send_to_workspace` say `"moved": true` or `false`, and every command that fails gives the reason in `error`, for example that the window is floating.

`query` prints the monitors, layouts and zones as one line of JSON, with the shown `workspace` of each monitor and the `workspaces` in use, and `windows` with every app window on the current virtual desktop, from top to bottom: `id`, `pid`, `process`, `title`, `monitor`, `workspace` (0 if it stays visible on all of them), `zone` (0 if it is not tiled) and whether it is `focused`, `hidden` in its stack or on another workspace, `floating`, `minimized`, `maximized`, `fullscreen` or `always_on_top`, and whether its title bar is hidden (`title_bar_hidden`). `yasb [active|primary|secondary|1..16]` prints a flat status-bar JSON payload (layout glyph, short layout name, monochrome zone strip, stack position, float/fullscreen mode and tooltips) and degrades gracefully when WMStack is offline. `subscribe` prints the same line as `query`, but without `windows`, right away and again whenever something changes, until you stop it. Up to 8 programs can subscribe at a time.

A companion console-subsystem client, `wmstackc.exe <cmd> [arg] [--window <id>]`, is built and installed next to `wmstack.exe` for status bars and scripts so background polling with `CREATE_NO_WINDOW` never triggers Windows' GUI app-starting cursor spinner.

Only one copy of WMStack runs at a time.

### YASB status bar skin (macOS monochrome)

[`integrations/yasb-macos`](integrations/yasb-macos/README.md) contains a macOS Sonoma/Sequoia-inspired monochrome status bar skin for [YASB Reborn](https://github.com/amnweb/yasb) (v2.1+) with Dark Glass, Light Frost and Notch-Black presets, live WMStack layout and zone/stack indicators, native picker triggers, and Virtual Desktop (Spaces) integration:

```powershell
pwsh -File ./integrations/yasb-macos/install.ps1               # Dark Glass (backs up ~/.config/yasb)
pwsh -File ./integrations/yasb-macos/install.ps1 -Theme Light  # Light Frost
```

## Configuration

WMStack looks for `wmstack.toml` in these places, in order:

1. The path given with `--config <path>`
2. The folder that contains `wmstack.exe`
3. `%APPDATA%\wmstack\wmstack.toml` (created with defaults on first run)
4. `%USERPROFILE%\.config\wmstack\wmstack.toml`

Saving the file applies it automatically. With `[general] watch_config = false`, choose **Reload Config** from the tray menu instead. The [Settings](#settings) window changes the same file. The fully commented reference is [`wmstack.toml`](wmstack.toml). The sections below cover each part.

<details>
<summary><b><code>[general]</code></b></summary>

```toml
[general]
default_layout        = "split_50_50"  # built-in name or a custom layout's `name`
override_windows_snap = true           # disable Aero Snap + Win+Arrows while running
auto_arrange          = true           # arrange existing windows on startup/layout change/reload
auto_tile_new         = true           # tile newly opened windows
watch_config          = true           # apply this file whenever it is saved
remember_layouts      = true           # keep each monitor's layout and zone sizes across restarts
restore_session       = "off"          # "off" | "running" | "reopened": put windows back after a restart
restore_session_wait  = 120            # 0..600 seconds to wait for reopened windows ("reopened" only)
virtual_desktops      = true           # separate layouts/stacks/selection per Windows desktop
animations            = true           # spring motion; also off when Windows' "Animation effects" are off
corner_radius         = "auto"         # border and overlay corners: "auto" (like Windows) or 0..32
uniwindow_padding_px  = 20             # 0..400, used when [spacing].edge_padding is "0px"
resize_step           = 0.05           # 0.01..0.25, keyboard zone resize step
drag_modifier         = "shift"        # "shift" | "ctrl" | "alt"
drag_without_modifier = "snap_back"    # "snap_back" | "float" | "ignore"
stacked_windows       = "hidden"       # "hidden" | "behind" the active window
hide_title_bars       = false          # hide the title bars of tiled windows
focus_follows_mouse   = false          # hovering a window focuses it and selects its zone
focus_follows_mouse_delay_ms = 150     # 0..2000, how long the mouse must rest on it
```

`drag_without_modifier` decides what happens to a tiled window that you drag without the modifier key: return to its zone, float where you dropped it (short drags still snap back), or stay there while remaining in its stack.

`stacked_windows = "behind"` leaves stacked windows open behind the active one, so they stay in <kbd>Alt</kbd>+<kbd>Tab</kbd> and on the taskbar. The catch: you can see them through a transparent window, or around an app that refuses to fill its zone.

`hide_title_bars = true` hides the title bars of tiled windows. A window gets its title bar back when it floats or is maximized, and when WMStack quits. A few things to know:

- A strip a few pixels high stays at the top. It belongs to the frame that gives the window its shadow, its rounded corners and edges you can drag.
- Apps that draw their own title bar, such as browsers, File Explorer and many newer apps, keep it.
- Without a title bar there are no buttons to click and nothing to drag the window by. Give `close_window`, `minimize_window` and `toggle_maximize` a [shortcut](#keybindings), and move windows with the keyboard.

To hide it only for some apps, or to keep it for some, use `hide_title_bar` in `[[rules]]`. `toggle_title_bar` changes it for one window until you close it or quit WMStack. **Restore All Windows** also brings title bars back, until the config is reloaded.

`virtual_desktops = true` (the default) keeps separate monitor layouts, stacks and zone selection for each desktop in memory while WMStack runs; `false` uses shared state. Switching this option with **Reload Config** restores hidden windows without activating them, clears stack memberships and resets layouts to `default_layout`. Explicit Task View transfers stay on their destination desktop: `auto_arrange` can place them in that desktop's layout; otherwise they remain floating.
</details>

<details>
<summary><b><code>[spacing]</code></b></summary>

```toml
[spacing]
zone_gap_px  = 8      # 0..200, gap between adjacent zones
edge_padding = "0px"  # "12px" / 12 (0..500) or "2%" (0..45%)
```
</details>

<details>
<summary><b><code>[selection_border]</code></b></summary>

```toml
[selection_border]
enabled      = true
autohide     = false     # true: show only after a focus change or WMStack action, then fade out
thickness_px = 2         # 1..16, scaled with the display
color        = "accent"  # "accent" / "system" or "#RRGGBB"
alpha        = 255       # 0..255
```
</details>

<details>
<summary><b><code>[stack_indicator]</code></b></summary>

```toml
[stack_indicator]
enabled  = true
autohide = true    # false: stay visible on the selected zone
style    = "pill"  # "pill" | "tabs" (click a tab to switch to its window)
position = "left"  # "left" | "right" | "top-left" | "top-right" | "bottom-left" | "bottom-right"
```

Tabs run along the top of the zone, or along the bottom with one of the bottom positions.
</details>

<details>
<summary><b><code>[[rules]]</code></b></summary>

Place or float windows by app. Each rule needs a `process`, `class` or `title`; the rest is optional. Up to 64 rules.

```toml
[[rules]]
process = "Code.exe"      # process / class / title, case-insensitive
zone    = 1               # 1-based zone number
monitor = 1               # 1-based monitor number
layout  = "main_60_40"    # switch that monitor to this layout first
                          # (dynamic layouts ignore `zone`)

[[rules]]
title = "Calculator"
float = true              # never tile

[[rules]]
class = "ConsoleWindowClass"   # classic console windows
hide_title_bar = true          # while tiled; false keeps it despite hide_title_bars = true
```

Rules apply to new windows and, with `auto_arrange`, to windows that are already open. Only new windows switch the `layout`. The first rule that matches a window decides where it goes, and the first one with `hide_title_bar` decides about its title bar.
</details>

<details id="keybindings">
<summary><b><code>[keybindings]</code></b></summary>

Format: `Modifier+...+Key`. Use `"none"` or `""` to remove a binding.

- **Modifiers:** `Win` (`Super`/`Meta`), `Alt`, `Ctrl` (`Control`), `Shift`
- **Keys:** `A`–`Z`, `0`–`9`, `F1`–`F24`, arrow keys, `PgUp`, `PgDn`, `Home`, `End`, `Insert`, `Delete`, `Space`, `Tab`, `Enter`, `Escape`, `Backspace` and the punctuation keys `` [ ] ; ' , . / \ - = ` ``

```toml
[keybindings]
move_left    = "Win+Left"
move_right   = "Win+Right"
move_up      = "Win+Up"
move_down    = "Win+Down"
select_left  = "Win+Alt+Left"
select_right = "Win+Alt+Right"
select_up    = "Win+Alt+Up"
select_down  = "Win+Alt+Down"
cycle_prev   = "Win+PgUp"
cycle_next   = "Win+PgDn"
cycle_layout = "Win+Alt+L"
snap_zone_1  = "Win+Alt+1"
snap_zone_2  = "Win+Alt+2"
snap_zone_3  = "Win+Alt+3"
snap_zone_4  = "Win+Alt+4"
snap_zone_5  = "Win+Alt+5"   # snap_zone_5..8 are for layouts with more than 4 zones
snap_zone_6  = "Win+Alt+6"
snap_zone_7  = "Win+Alt+7"
snap_zone_8  = "Win+Alt+8"
toggle_float      = "Win+Alt+F"
toggle_fullscreen = "Win+Alt+Enter"
grow_left    = "Win+Alt+Shift+Left"        # also grow_right, grow_up, grow_down
shrink_left  = "Win+Alt+Ctrl+Shift+Left"   # also shrink_right, shrink_up, shrink_down
reset_layout = "Win+Alt+R"
swap_left    = "Win+Alt+Ctrl+Left"         # also swap_right, swap_up, swap_down
last_window  = "Win+Alt+Backspace"
stack_picker = "Win+Alt+S"
edit_layout  = "Win+Alt+E"
settings     = "Win+Alt+,"
quit         = "Win+Alt+Q"

# No shortcut until you choose one
close_window         = "none"
minimize_window      = "none"
toggle_maximize      = "none"   # a tiled window goes back to its zone
toggle_always_on_top = "none"   # ends when WMStack quits
toggle_title_bar     = "none"   # of a tiled window
send_to_next_monitor = "none"   # to the emptiest zone there; floating windows keep their place and size
send_to_prev_monitor = "none"
workspace_1          = "none"   # up to workspace_9, on the active monitor
send_to_workspace_1  = "none"   # up to 9; sends the focused window without going there
next_workspace       = "none"   # the next one that has windows
prev_workspace       = "none"
last_workspace       = "none"   # back to the one before
```

If you give an action the default shortcut of another one, that other action loses it.

If a shortcut can't be registered as a backup hotkey because Windows or another app already uses it, WMStack shows a notification listing it, once per shortcut. The shortcut still works, except while an administrator window is focused. To see the notification again, delete `%APPDATA%\wmstack\shortcut-conflicts.txt`.
</details>

<details>
<summary><b><code>[exclusions]</code></b></summary>

```toml
[exclusions]
exclude_dialogs = true                              # #32770 dialogs, owned popups, tooltips, flyouts
processes = ["Taskmgr.exe", "SnippingTool.exe"]     # executable names, case-insensitive (max 64)
classes   = ["ApplicationFrameWindow"]              # Win32 class names, case-insensitive (max 64)
titles    = ["Picture-in-Picture"]                  # title substrings, case-insensitive (max 64)
```
</details>

<details>
<summary><b><code>[overlay]</code></b></summary>

```toml
[overlay]
flash_duration_ms = 850      # 100..5000, how long the layout preview shows after a layout switch
card_margin_px    = 7        # 0..64, card inset when [spacing] is 0
inactive_fill     = "#141A24"
inactive_alpha    = 108
inactive_border   = "#738AA8"
active_fill       = "accent"   # "accent" or "#RRGGBB"
active_alpha      = 158
active_border     = "accent"
```
</details>

### Custom layouts

Define up to **11** custom layouts with up to **8 zones** each. Coordinates are fractions of the monitor's work area (`0.0`–`1.0`). Custom layouts are added to the <kbd>Win</kbd>+<kbd>Alt</kbd>+<kbd>L</kbd> cycle and to the tray menu, and you can use their `name` as `default_layout`.

```toml
[[layouts]]
name = "Ultrawide Focus"
zones = [
  { x = 0.0,  y = 0.0, w = 0.25, h = 1.0 },
  { x = 0.25, y = 0.0, w = 0.50, h = 1.0 },
  { x = 0.75, y = 0.0, w = 0.25, h = 1.0 },
]
```

## Building from source

WMStack is written in C23 and built with Zig, which supplies the C compiler and the Windows SDK, so you do not need Visual Studio. The only third-party dependency is [tomlc17](https://github.com/cktan/tomlc17), which Zig downloads automatically.

```powershell
# Development build (output in .\zig-out\bin)
pwsh -File ./build.ps1                     # ReleaseFast by default
pwsh -File ./build.ps1 -Optimize Debug

# Build and run
pwsh -File ./run.ps1

# Release package: dist\wmstack-<ver>-windows-x86_64.zip + .sha256
pwsh -File ./build.ps1 -Release

# Use a specific Zig binary
pwsh -File ./build.ps1 -ZigPath C:\tools\zig\zig.exe
```

Or call Zig directly:

```powershell
zig build -Doptimize=ReleaseFast           # add -Dconsole=true for a console subsystem build
zig build run -- --config .\wmstack.toml
```

### Tests

```powershell
zig build test-compile    # compile every test without running it
zig build test-desktops   # config parsing, virtual desktops, moving between monitors
zig build test-features   # zone resizing and IPC
zig build test-events     # minimizing, hiding, maximizing and dragging another program's windows
zig build test-border     # selection border
zig build test-look       # springs, readable colors and the arithmetic of dynamic layouts; opens no windows
zig build test-dynamic    # dynamic layouts, with windows on a desktop that is never shown
zig build test-recovery   # kills and crashes the real wmstack.exe; its windows must come back
zig build test-displays   # moves windows between monitors and turns one off for a few seconds
zig build test-tiling     # dynamic layouts in the real wmstack.exe, with the mouse
```

Most tests open real windows and need the keyboard focus. Quit WMStack first, run them one at a time and leave the mouse and keyboard alone meanwhile. Checks that need a second monitor are skipped if there is only one.

### Project layout

```text
src/
├── main.c      Entry point, CLI parsing, message loop, hotkey dispatch, crash-safe restore
├── config.c/h  TOML loading, validation, defaults, keybinding parser
├── zones.c/h   Monitors, layouts, zone stacks, window placement and navigation
├── tiles.h     Arithmetic of dynamic layouts
├── desktops.c/h Windows virtual desktop identity and window ownership
├── hooks.c/h   WinEvent hooks (drag/focus/destroy), low-level keyboard hook, Snap override
├── overlay.c/h Drag overlay, layout flash, selection border, stack indicator
├── motion.c/h  Spring animation clock, gliding windows
├── style.h     Contrast themes and readable text colors
├── panel.c/h   Stack picker and layout picker
├── editor.c/h  Layout editor
├── settings.c/h Settings window
├── settings_table.h What the Settings window lists
├── icons.cpp/h Draws the SVG icons of the Settings window
├── config_edit.c/h Changes single values in wmstack.toml
├── ipc.c/h     Named-pipe commands from other processes
└── tray.c/h    Notification-area icon, menu, autostart, toast notifications
```

## How it works

- **Window events** (`SetWinEventHook`) report window move/resize start and end, focus changes, window destruction and cloak changes. WMStack uses them to track drags and keep stack membership consistent with Task View transfers. A registry notification reports desktop switches, also when the foreground window stays the same or the desktop is empty. A check once per second catches anything the events miss.
- A **low-level keyboard hook** catches your configured shortcuts before Explorer does, so <kbd>Win</kbd>+arrow keys reach WMStack instead of Windows Snap. It runs on its own thread, so typing never waits for WMStack to place windows. `RegisterHotKey` is registered as a backup for when an elevated window has focus.
- **Hidden stack windows** (unless `stacked_windows = "behind"`) are hidden with `ShowWindow(SW_HIDE)` and shown again when you cycle to them on their desktop, explicitly restore them or exit WMStack. Each hidden window is also recorded on disk (handle, process ID and window class), so the next run can show them if WMStack was killed. Recovery shows a window only if its process ID and class still match, because Windows reuses window handles.
- **Windows on other workspaces** are hidden and recorded in the same way. WMStack has workspaces of its own because Windows offers no public way to move the windows of other apps between virtual desktops.
- **Hidden title bars** (only with `hide_title_bars`, `hide_title_bar` or `toggle_title_bar`) are taken away by removing the `WS_CAPTION` style. The windows are recorded on disk in the same way, in `title-bars.bin`, so the next run can put the title bars back if WMStack was killed.
- **Virtual desktop ownership** uses the public Windows virtual desktop API; identifying the current desktop also reads Explorer's desktop ID from the registry, using the Windows 11 global or Windows 10 session value without modifying either. This follows the PowerToys approach and does not use undocumented COM interfaces. Layouts and stacks are kept separately in memory; managed windows are never moved between desktops by WMStack.
- **Monitor geometry** is cached and refreshed when the display or taskbar changes and when a drag starts, instead of on every 16 ms drag poll.
- **Placement** reads `DWMWA_EXTENDED_FRAME_BOUNDS` to account for invisible window borders, so windows fit their zones exactly on any DPI.
- **Animation** gives a window its final size at once and then only moves it, so apps do not have to redraw on every frame. Frames are paced by the Windows compositor on a separate thread, and nothing runs while everything is still.
- **Snap override** changes `SPI_SETWINARRANGING` / `DOCKMOVING` / `SNAPSIZING` only for the current session, without writing to the registry, and restores the previous values on exit.

## Troubleshooting / FAQ

<details>
<summary><b>Some windows disappeared!</b></summary>

They are probably hidden in a stack or on another workspace. Right-click the tray icon and choose **Restore All Windows**, or quit with <kbd>Win</kbd>+<kbd>Alt</kbd>+<kbd>Q</kbd>. WMStack also shows all hidden windows again if it crashes or when you log off.

If WMStack was ended without a chance to clean up (for example from Task Manager), start it again. It keeps a list of the windows it hid in `%APPDATA%\wmstack\hidden-windows.bin` and shows any that are still hidden when it starts.
</details>

<details>
<summary><b>Windows went back to the wrong place after WMStack started again.</b></summary>

With `restore_session`, WMStack puts windows back from `%APPDATA%\wmstack\session.toml`. To start from scratch, run `wmstack msg session forget`, or quit WMStack and delete that file. A file that cannot be read is ignored, and windows are then arranged as without it. With `"reopened"`, apps that open several alike windows can be matched to the wrong places; `"running"` only puts back windows that stayed open.
</details>

<details>
<summary><b>Stacked windows are missing from Alt+Tab and the taskbar.</b></summary>

By default WMStack hides the windows of a stack that are not active. Set `[general] stacked_windows = "behind"` to keep them open behind the active one, or press <kbd>Win</kbd>+<kbd>Alt</kbd>+<kbd>S</kbd> to pick one from a list.
</details>

<details>
<summary><b>A window jumps back when I drag it.</b></summary>

Tiled windows return to their zone unless you hold <kbd>Shift</kbd> (`drag_modifier`) to drop them into another one. Set `[general] drag_without_modifier = "float"` to leave them where you drop them, or press <kbd>Win</kbd>+<kbd>Alt</kbd>+<kbd>F</kbd> to float a single window.
</details>

<details>
<summary><b>A window ends up somewhere else after I drop it, or opens on the wrong monitor.</b></summary>

PowerToys FancyZones also reacts to <kbd>Shift</kbd>+drag, and can move new windows to their last zone. Turn FancyZones off, or give WMStack another key with `[general] drag_modifier = "ctrl"` and turn off **Move newly created windows to their last known zone** in FancyZones.
</details>

<details>
<summary><b>I want to keep the native Windows Snap.</b></summary>

Set `override_windows_snap = false`, start WMStack with `--keep-windows-snap`, or turn off **Override Windows Snap** in the tray menu. Bare <kbd>Win</kbd>+arrow shortcuts then go to Windows instead of WMStack.
</details>

<details>
<summary><b>My shortcuts don't work in some apps.</b></summary>

Windows does not send keyboard hook events from elevated (administrator) windows to programs that are not elevated. The backup hotkeys cover most cases. WMStack cannot move those windows either, so it leaves them untiled. For full coverage, run WMStack as administrator.
</details>

<details>
<summary><b>An app won't tile or behaves strangely.</b></summary>

Add it to `[exclusions]` by process name, window class or title, then reload the config. To find a window's class name, use a tool like Spy++ or WinSpy.
</details>

<details>
<summary><b><code>git-graph</code> says "unknown object format 'sha256'".</b></summary>

This repository uses SHA-256 object IDs, which git-graph cannot read. Run `pwsh -File ./scripts/git-graph.ps1` instead; it accepts the same options and shows the real commit IDs.
</details>

## Contributing

Issues and pull requests are welcome. Before opening a PR:

1. Build with `-Optimize Debug` and with `-Sanitize $true` to enable UBSan checks.
2. Make sure there are no new compiler warnings (`-Wall -Wextra -pedantic`).
3. Run the [tests](#tests).
4. If you change anything the user sees, follow the [design rules](DESIGN.md).
5. If you add a config option, update [`wmstack.toml`](wmstack.toml), this README, and both the defaults and `DEFAULT_TOML_TEMPLATE` in `src/config.c`.

## License

[MIT](LICENSE) © 2026 Peniel. Bundles [tomlc17](https://github.com/cktan/tomlc17) (MIT) and icons from [Oxygen](https://invent.kde.org/frameworks/oxygen-icons) by KDE (LGPL 3 or later). The icons are the SVG files in `icons\oxygen` beside `wmstack.exe`, with their [notice](icons/oxygen/NOTICE.md) and license. You can replace them; without them, Settings shows text instead.
