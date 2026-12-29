/* ATIM1GL.DLL: the way to the chip. States and triangles become the commands
 * of DrawPrimitives2, which ATIM1DD.DLL takes from Direct3D as well; it is
 * called without Direct3D in between, thousands of triangles and all changes
 * of states between them at a time.
 *
 * Surfaces come from DirectDraw. So does the copy of a finished picture to
 * the window, with DirectDraw's clipper.
 * SPDX-License-Identifier: MIT */
#include <initguid.h>
#include "gl.h"
#include <ddraw.h>
#include <ddrawi.h>
#include <d3dhal.h>
#include "../m1glhal.h"

struct _DDHAL_CREATESURFACEEXDATA {     /* missing in MinGW's headers */
    DWORD dwFlags;
    LPDDRAWI_DIRECTDRAW_LCL lpDDLcl;
    LPDDRAWI_DDRAWSURFACE_LCL lpDDSLcl;
    HRESULT ddRVal;
};

/* The driver's calls come with the Win16 lock held, as DDRAW makes them. The
 * three functions have no names, only numbers. */
DECLSPEC_IMPORT void WINAPI GetpWin16Lock(void **lock);
DECLSPEC_IMPORT void WINAPI _EnterSysLevel(void *lock);
DECLSPEC_IMPORT void WINAPI _LeaveSysLevel(void *lock);
static void *win16_lock;
#define ENTER() _EnterSysLevel(win16_lock)
#define LEAVE() _LeaveSysLevel(win16_lock)

struct CHIP chip;

static const M1GLHAL *hal;
static IDirectDraw7 *dd;
static IDirectDrawSurface7 *primary;
static IDirectDrawClipper *clipper;
static WIN *windows;
static WIN *target;                     /* whose context the commands are for */
static BOOL lost;                       /* the surfaces are gone: a mode was set */
static int bpp;
static DWORD moment;                    /* counts flushes: when a texture was used */
static TEX *oldest, *newest;

#define CMD_SIZE 65536
static BYTE *commands, *cmd;
static D3DHAL_DP2COMMAND *open_list;    /* triangles that more can join */
static D3DHAL_DP2COMMAND *open_states;
static BYTE *states_end;

/* what the driver has been told, for `target` */
#define NO_VALUE 0xDEADBEEF
/* of a texture on a stage, besides what is done with it */
static const BYTE own_states[] = { D3DTSS_TEXTUREMAP, D3DTSS_ADDRESSU, D3DTSS_ADDRESSV, D3DTSS_MAGFILTER, D3DTSS_MINFILTER, D3DTSS_MIPFILTER, D3DTSS_MIPMAPLODBIAS };
static DWORD held_rs[256], held_ts[2][32];
static struct { DWORD x, y, w, h; } held_view;

/* ---------------------------------------------------------- commands */

/* Of the second of two textures that it multiplies in one go, the chip takes
 * only the upper four bits: a light map gets steps, each colour its own, and
 * dark walls blotches. So where depths are kept, the first texture is drawn
 * alone, and everything once more with the second one, multiplied with the
 * picture, as programs do it that do not know of two textures. The second
 * time comes when something else than a texture changes: a level is one
 * change of blending and few of light maps. */
#define AGAIN_MAX 256
typedef struct {
    DWORD v[COUNT(own_states)];
} OWN;
static BOOL same(const OWN *a, const OWN *b)
{
    for (int i = 0; i < COUNT(own_states); i++)
        if (a->v[i] != b->v[i])
            return FALSE;
    return TRUE;
}
static struct {
    BYTE *from;                         /* a command to repeat */
    DWORD bytes;
    OWN look;
} again[AGAIN_MAX];
static int nagain;
static DWORD again_bytes;
static BOOL twice;                      /* what is drawn now is to be repeated, with */
static OWN second;

/* how far commands may go, so that there is room for what has to follow */
static void set_end(void)
{
    chip.end = commands + CMD_SIZE - 64 - (nagain ? again_bytes + 384 : 0);
}

static void repeat_later(BYTE *from, DWORD bytes)
{
    again[nagain].from = from;
    again[nagain].bytes = bytes;
    again[nagain++].look = second;
    again_bytes += bytes + 12 * COUNT(own_states);
    set_end();
}

static void close_list(void)
{
    if (chip.index) {
        DWORD n = (DWORD)(chip.index - (WORD *)((BYTE *)(open_list + 1) + 2)) / 3;
        open_list->wPrimitiveCount = (WORD)n;
        cmd = n ? (BYTE *)chip.index : (BYTE *)open_list;
        chip.index = NULL;
        states_end = NULL;
        if (twice) {
            set_end();
            if (n)
                repeat_later((BYTE *)open_list, (DWORD)(cmd - (BYTE *)open_list));
        }
    }
}

static void *command(BYTE op, DWORD count, DWORD bytes)
{
    D3DHAL_DP2COMMAND *c;
    close_list();
    if (cmd + sizeof *c + bytes > chip.end)
        chip_flush();
    c = (D3DHAL_DP2COMMAND *)cmd;
    c->bCommand = op;
    c->bReserved = 0;
    c->wPrimitiveCount = (WORD)count;
    cmd += sizeof *c + bytes;
    states_end = NULL;
    return c + 1;
}

WORD *chip_triangles(int n)
{
    if (n > 4096)
        n = 4096;
    if (chip.index && ((BYTE *)(chip.index + 3 * n) > chip.end ||
                       chip.index - (WORD *)(open_list + 1) > 60000))
        close_list();
    if (!chip.index) {
        WORD *w;
        if (cmd + (twice ? 12 : 6) * n + 1024 > chip.end || nagain == AGAIN_MAX)
            chip_flush();
        if (twice)                      /* the list needs its room twice */
            chip.end = cmd + (chip.end - cmd) / 2 - 256;
        w = command(D3DDP2OP_INDEXEDTRIANGLELIST2, 0, 2);
        w[0] = 0;                       /* the first vertex */
        open_list = (D3DHAL_DP2COMMAND *)w - 1;
        chip.index = w + 1;
    }
    return chip.index;
}

WORD *chip_lines(int n)
{
    WORD *w;
    close_list();
    if (twice && (nagain == AGAIN_MAX || cmd + 2 * (6 + 4 * n) + 512 > chip.end))
        chip_flush();
    w = command(D3DDP2OP_INDEXEDLINELIST2, (DWORD)n, 2 + 4 * (DWORD)n);
    if (twice)
        repeat_later((BYTE *)((D3DHAL_DP2COMMAND *)w - 1), 6 + 4 * (DWORD)n);
    w[0] = 0;
    return w + 1;
}

static void rs(DWORD state, DWORD value)
{
    DWORD *p;
    if (held_rs[state] == value)
        return;
    held_rs[state] = value;
    if (states_end == cmd && !chip.index && open_states->bCommand == D3DDP2OP_RENDERSTATE && cmd + 8 <= chip.end) {
        open_states->wPrimitiveCount++;
        p = (DWORD *)cmd;
        cmd += 8;
    } else {
        p = command(D3DDP2OP_RENDERSTATE, 1, 8);
        open_states = (D3DHAL_DP2COMMAND *)p - 1;
    }
    p[0] = state;
    p[1] = value;
    states_end = cmd;
}

