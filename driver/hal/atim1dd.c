/* ATIM1DD.DLL - the 32-bit half of the Rage Mobility M1's DirectDraw driver:
 * surfaces in video memory, fills, copies and copies with a source colour
 * key by the drawing engine, page flips.
 *
 * DDRAW loads it above 2 GB with shared sections, so one copy serves all
 * processes. It imports nothing: the calls come with the Win16 lock held.
 *
 * Registers from the headers of the MIT-licensed DRM and X.org drivers.
 * SPDX-License-Identifier: MIT */
#include "m1hal.h"

/* missing in MinGW's ddrawi.h */
typedef struct {
    LPDDRAWI_DIRECTDRAW_GBL lpDD;
    LPDDRAWI_DDRAWSURFACE_LCL lpDDSurface;
    DWORD dwFlags;
    HRESULT ddRVal;
    void *cb;
} STATUSDATA;                   /* GetBltStatus and GetFlipStatus */
typedef struct {
    LPDDRAWI_DIRECTDRAW_GBL lpDD;
    DWORD dwFlags, bIsInVB, hEvent;
    HRESULT ddRVal;
    void *cb;
} VBLANKDATA;
typedef struct {
    LPDDRAWI_DIRECTDRAW_GBL lpDD;
    DWORD dwToGDI, dwReserved;
    HRESULT ddRVal;
    void *cb;
} TOGDIDATA;
#define DDWAITVB_I_TESTVB 0x80000006

M1INFO *m1;
volatile DWORD *regs;
static HINSTANCE self;

static DWORD flip_from;         /* the page a flip takes off the screen */
static int flip_pending;        /* its vertical blank has not come yet */

/* ------------------------------------------------------------- engine */

/* free entries of the 16-entry command FIFO: a bit is set for each used one */
static int fifo_free(void)
{
    DWORD used = rd(R_FIFO_STAT) & 0xFFFF;
    int n = 16;
    for (; used; used >>= 1)
        n--;
    return n;
}

BOOL engine_busy(void)
{
    if (!m1->busy)
        return FALSE;
    if ((rd(R_FIFO_STAT) & 0xFFFF) || (rd(R_GUI_STAT) & 1))
        return TRUE;
    m1->busy = 0;
    return FALSE;
}

/* A lockup, not a long blit, takes this long: start the engine again. */
void engine_reset(void)
{
    DWORD g = rd(R_GEN_TEST_CNTL);
    wr(R_GEN_TEST_CNTL, g & ~GUI_ENGINE_ENABLE);
    wr(R_GEN_TEST_CNTL, g | GUI_ENGINE_ENABLE);
    m1->reinit = 1;
    m1->busy = 0;
}

void engine_wait(void)
{
    for (long n = 0; engine_busy(); n++)
        if (n > 5000000)
            engine_reset();
}

void fifo_wait(int n)
{
    for (long i = 0; fifo_free() < n; i++)
        if (i > 5000000) {
            engine_reset();
            return;
        }
}

/* The registers that no blit here changes. After a mode set, which the
 * video BIOS does, they can hold anything. */
void engine_init(void)
{
    m1->reinit = 0;
    wr(R_GEN_TEST_CNTL, rd(R_GEN_TEST_CNTL) | GUI_ENGINE_ENABLE);
    in_3d = 0;
    fifo_wait(14);
    wr(R_CONTEXT_MASK, 0xFFFFFFFF);
    wr(R_DP_WRITE_MASK, 0xFFFFFFFF);
    wr(R_SCALE_3D_CNTL, 0);
    wr(R_Z_CNTL, 0);
    wr(R_ALPHA_TST_CNTL, 0);
    wr(R_TEX_CNTL, 0);
    wr(R_SETUP_CNTL, 0);
    wr(R_PAT_CNTL, 0);
    wr(R_SRC_CNTL, 0);
    wr(R_SC_LEFT_RIGHT, 4095u << 16);        /* both are signed: the largest */
    wr(R_SC_TOP_BOTTOM, 16383u << 16);
    wr(R_CLR_CMP_MASK, 0xFFFFFFFF);
}

