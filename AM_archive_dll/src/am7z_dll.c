// AM_*.apl - ACDSee 3.1 archive module plug-in with a modern 7-Zip backend.
//
// Implements the ACD Systems "AMP" archive plug-in API (the same one used by
// AM_ZIP.apl / AM_RAR.apl) and delegates archive access to a bundled 7-Zip
// console (ACD7z.exe) so that ZIP, RAR/RAR5 and 7z archives - including modern
// ZIP64 / RAR5 / LZMA2 ones the 2004 plug-ins cannot read - all work.
//
// The plug-in reports its format based on its own file name:
//   AM_7Z.apl  -> "7Z"      AM_ZIP.apl -> "ZIP"     AM_RAR.apl -> "RAR"
// but the backend reads all three formats regardless of the name.
//
// Unicode strategy: ACDSee 3.1 is an ANSI program, so its two string fields we
// touch (entry name at +0x40, temp path at +0x148) must stay ANSI.  Everything
// inside the plug-in is WCHAR: paths, the 7-Zip command line, the entry names.
// - "7z l ... -sccUTF-8" gives us UTF-8, converted to WCHAR and kept as the
//   authoritative name (ACDSee only gets a best-fit ANSI copy for display).
// - the temp path is produced with GetShortPathNameW() (8dot3) and then
//   converted to ANSI, which is safe because short names are ASCII-ish.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef unsigned long ulong;

#define ENTRY_SIZE   0x170
#define MAX_ENTRIES  100000

/* ------------------------------------------------------------------ */
/* globals                                                             */
/* ------------------------------------------------------------------ */
static HINSTANCE g_hinst;
static int g_inited;
static int g_err;

static wchar_t g_dirW[MAX_PATH];    /* plug-in directory, wide (authoritative) */
static wchar_t g_modW[MAX_PATH];    /* full module path, used to pick the format */
static char g_dir[MAX_PATH];        /* best-fit ANSI copy, logs / dialogs only */
static char g_extUpper[16] = "7Z";
static char g_extLower[16] = "7z";
static char g_mime[64] = "application/x-7z-compressed";
static char g_disp[0x2C] = "\x37\x5A\x20\xD1\xB9\xCB\xF5\x2F\xBD\xE2\xD1\xB9";   /* 7Z 鍘嬬缉/瑙ｅ帇 */
static char g_disp2[0x28] = "\x37\x5A\x20\xD1\xB9\xCB\xF5\xB0\xFC";              /* 7Z 鍘嬬缉鍖?*/
static unsigned char g_info[0x100];

/* Passwords are remembered for the life of the ACDSee process, keyed by the
   archive's full path + size + write time.  ACDSee opens a fresh archive
   handle when the user navigates into a folder of the same archive, so
   without this the password box would reappear on every navigation.  Only
   passwords that actually decrypted something are stored; nothing is ever
   written to disk or to the log. */
typedef struct PwdCacheEntry {
    wchar_t path[MAX_PATH];
    DWORD lo, hi;
    FILETIME ft;
    wchar_t pwd[128];
    int used;
} PwdCacheEntry;
static PwdCacheEntry g_pwdCache[8];
static int g_pwdNext;

typedef struct AmArc {
    char path[MAX_PATH];            /* ANSI copy (logs / display) */
    wchar_t wpath[MAX_PATH];        /* wide path, used for all file access */
    DWORD flags;
    DWORD count;
    unsigned char *entries;         /* count * ENTRY_SIZE */
    DWORD *items;                   /* count entries: original archive item index */
    wchar_t **wnames;               /* count entries, may be NULL on OOM */
    int loaded;
    int loadErr;
    /* Per-entry staging cache.  ACDSee asks for the same member several times
       (thumbnail, preview pane, viewer) and often keeps the file it was given
       open, so a member is extracted once and then reused by path. */
    wchar_t **tpaths;              /* count entries: staging path, or NULL */
    DWORD *tsizes;                 /* count entries: size of that file */
    DWORD *tticks;                 /* count entries: last-use tick */
    unsigned char *enc;            /* count entries: listed as encrypted */
    DWORD archTag;                 /* hash(path+size+mtime), names the staging files */
    wchar_t pwd[128];              /* archive password, never logged */
    int hasPwd;
    int pwdTries;
    int pwdCancelled;              /* user refused: stop asking for this archive */
    int headerEnc;                 /* listing itself needed a password */
    int pwdVerified;               /* a password has actually decrypted data */
} AmArc;

/* ------------------------------------------------------------------ */
/* string helpers                                                      */
/* ------------------------------------------------------------------ */
static void work_root_w(wchar_t *out);
static DWORD archive_tag_w(const wchar_t *path);
static void pwd_arg_w(const wchar_t *pwd, wchar_t *out, int cap);
static int pwd_cache_get(const wchar_t *path, wchar_t *out, int cap);
static void pwd_cache_put(const wchar_t *path, const wchar_t *pwd);

static int g_debug = -1;

static int debug_on(void)
{
    if (g_debug < 0) {
        const char *e = getenv("AM7Z_DEBUG");
        g_debug = (e && *e && *e != '0') ? 1 : 0;
    }
    return g_debug;
}

static wchar_t *wdup(const wchar_t *s)
{
    if (!s)
        s = L"";
    size_t n = wcslen(s);
    wchar_t *p = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
    if (p)
        memcpy(p, s, (n + 1) * sizeof(wchar_t));
    return p;
}

static char *dup_str(const char *s)
{
    if (!s)
        s = "";
    char *p = (char *)malloc(lstrlenA(s) + 1);
    if (p)
        lstrcpyA(p, s);
    return p;
}

/* ANSI (system code page) -> wide */
static void a_to_w(const char *s, wchar_t *out, int cap)
{
    if (cap <= 0)
        return;
    out[0] = 0;
    if (!s || !*s)
        return;
    if (MultiByteToWideChar(CP_ACP, 0, s, -1, out, cap) <= 0)
        out[0] = 0;
    out[cap - 1] = 0;
}

/* wide -> ANSI, unmappable characters become '?' (best fit is allowed) */
static void w_to_a(const wchar_t *s, char *out, int cap)
{
    if (cap <= 0)
        return;
    out[0] = 0;
    if (!s || !*s)
        return;
    BOOL used_default = FALSE;
    if (WideCharToMultiByte(CP_ACP, 0, s, -1, out, cap, "?", &used_default) <= 0)
        out[0] = 0;
    out[cap - 1] = 0;
}

/* UTF-8 -> wide (7-Zip with -sccUTF-8 emits UTF-8) */
static void u8_to_w(const char *s, wchar_t *out, int cap)
{
    if (cap <= 0)
        return;
    out[0] = 0;
    if (!s || !*s)
        return;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap) <= 0)
        a_to_w(s, out, cap);        /* not valid UTF-8 after all */
    out[cap - 1] = 0;
}

static void dir_of(const char *file, char *out)
{
    lstrcpynA(out, file, MAX_PATH);
    char *s = strrchr(out, '\\');
    if (s)
        *s = 0;
    else
        out[0] = 0;
}

static void wdir_of(const wchar_t *file, wchar_t *out)
{
    lstrcpynW(out, file, MAX_PATH);
    wchar_t *s = wcsrchr(out, L'\\');
    if (s)
        *s = 0;
    else
        out[0] = 0;
}

static const char *base_of(const char *file)
{
    const char *s = strrchr(file, '\\');
    return s ? s + 1 : file;
}

static const wchar_t *wbase_of(const wchar_t *file)
{
    const wchar_t *s = wcsrchr(file, L'\\');
    return s ? s + 1 : file;
}

/* ------------------------------------------------------------------ */
/* logging                                                             */
/* ------------------------------------------------------------------ */
static FILE *open_log(void)
{
    wchar_t p[MAX_PATH];
    work_root_w(p);
    lstrcatW(p, L"\\AM_7Z.log");
    FILE *f = _wfopen(p, L"a");
    if (f)
        return f;
    lstrcpynW(p, g_dirW, MAX_PATH);
    lstrcatW(p, L"\\AM_7Z.log");
    return _wfopen(p, L"a");
}

static void logmsg(const char *fmt, ...)
{
    if (!debug_on())
        return;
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

/* always-recorded messages (errors and one-line summaries) */
static void saymsg(const char *fmt, ...)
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

/* dump a memory block into the log (used while reverse engineering the API) */
static void log_dump(const char *tag, const void *p, int len)
{
    FILE *f = open_log();
    if (!f)
        return;
    const unsigned char *b = (const unsigned char *)p;
    fprintf(f, "DUMP %s @%p (%d bytes)\n", tag, p, len);
    for (int i = 0; i < len; i += 16) {
        fprintf(f, "    %04X:", i);
        for (int j = 0; j < 16 && i + j < len; j++)
            fprintf(f, " %02X", b[i + j]);
        fprintf(f, "  |");
        for (int j = 0; j < 16 && i + j < len; j++) {
            unsigned char ch = b[i + j];
            fputc((ch >= 32 && ch < 127) ? ch : '.', f);
        }
        fprintf(f, "|\n");
    }
    fclose(f);
}

/* Root directory for temporaries. AM7Z_TEMP overrides it (useful for testing
   or when the system temp folder is not writable).
   ACDSee repoints TMP/TEMP at its own "<app-parent>\tmp" for its own scratch
   files, and GetTempPathW() follows it, so our cache would land next to the
   program (and on a Program Files install, in an unwritable place). Use the
   real per-user temp folder instead, falling back to GetTempPathW(). */
static void work_root_w(wchar_t *out)
{
    wchar_t base[MAX_PATH];
    out[0] = 0;

    DWORD n = GetEnvironmentVariableW(L"AM7Z_TEMP", out, MAX_PATH);
    if (n > 0 && n < MAX_PATH && out[0] && GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES)
        return;

    if (GetTempPathW(MAX_PATH, base) == 0 || !base[0]) {
        n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
        if (n > 0 && n < MAX_PATH)
            lstrcatW(base, L"\\Temp");
        else
            lstrcpynW(base, g_dirW, MAX_PATH);
    }
    /* GetTempPathW normally ends with a backslash; make sure, then use the
       Windows temp directory plus our own "ACD" subfolder. */
    lstrcpynW(out, base, MAX_PATH);
    if (out[0] && out[lstrlenW(out) - 1] != L'\\')
        lstrcatW(out, L"\\");
    lstrcatW(out, L"ACD");
    CreateDirectoryW(out, NULL);
    if (GetFileAttributesW(out) == INVALID_FILE_ATTRIBUTES) {
        /* extremely unusual: fall back to the temp root itself */
        lstrcpynW(out, base, MAX_PATH);
        if (out[0] && out[lstrlenW(out) - 1] == L'\\')
            out[lstrlenW(out) - 1] = 0;
    }
}

/* run a command; capture stdout into memory (malloc'd, NUL terminated) */
static char *run_capture_w(const wchar_t *cmdline, DWORD *exitcode, DWORD *bytes)
{
    wchar_t tmpfile[MAX_PATH], tmpdir[MAX_PATH];
    work_root_w(tmpdir);
    if (!GetTempFileNameW(tmpdir, L"a7z", 0, tmpfile)) {
        DWORD e = GetLastError();
        wsprintfW(tmpfile, L"%s\\a7z%08lX%08lX.tmp", tmpdir, GetCurrentProcessId(), GetTickCount());
        logmsg("GetTempFileNameW failed %lu, using %ls", e, tmpfile);
    }

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE hOut = CreateFileW(tmpfile, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) {
        saymsg("run_capture: CreateFileW(%ls) failed %lu", tmpfile, GetLastError());
        return NULL;
    }

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hOut;
    si.hStdError = hOut;
    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &sa, OPEN_EXISTING, 0, NULL);
    si.hStdInput = (hNul != INVALID_HANDLE_VALUE) ? hNul : GetStdHandle(STD_INPUT_HANDLE);
    ZeroMemory(&pi, sizeof(pi));

    wchar_t *cmd = wdup(cmdline);
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(cmd);
    CloseHandle(hOut);
    if (!ok) {
        DWORD e = GetLastError();
        saymsg("CreateProcessW failed %lu (command line withheld)", e);
        DeleteFileW(tmpfile);
        return NULL;
    }
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD ec = 1;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exitcode)
        *exitcode = ec;

    HANDLE hIn = CreateFileW(tmpfile, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    char *buf = NULL;
    if (hIn != INVALID_HANDLE_VALUE) {
        DWORD size = GetFileSize(hIn, NULL);
        if (size == INVALID_FILE_SIZE || size > (64u << 20))
            size = 0;
        buf = (char *)malloc(size + 1);
        if (buf) {
            DWORD got = 0;
            if (size)
                ReadFile(hIn, buf, size, &got, NULL);
            buf[got] = 0;
            if (bytes)
                *bytes = got;
        }
        CloseHandle(hIn);
    }
    DeleteFileW(tmpfile);
    return buf;
}

