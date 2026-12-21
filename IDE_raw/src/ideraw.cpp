// ideraw.cpp -- DNG / camera RAW decode plug-in (IDP) for ACDSee 3.1.
//
// Backend: 32-bit LibRaw 0.22.3 (decode-only, in-process).
// No encoding, no IEP_* exports.
//
// IDP contract (same as IDE_WEBP / IDE_HEIC / IDE_AVIF / IDE_JXL):
//   - ACDSee 3.1 takes the one-shot IDP_PageDecode path.
//   - PageDecode out+0x04 is a BITMAPINFOHEADER + 24bpp BGR pixels.
//   - imageInfo is never memset; +0x1C onward is host data.
//   - GetPageInfo requires a valid page number.
//
// This plugin deliberately uses the direct one-shot display path:
// LibRaw decodes a whole raw frame (unpack + dcraw_process); there is no
// streaming "first row" API, so Step row streaming is not faked here.

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

#include "libraw/libraw.h"

#define RAW_MAGIC 0x57415221UL /* 'WAR!' */
#define RAW_MAX_PIXELS 64000000u
#define RAW_MAX_DIM 16384
#define RAW_MAX_INPUT (256u * 1024u * 1024u)

static HINSTANCE g_hinst;
static int g_inited;
static char g_dir[MAX_PATH];

static const char *g_disp = "DNG/RAW (LibRaw)";

/* Registered extensions. Keep each extension <= 4 ASCII chars; all are
 * upper-case for ACDSee 3.1 (same as the other image plug-ins). */
static const char *g_exts[] = {
    "DNG",
    "CR2", "CR3", "CRW",
    "NEF", "NRW",
    "ARW", "SR2", "SRF",
    "ORF", "RAF", "PEF",
    "RW2", "RWL", "MRW",
    "DCR", "KDC", "X3F",
    "ERF", "MEF", "MOS",
    "3FR", "IIQ", "FFF",
    "BAY", "RAW"
};
#define RAW_EXT_COUNT ((int)(sizeof(g_exts) / sizeof(g_exts[0])))

static unsigned char g_info[0x100];
/* ACDSee copies 0x50 bytes per extension record; +0x48/+0x4C are optional
 * icon/MIME fields and stay zero. Keep every record in its own 0x50 slot. */
static unsigned char g_info_ext[RAW_EXT_COUNT][0x50];
static char g_ext_storage[RAW_EXT_COUNT][8];

/* ---------------------------------------------------------------- */
/* logging                                                           */
/* ---------------------------------------------------------------- */
static void say(const char *fmt, ...)
{
    char p[MAX_PATH] = {0};
    if (!GetEnvironmentVariableA("LOCALAPPDATA", p, MAX_PATH))
        return;
    lstrcatA(p, "\\Temp\\RAW_IDP.log");
    FILE *f = fopen(p, "a");
    if (!f)
        return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

/* ---------------------------------------------------------------- */
/* extension helpers                                                 */
/* ---------------------------------------------------------------- */
static int has_registered_ext(const char *path)
{
    if (!path || !path[0])
        return 0;
    const char *base = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '\\' || *p == '/')
            base = p + 1;
    }
    const char *dot = strrchr(base, '.');
    if (!dot || !dot[1])
        return 0;
    char ext[8] = {0};
    int n = 0;
    for (const char *p = dot + 1; *p && n < 7; ++p) {
        char c = *p;
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        ext[n++] = c;
    }
    ext[n] = 0;
    for (int i = 0; i < RAW_EXT_COUNT; ++i) {
        if (strcmp(ext, g_exts[i]) == 0)
            return 1;
    }
    return 0;
}

