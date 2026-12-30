/* ATIM1DD.DLL, Direct3D: a DirectX 7 style driver (DrawPrimitives2 and
 * surface handles) for the triangle setup engine of the Rage Pro family.
 *
 * The runtime transforms and clips. A call of DrawPrimitives2 brings a list
 * of commands: states are only noted, the registers that differ are written
 * before the next triangle, and the vertices go straight into the chip's
 * three vertex slots. A vertex that is still in a slot is not sent again.
 *
 * Registers from the headers of the MIT-licensed DRM, Mesa and X.org
 * drivers.
 * SPDX-License-Identifier: MIT */
#include <initguid.h>
#include "m1hal.h"
#include <d3dhal.h>
#include "m1glhal.h"

/* missing in MinGW's headers */
struct _DDHAL_CREATESURFACEEXDATA {
    DWORD dwFlags;
    LPDDRAWI_DIRECTDRAW_LCL lpDDLcl;
    LPDDRAWI_DDRAWSURFACE_LCL lpDDSLcl;
    HRESULT ddRVal;
};
struct _DDHAL_DESTROYDDLOCALDATA {
    DWORD dwFlags;
    LPDDRAWI_DIRECTDRAW_LCL pDDLcl;
    HRESULT ddRVal;
};
struct _DDHAL_UPDATENONLOCALHEAPDATA {
    LPDDRAWI_DIRECTDRAW_GBL lpDD;
    DWORD dwHeap;
    FLATPTR fpGARTLin, fpGARTDev;
    HRESULT ddRVal;
    void *cb;
};
struct _D3DHAL_VALIDATETEXTURESTAGESTATEDATA {
    ULONG_PTR dwhContext;
    DWORD dwFlags;
    ULONG_PTR dwReserved;
    DWORD dwNumPasses;
    HRESULT ddrval;
};
#define MISC_UPDATENONLOCALHEAP 2
#define MISC2_CREATESURFACEEX   2
#define MISC2_GETDRIVERSTATE    4
#define MISC2_DESTROYDDLOCAL    8
#define CB3_VALIDATE            4
#define CB3_DRAWPRIMITIVES2     8
#define CONTEXT_BAD             0x200
#define COMMAND_UNPARSED        MAKE_DDHRESULT(3000)
typedef HRESULT (CALLBACK *PARSE_UNKNOWN)(void *command, void **next);

/* SCALE_3D_CNTL */
#define S3_EXPAND       (1u << 0)       /* 5 and 6 bit texels to the full 8 bits */
#define S3_DITHER_TABLE (1u << 1)
#define S3_DITHER       (1u << 2)
#define S3_TEXTURE      (2u << 6)
#define S3_SHADE        (3u << 6)
#define S3_BLEND        (1u << 11)
#define S3_FOG          (2u << 11)
#define S3_SATURATE     (1u << 13)      /* the source's factor at most 1 - the target's alpha */
#define S3_SRC(f)       ((DWORD)(f) << 16)
#define S3_DST(f)       ((DWORD)(f) << 19)
#define S3_REPLACE      (0u << 22)
#define S3_MODULATE     (1u << 22)
#define S3_DECAL        (2u << 22)
#define S3_LIGHT        (3u << 22)
#define S3_NO_MIPS      (1u << 24)
#define S3_MAG_LINEAR   (1u << 25)
#define S3_MIN(f)       ((DWORD)(f) << 26)  /* 1: between two levels, 2: inside one */
#define S3_TEX_ALPHA    (1u << 30)
/* TEX_CNTL */
#define TC_LOD_BIAS(n)  (n)             /* subtracted from the level, in sixteenths */
#define TC_FACTOR(n)    ((DWORD)(n) << 4)   /* of the second texture when blending, in sixteenths */
#define TC_COMPOSITE    (1u << 8)
#define TC_COMBINE(n)   ((DWORD)(n) << 9)   /* 0 blend, 1 modulate, 2 add after lighting */
#define TC_C_MIN_LINEAR (1u << 11)
#define TC_C_MAG_LINEAR (1u << 12)
#define TC_C_ALPHA      (1u << 13)
#define TC_CLAMP_S      (1u << 17)
#define TC_CLAMP_T      (1u << 18)
#define TC_AGP          (1u << 20)      /* the texels are in AGP memory, of both textures */
#define TC_FLUSH        (1u << 23)
#define TC_WHOLE_CACHE  (1u << 30)      /* also the half where the palette is */
#define TC_C_CLAMP_S    (1u << 24)
#define TC_C_CLAMP_T    (1u << 25)
#define TC_SECOND_STW   (1u << 31)
/* ALPHA_TST_CNTL */
#define AT_ENABLE       (1u << 0)
#define AT_OUR_ALPHA    (1u << 12)
#define AT_SPECULAR     (1u << 31)

#define LEVELS 11                       /* 1024 to 1 */

void *memset(void *d, int c, size_t n)
{
    BYTE *p = d;
    __asm__ volatile("rep stosb" : "+D"(p), "+c"(n) : "a"(c) : "memory");
    return d;
}
void *memcpy(void *d, const void *s, size_t n)
{
    void *p = d;
    DWORD w = n / 4;
    __asm__ volatile("rep movsl" : "+D"(p), "+S"(s), "+c"(w) : : "memory");
    w = n & 3;
    __asm__ volatile("rep movsb" : "+D"(p), "+S"(s), "+c"(w) : : "memory");
    return d;
}

/* ------------------------------------------------------------ formats */

#define CI8 2                           /* numbers of colours in a palette */
#define RGB332 7
#define ONE_BYTE(chip) ((chip) == CI8 || (chip) == RGB332)
typedef struct { DWORD bits, a, r, g, b, chip; } FORMAT;
static const FORMAT texture_formats[] = {
    { 16, 0,          0xF800,   0x07E0, 0x001F, 4 },
    { 16, 0,          0x7C00,   0x03E0, 0x001F, 3 },
    { 16, 0x8000,     0x7C00,   0x03E0, 0x001F, 3 },
    { 16, 0xF000,     0x0F00,   0x00F0, 0x000F, 15 },
    { 32, 0xFF000000, 0xFF0000, 0xFF00, 0x00FF, 6 },
    { 32, 0,          0xFF0000, 0xFF00, 0x00FF, 6 },
    { 8,  0,          0xE0,     0x1C,   0x03,   7 },
    { 8,  0,          0,        0,      0,      CI8 },
};
#define NFORMATS (sizeof texture_formats / sizeof *texture_formats)

static const FORMAT *find_format(const DDPIXELFORMAT *p)
{
    if (!(p->dwFlags & DDPF_RGB) || p->dwFlags & (DDPF_FOURCC | DDPF_ZBUFFER))
        return NULL;
    if (p->dwFlags & DDPF_PALETTEINDEXED8)
        return p->dwRGBBitCount == 8 ? &texture_formats[NFORMATS - 1] : NULL;
    for (DWORD i = 0; i < NFORMATS - 1; i++) {
        const FORMAT *f = &texture_formats[i];
        if (f->bits == p->dwRGBBitCount && f->r == p->dwRBitMask && f->g == p->dwGBitMask && f->b == p->dwBBitMask &&
            f->a == (p->dwFlags & DDPF_ALPHAPIXELS ? p->dwRGBAlphaBitMask : 0))
            return f;
    }
    return NULL;
}

static DDPIXELFORMAT screen;

const DDPIXELFORMAT *format_of(LPDDRAWI_DDRAWSURFACE_LCL s)
{
    if (s->dwFlags & DDRAWISURF_HASPIXELFORMAT)
        return &s->lpGbl->ddpfSurface;
    if (screen.dwRGBBitCount != m1->bpp) {
        screen.dwSize = sizeof screen;
        screen.dwFlags = DDPF_RGB | (m1->bpp == 8 ? DDPF_PALETTEINDEXED8 : 0);
        screen.dwRGBBitCount = m1->bpp;
        screen.dwRBitMask = m1->bpp == 16 ? 0xF800 : 0xFF0000;
        screen.dwGBitMask = m1->bpp == 16 ? 0x07E0 : 0x00FF00;
        screen.dwBBitMask = m1->bpp == 16 ? 0x001F : 0x0000FF;
    }
    return &screen;
}

/* the chip's number for a format it can draw to, or 0 */
static DWORD target_format(const DDPIXELFORMAT *p)
{
    const FORMAT *f = find_format(p);
    return f && (f->chip == 4 || f->chip == 3 || f->chip == 6) ? f->chip : 0;
}

BOOL d3d_can_create(LPDDSURFACEDESC s)
{
    const DDPIXELFORMAT *p = &s->ddpfPixelFormat;
    if (s->ddsCaps.dwCaps & DDSCAPS_ZBUFFER) {
        if (s->dwFlags & DDSD_PIXELFORMAT)
            return p->dwFlags & DDPF_ZBUFFER && !(p->dwFlags & DDPF_STENCILBUFFER) && p->dwZBufferBitDepth == 16;
        return !(s->dwFlags & DDSD_ZBUFFERBITDEPTH) || s->dwZBufferBitDepth == 16;
    }
    if (!(s->dwFlags & DDSD_PIXELFORMAT))
        return m1->bpp != 8;
    if (s->ddsCaps.dwCaps & DDSCAPS_TEXTURE && !find_format(p))
        return FALSE;
    return !(s->ddsCaps.dwCaps & DDSCAPS_3DDEVICE) || target_format(p);
}

/* ----------------------------------------------------------- surfaces */

/* What a handle stands for. Handles are small numbers that each DirectDraw
 * object of each process counts for itself; they are kept in pages. */
typedef struct {
    LPDDRAWI_DDRAWSURFACE_LCL lcl;
    BYTE chip;                  /* the texture format; 0: no texture for the chip */
    BYTE alpha;                 /* the format has alpha */
    BYTE lw, lh, size;          /* log2 of width, height and the larger one */
    BYTE levels;                /* that the chip can use */
    BYTE close;                 /* that lie one behind the other */
    BYTE agp;                   /* in AGP memory: offsets from AGP_BASE */
    DWORD ofs[LEVELS];
    WORD palette;               /* the number in palettes[], + 1 */
    BYTE chain[2];              /* where find_chain() last found its copies, + 1; NO_CHAIN; 0: not known */
} SURF;                         /* 64 bytes */
#define PAGES 128
static struct { LPDDRAWI_DIRECTDRAW_LCL dd; DWORD pid, first, used; } pages[PAGES];
static SURF surfs[PAGES][256];
static BYTE page_at[64];        /* where the page of these handles was last */
static DWORD tick;

static void invalidate_wide(int n);
#include "m1pal.h"

static SURF *find_surf(LPDDRAWI_DIRECTDRAW_LCL dd, DWORD pid, DWORD handle)
{
    DWORD first = handle & ~255u;
    BYTE *at = &page_at[handle >> 8 & 63];
    int i = *at;
    if (pages[i].first != first || pages[i].dd != dd || pages[i].pid != pid) {
        for (i = 0; pages[i].first != first || pages[i].dd != dd || pages[i].pid != pid;)
            if (++i == PAGES)
                return NULL;
        *at = (BYTE)i;
    }
    pages[i].used = ++tick;
    return &surfs[i][handle & 255];
}

/* a new page; when all are taken, the one not used for the longest time */
static SURF *add_surf(LPDDRAWI_DIRECTDRAW_LCL dd, DWORD pid, DWORD handle)
{
    int n = 0;
    SURF *s = find_surf(dd, pid, handle);
    if (s)
        return s;
    for (int i = 1; i < PAGES; i++)
        if (pages[i].used < pages[n].used)
            n = i;
    if (pages[n].dd)
        for (int i = 0; i < 256; i++)
            if (surfs[n][i].palette)
                bind_palette(&surfs[n][i].palette, 0);
    memset(surfs[n], 0, sizeof surfs[n]);
    pages[n].dd = dd;
    pages[n].pid = pid;
    pages[n].first = handle & ~255u;
    pages[n].used = ++tick;
    return &surfs[n][handle & 255];
}

static LPDDRAWI_DDRAWSURFACE_LCL next_level(LPDDRAWI_DDRAWSURFACE_LCL s)
{
    for (LPATTACHLIST a = s->lpAttachList; a; a = a->lpLink) {
        LPDDRAWI_DDRAWSURFACE_LCL n = a->lpAttached;
        if (n && n->ddsCaps.dwCaps & DDSCAPS_TEXTURE &&
            (n->lpGbl->wWidth < s->lpGbl->wWidth || n->lpGbl->wHeight < s->lpGbl->wHeight))
            return n;
    }
    return NULL;
}

static int log2_of(DWORD n)
{
    int l = 0;
    while (n >>= 1)
        l++;
    return l;
}

/* the textures in AGP memory: where programs see them, and the chip */
static struct { DWORD lin, dev, size, base, ofs; } agp;

/* AGP_BASE gets the smallest aligned range with the whole heap in it. */
void agp_start(void)
{
    DWORD range = 4u << 20, bits = 0x3F;
    if (!agp.size)
        return;
    while (range < 256u << 20 && (agp.dev ^ (agp.dev + agp.size - 1)) & ~(range - 1)) {
        range *= 2;
        bits = bits << 1 & 0x3F;
    }
    agp.base = agp.dev & ~(range - 1);
    agp.ofs = agp.dev - agp.base;
    wr(R_AGP_BASE, agp.base);
    wr(R_AGP_CNTL, bits);
}

static void describe(SURF *s, LPDDRAWI_DDRAWSURFACE_LCL l)
{
    const FORMAT *f = find_format(format_of(l));
    DWORD w = l->lpGbl->wWidth, h = l->lpGbl->wHeight, end = 0;

    if (s->lcl != l)
        bind_palette(&s->palette, 0);
    s->lcl = l;
    s->chip = s->levels = s->close = s->agp = s->chain[0] = s->chain[1] = 0;
    if (!f || !(l->ddsCaps.dwCaps & DDSCAPS_TEXTURE) || !w || !h || w > 1024 || h > 1024 || w & (w - 1) || h & (h - 1))
        return;
    s->lw = log2_of(w);
    s->lh = log2_of(h);
    s->size = s->lw > s->lh ? s->lw : s->lh;
    s->alpha = f->a != 0;
    for (; l && s->levels < LEVELS; l = next_level(l), w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1) {
        LPDDRAWI_DDRAWSURFACE_GBL g = l->lpGbl;
        DWORD ofs = g->fpVidMem - m1->fb_lin;
        BOOL far_off = g->fpVidMem - agp.lin < agp.size;
        if (far_off)
            ofs = g->fpVidMem - agp.lin + agp.ofs;
        if (!s->levels)
            s->agp = far_off;
        /* the chip has no pitch for textures: the rows must lie close */
        if (g->wWidth != w || g->wHeight != h || (DWORD)g->lPitch != w * f->bits / 8 ||
            (!far_off && ofs >= m1->vram) || far_off != s->agp || ofs & 7)
            break;
        if (s->close == s->levels && (!s->levels || ofs == end))
            s->close++;
        end = ofs + h * (DWORD)g->lPitch;
        s->ofs[s->levels++] = ofs;
    }
    if (s->levels)
        s->chip = f->chip;
}

static struct context3d *owner; /* whose states the registers hold */

/* Windows 98 calls once for a chain: what is attached has handles of its own. */
static void remember(LPDDRAWI_DIRECTDRAW_LCL dd, DWORD pid, LPDDRAWI_DDRAWSURFACE_LCL l, int depth)
{
    DWORD h = l->lpSurfMore->dwSurfaceHandle;
    if (h)
        describe(add_surf(dd, pid, h), l);
    if (depth < 16)
        for (LPATTACHLIST a = l->lpAttachList; a; a = a->lpLink)
            if (a->lpAttached && a->lpAttached != l)
                remember(dd, pid, a->lpAttached, depth + 1);
}

static DWORD WINAPI CreateSurfaceEx(LPDDHAL_CREATESURFACEEXDATA d)
{
    remember(d->lpDDLcl, GetCurrentProcessId(), d->lpDDSLcl, 0);
    owner = NULL;
    texels_change(0);
    d->ddRVal = DD_OK;
    return HANDLED;
}

/* DDRAW's heap manager (dmemmgr.h) */
#define IN_AGP(l)       ((l)->ddsCaps.dwCaps & DDSCAPS_NONLOCALVIDMEM)

static LPVIDMEM heap_of(LPDDRAWI_DIRECTDRAW_GBL dd, BOOL nonlocal)
{
    for (DWORD i = 0; i < dd->vmiData.dwNumHeaps; i++)
        if (!(dd->vmiData.pvmList[i].dwFlags & VIDMEM_ISNONLOCAL) == !nonlocal)
            return &dd->vmiData.pvmList[i];
    return NULL;
}

/* The chip has one field for the smallest level of both textures of a
 * triangle. A light map has one level, and the texture under it would lose
 * its small ones: the light map gets a copy that has them too, in one block
 * in the same kind of memory. Like the texture itself seen from afar, they
 * have every second texel of the level above. With little memory left, the
 * copy starts at half the size.
 *
 * The other copies here (wide) are of textures with a palette, in 16 bits a
 * texel. The chip draws two textures at once only when both have one or
 * neither, and it has room for one palette. */
#define CHAINS 128
static struct { SURF copy; LPDDRAWI_DDRAWSURFACE_LCL of; DWORD lin; LPVIDMEM heap; BOOL old, wide; } chains[CHAINS];
static BOOL no_chains;          /* the memory was full: not before some is freed */

static void free_chain(int i)
{
    if (!chains[i].of)
        return;
    submit();
    engine_wait();
    VidMemFree(chains[i].heap->lpHeap, chains[i].lin);
    chains[i].of = NULL;
}

static BOOL free_chains(void)
{
    BOOL any = FALSE;
    for (int i = 0; i < CHAINS; i++)
        if (chains[i].of) {
            free_chain(i);
            any = TRUE;
        }
    owner = NULL;
    return any;
}

#define NO_CHAIN 255
static int find_chain(SURF *t, BOOL wide)
{
    int i = t->chain[wide] - 1;
    if (i == NO_CHAIN - 1 || (i >= 0 && chains[i].of == t->lcl && chains[i].wide == wide))
        return i == NO_CHAIN - 1 ? -1 : i;
    for (i = 0; i < CHAINS; i++)
        if (chains[i].of == t->lcl && chains[i].wide == wide)
            break;
    t->chain[wide] = i < CHAINS ? (BYTE)(i + 1) : NO_CHAIN;
    return i < CHAINS ? i : -1;
}

/* Textures are placed here and not by DDRAW: the chip wants each level at a
 * multiple of 8 bytes and its rows close together, while DDRAW gives rows of
 * at least 8 bytes, or puts what follows a level of 4 bytes 4 bytes further.
 * A chain gets one block. The chip's own memory is the faster one: DDRAW
 * asks for AGP memory first, and gets it when the other is full.
 *
 * dwReserved1 marks a surface as ours; the first of a chain has the block.
 * Pictures in YUV have a block each. */
