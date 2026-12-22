// idesvg.c -- static read-only SVG decode plug-in (IDP) for ACDSee 3.x.
// Backend: 32-bit svg_core.dll (resvg 0.51.0 / usvg 0.51.0).
//
// Output contract:
//   - 24bpp BGR DIB, bottom-up, stride DWORD aligned.
//   - Display mode: alpha is composited over 16x16 #FFFFFF/#CCCCCC checker.
//   - Conversion mode (pageDecode out+0x20/24/28 all zero): white background.
//   - Any plug-in-level failure becomes a 640x480 "cannot display" placeholder.

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>

#include "svg_bridge.h"

#define SVG_MAGIC 0x53564731u
#define MAX_INPUT_BYTES (16u * 1024u * 1024u)
#define PLACEHOLDER_W 640u
#define PLACEHOLDER_H 480u

#define CACHE_SLOTS 2
#define CACHE_MAX_BYTES (64u * 1024u * 1024u)
#define CACHE_ENTRY_MAX (32u * 1024u * 1024u)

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
        lstrcatA(p, "\\Temp\\SVG_IDP.log");
    else
        lstrcpyA(p, "C:\\SVG_IDP.log");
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
/* V15 lightweight / non-lightweight anchor heuristics               */
/* ---------------------------------------------------------------- */
typedef struct {
    unsigned long long file_bytes_max;
    unsigned long long pixels_max;
    unsigned int side_max;
    unsigned int elements_max;
    unsigned int groups_max;
    unsigned int paths_max;
    unsigned int path_cmds_max;
    unsigned int filters_max;
    unsigned int patterns_max;
    unsigned int gradients_max;
    unsigned int images_max;
    unsigned int texts_max;
    unsigned int depth_max;
    unsigned int heavy_filters_max;
    unsigned int scan_error_is_light;
} SvgLightAnchor;

static SvgLightAnchor g_anchor;
static int g_anchor_ini_present;

static void anchor_defaults(SvgLightAnchor *a)
{
    a->file_bytes_max = 262144ULL;
    a->pixels_max = 1048576ULL;
    a->side_max = 2048;
    a->elements_max = 4000;
    a->groups_max = 2000;
    a->paths_max = 1500;
    a->path_cmds_max = 50000;
    a->filters_max = 2;
    a->patterns_max = 8;
    a->gradients_max = 64;
    a->images_max = 4;
    a->texts_max = 32;
    a->depth_max = 64;
    a->heavy_filters_max = 0;
    a->scan_error_is_light = 0;
}

static char *trim_ws(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        e--;
    *e = 0;
    return s;
}

static void anchor_load(void)
{
    anchor_defaults(&g_anchor);
    g_anchor_ini_present = 0;
    char path[MAX_PATH * 2];
    if (g_dir[0])
        wsprintfA(path, "%s\\IDE_SVG.anchor.ini", g_dir);
    else
        lstrcpyA(path, "IDE_SVG.anchor.ini");
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    g_anchor_ini_present = 1;
    char line[512];
    int in_light = 0;
    while (fgets(line, sizeof(line), f)) {
        char *s = trim_ws(line);
        if (!*s || *s == ';' || *s == '#')
            continue;
        if (*s == '[') {
            in_light = (_stricmp(s, "[light]") == 0);
            continue;
        }
        if (!in_light)
            continue;
        char *eq = strchr(s, '=');
        if (!eq)
            continue;
        *eq = 0;
        char *k = trim_ws(s);
        char *v = trim_ws(eq + 1);
        if (!*v)
            continue;
        char *end = NULL;
        unsigned long long n = strtoull(v, &end, 10);
        if (end == v)
            continue;
        if (_stricmp(k, "file_bytes_max") == 0) g_anchor.file_bytes_max = n;
        else if (_stricmp(k, "pixels_max") == 0) g_anchor.pixels_max = n;
        else if (_stricmp(k, "side_max") == 0) g_anchor.side_max = (unsigned int)n;
        else if (_stricmp(k, "elements_max") == 0) g_anchor.elements_max = (unsigned int)n;
        else if (_stricmp(k, "groups_max") == 0) g_anchor.groups_max = (unsigned int)n;
        else if (_stricmp(k, "paths_max") == 0) g_anchor.paths_max = (unsigned int)n;
        else if (_stricmp(k, "path_cmds_max") == 0) g_anchor.path_cmds_max = (unsigned int)n;
        else if (_stricmp(k, "filters_max") == 0) g_anchor.filters_max = (unsigned int)n;
        else if (_stricmp(k, "patterns_max") == 0) g_anchor.patterns_max = (unsigned int)n;
        else if (_stricmp(k, "gradients_max") == 0) g_anchor.gradients_max = (unsigned int)n;
        else if (_stricmp(k, "images_max") == 0) g_anchor.images_max = (unsigned int)n;
        else if (_stricmp(k, "texts_max") == 0) g_anchor.texts_max = (unsigned int)n;
        else if (_stricmp(k, "depth_max") == 0) g_anchor.depth_max = (unsigned int)n;
        else if (_stricmp(k, "heavy_filters_max") == 0) g_anchor.heavy_filters_max = (unsigned int)n;
        else if (_stricmp(k, "scan_error_is_light") == 0) g_anchor.scan_error_is_light = n ? 1u : 0u;
    }
    fclose(f);
}

typedef struct {
    unsigned long long bytes;
    unsigned long long pixels;
    unsigned int w, h;
    unsigned int elements;
    unsigned int groups;
    unsigned int paths;
    unsigned int pathcmds;
    unsigned int filters;
    unsigned int patterns;
    unsigned int gradients;
    unsigned int images;
    unsigned int texts;
    unsigned int depth;
    unsigned int heavyfilters;
    int ok;
} SvgScanStats;

static int xml_ws(BYTE c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int xml_name_byte(BYTE c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == ':' || c == '-' || c == '.';
}

static int tag_eq(const BYTE *name, unsigned int len, const char *lit)
{
    unsigned int ll = (unsigned int)strlen(lit);
    return len == ll && _strnicmp((const char *)name, lit, len) == 0;
}

/* Return attribute value span inside a tag's attribute region. */
static int attr_span(const BYTE *d, unsigned int n, DWORD as, DWORD ae,
                     const char *want, DWORD *vs, DWORD *ve)
{
    DWORD i = as;
    size_t wl = strlen(want);
    while (i < ae && i < n) {
        while (i < ae && (xml_ws(d[i]) || d[i] == '/'))
            i++;
        if (i >= ae)
            break;
        DWORD ks = i;
        while (i < ae && xml_name_byte(d[i]))
            i++;
        DWORD ke = i;
        while (i < ae && xml_ws(d[i]))
            i++;
        if (i >= ae || d[i] != '=')
            continue;
        i++;
        while (i < ae && xml_ws(d[i]))
            i++;
        if (i >= ae)
            break;
        BYTE q = d[i];
        if (q != '"' && q != '\'')
            continue;
        i++;
        DWORD s = i;
        while (i < ae && d[i] != q)
            i++;
        DWORD e = i;
        if (i < ae)
            i++;
        if (ke - ks == wl && _strnicmp((const char *)d + ks, want, wl) == 0) {
            *vs = s;
            *ve = e;
            return 1;
        }
    }
    return 0;
}

static int attr_copy(const BYTE *d, unsigned int n, DWORD as, DWORD ae,
                     const char *want, char *out, size_t outsz)
{
    DWORD vs, ve;
    if (!attr_span(d, n, as, ae, want, &vs, &ve))
        return 0;
    size_t len = ve - vs;
    if (len >= outsz)
        len = outsz - 1;
    memcpy(out, d + vs, len);
    out[len] = 0;
    return 1;
}

/* Parse one XML tag at i (d[i]=='<'). Returns next offset or 0 on malformed. */
static DWORD parse_tag_at(const BYTE *d, DWORD n, DWORD i, int *is_close,
                          int *is_self, const BYTE **name_out, unsigned int *name_len,
                          DWORD *attr_s, DWORD *attr_e)
{
    if (i >= n || d[i] != '<')
        return 0;
    DWORD p = i + 1;
    *is_close = 0;
    *is_self = 0;
    if (p < n && d[p] == '/') {
        *is_close = 1;
        p++;
    }
    DWORD ns = p;
    while (p < n && xml_name_byte(d[p]))
        p++;
    if (p == ns)
        return 0;
    DWORD ne = p;
    const BYTE *colon = NULL;
    for (DWORD k = ns; k < ne; k++)
        if (d[k] == ':')
            colon = d + k;
    const BYTE *nm = d + ns;
    unsigned int nl = ne - ns;
    if (colon) {
        nm = colon + 1;
        nl = (unsigned int)((d + ne) - nm);
    }
    BYTE q = 0;
    DWORD k = p;
    while (k < n) {
        BYTE c = d[k];
        if (q) {
            if (c == q)
                q = 0;
        } else if (c == '"' || c == '\'') {
            q = c;
        } else if (c == '>') {
            break;
        }
        k++;
    }
    if (k >= n)
        return 0;
    if (!*is_close && k > p && d[k - 1] == '/')
        *is_self = 1;
    *name_out = nm;
    *name_len = nl;
    *attr_s = p;
    *attr_e = (*is_self && k > p) ? k - 1 : k;
    return k + 1;
}

static void scan_svg_stats(const BYTE *d, DWORD n, unsigned int w, unsigned int h, SvgScanStats *st)
{
    memset(st, 0, sizeof(*st));
    st->bytes = n;
    st->w = w;
    st->h = h;
    st->pixels = (unsigned long long)w * (unsigned long long)h;
    st->ok = 1;
    DWORD i = 0;
    unsigned int depth = 0;
    while (i < n) {
        if (d[i] != '<') {
            i++;
            continue;
        }
        if (i + 3 < n && d[i + 1] == '!' && d[i + 2] == '-' && d[i + 3] == '-') {
            DWORD p = i + 4;
            while (p + 2 < n && !(d[p] == '-' && d[p + 1] == '-' && d[p + 2] == '>'))
                p++;
            if (p + 2 >= n) { st->ok = 0; break; }
            i = p + 3;
            continue;
        }
        if (i + 8 < n && !memcmp(d + i, "<![CDATA[", 9)) {
            DWORD p = i + 9;
            while (p + 2 < n && !(d[p] == ']' && d[p + 1] == ']' && d[p + 2] == '>'))
                p++;
            if (p + 2 >= n) { st->ok = 0; break; }
            i = p + 3;
            continue;
        }
        if (i + 1 < n && d[i + 1] == '?') {
            DWORD p = i + 2;
            while (p + 1 < n && !(d[p] == '?' && d[p + 1] == '>'))
                p++;
            if (p + 1 >= n) { st->ok = 0; break; }
            i = p + 2;
            continue;
        }
        if (i + 1 < n && d[i + 1] == '!') {
            DWORD p = i + 2;
            int br = 0;
            BYTE q = 0;
            while (p < n) {
                BYTE c = d[p++];
                if (q) { if (c == q) q = 0; }
                else if (c == '"' || c == '\'') q = c;
                else if (c == '[') br++;
                else if (c == ']' && br > 0) br--;
                else if (c == '>' && br == 0) break;
            }
            if (p > n) { st->ok = 0; break; }
            i = p;
            continue;
        }
        int is_close = 0, is_self = 0;
        const BYTE *nm = NULL;
        unsigned int nl = 0;
        DWORD as = 0, ae = 0;
        DWORD next = parse_tag_at(d, n, i, &is_close, &is_self, &nm, &nl, &as, &ae);
        if (!next) { st->ok = 0; break; }
        if (is_close) {
            if (depth > 0)
                depth--;
            i = next;
            continue;
        }
        st->elements++;
        if (tag_eq(nm, nl, "g")) st->groups++;
        else if (tag_eq(nm, nl, "path")) {
            st->paths++;
            DWORD vs, ve;
            if (attr_span(d, n, as, ae, "d", &vs, &ve)) {
                for (DWORD k = vs; k < ve; k++) {
                    BYTE c = d[k];
                    if (c == 'M' || c == 'm' || c == 'L' || c == 'l' || c == 'H' || c == 'h' ||
                        c == 'V' || c == 'v' || c == 'C' || c == 'c' || c == 'S' || c == 's' ||
                        c == 'Q' || c == 'q' || c == 'T' || c == 't' || c == 'A' || c == 'a' ||
                        c == 'Z' || c == 'z')
                        st->pathcmds++;
                }
            }
        } else if (tag_eq(nm, nl, "filter")) st->filters++;
        else if (tag_eq(nm, nl, "pattern")) st->patterns++;
        else if (tag_eq(nm, nl, "linearGradient") || tag_eq(nm, nl, "radialGradient")) st->gradients++;
        else if (tag_eq(nm, nl, "image")) st->images++;
        else if (tag_eq(nm, nl, "text")) st->texts++;
        else if (tag_eq(nm, nl, "feTurbulence") || tag_eq(nm, nl, "feDisplacementMap") ||
                 tag_eq(nm, nl, "feSpecularLighting") || tag_eq(nm, nl, "feDiffuseLighting") ||
                 tag_eq(nm, nl, "feConvolveMatrix")) st->heavyfilters++;
        unsigned int peak = 0;
        if (!is_self) {
            depth++;
            peak = depth;
        } else {
            peak = depth + 1;
        }
        if (peak > st->depth)
            st->depth = peak;
        i = next;
    }
    if (depth != 0)
        st->ok = 0;
}

static int classify_light(const SvgScanStats *st, const char **reason_out)
{
    const char *r = "ok";
    int light = 1;
    if (!st->ok && !g_anchor.scan_error_is_light) { r = "scan_error"; light = 0; }
    if (light && st->bytes > g_anchor.file_bytes_max) { r = "file_bytes_max"; light = 0; }
    if (light && st->pixels > g_anchor.pixels_max) { r = "pixels_max"; light = 0; }
    if (light && (st->w > g_anchor.side_max || st->h > g_anchor.side_max)) { r = "side_max"; light = 0; }
    if (light && st->elements > g_anchor.elements_max) { r = "elements_max"; light = 0; }
    if (light && st->groups > g_anchor.groups_max) { r = "groups_max"; light = 0; }
    if (light && st->paths > g_anchor.paths_max) { r = "paths_max"; light = 0; }
    if (light && st->pathcmds > g_anchor.path_cmds_max) { r = "path_cmds_max"; light = 0; }
    if (light && st->filters > g_anchor.filters_max) { r = "filters_max"; light = 0; }
    if (light && st->patterns > g_anchor.patterns_max) { r = "patterns_max"; light = 0; }
    if (light && st->gradients > g_anchor.gradients_max) { r = "gradients_max"; light = 0; }
    if (light && st->images > g_anchor.images_max) { r = "images_max"; light = 0; }
    if (light && st->texts > g_anchor.texts_max) { r = "texts_max"; light = 0; }
    if (light && st->depth > g_anchor.depth_max) { r = "depth_max"; light = 0; }
    if (light && st->heavyfilters > g_anchor.heavy_filters_max) { r = "heavy_filters_max"; light = 0; }
    *reason_out = r;
    return light;
}

/* ---------------- first-row background paint extraction ---------------- */
typedef struct {
    float off;
    int r, g, b;
    float a;
} GradStop;

static int parse_float_tok(const char *s, float *out, const char **endp)
{
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s)
        return 0;
    *out = (float)v;
    if (endp)
        *endp = end;
    return 1;
}

