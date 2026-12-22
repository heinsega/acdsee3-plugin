// ideavif.c -- AVIF decode plug-in (IDP) for ACDSee 3.x.
//
// Backend: 32-bit libheif.dll + libde265.dll, dynamically linked;
// AV1/dav1d is statically built into libheif.dll.
//
// IDP contract notes (same as IDE_WEBP):
//   - ACDSee 3.1 takes the one-shot IDP_PageDecode path.
//   - PageDecode out+0x04 is a BITMAPINFOHEADER + 24bpp BGR pixels.
//   - imageInfo is never memset; +0x1C onward is host data.
//   - GetPageInfo must reject invalid page numbers.
//
// Color handling:
//   - libheif decodes AV1 to RGB.
//   - With color conversion enabled (default), the plug-in applies the NCLX
//     primaries/transfer and writes sRGB 8-bit BGR.  ACDSee 3.1 displays that
//     as its normal SDR/sRGB image.
//   - The switch is stored in HKCU\Software\ACD Systems\IDE_AVIF\ColorConvert.
//     IDP_ShowPlugInDialog toggles it.

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>

#include "libheif/heif.h"
#include "lcms2.h"

#define HEIC_MAGIC 0x43494548UL /* 'HEIC' */
#define HEIC_MAX_PIXELS 100000000u
#define HEIC_MAX_DIM 16384
#define HEIC_MAX_INPUT (256u * 1024u * 1024u)
#define HEIC_REF_WHITE 203.0   /* BT.2408 HDR reference white, nits */
#define HEIC_SDR_WHITE 100.0   /* BT.2408 SDR reference white, nits */
#define HEIC_DEFAULT_PEAK 1000.0
#define HEIC_TARGET_WHITE 203.0

static HINSTANCE g_hinst;
static int g_inited;
static int g_convert = 1;
static char g_dir[MAX_PATH];
static char g_ext[8] = "AVIF";
static char g_disp[0x30] = "AVIF (AV1)";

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
    lstrcatA(p, "\\Temp\\AVIF_IDP.log");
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
#define HEIC_REG_KEY "Software\\ACD Systems\\IDE_AVIF"

