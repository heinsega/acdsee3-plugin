/* dll_backend.inc - in-process 7z.dll backend for AM_archive_dll.
 *
 * Included by am7z_dll.c after the AMP types/helpers.  It implements the
 * 7-Zip COM interfaces directly, so the plug-in no longer starts ACD7z.exe.
 * Runtime dependency: 7z.dll next to the .apl.
 */
#include <propidl.h>
#include <oleauto.h>

typedef unsigned int UInt32;
typedef int Int32;
typedef unsigned __int64 UInt64;

static const GUID IID_IUnknown_7z =
    {0x00000000,0x0000,0x0000,{0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};
static const GUID IID_IInStream =
    {0x23170F69,0x40C1,0x278A,{0x00,0x00,0x00,0x03,0x00,0x03,0x00,0x00}};
static const GUID IID_ISequentialInStream =
    {0x23170F69,0x40C1,0x278A,{0x00,0x00,0x00,0x03,0x00,0x01,0x00,0x00}};
static const GUID IID_IOutStream =
    {0x23170F69,0x40C1,0x278A,{0x00,0x00,0x00,0x03,0x00,0x04,0x00,0x00}};
static const GUID IID_ISequentialOutStream =
    {0x23170F69,0x40C1,0x278A,{0x00,0x00,0x00,0x03,0x00,0x02,0x00,0x00}};
static const GUID IID_IInArchive =
    {0x23170F69,0x40C1,0x278A,{0x00,0x00,0x00,0x06,0x00,0x60,0x00,0x00}};
static const GUID IID_IArchiveOpenCallback =
    {0x23170F69,0x40C1,0x278A,{0x00,0x00,0x00,0x06,0x00,0x10,0x00,0x00}};
static const GUID IID_IArchiveExtractCallback =
    {0x23170F69,0x40C1,0x278A,{0x00,0x00,0x00,0x06,0x00,0x20,0x00,0x00}};
static const GUID IID_IProgress =
    {0x23170F69,0x40C1,0x278A,{0x00,0x00,0x00,0x00,0x00,0x05,0x00,0x00}};
static const GUID IID_ICryptoGetTextPassword =
    {0x23170F69,0x40C1,0x278A,{0x00,0x00,0x00,0x05,0x00,0x10,0x00,0x00}};
static const GUID IID_ICryptoGetTextPassword2 =
    {0x23170F69,0x40C1,0x278A,{0x00,0x00,0x00,0x05,0x00,0x11,0x00,0x00}};

typedef struct IInStreamVT IInStreamVT;
typedef struct IOutStreamVT IOutStreamVT;
typedef struct IInArchiveVT IInArchiveVT;
typedef struct IArchiveOpenCallbackVT IArchiveOpenCallbackVT;
typedef struct IArchiveExtractCallbackVT IArchiveExtractCallbackVT;
typedef struct ICryptoGetTextPasswordVT ICryptoGetTextPasswordVT;
typedef struct ICryptoGetTextPassword2VT ICryptoGetTextPassword2VT;

typedef struct IInStream { IInStreamVT *lpVtbl; } IInStream;
typedef struct IOutStream { IOutStreamVT *lpVtbl; } IOutStream;
typedef struct IInArchive { IInArchiveVT *lpVtbl; } IInArchive;
typedef struct IArchiveOpenCallback { IArchiveOpenCallbackVT *lpVtbl; } IArchiveOpenCallback;
typedef struct IArchiveExtractCallback { IArchiveExtractCallbackVT *lpVtbl; } IArchiveExtractCallback;
typedef struct ICryptoGetTextPassword { ICryptoGetTextPasswordVT *lpVtbl; } ICryptoGetTextPassword;
typedef struct ICryptoGetTextPassword2 { ICryptoGetTextPassword2VT *lpVtbl; } ICryptoGetTextPassword2;

struct IInStreamVT {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IInStream *, const GUID *, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(IInStream *);
    ULONG (STDMETHODCALLTYPE *Release)(IInStream *);
    HRESULT (STDMETHODCALLTYPE *Read)(IInStream *, void *, UInt32, UInt32 *);
    HRESULT (STDMETHODCALLTYPE *Seek)(IInStream *, __int64, UInt32, UInt64 *);
};
struct IOutStreamVT {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IOutStream *, const GUID *, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(IOutStream *);
    ULONG (STDMETHODCALLTYPE *Release)(IOutStream *);
    HRESULT (STDMETHODCALLTYPE *Write)(IOutStream *, const void *, UInt32, UInt32 *);
    HRESULT (STDMETHODCALLTYPE *Seek)(IOutStream *, __int64, UInt32, UInt64 *);
    HRESULT (STDMETHODCALLTYPE *SetSize)(IOutStream *, UInt64);
};
struct IInArchiveVT {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IInArchive *, const GUID *, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(IInArchive *);
    ULONG (STDMETHODCALLTYPE *Release)(IInArchive *);
    HRESULT (STDMETHODCALLTYPE *Open)(IInArchive *, IInStream *, const UInt64 *, IArchiveOpenCallback *);
    HRESULT (STDMETHODCALLTYPE *Close)(IInArchive *);
    HRESULT (STDMETHODCALLTYPE *GetNumberOfItems)(IInArchive *, UInt32 *);
    HRESULT (STDMETHODCALLTYPE *GetProperty)(IInArchive *, UInt32, PROPID, PROPVARIANT *);
    HRESULT (STDMETHODCALLTYPE *Extract)(IInArchive *, const UInt32 *, UInt32, Int32,
                                         IArchiveExtractCallback *);
    HRESULT (STDMETHODCALLTYPE *GetArchiveProperty)(IInArchive *, PROPID, PROPVARIANT *);
    HRESULT (STDMETHODCALLTYPE *GetNumberOfProperties)(IInArchive *, UInt32 *);
    HRESULT (STDMETHODCALLTYPE *GetPropertyInfo)(IInArchive *, UInt32, BSTR *, PROPID *, VARTYPE *);
    HRESULT (STDMETHODCALLTYPE *GetNumberOfArchiveProperties)(IInArchive *, UInt32 *);
    HRESULT (STDMETHODCALLTYPE *GetArchivePropertyInfo)(IInArchive *, UInt32, BSTR *, PROPID *, VARTYPE *);
};
struct IArchiveOpenCallbackVT {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IArchiveOpenCallback *, const GUID *, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(IArchiveOpenCallback *);
    ULONG (STDMETHODCALLTYPE *Release)(IArchiveOpenCallback *);
    HRESULT (STDMETHODCALLTYPE *SetTotal)(IArchiveOpenCallback *, const UInt64 *, const UInt64 *);
    HRESULT (STDMETHODCALLTYPE *SetCompleted)(IArchiveOpenCallback *, const UInt64 *, const UInt64 *);
};
struct IArchiveExtractCallbackVT {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IArchiveExtractCallback *, const GUID *, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(IArchiveExtractCallback *);
    ULONG (STDMETHODCALLTYPE *Release)(IArchiveExtractCallback *);
    HRESULT (STDMETHODCALLTYPE *SetTotal)(IArchiveExtractCallback *, UInt64);
    HRESULT (STDMETHODCALLTYPE *SetCompleted)(IArchiveExtractCallback *, const UInt64 *);
    HRESULT (STDMETHODCALLTYPE *GetStream)(IArchiveExtractCallback *, UInt32, void **, Int32);
    HRESULT (STDMETHODCALLTYPE *PrepareOperation)(IArchiveExtractCallback *, Int32);
    HRESULT (STDMETHODCALLTYPE *SetOperationResult)(IArchiveExtractCallback *, Int32);
};
struct ICryptoGetTextPasswordVT {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(ICryptoGetTextPassword *, const GUID *, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(ICryptoGetTextPassword *);
    ULONG (STDMETHODCALLTYPE *Release)(ICryptoGetTextPassword *);
    HRESULT (STDMETHODCALLTYPE *CryptoGetTextPassword)(ICryptoGetTextPassword *, BSTR *);
};
struct ICryptoGetTextPassword2VT {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(ICryptoGetTextPassword2 *, const GUID *, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(ICryptoGetTextPassword2 *);
    ULONG (STDMETHODCALLTYPE *Release)(ICryptoGetTextPassword2 *);
    HRESULT (STDMETHODCALLTYPE *CryptoGetTextPassword2)(ICryptoGetTextPassword2 *, Int32 *, BSTR *);
};

static int dll_guid_eq(const GUID *a, const GUID *b)
{
    return a && b && memcmp(a, b, sizeof(GUID)) == 0;
}

/* ---------------- file input stream ---------------- */
typedef struct DllFileStream {
    IInStreamVT *lpVtbl;
    LONG ref;
    HANDLE h;
    UInt64 pos;
} DllFileStream;

static HRESULT STDMETHODCALLTYPE dfs_qi(IInStream *self, const GUID *iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!iid) return E_POINTER;
    if (dll_guid_eq(iid, &IID_IUnknown_7z) || dll_guid_eq(iid, &IID_IInStream) ||
        dll_guid_eq(iid, &IID_ISequentialInStream)) {
        *out = self;
        self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE dfs_add(IInStream *self)
{
    return (ULONG)InterlockedIncrement(&((DllFileStream *)self)->ref);
}
static ULONG STDMETHODCALLTYPE dfs_rel(IInStream *self)
{
    DllFileStream *s = (DllFileStream *)self;
    LONG r = InterlockedDecrement(&s->ref);
    if (r == 0) {
        if (s->h && s->h != INVALID_HANDLE_VALUE) CloseHandle(s->h);
        free(s);
    }
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE dfs_read(IInStream *self, void *data, UInt32 size, UInt32 *processed)
{
    DllFileStream *s = (DllFileStream *)self;
    DWORD got = 0;
    if (!processed) return E_POINTER;
    *processed = 0;
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)s->pos;
    if (!SetFilePointerEx(s->h, li, NULL, FILE_BEGIN))
        return HRESULT_FROM_WIN32(GetLastError());
    if (size && !ReadFile(s->h, data, size, &got, NULL))
        return HRESULT_FROM_WIN32(GetLastError());
    s->pos += got;
    *processed = got;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE dfs_seek(IInStream *self, __int64 off, UInt32 origin, UInt64 *newPos)
{
    DllFileStream *s = (DllFileStream *)self;
    LONGLONG np;
    if (origin == FILE_BEGIN) np = off;
    else if (origin == FILE_CURRENT) np = (LONGLONG)s->pos + off;
    else if (origin == FILE_END) {
        LARGE_INTEGER sz;
        if (!GetFileSizeEx(s->h, &sz)) return HRESULT_FROM_WIN32(GetLastError());
        np = sz.QuadPart + off;
    } else return E_INVALIDARG;
    if (np < 0) return E_INVALIDARG;
    s->pos = (UInt64)np;
    if (newPos) *newPos = s->pos;
    return S_OK;
}
static IInStreamVT g_dfs_vt = { dfs_qi, dfs_add, dfs_rel, dfs_read, dfs_seek };

static IInStream *dll_file_stream(const wchar_t *path)
{
    DllFileStream *s = (DllFileStream *)calloc(1, sizeof(DllFileStream));
    if (!s) return NULL;
    s->lpVtbl = &g_dfs_vt;
    s->ref = 1;
    s->h = CreateFileW(path, GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (s->h == INVALID_HANDLE_VALUE) { free(s); return NULL; }
    return (IInStream *)s;
}

/* ---------------- memory output stream ---------------- */
typedef struct DllMemStream {
    IOutStreamVT *lpVtbl;
    LONG ref;
    BYTE *data;
    UInt64 size, cap, pos;
} DllMemStream;

static HRESULT STDMETHODCALLTYPE dms_qi(IOutStream *self, const GUID *iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!iid) return E_POINTER;
    if (dll_guid_eq(iid, &IID_IUnknown_7z) || dll_guid_eq(iid, &IID_IOutStream) ||
        dll_guid_eq(iid, &IID_ISequentialOutStream)) {
        *out = self;
        self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE dms_add(IOutStream *self)
{
    return (ULONG)InterlockedIncrement(&((DllMemStream *)self)->ref);
}
static ULONG STDMETHODCALLTYPE dms_rel(IOutStream *self)
{
    DllMemStream *s = (DllMemStream *)self;
    LONG r = InterlockedDecrement(&s->ref);
    if (r == 0) { free(s->data); free(s); }
    return (ULONG)r;
}
static int dms_reserve(DllMemStream *s, UInt64 need)
{
    if (need <= s->cap) return 1;
    if (need > (1024u << 20)) return 0;
    UInt64 nc = s->cap ? s->cap : (1u << 20);
    while (nc < need) nc *= 2;
    if (nc > (1024u << 20)) nc = (1024u << 20);
    BYTE *p = (BYTE *)realloc(s->data, (size_t)nc);
    if (!p) return 0;
    s->data = p;
    s->cap = nc;
    return 1;
}
static HRESULT STDMETHODCALLTYPE dms_write(IOutStream *self, const void *data, UInt32 size, UInt32 *processed)
{
    DllMemStream *s = (DllMemStream *)self;
    if (!processed) return E_POINTER;
    *processed = 0;
    if (size == 0) return S_OK;
    if (!dms_reserve(s, s->pos + size)) return E_OUTOFMEMORY;
    memcpy(s->data + s->pos, data, size);
    s->pos += size;
    if (s->pos > s->size) s->size = s->pos;
    *processed = size;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE dms_seek(IOutStream *self, __int64 off, UInt32 origin, UInt64 *newPos)
{
    DllMemStream *s = (DllMemStream *)self;
    LONGLONG np;
    if (origin == FILE_BEGIN) np = off;
    else if (origin == FILE_CURRENT) np = (LONGLONG)s->pos + off;
    else if (origin == FILE_END) np = (LONGLONG)s->size + off;
    else return E_INVALIDARG;
    if (np < 0) return E_INVALIDARG;
    s->pos = (UInt64)np;
    if (newPos) *newPos = s->pos;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE dms_setsize(IOutStream *self, UInt64 newSize)
{
    DllMemStream *s = (DllMemStream *)self;
    if (newSize > (1024u << 20)) return E_OUTOFMEMORY;
    if (!dms_reserve(s, newSize)) return E_OUTOFMEMORY;
    if (newSize > s->size) memset(s->data + s->size, 0, (size_t)(newSize - s->size));
    s->size = newSize;
    if (s->pos > s->size) s->pos = s->size;
    return S_OK;
}
static IOutStreamVT g_dms_vt = { dms_qi, dms_add, dms_rel, dms_write, dms_seek, dms_setsize };

static DllMemStream *dll_mem_new(void)
{
    DllMemStream *s = (DllMemStream *)calloc(1, sizeof(DllMemStream));
    if (!s) return NULL;
    s->lpVtbl = &g_dms_vt;
    s->ref = 1;
    return s;
}

/* ---------------- shared password interfaces ---------------- */
typedef struct DllCrypto DllCrypto;
typedef struct DllCrypto1 { ICryptoGetTextPasswordVT *lpVtbl; DllCrypto *owner; } DllCrypto1;
typedef struct DllCrypto2 { ICryptoGetTextPassword2VT *lpVtbl; DllCrypto *owner; } DllCrypto2;
struct DllCrypto {
    const wchar_t *pwd;
    DllCrypto1 i1;
    DllCrypto2 i2;
};

static HRESULT STDMETHODCALLTYPE dll_crypto_qi(ICryptoGetTextPassword *self, const GUID *iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!iid) return E_POINTER;
    if (dll_guid_eq(iid, &IID_IUnknown_7z) || dll_guid_eq(iid, &IID_ICryptoGetTextPassword)) {
        *out = self;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE dll_crypto_add(ICryptoGetTextPassword *self) { (void)self; return 1; }
static ULONG STDMETHODCALLTYPE dll_crypto_rel(ICryptoGetTextPassword *self) { (void)self; return 0; }
static HRESULT STDMETHODCALLTYPE dll_crypto_get(ICryptoGetTextPassword *self, BSTR *password)
{
    DllCrypto1 *i = (DllCrypto1 *)self;
    DllCrypto *c = i->owner;
    if (!password) return E_POINTER;
    *password = NULL;
    if (!c->pwd || !c->pwd[0]) return E_FAIL;
    *password = SysAllocString(c->pwd);
    return *password ? S_OK : E_OUTOFMEMORY;
}
static ICryptoGetTextPasswordVT g_dll_crypto_vt =
    { dll_crypto_qi, dll_crypto_add, dll_crypto_rel, dll_crypto_get };

static HRESULT STDMETHODCALLTYPE dll_crypto2_qi(ICryptoGetTextPassword2 *self, const GUID *iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!iid) return E_POINTER;
    if (dll_guid_eq(iid, &IID_IUnknown_7z) || dll_guid_eq(iid, &IID_ICryptoGetTextPassword2)) {
        *out = self;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE dll_crypto2_add(ICryptoGetTextPassword2 *self) { (void)self; return 1; }
static ULONG STDMETHODCALLTYPE dll_crypto2_rel(ICryptoGetTextPassword2 *self) { (void)self; return 0; }
static HRESULT STDMETHODCALLTYPE dll_crypto2_get(ICryptoGetTextPassword2 *self,
                                                 Int32 *defined, BSTR *password)
{
    DllCrypto2 *i = (DllCrypto2 *)self;
    DllCrypto *c = i->owner;
    if (!defined || !password) return E_POINTER;
    *password = NULL;
    if (!c->pwd || !c->pwd[0]) {
        *defined = 0;
        return S_OK;
    }
    *defined = 1;
    *password = SysAllocString(c->pwd);
    return *password ? S_OK : E_OUTOFMEMORY;
}
static ICryptoGetTextPassword2VT g_dll_crypto2_vt =
    { dll_crypto2_qi, dll_crypto2_add, dll_crypto2_rel, dll_crypto2_get };

/* ---------------- open callback ---------------- */
typedef struct DllOpenCB {
    IArchiveOpenCallbackVT *lpVtbl;
    LONG ref;
    DllCrypto crypto;
} DllOpenCB;

static HRESULT STDMETHODCALLTYPE docb_qi(IArchiveOpenCallback *self, const GUID *iid, void **out)
{
    DllOpenCB *cb = (DllOpenCB *)self;
    if (!out) return E_POINTER;
    *out = NULL;
    if (!iid) return E_POINTER;
    if (dll_guid_eq(iid, &IID_IUnknown_7z) || dll_guid_eq(iid, &IID_IArchiveOpenCallback)) {
        *out = self;
        return S_OK;
    }
    if (dll_guid_eq(iid, &IID_ICryptoGetTextPassword)) {
        *out = &cb->crypto.i1;
        return S_OK;
    }
    if (dll_guid_eq(iid, &IID_ICryptoGetTextPassword2)) {
        *out = &cb->crypto.i2;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE docb_add(IArchiveOpenCallback *self)
{
    return (ULONG)InterlockedIncrement(&((DllOpenCB *)self)->ref);
}
static ULONG STDMETHODCALLTYPE docb_rel(IArchiveOpenCallback *self)
{
    DllOpenCB *cb = (DllOpenCB *)self;
    LONG r = InterlockedDecrement(&cb->ref);
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE docb_total(IArchiveOpenCallback *self, const UInt64 *f, const UInt64 *b)
{
    (void)self; (void)f; (void)b; return S_OK;
}
static HRESULT STDMETHODCALLTYPE docb_complete(IArchiveOpenCallback *self, const UInt64 *f, const UInt64 *b)
{
    (void)self; (void)f; (void)b; return S_OK;
}
static IArchiveOpenCallbackVT g_docb_vt =
    { docb_qi, docb_add, docb_rel, docb_total, docb_complete };

/* ---------------- extract callback ---------------- */
typedef struct DllExtractCB {
    IArchiveExtractCallbackVT *lpVtbl;
    LONG ref;
    DllCrypto crypto;
    UInt32 target;
    DllMemStream *out;
    Int32 result;
} DllExtractCB;

static HRESULT STDMETHODCALLTYPE decb_qi(IArchiveExtractCallback *self, const GUID *iid, void **out)
{
    DllExtractCB *cb = (DllExtractCB *)self;
    if (!out) return E_POINTER;
    *out = NULL;
    if (!iid) return E_POINTER;
    if (dll_guid_eq(iid, &IID_IUnknown_7z) || dll_guid_eq(iid, &IID_IArchiveExtractCallback) ||
        dll_guid_eq(iid, &IID_IProgress)) {
        *out = self;
        return S_OK;
    }
    if (dll_guid_eq(iid, &IID_ICryptoGetTextPassword)) {
        *out = &cb->crypto.i1;
        return S_OK;
    }
    if (dll_guid_eq(iid, &IID_ICryptoGetTextPassword2)) {
        *out = &cb->crypto.i2;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE decb_add(IArchiveExtractCallback *self)
{
    return (ULONG)InterlockedIncrement(&((DllExtractCB *)self)->ref);
}
static ULONG STDMETHODCALLTYPE decb_rel(IArchiveExtractCallback *self)
{
    DllExtractCB *cb = (DllExtractCB *)self;
    LONG r = InterlockedDecrement(&cb->ref);
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE decb_total(IArchiveExtractCallback *self, UInt64 total)
{
    (void)self; (void)total; return S_OK;
}
static HRESULT STDMETHODCALLTYPE decb_completed(IArchiveExtractCallback *self, const UInt64 *v)
{
    (void)self; (void)v; return S_OK;
}
static HRESULT STDMETHODCALLTYPE decb_getstream(IArchiveExtractCallback *self, UInt32 index,
                                                void **outStream, Int32 ask)
{
    DllExtractCB *cb = (DllExtractCB *)self;
    if (!outStream) return E_POINTER;
    *outStream = NULL;
    if (ask != 0 || index != cb->target) return S_OK;
    DllMemStream *m = dll_mem_new();
    if (!m) return E_OUTOFMEMORY;
    if (cb->out) cb->out->lpVtbl->Release((IOutStream *)cb->out);
    cb->out = m;
    m->lpVtbl->AddRef((IOutStream *)m);
    *outStream = m;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE decb_prepare(IArchiveExtractCallback *self, Int32 ask)
{
    (void)self; (void)ask; return S_OK;
}
static HRESULT STDMETHODCALLTYPE decb_result(IArchiveExtractCallback *self, Int32 op)
{
    ((DllExtractCB *)self)->result = op;
    return S_OK;
}
static IArchiveExtractCallbackVT g_decb_vt = {
    decb_qi, decb_add, decb_rel, decb_total, decb_completed, decb_getstream, decb_prepare, decb_result
};

/* ---------------- 7z.dll loading / format selection ---------------- */
typedef HRESULT (WINAPI *PFN_GetNumberOfFormats)(UInt32 *);
typedef HRESULT (WINAPI *PFN_GetHandlerProperty2)(UInt32, PROPID, PROPVARIANT *);
typedef HRESULT (WINAPI *PFN_CreateObject)(const GUID *, const GUID *, void **);

static HMODULE g_7zlib;
static PFN_CreateObject g_7zCreate;
static GUID g_7zClsids[2];
static int g_7zClsidCount;

static int dll_prop_u64(const PROPVARIANT *v, UInt64 *out)
{
    *out = 0;
    switch (v->vt) {
    case VT_UI1: *out = v->bVal; return 1;
    case VT_UI2: *out = v->uiVal; return 1;
    case VT_UI4: *out = v->ulVal; return 1;
    case VT_UI8: *out = v->uhVal.QuadPart; return 1;
    case VT_I1: *out = (UInt64)v->cVal; return 1;
    case VT_I2: *out = (UInt64)v->iVal; return 1;
    case VT_I4: *out = (UInt64)v->lVal; return 1;
    case VT_I8: *out = (UInt64)v->hVal.QuadPart; return 1;
    default: return 0;
    }
}

static int dll_load_7z(void)
{
    if (g_7zlib && g_7zClsidCount)
        return 1;
    wchar_t path[MAX_PATH];
    lstrcpynW(path, g_dirW, MAX_PATH);
    lstrcatW(path, L"\\7z.dll");
    g_7zlib = LoadLibraryW(path);
    if (!g_7zlib) {
        saymsg("7z.dll missing: %ls", path);
        return 0;
    }
    PFN_GetNumberOfFormats num = (PFN_GetNumberOfFormats)GetProcAddress(g_7zlib, "GetNumberOfFormats");
    PFN_GetHandlerProperty2 prop = (PFN_GetHandlerProperty2)GetProcAddress(g_7zlib, "GetHandlerProperty2");
    g_7zCreate = (PFN_CreateObject)GetProcAddress(g_7zlib, "CreateObject");
    if (!num || !prop || !g_7zCreate) {
        saymsg("7z.dll missing COM exports");
        return 0;
    }
    UInt32 nf = 0;
    if (FAILED(num(&nf))) return 0;
    for (UInt32 i = 0; i < nf; i++) {
        PROPVARIANT name, cls;
        PropVariantInit(&name);
        PropVariantInit(&cls);
        if (SUCCEEDED(prop(i, 0, &name)) && name.vt == VT_BSTR &&
            SUCCEEDED(prop(i, 1, &cls)) && cls.vt == VT_BSTR &&
            SysStringByteLen(cls.bstrVal) >= sizeof(GUID)) {
            int match = 0;
            if (!lstrcmpiA(g_extLower, "7z"))
                match = !_wcsicmp(name.bstrVal, L"7z");
            else if (!lstrcmpiA(g_extLower, "zip"))
                match = !_wcsicmp(name.bstrVal, L"zip");
            else if (!lstrcmpiA(g_extLower, "rar"))
                match = (!_wcsicmp(name.bstrVal, L"Rar") ||
                         !_wcsicmp(name.bstrVal, L"Rar5"));
            if (match && g_7zClsidCount < 2) {
                memcpy(&g_7zClsids[g_7zClsidCount], cls.bstrVal, sizeof(GUID));
                g_7zClsidCount++;
            }
        }
        VariantClear((VARIANTARG *)&name);
        VariantClear((VARIANTARG *)&cls);
    }
    if (!g_7zClsidCount) {
        saymsg("7z.dll: no handler for %s", g_extLower);
        return 0;
    }
    return 1;
}

static int dll_open_archive(const wchar_t *path, const wchar_t *pwd,
                            IInArchive **outArc, IInStream **outFs)
{
    *outArc = NULL;
    *outFs = NULL;
    if (!dll_load_7z())
        return -1001;
    for (int c = 0; c < g_7zClsidCount; c++) {
        IInArchive *arc = NULL;
        HRESULT hr = g_7zCreate(&g_7zClsids[c], &IID_IInArchive, (void **)&arc);
        if (FAILED(hr) || !arc)
            continue;
        IInStream *fs = dll_file_stream(path);
        if (!fs) {
            arc->lpVtbl->Release(arc);
            continue;
        }
        DllOpenCB cb;
        ZeroMemory(&cb, sizeof(cb));
        cb.lpVtbl = &g_docb_vt;
        cb.ref = 1;
        cb.crypto.pwd = (pwd && pwd[0]) ? pwd : NULL;
        cb.crypto.i1.lpVtbl = &g_dll_crypto_vt;
        cb.crypto.i1.owner = &cb.crypto;
        cb.crypto.i2.lpVtbl = &g_dll_crypto2_vt;
        cb.crypto.i2.owner = &cb.crypto;
        hr = arc->lpVtbl->Open(arc, fs, NULL, (IArchiveOpenCallback *)&cb);
        if (hr == S_OK) {
            *outArc = arc;
            *outFs = fs;
            return 0;
        }
        arc->lpVtbl->Release(arc);
        fs->lpVtbl->Release(fs);
    }
    return (pwd && pwd[0]) ? -1103 : -1102;
}

static void dll_close_archive(IInArchive *arc, IInStream *fs)
{
    if (arc) {
        arc->lpVtbl->Close(arc);
        arc->lpVtbl->Release(arc);
    }
    if (fs)
        fs->lpVtbl->Release(fs);
}

/* ---------------- scan ---------------- */
static int dll_scan_archive_w(const wchar_t *path, const wchar_t *pwd)
{
    IInArchive *arc = NULL;
    IInStream *fs = NULL;
    int r = dll_open_archive(path, pwd, &arc, &fs);
    if (r)
        return r;
    UInt32 count = 0;
    if (FAILED(arc->lpVtbl->GetNumberOfItems(arc, &count))) {
        dll_close_archive(arc, fs);
        return -1003;
    }
    g_scanCount = 0;
    for (UInt32 i = 0; i < count; i++) {
        ScanEntry cur;
        ZeroMemory(&cur, sizeof(cur));
        cur.item = i;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, 3, &pv)) && pv.vt == VT_BSTR) {
            lstrcpynW(cur.name, pv.bstrVal, 0x100);
        }
        VariantClear((VARIANTARG *)&pv);
        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, 7, &pv))) {
            UInt64 v = 0; dll_prop_u64(&pv, &v);
            cur.size = (v > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (DWORD)v;
        }
        VariantClear((VARIANTARG *)&pv);
        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, 8, &pv))) {
            UInt64 v = 0; dll_prop_u64(&pv, &v);
            cur.packed = (v > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (DWORD)v;
        }
        VariantClear((VARIANTARG *)&pv);
        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, 11, &pv)) && pv.vt == VT_FILETIME) {
            cur.mtime = pv.filetime;
        }
        VariantClear((VARIANTARG *)&pv);
        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, 6, &pv)) && pv.vt == VT_BOOL)
            cur.isdir = pv.boolVal ? 1 : 0;
        VariantClear((VARIANTARG *)&pv);
        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, 15, &pv)) && pv.vt == VT_BOOL)
            cur.enc = pv.boolVal ? 1 : 0;
        VariantClear((VARIANTARG *)&pv);
        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, 22, &pv)) && pv.vt == VT_BSTR)
            w_to_a(pv.bstrVal, cur.method, sizeof(cur.method));
        VariantClear((VARIANTARG *)&pv);
        if (cur.name[0])
            add_scan(&cur);
    }
    dll_close_archive(arc, fs);
    return 0;
}