static float parse_opacity_str(const char *s, float def)
{
    if (!s || !*s)
        return def;
    char *end = NULL;
    float v = (float)strtod(s, &end);
    if (end == s)
        return def;
    if (strchr(s, '%'))
        v /= 100.0f;
    if (v < 0) v = 0;
    if (v > 1) v = 1;
    return v;
}

static void style_prop(const char *style, const char *prop, char *out, size_t outsz)
{
    out[0] = 0;
    if (!style || !*style)
        return;
    size_t pl = strlen(prop);
    const char *p = style;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ';')
            p++;
        const char *ks = p;
        while (*p && *p != ':' && *p != ';')
            p++;
        if (*p != ':') {
            if (*p) p++;
            continue;
        }
        size_t kl = (size_t)(p - ks);
        while (kl > 0 && (ks[kl - 1] == ' ' || ks[kl - 1] == '\t')) kl--;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        const char *vs = p;
        while (*p && *p != ';')
            p++;
        if (kl == pl && _strnicmp(ks, prop, pl) == 0) {
            size_t vl = (size_t)(p - vs);
            while (vl > 0 && (vs[vl - 1] == ' ' || vs[vl - 1] == '\t')) vl--;
            if (vl >= outsz) vl = outsz - 1;
            memcpy(out, vs, vl);
            out[vl] = 0;
            return;
        }
    }
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void hsl_to_rgb(float h, float s, float l, int *r, int *g, int *b)
{
    h = fmodf(h, 360.0f);
    if (h < 0) h += 360.0f;
    float c = (1.0f - fabsf(2.0f * l - 1.0f)) * s;
    float x = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f));
    float m = l - c / 2.0f;
    float rr = 0, gg = 0, bb = 0;
    if (h < 60) { rr = c; gg = x; }
    else if (h < 120) { rr = x; gg = c; }
    else if (h < 180) { gg = c; bb = x; }
    else if (h < 240) { gg = x; bb = c; }
    else if (h < 300) { rr = x; bb = c; }
    else { rr = c; bb = x; }
    *r = (int)((rr + m) * 255.0f + 0.5f);
    *g = (int)((gg + m) * 255.0f + 0.5f);
    *b = (int)((bb + m) * 255.0f + 0.5f);
    if (*r < 0) *r = 0; if (*r > 255) *r = 255;
    if (*g < 0) *g = 0; if (*g > 255) *g = 255;
    if (*b < 0) *b = 0; if (*b > 255) *b = 255;
}

/* Returns: 1 solid/parsed, 0 none/transparent/unparsed. */
static int color_parse(const char *s, int *r, int *g, int *b, float *a)
{
    if (!s)
        return 0;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s || _stricmp(s, "none") == 0 || _stricmp(s, "transparent") == 0)
        return 0;
    if (*s == '#') {
        s++;
        size_t n = strlen(s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == ';'))
            n--;
        if (n == 3 || n == 4) {
            int v[4];
            for (size_t i = 0; i < n; i++) { v[i] = hexval(s[i]); if (v[i] < 0) return 0; }
            *r = v[0] * 17; *g = v[1] * 17; *b = v[2] * 17;
            *a = (n == 4) ? (v[3] * 17) / 255.0f : 1.0f;
            return 1;
        }
        if (n == 6 || n == 8) {
            int v[8];
            for (size_t i = 0; i < n; i++) { v[i] = hexval(s[i]); if (v[i] < 0) return 0; }
            *r = v[0] * 16 + v[1]; *g = v[2] * 16 + v[3]; *b = v[4] * 16 + v[5];
            *a = (n == 8) ? (v[6] * 16 + v[7]) / 255.0f : 1.0f;
            return 1;
        }
        return 0;
    }
    if (_strnicmp(s, "rgb(", 4) == 0 || _strnicmp(s, "rgba(", 5) == 0) {
        const char *p = strchr(s, '(');
        if (!p) return 0;
        p++;
        float vals[4] = {0, 0, 0, 1};
        for (int i = 0; i < 4; i++) {
            while (*p == ' ' || *p == '\t' || *p == ',') p++;
            if (!*p || *p == ')') break;
            float v = 0;
            const char *e = NULL;
            if (!parse_float_tok(p, &v, &e)) return 0;
            if (e && *e == '%') { vals[i] = v * 255.0f / 100.0f; e++; }
            else vals[i] = v;
            p = e;
        }
        *r = (int)vals[0]; *g = (int)vals[1]; *b = (int)vals[2];
        *a = vals[3] > 1 ? vals[3] / 255.0f : vals[3];
        if (*r < 0) *r = 0; if (*r > 255) *r = 255;
        if (*g < 0) *g = 0; if (*g > 255) *g = 255;
        if (*b < 0) *b = 0; if (*b > 255) *b = 255;
        if (*a < 0) *a = 0; if (*a > 1) *a = 1;
        return 1;
    }
    if (_strnicmp(s, "hsl(", 4) == 0 || _strnicmp(s, "hsla(", 5) == 0) {
        const char *p = strchr(s, '(');
        if (!p) return 0;
        p++;
        float h = 0, sat = 0, li = 0, al = 1;
        const char *e = NULL;
        while (*p == ' ') p++;
        if (!parse_float_tok(p, &h, &e)) return 0;
        p = e; while (*p == ' ' || *p == ',') p++;
        if (!parse_float_tok(p, &sat, &e)) return 0;
        p = e; while (*p == ' ' || *p == ',') p++;
        if (!parse_float_tok(p, &li, &e)) return 0;
        p = e; while (*p == ' ' || *p == ',') p++;
        if (*p != ')') { parse_float_tok(p, &al, &e); }
        hsl_to_rgb(h, sat / 100.0f, li / 100.0f, r, g, b);
        *a = al < 0 ? 0 : (al > 1 ? 1 : al);
        return 1;
    }
    struct { const char *n; int r, g, b; } named[] = {
        {"white",255,255,255},{"black",0,0,0},{"red",255,0,0},{"green",0,128,0},
        {"blue",0,0,255},{"yellow",255,255,0},{"cyan",0,255,255},{"aqua",0,255,255},
        {"magenta",255,0,255},{"fuchsia",255,0,255},{"gray",128,128,128},{"grey",128,128,128},
        {"lightgray",211,211,211},{"lightgrey",211,211,211},{"darkgray",169,169,169},
        {"darkgrey",169,169,169},{"silver",192,192,192},{"orange",255,165,0},
        {"purple",128,0,128},{"navy",0,0,128},{"teal",0,128,128},{"olive",128,128,0},
        {"maroon",128,0,0},{"lime",0,255,0},{"pink",255,192,203},{"brown",165,42,42},
        {"beige",245,245,220},{"ivory",255,255,240},{"gold",255,215,0},{"transparent",0,0,0}
    };
    for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++) {
        if (_stricmp(s, named[i].n) == 0) {
            if (_stricmp(s, "transparent") == 0) return 0;
            *r = named[i].r; *g = named[i].g; *b = named[i].b; *a = 1.0f;
            return 1;
        }
    }
    return 0;
}

/* Find element with matching id attribute. Returns start/end of full element. */
static int find_element_by_id(const BYTE *d, DWORD n, const char *id,
                              const BYTE **tag_name, unsigned int *tag_len,
                              DWORD *tag_as, DWORD *tag_ae, DWORD *body_s, DWORD *body_e)
{
    DWORD i = 0;
    size_t idl = strlen(id);
    while (i < n) {
        if (d[i] != '<') { i++; continue; }
        if (i + 3 < n && d[i + 1] == '!' && d[i + 2] == '-' && d[i + 3] == '-') {
            DWORD p = i + 4;
            while (p + 2 < n && !(d[p] == '-' && d[p + 1] == '-' && d[p + 2] == '>')) p++;
            i = (p + 2 < n) ? p + 3 : n;
            continue;
        }
        int is_close = 0, is_self = 0;
        const BYTE *nm = NULL;
        unsigned int nl = 0;
        DWORD as = 0, ae = 0;
        DWORD next = parse_tag_at(d, n, i, &is_close, &is_self, &nm, &nl, &as, &ae);
        if (!next) { i++; continue; }
        if (!is_close) {
            DWORD vs, ve;
            if (attr_span(d, n, as, ae, "id", &vs, &ve) && ve - vs == idl &&
                strncmp((const char *)d + vs, id, idl) == 0) {
                *tag_name = nm;
                *tag_len = nl;
                *tag_as = as;
                *tag_ae = ae;
                *body_s = next;
                *body_e = n;
                if (is_self) {
                    *body_e = next;
                    return 1;
                }
                /* find matching close tag of same name */
                DWORD p = next;
                int level = 1;
                while (p < n) {
                    DWORD lt = p;
                    while (lt < n && d[lt] != '<') lt++;
                    if (lt >= n) break;
                    if (lt + 3 < n && d[lt + 1] == '!' && d[lt + 2] == '-' && d[lt + 3] == '-') {
                        DWORD q = lt + 4;
                        while (q + 2 < n && !(d[q] == '-' && d[q + 1] == '-' && d[q + 2] == '>')) q++;
                        p = (q + 2 < n) ? q + 3 : n;
                        continue;
                    }
                    int c2 = 0, s2 = 0;
                    const BYTE *nm2 = NULL; unsigned int nl2 = 0; DWORD a2 = 0, b2 = 0;
                    DWORD nx2 = parse_tag_at(d, n, lt, &c2, &s2, &nm2, &nl2, &a2, &b2);
                    if (!nx2) { p = lt + 1; continue; }
                    if (nl2 == nl && _strnicmp((const char *)nm2, (const char *)nm, nl) == 0) {
                        if (c2) {
                            level--;
                            if (level == 0) { *body_e = lt; return 1; }
                        } else if (!s2) level++;
                    }
                    p = nx2;
                }
                *body_e = n;
                return 1;
            }
        }
        i = next;
    }
    return 0;
}

