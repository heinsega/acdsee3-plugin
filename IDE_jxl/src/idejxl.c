// idejxl.c -- JPEG XL (JXL) decode plug-in (IDP) for ACDSee 3.x.
//
// Backend: 32-bit libjxl 0.13.0, decode-only static library.
// No encoding, no IEP_* exports.
//
// IDP contract notes (same as IDE_WEBP / IDE_HEIC / IDE_AVIF):
//   - ACDSee 3.1 takes the one-shot IDP_PageDecode path.
//   - PageDecode out+0x04 is a BITMAPINFOHEADER + 24bpp BGR pixels.
//   - imageInfo is never memset; +0x1C onward is host data.
//   - GetPageInfo must reject invalid page numbers.
//
// Color handling:
//   - libjxl is used only to decode XYB / modular data back into the
//     original image color encoding.  The final conversion to ACDSee 3.1's
//     SDR sRGB display space is done here: ICC via lcms2, otherwise
//     NCLX/structured transfer + primaries + PQ/HLG BT.2390 tone mapping.

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <stdint.h>

#include <jxl/decode.h>
#include <jxl/codestream_header.h>
#include <jxl/color_encoding.h>
#include <jxl/cms.h>
#include <jxl/thread_parallel_runner.h>
#include <jxl/version.h>

#include "lcms2.h"

#define JXL_MAGIC 0x4C584A21UL /* 'JXL!' */
#define JXL_MAX_PIXELS 100000000u
#define JXL_MAX_DIM 16384
#define JXL_MAX_INPUT (256u * 1024u * 1024u)
#define JXL_MAX_ICC (16u * 1024u * 1024u)
#define JXL_REF_WHITE 203.0
#define JXL_TARGET_WHITE 203.0
#define JXL_DEFAULT_PEAK 1000.0

static HINSTANCE g_hinst;
static int g_inited;
static int g_convert = 1;
static char g_dir[MAX_PATH];
static char g_ext[8] = "JXL";
static char g_disp[0x30] = "JXL (JPEG XL)";

static unsigned char g_info[0x100];
/* ACDSee copies 0x50 bytes per extension entry; +0x48 is the icon index and
 * +0x4C the MIME string pointer. Must be a full 0x50-byte zeroed buffer. */
static unsigned char g_info_ext[0x50];

/* ---------------------------------------------------------------- */
/* logging                                                           */
/* ---------------------------------------------------------------- */
static void say(const char *fmt, ...)
{
    char p[MAX_PATH] = {0};
    if (!GetEnvironmentVariableA("LOCALAPPDATA", p, MAX_PATH))
        return;
    lstrcatA(p, "\\Temp\\JXL_IDP.log");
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
/* settings                                                          */
/* ---------------------------------------------------------------- */
#define JXL_REG_KEY "Software\\ACD Systems\\IDE_JXL"

static void load_settings(void)
{
    HKEY k;
    DWORD v = 1, n = sizeof(v), type = 0;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, JXL_REG_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExA(k, "ColorConvert", NULL, &type, (BYTE *)&v, &n) != ERROR_SUCCESS)
            v = 1;
        RegCloseKey(k);
    }
    g_convert = v ? 1 : 0;
}

static void save_settings(void)
{
    HKEY k;
    DWORD v = g_convert ? 1 : 0;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, JXL_REG_KEY, 0, NULL, 0,
                        KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) {
        RegSetValueExA(k, "ColorConvert", 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
        RegCloseKey(k);
    }
}

/* ---------------------------------------------------------------- */
/* optional LittleCMS2                                              */
/* ---------------------------------------------------------------- */
typedef cmsHPROFILE (*PFN_cmsOpenProfileFromMem)(const void *, cmsUInt32Number);
typedef cmsHPROFILE (*PFN_cmsCreate_sRGBProfile)(void);
typedef cmsHTRANSFORM (*PFN_cmsCreateTransform)(cmsHPROFILE, cmsUInt32Number,
                                                cmsHPROFILE, cmsUInt32Number,
                                                cmsUInt32Number, cmsUInt32Number);
typedef void (*PFN_cmsDoTransform)(cmsHTRANSFORM, const void *, void *, cmsUInt32Number);
typedef void (*PFN_cmsDeleteTransform)(cmsHTRANSFORM);
typedef cmsBool (*PFN_cmsCloseProfile)(cmsHPROFILE);

typedef struct {
    HMODULE lib;
    PFN_cmsOpenProfileFromMem open_from_mem;
    PFN_cmsCreate_sRGBProfile create_srgb;
    PFN_cmsCreateTransform create_transform;
    PFN_cmsDoTransform do_transform;
    PFN_cmsDeleteTransform delete_transform;
    PFN_cmsCloseProfile close_profile;
} IccApi;

static IccApi g_icc;

static void icc_init(void)
{
    char path[MAX_PATH];
    lstrcpynA(path, g_dir, MAX_PATH);
    if (path[0]) {
        int n = lstrlenA(path);
        if (n > 0 && path[n - 1] != '\\')
            lstrcatA(path, "\\");
        lstrcatA(path, "lcms2.dll");
        g_icc.lib = LoadLibraryA(path);
    }
    if (!g_icc.lib) {
        say("  lcms2.dll not found next to plug-in; ICC disabled");
        return;
    }

    g_icc.open_from_mem = (PFN_cmsOpenProfileFromMem)GetProcAddress(g_icc.lib, "cmsOpenProfileFromMem");
    g_icc.create_srgb = (PFN_cmsCreate_sRGBProfile)GetProcAddress(g_icc.lib, "cmsCreate_sRGBProfile");
    g_icc.create_transform = (PFN_cmsCreateTransform)GetProcAddress(g_icc.lib, "cmsCreateTransform");
    g_icc.do_transform = (PFN_cmsDoTransform)GetProcAddress(g_icc.lib, "cmsDoTransform");
    g_icc.delete_transform = (PFN_cmsDeleteTransform)GetProcAddress(g_icc.lib, "cmsDeleteTransform");
    g_icc.close_profile = (PFN_cmsCloseProfile)GetProcAddress(g_icc.lib, "cmsCloseProfile");

    if (!g_icc.open_from_mem || !g_icc.create_srgb || !g_icc.create_transform ||
        !g_icc.do_transform || !g_icc.delete_transform || !g_icc.close_profile) {
        FreeLibrary(g_icc.lib);
        memset(&g_icc, 0, sizeof(g_icc));
    }
    say("ICC engine: %s", g_icc.lib ? "lcms2" : "unavailable");
}

