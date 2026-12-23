/* ============================================================
 *  plat_win32.c -- Windows: a Win32 window with OpenGL through WGL.
 *
 *  The renderer is the same GLES2 one: its shaders are GLSL ES 1.00,
 *  which desktop OpenGL 2.0 and later also compile, and every Windows
 *  GPU driver provides that. opengl32.dll is loaded at run time.
 *
 *  - DPI: per monitor. Moving the window to another screen sends "dpi"
 *    and the window keeps its size in dp. HXU_DPI or hxu_desc.dpi override.
 *  - Custom frames: HXU_WIN_UNDECORATED keeps a normal window with its
 *    frame removed, so snapping, maximize and the taskbar still work, and
 *    hxu_window_begin_move/resize hand the drag to Windows.
 *  - While Windows runs its own move/resize loop the window keeps drawing.
 *  - Text arrives as UTF-16 from WM_CHAR, so any keyboard layout and
 *    input method works.
 *  - Transparent windows (HXU_WIN_TRANSPARENT) are layered: each frame is
 *    drawn offscreen, read back into a bitmap and handed to
 *    UpdateLayeredWindow, so Windows blends it and sends clicks on clear
 *    pixels to whatever is below. DwmFlush paces them in place of a swap.
 *
 *  Link: user32 and gdi32 (MinGW does by default; MSVC: see the pragmas).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "hxu_internal.h"
#include "hxu_gl.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#endif

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif
#ifndef SM_CXPADDEDBORDER
#define SM_CXPADDEDBORDER 92
#endif
#define HXU_DPI_PER_MONITOR_V2 ((HANDLE)(intptr_t)-4)

/* ---- WGL and the newer user32 calls, loaded at run time ---------------------- */
static struct {
    HMODULE gl;
    HGLRC (WINAPI *CreateContext)(HDC);
    BOOL  (WINAPI *DeleteContext)(HGLRC);
    BOOL  (WINAPI *MakeCurrent)(HDC, HGLRC);
    PROC  (WINAPI *GetProcAddress)(LPCSTR);
    BOOL  (WINAPI *SwapIntervalEXT)(int);
    HGLRC (WINAPI *GetCurrentContext)(void);
    HRESULT (WINAPI *DwmFlush)(void);           /* dwmapi.dll; NULL without it */
    /* Windows 10 and later; NULL before */
    BOOL  (WINAPI *SetProcessDpiAwarenessContext)(HANDLE);
    UINT  (WINAPI *GetDpiForWindow)(HWND);
    BOOL  (WINAPI *AdjustWindowRectExForDpi)(RECT *, DWORD, BOOL, DWORD, UINT);
    int   (WINAPI *GetSystemMetricsForDpi)(int, UINT);
    int   ready;
} W;

/* a function pointer from a DLL, without type-punning */
#define LOADP(dst, mod, name) do { FARPROC p_ = GetProcAddress(mod, name); memcpy(&(dst), &p_, sizeof p_); } while (0)

static int load(void) {
    if (W.ready) return 0;
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (u) {
        LOADP(W.SetProcessDpiAwarenessContext, u, "SetProcessDpiAwarenessContext");
        LOADP(W.GetDpiForWindow, u, "GetDpiForWindow");
        LOADP(W.AdjustWindowRectExForDpi, u, "AdjustWindowRectExForDpi");
        LOADP(W.GetSystemMetricsForDpi, u, "GetSystemMetricsForDpi");
    }
    if (!(W.gl = LoadLibraryW(L"opengl32.dll"))) { fprintf(stderr, "hxui win32: can't load opengl32.dll\n"); return -1; }
    LOADP(W.CreateContext, W.gl, "wglCreateContext");
    LOADP(W.DeleteContext, W.gl, "wglDeleteContext");
    LOADP(W.MakeCurrent, W.gl, "wglMakeCurrent");
    LOADP(W.GetProcAddress, W.gl, "wglGetProcAddress");
    LOADP(W.GetCurrentContext, W.gl, "wglGetCurrentContext");
    {
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (dwm) LOADP(W.DwmFlush, dwm, "DwmFlush");
    }
    if (!W.CreateContext || !W.DeleteContext || !W.MakeCurrent || !W.GetProcAddress) {
        fprintf(stderr, "hxui win32: opengl32.dll lacks WGL\n");
        return -1;
    }
    /* before any window exists, so every window gets real pixels */
    if (!W.SetProcessDpiAwarenessContext || !W.SetProcessDpiAwarenessContext(HXU_DPI_PER_MONITOR_V2)) SetProcessDPIAware();
    W.ready = 1;
    return 0;
}