/* ------------------------------------------------------------------ */
/* plug-in info                                                        */
/* ------------------------------------------------------------------ */
static void pick_format(void)
{
    const wchar_t *base = wbase_of(g_modW);   /* AM_7Z.apl / AM_ZIP.apl / AM_RAR.apl */
    wchar_t mod[MAX_PATH];
    lstrcpynW(mod, base, MAX_PATH);
    CharUpperW(mod);
    if (wcsstr(mod, L"ZIP")) {
        lstrcpyA(g_extUpper, "ZIP");
        lstrcpyA(g_extLower, "zip");
        lstrcpyA(g_mime, "application/zip");
        lstrcpyA(g_disp, "\x5A\x49\x50\x20\xD1\xB9\xCB\xF5\x2F\xBD\xE2\xD1\xB9");
        lstrcpyA(g_disp2, "\x5A\x49\x50\x20\xD1\xB9\xCB\xF5\xB0\xFC");
    } else if (wcsstr(mod, L"RAR")) {
        lstrcpyA(g_extUpper, "RAR");
        lstrcpyA(g_extLower, "rar");
        lstrcpyA(g_mime, "application/rar");
        lstrcpyA(g_disp, "\x52\x41\x52\x20\xD1\xB9\xCB\xF5\x2F\xBD\xE2\xD1\xB9");
        lstrcpyA(g_disp2, "\x52\x41\x52\x20\xD1\xB9\xCB\xF5\xB0\xFC");
    } else {
        lstrcpyA(g_extUpper, "7Z");
        lstrcpyA(g_extLower, "7z");
        lstrcpyA(g_mime, "application/x-7z-compressed");
        lstrcpyA(g_disp, "\x37\x5A\x20\xD1\xB9\xCB\xF5\x2F\xBD\xE2\xD1\xB9");
        lstrcpyA(g_disp2, "\x37\x5A\x20\xD1\xB9\xCB\xF5\xB0\xFC");
    }
}

static void build_info(void)
{
    memset(g_info, 0, sizeof(g_info));
    *(DWORD *)(g_info + 0x00) = 0;
    *(DWORD *)(g_info + 0x04) = 100;
    lstrcpynA((char *)g_info + 0x08, g_disp, 0x2B);
    *(DWORD *)(g_info + 0x34) = 1;                    /* number of extensions */
    *(DWORD *)(g_info + 0x38) = (DWORD)(g_info + 0x3C);
    *(DWORD *)(g_info + 0x3C) = 0x1F;
    lstrcpynA((char *)g_info + 0x40, g_extUpper, 4);    /* extension, upper case */
    lstrcpynA((char *)g_info + 0x44, g_disp2, 0x27);
    lstrcpynA((char *)g_info + 0x6C, g_extUpper, 8);
    *(DWORD *)(g_info + 0x74) = (DWORD)g_extUpper;
    lstrcpynA((char *)g_info + 0x78, g_extUpper, 8);
    *(DWORD *)(g_info + 0x80) = 0xB400;               /* capabilities */
    *(DWORD *)(g_info + 0x88) = (DWORD)g_mime;
    *(DWORD *)(g_info + 0x8C) = (DWORD)g_extLower;
}

/* ------------------------------------------------------------------ */
/* archive listing via 7-Zip                                           */
/* ------------------------------------------------------------------ */
typedef struct {
    wchar_t name[0x100];
    DWORD item;
    char method[8];
    DWORD packed;
    DWORD size;
    FILETIME mtime;
    int isdir;
    int enc;
} ScanEntry;

static ScanEntry *g_scan;
static int g_scanCount, g_scanCap;

static void add_scan(const ScanEntry *e)
{
    if (g_scanCount >= g_scanCap) {
        int cap = g_scanCap ? g_scanCap * 2 : 64;
        if (cap > MAX_ENTRIES)
            return;
        ScanEntry *n = (ScanEntry *)realloc(g_scan, cap * sizeof(ScanEntry));
        if (!n)
            return;
        g_scan = n;
        g_scanCap = cap;
    }
    g_scan[g_scanCount++] = *e;
}

static int parse_time(const char *s, FILETIME *ft)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    if (sscanf(s, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &se) < 5)
        return 0;
    SYSTEMTIME st;
    ZeroMemory(&st, sizeof(st));
    st.wYear = (WORD)y;
    st.wMonth = (WORD)mo;
    st.wDay = (WORD)d;
    st.wHour = (WORD)h;
    st.wMinute = (WORD)mi;
    st.wSecond = (WORD)se;
    return SystemTimeToFileTime(&st, ft) ? 1 : 0;
}

static unsigned long to_num(const char *s)
{
    while (*s == ' ')
        s++;
    return strtoul(s, NULL, 10);
}

/* -sccUTF-8 makes 7-Zip emit UTF-8 even when the output is redirected, so
   names outside the ANSI/OEM code page survive intact. */
/* password support ---------------------------------------------------
   Layout follows the original ACDSee plug-ins (AM_ZIP dialog id=2,
   AM_RAR dialog id=104): a modal "密码" dialog with one password edit,
   确定/取消, and a warning box on a wrong password.  The password is
   kept only in AmArc for the life of the archive and is never logged. */

typedef struct PwdCtx {
    wchar_t *out;
    int cap;
    int ok;
} PwdCtx;

static BYTE *tpl_dword(BYTE *p, DWORD v) { *(DWORD *)p = v; return p + 4; }
static BYTE *tpl_word(BYTE *p, WORD v)   { *(WORD *)p = v;  return p + 2; }
static BYTE *tpl_align4(BYTE *p, BYTE *base) { while (((size_t)(p - base)) & 3) *p++ = 0; return p; }
static BYTE *tpl_wstr(BYTE *p, const wchar_t *s)
{
    while (*s) { *(WORD *)p = (WORD)*s++; p += 2; }
    *(WORD *)p = 0;
    return p + 2;
}

static BYTE *tpl_item(BYTE *p, BYTE *base, DWORD style, WORD id,
                      short x, short y, short cx, short cy,
                      const wchar_t *cls, const wchar_t *text)
{
    p = tpl_align4(p, base);
    p = tpl_dword(p, style);
    p = tpl_dword(p, 0);
    p = tpl_word(p, (WORD)x);  p = tpl_word(p, (WORD)y);
    p = tpl_word(p, (WORD)cx); p = tpl_word(p, (WORD)cy);
    p = tpl_word(p, id);
    p = tpl_wstr(p, cls);
    p = tpl_wstr(p, text);
    p = tpl_word(p, 0);                 /* no creation data */
    return p;
}

static DWORD build_pwd_template(BYTE *buf)
{
    BYTE *b = buf, *p = buf;
    p = tpl_dword(p, DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU);
    p = tpl_dword(p, 0);
    p = tpl_word(p, 4);                            /* four controls */
    p = tpl_word(p, 0);   p = tpl_word(p, 0);
    p = tpl_word(p, 240); p = tpl_word(p, 76);
    p = tpl_word(p, 0);                            /* no menu */
    p = tpl_word(p, 0);                            /* default dialog class */
    p = tpl_wstr(p, L"密码");
    p = tpl_item(p, b, WS_CHILD | WS_VISIBLE | SS_LEFT, 1002,
                 8, 8, 224, 20, L"STATIC", L"输入已加密文件的密码:");
    p = tpl_item(p, b, WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP |
                    ES_PASSWORD | ES_AUTOHSCROLL, 1001,
                 8, 30, 224, 14, L"EDIT", L"");
    p = tpl_item(p, b, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                 IDOK, 118, 52, 54, 16, L"BUTTON", L"确定");
    p = tpl_item(p, b, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                 IDCANCEL, 178, 52, 54, 16, L"BUTTON", L"取消");
    return (DWORD)(p - b);
}

static INT_PTR CALLBACK pwd_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    PwdCtx *ctx = (PwdCtx *)GetWindowLongPtrW(dlg, GWLP_USERDATA);
    switch (msg) {
    case WM_INITDIALOG:
        SetWindowLongPtrW(dlg, GWLP_USERDATA, lp);
        SetDlgItemTextW(dlg, 1001, L"");
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            if (ctx) {
                GetDlgItemTextW(dlg, 1001, ctx->out, ctx->cap);
                ctx->ok = ctx->out[0] != 0;
            }
            EndDialog(dlg, 1);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) {
            EndDialog(dlg, 0);
            return TRUE;
        }
        break;
    case WM_CLOSE:
        EndDialog(dlg, 0);
        return TRUE;
    }
    return FALSE;
}

/* returns 1 when a password was entered, 0 when the user cancelled */
static int ask_password_w(HWND owner, const wchar_t *archive, wchar_t *out, int cap)
{
    (void)archive;
    BYTE tpl[1024];
    ZeroMemory(tpl, sizeof(tpl));
    build_pwd_template(tpl);
    PwdCtx ctx;
    ZeroMemory(&ctx, sizeof(ctx));
    ctx.out = out;
    ctx.cap = cap;
    out[0] = 0;
    INT_PTR r = DialogBoxIndirectParamW(GetModuleHandleW(NULL), (LPDLGTEMPLATEW)tpl,
                                        owner, pwd_proc, (LPARAM)&ctx);
    return (r == 1 && ctx.ok) ? 1 : 0;
}

