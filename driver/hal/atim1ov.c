/* The video overlay: the display part of the chip shows one picture over the
 * screen, stretched and converted from YUV, everywhere or where the screen
 * has a key colour. The screen's memory is not touched.
 *
 * Registers from the headers of the MIT-licensed X.org driver, the order in
 * which they are written and the filter from its atimach64xv.c.
 * SPDX-License-Identifier: MIT */
#include "m1hal.h"

#define R_OVERLAY_Y_X_START     0x000
#define   OVERLAY_LOCK          0x80000000ul
#define R_OVERLAY_Y_X_END       0x004
#define R_OVERLAY_GKEY_CLR      0x010
#define R_OVERLAY_GKEY_MSK      0x014
#define R_OVERLAY_KEY_CNTL      0x018
#define   GKEY_ALWAYS           (1u << 4)
#define   GKEY_EQUAL            (5u << 4)
#define R_OVERLAY_SCALE_INC     0x020       /* 4 bits and 12 of fraction each way, across in the upper half */
#define   OVERLAY_ON            0xC0000001ul    /* for R_OVERLAY_SCALE_CNTL */
#define   OVERLAY_EN            0x40000000ul
#define R_SCALER_HEIGHT_WIDTH   0x028
#define R_SCALER_BUF0_OFFSET    0x034
#define R_SCALER_BUF_PITCH      0x03C       /* pixels */
#define R_VIDEO_FORMAT          0x048
#define   SCALER_IN             0x000F0000ul
#define R_SCALER_H_COEFF(n)     (0x154 + (n) * 4)
#define R_SCALER_BUF0_OFFSET_U  0x1D4
#define R_SCALER_BUF0_OFFSET_V  0x1D8
#define R_CLOCK_CNTL            0x490       /* a byte: strobe; address * 4, write enable 2; data */
#define   PLL_VCLK_CNTL         5
#define R_LCD_INDEX             0x4A4
#define R_LCD_DATA              0x4A8
#define   LCD_VERT_STRETCHING   5
#define   VERT_STRETCH_EN       0x80000000ul

static struct {
    LPDDRAWI_DDRAWSURFACE_LCL lcl;          /* what is shown; its address changes with flips */
    LPDDRAWI_DDRAWSURFACE_LCL under;
    RECT from, to;
    BOOL keyed;
    DWORD format, skip, row;                /* the first pixel's bytes in a row, the first row */
} ov;

DWORD yuv_format(const DDPIXELFORMAT *p)
{
    if (!(p->dwFlags & DDPF_FOURCC))
        return 0;
    switch (p->dwFourCC) {
    case MAKEFOURCC('Y', 'U', 'Y', '2'):
        return PACKED_YUY2;
    case MAKEFOURCC('U', 'Y', 'V', 'Y'):
        return PACKED_UYVY;
    case MAKEFOURCC('Y', 'V', '1', '2'): case MAKEFOURCC('I', 'Y', 'U', 'V'):
        return PLANAR;
    }
    return 0;
}

BOOL yuv_can_create(LPDDSURFACEDESC s)
{
    DWORD format = yuv_format(&s->ddpfPixelFormat);

    if (!format || s->dwWidth > OV_WIDTH || s->dwHeight > 1023 || s->dwWidth & 1)
        return FALSE;
    return format != PLANAR || (M1_HAS_PLANES(m1) && s->ddsCaps.dwCaps & DDSCAPS_OVERLAY && !(s->dwHeight & 1));
}

/* DDRAW does not know how much memory these take, and win98rw's asks the
 * driver to place the pages of an overlay itself. */
void yuv_place(LPDDHAL_CREATESURFACEDATA d, LPVIDMEM heap)
{
    ALIGNMENT a = { 16, 16, { 0, 0 } };

    for (DWORD i = 0; i < d->dwSCnt; i++) {
        LPDDRAWI_DDRAWSURFACE_LCL l = d->lplpSList[i];
        LPDDRAWI_DDRAWSURFACE_GBL g = l->lpGbl;
        BOOL planar = yuv_format(format_of(l)) == PLANAR;
        DWORD pitch = planar ? (g->wWidth + 15u) & ~15u : (g->wWidth * 2u + 15) & ~15u;
        FLATPTR p = heap ? HeapVidMemAllocAligned(heap, planar ? pitch * g->wHeight * 3 / 2 : pitch * g->wHeight, 1, &a, NULL) : 0;
        if (!p) {
            while (i--) {
                g = d->lplpSList[i]->lpGbl;
                VidMemFree(heap->lpHeap, g->fpVidMem);
                g->fpVidMem = g->dwReserved1 = 0;
            }
            d->ddRVal = DDERR_OUTOFVIDEOMEMORY;
            return;
        }
        g->lPitch = (LONG)pitch;
        g->fpVidMem = g->dwReserved1 = p;
        g->lpVidMemHeap = heap->lpHeap;
        l->ddsCaps.dwCaps |= DDSCAPS_LOCALVIDMEM;
    }
    d->lpDDSurfaceDesc->lPitch = d->lplpSList[0]->lpGbl->lPitch;
    d->lpDDSurfaceDesc->dwFlags |= DDSD_PITCH;
}