static void ext4_for_path(const char *path, char out[5])
{
    memset(out, 0, 5);
    if (!path) {
        memcpy(out, "RAW", 3);
        return;
    }
    const char *base = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '\\' || *p == '/')
            base = p + 1;
    }
    const char *dot = strrchr(base, '.');
    if (!dot || !dot[1]) {
        memcpy(out, "RAW", 3);
        return;
    }
    unsigned char e[4] = {'R', 'A', 'W', 0};
    int n = 0;
    for (const char *p = dot + 1; *p && n < 4; ++p) {
        char c = *p;
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        e[n++] = (unsigned char)c;
    }
    if (n == 0) {
        memcpy(out, "RAW", 3);
        return;
    }
    memcpy(out, e, 4);
}

/* ---------------------------------------------------------------- */
/* plug-in info                                                      */
/* ---------------------------------------------------------------- */
static void build_info(void)
{
    memset(g_info, 0, sizeof(g_info));
    memset(g_info_ext, 0, sizeof(g_info_ext));
    memset(g_ext_storage, 0, sizeof(g_ext_storage));
    *(DWORD *)(g_info + 0x00) = 0;
    *(DWORD *)(g_info + 0x04) = 200;
    lstrcpynA((char *)g_info + 0x08, g_disp, 0x2B);
    *(DWORD *)(g_info + 0x34) = (DWORD)RAW_EXT_COUNT;
    *(DWORD *)(g_info + 0x38) = (DWORD)g_info_ext;
    *(DWORD *)(g_info + 0x3C) = (DWORD)RAW_EXT_COUNT;

    for (int i = 0; i < RAW_EXT_COUNT; ++i) {
        unsigned char *e = g_info_ext[i];
        lstrcpynA(g_ext_storage[i], g_exts[i], sizeof(g_ext_storage[i]));
        *(DWORD *)(e + 0x00) = 0;
        memcpy(e + 0x04, g_ext_storage[i], 4);
        lstrcpynA((char *)e + 0x08, g_disp, 0x24);
        memcpy(e + 0x30, g_ext_storage[i], 4);
        *(DWORD *)(e + 0x34) = 0;
        *(DWORD *)(e + 0x38) = (DWORD)g_ext_storage[i];
    }
}

/* ---------------------------------------------------------------- */
/* image object                                                      */
/* ---------------------------------------------------------------- */
typedef struct {
    DWORD magic;
    char path[MAX_PATH];
    char ext4[5];
    BYTE *src;
    DWORD srcSize;
    BYTE *pixels;          /* top-down BGR24, 4-byte aligned stride */
    DWORD stride;
    DWORD pixBytes;
    UINT width, height;
    int decoded;
    int emitted;
} RawImage;