/* GL 1.1 calls come from opengl32.dll itself, the rest from the driver */
static void *getproc(const char *name) {
    void *p = (void *)W.GetProcAddress(name);
    intptr_t v = (intptr_t)p;
    if (v == 0 || v == 1 || v == 2 || v == 3 || v == -1) p = (void *)GetProcAddress(W.gl, name);
    return p;
}

/* ---- the platform ------------------------------------------------------------- */
typedef struct {
    HWND     hwnd;
    HDC      dc;
    HGLRC    glrc;
    HANDLE   wake;
    CRITICAL_SECTION mtx;
    uint32_t flags;           /* HXU_WIN_* */
    int      pumping;         /* inside p_pump: input may be fed */
    int      modal;           /* inside Windows' move/resize loop */
    int      pend_w, pend_h;  /* a size not yet fed */
    int      pend_drag;       /* 0, or the WM_NCLBUTTONDOWN hit code to start */
    int      down;            /* buttons held, a bit each */
    WCHAR    high;            /* a surrogate waiting for its pair */
    int      cursor;          /* HXU_CURSOR_*, shown on WM_SETCURSOR */
    /* transparent (layered) windows: the frame, read back into a bitmap */
    HDC      mem;
    HBITMAP  dib, old;
    uint32_t *bits;           /* 0xAARRGGBB premultiplied, top row first: what UpdateLayeredWindow takes */
    int      dib_w, dib_h;
} wd;

#define WD(ui) ((wd *)(ui)->pd)

static UINT dpi_of(HWND h) {
    if (W.GetDpiForWindow && h) return W.GetDpiForWindow(h);
    HDC dc = GetDC(NULL);
    UINT d = (UINT)GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(NULL, dc);
    return d ? d : 96;
}

static DWORD style_of(uint32_t flags) {
    if (flags & HXU_WIN_FULLSCREEN) return WS_POPUP;
    if (flags & HXU_WIN_TRANSPARENT) return WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU;   /* the taskbar can minimise it */
    DWORD s = WS_OVERLAPPEDWINDOW;
    if (flags & HXU_WIN_FIXED_SIZE) s &= ~(DWORD)(WS_THICKFRAME | WS_MAXIMIZEBOX);
    return s;
}

/* the outer size for a client size */
static void outer(wd *x, int cw, int ch, UINT dpi, int *ow, int *oh) {
    RECT r = { 0, 0, cw, ch };
    if (!(x->flags & (HXU_WIN_UNDECORATED | HXU_WIN_FULLSCREEN))) {
        if (W.AdjustWindowRectExForDpi) W.AdjustWindowRectExForDpi(&r, style_of(x->flags), FALSE, 0, dpi);
        else AdjustWindowRectEx(&r, style_of(x->flags), FALSE, 0);
    }
    *ow = r.right - r.left;
    *oh = r.bottom - r.top;
}

/* ---- input ------------------------------------------------------------------- */
static uint16_t mods_now(void) {
    uint16_t m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= HXU_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= HXU_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= HXU_MOD_ALT;
    if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) m |= HXU_MOD_SUPER;
    if (GetKeyState(VK_CAPITAL) & 1) m |= HXU_MOD_CAPS;
    return m;
}