DWORD WINAPI CreateSurface(LPDDHAL_CREATESURFACEDATA d)
{
    LPDDRAWI_DDRAWSURFACE_LCL l = d->lplpSList[0];
    ALIGNMENT a = { 8, 8, { 0, 0 } };
    DWORD bits = format_of(l)->dwRGBBitCount, all = 0, caps = l->ddsCaps.dwCaps;
    FLATPTR p = 0;
    LPVIDMEM heap = NULL;
    BOOL nonlocal;

    d->ddRVal = DD_OK;
    if (!(caps & (DDSCAPS_TEXTURE | DDSCAPS_SYSTEMMEMORY)) && yuv_format(format_of(l))) {
        yuv_place(d, heap_of(d->lpDD, FALSE));
        return HANDLED;
    }
    if (!(caps & DDSCAPS_TEXTURE) || caps & (DDSCAPS_SYSTEMMEMORY | DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP) || !bits)
        return NOTHANDLED;
    for (DWORD i = 0; i < d->dwSCnt; i++) {
        LPDDRAWI_DDRAWSURFACE_GBL g = d->lplpSList[i]->lpGbl;
        all += (g->wWidth * bits / 8 * g->wHeight + 7) & ~7u;
    }
again:
    for (nonlocal = 0; nonlocal < 2 && !p; nonlocal++) {
        if (nonlocal && (!agp.size || caps & (DDSCAPS_LOCALVIDMEM | DDSCAPS_3DDEVICE)))
            break;
        heap = heap_of(d->lpDD, nonlocal);
        if (heap)
            p = HeapVidMemAllocAligned(heap, all, 1, &a, NULL);
    }
    if (!p) {
        no_chains = 1;
        if (free_chains())
            goto again;
        d->ddRVal = DDERR_OUTOFVIDEOMEMORY;
        return HANDLED;
    }
    nonlocal--;
    for (DWORD i = 0, at = p; i < d->dwSCnt; i++) {
        LPDDRAWI_DDRAWSURFACE_LCL n = d->lplpSList[i];
        LPDDRAWI_DDRAWSURFACE_GBL g = n->lpGbl;
        g->lPitch = (LONG)(g->wWidth * bits / 8);
        g->fpVidMem = at;
        g->lpVidMemHeap = heap->lpHeap;
        g->dwReserved1 = i ? 1 : p;
        n->ddsCaps.dwCaps &= ~(DDSCAPS_LOCALVIDMEM | DDSCAPS_NONLOCALVIDMEM);
        n->ddsCaps.dwCaps |= nonlocal ? DDSCAPS_NONLOCALVIDMEM : DDSCAPS_LOCALVIDMEM;
        at += ((DWORD)g->lPitch * g->wHeight + 7) & ~7u;
    }
    d->lpDDSurfaceDesc->lPitch = l->lpGbl->lPitch;
    d->lpDDSurfaceDesc->dwFlags |= DDSD_PITCH;
    return HANDLED;
}

/* ----------------------------------------------------------- contexts */

#define STATES 256
#define STAGE_STATES 32
#define ALPHA_OLD 0x100         /* our own ALPHAOP: the texture's alpha if it has any, else the vertex's */
typedef struct context3d {
    DWORD id;                   /* what the runtime knows it by; 0: free */
    DWORD pid, used;
    LPDDRAWI_DIRECTDRAW_LCL dd;
    LPDDRAWI_DDRAWSURFACE_LCL rt, zb;
    int vx, vy, vw, vh;         /* the viewport */
    DWORD rs[STATES];
    DWORD tss[2][STAGE_STATES];
    BOOL dithers;               /* also when the program has not asked */
    BOOL opengl;                /* never does: glDisable(GL_DITHER) counts, and so do glDrawPixels' values */
} CONTEXT3D;
#define CONTEXTS 32
static CONTEXT3D contexts[CONTEXTS];
static DWORD next_id;

static BOOL drawable(LPDDRAWI_DDRAWSURFACE_LCL l)
{
    return l && target_format(format_of(l)) && l->lpGbl->fpVidMem - m1->fb_lin < m1->vram;
}

