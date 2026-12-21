#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "svg_bridge.h"

typedef unsigned int u32_t;
typedef int i32_t;

typedef u32_t (__cdecl *fn_version)(void);
typedef i32_t (__cdecl *fn_measure)(const BYTE *, size_t, u32_t *, u32_t *);
typedef i32_t (__cdecl *fn_parse)(const BYTE *, size_t, void **);
typedef void (__cdecl *fn_cancel)(void);
typedef i32_t (__cdecl *fn_render)(void *, u32_t, u32_t, void **);
typedef i32_t (__cdecl *fn_render_cancel)(void *, u32_t, u32_t, void **, const volatile LONG *);
typedef const BYTE *(__cdecl *fn_pix_data)(const void *);
typedef u32_t (__cdecl *fn_pix_u32)(const void *);
typedef size_t (__cdecl *fn_pix_stride)(const void *);
typedef void (__cdecl *fn_free)(void *);

static CRITICAL_SECTION g_cs;
static int g_cs_ready;
static HMODULE g_mod;
static int g_load_attempted;
static int g_load_result;
static char g_dir[MAX_PATH];
static char g_err[512];
static fn_version p_version;
static fn_measure p_measure;
static fn_parse p_parse;
static fn_cancel p_cancel;
static fn_render p_render;
static fn_render_cancel p_render_cancel;
static fn_pix_data p_pix_data;
static fn_pix_u32 p_pix_width;
static fn_pix_u32 p_pix_height;
static fn_pix_stride p_pix_stride;
static fn_pix_u32 p_pix_premul;
static fn_free p_pix_free;
static fn_free p_doc_free;

static void set_error(const char *msg, DWORD last)
{
    if (last) {
        wsprintfA(g_err, "%s (Win32 %lu)", msg, (unsigned long)last);
    } else {
        lstrcpynA(g_err, msg, sizeof(g_err));
    }
}

void svg_bridge_init(const char *plugin_dir)
{
    if (!g_cs_ready) {
        InitializeCriticalSection(&g_cs);
        g_cs_ready = 1;
    }
    EnterCriticalSection(&g_cs);
    if (plugin_dir) {
        lstrcpynA(g_dir, plugin_dir, MAX_PATH);
    }
    g_load_attempted = 0;
    g_load_result = 0;
    g_err[0] = 0;
    if (g_mod) {
        FreeLibrary(g_mod);
        g_mod = NULL;
    }
    LeaveCriticalSection(&g_cs);
}

static int load_core(void)
{
    if (!g_cs_ready) {
        InitializeCriticalSection(&g_cs);
        g_cs_ready = 1;
    }

    EnterCriticalSection(&g_cs);
    if (g_load_attempted) {
        int r = g_load_result;
        LeaveCriticalSection(&g_cs);
        return r;
    }
    g_load_attempted = 1;

    char path[MAX_PATH * 2];
    if (g_dir[0]) {
        wsprintfA(path, "%s\\svg_core.dll", g_dir);
    } else {
        lstrcpynA(path, "svg_core.dll", sizeof(path));
    }

    g_mod = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_mod) {
        set_error("cannot load svg_core.dll", GetLastError());
        g_load_result = -101;
        LeaveCriticalSection(&g_cs);
        return g_load_result;
    }

    p_version = (fn_version)GetProcAddress(g_mod, "svg_core_version");
    p_measure = (fn_measure)GetProcAddress(g_mod, "svg_measure");
    p_parse = (fn_parse)GetProcAddress(g_mod, "svg_parse");
    p_cancel = (fn_cancel)GetProcAddress(g_mod, "svg_cancel_render");
    p_render = (fn_render)GetProcAddress(g_mod, "svg_render");
    p_render_cancel = (fn_render_cancel)GetProcAddress(g_mod, "svg_render_cancellable");
    p_pix_data = (fn_pix_data)GetProcAddress(g_mod, "svg_pixmap_data");
    p_pix_width = (fn_pix_u32)GetProcAddress(g_mod, "svg_pixmap_width");
    p_pix_height = (fn_pix_u32)GetProcAddress(g_mod, "svg_pixmap_height");
    p_pix_stride = (fn_pix_stride)GetProcAddress(g_mod, "svg_pixmap_stride");
    p_pix_premul = (fn_pix_u32)GetProcAddress(g_mod, "svg_pixmap_is_premultiplied");
    p_pix_free = (fn_free)GetProcAddress(g_mod, "svg_pixmap_free");
    p_doc_free = (fn_free)GetProcAddress(g_mod, "svg_doc_free");

    if (!p_version || !p_measure || !p_parse || !p_render ||
        !p_pix_data || !p_pix_width || !p_pix_height || !p_pix_stride ||
        !p_pix_premul || !p_pix_free || !p_doc_free) {
        set_error("svg_core.dll is missing required exports", 0);
        FreeLibrary(g_mod);
        g_mod = NULL;
        g_load_result = -102;
        LeaveCriticalSection(&g_cs);
        return g_load_result;
    }

    u32_t ver = p_version();
    if ((ver >> 16) != 1) {
        wsprintfA(g_err, "unsupported svg_core version 0x%08lX", (unsigned long)ver);
        FreeLibrary(g_mod);
        g_mod = NULL;
        g_load_result = -103;
        LeaveCriticalSection(&g_cs);
        return g_load_result;
    }

    g_load_result = 0;
    LeaveCriticalSection(&g_cs);
    return 0;
}