/* the key as the unshifted character on it, or one of HXU_KEY_* */
static uint32_t key_of(WPARAM vk) {
    if (vk >= 'A' && vk <= 'Z') return (uint32_t)(vk + 32);
    if (vk >= '0' && vk <= '9') return (uint32_t)vk;
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return (uint32_t)('0' + vk - VK_NUMPAD0);
    if (vk >= VK_F1 && vk <= VK_F12) return HXU_KEY_F1 + (uint32_t)(vk - VK_F1);
    switch (vk) {
    case VK_BACK: return HXU_KEY_BACKSPACE;
    case VK_TAB: return HXU_KEY_TAB;
    case VK_RETURN: return HXU_KEY_ENTER;
    case VK_ESCAPE: return HXU_KEY_ESCAPE;
    case VK_SPACE: return HXU_KEY_SPACE;
    case VK_DELETE: return HXU_KEY_DELETE;
    case VK_LEFT: return HXU_KEY_LEFT;
    case VK_RIGHT: return HXU_KEY_RIGHT;
    case VK_UP: return HXU_KEY_UP;
    case VK_DOWN: return HXU_KEY_DOWN;
    case VK_HOME: return HXU_KEY_HOME;
    case VK_END: return HXU_KEY_END;
    case VK_PRIOR: return HXU_KEY_PAGE_UP;
    case VK_NEXT: return HXU_KEY_PAGE_DOWN;
    case VK_INSERT: return HXU_KEY_INSERT;
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return HXU_KEY_SHIFT;
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return HXU_KEY_CTRL;
    case VK_MENU: case VK_LMENU: case VK_RMENU: return HXU_KEY_ALT;
    case VK_LWIN: case VK_RWIN: return HXU_KEY_SUPER;
    case VK_APPS: return HXU_KEY_MENU;
    case 0xA6: return HXU_KEY_BACK;                      /* VK_BROWSER_BACK */
    case 0xAC: return HXU_KEY_HOMEPAGE;                  /* VK_BROWSER_HOME */
    case 0x5F: return HXU_KEY_POWER;                     /* VK_SLEEP */
    case 0xB3: return HXU_KEY_PLAY_PAUSE;                /* VK_MEDIA_PLAY_PAUSE */
    case 0xFA: return HXU_KEY_PLAY;                      /* VK_PLAY */
    case 0xB2: return HXU_KEY_STOP;                      /* VK_MEDIA_STOP */
    case 0xB0: return HXU_KEY_NEXT;                      /* VK_MEDIA_NEXT_TRACK */
    case 0xB1: return HXU_KEY_PREVIOUS;                  /* VK_MEDIA_PREV_TRACK */
    case 0xAF: return HXU_KEY_VOLUME_UP;                 /* VK_VOLUME_UP */
    case 0xAE: return HXU_KEY_VOLUME_DOWN;               /* VK_VOLUME_DOWN */
    case 0xAD: return HXU_KEY_MUTE;                      /* VK_VOLUME_MUTE */
    }
    UINT c = MapVirtualKeyW((UINT)vk, 2 /* MAPVK_VK_TO_CHAR */) & 0x7FFF;
    if (c >= 'A' && c <= 'Z') c += 32;
    return c >= 0x20 ? c : HXU_KEY_OTHER;
}