static DWORD WINAPI ContextCreate(LPD3DHAL_CONTEXTCREATEDATA d)
{
    CONTEXT3D *c = &contexts[0];
    for (int i = 0; i < CONTEXTS; i++) {
        if (!contexts[i].id) {
            c = &contexts[i];
            break;
        }
        if (contexts[i].used < c->used)
            c = &contexts[i];
    }
    if (!drawable(d->lpDDSLcl)) {
        d->ddrval = DDERR_INVALIDPIXELFORMAT;
        return HANDLED;
    }
    if (owner == c)
        owner = NULL;
    memset(c, 0, sizeof *c);
    c->id = ++next_id * CONTEXTS + (DWORD)(c - contexts);
    c->pid = GetCurrentProcessId();
    c->used = ++tick;
    c->dd = d->lpDDLcl;
    c->rt = d->lpDDSLcl;
    c->zb = d->lpDDSZLcl;
    c->vw = c->rt->lpGbl->wWidth;
    c->vh = c->rt->lpGbl->wHeight;
    c->rs[D3DRENDERSTATE_ZENABLE] = c->zb != NULL;
    c->rs[D3DRENDERSTATE_ZWRITEENABLE] = 1;
    c->rs[D3DRENDERSTATE_ZFUNC] = D3DCMP_LESSEQUAL;
    c->rs[D3DRENDERSTATE_FILLMODE] = D3DFILL_SOLID;
    c->rs[D3DRENDERSTATE_SHADEMODE] = D3DSHADE_GOURAUD;
    c->rs[D3DRENDERSTATE_CULLMODE] = D3DCULL_CCW;
    c->rs[D3DRENDERSTATE_SRCBLEND] = D3DBLEND_ONE;
    c->rs[D3DRENDERSTATE_DESTBLEND] = D3DBLEND_ZERO;
    c->rs[D3DRENDERSTATE_ALPHAFUNC] = D3DCMP_ALWAYS;
    c->rs[D3DRENDERSTATE_TEXTUREPERSPECTIVE] = 1;
    c->rs[D3DRENDERSTATE_TEXTUREFACTOR] = 0xFFFFFFFF;
    for (int s = 0; s < 2; s++) {
        DWORD *t = c->tss[s];
        t[D3DTSS_COLOROP] = s ? D3DTOP_DISABLE : D3DTOP_MODULATE;
        t[D3DTSS_ALPHAOP] = s ? D3DTOP_DISABLE : D3DTOP_SELECTARG1;
        t[D3DTSS_COLORARG1] = t[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        t[D3DTSS_COLORARG2] = t[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
        t[D3DTSS_ADDRESSU] = t[D3DTSS_ADDRESSV] = D3DTADDRESS_WRAP;
        t[D3DTSS_MAGFILTER] = D3DTFG_POINT;
        t[D3DTSS_MINFILTER] = D3DTFN_POINT;
        t[D3DTSS_MIPFILTER] = D3DTFP_NONE;
    }
    d->dwhContext = c->id;
    d->ddrval = DD_OK;
    return HANDLED;
}

static CONTEXT3D *find_context(ULONG_PTR id)
{
    CONTEXT3D *c = &contexts[id % CONTEXTS];
    return id && c->id == id ? c : NULL;
}

static void free_context(CONTEXT3D *c)
{
    c->id = 0;
    if (owner == c)
        owner = NULL;
}

static DWORD WINAPI ContextDestroy(LPD3DHAL_CONTEXTDESTROYDATA d)
{
    CONTEXT3D *c = find_context(d->dwhContext);
    if (c)
        free_context(c);
    d->ddrval = DD_OK;
    return HANDLED;
}

static DWORD WINAPI ContextDestroyAll(LPD3DHAL_CONTEXTDESTROYALLDATA d)
{
    for (int i = 0; i < CONTEXTS; i++)
        if (contexts[i].pid == d->dwPID)
            free_context(&contexts[i]);
    d->ddrval = DD_OK;
    return HANDLED;
}

DWORD WINAPI DestroySurface(LPDDHAL_DESTROYSURFACEDATA d)
{
    LPDDRAWI_DDRAWSURFACE_LCL l = d->lpDDSurface;
    DWORD pid = GetCurrentProcessId();

    overlay_hide(l);
    for (int i = 0; i < CONTEXTS; i++) {
        CONTEXT3D *c = &contexts[i];
        if (c->id && c->pid == pid && (c->rt == l || c->zb == l)) {
            if (c->rt == l)
                c->rt = NULL;
            if (c->zb == l)
                c->zb = NULL;
            if (owner == c)
                owner = NULL;
        }
    }
    no_chains = 0;
    for (int i = 0; i < CHAINS; i++)
        if (chains[i].of == l) {
            free_chain(i);
            owner = NULL;
        }
    /* the handle may be gone already */
    if (l->ddsCaps.dwCaps & (DDSCAPS_TEXTURE | DDSCAPS_ZBUFFER | DDSCAPS_3DDEVICE))
        for (int i = 0; i < PAGES; i++)
            if (pages[i].dd && pages[i].pid == pid)
                for (int n = 0; n < 256; n++)
                    if (surfs[i][n].lcl == l) {
                        bind_palette(&surfs[i][n].palette, 0);
                        surfs[i][n].lcl = NULL;
                        surfs[i][n].chip = 0;
                        owner = NULL;
                    }
    d->ddRVal = DD_OK;
    if (!l->lpGbl->dwReserved1)
        return NOTHANDLED;      /* DDRAW frees the memory */
    if (l->lpGbl->dwReserved1 != 1) {
        LPVIDMEM heap = heap_of(d->lpDD, IN_AGP(l) != 0);
        if (heap)
            VidMemFree(heap->lpHeap, l->lpGbl->dwReserved1);
    }
    l->lpGbl->dwReserved1 = 0;
    return HANDLED;
}

static DWORD WINAPI DestroyDDLocal(LPDDHAL_DESTROYDDLOCALDATA d)
{
    DWORD pid = GetCurrentProcessId();
    for (int i = 0; i < PAGES; i++)
        if (pages[i].dd == d->pDDLcl && pages[i].pid == pid) {
            pages[i].dd = NULL;
            pages[i].used = 0;
        }
    drop_palettes(d->pDDLcl, pid);
    d->ddRVal = DD_OK;
    return HANDLED;
}

/* ---------------------------------------------------------- registers */

int in_3d;
static int texels_changed;      /* the chip may still have old ones */

/* the registers that triangles need, with what they hold */
enum { DST, ZBUF, SC_X, SC_Y, WIDTHS, SRC, MIX, SCALE3D, ZCNTL, ALPHA, FOG, TEXCNTL, TEXSIZE, TEX2, KEYCLR, KEYMASK, KEY,
       SETUP, DIRS, TEXOFS, NREGS = TEXOFS + LEVELS };
static const WORD reg_of[TEXOFS] = {
    R_DST_OFF_PITCH, R_Z_OFF_PITCH, R_SC_LEFT_RIGHT, R_SC_TOP_BOTTOM, R_DP_PIX_WIDTH, R_DP_SRC, R_DP_MIX,
    R_SCALE_3D_CNTL, R_Z_CNTL, R_ALPHA_TST_CNTL, R_DP_FRGD_CLR, R_TEX_CNTL, R_TEX_SIZE_PITCH,
    R_SECONDARY_TEX_OFF, R_CLR_CMP_CLR, R_CLR_CMP_MASK, R_CLR_CMP_CNTL, R_SETUP_CNTL, R_DST_CNTL,
};
static DWORD held[NREGS];
static DWORD known;             /* bit n: held[n] is what the register holds */

static inline void set(int n, DWORD v)
{
    if (held[n] == v && known >> n & 1)
        return;
    need(1);
    put(n < TEXOFS ? reg_of[n] : (DWORD)R_TEX_OFF(n - TEXOFS), v);
    held[n] = v;
    known |= 1u << n;
}

/* back to what the blits in atim1dd.c expect */
void leave_3d(void)
{
    need(7);
    put(R_SCALE_3D_CNTL, 0);
    put(R_Z_CNTL, 0);
    put(R_ALPHA_TST_CNTL, 0);
    put(R_TEX_CNTL, 0);
    put(R_CLR_CMP_MASK, 0xFFFFFFFF);
    put(R_SC_LEFT_RIGHT, 4095u << 16);
    put(R_SC_TOP_BOTTOM, 16383u << 16);
    in_3d = 0;
    owner = NULL;
}

/* The chip has room for one palette, in one half of its texture cache, and
 * it gets there as texels do: the scaler reads the image of one, 32 bytes a
 * pixel, and writes nothing. It waits its turn among the triangles, so that
 * nobody has to wait for the engine. These are the values of ATI's DirectX
 * 5 driver, as 86Box's doc/hardware/ati-ragepro-palettes.md gives them. */
static DWORD target_widths, depth_place;        /* for the surfaces drawn to */
static BYTE slot_read[M1_MOST_PALETTES];     /* the engine may still have to read it */
static int next_slot;

/* a mode was set: the video memory and the chip have others */
void palettes_lost(void)
{
    loaded = 0;
    memset(slot_has, 0, sizeof slot_has);
    memset(slot_of, 0, sizeof slot_of);
}

static DWORD palette_image(int n)
{
    int s = slot_of[n] - 1;
    DWORD at = m1->vram - M1_PALETTE_ROOM(m1);
    volatile DWORD *to;
    const WORD *c = colours_of[n];

    if (s < 0) {
        s = next_slot;
        next_slot = (next_slot + 1) % (int)M1_PALETTES(m1);
        if (slot_read[s]) {
            submit();
            engine_wait();
            memset(slot_read, 0, sizeof slot_read);
        }
        if (slot_has[s])
            slot_of[slot_has[s] - 1] = 0;
        slot_has[s] = n + 1;
        slot_of[n] = (BYTE)(s + 1);
        to = (volatile DWORD *)(m1->fb_lin + at + (DWORD)s * 2048);
        for (int i = 0; i < 128; i++) {
            DWORD low = c[i] * 0x10001u, high = c[i + 128] * 0x10001u;
            to[2 * i] = to[2 * i + 257] = low;
            to[2 * i + 1] = to[2 * i + 256] = high;
        }
    }
    slot_read[s] = 1;
    return at + (DWORD)s * 2048;
}

static const BYTE lost[] = { WIDTHS, SCALE3D, ZCNTL, ALPHA, KEY, DIRS, TEXCNTL, TEXOFS, TEXOFS + 7, TEXOFS + 8 };

static void load_palette(int n)
{
    DWORD at;
    if (!n || loaded == n || !M1_HAS_ROOM(m1))
        return;
    at = palette_image(n - 1);
    need(26);
    put(R_DP_SRC, 0x505);
    put(R_DST_CNTL, 0x8E023);
    put(R_DP_PIX_WIDTH, 8u << 28 | (target_widths ? target_widths : 0x40404));
    put(R_DP_WRITE_MASK, 0);
    put(R_Z_CNTL, 0);
    put(R_ALPHA_TST_CNTL, 0);
    put(R_CLR_CMP_CNTL, 0);
    put(R_SC_LEFT_RIGHT, 4095u << 16);
    put(R_SC_TOP_BOTTOM, 16383u << 16);
    put(R_SCALE_3D_CNTL, 0x40);
    put(R_TEX_CNTL, TC_WHOLE_CACHE | TC_FLUSH);
    put(R_SCALE_OFF, at + 4);
    put(R_SCALE_PITCH, 0x3FC);
    put(R_SCALE_WIDTH, 0x400);
    put(R_SCALE_HEIGHT, 2);
    put(R_SCALE_X_INC, 32u << 16);
    put(R_SCALE_Y_INC, 1u << 16);
    put(R_SCALE_HACC, 0);
    put(R_SCALE_VACC, 0x8000);
    put(R_DST_Y_X, 0);
    put(R_DST_HEIGHT_WIDTH, 32u << 16 | 1);     /* starts it */
    put(R_DP_WRITE_MASK, 0xFFFFFFFF);
    put(R_TEX_CNTL, TC_FLUSH);
    if (in_3d) {
        put(R_SC_LEFT_RIGHT, held[SC_X]);
        put(R_SC_TOP_BOTTOM, held[SC_Y]);
    }
    for (unsigned i = 0; i < sizeof lost; i++)
        known &= ~(1u << lost[i]);
    loaded = n;
}

/* ------------------------------------------------- states to registers */

/* how vertices are taken and sent */
#define V_TEXTURE   1           /* S T W */
#define V_TEXTURE2  2
#define V_SPECULAR  4
#define V_Z         8
#define V_MIXED     16          /* the colours need arithmetic, see colours() */
#define V_AFFINE    32          /* W is 1; only choose() adds it */
static struct {
    DWORD how;
    DWORD xor, and, or;         /* the vertex colour's bits */
    DWORD add_xor, add_and, add_or;     /* and those of the colour that is added */
    int ocolor, ospecular, ouv, ouv2;   /* offsets in the vertex; 0: it has none */
    int from;                   /* the first of a vertex's registers that is sent */
    float nearer;               /* ZBIAS. The chip has none: triangle() moves the depths */
    BOOL nothing;               /* no pixel can be drawn */
    BOOL flat, affine;
    BOOL white;                 /* the vertex has no colour: ocolor is any dword */
    BOOL twice, add, fogged, specular;  /* for V_MIXED */
    BOOL mix;                   /* the texture's weight is a constant or the vertex's alpha, the added colour has the rest */
    DWORD weight_and, weight_xor;       /* from the vertex's colour */
    BOOL table_fog;             /* the fog comes from the depth */
    DWORD cull;                 /* 0 none, 1 clockwise, 2 the others */
    DWORD cull_mask, cull_sign; /* the same for the sign of the area */
    DWORD fog;
} vs;

static DWORD fvf, stride;       /* of the vertices at hand */
/* What changed since the registers were set: nothing, the first texture,
 * states that say what becomes of a finished pixel, or anything else. */
#define FRESH       0
#define NEW_TEXTURE 1
#define NEW_PIXELS  2
#define STALE       4
static DWORD stale;
static BOOL fogs;               /* prepare() found fog, */
static BOOL alpha_read;         /* wants the texture's alpha when a test or blending needs it, */
static BOOL alpha_wanted;       /* and one of them did */
static DWORD filling;           /* they are set for clear_rect() with so many bytes a pixel; 0: not */
static BOOL moved;              /* also where they draw: the surfaces or the viewport */
static SURF *bound;             /* the only texture, when another like it can take its place */
static DWORD at_target, at_depth;       /* where the surfaces drawn to were */

static const BYTE test_of[9] = { 7, 0, 1, 3, 2, 5, 6, 4, 7 };   /* by D3DCMP */

static DWORD test(DWORD cmp) { return test_of[cmp < 9 ? cmp : 8]; }

/* the chip's blend factors by D3DBLEND: of our colour, and of the target's */
static const BYTE src_factor[14] = { 1, 0, 1, 1, 0, 4, 5, 6, 7, 2, 3, 4, 4, 5 };
static const BYTE dst_factor[14] = { 0, 0, 1, 2, 3, 4, 5, 6, 7, 1, 0, 0, 5, 4 };

/* what a stage's operation takes: the texture, the vertex's (or constant)
 * colour, their product and so on */
enum { VERTEX, TEXEL, PRODUCT, PRODUCT2, SUM, DECAL, SMOOTH, WEIGHED };

static int kind(DWORD op, DWORD a1, DWORD a2, DWORD *other)
{
    BOOL t1 = (a1 & 15) == D3DTA_TEXTURE, t2 = (a2 & 15) == D3DTA_TEXTURE;
    *other = t1 ? a2 : a1;
    switch (op) {
    case D3DTOP_DISABLE:
        *other = D3DTA_DIFFUSE;
        return VERTEX;
    case D3DTOP_SELECTARG1:
        *other = a1;
        return t1 ? TEXEL : VERTEX;
    case D3DTOP_SELECTARG2:
        *other = a2;
        return t2 ? TEXEL : VERTEX;
    }
    if (t1 && t2)
        return TEXEL;
    if (!t1 && !t2)
        return VERTEX;
    switch (op) {
    case D3DTOP_MODULATE2X: case D3DTOP_MODULATE4X:
        return PRODUCT2;
    case D3DTOP_ADD: case D3DTOP_ADDSIGNED:
        return SUM;
    case D3DTOP_ADDSMOOTH:              /* a + b - a * b */
        return SMOOTH;
    case D3DTOP_BLENDFACTORALPHA: case D3DTOP_BLENDDIFFUSEALPHA:
        return WEIGHED;
    case D3DTOP_BLENDTEXTUREALPHA: case D3DTOP_BLENDTEXTUREALPHAPM:
        return t1 ? DECAL : PRODUCT;
    }
    return PRODUCT;
}

/* the vertex colour's masks for an argument, in the bits of part */
static void argument(DWORD arg, DWORD factor, DWORD part)
{
    if ((arg & 15) == D3DTA_TFACTOR) {
        vs.and &= ~part;
        vs.or = (vs.or & ~part) | (factor & part);
        if (arg & D3DTA_COMPLEMENT)
            vs.or ^= part;
    } else if (arg & D3DTA_COMPLEMENT)
        vs.xor |= part;
}
static void ones(DWORD part) { vs.or |= part; }
static void add_it(void)        /* the colour as it is now, as the specular one */
{
    vs.add = 1;
    vs.add_xor = vs.xor;
    vs.add_and = vs.and;
    vs.add_or = vs.or;
}
static void zeros(DWORD part) { vs.and &= ~part; vs.or &= ~part; }
#define RGB_BITS 0x00FFFFFFu
#define A_BITS   0xFF000000u

static BOOL two_textures(DWORD op)
{
    return op == D3DTOP_MODULATE || op == D3DTOP_MODULATE2X || op == D3DTOP_ADD || op == D3DTOP_BLENDTEXTUREALPHA ||
           op == D3DTOP_BLENDFACTORALPHA;
}

static SURF *texture(const CONTEXT3D *c, int stage)
{
    DWORD h = c->tss[stage][D3DTSS_TEXTUREMAP];
    SURF *t = h ? find_surf(c->dd, c->pid, h) : NULL;
    return t && t->chip && fvf >> 8 & 15 ? t : NULL;
}

/* What the two stages come to, for the colour or for the alpha. The chip has
 * one operation of a texture and the vertex's colour, and one of the result
 * with a second texture. */
typedef struct {
    int tex;                    /* the stage whose texture the first operation takes */
    DWORD op, a1, a2;           /* that operation */
    DWORD second;               /* the operation with stage 1's texture, or DISABLE */
    BOOL flip;                  /* stage 1's texture is its second argument */
    BOOL off;                   /* it is not quite what the stages say */
} STEPS;
typedef struct {
    STEPS colour, alpha;
    SURF *t[2];
    int ckind, akind;           /* what light() makes of them, and the arguments that are colours */
    DWORD carg, aarg;
} PLANS;
/* The last one, for the context `owner`: most changes of states leave the
 * stages alone. Another texture on a stage that had one changes only t[]. */
static PLANS now;
static BOOL replan;
static BYTE remap;              /* bits: stages with another texture */

#define IS(arg, what) (((arg) & 15) == (what))

static void plan_one(const CONTEXT3D *c, SURF *const t[2], int from, STEPS *p)
{
    const DWORD *s0 = c->tss[0] + from, *s1 = c->tss[1] + from;
    DWORD op = s1[0], a1 = s1[1], a2 = s1[2], o0, o, not;
    int k0;
    BOOL t1, t2;

    p->tex = 0;
    p->op = s0[0];
    p->a1 = s0[1];
    p->a2 = s0[2];
    p->second = D3DTOP_DISABLE;
    p->off = p->flip = FALSE;
    if (c->tss[0][D3DTSS_COLOROP] == D3DTOP_DISABLE || c->tss[1][D3DTSS_COLOROP] == D3DTOP_DISABLE || op == D3DTOP_DISABLE)
        return;
    if (op == D3DTOP_SELECTARG2)
        a1 = a2;
    if (op == D3DTOP_SELECTARG1 || op == D3DTOP_SELECTARG2)
        op = D3DTOP_SELECTARG1, a2 = a1;
    t1 = IS(a1, D3DTA_TEXTURE);
    t2 = IS(a2, D3DTA_TEXTURE);
    if ((t1 || t2) && !t[1])
        return;                         /* no texture there: as if the stage were not */
    if (op == D3DTOP_SELECTARG1 && IS(a1, D3DTA_CURRENT)) {
        p->off = (a1 & D3DTA_COMPLEMENT) != 0;
        return;
    }
    k0 = kind(p->op, p->a1, p->a2, &o0);
    if (!t[0] && k0 != VERTEX) {
        k0 = VERTEX;
        o0 = D3DTA_DIFFUSE;
    }
    o = t1 ? a2 : t2 ? a1 : IS(a1, D3DTA_CURRENT) ? a1 : a2;
    not = o & D3DTA_COMPLEMENT;
    if (op == D3DTOP_SELECTARG1 || (t1 && t2) || !IS(o, D3DTA_CURRENT)) {
        p->off = op != D3DTOP_SELECTARG1 && t1 == t2;   /* of one thing, or of two colours */
    } else if (t1 || t2) {
        if (k0 != VERTEX) {
            p->second = op;
            p->flip = !t1;
            p->off = not || (op != D3DTOP_MODULATE && op != D3DTOP_ADD && op != D3DTOP_BLENDTEXTUREALPHA && op != D3DTOP_BLENDFACTORALPHA) ||
                     (op == D3DTOP_BLENDFACTORALPHA && k0 != TEXEL) ||
                     (k0 != TEXEL && k0 != PRODUCT && !(k0 == PRODUCT2 && op == D3DTOP_MODULATE)) ||
                     (op == D3DTOP_BLENDTEXTUREALPHA && (k0 != TEXEL || !t1));
            return;
        }
        o = o0 ^ not;                   /* the first stage is a colour: put it here */
        if (t1)
            a2 = o;
        else
            a1 = o;
    } else {                            /* the first stage's result and a colour */
        if (k0 != TEXEL || not || IS(a1, D3DTA_CURRENT) == IS(a2, D3DTA_CURRENT) || op == D3DTOP_BLENDTEXTUREALPHA) {
            p->off = TRUE;
            return;
        }
        p->op = op;
        p->a1 = D3DTA_TEXTURE;
        p->a2 = IS(a1, D3DTA_CURRENT) ? a2 : a1;
        return;
    }
    p->tex = 1;
    p->op = op;
    p->a1 = a1;
    p->a2 = a2;
}

static void plan(const CONTEXT3D *c, PLANS *p)
{
    int k;
    p->t[0] = texture(c, 0);
    p->t[1] = texture(c, 1);
    plan_one(c, p->t, D3DTSS_COLOROP, &p->colour);
    plan_one(c, p->t, D3DTSS_ALPHAOP, &p->alpha);
    if (p->colour.second != D3DTOP_DISABLE && !two_textures(p->colour.second))
        p->colour.second = D3DTOP_DISABLE;
    k = p->ckind = kind(p->colour.op, p->colour.a1, p->colour.a2, &p->carg);
    if (k == VERTEX && p->colour.second == D3DTOP_DISABLE)
        p->colour.tex = p->alpha.tex;   /* only the alpha takes one */
    p->akind = p->alpha.op == ALPHA_OLD ? VERTEX : kind(p->alpha.op, p->alpha.a1, p->alpha.a2, &p->aarg);
}

/* The first texture: SCALE_3D_CNTL's bits and the vertex colour's masks. */
static DWORD light(const CONTEXT3D *c, const PLANS *p, const SURF *t, BOOL alpha_matters)
{
    DWORD factor = c->rs[D3DRENDERSTATE_TEXTUREFACTOR], ca = p->carg, aa = p->aarg, r = S3_TEXTURE;
    int col = p->ckind, al = p->akind;
    alpha_read = FALSE;

    if (p->alpha.op == ALPHA_OLD) {
        al = t && t->alpha ? TEXEL : VERTEX;
        aa = D3DTA_DIFFUSE;
    }
    if (p->colour.op == D3DTOP_DISABLE)
        t = NULL;
    argument(ca, factor, RGB_BITS);
    argument(aa, factor, A_BITS);
    if (!t) {
        if (col == PRODUCT2)
            vs.twice = 1;
        return S3_SHADE;
    }
    if (al != VERTEX && !t->alpha) {    /* such a texture's alpha is 1 */
        if (al == TEXEL)
            ones(A_BITS);
        al = VERTEX;
    }
    alpha_read = al != VERTEX;
    if (!alpha_matters)
        al = VERTEX;
    if (al == TEXEL && col != TEXEL)
        ones(A_BITS);
    if (al != VERTEX)
        r |= S3_TEX_ALPHA;

    switch (col) {
    case TEXEL:
        if (al != PRODUCT && !(vs.fogged))
            return r | S3_REPLACE;
        ones(RGB_BITS);
        if (al == TEXEL)
            ones(A_BITS);
        return r | S3_MODULATE;
    case VERTEX:
        if (al == VERTEX)
            return S3_SHADE;
        add_it();               /* to black texels */
        zeros(RGB_BITS);
        return r | S3_MODULATE;
    case SUM:
        add_it();
        ones(RGB_BITS);
        return r | S3_MODULATE;
    case SMOOTH:                        /* a * (1 - b) + b */
        add_it();
        if (vs.and & RGB_BITS)
            vs.xor ^= RGB_BITS;
        else
            vs.or ^= RGB_BITS;
        return r | S3_MODULATE;
    case WEIGHED: {
        BOOL constant = p->colour.op == D3DTOP_BLENDFACTORALPHA;
        add_it();
        vs.mix = 1;
        vs.weight_and = constant ? 0 : 255;
        vs.weight_xor = (constant ? factor >> 24 : 0) ^ (IS(p->colour.a1, D3DTA_TEXTURE) ? 0 : 255);
        return r | S3_MODULATE;
    }
    case DECAL:
        return S3_TEXTURE | S3_TEX_ALPHA | S3_DECAL;
    case PRODUCT2:
        vs.twice = 1;
    }
    return r | S3_MODULATE;
}

/* the addresses and sizes of the first texture's levels, down to that of
 * 2^low texels; what SCALE_3D_CNTL needs for them */
static DWORD levels(const DWORD *s, const SURF *t, DWORD low, DWORD size)
{
    BOOL lin = s[D3DTSS_MINFILTER] >= D3DTFN_LINEAR;
    DWORD mip = s[D3DTSS_MIPFILTER], least, r3;

    /* Nothing smaller than a quarter of the texture is drawn (from 512 texels
     * on: than 64). The chip takes one step a triangle for the level and only
     * divides it by the pixel's own w, so the near end of a long floor gets a
     * level too small by log2(far / near): grey mud. ATI's driver stops at the
     * same place for 256 texels. A filter that blends texels does not go to
     * the last two levels, hence the 4; one that takes the nearest texel is
     * left alone, as few games use it. */
    least = !lin ? 0 : t->size >= 8 ? 4 : t->size > 4 ? t->size - 4 : 0;
    if (low < least)
        low = least;
    if (low > t->size)
        low = t->size;
    size |= t->lw | (DWORD)t->size << 4 | (DWORD)t->lh << 8 | low << 12;
    if (mip <= D3DTFP_NONE || low == t->size) {
        r3 = S3_NO_MIPS | S3_MIN(lin ? 2 : 0);
        set(TEXOFS + t->size, t->ofs[0]);
    } else {
        r3 = S3_MIN((lin ? 2 : 0) | (mip == D3DTFP_LINEAR));
        for (DWORD n = 0; n <= t->size - low; n++)
            set(TEXOFS + t->size - (int)n, t->ofs[n]);
    }
    set(TEXSIZE, size);
    return r3;
}

/* What the chip subtracts from the level: 0 to 15 sixteenths. It takes the
 * next level as soon as the texture is any smaller, Direct3D the nearest
 * one, hence the 6. */
static DWORD lod_bias(const DWORD *s)
{
    union { DWORD d; float f; } bias = { s[D3DTSS_MIPMAPLODBIAS] };
    int n = 0;

    if (s[D3DTSS_MIPFILTER] <= D3DTFP_NONE)
        return 0;
    if (s[D3DTSS_MIPFILTER] == D3DTFP_POINT &&
        (bias.d || (s[D3DTSS_MAGFILTER] >= D3DTFG_LINEAR) == (s[D3DTSS_MINFILTER] >= D3DTFN_LINEAR)))
        n = 6;
    if (bias.d)
        n += bias.f <= -1 ? 16 : bias.f >= 1 ? -16 : -(int)(bias.f * 16);
    return TC_LOD_BIAS((DWORD)(n < 0 ? 0 : n > 15 ? 15 : n));
}

/* the registers of a texture, or two */
static DWORD textures(const CONTEXT3D *c, const PLANS *p, const SURF *t, const SURF *t2, DWORD *r3, DWORD *widths)
{
    const DWORD *s = c->tss[p->colour.tex], *s2 = c->tss[1];
    DWORD cntl = 0, low, size = 0;

    *widths |= (DWORD)t->chip << 28;
    if (!npalettes)
        cntl = TC_WHOLE_CACHE;
    if (t->agp)
        cntl |= TC_AGP;
    if (s[D3DTSS_MAGFILTER] >= D3DTFG_LINEAR)
        *r3 |= S3_MAG_LINEAR;
    cntl |= lod_bias(s);
    low = (DWORD)(t->size - (t->levels - 1));
    if (s[D3DTSS_ADDRESSU] == D3DTADDRESS_CLAMP)
        cntl |= TC_CLAMP_S;
    if (s[D3DTSS_ADDRESSV] == D3DTADDRESS_CLAMP)
        cntl |= TC_CLAMP_T;

    if (t2) {
        DWORD low2 = (DWORD)(t2->size - (t2->close - 1)), op = p->colour.second;
        DWORD part = c->rs[D3DRENDERSTATE_TEXTUREFACTOR] >> 24 ^ (p->colour.flip ? 255 : 0);
        if (low2 > low)         /* one field for both */
            low = low2;
        *widths |= (DWORD)t2->chip << 4;
        size |= (DWORD)t2->lw << 16 | (DWORD)t2->size << 20 | (DWORD)t2->lh << 24;
        cntl |= TC_COMPOSITE | (op == D3DTOP_ADD ? TC_COMBINE(2) :
                                op == D3DTOP_BLENDTEXTUREALPHA ? TC_C_ALPHA :
                                op == D3DTOP_BLENDFACTORALPHA ? TC_FACTOR(part < 248 ? (part + 8) >> 4 : 15) : TC_COMBINE(1));
        if (s2[D3DTSS_MINFILTER] >= D3DTFN_LINEAR)
            cntl |= TC_C_MIN_LINEAR;
        if (s2[D3DTSS_MAGFILTER] >= D3DTFG_LINEAR)
            cntl |= TC_C_MAG_LINEAR;
        if (s2[D3DTSS_ADDRESSU] == D3DTADDRESS_CLAMP)
            cntl |= TC_C_CLAMP_S;
        if (s2[D3DTSS_ADDRESSV] == D3DTADDRESS_CLAMP)
            cntl |= TC_C_CLAMP_T;
        if (vs.how & V_TEXTURE2)
            cntl |= TC_SECOND_STW;
        set(TEX2, t2->ofs[0]);
    }
    *r3 |= levels(s, t, low, size);

    if (c->rs[D3DRENDERSTATE_COLORKEYENABLE] && t->lcl && t->lcl->dwFlags & DDRAWISURF_HASCKEYSRCBLT) {
        DWORD key = t->lcl->ddckCKSrcBlt.dwColorSpaceLowValue;
        set(KEYCLR, t->palette && t->chip != CI8 ? colours_of[t->palette - 1][key & 255] : key);
        set(KEYMASK, t->chip == 6 ? 0xFFFFFF : ONE_BYTE(t->chip) ? 0xFF : 0xFFFF);
        set(KEY, 2u << 24 | 5);         /* texels equal to it are not drawn */
    } else
        set(KEY, 0);
    return cntl;
}

/* Both textures of a triangle must be in the same kind of memory. When they
 * are not, a copy of the one in AGP memory is made at the end of the video
 * memory, and used until somebody writes to that texture. */
#define SHADOWS 32
static struct { SURF *of; SURF copy; } shadows[SHADOWS];
static int nshadows;
static DWORD shadow_used;

void texels_change(DWORD lin)
{
    DWORD ofs = lin - agp.lin + agp.ofs;
    texels_changed = 1;
    for (int i = 0; i < CHAINS; i++)
        if (chains[i].of && (!lin || chains[i].of->lpGbl->fpVidMem == lin))
            chains[i].old = 1;
    if (!lin)
        nshadows = 0, shadow_used = M1_SHADOWS;     /* the next one starts anew */
    for (int i = 0; i < nshadows; i++)
        for (int n = 0; shadows[i].of && n < shadows[i].of->levels; n++)
            if (shadows[i].of->ofs[n] == ofs) {
                shadows[i].of = NULL;
                break;
            }
}

static SURF *shadow(SURF *t)
{
    DWORD bytes = 0, start, bits = ONE_BYTE(t->chip) ? 1 : t->chip == 6 ? 4 : 2;
    int from = 0, levels = 0;
    SURF *c;

    for (int i = 0; i < nshadows; i++)
        if (shadows[i].of == t)
            return &shadows[i].copy;
    if (!M1_HAS_ROOM(m1))
        return NULL;
    /* without its largest levels, if they are too large */
    for (int n = t->levels - 1; n >= 0; n--) {
        DWORD w = t->lw > n ? 1u << (t->lw - n) : 1, h = t->lh > n ? 1u << (t->lh - n) : 1;
        DWORD more = (w * h * bits + 7) & ~7u;
        if (bytes + more > M1_SHADOWS)
            break;
        bytes += more;
        from = n;
        levels++;
    }
    if (!levels)
        return NULL;
    if (nshadows == SHADOWS || shadow_used + bytes > M1_SHADOWS) {
        submit();
        engine_wait();              /* it may be reading the old ones */
        nshadows = 0;
        shadow_used = 0;
    }
    shadows[nshadows].of = t;
    c = &shadows[nshadows++].copy;
    *c = *t;
    c->agp = 0;
    c->lw = t->lw > from ? t->lw - from : 0;
    c->lh = t->lh > from ? t->lh - from : 0;
    c->size = t->size - from;
    start = m1->vram - M1_PALETTE_ROOM(m1) - M1_SHADOWS + shadow_used;
    shadow_used += bytes;
    c->levels = c->close = 0;
    for (int n = 0; n < levels; n++) {
        DWORD row = (c->lw > n ? 1u << (c->lw - n) : 1) * bits, h = c->lh > n ? 1u << (c->lh - n) : 1;
        memcpy((void *)(m1->fb_lin + start), (const void *)(t->ofs[from + n] - agp.ofs + agp.lin), row * h);
        c->ofs[n] = start;
        c->levels++;
        if (c->close == n && (!n || start == c->ofs[0] + bytes))
            c->close++;
        if (!n)
            bytes = 0;
        bytes += row * h;
        start += (row * h + 7) & ~7u;
    }
    texels_changed = 1;
    return c;
}

/* a chain in AGP memory, by the CPU: the engine cannot draw there */
static void shrink(const SURF *n, const SURF *t, const BYTE *from, BYTE *to, DWORD bytes)
{
    for (int l = 0; l < n->levels; l++) {
        int lw = n->lw > l ? n->lw - l : 0, lh = n->lh > l ? n->lh - l : 0;
        for (DWORD y = 0; y < 1u << lh; y++) {
            const BYTE *row = from + (y << (t->lh - lh) << t->lw) * bytes;
            for (DWORD x = 0; x < 1u << lw; x++, to += bytes)
                if (bytes == 2)
                    *(WORD *)to = ((const WORD *)row)[x << (t->lw - lw)];
                else
                    *(DWORD *)to = ((const DWORD *)row)[x << (t->lw - lw)];
        }
    }
}

/* a chain in the chip's own memory, by the chip */
static void shrink_blt(const SURF *n, const SURF *t, DWORD bytes)
{
    DWORD from = t->ofs[0];             /* the last level that is wide enough */
    int fw = t->lw, fh = t->lh;
    if (in_3d)
        leave_3d();
    for (int l = 0; l < n->levels; l++) {
        int lw = n->lw > l ? n->lw - l : 0, lh = n->lh > l ? n->lh - l : 0;
        RECT s = { 0, 0, 1 << fw, 1 << fh }, d = { 0, 0, 1 << lw, 1 << lh };
        if (lw >= 3) {
            stretch(place(m1->fb_lin + n->ofs[l], bytes << lw, bytes), bytes, &d, m1->fb_lin + from, bytes << fw, &s, NULL, 0);
            from = n->ofs[l];
            fw = lw;
            fh = lh;
            continue;
        }
        /* narrower than the engine's shortest pitch: row by row */
        for (int y = 0; y < 1 << lh; y++) {
            DWORD row = n->ofs[l] + ((DWORD)y * bytes << lw);
            d.left = (LONG)((row & 7) / bytes);
            d.right = d.left + (1 << lw);
            d.bottom = 1;
            s.top = y << (fh - lh);
            s.bottom = s.top + 1;
            stretch(place(m1->fb_lin + (row & ~7u), 64 * bytes, bytes), bytes, &d, m1->fb_lin + from, bytes << fw, &s, NULL, 0);
        }
    }
}

/* the levels of a copy in one block; the bytes it takes */
static DWORD lay_out(SURF *n, const SURF *t, int half, DWORD bytes)
{
    DWORD all = 0;
    *n = *t;
    n->lw -= half;
    n->lh -= n->lh ? half : 0;
    n->size -= half;
    for (n->levels = 0; n->levels <= n->size && n->levels < LEVELS; n->levels++) {
        int lw = n->lw > n->levels ? n->lw - n->levels : 0, lh = n->lh > n->levels ? n->lh - n->levels : 0;
        if (lw < 3 && lh > 3)
            break;                      /* too many small blits */
        n->ofs[n->levels] = all;
        all += bytes << (lw + lh);
    }
    n->close = n->levels;
    return (all + 7) & ~7u;
}

/* before the registers are set: the copy of the second texture that has
 * small levels, when the first one has them and the second has not */
static void make_chain(const CONTEXT3D *c, const PLANS *p)
{
    ALIGNMENT a = { 8, 8, { 0, 0 } };
    DWORD bytes, lin = 0;
    SURF *t = p->t[0], *t2 = p->t[1], *n;
    int i;

    if (p->colour.second == D3DTOP_DISABLE || c->tss[0][D3DTSS_MIPFILTER] <= D3DTFP_NONE)
        return;
    if (!t || !t2 || t->levels < 2 || t2->levels != 1 || t2->lw < 4 || ONE_BYTE(t2->chip))
        return;
    i = find_chain(t2, FALSE);
    if (i >= 0 && !chains[i].old)
        return;
    bytes = t2->chip == 6 ? 4 : 2;
    if (i < 0) {
        LPVIDMEM heap = heap_of(c->dd->lpGbl, t2->agp);
        if (no_chains || !heap)
            return;
        for (i = 0; i < CHAINS && chains[i].of; i++)
            ;
        if (i == CHAINS)
            return;
        n = &chains[i].copy;
        for (int half = 0; half < 2 && !lin; half++)
            lin = HeapVidMemAllocAligned(heap, lay_out(n, t2, half, bytes), 1, &a, NULL);
        if (!lin) {
            no_chains = 1;
            return;
        }
        for (int l = 0; l < n->levels; l++)
            n->ofs[l] += t2->agp ? lin - agp.lin + agp.ofs : lin - m1->fb_lin;
        chains[i].heap = heap;
        chains[i].lin = lin;
        chains[i].of = t2->lcl;
        t2->chain[0] = (BYTE)(i + 1);
        chains[i].wide = FALSE;
    }
    chains[i].old = 0;
    texels_changed = 1;
    n = &chains[i].copy;
    if (!t2->agp) {
        shrink_blt(n, t2, bytes);
        return;
    }
    for (int k = 0; k < nshadows; k++)
        if (shadows[k].of == n)
            shadows[k].of = NULL;
    submit();
    engine_wait();
    shrink(n, t2, (const BYTE *)(t2->ofs[0] - agp.ofs + agp.lin), (BYTE *)chains[i].lin, bytes);
}

/* The 16-bit copy of a texture of 8 bits a texel, new or brought up to
 * date by the chip; the texture itself when it has more; NULL: no memory.
 * Narrow levels come from the last one that is wide enough for the engine. */
static SURF *wide(const CONTEXT3D *c, SURF *t)
{
    ALIGNMENT a = { 8, 8, { 0, 0 } };
    const SURF *src;
    SURF *n;
    DWORD from;
    int i, fw, fh;

    if (!ONE_BYTE(t->chip))
        return t;
    if ((t->chip == CI8 && !t->palette) || t->lw < 3)
        return NULL;
    i = find_chain(t, TRUE);
    if (i >= 0 && !chains[i].old && chains[i].copy.palette == t->palette)
        return &chains[i].copy;
    if (i < 0) {
        LPVIDMEM heap = heap_of(c->dd->lpGbl, FALSE);
        DWORD lin;
        if (no_chains || !heap)
            return NULL;
        for (i = 0; i < CHAINS && chains[i].of; i++)
            ;
        if (i == CHAINS)
            return NULL;
        n = &chains[i].copy;
        lin = HeapVidMemAllocAligned(heap, lay_out(n, t, 0, 2), 1, &a, NULL);
        if (!lin) {
            no_chains = 1;
            return NULL;
        }
        for (int l = 0; l < n->levels; l++)
            n->ofs[l] += lin - m1->fb_lin;
        n->chip = 4;
        n->agp = 0;
        chains[i].heap = heap;
        chains[i].lin = lin;
        chains[i].of = t->lcl;
        t->chain[1] = (BYTE)(i + 1);
        chains[i].wide = TRUE;
    }
    n = &chains[i].copy;
    src = t->agp ? shadow(t) : t;       /* the scaler reads no AGP memory */
    if (!src || src->lw < 3) {
        chains[i].old = 1;             /* no pixels were written to the copy */
        return NULL;
    }
    n->palette = t->palette;
    chains[i].old = 0;
    texels_changed = 1;
    if (in_3d)
        leave_3d();
    if (t->chip == CI8)
        load_palette(t->palette);
    from = src->ofs[0];
    fw = src->lw;
    fh = src->lh;
    for (int l = 0; l < n->levels; l++) {
        int lw = n->lw > l ? n->lw - l : 0, lh = n->lh > l ? n->lh - l : 0;
        int k = l - (t->size - src->size);      /* the same level there */
        RECT s = { 0, 0, 1 << fw, 1 << fh }, d = { 0, 0, 1 << lw, 1 << lh };
        if (lw >= 3 && k >= 0 && k < src->levels) {
            from = src->ofs[k];
            s.right = 1 << (fw = lw);
            s.bottom = 1 << (fh = lh);
        }
        if (lw >= 3) {
            stretch(place(m1->fb_lin + n->ofs[l], 2u << lw, 2), 2, &d, m1->fb_lin + from, 1u << fw, &s, NULL, t->chip);
            continue;
        }
        for (int y = 0; y < 1 << lh; y++) {
            DWORD row = n->ofs[l] + (2u * (DWORD)y << lw);
            d.left = (LONG)((row & 7) / 2);
            d.right = d.left + (1 << lw);
            d.bottom = 1;
            s.top = fh > lh ? y << (fh - lh) : y;
            s.bottom = s.top + 1;
            stretch(place(m1->fb_lin + (row & ~7u), 128, 2), 2, &d, m1->fb_lin + from, 1u << fw, &s, NULL, t->chip);
        }
    }
    return n;
}

/* Two textures that do not go together: both must have 8 bits a texel, or
 * neither, and there is one palette. */
static BOOL differ(const SURF *t, const SURF *t2)
{
    return ONE_BYTE(t->chip) != ONE_BYTE(t2->chip) || (t->chip == CI8 && t2->chip == CI8 && t->palette != t2->palette);
}

/* DDRAW reserved the AGP heap: after each mode set */
static DWORD WINAPI UpdateNonLocalHeap(LPDDHAL_UPDATENONLOCALHEAPDATA d)
{
    engine_wait();
    agp.lin = d->fpGARTLin;
    agp.dev = d->fpGARTDev;
    agp.size = M1_AGP_HEAP;
    agp_start();
    texels_change(0);
    owner = NULL;
    d->ddRVal = DD_OK;
    return HANDLED;
}

static int uv_offset(int n)
{
    int o = 16 + (fvf & D3DFVF_DIFFUSE ? 4 : 0) + (fvf & D3DFVF_SPECULAR ? 4 : 0) + (fvf & D3DFVF_RESERVED1 ? 4 : 0);
    static const BYTE size[4] = { 8, 12, 16, 4 };
    int sets = (int)(fvf >> 8 & 15);
    if (!sets)
        return 0;
    if (n >= sets)
        n = 0;
    for (int i = 0; i < n; i++)
        o += size[fvf >> (16 + 2 * i) & 3];
    return o;
}

/* Programs change the texture far more often than anything else. When the
 * new one has the same format as the old, only its addresses and size
 * differ. */
static BOOL retexture(const CONTEXT3D *c)
{
    const SURF *old = bound;
    SURF *t;
    if (!old || texels_changed || !(t = texture(c, 0)) || t->chip != old->chip || t->alpha != old->alpha ||
        t->agp != old->agp)
        return FALSE;
    if (t->chip == CI8 && loaded != t->palette) {
        load_palette(t->palette);
        for (unsigned i = 0; i < sizeof lost; i++)
            set(lost[i], held[lost[i]]);
    }
    set(SCALE3D, (held[SCALE3D] & ~(S3_NO_MIPS | S3_MIN(3))) |
                 levels(c->tss[0], t, (DWORD)(t->size - (t->levels - 1)), 0));
    bound = now.t[0] = t;
    remap = 0;
    return TRUE;
}

/* the registers for the surfaces and the viewport; FALSE: no target */
static BOOL prepare_target(const CONTEXT3D *c)
{
    LPDDRAWI_DDRAWSURFACE_GBL g, z = c->zb ? c->zb->lpGbl : NULL;
    const DDPIXELFORMAT *pf;
    int x0, y0, x1, y1;
    DWORD ofs;

    if (!drawable(c->rt))
        return FALSE;
    g = c->rt->lpGbl;
    pf = format_of(c->rt);
    ofs = place(g->fpVidMem, (DWORD)g->lPitch, pf->dwRGBBitCount / 8);
    if (!ofs)
        return FALSE;
    at_target = g->fpVidMem;
    at_depth = z ? z->fpVidMem : 0;
    depth_place = z ? place(z->fpVidMem, (DWORD)z->lPitch, 2) : 0;
    set(DST, ofs);
    if (depth_place)
        set(ZBUF, depth_place);
    target_widths = target_format(pf) * 0x10101;
    x0 = c->vx > 0 ? c->vx : 0;
    y0 = c->vy > 0 ? c->vy : 0;
    x1 = c->vx + c->vw < g->wWidth ? c->vx + c->vw : g->wWidth;
    y1 = c->vy + c->vh < g->wHeight ? c->vy + c->vh : g->wHeight;
    vs.nothing = x0 >= x1 || y0 >= y1;
    set(SC_X, (DWORD)(x1 - 1) << 16 | (DWORD)x0);
    set(SC_Y, (DWORD)(y1 - 1) << 16 | (DWORD)y0);
    moved = 0;
    return TRUE;
}

/* The surface that has this handle now: on Windows 98 a flip exchanges the
 * handles of two pages together with their memory, and tells nobody. */
static LPDDRAWI_DDRAWSURFACE_LCL with_handle(const CONTEXT3D *c, DWORD handle)
{
    SURF *s = find_surf(c->dd, c->pid, handle);
    LPDDRAWI_DDRAWSURFACE_LCL l = s ? s->lcl : NULL, n = l;
    for (int i = 0; n && i < 16; i++) {
        LPATTACHLIST a = n->lpAttachList;
        if (n->lpSurfMore->dwSurfaceHandle == handle)
            return n;
        while (a && !(a->lpAttached && a->lpAttached->ddsCaps.dwCaps & DDSCAPS_FLIP))
            a = a->lpLink;
        n = a ? a->lpAttached : NULL;
    }
    return l;
}

static void which_sides(const DWORD *rs)
{
    vs.cull = rs[D3DRENDERSTATE_CULLMODE] == D3DCULL_CW ? 1 : rs[D3DRENDERSTATE_CULLMODE] == D3DCULL_CCW ? 2 : 0;
    vs.cull_mask = vs.cull ? 0x80000000 : 0;
    vs.cull_sign = vs.cull == 1 ? 0x80000000 : 0;
}

static DWORD depth_test(const DWORD *rs)
{
    return 1 | test(rs[D3DRENDERSTATE_ZFUNC]) << 4 | (rs[D3DRENDERSTATE_ZWRITEENABLE] ? 1u << 8 : 0);
}

static DWORD alpha_test(const DWORD *rs)
{
    return AT_ENABLE | test(rs[D3DRENDERSTATE_ALPHAFUNC]) << 4 | (rs[D3DRENDERSTATE_ALPHAREF] & 255) << 16;
}
#define ALPHA_TEST_BITS (AT_ENABLE | 7u << 4 | 255u << 16)

/* ONE and ZERO is no blending, and the chip can fog then */
static BOOL blends(const DWORD *rs)
{
    return rs[D3DRENDERSTATE_ALPHABLENDENABLE] &&
           (rs[D3DRENDERSTATE_SRCBLEND] != D3DBLEND_ONE || rs[D3DRENDERSTATE_DESTBLEND] != D3DBLEND_ZERO);
}

static DWORD blending(const DWORD *rs)
{
    DWORD s = rs[D3DRENDERSTATE_SRCBLEND], d = rs[D3DRENDERSTATE_DESTBLEND];
    s = s < 14 ? s : 2;
    d = s >= 12 ? s : d < 14 ? d : 1;       /* 12 and 13 name both factors */
    return S3_BLEND | (s == D3DBLEND_SRCALPHASAT ? S3_SATURATE : 0) | S3_SRC(src_factor[s]) | S3_DST(dst_factor[d]);
}
#define BLENDING_BITS (S3_BLEND | S3_SATURATE | S3_SRC(7) | S3_DST(7))

/* the states that repixel() knows */
static BOOL of_pixels(DWORD state)
{
    switch (state) {
    case D3DRENDERSTATE_ZFUNC:
    case D3DRENDERSTATE_ZWRITEENABLE:
    case D3DRENDERSTATE_ALPHATESTENABLE:
    case D3DRENDERSTATE_ALPHAREF:
    case D3DRENDERSTATE_ALPHAFUNC:
    case D3DRENDERSTATE_ALPHABLENDENABLE:
    case D3DRENDERSTATE_SRCBLEND:
    case D3DRENDERSTATE_DESTBLEND:
    case D3DRENDERSTATE_CULLMODE:
        return TRUE;
    }
    return FALSE;
}

/* Programs change these between two groups of triangles again and again,
 * and prepare() does several times as much. With fog, or when blending
 * begins or ends to want the texture's alpha, the vertices' colours may
 * depend on them too: FALSE, prepare() has to do it. */
static BOOL repixel(const CONTEXT3D *c)
{
    const DWORD *rs = c->rs;
    const BOOL blend = blends(rs), atest = rs[D3DRENDERSTATE_ALPHATESTENABLE] != 0;

    if (fogs || (alpha_read && alpha_wanted != (blend || atest)))
        return FALSE;
    alpha_wanted = blend || atest;
    which_sides(rs);
    if (held[ZCNTL])
        set(ZCNTL, depth_test(rs));
    set(SCALE3D, (held[SCALE3D] & ~BLENDING_BITS) | (blend ? blending(rs) : 0));
    set(ALPHA, (held[ALPHA] & ~ALPHA_TEST_BITS) | (atest ? alpha_test(rs) : 0));
    return TRUE;
}

/* brings the registers and vs up to the states; FALSE: no target */
static BOOL prepare(CONTEXT3D *c)
{
    const DWORD *rs = c->rs;
    DWORD widths, r3, zc = 0, at, cntl = 0;
    BOOL blend, fog, atest;
    SURF *t, *t2 = NULL, *w = NULL, *w2 = NULL;
    static SURF cut;
#define p now
    int first;

    if (owner == c && !replan && remap)
        for (int i = 0; i < 2; i++)
            if (remap >> i & 1) {
                t = texture(c, i);
                if (!t != !p.t[i])
                    replan = 1;
                p.t[i] = t;
            }
    if (owner != c || replan)
        plan(c, &p);
    remap = 0;
    replan = 0;
    make_chain(c, &p);
    first = p.colour.tex;
    t = p.t[first];
    if (p.colour.second != D3DTOP_DISABLE && differ(t, p.t[1])) {
        w = wide(c, t);
        w2 = w ? wide(c, p.t[1]) : NULL;
        if (w2 && w != t) {             /* no more levels than the program gave */
            cut = *w;
            if (cut.levels > t->levels)
                cut.levels = t->levels;
            w = &cut;
        }
    }
    if (!in_3d) {
        in_3d = 1;
        known = 0;
        moved = 1;
    }
    if (moved && !prepare_target(c)) {
        owner = NULL;                   /* the plan may be another context's */
        return FALSE;
    }
    owner = c;
    filling = 0;
    bound = NULL;
    if (t && !w2) {
        if (t->chip == CI8)
            load_palette(t->palette);
        else if (p.colour.second != D3DTOP_DISABLE && p.t[1]->chip == CI8)
            load_palette(p.t[1]->palette);
    }
    widths = target_widths;
    set(SRC, 5 << 8 | 5);               /* colours from the 3D pipe */
    set(MIX, 7 << 16 | 7);
    set(DIRS, 3);

    vs.how = 0;
    vs.xor = vs.or = 0;
    vs.and = 0xFFFFFFFF;
    vs.twice = vs.add = vs.mix = vs.fogged = vs.table_fog = vs.white = 0;
    vs.flat = rs[D3DRENDERSTATE_SHADEMODE] == D3DSHADE_FLAT;
    which_sides(rs);
    vs.affine = !rs[D3DRENDERSTATE_TEXTUREPERSPECTIVE];
    vs.fog = rs[D3DRENDERSTATE_FOGCOLOR];
    vs.ocolor = fvf & D3DFVF_DIFFUSE ? 16 : 0;
    vs.ospecular = fvf & D3DFVF_SPECULAR ? fvf & D3DFVF_DIFFUSE ? 20 : 16 : 0;

    if (depth_place && rs[D3DRENDERSTATE_ZENABLE]) {
        zc = depth_test(rs);
        vs.how |= V_Z;
    }
    set(ZCNTL, zc);
    vs.nearer = vs.how & V_Z ? (float)(rs[D3DRENDERSTATE_ZBIAS] < 16 ? rs[D3DRENDERSTATE_ZBIAS] : 16) : 0;

    blend = blends(rs);
    atest = rs[D3DRENDERSTATE_ALPHATESTENABLE] != 0;
    vs.table_fog = rs[D3DRENDERSTATE_FOGENABLE] && rs[D3DRENDERSTATE_FOGTABLEMODE] != D3DFOG_NONE;
    fog = rs[D3DRENDERSTATE_FOGENABLE] && (vs.ospecular || vs.table_fog);
    vs.specular = rs[D3DRENDERSTATE_SPECULARENABLE] && vs.ospecular;
    vs.fogged = fog && blend;           /* the chip fogs or blends */

    r3 = light(c, &p, t, blend || atest);
    fogs = fog;
    alpha_wanted = blend || atest;
    if (r3 & S3_TEXTURE && !(r3 & (S3_SHADE & ~S3_TEXTURE))) {
        DWORD op = p.colour.second;
        DWORD n = c->tss[first][D3DTSS_TEXCOORDINDEX] & 0xFFFF, n2 = c->tss[1][D3DTSS_TEXCOORDINDEX] & 0xFFFF;
        vs.how |= V_TEXTURE;
        vs.ouv = uv_offset((int)n);
        if (op != D3DTOP_DISABLE)
            t2 = p.t[1];
        if (t2 && differ(t, t2)) {
            t2 = w2;
            if (w2)
                t = w;
        }
        if (t2 && t->levels > 1 && c->tss[0][D3DTSS_MIPFILTER] > D3DTFP_NONE) {
            int i = find_chain(t2, FALSE);
            if (i >= 0 && !chains[i].old)
                t2 = &chains[i].copy;
        }
        if (t2 && t2->agp && !t->agp)
            t2 = shadow(t2);
        else if (t2 && t->agp && !t2->agp) {
            SURF *copy = shadow(t);
            if (copy)
                t = copy;
            else
                t2 = NULL;
        }
        if (t2) {
            vs.ouv2 = uv_offset((int)n2);
            if (vs.ouv2 != vs.ouv)
                vs.how |= V_TEXTURE2;
            if (op == D3DTOP_ADD && (r3 & S3_LIGHT) == S3_REPLACE)
                ones(RGB_BITS);         /* this one always takes the vertex's colour */
        }
        cntl = textures(c, &p, t, t2, &r3, &widths);
        if (!t2 && !first && !rs[D3DRENDERSTATE_COLORKEYENABLE])
            bound = t;
    } else
        set(KEY, 0);
    if (r3 & S3_TEXTURE)
        r3 |= S3_EXPAND;

    if (blend)
        r3 |= blending(rs);
    else if (fog)
        r3 |= S3_FOG;
    /* ATI's driver begins with a texture that has alpha, magnified with the
     * linear filter, and stays with it, whatever the program sets. NFS III
     * asks for none, and with ATI's driver its races are dithered. */
    if (!c->opengl && t && t->alpha && c->tss[first][D3DTSS_MAGFILTER] >= D3DTFG_LINEAR)
        c->dithers = TRUE;
    if (rs[D3DRENDERSTATE_DITHERENABLE] || c->dithers)
        r3 |= S3_DITHER | S3_DITHER_TABLE;
    set(SCALE3D, r3);
    set(WIDTHS, widths);

    if (vs.twice || vs.add || vs.fogged || vs.table_fog)
        vs.how |= V_MIXED | V_SPECULAR;
    if (!vs.ocolor) {                   /* white; the masks have it, whatever is read */
        vs.or |= ~vs.xor & vs.and;
        vs.and = vs.xor = 0;
        vs.add_or |= ~vs.add_xor & vs.add_and;
        vs.add_and = vs.add_xor = 0;
        vs.ocolor = 12;
        vs.white = 1;
    }
    at = AT_OUR_ALPHA | 4u << 8;
    if (atest)
        at |= alpha_test(rs);
    if (vs.specular || vs.add || vs.fogged) {
        at |= AT_SPECULAR;
        vs.how |= V_SPECULAR;
    }
    set(ALPHA, at);
    if (fog && !blend) {
        vs.how |= V_SPECULAR;
        set(FOG, vs.fog);
    }
    /* Fold ((d ^ xor) & and) | or into (d & and) ^ xor once per state. */
    vs.xor = (vs.xor & vs.and) | vs.or;
    vs.and &= ~vs.or;
    vs.from = vs.how & V_TEXTURE ? 0 : vs.how & V_SPECULAR ? 3 : vs.how & V_Z ? 4 : 5;
    if (texels_changed) {
        need(1);
        put(R_TEX_CNTL, cntl | TC_FLUSH);
        known &= ~(1u << TEXCNTL);
        texels_changed = 0;
    }
    set(TEXCNTL, cntl);
    if (!vs.flat)
        set(SETUP, 0);
    return TRUE;
#undef p
}

/* ---------------------------------------------------------- triangles */

typedef struct { float x, y, z, rhw; } TLV;

static const BYTE *slot[3];     /* the vertices in the chip */
static float sx[3], sy[3];      /* and where they are */

static inline void forget(void) { slot[0] = slot[1] = slot[2] = NULL; }

/* Adding this leaves x * 4 in the low 16 bits of the float: the chip's
 * format. The chip's pixels have their centres between the whole numbers,
 * those of Direct3D on them. ATI's driver does not add the half pixel in
 * full-screen mode and neither do we: programs draw their 2D parts at whole
 * coordinates, and texels stay on pixels this way. */
#define SNAP 3145728.0f

static inline DWORD bits(float f)
{
    union { float f; DWORD d; } u = { f };
    return u.d;
}

/* each colour at most 255 */
static inline DWORD add_rgb(DWORD a, DWORD b)
{
    DWORD rb = (a & 0xFF00FF) + (b & 0xFF00FF), g = (a & 0xFF00) + (b & 0xFF00);
    DWORD m = rb & 0x1000100, n = g & 0x10000;
    return ((rb | (m - (m >> 8))) & 0xFF00FF) | ((g | (n - (n >> 8))) & 0xFF00);
}
static inline DWORD mul_rgb(DWORD a, DWORD f)
{
    f += f >> 7;
    return ((a & 0xFF00FF) * f >> 8 & 0xFF00FF) | ((a & 0xFF00) * f >> 8 & 0xFF00);
}

static float e_to_minus(float x)
{
    if (x > 20)
        return 0;
    __asm__("fldl2e; fmulp; fld %%st; frndint; fsubr %%st, %%st(1); fxch; f2xm1; fld1; faddp; fscale; fstp %%st(1)"
            : "=t"(x) : "0"(-x) : "st(7)", "st(6)");
    return x;
}

/* How much of the colour the fog leaves at a depth, 0 to 255. The chip fogs
 * by what the vertices say, so this is right at those only. */
static DWORD table_fog(float z)
{
    const DWORD *rs = owner->rs;
    union { DWORD d; float f; } start = { rs[D3DRENDERSTATE_FOGTABLESTART] }, end = { rs[D3DRENDERSTATE_FOGTABLEEND] },
                                density = { rs[D3DRENDERSTATE_FOGTABLEDENSITY] };
    float f;

    if (rs[D3DRENDERSTATE_FOGTABLEMODE] == D3DFOG_LINEAR)
        f = end.f != start.f ? (end.f - z) / (end.f - start.f) : z < end.f;
    else {
        f = density.f * z;
        f = e_to_minus(rs[D3DRENDERSTATE_FOGTABLEMODE] == D3DFOG_EXP2 ? f * f : f);
    }
    return f <= 0 ? 0 : f >= 1 ? 255 : (DWORD)(int)(f * 255);
}

/* what the chip cannot do: colours above 1, a sum with the texture, fog
 * together with blending or by the depth */
static DWORD colours(const BYTE *v, DWORD *specular)
{
    DWORD d = vs.white ? 0xFFFFFFFF : *(const DWORD *)(v + vs.ocolor);
    DWORD s = vs.ospecular ? *(const DWORD *)(v + vs.ospecular) : A_BITS;
    DWORD f = vs.table_fog ? table_fog(((const TLV *)v)->z) : s >> 24, c, sum = vs.specular ? s & RGB_BITS : 0;

    c = (d & vs.and) ^ vs.xor;
    if (vs.twice)
        c = (c & A_BITS) | add_rgb(c, c);
    if (vs.add) {
        DWORD more = ((d ^ vs.add_xor) & vs.add_and) | vs.add_or;
        if (vs.mix) {
            DWORD weight = (d >> 24 & vs.weight_and) ^ vs.weight_xor;
            more = mul_rgb(more, 255 - weight);
            c = (c & A_BITS) | weight * 0x10101;
        }
        sum = add_rgb(sum, more);
    }
    if (vs.fogged) {
        c = (c & A_BITS) | mul_rgb(c, f);
        if (sum)
            sum = mul_rgb(sum, f);
        if (vs.fog & RGB_BITS)
            sum = add_rgb(sum, mul_rgb(vs.fog, 255 - f));
    }
    *specular = sum | f << 24;
    return c;
}

static float push;              /* what ZBIAS takes from this triangle's depths */

static inline void send_vertex(int n, const BYTE *v)
{
    const TLV *p = (const TLV *)v;
    volatile DWORD *r = regs + R_VERTEX(n) / 4;
    DWORD how = vs.how, color, special = 0;

    if (bm) {                       /* one packet with the registers from vs.from on */
        *out = (DWORD)(6 - vs.from) << 16 | (INDEX(R_VERTEX(0)) + n * 8 + vs.from);
        r = out + 1 - vs.from;
        out += 8 - vs.from;
    }

    if (how & V_TEXTURE) {
        r[0] = *(const DWORD *)(v + vs.ouv);
        r[1] = *(const DWORD *)(v + vs.ouv + 4);
        r[2] = vs.affine ? 0x3F800000 : bits(p->rhw);
        if (how & V_TEXTURE2) {
            static const WORD second[3] = { R_VERTEX2_1, R_VERTEX2_2, R_VERTEX2_3 };
            volatile DWORD *q = regs + second[n] / 4;
            if (bm) {
                *out = 2u << 16 | INDEX(second[n]);
                q = out + 1;
                out += 4;
            }
            q[0] = *(const DWORD *)(v + vs.ouv2);
            q[1] = *(const DWORD *)(v + vs.ouv2 + 4);
            q[2] = vs.affine ? 0x3F800000 : bits(p->rhw);
        }
    }
    if (how & V_MIXED)
        color = colours(v, &special);
    else {
        color = *(const DWORD *)(v + vs.ocolor);
        color = (color & vs.and) ^ vs.xor;
        if (how & V_SPECULAR)
            special = *(const DWORD *)(v + vs.ospecular);
    }
    if (how & V_SPECULAR || vs.from < 3)
        r[3] = special;
    if (how & V_Z) {
        /* 1 + z has z in its 23 low bits; the register wants 32 */
        DWORD z = bits((p->z - push) * (65535.0f / 65536.0f) + 1.0f);
        r[4] = z >> 23 == 127 ? z << 9 : z < 0x3F800000 || (LONG)z < 0 ? 0 : 0xFFFF0000;
    } else if (vs.from < 4)
        r[4] = 0;
    r[5] = color;
    r[6] = bits(sx[n]) << 16 | (bits(sy[n]) & 0xFFFF);
}

#define PER_VERTEX 10

/* ZBIAS brings a triangle nearer by so many steps of the depth buffer and of
 * its own slope: what its depth changes by from one pixel to the next. The
 * slope is needed because the chip has the corners in quarters of a pixel,
 * so that two triangles of one wall differ by a part of that change. */
static float nearer_by(const TLV *a, const TLV *b, const TLV *c, float area)
{
    const float az = a->z - c->z, bz = b->z - c->z;
    float dx = (az * (b->y - c->y) - bz * (a->y - c->y)) / area;
    float dy = (bz * (a->x - c->x) - az * (b->x - c->x)) / area;

    dx = dx < 0 ? -dx : dx;
    dy = dy < 0 ? -dy : dy;
    dx = dx > dy ? dx : dy;
    if (dx > 1.0f / 64)         /* nearly on edge: its slope is not to be trusted */
        dx = 1.0f / 64;
    return vs.nearer * (dx + 1.0f / 65536);
}

static void triangle(const BYTE *a, const BYTE *b, const BYTE *c)
{
    float ax = ((const TLV *)a)->x + SNAP, ay = ((const TLV *)a)->y + SNAP;
    float bx = ((const TLV *)b)->x + SNAP, by = ((const TLV *)b)->y + SNAP;
    float cx = ((const TLV *)c)->x + SNAP, cy = ((const TLV *)c)->y + SNAP;
    float area = (ax - cx) * (by - cy) - (ay - cy) * (bx - cx);     /* positive: clockwise */
    int na, nb, nc;

    if (area == 0.0f || (vs.cull && (area > 0.0f) == (vs.cull == 1)))
        return;
    if (vs.nearer != 0) {
        push = nearer_by((const TLV *)a, (const TLV *)b, (const TLV *)c, area);
        forget();               /* a neighbour's corners have other depths */
    } else
        push = 0;
    /* those already there, and the rest into the free slots */
    na = slot[0] == a ? 0 : slot[1] == a ? 1 : slot[2] == a ? 2 : -1;
    nb = slot[0] == b ? 0 : slot[1] == b ? 1 : slot[2] == b ? 2 : -1;
    nc = slot[0] == c ? 0 : slot[1] == c ? 1 : slot[2] == c ? 2 : -1;
    need(3 * PER_VERTEX + 2);
#define PUT(n, o1, o2, v, vx, vy) \
    if (n < 0) { \
        n = o1 != 0 && o2 != 0 ? 0 : o1 != 1 && o2 != 1 ? 1 : 2; \
        slot[n] = v; sx[n] = vx; sy[n] = vy; \
        send_vertex(n, v); \
    }
    PUT(na, nb, nc, a, ax, ay)
    PUT(nb, na, nc, b, bx, by)
    PUT(nc, na, nb, c, cx, cy)
#undef PUT
    if (vs.flat)
        set(SETUP, (DWORD)(na + 1) << 3);
    /* its sign goes by the order in the slots */
    if (nb != (na == 2 ? 0 : na + 1))
        area = -area;
    put(R_ONE_OVER_AREA_UC, bits(1.0f / area));
}

/* Lines and points are thin rectangles. */
static BYTE corner[4][128];

static void rectangle(const BYTE *a, const BYTE *b, float dx, float dy)
{
    DWORD cull = vs.cull;
    for (int i = 0; i < 4; i++) {
        TLV *p = (TLV *)corner[i];
        memcpy(p, i < 2 ? a : b, stride);
        p->x += i == 1 || i == 2 ? dx : -dx;
        p->y += i == 1 || i == 2 ? dy : -dy;
    }
    forget();
    vs.cull = 0;
    triangle(corner[0], corner[1], corner[2]);
    triangle(corner[0], corner[2], corner[3]);
    vs.cull = cull;
    forget();
}

static void line(const BYTE *a, const BYTE *b)
{
    const TLV *p = (const TLV *)a, *q = (const TLV *)b;
    float w = q->x - p->x, h = q->y - p->y;
    if ((w < 0 ? -w : w) >= (h < 0 ? -h : h))
        rectangle(a, b, 0, 0.5f);
    else
        rectangle(a, b, 0.5f, 0);
}

static void point(const BYTE *a)
{
    TLV *p = (TLV *)corner[0], *q = (TLV *)corner[1];
    static BYTE left[128], right[128];
    memcpy(left, a, stride);
    memcpy(right, a, stride);
    p = (TLV *)left;
    q = (TLV *)right;
    p->x -= 0.5f;
    q->x += 0.5f;
    rectangle(left, right, 0, 0.5f);
}

static DWORD fill_mode;

/* The same with the bus master, compiled once for each set of registers that
 * a vertex has: "how" is a constant in each copy. On a Pentium MMX the
 * driver's own instructions are what limits small triangles.
 *
 * All that the FPU does comes first; the division for the area then runs
 * beside the integer instructions that write the vertices. */
#define ALWAYS static inline __attribute__((always_inline))
typedef float __attribute__((may_alias)) FLOAT_BITS;
typedef union { float f; LONG i; } WORDS;

/* a vertex in, or on its way to, one of the chip's three slots */
typedef struct {
    WORDS x, y, z;
} CORNER;

/* the FPU's part of it; z on its own when many triangles are culled */
#define V_LATE_Z 64
#define V_TL 128                /* diffuse at 16, texture coordinates at 24 and 32 */
ALWAYS void place_z(CORNER *k, const BYTE *v)
{
    k->z.f = ((const TLV *)v)->z * (65535.0f / 65536.0f) + 1.0f;    /* 1 + z has z in its 23 low bits */
}

ALWAYS void place_vertex(CORNER *k, const BYTE *v, DWORD how)
{
    const TLV *p = (const TLV *)v;
    k->x.f = p->x + SNAP;
    k->y.f = p->y + SNAP;
    if (how & V_Z && !(how & V_LATE_Z))
        place_z(k, v);
}

ALWAYS DWORD *write_vertex(DWORD *o, int n, const BYTE *v, const CORNER *k, DWORD how)
{
    static const WORD second[3] = { INDEX(R_VERTEX2_1), INDEX(R_VERTEX2_2), INDEX(R_VERTEX2_3) };
    const int from = how & V_TEXTURE ? 0 : how & V_SPECULAR ? 3 : how & V_Z ? 4 : 5;
    DWORD *r = o + 1 - from, y;

    *o = (DWORD)(6 - from) << 16 | (INDEX(R_VERTEX(0)) + n * 8 + from);
    o += 8 - from;
    if (how & V_TEXTURE) {
        const DWORD *t = (const DWORD *)(v + (how & V_TL ? 24 : vs.ouv));
        DWORD w = how & V_AFFINE ? 0x3F800000 : ((const DWORD *)v)[3];
        r[0] = t[0];
        r[1] = t[1];
        r[2] = w;
        if (how & V_TEXTURE2) {
            t = (const DWORD *)(v + (how & V_TL ? 32 : vs.ouv2));
            o[0] = 2u << 16 | second[n];
            o[1] = t[0];
            o[2] = t[1];
            o[3] = w;
            o += 4;
        }
    }
    if (how & V_MIXED) {
        DWORD special;
        r[5] = colours(v, &special);
        r[3] = special;
    } else {
        if (how & V_SPECULAR)
            r[3] = *(const DWORD *)(v + vs.ospecular);
        else if (from < 3)
            r[3] = 0;
        r[5] = (*(const DWORD *)(v + (how & V_TL ? 16 : vs.ocolor)) & vs.and) ^ vs.xor;
    }
    if (how & V_Z)
        r[4] = __builtin_expect(k->z.i >> 23 == 127, 1) ? (DWORD)k->z.i << 9 : k->z.i < 0x3F800000 ? 0 : 0xFFFF0000;
    else if (from < 4)
        r[4] = 0;
    y = (DWORD)k->y.i;
    __asm__("" : "+r"(y));              /* not as a word: a prefix costs a clock */
    r[6] = (DWORD)k->x.i << 16 | (y & 0xFFFF);
    return o;
}

#define PER_TRIANGLE 20         /* registers, as need() counts, at most: 40 dwords */

#define SIGN 0x80000000u

/* GCC does not see that the first triangle fills all three corners. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"

/* The triangle of the three slots. fresh: bit n, the chip has not got corner
 * n yet; flip: the sign bit, when their order is not that of the program's
 * vertices; first: the slot of the program's first vertex. Slots by
 * constants, so that everything stays in registers or on the stack. */
ALWAYS DWORD *corners(DWORD *o, CORNER *k, const BYTE *v0, const BYTE *v1, const BYTE *v2, DWORD *fresh, DWORD flip, int first, DWORD how)
{
    float inverse;
    WORDS area;

    area.f = (k[0].x.f - k[2].x.f) * (k[1].y.f - k[2].y.f) - (k[0].y.f - k[2].y.f) * (k[1].x.f - k[2].x.f);
    if (!(area.i & 0x7FFFFFFF) || ((area.i ^ flip ^ vs.cull_sign) & vs.cull_mask))
        return o;
    if (__builtin_expect(o + 2 * PER_TRIANGLE > out_end, 0)) {
        out = o;
        make_room(PER_TRIANGLE);
        o = out;
    }
    inverse = area.f;
    if (how & V_LATE_Z) {
        if (*fresh & 1)
            place_z(&k[0], v0);
        if (*fresh & 2)
            place_z(&k[1], v1);
        if (*fresh & 4)
            place_z(&k[2], v2);
    }
    if (how & V_Z)              /* named so that the compiler has them done before */
        __asm__ volatile("" : : "m"(k[0].z.f), "m"(k[1].z.f), "m"(k[2].z.f) : "memory");
    __asm__ volatile("fld1\n\tfdivp %%st, %%st(1)" : "=t"(inverse) : "0"(inverse) : "memory");
    if (*fresh & 1)
        o = write_vertex(o, 0, v0, &k[0], how);
    if (*fresh & 2)
        o = write_vertex(o, 1, v1, &k[1], how);
    if (*fresh & 4)
        o = write_vertex(o, 2, v2, &k[2], how);
    *fresh = 0;
    if (__builtin_expect(vs.flat, 0)) {
        o[0] = INDEX(R_SETUP_CNTL);     /* the first vertex's colour */
        o[1] = held[SETUP] = (DWORD)(first + 1) << 3;
        o += 2;
    }
    o[0] = INDEX(R_ONE_OVER_AREA_UC);
    *(FLOAT_BITS *)&o[1] = inverse;
    return o + 2;
}

ALWAYS void any_list(const BYTE *v, DWORD n, DWORD how)
{
    const DWORD size = stride;
    DWORD *o = out;

    for (; n; n--, v += 3 * size) {
        const BYTE *b = v + size, *c = b + size;
        CORNER k[3];
        DWORD fresh = 7;
        place_vertex(&k[0], v, how);
        place_vertex(&k[1], b, how);
        place_vertex(&k[2], c, how);
        o = corners(o, k, v, b, c, &fresh, 0, 0, how);
    }
    out = o;
}

/* each vertex takes the slot of the third one before it */
ALWAYS void any_strip(const BYTE *v, DWORD n, DWORD how)
{
    const DWORD size = stride;
    DWORD *o = out, flip = 0, fresh = 3;
    CORNER k[3];

    const BYTE *v0 = v, *v1 = v + size, *v2;

    place_vertex(&k[0], v0, how);
    place_vertex(&k[1], v1, how);
    v = v1;
    while (n) {
#define STEP(slot, first) \
        v##slot = v += size; \
        place_vertex(&k[slot], v, how); \
        fresh |= 1u << slot; \
        o = corners(o, k, v0, v1, v2, &fresh, flip, first, how); \
        flip ^= SIGN; \
        if (!--n) \
            break;
        STEP(2, 0)
        STEP(0, 1)
        STEP(1, 2)
#undef STEP
    }
    out = o;
}

/* the first vertex stays, the others take turns */
ALWAYS void any_fan(const BYTE *v, DWORD n, DWORD how)
{
    const DWORD size = stride;
    DWORD *o = out, fresh = 3;
    CORNER k[3];

    const BYTE *v0 = v, *v1 = v + size, *v2;

    place_vertex(&k[0], v0, how);
    place_vertex(&k[1], v1, how);
    v = v1;
    while (n) {
        v2 = v += size;
        place_vertex(&k[2], v, how);
        fresh |= 4;
        o = corners(o, k, v0, v1, v2, &fresh, 0, 1, how);
        if (!--n)
            break;
        v1 = v += size;
        place_vertex(&k[1], v, how);
        fresh |= 2;
        o = corners(o, k, v0, v1, v2, &fresh, SIGN, 2, how);
        n--;
    }
    out = o;
}

/* A mesh: each triangle has most of its vertices from the one before. in_slot
 * tells for each index which slot has that vertex, plus 1; 0: none. The three
 * answers together choose what has to be done. */
static BYTE in_slot[65536];
typedef struct {
    BYTE todo;                          /* vertices that no slot has; 4: a vertex twice */
    BYTE fresh;                         /* their slots, as bits */
    BYTE first;                         /* the slot of the program's first vertex */
    BYTE slot, corner[2], slot2;        /* with one or two to do */
    DWORD flip, unused;                 /* 16 bytes: the address is one shift */
} PLAN;
static PLAN plans[64];

static void make_plans(void)
{
    for (int code = 0; code < 64; code++) {
        PLAN *p = &plans[code];
        int at[3] = { (code & 3) - 1, (code >> 2 & 3) - 1, (code >> 4) - 1 };
        memset(p, 0, sizeof *p);
        for (int i = 0; i < 3; i++) {
            int n = 0;
            if (at[i] >= 0)
                continue;
            while (n == at[0] || n == at[1] || n == at[2])
                n++;
            at[i] = n;
            p->fresh |= 1u << n;
            if (p->todo < 2) {
                p->corner[p->todo] = (BYTE)i;
                if (p->todo)
                    p->slot2 = (BYTE)n;
                else
                    p->slot = (BYTE)n;
            }
            p->todo++;
        }
        if (at[0] == at[1] || at[1] == at[2] || at[0] == at[2])
            p->todo = 4;
        p->first = (BYTE)at[0];
        p->flip = (at[1] - at[0] + 3) % 3 == 1 ? 0 : SIGN;
    }
}

ALWAYS void mesh(const BYTE *v, const WORD *x, DWORD n, int step, DWORD how)
{
    const DWORD size = stride;
    DWORD *o = out, fresh = 0;
    DWORD in[3] = { x[0], x[0], x[0] };         /* whose vertices the slots have */
    const BYTE *at[3] = { v, v, v };
    CORNER k[3];

    for (; n; n--, x += step) {
        DWORD i0 = x[0], i1 = x[1], i2 = x[2];
        __asm__("" : "+r"(i0));             /* not as words: a prefix costs a clock */
        __asm__("" : "+r"(i1));
        __asm__("" : "+r"(i2));
        const PLAN *p = &plans[in_slot[i0] + in_slot[i1] * 4 + in_slot[i2] * 16];
        DWORD todo = p->todo;

#define VERTEX(s, i) \
            at[s] = v + (size == 32 ? i * 32 : size == 40 ? i * 5 * 8 : i * size); \
            place_vertex(&k[s], at[s], how);
#define TAKE(n, index) { \
            const DWORD s = n, i = index; \
            in_slot[in[s]] = 0; \
            in[s] = i; \
            in_slot[i] = (BYTE)(s + 1); \
            VERTEX(s, i) \
        }
        if (todo == 1 && !fresh) {                  /* most triangles of a mesh: a copy for each slot */
#define ONE(s) { \
                DWORD new = 1u << s; \
                TAKE(s, x[p->corner[0]]) \
                o = corners(o, k, at[0], at[1], at[2], &new, p->flip, p->first, how); \
                fresh = new; \
                continue; \
            }
            if (p->slot == 0)
                ONE(0)
            if (p->slot == 1)
                ONE(1)
            ONE(2)
#undef ONE
        }
        if (todo == 1) {
            TAKE(p->slot, x[p->corner[0]])
        } else if (todo == 3) {
            if (n > 1 && x[step] == x[2] + 1) {         /* a list without shared vertices */
                in_slot[in[0]] = in_slot[in[1]] = in_slot[in[2]] = 0;
                do {
                    const DWORD a = x[0], b = x[1], c = x[2];
                    VERTEX(0, a)
                    VERTEX(1, b)
                    VERTEX(2, c)
                    fresh = 7;
                    o = corners(o, k, at[0], at[1], at[2], &fresh, 0, 0, how);
                    x += step;
                    n--;
                } while (n > 1 && x[step] == x[2] + 1);
            }
            TAKE(0, x[0])
            TAKE(1, x[1])
            TAKE(2, x[2])
            p = &plans[0];
        } else if (todo == 2) {
            TAKE(p->slot, x[p->corner[0]])
            TAKE(p->slot2, x[p->corner[1]])
        } else if (todo)
            continue;
#undef TAKE
#undef VERTEX
        fresh |= p->fresh;
        o = corners(o, k, at[0], at[1], at[2], &fresh, p->flip, p->first, how);
    }
    in_slot[in[0]] = in_slot[in[1]] = in_slot[in[2]] = 0;
    out = o;
}