/* Parse gradient stops from body region (assumes body has no nested element with stop name). */
static int parse_gradient_stops(const BYTE *d, DWORD n, DWORD bs, DWORD be, GradStop *stops, int maxstops)
{
    int cnt = 0;
    DWORD p = bs;
    while (p < be && cnt < maxstops) {
        DWORD lt = p;
        while (lt < be && d[lt] != '<') lt++;
        if (lt >= be) break;
        int is_close = 0, is_self = 0;
        const BYTE *nm = NULL; unsigned int nl = 0; DWORD as = 0, ae = 0;
        DWORD next = parse_tag_at(d, n, lt, &is_close, &is_self, &nm, &nl, &as, &ae);
        if (!next || next > be) break;
        if (!is_close && tag_eq(nm, nl, "stop")) {
            char v[128];
            char style[256] = {0};
            if (attr_copy(d, n, as, ae, "style", style, sizeof(style))) {}
            float off = 0;
            if (attr_copy(d, n, as, ae, "offset", v, sizeof(v))) {
                float f = 0; const char *e = NULL;
                if (parse_float_tok(v, &f, &e)) off = (e && *e == '%') ? f / 100.0f : f;
            }
            char col[128] = {0};
            if (!attr_copy(d, n, as, ae, "stop-color", col, sizeof(col)))
                style_prop(style, "stop-color", col, sizeof(col));
            if (!col[0])
                lstrcpynA(col, "#000000", sizeof(col));
            float sop = 1.0f;
            char op[64] = {0};
            if (attr_copy(d, n, as, ae, "stop-opacity", op, sizeof(op)))
                sop = parse_opacity_str(op, 1.0f);
            else {
                style_prop(style, "stop-opacity", op, sizeof(op));
                if (op[0]) sop = parse_opacity_str(op, 1.0f);
            }
            int r = 0, g = 0, b = 0; float ca = 1.0f;
            if (color_parse(col, &r, &g, &b, &ca)) {
                stops[cnt].off = off < 0 ? 0 : (off > 1 ? 1 : off);
                stops[cnt].r = r; stops[cnt].g = g; stops[cnt].b = b;
                stops[cnt].a = ca * sop;
                cnt++;
            }
        }
        p = next;
    }
    return cnt;
}

static void eval_stops(const GradStop *st, int cnt, float t, int *r, int *g, int *b, float *a)
{
    *r = 0; *g = 0; *b = 0; *a = 0;
    if (cnt <= 0)
        return;
    if (t <= st[0].off) {
        *r = st[0].r; *g = st[0].g; *b = st[0].b; *a = st[0].a;
        return;
    }
    for (int i = 1; i < cnt; i++) {
        if (t <= st[i].off) {
            float span = st[i].off - st[i - 1].off;
            float f = span > 0.00001f ? (t - st[i - 1].off) / span : 0.0f;
            *r = (int)(st[i - 1].r + (st[i].r - st[i - 1].r) * f + 0.5f);
            *g = (int)(st[i - 1].g + (st[i].g - st[i - 1].g) * f + 0.5f);
            *b = (int)(st[i - 1].b + (st[i].b - st[i - 1].b) * f + 0.5f);
            *a = st[i - 1].a + (st[i].a - st[i - 1].a) * f;
            return;
        }
    }
    int k = cnt - 1;
    *r = st[k].r; *g = st[k].g; *b = st[k].b; *a = st[k].a;
}

static void row_blend_pixel(BYTE *row, UINT w, UINT x, int r, int g, int b, float alpha)
{
    if (x >= w || alpha <= 0)
        return;
    if (alpha > 1) alpha = 1;
    BYTE *p = row + (size_t)x * 3u;
    float ia = 1.0f - alpha;
    p[0] = (BYTE)(b * alpha + p[0] * ia + 0.5f);
    p[1] = (BYTE)(g * alpha + p[1] * ia + 0.5f);
    p[2] = (BYTE)(r * alpha + p[2] * ia + 0.5f);
}

static void row_fill_solid(BYTE *row, UINT w, int r, int g, int b, float alpha)
{
    for (UINT x = 0; x < w; x++)
        row_blend_pixel(row, w, x, r, g, b, alpha);
}

static void parse_viewbox_attrs(const BYTE *d, DWORD n, UINT w, UINT h,
                                float *vbx, float *vby, float *vbw, float *vbh)
{
    *vbx = 0; *vby = 0; *vbw = (float)w; *vbh = (float)h;
    DWORD i = 0;
    while (i < n) {
        if (d[i] != '<') { i++; continue; }
        if (i + 3 < n && d[i + 1] == '!' && d[i + 2] == '-' && d[i + 3] == '-') {
            DWORD p = i + 4;
            while (p + 2 < n && !(d[p] == '-' && d[p + 1] == '-' && d[p + 2] == '>')) p++;
            i = (p + 2 < n) ? p + 3 : n;
            continue;
        }
        int is_close = 0, is_self = 0;
        const BYTE *nm = NULL; unsigned int nl = 0; DWORD as = 0, ae = 0;
        DWORD next = parse_tag_at(d, n, i, &is_close, &is_self, &nm, &nl, &as, &ae);
        if (!next) { i++; continue; }
        if (!is_close && tag_eq(nm, nl, "svg")) {
            char vb[128];
            if (attr_copy(d, n, as, ae, "viewBox", vb, sizeof(vb))) {
                float a = 0, b = 0, c = 0, e = 0;
                const char *p = vb; const char *q = NULL;
                if (parse_float_tok(p, &a, &q)) { p = q; if (parse_float_tok(p, &b, &q)) { p = q; if (parse_float_tok(p, &c, &q)) { p = q; if (parse_float_tok(p, &e, &q)) { *vbx = a; *vby = b; *vbw = c; *vbh = e; } } } }
            }
            return;
        }
        i = next;
    }
}

static int parse_coord(const char *s, float vbase, float *out, int *is_pct)
{
    *is_pct = 0;
    if (!s || !*s) return 0;
    float v = 0; const char *e = NULL;
    if (!parse_float_tok(s, &v, &e)) return 0;
    while (*e == ' ' || *e == '\t') e++;
    if (*e == '%') { *is_pct = 1; v = v / 100.0f * vbase; }
    *out = v;
    return 1;
}

static void resolve_paint_row(const BYTE *d, DWORD n, const char *paint,
                              float opacity, UINT w, UINT h, float vbx, float vby, float vbw, float vbh,
                              BYTE *row, char *desc, size_t descsz);

static void apply_gradient_row(const BYTE *d, DWORD n, int radial, DWORD as, DWORD ae,
                               UINT w, UINT h, float vbx, float vby, float vbw, float vbh,
                               const BYTE *body_s, const BYTE *body_e,
                               float opacity, BYTE *row, char *desc, size_t descsz)
{
    char tmp[64];
    int user_units = 0;
    if (attr_copy(d, n, as, ae, "gradientUnits", tmp, sizeof(tmp)) && _strnicmp(tmp, "userSpaceOnUse", 14) == 0)
        user_units = 1;
    GradStop stops[16];
    int cnt = parse_gradient_stops(d, n, (DWORD)(body_s - d), (DWORD)(body_e - d), stops, 16);
    if (cnt <= 0) {
        snprintf(desc, descsz, "gradient-no-stops");
        return;
    }
    if (!radial) {
        float x1 = 0, y1 = 0, x2 = 1, y2 = 0;
        if (attr_copy(d, n, as, ae, "x1", tmp, sizeof(tmp))) { int pc = 0; parse_coord(tmp, user_units ? vbw : 1.0f, &x1, &pc); }
        if (attr_copy(d, n, as, ae, "y1", tmp, sizeof(tmp))) { int pc = 0; parse_coord(tmp, user_units ? vbh : 1.0f, &y1, &pc); }
        if (attr_copy(d, n, as, ae, "x2", tmp, sizeof(tmp))) { int pc = 0; parse_coord(tmp, user_units ? vbw : 1.0f, &x2, &pc); }
        if (attr_copy(d, n, as, ae, "y2", tmp, sizeof(tmp))) { int pc = 0; parse_coord(tmp, user_units ? vbh : 1.0f, &y2, &pc); }
        float dx = x2 - x1, dy = y2 - y1;
        float len2 = dx * dx + dy * dy;
        for (UINT x = 0; x < w; x++) {
            float ptx, pty;
            if (user_units) {
                ptx = vbx + (x + 0.5f) * (vbw / (float)w);
                pty = vby + 0.5f * (vbh / (float)(h ? h : 1));
            } else {
                ptx = (x + 0.5f) / (float)w;
                pty = 0.5f / (float)(h ? h : 1);
            }
            float t = 0;
            if (len2 > 0.0000001f)
                t = ((ptx - x1) * dx + (pty - y1) * dy) / len2;
            int r, g, b; float a;
            eval_stops(stops, cnt, t, &r, &g, &b, &a);
            row_blend_pixel(row, w, x, r, g, b, a * opacity);
        }
        snprintf(desc, descsz, "linearGradient stops=%d", cnt);
    } else {
        float cx = 0.5f, cy = 0.5f, rad = 0.5f;
        if (attr_copy(d, n, as, ae, "cx", tmp, sizeof(tmp))) { int pc = 0; parse_coord(tmp, user_units ? vbw : 1.0f, &cx, &pc); }
        if (attr_copy(d, n, as, ae, "cy", tmp, sizeof(tmp))) { int pc = 0; parse_coord(tmp, user_units ? vbh : 1.0f, &cy, &pc); }
        if (attr_copy(d, n, as, ae, "r", tmp, sizeof(tmp))) { int pc = 0; parse_coord(tmp, user_units ? ((vbw < vbh) ? vbw : vbh) : 1.0f, &rad, &pc); }
        if (rad <= 0.00001f) rad = 0.5f;
        for (UINT x = 0; x < w; x++) {
            float ptx, pty;
            if (user_units) {
                ptx = vbx + (x + 0.5f) * (vbw / (float)w);
                pty = vby + 0.5f * (vbh / (float)(h ? h : 1));
            } else {
                ptx = (x + 0.5f) / (float)w;
                pty = 0.5f / (float)(h ? h : 1);
            }
            float ddx = ptx - cx, ddy = pty - cy;
            float t = sqrtf(ddx * ddx + ddy * ddy) / rad;
            int r, g, b; float a;
            eval_stops(stops, cnt, t, &r, &g, &b, &a);
            row_blend_pixel(row, w, x, r, g, b, a * opacity);
        }
        snprintf(desc, descsz, "radialGradient stops=%d", cnt);
    }
}

static int pattern_base_color(const BYTE *d, DWORD n, DWORD as, DWORD ae,
                              const BYTE *body_s, const BYTE *body_e,
                              int *rr, int *gg, int *bb, float *aa)
{
    DWORD p = (DWORD)(body_s - d);
    DWORD end = (DWORD)(body_e - d);
    while (p < end) {
        DWORD lt = p;
        while (lt < end && d[lt] != '<') lt++;
        if (lt >= end) break;
        int is_close = 0, is_self = 0;
        const BYTE *nm = NULL; unsigned int nl = 0; DWORD cas = 0, cae = 0;
        DWORD next = parse_tag_at(d, n, lt, &is_close, &is_self, &nm, &nl, &cas, &cae);
        if (!next || next > end) break;
        if (!is_close && tag_eq(nm, nl, "rect")) {
            char fill[256] = {0}, style[256] = {0};
            if (!attr_copy(d, n, cas, cae, "fill", fill, sizeof(fill)))
                style_prop(style, "fill", fill, sizeof(fill));
            if (!fill[0])
                lstrcpynA(fill, "#000000", sizeof(fill));
            if (_strnicmp(fill, "url(", 4) == 0) {
                const char *idp = strchr(fill, '#');
                if (idp) {
                    char id[128] = {0};
                    idp++;
                    size_t k = 0;
                    while (*idp && *idp != ')' && k + 1 < sizeof(id)) id[k++] = *idp++;
                    id[k] = 0;
                    const BYTE *dn = NULL; unsigned int dl = 0; DWORD das = 0, dae = 0, dbs = 0, dbe = 0;
                    if (find_element_by_id(d, n, id, &dn, &dl, &das, &dae, &dbs, &dbe)) {
                        if (tag_eq(dn, dl, "linearGradient") || tag_eq(dn, dl, "radialGradient")) {
                            GradStop gs[16];
                            int gc = parse_gradient_stops(d, n, dbs, dbe, gs, 16);
                            if (gc > 0) {
                                *rr = gs[0].r; *gg = gs[0].g; *bb = gs[0].b; *aa = gs[0].a;
                                return 1;
                            }
                        }
                    }
                }
                return 0;
            }
            if (color_parse(fill, rr, gg, bb, aa))
                return 1;
        }
        p = next;
    }
    return 0;
}