static void ts(int stage, DWORD state, DWORD value)
{
    D3DHAL_DP2TEXTURESTAGESTATE *p;
    if (held_ts[stage][state] == value)
        return;
    held_ts[stage][state] = value;
    if (states_end == cmd && !chip.index && open_states->bCommand == D3DDP2OP_TEXTURESTAGESTATE && cmd + 8 <= chip.end) {
        open_states->wPrimitiveCount++;
        p = (D3DHAL_DP2TEXTURESTAGESTATE *)cmd;
        cmd += 8;
    } else {
        p = command(D3DDP2OP_TEXTURESTAGESTATE, 1, 8);
        open_states = (D3DHAL_DP2COMMAND *)p - 1;
    }
    p->wStage = (WORD)stage;
    p->TSState = (WORD)state;
    p->dwValue = value;
    states_end = cmd;
}

/* the second time; then the states are what they were */
static void draw_again(void)
{
    static const BYTE changed[] = { D3DRENDERSTATE_ALPHABLENDENABLE, D3DRENDERSTATE_SRCBLEND, D3DRENDERSTATE_DESTBLEND,
                                    D3DRENDERSTATE_ZFUNC, D3DRENDERSTATE_ZWRITEENABLE },
                      stage[] = { D3DTSS_COLOROP, D3DTSS_ALPHAOP, D3DTSS_COLORARG1, D3DTSS_ALPHAARG2, D3DTSS_TEXCOORDINDEX };
    static const DWORD as[] = { 1, D3DBLEND_ZERO, D3DBLEND_SRCCOLOR, D3DCMP_LESSEQUAL, 0 },
                       stage_as[] = { D3DTOP_SELECTARG1, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE, 1 };
    DWORD before[COUNT(changed)], stage_before[COUNT(stage)];
    OWN own;
    int n = nagain;
    BOOL on = twice;

    if (!n)
        return;
    twice = FALSE;
    nagain = 0;                         /* the room is for this now */
    again_bytes = 0;
    set_end();
    for (int i = 0; i < COUNT(changed); i++) {
        before[i] = held_rs[changed[i]];
        rs(changed[i], as[i]);
    }
    for (int i = 0; i < COUNT(stage); i++) {
        stage_before[i] = held_ts[0][stage[i]];
        ts(0, stage[i], stage_as[i]);
    }
    for (int i = 0; i < COUNT(own_states); i++)
        own.v[i] = held_ts[0][own_states[i]];
    /* one light map after the other, not to and fro */
    for (int i = 0; i < n; i++) {
        OWN look = again[i].look;
        if (!again[i].bytes)
            continue;
        for (int k = 0; k < COUNT(own_states); k++)
            ts(0, own_states[k], look.v[k]);
        for (int k = i; k < n; k++)
            if (again[k].bytes && same(&again[k].look, &look)) {
                CopyMemory(cmd, again[k].from, again[k].bytes);
                cmd += again[k].bytes;
                again[k].bytes = 0;
            }
        states_end = NULL;
    }
    for (int i = 0; i < COUNT(own_states); i++)
        ts(0, own_states[i], own.v[i]);
    for (int i = 0; i < COUNT(stage); i++)
        ts(0, stage[i], stage_before[i]);
    for (int i = 0; i < COUNT(changed); i++)
        if (before[i] != NO_VALUE)
            rs(changed[i], before[i]);
    twice = on;
}

/* to the driver with everything so far */
void chip_flush(void)
{
    static DDRAWI_DDRAWSURFACE_LCL lcl;
    static DDRAWI_DDRAWSURFACE_GBL gbl;
    D3DHAL_DRAWPRIMITIVES2DATA d;

    close_list();
    draw_again();
    states_end = NULL;
    chip.nv = 0;
    moment++;
    if (cmd == commands)
        return;
    if (target && target->back && !lost) {
        gbl.fpVidMem = (FLATPTR)commands;
        lcl.lpGbl = &gbl;
        for (;;) {
            ZeroMemory(&d, sizeof d);
            d.dwhContext = target->context;
            d.dwFlags = D3DHALDP2_USERMEMVERTICES;
            d.dwVertexType = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | (chip.stride == 40 ? D3DFVF_TEX2 : D3DFVF_TEX1);
            d.lpDDCommands = &lcl;
            d.dwCommandLength = (DWORD)(cmd - commands);
            d.lpVertices = chip.vb;
            d.dwVertexLength = VB_SIZE;
            d.dwVertexSize = (DWORD)chip.stride;
            ENTER();
            hal->DrawPrimitives2(&d);
            LEAVE();
            if (d.ddrval != DDERR_WASSTILLDRAWING)
                break;
        }
        if (d.ddrval == DDERR_SURFACELOST)
            lost = TRUE;
    }
    cmd = commands;
    set_end();
}

/* ---------------------------------------------------------- surfaces */

#define OWN_HANDLES 0x10000             /* far from DirectDraw's */
static BYTE handles[16384];             /* our own, where it gives none */
static int next_handle = 1;             /* those before it are taken */

/* The driver knows surfaces by numbers. DDRAW of Windows 98 tells it about
 * each new one; where nobody has, it is done here. */
static DWORD introduce(IDirectDrawSurface7 *s)
{
    LPDDRAWI_DDRAWSURFACE_LCL l = ((LPDDRAWI_DDRAWSURFACE_INT)s)->lpLcl;
    struct _DDHAL_CREATESURFACEEXDATA d = { 0, ((LPDDRAWI_DIRECTDRAW_INT)dd)->lpLcl, l, DD_OK };

    if (!l->lpSurfMore->dwSurfaceHandle) {
        int i = next_handle;
        while (i < COUNT(handles) - 1 && handles[i])
            i++;
        handles[i] = 1;
        next_handle = i;
        l->lpSurfMore->dwSurfaceHandle = OWN_HANDLES + (DWORD)i;
        ENTER();
        hal->CreateSurfaceEx((void *)&d);
        LEAVE();
    }
    return l->lpSurfMore->dwSurfaceHandle;
}

static void forget_surface(IDirectDrawSurface7 *s)
{
    LPDDRAWI_DDRAWSURFACE_LCL l = ((LPDDRAWI_DDRAWSURFACE_INT)s)->lpLcl;
    DWORD h = l->lpSurfMore->dwSurfaceHandle;
    if (h - OWN_HANDLES < COUNT(handles)) {
        h -= OWN_HANDLES;
        handles[h] = 0;
        if ((int)h < next_handle)
            next_handle = (int)h;
        l->lpSurfMore->dwSurfaceHandle = 0;
    }
}

