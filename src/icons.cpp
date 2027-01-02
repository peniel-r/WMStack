// C++ only because MinGW declares Direct2D's SVG functions for nothing else. Uses no C++ library.

// Those functions are newer than the oldest Windows that WMStack runs on; open_direct2d() finds out whether they are there
#undef _WIN32_WINNT
#undef NTDDI_VERSION
#define _WIN32_WINNT  0x0A00
#define NTDDI_VERSION 0x0A000003

#include "icons.h"

#include <d2d1_3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

constexpr int    MAX_PICTURES = 64;
constexpr size_t MAX_FILE     = 64 * 1024;

typedef struct {
    char      name[40];
    int       dip, dpi;
    int       size; // In pixels
    COLORREF  color;
    uint32_t *pixels; // Premultiplied; nullptr if it cannot be drawn, so that it is not tried for every frame
} Picture;

static Picture              g_pictures[MAX_PICTURES];
static int                  g_count   = 0;
static HMODULE              g_library = nullptr;
static ID2D1Factory        *g_factory = nullptr;
static ID2D1DCRenderTarget *g_target  = nullptr;
static ID2D1DeviceContext5 *g_context = nullptr;
static bool                 g_tried   = false;

// In software, so that no GPU driver is loaded
static bool open_direct2d(void) {
    if (g_tried) {
        return g_context != nullptr;
    }
    g_tried   = true;
    g_library = LoadLibraryExW(L"d2d1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    typedef HRESULT(WINAPI * CreateFactoryFn)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS *, void **);
    CreateFactoryFn create = g_library != nullptr ? (CreateFactoryFn)(void *)GetProcAddress(g_library, "D2D1CreateFactory") : nullptr;
    if (create == nullptr || FAILED(create(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, (void **)&g_factory))) {
        return false;
    }
    D2D1_RENDER_TARGET_PROPERTIES how = {};
    how.type        = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
    how.pixelFormat = { DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED };
    how.dpiX = how.dpiY = 96.0f;
    return SUCCEEDED(g_factory->CreateDCRenderTarget(&how, &g_target)) &&
           SUCCEEDED(g_target->QueryInterface(IID_ID2D1DeviceContext5, (void **)&g_context));
}

static char *read_file(const char *name, int drawing) {
    wchar_t  path[MAX_PATH + 80] = {};
    DWORD    len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t *end = wcsrchr(path, L'\\');
    if (len == 0 || len >= MAX_PATH || end == nullptr) {
        return nullptr;
    }
    _snwprintf(end, 79, L"\\icons\\oxygen\\%d\\%hs.svg", drawing, name);
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return nullptr;
    }
    char *text = (char *)calloc(1, MAX_FILE);
    DWORD read = 0;
    if (text != nullptr && (!ReadFile(file, text, (DWORD)MAX_FILE - 1, &read, nullptr) || read == 0 || read == MAX_FILE - 1)) {
        free(text);
        text = nullptr;
    }
    CloseHandle(file);
    return text;
}

// The drawing nearest to the size wanted, and how many pixels each of its own gets. That is also the width of the lines, so
// all icons of a window get the same. Only one that would be far too small gets one more, as not every icon has all sizes.
static char *read_nearest(const char *name, int dip, int dpi, int *drawing, int *times) {
    static const int DRAWINGS[] = { 16, 22, 24, 32 };
    int   wanted = MulDiv(dip, dpi, 96), lines = (dpi + 47) / 96, off = 0;
    char *best   = nullptr;
    if (lines < 1) lines = 1;
    for (int t = lines; t <= lines + 1 && (best == nullptr || off * 4 > wanted); t++) {
        for (int d : DRAWINGS) {
            if (best != nullptr && abs(t * d - wanted) > off) {
                continue;
            }
            char *text = read_file(name, d);
            if (text != nullptr) {
                free(best);
                best     = text;
                off      = abs(t * d - wanted);
                *drawing = d;
                *times   = t;
            }
        }
    }
    return best;
}
static bool write_part(IStream *stream, const char *text, size_t len) {
    return len == 0 || SUCCEEDED(stream->Write(text, (ULONG)len, nullptr));
}

// The drawing with all its colors replaced by this one
static IStream *colored(const char *svg, COLORREF color) {
    static const char *const MARKS[] = { "currentColor", "#3daee9", "#da4453", "#f67400", "#27ae60" };
    char     code[8] = {};
    IStream *stream  = nullptr;
    snprintf(code, sizeof(code), "#%02x%02x%02x", GetRValue(color), GetGValue(color), GetBValue(color));
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) {
        return nullptr;
    }
    bool written = true;
    while (written && *svg != '\0') {
        const char *next = svg + strlen(svg);
        size_t      skip = 0;
        for (const char *mark : MARKS) {
            const char *at = strstr(svg, mark);
            if (at != nullptr && at < next) {
                next = at;
                skip = strlen(mark);
            }
        }
        written = write_part(stream, svg, (size_t)(next - svg)) && (skip == 0 || write_part(stream, code, 7));
        svg     = next + skip;
    }
    if (!written || FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr))) {
        stream->Release();
        return nullptr;
    }
    return stream;
}