static int decode_image(RawImage *img)
{
    if (img->decoded && img->pixels)
        return 0;
    if (!img->src || img->srcSize < 16)
        return -1;

    DWORD tStart = GetTickCount();
    try {
        LibRaw raw;
        int ret = raw.open_buffer(img->src, img->srcSize);
        if (ret != LIBRAW_SUCCESS) {
            say("  decode: open_buffer failed rc=%d (%s)", ret, libraw_strerror(ret));
            return -1;
        }
        say("  decode: make='%s' model='%s' dng=%u raw=%ux%u i=%ux%u flip=%d",
            raw.imgdata.idata.make, raw.imgdata.idata.model,
            (unsigned)raw.imgdata.idata.dng_version,
            (unsigned)raw.imgdata.sizes.raw_width,
            (unsigned)raw.imgdata.sizes.raw_height,
            (unsigned)raw.imgdata.sizes.iwidth,
            (unsigned)raw.imgdata.sizes.iheight,
            raw.imgdata.sizes.flip);

        raw.imgdata.params.output_bps = 8;
        raw.imgdata.params.output_color = 1;       /* sRGB */
        raw.imgdata.params.use_camera_wb = 1;      /* as-shot white balance */
        /* Keep LibRaw's default auto-bright and AHD quality. */

        DWORD t0 = GetTickCount();
        ret = raw.unpack();
        DWORD tUnpack = GetTickCount() - t0;
        if (ret != LIBRAW_SUCCESS) {
            say("  decode: unpack failed rc=%d (%s) ms=%lu",
                ret, libraw_strerror(ret), (unsigned long)tUnpack);
            return -1;
        }
        t0 = GetTickCount();
        ret = raw.dcraw_process();
        DWORD tProcess = GetTickCount() - t0;
        if (ret != LIBRAW_SUCCESS) {
            say("  decode: dcraw_process failed rc=%d (%s) ms=%lu",
                ret, libraw_strerror(ret), (unsigned long)tProcess);
            return -1;
        }

        int merr = 0;
        libraw_processed_image_t *im = raw.dcraw_make_mem_image(&merr);
        if (!im) {
            say("  decode: dcraw_make_mem_image failed rc=%d", merr);
            return -1;
        }

        UINT w = im->width;
        UINT h = im->height;
        int colors = im->colors;
        int bits = im->bits;
        say("  decode: libraw=%s %ux%u colors=%d bits=%d unpackMs=%lu processMs=%lu",
            LibRaw::version(), w, h, colors, bits,
            (unsigned long)tUnpack, (unsigned long)tProcess);

        if (w == 0 || h == 0 || w > RAW_MAX_DIM || h > RAW_MAX_DIM ||
            (uint64_t)w * (uint64_t)h > (uint64_t)RAW_MAX_PIXELS) {
            say("  decode: output too large %ux%u", w, h);
            LibRaw::dcraw_clear_mem(im);
            return -1;
        }
        if (w != img->width || h != img->height) {
            say("  decode: WARNING header dims %ux%u != decoded dims %ux%u",
                img->width, img->height, w, h);
        }

        DWORD stride = ((w * 3u) + 3u) & ~3u;
        size_t bytes = (size_t)stride * (size_t)h;
        BYTE *pix = (BYTE *)calloc(1, bytes);
        if (!pix) {
            LibRaw::dcraw_clear_mem(im);
            return -1004;
        }

        int bytesPerSample = (bits > 8) ? 2 : 1;
        size_t inStride = (size_t)w * (size_t)colors * (size_t)bytesPerSample;
        for (UINT y = 0; y < h; ++y) {
            const BYTE *sp = im->data + (size_t)y * inStride;
            BYTE *dp = pix + (size_t)y * stride;
            for (UINT x = 0; x < w; ++x) {
                unsigned r, g, b;
                if (colors >= 3) {
                    if (bytesPerSample == 2) {
                        const uint16_t *p = (const uint16_t *)sp + (size_t)x * colors;
                        r = p[0] >> 8;
                        g = p[1] >> 8;
                        b = p[2] >> 8;
                    } else {
                        const BYTE *p = sp + (size_t)x * colors;
                        r = p[0];
                        g = p[1];
                        b = p[2];
                    }
                } else {
                    if (bytesPerSample == 2) {
                        r = g = b = ((const uint16_t *)sp)[x] >> 8;
                    } else {
                        r = g = b = sp[x];
                    }
                }
                dp[x * 3 + 0] = (BYTE)b;
                dp[x * 3 + 1] = (BYTE)g;
                dp[x * 3 + 2] = (BYTE)r;
            }
        }
        LibRaw::dcraw_clear_mem(im);

        if (img->pixels)
            free(img->pixels);
        img->pixels = pix;
        img->stride = stride;
        img->pixBytes = (DWORD)bytes;
        img->width = w;
        img->height = h;
        img->decoded = 1;
        if (img->src) {
            free(img->src);
            img->src = NULL;
            img->srcSize = 0;
        }
        say("  decode: done %ux%u bytes=%lu totalMs=%lu",
            w, h, (unsigned long)img->pixBytes,
            (unsigned long)(GetTickCount() - tStart));
        return 0;
    } catch (...) {
        say("  decode: C++ exception");
        return -1004;
    }
}