/* Transform decoded RGBA / RGB into sRGB RGBA8.  Returns malloc'ed buffer or NULL. */
static BYTE *icc_transform_rgba(const BYTE *icc_data, DWORD icc_size,
                                const BYTE *src, int stride, int w, int h,
                                int use16, int has_alpha)
{
    if (!g_icc.lib || !icc_data || icc_size == 0)
        return NULL;

    BYTE *inbuf = NULL;
    BYTE *outbuf = NULL;
    cmsHPROFILE src_profile = NULL;
    cmsHPROFILE dst_profile = NULL;
    cmsHTRANSFORM tr = NULL;
    cmsUInt32Number in_type;
    size_t in_bpp;
    int channels = has_alpha ? 4 : 3;

    if (use16) {
        in_type = TYPE_RGBA_16;
        in_bpp = 8;
    } else {
        in_type = TYPE_RGBA_8;
        in_bpp = 4;
    }

    inbuf = (BYTE *)malloc((size_t)w * h * in_bpp);
    outbuf = (BYTE *)malloc((size_t)w * h * 4);
    if (!inbuf || !outbuf)
        goto fail;

    for (int y = 0; y < h; y++) {
        const BYTE *s = src + (size_t)y * stride;
        BYTE *d = inbuf + (size_t)y * w * in_bpp;
        if (use16) {
            const uint16_t *s16 = (const uint16_t *)s;
            uint16_t *d16 = (uint16_t *)d;
            for (int x = 0; x < w; x++) {
                d16[x * 4 + 0] = s16[x * channels + 0];
                d16[x * 4 + 1] = s16[x * channels + 1];
                d16[x * 4 + 2] = s16[x * channels + 2];
                d16[x * 4 + 3] = has_alpha ? s16[x * channels + 3] : 65535;
            }
        } else {
            for (int x = 0; x < w; x++) {
                d[x * 4 + 0] = s[x * channels + 0];
                d[x * 4 + 1] = s[x * channels + 1];
                d[x * 4 + 2] = s[x * channels + 2];
                d[x * 4 + 3] = has_alpha ? s[x * channels + 3] : 255;
            }
        }
    }

    src_profile = g_icc.open_from_mem(icc_data, (cmsUInt32Number)icc_size);
    dst_profile = src_profile ? g_icc.create_srgb() : NULL;
    if (!src_profile || !dst_profile)
        goto fail;

    tr = g_icc.create_transform(src_profile, in_type, dst_profile, TYPE_RGBA_8,
                                INTENT_PERCEPTUAL, cmsFLAGS_COPY_ALPHA);
    if (!tr)
        goto fail;

    g_icc.do_transform(tr, inbuf, outbuf, (cmsUInt32Number)(w * h));
    g_icc.delete_transform(tr);
    g_icc.close_profile(src_profile);
    g_icc.close_profile(dst_profile);
    free(inbuf);
    return outbuf;

fail:
    if (tr) g_icc.delete_transform(tr);
    if (src_profile) g_icc.close_profile(src_profile);
    if (dst_profile) g_icc.close_profile(dst_profile);
    free(inbuf);
    free(outbuf);
    return NULL;
}

/* ---------------------------------------------------------------- */
/* sRGB conversion                                                   */
/* ---------------------------------------------------------------- */
typedef struct { double m[3][3]; } mat3;

enum {
    JCP_BT709 = 1,
    JCP_BT2020,
    JCP_P3,
    JCP_ADOBE
};

enum {
    JTR_SRGB = 1,
    JTR_GAMMA24,
    JTR_LINEAR,
    JTR_PQ,
    JTR_HLG,
    JTR_GAMMA26,
    JTR_GAMMA
};

static double srgb_to_linear(double c)
{
    if (c <= 0.04045) return c / 12.92;
    return pow((c + 0.055) / 1.055, 2.4);
}