/* step: words from one triangle to the next */
ALWAYS void any_indexed(const BYTE *v, const WORD *x, DWORD n, int step, DWORD how)
{
    if (how & V_Z && vs.cull)
        mesh(v, x, n, step, how | V_LATE_Z);
    else
        mesh(v, x, n, step, how);
}

/* A point is a square of one pixel around it: two triangles that differ in
 * the place of one vertex. */
ALWAYS void any_points(const BYTE *v, DWORD n, DWORD how)
{
    const DWORD size = stride;
    DWORD *o = out;

    for (; n; n--, v += size) {
        CORNER k;
        LONG x, y;
        place_vertex(&k, v, how);
        if (__builtin_expect(o + 2 * PER_TRIANGLE > out_end, 0)) {
            out = o;
            make_room(PER_TRIANGLE);
            o = out;
        }
        x = k.x.i;                      /* in quarters of a pixel */
        y = k.y.i;
        k.x.i = x - 2;
        k.y.i = y - 2;
        o = write_vertex(o, 0, v, &k, how);
        k.y.i = y + 2;
        o = write_vertex(o, 1, v, &k, how);
        k.x.i = x + 2;
        o = write_vertex(o, 2, v, &k, how);
        o[0] = INDEX(R_ONE_OVER_AREA_UC);
        o[1] = 0xBF800000;              /* -1 */
        o[2] = INDEX(R_VERTEX(1) + 0x18);
        o[3] = (DWORD)(x + 2) << 16 | ((y - 2) & 0xFFFF);
        o[4] = INDEX(R_ONE_OVER_AREA_UC);
        o[5] = 0x3F800000;
        o += 6;
    }
    out = o;
}