/* ---------------------------------------------------------------- */
/* IDP exports                                                       */
/* ---------------------------------------------------------------- */
extern "C" __declspec(dllexport) int __stdcall IDP_Init(void *host)
{
    (void)host;
    if (g_inited)
        return 0;
    char mod[MAX_PATH];
    GetModuleFileNameA(g_hinst, mod, MAX_PATH);
    char *s = strrchr(mod, '\\');
    if (s) *s = 0;
    lstrcpynA(g_dir, mod, MAX_PATH);
    build_info();
    g_inited = 1;
    say("=== IDP_Init (LibRaw %s) host=%p dir=%s exts=%d",
        LibRaw::version(), host, g_dir, RAW_EXT_COUNT);
    return 0;
}

extern "C" __declspec(dllexport) int __stdcall IDP_GetPlugInInfo(void **ppInfo)
{
    if (!ppInfo)
        return -5;
    if (!g_inited)
        build_info();
    *ppInfo = g_info;
    return 0;
}

extern "C" __declspec(dllexport) int __stdcall IDP_OpenImage(void *openInfo, void **ppImage)
{
    if (ppImage) *ppImage = NULL;
    if (!openInfo)
        return -5;

    const char *path = *(const char **)((char *)openInfo + 0x04);
    BYTE *data = *(BYTE **)((char *)openInfo + 0x08);
    DWORD size = *(DWORD *)((char *)openInfo + 0x0C);
    say("IDP_OpenImage flags=%08lX path=%s data=%p size=%lu",
        (unsigned long)*(DWORD *)((char *)openInfo + 0x00),
        path ? path : "(null)", (void *)data, (unsigned long)size);

    if (!data || size < 16)
        return -1;
    if (size > RAW_MAX_INPUT) {
        say("  rejected oversized input: %lu", (unsigned long)size);
        return -1;
    }
    if (path && path[0] && !has_registered_ext(path)) {
        say("  rejected: extension not registered");
        return -1;
    }

    RawImage *img = (RawImage *)calloc(1, sizeof(RawImage));
    if (!img)
        return -1004;
    img->magic = RAW_MAGIC;
    if (path)
        lstrcpynA(img->path, path, MAX_PATH);
    ext4_for_path(path, img->ext4);
    img->src = (BYTE *)malloc(size);
    if (!img->src) {
        free(img);
        return -1004;
    }
    memcpy(img->src, data, size);
    img->srcSize = size;

    /* Header-only parse in OpenImage: keeps folder metadata/thumbnail probing
     * fast. Full unpack/demosaic happens lazily in IDP_PageDecode. */
    try {
        LibRaw raw;
        int ret = raw.open_buffer(img->src, img->srcSize);
        if (ret != LIBRAW_SUCCESS) {
            say("  open_buffer header failed rc=%d (%s)", ret, libraw_strerror(ret));
            free(img->src);
            free(img);
            return -1;
        }
        raw.adjust_sizes_info_only();
        UINT w = raw.imgdata.sizes.iwidth;
        UINT h = raw.imgdata.sizes.iheight;
        if (!w || !h) {
            w = raw.imgdata.sizes.width;
            h = raw.imgdata.sizes.height;
        }
        if (!w || !h || w > RAW_MAX_DIM || h > RAW_MAX_DIM ||
            (uint64_t)w * (uint64_t)h > (uint64_t)RAW_MAX_PIXELS) {
            say("  rejected dimensions/unsupported: %ux%u raw=%ux%u make='%s' model='%s'",
                w, h, (unsigned)raw.imgdata.sizes.raw_width,
                (unsigned)raw.imgdata.sizes.raw_height,
                raw.imgdata.idata.make, raw.imgdata.idata.model);
            free(img->src);
            free(img);
            return -1;
        }
        img->width = w;
        img->height = h;
        say("  header ok: ext4='%.4s' make='%s' model='%s' dng=%u raw=%ux%u out=%ux%u flip=%d",
            img->ext4, raw.imgdata.idata.make, raw.imgdata.idata.model,
            (unsigned)raw.imgdata.idata.dng_version,
            (unsigned)raw.imgdata.sizes.raw_width,
            (unsigned)raw.imgdata.sizes.raw_height,
            w, h, raw.imgdata.sizes.flip);
    } catch (...) {
        say("  open_buffer header exception");
        free(img->src);
        free(img);
        return -1004;
    }

    *ppImage = img;
    return 0;
}

