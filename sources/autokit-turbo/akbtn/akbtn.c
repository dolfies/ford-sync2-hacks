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
#define IOCTL_AKB_CSC 0x80002008u    /* in: DWORD 1 = our overlay black level, 0 = Ford's; out: AkbCsc */

/* Video overlays are the IPU's background plane, converted by the DP sync
   flow's CSC, which ddraw_ipu (3.10) loads from CSCY2R_A0: its offsets lack
   the -16 luma term, so limited-range video shows black as RGB 19. Its CSC
   escapes address flow 1 on a 16-bit primary, so the three offsets are
   rewritten here as the driver writes them (c08dc2d8): flow 0's shadow update
   armed in IPU_SRM_PRI2, then DP_CSC_SYNC_0/1 */
#define DDIPU_ENTRY 0xC08A3CA8u /* ddraw_ipu!DrvEnableDriver */
#define DDIPU_DP 0xC08F4C44u    /* its DP state: CRITICAL_SECTION, +0x98 IPU common regs, +0xa8 DP regs */
#define SRM_PRI2 (0xA4 / 4)
#define DP_COM_CONF_SYNC 0
#define DP_CSC_SYNC_0 (0x54 / 4) /* R offset in 29:16 */
#define DP_CSC_SYNC_1 (0x58 / 4) /* G offset in 13:0, B offset in 29:16 */

typedef struct {
    DWORD result; /* 0 already so, 3 rewritten, 1 neither Ford's nor our offsets (untouched), 2 driver not recognised */
    DWORD conf, csc0, csc1; /* before */
} AkbCsc;

static const DWORD g_off_ford[3] = { 0x3E68, 0x134, 0x3E02 };
static const DWORD g_off_ours[3] = { 0x3E43, 0x10F, 0x3DDD }; /* 1.164 x 16 lower, in half steps */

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

static DWORD csc_set(BOOL ours, AkbCsc *r)
{
    HMODULE m = GetModuleHandleW(L"ddraw_ipu.dll");
    volatile DWORD *dp, *cm;
    const DWORD *from = ours ? g_off_ford : g_off_ours, *to = ours ? g_off_ours : g_off_ford;
    DWORD off[3], old;
    BOOL is_from, is_to;

    if (!m || GetProcAddressW(m, L"DrvEnableDriver") != (FARPROC)DDIPU_ENTRY)
        return 2;
    dp = *(volatile DWORD **)(DDIPU_DP + 0xA8);
    cm = *(volatile DWORD **)(DDIPU_DP + 0x98);
    if (!dp || !cm)
        return 2;
    EnterCriticalSection((CRITICAL_SECTION *)DDIPU_DP);
    r->conf = dp[DP_COM_CONF_SYNC];
    r->csc0 = dp[DP_CSC_SYNC_0];
    r->csc1 = dp[DP_CSC_SYNC_1];
    off[0] = r->csc0 >> 16 & 0x3FFF;
    off[1] = r->csc1 & 0x3FFF;
    off[2] = r->csc1 >> 16 & 0x3FFF;
    is_from = off[0] == from[0] && off[1] == from[1] && off[2] == from[2];
    is_to = off[0] == to[0] && off[1] == to[1] && off[2] == to[2];
    if (is_from) {
        do
            old = cm[SRM_PRI2];
        while ((DWORD)InterlockedCompareExchange((LONG *)&cm[SRM_PRI2], (old & ~0x18u) | 0x08, old) != old);
        dp[DP_CSC_SYNC_0] = (r->csc0 & ~(0x3FFFu << 16)) | to[0] << 16;
        dp[DP_CSC_SYNC_1] = (r->csc1 & ~(0x3FFFu | 0x3FFFu << 16)) | to[1] | to[2] << 16;
    }
    LeaveCriticalSection((CRITICAL_SECTION *)DDIPU_DP);
    return is_to ? 0 : is_from ? 3 : 1;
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
    Sleep(100); /* a button event already inside hook_pub returns before the unload */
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
    if (code == IOCTL_AKB_CSC && in && nin >= 4 && out && nout >= sizeof(AkbCsc)) {
        AkbCsc *c = (AkbCsc *)out;
        c->conf = c->csc0 = c->csc1 = 0;
        c->result = csc_set(*(const DWORD *)in != 0, c);
        if (actual)
            *actual = sizeof(AkbCsc);
        return TRUE;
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