static double linear_to_srgb(double c)
{
    if (c <= 0.0031308) return 12.92 * c;
    return 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

static double gamma24_to_linear(double c) { return pow(c, 2.4); }
static double pq_to_linear(double c)
{
    const double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;
    const double c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0;
    const double c3 = 2392.0 / 4096.0 * 32.0;
    double p = pow(c, 1.0 / m2);
    if (p <= c1) return 0.0;
    return pow((p - c1) / (c2 - c3 * p), 1.0 / m1);
}
static double hlg_to_linear(double c)
{
    const double a = 0.17883277, b = 0.28466892, c0 = 0.55991073;
    if (c <= 0.5) return c * c / 3.0;
    return (exp((c - c0) / a) + b) / 12.0;
}

static double pq_eotf_nits(double c)
{
    if (c < 0.0) c = 0.0;
    if (c > 1.0) c = 1.0;
    return pq_to_linear(c) * 10000.0;
}

static double pq_oetf_nits(double nits)
{
    const double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;
    const double c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0;
    const double c3 = 2392.0 / 4096.0 * 32.0;
    double y = nits / 10000.0;
    if (y <= 0.0) return 0.0;
    if (y >= 1.0) return 1.0;
    double ym = pow(y, m1);
    return pow((c1 + c2 * ym) / (1.0 + c3 * ym), m2);
}

#define JXL_LUT_N 4096
#define JXL_TONE_MAX 64.0

typedef struct {
    double decode[JXL_LUT_N];
    double encode[JXL_LUT_N];
    double tone[JXL_LUT_N];
    double hlg_ootf[JXL_LUT_N];
} JxlTables;

typedef struct {
    int primaries;
    int transfer;
    double gamma;
    int hdr;
    double source_peak_nits;
    double target_white_nits;
    JxlTables *tables;
} JxlColorInfo;

static double bt2390_linear(double x, const JxlColorInfo *ci)
{
    if (x <= 0.0)
        return 0.0;
    if (!ci->hdr || ci->source_peak_nits <= ci->target_white_nits * 1.01)
        return x;
    if (ci->target_white_nits <= 1.0)
        return x;

    double peak_pq = pq_oetf_nits(ci->source_peak_nits);
    if (peak_pq <= 1e-9)
        return x;

    double s_pq = pq_oetf_nits(x * ci->target_white_nits) / peak_pq;
    double max_lum = pq_oetf_nits(ci->target_white_nits) / peak_pq;
    double ks = 1.5 * max_lum - 0.5;
    if (ks < 0.0) ks = 0.0;
    if (ks > 1.0) ks = 1.0;

    double sig;
    if (s_pq <= ks) {
        sig = s_pq;
    } else {
        double tb = (s_pq - ks) / (1.0 - ks);
        double tb2 = tb * tb;
        double tb3 = tb2 * tb;
        sig = (2.0 * tb3 - 3.0 * tb2 + 1.0) * ks +
              (tb3 - 2.0 * tb2 + tb) * (1.0 - ks) +
              (-2.0 * tb3 + 3.0 * tb2) * max_lum;
    }
    if (sig < 0.0) sig = 0.0;
    if (sig > 1.0) sig = 1.0;
    return pq_eotf_nits(sig * peak_pq) / ci->target_white_nits;
}

static double decode_transfer(double c, const JxlColorInfo *ci)
{
    if (c < 0.0) c = 0.0;
    if (c > 1.0) c = 1.0;
    switch (ci->transfer) {
    case JTR_SRGB:
        return srgb_to_linear(c);
    case JTR_GAMMA24:
        return gamma24_to_linear(c);
    case JTR_LINEAR:
        return c;
    case JTR_PQ:
        return pq_to_linear(c);
    case JTR_HLG:
        return hlg_to_linear(c);
    case JTR_GAMMA26:
        return pow(c, 2.6);
    case JTR_GAMMA:
        return pow(c, ci->gamma > 0.1 ? ci->gamma : 2.2);
    default:
        return srgb_to_linear(c);
    }
}

static int is_hdr_transfer(int t)
{
    return t == JTR_PQ || t == JTR_HLG;
}

static void map_jxl_color(const JxlColorEncoding *enc, const JxlBasicInfo *basic,
                          JxlColorInfo *ci)
{
    memset(ci, 0, sizeof(*ci));
    ci->primaries = JCP_BT709;
    ci->transfer = JTR_SRGB;
    ci->gamma = 2.2;
    ci->source_peak_nits = JXL_DEFAULT_PEAK;
    ci->target_white_nits = JXL_TARGET_WHITE;

    if (enc) {
        switch (enc->primaries) {
        case JXL_PRIMARIES_SRGB:
            ci->primaries = JCP_BT709;
            break;
        case JXL_PRIMARIES_2100:
            ci->primaries = JCP_BT2020;
            break;
        case JXL_PRIMARIES_P3:
            ci->primaries = JCP_P3;
            break;
        default:
            ci->primaries = JCP_BT709;
            break;
        }
        switch (enc->transfer_function) {
        case JXL_TRANSFER_FUNCTION_SRGB:
            ci->transfer = JTR_SRGB;
            break;
        case JXL_TRANSFER_FUNCTION_709:
            ci->transfer = JTR_GAMMA24;
            break;
        case JXL_TRANSFER_FUNCTION_LINEAR:
            ci->transfer = JTR_LINEAR;
            break;
        case JXL_TRANSFER_FUNCTION_PQ:
            ci->transfer = JTR_PQ;
            break;
        case JXL_TRANSFER_FUNCTION_HLG:
            ci->transfer = JTR_HLG;
            break;
        case JXL_TRANSFER_FUNCTION_DCI:
            ci->transfer = JTR_GAMMA26;
            break;
        case JXL_TRANSFER_FUNCTION_GAMMA:
            ci->transfer = JTR_GAMMA;
            ci->gamma = enc->gamma > 0.1 && enc->gamma < 10.0 ? enc->gamma : 2.2;
            break;
        default:
            ci->transfer = JTR_SRGB;
            break;
        }
    }

    ci->hdr = is_hdr_transfer(ci->transfer);
    if (ci->transfer == JTR_HLG) {
        ci->source_peak_nits = 1000.0;
    } else if (ci->transfer == JTR_PQ) {
        double p = basic ? (double)basic->intensity_target : 0.0;
        if (p < 100.0)
            p = JXL_DEFAULT_PEAK;
        if (p > 10000.0)
            p = 10000.0;
        ci->source_peak_nits = p;
    }
}

static double observed_peak_nits(const JxlColorInfo *ci,
                                 const uint8_t *src, int stride,
                                 int dw, int dh, int use16, int channels,
                                 int is_gray, int has_alpha)
{
    if (!ci->hdr)
        return 0.0;

    double max_y = 0.0;
    for (int y = 0; y < dh; y++) {
        const uint8_t *s = src + (size_t)y * stride;
        for (int x = 0; x < dw; x++) {
            double r, g, b;
            if (use16) {
                const uint16_t *p = (const uint16_t *)s + (size_t)x * channels;
                r = p[0] / 65535.0;
                g = is_gray ? r : p[1] / 65535.0;
                b = is_gray ? r : p[2] / 65535.0;
            } else {
                const uint8_t *p = s + (size_t)x * channels;
                r = p[0] / 255.0;
                g = is_gray ? r : p[1] / 255.0;
                b = is_gray ? r : p[2] / 255.0;
            }
            (void)has_alpha;
            if (ci->transfer == JTR_PQ) {
                double yr = 0.2627 * pq_eotf_nits(r) +
                            0.6780 * pq_eotf_nits(g) +
                            0.0593 * pq_eotf_nits(b);
                if (yr > max_y) max_y = yr;
            } else if (ci->transfer == JTR_HLG) {
                double sr = hlg_to_linear(r);
                double sg = hlg_to_linear(g);
                double sb = hlg_to_linear(b);
                double ys = 0.2627 * sr + 0.6780 * sg + 0.0593 * sb;
                if (ys > max_y) max_y = ys;
            }
        }
    }

    if (max_y <= 0.0)
        return 0.0;
    if (ci->transfer == JTR_HLG)
        return ci->source_peak_nits * pow(max_y, 0.2);
    return max_y;
}

static double lut_lookup(const double *lut, double x, double max_x)
{
    if (x <= 0.0) return lut[0];
    if (x >= max_x) return lut[JXL_LUT_N - 1];
    double f = x * (JXL_LUT_N - 1) / max_x;
    int i = (int)f;
    double frac = f - i;
    if (i >= JXL_LUT_N - 1) return lut[JXL_LUT_N - 1];
    return lut[i] * (1.0 - frac) + lut[i + 1] * frac;
}

static JxlTables *build_tables(const JxlColorInfo *ci)
{
    JxlTables *t = (JxlTables *)calloc(1, sizeof(JxlTables));
    if (!t)
        return NULL;

    for (int i = 0; i < JXL_LUT_N; i++) {
        double x = (double)i / (JXL_LUT_N - 1);
        double lin;
        if (ci->transfer == JTR_PQ)
            lin = pq_eotf_nits(x);
        else if (ci->transfer == JTR_HLG)
            lin = hlg_to_linear(x);
        else
            lin = decode_transfer(x, ci);
        t->decode[i] = lin;
        t->encode[i] = linear_to_srgb(x);
        t->tone[i] = bt2390_linear(x * JXL_TONE_MAX, ci);
        t->hlg_ootf[i] = pow(x, 0.2);
    }
    return t;
}

static void free_tables(JxlColorInfo *ci)
{
    if (ci->tables) {
        free(ci->tables);
        ci->tables = NULL;
    }
}

static void primaries_matrix(int p, mat3 *out)
{
    static const double p3_to_srgb[3][3] = {
        { 1.224940, -0.224940,  0.000000 },
        {-0.042056,  1.042056,  0.000000 },
        {-0.019638, -0.078636,  1.098274 }
    };
    static const double bt2020_to_srgb[3][3] = {
        { 1.660491, -0.587641, -0.072850 },
        {-0.124550,  1.132900, -0.008350 },
        {-0.018151, -0.100579,  1.118730 }
    };
    static const double adobe_to_srgb[3][3] = {
        { 1.398355, -0.398355,  0.000000 },
        {-0.042056,  1.042056,  0.000000 },
        {-0.000000, -0.000000,  1.000000 }
    };
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < 3; i++) out->m[i][i] = 1.0;

    if (p == JCP_P3)
        memcpy(out->m, p3_to_srgb, sizeof(p3_to_srgb));
    else if (p == JCP_BT2020)
        memcpy(out->m, bt2020_to_srgb, sizeof(bt2020_to_srgb));
    else if (p == JCP_ADOBE)
        memcpy(out->m, adobe_to_srgb, sizeof(adobe_to_srgb));
}

static void apply_matrix(const mat3 *m, double r, double g, double b,
                         double *or_, double *og, double *ob)
{
    *or_ = m->m[0][0] * r + m->m[0][1] * g + m->m[0][2] * b;
    *og  = m->m[1][0] * r + m->m[1][1] * g + m->m[1][2] * b;
    *ob  = m->m[2][0] * r + m->m[2][1] * g + m->m[2][2] * b;
}

static unsigned char clamp8(double v)
{
    if (v <= 0.0) return 0;
    if (v >= 1.0) return 255;
    return (unsigned char)(v * 255.0 + 0.5);
}

static const unsigned char bayer8[8][8] = {
    { 0, 32,  8, 40,  2, 34, 10, 42},
    {48, 16, 56, 24, 50, 18, 58, 26},
    {12, 44,  4, 36, 14, 46,  6, 38},
    {60, 28, 52, 20, 62, 30, 54, 22},
    { 3, 35, 11, 43,  1, 33,  9, 41},
    {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47,  7, 39, 13, 45,  5, 37},
    {63, 31, 55, 23, 61, 29, 53, 21}
};

static unsigned char checker_bg(int px, int py)
{
    return ((((px >> 4) ^ (py >> 4)) & 1) ? 255 : 204);
}

static unsigned char over_checker(unsigned src, unsigned a, int px, int py)
{
    unsigned bg = checker_bg(px, py);
    return (unsigned char)((src * a + bg * (255u - a) + 127u) / 255u);
}