/* 7-Zip says these when a password is missing or wrong */
static int text_needs_password(const char *out)
{
    if (!out)
        return 0;
    static const char *needles[] = {
        "Enter password", "Wrong password", "Cannot open encrypted",
        "Can not open encrypted", "encrypted archive", NULL
    };
    for (int i = 0; needles[i]; i++)
        if (strstr(out, needles[i]))
            return 1;
    return 0;
}

static int dll_scan_archive_w(const wchar_t *path, const wchar_t *pwd);

static int scan_archive_w(const wchar_t *path, const wchar_t *pwd)
{
    return dll_scan_archive_w(path, pwd);
    wchar_t exe[MAX_PATH], cmd[2048];
    lstrcpynW(exe, g_dirW, MAX_PATH);
    lstrcatW(exe, L"\\ACD7z.exe");
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {
        saymsg("backend missing: %ls", exe);
        return -1001;
    }
    if (pwd && pwd[0]) {
        wchar_t parg[192];
        pwd_arg_w(pwd, parg, 192);
        wsprintfW(cmd, L"\"%s\" l -slt -ba -sccUTF-8 %s -- \"%s\"", exe, parg, path);
    } else {
        wsprintfW(cmd, L"\"%s\" l -slt -ba -sccUTF-8 -- \"%s\"", exe, path);
    }
    DWORD ec = 0, bytes = 0;
    char *out = run_capture_w(cmd, &ec, &bytes);
    if (!out)
        return -1002;
    if (text_needs_password(out)) {
        saymsg("scan: password required for %ls (exit %lu)", path, ec);
        free(out);
        return -1102;
    }

    g_scanCount = 0;
    ScanEntry cur;
    int have = 0;
    ZeroMemory(&cur, sizeof(cur));
    char *p = out;
    while (*p) {
        char *line = p;
        char *nl = strchr(p, '\n');
        if (nl) {
            *nl = 0;
            p = nl + 1;
        } else {
            p += strlen(p);
        }
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' '))
            line[--len] = 0;

        if (len == 0) {
            if (have && cur.name[0])
                add_scan(&cur);
            ZeroMemory(&cur, sizeof(cur));
            have = 0;
            continue;
        }
        char *eq = strstr(line, " = ");
        if (!eq)
            continue;
        *eq = 0;
        const char *key = line;
        const char *val = eq + 3;
        have = 1;
        if (!strcmp(key, "Path")) {
            u8_to_w(val, cur.name, (int)(sizeof(cur.name) / sizeof(cur.name[0])));
        } else if (!strcmp(key, "Size")) {
            cur.size = to_num(val);
        } else if (!strcmp(key, "Packed Size")) {
            cur.packed = to_num(val);
        } else if (!strcmp(key, "Modified")) {
            parse_time(val, &cur.mtime);
        } else if (!strcmp(key, "Attributes")) {
            if (strchr(val, 'D'))
                cur.isdir = 1;
        } else if (!strcmp(key, "Encrypted")) {
            /* "Encrypted = +" marks a member that needs a password to decode */
            if (strchr(val, '+'))
                cur.enc = 1;
        } else if (!strcmp(key, "Method")) {
            lstrcpynA(cur.method, val, sizeof(cur.method));
        }
    }
    if (have && cur.name[0])
        add_scan(&cur);
    free(out);

    logmsg("scanned %ls -> %d entries (exit %lu)", path, g_scanCount, ec);
    if (g_scanCount == 0 && ec != 0)
        return -1003;
    return 0;
}

static int load_entries(AmArc *a)
{
    if (a->loaded)
        return a->loadErr;
    a->loaded = 1;
    int r = scan_archive_w(a->wpath, a->hasPwd ? a->pwd : NULL);
    while (r == -1102) {
        a->headerEnc = 1;
        saymsg("load_entries: prompting password (try %d) for %ls", a->pwdTries, a->wpath);
        if (a->pwdTries >= 3 || a->pwdCancelled) {
            a->loadErr = -1103;
            return -1103;
        }
        if (a->pwdTries > 0)
            MessageBoxW(GetActiveWindow(), L"你输入的密码是不正确的.", L"密码", MB_OK | MB_ICONWARNING);
        wchar_t pw[128];
        int got = ask_password_w(GetActiveWindow(), a->wpath, pw, 128);
        saymsg("load_entries: password dialog returned %d", got);
        if (!got) {
            a->pwdCancelled = 1;
            a->loadErr = -1103;
            return -1103;
        }
        lstrcpynW(a->pwd, pw, 128);
        a->hasPwd = 1;
        a->pwdTries++;
        r = scan_archive_w(a->wpath, a->pwd);
    }
    if (r) {
        a->loadErr = r;
        return r;
    }
    if (a->hasPwd && a->pwd[0]) {
        a->pwdVerified = 1;          /* the listing succeeded with this password */
        pwd_cache_put(a->wpath, a->pwd);
    }
    int count = 0;
    for (int i = 0; i < g_scanCount; i++)
        if (!g_scan[i].isdir && g_scan[i].name[0])
            count++;
    a->entries = (unsigned char *)calloc(count ? count : 1, ENTRY_SIZE);
    a->items = (DWORD *)calloc(count ? count : 1, sizeof(DWORD));
    if (!a->entries) {
        a->loadErr = -1004;
        return -1004;
    }
    a->wnames = (wchar_t **)calloc(count ? count : 1, sizeof(wchar_t *));
    a->tpaths = (wchar_t **)calloc(count ? count : 1, sizeof(wchar_t *));
    a->tsizes = (DWORD *)calloc(count ? count : 1, sizeof(DWORD));
    a->tticks = (DWORD *)calloc(count ? count : 1, sizeof(DWORD));
    a->enc = (unsigned char *)calloc(count ? count : 1, 1);
    a->archTag = archive_tag_w(a->wpath);
    a->count = count;
    int idx = 0;
    for (int i = 0; i < g_scanCount; i++) {
        ScanEntry *s = &g_scan[i];
        if (s->isdir || !s->name[0])
            continue;
        unsigned char *e = a->entries + (size_t)idx * ENTRY_SIZE;
        *(DWORD *)(e + 0x00) = 0;
        lstrcpynA((char *)e + 0x04, s->method, 8);
        *(DWORD *)(e + 0x2C) = idx;
        if (a->items) a->items[idx] = s->item;
        *(DWORD *)(e + 0x30) = s->packed;
        *(DWORD *)(e + 0x34) = s->size;
        *(FILETIME *)(e + 0x38) = s->mtime;
        /* ACDSee can only display ANSI, so this copy is lossy for characters
           outside the current code page - the wide name below is the real one */
        w_to_a(s->name, (char *)e + 0x40, 0x100);
        if (a->wnames)
            a->wnames[idx] = wdup(s->name);
        if (a->enc)
            a->enc[idx] = (unsigned char)(s->enc ? 1 : 0);
        idx++;
    }
    logmsg("entries ready: %d files", a->count);
    return 0;
}

/* authoritative wide name for an entry: index first, ANSI copy only as a
   fallback (ACDSee hands back the lossy +0x40 string) */
static wchar_t g_aname[MAX_PATH];

static const wchar_t *entry_name_w(AmArc *a, void *pEntry)
{
    DWORD index = *(DWORD *)((char *)pEntry + 0x2C);
    if (a->wnames && index < a->count && a->wnames[index])
        return a->wnames[index];
    if (index < a->count) {
        const char *n = (const char *)a->entries + (size_t)index * ENTRY_SIZE + 0x40;
        if (n[0]) {
            a_to_w(n, g_aname, MAX_PATH);
            return g_aname;
        }
    }
    a_to_w((const char *)pEntry + 0x40, g_aname, MAX_PATH);
    return g_aname;
}

/* ------------------------------------------------------------------ */
/* staging area for decoded archive members                            */
/* ------------------------------------------------------------------ */
/* ACDSee reserves only 0x28 bytes (39 characters + NUL) for a decoded
   member path at entry+0x148.  Normal viewing is memory-only (see
   run_to_mem_w); only the legacy AMP_FileDecode fallback writes a file.
   Those files live under the Windows temp directory (%TEMP%\ACD), and the
   path handed to the host is the 8.3 shortest form.  Because modern %TEMP%
   is already long, the 39-character field may still be too small; in that
   case the fallback returns -1008 instead of using a private cache root.
   File names are four base-36 characters plus the extension, derived from
   (archive tag, entry index), so a member maps to a stable file and can be
   reused while the archive is open. */

#ifndef TMP_PATH_CHARS
#define TMP_PATH_CHARS 0x27
#endif
typedef struct TempRec {
    wchar_t path[MAX_PATH];
    DWORD size;
    DWORD tick;
    DWORD owner;                    /* archive tag ^ index */
} TempRec;

static TempRec *g_temps;
static int g_tempCount, g_tempCap;
static wchar_t g_stageRoot[MAX_PATH];
static wchar_t g_errPath[MAX_PATH];
static CRITICAL_SECTION g_tempLock;
static LONG g_tempLockInit;
static char g_lastErr[8192];

static void temp_lock(void)
{
    if (InterlockedCompareExchange(&g_tempLockInit, 1, 0) == 0)
        InitializeCriticalSection(&g_tempLock);
    EnterCriticalSection(&g_tempLock);
}

static void temp_unlock(void)
{
    LeaveCriticalSection(&g_tempLock);
}

static int file_size_w(const wchar_t *path, DWORD *out)
{
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fa))
        return 0;
    if (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return 0;
    *out = fa.nFileSizeLow;
    return 1;
}

static void stage_root_w(wchar_t *out)
{
    work_root_w(out);              /* %TEMP%\ACD, Windows temp mechanism */
    lstrcpynW(g_stageRoot, out, MAX_PATH);
}
static DWORD archive_tag_w(const wchar_t *path)
{
    DWORD h = 2166136261u;
    for (const wchar_t *p = path; *p; p++) {
        wchar_t c = *p;
        if (c >= L'A' && c <= L'Z')
            c += 32;
        h ^= (DWORD)(c & 0xFF);
        h *= 16777619u;
    }
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fa)) {
        h ^= fa.nFileSizeLow;
        h *= 16777619u;
        h ^= fa.nFileSizeHigh;
        h *= 16777619u;
        h ^= fa.ftLastWriteTime.dwLowDateTime;
        h *= 16777619u;
        h ^= fa.ftLastWriteTime.dwHighDateTime;
        h *= 16777619u;
    }
    return h ? h : 1;
}

static const wchar_t *g_base36 = L"0123456789abcdefghijklmnopqrstuvwxyz";

/* 8dot3 shortest-path helper: always run GetShortPathNameW, compare the
   result with the original, and keep the shorter one.  On volumes without
   8.3 names it simply returns the original path. */
static void shortest_path_w(const wchar_t *path, wchar_t *out, int cap)
{
    wchar_t sp[MAX_PATH];
    DWORD n = GetShortPathNameW(path, sp, MAX_PATH);
    if (n > 0 && n < MAX_PATH && wcslen(sp) < wcslen(path))
        lstrcpynW(out, sp, cap);
    else
        lstrcpynW(out, path, cap);
}

static void base36_4_w(DWORD v, wchar_t out[5])
{
    for (int i = 3; i >= 0; i--) {
        out[i] = g_base36[v % 36];
        v /= 36;
    }
    out[4] = 0;
}