typedef struct {
    void (*list)(const BYTE *v, DWORD n);
    void (*strip)(const BYTE *v, DWORD n);
    void (*fan)(const BYTE *v, DWORD n);
    void (*indexed)(const BYTE *v, const WORD *x, DWORD n, int step);
    void (*points)(const BYTE *v, DWORD n);
} COPY;
#define MAKE(how) \
    static void list_##how(const BYTE *v, DWORD n) { any_list(v, n, how); } \
    static void strip_##how(const BYTE *v, DWORD n) { any_strip(v, n, how); } \
    static void fan_##how(const BYTE *v, DWORD n) { any_fan(v, n, how); } \
    static void indexed_##how(const BYTE *v, const WORD *x, DWORD n, int step) { any_indexed(v, x, n, step, how); } \
    static void points_##how(const BYTE *v, DWORD n) { any_points(v, n, how); }
#define EACH(m) m(0) m(1) m(3) m(4) m(5) m(7) m(8) m(9) m(11) m(12) m(13) m(15) \
                m(20) m(21) m(23) m(28) m(29) m(31) \
                m(33) m(35) m(37) m(39) m(41) m(43) m(45) m(47) m(53) m(55) m(61) m(63) m(137) m(139)
EACH(MAKE)
#define ENTRY(how) [how] = { list_##how, strip_##how, fan_##how, indexed_##how, points_##how },
static const COPY copies[] = { EACH(ENTRY) };
#pragma GCC diagnostic pop