static void fill_page(void *out, const RawImage *img)
{
    if (!out) return;
    *(DWORD *)((char *)out + 0x00) = 1;
    *(DWORD *)((char *)out + 0x04) = img->width;
    *(DWORD *)((char *)out + 0x08) = img->height;
    *(DWORD *)((char *)out + 0x0C) = 8;
    *(DWORD *)((char *)out + 0x10) = 3;
}

extern "C" __declspec(dllexport) int __stdcall IDP_GetImageInfo(void *h, void *out)
{
    RawImage *img = (RawImage *)h;
    if (!img || img->magic != RAW_MAGIC || !out)
        return -5;
    *(DWORD *)((char *)out + 0x00) = 0;
    memcpy((char *)out + 0x04, img->ext4, 4);
    *(DWORD *)((char *)out + 0x08) = img->width;
    *(DWORD *)((char *)out + 0x0C) = img->height;
    *(DWORD *)((char *)out + 0x10) = 8;
    *(DWORD *)((char *)out + 0x14) = 3;
    *(DWORD *)((char *)out + 0x18) = 1;
    say("IDP_GetImageInfo -> %ux%u ext4='%.4s' frames=1", img->width, img->height, img->ext4);
    return 0;
}

extern "C" __declspec(dllexport) int __stdcall IDP_GetPageInfo(void *h, int page, void *out)
{
    RawImage *img = (RawImage *)h;
    if (!img || img->magic != RAW_MAGIC || !out)
        return -5;
    if (page < 0 || page >= 1)
        return -2;
    fill_page(out, img);
    return 0;
}

extern "C" __declspec(dllexport) int __stdcall IDP_PageDecodeStart(void *h, void *pageDesc, void *out)
{
    RawImage *img = (RawImage *)h;
    if (!img || img->magic != RAW_MAGIC)
        return -5;
    if (pageDesc)
        say("IDP_PageDecodeStart page=%lu",
            (unsigned long)*(DWORD *)((char *)pageDesc + 0x20));
    if (out) {
        DWORD *q = (DWORD *)out;
        say("IDP_PageDecodeStart out=%p 00=%08lX 14=%lu 18=%lu 1C=%lu 20=%lu",
            out, (unsigned long)q[0], (unsigned long)q[5],
            (unsigned long)q[6], (unsigned long)q[7], (unsigned long)q[8]);
    }
    img->emitted = 0;
    return -4; /* force one-shot IDP_PageDecode, as ACDSee 3.1 expects */
}

extern "C" __declspec(dllexport) int __stdcall IDP_PageDecodeStep(void *state, void *info)
{
    RawImage *img = (RawImage *)state;
    if (!img || img->magic != RAW_MAGIC || !info)
        return -5;
    if (!img->decoded) {
        int r = decode_image(img);
        if (r) return r;
    }
    if ((UINT)img->emitted >= img->height)
        return 1;
    img->emitted++;
    *(DWORD *)((char *)info + 0x08) = 0;
    *(DWORD *)((char *)info + 0x0C) = img->width;
    *(DWORD *)((char *)info + 0x10) = img->emitted;
    *(void **)((char *)info + 0x14) = img->pixels;
    *(DWORD *)((char *)info + 0x18) = img->emitted;
    *(DWORD *)((char *)info + 0x1C) = img->height;
    *(DWORD *)((char *)info + 0x20) = img->emitted;
    *(DWORD *)((char *)info + 0x24) = img->height;
    return 0;
}

extern "C" __declspec(dllexport) int __stdcall IDP_PageDecodeStop(void *state)
{
    (void)state;
    return 0;
}