/* lowercase ASCII extension, at most 5 characters ("webp" fits) */
static void entry_ext_w(const wchar_t *name, wchar_t *ext, int cap)
{
    ext[0] = 0;
    const wchar_t *dot = wcsrchr(name, L'.');
    if (dot && dot[1]) {
        int n = 0;
        for (const wchar_t *p = dot + 1; *p && n < cap - 1; p++) {
            wchar_t c = *p;
            if (c >= L'A' && c <= L'Z')
                c += 32;
            if (!((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9')))
                break;
            ext[n++] = c;
        }
        ext[n] = 0;
    }
    if (!ext[0])
        lstrcpynW(ext, L"tmp", cap);
    if (wcslen(ext) > 5)
        ext[5] = 0;
}

static int temp_index_of(const wchar_t *path)
{
    for (int i = 0; i < g_tempCount; i++)
        if (!_wcsicmp(g_temps[i].path, path))
            return i;
    return -1;
}

static void cache_forget_locked(const wchar_t *path)
{
    int i = temp_index_of(path);
    if (i < 0)
        return;
    memmove(&g_temps[i], &g_temps[i + 1],
            (size_t)(g_tempCount - i - 1) * sizeof(TempRec));
    g_tempCount--;
}

static void cache_add_locked(const wchar_t *path, DWORD size, DWORD owner)
{
    int i = temp_index_of(path);
    if (i >= 0) {
        g_temps[i].size = size;
        g_temps[i].tick = GetTickCount();
        g_temps[i].owner = owner;
        return;
    }
    if (g_tempCount == g_tempCap) {
        int cap = g_tempCap ? g_tempCap * 2 : 32;
        TempRec *p = (TempRec *)realloc(g_temps, (size_t)cap * sizeof(TempRec));
        if (!p)
            return;
        g_temps = p;
        g_tempCap = cap;
    }
    lstrcpynW(g_temps[g_tempCount].path, path, MAX_PATH);
    g_temps[g_tempCount].size = size;
    g_temps[g_tempCount].tick = GetTickCount();
    g_temps[g_tempCount].owner = owner;
    g_tempCount++;
}

/* Keep the staging folder bounded.  Files younger than a minute are never
   touched: the host may be reading them right now, and a failed DeleteFile
   (sharing violation) is simply retried later. */
static void cache_trim_locked(void)
{
    const DWORD minAge = 5000;
    const ULONGLONG budget = 512ULL << 20;
    const int maxFiles = 512;
    DWORD now = GetTickCount();
    ULONGLONG total = 0;
    for (int i = 0; i < g_tempCount; i++)
        total += g_temps[i].size;

    while ((g_tempCount > maxFiles || total > budget)) {
        int oldest = -1;
        DWORD best = 0;
        for (int i = 0; i < g_tempCount; i++) {
            if ((DWORD)(now - g_temps[i].tick) < minAge)
                continue;
            if (oldest < 0 || g_temps[i].tick < best) {
                oldest = i;
                best = g_temps[i].tick;
            }
        }
        if (oldest < 0)
            break;
        if (!DeleteFileW(g_temps[oldest].path)) {
            g_temps[oldest].tick = now;     /* still open: leave it for now */
            break;
        }
        total -= g_temps[oldest].size;
        memmove(&g_temps[oldest], &g_temps[oldest + 1],
                (size_t)(g_tempCount - oldest - 1) * sizeof(TempRec));
        g_tempCount--;
    }
}

/* remove leftovers from crashed sessions (48 hours is plenty of grace) */
static void stage_prune_w(void)
{
    wchar_t root[MAX_PATH], spec[MAX_PATH];
    stage_root_w(root);
    wsprintfW(spec, L"%s\\*", root);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(spec, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER un;
    un.LowPart = now.dwLowDateTime;
    un.HighPart = now.dwHighDateTime;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        if (!_wcsicmp(fd.cFileName, L"AM_7Z.log"))
            continue;
        ULARGE_INTEGER ut;
        ut.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        ut.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        if (un.QuadPart > ut.QuadPart &&
            (un.QuadPart - ut.QuadPart) > 48ULL * 3600 * 10000000ULL) {
            wchar_t p[MAX_PATH];
            wsprintfW(p, L"%s\\%s", root, fd.cFileName);
            DeleteFileW(p);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* Clean only the new Windows-temp cache (%TEMP%\ACD).  Old cache
   directories are removed once by the one-time cleanup script, not on
   every startup.  The log file is kept. */
static void cleanup_cache_w(void)
{
    wchar_t root[MAX_PATH], spec[MAX_PATH];
    work_root_w(root);
    wsprintfW(spec, L"%s\\*", root);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(spec, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        if (!_wcsicmp(fd.cFileName, L"AM_7Z.log"))
            continue;
        wchar_t p[MAX_PATH];
        wsprintfW(p, L"%s\\%s", root, fd.cFileName);
        DeleteFileW(p);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
static void stage_init(void)
{
    wchar_t root[MAX_PATH];
    stage_root_w(root);
    lstrcpynW(g_stageRoot, root, MAX_PATH);
    stage_prune_w();
    if (!g_errPath[0])
        wsprintfW(g_errPath, L"%s\\e%lx.txt", g_stageRoot, GetCurrentProcessId());
}

/* Build a path that fits entry+0x148.  Returns 0 and sets *reused when a
   complete file for this member is already present. */
static int make_temp_path_w(AmArc *a, DWORD idx, const wchar_t *entryName,
                            wchar_t *out, int *reused)
{
    *reused = 0;
    DWORD expected = 0;
    if (a && a->entries && idx < a->count)
        expected = *(DWORD *)(a->entries + (size_t)idx * ENTRY_SIZE + 0x34);

    /* A staged plaintext copy of an encrypted member may only be reused after
       this archive handle has really decrypted something with a password. */
    int needAuth = 0, verified = 1;
    if (a) {
        needAuth = ((a->enc && idx < a->count && a->enc[idx]) || a->headerEnc);
        verified = a->pwdVerified;
    }
    wchar_t shortp[MAX_PATH];

    temp_lock();
    if (a && a->tpaths && a->tpaths[idx]) {
        DWORD sz = 0;
        if (needAuth && !verified) {
            DeleteFileW(a->tpaths[idx]);
            free(a->tpaths[idx]);
            a->tpaths[idx] = NULL;
        } else if (file_size_w(a->tpaths[idx], &sz) && (expected == 0 || sz == expected)) {
            shortest_path_w(a->tpaths[idx], shortp, MAX_PATH);
            if (wcslen(shortp) <= TMP_PATH_CHARS) {
                lstrcpynW(out, shortp, MAX_PATH);
                if (a->tticks)
                    a->tticks[idx] = GetTickCount();
                *reused = 1;
                temp_unlock();
                return 0;
            }
            free(a->tpaths[idx]);
            a->tpaths[idx] = NULL;
        } else {
            free(a->tpaths[idx]);
            a->tpaths[idx] = NULL;
        }
    }
    temp_unlock();

    wchar_t ext[8];
    entry_ext_w(entryName, ext, 8);

    DWORD tag = a ? a->archTag : 1;
    DWORD owner = tag ^ idx;
    DWORD base = tag ^ (idx * 2654435761u);
    if (!base)
        base = 1;

    /* Cache lives under the Windows temp folder:
         %TEMP%\ACD  plus the shortest 8.3 form of that directory.
       Modern %TEMP% is already long, so a compact name is also tried directly
       in %TEMP%; 8dot3 is executed and compared for both roots. */
    /* Only the Windows temp \ACD folder: no fallback to a private root. */
    wchar_t acdRoot[MAX_PATH], acdShort[MAX_PATH];
    stage_root_w(acdRoot);
    shortest_path_w(acdRoot, acdShort, MAX_PATH);

    {
        for (DWORD probe = 0; probe < 4096; probe++) {
            wchar_t code[5];
            wchar_t cand[MAX_PATH];
            DWORD val = base + probe * 2246822519u;
            base36_4_w(val, code);
            wsprintfW(cand, L"%s\\%s.%s", acdShort, code, ext);
            if (lstrlenW(cand) > TMP_PATH_CHARS)
                continue;

            DWORD sz = 0;
            if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) {
                if (needAuth && !verified) {
                    if (!DeleteFileW(cand))
                        continue;
                } else {
                    temp_lock();
                    int ti = temp_index_of(cand);
                    int foreign = (ti >= 0 && g_temps[ti].owner != owner &&
                                   g_temps[ti].size == expected);
                    temp_unlock();
                    if (foreign)
                        continue;
                    if (file_size_w(cand, &sz) && (expected == 0 || sz == expected)) {
                        *reused = 1;
                        goto use;
                    }
                    if (!DeleteFileW(cand))
                        continue;
                }
            }
        use:
            temp_lock();
            if (a && a->tpaths) {
                if (!a->tpaths[idx])
                    a->tpaths[idx] = wdup(cand);
                if (a->tsizes)
                    a->tsizes[idx] = expected;
                if (a->tticks)
                    a->tticks[idx] = GetTickCount();
            }
            temp_unlock();
            lstrcpynW(out, cand, MAX_PATH);
            return 0;
        }
    }
    saymsg("no staging path fits %d chars for %ls", TMP_PATH_CHARS, entryName);
    return -1;
}

/* ---- on-demand single-entry extraction ------------------------------
   Never extract the whole archive: 7z e -so streams exactly one member to
   stdout, which is written straight into the staging file.  Non-image
   members are refused without touching the disk. */

static CRITICAL_SECTION g_extract_lock;
static LONG g_extract_lock_init;

static void extract_lock(void)
{
    if (InterlockedCompareExchange(&g_extract_lock_init, 1, 0) == 0)
        InitializeCriticalSection(&g_extract_lock);
    EnterCriticalSection(&g_extract_lock);
}

static void extract_unlock(void)
{
    LeaveCriticalSection(&g_extract_lock);
}

static void read_text_file_w(const wchar_t *path)
{
    g_lastErr[0] = 0;
    if (!path || !path[0])
        return;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;
    DWORD got = 0;
    ReadFile(h, g_lastErr, sizeof(g_lastErr) - 1, &got, NULL);
    CloseHandle(h);
    g_lastErr[got] = 0;
}

static void read_err_file_w(void)
{
    read_text_file_w(g_errPath);
    if (g_errPath[0])
        DeleteFileW(g_errPath);
}

/* stdout carries the member data, stderr carries diagnostics.  They must not
   share a handle: a warning would otherwise be prepended to the image. */
static int run_to_file_w(const wchar_t *cmdline, const wchar_t *outPath, DWORD *exitcode)
{
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE hOut = CreateFileW(outPath, GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) {
        saymsg("run_to_file: CreateFileW(%ls) failed %lu", outPath, GetLastError());
        return -1;
    }
    HANDLE hErr = CreateFileW(g_errPath, GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hOut;
    si.hStdError = (hErr != INVALID_HANDLE_VALUE) ? hErr : hOut;
    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &sa, OPEN_EXISTING, 0, NULL);
    si.hStdInput = (hNul != INVALID_HANDLE_VALUE) ? hNul : GetStdHandle(STD_INPUT_HANDLE);
    ZeroMemory(&pi, sizeof(pi));

    wchar_t *cmd = wdup(cmdline);
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(cmd);
    CloseHandle(hOut);
    if (hErr != INVALID_HANDLE_VALUE)
        CloseHandle(hErr);
    if (hNul != INVALID_HANDLE_VALUE)
        CloseHandle(hNul);
    if (!ok) {
        saymsg("run_to_file: CreateProcessW failed %lu (command line withheld)", GetLastError());
        DeleteFileW(outPath);
        return -1;
    }
    DWORD wait = WaitForSingleObject(pi.hProcess, 600000);
    DWORD ec = 1;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    read_err_file_w();
    if (exitcode)
        *exitcode = ec;
    if (wait != WAIT_OBJECT_0) {
        saymsg("run_to_file: timeout (command line withheld)");
        return -2;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* ACDSee image formats: 3.x IDP cache at runtime, static fallback     */
/* ------------------------------------------------------------------ */

#define IMG_EXT_MAX          512
#define IMG_EXT_CHARS        16
#define REG_MAX_VALUES       1024
#define REG_MAX_VALUE_BYTES  65536
#define REG_MAX_FORMAT_ROWS  256

#ifndef KEY_WOW64_64KEY
#define KEY_WOW64_64KEY 0x0100
#endif
#ifndef KEY_WOW64_32KEY
#define KEY_WOW64_32KEY 0x0200
#endif
#ifndef PROCESSOR_ARCHITECTURE_ARM64
#define PROCESSOR_ARCHITECTURE_ARM64 12
#endif

static const wchar_t *const k_fallback_image_exts[] = {
    L"jpg", L"jpeg", L"jpe", L"jfif", L"png", L"gif", L"bmp", L"dib",
    L"tif", L"tiff", L"webp", L"psd", L"psb", L"ico", L"cur", L"jp2",
    L"j2k", L"jpx", L"pcx", L"tga", L"dds", L"hdr", L"exr", L"heic",
    L"heif", L"avif", L"wmf", L"emf", L"ras", L"pnm", L"pgm", L"ppm",
    L"exif", L"jng", L"mng", L"svg", L"jxl",
    L"dng", L"cr2", L"cr3", L"crw", L"nef", L"nrw", L"arw", L"sr2",
    L"srf", L"orf", L"raf", L"pef", L"rw2", L"rwl", L"mrw", L"dcr",
    L"kdc", L"x3f", L"erf", L"mef", L"mos", L"3fr", L"iiq", L"fff",
    L"bay", L"raw", NULL
};

static wchar_t g_imgExts[IMG_EXT_MAX][IMG_EXT_CHARS];
static int g_imgExtCount;
static int g_imgExtLoaded;
static int g_imgFilesChecked;
static int g_imgFilesOk;
static CRITICAL_SECTION g_imgExtLock;

static int os_is_64bit(void)
{
    SYSTEM_INFO si;
    ZeroMemory(&si, sizeof(si));
    GetNativeSystemInfo(&si);
    return si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ||
           si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_IA64 ||
           si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64;
}

static int same_dir_w(const wchar_t *a, const wchar_t *b)
{
    if (!a || !*a || !b || !*b)
        return 0;
    wchar_t na[MAX_PATH], nb[MAX_PATH];
    lstrcpynW(na, a, MAX_PATH);
    lstrcpynW(nb, b, MAX_PATH);
    int la = lstrlenW(na), lb = lstrlenW(nb);
    while (la > 1 && (na[la - 1] == L'\\' || na[la - 1] == L'/'))
        na[--la] = 0;
    while (lb > 1 && (nb[lb - 1] == L'\\' || nb[lb - 1] == L'/'))
        nb[--lb] = 0;
    return _wcsicmp(na, nb) == 0;
}

static int plugin_value_base_w(const wchar_t *name, const wchar_t *dir,
                               const wchar_t **baseOut)
{
    if (!name || !dir)
        return 0;
    int dl = lstrlenW(dir);
    while (dl > 1 && (dir[dl - 1] == L'\\' || dir[dl - 1] == L'/'))
        dl--;
    if (dl <= 0 || _wcsnicmp(name, dir, dl) != 0)
        return 0;
    if (name[dl] != L'\\' && name[dl] != L'/')
        return 0;
    const wchar_t *b = name + dl + 1;
    if (!*b)
        return 0;
    for (const wchar_t *p = b; *p; p++)
        if (*p == L'\\' || *p == L'/')
            return 0;
    *baseOut = b;
    return 1;
}

static void img_ext_add_token(const unsigned char *s, int len)
{
    if (len <= 0 || len >= IMG_EXT_CHARS || g_imgExtCount >= IMG_EXT_MAX)
        return;
    wchar_t tmp[IMG_EXT_CHARS];
    for (int i = 0; i < len; i++) {
        unsigned char c = s[i];
        if (c >= 'A' && c <= 'Z')
            c = (unsigned char)(c - 'A' + 'a');
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
            return;
        tmp[i] = (wchar_t)c;
    }
    tmp[len] = 0;
    for (int i = 0; i < g_imgExtCount; i++)
        if (_wcsicmp(g_imgExts[i], tmp) == 0)
            return;
    lstrcpynW(g_imgExts[g_imgExtCount], tmp, IMG_EXT_CHARS);
    g_imgExtCount++;
}

static void img_ext_parse_blob(const BYTE *b, DWORD size)
{
    if (!b || size < 0x54)
        return;
    DWORD count = 0;
    memcpy(&count, b + 0x4A, sizeof(count));
    if (count == 0 || count > REG_MAX_FORMAT_ROWS)
        return;
    DWORD pos = 0x4E;
    for (DWORD r = 0; r < count; r++) {
        if (pos + 2 > size)
            break;
        DWORD reclen = (DWORD)b[pos] | ((DWORD)b[pos + 1] << 8);
        pos += 2;
        if (reclen == 0 || pos + reclen > size)
            break;
        DWORD end = pos + reclen;
        DWORD cur = pos + 0x38;
        while (cur < end) {
            DWORD z = cur;
            while (z < end && b[z] != 0)
                z++;
            if (z == cur)
                break;
            DWORD len = z - cur;
            if (len > 0 && len < IMG_EXT_CHARS)
                img_ext_add_token(b + cur, (int)len);
            cur = z + 1;
        }
        pos += reclen;
    }
}

static int reg_get_sz_w(HKEY root, const wchar_t *subkey, const wchar_t *value,
                        REGSAM sam, wchar_t *out, int cap)
{
    if (!out || cap <= 1)
        return 0;
    out[0] = 0;
    HKEY h = NULL;
    if (RegOpenKeyExW(root, subkey, 0, sam, &h) != ERROR_SUCCESS)
        return 0;
    int ok = 0;
    DWORD type = 0, need = 0;
    if (RegQueryValueExW(h, value, NULL, &type, NULL, &need) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && need > 0 &&
        need < (DWORD)(cap * sizeof(wchar_t))) {
        DWORD got = (DWORD)(cap * sizeof(wchar_t));
        ZeroMemory(out, (size_t)cap * sizeof(wchar_t));
        if (RegQueryValueExW(h, value, NULL, &type, (LPBYTE)out, &got) == ERROR_SUCCESS) {
            out[cap - 1] = 0;
            ok = out[0] != 0;
        }
    }
    RegCloseKey(h);
    return ok;
}

static void load_exts_from_view(REGSAM sam)
{
    wchar_t ver[64], pif[MAX_PATH];
    if (!reg_get_sz_w(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ACD Systems\\ACDSee",
                      NULL, sam, ver, 64))
        return;
    if (ver[0] != L'3' || ver[1] != L'.')
        return;
    if (!reg_get_sz_w(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ACD Systems\\PlugInsV1",
                      L"PIFolder", sam, pif, MAX_PATH))
        return;
    if (!same_dir_w(pif, g_dirW))
        return;

    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\ACD Systems\\PlugInsV1\\InfoCache\\IDP",
                      0, sam, &h) != ERROR_SUCCESS)
        return;

    DWORD cValues = 0, maxName = 0, maxVal = 0;
    LONG st = RegQueryInfoKeyW(h, NULL, NULL, NULL, NULL, NULL, NULL,
                               &cValues, &maxName, &maxVal, NULL, NULL);
    if (st != ERROR_SUCCESS || cValues == 0 || cValues > REG_MAX_VALUES ||
        maxName > 4096 || maxVal > REG_MAX_VALUE_BYTES) {
        RegCloseKey(h);
        return;
    }

    int nameCap = (int)maxName + 4;
    if (nameCap < 512)
        nameCap = 512;
    DWORD dataCap = maxVal + 8;
    if (dataCap < 64)
        dataCap = 64;
    wchar_t *nameBuf = (wchar_t *)malloc((size_t)nameCap * sizeof(wchar_t));
    BYTE *dataBuf = (BYTE *)malloc((size_t)dataCap);
    if (!nameBuf || !dataBuf) {
        free(nameBuf);
        free(dataBuf);
        RegCloseKey(h);
        return;
    }

    for (DWORD i = 0; i < cValues; i++) {
        DWORD nl = (DWORD)nameCap;
        DWORD type = 0, sz = dataCap;
        nameBuf[0] = 0;
        st = RegEnumValueW(h, i, nameBuf, &nl, NULL, &type, dataBuf, &sz);
        if (st != ERROR_SUCCESS || type != REG_BINARY || sz == 0)
            continue;
        const wchar_t *base = NULL;
        if (!plugin_value_base_w(nameBuf, g_dirW, &base))
            continue;
        if (_wcsnicmp(base, L"AM_", 3) == 0)
            continue;
        g_imgFilesChecked++;
        DWORD attr = GetFileAttributesW(nameBuf);
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY))
            continue;
        g_imgFilesOk++;
        img_ext_parse_blob(dataBuf, sz);
    }

    free(nameBuf);
    free(dataBuf);
    RegCloseKey(h);
}

static void img_ext_load_locked(void)
{
    g_imgExtCount = 0;
    g_imgFilesChecked = 0;
    g_imgFilesOk = 0;

    if (os_is_64bit()) {
        load_exts_from_view(KEY_READ | KEY_WOW64_32KEY);
        load_exts_from_view(KEY_READ | KEY_WOW64_64KEY);
    } else {
        load_exts_from_view(KEY_READ);
    }
    if (g_imgExtCount == 0) {
        /* Also covers old systems where the WOW64 flags are unsupported. */
        load_exts_from_view(KEY_READ);
    }

    if (g_imgExtCount == 0) {
        for (int i = 0; k_fallback_image_exts[i]; i++) {
            const wchar_t *s = k_fallback_image_exts[i];
            int len = lstrlenW(s);
            unsigned char tmp[IMG_EXT_CHARS];
            for (int j = 0; j < len && j < IMG_EXT_CHARS - 1; j++)
                tmp[j] = (unsigned char)s[j];
            img_ext_add_token(tmp, len);
        }
        saymsg("image formats: registry unavailable, fallback=%d exts",
               g_imgExtCount);
    } else {
        saymsg("image formats: registry=%d exts (%d files checked, %d exist)",
               g_imgExtCount, g_imgFilesChecked, g_imgFilesOk);
    }
    g_imgExtLoaded = 1;
}

/* extensions ACDSee can actually decode; everything else is skipped unread */
static int is_image_entry_w(const wchar_t *name)
{
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot || !dot[1])
        return 0;
    EnterCriticalSection(&g_imgExtLock);
    if (!g_imgExtLoaded)
        img_ext_load_locked();
    int found = 0;
    for (int i = 0; i < g_imgExtCount; i++) {
        if (_wcsicmp(dot + 1, g_imgExts[i]) == 0) {
            found = 1;
            break;
        }
    }
    LeaveCriticalSection(&g_imgExtLock);
    return found;
}

#include "dll_backend.inc"

static void pwd_arg_w(const wchar_t *pwd, wchar_t *out, int cap)
{
    int n = 0;
    if (cap < 6) {
        out[0] = 0;
        return;
    }
    out[n++] = L'-';
    out[n++] = L'p';
    out[n++] = L'"';
    for (const wchar_t *p = pwd; *p && n < cap - 4; p++) {
        if (*p == L'"') {
            out[n++] = L'\\';
            out[n++] = L'"';
        } else {
            out[n++] = *p;
        }
    }
    out[n++] = L'"';
    out[n] = 0;
}

static int extract_entry_w(AmArc *a, DWORD idx, const wchar_t *entryName, wchar_t *destOut)
{
    if (!is_image_entry_w(entryName)) {
        logmsg("skip non-image entry: %ls", entryName);
        return -1101;
    }
    wchar_t exe[MAX_PATH];
    lstrcpynW(exe, g_dirW, MAX_PATH);
    lstrcatW(exe, L"\\ACD7z.exe");
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES)
        return -1001;

    if (!g_errPath[0])
        stage_init();
    int reused = 0;
    if (make_temp_path_w(a, idx, entryName, destOut, &reused))
        return -1008;
    if (reused) {
        logmsg("reuse staged entry %lu: %ls", idx, destOut);
        return 0;
    }

    int encrypted = ((a->enc && idx < a->count) ? a->enc[idx] : 0) || a->headerEnc;
    DWORD t0 = GetTickCount();
    for (int attempt = 0;; attempt++) {
        wchar_t cmd[2048];
        if (a->hasPwd && a->pwd[0]) {
            wchar_t parg[192];
            pwd_arg_w(a->pwd, parg, 192);
            wsprintfW(cmd, L"\"%s\" e -y -bd -spd -so %s -- \"%s\" \"%s\"",
                      exe, parg, a->wpath, entryName);
        } else {
            wsprintfW(cmd, L"\"%s\" e -y -bd -spd -so -- \"%s\" \"%s\"",
                      exe, a->wpath, entryName);
        }

        extract_lock();
        DWORD ec = 0;
        int rr = run_to_file_w(cmd, destOut, &ec);
        extract_unlock();

        DWORD sz = 0;
        int have = file_size_w(destOut, &sz) && sz > 0;
        int pwdErr = text_needs_password(g_lastErr);
        if (rr >= 0 && ec <= 1 && have && !pwdErr) {
            temp_lock();
            cache_add_locked(destOut, sz, a->archTag ^ idx);
            cache_trim_locked();
            temp_unlock();
            if (a->hasPwd && a->pwd[0]) {
                a->pwdVerified = 1;
                pwd_cache_put(a->wpath, a->pwd);
            }
            /* The host field is 39 chars: compare against the 8.3 short form
               of the just-created file and hand over the shortest path. */
            wchar_t spath[MAX_PATH];
            shortest_path_w(destOut, spath, MAX_PATH);
            if (wcslen(spath) > TMP_PATH_CHARS) {
                DeleteFileW(destOut);
                temp_lock();
                cache_forget_locked(destOut);
                temp_unlock();
                return -1008;
            }
            lstrcpynW(destOut, spath, MAX_PATH);
            logmsg("extract ok idx=%lu %ls (%lu bytes, %lu ms)", idx, entryName, sz,
                   GetTickCount() - t0);
            return 0;
        }

        saymsg("extract failed idx=%lu exit=%lu r=%d have=%d pwdtext=%d enc=%d: %.300s",
               idx, ec, rr, have, pwdErr, encrypted, g_lastErr[0] ? g_lastErr : "(no output)");

        /* Only an actual password failure may open the password box.  A plain
           extraction error (damaged member, unsupported method, path problem)
           must never be presented as "wrong password". */
        if (!pwdErr && !(encrypted && rr >= 0 && ec != 0))
            break;
        if (a->pwdCancelled || a->pwdTries >= 3 || attempt >= 3)
            break;

        if (a->pwdTries > 0)
            MessageBoxW(GetActiveWindow(), L"你输入的密码是不正确的.", L"密码",
                        MB_OK | MB_ICONWARNING);
        wchar_t pw[128];
        if (!ask_password_w(GetActiveWindow(), a->wpath, pw, 128)) {
            a->pwdCancelled = 1;
            break;
        }
        lstrcpynW(a->pwd, pw, 128);
        a->hasPwd = 1;
        a->pwdTries++;
        DeleteFileW(destOut);
    }

    DeleteFileW(destOut);
    if (a->pwdCancelled)
        return -1103;
    return -1005;
}

/* ---------- in-memory decode, no disk staging -----------------------
   ACDSee's streaming path gives us the destination buffer in hostCtx and
   pulls the bytes with FileDecodeStep, so normal viewing does not need a
   file on disk at all.  Decode 7z stdout straight into memory and keep a
   small LRU (128 MB total, 32 MB per entry) for the repeated Start calls
   ACDSee makes for one image.  This avoids an unmanaged cache directory
   entirely; only the rare legacy AMP_FileDecode path still touches disk. */

#define MEM_ENTRY_MAX (32u << 20)
#define MEM_TOTAL_MAX (128u << 20)
#define MEM_STREAM_MAX (1024u << 20)   /* hard cap on actual bytes */

typedef struct MemRec {
    DWORD owner;
    BYTE *data;
    DWORD size;
    DWORD tick;
    int refs;
} MemRec;

static MemRec *g_mem;
static int g_memCount, g_memCap;
static ULONGLONG g_memBytes;
static CRITICAL_SECTION g_memLock;
static LONG g_memLockInit;

static void mem_lock(void)
{
    if (InterlockedCompareExchange(&g_memLockInit, 1, 0) == 0)
        InitializeCriticalSection(&g_memLock);
    EnterCriticalSection(&g_memLock);
}

static void mem_unlock(void)
{
    LeaveCriticalSection(&g_memLock);
}

static MemRec *mem_find_locked(DWORD owner, DWORD size, int needAuth, int verified)
{
    if (needAuth && !verified)
        return NULL;
    for (int i = 0; i < g_memCount; i++) {
        MemRec *r = &g_mem[i];
        if (r->owner != owner)
            continue;
        if (size && r->size != size)
            continue;
        r->refs++;
        r->tick = GetTickCount();
        return r;
    }
    return NULL;
}

static void mem_trim_locked(DWORD incoming)
{
    while (g_memCount > 0 &&
           (g_memBytes + incoming > MEM_TOTAL_MAX || g_memCount >= 64)) {
        int oldest = -1;
        DWORD best = 0;
        for (int i = 0; i < g_memCount; i++) {
            if (g_mem[i].refs > 0)
                continue;
            if (oldest < 0 || g_mem[i].tick < best) {
                oldest = i;
                best = g_mem[i].tick;
            }
        }
        if (oldest < 0)
            break;
        g_memBytes -= g_mem[oldest].size;
        free(g_mem[oldest].data);
        memmove(&g_mem[oldest], &g_mem[oldest + 1],
                (size_t)(g_memCount - oldest - 1) * sizeof(MemRec));
        g_memCount--;
    }
}

static MemRec *mem_add_locked(DWORD owner, BYTE *data, DWORD size)
{
    if (!data || !size || size > MEM_ENTRY_MAX)
        return NULL;
    mem_trim_locked(size);
    if (g_memBytes + size > MEM_TOTAL_MAX || g_memCount >= 64)
        return NULL;                 /* caller keeps ownership */
    if (g_memCount == g_memCap) {
        int cap = g_memCap ? g_memCap * 2 : 16;
        MemRec *p = (MemRec *)realloc(g_mem, (size_t)cap * sizeof(MemRec));
        if (!p)
            return NULL;
        g_mem = p;
        g_memCap = cap;
    }
    MemRec *r = &g_mem[g_memCount++];
    r->owner = owner;
    r->data = data;
    r->size = size;
    r->tick = GetTickCount();
    r->refs = 1;                     /* the new DecState owns one reference */
    g_memBytes += size;
    return r;
}

static void mem_release(MemRec *r)
{
    if (!r)
        return;
    mem_lock();
    if (r->refs > 0)
        r->refs--;
    mem_unlock();
}

/* run 7z with stdout read through a pipe; stderr goes to a short-lived file
   in the system temp folder (the file is deleted before returning) */
static int run_to_mem_w(const wchar_t *cmdline, DWORD expected,
                        BYTE **out, DWORD *outSize, DWORD *exitcode)
{
    *out = NULL;
    *outSize = 0;
    if (exitcode)
        *exitcode = 0;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        saymsg("run_to_mem: CreatePipe failed %lu", GetLastError());
        return -1;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    wchar_t errDir[MAX_PATH], errPath[MAX_PATH];
    work_root_w(errDir);
    if (!GetTempFileNameW(errDir, L"a7e", 0, errPath))
        wsprintfW(errPath, L"%s\\a7e%08lX.tmp", errDir, GetCurrentProcessId());
    HANDLE hErr = CreateFileW(errPath, GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = (hErr != INVALID_HANDLE_VALUE) ? hErr : wr;
    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &sa, OPEN_EXISTING, 0, NULL);
    si.hStdInput = (hNul != INVALID_HANDLE_VALUE) ? hNul : GetStdHandle(STD_INPUT_HANDLE);
    ZeroMemory(&pi, sizeof(pi));

    wchar_t *cmd = wdup(cmdline);
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(cmd);
    CloseHandle(wr);
    if (hErr != INVALID_HANDLE_VALUE)
        CloseHandle(hErr);
    if (hNul != INVALID_HANDLE_VALUE)
        CloseHandle(hNul);
    if (!ok) {
        saymsg("run_to_mem: CreateProcessW failed %lu (command line withheld)", GetLastError());
        CloseHandle(rd);
        DeleteFileW(errPath);
        return -1;
    }

    /* declared size is only a hint; start small and grow by what actually
       arrives, with a hard 1024 MB cap on the real stream */
    (void)expected;
    size_t cap = 0x100000;                 /* 1 MB initial */
    BYTE *buf = (BYTE *)malloc(cap);
    DWORD len = 0;
    int overflow = 0, oom = 0;
    if (!buf) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(rd);
        DeleteFileW(errPath);
        return -1004;
    }
    for (;;) {
        if (len == (DWORD)cap) {
            if (cap >= MEM_STREAM_MAX) {
                BYTE probe;
                DWORD got = 0;
                if (ReadFile(rd, &probe, 1, &got, NULL) && got)
                    overflow = 1;
                break;
            }
            size_t ncap = cap * 2;
            if (ncap > MEM_STREAM_MAX)
                ncap = MEM_STREAM_MAX;
            BYTE *nb = (BYTE *)realloc(buf, ncap);
            if (!nb) {
                oom = 1;
                break;
            }
            buf = nb;
            cap = ncap;
        }
        DWORD want = (DWORD)((cap - len) > 0x10000 ? 0x10000 : (cap - len));
        DWORD got = 0;
        if (!ReadFile(rd, buf + len, want, &got, NULL) || got == 0)
            break;
        len += got;
    }
    CloseHandle(rd);
    if (overflow || oom) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        read_text_file_w(errPath);
        DeleteFileW(errPath);
        free(buf);
        g_lastErr[0] = 0;
        lstrcpyA(g_lastErr, overflow ? "member exceeds the 1024 MB stream limit"
                                     : "out of memory while reading member");
        return overflow ? -1005 : -1004;
    }

    DWORD wait = WaitForSingleObject(pi.hProcess, 600000);
    DWORD ec = 1;
    GetExitCodeProcess(pi.hProcess, &ec);
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    read_text_file_w(errPath);
    DeleteFileW(errPath);
    if (exitcode)
        *exitcode = ec;
    if (wait != WAIT_OBJECT_0) {
        free(buf);
        return -2;
    }
    *out = buf;
    *outSize = len;
    return 0;
}

static int dll_extract_mem_w(AmArc *a, DWORD idx, const wchar_t *entryName,
                                BYTE **out, DWORD *outSize);

static int extract_entry_mem_w(AmArc *a, DWORD idx, const wchar_t *entryName,
                               BYTE **out, DWORD *outSize)
{
    *out = NULL;
    *outSize = 0;
    return dll_extract_mem_w(a, idx, entryName, out, outSize);
    if (!is_image_entry_w(entryName)) {
        logmsg("skip non-image entry: %ls", entryName);
        return -1101;
    }
    wchar_t exe[MAX_PATH];
    lstrcpynW(exe, g_dirW, MAX_PATH);
    lstrcatW(exe, L"\\ACD7z.exe");
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES)
        return -1001;

    DWORD expected = 0;
    if (a->entries && idx < a->count)
        expected = *(DWORD *)(a->entries + (size_t)idx * ENTRY_SIZE + 0x34);
    /* declared size is only a hint: never allocate from it, cap the real stream */

    int encrypted = ((a->enc && idx < a->count) ? a->enc[idx] : 0) || a->headerEnc;
    DWORD t0 = GetTickCount();
    for (int attempt = 0;; attempt++) {
        wchar_t cmd[2048];
        if (a->hasPwd && a->pwd[0]) {
            wchar_t parg[192];
            pwd_arg_w(a->pwd, parg, 192);
            wsprintfW(cmd, L"\"%s\" e -y -bd -spd -so %s -- \"%s\" \"%s\"",
                      exe, parg, a->wpath, entryName);
        } else {
            wsprintfW(cmd, L"\"%s\" e -y -bd -spd -so -- \"%s\" \"%s\"",
                      exe, a->wpath, entryName);
        }

        extract_lock();
        DWORD ec = 0;
        int rr = run_to_mem_w(cmd, expected, out, outSize, &ec);
        extract_unlock();

        int pwdErr = text_needs_password(g_lastErr);
        if (!rr && ec <= 1 && *outSize > 0 && !pwdErr) {
            if (a->hasPwd && a->pwd[0]) {
                a->pwdVerified = 1;
                pwd_cache_put(a->wpath, a->pwd);
            }
            logmsg("extract-mem ok idx=%lu %ls (%lu bytes, %lu ms)", idx, entryName,
                   *outSize, GetTickCount() - t0);
            return 0;
        }

        saymsg("extract-mem failed idx=%lu exit=%lu r=%d pwdtext=%d enc=%d: %.300s",
               idx, ec, rr, pwdErr, encrypted, g_lastErr[0] ? g_lastErr : "(no output)");
        free(*out);
        *out = NULL;
        *outSize = 0;

        /* A plain extraction failure must never be reported as a password
           problem.  Only 7z's own password message, or a member listed as
           encrypted, may open the dialog. */
        if (!pwdErr && !(encrypted && rr >= 0 && ec != 0))
            break;
        if (a->pwdCancelled || a->pwdTries >= 3 || attempt >= 3)
            break;

        if (a->pwdTries > 0)
            MessageBoxW(GetActiveWindow(), L"你输入的密码是不正确的.", L"密码",
                        MB_OK | MB_ICONWARNING);
        wchar_t pw[128];
        if (!ask_password_w(GetActiveWindow(), a->wpath, pw, 128)) {
            a->pwdCancelled = 1;
            break;
        }
        lstrcpynW(a->pwd, pw, 128);
        a->hasPwd = 1;
        a->pwdTries++;
    }
    if (a->pwdCancelled)
        return -1103;
    return -1005;
}

