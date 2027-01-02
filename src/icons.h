#ifndef WMSTACK_ICONS_H
#define WMSTACK_ICONS_H

// The symbolic icons of Oxygen, from the SVG files in icons\oxygen beside the program.

#include <stdint.h>
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// Draws in `color` in the middle of `box`, over opaque pixels. `dip` is the size at 100%; at `dpi`, the
// nearest one at which the lines stay sharp is taken. Returns false if the icon cannot be drawn: the file is missing, or Windows is older
// than Windows 10, version 1703. Then nothing has changed, and the caller shows text instead.
bool icons_draw(uint32_t *pixels, int width, RECT clip, const char *name, RECT box, int dip, UINT dpi, COLORREF color);
// Frees all pictures and Direct2D
void icons_close(void);

#ifdef __cplusplus
}
#endif

#endif // WMSTACK_ICONS_H