static void resolve_paint_row(const BYTE *d, DWORD n, const char *paint,
                              float opacity, UINT w, UINT h, float vbx, float vby, float vbw, float vbh,
                              BYTE *row, char *desc, size_t descsz)
{
    if (!paint || !*paint || opacity <= 0) {
        snprintf(desc, descsz, "transparent");
        return;
    }
    while (*paint == ' ' || *paint == '\t') paint++;
    if (_strnicmp(paint, "url(", 4) == 0) {
        const char *hash = strchr(paint, '#');
        if (!hash) { snprintf(desc, descsz, "url-no-id"); return; }
        hash++;
        char id[128] = {0};
        size_t k = 0;
        while (*hash && *hash != ')' && *hash != ' ' && *hash != '\t' && k + 1 < sizeof(id)) id[k++] = *hash++;
        id[k] = 0;
        const BYTE *dn = NULL; unsigned int dl = 0; DWORD das = 0, dae = 0, dbs = 0, dbe = 0;
        if (!find_element_by_id(d, n, id, &dn, &dl, &das, &dae, &dbs, &dbe)) {
            snprintf(desc, descsz, "url-%s-missing", id);
            return;
        }
        if (tag_eq(dn, dl, "linearGradient"))
            apply_gradient_row(d, n, 0, das, dae, w, h, vbx, vby, vbw, vbh, d + dbs, d + dbe, opacity, row, desc, descsz);
        else if (tag_eq(dn, dl, "radialGradient"))
            apply_gradient_row(d, n, 1, das, dae, w, h, vbx, vby, vbw, vbh, d + dbs, d + dbe, opacity, row, desc, descsz);
        else if (tag_eq(dn, dl, "pattern")) {
            int r = 0, g = 0, b = 255; float a = 1;
            if (pattern_base_color(d, n, das, dae, d + dbs, d + dbe, &r, &g, &b, &a)) {
                row_fill_solid(row, w, r, g, b, a * opacity);
                snprintf(desc, descsz, "pattern-base rgb(%d,%d,%d)", r, g, b);
            } else {
                snprintf(desc, descsz, "pattern-unresolved");
            }
        } else {
            snprintf(desc, descsz, "url-%s-%s", id, (const char *)"other");
        }
        return;
    }
    int r = 0, g = 0, b = 0; float a = 1;
    if (color_parse(paint, &r, &g, &b, &a)) {
        row_fill_solid(row, w, r, g, b, a * opacity);
        snprintf(desc, descsz, "solid rgb(%d,%d,%d) a=%.2f", r, g, b, a * opacity);
    } else {
        snprintf(desc, descsz, "paint-unparsed");
    }
}

static int build_background_row(const BYTE *d, DWORD n, UINT w, UINT h, BYTE *row, char *desc, size_t descsz)
{
    memset(row, 255, (size_t)w * 3u);
    snprintf(desc, descsz, "default-white");
    float vbx = 0, vby = 0, vbw = (float)w, vbh = (float)h;
    parse_viewbox_attrs(d, n, w, h, &vbx, &vby, &vbw, &vbh);
    if (vbw <= 0) vbw = (float)w;
    if (vbh <= 0) vbh = (float)h;

    DWORD i = 0;
    unsigned int depth = 0;
    int applied = 0;
    while (i < n && !applied) {
        if (d[i] != '<') { i++; continue; }
        if (i + 3 < n && d[i + 1] == '!' && d[i + 2] == '-' && d[i + 3] == '-') {
            DWORD p = i + 4;
            while (p + 2 < n && !(d[p] == '-' && d[p + 1] == '-' && d[p + 2] == '>')) p++;
            i = (p + 2 < n) ? p + 3 : n;
            continue;
        }
        if (i + 8 < n && !memcmp(d + i, "<![CDATA[", 9)) {
            DWORD p = i + 9;
            while (p + 2 < n && !(d[p] == ']' && d[p + 1] == ']' && d[p + 2] == '>')) p++;
            i = (p + 2 < n) ? p + 3 : n;
            continue;
        }
        if (i + 1 < n && d[i + 1] == '?') {
            DWORD p = i + 2;
            while (p + 1 < n && !(d[p] == '?' && d[p + 1] == '>')) p++;
            i = (p + 1 < n) ? p + 2 : n;
            continue;
        }
        if (i + 1 < n && d[i + 1] == '!') {
            DWORD p = i + 2; int br = 0; BYTE q = 0;
            while (p < n) {
                BYTE c = d[p++];
                if (q) { if (c == q) q = 0; }
                else if (c == '"' || c == '\'') q = c;
                else if (c == '[') br++;
                else if (c == ']' && br > 0) br--;
                else if (c == '>' && br == 0) break;
            }
            i = p;
            continue;
        }
        int is_close = 0, is_self = 0;
        const BYTE *nm = NULL; unsigned int nl = 0; DWORD as = 0, ae = 0;
        DWORD next = parse_tag_at(d, n, i, &is_close, &is_self, &nm, &nl, &as, &ae);
        if (!next) { i++; continue; }
        if (is_close) {
            if (depth > 0) depth--;
            i = next;
            continue;
        }
        unsigned int cur_depth = depth;
        if (!is_self)
            depth++;
        if (cur_depth == 1 && tag_eq(nm, nl, "rect")) {
            char sx[64] = "0", sy[64] = "0", sw[128] = "0", sh[128] = "0";
            attr_copy(d, n, as, ae, "x", sx, sizeof(sx));
            attr_copy(d, n, as, ae, "y", sy, sizeof(sy));
            attr_copy(d, n, as, ae, "width", sw, sizeof(sw));
            attr_copy(d, n, as, ae, "height", sh, sizeof(sh));
            float fx = 0, fy = 0, fw = 0, fh = 0;
            int px = 0, py = 0, pw = 0, ph = 0;
            parse_coord(sx, vbw, &fx, &px);
            parse_coord(sy, vbh, &fy, &py);
            parse_coord(sw, vbw, &fw, &pw);
            parse_coord(sh, vbh, &fh, &ph);
            float tolw = vbw * 0.01f + 1.0f;
            float tolh = vbh * 0.01f + 1.0f;
            int full = (fabsf(fx - vbx) <= tolw && fabsf(fy - vby) <= tolh &&
                        fabsf(fw - vbw) <= tolw && fabsf(fh - vbh) <= tolh);
            char trans[128] = {0};
            if (full && attr_copy(d, n, as, ae, "transform", trans, sizeof(trans))) {
                if (trans[0] && _stricmp(trans, "none") != 0)
                    full = 0;
            }
            if (full) {
                char style[512] = {0}, fill[256] = {0}, opstr[64] = {0}, fopstr[64] = {0};
                attr_copy(d, n, as, ae, "style", style, sizeof(style));
                if (!attr_copy(d, n, as, ae, "fill", fill, sizeof(fill)))
                    style_prop(style, "fill", fill, sizeof(fill));
                if (!fill[0])
                    lstrcpynA(fill, "#000000", sizeof(fill));
                float op = 1.0f, fop = 1.0f;
                if (attr_copy(d, n, as, ae, "opacity", opstr, sizeof(opstr)))
                    op = parse_opacity_str(opstr, 1.0f);
                else { style_prop(style, "opacity", opstr, sizeof(opstr)); if (opstr[0]) op = parse_opacity_str(opstr, 1.0f); }
                if (attr_copy(d, n, as, ae, "fill-opacity", fopstr, sizeof(fopstr)))
                    fop = parse_opacity_str(fopstr, 1.0f);
                else { style_prop(style, "fill-opacity", fopstr, sizeof(fopstr)); if (fopstr[0]) fop = parse_opacity_str(fopstr, 1.0f); }
                char dsc[128] = {0};
                resolve_paint_row(d, n, fill, op * fop, w, h, vbx, vby, vbw, vbh, row, dsc, sizeof(dsc));
                if (strstr(dsc, "solid") || strstr(dsc, "Gradient") || strstr(dsc, "pattern-base")) {
                    snprintf(desc, descsz, "rect %s", dsc);
                    applied = 1;
                }
            }
        }
        i = next;
    }

    if (!applied) {
        /* Root style background-color / background as a fallback. */
        DWORD j = 0;
        while (j < n) {
            if (d[j] != '<') { j++; continue; }
            int is_close = 0, is_self = 0;
            const BYTE *nm = NULL; unsigned int nl = 0; DWORD as = 0, ae = 0;
            DWORD next = parse_tag_at(d, n, j, &is_close, &is_self, &nm, &nl, &as, &ae);
            if (!next) { j++; continue; }
            if (!is_close && tag_eq(nm, nl, "svg")) {
                char style[512] = {0}, bg[256] = {0};
                attr_copy(d, n, as, ae, "style", style, sizeof(style));
                style_prop(style, "background-color", bg, sizeof(bg));
                if (!bg[0]) style_prop(style, "background", bg, sizeof(bg));
                if (!bg[0]) attr_copy(d, n, as, ae, "background-color", bg, sizeof(bg));
                if (bg[0]) {
                    char dsc[128] = {0};
                    resolve_paint_row(d, n, bg, 1.0f, w, h, vbx, vby, vbw, vbh, row, dsc, sizeof(dsc));
                    if (strstr(dsc, "solid") || strstr(dsc, "Gradient") || strstr(dsc, "pattern-base")) {
                        snprintf(desc, descsz, "root-style %s", dsc);
                        applied = 1;
                    }
                }
                break;
            }
            j = next;
        }
    }
    return applied;
}

/* ---------------------------------------------------------------- */
/* plug-in info                                                      */
/* ---------------------------------------------------------------- */
static unsigned char g_info[0x100];
/* ACDSee copies 0x50 bytes per extension entry; +0x48 is the icon index and
 * +0x4C the MIME string pointer. Must be a full 0x50-byte zeroed buffer. */
static unsigned char g_ext[0x50];
static char g_extName[8] = "SVG";
/* "SVG (图像插件)" in GBK, same style as other legacy IDP plug-ins. */
static char g_disp[0x2C] = "SVG (\xCD\xBC\xCF\xF1\xB2\xE5\xBC\xFE)";

static void build_info(void)
{
    memset(g_info, 0, sizeof(g_info));
    memset(g_ext, 0, sizeof(g_ext));
    *(DWORD *)(g_info + 0x00) = 0;
    *(DWORD *)(g_info + 0x04) = 200;
    lstrcpynA((char *)g_info + 0x08, g_disp, 0x2B);
    *(DWORD *)(g_info + 0x34) = 1;
    *(DWORD *)(g_info + 0x38) = (DWORD)(DWORD_PTR)g_ext;
    *(DWORD *)(g_info + 0x3C) = 1;

    *(DWORD *)(g_ext + 0x00) = 0;
    lstrcpynA((char *)g_ext + 0x04, g_extName, 4);
    lstrcpynA((char *)g_ext + 0x08, g_disp, 0x24);
    lstrcpynA((char *)g_ext + 0x30, g_extName, 4);
    *(DWORD *)(g_ext + 0x34) = 0;
    *(DWORD *)(g_ext + 0x38) = (DWORD)(DWORD_PTR)g_extName;
}

