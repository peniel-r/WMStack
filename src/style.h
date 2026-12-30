#ifndef WMSTACK_STYLE_H
#define WMSTACK_STYLE_H

// Color rules shared by everything WMStack draws; see DESIGN.md (W1, W4, M7).

#include <math.h>
#include <windows.h>

// While this is true, all colors come from GetSysColor and nothing is see-through
static inline bool style_contrast_theme(void) {
    HIGHCONTRASTW info = { .cbSize = sizeof(info) };
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(info), &info, 0) &&
           (info.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

static inline double style_luminance(COLORREF color) {
    const double weights[3] = { 0.2126, 0.7152, 0.0722 };
    double sum = 0.0;
    for (int i = 0; i < 3; i++) {
        double c = (double)((color >> (i * 8)) & 0xFFu) / 255.0;
        sum += weights[i] * (c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4));
    }
    return sum;
}

// As defined by WCAG, 1 to 21
static inline double style_contrast(COLORREF a, COLORREF b) {
    double x = style_luminance(a) + 0.05, y = style_luminance(b) + 0.05;
    return x > y ? x / y : y / x;
}

constexpr double   STYLE_TEXT_CONTRAST = 4.5;
constexpr COLORREF STYLE_LIGHT_TEXT    = 0x00FFFFFF;
constexpr COLORREF STYLE_DARK_TEXT     = 0x00000000;

// `fill` at `alpha` over a gray of `behind`
static inline COLORREF style_blend(COLORREF fill, BYTE alpha, BYTE behind) {
    COLORREF out = 0;
    for (int i = 0; i < 3; i++) {
        unsigned c = (fill >> (i * 8)) & 0xFFu;
        out |= ((c * alpha + behind * (255u - alpha) + 127u) / 255u) << (i * 8);
    }
    return out;
}

// White or black, whichever can be read on `fill` no matter what shows through it. Returns false
// if neither can; then the text needs an opaque background.
static inline bool style_text_on(COLORREF fill, BYTE alpha, COLORREF *out) {
    const COLORREF choices[2] = { STYLE_LIGHT_TEXT, STYLE_DARK_TEXT };
    for (int i = 0; i < 2; i++) {
        // White and black are at the ends of the scale, so the worst backdrop is one of the ends too
        if (style_contrast(choices[i], style_blend(fill, alpha, 0)) >= STYLE_TEXT_CONTRAST &&
            style_contrast(choices[i], style_blend(fill, alpha, 255)) >= STYLE_TEXT_CONTRAST) {
            *out = choices[i];
            return true;
        }
    }
    return false;
}

#endif // WMSTACK_STYLE_H