static void feed_char(hxu *ui, wd *x, WCHAR w) {
    uint32_t cp = w;
    if (w >= 0xD800 && w < 0xDC00) { x->high = w; return; }
    if (w >= 0xDC00 && w < 0xE000) {
        if (!x->high) return;
        cp = 0x10000 + (((uint32_t)x->high - 0xD800) << 10) + (w - 0xDC00);
    }
    x->high = 0;
    if (cp < 0x20 || cp == 0x7F) return;                     /* controls come as keys */
    char u[5];
    int n = 0;
    if (cp < 0x80) u[n++] = (char)cp;
    else if (cp < 0x800) { u[n++] = (char)(0xC0 | (cp >> 6)); u[n++] = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { u[n++] = (char)(0xE0 | (cp >> 12)); u[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); u[n++] = (char)(0x80 | (cp & 0x3F)); }
    else { u[n++] = (char)(0xF0 | (cp >> 18)); u[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
           u[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); u[n++] = (char)(0x80 | (cp & 0x3F)); }
    u[n] = 0;
    hxu_feed_text(ui, u);
}

static void button(hxu *ui, wd *x, int down, int b, LPARAM lp) {
    float px = (float)(short)LOWORD(lp), py = (float)(short)HIWORD(lp);
    if (down) {
        if (!x->down) SetCapture(x->hwnd);
        x->down |= 1 << b;
    } else {
        if (!(x->down & (1 << b))) return;                    /* pressed elsewhere */
        x->down &= ~(1 << b);
        if (!x->down) ReleaseCapture();
    }
    hxu_feed_pointer(ui, down ? HXU_EV_POINTER_DOWN : HXU_EV_POINTER_UP, px, py, b, mods_now());
}

static void wheel(hxu *ui, wd *x, int delta, int horiz, LPARAM lp) {
    POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };      /* screen coordinates, for wheels */
    ScreenToClient(x->hwnd, &p);
    if (!delta) return;
    /* 120ths of a notch already (WHEEL_DELTA), smooth ones finer; away from you is up, negative */
    hxu_feed_wheel(ui, (float)p.x, (float)p.y, horiz ? delta : 0, horiz ? 0 : -delta, mods_now());
}

/* a size from Windows: fed now while Windows' own loop holds the thread, else at the end of the pump */
static void sized(hxu *ui, wd *x, int w, int h) {
    if (w <= 0 || h <= 0) return;                            /* minimized */
    x->pend_w = w; x->pend_h = h;
    if (x->modal && x->pumping) {
        hxu_feed_resize(ui, w, h);
        x->pend_w = 0;
        hxu__redraw(ui);
    }
}

static HCURSOR cursor_of(int shape) {
    static const LPCWSTR id[HXU_CURSOR_COUNT] = {
        (LPCWSTR)IDC_ARROW, (LPCWSTR)IDC_IBEAM, (LPCWSTR)IDC_HAND, (LPCWSTR)IDC_SIZEWE, (LPCWSTR)IDC_SIZENS,
        (LPCWSTR)IDC_SIZENWSE, (LPCWSTR)IDC_SIZENESW, (LPCWSTR)IDC_SIZEALL, (LPCWSTR)IDC_WAIT, (LPCWSTR)IDC_CROSS,
        (LPCWSTR)IDC_NO, NULL };
    if (shape < 0 || shape >= HXU_CURSOR_COUNT || !id[shape]) return NULL;   /* NONE: hidden */
    return LoadCursorW(NULL, id[shape]);
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_NCCREATE) SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
    hxu *ui = (hxu *)GetWindowLongPtrW(h, GWLP_USERDATA);
    wd *x = ui ? WD(ui) : NULL;
    if (!x) return DefWindowProcW(h, m, wp, lp);
    int live = x->pumping;                                   /* input may reach handlers */

    switch (m) {
    case WM_NCCALCSIZE:                                      /* no frame: the client is the whole window */
        if (wp && (x->flags & HXU_WIN_UNDECORATED) && !(x->flags & HXU_WIN_FULLSCREEN)) {
            if (IsZoomed(h)) {                               /* maximized windows hang over the screen's edge */
                RECT *r = &((NCCALCSIZE_PARAMS *)lp)->rgrc[0];
                UINT dpi = dpi_of(h);
                int pad = W.GetSystemMetricsForDpi ? W.GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi) : GetSystemMetrics(SM_CXPADDEDBORDER);
                int fx = (W.GetSystemMetricsForDpi ? W.GetSystemMetricsForDpi(SM_CXFRAME, dpi) : GetSystemMetrics(SM_CXFRAME)) + pad;
                int fy = (W.GetSystemMetricsForDpi ? W.GetSystemMetricsForDpi(SM_CYFRAME, dpi) : GetSystemMetrics(SM_CYFRAME)) + pad;
                r->left += fx; r->right -= fx; r->top += fy; r->bottom -= fy;
            }
            return 0;
        }
        break;
    case WM_NCACTIVATE:                                      /* don't paint a frame we removed */
        if (x->flags & HXU_WIN_UNDECORATED) return DefWindowProcW(h, m, wp, -1);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        ValidateRect(h, NULL);
        ui->dirty = 1;
        if (x->modal && x->pumping) hxu__redraw(ui);
        return 0;
    case WM_SIZE:
        sized(ui, x, LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_ENTERSIZEMOVE: x->modal = 1; return 0;
    case WM_EXITSIZEMOVE:  x->modal = 0; return 0;
    case WM_DPICHANGED: {
        if (!getenv("HXU_DPI") && !(ui->desc.dpi > 0)) hxu_feed_dpi(ui, (float)LOWORD(wp));
        RECT *r = (RECT *)lp;                                /* Windows' suggestion keeps the size in dp */
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_CLOSE:
        if (live) hxu__request_close(ui);
        else PostMessageW(h, WM_CLOSE, 0, 0);               /* again, from the pump */
        return 0;
    case WM_KILLFOCUS:                                       /* releases we'll never see */
        x->down = 0;
        if (live && ui->buttons) { ui->buttons = 0; ui->capture = NULL; }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(cursor_of(x->cursor)); return TRUE; }
        break;
    case WM_SYSCOMMAND:                                      /* Alt alone mustn't open the window menu */
        if ((wp & 0xFFF0) == SC_KEYMENU && lp == 0) return 0;
        break;
    }
    if (!live) return DefWindowProcW(h, m, wp, lp);

    switch (m) {
    case WM_MOUSEMOVE:
        hxu_feed_pointer(ui, HXU_EV_POINTER_MOVE, (float)(short)LOWORD(lp), (float)(short)HIWORD(lp), 0, mods_now());
        return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: button(ui, x, m == WM_LBUTTONDOWN, 1, lp); return 0;
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: button(ui, x, m == WM_MBUTTONDOWN, 2, lp); return 0;
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: button(ui, x, m == WM_RBUTTONDOWN, 3, lp); return 0;
    case WM_XBUTTONDOWN: case WM_XBUTTONUP:                  /* back, forward: 8 and 9 as on X11 */
        button(ui, x, m == WM_XBUTTONDOWN, HIWORD(wp) == XBUTTON1 ? 8 : 9, lp);
        return TRUE;
    case WM_MOUSEWHEEL:  wheel(ui, x, (short)HIWORD(wp), 0, lp); return 0;
    case WM_MOUSEHWHEEL: wheel(ui, x, (short)HIWORD(wp), 1, lp); return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        int down = m == WM_KEYDOWN || m == WM_SYSKEYDOWN;
        uint32_t key = key_of(wp);
        uint32_t sc = (uint32_t)(lp >> 16) & 0x1FF;          /* with the extended bit */
        if (key) hxu_feed_key(ui, down ? HXU_EV_KEY_DOWN : HXU_EV_KEY_UP, key, sc, mods_now(), down && (lp & (1 << 30)));
        if (m == WM_SYSKEYDOWN && (wp == VK_F4 || wp == VK_SPACE)) break;   /* Alt+F4, Alt+Space */
        if (m == WM_SYSKEYUP) return 0;
        if (m == WM_SYSKEYDOWN) return 0;
        break;                                               /* TranslateMessage made WM_CHAR already */
    }
    case WM_CHAR:
        feed_char(ui, x, (WCHAR)wp);
        return 0;
    case WM_SYSCHAR:                                         /* Alt+letter: keys only, and no beep */
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

/* ---- open and close ----------------------------------------------------------- */
static int gl_up(wd *x) {
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof pfd);
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    pfd.cStencilBits = 8;                                    /* for paths */
    pfd.iLayerType = PFD_MAIN_PLANE;
    int pf = ChoosePixelFormat(x->dc, &pfd);
    if (!pf || !SetPixelFormat(x->dc, pf, &pfd)) { fprintf(stderr, "hxui win32: no pixel format\n"); return -1; }
    if (!(x->glrc = W.CreateContext(x->dc)) || !W.MakeCurrent(x->dc, x->glrc)) {
        fprintf(stderr, "hxui win32: wglCreateContext failed (%lu)\n", (unsigned long)GetLastError());
        return -1;
    }
    { void *p = getproc("wglSwapIntervalEXT"); memcpy(&W.SwapIntervalEXT, &p, sizeof p); }
    if (W.SwapIntervalEXT) W.SwapIntervalEXT(1);
    return 0;
}