static IDirectDrawSurface7 *plain_surface(int w, int h, DWORD caps)
{
    DDSURFACEDESC2 d;
    IDirectDrawSurface7 *s = NULL;
    ZeroMemory(&d, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    d.dwWidth = (DWORD)w;
    d.dwHeight = (DWORD)h;
    d.ddsCaps.dwCaps = caps | DDSCAPS_VIDEOMEMORY;
    if (caps & DDSCAPS_ZBUFFER) {
        d.dwFlags |= DDSD_PIXELFORMAT;
        d.ddpfPixelFormat.dwSize = sizeof d.ddpfPixelFormat;
        d.ddpfPixelFormat.dwFlags = DDPF_ZBUFFER;
        d.ddpfPixelFormat.dwZBufferBitDepth = 16;
        d.ddpfPixelFormat.dwZBitMask = 0xFFFF;
    }
    return SUCCEEDED(IDirectDraw7_CreateSurface(dd, &d, &s, NULL)) ? s : NULL;
}

#define MOST_CHANGES 4

/* the texture not used for the longest time, unless the commands that wait need it */
static BOOL evict(void)
{
    if (!oldest)
        return FALSE;
    chip_flush();
    chip_wait();
    if (oldest->direct)                 /* half of it is enough */
        oldest->pal_changes = MOST_CHANGES;
    chip_drop(oldest);
    return TRUE;
}

static void leave_queue(TEX *t)
{
    if (t->older) t->older->newer = t->newer; else if (oldest == t) oldest = t->newer;
    if (t->newer) t->newer->older = t->older; else if (newest == t) newest = t->older;
    t->older = t->newer = NULL;
}
static void join_queue(TEX *t)
{
    t->older = newest;
    t->newer = NULL;
    if (newest) newest->newer = t; else oldest = t;
    newest = t;
}

void chip_drop(TEX *t)
{
    if (!t->nsurface)
        return;
    chip_flush();                       /* what waits may need it */
    for (int i = t->nsurface; i--;) {
        forget_surface(t->surface[i]);
        IDirectDrawSurface7_Release(t->surface[i]);
        t->surface[i] = NULL;
    }
    leave_queue(t);
    if (held_ts[0][D3DTSS_TEXTUREMAP] == t->handle)
        held_ts[0][D3DTSS_TEXTUREMAP] = NO_VALUE;
    if (held_ts[1][D3DTSS_TEXTUREMAP] == t->handle)
        held_ts[1][D3DTSS_TEXTUREMAP] = NO_VALUE;
    t->nsurface = 0;
    t->handle = 0;
    for (int i = 0; i < LEVELS; i++) {
        t->level[i].dirty = t->level[i].data != NULL;
        t->level[i].y0 = 0;
        t->level[i].y1 = t->level[i].h;
    }
}

static BOOL create_texture(TEX *t, int levels)
{
    static const struct { DWORD bits, a, r, g, b; } f[] = {
        { 0, 0, 0, 0, 0 }, { 16, 0, 0xF800, 0x7E0, 0x1F }, { 16, 0x8000, 0x7C00, 0x3E0, 0x1F },
        { 16, 0xF000, 0xF00, 0xF0, 0xF }, { 32, 0xFF000000, 0xFF0000, 0xFF00, 0xFF }, { 8, 0, 0, 0, 0 } };
    const int format = t->direct ? F_565 : t->format;
    DDSURFACEDESC2 d;
    IDirectDrawSurface7 *s = NULL;

    ZeroMemory(&d, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    d.dwWidth = (DWORD)t->level[0].w;
    d.dwHeight = (DWORD)t->level[0].h;
    d.ddsCaps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_VIDEOMEMORY;
    if (levels > 1) {
        d.dwFlags |= DDSD_MIPMAPCOUNT;
        d.dwMipMapCount = (DWORD)levels;
        d.ddsCaps.dwCaps |= DDSCAPS_MIPMAP | DDSCAPS_COMPLEX;
    }
    d.ddpfPixelFormat.dwSize = sizeof d.ddpfPixelFormat;
    d.ddpfPixelFormat.dwFlags = DDPF_RGB | (f[format].a ? DDPF_ALPHAPIXELS : 0) |
                                (format == F_P8 ? DDPF_PALETTEINDEXED8 : 0);
    d.ddpfPixelFormat.dwRGBBitCount = f[format].bits;
    d.ddpfPixelFormat.dwRBitMask = f[format].r;
    d.ddpfPixelFormat.dwGBitMask = f[format].g;
    d.ddpfPixelFormat.dwBBitMask = f[format].b;
    d.ddpfPixelFormat.dwRGBAlphaBitMask = f[format].a;
    for (;;) {
        HRESULT hr = IDirectDraw7_CreateSurface(dd, &d, &s, NULL);
        if (SUCCEEDED(hr))
            break;
        if (hr != DDERR_OUTOFVIDEOMEMORY || !evict()) {
            lacks(hr == DDERR_OUTOFVIDEOMEMORY ? "a texture: no video memory" : "a texture: DirectDraw refuses it");
            return FALSE;
        }
    }
    t->surface[0] = s;
    t->nsurface = 1;
    while (t->nsurface < levels) {
        DDSCAPS2 c = { .dwCaps = DDSCAPS_TEXTURE | DDSCAPS_MIPMAP };
        if (FAILED(IDirectDrawSurface7_GetAttachedSurface(s, &c, &t->surface[t->nsurface])))
            break;
        s = t->surface[t->nsurface++];
    }
    t->handle = introduce(t->surface[0]);
    join_queue(t);
    if (!t->direct)
        t->pal_shown = 0;
    for (int i = 0; i < t->nsurface; i++) {
        t->level[i].dirty = 1;
        t->level[i].y0 = 0;
        t->level[i].y1 = t->level[i].h;
    }
    return TRUE;
}

/* the rows that changed */
void chip_upload(TEX *t)
{
    WORD colours[256];
    chip_flush();                       /* what waits is to be drawn with the old ones */
    if (t->direct)
        to_format(F_565, (BYTE *)colours, (shared_palette(t) ? gc->pal : t->pal)[0], 256);
    for (int i = 0; i < t->nsurface; i++) {
        LEVEL *l = &t->level[i];
        DDSURFACEDESC2 d;
        DWORD row = (DWORD)(l->w * F_BYTES(t->format));
        if (!l->dirty || !l->data)
            continue;
        d.dwSize = sizeof d;
        if (FAILED(IDirectDrawSurface7_Lock(t->surface[i], NULL, &d, DDLOCK_WAIT | DDLOCK_WRITEONLY, NULL))) {
            lost = TRUE;
            return;
        }
        for (int y = l->y0; y < l->y1; y++) {
            const DWORD *from = (const DWORD *)(l->data + (DWORD)y * row);
            DWORD *to = (DWORD *)((BYTE *)d.lpSurface + y * d.lPitch);
            if (t->direct)
                for (int x = 0; x < l->w; x++)
                    ((WORD *)to)[x] = colours[((const BYTE *)from)[x]];
            else if (row < 4)
                CopyMemory(to, from, row);
            else
                for (DWORD n = row / 4; n; n--)
                    *to++ = *from++;
        }
        IDirectDrawSurface7_Unlock(t->surface[i], NULL);
        l->dirty = 0;
    }
}

/* The colours are by their number and not by the texture: several textures
 * with the same ones then need no new palette in the chip. */
#define PALETTES 1024
#define PALETTE_HANDLES 0x20000
static DWORD palette_has[PALETTES];     /* the number of the colours that the driver has there */

/* The chip has one palette. Where each texture has its own, as in Half-Life,
 * loading it over and over costs more time than drawing; such textures get
 * their colours when they are loaded. They look the same: the chip's palette
 * is 5-6-5 too. With one palette for all (Quake II), with one that changes
 * all the time, or when memory is short, they stay as they are. */
#define MANY_PALETTES 64

static void choose_direct(TEX *t)
{
    static DWORD last;
    static int switches;                /* from one palette to another */
    const DWORD id = shared_palette(t) ? gc->pal_id : t->pal_id;
    BOOL direct;

    if (t->format != F_P8) {            /* it was, before the program gave another picture */
        chip_drop(t);
        t->direct = 0;
        return;
    }
    if (id != last && switches < MANY_PALETTES)
        switches++;
    last = id;
    if (t->direct && t->nsurface && t->pal_shown != id && t->pal_changes < MOST_CHANGES)
        t->pal_changes++;
    direct = switches == MANY_PALETTES && t->pal_changes < MOST_CHANGES;
    if (direct != t->direct) {
        chip_drop(t);
        t->direct = (BYTE)direct;
    }
    if (direct && t->pal_shown != id) {
        t->pal_shown = id;
        for (int i = 0; i < t->nsurface; i++) {
            t->level[i].dirty = 1;
            t->level[i].y0 = 0;
            t->level[i].y1 = t->level[i].h;
        }
    }
}

static DWORD surface_of(TEX *t)
{
    BOOL mips = t->min != GL_NEAREST && t->min != GL_LINEAR;
    int levels = 1;
    if (mips)
        while (levels < LEVELS && t->level[levels].data && (t->level[levels - 1].w > 1 || t->level[levels - 1].h > 1))
            levels++;
    if (t->nsurface && t->nsurface < levels)
        chip_drop(t);
    if (t->format == F_P8 || t->direct)
        choose_direct(t);
    if (!t->nsurface && !create_texture(t, levels))
        return 0;
    for (int i = 0; i < t->nsurface; i++)
        if (t->level[i].dirty) {
            chip_upload(t);
            break;
        }
    if (t->format == F_P8 && !t->direct) {
        BOOL shared = shared_palette(t);
        DWORD id = shared ? gc->pal_id : t->pal_id;
        DWORD *has = &palette_has[id % PALETTES];
        if (*has != id) {
            D3DHAL_DP2UPDATEPALETTE *u = command(D3DDP2OP_UPDATEPALETTE, 1, sizeof *u + 1024);
            *has = id;
            u->dwPaletteHandle = PALETTE_HANDLES + id % PALETTES;
            u->wStartIndex = 0;
            u->wNumEntries = 256;
            CopyMemory(u + 1, shared ? gc->pal : t->pal, 1024);
        }
        if (t->pal_shown != id) {
            D3DHAL_DP2SETPALETTE *s = command(D3DDP2OP_SETPALETTE, 1, sizeof *s);
            t->pal_shown = id;
            s->dwPaletteHandle = PALETTE_HANDLES + id % PALETTES;
            s->dwPaletteFlags = 0;
            s->dwSurfaceHandle = t->handle;
        }
    }
    if (t->used != moment) {
        t->used = moment;
        leave_queue(t);
        join_queue(t);
    }
    return t->handle;
}

/* ----------------------------------------------------------- windows */

int chip_bpp(void)
{
    HDC dc = GetDC(NULL);
    int n = GetDeviceCaps(dc, BITSPIXEL) * GetDeviceCaps(dc, PLANES);
    ReleaseDC(NULL, dc);
    return n;
}

BOOL chip_start(void)
{
    M1GLHAL_GET start;
    DDSURFACEDESC2 d;
    HMODULE m;

    if (hal)
        return TRUE;
    if (!win16_lock)
        GetpWin16Lock(&win16_lock);
    if (!dd) {
        if (FAILED(DirectDrawCreateEx(NULL, (void **)&dd, &IID_IDirectDraw7, NULL)))
            return FALSE;
        IDirectDraw7_SetCooperativeLevel(dd, NULL, DDSCL_NORMAL | DDSCL_FPUPRESERVE);
    }
    ZeroMemory(&d, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS;
    d.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    if (!primary && FAILED(IDirectDraw7_CreateSurface(dd, &d, &primary, NULL)))
        return FALSE;
    if (!clipper) {
        IDirectDraw7_CreateClipper(dd, 0, &clipper, NULL);
        if (clipper)
            IDirectDrawSurface7_SetClipper(primary, clipper);
    }
    m = LoadLibraryA("ATIM1DD.DLL");
    start = m ? (M1GLHAL_GET)GetProcAddress(m, "OpenGLCalls") : NULL;
    if (!start || !(hal = start(M1GLHAL_VERSION)))
        return FALSE;
    if (!commands) {
        commands = get(CMD_SIZE);
        chip.vb = (BYTE *)(((DWORD)get(VB_SIZE * 40 + 32) + 31) & ~31u);
    }
    cmd = commands;
    set_end();
    chip.stride = 32;
    chip.nv = 0;
    moment = 1;
    bpp = chip_bpp();
    return commands != NULL;
}

static void nothing_held(void)
{
    for (int i = 0; i < 256; i++)
        held_rs[i] = NO_VALUE;
    for (int i = 0; i < 32; i++)
        held_ts[0][i] = held_ts[1][i] = NO_VALUE;
    held_view.w = 0;
}

static void release_window(WIN *w)
{
    if (target == w) {
        chip_flush();
        target = NULL;
    }
    if (w->context) {
        D3DHAL_CONTEXTDESTROYDATA d = { .dwhContext = w->context };
        ENTER();
        hal->ContextDestroy(&d);
        LEAVE();
        w->context = 0;
    }
    if (w->back)
        IDirectDrawSurface7_Release(w->back);
    if (w->z)
        IDirectDrawSurface7_Release(w->z);
    w->back = w->z = NULL;
}

static BOOL surfaces_for(WIN *w)
{
    D3DHAL_CONTEXTCREATEDATA d;
    int tall = (w->w + 7) & ~7;

    chip_flush();
    for (;;) {
        w->back = plain_surface(tall, w->h, DDSCAPS_OFFSCREENPLAIN | DDSCAPS_3DDEVICE);
        if (w->back && (w->z = plain_surface(tall, w->h, DDSCAPS_ZBUFFER)))
            break;
        if (w->back)
            IDirectDrawSurface7_Release(w->back);
        w->back = NULL;
        if (!evict())
            return FALSE;
    }
    ZeroMemory(&d, sizeof d);
    d.lpDDLcl = ((LPDDRAWI_DIRECTDRAW_INT)dd)->lpLcl;
    d.lpDDSLcl = ((LPDDRAWI_DDRAWSURFACE_INT)w->back)->lpLcl;
    d.lpDDSZLcl = ((LPDDRAWI_DDRAWSURFACE_INT)w->z)->lpLcl;
    d.dwPID = GetCurrentProcessId();
    ENTER();
    hal->ContextCreate(&d);
    LEAVE();
    if (d.ddrval != DD_OK) {
        lacks("this window: the driver takes no context");
        release_window(w);
        return FALSE;
    }
    w->context = d.dwhContext;
    if (target == w)
        target = NULL;
    return TRUE;
}

/* after another program or a change of the mode took the video memory */
static void restore(void)
{
    lost = FALSE;
    cmd = commands;
    chip.index = NULL;
    nagain = 0;
    again_bytes = 0;
    set_end();
    states_end = NULL;
    chip.nv = 0;
    moment++;
    chip_wait();
    while (oldest)
        chip_drop(oldest);
    for (WIN *w = windows; w; w = w->link)
        release_window(w);
    target = NULL;
    if (primary && FAILED(IDirectDrawSurface7_Restore(primary)))
        IDirectDraw7_RestoreAllSurfaces(dd);
    bpp = chip_bpp();
}

WIN *chip_window(HWND wnd)
{
    WIN *w;
    RECT r;

    for (w = windows; w && w->wnd != wnd; w = w->link)
        ;
    if (!w) {
        for (WIN **p = &windows; *p;) { /* windows that are no more */
            WIN *o = *p;
            if (!IsWindow(o->wnd) && !(gc && gc->win == o)) {
                *p = o->link;
                release_window(o);
                drop(o);
            } else
                p = &o->link;
        }
        if (!(w = get(sizeof *w)))
            return NULL;
        w->wnd = wnd;
        w->link = windows;
        windows = w;
    }
    if (lost || (primary && IDirectDrawSurface7_IsLost(primary) != DD_OK))
        restore();
    if (GetClientRect(wnd, &r) && r.right > 0 && r.bottom > 0 && (r.right != w->w || r.bottom != w->h || !w->back)) {
        if (r.right > 2048)
            r.right = 2048;
        if (r.bottom > 2048)
            r.bottom = 2048;
        release_window(w);
        w->w = r.right;
        w->h = r.bottom;
        w->bpp = bpp;
        surfaces_for(w);
        if (gc)
            gc->dirty |= D_ALL;
    }
    return w;
}

void chip_window_gone(WIN *w)
{
    for (WIN **p = &windows; *p; p = &(*p)->link)
        if (*p == w) {
            *p = w->link;
            break;
        }
    release_window(w);
    drop(w);
}

void chip_target(void)
{
    if (!gc->win)
        return;
    if (lost || !gc->win->back)
        chip_window(gc->win->wnd);
    if (target != gc->win) {
        chip_flush();
        target = gc->win;
        nothing_held();
        gc->dirty |= D_ALL;
    }
}

void chip_wait(void)
{
    ENTER();
    hal->Wait();
    LEAVE();
}

/* wglSwapIntervalEXT(n): a frame stays for n refreshes. One that comes
 * later than that is shown at once: waiting for the next blank would only
 * make a slow game slower still. */
static void wait_turn(WIN *w)
{
    static LONGLONG refresh;            /* the length of one in the mode that "mode" is for */
    static DWORD mode;
    DWORD m = MAKELONG(GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    LONGLONG now;
    if (mode != m) {
        LONGLONG from;
        mode = m;
        IDirectDraw7_WaitForVerticalBlank(dd, DDWAITVB_BLOCKBEGIN, NULL);
        QueryPerformanceCounter((LARGE_INTEGER *)&from);
        IDirectDraw7_WaitForVerticalBlank(dd, DDWAITVB_BLOCKBEGIN, NULL);
        QueryPerformanceCounter((LARGE_INTEGER *)&now);
        refresh = now - from;
        w->shown = now;
        return;
    }
    QueryPerformanceCounter((LARGE_INTEGER *)&now);
    if (now - w->shown < refresh * w->interval)
        do {
            IDirectDraw7_WaitForVerticalBlank(dd, DDWAITVB_BLOCKBEGIN, NULL);
            QueryPerformanceCounter((LARGE_INTEGER *)&now);
        } while (now - w->shown < refresh * w->interval - refresh / 2);
    w->shown = now;
}

BOOL chip_swap(WIN *w)
{
    RECT to, from = { 0, 0, w->w, w->h };
    POINT p = { 0, 0 };
    HRESULT hr = DD_OK;

    chip_flush();
    if (!w->back || lost) {
        chip_window(w->wnd);
        return TRUE;
    }
    ClientToScreen(w->wnd, &p);
    SetRect(&to, p.x, p.y, p.x + w->w, p.y + w->h);
    IDirectDrawClipper_SetHWnd(clipper, 0, w->wnd);
    if (w->interval > 0)
        wait_turn(w);
    if (IsWindowVisible(w->wnd) && !IsIconic(w->wnd))
        hr = IDirectDrawSurface7_Blt(primary, &to, w->back, &from, DDBLT_WAIT, NULL);
    if (hr == DDERR_SURFACELOST)
        lost = TRUE;
    chip_window(w->wnd);                /* it may have another size now */
    return TRUE;
}

/* ------------------------------------------------------------ states */

static DWORD compare(GLenum f) { return f - GL_NEVER + D3DCMP_NEVER; }

static DWORD factor(GLenum f, BOOL source)
{
    switch (f) {
    case GL_ZERO: return D3DBLEND_ZERO;
    case GL_ONE: return D3DBLEND_ONE;
    case GL_SRC_COLOR: return D3DBLEND_SRCCOLOR;
    case GL_ONE_MINUS_SRC_COLOR: return D3DBLEND_INVSRCCOLOR;
    case GL_SRC_ALPHA: return D3DBLEND_SRCALPHA;
    case GL_ONE_MINUS_SRC_ALPHA: return D3DBLEND_INVSRCALPHA;
    /* the buffer has no alpha: it reads as 1 */
    case GL_DST_ALPHA: return D3DBLEND_ONE;
    case GL_ONE_MINUS_DST_ALPHA: return D3DBLEND_ZERO;
    case GL_DST_COLOR: return D3DBLEND_DESTCOLOR;
    case GL_ONE_MINUS_DST_COLOR: return D3DBLEND_INVDESTCOLOR;
    case GL_SRC_ALPHA_SATURATE: return D3DBLEND_ZERO;   /* min(As, 1 - 1) */
    }
    return source ? D3DBLEND_ONE : D3DBLEND_ZERO;
}

static BOOL has_alpha(GLenum base)
{
    return base == GL_RGBA || base == GL_ALPHA || base == GL_LUMINANCE_ALPHA || base == GL_INTENSITY;
}

/* the first six of own_states[] */
static void look_of(DWORD *v, const TEX *t)
{
    static const BYTE min[4] = { D3DTFN_POINT, D3DTFN_LINEAR, D3DTFN_POINT, D3DTFN_LINEAR };
    v[0] = t->handle;
    v[1] = t->wrap_s == GL_REPEAT ? D3DTADDRESS_WRAP : D3DTADDRESS_CLAMP;
    v[2] = t->wrap_t == GL_REPEAT && t->target ? D3DTADDRESS_WRAP : D3DTADDRESS_CLAMP;
    v[3] = t->mag == GL_NEAREST ? D3DTFG_POINT : D3DTFG_LINEAR;
    v[4] = min[t->min & 3];             /* the last bit of all six names */
    v[5] = t->min < GL_NEAREST_MIPMAP_NEAREST ? D3DTFP_NONE : t->min < GL_NEAREST_MIPMAP_LINEAR ? D3DTFP_POINT : D3DTFP_LINEAR;
}

static void show(int stage, const TEX *t)
{
    DWORD v[6];
    look_of(v, t);
    for (int i = 0; i < 6; i++)
        ts(stage, own_states[i], v[i]);
}

/* A texture with GL_BLEND goes from the vertex's colour f to one of the
 * environment c. The chip draws texel * colour + specular: with c above f
 * that is t * (c - f) + f, else (1 - t) * (f - c) + c, for each of red,
 * green and blue on its own. */

static void stage_off(int stage)
{
    ts(stage, D3DTSS_COLOROP, D3DTOP_DISABLE);
    ts(stage, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
}

/* The chip's level is never below the right one and up to half a one above,
 * see deep_polygon(), and it rounds up. */
static DWORD level_bias(const TEX *t, float bias)
{
    union { float f; DWORD d; } u = { bias - (t->nsurface > 1 ? 0.5f : 0) };
    return u.d;
}

static void second_is(const TEX *t, float bias)
{
    OWN o;
    look_of(o.v, t);
    o.v[6] = level_bias(t, bias);
    if (!same(&o, &second)) {
        close_list();                   /* that one is still with the other */
        second = o;
    }
}

/* the second texture can wait, see draw_again() */
static BOOL one_by_one(TEX *const *t, const UNIT *const *u)
{
    const STATE *s = &gc->s;
    const BYTE *on = s->on;
    return on[E_DEPTH_TEST] && s->depth.mask && (s->depth.func == GL_LEQUAL || s->depth.func == GL_LESS) &&
           !on[E_BLEND] && !on[E_ALPHA_TEST] && !on[E_FOG] && !on[E_COLOR_LOGIC_OP] && !chip.blend_env &&
           s->buf.mask[0] && s->buf.mask[1] && s->buf.mask[2] && u[1]->mode == GL_MODULATE && t[1]->base != GL_ALPHA &&
           t[1]->format != F_P8 && !t[1]->inverted;
}

static GLenum shown_base[2];            /* what the stages were set for, */
static int shown_n;                     /* and how many; -1: chip_rebind() cannot do it */

BOOL chip_rebind(void)
{
    TEX *t[2];
    if (shown_n < 1 || target != gc->win || !gc->win || !gc->win->back || lost)
        return FALSE;
    for (int i = 0; i < shown_n; i++) {
        const UNIT *unit = &gc->s.tex.unit[chip.unit[i]];
        TEX *x = unit->bound[gc->s.on[E_TEXTURE_2D + chip.unit[i] * E_UNIT]];
        if (!look_at(x) || x->base != shown_base[i] || x->inverted || !surface_of(x))
            return FALSE;
        t[i] = x;
    }
    if (!t[0]->nsurface || (twice && t[1]->format == F_P8))     /* the second pushed it out */
        return FALSE;
    if (twice)
        second_is(t[1], gc->s.tex.unit[chip.unit[1]].bias);
    for (int i = 0; i < (twice ? 1 : shown_n); i++) {
        ts(i, D3DTSS_MIPMAPLODBIAS, level_bias(t[i], gc->s.tex.unit[chip.unit[i]].bias));
        show(i, t[i]);
    }
    return TRUE;
}

static void environments(void)
{
    TEX *t[2] = { NULL, NULL };
    const UNIT *u[2];
    int n = 0, enabled = 0;

    shown_n = -1;
    for (int i = 0; i < UNITS; i++) {
        const BYTE *on = gc->s.on + E_TEXTURE_1D + i * E_UNIT;
        const UNIT *unit = &gc->s.tex.unit[i];
        TEX *x = on[1] ? unit->bound[1] : on[0] ? unit->bound[0] : NULL;
        GLenum base;
        enabled += x != NULL;
        if (!x || !look_at(x))
            continue;
        base = x->base;
        /* the second one replaces what the first gave */
        if (n && (unit->mode == GL_REPLACE || unit->mode == GL_DECAL) && !has_alpha(base))
            n = 0;
        t[n] = x;
        chip.unit[n] = i;
        u[n++] = unit;
    }
    chip.blend_env = 0;
    for (int i = 0; i < n; i++) {
        const float *c = u[i]->color;
        t[i]->want_inverted = 0;
        if (u[i]->mode != GL_BLEND || t[i]->base == GL_ALPHA)
            continue;
        if (i || n > 1) {
            /* f * (1 - t) + c * t: with black only f * (1 - t) is left */
            if (c[0] + c[1] + c[2] > 0.02f)
                lacks("GL_BLEND with a colour on two textures");
            t[i]->want_inverted = 7;
        } else {
            DWORD env = pack_argb(c[0], c[1], c[2], 0);
            chip.blend_env = 1;
            chip.env_down = 0;
            for (int k = 0; k < 3; k++)
                if ((env >> (16 - 8 * k) & 255) < (gc->argb >> (16 - 8 * k) & 255)) {
                    chip.env_down |= 0xFF0000u >> 8 * k;
                    t[i]->want_inverted |= (BYTE)(1 << k);
                }
        }
    }
    for (int i = 0; i < n; i++) {
        DWORD h;
        if (t[i]->want_inverted != t[i]->inverted) {
            chip_drop(t[i]);
            for (int l = 0; l < LEVELS; l++)
                if (t[i]->level[l].data) {
                    int px = t[i]->level[l].w * t[i]->level[l].h, bytes = F_BYTES(t[i]->format);
                    static const DWORD rgb[][3] = { { 0, 0, 0 }, { 0xF800F800, 0x07E007E0, 0x1F001F }, { 0x7C007C00, 0x03E003E0, 0x1F001F },
                                                    { 0x0F000F00, 0xF000F0, 0xF000F }, { 0xFF0000, 0xFF00, 0xFF }, { 0, 0, 0 } };
                    DWORD x = 0;
                    BYTE *p = t[i]->level[l].data;
                    for (int k = 0; k < 3; k++)
                        if ((t[i]->want_inverted ^ t[i]->inverted) >> k & 1)
                            x |= rgb[t[i]->format][k];
                    for (int k = 0; k < px * bytes; k++)
                        p[k] ^= (BYTE)(x >> 8 * (k & 3));
                }
            t[i]->inverted = t[i]->want_inverted;
        }
        h = surface_of(t[i]);
        if (!h) {                       /* as if it were off */
            if (!i && n > 1) {
                t[0] = t[1];
                u[0] = u[1];
                chip.unit[0] = chip.unit[1];
                i--;
            }
            n--;
        }
    }
    if (n == 2 && !t[0]->nsurface) {    /* the second pushed it out */
        t[0] = t[1];
        u[0] = u[1];
        chip.unit[0] = chip.unit[1];
        n = 1;
    }
    if (n == 2 && chip.stride == 32) {
        chip_flush();
        chip.stride = 40;
    }
    if (!n) {
        chip.unit[0] = chip.unit[1] = -1;
        ts(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
        ts(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
        ts(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        ts(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
        ts(0, D3DTSS_TEXTUREMAP, 0);
        stage_off(1);
        return;
    }
    if (n == 1)
        chip.unit[1] = -1;
    else if ((twice = one_by_one(t, u)))
        second_is(t[1], u[1]->bias);
    for (int i = 0; i < (twice ? 1 : n); i++) {
        BOOL alpha = has_alpha(t[i]->base);
        DWORD c = D3DTOP_MODULATE, a = alpha ? D3DTOP_MODULATE : D3DTOP_SELECTARG2;
        switch (u[i]->mode) {
        case GL_REPLACE:
            if (t[i]->base == GL_ALPHA)
                a = D3DTOP_SELECTARG1;
            else {
                c = D3DTOP_SELECTARG1;
                a = alpha ? D3DTOP_SELECTARG1 : D3DTOP_SELECTARG2;
            }
            break;
        case GL_DECAL:
            a = D3DTOP_SELECTARG2;
            c = alpha ? D3DTOP_BLENDTEXTUREALPHA : D3DTOP_SELECTARG1;
            break;
        case GL_ADD:
            if (t[i]->base != GL_ALPHA)
                c = D3DTOP_ADD;
            if (t[i]->base == GL_INTENSITY)
                a = D3DTOP_ADD;
            if (!i && n > 1 && u[1]->mode != GL_ADD && u[1]->mode != GL_REPLACE)
                lacks("GL_ADD before another operation");
            break;
        }
        ts(i, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        ts(i, D3DTSS_COLORARG2, D3DTA_CURRENT);
        ts(i, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        ts(i, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
        ts(i, D3DTSS_COLOROP, c);
        ts(i, D3DTSS_ALPHAOP, a);
        ts(i, D3DTSS_TEXCOORDINDEX, (DWORD)i);
        ts(i, D3DTSS_MIPMAPLODBIAS, level_bias(t[i], u[i]->bias));
        show(i, t[i]);
    }
    if (n == 1 || twice)
        stage_off(1);
    if (n == enabled && !chip.blend_env && !t[0]->inverted && (n == 1 || !t[1]->inverted)) {
        shown_n = n;
        for (int i = 0; i < n; i++)
            shown_base[i] = t[i]->base;
    }
}

/* other states follow */
static void chip_twice(void)
{
    close_list();
    draw_again();
    twice = FALSE;
}

void chip_flat(BOOL flat)
{
    chip.flat = flat;
    rs(D3DRENDERSTATE_SHADEMODE, flat ? D3DSHADE_FLAT : D3DSHADE_GOURAUD);
}

static void view_command(int x0, int y0, int x1, int y1)
{
    D3DHAL_DP2VIEWPORTINFO *v;
    if (held_view.w && held_view.x == (DWORD)x0 && held_view.y == (DWORD)y0 && held_view.w == (DWORD)(x1 - x0) &&
        held_view.h == (DWORD)(y1 - y0))
        return;
    v = command(D3DDP2OP_VIEWPORTINFO, 1, sizeof *v);
    v->dwX = held_view.x = (DWORD)x0;
    v->dwY = held_view.y = (DWORD)y0;
    v->dwWidth = held_view.w = (DWORD)(x1 - x0);
    v->dwHeight = held_view.h = (DWORD)(y1 - y0);
}

/* The chip clips to the window and the scissor: vertices are in pixels
 * already, so that the driver's viewport is free for this. */
static BOOL clip_to(void)
{
    const STATE *s = &gc->s;
    int x0 = 0, y0 = 0, x1 = gc->win->w, y1 = gc->win->h;
    if (s->on[E_SCISSOR_TEST]) {
        int l = s->scissor.x, r = l + s->scissor.w, b = y1 - s->scissor.y, t = b - s->scissor.h;
        x0 = l > 0 ? l : 0;
        x1 = r < x1 ? r : x1;
        y0 = t > 0 ? t : 0;
        y1 = b < y1 ? b : y1;
    }
    if (x0 >= x1 || y0 >= y1)
        return FALSE;
    view_command(x0, y0, x1, y1);
    return TRUE;
}

void chip_states(void)
{
    const STATE *s = &gc->s;
    const BYTE *on = s->on;
    BOOL blend, clips;
    DWORD sf = D3DBLEND_ONE, df = D3DBLEND_ZERO;
    int masks = !!s->buf.mask[0] + !!s->buf.mask[1] + !!s->buf.mask[2];

    chip_target();
    chip_twice();
    if (!gc->win || !gc->win->back) {
        chip.draws = FALSE;
        return;
    }
    clips = clip_to();
    environments();

    blend = on[E_BLEND];
    if (blend) {
        sf = factor(s->buf.src, TRUE);
        df = factor(s->buf.dst, FALSE);
    }
    if (on[E_COLOR_LOGIC_OP] && s->buf.logic != GL_COPY) {
        if (s->buf.logic == GL_NOOP)
            masks = 0;
        else
            lacks("logical operations");
    }
    if (!masks) {                       /* depth alone */
        blend = TRUE;
        sf = D3DBLEND_ZERO;
        df = D3DBLEND_ONE;
    } else if (masks < 3)
        lacks("a mask of single colours");
    chip.draws = clips && (masks || (on[E_DEPTH_TEST] && s->depth.mask));

    rs(D3DRENDERSTATE_ALPHABLENDENABLE, (DWORD)blend);
    if (blend) {
        rs(D3DRENDERSTATE_SRCBLEND, sf);
        rs(D3DRENDERSTATE_DESTBLEND, df);
    }
    rs(D3DRENDERSTATE_ALPHATESTENABLE, on[E_ALPHA_TEST]);
    if (on[E_ALPHA_TEST]) {
        rs(D3DRENDERSTATE_ALPHAFUNC, compare(s->buf.alpha_func));
        rs(D3DRENDERSTATE_ALPHAREF, unit_byte(s->buf.alpha_ref));
    }
    rs(D3DRENDERSTATE_ZENABLE, on[E_DEPTH_TEST]);
    if (on[E_DEPTH_TEST]) {
        rs(D3DRENDERSTATE_ZFUNC, compare(s->depth.func));
        rs(D3DRENDERSTATE_ZWRITEENABLE, s->depth.mask);
    }
    {
        DWORD cull = D3DCULL_NONE;
        if (on[E_CULL_FACE] && s->polygon.cull != GL_FRONT_AND_BACK)
            /* Direct3D names what goes away, as seen with y down */
            cull = (s->polygon.cull == GL_BACK) == (s->polygon.face == GL_CCW) ? D3DCULL_CW : D3DCULL_CCW;
        rs(D3DRENDERSTATE_CULLMODE, cull);
        chip.cull = cull == D3DCULL_CW ? 1 : cull == D3DCULL_CCW ? 2 : 0;
    }
    rs(D3DRENDERSTATE_DITHERENABLE, on[E_DITHER]);
    rs(D3DRENDERSTATE_FOGENABLE, on[E_FOG]);
    if (on[E_FOG])
        rs(D3DRENDERSTATE_FOGCOLOR, pack_argb(s->fog.color[0], s->fog.color[1], s->fog.color[2], 1));
    chip.specular = chip.blend_env || (on[E_LIGHTING] && s->light.control == GL_SEPARATE_SPECULAR_COLOR);
    rs(D3DRENDERSTATE_SPECULARENABLE, (DWORD)chip.specular);
    rs(D3DRENDERSTATE_TEXTUREPERSPECTIVE, 1);
    rs(D3DRENDERSTATE_FILLMODE, D3DFILL_SOLID);
    rs(D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_NONE);
    rs(D3DRENDERSTATE_COLORKEYENABLE, 0);
    rs(D3DRENDERSTATE_SHADEMODE, chip.flat ? D3DSHADE_FLAT : D3DSHADE_GOURAUD);
    if (on[E_STENCIL_TEST])
        lacks("a stencil buffer");
    if (on[E_LINE_STIPPLE] || on[E_POLYGON_STIPPLE])
        lacks("stippled lines and polygons");
}

/* A picture as a texture: nothing of the program's textures, lights and
 * fog, the rest of its states stays. */
void chip_quad_states(TEX *t, BOOL blend_alpha)
{
    static const TEX *last;
    static BOOL last_alpha;
    if ((gc->dirty & (D_STATE | D_QUADS)) == D_QUADS && t == last && blend_alpha == last_alpha && t->nsurface && !t->level[0].dirty &&
        target == gc->win && !lost)
        return;                         /* letter after letter */
    chip_states();                      /* target, scissor, depth, blending */
    gc->dirty |= D_STATE;
    if (!chip.draws)
        return;
    gc->dirty = (gc->dirty & ~(DWORD)D_STATE) | D_QUADS;
    last = t;
    last_alpha = blend_alpha;
    if (!surface_of(t)) {
        chip.draws = FALSE;
        gc->dirty |= D_STATE;
        return;
    }
    chip.unit[0] = 0;
    chip.unit[1] = -1;
    chip_flat(FALSE);
    ts(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    ts(0, D3DTSS_COLORARG2, D3DTA_CURRENT);
    ts(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    ts(0, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
    ts(0, D3DTSS_COLOROP, blend_alpha ? D3DTOP_MODULATE : D3DTOP_SELECTARG1);
    ts(0, D3DTSS_ALPHAOP, blend_alpha ? D3DTOP_MODULATE : D3DTOP_SELECTARG1);
    ts(0, D3DTSS_TEXCOORDINDEX, 0);
    ts(0, D3DTSS_MIPMAPLODBIAS, 0);
    show(0, t);
    stage_off(1);
    rs(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
    rs(D3DRENDERSTATE_FOGENABLE, 0);
    rs(D3DRENDERSTATE_SPECULARENABLE, 0);
    if (blend_alpha && !gc->s.on[E_ALPHA_TEST]) {       /* only where the bitmap has ones */
        rs(D3DRENDERSTATE_ALPHATESTENABLE, 1);
        rs(D3DRENDERSTATE_ALPHAFUNC, D3DCMP_GREATER);
        rs(D3DRENDERSTATE_ALPHAREF, 0);
    }
}

void chip_clear(GLbitfield mask)
{
    const STATE *s = &gc->s;
    D3DHAL_DP2CLEAR *c;
    DWORD flags = 0;

    chip_target();
    if (!gc->win || !gc->win->back)
        return;
    close_list();
    draw_again();                       /* twice stays: so do the states */
    if (!clip_to())
        return;
    if (mask & GL_COLOR_BUFFER_BIT && s->buf.draw != GL_NONE) {
        if (s->buf.mask[0] && s->buf.mask[1] && s->buf.mask[2])
            flags |= D3DCLEAR_TARGET;
        else if (s->buf.mask[0] || s->buf.mask[1] || s->buf.mask[2])
            lacks("a mask of single colours");
    }
    if (mask & GL_DEPTH_BUFFER_BIT && s->depth.mask)
        flags |= D3DCLEAR_ZBUFFER;
    if (!flags)
        return;
    c = command(D3DDP2OP_CLEAR, 1, 16 + sizeof(RECT));
    c->dwFlags = flags;
    c->dwFillColor = pack_argb(s->buf.clear[0], s->buf.clear[1], s->buf.clear[2], s->buf.clear[3]);
    c->dvFillDepth = s->depth.clear;
    c->dwFillStencil = 0;
    SetRect(&c->Rects[0], (int)held_view.x, (int)held_view.y, (int)(held_view.x + held_view.w), (int)(held_view.y + held_view.h));
}

/* the CPU's look at the picture or the depths */
BYTE *chip_lock(BOOL depth, int *pitch)
{
    DDSURFACEDESC2 d;
    IDirectDrawSurface7 *s;
    chip_target();
    chip_flush();
    if (!gc->win || !(s = depth ? gc->win->z : gc->win->back))
        return NULL;
    d.dwSize = sizeof d;
    if (FAILED(IDirectDrawSurface7_Lock(s, NULL, &d, DDLOCK_WAIT, NULL)))
        return NULL;
    *pitch = d.lPitch;
    return d.lpSurface;
}
void chip_unlock(BOOL depth)
{
    IDirectDrawSurface7_Unlock(depth ? gc->win->z : gc->win->back, NULL);
}

void chip_end(void)
{
    while (windows)
        chip_window_gone(windows);
    while (oldest)
        chip_drop(oldest);
    if (clipper)
        IDirectDrawClipper_Release(clipper);
    if (primary)
        IDirectDrawSurface7_Release(primary);
    if (dd)
        IDirectDraw7_Release(dd);
    ZeroMemory(palette_has, sizeof palette_has);
    clipper = NULL;
    primary = NULL;
    dd = NULL;
    hal = NULL;
}