static unsigned char over_white(unsigned src, unsigned a)
{
    return (unsigned char)((src * a + 255u * (255u - a) + 127u) / 255u);
}

static unsigned char encode_srgb(const JxlTables *t, double x, int px, int py)
{
    double e = lut_lookup(t->encode, x, 1.0);
    double n = ((bayer8[py & 7][px & 7] + 0.5) / 64.0 - 0.5) / 255.0;
    return clamp8(e + n);
}

static void gamut_map(double *r, double *g, double *b)
{
    double y = 0.2126 * *r + 0.7152 * *g + 0.0722 * *b;
    double maxc = *r > *g ? (*r > *b ? *r : *b) : (*g > *b ? *g : *b);
    double minc = *r < *g ? (*r < *b ? *r : *b) : (*g < *b ? *g : *b);
    if (maxc > 1.0 || minc < 0.0) {
        if (y > 0.72) {
            double k = (y - 0.72) / 0.28;
            if (k > 1.0) k = 1.0;
            k *= 0.25;
            *r += (y - *r) * k;
            *g += (y - *g) * k;
            *b += (y - *b) * k;
        }
        double s = 1.0;
        if (maxc > y && maxc > 1.0)
            s = (1.0 - y) / (maxc - y);
        if (minc < y && minc < 0.0) {
            double s2 = y / (y - minc);
            if (s2 < s) s = s2;
        }
        if (s < 0.0) s = 0.0;
        *r = y + (*r - y) * s;
        *g = y + (*g - y) * s;
        *b = y + (*b - y) * s;
    }

    if (y > 1.0) {
        *r /= y;
        *g /= y;
        *b /= y;
    }
    if (*r < 0.0) *r = 0.0;
    if (*g < 0.0) *g = 0.0;
    if (*b < 0.0) *b = 0.0;
    if (*r > 1.0) *r = 1.0;
    if (*g > 1.0) *g = 1.0;
    if (*b > 1.0) *b = 1.0;
}

static void convert_pixel(const JxlColorInfo *ci,
                          double r, double g, double b,
                          int px, int py,
                          unsigned char *outr, unsigned char *outg, unsigned char *outb)
{
    mat3 m;
    primaries_matrix(ci->primaries, &m);
    const JxlTables *t = ci->tables;
    if (!t)
        return;

    if (!ci->hdr) {
        double lr = lut_lookup(t->decode, r, 1.0);
        double lg = lut_lookup(t->decode, g, 1.0);
        double lb = lut_lookup(t->decode, b, 1.0);
        double sr, sg, sb;
        apply_matrix(&m, lr, lg, lb, &sr, &sg, &sb);
        gamut_map(&sr, &sg, &sb);
        *outr = encode_srgb(t, sr, px, py);
        *outg = encode_srgb(t, sg, px, py);
        *outb = encode_srgb(t, sb, px, py);
        return;
    }

    double lr, lg, lb;

    if (ci->transfer == JTR_HLG) {
        double sr = lut_lookup(t->decode, r, 1.0);
        double sg = lut_lookup(t->decode, g, 1.0);
        double sb = lut_lookup(t->decode, b, 1.0);
        double ys = 0.2627 * sr + 0.6780 * sg + 0.0593 * sb;
        if (ys < 0.0) ys = 0.0;
        double ootf = ci->source_peak_nits * lut_lookup(t->hlg_ootf, ys, 1.0);
        lr = sr * ootf;
        lg = sg * ootf;
        lb = sb * ootf;
    } else {
        lr = lut_lookup(t->decode, r, 1.0);
        lg = lut_lookup(t->decode, g, 1.0);
        lb = lut_lookup(t->decode, b, 1.0);
    }

    double sr, sg, sb;
    apply_matrix(&m, lr, lg, lb, &sr, &sg, &sb);

    sr /= ci->target_white_nits;
    sg /= ci->target_white_nits;
    sb /= ci->target_white_nits;

    double y = 0.2126 * sr + 0.7152 * sg + 0.0722 * sb;
    if (y > 1e-9) {
        double mapped = lut_lookup(t->tone, y, JXL_TONE_MAX);
        double scale = mapped / y;
        sr *= scale;
        sg *= scale;
        sb *= scale;
    } else {
        sr = sg = sb = 0.0;
    }

    gamut_map(&sr, &sg, &sb);
    *outr = encode_srgb(t, sr, px, py);
    *outg = encode_srgb(t, sg, px, py);
    *outb = encode_srgb(t, sb, px, py);
}

/* ---------------------------------------------------------------- */
/* image object + single-entry cache                                 */
/* ---------------------------------------------------------------- */
static unsigned long long content_hash64(const void *data, size_t len)
{
    const unsigned char *p = (const unsigned char *)data;
    unsigned long long h = 0x9E3779B97F4A7C15ULL ^ (unsigned long long)len;
    while (len >= 8) {
        unsigned long long v;
        memcpy(&v, p, 8);
        h ^= v;
        h *= 0x9E3779B185EBCA87ULL;
        h ^= h >> 29;
        h *= 0xC2B2AE3D27D4EB4FULL;
        p += 8;
        len -= 8;
    }
    unsigned long long tail = 0;
    for (int shift = 0; len; shift += 8, len--)
        tail |= (unsigned long long)*p++ << shift;
    h ^= tail;
    h *= 0x9E3779B185EBCA87ULL;
    h ^= h >> 32;
    h *= 0xC2B2AE3D27D4EB4FULL;
    h ^= h >> 29;
    return h;
}

typedef struct {
    DWORD magic;
    char path[MAX_PATH];
    BYTE *src;
    DWORD srcSize;
    unsigned long long hash;
    BYTE *pixels;
    BYTE *pixels_white;
    DWORD pixBytes;
    DWORD stride;
    UINT width, height;
    int hasAlpha;
    int converted;
    UINT page;
    int emitted;
} JxlImage;

typedef struct {
    char path[MAX_PATH];
    DWORD srcSize;
    unsigned long long hash;
    int convert;
    BYTE *pixels;
    BYTE *pixels_white;
    DWORD pixBytes;
    DWORD stride;
    UINT width, height;
    int hasAlpha;
    int converted;
} JxlCache;

static JxlCache g_cache;
static CRITICAL_SECTION g_cache_cs;
static int g_cache_cs_ready;

static void cache_init(void)
{
    if (!g_cache_cs_ready) {
        InitializeCriticalSection(&g_cache_cs);
        g_cache_cs_ready = 1;
    }
}

static int cache_take(JxlImage *img)
{
    int hit = 0;
    if (!img || !g_cache_cs_ready || !g_cache.pixels)
        return 0;
    EnterCriticalSection(&g_cache_cs);
    if (g_cache.pixels && g_cache.srcSize == img->srcSize &&
        g_cache.convert == g_convert &&
        g_cache.hash == img->hash) {
        img->pixels = g_cache.pixels;
        img->pixels_white = g_cache.pixels_white;
        img->pixBytes = g_cache.pixBytes;
        img->stride = g_cache.stride;
        img->width = g_cache.width;
        img->height = g_cache.height;
        img->hasAlpha = g_cache.hasAlpha;
        img->converted = g_cache.converted;
        g_cache.pixels = NULL;
        g_cache.pixels_white = NULL;
        hit = 1;
    }
    LeaveCriticalSection(&g_cache_cs);
    if (hit)
        say("  cache hit: reused %ux%u surface hash=%08lX%08lX",
            img->width, img->height,
            (unsigned long)(img->hash >> 32),
            (unsigned long)(img->hash & 0xFFFFFFFFu));
    return hit;
}