/* offset and pitch register of a surface in video memory; 0: the engine
 * cannot draw there */
DWORD place(DWORD lin, DWORD pitch, DWORD bytes)
{
    DWORD off = lin - m1->fb_lin;
    if (off >= m1->vram || off & 7 || pitch % (8 * bytes) || pitch / bytes > 8184)
        return 0;
    return pitch / bytes / 8 << 22 | off / 8;
}

static DWORD pix_width(DWORD bytes)
{
    DWORD w = bytes == 1 ? 2 : bytes == 2 ? 4 : 6;
    return 1u << 24 | w << 16 | w << 8 | w;
}

/* fills a rectangle; for the callers that may wait */
void fill(DWORD place, DWORD bytes, DWORD color, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0)
        return;
    fifo_wait(9);
    m1->busy = 1;
    wr(R_DP_PIX_WIDTH, pix_width(bytes));
    wr(R_DP_MIX, 7 << 16 | 3);
    wr(R_DST_OFF_PITCH, place);
    wr(R_DP_SRC, 1 << 8);
    wr(R_DP_FRGD_CLR, color);
    wr(R_CLR_CMP_CNTL, 0);
    wr(R_DST_CNTL, 0x23);
    wr(R_DST_Y_X, (DWORD)x << 16 | (DWORD)y);
    wr(R_DST_HEIGHT_WIDTH, (DWORD)w << 16 | (DWORD)h);
}

/* -------------------------------------------------------------- flips */

static BOOL flip_waits(void)
{
    if (flip_pending && rd(R_CRTC_INT_CNTL) & CRTC_VBLANK_INT)
        flip_pending = 0;
    return flip_pending;
}

/* the page is the one a flip has not taken off the screen yet */
BOOL still_shown(DWORD lin)
{
    return flip_waits() && lin == flip_from;
}

static void show(DWORD lin)
{
    /* writing 1 clears the "blank has begun" bit; other events stay */
    wr(R_CRTC_INT_CNTL, (rd(R_CRTC_INT_CNTL) & CRTC_INT_ENABLES) | CRTC_VBLANK_INT);
    wr(R_CRTC_OFF_PITCH, place(lin, m1->pitch, m1->bpp / 8));
}

static DWORD WINAPI Flip(LPDDHAL_FLIPDATA d)
{
    DWORD to = d->lpSurfTarg->lpGbl->fpVidMem;

    /* the page must be drawn and the last flip done; DDRAW calls again */
    if (flip_waits() || engine_busy()) {
        d->ddRVal = DDERR_WASSTILLDRAWING;
        return HANDLED;
    }
    show(to);
    flip_from = d->lpSurfCurr->lpGbl->fpVidMem;
    flip_pending = 1;
    d->ddRVal = DD_OK;
    return HANDLED;
}

static DWORD WINAPI GetFlipStatus(STATUSDATA *d)
{
    BOOL wait = flip_waits();
    if (d->dwFlags == DDGFS_CANFLIP)
        wait = wait || engine_busy();
    d->ddRVal = wait ? DDERR_WASSTILLDRAWING : DD_OK;
    return HANDLED;
}

static DWORD WINAPI FlipToGDISurface(TOGDIDATA *d)
{
    if (d->dwToGDI) {
        engine_wait();
        show(m1->fb_lin);
        flip_pending = 0;
    }
    d->ddRVal = DD_OK;
    return NOTHANDLED;
}

static DWORD WINAPI WaitForVerticalBlank(VBLANKDATA *d)
{
    long n;

    d->ddRVal = DD_OK;
    switch (d->dwFlags) {
    case DDWAITVB_I_TESTVB:
        d->bIsInVB = rd(R_CRTC_INT_CNTL) & CRTC_VBLANK;
        return HANDLED;
    case DDWAITVB_BLOCKBEGIN:       /* past a blank already begun */
        for (n = 0; n < 1000000 && rd(R_CRTC_INT_CNTL) & CRTC_VBLANK; n++)
            ;
        for (n = 0; n < 1000000 && !(rd(R_CRTC_INT_CNTL) & CRTC_VBLANK); n++)
            ;
        return HANDLED;
    case DDWAITVB_BLOCKEND:
        for (n = 0; n < 1000000 && !(rd(R_CRTC_INT_CNTL) & CRTC_VBLANK); n++)
            ;
        for (n = 0; n < 1000000 && rd(R_CRTC_INT_CNTL) & CRTC_VBLANK; n++)
            ;
        return HANDLED;
    }
    return NOTHANDLED;
}