/* the copy for the states; prepare() chose the registers. NULL: slowly */
static const COPY *fast;

static void choose(void)
{
    DWORD how = vs.how | (vs.affine && vs.how & V_TEXTURE ? V_AFFINE : 0);
    if ((how == (V_TEXTURE | V_Z) || how == (V_TEXTURE | V_TEXTURE2 | V_Z)) &&
        vs.ocolor == 16 && vs.ouv == 24 && (!(how & V_TEXTURE2) || vs.ouv2 == 32))
        how |= V_TL;
    const COPY *c = &copies[how];
    fast = bm && vs.nearer == 0 && fill_mode != D3DFILL_WIREFRAME && fill_mode != D3DFILL_POINT && c->list ? c : NULL;
}

/* a strip or a fan with indices, as a list */
static void indexed_strip(const BYTE *v, const WORD *x, DWORD n, BOOL strip)
{
    WORD list[3 * 64], *l = list;

    for (DWORD i = 0; i < n; i++) {
        if (strip) {
            l[0] = x[i];
            l[1] = x[i + 1 + (i & 1)];
            l[2] = x[i + 2 - (i & 1)];
        } else {
            l[0] = x[i + 1];
            l[1] = x[i + 2];
            l[2] = x[0];
        }
        l += 3;
        if (l == list + 3 * 64 || i + 1 == n) {
            fast->indexed(v, list, (DWORD)(l - list) / 3, 3);
            l = list;
        }
    }
}

static inline void face(const BYTE *a, const BYTE *b, const BYTE *c)
{
    if (__builtin_expect(fill_mode == D3DFILL_WIREFRAME || fill_mode == D3DFILL_POINT, 0)) {
        if (vs.cull) {
            const TLV *p = (const TLV *)a, *q = (const TLV *)b, *r = (const TLV *)c;
            float area = (p->x - r->x) * (q->y - r->y) - (p->y - r->y) * (q->x - r->x);
            if ((area > 0) == (vs.cull == 1))
                return;
        }
        if (fill_mode == D3DFILL_POINT) {
            point(a); point(b); point(c);
        } else {
            line(a, b); line(b, c); line(c, a);
        }
    } else
        triangle(a, b, c);
}

/* ----------------------------------------------------------- commands */

/* A fill between triangles. It leaves the registers known, so that the
 * triangles after it set only those that differ. */
static void clear_rect(DWORD to, DWORD bytes, DWORD color, int x0, int y0, int x1, int y1)
{
    DWORD w = bytes == 2 ? 4 : 6;

    if (x0 >= x1 || y0 >= y1)
        return;
    if (!in_3d) {
        in_3d = 1;
        known = 0;
        filling = 0;
    }
    if (filling != bytes) {
        filling = bytes;
        set(SCALE3D, 0);
        set(ZCNTL, 0);
        set(ALPHA, 0);
        set(KEY, 0);
        set(MIX, 7 << 16 | 7);
        set(SRC, 1 << 8);
        set(DIRS, 3);
        set(WIDTHS, 1u << 24 | w << 16 | w << 8 | w);
        if (!(known >> SC_X & known >> SC_Y & 1)) {
            set(SC_X, 4095u << 16);
            set(SC_Y, 16383u << 16);
        }
    }
    if (x0 < (int)(held[SC_X] & 0xFFFF) || x1 > (int)(held[SC_X] >> 16) + 1)
        set(SC_X, 4095u << 16);
    if (y0 < (int)(held[SC_Y] & 0xFFFF) || y1 > (int)(held[SC_Y] >> 16) + 1)
        set(SC_Y, 16383u << 16);
    if (held[DST] != to || held[FOG] != color || !(known >> DST & known >> FOG & 1)) {
        set(DST, to);
        set(FOG, color);                /* the foreground colour */
    }
    need(2);
    put(R_DST_Y_X, (DWORD)x0 << 16 | (DWORD)y0);
    put(R_DST_HEIGHT_WIDTH, (DWORD)(x1 - x0) << 16 | (DWORD)(y1 - y0));
}

static void clear(CONTEXT3D *c, const D3DHAL_DP2CLEAR *p, DWORD n)
{
    LPDDRAWI_DDRAWSURFACE_GBL g, z = c->zb ? c->zb->lpGbl : NULL;
    DWORD to = 0, zto = 0, bytes = 0, color = p->dwFillColor, depth = 0;
    RECT whole = { c->vx, c->vy, c->vx + c->vw, c->vy + c->vh };
    const RECT *r = p->Rects;

    if (!drawable(c->rt))
        return;
    g = c->rt->lpGbl;
    if (p->dwFlags & D3DCLEAR_TARGET) {
        const DDPIXELFORMAT *pf = format_of(c->rt);
        bytes = pf->dwRGBBitCount / 8;
        to = place(g->fpVidMem, (DWORD)g->lPitch, bytes);
        if (bytes == 2)
            color = pf->dwGBitMask == 0x7E0
                        ? (color >> 8 & 0xF800) | (color >> 5 & 0x7E0) | (color >> 3 & 0x1F)
                        : (color >> 16 & 0x8000) | (color >> 9 & 0x7C00) | (color >> 6 & 0x3E0) | (color >> 3 & 0x1F);
    }
    if (z && p->dwFlags & D3DCLEAR_ZBUFFER) {
        float v = p->dvFillDepth;
        zto = place(z->fpVidMem, (DWORD)z->lPitch, 2);
        depth = v <= 0 ? 0 : v >= 1 ? 0xFFFF : (DWORD)(v * 65535.0f);
    }
    if (!n) {
        r = &whole;
        n = 1;
    }
    for (; n; n--, r++) {
        int x0 = r->left > 0 ? r->left : 0, y0 = r->top > 0 ? r->top : 0;
        int x1 = r->right < g->wWidth ? r->right : g->wWidth, y1 = r->bottom < g->wHeight ? r->bottom : g->wHeight;
        if (to)
            clear_rect(to, bytes, color, x0, y0, x1, y1);
        if (zto)
            clear_rect(zto, 2, depth, x0, y0, x1, y1);
    }
}