static WCHAR *wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s ? s : "", -1, NULL, 0);
    WCHAR *w = malloc(sizeof(WCHAR) * (size_t)(n > 0 ? n : 1));
    if (w) { w[0] = 0; MultiByteToWideChar(CP_UTF8, 0, s ? s : "", -1, w, n); }
    return w;
}

static int p_open(hxu *ui, const hxu_desc *d) {
    if (load()) return -1;
    wd *x = calloc(1, sizeof *x);
    if (!x) return -1;
    ui->pd = x;
    InitializeCriticalSection(&x->mtx);
    x->flags = d->flags;
    if (!(x->wake = CreateEventW(NULL, FALSE, FALSE, NULL))) return -1;

    HINSTANCE inst = GetModuleHandleW(NULL);
    static ATOM cls;
    if (!cls) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof wc);
        wc.cbSize = sizeof wc;
        wc.style = CS_OWNDC;
        wc.lpfnWndProc = wndproc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));      /* the app's own icon resource, if any */
        wc.lpszClassName = L"hxui";
        if (!(cls = RegisterClassExW(&wc))) { fprintf(stderr, "hxui win32: RegisterClassEx failed\n"); return -1; }
    }
    WCHAR *title = wide(d->title ? d->title : "hxui");
    /* hidden first: its DPI decides its size */
    if (x->flags & HXU_WIN_TRANSPARENT) x->flags |= HXU_WIN_UNDECORATED;
    DWORD ex = (x->flags & HXU_WIN_TRANSPARENT) ? WS_EX_LAYERED | WS_EX_APPWINDOW : 0;
    x->hwnd = CreateWindowExW(ex, L"hxui", title ? title : L"hxui", style_of(x->flags), CW_USEDEFAULT, CW_USEDEFAULT,
                              320, 240, NULL, NULL, inst, ui);
    free(title);
    if (!x->hwnd) { fprintf(stderr, "hxui win32: CreateWindowEx failed (%lu)\n", (unsigned long)GetLastError()); return -1; }
    x->dc = GetDC(x->hwnd);

    const char *env = getenv("HXU_DPI");
    UINT sys = dpi_of(x->hwnd);
    ui->dpi = env && atof(env) > 0 ? (float)atof(env) : d->dpi > 0 ? d->dpi : (float)sys;
    MONITORINFO mi;
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(MonitorFromWindow(x->hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
    int ox, oy, ow, oh;
    if (x->flags & HXU_WIN_FULLSCREEN) {
        ox = mi.rcMonitor.left; oy = mi.rcMonitor.top;
        ow = ui->w_px = mi.rcMonitor.right - mi.rcMonitor.left;
        oh = ui->h_px = mi.rcMonitor.bottom - mi.rcMonitor.top;
    } else {
        float ppu = ui->dpi / 96.0f / (float)(1 << HXU_GRAIN);
        ui->w_px = (int)((float)(d->width ? d->width : HXU_DP(640)) * ppu + 0.5f);
        ui->h_px = (int)((float)(d->height ? d->height : HXU_DP(480)) * ppu + 0.5f);
        outer(x, ui->w_px, ui->h_px, sys, &ow, &oh);
        RECT a = mi.rcWork;                                    /* centred on the screen */
        ox = a.left + ((a.right - a.left) - ow) / 2;
        oy = a.top + ((a.bottom - a.top) - oh) / 2;
        if (ox < a.left) ox = a.left;
        if (oy < a.top) oy = a.top;
    }
    SetWindowPos(x->hwnd, NULL, ox, oy, ow, oh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    x->pend_w = 0;                                             /* ours already */

    if (gl_up(x)) return -1;
    if (hxu_gles2_init(ui, getproc)) {
        fprintf(stderr, "hxui win32: this GL can't run the renderer; it needs OpenGL 2.0 or later "
                        "(is a GPU driver installed?)\n");
        return -1;
    }
    ui->gfx = &hxu_gles2;
    if (x->flags & HXU_WIN_TRANSPARENT) hxu_gles2_offscreen(ui, 1);   /* read back each frame, not swapped */
    ShowWindow(x->hwnd, SW_SHOW);
    SetForegroundWindow(x->hwnd);
    if (getenv("HXU_VERBOSE")) fprintf(stderr, "hxui win32: %s, %.0f dpi\n", hxu_gles2_renderer(ui), ui->dpi);
    return 0;
}

static void current(wd *x);

static void p_close(hxu *ui) {
    wd *x = WD(ui);
    if (!x) return;
    current(x);
    if (ui->gd) hxu_gles2_done(ui);
    if (x->dib) { SelectObject(x->mem, x->old); DeleteObject(x->dib); }
    if (x->mem) DeleteDC(x->mem);
    if (x->glrc) { W.MakeCurrent(NULL, NULL); W.DeleteContext(x->glrc); }
    if (x->hwnd) {
        SetWindowLongPtrW(x->hwnd, GWLP_USERDATA, 0);       /* no more messages to us */
        if (x->dc) ReleaseDC(x->hwnd, x->dc);
        DestroyWindow(x->hwnd);
    }
    if (x->wake) CloseHandle(x->wake);
    DeleteCriticalSection(&x->mtx);
    free(x);
    ui->pd = NULL;
}

/* ---- the loop ----------------------------------------------------------------- */
static void p_pump(hxu *ui) {
    wd *x = WD(ui);
    MSG m;
    current(x);
    x->pumping = 1;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
        if (x->pend_drag) {                    /* begin_move/resize from a handler: Windows takes the drag now */
            int hit = x->pend_drag;
            POINT p;
            x->pend_drag = 0;
            GetCursorPos(&p);
            ui->buttons = 0;                   /* Windows has the release */
            ui->capture = NULL;
            x->down = 0;
            ReleaseCapture();
            SendMessageW(x->hwnd, WM_NCLBUTTONDOWN, (WPARAM)hit, MAKELPARAM(p.x, p.y));
        }
    }
    x->pumping = 0;
    if (x->pend_w) { hxu_feed_resize(ui, x->pend_w, x->pend_h); x->pend_w = 0; }
}

static void p_wait(hxu *ui, int ms) {
    wd *x = WD(ui);
    MsgWaitForMultipleObjectsEx(1, &x->wake, ms < 0 ? INFINITE : (DWORD)ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
}

static void p_wake(hxu *ui) {
    wd *x = WD(ui);
    if (x && x->wake) SetEvent(x->wake);
}

/* a layered window's frame: read straight into a top-down bitmap, then to Windows */
static void layered(hxu *ui, wd *x) {
    int w = ui->w_px, h = ui->h_px;
    if (!x->mem) x->mem = CreateCompatibleDC(NULL);
    if (!x->dib || x->dib_w != w || x->dib_h != h) {
        if (x->dib) { SelectObject(x->mem, x->old); DeleteObject(x->dib); x->dib = NULL; }
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;                       /* top row first */
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void *bits = NULL;
        x->dib = CreateDIBSection(x->mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (!x->dib) return;
        x->old = SelectObject(x->mem, x->dib);
        x->bits = bits;
        x->dib_w = w; x->dib_h = h;
    }
    if (ui->gfx->read(ui, x->bits)) return;
    GdiFlush();
    POINT src = { 0, 0 };
    SIZE size = { w, h };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(x->hwnd, NULL, NULL, &size, x->mem, &src, 0, &bf, ULW_ALPHA);
    if (W.DwmFlush && SUCCEEDED(W.DwmFlush())) return;    /* paced by the compositor */
    Sleep(15);
}

static void p_present(hxu *ui) {
    wd *x = WD(ui);
    if (x->flags & HXU_WIN_TRANSPARENT) layered(ui, x);
    else SwapBuffers(x->dc);
}

static uintptr_t p_handle(hxu *ui) { return WD(ui) ? (uintptr_t)WD(ui)->hwnd : 0; }

/* several windows in one program: each frame, make this one's context current */
static void current(wd *x) {
    if (x->glrc && (!W.GetCurrentContext || W.GetCurrentContext() != x->glrc)) W.MakeCurrent(x->dc, x->glrc);
}

static void p_title(hxu *ui, const char *t) {
    WCHAR *w = wide(t);
    if (w) { SetWindowTextW(WD(ui)->hwnd, w); free(w); }
}

static void p_begin_move(hxu *ui) { WD(ui)->pend_drag = HTCAPTION; }

static void p_begin_resize(hxu *ui, int edges) {
    static const int hit[16] = {
        /* none */ 0, /* L */ HTLEFT, /* R */ HTRIGHT, 0, /* T */ HTTOP, /* TL */ HTTOPLEFT, /* TR */ HTTOPRIGHT, 0,
        /* B */ HTBOTTOM, /* BL */ HTBOTTOMLEFT, /* BR */ HTBOTTOMRIGHT, 0, 0, 0, 0, 0 };
    wd *x = WD(ui);
    if (hit[edges & 15] && !(x->flags & HXU_WIN_FIXED_SIZE)) x->pend_drag = hit[edges & 15];
}

static void p_lock(hxu *ui) { EnterCriticalSection(&WD(ui)->mtx); }
static void p_unlock(hxu *ui) { LeaveCriticalSection(&WD(ui)->mtx); }
static uintptr_t p_self(void) { return (uintptr_t)GetCurrentThreadId(); }
static uint64_t p_now(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)(c.QuadPart / f.QuadPart) * 1000000u + (uint64_t)(c.QuadPart % f.QuadPart) * 1000000u / (uint64_t)f.QuadPart;
}

/* ---- cursor and clipboard ------------------------------------------------------ */
static void p_cursor(hxu *ui, int shape) {
    wd *x = WD(ui);
    x->cursor = shape;
    POINT p;
    RECT r;
    if (GetCursorPos(&p) && ScreenToClient(x->hwnd, &p) && GetClientRect(x->hwnd, &r) && PtInRect(&r, p))
        SetCursor(cursor_of(shape));                    /* now, not at the next mouse move */
}

static int open_clip(HWND h) {                          /* another program may hold it for a moment */
    for (int i = 0; i < 10; i++) { if (OpenClipboard(h)) return 1; Sleep(5); }
    return 0;
}

static int p_clip_set(hxu *ui, const char *utf8, size_t n) {
    wd *x = WD(ui);
    if (n > INT_MAX) return -1;
    int wn = n ? MultiByteToWideChar(CP_UTF8, 0, utf8, (int)n, NULL, 0) : 0;
    if (n && wn <= 0) return -1;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(WCHAR) * ((size_t)wn + 1));
    if (!g) return -1;
    WCHAR *w = GlobalLock(g);
    if (wn) MultiByteToWideChar(CP_UTF8, 0, utf8, (int)n, w, wn);
    w[wn] = 0;
    GlobalUnlock(g);
    if (!open_clip(x->hwnd)) { GlobalFree(g); return -1; }
    EmptyClipboard();
    int ok = SetClipboardData(CF_UNICODETEXT, g) != NULL;   /* the clipboard owns g now */
    CloseClipboard();
    if (!ok) { GlobalFree(g); return -1; }
    return 0;
}

static char *p_clip_get(hxu *ui, size_t *len) {
    wd *x = WD(ui);
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !open_clip(x->hwnd)) return NULL;
    char *out = NULL;
    HANDLE g = GetClipboardData(CF_UNICODETEXT);
    const WCHAR *w = g ? GlobalLock(g) : NULL;
    if (w) {
        int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);   /* with the NUL */
        if (n > 0 && (out = HXU_MALLOC((size_t)n))) {
            WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL);
            if (len) *len = (size_t)n - 1;
        }
        GlobalUnlock(g);
    }
    CloseClipboard();
    return out;
}

const hxu_plat hxu_platform = {
    "win32", p_open, p_close, p_pump, p_wait, p_wake, p_present, p_title, p_begin_move, p_begin_resize,
    p_lock, p_unlock, p_self, p_now, p_handle, NULL, NULL,  /* GPU pictures: not yet (D3D11 interop) */
    p_clip_set, p_clip_get, p_cursor,
    NULL               /* the screen: the desktop's to turn off */
};