static void cache_put(JxlImage *img)
{
    if (!img || !g_cache_cs_ready || !img->pixels)
        return;
    EnterCriticalSection(&g_cache_cs);
    if (g_cache.pixels)
        free(g_cache.pixels);
    if (g_cache.pixels_white)
        free(g_cache.pixels_white);
    lstrcpynA(g_cache.path, img->path, MAX_PATH);
    g_cache.srcSize = img->srcSize;
    g_cache.hash = img->hash;
    g_cache.convert = g_convert;
    g_cache.pixels = img->pixels;
    g_cache.pixels_white = img->pixels_white;
    g_cache.pixBytes = img->pixBytes;
    g_cache.stride = img->stride;
    g_cache.width = img->width;
    g_cache.height = img->height;
    g_cache.hasAlpha = img->hasAlpha;
    g_cache.converted = img->converted;
    img->pixels = NULL;
    img->pixels_white = NULL;
    LeaveCriticalSection(&g_cache_cs);
}

/* Unified decode worker cap: min(logical CPU count, 8). */
static int decode_thread_count(void)
{
    SYSTEM_INFO si;
    DWORD n;
    GetSystemInfo(&si);
    n = si.dwNumberOfProcessors;
    if (n < 1) n = 1;
    if (n > 8) n = 8;
    return (int)n;
}

/* Parse basic info only. Does not allocate or decode pixel buffers. */
static int probe_primary(JxlImage *img)
{
    if (!img || !img->src || img->srcSize < 16)
        return -1;

    JxlDecoder *dec = JxlDecoderCreate(NULL);
    if (!dec)
        return -1004;
    JxlDecoderSetKeepOrientation(dec, JXL_FALSE);
    JxlDecoderSetUnpremultiplyAlpha(dec, JXL_TRUE);
    JxlDecoderSetCoalescing(dec, JXL_TRUE);
    JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO);

    JxlDecoderSetInput(dec, img->src, img->srcSize);
    JxlDecoderCloseInput(dec);

    int have_basic = 0;
    int result = -3;
    for (int step = 0; step < 64; step++) {
        JxlDecoderStatus st = JxlDecoderProcessInput(dec);
        if (st == JXL_DEC_ERROR) {
            say("  jxl header error at step %d", step);
            result = -3;
            break;
        }
        if (st == JXL_DEC_NEED_MORE_INPUT) {
            say("  jxl header needs more input");
            result = -1;
            break;
        }
        if (st == JXL_DEC_BASIC_INFO) {
            JxlBasicInfo basic;
            memset(&basic, 0, sizeof(basic));
            if (JxlDecoderGetBasicInfo(dec, &basic) != JXL_DEC_SUCCESS) {
                say("  JxlDecoderGetBasicInfo failed");
                result = -3;
                break;
            }
            if (basic.xsize == 0 || basic.ysize == 0 ||
                basic.xsize > JXL_MAX_DIM || basic.ysize > JXL_MAX_DIM ||
                (unsigned long long)basic.xsize * basic.ysize > JXL_MAX_PIXELS) {
                say("  rejected dimensions %ux%u (max side %u, max pixels %u)",
                    basic.xsize, basic.ysize, JXL_MAX_DIM, JXL_MAX_PIXELS);
                result = -1;
                break;
            }
            if (basic.num_color_channels != 1 && basic.num_color_channels != 3) {
                say("  unsupported color channels %u", basic.num_color_channels);
                result = -1;
                break;
            }
            img->width = basic.xsize;
            img->height = basic.ysize;
            img->hasAlpha = basic.alpha_bits != 0 ? 1 : 0;
            img->converted = 0;
            have_basic = 1;
            result = 0;
            break;
        }
        if (st == JXL_DEC_SUCCESS)
            break;
        say("  unexpected JXL header status %d at step %d", (int)st, step);
        result = -3;
        break;
    }

    JxlDecoderDestroy(dec);
    if (result == 0 && !have_basic)
        result = -3;
    if (result == 0) {
        say("  jxl metadata %ux%u alpha=%d (lazy; pixels deferred to PageDecode)",
            img->width, img->height, img->hasAlpha);
    }
    return result;
}

