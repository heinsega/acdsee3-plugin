// idewebp_lw.c -- WebP decode plug-in (IDP) for ACDSee 3.x, libwebp backend.
//
// Same IDP contract as idewebp.c (WIC backend); only the decode backend differs,
// so the two builds are interchangeable: install one or the other as
// PlugIns\IDE_WEBP.apl.  libwebp is compiled into the DLL statically, so this
// build does not need Microsoft.WebpImageExtension.
//
// IDP contract (reverse engineered, see IDP接口逆向笔记.md):
//   Init(host) / GetPlugInInfo(&info) / OpenImage(openInfo,&img)
//   GetImageInfo(img,out) / GetPageInfo(img,page,out)
//   PageDecodeStart(img,pageDesc,out)  -> must fill out: +0=1 +0x14=w +0x18=h +0x1C=24
//   PageDecodeStep(state,info)         -> one row per call, +0x10/18/20 = rows done
//   PageDecodeStop(state) / CloseImage(img)
//   imageInfo must NOT be memset: from +0x1C on it holds the host's openInfo copy.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "webp/decode.h"
#include "webp/encode.h"
#include "webp/demux.h"

#define WEBP_MAX_INPUT (256u * 1024u * 1024u)
#define WEBP_MAX_DIM 16384u
#define WEBP_MAX_PIXELS 100000000u

static DWORD dib_stride(UINT w, UINT bpp) { return ((((DWORD)w * bpp) + 31) / 32) * 4; }

/* Photoshop-style transparency checkerboard: 16x16 px, #FFFFFF / #CCCCCC. */
static BYTE lw_checker_bg(int x, int y)
{
    return (BYTE)((((x >> 4) ^ (y >> 4)) & 1) ? 255 : 204);
}
static BYTE lw_over_checker(unsigned src, unsigned a, int x, int y)
{
    unsigned bg = lw_checker_bg(x, y);
    return (BYTE)((src * a + bg * (255u - a) + 127u) / 255u);
}
static BYTE lw_over_white(unsigned src, unsigned a)
{
    return (BYTE)((src * a + 255u * (255u - a) + 127u) / 255u);
}
static HINSTANCE g_hinst;
static int g_inited;
static char g_dir[MAX_PATH];

/* ---------------------------------------------------------------- */
/* logging                                                           */
/* ---------------------------------------------------------------- */
static FILE *open_log(void)
{
    char p[MAX_PATH] = {0};
    if (GetEnvironmentVariableA("LOCALAPPDATA", p, MAX_PATH) > 0)
        lstrcatA(p, "\\Temp\\WEBP_IDP.log");
    else
        lstrcpyA(p, "C:\\WEBP_IDP.log");
    return fopen(p, "a");
}

