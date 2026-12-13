// What differs between SWELL (macOS, Linux) and Win32 (Windows), for the few things SWELL does its
// own way: windows without a dialog resource, edit fields, a backbuffer to draw pixels into,
// REAPER's cursors, and font names.
#pragma once

#include <cstddef>

#include "reaper_plugin.h"

#ifdef _WIN32
inline constexpr const char *UI_FONT_NAME = "Segoe UI";
inline constexpr const char *MONO_FONT_NAME = "Consolas";
#elif defined(__APPLE__)
inline constexpr const char *UI_FONT_NAME = "Helvetica";
inline constexpr const char *MONO_FONT_NAME = "Menlo";
#else
inline constexpr const char *UI_FONT_NAME = "Sans";
inline constexpr const char *MONO_FONT_NAME = "Monospace";
#endif

// A dialog without a resource: a child of parent (for REAPER's docker), or a resizable top-level
// window owned by it.
inline HWND createPluginWindow(HWND parent, bool child, DLGPROC proc) {
#ifdef _WIN32
    // an empty in-memory template; DLGTEMPLATE is followed by empty menu, class and title
    struct {
        DLGTEMPLATE t;
        WORD menu, cls, title;
    } tpl = {};
    tpl.t.style =
        child ? (WS_CHILD | DS_CONTROL) : (WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | DS_MODALFRAME);
    tpl.t.cx = 400;
    tpl.t.cy = 300;
    return CreateDialogIndirect(GetModuleHandle(nullptr), &tpl.t, parent, proc);
#else
    // SWELL's "resource" for a resizable top-level window; with none it makes a child view
    const INT_PTR SWELL_RESIZABLE_WINDOW = 0x400001;
    return CreateDialog(nullptr,
                        child ? nullptr : reinterpret_cast<const char *>(SWELL_RESIZABLE_WINDOW),
                        parent, proc);
#endif
}

// A single-line edit field in parent, hidden until shown.
inline HWND createEditField(HWND parent, int id, int w, int h) {
#ifdef _WIN32
    HWND edit = CreateWindowEx(WS_EX_CLIENTEDGE, "EDIT", "", WS_CHILD | ES_AUTOHSCROLL, 0, 0, w, h,
                               parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                               GetModuleHandle(nullptr), nullptr);
    if (edit) {
        SendMessage(edit, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),
                    0);
    }
    return edit;
#else
    // SWELL creates controls in the parent set here; it is reset afterwards
    SWELL_MakeSetCurParms(1, 1, 0, 0, parent, false, false);
    HWND edit = SWELL_MakeEditField(id, 0, 0, w, h, 0);
    SWELL_MakeSetCurParms(1, 1, 0, 0, nullptr, false, false);
    return edit;
#endif
}

// REAPER's own cursor of that name, or null if this platform or REAPER doesn't have it.
inline HCURSOR loadReaperCursor(const char *name) {
#ifdef _WIN32
    (void)name;
    return nullptr;
#else
    return SWELL_LoadCursorFromFile(name);
#endif
}

// A w by h memory DC whose pixels (32-bit, 0xAARRGGBB, rows top down) are at pixels().
struct Backbuffer {
    HDC dc = nullptr;
#ifdef _WIN32
    void *bits = nullptr;
    HBITMAP bitmap = nullptr, old = nullptr;
#endif

    void *pixels() const {
#ifdef _WIN32
        return bits;
#else
        return dc ? SWELL_GetCtxFrameBuffer(dc) : nullptr;
#endif
    }

    bool create(HDC ref, int w, int h) {
        destroy();
#ifdef _WIN32
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h; // top down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        dc = CreateCompatibleDC(ref);
        bitmap = dc ? CreateDIBSection(ref, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        if (!bitmap) {
            destroy();
            return false;
        }
        old = static_cast<HBITMAP>(SelectObject(dc, bitmap));
#else
        dc = SWELL_CreateMemContext(ref, w, h);
#endif
        return pixels() != nullptr;
    }

    void destroy() {
#ifdef _WIN32
        if (dc && old) {
            SelectObject(dc, old);
        }
        if (bitmap) {
            DeleteObject(bitmap);
        }
        if (dc) {
            DeleteDC(dc);
        }
        bitmap = old = nullptr;
        bits = nullptr;
#else
        if (dc) {
            SWELL_DeleteGfxContext(dc);
        }
#endif
        dc = nullptr;
    }
};