/* ---------------------------------------------------------------- */
/* image object and decode cache                                     */
/* ---------------------------------------------------------------- */
typedef struct {
    DWORD magic;
    char path[MAX_PATH];
    int has_path;
    BYTE *src;
    DWORD srcSize;
    unsigned long long hash;
    UINT width;
    UINT height;
    UINT frames;
    int hasAlpha;
    int placeholder;
    int errorCode;
    char error[160];
    /* TEMP Step-path test state */
    BYTE *stepBuf;
    BYTE *stepWorkBuf;
    HANDLE stepThread;
    volatile LONG stepDone;
    volatile LONG stepFailed;
    DWORD stepStartTick;
    DWORD stepCallCount;
    UINT emitted;
    UINT stepBytes;
    volatile LONG stepInCall;
    HWND stepDeferHwnd[256];
    UINT stepDeferMsg[256];
    WPARAM stepDeferWp[256];
    LPARAM stepDeferLp[256];
    int stepDeferN;
    DWORD stepPumpCount;
    volatile LONG stepSuperseded;
    volatile LONG stepClosed;
    volatile LONG stepCancelled;
    volatile LONG stepAbortInput;
    volatile LONG stepAborted;
    int lightPath;
    int stepCopied;
    BYTE *firstRow;
} SvgImage;

static SvgImage *g_activeStep;

static void claim_active_step(SvgImage *img)
{
    SvgImage *prev = (SvgImage *)InterlockedExchange((volatile LONG *)&g_activeStep, (LONG)img);
    if (prev && prev != img) {
        InterlockedExchange(&prev->stepSuperseded, 1);
        InterlockedExchange(&prev->stepCancelled, 1);
        svg_bridge_cancel_pending();
        say("V13 supersede old state=%p by new state=%p thread=%lu",
            (void *)prev, (void *)img, (unsigned long)GetCurrentThreadId());
    }
}

static void release_active_step(SvgImage *img)
{
    InterlockedCompareExchange((volatile LONG *)&g_activeStep, 0, (LONG)img);
}

typedef struct {
    int valid;
    DWORD srcSize;
    unsigned long long hash;
    UINT width;
    UINT height;
    BYTE *rgba;
    DWORD bytes;
    ULONGLONG stamp;
} CacheEntry;

static CacheEntry g_cache[CACHE_SLOTS];
static CRITICAL_SECTION g_cache_cs;
static int g_cache_cs_ready;
static ULONGLONG g_cache_stamp;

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

static DWORD dib_stride(UINT w, UINT bpp)
{
    return ((((DWORD)w * bpp) + 31u) / 32u) * 4u;
}

static int cache_key_match(const CacheEntry *e, const SvgImage *img)
{
    if (!e->valid || !img->src || img->srcSize == 0)
        return 0;
    if (e->srcSize != img->srcSize)
        return 0;
    if (e->hash != img->hash)
        return 0;
    return e->width == img->width && e->height == img->height;
}

static int cache_get(const SvgImage *img, BYTE **out)
{
    *out = NULL;
    if (!img->src || img->srcSize == 0 || !g_cache_cs_ready)
        return 0;
    EnterCriticalSection(&g_cache_cs);
    for (int i = 0; i < CACHE_SLOTS; i++) {
        CacheEntry *e = &g_cache[i];
        if (cache_key_match(e, img)) {
            BYTE *copy = (BYTE *)malloc(e->bytes);
            if (copy) {
                memcpy(copy, e->rgba, e->bytes);
                e->stamp = ++g_cache_stamp;
            }
            LeaveCriticalSection(&g_cache_cs);
            *out = copy;
            return copy ? 1 : 0;
        }
    }
    LeaveCriticalSection(&g_cache_cs);
    return 0;
}

static void cache_evict_lru_locked(void)
{
    int victim = -1;
    ULONGLONG oldest = 0;
    for (int i = 0; i < CACHE_SLOTS; i++) {
        if (g_cache[i].valid && (victim < 0 || g_cache[i].stamp < oldest)) {
            victim = i;
            oldest = g_cache[i].stamp;
        }
    }
    if (victim >= 0) {
        free(g_cache[victim].rgba);
        memset(&g_cache[victim], 0, sizeof(g_cache[victim]));
    }
}

static DWORD cache_total_locked(void)
{
    DWORD total = 0;
    for (int i = 0; i < CACHE_SLOTS; i++) {
        if (g_cache[i].valid)
            total += g_cache[i].bytes;
    }
    return total;
}

static void cache_put(const SvgImage *img, const BYTE *rgba, DWORD bytes)
{
    if (!img->src || img->srcSize == 0 || !rgba || !g_cache_cs_ready)
        return;
    if (bytes == 0 || bytes > CACHE_ENTRY_MAX)
        return;

    BYTE *copy = (BYTE *)malloc(bytes);
    if (!copy)
        return;
    memcpy(copy, rgba, bytes);

    EnterCriticalSection(&g_cache_cs);
    int slot = -1;
    for (int i = 0; i < CACHE_SLOTS; i++) {
        if (cache_key_match(&g_cache[i], img)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < CACHE_SLOTS; i++) {
            if (!g_cache[i].valid) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) {
        int victim = 0;
        ULONGLONG oldest = g_cache[0].stamp;
        for (int i = 1; i < CACHE_SLOTS; i++) {
            if (g_cache[i].stamp < oldest) {
                oldest = g_cache[i].stamp;
                victim = i;
            }
        }
        slot = victim;
    }

    if (g_cache[slot].valid) {
        free(g_cache[slot].rgba);
        memset(&g_cache[slot], 0, sizeof(g_cache[slot]));
    }
    while (cache_total_locked() + bytes > CACHE_MAX_BYTES) {
        int any = 0;
        for (int i = 0; i < CACHE_SLOTS; i++) {
            if (g_cache[i].valid) {
                any = 1;
                break;
            }
        }
        if (!any)
            break;
        cache_evict_lru_locked();
    }

    CacheEntry *e = &g_cache[slot];
    e->valid = 1;
    e->srcSize = img->srcSize;
    e->hash = img->hash;
    e->width = img->width;
    e->height = img->height;
    e->rgba = copy;
    e->bytes = bytes;
    e->stamp = ++g_cache_stamp;
    LeaveCriticalSection(&g_cache_cs);
}

/* ---------------------------------------------------------------- */
/* error placeholder (640x480, generated once with GDI)              */
/* ---------------------------------------------------------------- */
static SRWLOCK g_ph_lock = SRWLOCK_INIT;
static BYTE *g_ph_bgr;
static int g_ph_tried;

static void build_placeholder_bgr(void)
{
    g_ph_tried = 1;
    g_ph_bgr = (BYTE *)malloc((size_t)PLACEHOLDER_W * PLACEHOLDER_H * 3u);
    if (!g_ph_bgr)
        return;

    /* Safe fallback pattern in case GDI is unavailable. */
    for (UINT y = 0; y < PLACEHOLDER_H; y++) {
        BYTE *row = g_ph_bgr + (size_t)y * PLACEHOLDER_W * 3u;
        for (UINT x = 0; x < PLACEHOLDER_W; x++) {
            int edge = (x < 6 || x >= PLACEHOLDER_W - 6 || y < 6 || y >= PLACEHOLDER_H - 6);
            BYTE v = edge ? 80 : 242;
            row[x * 3 + 0] = edge ? 70 : v;
            row[x * 3 + 1] = edge ? 80 : v;
            row[x * 3 + 2] = edge ? 190 : v;
        }
    }

    HDC dc = CreateCompatibleDC(NULL);
    if (!dc)
        return;

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)PLACEHOLDER_W;
    bmi.bmiHeader.biHeight = (LONG)PLACEHOLDER_H; /* bottom-up */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HBITMAP hbmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbmp || !bits) {
        if (hbmp) DeleteObject(hbmp);
        DeleteDC(dc);
        return;
    }
    HGDIOBJ oldbmp = SelectObject(dc, hbmp);

    RECT rc = {0, 0, (LONG)PLACEHOLDER_W, (LONG)PLACEHOLDER_H};
    HBRUSH bg = CreateSolidBrush(RGB(245, 245, 245));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);

    HBRUSH border = CreateSolidBrush(RGB(190, 58, 52));
    RECT br;
    br.left = 0; br.top = 0; br.right = PLACEHOLDER_W; br.bottom = 6;
    FillRect(dc, &br, border);
    br.left = 0; br.top = PLACEHOLDER_H - 6; br.right = PLACEHOLDER_W; br.bottom = PLACEHOLDER_H;
    FillRect(dc, &br, border);
    br.left = 0; br.top = 0; br.right = 6; br.bottom = PLACEHOLDER_H;
    FillRect(dc, &br, border);
    br.left = PLACEHOLDER_W - 6; br.top = 0; br.right = PLACEHOLDER_W; br.bottom = PLACEHOLDER_H;
    FillRect(dc, &br, border);
    DeleteObject(border);

    HPEN pen = CreatePen(PS_SOLID, 12, RGB(200, 60, 55));
    HGDIOBJ oldpen = SelectObject(dc, pen);
    HGDIOBJ oldbrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, 260, 78, 380, 198);
    MoveToEx(dc, 296, 114, NULL);
    LineTo(dc, 344, 162);
    MoveToEx(dc, 344, 114, NULL);
    LineTo(dc, 296, 162);
    SelectObject(dc, oldpen);
    SelectObject(dc, oldbrush);
    DeleteObject(pen);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(55, 55, 55));
    HFONT f1 = CreateFontW(-34, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei");
    HGDIOBJ oldfont = SelectObject(dc, f1);
    RECT tr = {0, 235, (LONG)PLACEHOLDER_W, 320};
    DrawTextW(dc, L"\x65E0\x6CD5\x6B63\x5E38\x663E\x793A\x6B64\x56FE\x50CF", -1,
              &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, oldfont);
    DeleteObject(f1);

    SetTextColor(dc, RGB(110, 110, 110));
    HFONT f2 = CreateFontW(-20, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Arial");
    oldfont = SelectObject(dc, f2);
    RECT tr2 = {0, 320, (LONG)PLACEHOLDER_W, 380};
    DrawTextW(dc, L"SVG image cannot be displayed", -1, &tr2,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, oldfont);
    DeleteObject(f2);

    GdiFlush();
    const BYTE *src = (const BYTE *)bits;
    for (UINT y = 0; y < PLACEHOLDER_H; y++) {
        const BYTE *srow = src + (size_t)y * PLACEHOLDER_W * 4u;
        BYTE *drow = g_ph_bgr + (size_t)y * PLACEHOLDER_W * 3u;
        for (UINT x = 0; x < PLACEHOLDER_W; x++) {
            drow[x * 3 + 0] = srow[x * 4 + 0];
            drow[x * 3 + 1] = srow[x * 4 + 1];
            drow[x * 3 + 2] = srow[x * 4 + 2];
        }
    }

    SelectObject(dc, oldbmp);
    DeleteObject(hbmp);
    DeleteDC(dc);
}

static const BYTE *ensure_placeholder(void)
{
    AcquireSRWLockExclusive(&g_ph_lock);
    if (!g_ph_tried)
        build_placeholder_bgr();
    const BYTE *p = g_ph_bgr;
    ReleaseSRWLockExclusive(&g_ph_lock);
    return p;
}

static int write_placeholder_dib(void *out, UINT target_w, UINT target_h)
{
    if (!out || target_w == 0 || target_h == 0)
        return -5;
    const BYTE *ph = ensure_placeholder();
    if (!ph)
        return -3;

    DWORD stride = dib_stride(target_w, 24);
    SIZE_T bytes = (SIZE_T)stride * target_h;
    BYTE *bmp = (BYTE *)GlobalAlloc(GMEM_FIXED | GMEM_ZEROINIT, 0x28 + bytes);
    if (!bmp)
        return -3;

    BITMAPINFOHEADER *bi = (BITMAPINFOHEADER *)bmp;
    bi->biSize = 0x28;
    bi->biWidth = (LONG)target_w;
    bi->biHeight = (LONG)target_h;
    bi->biPlanes = 1;
    bi->biBitCount = 24;
    bi->biCompression = BI_RGB;
    bi->biSizeImage = (DWORD)bytes;

    BYTE *pix = bmp + 0x28;
    for (UINT y = 0; y < target_h; y++) {
        BYTE *row = pix + (size_t)y * stride;
        memset(row, 245, (size_t)target_w * 3u);
    }

    int off_x = ((int)target_w - (int)PLACEHOLDER_W) / 2;
    int off_y = ((int)target_h - (int)PLACEHOLDER_H) / 2;
    for (UINT dy = 0; dy < target_h; dy++) {
        int sy = (int)dy - off_y;
        if (sy < 0 || sy >= (int)PLACEHOLDER_H)
            continue;
        const BYTE *srow = ph + (size_t)sy * PLACEHOLDER_W * 3u;
        BYTE *drow = pix + (size_t)dy * stride;
        int sx_start = off_x < 0 ? -off_x : 0;
        int sx_end = off_x + (int)PLACEHOLDER_W;
        if (sx_end > (int)target_w)
            sx_end = (int)target_w;
        if (sx_end <= sx_start)
            continue;
        memcpy(drow + (size_t)(off_x + sx_start) * 3u,
               srow + (size_t)sx_start * 3u,
               (size_t)(sx_end - sx_start) * 3u);
    }

    *(void **)((char *)out + 0x04) = bmp;
    return 0;
}

/* ---------------------------------------------------------------- */
/* alpha compositing and DIB output                                  */
/* ---------------------------------------------------------------- */
static BYTE checker_bg(int x, int y)
{
    return (BYTE)((((x >> 4) ^ (y >> 4)) & 1) ? 255 : 204);
}

static int compose_dib(void *out, const BYTE *rgba, UINT w, UINT h,
                       UINT src_stride, int premultiplied, int conversion)
{
    if (!out || !rgba || w == 0 || h == 0)
        return -5;
    DWORD stride = dib_stride(w, 24);
    SIZE_T bytes = (SIZE_T)stride * h;
    BYTE *bmp = (BYTE *)GlobalAlloc(GMEM_FIXED | GMEM_ZEROINIT, 0x28 + bytes);
    if (!bmp)
        return -3;

    BITMAPINFOHEADER *bi = (BITMAPINFOHEADER *)bmp;
    bi->biSize = 0x28;
    bi->biWidth = (LONG)w;
    bi->biHeight = (LONG)h;
    bi->biPlanes = 1;
    bi->biBitCount = 24;
    bi->biCompression = BI_RGB;
    bi->biSizeImage = (DWORD)bytes;

    for (UINT y = 0; y < h; y++) {
        const BYTE *srow = rgba + (size_t)y * src_stride;
        BYTE *drow = bmp + 0x28 + (size_t)(h - 1u - y) * stride;
        for (UINT x = 0; x < w; x++) {
            const BYTE *s = srow + (size_t)x * 4u;
            unsigned a = s[3];
            unsigned bg = conversion ? 255u : (unsigned)checker_bg((int)x, (int)y);
            unsigned b, g, r;
            if (premultiplied) {
                unsigned add = (bg * (255u - a) + 127u) / 255u;
                r = (unsigned)s[0] + add;
                g = (unsigned)s[1] + add;
                b = (unsigned)s[2] + add;
            } else {
                r = ((unsigned)s[0] * a + bg * (255u - a) + 127u) / 255u;
                g = ((unsigned)s[1] * a + bg * (255u - a) + 127u) / 255u;
                b = ((unsigned)s[2] * a + bg * (255u - a) + 127u) / 255u;
            }
            if (b > 255u) b = 255u;
            if (g > 255u) g = 255u;
            if (r > 255u) r = 255u;
            drow[x * 3 + 0] = (BYTE)b;
            drow[x * 3 + 1] = (BYTE)g;
            drow[x * 3 + 2] = (BYTE)r;
        }
    }

    *(void **)((char *)out + 0x04) = bmp;
    return 0;
}

/* TEMP Step-path test helper: render once, build top-down packed 24bpp BGR
   buffer for IDP_PageDecodeStep (stride = width * 3). */
static int prepare_step_buffer_to(SvgImage *img, BYTE *buf)
{
    if (!img || img->placeholder || !img->src || img->width == 0 || img->height == 0 || !buf)
        return -5;
    UINT iw = img->width, ih = img->height;
    DWORD rgba_bytes = iw * ih * 4u;
    BYTE *cached = NULL;
    const BYTE *rgba = NULL;
    UINT premul = 0;
    void *pix = NULL;
    int from_cache = cache_get(img, &cached);
    if (from_cache) {
        rgba = cached;
        premul = 1;
    } else {
        UINT pw = 0, ph = 0;
        int rr = svg_bridge_render_rgba_cancel(img->src, img->srcSize, iw, ih,
                                        &pix, &rgba, &pw, &ph, &premul, &img->stepCancelled);
        if (rr != 0 || !rgba || pw != iw || ph != ih) {
            if (pix)
                svg_bridge_pixmap_free(pix);
            if (cached)
                free(cached);
            say("  step render failed (%d: %s)", rr, svg_bridge_error());
            return -6;
        }
        cache_put(img, rgba, rgba_bytes);
    }

    char tmpOut[0x40];
    memset(tmpOut, 0, sizeof(tmpOut));
    int rc = compose_dib(tmpOut, rgba, iw, ih, iw * 4u, premul ? 1 : 0, 0);
    if (cached)
        free(cached);
    if (rc != 0) {
        if (pix)
            svg_bridge_pixmap_free(pix);
        return rc;
    }
    BYTE *dib = *(BYTE **)(tmpOut + 0x04);
    DWORD dstride = dib_stride(iw, 24);
    DWORD sstride = iw * 3u;
    for (UINT y = 0; y < ih; y++)
        memcpy(buf + (size_t)y * sstride,
               dib + 0x28 + (size_t)(ih - 1u - y) * dstride, sstride);
    GlobalFree(dib);
    if (pix)
        svg_bridge_pixmap_free(pix);
    return 0;
}

static DWORD WINAPI step_render_worker(LPVOID arg)
{
    SvgImage *img = (SvgImage *)arg;
    DWORD t0 = GetTickCount();
    say("  step worker begin %s %ux%u threads=%lu", img->path, img->width, img->height, (unsigned long)GetCurrentThreadId());
    int rc = prepare_step_buffer_to(img, img->stepWorkBuf);
    say("  step worker done rc=%d ms=%lu", rc, (unsigned long)(GetTickCount() - t0));
    if (rc != 0)
        InterlockedExchange(&img->stepFailed, 1);
    InterlockedExchange(&img->stepDone, 1);
    return 0;
}

/* ---------------------------------------------------------------- */
/* SVG content sniffing                                              */
/* ---------------------------------------------------------------- */
static int has_svg_extension(const char *path)
{
    if (!path)
        return 0;
    size_t n = strlen(path);
    return n >= 4 && _strnicmp(path + n - 4, ".svg", 4) == 0;
}

static int xml_name_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == ':' || c == '-' || c == '.';
}

