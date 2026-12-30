/* ATIM1DD.DLL - the 32-bit half of the Rage Mobility M1's DirectDraw driver:
 * surfaces in video memory, fills, copies and copies with a source colour
 * key by the drawing engine, page flips.
 *
 * DDRAW loads it above 2 GB with shared sections, so one copy serves all
 * processes. It imports only from KERNEL32 and DDRAW: the calls come with the Win16 lock held.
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

/* The screen and the overlay flip apart from each other. */
enum { SCREEN, OVERLAY };
static DWORD flip_from[2];      /* the page a flip takes off the screen */
static int flip_pending;        /* bits: its vertical blank has not come yet */

/* ------------------------------------------------------------- engine */

/* The registers that no blit here changes. After a mode set, which the
 * video BIOS does, they can hold anything, and after GDI's blits
 * (drv/accel.c) what those need. */
void engine_take(void)
{
    if (__builtin_expect(m1->owner == OWNER_HAL && !m1->reinit, 1))
        return;
    engine_wait();
    if (m1->reinit) {
        m1->reinit = 0;
        wr(R_GEN_TEST_CNTL, rd(R_GEN_TEST_CNTL) | GUI_ENGINE_ENABLE);
        bm_start();
        agp_start();
        palettes_lost();
    }
    room = 0;
    m1->owner = OWNER_HAL;
    in_3d = 0;
    need(14);
    put(R_CONTEXT_MASK, 0xFFFFFFFF);
    put(R_DP_WRITE_MASK, 0xFFFFFFFF);
    put(R_SCALE_3D_CNTL, 0);
    put(R_Z_CNTL, 0);
    put(R_ALPHA_TST_CNTL, 0);
    put(R_TEX_CNTL, 0);
    put(R_SETUP_CNTL, 0);
    put(R_PAT_CNTL, 0);
    if (!bm)
        put(R_SRC_CNTL, 0);
    put(R_SC_LEFT_RIGHT, 4095u << 16);        /* both are signed: the largest */
    put(R_SC_TOP_BOTTOM, 16383u << 16);
    put(R_CLR_CMP_MASK, 0xFFFFFFFF);
}

/* offset and pitch register of a surface in video memory; 0: the engine
 * cannot draw there */
DWORD place(DWORD lin, DWORD pitch, DWORD bytes)
{
    DWORD off = lin - m1->fb_lin;
    int shift = 3 + (bytes >> 1);       /* no division: this is done for each change of states */
    if (off >= m1->vram || off & 7 || pitch & (8 * bytes - 1) || pitch >> shift > 1023)
        return 0;
    return pitch >> shift << 22 | off / 8;
}

static DWORD pix_width(DWORD bytes)
{
    DWORD w = bytes == 1 ? 2 : bytes == 2 ? 4 : 6;
    return 1u << 24 | w << 16 | w << 8 | w;
}

/* -------------------------------------------------------------- flips */

static BOOL flip_waits(int which)
{
    if (flip_pending && rd(R_CRTC_INT_CNTL) & CRTC_VBLANK_INT)
        flip_pending = 0;
    return flip_pending & 1 << which;
}

/* the page is the one a flip has not taken off the screen yet */
BOOL still_shown(DWORD lin)
{
    if (__builtin_expect(!flip_pending, 1))
        return FALSE;
    /* Only a page leaving the screen can need the vertical blank.
     * In particular, don't poll the same MMIO register twice for a
     * texture or an unrelated back buffer. */
    if ((flip_pending & (1 << SCREEN)) && lin == flip_from[SCREEN])
        return flip_waits(SCREEN);
    if ((flip_pending & (1 << OVERLAY)) && lin == flip_from[OVERLAY])
        return flip_waits(OVERLAY);
    return FALSE;
}

static void next_blank(void)
{
    /* writing 1 clears the "blank has begun" bit; other events stay */
    wr(R_CRTC_INT_CNTL, (rd(R_CRTC_INT_CNTL) & CRTC_INT_ENABLES) | CRTC_VBLANK_INT);
}