/* ----------------------------------------------------------- surfaces */

static DWORD WINAPI CanCreateSurface(LPDDHAL_CANCREATESURFACEDATA d)
{
    LPDDSURFACEDESC s = d->lpDDSurfaceDesc;
    const DWORD no = DDSCAPS_OVERLAY | DDSCAPS_ALPHA;

    d->ddRVal = DD_OK;
    if (s->ddsCaps.dwCaps & (DDSCAPS_ZBUFFER | DDSCAPS_TEXTURE | DDSCAPS_3DDEVICE)) {
        if (!d3d_can_create(s))
            d->ddRVal = DDERR_INVALIDPIXELFORMAT;
    } else if (s->ddsCaps.dwCaps & no ||
        (d->bIsDifferentPixelFormat && (!(s->ddpfPixelFormat.dwFlags & DDPF_RGB) ||
                                        s->ddpfPixelFormat.dwRGBBitCount != m1->bpp)))
        d->ddRVal = DDERR_INVALIDPIXELFORMAT;
    return HANDLED;
}

/* The CPU gets a surface when the engine has finished with it. */
static DWORD WINAPI Lock(LPDDHAL_LOCKDATA d)
{
    DWORD lin = d->lpDDSurface->lpGbl->fpVidMem;

    if (still_shown(lin) || (d->dwFlags & DDLOCK_WAIT ? (engine_wait(), 0) : engine_busy())) {
        d->ddRVal = DDERR_WASSTILLDRAWING;
        return HANDLED;
    }
    if (d->lpDDSurface->ddsCaps.dwCaps & DDSCAPS_TEXTURE)
        texels_changed = 1;
    d->ddRVal = DD_OK;
    return NOTHANDLED;              /* DDRAW computes the address */
}

static DWORD WINAPI GetBltStatus(STATUSDATA *d)
{
    BOOL wait;
    if (d->dwFlags == DDGBS_CANBLT)
        wait = still_shown(d->lpDDSurface->lpGbl->fpVidMem) || fifo_free() < 14;
    else
        wait = engine_busy();
    d->ddRVal = wait ? DDERR_WASSTILLDRAWING : DD_OK;
    return HANDLED;
}