/* is this pointer safe to read at least len bytes from? */
static int is_readable(const void *p, DWORD len)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)))
        return 0;
    if (mbi.State != MEM_COMMIT)
        return 0;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))
        return 0;
    return (DWORD)p + len <= (DWORD)mbi.BaseAddress + mbi.RegionSize;
}

/* quick signature check so the plug-in never claims a file that is not an
   archive; ACDSee may probe archive plug-ins with arbitrary files */
static int looks_like_archive_w(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    unsigned char b[8];
    DWORD got = 0;
    BOOL ok = ReadFile(h, b, sizeof(b), &got, NULL);
    CloseHandle(h);
    if (!ok || got < 4)
        return 0;
    if (b[0] == 'P' && b[1] == 'K' && (b[2] == 3 || b[2] == 5 || b[2] == 7))
        return 1;                                   /* ZIP / ZIP64 / empty */
    if (got >= 7 && b[0] == 'R' && b[1] == 'a' && b[2] == 'r' && b[3] == '!' && b[4] == 0x1A)
        return 1;                                   /* RAR 1.5 - 4.x, RAR5 */
    if (got >= 6 && b[0] == '7' && b[1] == 'z' && b[2] == 0xBC && b[3] == 0xAF)
        return 1;                                   /* 7z */
    return 0;
}