static void say(const char *fmt, ...)
{
    FILE *f = open_log();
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
/* plug-in info                                                      */
/* ---------------------------------------------------------------- */
static unsigned char g_info[0x100];
/* ACDSee copies 0x50 bytes per extension entry; +0x48 is the icon index and
 * +0x4C the MIME string pointer. Must be a full 0x50-byte zeroed buffer. */
static unsigned char g_ext[0x50];
static char g_extName[8] = "WEBP";
static char g_disp[0x2C] = "WebP (\xCD\xBC\xCF\xF1\xBD\xE2\xC2\xEB)";

static void build_info(void)
{
    memset(g_info, 0, sizeof(g_info));
    memset(g_ext, 0, sizeof(g_ext));
    *(DWORD *)(g_info + 0x00) = 0;
    *(DWORD *)(g_info + 0x04) = 200;
    lstrcpynA((char *)g_info + 0x08, g_disp, 0x2B);
    *(DWORD *)(g_info + 0x34) = 1;
    *(DWORD *)(g_info + 0x38) = (DWORD)g_ext;
    *(DWORD *)(g_info + 0x3C) = 1;

    *(DWORD *)(g_ext + 0x00) = 0;
    lstrcpynA((char *)g_ext + 0x04, g_extName, 5);
    lstrcpynA((char *)g_ext + 0x08, g_disp, 0x24);
    lstrcpynA((char *)g_ext + 0x30, g_extName, 5);
    *(DWORD *)(g_ext + 0x34) = 0;
    *(DWORD *)(g_ext + 0x38) = (DWORD)g_extName;
}

/* ---------------------------------------------------------------- */
/* image object                                                      */
/* ---------------------------------------------------------------- */
typedef struct {
    DWORD magic;
    char path[MAX_PATH];
    BYTE *src;             /* copy of the file bytes (owned) */
    DWORD srcSize;
    BYTE *pixels;          /* BGR24 display, checkerboard-composited (owned) */
    BYTE *pixels_white;    /* BGR24 conversion, white-composited */
    DWORD pixBytes;
    DWORD stride;
    UINT width, height;
    UINT frames;
    int hasAlpha;
    int rawWebP;
    UINT page;
    int emitted;
} WebpImage;
#define WEBP_MAGIC 0x574C5745UL   /* 'EWLW' */

static int webp_has_alpha(const BYTE *d, DWORD n)
{
    if (!d || n < 21)
        return 0;
    if (memcmp(d, "RIFF", 4) != 0 || memcmp(d + 8, "WEBP", 4) != 0)
        return 0;
    if (memcmp(d + 12, "VP8X", 4) == 0)
        return (d[20] & 0x10) ? 1 : 0;
    return 0;
}

/* decode one frame to BGRA; frame 0 of a still image uses the simple API */
static BYTE *decode_bgra(WebpImage *img, UINT page, int *outW, int *outH)
{
    if (img->srcSize == 0)
        return NULL;

    if (img->frames <= 1) {
        int w = 0, h = 0;
        BYTE *rgba = WebPDecodeBGRA(img->src, img->srcSize, &w, &h);
        img->rawWebP = 1;
        if (!rgba)
            return NULL;
        *outW = w;
        *outH = h;
        return rgba;
    }

    /* animation: walk frames with the anim decoder, keep the requested one */
    WebPAnimDecoderOptions opt;
    WebPAnimDecoderOptionsInit(&opt);
    opt.color_mode = MODE_BGRA;
    WebPData data = { img->src, img->srcSize };
    WebPAnimDecoder *dec = WebPAnimDecoderNew(&data, &opt);
    if (!dec)
        return NULL;
    BYTE *result = NULL;
    int timestamp = 0;
    UINT idx = 0;
    while (WebPAnimDecoderHasMoreFrames(dec)) {
        BYTE *buf = NULL;
        int w = 0, h = 0;
        if (!WebPAnimDecoderGetNext(dec, &buf, &timestamp))
            break;
        if (idx == page) {
            w = (int)img->width;
            h = (int)img->height;
            result = (BYTE *)malloc((size_t)w * h * 4);
            img->rawWebP = 0;
            if (result)
                memcpy(result, buf, (size_t)w * h * 4);
            *outW = w;
            *outH = h;
            break;
        }
        idx++;
    }
    WebPAnimDecoderDelete(dec);
    return result;
}

/* BGRA -> BGR over checker (display) or white (conversion). */
static BYTE *flatten_over(const BYTE *bgra, int w, int h, int checker,
                          DWORD *outStride, DWORD *outBytes)
{
    DWORD stride = dib_stride(w, 24);
    DWORD bytes = stride * (DWORD)h;
    BYTE *out = (BYTE *)malloc(bytes);
    if (!out)
        return NULL;
    for (int y = 0; y < h; y++) {
        const BYTE *s = bgra + (size_t)y * w * 4;
        BYTE *d = out + (size_t)y * stride;
        for (int x = 0; x < w; x++, s += 4, d += 3) {
            unsigned a = s[3];
            d[0] = checker ? lw_over_checker(s[0], a, x, y) : lw_over_white(s[0], a);
            d[1] = checker ? lw_over_checker(s[1], a, x, y) : lw_over_white(s[1], a);
            d[2] = checker ? lw_over_checker(s[2], a, x, y) : lw_over_white(s[2], a);
        }
        if (stride > (DWORD)w * 3)
            memset(out + (size_t)y * stride + (size_t)w * 3, 0, stride - (DWORD)w * 3);
    }
    *outStride = stride;
    *outBytes = bytes;
    return out;
}

static int decode_frame0(WebpImage *img)
{
    if (!img || img->magic != WEBP_MAGIC)
        return -5;
    if (img->pixels) {
        if (img->rawWebP) WebPFree(img->pixels); else free(img->pixels);
        img->pixels = NULL;
    }
    if (img->pixels_white) {
        free(img->pixels_white);
        img->pixels_white = NULL;
    }
    int w = 0, h = 0;
    if (!img->hasAlpha && img->frames <= 1) {
        BYTE *bgr = WebPDecodeBGR(img->src, img->srcSize, &w, &h);
        if (!bgr) {
            say("  libwebp BGR decode failed (page=%u)", img->page);
            return -3;
        }
        DWORD stride = dib_stride(w, 24);
        DWORD bytes = stride * (DWORD)h;
        if (stride == (DWORD)w * 3) {
            img->pixels = bgr;
            img->rawWebP = 1;
        } else {
            BYTE *aligned = (BYTE *)calloc(1, bytes);
            if (!aligned) { WebPFree(bgr); return -3; }
            for (int yy = 0; yy < h; yy++)
                memcpy(aligned + (size_t)yy * stride, bgr + (size_t)yy * w * 3, (size_t)w * 3);
            WebPFree(bgr);
            img->pixels = aligned;
            img->rawWebP = 0;
        }
        img->pixBytes = bytes;
        img->stride = stride;
        say("  libwebp decoded opaque %dx%d -> BGR %p (%lu bytes)", w, h,
            (void *)img->pixels, (unsigned long)bytes);
        return 0;
    }
    BYTE *bgra = decode_bgra(img, img->page, &w, &h);
    if (!bgra) {
        say("  libwebp decode failed (page=%u)", img->page);
        return -3;
    }

    DWORD stride = 0, bytes = 0;
    DWORD wstride = 0, wbytes = 0;
    BYTE *flat = flatten_over(bgra, w, h, 1, &stride, &bytes);
    BYTE *white = flatten_over(bgra, w, h, 0, &wstride, &wbytes);
    WebPFree(bgra);
    if (!flat || !white) {
        if (flat) free(flat);
        if (white) free(white);
        return -3;
    }
    if (img->pixels_white) free(img->pixels_white);
    img->pixels = flat;
    img->pixels_white = white;
    img->rawWebP = 0;
    img->pixBytes = bytes;
    img->stride = stride;
    say("  libwebp decoded page=%u %dx%d -> BGR %p (%lu bytes)", img->page, w, h,
        (void *)flat, (unsigned long)bytes);
    return 0;
}

/* ---------------------------------------------------------------- */
/* IDP exports                                                       */
/* ---------------------------------------------------------------- */
__declspec(dllexport) int __stdcall IDP_Init(void *host)
{
    if (g_inited)
        return 0;
    char mod[MAX_PATH];
    GetModuleFileNameA(g_hinst, mod, MAX_PATH);
    char *s = strrchr(mod, '\\');
    if (s)
        *s = 0;
    lstrcpynA(g_dir, mod, MAX_PATH);
    build_info();
    g_inited = 1;
    say("=== IDP_Init (libwebp backend) host=%p dir=%s", host, g_dir);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_GetPlugInInfo(void **ppInfo)
{
    if (!ppInfo)
        return -5;
    *ppInfo = g_info;
    return 0;
}

__declspec(dllexport) int __stdcall IDP_OpenImage(void *openInfo, void **ppImage)
{
    if (ppImage)
        *ppImage = NULL;
    if (!openInfo)
        return -5;
    const char *path = *(const char **)((char *)openInfo + 0x04);
    BYTE *data = *(BYTE **)((char *)openInfo + 0x08);
    DWORD size = *(DWORD *)((char *)openInfo + 0x0C);
    say("IDP_OpenImage path=%s data=%p size=%lu", path ? path : "(null)", (void *)data,
        (unsigned long)size);

    if (!data || size < 16)
        return -1;
    if (size > WEBP_MAX_INPUT) {
        say("  rejected oversized input: %lu > %lu",
            (unsigned long)size, (unsigned long)WEBP_MAX_INPUT);
        return -1;
    }
    WebPBitstreamFeatures f;
    if (WebPGetFeatures(data, size, &f) != VP8_STATUS_OK) {
        say("  not a WebP bitstream");
        return -1;
    }
    if (f.width <= 0 || f.height <= 0 ||
        (UINT)f.width > WEBP_MAX_DIM || (UINT)f.height > WEBP_MAX_DIM ||
        (unsigned long long)f.width * (unsigned long long)f.height > WEBP_MAX_PIXELS) {
        say("  rejected dimensions %dx%d (max side %u, max pixels %u)",
            f.width, f.height, WEBP_MAX_DIM, WEBP_MAX_PIXELS);
        return -1;
    }

    WebpImage *img = (WebpImage *)calloc(1, sizeof(WebpImage));
    if (!img)
        return -1004;
    img->magic = WEBP_MAGIC;
    if (path)
        lstrcpynA(img->path, path, MAX_PATH);
    img->src = (BYTE *)malloc(size);
    if (!img->src) {
        free(img);
        return -1004;
    }
    memcpy(img->src, data, size);
    img->srcSize = size;
    img->width = (UINT)f.width;
    img->height = (UINT)f.height;
    img->hasAlpha = f.has_alpha ? 1 : 0;

    img->frames = 1;
    WebPData wd = { img->src, img->srcSize };
    WebPDemuxer *dm = WebPDemux(&wd);
    if (dm) {
        uint32_t n = WebPDemuxGetI(dm, WEBP_FF_FRAME_COUNT);
        if (n > 1)
            img->frames = n;
        WebPDemuxDelete(dm);
    }
    say("  -> %ux%u alpha=%d frames=%u (libwebp %d)", img->width, img->height,
        img->hasAlpha, img->frames, WebPGetDecoderVersion());
    *ppImage = img;
    return 0;
}

static void fill_page(void *out, const WebpImage *img)
{
    if (!out)
        return;
    *(DWORD *)((char *)out + 0x00) = (img->hasAlpha || img->frames > 1) ? 9 : 1;
    *(DWORD *)((char *)out + 0x04) = img->width;
    *(DWORD *)((char *)out + 0x08) = img->height;
    *(DWORD *)((char *)out + 0x0C) = 8;
    *(DWORD *)((char *)out + 0x10) = 3;
}

__declspec(dllexport) int __stdcall IDP_GetImageInfo(void *h, void *out)
{
    WebpImage *img = (WebpImage *)h;
    if (!img || img->magic != WEBP_MAGIC || !out)
        return -5;
    *(DWORD *)((char *)out + 0x00) = 0;
    memcpy((char *)out + 0x04, "WEBP", 4);
    *(DWORD *)((char *)out + 0x08) = img->width;
    *(DWORD *)((char *)out + 0x0C) = img->height;
    *(DWORD *)((char *)out + 0x10) = 8;
    *(DWORD *)((char *)out + 0x14) = 3;
    *(DWORD *)((char *)out + 0x18) = img->frames;
    say("IDP_GetImageInfo -> %ux%u x%db frames=%u alpha=%d", img->width, img->height,
        img->hasAlpha ? 32 : 24, img->frames, img->hasAlpha);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_GetPageInfo(void *h, int page, void *out)
{
    WebpImage *img = (WebpImage *)h;
    if (!img || img->magic != WEBP_MAGIC || !out)
        return -5;
    if (page < 0 || (UINT)page >= img->frames)
        return -2;
    fill_page(out, img);
    say("IDP_GetPageInfo(page=%d) -> %ux%u", page, img->width, img->height);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_PageDecodeStart(void *h, void *pageDesc, void *out)
{
    WebpImage *img = (WebpImage *)h;
    if (!img || img->magic != WEBP_MAGIC)
        return -5;
    img->page = 0;
    if (pageDesc) {
        UINT p = *(const UINT *)((const char *)pageDesc + 0x04);
        if (p < img->frames)
            img->page = p;
    }
    img->emitted = 0;
    /* Match the original plug-in: force the one-shot IDP_PageDecode path. */
    (void)out;
    return -4;
}

__declspec(dllexport) int __stdcall IDP_PageDecodeStep(void *state, void *info)
{
    WebpImage *img = (WebpImage *)state;
    if (!img || img->magic != WEBP_MAGIC || !info || !img->pixels)
        return -5;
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

__declspec(dllexport) int __stdcall IDP_PageDecodeStop(void *state)
{
    (void)state;
    return 0;
}

__declspec(dllexport) int __stdcall IDP_PageDecode(void *h, void *pageDesc, void *out)
{
    WebpImage *img = (WebpImage *)h;
    if (!img || img->magic != WEBP_MAGIC || !out)
        return -5;
    DWORD *q = (DWORD *)out;
    int conversion = (q[8] == 0 && q[9] == 0 && q[10] == 0);
    say("IDP_PageDecode mode=%s", conversion ? "convert/white" : "display/checker");
    if (pageDesc) {
        UINT p = *(const UINT *)((const char *)pageDesc + 0x04);
        img->page = (p < img->frames) ? p : 0;
    }
    int r = decode_frame0(img);
    if (r)
        return r;
    DWORD stride = img->stride, bytes = img->pixBytes;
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
    bi->biSizeImage = stride * img->height;
    const BYTE *srcPix = (conversion && img->pixels_white)
                       ? img->pixels_white : img->pixels;
    for (UINT yy = 0; yy < img->height; yy++)
        memcpy(bmp + 0x28 + (size_t)(img->height - 1 - yy) * stride,
               srcPix + (size_t)yy * stride, stride);
    if (img->rawWebP) WebPFree(img->pixels); else free(img->pixels);
    img->pixels = NULL;
    if (img->pixels_white) {
        free(img->pixels_white);
        img->pixels_white = NULL;
    }
    img->pixBytes = 0;
    *(void **)((char *)out + 0x04) = bmp;
    return 0;
}

__declspec(dllexport) int __stdcall IDP_CloseImage(void *h)
{
    WebpImage *img = (WebpImage *)h;
    if (!img || img->magic != WEBP_MAGIC)
        return 0;
    if (img->pixels) {
        if (img->rawWebP) WebPFree(img->pixels); else free(img->pixels);
    }
    if (img->pixels_white)
        free(img->pixels_white);
    if (img->src)
        free(img->src);
    img->magic = 0;
    free(img);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_Help(void *a, int mode, void *c)
{
    (void)a; (void)mode; (void)c;
    MessageBoxA(NULL, "WebP decode plug-in for ACDSee 3.x\r\nBackend: libwebp (built-in)",
                "IDE_WEBP", MB_OK);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_ShowPlugInDialog(void *a)
{
    (void)a;
    MessageBoxA(NULL, "WebP decode plug-in\r\nBackend: libwebp (self-contained)\r\n"
                      "Supports alpha, animation frames, lossless.",
                "IDE_WEBP", MB_OK);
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