/* ---------------- extract one item ---------------- */
static int dll_extract_once(AmArc *a, UInt32 item, const wchar_t *pwd,
                            BYTE **out, DWORD *outSize)
{
    IInArchive *arc = NULL;
    IInStream *fs = NULL;
    int r = dll_open_archive(a->wpath, pwd, &arc, &fs);
    if (r)
        return r;
    DllExtractCB cb;
    ZeroMemory(&cb, sizeof(cb));
    cb.lpVtbl = &g_decb_vt;
    cb.ref = 1;
    cb.crypto.pwd = (pwd && pwd[0]) ? pwd : NULL;
    cb.crypto.i1.lpVtbl = &g_dll_crypto_vt;
    cb.crypto.i1.owner = &cb.crypto;
    cb.crypto.i2.lpVtbl = &g_dll_crypto2_vt;
    cb.crypto.i2.owner = &cb.crypto;
    cb.target = item;
    UInt32 idx = item;
    HRESULT hr = arc->lpVtbl->Extract(arc, &idx, 1, 0, (IArchiveExtractCallback *)&cb);
    int result = cb.result;
    DllMemStream *ms = cb.out;
    dll_close_archive(arc, fs);
    if (FAILED(hr)) {
        if (ms) ms->lpVtbl->Release((IOutStream *)ms);
        return (pwd && pwd[0]) ? -1103 : -1102;
    }
    if (result == 9) {          /* kWrongPassword */
        if (ms) ms->lpVtbl->Release((IOutStream *)ms);
        return -1103;
    }
    if (result != 0 || !ms || ms->size == 0) {
        if (ms) ms->lpVtbl->Release((IOutStream *)ms);
        return -1005;
    }
    if (ms->size > (DWORD)0xFFFFFFFFu) {
        ms->lpVtbl->Release((IOutStream *)ms);
        return -1005;
    }
    *out = ms->data;
    *outSize = (DWORD)ms->size;
    ms->data = NULL;
    ms->size = 0;
    ms->lpVtbl->Release((IOutStream *)ms);
    return 0;
}