static void load_texture(CONTEXT3D *c, const D3DHAL_DP2TEXBLT *p)
{
    SURF *d = p->dwDDDestSurface ? find_surf(c->dd, c->pid, p->dwDDDestSurface) : NULL;
    SURF *s = d ? find_surf(c->dd, c->pid, p->dwDDSrcSurface) : NULL;
    LPDDRAWI_DDRAWSURFACE_LCL dl, sl;
    RECTL r = p->rSrc;
    int x = p->pDest.x, y = p->pDest.y;

    if (!d || !s || !d->lcl || !s->lcl)
        return;
    dl = d->lcl;
    sl = s->lcl;
    while (sl && sl->lpGbl->wWidth > dl->lpGbl->wWidth)         /* the largest levels may stay behind */
        sl = next_level(sl);
    for (; dl && sl; dl = next_level(dl), sl = next_level(sl)) {
        LPDDRAWI_DDRAWSURFACE_GBL dg = dl->lpGbl, sg = sl->lpGbl;
        DWORD bytes = format_of(dl)->dwRGBBitCount / 8;
        int w = r.right - r.left, h = r.bottom - r.top;
        BYTE *to;
        const BYTE *from;
        if (format_of(sl)->dwRGBBitCount / 8 != bytes)
            break;
        if (x + w > dg->wWidth)
            w = dg->wWidth - x;
        if (y + h > dg->wHeight)
            h = dg->wHeight - y;
        if (w > 0 && h > 0) {
            texels_change(dg->fpVidMem);
            to = (BYTE *)dg->fpVidMem + y * dg->lPitch + x * (int)bytes;
            from = (const BYTE *)sg->fpVidMem + r.top * sg->lPitch + r.left * (int)bytes;
            if (upload(dg->fpVidMem, (DWORD)dg->lPitch, bytes, x, y, w, h, from, sg->lPitch))
                goto next;
            engine_wait();              /* it may still draw with the old texels */
            if (dg->lPitch == sg->lPitch && w * (int)bytes == dg->lPitch)
                memcpy(to, from, (DWORD)(h * dg->lPitch));
            else
                for (; h; h--, to += dg->lPitch, from += sg->lPitch)
                    memcpy(to, from, (DWORD)w * bytes);
        }
    next:
        x >>= 1;
        y >>= 1;
        r.left >>= 1;
        r.top >>= 1;
        r.right = (r.right + 1) >> 1;
        r.bottom = (r.bottom + 1) >> 1;
    }
    texels_changed = 1;
}