static int pwd_cache_get(const wchar_t *path, wchar_t *out, int cap)
{
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fa))
        return 0;
    for (int i = 0; i < 8; i++) {
        PwdCacheEntry *e = &g_pwdCache[i];
        if (!e->used || _wcsicmp(e->path, path))
            continue;
        if (e->lo != fa.nFileSizeLow || e->hi != fa.nFileSizeHigh ||
            e->ft.dwLowDateTime != fa.ftLastWriteTime.dwLowDateTime ||
            e->ft.dwHighDateTime != fa.ftLastWriteTime.dwHighDateTime)
            continue;
        lstrcpynW(out, e->pwd, cap);
        return 1;
    }
    return 0;
}

static void pwd_cache_put(const wchar_t *path, const wchar_t *pwd)
{
    if (!path || !pwd || !pwd[0])
        return;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fa))
        return;
    int slot = -1;
    for (int i = 0; i < 8; i++) {
        PwdCacheEntry *e = &g_pwdCache[i];
        if (e->used && !_wcsicmp(e->path, path)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < 8; i++) {
            if (!g_pwdCache[i].used) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0)
        slot = g_pwdNext++ % 8;
    PwdCacheEntry *e = &g_pwdCache[slot];
    lstrcpynW(e->path, path, MAX_PATH);
    e->lo = fa.nFileSizeLow;
    e->hi = fa.nFileSizeHigh;
    e->ft = fa.ftLastWriteTime;
    lstrcpynW(e->pwd, pwd, 128);
    e->used = 1;
}