static int dll_extract_mem_w(AmArc *a, DWORD idx, const wchar_t *entryName,
                             BYTE **out, DWORD *outSize)
{
    *out = NULL;
    *outSize = 0;
    if (!is_image_entry_w(entryName)) {
        logmsg("skip non-image entry: %ls", entryName);
        return -1101;
    }
    UInt32 item = (a->items && idx < a->count) ? a->items[idx] : idx;
    int encrypted = ((a->enc && idx < a->count) ? a->enc[idx] : 0) || a->headerEnc;
    for (int attempt = 0; attempt < 4; attempt++) {
        int r = dll_extract_once(a, item, (a->hasPwd && a->pwd[0]) ? a->pwd : NULL,
                                 out, outSize);
        if (r == 0) {
            if (a->hasPwd && a->pwd[0]) {
                a->pwdVerified = 1;
                pwd_cache_put(a->wpath, a->pwd);
            }
            return 0;
        }
        if (r != -1102 && r != -1103)
            return r;
        if (!encrypted && r == -1102)
            return -1005;
        if (a->pwdCancelled || a->pwdTries >= 3)
            return -1103;
        if (a->pwdTries > 0)
            MessageBoxW(GetActiveWindow(), L"你输入的密码是不正确的.", L"密码",
                        MB_OK | MB_ICONWARNING);
        wchar_t pw[128];
        int got = ask_password_w(GetActiveWindow(), a->wpath, pw, 128);
        if (!got) {
            a->pwdCancelled = 1;
            return -1103;
        }
        lstrcpynW(a->pwd, pw, 128);
        a->hasPwd = 1;
        a->pwdTries++;
    }
    return -1103;
}