/* The texture states of the interfaces before DirectX 7, as the stages'. */
static void old_state(CONTEXT3D *c, DWORD rs, DWORD v)
{
    DWORD *t = c->tss[0];
    switch (rs) {
    case D3DRENDERSTATE_TEXTUREHANDLE:
        t[D3DTSS_TEXTUREMAP] = v;
        break;
    case D3DRENDERSTATE_TEXTUREADDRESS:
        t[D3DTSS_ADDRESSU] = t[D3DTSS_ADDRESSV] = v;
        break;
    case D3DRENDERSTATE_TEXTUREADDRESSU:
        t[D3DTSS_ADDRESSU] = v;
        break;
    case D3DRENDERSTATE_TEXTUREADDRESSV:
        t[D3DTSS_ADDRESSV] = v;
        break;
    case D3DRENDERSTATE_MIPMAPLODBIAS:
        t[D3DTSS_MIPMAPLODBIAS] = v;
        break;
    case D3DRENDERSTATE_TEXTUREMAG:
        t[D3DTSS_MAGFILTER] = v == D3DFILTER_LINEAR ? D3DTFG_LINEAR : D3DTFG_POINT;
        break;
    case D3DRENDERSTATE_TEXTUREMIN: {
        static const BYTE min[7] = { 1, 1, 2, 1, 2, 1, 2 }, mip[7] = { 1, 1, 1, 2, 2, 3, 3 };
        if (v > 6)
            v = 1;
        t[D3DTSS_MINFILTER] = min[v];
        t[D3DTSS_MIPFILTER] = mip[v];
        break;
    }
    case D3DRENDERSTATE_TEXTUREMAPBLEND: {
        replan = 1;
        static const struct { BYTE op; WORD alpha; } blend[9] = {
            { D3DTOP_MODULATE, ALPHA_OLD }, { D3DTOP_SELECTARG1, D3DTOP_SELECTARG1 }, { D3DTOP_MODULATE, ALPHA_OLD },
            { D3DTOP_BLENDTEXTUREALPHA, D3DTOP_SELECTARG2 }, { D3DTOP_MODULATE, D3DTOP_MODULATE },
            { D3DTOP_SELECTARG1, D3DTOP_SELECTARG1 }, { D3DTOP_MODULATE, D3DTOP_MODULATE },
            { D3DTOP_SELECTARG1, D3DTOP_SELECTARG1 }, { D3DTOP_ADD, D3DTOP_SELECTARG2 },
        };
        if (v > 8)
            v = 2;
        t[D3DTSS_COLOROP] = blend[v].op;
        t[D3DTSS_ALPHAOP] = blend[v].alpha;
        t[D3DTSS_COLORARG1] = t[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        t[D3DTSS_COLORARG2] = t[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
        c->tss[1][D3DTSS_COLOROP] = D3DTOP_DISABLE;
        break;
    }
    }
}

static BOOL is_old_state(DWORD s)
{
    return s == D3DRENDERSTATE_TEXTUREADDRESS || s == D3DRENDERSTATE_TEXTUREADDRESSU ||
           s == D3DRENDERSTATE_TEXTUREADDRESSV || s == D3DRENDERSTATE_TEXTUREMAG ||
           s == D3DRENDERSTATE_TEXTUREMIN || s == D3DRENDERSTATE_TEXTUREMAPBLEND ||
           s == D3DRENDERSTATE_MIPMAPLODBIAS;
}

static void invalidate_wide(int n)
{
    for (int i = 0; i < CHAINS; i++)
        if (chains[i].of && chains[i].wide && chains[i].copy.palette == n + 1)
            chains[i].old = 1;
}

static void new_colours(int n, DWORD first, DWORD count, const BYTE *rgbx)
{
    palette_gone(n);
    invalidate_wide(n);
    for (; count && first < 256; count--, first++, rgbx += 4)
        colours_of[n][first] = (WORD)(rgbx[0] >> 3 << 11 | rgbx[1] >> 2 << 5 | rgbx[2] >> 3);
}

static PARSE_UNKNOWN parse_unknown;

#define READY() \
    if (stale && stale < STALE && (!(stale & NEW_TEXTURE) || retexture(c)) && (!(stale & NEW_PIXELS) || repixel(c))) \
        stale = FRESH; \
    else if (stale) { \
        forget(); \
        if (!prepare(c)) { d->ddrval = DDERR_SURFACELOST; return HANDLED; } \
        fill_mode = c->rs[D3DRENDERSTATE_FILLMODE]; \
        choose(); \
        stale = FRESH; \
    }
#define V(i) (v + (DWORD)(i) * size)

/* dwVertexSize shares its place with ddrval. After DDERR_WASSTILLDRAWING a
 * runtime that calls again with the same block has lost it (win98rw did):
 * without this the first triangles after a flip were gone. */
static DWORD vertex_size(const D3DHAL_DRAWPRIMITIVES2DATA *d)
{
    static const BYTE coords[4] = { 8, 12, 16, 4 };
    DWORD t = d->dwVertexType, size = d->dwVertexSize;

    if ((size && size < 256) || !t)
        return size;
    size = 16 + (t & D3DFVF_RESERVED1 ? 4 : 0) + (t & D3DFVF_DIFFUSE ? 4 : 0) + (t & D3DFVF_SPECULAR ? 4 : 0);
    for (DWORD i = 0; i < (t >> 8 & 15); i++)
        size += coords[t >> (16 + 2 * i) & 3];
    return size;
}

/* With two pages the runtime can immediately resubmit the same DP2 packet
 * thousands of times before the next blank. Only poll for a page that is
 * actually leaving the display. Space out PCI reads and bound each visit
 * to the HAL even if the display stops scanning. */
static BOOL page_busy(DWORD lin)
{
    if (!still_shown(lin))
        return FALSE;
    for (int poll = 0; poll < 256; ++poll) {
        for (int delay = 0; delay < 1024; ++delay)
            __asm__ volatile("");
        if (!still_shown(lin))
            return FALSE;
    }
    return TRUE;
}

static DWORD draw(LPD3DHAL_DRAWPRIMITIVES2DATA d)
{
    CONTEXT3D *c = find_context(d->dwhContext);
    const BYTE *p = (const BYTE *)d->lpDDCommands->lpGbl->fpVidMem + d->dwCommandOffset, *start = p;
    const BYTE *end = p + d->dwCommandLength, *v;
    const DWORD size = vertex_size(d);
    DWORD i, n;

    if (d->dwFlags & D3DHALDP2_USERMEMVERTICES)
        v = (const BYTE *)d->lpVertices + d->dwVertexOffset;
    else
        v = d->lpDDVertex ? (const BYTE *)d->lpDDVertex->lpGbl->fpVidMem + d->dwVertexOffset : NULL;
    d->dwErrorOffset = 0;
    d->ddrval = DD_OK;
    if (!c) {
        d->ddrval = CONTEXT_BAD;
        return HANDLED;
    }
    if (c->rt && page_busy(c->rt->lpGbl->fpVidMem)) {
        d->ddrval = DDERR_WASSTILLDRAWING;      /* the runtime calls again */
        return HANDLED;
    }
    c->used = ++tick;
    engine_take();
    /* a texture's colour key can change without a command */
    if (owner != c || !in_3d || !c->rt || c->rt->lpGbl->fpVidMem != at_target ||
        (c->zb ? c->zb->lpGbl->fpVidMem : 0) != at_depth) {
        stale = STALE;
        moved = 1;
    } else if (texels_changed || c->rs[D3DRENDERSTATE_COLORKEYENABLE])
        stale = STALE;
    forget();                           /* other vertices at the same addresses */
    if (fvf != d->dwVertexType) {
        fvf = d->dwVertexType;
        stale = STALE;
        replan = 1;
    }
    stride = size < sizeof corner[0] ? size : sizeof corner[0];
    if (!bm)
        m1->busy = 1;

    while (p < end) {
        const D3DHAL_DP2COMMAND *cmd = (const D3DHAL_DP2COMMAND *)p;
        const BYTE *q = p + sizeof *cmd;
        const WORD *x;
        const BYTE *w;
        n = cmd->wPrimitiveCount;

        switch (cmd->bCommand) {
        /* ---- states */
        case D3DDP2OP_RENDERSTATE:
            for (i = 0; i < n; i++, q += 8) {
                DWORD s = ((const DWORD *)q)[0], val = ((const DWORD *)q)[1];
                if (s < STATES) {
                    if (d->lpdwRStates)
                        d->lpdwRStates[s] = val;
                    if (s == D3DRENDERSTATE_TEXTUREHANDLE) {
                        remap |= 1;
                        if (c->tss[0][D3DTSS_TEXTUREMAP] != val)
                            stale |= NEW_TEXTURE;
                    } else if (c->rs[s] != val || is_old_state(s))
                        stale |= of_pixels(s) ? NEW_PIXELS : STALE;
                    c->rs[s] = val;
                    old_state(c, s, val);
                }
            }
            break;
        case D3DDP2OP_TEXTURESTAGESTATE:
            for (i = 0; i < n; i++, q += 8) {
                const D3DHAL_DP2TEXTURESTAGESTATE *s = (const D3DHAL_DP2TEXTURESTAGESTATE *)q;
                if (s->wStage < 2 && s->TSState < STAGE_STATES) {
                    DWORD *t = c->tss[s->wStage];
                    if (t[s->TSState] == s->dwValue && s->TSState != D3DTSS_ADDRESS)
                        continue;
                    t[s->TSState] = s->dwValue;
                    if (s->TSState == D3DTSS_ADDRESS)
                        t[D3DTSS_ADDRESSU] = t[D3DTSS_ADDRESSV] = s->dwValue;
                    if (s->TSState == D3DTSS_TEXTUREMAP)
                        remap |= (BYTE)(1 << s->wStage);
                    else if (s->TSState <= D3DTSS_ALPHAARG2)
                        replan = 1;
                    if (s->wStage || s->TSState != D3DTSS_TEXTUREMAP)
                        stale = STALE;
                    else
                        stale |= NEW_TEXTURE;
                }
            }
            break;
        case D3DDP2OP_VIEWPORTINFO: {
            const D3DHAL_DP2VIEWPORTINFO *s = (const D3DHAL_DP2VIEWPORTINFO *)q;
            for (i = 0; i < n; i++, s++) {
                c->vx = (int)s->dwX;
                c->vy = (int)s->dwY;
                c->vw = (int)s->dwWidth;
                c->vh = (int)s->dwHeight;
            }
            q = (const BYTE *)s;
            stale = STALE;
            moved = 1;
            break;
        }
        case D3DDP2OP_SETRENDERTARGET: {
            const D3DHAL_DP2SETRENDERTARGET *s = (const D3DHAL_DP2SETRENDERTARGET *)q;
            for (i = 0; i < n; i++, s++) {
                c->rt = with_handle(c, s->hRenderTarget);
                c->zb = s->hZBuffer ? with_handle(c, s->hZBuffer) : NULL;
            }
            q = (const BYTE *)s;
            stale = STALE;
            moved = 1;
            break;
        }
        case D3DDP2OP_WINFO:
        case D3DDP2OP_ZRANGE:
        case D3DDP2OP_SETPRIORITY:
        case D3DDP2OP_SETTEXLOD:
            q += n * 8;
            break;
        case D3DDP2OP_UPDATEPALETTE:
            for (i = 0; i < n; i++) {
                const D3DHAL_DP2UPDATEPALETTE *s = (const D3DHAL_DP2UPDATEPALETTE *)q;
                q = (const BYTE *)(s + 1);
                int index = palette(c->dd, c->pid, s->dwPaletteHandle);
                if (index < 0)
                    goto palettes_full;
                new_colours(index, s->wStartIndex, s->wNumEntries, q);
                q += s->wNumEntries * 4;
            }
            stale = STALE;
            break;
        case D3DDP2OP_SETPALETTE:
            for (i = 0; i < n; i++, q += sizeof(D3DHAL_DP2SETPALETTE)) {
                const D3DHAL_DP2SETPALETTE *s = (const D3DHAL_DP2SETPALETTE *)q;
                SURF *t = find_surf(c->dd, c->pid, s->dwSurfaceHandle);
                if (t && t->lcl && !set_palette(&t->palette, c->dd, c->pid, s->dwPaletteHandle))
                    goto palettes_full;
            }
            stale = STALE;
            break;
        case D3DDP2OP_CLEAR:
            clear(c, (const D3DHAL_DP2CLEAR *)q, n);
            q += 16 + n * sizeof(RECT);
            stale = STALE;
            moved = 1;
            break;
        case D3DDP2OP_TEXBLT:
            for (i = 0; i < n; i++, q += sizeof(D3DHAL_DP2TEXBLT))
                load_texture(c, (const D3DHAL_DP2TEXBLT *)q);
            if (!bm)
                m1->busy = 1;
            stale = STALE;
            break;

        /* ---- points and lines */
        case D3DDP2OP_POINTS:
            READY()
            for (i = 0; i < n; i++, q += 4) {
                w = V(((const WORD *)q)[1]);
                if (fast && !vs.nothing)
                    fast->points(w, ((const WORD *)q)[0]);
                else
                    for (DWORD k = 0; k < ((const WORD *)q)[0]; k++, w += size)
                        point(w);
            }
            break;
        case D3DDP2OP_LINELIST:
            READY()
            w = V(*(const WORD *)q);
            for (i = 0; i < n; i++, w += 2 * size)
                line(w, w + size);
            q += 2;
            break;
        case D3DDP2OP_LINESTRIP:
            READY()
            w = V(*(const WORD *)q);
            for (i = 0; i < n; i++, w += size)
                line(w, w + size);
            q += 2;
            break;
        case D3DDP2OP_INDEXEDLINELIST:
        case D3DDP2OP_INDEXEDLINELIST2:
            READY()
            w = v;
            if (cmd->bCommand == D3DDP2OP_INDEXEDLINELIST2) {
                w = V(*(const WORD *)q);
                q += 2;
            }
            for (i = 0, x = (const WORD *)q; i < n; i++, x += 2)
                line(w + x[0] * size, w + x[1] * size);
            q = (const BYTE *)x;
            break;
        case D3DDP2OP_INDEXEDLINESTRIP:
            READY()
            w = V(*(const WORD *)q);
            for (i = 0, x = (const WORD *)(q + 2); i < n; i++, x++)
                line(w + x[0] * size, w + x[1] * size);
            q = (const BYTE *)(x + 1);
            break;
        case D3DDP2OP_LINELIST_IMM:
            READY()
            w = (const BYTE *)((DWORD)(q + 3) & ~3u);
            for (i = 0; i < n; i++, w += 2 * size)
                line(w, w + size);
            q = w;
            break;

        /* ---- triangles */
        case D3DDP2OP_TRIANGLELIST:
            READY()
            w = V(*(const WORD *)q);
            if (vs.nothing)
                ;
            else if (fast)
                fast->list(w, n);
            else
                for (i = 0; i < n; i++, w += 3 * size)
                    face(w, w + size, w + 2 * size);
            q += 2;
            break;
        case D3DDP2OP_TRIANGLESTRIP:
            READY()
            w = V(*(const WORD *)q);
            if (vs.nothing)
                ;
            else if (fast)
                fast->strip(w, n);
            else
                for (i = 0; i < n; i++, w += size) {
                    if (i & 1)
                        face(w, w + 2 * size, w + size);
                    else
                        face(w, w + size, w + 2 * size);
                }
            q += 2;
            break;
        case D3DDP2OP_TRIANGLEFAN:
            READY()
            w = V(*(const WORD *)q);
            if (vs.nothing)
                ;
            else if (fast)
                fast->fan(w, n);
            else
                for (i = 1; i <= n; i++)
                    face(w + i * size, w + (i + 1) * size, w);
            q += 2;
            break;
        case D3DDP2OP_INDEXEDTRIANGLELIST:
            READY()
            x = (const WORD *)q;
            if (fast && !vs.nothing) {
                fast->indexed(v, x, n, 4);
                x += 4 * n;
            } else for (i = 0; i < n; i++, x += 4)
                face(V(x[0]), V(x[1]), V(x[2]));
            q = (const BYTE *)x;
            break;
        case D3DDP2OP_INDEXEDTRIANGLELIST2:
            READY()
            w = V(*(const WORD *)q);
            x = (const WORD *)(q + 2);
            if (fast && !vs.nothing) {
                fast->indexed(w, x, n, 3);
                x += 3 * n;
            } else for (i = 0; i < n; i++, x += 3)
                face(w + x[0] * size, w + x[1] * size, w + x[2] * size);
            q = (const BYTE *)x;
            break;
        case D3DDP2OP_INDEXEDTRIANGLESTRIP:
            READY()
            w = V(*(const WORD *)q);
            x = (const WORD *)(q + 2);
            if (fast && !vs.nothing) {
                indexed_strip(w, x, n, 1);
                x += n;
            } else for (i = 0; i < n; i++, x++) {
                if (i & 1)
                    face(w + x[0] * size, w + x[2] * size, w + x[1] * size);
                else
                    face(w + x[0] * size, w + x[1] * size, w + x[2] * size);
            }
            q = (const BYTE *)(x + 2);
            break;
        case D3DDP2OP_INDEXEDTRIANGLEFAN:
            READY()
            w = V(*(const WORD *)q);
            x = (const WORD *)(q + 2);
            if (fast && !vs.nothing)
                indexed_strip(w, x, n, 0);
            else for (i = 1; i <= n; i++)
                face(w + x[i] * size, w + x[i + 1] * size, w + x[0] * size);
            q = (const BYTE *)(x + n + 2);
            break;
        case D3DDP2OP_TRIANGLEFAN_IMM:
            READY()
            w = (const BYTE *)((DWORD)(q + 4 + 3) & ~3u);
            if (fast && !vs.nothing)
                fast->fan(w, n);
            else for (i = 1; i <= n; i++)
                face(w + i * size, w + (i + 1) * size, w);
            q = w + (n + 2) * size;
            break;

        default: {
            /* The DX3 runtime can leave an empty D3DOP_EXIT at the very
             * end of an execute buffer (Hellbender, Monster Truck Madness).
             * The DP2 parser does not recognise that legacy terminator. */
            if (q == end && cmd->bCommand == D3DOP_EXIT && !cmd->bReserved && !n)
                break;
            void *next = NULL;
            HRESULT hr = parse_unknown ? parse_unknown((void *)p, &next) : COMMAND_UNPARSED;
            if (FAILED(hr) || !next) {
                d->dwErrorOffset = (DWORD)(p - start);
                d->ddrval = FAILED(hr) ? hr : COMMAND_UNPARSED;
                return HANDLED;
            }
            q = next;
        }
        }
        p = q;
    }
    return HANDLED;

palettes_full:
    stale = STALE;
    d->dwErrorOffset = (DWORD)(p - start);
    d->ddrval = DDERR_OUTOFMEMORY;
    return HANDLED;
}

static DWORD WINAPI DrawPrimitives2(LPD3DHAL_DRAWPRIMITIVES2DATA d)
{
    WORD had, single;
    DWORD r;
    /* A program can have the FPU at any precision, those of OpenGL at the
     * highest. SNAP rounds a sum to quarters of a pixel only at the lowest;
     * else the area is that of other corners than the chip has, and the
     * texture is bent in thin triangles. Divisions are faster so, too. */
    __asm__ volatile("fnstcw %0" : "=m"(had));
    single = had & ~0x300;
    if (single != had)
        __asm__ volatile("fldcw %0" : : "m"(single));
    r = draw(d);
    if (single != had)
        __asm__ volatile("fldcw %0" : : "m"(had));
    submit();
    return r;
}

/* the chip does this as the stages say, not only something like it */
static BOOL not_texture(const STEPS *s) /* 1 - texel */
{
    return (s->op != D3DTOP_SELECTARG2 && IS(s->a1, D3DTA_TEXTURE) && s->a1 & D3DTA_COMPLEMENT) ||
           (s->op != D3DTOP_SELECTARG1 && IS(s->a2, D3DTA_TEXTURE) && s->a2 & D3DTA_COMPLEMENT);
}

static BOOL exact_colour(const PLANS *p)
{
    const STEPS *s = &p->colour;
    DWORD o;
    int k = kind(s->op, s->a1, s->a2, &o);
    if (s->off)
        return FALSE;
    if (k == VERTEX)                    /* of two colours only one is taken */
        return s->op <= D3DTOP_SELECTARG2 || !p->t[s->tex];
    return !not_texture(s) && (k == TEXEL || !IS(o, D3DTA_SPECULAR)) && (k != PRODUCT || s->op == D3DTOP_MODULATE);
}

static BOOL exact_alpha(const PLANS *p)
{
    const SURF *t = p->t[p->colour.tex], *t2 = p->t[1];
    const STEPS *s = &p->alpha;
    DWORD o, second = p->colour.second;
    int k, col = kind(p->colour.op, p->colour.a1, p->colour.a2, &o);

    if (s->op == ALPHA_OLD || !t)
        return TRUE;
    k = kind(s->op, s->a1, s->a2, &o);
    if (s->off || k > PRODUCT || (k == PRODUCT && s->op != D3DTOP_MODULATE) || (k == VERTEX && s->op > D3DTOP_SELECTARG2) ||
        (k != TEXEL && IS(o, D3DTA_SPECULAR)) || not_texture(s))
        return FALSE;
    if (k != VERTEX && (s->tex != p->colour.tex || col == DECAL))
        return FALSE;
    if (s->second != D3DTOP_DISABLE)    /* it multiplies both alphas with the colours */
        return s->second == D3DTOP_MODULATE && second == D3DTOP_MODULATE && t->alpha;
    if (second == D3DTOP_DISABLE || k == VERTEX || !t->alpha)
        return TRUE;
    return second == D3DTOP_ADD ? k == TEXEL : !t2->alpha && second != D3DTOP_BLENDFACTORALPHA;
}

static DWORD WINAPI ValidateTextureStageState(LPD3DHAL_VALIDATETEXTURESTAGESTATEDATA d)
{
    CONTEXT3D *c = find_context(d->dwhContext);
    const DWORD ops = 1u << D3DTOP_DISABLE | 1u << D3DTOP_SELECTARG1 | 1u << D3DTOP_SELECTARG2 | 1u << D3DTOP_MODULATE |
                      1u << D3DTOP_MODULATE2X | 1u << D3DTOP_ADD | 1u << D3DTOP_ADDSMOOTH |
                      1u << D3DTOP_BLENDTEXTUREALPHA | 1u << D3DTOP_BLENDFACTORALPHA | 1u << D3DTOP_BLENDDIFFUSEALPHA;
    DWORD had = fvf;
    PLANS p;

    d->ddrval = DD_OK;
    d->dwNumPasses = 1;
    if (!c)
        return HANDLED;
    for (int s = 0; s < 2; s++) {
        DWORD op = c->tss[s][D3DTSS_COLOROP];
        if (op == D3DTOP_DISABLE)
            break;
        if (op > 31 || !(ops >> op & 1))
            d->ddrval = D3DERR_UNSUPPORTEDCOLOROPERATION;
    }
    fvf = 1u << 8;                      /* the vertices will have what the stages take */
    plan(c, &p);
    fvf = had;
    if (c->tss[0][D3DTSS_COLOROP] != D3DTOP_DISABLE) {
        if (!exact_colour(&p))
            d->ddrval = D3DERR_UNSUPPORTEDCOLOROPERATION;
        else if ((c->rs[D3DRENDERSTATE_ALPHABLENDENABLE] || c->rs[D3DRENDERSTATE_ALPHATESTENABLE]) && !exact_alpha(&p))
            d->ddrval = D3DERR_UNSUPPORTEDALPHAOPERATION;
    }
    if (d->ddrval != DD_OK)
        d->dwNumPasses = 0;
    return HANDLED;
}

/* --------------------------------------------------------------- caps */

static DDSURFACEDESC formats[NFORMATS];
static D3DHAL_GLOBALDRIVERDATA global;
static D3DHAL_CALLBACKS callbacks;

static void prim_caps(D3DPRIMCAPS *p)
{
    p->dwSize = sizeof *p;
    p->dwMiscCaps = D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW;
    p->dwRasterCaps = D3DPRASTERCAPS_DITHER | D3DPRASTERCAPS_ZTEST | D3DPRASTERCAPS_SUBPIXEL | D3DPRASTERCAPS_FOGVERTEX |
                      D3DPRASTERCAPS_FOGTABLE | D3DPRASTERCAPS_ZFOG | D3DPRASTERCAPS_MIPMAPLODBIAS | D3DPRASTERCAPS_ZBIAS;
    p->dwZCmpCaps = p->dwAlphaCmpCaps = 0xFF;
    p->dwSrcBlendCaps = D3DPBLENDCAPS_ZERO | D3DPBLENDCAPS_ONE | D3DPBLENDCAPS_SRCALPHA | D3DPBLENDCAPS_INVSRCALPHA |
                        D3DPBLENDCAPS_DESTALPHA | D3DPBLENDCAPS_INVDESTALPHA | D3DPBLENDCAPS_DESTCOLOR |
                        D3DPBLENDCAPS_INVDESTCOLOR | D3DPBLENDCAPS_SRCALPHASAT | D3DPBLENDCAPS_BOTHSRCALPHA | D3DPBLENDCAPS_BOTHINVSRCALPHA;
    p->dwDestBlendCaps = D3DPBLENDCAPS_ZERO | D3DPBLENDCAPS_ONE | D3DPBLENDCAPS_SRCCOLOR | D3DPBLENDCAPS_INVSRCCOLOR |
                         D3DPBLENDCAPS_SRCALPHA | D3DPBLENDCAPS_INVSRCALPHA | D3DPBLENDCAPS_DESTALPHA |
                         D3DPBLENDCAPS_INVDESTALPHA;
    p->dwShadeCaps = D3DPSHADECAPS_COLORFLATRGB | D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_SPECULARFLATRGB |
                     D3DPSHADECAPS_SPECULARGOURAUDRGB | D3DPSHADECAPS_ALPHAFLATBLEND | D3DPSHADECAPS_ALPHAGOURAUDBLEND |
                     D3DPSHADECAPS_FOGFLAT | D3DPSHADECAPS_FOGGOURAUD;
    p->dwTextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_POW2 | D3DPTEXTURECAPS_ALPHA |
                       D3DPTEXTURECAPS_TRANSPARENCY;
    p->dwTextureFilterCaps =
        D3DPTFILTERCAPS_NEAREST | D3DPTFILTERCAPS_LINEAR | D3DPTFILTERCAPS_MIPNEAREST | D3DPTFILTERCAPS_MIPLINEAR |
        D3DPTFILTERCAPS_LINEARMIPNEAREST | D3DPTFILTERCAPS_LINEARMIPLINEAR | D3DPTFILTERCAPS_MINFPOINT |
        D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR | D3DPTFILTERCAPS_MAGFPOINT |
        D3DPTFILTERCAPS_MAGFLINEAR;
    p->dwTextureBlendCaps = D3DPTBLENDCAPS_DECAL | D3DPTBLENDCAPS_MODULATE | D3DPTBLENDCAPS_DECALALPHA |
                            D3DPTBLENDCAPS_MODULATEALPHA | D3DPTBLENDCAPS_COPY | D3DPTBLENDCAPS_ADD;
    p->dwTextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_CLAMP | D3DPTADDRESSCAPS_INDEPENDENTUV;
}

static void answer(LPDDHAL_GETDRIVERINFODATA d, const void *data, DWORD size)
{
    d->dwActualSize = size;
    memcpy(d->lpvData, data, size < d->dwExpectedSize ? size : d->dwExpectedSize);
    d->ddRVal = DD_OK;
}

static BOOL is(const GUID *a, const GUID *b)
{
    const DWORD *x = (const DWORD *)a, *y = (const DWORD *)b;
    return x[0] == y[0] && x[1] == y[1] && x[2] == y[2] && x[3] == y[3];
}

/* DDRAW of Windows 98 takes no driver with D3DDEVCAPS_DRAWPRIMITIVES2EX that
 * lacks this, and then does without all of its DirectDraw. */
struct _DDHAL_GETDRIVERSTATEDATA { DWORD dwFlags, dwhContext, *lpdwStates, dwLength; HRESULT ddRVal; };
static DWORD WINAPI GetDriverState(LPDDHAL_GETDRIVERSTATEDATA d)
{
    d->ddRVal = DDERR_UNSUPPORTED;
    return HANDLED;
}

static DWORD WINAPI GetDriverInfo(LPDDHAL_GETDRIVERINFODATA d)
{
    d->ddRVal = DDERR_CURRENTLYNOTAVAIL;
    if (is(&d->guidInfo, &GUID_D3DCallbacks3)) {
        D3DHAL_CALLBACKS3 c = { .dwSize = sizeof c, .dwFlags = CB3_VALIDATE | CB3_DRAWPRIMITIVES2,
                                .ValidateTextureStageState = ValidateTextureStageState, .DrawPrimitives2 = DrawPrimitives2 };
        answer(d, &c, sizeof c);
    } else if (is(&d->guidInfo, &GUID_Miscellaneous2Callbacks)) {
        DDHAL_DDMISCELLANEOUS2CALLBACKS c = { .dwSize = sizeof c, .dwFlags = MISC2_CREATESURFACEEX | MISC2_GETDRIVERSTATE | MISC2_DESTROYDDLOCAL,
                                              .CreateSurfaceEx = CreateSurfaceEx, .GetDriverState = GetDriverState, .DestroyDDLocal = DestroyDDLocal };
        answer(d, &c, sizeof c);
    } else if (is(&d->guidInfo, &GUID_MiscellaneousCallbacks) && m1->agp) {
        DDHAL_DDMISCELLANEOUSCALLBACKS c = { .dwSize = sizeof c, .dwFlags = MISC_UPDATENONLOCALHEAP,
                                             .UpdateNonLocalHeap = UpdateNonLocalHeap };
        answer(d, &c, sizeof c);
    } else if (is(&d->guidInfo, &GUID_NonLocalVidMemCaps) && m1->agp) {
        struct { DWORD size, none[4 + DD_ROP_SPACE]; } c = { sizeof c, { 0 } };
        answer(d, &c, sizeof c);        /* the engine copies nothing from there */
    } else if (is(&d->guidInfo, &GUID_D3DExtendedCaps)) {
        D3DHAL_D3DEXTENDEDCAPS c;
        memset(&c, 0, sizeof c);
        c.dwSize = sizeof c;
        c.dwMinTextureWidth = c.dwMinTextureHeight = 1;
        c.dwMaxTextureWidth = c.dwMaxTextureHeight = 1024;
        /* No guard band, although the chip clips up to 2048 pixels outside
         * by itself: with one, win98rw's Direct3D also sends the triangles
         * that lie outside the viewport altogether (3DMark2000, Game 2: 15.4 frames a second, not 17.4). */
        c.dwFVFCaps = 2;
        c.dwTextureOpCaps = D3DTEXOPCAPS_DISABLE | D3DTEXOPCAPS_SELECTARG1 | D3DTEXOPCAPS_SELECTARG2 |
                            D3DTEXOPCAPS_MODULATE | D3DTEXOPCAPS_MODULATE2X | D3DTEXOPCAPS_ADD | D3DTEXOPCAPS_ADDSMOOTH |
                            D3DTEXOPCAPS_BLENDTEXTUREALPHA | D3DTEXOPCAPS_BLENDFACTORALPHA | D3DTEXOPCAPS_BLENDDIFFUSEALPHA;
        c.wMaxTextureBlendStages = c.wMaxSimultaneousTextures = 2;
        answer(d, &c, sizeof c);
    } else if (is(&d->guidInfo, &GUID_ZPixelFormats)) {
        struct { DWORD n; DDPIXELFORMAT f; } z;
        memset(&z, 0, sizeof z);
        z.n = 1;
        z.f.dwSize = sizeof z.f;
        z.f.dwFlags = DDPF_ZBUFFER;
        z.f.dwZBufferBitDepth = 16;
        z.f.dwZBitMask = 0xFFFF;
        answer(d, &z, sizeof z);
    } else if (is(&d->guidInfo, &GUID_D3DParseUnknownCommandCallback)) {
        parse_unknown = (PARSE_UNKNOWN)d->lpvData;
        d->ddRVal = DD_OK;
    }
    return HANDLED;
}

void d3d_init(M1CB32 *cb)
{
    in_3d = 0;
    owner = NULL;
    make_plans();
    agp.size = 0;
    texels_change(0);
    palettes_lost();
    for (DWORD i = 0; i < NFORMATS; i++) {
        const FORMAT *f = &texture_formats[i];
        DDSURFACEDESC *s = &formats[i];
        s->dwSize = sizeof *s;
        s->dwFlags = DDSD_CAPS | DDSD_PIXELFORMAT;
        s->ddsCaps.dwCaps = DDSCAPS_TEXTURE;
        s->ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
        s->ddpfPixelFormat.dwFlags = DDPF_RGB | (f->a ? DDPF_ALPHAPIXELS : 0) | (f->chip == CI8 ? DDPF_PALETTEINDEXED8 : 0);
        s->ddpfPixelFormat.dwRGBBitCount = f->bits;
        s->ddpfPixelFormat.dwRBitMask = f->r;
        s->ddpfPixelFormat.dwGBitMask = f->g;
        s->ddpfPixelFormat.dwBBitMask = f->b;
        s->ddpfPixelFormat.dwRGBAlphaBitMask = f->a;
    }
    global.dwSize = sizeof global;
    global.hwCaps.dwSize = sizeof global.hwCaps;
    global.hwCaps.dwFlags = D3DDD_COLORMODEL | D3DDD_DEVCAPS | D3DDD_LINECAPS | D3DDD_TRICAPS | D3DDD_DEVICERENDERBITDEPTH |
                            D3DDD_DEVICEZBUFFERBITDEPTH;
    global.hwCaps.dcmColorModel = D3DCOLOR_RGB;
    /* DDRAW of Windows 98 SE hands these on to the program as they are */
    global.hwCaps.dtcTransformCaps.dwSize = sizeof(D3DTRANSFORMCAPS);
    global.hwCaps.dlcLightingCaps.dwSize = sizeof(D3DLIGHTINGCAPS);
    global.hwCaps.dwDevCaps = D3DDEVCAPS_FLOATTLVERTEX | D3DDEVCAPS_EXECUTESYSTEMMEMORY | D3DDEVCAPS_TLVERTEXSYSTEMMEMORY |
                              D3DDEVCAPS_TEXTUREVIDEOMEMORY | D3DDEVCAPS_DRAWPRIMTLVERTEX | D3DDEVCAPS_DRAWPRIMITIVES2 |
                              D3DDEVCAPS_DRAWPRIMITIVES2EX | D3DDEVCAPS_HWRASTERIZATION |
                              (m1->agp ? D3DDEVCAPS_TEXTURENONLOCALVIDMEM : 0);
    prim_caps(&global.hwCaps.dpcLineCaps);
    prim_caps(&global.hwCaps.dpcTriCaps);
    global.hwCaps.dwDeviceRenderBitDepth = DDBD_16 | DDBD_32;
    global.hwCaps.dwDeviceZBufferBitDepth = DDBD_16;
    global.dwNumTextureFormats = NFORMATS;
    global.lpTextureFormats = formats;
    callbacks.dwSize = sizeof callbacks;
    callbacks.ContextCreate = ContextCreate;
    callbacks.ContextDestroy = ContextDestroy;
    callbacks.ContextDestroyAll = ContextDestroyAll;
    cb->GetDriverInfo = (DWORD)GetDriverInfo;
    cb->d3d_global = (DWORD)&global;
    cb->d3d_callbacks = (DWORD)&callbacks;
}

/* for ATIM1GL.DLL, which draws without Direct3D's runtime */
static void WINAPI wait_for_chip(void) { engine_wait(); }
static DWORD WINAPI create_for_opengl(LPD3DHAL_CONTEXTCREATEDATA d)
{
    DWORD r = ContextCreate(d);
    if (d->ddrval == DD_OK)
        find_context(d->dwhContext)->opengl = TRUE;
    return r;
}

const M1GLHAL *WINAPI OpenGLCalls(DWORD version)
{
    static const M1GLHAL calls = { create_for_opengl, ContextDestroy, DrawPrimitives2, CreateSurfaceEx, wait_for_chip };
    return version == M1GLHAL_VERSION && m1 ? &calls : NULL;
}