/* True when data starts with an XML prolog whose root element is <svg>.
   ACDSee probes IDP plug-ins for non-image files too; without this check,
   any arbitrary file would be claimed as a 640x480 SVG placeholder. */
static int looks_like_svg(const BYTE *d, DWORD n)
{
    DWORD i = 0;
    if (!d || n == 0)
        return 0;
    if (n >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF)
        i = 3;

    for (;;) {
        while (i < n && (d[i] == ' ' || d[i] == '\t' || d[i] == '\r' || d[i] == '\n'))
            i++;
        if (i + 1 < n && d[i] == '<' && d[i + 1] == '?') {
            i += 2;
            while (i + 1 < n && !(d[i] == '?' && d[i + 1] == '>'))
                i++;
            if (i + 1 >= n)
                return 0;
            i += 2;
            continue;
        }
        if (i + 3 < n && d[i] == '<' && d[i + 1] == '!' && d[i + 2] == '-' && d[i + 3] == '-') {
            i += 4;
            while (i + 2 < n && !(d[i] == '-' && d[i + 1] == '-' && d[i + 2] == '>'))
                i++;
            if (i + 2 >= n)
                return 0;
            i += 3;
            continue;
        }
        if (i + 8 < n && _strnicmp((const char *)d + i, "<!DOCTYPE", 9) == 0) {
            int bracket = 0;
            BYTE q = 0;
            i += 9;
            while (i < n) {
                BYTE c = d[i];
                if (q) {
                    if (c == q)
                        q = 0;
                } else if (c == '"' || c == '\'') {
                    q = c;
                } else if (c == '[') {
                    bracket++;
                } else if (c == ']' && bracket > 0) {
                    bracket--;
                } else if (c == '>' && bracket == 0) {
                    i++;
                    break;
                }
                i++;
            }
            continue;
        }
        break;
    }
    if (i >= n || d[i] != '<')
        return 0;
    i++;
    DWORD start = i;
    while (i < n && xml_name_char(d[i]))
        i++;
    if (i == start)
        return 0;

    const char *name = (const char *)d + start;
    DWORD len = i - start;
    const char *colon = NULL;
    for (DWORD k = 0; k < len; k++) {
        if (name[k] == ':')
            colon = name + k;
    }
    if (colon) {
        len -= (DWORD)((colon + 1) - name);
        name = colon + 1;
    }
    return len == 3 && _strnicmp(name, "svg", 3) == 0;
}

