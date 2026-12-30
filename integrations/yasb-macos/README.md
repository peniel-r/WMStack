# WMStack macOS Monochrome — YASB Skin

A native **macOS Sonoma / Sequoia**-inspired status bar skin for [YASB Reborn](https://github.com/amnweb/yasb) (v2.1+) with strictly **monochrome icons and geometric indicators**, purpose-built for **WMStack**.

## Highlights

- **Flush 28 px macOS Menu Bar**: Full-bleed edge-to-edge top bar with `windows_app_bar: true` so Windows reserves the top 28 px and WMStack automatically tiles every zone cleanly underneath it. Automatically hides when a window enters fullscreen (`Win+Alt+Enter`).
- **100% Monochrome Visual System**: Crisp white, silver, slate, and obsidian frosted glass with zero chromatic clutter—no rainbow app icons, colored tray badges, or multi-color battery/metric gauges.
- **Three Monochrome Appearance Presets**:
  - **Dark** (`themes/dark-glass.css`, default): Translucent dark frosted glass with crisp white glyphs.
  - **Light** (`themes/light-frost.css`): Translucent silver-white frost with ink-black glyphs and light DWM blur.
  - **NotchBlack** (`themes/notch-black.css`): Opaque pure-black `#000000` MacBook Pro notch-era menu bar.
- **Zero-Overhead Console IPC Client (`wmstackc.exe yasb`)**: Queries WMStack directly over its named pipe using the companion console-subsystem `wmstackc.exe` binary (`use_shell: false`, no PowerShell/Python wrapper overhead, and zero Windows GUI cursor spinner) and degrades gracefully if WMStack is stopped.

## Bar Anatomy & WMStack Controls

### Left Side (`` Menu → Active App → WMStack Capsule → Spaces → Window Title)

| Element | Visual | Mouse Actions |
| --- | --- | --- |
| **Apple / WMStack Menu** | Monochrome `` glyph | **Left**: Dropdown menu with WMStack pickers, layout presets, float/fullscreen/reset/reload & system power items · **Right**: Layout Picker · **Middle**: Layout Editor |
| **Active Application** | **Bold** app name (`Code`, `Terminal`, `Explorer`, …) | **Left**: Toggle executable / friendly app name · **Right**: Stack Picker · **Middle**: Toggle Float |
| **WMStack Layout** | Dynamic monochrome layout glyph (`` `` `` `󰝘` `` `󰙪`) + concise preset name (`50/50`, `3-Col`, `60/40`, `2×2`, `Uni`, `Master`, `BSP`, plus `·` when zone splits are resized) | **Left**: Open WMStack visual **Layout Picker** under the cursor · **Right**: Cycle next layout · **Middle**: Reset zone splits |
| **WMStack Zones & Stack** | Monochrome concentric-circle zone strip + stack/mode badge (`Z1`, `2/4`, `Float`, `Full`) | **Left**: Cycle next window in active stack · **Right**: Open WMStack **Stack Picker** · **Middle**: Toggle Float (`label_alt` available for `Z1:2/4 Z2:1` counts) |
| **Spaces (Desktops)** | Monochrome virtual desktop pills (`1`, `2`, …) matching WMStack's per-desktop layout/stack isolation | **Left**: Switch desktop · **Right**: Desktop management menu |
| **Window Title** | Muted monochrome active window title | **Left**: Hide/show title · **Middle**: Toggle Fullscreen |

#### Zone Strip Legend (Monochrome Concentric Geometry)

| Symbol | Meaning |
| :---: | --- |
| `◉` | **Selected** zone containing a **stack** (`2+` windows) |
| `●` | **Selected** zone (`0` or `1` window) |
| `◎` | Unselected zone containing a **stack** (`2+` windows) |
| `•` | Unselected zone with `1` active window |
| `○` | Unselected empty zone |

### Right Side (Monochrome macOS Status Area)

- **Now Playing** (`media_lite`, text-only on bar to preserve monochrome look; click for frosted media controls)
- **Tray Overflow** (`systray`, Bartender/Ice-style monochrome chevron popover; `Alt`+click any icon to pin it)
- **Focus** (`dnd`, monochrome crescent moon)
- **Bluetooth**, **Wi-Fi / Ethernet**, **Sound** (per-app mixer), **Battery** (auto-hidden on desktops)
- **Spotlight Search** (`quick_launch` with Apps, Calculator `=`, Unit Converter `~`, Window Switcher `win`, Settings `@`, System Commands `>`)
- **Control Center** (`control_center` with monochrome sliders, media, power, and built-in **WMStack Quick Action tiles**: *Layouts*, *Edit Zones*, and *Float Win*)
- **Notification Center** & **macOS Clock** (`Wed Dec 23  12:45 AM`, right-click for 24h format, left-click for Calendar)

## Requirements

- **WMStack** built with the `yasb` / picker IPC commands (`pwsh -File ./build.ps1 -Install`)
- **[YASB Reborn](https://github.com/amnweb/yasb)** v2.1.0 or newer
- **JetBrainsMono Nerd Font** (ships with/recommended by YASB) and **Segoe Fluent Icons** (included with Windows 11); uses **SF Pro Text** or **Inter** automatically when installed, falling back to **Segoe UI Variable**.

## Installation & Theme Switching

From the root of the `WMStack` repository:

```powershell
# Install Dark macOS Glass (default) and back up existing ~/.config/yasb files
pwsh -File ./integrations/yasb-macos/install.ps1

# Switch to Light macOS Frost
pwsh -File ./integrations/yasb-macos/install.ps1 -Theme Light

# Switch to Opaque Pure-Black Notch-era Bar
pwsh -File ./integrations/yasb-macos/install.ps1 -Theme NotchBlack

# Restore your previous YASB configuration backup
pwsh -File ./integrations/yasb-macos/install.ps1 -RestoreLatestBackup
```