static void render(Picture *picture) {
    int   drawing = 0, times = 1;
    char *svg     = open_direct2d() ? read_nearest(picture->name, picture->dip, picture->dpi, &drawing, &times) : nullptr;
    if (svg == nullptr) {
        return;
    }
    int               size     = drawing * times;
    uint32_t         *bits     = nullptr;
    ID2D1SvgDocument *document = nullptr;
    IStream          *stream   = colored(svg, picture->color);
    BITMAPINFO        bmi      = {};
    bmi.bmiHeader.biSize     = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth    = size;
    bmi.bmiHeader.biHeight   = -size;
    bmi.bmiHeader.biPlanes   = 1;
    bmi.bmiHeader.biBitCount = 32;
    HDC     dc  = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, (void **)&bits, nullptr, 0);
    HGDIOBJ old = bmp != nullptr ? SelectObject(dc, bmp) : nullptr;
    RECT    all = { 0, 0, size, size };
    if (stream != nullptr && old != nullptr && SUCCEEDED(g_target->BindDC(dc, &all)) &&
        SUCCEEDED(g_context->CreateSvgDocument(stream, D2D1_SIZE_F{ (float)drawing, (float)drawing }, &document))) {
        D2D1_MATRIX_3X2_F larger = {};
        larger._11 = larger._22 = (float)times;
        D2D1_COLOR_F nothing = {};
        g_context->BeginDraw();
        g_context->Clear(&nothing);
        g_context->SetTransform(&larger);
        g_context->DrawSvgDocument(document);
        if (SUCCEEDED(g_context->EndDraw()) && (picture->pixels = (uint32_t *)malloc((size_t)size * size * 4)) != nullptr) {
            GdiFlush();
            memcpy(picture->pixels, bits, (size_t)size * size * 4);
            picture->size = size;
        }
    }
    if (document != nullptr) document->Release();
    if (stream != nullptr) stream->Release();
    if (old != nullptr) SelectObject(dc, old);
    if (bmp != nullptr) DeleteObject(bmp);
    DeleteDC(dc);
    free(svg);
}

static void forget_pictures(void) {
    for (int i = 0; i < g_count; i++) {
        free(g_pictures[i].pixels);
    }
    g_count = 0;
}

static const Picture *picture_of(const char *name, int dip, int dpi, COLORREF color) {
    for (int i = 0; i < g_count; i++) {
        const Picture *p = &g_pictures[i];
        if (p->dip == dip && p->dpi == dpi && p->color == color && strcmp(p->name, name) == 0) {
            return p;
        }
    }
    if (g_count == MAX_PICTURES) { // After many changes of the theme or the scaling
        forget_pictures();
    }
    Picture *p = &g_pictures[g_count++];
    *p = {};
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->dip   = dip;
    p->dpi   = dpi;
    p->color = color;
    render(p);
    return p;
}

bool icons_draw(uint32_t *pixels, int width, RECT clip, const char *name, RECT box, int dip, UINT dpi, COLORREF color) {
    const Picture *p = picture_of(name, dip, (int)dpi, color);
    if (p->pixels == nullptr) {
        return false;
    }
    int left = box.left + (box.right - box.left - p->size) / 2, top = box.top + (box.bottom - box.top - p->size) / 2;
    for (int y = 0; y < p->size; y++) {
        for (int x = 0; x < p->size; x++) {
            POINT at = { left + x, top + y };
            if (!PtInRect(&clip, at)) {
                continue;
            }
            uint32_t *under = &pixels[at.y * width + at.x], over = p->pixels[y * p->size + x], rest = 255 - (over >> 24), sum = 0;
            for (int shift = 0; shift < 24; shift += 8) {
                uint32_t c = ((over >> shift) & 0xFF) + (((*under >> shift) & 0xFF) * rest + 127) / 255;
                sum |= (c > 255 ? 255 : c) << shift;
            }
            *under = sum;
        }
    }
    return true;
}

void icons_close(void) {
    forget_pictures();
    if (g_context != nullptr) g_context->Release();
    if (g_target != nullptr) g_target->Release();
    if (g_factory != nullptr) g_factory->Release();
    if (g_library != nullptr) FreeLibrary(g_library);
    g_context = nullptr;
    g_target  = nullptr;
    g_factory = nullptr;
    g_library = nullptr;
    g_tried   = false;
}