/* ---------------------------------------------------------------- */
/* IDP exports                                                       */
/* ---------------------------------------------------------------- */
__declspec(dllexport) int __stdcall IDP_Init(void *host)
{
    if (g_inited)
        return 0;
    char mod[MAX_PATH] = {0};
    GetModuleFileNameA(g_hinst, mod, MAX_PATH);
    char *s = strrchr(mod, '\\');
    if (s)
        *s = 0;
    lstrcpynA(g_dir, mod, MAX_PATH);
    build_info();
    svg_bridge_init(g_dir);
    anchor_load();
    if (!g_cache_cs_ready) {
        InitializeCriticalSection(&g_cache_cs);
        g_cache_cs_ready = 1;
    }
    g_inited = 1;
    say("=== IDE_SVG IDP_Init host=%p dir=%s", host, g_dir);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_GetPlugInInfo(void **ppInfo)
{
    if (!ppInfo)
        return -5;
    if (!g_inited)
        build_info();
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
    say("IDP_OpenImage path=%s data=%p size=%lu", path ? path : "(null)",
        (void *)data, (unsigned long)size);

    /* ACDSee probes plug-ins for arbitrary files in a folder. Reject anything
       that is neither a .svg path nor SVG-rooted XML, so non-image files stay
       "cannot display" instead of becoming a fake 640x480 SVG placeholder. */
    if (!has_svg_extension(path) && !looks_like_svg(data, size)) {
        say("  -> reject: not an SVG file/data (no image object)");
        return -1;
    }

    SvgImage *img = (SvgImage *)calloc(1, sizeof(SvgImage));
    if (!img)
        return -1004;
    img->magic = SVG_MAGIC;
    img->frames = 1;
    say("V11 open state=%p thread=%lu path=%s", (void*)img, (unsigned long)GetCurrentThreadId(), path ? path : "(null)");
    if (path) {
        lstrcpynA(img->path, path, MAX_PATH);
        img->has_path = 1;
    }

    int rc = -1;
    const char *why = "invalid SVG data";
    UINT w = 0, h = 0;

    if (!data || size == 0) {
        rc = -1;
        why = "empty image data";
    } else if (size > MAX_INPUT_BYTES) {
        rc = -1004;
        why = "input exceeds 16 MiB";
    } else {
        rc = svg_bridge_measure(data, size, &w, &h);
        if (rc == 0) {
            img->src = (BYTE *)malloc(size);
            if (!img->src) {
                rc = -1004;
                why = "out of memory";
            } else {
                memcpy(img->src, data, size);
                img->srcSize = size;
                img->hash = content_hash64(img->src, img->srcSize);
                img->width = w;
                img->height = h;
                img->hasAlpha = 1;
                img->placeholder = 0;
                say("  -> svg_measure %ux%u bytes=%lu hash=%08lX%08lX", w, h,
                    (unsigned long)size,
                    (unsigned long)(img->hash >> 32),
                    (unsigned long)(img->hash & 0xFFFFFFFFull));
                *ppImage = img;
                return 0;
            }
        } else {
            why = svg_bridge_error();
        }
    }

    img->placeholder = 1;
    img->width = PLACEHOLDER_W;
    img->height = PLACEHOLDER_H;
    img->hasAlpha = 0;
    img->errorCode = rc;
    lstrcpynA(img->error, why, sizeof(img->error));
    say("  -> error %d (%s); serving %ux%u placeholder",
        rc, why, PLACEHOLDER_W, PLACEHOLDER_H);
    *ppImage = img;
    return 0;
}

static void fill_page(void *out, const SvgImage *img)
{
    if (!out)
        return;
    *(DWORD *)((char *)out + 0x00) = img->hasAlpha ? 9u : 1u;
    *(DWORD *)((char *)out + 0x04) = img->width;
    *(DWORD *)((char *)out + 0x08) = img->height;
    *(DWORD *)((char *)out + 0x0C) = 8;
    *(DWORD *)((char *)out + 0x10) = 3;
}

__declspec(dllexport) int __stdcall IDP_GetImageInfo(void *h, void *out)
{
    SvgImage *img = (SvgImage *)h;
    if (!img || img->magic != SVG_MAGIC || !out)
        return -5;
    *(DWORD *)((char *)out + 0x00) = 0;
    memcpy((char *)out + 0x04, g_extName, 4);
    *(DWORD *)((char *)out + 0x08) = img->width;
    *(DWORD *)((char *)out + 0x0C) = img->height;
    *(DWORD *)((char *)out + 0x10) = 8;
    *(DWORD *)((char *)out + 0x14) = 3;
    *(DWORD *)((char *)out + 0x18) = 1;
    say("IDP_GetImageInfo -> %ux%u placeholder=%d alpha=%d",
        img->width, img->height, img->placeholder, img->hasAlpha);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_GetPageInfo(void *h, int page, void *out)
{
    SvgImage *img = (SvgImage *)h;
    if (!img || img->magic != SVG_MAGIC || !out)
        return -5;
    if (page < 0 || page >= 1)
        return -2;
    fill_page(out, img);
    return 0;
}

static DWORD env_ms(const char *name, DWORD def)
{
    char v[32] = {0};
    if (GetEnvironmentVariableA(name, v, sizeof(v)) && v[0])
        return (DWORD)atoi(v);
    return def;
}

/* Real host stepInfo layout (from ACDSee.exe disassembly):
   +0x04 left, +0x08 top, +0x0C right, +0x10 bottom (exclusive rect),
   +0x14 pointer to pixel row(s) (BGR 24bpp, stride=width*3),
   +0x18/+0x1C vertical progress num/den, +0x20/+0x24 second progress num/den. */
static void fill_step_rect(void *info, SvgImage *img, DWORD left, DWORD top,
                           DWORD right, DWORD bottom, const BYTE *pix,
                           DWORD prog_num, DWORD prog_den)
{
    *(DWORD *)((char *)info + 0x04) = left;
    *(DWORD *)((char *)info + 0x08) = top;
    *(DWORD *)((char *)info + 0x0C) = right;
    *(DWORD *)((char *)info + 0x10) = bottom;
    *(void **)((char *)info + 0x14) = (void *)pix;
    *(DWORD *)((char *)info + 0x18) = prog_num;
    *(DWORD *)((char *)info + 0x1C) = prog_den ? prog_den : 1;
    *(DWORD *)((char *)info + 0x20) = prog_num;
    *(DWORD *)((char *)info + 0x24) = prog_den ? prog_den : 1;
}
static void join_step_thread(SvgImage *img, DWORD wait_ms)
{
    if (!img || !img->stepThread)
        return;
    DWORD wr = WaitForSingleObject(img->stepThread, wait_ms);
    if (wr == WAIT_OBJECT_0) {
        CloseHandle(img->stepThread);
        img->stepThread = NULL;
    } else {
        say("  step worker join timeout (%lu ms)", (unsigned long)wait_ms);
    }
}

__declspec(dllexport) int __stdcall IDP_PageDecodeStart(void *h, void *pageDesc, void *out)
{
    SvgImage *img = (SvgImage *)h;
    if (!img || img->magic != SVG_MAGIC)
        return -5;
    DWORD page = pageDesc ? *(DWORD *)((char *)pageDesc + 0x04) : 0;
    say("IDP_PageDecodeStart V15 page=%lu light-split", (unsigned long)page);
    if (page > 0)
        return -2;

    /* V15: parse XML quickly, classify light/non-light, spawn async render
       worker. Light images wait for the full render; non-light images return
       first row immediately (background placeholder) and deliver rows 1..h-1
       once the worker finishes. */
    join_step_thread(img, 30000);
    if (img->stepBuf) {
        free(img->stepBuf);
        img->stepBuf = NULL;
    }
    if (img->stepWorkBuf) {
        free(img->stepWorkBuf);
        img->stepWorkBuf = NULL;
    }
    if (img->firstRow) {
        free(img->firstRow);
        img->firstRow = NULL;
    }
    img->stepBytes = 0;
    img->emitted = 0;
    img->stepCallCount = 0;
    img->stepInCall = 0;
    img->stepDeferN = 0;
    img->stepPumpCount = 0;
    img->stepDone = 0;
    img->stepFailed = 0;
    img->stepSuperseded = 0;
    img->stepClosed = 0;
    img->stepCancelled = 0;
    img->stepAbortInput = 0;
    img->stepAborted = 0;
    img->stepCopied = 0;
    img->lightPath = 1;
    claim_active_step(img);

    DWORD t0 = GetTickCount();
    UINT mw = 0, mh = 0;
    int mr = img->placeholder ? 0 : svg_bridge_measure(img->src, img->srcSize, &mw, &mh);
    say("IDP_PageDecodeStart parse rc=%d %ux%u ms=%lu",
        mr, mw, mh, (unsigned long)(GetTickCount() - t0));

    if (!img->placeholder) {
        anchor_load();
        SvgScanStats st;
        DWORD c0 = GetTickCount();
        scan_svg_stats(img->src, img->srcSize, img->width, img->height, &st);
        const char *reason = "ok";
        img->lightPath = classify_light(&st, &reason);
        say("V15 CLASSIFY bytes=%llu w=%u h=%u pixels=%llu elements=%u groups=%u paths=%u pathCmds=%u filters=%u patterns=%u gradients=%u images=%u texts=%u depth=%u heavyFilters=%u -> %s (%s) scanMs=%lu ini=%d",
            st.bytes, st.w, st.h, st.pixels, st.elements, st.groups, st.paths, st.pathcmds,
            st.filters, st.patterns, st.gradients, st.images, st.texts, st.depth, st.heavyfilters,
            img->lightPath ? "LIGHT" : "NONLIGHT", reason,
            (unsigned long)(GetTickCount() - c0), g_anchor_ini_present);
        if (!img->lightPath) {
            DWORD b0 = GetTickCount();
            img->firstRow = (BYTE *)malloc((size_t)img->width * 3u);
            char desc[160] = "alloc-failed";
            if (img->firstRow) {
                build_background_row(img->src, img->srcSize, img->width, img->height,
                                     img->firstRow, desc, sizeof(desc));
            }
            say("V15 FIRSTROW w=%u source=\"%s\" ms=%lu",
                img->width, desc, (unsigned long)(GetTickCount() - b0));
        }
        size_t bytes = (size_t)img->width * 3u * img->height;
        img->stepBuf = (BYTE *)calloc(1, bytes);
        img->stepWorkBuf = (BYTE *)malloc(bytes ? bytes : 1);
        if (!img->stepBuf || !img->stepWorkBuf) {
            say("IDP_PageDecodeStart alloc failed bytes=%lu", (unsigned long)bytes);
            return -3;
        }
        img->stepBytes = (UINT)bytes;
        img->stepStartTick = GetTickCount();
        DWORD tid = 0;
        img->stepThread = CreateThread(NULL, 0, step_render_worker, img, 0, &tid);
        if (!img->stepThread) {
            say("IDP_PageDecodeStart CreateThread failed err=%lu", (unsigned long)GetLastError());
            InterlockedExchange(&img->stepFailed, 1);
            InterlockedExchange(&img->stepDone, 1);
        } else {
            say("IDP_PageDecodeStart worker tid=%lu bytes=%lu light=%d", (unsigned long)tid, (unsigned long)bytes, img->lightPath);
        }
    } else {
        /* V15 fix: placeholder must also be deliverable through Step rows.
           Build a top-down packed BGR buffer from the cached GDI error image;
           ph rows are stored bottom-up, so reverse into top-down stepBuf. */
        img->lightPath = 1;
        size_t bytes = (size_t)img->width * 3u * img->height;
        img->stepBuf = (BYTE *)malloc(bytes ? bytes : 1);
        const BYTE *ph = ensure_placeholder();
        if (img->stepBuf && ph && img->width == PLACEHOLDER_W && img->height == PLACEHOLDER_H) {
            DWORD stride = img->width * 3u;
            for (UINT y = 0; y < img->height; y++) {
                const BYTE *srow = ph + (size_t)(img->height - 1u - y) * stride;
                memcpy(img->stepBuf + (size_t)y * stride, srow, stride);
            }
            img->stepBytes = (UINT)bytes;
            img->stepCopied = 1;
            img->stepStartTick = GetTickCount();
            InterlockedExchange(&img->stepFailed, 0);
            InterlockedExchange(&img->stepDone, 1);
            say("IDP_PageDecodeStart placeholder step buffer ready bytes=%lu light=1",
                (unsigned long)bytes);
        } else {
            InterlockedExchange(&img->stepFailed, 1);
            InterlockedExchange(&img->stepDone, 1);
        }
    }

    if (out) {
        *(DWORD *)((char *)out + 0x00) = 1;
        *(DWORD *)((char *)out + 0x14) = img->width;
        *(DWORD *)((char *)out + 0x18) = img->height;
        *(DWORD *)((char *)out + 0x1C) = 24;
    }
    say("IDP_PageDecodeStart -> 0 out=%p w=%u h=%u async=1", out, img->width, img->height);
    return 0;
}

static void log_call_stack(const char *tag)
{
    void *frames[10]; USHORT n = RtlCaptureStackBackTrace(1, 10, frames, NULL);
    char line[512]; int pos = 0;
    pos += _snprintf(line + pos, sizeof(line) - pos, "STACK %s n=%u:", tag, (unsigned)n);
    for (USHORT i = 0; i < n && pos < (int)sizeof(line) - 16; i++)
        pos += _snprintf(line + pos, sizeof(line) - pos, " %p", frames[i]);
    say("%s", line);
}
/* Per-state safe message pump for the Step wait. Decode usually runs on
   the UI thread in folder preview, so only paint/cursor messages are
   dispatched; timers/commands are deferred and re-posted after the wait.
   User input (mouse buttons / keys) is detected with PM_NOREMOVE and left
   untouched in the queue: the wait aborts immediately, finishes the old
   preview with empty rows, and the host handles the click normally right
   after the old decode loop returns. */
static int pump_allow_msg(UINT m)
{
    switch (m) {
    case 0x000F: /* WM_PAINT */
    case 0x0085: /* WM_NCPAINT */
    case 0x0014: /* WM_ERASEBKGND */
    case 0x0200: /* WM_MOUSEMOVE */
        return 1;
    default:
        return 0;
    }
}

static int is_user_input_msg(UINT m)
{
    /* V15: only button/key DOWN events abort the old render. A click's
       matching button-UP can arrive after the host has already selected the
       new file and entered Step 2; treating UP as new input cancelled the
       final image of a rapid-click sequence. */
    if (m == 0x0100 || m == 0x0104 || m == 0x0105)   /* key down / syskey down */
        return 1;
    if (m == 0x0201 || m == 0x0203 || m == 0x0204 || /* L/R button down, dblclk */
        m == 0x0206 || m == 0x0207 || m == 0x0209 || /* R dblclk, M down/dblclk */
        m == 0x020B || m == 0x020C)                  /* X button down/dblclk */
        return 1;
    return 0;
}

static void pump_thread_messages(SvgImage *img)
{
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_NOREMOVE)) {
        if (is_user_input_msg(msg.message)) {
            InterlockedExchange(&img->stepAbortInput, 1);
            return; /* leave input in queue for the host */
        }
        PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE);
        if (pump_allow_msg(msg.message)) {
            img->stepPumpCount++;
            DispatchMessageA(&msg);
        } else if (msg.message == 0x0012) { /* WM_QUIT */
            PostQuitMessage((int)msg.wParam);
            return;
        } else if (img->stepDeferN < 256) {
            int i = img->stepDeferN++;
            img->stepDeferHwnd[i] = msg.hwnd;
            img->stepDeferMsg[i] = msg.message;
            img->stepDeferWp[i] = msg.wParam;
            img->stepDeferLp[i] = msg.lParam;
        }
    }
}

static void flush_deferred_messages(SvgImage *img)
{
    int i, n = img->stepDeferN;
    img->stepDeferN = 0;
    for (i = 0; i < n; i++)
        PostMessageA(img->stepDeferHwnd[i], img->stepDeferMsg[i],
                     img->stepDeferWp[i], img->stepDeferLp[i]);
}