/* The scaler runs at the pixel clock or a half or quarter of it, as the BIOS
 * has set, and then steps once for 2 or 4 pixels. */
static DWORD clock_shift(void)
{
    volatile BYTE *clock = (volatile BYTE *)regs + R_CLOCK_CNTL;
    BYTE was = clock[1];
    DWORD div;

    clock[1] = PLL_VCLK_CNTL << 2;
    div = clock[2] >> 4 & 3;
    clock[1] = was;
    return div == 3 ? 0 : div;
}

/* A laptop's panel shows a smaller mode stretched, and the scaler then steps
 * by the panel's rows: in 1024ths. */
static DWORD panel_ratio(void)
{
    DWORD was, v;

    if (m1->chip >> 8 != 0x4C)              /* the others have no such registers */
        return 1024;
    was = rd(R_LCD_INDEX);
    wr(R_LCD_INDEX, (was & ~0xFFul) | LCD_VERT_STRETCHING);
    v = rd(R_LCD_DATA);
    wr(R_LCD_INDEX, was);
    return v & VERT_STRETCH_EN && v & 1023 ? v & 1023 : 1024;
}

static void address(DWORD lin)
{
    LPDDRAWI_DDRAWSURFACE_GBL g = ov.lcl->lpGbl;
    DWORD pitch = (DWORD)g->lPitch, at = lin - m1->fb_lin;

    if (ov.format == PLANAR) {
        DWORD u = at + pitch * g->wHeight, v = u + pitch / 2 * (g->wHeight / 2u), n = ov.row / 2 * (pitch / 2) + ov.skip / 2;
        if (format_of(ov.lcl)->dwFourCC == MAKEFOURCC('Y', 'V', '1', '2')) {
            DWORD t = u;                    /* it has V first */
            u = v;
            v = t;
        }
        wr(R_SCALER_BUF0_OFFSET_U, u + n);
        wr(R_SCALER_BUF0_OFFSET_V, v + n);
    }
    wr(R_SCALER_BUF0_OFFSET, at + ov.row * pitch + ov.skip);
}

static void set_key(DWORD key)
{
    wr(R_OVERLAY_GKEY_CLR, key);
    wr(R_OVERLAY_GKEY_MSK, m1->bpp == 8 ? 0xFF : m1->bpp == 16 ? 0xFFFF : 0xFFFFFF);
}

static void show(void)
{
    static const DWORD filter[5] = { 0x00002000, 0x0D06200D, 0x0D0A1C0D, 0x0C0E1A0C, 0x0C14140C };
    const DWORD sw = (DWORD)(ov.from.right - ov.from.left), sh = (DWORD)(ov.from.bottom - ov.from.top);
    const DWORD dw = (DWORD)(ov.to.right - ov.to.left), dh = (DWORD)(ov.to.bottom - ov.to.top);
    /* The chip takes an address of 8 bytes; Y of 8 pixels has U and V of 4.
     * What lies before the rectangle is up to 3 or 14 pixels. */
    const DWORD each = ov.format == PLANAR ? 1 : 2, before = (DWORD)ov.from.left & (ov.format == PLANAR ? 15 : 3);
    const DWORD twice = rd(R_CRTC_GEN_CNTL) & CRTC_DBL_SCAN ? 1 : 0;
    DWORD across = (sw << (12 + clock_shift())) / dw, down = (sh << 12) / (dh << twice);

    down = down * panel_ratio() / 1024;
    ov.skip = ((DWORD)ov.from.left - before) * each;
    ov.row = (DWORD)ov.from.top & ~(ov.format == PLANAR ? 1u : 0u);
    for (int i = 0; i < 5; i++)
        wr(R_SCALER_H_COEFF(i), filter[i]);
    wr(R_OVERLAY_KEY_CNTL, ov.keyed ? GKEY_EQUAL : GKEY_ALWAYS);
    wr(R_OVERLAY_Y_X_START, OVERLAY_LOCK | (DWORD)ov.to.left << 16 | (DWORD)ov.to.top << twice);
    wr(R_OVERLAY_Y_X_END, (DWORD)(ov.to.right - 1) << 16 | (((DWORD)ov.to.bottom << twice) - 1));
    wr(R_OVERLAY_SCALE_INC, (across < 0xFFFF ? across : 0xFFFF) << 16 | (down < 0xFFFF ? down : 0xFFFF));
    wr(R_SCALER_HEIGHT_WIDTH, (sw + before) << 16 | sh);
    wr(R_VIDEO_FORMAT, (rd(R_VIDEO_FORMAT) & ~SCALER_IN) | ov.format << 16);
    wr(R_SCALER_BUF_PITCH, (DWORD)ov.lcl->lpGbl->lPitch / each);
    address(ov.lcl->lpGbl->fpVidMem);
    wr(R_OVERLAY_SCALE_CNTL, OVERLAY_ON);
}