/* ------------------------------------------------------------------ */
/* exported API (stdcall, names as expected by ACDSee)                 */
/* ------------------------------------------------------------------ */
__declspec(dllexport) int __stdcall AMP_Init(void *pHost)
{
    (void)pHost;
    if (g_inited)
        return 0;
    wchar_t mod[MAX_PATH];
    GetModuleFileNameW(g_hinst, mod, MAX_PATH);
    lstrcpynW(g_modW, mod, MAX_PATH);
    wdir_of(mod, g_dirW);
    w_to_a(g_dirW, g_dir, MAX_PATH);
    pick_format();
    build_info();
    InitializeCriticalSection(&g_imgExtLock);
    g_inited = 1;

    ZeroMemory(g_pwdCache, sizeof(g_pwdCache));
    g_pwdNext = 0;
    cleanup_cache_w();
    saymsg("--- AMP_Init: plugin %ls (ext %s), dir %ls", wbase_of(g_modW), g_extUpper, g_dirW);
    return 0;
}

__declspec(dllexport) int __stdcall AMP_GetPlugInInfo(void **ppInfo)
{
    if (!ppInfo)
        return -5;
    if (!g_inited)
        return -10;
    *ppInfo = g_info;
    return 0;
}

__declspec(dllexport) int __stdcall AMP_OpenArchive(void *pOpenInfo, void **phArchive)
{
    if (!g_inited)
        return -10;
    if (!phArchive)
        return -5;
    *phArchive = NULL;
    if (!pOpenInfo)
        return -5;
    const char *path = *(const char **)((char *)pOpenInfo + 4);
    if (!path || !*path)
        return -5;
    wchar_t wpath[MAX_PATH];
    a_to_w(path, wpath, MAX_PATH);          /* ACDSee gives us ANSI: lossy if the
                                               file name is outside the code page */
    if (GetFileAttributesW(wpath) == INVALID_FILE_ATTRIBUTES) {
        saymsg("OpenArchive: file not found: %s", path);
        return -5;
    }
    if (!looks_like_archive_w(wpath)) {
        saymsg("OpenArchive: not a supported archive: %s", path);
        return -5;
    }
    AmArc *a = (AmArc *)calloc(1, sizeof(AmArc));
    if (!a)
        return -1004;
    lstrcpynA(a->path, path, MAX_PATH);
    lstrcpynW(a->wpath, wpath, MAX_PATH);
    a->flags = *(DWORD *)pOpenInfo;
    if (pwd_cache_get(a->wpath, a->pwd, 128)) {
        a->hasPwd = 1;
        a->pwdVerified = 1;
        logmsg("OpenArchive: reusing verified password for %ls", a->wpath);
    }
    *phArchive = a;
    logmsg("OpenArchive ok: %ls", wpath);
    return 0;
}

__declspec(dllexport) int __stdcall AMP_GetArchiveInfo(void *hArchive, void *pInfo)
{
    if (!g_inited)
        return -10;
    AmArc *a = (AmArc *)hArchive;
    if (!a || !pInfo)
        return -5;
    int r = load_entries(a);
    if (r) {
        memset(pInfo, 0, 0xC);
        g_err = r;
        return r;
    }
    memset(pInfo, 0, 0xC);
    *(DWORD *)((char *)pInfo + 4) = a->count;
    *(void **)((char *)pInfo + 8) = a->entries;
    return 0;
}

