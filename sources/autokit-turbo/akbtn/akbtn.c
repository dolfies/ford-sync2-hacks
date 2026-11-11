/*
 * Kernel stream driver that keeps car buttons away from Ford's handlers while AutoKit is in front.
 */
#include <windows.h>

#define THUNK_ADDR 0xC152C610u
#define SLOT_ADDR 0xC152D0F8u
#define VNB_INIT_ADDR 0xC15251DCu /* VNIButtonSvc!VNB_Init in 3.10 */
#define GRAB_OFFSET 188000u /* 11xxx -> 199xxx */
#define MAX_PASS 16

#define IOCTL_AKB_GRAB 0x80002000u   /* in: AkbGrab */
#define IOCTL_AKB_STATUS 0x80002004u /* out: AkbStatus */

typedef BOOL (*t_pub)(const void *);

typedef struct {
    DWORD ms;              /* grab for this long from now; 0 = release */
    DWORD npass;
    DWORD pass[MAX_PASS];  /* ids that always reach Ford */
} AkbGrab;

typedef struct {
    DWORD version, hooked, grabbing, grabbed, passed;
} AkbStatus;

static const DWORD g_thunk[4] = { 0xe59fc004, 0xe59cc000, 0xe12fff1c, SLOT_ADDR };
static t_pub g_real;
static volatile DWORD g_grab_until, g_npass, g_pass[MAX_PASS];
static volatile DWORD g_grabbed, g_passed;
static BOOL g_hooked;

static BOOL grabbing(void)
{
    DWORD until = g_grab_until;
    return until && (int)(until - GetTickCount()) > 0;
}

/* Called on VNIButtonSvc's thread for every message it publishes */
static BOOL hook_pub(const void *msg)
{
    const DWORD *m = msg;
    DWORD id, cb, i;
    BYTE copy[12 + 64];

    if (!m || !grabbing())
        return g_real(msg);
    id = m[0];
    cb = m[2];
    if (id < 11001 || id > 11999 || cb > sizeof(copy) - 12)
        return g_real(msg);
    for (i = 0; i < g_npass && i < MAX_PASS; i++)
        if (g_pass[i] == id) {
            g_passed++;
            return g_real(msg);
        }
    for (i = 0; i < 12 + cb; i++)
        copy[i] = ((const BYTE *)msg)[i];
    ((DWORD *)copy)[0] = id + GRAB_OFFSET;
    g_grabbed++;
    return g_real(copy);
}

static BOOL install(void)
{
    volatile DWORD *thunk = (volatile DWORD *)THUNK_ADDR, *slot = (volatile DWORD *)SLOT_ADDR;
    HMODULE evm = LoadLibraryW(L"EVM.dll"), vnb = GetModuleHandleW(L"VNIButtonSvc.dll");
    FARPROC real = evm ? GetProcAddressW(evm, L"EVMWritePubQ") : NULL;
    int i;

    if (!real || !vnb || GetProcAddressW(vnb, L"VNB_Init") != (FARPROC)VNB_INIT_ADDR)
        return FALSE;
    for (i = 0; i < 4; i++)
        if (thunk[i] != g_thunk[i])
            return FALSE;
    if (*slot == (DWORD)hook_pub)
        return TRUE;
    if (*slot != (DWORD)real)
        return FALSE;
    g_real = (t_pub)real;
    *slot = (DWORD)hook_pub;
    return TRUE;
}

static void uninstall(void)
{
    volatile DWORD *slot = (volatile DWORD *)SLOT_ADDR;
    g_grab_until = 0;
    if (g_hooked && *slot == (DWORD)hook_pub)
        *slot = (DWORD)g_real;
    g_hooked = FALSE;
}

__declspec(dllexport) DWORD AKB_Init(LPCWSTR ctx, LPCVOID bus)
{
    (void)ctx; (void)bus;
    g_hooked = install();
    return 1; /* load even if not hooked, so akboost can read the status */
}

__declspec(dllexport) BOOL AKB_Deinit(DWORD dev)
{
    (void)dev;
    uninstall();
    return TRUE;
}

__declspec(dllexport) DWORD AKB_Open(DWORD dev, DWORD access, DWORD share)
{
    (void)access; (void)share;
    return dev;
}

__declspec(dllexport) BOOL AKB_Close(DWORD open)
{
    (void)open;
    return TRUE;
}

__declspec(dllexport) BOOL AKB_IOControl(DWORD open, DWORD code, const BYTE *in, DWORD nin, BYTE *out, DWORD nout,
                                         DWORD *actual)
{
    (void)open;
    if (code == IOCTL_AKB_GRAB && in && nin >= 8) {
        const AkbGrab *g = (const AkbGrab *)in;
        DWORD n = g->npass > MAX_PASS ? MAX_PASS : g->npass, i;
        if (nin < 8 + 4 * n)
            return FALSE;
        g_npass = 0;
        for (i = 0; i < n; i++)
            g_pass[i] = g->pass[i];
        g_npass = n;
        g_grab_until = g->ms ? (GetTickCount() + (g->ms > 5000 ? 5000 : g->ms)) | 1 : 0;
        return g_hooked;
    }
    if (code == IOCTL_AKB_STATUS && out && nout >= sizeof(AkbStatus)) {
        AkbStatus *s = (AkbStatus *)out;
        s->version = 1;
        s->hooked = g_hooked;
        s->grabbing = grabbing();
        s->grabbed = g_grabbed;
        s->passed = g_passed;
        if (actual)
            *actual = sizeof(AkbStatus);
        return TRUE;
    }
    return FALSE;
}

BOOL WINAPI DllEntry(HANDLE inst, DWORD reason, LPVOID reserved)
{
    (void)inst; (void)reason; (void)reserved;
    return TRUE;
}