/* Decode the first frame to BGR24. Returns 0 on success. */
static int decode_primary(JxlImage *img)
{
    if (!img || !img->src || img->srcSize < 16)
        return -1;

    JxlDecoder *dec = JxlDecoderCreate(NULL);
    if (!dec)
        return -1004;
    void *runner = NULL;
    if (img->srcSize >= 64u * 1024u) {
        size_t workers = (size_t)decode_thread_count();
        say("  decode threads=%u", (unsigned)workers);
        runner = JxlThreadParallelRunnerCreate(NULL, workers);
        if (runner)
            JxlDecoderSetParallelRunner(dec, JxlThreadParallelRunner, runner);
    }

    const JxlCmsInterface *cms = JxlGetDefaultCms();
    if (cms)
        JxlDecoderSetCms(dec, *cms);

    JxlDecoderSetKeepOrientation(dec, JXL_FALSE);
    JxlDecoderSetUnpremultiplyAlpha(dec, JXL_TRUE);
    JxlDecoderSetCoalescing(dec, JXL_TRUE);
    JxlDecoderSubscribeEvents(dec,
        JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING |
        JXL_DEC_FRAME | JXL_DEC_FULL_IMAGE);

    JxlDecoderSetInput(dec, img->src, img->srcSize);
    JxlDecoderCloseInput(dec);

    JxlBasicInfo basic;
    JxlColorEncoding enc;
    memset(&basic, 0, sizeof(basic));
    memset(&enc, 0, sizeof(enc));

    JxlColorInfo color;
    memset(&color, 0, sizeof(color));
    BYTE *icc_data = NULL;
    DWORD icc_size = 0;
    BYTE *raw = NULL;
    size_t raw_size = 0;
    int have_basic = 0;
    int enc_ok = 0;
    int use_icc = 0;
    int is_gray = 0;
    int use16 = 0;
    int got_image = 0;
    int result = -3;
    DWORD t_decode0 = GetTickCount();

    for (int step = 0; step < 256; step++) {
        JxlDecoderStatus st = JxlDecoderProcessInput(dec);
        if (st == JXL_DEC_ERROR) {
            say("  jxl decode error at step %d", step);
            result = -3;
            goto done;
        }
        if (st == JXL_DEC_NEED_MORE_INPUT) {
            say("  jxl needs more input");
            result = -1;
            goto done;
        }
        if (st == JXL_DEC_BASIC_INFO) {
            if (JxlDecoderGetBasicInfo(dec, &basic) != JXL_DEC_SUCCESS) {
                say("  JxlDecoderGetBasicInfo failed");
                result = -3;
                goto done;
            }
            if (basic.xsize == 0 || basic.ysize == 0 ||
                basic.xsize > JXL_MAX_DIM || basic.ysize > JXL_MAX_DIM ||
                (unsigned long long)basic.xsize * basic.ysize > JXL_MAX_PIXELS) {
                say("  rejected dimensions %ux%u (max side %u, max pixels %u)",
                    basic.xsize, basic.ysize, JXL_MAX_DIM, JXL_MAX_PIXELS);
                result = -1;
                goto done;
            }
            if (basic.num_color_channels != 1 && basic.num_color_channels != 3) {
                say("  unsupported color channels %u", basic.num_color_channels);
                result = -1;
                goto done;
            }
            img->width = basic.xsize;
            img->height = basic.ysize;
            img->hasAlpha = basic.alpha_bits != 0 ? 1 : 0;
            is_gray = basic.num_color_channels == 1 ? 1 : 0;
            have_basic = 1;
            continue;
        }
        if (st == JXL_DEC_COLOR_ENCODING) {
            if (!have_basic) {
                result = -3;
                goto done;
            }
            JxlColorEncoding orig;
            memset(&orig, 0, sizeof(orig));
            int got_enc = (JxlDecoderGetColorAsEncodedProfile(
                               dec, JXL_COLOR_PROFILE_TARGET_ORIGINAL, &orig) == JXL_DEC_SUCCESS);
            if (got_enc) {
                enc = orig;
                enc_ok = 1;
                if (JxlDecoderSetOutputColorProfile(dec, &orig, NULL, 0) != JXL_DEC_SUCCESS)
                    say("  JxlDecoderSetOutputColorProfile(structured) failed");
            } else if (!is_gray) {
                size_t isz = 0;
                if (JxlDecoderGetICCProfileSize(dec, JXL_COLOR_PROFILE_TARGET_ORIGINAL, &isz) == JXL_DEC_SUCCESS &&
                    isz > 0 && isz <= JXL_MAX_ICC) {
                    BYTE *tmp = (BYTE *)malloc(isz);
                    if (tmp &&
                        JxlDecoderGetColorAsICCProfile(dec, JXL_COLOR_PROFILE_TARGET_ORIGINAL,
                                                       tmp, isz) == JXL_DEC_SUCCESS) {
                        icc_data = tmp;
                        icc_size = (DWORD)isz;
                        use_icc = 1;
                        if (JxlDecoderSetOutputColorProfile(dec, NULL, icc_data, icc_size) != JXL_DEC_SUCCESS) {
                            say("  JxlDecoderSetOutputColorProfile(ICC) failed; ignoring ICC");
                            free(icc_data);
                            icc_data = NULL;
                            icc_size = 0;
                            use_icc = 0;
                        }
                    } else if (tmp) {
                        free(tmp);
                    }
                }
                if (!use_icc) {
                    memset(&enc, 0, sizeof(enc));
                    enc_ok = 1;
                }
            } else {
                memset(&enc, 0, sizeof(enc));
                enc_ok = 1;
            }

            map_jxl_color(enc_ok ? &enc : NULL, &basic, &color);
            use16 = !(basic.bits_per_sample <= 8 && !color.hdr && !use_icc &&
                      color.primaries == JCP_BT709 && color.transfer == JTR_SRGB);
            say("  jxl header %ux%u bits=%u alpha=%u gray=%d icc=%lu enc=%d tr=%d prim=%d hdr=%d peak=%.0f use16=%d",
                basic.xsize, basic.ysize, basic.bits_per_sample, basic.alpha_bits,
                is_gray, (unsigned long)icc_size, enc_ok, color.transfer,
                color.primaries, color.hdr, color.source_peak_nits, use16);
            continue;
        }
        if (st == JXL_DEC_FRAME) {
            continue;
        }
        if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            if (!have_basic) {
                result = -3;
                goto done;
            }
            JxlPixelFormat fmt;
            memset(&fmt, 0, sizeof(fmt));
            fmt.num_channels = is_gray ? (img->hasAlpha ? 2 : 1) : (img->hasAlpha ? 4 : 3);
            fmt.data_type = use16 ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8;
            fmt.endianness = JXL_NATIVE_ENDIAN;
            fmt.align = 0;
            size_t sz = 0;
            if (JxlDecoderImageOutBufferSize(dec, &fmt, &sz) != JXL_DEC_SUCCESS || sz == 0) {
                say("  JxlDecoderImageOutBufferSize failed");
                result = -3;
                goto done;
            }
            raw = (BYTE *)malloc(sz);
            if (!raw) {
                result = -1004;
                goto done;
            }
            raw_size = sz;
            if (JxlDecoderSetImageOutBuffer(dec, &fmt, raw, sz) != JXL_DEC_SUCCESS) {
                say("  JxlDecoderSetImageOutBuffer failed");
                result = -3;
                goto done;
            }
            continue;
        }
        if (st == JXL_DEC_FULL_IMAGE) {
            got_image = 1;
            break;
        }
        if (st == JXL_DEC_SUCCESS) {
            if (raw)
                got_image = 1;
            break;
        }
        say("  unexpected JXL status %d at step %d", (int)st, step);
        result = -3;
        goto done;
    }

    if (!got_image || !raw || !have_basic) {
        say("  jxl decode incomplete: image=%d raw=%p basic=%d",
            got_image, (void *)raw, have_basic);
        result = -3;
        goto done;
    }

    DWORD t_decode1 = GetTickCount();
    int dw = (int)img->width;
    int dh = (int)img->height;
    int has_alpha = img->hasAlpha;
    int channels = is_gray ? (has_alpha ? 2 : 1) : (has_alpha ? 4 : 3);
    int bytes_per_sample = use16 ? 2 : 1;
    DWORD row_bytes = (DWORD)((size_t)dw * channels * bytes_per_sample);
    if (row_bytes == 0 || (size_t)raw_size < (size_t)row_bytes * dh) {
        say("  bad raw plane size=%lu expected=%lu", (unsigned long)raw_size,
            (unsigned long)((size_t)row_bytes * dh));
        result = -3;
        goto done;
    }

    img->stride = (((DWORD)dw * 24) + 31) / 32 * 4;
    img->pixBytes = img->stride * img->height;
    img->pixels = (BYTE *)calloc(1, img->pixBytes);
    if (!img->pixels) {
        result = -1004;
        goto done;
    }
    if (img->hasAlpha) {
        img->pixels_white = (BYTE *)calloc(1, img->pixBytes);
        if (!img->pixels_white) {
            free(img->pixels);
            img->pixels = NULL;
            result = -1004;
            goto done;
        }
    }

    BYTE *icc_rgba = NULL;
    int icc_done = 0;
    if (g_convert && icc_data) {
        if (g_icc.lib) {
            icc_rgba = icc_transform_rgba(icc_data, icc_size, raw, (int)row_bytes,
                                          dw, dh, use16, has_alpha);
            if (icc_rgba) {
                icc_done = 1;
                say("  ICC applied: bytes=%lu engine=lcms2", (unsigned long)icc_size);
            } else {
                say("  ICC transform failed; fallback to structured/sRGB");
            }
        } else {
            say("  ICC present but lcms2 unavailable; fallback to structured/sRGB");
        }
    }

    if (!icc_done && color.hdr) {
        double observed = observed_peak_nits(&color, raw, (int)row_bytes,
                                             dw, dh, use16, channels, is_gray, has_alpha);
        if (observed > 2000.0 && observed > color.source_peak_nits * 2.0) {
            if (observed > 10000.0) observed = 10000.0;
            color.source_peak_nits = observed;
        }
    }

    if (g_convert && !icc_done) {
        color.tables = build_tables(&color);
        if (!color.tables) {
            result = -1004;
            goto done;
        }
    }

    say("  decoded %dx%d bits=%u alpha=%d convert=%d hdr=%d peak=%.0f trc=%d prim=%d",
        dw, dh, basic.bits_per_sample, has_alpha, g_convert, color.hdr,
        color.source_peak_nits, color.transfer, color.primaries);

    int fast_sdr = g_convert && !icc_done && !color.hdr && !is_gray &&
                   color.primaries == JCP_BT709 && color.transfer == JTR_SRGB;

    if (fast_sdr && !has_alpha && !use16) {
        for (int y = 0; y < dh; y++) {
            const BYTE *s = raw + (size_t)y * row_bytes;
            BYTE *d = img->pixels + (size_t)y * img->stride;
            for (int x = 0; x < dw; x++) {
                d[x * 3 + 0] = s[x * 3 + 2];
                d[x * 3 + 1] = s[x * 3 + 1];
                d[x * 3 + 2] = s[x * 3 + 0];
            }
        }
        DWORD t_convert1 = GetTickCount();
        say("  timing: jxl_decode=%lums color=%lums",
            (unsigned long)(t_decode1 - t_decode0),
            (unsigned long)(t_convert1 - t_decode1));
        img->converted = g_convert;
        free_tables(&color);
        if (icc_rgba) free(icc_rgba);
        result = 0;
        goto done;
    }

    for (int y = 0; y < dh; y++) {
        const BYTE *s = raw + (size_t)y * row_bytes;
        BYTE *d = img->pixels + (size_t)y * img->stride;
        BYTE *w = img->pixels_white ? img->pixels_white + (size_t)y * img->stride : NULL;
        for (int x = 0; x < dw; x++) {
            if (icc_done) {
                const BYTE *p = icc_rgba + ((size_t)y * dw + x) * 4;
                unsigned a = p[3];
                if (!has_alpha) {
                    d[x * 3 + 0] = p[2];
                    d[x * 3 + 1] = p[1];
                    d[x * 3 + 2] = p[0];
                    continue;
                }
                d[x * 3 + 0] = over_checker(p[2], a, x, y);
                d[x * 3 + 1] = over_checker(p[1], a, x, y);
                d[x * 3 + 2] = over_checker(p[0], a, x, y);
                if (w) {
                    w[x * 3 + 0] = over_white(p[2], a);
                    w[x * 3 + 1] = over_white(p[1], a);
                    w[x * 3 + 2] = over_white(p[0], a);
                }
                continue;
            }

            double rr, gg, bb, aa;
            if (use16) {
                const uint16_t *p = (const uint16_t *)s + (size_t)x * channels;
                if (is_gray) {
                    rr = gg = bb = p[0] / 65535.0;
                    aa = has_alpha ? p[1] / 65535.0 : 1.0;
                } else {
                    rr = p[0] / 65535.0;
                    gg = p[1] / 65535.0;
                    bb = p[2] / 65535.0;
                    aa = has_alpha ? p[3] / 65535.0 : 1.0;
                }
            } else {
                const BYTE *p = s + (size_t)x * channels;
                if (is_gray) {
                    rr = gg = bb = p[0] / 255.0;
                    aa = has_alpha ? p[1] / 255.0 : 1.0;
                } else {
                    rr = p[0] / 255.0;
                    gg = p[1] / 255.0;
                    bb = p[2] / 255.0;
                    aa = has_alpha ? p[3] / 255.0 : 1.0;
                }
            }

            unsigned char orr, ogg, obb;
            if (fast_sdr) {
                orr = clamp8(rr);
                ogg = clamp8(gg);
                obb = clamp8(bb);
            } else if (g_convert) {
                convert_pixel(&color, rr, gg, bb, x, y, &orr, &ogg, &obb);
            } else {
                orr = clamp8(rr);
                ogg = clamp8(gg);
                obb = clamp8(bb);
            }

            if (!has_alpha) {
                d[x * 3 + 0] = obb;
                d[x * 3 + 1] = ogg;
                d[x * 3 + 2] = orr;
                continue;
            }

            unsigned a8 = (unsigned)(aa * 255.0 + 0.5);
            d[x * 3 + 0] = over_checker(obb, a8, x, y);
            d[x * 3 + 1] = over_checker(ogg, a8, x, y);
            d[x * 3 + 2] = over_checker(orr, a8, x, y);
            if (w) {
                w[x * 3 + 0] = over_white(obb, a8);
                w[x * 3 + 1] = over_white(ogg, a8);
                w[x * 3 + 2] = over_white(orr, a8);
            }
        }
    }

    DWORD t_convert1 = GetTickCount();
    say("  timing: jxl_decode=%lums color=%lums", (unsigned long)(t_decode1 - t_decode0),
        (unsigned long)(t_convert1 - t_decode1));
    img->converted = g_convert;
    free_tables(&color);
    if (icc_rgba) free(icc_rgba);
    result = 0;