int svg_bridge_measure(const BYTE *data, DWORD size, UINT *width, UINT *height)
{
    if (!data || !width || !height) {
        set_error("invalid measure arguments", 0);
        return -1;
    }
    int lr = load_core();
    if (lr != 0)
        return lr;
    u32_t w = 0, h = 0;
    int r = p_measure(data, (size_t)size, &w, &h);
    if (r != 0) {
        wsprintfA(g_err, "svg_measure failed (%d)", r);
        return r;
    }
    *width = (UINT)w;
    *height = (UINT)h;
    return 0;
}

static int render_rgba_impl(const BYTE *data, DWORD size, UINT width, UINT height,
                            void **pixmap,
                            const BYTE **rgba, UINT *out_w, UINT *out_h,
                            UINT *premultiplied, volatile LONG *cancel_flag)
{
    if (!data || !pixmap || !rgba || !out_w || !out_h || !premultiplied) {
        set_error("invalid render arguments", 0);
        return -1;
    }
    *pixmap = NULL;
    *rgba = NULL;
    *out_w = 0;
    *out_h = 0;
    *premultiplied = 0;

    int lr = load_core();
    if (lr != 0)
        return lr;

    if (cancel_flag && *cancel_flag) {
        set_error("render cancelled", 0);
        return -120;
    }
    void *doc = NULL;
    int r = p_parse(data, (size_t)size, &doc);
    if (r != 0 || !doc) {
        wsprintfA(g_err, "svg_parse failed (%d)", r);
        return r ? r : -2;
    }
    if (cancel_flag && *cancel_flag) {
        p_doc_free(doc);
        set_error("render cancelled", 0);
        return -120;
    }

    void *pix = NULL;
    if (cancel_flag && p_render_cancel)
        r = p_render_cancel(doc, (u32_t)width, (u32_t)height, &pix, cancel_flag);
    else
        r = p_render(doc, (u32_t)width, (u32_t)height, &pix);
    p_doc_free(doc);
    if (r != 0 || !pix) {
        wsprintfA(g_err, "svg_render failed (%d)", r);
        return r ? r : -3;
    }

    const BYTE *ptr = p_pix_data(pix);
    u32_t pw = p_pix_width(pix);
    u32_t ph = p_pix_height(pix);
    u32_t pm = p_pix_premul(pix);
    size_t stride = p_pix_stride(pix);
    if (!ptr || pw == 0 || ph == 0 || stride < (size_t)pw * 4) {
        p_pix_free(pix);
        set_error("svg_core returned invalid pixmap", 0);
        return -3;
    }

    *pixmap = pix;
    *rgba = ptr;
    *out_w = (UINT)pw;
    *out_h = (UINT)ph;
    *premultiplied = (UINT)pm;
    return 0;
}

int svg_bridge_render_rgba(const BYTE *data, DWORD size, UINT width, UINT height,
                           void **pixmap,
                           const BYTE **rgba, UINT *out_w, UINT *out_h,
                           UINT *premultiplied)
{
    return render_rgba_impl(data, size, width, height, pixmap, rgba, out_w, out_h,
                            premultiplied, NULL);
}

int svg_bridge_render_rgba_cancel(const BYTE *data, DWORD size, UINT width, UINT height,
                                  void **pixmap,
                                  const BYTE **rgba, UINT *out_w, UINT *out_h,
                                  UINT *premultiplied, volatile LONG *cancel_flag)
{
    return render_rgba_impl(data, size, width, height, pixmap, rgba, out_w, out_h,
                            premultiplied, cancel_flag);
}

void svg_bridge_pixmap_free(void *pixmap)
{
    if (pixmap && p_pix_free)
        p_pix_free(pixmap);
}

void svg_bridge_cancel_pending(void)
{
    if (p_cancel)
        p_cancel();
}

const char *svg_bridge_error(void)
{
    return g_err[0] ? g_err : "unknown error";
}