static DWORD WINAPI Blt(LPDDHAL_BLTDATA d)
{
    LPDDRAWI_DDRAWSURFACE_GBL dst = d->lpDDDestSurface->lpGbl, src;
    const DWORD known = DDBLT_COLORFILL | DDBLT_DEPTHFILL | DDBLT_ROP | DDBLT_KEYSRCOVERRIDE |
                        DDBLT_ASYNC | DDBLT_WAIT | DDBLT_DONOTWAIT;
    const DWORD fills = DDBLT_COLORFILL | DDBLT_DEPTHFILL;
    DWORD bytes = format_of(d->lpDDDestSurface)->dwRGBBitCount / 8;
    int w = d->rDest.right - d->rDest.left, h = d->rDest.bottom - d->rDest.top;
    DWORD dop, sop = 0;
    int dx = d->rDest.left, dy = d->rDest.top, sx = 0, sy = 0, dir = 3;

    if (d->dwFlags & ~known || !(d->dwFlags & (fills | DDBLT_ROP)) ||
        (bytes != 1 && bytes != 2 && bytes != 4))
        return NOTHANDLED;
    dop = place(dst->fpVidMem, dst->lPitch, bytes);
    if (!dop)
        return NOTHANDLED;
    if (!(d->dwFlags & fills)) {
        if (d->bltFX.dwROP != SRCCOPY || !d->lpDDSrcSurface ||
            format_of(d->lpDDSrcSurface)->dwRGBBitCount != bytes * 8)
            return NOTHANDLED;
        src = d->lpDDSrcSurface->lpGbl;
        sop = place(src->fpVidMem, src->lPitch, bytes);
        sx = d->rSrc.left;
        sy = d->rSrc.top;
        if (!sop || d->rSrc.right - sx != w || d->rSrc.bottom - sy != h)
            return NOTHANDLED;
        /* overlapping: from the end that is not overwritten first */
        if (dop == sop && (dy > sy || (dy == sy && dx > sx)))
            dir = 0;
    }
    d->ddRVal = DD_OK;
    if (w <= 0 || h <= 0)
        return HANDLED;
    if (still_shown(dst->fpVidMem)) {
        d->ddRVal = DDERR_WASSTILLDRAWING;
        return HANDLED;
    }
    if (m1->reinit)
        engine_init();
    if (in_3d)
        leave_3d();
    if (d->lpDDDestSurface->ddsCaps.dwCaps & DDSCAPS_TEXTURE)
        texels_changed = 1;

    if (fifo_free() < 14) {
        if (!(d->dwFlags & DDBLT_WAIT)) {
            d->ddRVal = DDERR_WASSTILLDRAWING;
            return HANDLED;
        }
        fifo_wait(14);
    }
    m1->busy = 1;
    wr(R_DP_PIX_WIDTH, pix_width(bytes));
    wr(R_DP_MIX, 7 << 16 | 3);          /* foreground: the source; background: keep */
    wr(R_DST_OFF_PITCH, dop);
    if (d->dwFlags & fills) {
        wr(R_DP_SRC, 1 << 8);           /* the foreground colour */
        wr(R_DP_FRGD_CLR, d->bltFX.dwFillColor);     /* dwFillDepth is the same field */
        wr(R_CLR_CMP_CNTL, 0);
    } else {
        wr(R_DP_SRC, 3 << 8);           /* the source rectangle */
        wr(R_SRC_OFF_PITCH, sop);
        if (d->dwFlags & DDBLT_KEYSRCOVERRIDE) {
            wr(R_CLR_CMP_CLR, d->bltFX.ddckSrcColorkey.dwColorSpaceLowValue);
            wr(R_CLR_CMP_CNTL, 1u << 24 | 5);   /* source pixels equal to it are not drawn */
        } else
            wr(R_CLR_CMP_CNTL, 0);
        if (!dir) {
            dx += w - 1; sx += w - 1;
            dy += h - 1; sy += h - 1;
        }
        wr(R_SRC_Y_X, (DWORD)sx << 16 | (DWORD)sy);
        wr(R_SRC_HEIGHT1_WIDTH1, (DWORD)w << 16 | (DWORD)h);
    }
    wr(R_DST_CNTL, 0x20 | dir);
    wr(R_DST_Y_X, (DWORD)dx << 16 | (DWORD)dy);
    wr(R_DST_HEIGHT_WIDTH, (DWORD)w << 16 | (DWORD)h);  /* starts it */
    return HANDLED;
}

/* --------------------------------------------------------------- start */

__declspec(dllexport) DWORD WINAPI DriverInit(M1INFO *info)
{
    if (!info || info->version != M1_VERSION)
        return 0;
    m1 = info;
    regs = (volatile DWORD *)info->regs_lin;
    flip_pending = 0;
    info->reinit = 1;
    info->cb.hInstance            = (DWORD)self;
    info->cb.CanCreateSurface     = (DWORD)CanCreateSurface;
    info->cb.CreateSurface        = (DWORD)CreateSurface;
    info->cb.DestroySurface       = (DWORD)DestroySurface;
    info->cb.Lock                 = (DWORD)Lock;
    info->cb.Blt                  = (DWORD)Blt;
    info->cb.GetBltStatus         = (DWORD)GetBltStatus;
    info->cb.Flip                 = (DWORD)Flip;
    info->cb.GetFlipStatus        = (DWORD)GetFlipStatus;
    info->cb.WaitForVerticalBlank = (DWORD)WaitForVerticalBlank;
    info->cb.FlipToGDISurface     = (DWORD)FlipToGDISurface;
    d3d_init(&info->cb);
    return 1;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, LPVOID reserved)
{
    self = inst;
    return TRUE;
}