done:
    if (result != 0) {
        if (img->pixels) { free(img->pixels); img->pixels = NULL; }
        if (img->pixels_white) { free(img->pixels_white); img->pixels_white = NULL; }
        free_tables(&color);
    }
    if (raw) free(raw);
    if (icc_data) free(icc_data);
    if (runner) JxlThreadParallelRunnerDestroy(runner);
    JxlDecoderDestroy(dec);
    return result;
}

/* ---------------------------------------------------------------- */
/* plug-in info                                                      */
/* ---------------------------------------------------------------- */
static void choose_extension(void)
{
    char mod[MAX_PATH] = {0};
    GetModuleFileNameA(g_hinst, mod, MAX_PATH);
    char *b = strrchr(mod, '\\');
    b = b ? b + 1 : mod;
    if (lstrlenA(b) >= 9 && _strnicmp(b, "IDE_JXLS", 8) == 0) {
        lstrcpynA(g_ext, "JXLS", sizeof(g_ext));
        lstrcpynA(g_disp, "JXLS (JPEG XL)", sizeof(g_disp));
    } else {
        lstrcpynA(g_ext, "JXL", sizeof(g_ext));
        lstrcpynA(g_disp, "JXL (JPEG XL)", sizeof(g_disp));
    }
}

static void build_info(void)
{
    memset(g_info, 0, sizeof(g_info));
    memset(g_info_ext, 0, sizeof(g_info_ext));
    *(DWORD *)(g_info + 0x00) = 0;
    *(DWORD *)(g_info + 0x04) = 200;
    lstrcpynA((char *)g_info + 0x08, g_disp, 0x2B);
    *(DWORD *)(g_info + 0x34) = 1;
    *(DWORD *)(g_info + 0x38) = (DWORD)g_info_ext;
    *(DWORD *)(g_info + 0x3C) = 1;

    *(DWORD *)(g_info_ext + 0x00) = 0;
    memcpy(g_info_ext + 0x04, g_ext, 4);
    lstrcpynA((char *)g_info_ext + 0x08, g_disp, 0x24);
    memcpy(g_info_ext + 0x30, g_ext, 4);
    *(DWORD *)(g_info_ext + 0x34) = 0;
    *(DWORD *)(g_info_ext + 0x38) = (DWORD)g_ext;
}

