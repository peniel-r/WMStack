# Design rules

For everything the user sees in WMStack: overlay, selection border, stack indicator, pickers, layout editor, Settings, tray icon and notifications. If a change deviates from a rule, name the rule in the pull request and say why.

The rule numbers stay the same, so they can be cited. Missing numbers are rules that do not apply to WMStack.

## Windows comes first

These win over all rules below.

- **W1 Contrast themes.** While one is on (`SPI_GETHIGHCONTRAST`), take every color from `GetSysColor` and turn off tints, transparency and shadows.
- **W2 Animations.** If "Animation effects" is off in Windows or `animations = false` is set, everything changes at once. Ask `motion_enabled()` each time something starts to move.
- **W3 Keyboard.** Everything works without a mouse, and the focus is visible without relying on color alone. Escape closes what opened last and gives the focus back.
- **W4 Contrast.** At least 4.5:1 for text, 3:1 for icons and for edges that matter. On a see-through surface, check it over black and over white; `style_text_on()` in `src/style.h` does this.
- **W5 Cost.** What does not move costs nothing: no timer and no frames once everything rests. Do not load a GPU driver only for looks.
- **W6 Scaling.** Calculate in device-independent pixels for each monitor, then round lines and edges to whole physical pixels.
- **W7 Fallback.** The plain version is complete. Effects are added to it and may be missing, for example rounded corners on Windows 10.
- **W8 Windows' own parts.** Menus, message boxes and title bars stay those of Windows. The one exception: `hide_title_bars`, `hide_title_bar` and `toggle_title_bar` hide the title bars of tiled windows. That is off until the user asks for it, and WMStack never draws a title bar of its own instead.

## Surfaces

- **M1 Purpose decides the look.**

  | Surface | Look |
  | --- | --- |
  | Pickers, stack indicator | A panel that stands out from any wallpaper. At least 88% opaque behind text |
  | Rows and layout cells | Nothing at rest, a plate on hover, the accent color when selected |
  | Zones that are not the target of a drag | Pushed back by a dark layer |
  | Layout editor | Opaque, with the zones as cards |
  | Settings | A normal, opaque window with Windows' title bar, menus and scroll bar. Never tiled |

- **M5 Looks clickable, is clickable.** Only what reacts to a click gets a plate or a hover effect.
- **M7 One accent color,** that of Windows unless the user sets another. It marks what is selected, on or the target, and nothing else. Text on it is white only where that reaches 4.5:1, otherwise dark.
- **M8 Sizes.** Corners: 8 for windows, 6 for rows and buttons, never below 4 inside another corner. Spacing: 4, 8, 12, 16 or 24. Hairlines: 1. Text: Segoe UI, 13 or 14.

## Motion

Motion shows where something comes from or goes. If it shows neither, leave it out.

- **V1** What moves or grows uses a spring. What only changes color or opacity fades in 100 to 150 ms.
- **V2** Springs never overshoot.
- **V3** A new target midway continues from the current position and speed.
- **V4** A longer way takes longer (`motion_rates()`): about 120 ms for a few pixels, 200 ms for 250 and 400 ms at most.
- **V5** On a diagonal way, the vertical axis arrives first, after about 60% of the time, so the path is a curve.
- **V6** A surface grows out of what opened it. If a shortcut opened it, it fades in place. Either way it takes clicks and keys from the first frame.
- **V10** What is dragged follows the pointer directly, without a spring.

Windows of other apps get their final size at once and then only move, so that they do not redraw for every frame.

## Icons

- **I1** Icons for actions and states come from one set, in the text color. Without a label, they need a tooltip. In Settings the set is Oxygen (`icons/oxygen`), at the size whose lines stay sharp.
- **I7** The app icon is the same in light and dark. The tray icon has to be recognizable at 16 px on a light and on a dark taskbar.

## Known gaps

The code does not follow these yet. Fixing one is welcome; making one worse is not.

- **V6** The layout picker fades in instead of growing out of the tray icon. That needs another way of drawing.

The layout editor is always dark on purpose, because it covers the whole work area. Only a contrast theme changes its colors.

## Before you say it is done

- [ ] Light, dark and a contrast theme
- [ ] "Animation effects" off, "Transparency effects" off
- [ ] Keyboard only
- [ ] 100%, 150% and 200% scaling
- [ ] A very light accent color and a gray one
- [ ] Used again while it was still opening or moving

Say in the pull request which of these you did not try.

## Credits

Many of the ideas about surfaces and motion come from [Tokamak Design](https://nicco.love/tokamak/design/), a proposal for KDE Plasma, adapted to Windows and to WMStack.