extern "C" __declspec(dllexport) int __stdcall IDP_PageDecode(void *h, void *pageDesc, void *out)
{
    RawImage *img = (RawImage *)h;
    if (!img || img->magic != RAW_MAGIC || !out)
        return -5;
    if (pageDesc) {
        DWORD p = *(DWORD *)((char *)pageDesc + 0x20);
        if (p > 1)
            return -2;
    }
    if (!img->decoded) {
        int r = decode_image(img);
        if (r)
            return (r == -1004) ? -3 : r;
    }
    if (!img->pixels)
        return -3;

    DWORD *q = (DWORD *)out;
    int conversion = (q[8] == 0 && q[9] == 0 && q[10] == 0);
    if (pageDesc)
        say("IDP_PageDecode page=%lu",
            (unsigned long)*(DWORD *)((char *)pageDesc + 0x20));
    say("IDP_PageDecode out=%p 20=%lu 24=%lu 28=%lu 2C=%lu 3C=%lu mode=%s",
        out, (unsigned long)q[8], (unsigned long)q[9],
        (unsigned long)q[10], (unsigned long)q[11], (unsigned long)q[15],
        conversion ? "convert/white" : "display/checker");

    DWORD stride = img->stride;
    DWORD bytes = img->pixBytes;
    BYTE *bmp = (BYTE *)GlobalAlloc(GMEM_FIXED | GMEM_ZEROINIT, 0x28 + bytes);
    if (!bmp)
        return -3;
    BITMAPINFOHEADER *bi = (BITMAPINFOHEADER *)bmp;
    bi->biSize = 0x28;
    bi->biWidth = (LONG)img->width;
    bi->biHeight = (LONG)img->height;
    bi->biPlanes = 1;
    bi->biBitCount = 24;
    bi->biCompression = BI_RGB;
    bi->biSizeImage = bytes;
    for (UINT y = 0; y < img->height; ++y)
        memcpy(bmp + 0x28 + (size_t)(img->height - 1 - y) * stride,
               img->pixels + (size_t)y * stride, stride);
    *(void **)((char *)out + 0x04) = bmp;
    say("IDP_PageDecode -> DIB %ux%u stride=%lu", img->width, img->height,
        (unsigned long)stride);
    return 0;
}

extern "C" __declspec(dllexport) int __stdcall IDP_CloseImage(void *h)
{
    RawImage *img = (RawImage *)h;
    if (!img || img->magic != RAW_MAGIC)
        return 0;
    if (img->pixels)
        free(img->pixels);
    if (img->src)
        free(img->src);
    img->magic = 0;
    free(img);
    return 0;
}

extern "C" __declspec(dllexport) int __stdcall IDP_Help(void *a, int mode, void *c)
{
    (void)a; (void)mode; (void)c;
    char msg[512];
    wsprintfA(msg, "DNG / camera RAW decode plug-in for ACDSee 3.x\r\n"
                   "Backend: LibRaw %s (decode-only)\r\n"
                   "Output: 24bpp BGR, direct one-shot IDP_PageDecode",
              LibRaw::version());
    MessageBoxA(NULL, msg, "IDE_RAW", MB_OK);
    return 0;
}

extern "C" __declspec(dllexport) int __stdcall IDP_ShowPlugInDialog(void *a)
{
    (void)a;
    char msg[512];
    wsprintfA(msg, "DNG / camera RAW decode plug-in\r\n\r\n"
                   "Backend: LibRaw %s\r\n"
                   "Supported extensions: %d\r\n"
                   "Decode mode: one-shot (IDP_PageDecode)",
              LibRaw::version(), RAW_EXT_COUNT);
    MessageBoxA(NULL, msg, "IDE_RAW", MB_OK | MB_ICONINFORMATION);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    (void)r;
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = h;
        DisableThreadLibraryCalls(h);
    }
    return TRUE;
}