/* ---------------------------------------------------------------- */
/* IDP exports                                                       */
/* ---------------------------------------------------------------- */
__declspec(dllexport) int __stdcall IDP_Init(void *host)
{
    (void)host;
    if (g_inited)
        return 0;

    char mod[MAX_PATH];
    GetModuleFileNameA(g_hinst, mod, MAX_PATH);
    char *s = strrchr(mod, '\\');
    if (s) *s = 0;
    lstrcpynA(g_dir, mod, MAX_PATH);

    choose_extension();
    load_settings();
    cache_init();
    icc_init();
    build_info();
    g_inited = 1;

    say("=== IDP_Init (libjxl %u.%u.%u) host=%p dir=%s ext=%s convert=%d",
        JPEGXL_MAJOR_VERSION, JPEGXL_MINOR_VERSION, JPEGXL_PATCH_VERSION,
        host, g_dir, g_ext, g_convert);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_GetPlugInInfo(void **ppInfo)
{
    if (!ppInfo)
        return -5;
    if (!g_inited) {
        choose_extension();
        build_info();
    }
    *ppInfo = g_info;
    return 0;
}

__declspec(dllexport) int __stdcall IDP_OpenImage(void *openInfo, void **ppImage)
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
    if (size > JXL_MAX_INPUT) {
        say("  rejected oversized input: %lu > %lu",
            (unsigned long)size, (unsigned long)JXL_MAX_INPUT);
        return -1;
    }

    JxlSignature sig = JxlSignatureCheck(data, size);
    if (sig != JXL_SIG_CODESTREAM && sig != JXL_SIG_CONTAINER)
        return -1;

    JxlImage *img = (JxlImage *)calloc(1, sizeof(JxlImage));
    if (!img)
        return -1004;
    img->magic = JXL_MAGIC;
    if (path)
        lstrcpynA(img->path, path, MAX_PATH);
    img->src = (BYTE *)malloc(size);
    if (!img->src) {
        free(img);
        return -1004;
    }
    memcpy(img->src, data, size);
    img->srcSize = size;
    img->hash = content_hash64(img->src, img->srcSize);
    say("  content hash=%08lX%08lX",
        (unsigned long)(img->hash >> 32),
        (unsigned long)(img->hash & 0xFFFFFFFFu));

    if (cache_take(img)) {
        *ppImage = img;
        return 0;
    }

    int r = probe_primary(img);
    if (r) {
        if (img->pixels) free(img->pixels);
        if (img->pixels_white) free(img->pixels_white);
        free(img->src);
        free(img);
        return r;
    }
    say("  -> %ux%u alpha=%d (metadata only; pixels deferred to PageDecode)",
        img->width, img->height, img->hasAlpha);
    *ppImage = img;
    return 0;
}

static void fill_page(void *out, const JxlImage *img)
{
    if (!out) return;
    *(DWORD *)((char *)out + 0x00) = img->hasAlpha ? 9 : 1;
    *(DWORD *)((char *)out + 0x04) = img->width;
    *(DWORD *)((char *)out + 0x08) = img->height;
    *(DWORD *)((char *)out + 0x0C) = 8;
    *(DWORD *)((char *)out + 0x10) = 3;
}

__declspec(dllexport) int __stdcall IDP_GetImageInfo(void *h, void *out)
{
    JxlImage *img = (JxlImage *)h;
    if (!img || img->magic != JXL_MAGIC || !out)
        return -5;
    *(DWORD *)((char *)out + 0x00) = 0;
    memcpy((char *)out + 0x04, g_ext, 4);
    *(DWORD *)((char *)out + 0x08) = img->width;
    *(DWORD *)((char *)out + 0x0C) = img->height;
    *(DWORD *)((char *)out + 0x10) = 8;
    *(DWORD *)((char *)out + 0x14) = 3;
    *(DWORD *)((char *)out + 0x18) = 1;
    say("IDP_GetImageInfo -> %ux%u frames=1 alpha=%d", img->width, img->height,
        img->hasAlpha);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_GetPageInfo(void *h, int page, void *out)
{
    JxlImage *img = (JxlImage *)h;
    if (!img || img->magic != JXL_MAGIC || !out)
        return -5;
    if (page < 0 || page >= 1)
        return -2;
    fill_page(out, img);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_PageDecodeStart(void *h, void *pageDesc, void *out)
{
    JxlImage *img = (JxlImage *)h;
    if (!img || img->magic != JXL_MAGIC)
        return -5;
    if (pageDesc)
        say("IDP_PageDecodeStart page=%lu",
            (unsigned long)*(DWORD *)((char *)pageDesc + 0x04));
    if (out) {
        DWORD *q = (DWORD *)out;
        say("IDP_PageDecodeStart out=%p 00=%08lX 14=%lu 18=%lu 1C=%lu 20=%lu",
            out, (unsigned long)q[0], (unsigned long)q[5],
            (unsigned long)q[6], (unsigned long)q[7], (unsigned long)q[8]);
    }
    img->emitted = 0;
    return -4; /* force one-shot IDP_PageDecode, as ACDSee 3.1 expects */
}

__declspec(dllexport) int __stdcall IDP_PageDecodeStep(void *state, void *info)
{
    JxlImage *img = (JxlImage *)state;
    if (!img || img->magic != JXL_MAGIC || !info || !img->pixels)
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
    JxlImage *img = (JxlImage *)h;
    if (!img || img->magic != JXL_MAGIC || !out)
        return -5;
    if (pageDesc) {
        DWORD p = *(DWORD *)((char *)pageDesc + 0x04);
        if (p > 0)
            return -2;
    }
    if (!img->pixels) {
        int r = decode_primary(img);
        if (r) {
            say("  lazy decode failed rc=%d", r);
            return r;
        }
    }
    if (!img->pixels)
        return -3;

    DWORD *q = (DWORD *)out;
    int conversion = (q[8] == 0 && q[9] == 0 && q[10] == 0);
    if (pageDesc)
        say("IDP_PageDecode page=%lu",
            (unsigned long)*(DWORD *)((char *)pageDesc + 0x04));
    say("IDP_PageDecode out=%p 20=%lu 24=%lu 28=%lu 2C=%lu 3C=%lu mode=%s",
        out, (unsigned long)q[8], (unsigned long)q[9],
        (unsigned long)q[10], (unsigned long)q[11], (unsigned long)q[15],
        conversion ? "convert/white" : "display/checker");

    const BYTE *pixels = (conversion && img->pixels_white)
                       ? img->pixels_white : img->pixels;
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
    for (UINT y = 0; y < img->height; y++)
        memcpy(bmp + 0x28 + (size_t)(img->height - 1 - y) * stride,
               pixels + (size_t)y * stride, stride);
    *(void **)((char *)out + 0x04) = bmp;
    say("IDP_PageDecode -> DIB %ux%u", img->width, img->height);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_CloseImage(void *h)
{
    JxlImage *img = (JxlImage *)h;
    if (!img || img->magic != JXL_MAGIC)
        return 0;
    cache_put(img);
    if (img->pixels) free(img->pixels);
    if (img->pixels_white) free(img->pixels_white);
    if (img->src) free(img->src);
    img->magic = 0;
    free(img);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_Help(void *a, int mode, void *c)
{
    (void)a; (void)mode; (void)c;
    char msg[512];
    wsprintfA(msg, "JPEG XL decode plug-in for ACDSee 3.x\r\n"
                   "Backend: libjxl %u.%u.%u (decode-only)\r\n"
                   "Color conversion: %s",
              JPEGXL_MAJOR_VERSION, JPEGXL_MINOR_VERSION, JPEGXL_PATCH_VERSION,
              g_convert ? "on (sRGB)" : "off");
    MessageBoxA(NULL, msg, "IDE_JXL", MB_OK);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_ShowPlugInDialog(void *a)
{
    (void)a;
    int r = MessageBoxA(NULL,
        "JPEG XL decode plug-in\r\n\r\n"
        "Enable sRGB color conversion?\r\n"
        "Yes = convert HDR/wide-gamut JXL to SDR sRGB\r\n"
        "No  = pass decoded RGB unchanged",
        "IDE_JXL", MB_YESNO | MB_ICONQUESTION);
    if (r == IDYES || r == IDNO) {
        g_convert = (r == IDYES) ? 1 : 0;
        save_settings();
    }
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