void overlay_hide(LPDDRAWI_DDRAWSURFACE_LCL l)
{
    if (!ov.lcl || (l && l != ov.lcl && l != ov.under))
        return;
    wr(R_OVERLAY_SCALE_CNTL, OVERLAY_OFF);
    ov.lcl = NULL;
}

/* ATIM1.DRV hides it when the mode changes. */
void overlay_lost(void)
{
    if (!(rd(R_OVERLAY_SCALE_CNTL) & OVERLAY_EN))
        ov.lcl = NULL;
}

/* a flip; the change comes with the next vertical blank */
void overlay_flip(DWORD lin)
{
    if (ov.lcl)
        address(lin);
}

DWORD WINAPI UpdateOverlay(LPDDHAL_UPDATEOVERLAYDATA d)
{
    LPDDRAWI_DDRAWSURFACE_LCL l = d->lpDDSrcSurface;
    const RECT *from = (const RECT *)&d->rSrc, *to = (const RECT *)&d->rDest;
    DWORD format;

    d->ddRVal = DD_OK;
    if (d->dwFlags & DDOVER_HIDE) {
        if (ov.lcl == l)
            overlay_hide(l);
        return HANDLED;
    }
    if (!(d->dwFlags & DDOVER_SHOW) && ov.lcl != l)
        return HANDLED;
    if (ov.lcl && ov.lcl != l) {
        d->ddRVal = DDERR_OUTOFCAPS;
        return HANDLED;
    }
    format = yuv_format(format_of(l));
    if (!format || from->right - from->left < 2 || from->bottom <= from->top || to->right <= to->left || to->bottom <= to->top) {
        d->ddRVal = DDERR_INVALIDPARAMS;
        return HANDLED;
    }
    ov.lcl = l;
    ov.under = d->lpDDDestSurface;
    ov.format = format;
    ov.from = *from;
    ov.to = *to;
    ov.keyed = (d->dwFlags & (DDOVER_KEYDEST | DDOVER_KEYDESTOVERRIDE)) != 0;
    if (d->dwFlags & DDOVER_KEYDESTOVERRIDE)
        set_key(d->overlayFX.dckDestColorkey.dwColorSpaceLowValue);
    else if (ov.keyed)
        set_key(ov.under->ddckCKDestOverlay.dwColorSpaceLowValue);
    show();
    return HANDLED;
}

DWORD WINAPI SetOverlayPosition(OVERLAYPOSDATA *d)
{
    d->ddRVal = DD_OK;
    if (ov.lcl == d->lpDDSrcSurface && ov.lcl) {
        ov.to.right += d->lXPos - ov.to.left;
        ov.to.bottom += d->lYPos - ov.to.top;
        ov.to.left = d->lXPos;
        ov.to.top = d->lYPos;
        show();
    }
    return HANDLED;
}

/* DDRAW keeps the keys itself; only the one of a shown overlay matters now. */
DWORD WINAPI SetColorKey(COLORKEYDATA *d)
{
    d->ddRVal = DD_OK;
    if (d->dwFlags & DDCKEY_DESTOVERLAY && ov.lcl && ov.under == d->lpDDSurface && ov.keyed)
        set_key(d->ckNew.dwColorSpaceLowValue);
    return HANDLED;
}