__declspec(dllexport) int __stdcall IDP_PageDecodeStep(void *state, void *info)
{
    SvgImage *img = (SvgImage *)state;
    if (!img || img->magic != SVG_MAGIC || !info)
        return -5;

    /* Host decodes different images on different worker threads; only
       serialize calls that re-enter the SAME image state. */
    if (InterlockedCompareExchange(&img->stepInCall, 1, 0)) {
        say("IDP_PageDecodeStep V8 REENTRANT same-state %p thread=%lu -> 1",
            state, (unsigned long)GetCurrentThreadId());
        return 1;
    }

    int result = 0;
    if (img->stepCallCount == 0 || img->stepCallCount == 1 || img->stepCallCount == 1079) say("V11 step state=%p thread=%lu calls=%lu emitted=%u", (void*)state, (unsigned long)GetCurrentThreadId(), (unsigned long)img->stepCallCount, img->emitted);
    if (img->stepCallCount == 0) {
        log_call_stack("STEP");
        say("IDP_PageDecodeStep V8 thread=%lu", (unsigned long)GetCurrentThreadId());
    }
    img->stepCallCount++;
    DWORD elapsed = GetTickCount() - img->stepStartTick;
    int done = InterlockedCompareExchange(&img->stepDone, 0, 0);
    int failed = InterlockedCompareExchange(&img->stepFailed, 0, 0);

    /* V15 non-light path: hand back row 0 immediately (solid background /
       gradient / pattern base parsed from the SVG description, else white).
       The host opens the viewer now; rows 1..h-1 follow after the worker. */
    if (!img->lightPath && !img->placeholder && img->emitted == 0 &&
        !InterlockedCompareExchange(&img->stepAborted, 0, 0)) {
        DWORD w = img->width, h = img->height, stride = w * 3u;
        if (img->firstRow && img->stepBuf)
            memcpy(img->stepBuf, img->firstRow, stride);
        img->emitted = 1;
        fill_step_rect(info, img, 0, 0, w, 1, img->stepBuf, 1, h ? h : 1u);
        say("IDP_PageDecodeStep V15 NONLIGHT placeholder row0/%u elapsed=%lu done=%d -> 0",
            (unsigned)h, (unsigned long)elapsed, done);
        result = 0;
        goto out;
    }

    if (!InterlockedCompareExchange(&img->stepAborted, 0, 0) && !done) {
        img->stepDeferN = 0;
        img->stepPumpCount = 0;
        DWORD waitStart = GetTickCount();
        DWORD lastLog = waitStart;
        while (!done) {
            pump_thread_messages(img);
            if (InterlockedCompareExchange(&img->stepAbortInput, 0, 0) ||
                InterlockedCompareExchange(&img->stepSuperseded, 0, 0) ||
                InterlockedCompareExchange(&img->stepClosed, 0, 0)) {
                InterlockedExchange(&img->stepAborted, 1);
                InterlockedExchange(&img->stepCancelled, 1);
                svg_bridge_cancel_pending();
                say("IDP_PageDecodeStep V14 ABORT state=%p ms=%lu input=%ld sup=%ld closed=%ld -> fast empty rows",
                    state, (unsigned long)(GetTickCount() - waitStart),
                    (long)img->stepAbortInput, (long)img->stepSuperseded,
                    (long)img->stepClosed);
                flush_deferred_messages(img);
                break;
            }
            Sleep(10);
            done = InterlockedCompareExchange(&img->stepDone, 0, 0);
            failed = InterlockedCompareExchange(&img->stepFailed, 0, 0);
            DWORD now = GetTickCount();
            if (now - lastLog >= 1000) {
                say("IDP_PageDecodeStep V8 waiting state=%p ms=%lu done=%d",
                    state, (unsigned long)(now - waitStart), done);
                lastLog = now;
            }
            if (now - waitStart > 60000) {
                say("IDP_PageDecodeStep V8 WAIT TIMEOUT state=%p", state);
                InterlockedExchange(&img->stepFailed, 1);
                failed = 1;
                done = 1;
            }
        }
        if (!InterlockedCompareExchange(&img->stepAborted, 0, 0)) {
            int deferredCount = img->stepDeferN;
            flush_deferred_messages(img);
            say("IDP_PageDecodeStep V8 wait finished state=%p ms=%lu failed=%d pumped=%lu deferred=%d",
                state, (unsigned long)(GetTickCount() - waitStart), failed,
                (unsigned long)img->stepPumpCount, deferredCount);
        }
        elapsed = GetTickCount() - img->stepStartTick;
    }

    int aborted = InterlockedCompareExchange(&img->stepAborted, 0, 0);
    if (!aborted) {
        if (failed) {
            say("IDP_PageDecodeStep V8 call=%lu elapsed=%lu FAILED -> 1",
                (unsigned long)img->stepCallCount, (unsigned long)elapsed);
            result = 1;
            goto out;
        }
    }

    DWORD w = img->width, h = img->height, stride = w * 3u;
    if (!aborted && !img->stepCopied && img->stepBuf && img->stepWorkBuf) {
        memcpy(img->stepBuf, img->stepWorkBuf, img->stepBytes);
        img->stepCopied = 1;
        say("IDP_PageDecodeStep V8 copy full buffer bytes=%lu emitted=%u light=%d",
            (unsigned long)img->stepBytes, img->emitted, img->lightPath);
    }
    if (img->emitted < h && img->stepBuf) {
        DWORD row = img->emitted;
        const BYTE *rowp = img->stepBuf + (size_t)row * stride;
        img->emitted = row + 1u;
        fill_step_rect(info, img, 0, row, w, row + 1u, rowp, img->emitted, h);
        if (img->stepCallCount <= 5 || img->emitted == h || (img->emitted % 100) == 0)
            say("IDP_PageDecodeStep V8 call=%lu elapsed=%lu ROW %u/%u -> 0",
                (unsigned long)img->stepCallCount, (unsigned long)elapsed,
                img->emitted, (unsigned)h);
        result = 0;
        goto out;
    }

    fill_step_rect(info, img, 0, h ? h - 1u : 0u, w, h,
                   img->stepBuf && h ? img->stepBuf + (size_t)(h - 1u) * stride : img->stepBuf,
                   h, h);
    say("IDP_PageDecodeStep V8 call=%lu EXTRA emitted=%u/%u -> 0",
        (unsigned long)img->stepCallCount, img->emitted, (unsigned)h);
    result = 0;

out:
    InterlockedExchange(&img->stepInCall, 0);
    return result;
}
static DWORD WINAPI reap_closed_state(LPVOID arg)
{
    SvgImage *img = (SvgImage *)arg;
    Sleep(4000);
    say("V13 reap check state=%p thread=%lu inCall=%ld closed=%ld (leak-test, no free)",
        (void *)img, (unsigned long)GetCurrentThreadId(),
        (long)img->stepInCall, (long)img->stepClosed);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_PageDecodeStop(void *state)
{
    SvgImage *img = (SvgImage *)state;
    say("V11 stop state=%p thread=%lu", state, (unsigned long)GetCurrentThreadId());
    say("IDP_PageDecodeStop HS state=%p calls=%lu emitted=%u done=%ld failed=%ld",
        state,
        img && img->magic == SVG_MAGIC ? (unsigned long)img->stepCallCount : 0,
        img && img->magic == SVG_MAGIC ? img->emitted : 0,
        img && img->magic == SVG_MAGIC ? (long)img->stepDone : 0,
        img && img->magic == SVG_MAGIC ? (long)img->stepFailed : 0);
    if (img && img->magic == SVG_MAGIC) {
        if (InterlockedCompareExchange(&img->stepInCall, 0, 0)) {
            InterlockedExchange(&img->stepSuperseded, 1);
            InterlockedExchange(&img->stepCancelled, 1);
            svg_bridge_cancel_pending();
            say("V13 active/reentrant Stop state=%p thread=%lu -> cancel",
                (void *)img, (unsigned long)GetCurrentThreadId());
        }
        release_active_step(img);
        join_step_thread(img, 30000);
    }
    return 0;
}

__declspec(dllexport) int __stdcall IDP_PageDecode(void *h, void *pageDesc, void *out)
{
    SvgImage *img = (SvgImage *)h;
    if (!img || img->magic != SVG_MAGIC || !out)
        return -5;
    if (pageDesc) {
        DWORD p = *(DWORD *)((char *)pageDesc + 0x04);
        if (p > 0)
            return -2;
    }

    DWORD *q = (DWORD *)out;
    int conversion = (q[8] == 0 && q[9] == 0 && q[10] == 0);
    say("IDP_PageDecode %s mode=%s", img->path[0] ? img->path : "(memory)",
        conversion ? "convert/white" : "display/checker");

    if (img->placeholder) {
        int r = write_placeholder_dib(out, img->width, img->height);
        say("  placeholder DIB -> rc=%d", r);
        return r;
    }

    UINT iw = img->width, ih = img->height;
    DWORD rgba_bytes = iw * ih * 4u;
    BYTE *cached = NULL;
    if (cache_get(img, &cached)) {
        int r = compose_dib(out, cached, iw, ih, iw * 4u, 1, conversion);
        free(cached);
        say("  cache hit -> DIB rc=%d", r);
        return r;
    }

    void *pix = NULL;
    const BYTE *rgba = NULL;
    UINT pw = 0, ph = 0, premul = 0;
    int rr = svg_bridge_render_rgba(img->src, img->srcSize, iw, ih,
                                    &pix, &rgba, &pw, &ph, &premul);
    if (rr != 0 || !rgba || pw != iw || ph != ih) {
        if (pix)
            svg_bridge_pixmap_free(pix);
        say("  render failed (%d: %s); fallback placeholder", rr, svg_bridge_error());
        return write_placeholder_dib(out, iw, ih);
    }

    cache_put(img, rgba, rgba_bytes);
    int rc = compose_dib(out, rgba, iw, ih, iw * 4u, premul ? 1 : 0, conversion);
    svg_bridge_pixmap_free(pix);
    say("  render+compose -> rc=%d %ux%u premul=%u", rc, iw, ih, premul);
    return rc;
}

__declspec(dllexport) int __stdcall IDP_CloseImage(void *h)
{
    SvgImage *img = (SvgImage *)h;
    if (!img || img->magic != SVG_MAGIC)
        return 0;
    say("V11 close state=%p thread=%lu done=%ld inCall=%ld closed=%ld",
        h, (unsigned long)GetCurrentThreadId(), (long)img->stepDone,
        (long)img->stepInCall, (long)img->stepClosed);
    release_active_step(img);
    if (InterlockedCompareExchange(&img->stepInCall, 0, 0) ||
        InterlockedCompareExchange(&img->stepClosed, 0, 0)) {
        LONG wasClosed = InterlockedExchange(&img->stepClosed, 1);
        InterlockedExchange(&img->stepSuperseded, 1);
        InterlockedExchange(&img->stepCancelled, 1);
        svg_bridge_cancel_pending();
        join_step_thread(img, 30000);
        if (!wasClosed) {
            HANDLE hr = CreateThread(NULL, 0, reap_closed_state, img, 0, NULL);
            if (hr)
                CloseHandle(hr);
            say("V13 deferred close state=%p thread=%lu armed=%d",
                h, (unsigned long)GetCurrentThreadId(), hr ? 1 : 0);
        }
        return 0;
    }
    join_step_thread(img, INFINITE);
    if (img->src)
        free(img->src);
    if (img->stepBuf)
        free(img->stepBuf);
    if (img->stepWorkBuf)
        free(img->stepWorkBuf);
    if (img->firstRow)
        free(img->firstRow);
    img->magic = 0;
    free(img);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_Help(void *a, int mode, void *c)
{
    (void)a; (void)mode; (void)c;
    MessageBoxA(NULL,
        "SVG decode plug-in for ACDSee 3.x\r\n"
        "Backend: resvg 0.51.0 / usvg 0.51.0 (32-bit)\r\n"
        "Mode: static, read-only, sRGB\r\n"
        "Input limit: 16 MiB\r\n"
        "Output limit: 48,000,000 px, max side 16,384 px",
        "IDE_SVG", MB_OK | MB_ICONINFORMATION);
    return 0;
}

__declspec(dllexport) int __stdcall IDP_ShowPlugInDialog(void *a)
{
    (void)a;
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