static void show(DWORD lin)
{
    next_blank();
    wr(R_CRTC_OFF_PITCH, place(lin, m1->pitch, m1->bpp / 8));
}

static DWORD WINAPI Flip(LPDDHAL_FLIPDATA d)
{
    DWORD to = d->lpSurfTarg->lpGbl->fpVidMem;
    int which = d->lpSurfCurr->ddsCaps.dwCaps & DDSCAPS_OVERLAY ? OVERLAY : SCREEN;
    BOOL now = which == SCREEN && d->dwFlags & DDFLIP_NOVSYNC;  /* benchmarks: whatever the beam does */

    /* the page must be drawn and the last flip done; DDRAW calls again */
    if ((!now && flip_waits(which)) || engine_busy()) {
        d->ddRVal = DDERR_WASSTILLDRAWING;
        return HANDLED;
    }
    if (which == OVERLAY) {
        next_blank();
        overlay_flip(to);
    } else
        show(to);
    flip_from[which] = d->lpSurfCurr->lpGbl->fpVidMem;
    flip_pending = (flip_pending & ~(1 << which)) | !now << which;
    d->ddRVal = DD_OK;
    return HANDLED;
}

static DWORD WINAPI GetFlipStatus(STATUSDATA *d)
{
    BOOL wait = flip_waits(d->lpDDSurface && d->lpDDSurface->ddsCaps.dwCaps & DDSCAPS_OVERLAY ? OVERLAY : SCREEN);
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
        flip_pending &= ~(1 << SCREEN);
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

    d->ddRVal = DD_OK;
    if (s->ddsCaps.dwCaps & (DDSCAPS_ZBUFFER | DDSCAPS_TEXTURE | DDSCAPS_3DDEVICE)) {
        if (!d3d_can_create(s))
            d->ddRVal = DDERR_INVALIDPIXELFORMAT;
    } else if (d->bIsDifferentPixelFormat && s->ddpfPixelFormat.dwFlags & DDPF_FOURCC) {
        if (!yuv_can_create(s))
            d->ddRVal = DDERR_INVALIDPIXELFORMAT;
    } else if (s->ddsCaps.dwCaps & (DDSCAPS_OVERLAY | DDSCAPS_ALPHA) ||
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
        texels_change(lin);
    d->ddRVal = DD_OK;
    return NOTHANDLED;              /* DDRAW computes the address */
}

static DWORD WINAPI GetBltStatus(STATUSDATA *d)
{
    BOOL wait;
    if (d->dwFlags == DDGBS_CANBLT)
        wait = still_shown(d->lpDDSurface->lpGbl->fpVidMem) || !has_room();
    else
        wait = engine_busy();
    d->ddRVal = wait ? DDERR_WASSTILLDRAWING : DD_OK;
    return HANDLED;
}

/* A copy to another size, each pixel from the nearest one. key: the source
 * colour that is not drawn. The chip counts source pixels with 12 bits of
 * fraction. code: the format of the source when it is not that of the target,
 * of 8 bits a pixel or YUY2; or 0.
 * TRUE: done, or nothing to do. */
BOOL stretch(DWORD dop, DWORD bytes, const RECT *to, DWORD lin, DWORD pitch, const RECT *from, const DWORD *key,
             DWORD code)
{
    DWORD w = (DWORD)(to->right - to->left), h = (DWORD)(to->bottom - to->top);
    DWORD sw = (DWORD)(from->right - from->left), sh = (DWORD)(from->bottom - from->top);
    DWORD each = !code ? bytes : code == PACKED_YUY2 ? 2 : 1;
    DWORD at = lin + (DWORD)from->top * pitch + (DWORD)from->left * each - m1->fb_lin;
    DWORD skip = (at & 7) / each, xinc, yinc, xs, ys;
    DWORD format = code ? code : bytes == 2 ? 4 : 6;

    if (bytes == 1 || !sw || !sh || sw > 4000 || sh > 4000 || w > 4000 || h > 4000)
        return FALSE;
    xinc = ((sw << 16) + w / 2) / w & ~15u;
    yinc = ((sh << 16) + h / 2) / h & ~15u;
    /* The registers end at 256 times smaller, and DDRAW of Windows 98 does not
     * do it for us: such a copy has few pixels one way, each row or column of
     * them from one of the source. */
    if (xinc >= 255u << 16 || yinc >= 255u << 16) {
        RECT t = *to, f = *from;
        BOOL across = xinc >= 255u << 16;
        for (DWORD i = 0, n = across ? w : h; i < n; i++) {
            if (across) {
                t.right = (t.left = to->left + (LONG)i) + 1;
                f.right = (f.left = from->left + (LONG)((2 * i + 1) * sw / (2 * w))) + 1;
            } else {
                t.bottom = (t.top = to->top + (LONG)i) + 1;
                f.bottom = (f.top = from->top + (LONG)((2 * i + 1) * sh / (2 * h))) + 1;
            }
            if (!stretch(dop, bytes, &t, lin, pitch, &f, key, code))
                return FALSE;
        }
        return TRUE;
    }
    /* from the middle of the first pixel; the register goes to 16 */
    xs = xinc < 24u << 16 ? xinc / 2 : 12u << 16;
    ys = yinc < 24u << 16 ? yinc / 2 : 12u << 16;
    need(24);
    if (!bm)
        m1->busy = 1;
    put(R_DP_PIX_WIDTH, pix_width(bytes) | format << 28);
    put(R_DP_MIX, 7 << 16 | 3);
    put(R_DP_SRC, 5 << 8);                          /* the scaler */
    put(R_DST_OFF_PITCH, dop);
    put(R_SCALE_3D_CNTL, SCALE_NEAREST);
    put(R_SCALE_OFF, at & ~7u);
    put(R_SCALE_PITCH, pitch / each);
    put(R_SCALE_WIDTH, sw + skip);
    put(R_SCALE_HEIGHT, sh);
    put(R_SCALE_X_INC, xinc);
    put(R_SCALE_Y_INC, yinc);
    put(R_SCALE_HACC, ((skip << 16) + xs) & ~15u);
    put(R_SCALE_VACC, ys & ~15u);
    if (code == PACKED_YUY2) {
        put(R_SCALE_XUV_INC, xinc / 2 & ~15u);
        put(R_SCALE_UV_HACC, ((skip << 16) + xs) / 2 & ~15u);
    }
    if (key) {
        /* unlike the texture unit, the scaler compares 8 bits a colour */
        DWORD k = *key, r = k >> 11 & 31, g = k >> 5 & 63, b = k & 31;
        if (bytes == 2)
            k = (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | b << 3 | b >> 2;
        put(R_CLR_CMP_CLR, k);
    }
    put(R_CLR_CMP_MASK, 0xFFFFFF);
    put(R_CLR_CMP_CNTL, key ? 2u << 24 | 5 : 0);
    put(R_DST_CNTL, DST_FORWARD);
    put(R_DST_Y_X, (DWORD)to->left << 16 | (DWORD)to->top);
    put(R_DST_HEIGHT_WIDTH, w << 16 | h);           /* starts it */
    put(R_SCALE_3D_CNTL, 0);
    put(R_CLR_CMP_MASK, 0xFFFFFFFF);
    return TRUE;
}

/* The source can be changed or freed as soon as upload returns. Keep the
 * handle local to this process and the page locks local to one request. */
static BOOL direct_upload(DWORD dst, const BYTE *src, DWORD size)
{
    HANDLE dev;
    DWORD returned;
    BOOL ok;
    if (!m1->upload_enabled || size < 8192 || size > (M1_DMA_SLOTS - 1) * 4096 ||
        ((dst | (DWORD)src | size) & 3) ||
        (DWORD)src < 0x400000 || (DWORD)src > 0xC0000000u - size ||
        (DWORD)src - m1->fb_lin < 0x800000)
        return FALSE;
    dev = CreateFileA("\\\\.\\ATIM1VXD", 0, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (dev == INVALID_HANDLE_VALUE)
        return FALSE;
    engine_wait();
    m1->upload_from = (DWORD)src;
    m1->upload_to = dst;
    m1->upload_size = size;
    ok = DeviceIoControl(dev, M1_UPLOAD, (void *)src, size, NULL, 0, &returned, NULL);
    m1->upload_size = 0;
    m1->upload_from = 0;
    CloseHandle(dev);
    if (m1->reinit)
        engine_take();
    return ok;
}

/* For small or strided transfers, the CPU's pixels as packets: the chip writes them when it comes to them,
 * after the triangles that still need the old ones, and nobody waits for it.
 * (Straight to the video memory each write goes over the bus by itself, and
 * the engine must have finished first.) A row goes in whole dwords, and a
 * copy with all its pixels into one page: between pages the chip may stand
 * still, and starting it ends a copy that waits for pixels.
 * FALSE: nothing is done, the CPU has to copy. The caller has called
 * engine_take(); the triangles' registers are lost. */
#define MOST_WIDE 448                   /* dwords of a row in one copy */
BOOL upload(DWORD lin, DWORD pitch, DWORD bytes, int x, int y, int w, int h, const BYTE *from, LONG from_pitch)
{
    const DWORD row = (DWORD)w * bytes, wide = place(lin, pitch, bytes), per = 4 / bytes;
    BOOL single = !wide || row & 3;

    if (!bm || lin - m1->fb_lin >= m1->vram)
        return FALSE;
    if (single) {
        /* the small levels: their rows one by one, or all of them as one */
        if (lin & 7 || pitch & 7 || row > MOST_WIDE * 4)
            return FALSE;
        if (!x && pitch == row && from_pitch == (LONG)pitch && row * (DWORD)h <= MOST_WIDE * 4) {
            lin += (DWORD)y * pitch;
            y = 0;
            w *= h;
            h = 1;
        }
    }
    if (in_3d)
        leave_3d();
    if (!x && y >= 0 && h > 0 && pitch && pitch == row && from_pitch == (LONG)pitch &&
        (DWORD)h <= m1->vram / pitch && (DWORD)y <= m1->vram / pitch &&
        direct_upload(lin - m1->fb_lin + (DWORD)y * pitch, from, row * (DWORD)h))
        return TRUE;
    need(5);
    put(R_DP_PIX_WIDTH, pix_width(bytes));
    put(R_DP_MIX, 7 << 16 | 3);
    put(R_DP_SRC, 2 << 8);                          /* the host's data */
    put(R_CLR_CMP_CNTL, 0);
    put(R_DST_CNTL, DST_FORWARD);
    for (int now; w > 0; w -= now, x += now, from += (DWORD)now * bytes) {
        DWORD dwords = ((DWORD)w * bytes + 3) / 4;
        const BYTE *f = from;
        now = w;
        if (dwords > MOST_WIDE) {
            dwords = MOST_WIDE;
            now = (int)(MOST_WIDE * per);
        }
        for (int left = h, top = y, rows; left; left -= rows, top += rows) {
            DWORD *head, packet = 0, space = (DWORD)(out_end - out), fit;
            if (space < 256 || space < dwords + dwords / 16 + 8) {
                make_room(PAGE_ROOM);
                space = (DWORD)(out_end - out);
            }
            fit = (space - 8) * 16 / 17;            /* a header for 16 pixels' dwords */
            for (rows = 1; !single && rows < left && dwords * (DWORD)(rows + 1) <= fit; rows++)
                ;
            put(R_DST_OFF_PITCH, single ? place(lin + (DWORD)top * pitch, 64 * bytes, bytes) : wide);
            put(R_DST_Y_X, (DWORD)x << 16 | (single ? 0 : (DWORD)top));
            put(R_DST_HEIGHT_WIDTH, (DWORD)now << 16 | (DWORD)rows);
            head = out;
            for (int r = rows; r; r--, f += from_pitch) {
                const DWORD *g = (const DWORD *)f;
                for (DWORD to_go = dwords; to_go;) {
                    DWORD n = 16 - packet;
                    if (!packet)
                        head = out++;
                    if (n > to_go)
                        n = to_go;
                    to_go -= n;
                    packet += n;
                    for (; n >= 4; n -= 4, g += 4, out += 4) {
                        DWORD a = g[0], b = g[1];
                        out[0] = a;
                        out[1] = b;
                        a = g[2];
                        b = g[3];
                        out[2] = a;
                        out[3] = b;
                    }
                    for (; n; n--)
                        *out++ = *g++;
                    *head = (packet - 1) << 16 | INDEX(R_HOST_DATA0);
                    packet &= 15;
                }
            }
        }
    }
    return TRUE;
}

static DWORD WINAPI Blt(LPDDHAL_BLTDATA d)
{
    LPDDRAWI_DDRAWSURFACE_GBL dst = d->lpDDDestSurface->lpGbl, src = NULL;
    const DWORD known = DDBLT_COLORFILL | DDBLT_DEPTHFILL | DDBLT_ROP | DDBLT_KEYSRCOVERRIDE |
                        DDBLT_ASYNC | DDBLT_WAIT | DDBLT_DONOTWAIT;
    const DWORD fills = DDBLT_COLORFILL | DDBLT_DEPTHFILL;
    const DDPIXELFORMAT *to = format_of(d->lpDDDestSurface);
    DWORD bytes = to->dwRGBBitCount / 8, yuv = yuv_format(to), code = 0;
    int w = d->rDest.right - d->rDest.left, h = d->rDest.bottom - d->rDest.top;
    DWORD dop, sop = 0;
    BOOL scaled = FALSE;
    int dx = d->rDest.left, dy = d->rDest.top, sx = 0, sy = 0, dir = 3;

    /* also when DDRAW has to do it */
    if (d->lpDDDestSurface->ddsCaps.dwCaps & DDSCAPS_TEXTURE)
        texels_change(dst->fpVidMem);
    if (yuv)
        bytes = 2;                          /* programs leave the depth out */
    if (yuv == PLANAR || (yuv && d->dwFlags & fills) || d->dwFlags & ~known || !(d->dwFlags & (fills | DDBLT_ROP)) ||
        (bytes != 1 && bytes != 2 && bytes != 4))
        return NOTHANDLED;
    dop = place(dst->fpVidMem, dst->lPitch, bytes);
    if (!(d->dwFlags & fills)) {
        const DDPIXELFORMAT *from;
        if (d->bltFX.dwROP != SRCCOPY || !d->lpDDSrcSurface)
            return NOTHANDLED;
        from = format_of(d->lpDDSrcSurface);
        if (d->lpDDSrcSurface->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) {
            const BYTE *pixels;
            src = d->lpDDSrcSurface->lpGbl;
            if (d->dwFlags & DDBLT_KEYSRCOVERRIDE || yuv || yuv_format(from) || from->dwRGBBitCount != bytes * 8 ||
                d->rSrc.right - d->rSrc.left != w || d->rSrc.bottom - d->rSrc.top != h)
                return NOTHANDLED;
            d->ddRVal = DD_OK;
            if (w <= 0 || h <= 0)
                return HANDLED;
            if (still_shown(dst->fpVidMem)) {
                d->ddRVal = DDERR_WASSTILLDRAWING;
                return HANDLED;
            }
            engine_take();
            pixels = (const BYTE *)src->fpVidMem + d->rSrc.top * src->lPitch + d->rSrc.left * (LONG)bytes;
            if (!upload(dst->fpVidMem, (DWORD)dst->lPitch, bytes, dx, dy, w, h, pixels, src->lPitch)) {
                /* Small levels and AGP memory. NOTHANDLED would not do:
                 * Windows 98 gives up on a copy that the capabilities name. */
                BYTE *at = (BYTE *)dst->fpVidMem + dy * dst->lPitch + dx * (int)bytes;
                engine_wait();
                for (; h; h--, at += dst->lPitch, pixels += src->lPitch)
                    memcpy(at, pixels, (DWORD)w * bytes);
                return HANDLED;
            }
            submit();
            return HANDLED;
        }
        if (!dop)
            return NOTHANDLED;
        code = yuv_format(from);
        /* The engine reads YUY2, and its other format is not UYVY but Y V Y U,
         * unlike the overlay's. Nothing is converted to YUV. */
        if (yuv ? code != yuv : code ? code != PACKED_YUY2 || bytes == 1 : from->dwRGBBitCount != bytes * 8)
            return NOTHANDLED;
        src = d->lpDDSrcSurface->lpGbl;
        sop = place(src->fpVidMem, src->lPitch, code ? 2 : bytes);
        sx = d->rSrc.left;
        sy = d->rSrc.top;
        if (!sop)
            return NOTHANDLED;
        scaled = d->rSrc.right - sx != w || d->rSrc.bottom - sy != h;
        if (yuv && scaled)
            return NOTHANDLED;
        if (code && !yuv)
            scaled = TRUE;                  /* converted on the way */
        if (scaled && dop == sop)           /* it may overlap */
            return NOTHANDLED;
        /* overlapping: from the end that is not overwritten first */
        if (dop == sop && (dy > sy || (dy == sy && dx > sx)))
            dir = 0;
    } else if (!dop)
        return NOTHANDLED;
    d->ddRVal = DD_OK;
    if (w <= 0 || h <= 0)
        return HANDLED;
    if (still_shown(dst->fpVidMem)) {
        d->ddRVal = DDERR_WASSTILLDRAWING;
        return HANDLED;
    }
    engine_take();
    if (in_3d)
        leave_3d();

    if (!(d->dwFlags & DDBLT_WAIT) && !has_room()) {
        d->ddRVal = DDERR_WASSTILLDRAWING;
        return HANDLED;
    }
    if (scaled) {
        if (!stretch(dop, bytes, (const RECT *)&d->rDest, src->fpVidMem, (DWORD)src->lPitch, (const RECT *)&d->rSrc,
                     d->dwFlags & DDBLT_KEYSRCOVERRIDE ? &d->bltFX.ddckSrcColorkey.dwColorSpaceLowValue : NULL, code)) {
            engine_wait();                  /* DDRAW does it with the CPU */
            return NOTHANDLED;
        }
        submit();
        return HANDLED;
    }
    need(14);
    if (!bm)
        m1->busy = 1;
    put(R_DP_PIX_WIDTH, pix_width(bytes));
    put(R_DP_MIX, 7 << 16 | 3);          /* foreground: the source; background: keep */
    put(R_DST_OFF_PITCH, dop);
    if (d->dwFlags & fills) {
        put(R_DP_SRC, 1 << 8);           /* the foreground colour */
        put(R_DP_FRGD_CLR, d->bltFX.dwFillColor);     /* dwFillDepth is the same field */
        put(R_CLR_CMP_CNTL, 0);
    } else {
        put(R_DP_SRC, 3 << 8);           /* the source rectangle */
        put(R_SRC_OFF_PITCH, sop);
        if (d->dwFlags & DDBLT_KEYSRCOVERRIDE) {
            put(R_CLR_CMP_CLR, d->bltFX.ddckSrcColorkey.dwColorSpaceLowValue);
            put(R_CLR_CMP_CNTL, 1u << 24 | 5);   /* source pixels equal to it are not drawn */
        } else
            put(R_CLR_CMP_CNTL, 0);
        if (!dir) {
            dx += w - 1; sx += w - 1;
            dy += h - 1; sy += h - 1;
        }
        put(R_SRC_Y_X, (DWORD)sx << 16 | (DWORD)sy);
        put(R_SRC_HEIGHT1_WIDTH1, (DWORD)w << 16 | (DWORD)h);
    }
    put(R_DST_CNTL, 0x20 | dir);
    put(R_DST_Y_X, (DWORD)dx << 16 | (DWORD)dy);
    put(R_DST_HEIGHT_WIDTH, (DWORD)w << 16 | (DWORD)h);  /* starts it */
    submit();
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
    overlay_lost();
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
    info->cb.UpdateOverlay        = (DWORD)UpdateOverlay;
    info->cb.SetOverlayPosition   = (DWORD)SetOverlayPosition;
    info->cb.SetColorKey          = (DWORD)SetColorKey;
    d3d_init(&info->cb);
    return 1;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, LPVOID reserved)
{
    self = inst;
    return TRUE;
}