__declspec(dllexport) int __stdcall AMP_CloseArchive(void *hArchive, void *unused)
{
    (void)unused;
    AmArc *a = (AmArc *)hArchive;
    if (!a)
        return 0;
    /* Only the legacy AMP_FileDecode fallback creates staging files now; the
       normal streaming path is memory-only.  Delete them at close (best
       effort: a file the host still has open simply stays and is purged at
       the next process start). */
    if (a->tpaths) {
        for (DWORD i = 0; i < a->count; i++) {
            if (!a->tpaths[i])
                continue;
            if (DeleteFileW(a->tpaths[i])) {
                temp_lock();
                cache_forget_locked(a->tpaths[i]);
                temp_unlock();
            }
        }
    }
    if (a->tpaths) {
        for (DWORD i = 0; i < a->count; i++)
            free(a->tpaths[i]);
        free(a->tpaths);
    }
    free(a->items);
    free(a->tsizes);
    free(a->tticks);
    free(a->enc);
    /* Staged files are deliberately kept: ACDSee may still be displaying one
       of them after the archive is closed.  stage_init() prunes old leftovers
       and the cache is bounded by cache_trim_locked(). */
    if (a->wnames) {
        for (DWORD i = 0; i < a->count; i++)
            free(a->wnames[i]);
        free(a->wnames);
    }
    if (a->entries)
        free(a->entries);
    SecureZeroMemory(a->pwd, sizeof(a->pwd));
    free(a);
    return 0;
}

/* legacy entry point: ACDSee may still call this for "save as" style flows */
__declspec(dllexport) int __stdcall AMP_FileDecode(void *hArchive, void *pReq, void **ppState)
{
    if (ppState)
        *ppState = NULL;
    if (!g_inited)
        return -10;
    AmArc *a = (AmArc *)hArchive;
    if (!a || !pReq || !is_readable(pReq, 0x170))
        return -5;

    const wchar_t *name = entry_name_w(a, pReq);
    DWORD index = *(DWORD *)((char *)pReq + 0x2C);
    saymsg("FileDecode(h=%p, idx=%lu, name=%ls)", hArchive, index, name);

    /* Original AM_ZIP uses the destination path supplied at request+4; when
       it is a real path, write there and never create a plugin cache file. */
    const char *destA = *(const char **)((char *)pReq + 4);
    if (destA && is_readable(destA, 1) && (strchr(destA, '\\') || strchr(destA, ':'))) {
        wchar_t destW[MAX_PATH];
        a_to_w(destA, destW, MAX_PATH);
        BYTE *data = NULL;
        DWORD size = 0;
        int r = extract_entry_mem_w(a, index, name, &data, &size);
        if (r) {
            saymsg("FileDecode(destination) failed (%d) for %ls", r, name);
            g_err = r;
            return r;
        }
        HANDLE h = CreateFileW(destW, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            free(data);
            return -1007;
        }
        DWORD wrote = 0;
        BOOL ok = WriteFile(h, data, size, &wrote, NULL);
        CloseHandle(h);
        free(data);
        if (!ok || wrote != size) {
            DeleteFileW(destW);
            return -1007;
        }
        if (wcslen(destW) <= TMP_PATH_CHARS)
            w_to_a(destW, (char *)pReq + 0x148, 0x28);
        saymsg("FileDecode: wrote destination %ls", destW);
        return 0;
    }

    /* DLL mode has no ACD7z.exe fallback: without a host destination
       path the 39-character field cannot be satisfied. */
    return -1008;
    wchar_t tmpdest[MAX_PATH];
    int r = extract_entry_w(a, index, name, tmpdest);
    if (r) {
        if (r == -1101)
            logmsg("non-image entry: %ls", name);
        else
            saymsg("FileDecode failed (%d) for %ls", r, name);
        g_err = r;
        return r;
    }
    w_to_a(tmpdest, (char *)pReq + 0x148, 0x28);
    saymsg("FileDecode: staged file %ls", tmpdest);
    return 0;
}

/* ---------- streaming decode (what ACDSee uses for previews) ----------
   Contract recovered from AM_ZIP.apl + a live ACDSee trace:
     Start(hArchive, void **ppState, AMEntry *pEntry, void *hostCtx)  ret 0x10
     Step (state, DWORD *pInfo)                                        ret 8   ; pInfo[1] = bytes done
     Stop (state)                                                      ret 4
   hostCtx+0x08 holds the destination buffer ACDSee allocated for the entry
   (AM_ZIP copies it into its state at +0x17c and decodes block by block). */
typedef struct DecState {
    DWORD magic;
    DWORD size;
    DWORD done;
    BYTE *hostbuf;
    DWORD hostcap;
    DWORD last_err;
    MemRec *rec;                   /* cached memory block, one reference */
    BYTE *owned;                   /* not cached: freed by Stop */
} DecState;
#define DEC_MAGIC 0x374D5341

__declspec(dllexport) int __stdcall AMP_FileDecodeStart(void *hArchive, void **ppState,
                                                        void *pEntry, void *pHostCtx)
{
    if (ppState)
        *ppState = NULL;
    if (!g_inited)
        return -10;
    AmArc *a = (AmArc *)hArchive;
    if (!a || !pEntry || !is_readable(pEntry, 0x170))
        return -5;

    DWORD index = *(DWORD *)((char *)pEntry + 0x2C);
    const wchar_t *name = entry_name_w(a, pEntry);
    if (!name || !name[0])
        return -5;
    DWORD expected = *(DWORD *)((char *)pEntry + 0x34);

    int needAuth = ((a->enc && index < a->count && a->enc[index]) || a->headerEnc);
    MemRec *rec = NULL;
    mem_lock();
    rec = mem_find_locked(a->archTag ^ index, expected, needAuth, a->pwdVerified);
    mem_unlock();

    BYTE *data = NULL;
    BYTE *owned = NULL;
    DWORD size = 0;
    if (rec) {
        data = rec->data;
        size = rec->size;
        logmsg("FileDecodeStart: memory hit idx=%lu (%lu bytes)", index, size);
    } else {
        int r = extract_entry_mem_w(a, index, name, &data, &size);
        if (r) {
            if (r == -1101)
                logmsg("non-image entry: %ls", name);
            else
                saymsg("FileDecodeStart failed (%d) for %ls", r, name);
            g_err = r;
            return r;
        }
        mem_lock();
        rec = mem_add_locked(a->archTag ^ index, data, size);
        mem_unlock();
        if (!rec)
            owned = data;
    }

    DecState *st = (DecState *)calloc(1, sizeof(DecState));
    if (!st) {
        if (rec)
            mem_release(rec);
        else
            free(owned);
        return -1004;
    }
    st->magic = DEC_MAGIC;
    st->size = size;
    st->rec = rec;
    st->owned = owned;

    /* the host context carries the destination buffer */
    if (pHostCtx && is_readable(pHostCtx, 0x20)) {
        DWORD *d = (DWORD *)pHostCtx;
        logmsg("hostCtx: %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX",
               d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
        BYTE *buf = (BYTE *)d[2];
        if (buf && is_readable(buf, 1))
            st->hostbuf = buf;
    }

    /* ACDSee asks the image decoder for metadata before the first Step.  The
       destination buffer must already contain the decoded bytes at that point;
       otherwise IDP_OpenImage receives uninitialized host memory.  Copy the
       whole entry here (it is already in memory) and mark Step complete. */
    if (st->hostbuf && st->size && is_readable(st->hostbuf, st->size)) {
        memcpy(st->hostbuf, data, st->size);
        st->done = st->size;
        st->hostcap = st->size;
    }

    /* No staging file exists: the bytes are delivered through FileDecodeStep.
       Clearing the path keeps a stale name from a previous call from being
       reused by the host. */
    ((char *)pEntry)[0x148] = 0;
    *ppState = st;
    saymsg("FileDecodeStart: idx=%lu size=%lu data=%p hostbuf=%p", index, size,
           (void *)(rec ? rec->data : owned), (void *)st->hostbuf);
    return 0;
}

__declspec(dllexport) int __stdcall AMP_FileDecodeStep(void *state, DWORD *pInfo)
{
    DecState *st = (DecState *)state;
    if (!st || st->magic != DEC_MAGIC)
        return -5;
    if (!st->hostbuf || (!st->rec && !st->owned))
        return -1005;

    const BYTE *data = st->rec ? st->rec->data : st->owned;
    const DWORD chunk = 0x4000;            /* same block size AM_ZIP uses */
    if (st->done < st->size) {
        DWORD want = st->size - st->done;
        if (want > chunk)
            want = chunk;
        if (st->hostcap && want > st->hostcap - st->done)
            want = st->hostcap - st->done;
        if (want) {
            memcpy(st->hostbuf + st->done, data + st->done, want);
            st->done += want;
        }
    }
    if (pInfo && is_readable(pInfo, 8))
        pInfo[1] = st->done;
    return 0;
}

__declspec(dllexport) int __stdcall AMP_FileDecodeStop(void *state)
{
    DecState *st = (DecState *)state;
    if (st && st->magic == DEC_MAGIC) {
        if (st->rec)
            mem_release(st->rec);
        else
            free(st->owned);
        st->magic = 0;
        free(st);
    }
    return 0;
}

/* real signature per AM_ZIP.apl: ret 0xc -> (int code, void *unused, char *buffer) */
__declspec(dllexport) int __stdcall AMP_GetError(int code, void *unused, char *buffer)
{
    (void)unused;
    MEMORY_BASIC_INFORMATION mbi;
    if (!buffer || !VirtualQuery(buffer, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return -5;
    const char *msg;
    switch (code) {
    case -1001: msg = "7z.dll not found next to the plug-in"; break;
    case -1002: msg = "Could not run the 7-Zip backend"; break;
    case -1003: msg = "The archive could not be read"; break;
    case -1004: msg = "Out of memory"; break;
    case -1005: msg = "Extraction failed (damaged, encrypted or unsupported archive)"; break;
    case -1006: msg = "Extracted file not found"; break;
    case -1007: msg = "Could not write the extracted file"; break;
    case -1008: msg = "No temporary path fits the plug-in API limit"; break;
    case -1102: msg = "The archive is encrypted and needs a password"; break;
    case -1103: msg = "No password was supplied, or it was incorrect"; break;
    default:     msg = "Unknown archive plug-in error"; break;
    }
    lstrcpyA(buffer, msg);
    return 0;
}

/* real signature per AM_ZIP.apl: ret 4 -> (void *unused) */
__declspec(dllexport) int __stdcall AMP_ShowPlugInDialog(void *a)
{
    (void)a;
    char text[512];
    wsprintfA(text, "ACDSee 7-Zip archive plug-in (DLL mode)\r\nFormats: ZIP / RAR / 7z\r\nBackend: %s\\7z.dll", g_dir);
    MessageBoxA(NULL, text, "AM_7Z plug-in", MB_OK | MB_ICONINFORMATION);
    return 0;
}

/* real signature per AM_ZIP.apl: ret 0xc -> (void *a, int mode, void *c) */
__declspec(dllexport) int __stdcall AMP_Help(void *a, int mode, void *c)
{
    (void)a; (void)mode; (void)c;
    return AMP_ShowPlugInDialog(a);
}

/* The creation/editing entry points are deliberately NOT exported: ACDSee then
   treats the plug-in as read-only.  (Exporting them with a wrong stdcall frame
   size corrupts the caller's stack - that is what made ACDSee report
   "plug-in has encountered an unrecoverable error".) */

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}