static void load_settings(void)
{
    HKEY k;
    DWORD v = 1, n = sizeof(v), type = 0;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, HEIC_REG_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS) {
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
    if (RegCreateKeyExA(HKEY_CURRENT_USER, HEIC_REG_KEY, 0, NULL, 0,
                        KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) {
        RegSetValueExA(k, "ColorConvert", 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
        RegCloseKey(k);
    }
}

/* ---------------------------------------------------------------- */
/* optional LittleCMS2                                              */
/* ---------------------------------------------------------------- */
/* lcms2 built with MinGW uses the default C calling convention on x86. */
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
    /* Never fall back to a bare "lcms2.dll": the current directory can be a
       VMware drag-and-drop staging folder or another application's directory.
       ICC is optional; only load the copy shipped next to this plug-in. */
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

/* Transform decoded RGBA into sRGB RGBA8.  Returns malloc'ed buffer or NULL. */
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
                d16[x * 4 + 0] = s16[x * (has_alpha ? 4 : 3) + 0];
                d16[x * 4 + 1] = s16[x * (has_alpha ? 4 : 3) + 1];
                d16[x * 4 + 2] = s16[x * (has_alpha ? 4 : 3) + 2];
                d16[x * 4 + 3] = has_alpha ? s16[x * 4 + 3] : 65535;
            }
        } else {
            memcpy(d, s, (size_t)w * 4);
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
    /* SMPTE ST 2084 EOTF, normalized to 100 nits for the SDR preview. */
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

/* PQ code [0,1] -> absolute luminance in cd/m2. */
static double pq_eotf_nits(double c)
{
    if (c < 0.0) c = 0.0;
    if (c > 1.0) c = 1.0;
    return pq_to_linear(c) * 10000.0;
}

/* absolute luminance in cd/m2 -> PQ code [0,1]. */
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

#define HEIC_LUT_N 4096
#define HEIC_TONE_MAX 64.0

typedef struct {
    double decode[HEIC_LUT_N]; /* code -> linear source (nits for PQ, scene for HLG) */
    double encode[HEIC_LUT_N]; /* linear sRGB -> sRGB-encoded 0..1 */
    double tone[HEIC_LUT_N];   /* Y relative to target white -> mapped */
    double hlg_ootf[HEIC_LUT_N]; /* HLG scene Y -> OOTF factor */
} HeicTables;

typedef struct {
    enum heif_color_primaries primaries;
    enum heif_transfer_characteristics transfer;
    int hdr;
    double source_peak_nits;
    double target_white_nits;
    HeicTables *tables;
} HeicColorInfo;

/* ITU-R BT.2390 EETF, driven through PQ code space.
   x is linear light relative to target white (1.0 == target white).
   This is the same form used by the Jellyfin/FFmpeg BT.2390 EETF:
   rescale to PQ, apply the Hermite knee, convert back to linear. */
static double bt2390_linear(double x, const HeicColorInfo *ci)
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

static int is_hdr_transfer(enum heif_transfer_characteristics t);
static double decode_transfer(double c, enum heif_transfer_characteristics t);

static void read_color_info(struct heif_image_handle *h,
                            const struct heif_color_profile_nclx *nclx,
                            HeicColorInfo *ci)
{
    ci->primaries = heif_color_primaries_ITU_R_BT_709_5;
    ci->transfer = heif_transfer_characteristic_IEC_61966_2_1;
    ci->source_peak_nits = HEIC_DEFAULT_PEAK;
    ci->target_white_nits = HEIC_TARGET_WHITE;

    if (nclx) {
        if (nclx->color_primaries != heif_color_primaries_unspecified)
            ci->primaries = nclx->color_primaries;
        if (nclx->transfer_characteristics != heif_transfer_characteristic_unspecified)
            ci->transfer = nclx->transfer_characteristics;
    }

    /* If the transfer is known HDR but primaries are unspecified, BT.2020 is
       the most likely container space.  If transfer itself is unknown, the
       caller will use the sRGB/SDR fallback below. */
    if (nclx && nclx->color_primaries == heif_color_primaries_unspecified &&
        is_hdr_transfer(ci->transfer))
        ci->primaries = heif_color_primaries_ITU_R_BT_2020_2_and_2100_0;

    ci->hdr = is_hdr_transfer(ci->transfer);
    if (ci->transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_HLG)
        ci->source_peak_nits = 1000.0;

    if (ci->transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_PQ) {
        struct heif_mastering_display_colour_volume mdcv;
        struct heif_content_light_level clli;
        double peak = 0.0;

        memset(&mdcv, 0, sizeof(mdcv));
        if (heif_image_handle_get_mastering_display_colour_volume(h, &mdcv)) {
            struct heif_decoded_mastering_display_colour_volume dm;
            memset(&dm, 0, sizeof(dm));
            if (heif_mastering_display_colour_volume_decode(&mdcv, &dm).code == 0 &&
                dm.max_display_mastering_luminance > 1.0)
                peak = dm.max_display_mastering_luminance;
        }
        memset(&clli, 0, sizeof(clli));
        if (heif_image_handle_get_content_light_level(h, &clli) &&
            clli.max_content_light_level > 0)
            peak = clli.max_content_light_level;

        if (peak > 0.0) {
            if (peak < 100.0) peak = 100.0;
            if (peak > 10000.0) peak = 10000.0;
            ci->source_peak_nits = peak;
        }
    }
}

static double observed_peak_nits(const HeicColorInfo *ci,
                                 const uint8_t *src, int stride,
                                 int dw, int dh, int use16,
                                 int range_bits, int has_alpha)
{
    if (!ci->hdr)
        return 0.0;

    double maxv = (double)((1u << range_bits) - 1u);
    if (maxv <= 0.0) maxv = 255.0;
    double max_y = 0.0;

    for (int y = 0; y < dh; y++) {
        const uint8_t *s = src + (size_t)y * stride;
        for (int x = 0; x < dw; x++) {
            double r, g, b;
            if (use16) {
                const uint16_t *p = (const uint16_t *)s;
                r = p[0] / maxv;
                g = p[1] / maxv;
                b = p[2] / maxv;
                s += has_alpha ? 8 : 6;
            } else {
                r = s[0] / 255.0;
                g = s[1] / 255.0;
                b = s[2] / 255.0;
                s += 4;
            }
            if (ci->transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_PQ) {
                double yr = 0.2627 * pq_eotf_nits(r) +
                            0.6780 * pq_eotf_nits(g) +
                            0.0593 * pq_eotf_nits(b);
                if (yr > max_y) max_y = yr;
            } else if (ci->transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_HLG) {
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

    if (ci->transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_HLG)
        return ci->source_peak_nits * pow(max_y, 0.2);

    return max_y;
}

static double lut_lookup(const double *lut, double x, double max_x)
{
    if (x <= 0.0) return lut[0];
    if (x >= max_x) return lut[HEIC_LUT_N - 1];
    double f = x * (HEIC_LUT_N - 1) / max_x;
    int i = (int)f;
    double frac = f - i;
    if (i >= HEIC_LUT_N - 1) return lut[HEIC_LUT_N - 1];
    return lut[i] * (1.0 - frac) + lut[i + 1] * frac;
}

static HeicTables *build_tables(const HeicColorInfo *ci)
{
    HeicTables *t = (HeicTables *)calloc(1, sizeof(HeicTables));
    if (!t)
        return NULL;

    for (int i = 0; i < HEIC_LUT_N; i++) {
        double x = (double)i / (HEIC_LUT_N - 1);
        double lin;
        if (ci->transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_PQ)
            lin = pq_eotf_nits(x);
        else if (ci->transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_HLG)
            lin = hlg_to_linear(x);
        else
            lin = decode_transfer(x, ci->transfer);
        t->decode[i] = lin;
        t->encode[i] = linear_to_srgb(x);
        t->tone[i] = bt2390_linear(x * HEIC_TONE_MAX, ci);
        t->hlg_ootf[i] = pow(x, 0.2); /* 1.2 - 1, OOTF exponent */
    }
    return t;
}

static void free_tables(HeicColorInfo *ci)
{
    if (ci->tables) {
        free(ci->tables);
        ci->tables = NULL;
    }
}

static double decode_transfer(double c, enum heif_transfer_characteristics t)
{
    if (c < 0.0) c = 0.0;
    if (c > 1.0) c = 1.0;
    switch (t) {
    case heif_transfer_characteristic_IEC_61966_2_1:
    case heif_transfer_characteristic_unspecified:
        return srgb_to_linear(c);
    case heif_transfer_characteristic_ITU_R_BT_709_5:
    case heif_transfer_characteristic_ITU_R_BT_601_6:
    case heif_transfer_characteristic_SMPTE_240M:
    case heif_transfer_characteristic_ITU_R_BT_2020_2_10bit:
    case heif_transfer_characteristic_ITU_R_BT_2020_2_12bit:
        return gamma24_to_linear(c);
    case heif_transfer_characteristic_linear:
        return c;
    case heif_transfer_characteristic_ITU_R_BT_2100_0_PQ:
        return pq_to_linear(c);
    case heif_transfer_characteristic_SMPTE_ST_428_1:
        /* DCDM ST 428-1 uses gamma 2.6; it is not PQ. */
        return pow(c, 2.6);
    case heif_transfer_characteristic_ITU_R_BT_2100_0_HLG:
        return hlg_to_linear(c);
    default:
        return srgb_to_linear(c);
    }
}

static int is_hdr_transfer(enum heif_transfer_characteristics t)
{
    return t == heif_transfer_characteristic_ITU_R_BT_2100_0_PQ ||
           t == heif_transfer_characteristic_ITU_R_BT_2100_0_HLG;
}

/* Source linear RGB -> linear sRGB. */
static void primaries_matrix(enum heif_color_primaries p, mat3 *out)
{
    /* Each matrix already includes the XYZ -> sRGB step. */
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

    if (p == heif_color_primaries_SMPTE_EG_432_1) { /* Display P3 */
        memcpy(out->m, p3_to_srgb, sizeof(p3_to_srgb));
    } else if (p == heif_color_primaries_ITU_R_BT_2020_2_and_2100_0) {
        memcpy(out->m, bt2020_to_srgb, sizeof(bt2020_to_srgb));
    } else if (p == heif_color_primaries_SMPTE_RP_431_2) { /* Adobe RGB */
        memcpy(out->m, adobe_to_srgb, sizeof(adobe_to_srgb));
    }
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

/* Convert one source RGB triplet (already YCbCr->RGB by libheif) to sRGB.
   SDR is a plain transfer/matrix/encode path.
   PQ/HLG are converted to absolute/scene linear light, mapped by a
   luminance-domain BT.2390 EETF, then encoded to SDR sRGB. */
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

/* Photoshop-style transparency checkerboard: 16x16 px, #FFFFFF / #CCCCCC. */
static unsigned char checker_bg(int px, int py)
{
    return ((((px >> 4) ^ (py >> 4)) & 1) ? 255 : 204);
}

static unsigned char over_checker(unsigned src, unsigned a, int px, int py)
{
    unsigned bg = checker_bg(px, py);
    return (unsigned char)((src * a + bg * (255u - a) + 127u) / 255u);
}

/* Conversion has no alpha channel; ACDSee's own converter fills white. */
static unsigned char over_white(unsigned src, unsigned a)
{
    return (unsigned char)((src * a + 255u * (255u - a) + 127u) / 255u);
}

static unsigned char encode_srgb(const HeicTables *t, double x, int px, int py)
{
    double e = lut_lookup(t->encode, x, 1.0);
    double n = ((bayer8[py & 7][px & 7] + 0.5) / 64.0 - 0.5) / 255.0;
    return clamp8(e + n);
}

/* Keep the output in sRGB gamut without a hard per-channel clip.
   Highlights are gently desaturated toward luminance, then chroma is
   compressed toward the luminance axis. */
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

static void convert_pixel(const HeicColorInfo *ci,
                          double r, double g, double b,
                          int px, int py,
                          unsigned char *outr, unsigned char *outg, unsigned char *outb)
{
    mat3 m;
    primaries_matrix(ci->primaries, &m);
    const HeicTables *t = ci->tables;
    if (!t)
        return;

    if (!ci->hdr) {
        /* SDR reference white is 100 nits; SDR code values stay relative
           to that white point, so no tone-map normalization is applied. */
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

    if (ci->transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_HLG) {
        /* BT.2100 HLG: inverse OETF -> scene linear, then OOTF.
           The OOTF uses scene BT.2020 luminance and system gamma 1.2. */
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
        /* PQ LUT stores absolute luminance in cd/m2. */
        lr = lut_lookup(t->decode, r, 1.0);
        lg = lut_lookup(t->decode, g, 1.0);
        lb = lut_lookup(t->decode, b, 1.0);
    }

    /* Source linear RGB (nits) -> linear sRGB (still nits). */
    double sr, sg, sb;
    apply_matrix(&m, lr, lg, lb, &sr, &sg, &sb);

    sr /= ci->target_white_nits;
    sg /= ci->target_white_nits;
    sb /= ci->target_white_nits;

    /* Luminance-domain BT.2390 tone mapping; scale RGB to preserve hue. */
    double y = 0.2126 * sr + 0.7152 * sg + 0.0722 * sb;
    if (y > 1e-9) {
        double mapped = lut_lookup(t->tone, y, HEIC_TONE_MAX);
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
/* image object                                                      */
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
    BYTE *pixels;          /* BGR24 display, checkerboard-composited */
    BYTE *pixels_white;    /* BGR24 conversion, white-composited (alpha only) */
    DWORD pixBytes;
    DWORD stride;
    UINT width, height;
    int hasAlpha;
    int converted;
    UINT page;
    int emitted;
} HeicImage;

/* ACDSee normally opens the same file twice (metadata probe, then display).
   Keep the last decoded surface for the immediate reopen.  This is a
   single-entry cache; it removes the second full HEVC decode. */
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
} HeicCache;

static HeicCache g_cache;
static CRITICAL_SECTION g_cache_cs;
static int g_cache_cs_ready;

static void cache_init(void)
{
    if (!g_cache_cs_ready) {
        InitializeCriticalSection(&g_cache_cs);
        g_cache_cs_ready = 1;
    }
}

static int cache_take(HeicImage *img)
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

static void cache_put(HeicImage *img)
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

/* Parse container metadata and primary image dimensions only.
   Does not decode pixels or allocate pixel surfaces. */
static int probe_primary(HeicImage *img)
{
    if (!img || !img->src || img->srcSize < 16)
        return -1;

    struct heif_context *ctx = heif_context_alloc();
    if (!ctx)
        return -1004;

    struct heif_error e = heif_context_read_from_memory_without_copy(
        ctx, img->src, img->srcSize, NULL);
    if (e.code) {
        say("  heif metadata read failed: %d %s", e.code, e.message);
        heif_context_free(ctx);
        return -1;
    }

    struct heif_image_handle *h = NULL;
    e = heif_context_get_primary_image_handle(ctx, &h);
    if (e.code || !h) {
        say("  heif metadata primary failed: %d %s", e.code, e.message);
        heif_context_free(ctx);
        return -1;
    }

    int hw = heif_image_handle_get_width(h);
    int hh = heif_image_handle_get_height(h);
    if (hw <= 0 || hh <= 0 || hw > HEIC_MAX_DIM || hh > HEIC_MAX_DIM ||
        (unsigned long long)hw * (unsigned long long)hh > HEIC_MAX_PIXELS) {
        say("  rejected dimensions %dx%d (max side %d, max pixels %u)",
            hw, hh, HEIC_MAX_DIM, HEIC_MAX_PIXELS);
        heif_image_handle_release(h);
        heif_context_free(ctx);
        return -1;
    }

    img->width = (UINT)hw;
    img->height = (UINT)hh;
    img->hasAlpha = heif_image_handle_has_alpha_channel(h) ? 1 : 0;
    img->converted = 0;
    say("  heif metadata %dx%d alpha=%d (lazy; pixels deferred to PageDecode)",
        hw, hh, img->hasAlpha);

    heif_image_handle_release(h);
    heif_context_free(ctx);
    return 0;
}

/* Decode the primary image to BGR24.  Returns 0 on success. */
static int decode_primary(HeicImage *img)
{
    if (!img || !img->src || img->srcSize < 16)
        return -1;

    struct heif_context *ctx = heif_context_alloc();
    if (!ctx)
        return -1004;
    int threads = decode_thread_count();
    say("  decode threads=%d", threads);
    heif_context_set_max_decoding_threads(ctx, threads);

    struct heif_error e = heif_context_read_from_memory_without_copy(
        ctx, img->src, img->srcSize, NULL);
    if (e.code) {
        say("  heif read failed: %d %s", e.code, e.message);
        heif_context_free(ctx);
        return -1;
    }

    struct heif_image_handle *h = NULL;
    e = heif_context_get_primary_image_handle(ctx, &h);
    if (e.code || !h) {
        say("  heif primary failed: %d %s", e.code, e.message);
        heif_context_free(ctx);
        return -1;
    }

    int hw = heif_image_handle_get_width(h);
    int hh = heif_image_handle_get_height(h);
    if (hw <= 0 || hh <= 0 || hw > HEIC_MAX_DIM || hh > HEIC_MAX_DIM ||
        (unsigned long long)hw * (unsigned long long)hh > HEIC_MAX_PIXELS) {
        say("  rejected dimensions %dx%d (max side %d, max pixels %u)",
            hw, hh, HEIC_MAX_DIM, HEIC_MAX_PIXELS);
        heif_image_handle_release(h);
        heif_context_free(ctx);
        return -1;
    }

    img->hasAlpha = heif_image_handle_has_alpha_channel(h) ? 1 : 0;

    int encoded_bits = heif_image_handle_get_luma_bits_per_pixel(h);
    if (encoded_bits < 8 || encoded_bits > 16)
        encoded_bits = 8;

    struct heif_color_profile_nclx *nclx = NULL;
    if (heif_image_handle_get_nclx_color_profile(h, &nclx).code)
        nclx = NULL;

    BYTE *icc_data = NULL;
    DWORD icc_size = 0;
    enum heif_color_profile_type cpt = heif_image_handle_get_color_profile_type(h);
    if (cpt == heif_color_profile_type_prof || cpt == heif_color_profile_type_rICC) {
        size_t sz = heif_image_handle_get_raw_color_profile_size(h);
        if (sz > 0 && sz <= 16 * 1024 * 1024) {
            icc_data = (BYTE *)malloc(sz);
            if (icc_data) {
                if (heif_image_handle_get_raw_color_profile(h, icc_data).code) {
                    free(icc_data);
                    icc_data = NULL;
                } else {
                    icc_size = (DWORD)sz;
                }
            }
        }
    }

    HeicColorInfo color;
    memset(&color, 0, sizeof(color));
    read_color_info(h, nclx, &color);

    int use16 = encoded_bits > 8;
    enum heif_chroma chroma;
    if (use16)
        chroma = img->hasAlpha ? heif_chroma_interleaved_RRGGBBAA_LE
                               : heif_chroma_interleaved_RRGGBB_LE;
    else
        chroma = heif_chroma_interleaved_RGBA;

    struct heif_image *im = NULL;
    DWORD t_decode0 = GetTickCount();
    e = heif_decode_image(h, &im, heif_colorspace_RGB, chroma, NULL);
    DWORD t_decode1 = GetTickCount();
    if (e.code || !im) {
        say("  heif decode failed: %d %s (bits=%d)", e.code, e.message, encoded_bits);
        if (icc_data) free(icc_data);
        if (nclx) heif_nclx_color_profile_free(nclx);
        heif_image_handle_release(h);
        heif_context_free(ctx);
        return -3;
    }

    int stride = 0;
    const uint8_t *src = heif_image_get_plane_readonly(im, heif_channel_interleaved, &stride);
    int dw = heif_image_get_width(im, heif_channel_interleaved);
    int dh = heif_image_get_height(im, heif_channel_interleaved);
    int range_bits = heif_image_get_bits_per_pixel_range(im, heif_channel_interleaved);
    if (range_bits < 8 || range_bits > 16)
        range_bits = encoded_bits;
    int bytes_per_pixel = use16 ? (img->hasAlpha ? 8 : 6) : 4;
    if (!src || dw <= 0 || dh <= 0 || stride < dw * bytes_per_pixel) {
        say("  bad plane %p %dx%d stride=%d bpp=%d", (const void *)src, dw, dh,
            stride, bytes_per_pixel);
        heif_image_release(im);
        if (icc_data) free(icc_data);
        if (nclx) heif_nclx_color_profile_free(nclx);
        heif_image_handle_release(h);
        heif_context_free(ctx);
        return -3;
    }

    img->width = (UINT)dw;
    img->height = (UINT)dh;
    img->stride = (((DWORD)dw * 24) + 31) / 32 * 4;
    img->pixBytes = img->stride * img->height;
    img->pixels = (BYTE *)calloc(1, img->pixBytes);
    if (!img->pixels) {
        heif_image_release(im);
        if (icc_data) free(icc_data);
        if (nclx) heif_nclx_color_profile_free(nclx);
        heif_image_handle_release(h);
        heif_context_free(ctx);
        return -1004;
    }
    if (img->hasAlpha) {
        img->pixels_white = (BYTE *)calloc(1, img->pixBytes);
        if (!img->pixels_white) {
            free(img->pixels);
            img->pixels = NULL;
            heif_image_release(im);
            if (icc_data) free(icc_data);
            if (nclx) heif_nclx_color_profile_free(nclx);
            heif_image_handle_release(h);
            heif_context_free(ctx);
            return -1004;
        }
    }

    BYTE *icc_rgba = NULL;
    int icc_done = 0;
    if (g_convert && icc_data) {
        if (g_icc.lib) {
            icc_rgba = icc_transform_rgba(icc_data, icc_size, src, stride, dw, dh,
                                          use16, img->hasAlpha);
            if (icc_rgba) {
                icc_done = 1;
                say("  ICC applied: bytes=%lu engine=lcms2", (unsigned long)icc_size);
            } else {
                say("  ICC transform failed; fallback to NCLX/sRGB");
            }
        } else {
            say("  ICC present but lcms2 unavailable; fallback to NCLX/sRGB");
        }
    }

    if (!icc_done && color.hdr) {
        double observed = observed_peak_nits(&color, src, stride, dw, dh, use16,
                                             range_bits, img->hasAlpha);
        /* Use detected content peak only when it is clearly above the
           fallback.  A single saturated/edge pixel should not re-anchor the
           whole image's tone curve. */
        if (observed > 2000.0 && observed > color.source_peak_nits * 2.0) {
            if (observed > 10000.0) observed = 10000.0;
            color.source_peak_nits = observed;
        }
    }

    if (g_convert && !icc_done) {
        color.tables = build_tables(&color);
        if (!color.tables) {
            if (img->pixels) { free(img->pixels); img->pixels = NULL; }
            if (img->pixels_white) { free(img->pixels_white); img->pixels_white = NULL; }
            if (icc_data) free(icc_data);
            heif_image_release(im);
            if (nclx) heif_nclx_color_profile_free(nclx);
            heif_image_handle_release(h);
            heif_context_free(ctx);
            return -1004;
        }
    }

    say("  decoded %dx%d bits=%d range=%d alpha=%d convert=%d hdr=%d peak=%.0f sdr=%.0f trc=%d prim=%d",
        dw, dh, encoded_bits, range_bits, img->hasAlpha, g_convert, color.hdr,
        color.source_peak_nits, HEIC_SDR_WHITE, (int)color.transfer, (int)color.primaries);

    double maxv = (double)((1u << range_bits) - 1u);
    if (maxv <= 0.0) maxv = 255.0;

    /* Fast path for the overwhelmingly common SDR BT.709/sRGB case.
       The generic path builds a 3x3 matrix and does transfer lookups for
       every pixel; that dominated 12 MP decode time (about 500 ms). */
    int fast_sdr = g_convert && !color.hdr && !icc_done &&
                   color.primaries == heif_color_primaries_ITU_R_BT_709_5 &&
                   color.transfer == heif_transfer_characteristic_IEC_61966_2_1;
    if (fast_sdr) {
        unsigned maxi = (1u << range_bits) - 1u;
        for (int y = 0; y < dh; y++) {
            const uint8_t *s = src + (size_t)y * stride;
            BYTE *d = img->pixels + (size_t)y * img->stride;
            BYTE *w = img->pixels_white ? img->pixels_white + (size_t)y * img->stride : NULL;
            for (int x = 0; x < dw; x++) {
                unsigned r, g, b, a;
                if (use16) {
                    const uint16_t *p16 = (const uint16_t *)s;
                    r = (p16[0] * 255u + maxi / 2u) / maxi;
                    g = (p16[1] * 255u + maxi / 2u) / maxi;
                    b = (p16[2] * 255u + maxi / 2u) / maxi;
                    a = img->hasAlpha ? (p16[3] * 255u + maxi / 2u) / maxi : 255u;
                    s += img->hasAlpha ? 8 : 6;
                } else {
                    r = s[0]; g = s[1]; b = s[2];
                    a = img->hasAlpha ? s[3] : 255u;
                    s += 4;
                }
                if (!img->hasAlpha) {
                    d[x * 3 + 0] = (BYTE)b;
                    d[x * 3 + 1] = (BYTE)g;
                    d[x * 3 + 2] = (BYTE)r;
                } else {
                    d[x * 3 + 0] = over_checker(b, a, x, y);
                    d[x * 3 + 1] = over_checker(g, a, x, y);
                    d[x * 3 + 2] = over_checker(r, a, x, y);
                    if (w) {
                        w[x * 3 + 0] = over_white(b, a);
                        w[x * 3 + 1] = over_white(g, a);
                        w[x * 3 + 2] = over_white(r, a);
                    }
                }
            }
        }
        goto color_done;
    }

    for (int y = 0; y < dh; y++) {
        const uint8_t *s = src + (size_t)y * stride;
        BYTE *d = img->pixels + (size_t)y * img->stride;
        BYTE *w = img->pixels_white ? img->pixels_white + (size_t)y * img->stride : NULL;
        for (int x = 0; x < dw; x++) {
            if (icc_done) {
                const BYTE *p = icc_rgba + ((size_t)y * dw + x) * 4;
                unsigned a = p[3];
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
                const uint16_t *p16 = (const uint16_t *)s;
                rr = p16[0] / maxv;
                gg = p16[1] / maxv;
                bb = p16[2] / maxv;
                aa = img->hasAlpha ? p16[3] / maxv : 1.0;
                s += img->hasAlpha ? 8 : 6;
            } else {
                rr = s[0] / 255.0;
                gg = s[1] / 255.0;
                bb = s[2] / 255.0;
                aa = s[3] / 255.0;
                s += 4;
            }

            unsigned char orr, ogg, obb;
            if (g_convert) {
                convert_pixel(&color, rr, gg, bb, x, y, &orr, &ogg, &obb);
            } else {
                orr = clamp8(rr);
                ogg = clamp8(gg);
                obb = clamp8(bb);
            }
            /* Transparency is shown over a Photoshop-style checkerboard. */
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
color_done:
    ;
    DWORD t_convert1 = GetTickCount();
    say("  timing: heif_decode=%lums color=%lums", (unsigned long)(t_decode1 - t_decode0),
        (unsigned long)(t_convert1 - t_decode1));
    img->converted = g_convert;
    free_tables(&color);
    if (icc_rgba) free(icc_rgba);
    if (icc_data) free(icc_data);

    heif_image_release(im);
    if (nclx) heif_nclx_color_profile_free(nclx);
    heif_image_handle_release(h);
    heif_context_free(ctx);
    return 0;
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
    if (lstrlenA(b) >= 9 && _strnicmp(b, "IDE_AVIFS", 9) == 0) {
        lstrcpynA(g_ext, "AVIFS", sizeof(g_ext));
        lstrcpynA(g_disp, "AVIFS (AV1)", sizeof(g_disp));
    } else {
        lstrcpynA(g_ext, "AVIF", sizeof(g_ext));
        lstrcpynA(g_disp, "AVIF (AV1)", sizeof(g_disp));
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

    struct heif_error e = heif_init(NULL);
    say("=== IDP_Init (libheif %s) host=%p dir=%s ext=%s convert=%d init=%d",
        heif_get_version(), host, g_dir, g_ext, g_convert, e.code);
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
    if (size > HEIC_MAX_INPUT) {
        say("  rejected oversized input: %lu > %lu",
            (unsigned long)size, (unsigned long)HEIC_MAX_INPUT);
        return -1;
    }

    /* ftyp brand check, but let libheif do the real validation. */
    if (memcmp(data + 4, "ftyp", 4) != 0)
        return -1;

    HeicImage *img = (HeicImage *)calloc(1, sizeof(HeicImage));
    if (!img)
        return -1004;
    img->magic = HEIC_MAGIC;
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
    say("  -> %ux%u alpha=%d converted=%d", img->width, img->height,
        img->hasAlpha, img->converted);
    *ppImage = img;
    return 0;
}

static void fill_page(void *out, const HeicImage *img)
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
    HeicImage *img = (HeicImage *)h;
    if (!img || img->magic != HEIC_MAGIC || !out)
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
    HeicImage *img = (HeicImage *)h;
    if (!img || img->magic != HEIC_MAGIC || !out)
        return -5;
    if (page < 0 || page >= 1)
        return -2;
    fill_page(out, img);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_PageDecodeStart(void *h, void *pageDesc, void *out)
{
    HeicImage *img = (HeicImage *)h;
    if (!img || img->magic != HEIC_MAGIC)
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
    HeicImage *img = (HeicImage *)state;
    if (!img || img->magic != HEIC_MAGIC || !info || !img->pixels)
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
    HeicImage *img = (HeicImage *)h;
    if (!img || img->magic != HEIC_MAGIC || !out)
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
    HeicImage *img = (HeicImage *)h;
    if (!img || img->magic != HEIC_MAGIC)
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
    wsprintfA(msg, "AVIF decode plug-in for ACDSee 3.x\r\n"
                   "Backend: libheif %s (built-in)\r\n"
                   "Color conversion: %s",
              heif_get_version(), g_convert ? "on (sRGB)" : "off");
    MessageBoxA(NULL, msg, "IDE_AVIF", MB_OK);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_ShowPlugInDialog(void *a)
{
    (void)a;
    int r = MessageBoxA(NULL,
        "AVIF decode plug-in\r\n\r\n"
        "Enable sRGB color conversion?\r\n"
        "Yes = convert HDR/wide-gamut AVIF to SDR sRGB\r\n"
        "No  = pass decoded RGB unchanged",
        "IDE_AVIF", MB_YESNO | MB_ICONQUESTION);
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
