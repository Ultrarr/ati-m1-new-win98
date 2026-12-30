/* D3DTEST.EXE - does the display driver's Direct3D HAL draw what it should?
 * Each scene is drawn by the HAL and by the runtime's software device, and
 * the two pictures are compared. A pixel fails when a colour channel is off
 * by more than the scene allows (the chip works with fewer bits); a scene
 * fails when more than 2% of the pixels do (edges may differ by a pixel;
 * in "perspective" 5%: both devices approximate it).
 *
 *   D3DTEST [/V] [/A | /M | /N]
 *     /V also prints the first pixels that differ
 *     /A puts the textures into AGP memory, /M and /N only every other one
 *
 * Results go to C:\D3DTEST.LOG and to port E9 (the emulators' debug port).
 * SPDX-License-Identifier: MIT */
#define COBJMACROS
#define INITGUID
#define DIRECTDRAW_VERSION 0x0700
#define DIRECT3D_VERSION 0x0700
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>
#include <stdarg.h>

#define W 256
#define H 128

struct vtx { float x, y, z, rhw; DWORD c, s; float u, v, u2, v2; };
#define FVF (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX2)

static HANDLE log_file;
static IDirectDraw7 *dd;
static IDirect3D7 *d3d;
static int verbose;

/* one of the two devices, with its own surfaces */
enum { T565, T1555, T4444, T8888, TLIGHT, TMIPS, TKEYED, TSMALL, TP8, TP8MIPS, TP8OTHER, TP8KEYED, NTEX };
static struct dev {
    IDirect3DDevice7 *d;
    IDirectDrawSurface7 *rt, *zb, *tex[NTEX];
    float shift;        /* the chip's pixel centres lie half a pixel off */
} hw = { 0 }, sw = { .shift = -0.5f };
static IDirect3DDevice7 *dev;
static struct dev *on;

static void say(const char *fmt, ...)
{
    char b[512];
    DWORD n;
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(b, fmt, ap);
    va_end(ap);
    lstrcatA(b, "\r\n");
    if (log_file != INVALID_HANDLE_VALUE)
        WriteFile(log_file, b, (DWORD)lstrlenA(b), &n, NULL);
    for (const char *p = b; *p; p++)
        if (*p != '\r')
            __asm__ volatile("outb %0, $0xe9" : : "a"(*p));
}

#define TRY(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { say("D3DTEST: %s = %lx", #x, hr_); return hr_; } } while (0)

/* ----------------------------------------------------------- surfaces */

static const DDPIXELFORMAT formats[] = {
    { sizeof(DDPIXELFORMAT), DDPF_RGB, 0, { 16 }, { 0xF800 }, { 0x07E0 }, { 0x001F }, { 0 } },
    { sizeof(DDPIXELFORMAT), DDPF_RGB | DDPF_ALPHAPIXELS, 0, { 16 }, { 0x7C00 }, { 0x03E0 }, { 0x001F }, { 0x8000 } },
    { sizeof(DDPIXELFORMAT), DDPF_RGB | DDPF_ALPHAPIXELS, 0, { 16 }, { 0x0F00 }, { 0x00F0 }, { 0x000F }, { 0xF000 } },
    { sizeof(DDPIXELFORMAT), DDPF_RGB | DDPF_ALPHAPIXELS, 0, { 32 }, { 0xFF0000 }, { 0xFF00 }, { 0xFF }, { 0xFF000000 } },
    { sizeof(DDPIXELFORMAT), DDPF_RGB | DDPF_PALETTEINDEXED8, 0, { 8 }, { 0 }, { 0 }, { 0 }, { 0 } },
};
static const DDPIXELFORMAT depth = { sizeof(DDPIXELFORMAT), DDPF_ZBUFFER, 0, { 16 }, { 0 }, { 0xFFFF }, { 0 }, { 0 } };

static HRESULT surface(DWORD caps, DWORD caps2, DWORD w, DWORD h, const DDPIXELFORMAT *f, DWORD levels, IDirectDrawSurface7 **out)
{
    DDSURFACEDESC2 d;
    ZeroMemory(&d, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    d.dwWidth = w;
    d.dwHeight = h;
    d.ddsCaps.dwCaps = caps;
    d.ddsCaps.dwCaps2 = caps2;
    d.ddpfPixelFormat = *f;
    if (levels > 1) {
        d.dwFlags |= DDSD_MIPMAPCOUNT;
        d.dwMipMapCount = levels;
        d.ddsCaps.dwCaps |= DDSCAPS_COMPLEX | DDSCAPS_MIPMAP;
    }
    return IDirectDraw7_CreateSurface(dd, &d, out, NULL);
}

static DWORD field(DWORD v8, DWORD mask)
{
    int low = __builtin_ctz(mask), n = __builtin_popcount(mask);
    return (v8 >> (8 - n)) << low & mask;
}

/* blocks of 8 texels in different colours, a quarter of them see-through */
static DWORD texel(int kind, int level, DWORD x, DWORD y)
{
    DWORD bx = x << level >> 3, by = y << level >> 3, k = bx * 5 + by * 3;
    if (kind == TMIPS)
        k += level * 7;                         /* to see which level was drawn */
    if (kind == TLIGHT) {                       /* a light map: grey, darker to the right */
        DWORD g = 255 - bx * 32;
        return ((bx ^ by) & 1 ? 0x80000000 : 0xFF000000) | g << 16 | g << 8 | g;
    }
    if (kind == TSMALL)
        return x ^ y ? 0xFFF08040 : 0xFF40C0F0;
    if (kind == TKEYED && k % 3 == 0)
        return 0xFF00FF00;
    return ((k & 3) == 0 ? 0 : (k & 3) == 1 ? 0x80000000 : 0xFF000000) | (k * 47 & 0xF0) << 16 | (k * 89 & 0xF0) << 8 | (k * 151 & 0xF0);
}

/* 256 blocks of 4 texels, each with its own of the 256 colours */
static BYTE index_of(int level, DWORD x, DWORD y)
{
    return (BYTE)((y << level >> 2) * 16 + (x << level >> 2) + (DWORD)level * 40);
}

static HRESULT new_palette(IDirectDrawSurface7 *s, int seed)
{
    PALETTEENTRY e[256];
    IDirectDrawPalette *p;
    for (int i = 0; i < 256; i++) {
        e[i].peRed = (BYTE)((i * 7 + seed * 40) & 0xF8);
        e[i].peGreen = (BYTE)((i ^ seed * 85) & 0xFC);
        e[i].peBlue = (BYTE)((i * 29 + seed * 90) & 0xF8);
        e[i].peFlags = 0;
    }
    if (IDirectDrawSurface7_GetPalette(s, &p) == DD_OK) {
        HRESULT hr = IDirectDrawPalette_SetEntries(p, 0, 0, 256, e);
        IDirectDrawPalette_Release(p);
        return hr;
    }
    TRY(IDirectDraw7_CreatePalette(dd, DDPCAPS_8BIT | DDPCAPS_ALLOW256, e, &p, NULL));
    TRY(IDirectDrawSurface7_SetPalette(s, p));
    IDirectDrawPalette_Release(p);
    return S_OK;
}

static char agp;                /* /A: textures in AGP memory, /M and /N: every other one */

/* The driver may keep a texture that is asked for in AGP memory in its own
 * memory while there is room: this takes the room away. */
static int fill_up(IDirectDrawSurface7 **s, int most)
{
    int n = 0;
    for (DWORD size = 1024; size >= 8; size /= 2)
        while (n < most && SUCCEEDED(surface(DDSCAPS_OFFSCREENPLAIN | DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM, 0, size,
                                             size, &formats[T565], 1, &s[n])))
            n++;
    return n;
}

static HRESULT make_texture(int kind, DWORD caps, DWORD caps2, IDirectDrawSurface7 **out)
{
    const DDPIXELFORMAT *f = &formats[kind < 4 ? kind : kind == TLIGHT ? T4444 : kind >= TP8 ? 4 : T565];
    IDirectDrawSurface7 *s, *next;
    DWORD size = kind == TSMALL ? 2 : 64;
    static IDirectDrawSurface7 *room[128];
    HRESULT hr;
    int n;
    if (!(caps & DDSCAPS_SYSTEMMEMORY) && (agp == 'a' || (agp == 'm' && kind & 1) || (agp == 'n' && !(kind & 1)))) {
        caps = DDSCAPS_VIDEOMEMORY | DDSCAPS_NONLOCALVIDMEM;
        caps2 = 0;
    }
    n = caps & DDSCAPS_NONLOCALVIDMEM ? fill_up(room, sizeof room / sizeof *room) : 0;
    hr = surface(DDSCAPS_TEXTURE | caps, caps2, size, size, f, kind == TMIPS || kind == TP8MIPS ? 7 : 1, out);
    for (int i = 0; i < n; i++)
        IDirectDrawSurface7_Release(room[i]);
    TRY(hr);
    s = *out;
    if (caps & DDSCAPS_NONLOCALVIDMEM) {
        DDSCAPS2 where;
        TRY(IDirectDrawSurface7_GetCaps(s, &where));
        if (!(where.dwCaps & DDSCAPS_NONLOCALVIDMEM))
            return DDERR_NONONLOCALVIDMEM;
    }
    IDirectDrawSurface7_AddRef(s);
    for (int level = 0; s; level++) {
        DDSURFACEDESC2 d;
        DDSCAPS2 mip = { DDSCAPS_TEXTURE | DDSCAPS_MIPMAP, 0, 0, { 0 } };
        ZeroMemory(&d, sizeof d);
        d.dwSize = sizeof d;
        TRY(IDirectDrawSurface7_Lock(s, NULL, &d, DDLOCK_WAIT, NULL));
        for (DWORD y = 0; y < d.dwHeight; y++)
            for (DWORD x = 0; x < d.dwWidth; x++) {
                DWORD c = texel(kind, level, x, y), v;
                if (kind >= TP8) {
                    ((BYTE *)d.lpSurface)[(LONG)y * d.lPitch + (LONG)x] = index_of(level, x, y);
                    continue;
                }
                v = field(c >> 16 & 255, f->dwRBitMask) | field(c >> 8 & 255, f->dwGBitMask) | field(c & 255, f->dwBBitMask);
                BYTE *p = (BYTE *)d.lpSurface + (LONG)y * d.lPitch;
                if (f->dwRGBAlphaBitMask)
                    v |= field(c >> 24, f->dwRGBAlphaBitMask);
                if (f->dwRGBBitCount == 16)
                    ((WORD *)p)[x] = (WORD)v;
                else
                    ((DWORD *)p)[x] = v;
            }
        IDirectDrawSurface7_Unlock(s, NULL);
        if ((kind != TMIPS && kind != TP8MIPS) || FAILED(IDirectDrawSurface7_GetAttachedSurface(s, &mip, &next)))
            next = NULL;
        IDirectDrawSurface7_Release(s);
        s = next;
    }
    if (kind == TKEYED) {
        DDCOLORKEY k = { 0x07E0 & field(0xFF, 0x7E0), 0x07E0 };
        TRY(IDirectDrawSurface7_SetColorKey(*out, DDCKEY_SRCBLT, &k));
    }
    if (kind == TP8KEYED) {
        DDCOLORKEY k = { 0x47, 0x47 };
        TRY(IDirectDrawSurface7_SetColorKey(*out, DDCKEY_SRCBLT, &k));
    }
    if (kind >= TP8)
        TRY(new_palette(*out, kind - TP8));
    return S_OK;
}

static HRESULT open_dev(struct dev *v, const GUID *id, DWORD memory)
{
    TRY(surface(DDSCAPS_OFFSCREENPLAIN | DDSCAPS_3DDEVICE | memory, 0, W, H, &formats[0], 1, &v->rt));
    TRY(surface(DDSCAPS_ZBUFFER | memory, 0, W, H, &depth, 1, &v->zb));
    TRY(IDirectDrawSurface7_AddAttachedSurface(v->rt, v->zb));
    TRY(IDirect3D7_CreateDevice(d3d, id, v->rt, &v->d));
    for (int i = 0; i < NTEX; i++)
        TRY(make_texture(i, memory == DDSCAPS_SYSTEMMEMORY ? memory : 0,
                         memory == DDSCAPS_SYSTEMMEMORY ? 0 : DDSCAPS2_TEXTUREMANAGE, &v->tex[i]));
    D3DVIEWPORT7 vp = { 0, 0, W, H, 0, 1 };
    return IDirect3DDevice7_SetViewport(v->d, &vp);
}

/* ------------------------------------------------------------- scenes */

static void rs(DWORD s, DWORD v) { IDirect3DDevice7_SetRenderState(dev, (D3DRENDERSTATETYPE)s, v); }
static void ts(DWORD n, DWORD s, DWORD v) { IDirect3DDevice7_SetTextureStageState(dev, n, (D3DTEXTURESTAGESTATETYPE)s, v); }
static void tex(DWORD n, int k) { IDirect3DDevice7_SetTexture(dev, n, k < 0 ? NULL : on->tex[k]); }
static void op(DWORD n, DWORD c, DWORD a) { ts(n, D3DTSS_COLOROP, c); ts(n, D3DTSS_ALPHAOP, a); }

static void draw(DWORD type, const struct vtx *v, DWORD n)
{
    struct vtx t[64];
    for (DWORD i = 0; i < n; i++) {
        t[i] = v[i];
        t[i].x += on->shift;
        t[i].y += on->shift;
    }
    IDirect3DDevice7_DrawPrimitive(dev, (D3DPRIMITIVETYPE)type, FVF, t, n, 0);
}

static struct vtx at(float x, float y, float z, float rhw, DWORD c, DWORD s, float u, float v)
{
    struct vtx t = { x, y, z, rhw, c, s, u, v, u, 1 - v };
    return t;
}

/* a rectangle with colours in its corners */
static void quad(float x, float y, float w, float h, float z, DWORD c0, DWORD c1, DWORD s0, DWORD s1)
{
    struct vtx v[4] = { at(x, y, z, 1, c0, s0, 0, 0), at(x + w, y, z, 1, c1, s1, 1, 0),
                        at(x, y + h, z, 1, c0, s0, 0, 1), at(x + w, y + h, z, 1, c1, s1, 1, 1) };
    draw(D3DPT_TRIANGLESTRIP, v, 4);
}
#define WHITE 0xFFFFFFFF
#define NONE  0xFF000000
static void plain(void) { quad(0, 0, W, H, .5f, WHITE, WHITE, NONE, NONE); }
static void shaded(void) { quad(0, 0, W, H, .5f, 0xFFFF4020, 0x8020C0FF, NONE, NONE); }

static void blend(DWORD s, DWORD d)
{
    rs(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
    rs(D3DRENDERSTATE_SRCBLEND, s);
    rs(D3DRENDERSTATE_DESTBLEND, d);
}
static void alpha_blend(void) { blend(D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA); }
static void fog(void)
{
    rs(D3DRENDERSTATE_FOGENABLE, TRUE);
    rs(D3DRENDERSTATE_FOGCOLOR, 0x80A0C0);
}
static void foggy(void) { quad(0, 0, W, H, .5f, 0xFFFF4020, 0x8020C0FF, 0xFF000000, 0x10000000); }
/* With blending the driver fogs the vertex colours: exact as long as the
 * colour or the fog is the same all over a triangle. */
static void foggy_even(void) { quad(0, 0, W, H, .5f, 0xFF60C080, 0x8060C080, 0xFF000000, 0x10000000); }

static void s_shaded(void) { shaded(); }
static void s_565(void) { tex(0, T565); shaded(); }
static void s_1555(void) { tex(0, T1555); alpha_blend(); shaded(); }
static void s_4444(void) { tex(0, T4444); alpha_blend(); shaded(); }
static void s_8888(void) { tex(0, T8888); alpha_blend(); op(0, D3DTOP_MODULATE, D3DTOP_MODULATE); shaded(); }
static void s_replace(void) { tex(0, T4444); alpha_blend(); op(0, D3DTOP_SELECTARG1, D3DTOP_MODULATE); shaded(); }
static void s_replace_da(void) { tex(0, T4444); alpha_blend(); op(0, D3DTOP_SELECTARG1, D3DTOP_SELECTARG2); shaded(); }
static void s_diffuse_ta(void) { tex(0, T4444); alpha_blend(); op(0, D3DTOP_SELECTARG2, D3DTOP_SELECTARG1); shaded(); }
static void s_mod2x(void) { tex(0, T565); op(0, D3DTOP_MODULATE2X, D3DTOP_SELECTARG1); quad(0, 0, W, H, .5f, 0xFF102030, 0xFF7F7060, NONE, NONE); }
static void s_add(void) { tex(0, T565); op(0, D3DTOP_ADD, D3DTOP_SELECTARG1); shaded(); }
static void s_decal(void) { tex(0, T4444); op(0, D3DTOP_BLENDTEXTUREALPHA, D3DTOP_SELECTARG2); shaded(); }
static void s_factor(void)
{
    tex(0, T565);
    rs(D3DRENDERSTATE_TEXTUREFACTOR, 0xFF8040FF);
    ts(0, D3DTSS_COLORARG2, D3DTA_TFACTOR);
    shaded();
}
static void s_complement(void) { tex(0, T565); ts(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE | D3DTA_COMPLEMENT); shaded(); }
static void s_atest(void)
{
    tex(0, T4444);
    rs(D3DRENDERSTATE_ALPHATESTENABLE, TRUE);
    rs(D3DRENDERSTATE_ALPHAREF, 0xC0);
    rs(D3DRENDERSTATE_ALPHAFUNC, D3DCMP_GREATER);
    shaded();
}
static void s_atest_modulated(void) { op(0, D3DTOP_MODULATE, D3DTOP_MODULATE); s_atest(); }
static void s_specular(void)
{
    tex(0, T565);
    rs(D3DRENDERSTATE_SPECULARENABLE, TRUE);
    quad(0, 0, W, H, .5f, 0xFF808080, 0xFFC0C0C0, 0xFF000000, 0xFF80FF40);
}
static void s_fog(void) { fog(); foggy(); }
static void s_fog_texture(void) { tex(0, T565); fog(); foggy(); }
static void s_fog_blend(void) { tex(0, T4444); fog(); alpha_blend(); op(0, D3DTOP_MODULATE, D3DTOP_MODULATE); foggy_even(); }
static void s_fog_blend_replace(void) { tex(0, T4444); fog(); alpha_blend(); op(0, D3DTOP_SELECTARG1, D3DTOP_SELECTARG1); foggy(); }
static void s_fog_specular_blend(void)
{
    tex(0, T4444);
    fog();
    alpha_blend();
    rs(D3DRENDERSTATE_SPECULARENABLE, TRUE);
    quad(0, 0, W, H, .5f, 0xFF808080, 0x80808080, 0xFF204010, 0x40204010);
}
static void s_blend_one_one(void) { tex(0, T565); blend(D3DBLEND_ONE, D3DBLEND_ONE); shaded(); }
static void s_blend_lightmap(void) { tex(0, TLIGHT); op(0, D3DTOP_SELECTARG1, D3DTOP_SELECTARG1); blend(D3DBLEND_ZERO, D3DBLEND_SRCCOLOR); shaded(); }
static void s_blend_destcolor(void) { tex(0, TLIGHT); op(0, D3DTOP_SELECTARG1, D3DTOP_SELECTARG1); blend(D3DBLEND_DESTCOLOR, D3DBLEND_ZERO); shaded(); }
static void s_two_modulate(void) { tex(0, T565); tex(1, TLIGHT); op(1, D3DTOP_MODULATE, D3DTOP_SELECTARG2); shaded(); }
static void s_two_modulate_replace(void)
{
    tex(0, T565); tex(1, TLIGHT);
    op(0, D3DTOP_SELECTARG1, D3DTOP_SELECTARG1); op(1, D3DTOP_MODULATE, D3DTOP_SELECTARG2);
    shaded();
}
static void s_two_own_uv(void) { ts(1, D3DTSS_TEXCOORDINDEX, 1); s_two_modulate(); }
/* Same two textures and Z, but stage zero reads the second coordinate pair. */
static void s_swapped_uv(void) { ts(0, D3DTSS_TEXCOORDINDEX, 1); s_two_modulate(); }
static void s_small(void) { tex(0, TSMALL); shaded(); }     /* 2 x 2 texels */
static void s_two_small(void) { tex(0, T4444); tex(1, TSMALL); op(1, D3DTOP_MODULATE, D3DTOP_SELECTARG2); shaded(); }
static void s_two_add(void) { tex(0, T565); tex(1, TLIGHT); op(1, D3DTOP_ADD, D3DTOP_SELECTARG2); ts(1, D3DTSS_TEXCOORDINDEX, 1); shaded(); }
static void s_two_add_replace(void) { op(0, D3DTOP_SELECTARG1, D3DTOP_SELECTARG1); s_two_add(); }
static void s_two_blend(void)
{
    tex(0, T565); tex(1, T4444);
    op(0, D3DTOP_SELECTARG1, D3DTOP_SELECTARG1);
    op(1, D3DTOP_BLENDTEXTUREALPHA, D3DTOP_SELECTARG2);
    ts(1, D3DTSS_TEXCOORDINDEX, 1);
    plain();
}
/* Two stages that come to one texture, or to none */
static void two(DWORD c0, DWORD a0, DWORD c1, DWORD a1) { op(0, c0, a0); op(1, c1, a1); tex(0, T565); tex(1, T4444); }
static void s_second_only(void) { two(D3DTOP_SELECTARG1, D3DTOP_SELECTARG1, D3DTOP_SELECTARG1, D3DTOP_SELECTARG1); alpha_blend(); shaded(); }
static void s_second_modulate(void) { two(D3DTOP_SELECTARG2, D3DTOP_SELECTARG2, D3DTOP_MODULATE, D3DTOP_MODULATE); alpha_blend(); shaded(); }
static void s_second_add(void) { two(D3DTOP_SELECTARG2, D3DTOP_SELECTARG2, D3DTOP_ADD, D3DTOP_SELECTARG2); shaded(); }
static void s_second_decal(void) { two(D3DTOP_SELECTARG2, D3DTOP_SELECTARG2, D3DTOP_BLENDTEXTUREALPHA, D3DTOP_SELECTARG2); shaded(); }
static void s_second_diffuse(void)
{
    two(D3DTOP_SELECTARG1, D3DTOP_SELECTARG1, D3DTOP_MODULATE, D3DTOP_SELECTARG2);
    ts(1, D3DTSS_COLORARG1, D3DTA_CURRENT); ts(1, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    shaded();
}
static void s_second_keeps(void) { two(D3DTOP_MODULATE, D3DTOP_SELECTARG1, D3DTOP_SELECTARG2, D3DTOP_SELECTARG2); shaded(); }
static void s_second_own_uv(void) { ts(1, D3DTSS_TEXCOORDINDEX, 1); s_second_modulate(); }
static void s_add_factor(void)
{
    rs(D3DRENDERSTATE_TEXTUREFACTOR, 0xFF402010);
    ts(0, D3DTSS_COLORARG2, D3DTA_TFACTOR);
    s_add();
}
static void s_add_complement(void) { ts(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE | D3DTA_COMPLEMENT); s_add(); }
static void s_mod2x_factor(void)
{
    rs(D3DRENDERSTATE_TEXTUREFACTOR, 0xFF703010);
    ts(0, D3DTSS_COLORARG2, D3DTA_TFACTOR);
    s_mod2x();
}
static void s_keyed(void) { tex(0, TKEYED); rs(D3DRENDERSTATE_COLORKEYENABLE, TRUE); plain(); }
static void s_clamp(void)
{
    struct vtx v[4] = { at(0, 0, .5f, 1, WHITE, NONE, -1, -1), at(W, 0, .5f, 1, WHITE, NONE, 2, -1),
                        at(0, H, .5f, 1, WHITE, NONE, -1, 2), at(W, H, .5f, 1, WHITE, NONE, 2, 2) };
    tex(0, T565);
    ts(0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
    draw(D3DPT_TRIANGLESTRIP, v, 4);
}
static void s_perspective(void)
{
    struct vtx v[4] = { at(0, 0, .5f, 1, WHITE, NONE, 0, 0), at(W, 0, .9f, .2f, WHITE, NONE, 2, 0),
                        at(0, H, .5f, 1, WHITE, NONE, 0, 1), at(W, H, .9f, .2f, WHITE, NONE, 2, 1) };
    tex(0, T565);
    draw(D3DPT_TRIANGLESTRIP, v, 4);
}
static void mips(int kind)
{
    tex(0, kind);
    ts(0, D3DTSS_MIPFILTER, D3DTFP_POINT);
    for (int i = 0, x = 0, s = 128; s >= 8; x += s, s /= 2, i++)
        quad((float)x, 0, (float)s, (float)s, .5f, WHITE, WHITE, NONE, NONE);
}
static void s_mips(void) { mips(TMIPS); }
static void s_mips_near(void)           /* a little smaller than each level */
{
    tex(0, TMIPS);
    ts(0, D3DTSS_MIPFILTER, D3DTFP_POINT);
    for (int i = 0, x = 0, s = 54; s >= 6; x += s, s /= 2, i++)
        quad((float)x, 0, (float)s, (float)s, .5f, WHITE, WHITE, NONE, NONE);
}
/* a light map of one level over it */
static void s_two_mips(void)
{
    tex(1, TLIGHT);
    op(1, D3DTOP_MODULATE, D3DTOP_SELECTARG2);
    s_mips();
}
static void s_two_mips_new(void)        /* after somebody wrote to the light map */
{
    DDSURFACEDESC2 d;
    ZeroMemory(&d, sizeof d);
    d.dwSize = sizeof d;
    if (SUCCEEDED(IDirectDrawSurface7_Lock(on->tex[TLIGHT], NULL, &d, DDLOCK_WAIT, NULL))) {
        for (DWORD y = 0; y < d.dwHeight; y++)
            for (DWORD x = 0; x < d.dwWidth; x++)
                ((WORD *)((BYTE *)d.lpSurface + (LONG)y * d.lPitch))[x] ^= 0x0FFF;
        IDirectDrawSurface7_Unlock(on->tex[TLIGHT], NULL);
    }
    s_two_mips();
}
static void s_z(void)
{
    struct vtx v[4] = { at(0, 0, 0, 1, 0xFFFF0000, NONE, 0, 0), at(W, 0, 1, 1, 0xFFFF0000, NONE, 1, 0),
                        at(0, H, 0, 1, 0xFFFF0000, NONE, 0, 1), at(W, H, 1, 1, 0xFFFF0000, NONE, 1, 1) };
    quad(0, 0, W, H / 2, .25f, 0xFF00FF00, 0xFF00FF00, NONE, NONE);
    quad(0, H / 2, W, H / 2, .75f, 0xFF00FF00, 0xFF00FF00, NONE, NONE);
    draw(D3DPT_TRIANGLESTRIP, v, 4);
    rs(D3DRENDERSTATE_ZFUNC, D3DCMP_GREATER);
    rs(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
    quad(20, 20, 200, 90, .6f, 0xFF0000FF, 0xFF0000FF, NONE, NONE);
}
static void s_flat(void) { rs(D3DRENDERSTATE_SHADEMODE, D3DSHADE_FLAT); shaded(); }
static void fan_and_strip(void)
{
    struct vtx f[7] = { at(60, 64, .5f, 1, WHITE, NONE, 0, 0), at(110, 64, .5f, 1, 0xFFFF0000, NONE, 0, 0),
                        at(90, 110, .5f, 1, 0xFF00FF00, NONE, 0, 0), at(40, 116, .5f, 1, 0xFF0000FF, NONE, 0, 0),
                        at(8, 70, .5f, 1, 0xFFFFFF00, NONE, 0, 0), at(30, 12, .5f, 1, 0xFFFF00FF, NONE, 0, 0),
                        at(90, 10, .5f, 1, 0xFF00FFFF, NONE, 0, 0) };
    struct vtx s[7];
    static const DWORD c[7] = { 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00, 0xFFFF00FF, 0xFF00FFFF, WHITE };
    for (int i = 0; i < 7; i++)
        s[i] = at(124 + i * 20.0f, i & 1 ? 110 : 12 + i * 5.0f, .5f, 1, c[i], NONE, 0, 0);
    draw(D3DPT_TRIANGLEFAN, f, 7);
    draw(D3DPT_TRIANGLESTRIP, s, 7);
}
static void s_fan_strip(void) { fan_and_strip(); }
static void s_fan_strip_flat(void) { rs(D3DRENDERSTATE_SHADEMODE, D3DSHADE_FLAT); fan_and_strip(); }
static void s_cull_ccw(void) { rs(D3DRENDERSTATE_CULLMODE, D3DCULL_CCW); fan_and_strip(); }
static void s_cull_cw(void) { rs(D3DRENDERSTATE_CULLMODE, D3DCULL_CW); fan_and_strip(); }
static void s_indexed(void)             /* a mesh, its triangles in changing order, then a strip */
{
    enum { NX = 8, NY = 5 };
    struct vtx v[NX * NY];
    WORD list[(NX - 1) * (NY - 2) * 6], strip[NX * 2];
    int n = 0;
    for (int y = 0; y < NY; y++)
        for (int x = 0; x < NX; x++)
            v[y * NX + x] = at(12 + x * 32.0f + y * 3 + on->shift, 8 + y * 26.0f + (x & 1) * 5 + on->shift, .1f + x * .1f, 1,
                               0xFF000000 | (DWORD)(x * 36) << 16 | (DWORD)(y * 60) << 8 | (DWORD)((x + y) * 20), NONE,
                               x / 4.0f, y / 4.0f);
    for (int y = 0; y < NY - 2; y++)
        for (int x = 0; x < NX - 1; x++) {
            int a = y * NX + x, q[6] = { a, a + 1, a + NX, a + NX, a + 1, a + NX + 1 }, turn = (x + y) % 3;
            for (int i = 0; i < 6; i++)
                list[n++] = (WORD)q[i / 3 * 3 + (i + turn) % 3];
        }
    for (int x = 0; x < NX; x++) {
        strip[x * 2] = (WORD)((NY - 2) * NX + x);
        strip[x * 2 + 1] = (WORD)((NY - 1) * NX + x);
    }
    rs(D3DRENDERSTATE_ZENABLE, TRUE);
    rs(D3DRENDERSTATE_CULLMODE, D3DCULL_CCW);
    tex(0, T565);
    IDirect3DDevice7_DrawIndexedPrimitive(dev, D3DPT_TRIANGLELIST, FVF, v, NX * NY, list, (DWORD)n, 0);
    IDirect3DDevice7_DrawIndexedPrimitive(dev, D3DPT_TRIANGLESTRIP, FVF, v, NX * NY, strip, NX * 2, 0);
}
/* Triangles that share vertices in every way: as fans round a corner or in no
 * order, some the other way round or with a vertex twice, and some that share
 * none (each has its vertices next to each other then). */
static void mesh(int mixed)
{
    enum { NX = 9, NY = 9, QUADS = (NX - 1) * (NY - 1) };
    static struct vtx v[NX * NY + QUADS * 3];
    static WORD list[QUADS * 7];
    int n = 0;
    for (int y = 0; y < NY; y++)
        for (int x = 0; x < NX; x++)
            v[y * NX + x] = at(6 + x * 29.0f + y * 2 + on->shift, 5 + y * 18.0f + (x & 1) * 4 + on->shift, .1f + x * .1f, 1,
                               0xFF000000 | (DWORD)(x * 30) << 16 | (DWORD)(y * 30) << 8 | (DWORD)((x + y) * 15), NONE,
                               x / 4.0f, y / 4.0f);
    for (int k = 0; k < QUADS * 2; k++) {
        int t = mixed ? k * 37 % (QUADS * 2) : k, x = t / 2 % (NX - 1), y = t / 2 / (NX - 1), a = y * NX + x;
        int q[2][3] = { { a, a + 1, a + NX + 1 }, { a, a + NX + 1, a + NX } }, turn = k % 3, back = mixed && k % 7 == 3;
        for (int i = 0; i < 3; i++)
            list[n++] = (WORD)q[t & 1][((back ? 2 - i : i) + turn) % 3];
        if (k % 11 == 5) {
            list[n++] = (WORD)a;
            list[n++] = (WORD)(k & 1 ? a : a + 1);
            list[n++] = (WORD)a;
        }
    }
    IDirect3DDevice7_DrawIndexedPrimitive(dev, D3DPT_TRIANGLELIST, FVF, v, NX * NY, list, (DWORD)n, 0);
    for (int i = 0; i < 30; i++) {
        v[NX * NY + i] = at(10 + i / 3 * 24.0f + i % 3 * 10 + on->shift, 150 + i % 3 % 2 * 10.0f + on->shift, .05f, 1,
                            0xFF00FF00 | (DWORD)i * 8, NONE, 0, 0);
        list[i] = (WORD)(NX * NY + i);
    }
    IDirect3DDevice7_DrawIndexedPrimitive(dev, D3DPT_TRIANGLELIST, FVF, v, NX * NY + 30, list, 30, 0);
}
static void s_mesh(void) { tex(0, T565); mesh(0); }
static void s_mesh_flat(void) { rs(D3DRENDERSTATE_SHADEMODE, D3DSHADE_FLAT); mesh(0); }
static void s_mesh_ccw(void) { rs(D3DRENDERSTATE_CULLMODE, D3DCULL_CCW); mesh(1); }
static void s_mesh_cw(void) { rs(D3DRENDERSTATE_CULLMODE, D3DCULL_CW); mesh(1); }
static void s_mesh_mixed_flat(void) { rs(D3DRENDERSTATE_SHADEMODE, D3DSHADE_FLAT); mesh(1); }
static void s_wire(void) { rs(D3DRENDERSTATE_FILLMODE, D3DFILL_WIREFRAME); fan_and_strip(); }
static void s_lines(void)
{
    struct vtx v[32];
    for (int i = 0; i < 32; i += 2) {
        v[i] = at(128, 64, .5f, 1, WHITE, NONE, 0, 0);
        v[i + 1] = at(i < 16 ? i * 16.0f + 4 : (i - 16) * 16.0f + 4, i < 16 ? 4 : 124, .5f, 1, 0xFFFF8000, NONE, 0, 0);
    }
    draw(D3DPT_LINELIST, v, 32);
}
static void s_points(void)
{
    struct vtx v[60];
    for (int i = 0; i < 60; i++)
        v[i] = at(i * 4.0f + 3, i * 2.0f + 3, .5f, 1, WHITE - (DWORD)i * 1000, NONE, 0, 0);
    draw(D3DPT_POINTLIST, v, 60);
}
static void s_viewport(void)            /* triangles that reach far out of it */
{
    D3DVIEWPORT7 small = { 40, 20, 150, 80, 0, 1 }, whole = { 0, 0, W, H, 0, 1 };
    struct vtx v[3] = { at(-900, -300, .5f, 1, 0xFFFF0000, NONE, 0, 0), at(1100, 60, .5f, 1, 0xFF00FF00, NONE, 0, 0),
                        at(60, 700, .5f, 1, 0xFF0000FF, NONE, 0, 0) };
    IDirect3DDevice7_SetViewport(dev, &small);
    draw(D3DPT_TRIANGLELIST, v, 3);
    IDirect3DDevice7_SetViewport(dev, &whole);
}
static void s_affine(void) { rs(D3DRENDERSTATE_TEXTUREPERSPECTIVE, FALSE); tex(0, T565); plain(); }
static void s_after_blit(void)          /* states must come back after the 2D engine */
{
    RECT r = { 8, 8, 100, 60 };
    DDBLTFX fx;
    ZeroMemory(&fx, sizeof fx);
    fx.dwSize = sizeof fx;
    fx.dwFillColor = 0xF81F;
    tex(0, T565);
    quad(0, 0, W, H / 2, .5f, WHITE, WHITE, NONE, NONE);
    IDirect3DDevice7_EndScene(dev);
    IDirectDrawSurface7_Blt(on->rt, &r, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
    IDirect3DDevice7_BeginScene(dev);
    quad(0, H / 2, W, H / 2, .5f, WHITE, WHITE, NONE, NONE);
}

static void s_p8(void) { tex(0, TP8); plain(); }
static void s_p8_linear(void)
{
    tex(0, TP8);
    ts(0, D3DTSS_MAGFILTER, D3DTFG_LINEAR);
    ts(0, D3DTSS_MINFILTER, D3DTFN_LINEAR);
    plain();
}
static void s_p8_keyed(void) { tex(0, TP8KEYED); rs(D3DRENDERSTATE_COLORKEYENABLE, TRUE); plain(); }
static void s_p8_palettes(void)         /* from one palette to another, and 16-bit texels between */
{
    static const int t[8] = { TP8, TP8OTHER, TP8MIPS, T565, TP8KEYED, TP8, TP8OTHER, TMIPS };
    for (int i = 0; i < 40; i++) {
        tex(0, t[i % 8]);
        quad(i % 10 * 25.0f, i / 10 * 32.0f, 25, 32, .5f, WHITE, WHITE, NONE, NONE);
    }
}
static void s_p8_new_colours(void)      /* of a texture that has been drawn */
{
    tex(0, TP8);
    for (int i = 0; i < 40; i++) {      /* more than the driver keeps images of */
        new_palette(on->tex[TP8], 3 + i);
        quad(i % 10 * 25.0f, i / 10 * 32.0f, 25, 32, .5f, WHITE, WHITE, NONE, NONE);
    }
    new_palette(on->tex[TP8], 0);
}
static void s_p8_mips(void) { mips(TP8MIPS); }
/* A game gives each of its textures a palette, and has many: these are more
 * than the driver had room for once. All have the same texels. */
#define CROWD 1500
static HRESULT crowd(IDirectDrawSurface7 **t)
{
    for (int i = 0; i < CROWD; i++) {
        DDSURFACEDESC2 d;
        TRY(surface(DDSCAPS_TEXTURE | (on == &hw ? DDSCAPS_VIDEOMEMORY : DDSCAPS_SYSTEMMEMORY), 0, 8, 8, &formats[4], 1, &t[i]));
        ZeroMemory(&d, sizeof d);
        d.dwSize = sizeof d;
        TRY(IDirectDrawSurface7_Lock(t[i], NULL, &d, DDLOCK_WAIT, NULL));
        for (DWORD y = 0; y < 8; y++)
            for (DWORD x = 0; x < 8; x++)
                ((BYTE *)d.lpSurface)[(LONG)y * d.lPitch + (LONG)x] = index_of(0, x, y);
        TRY(IDirectDrawSurface7_Unlock(t[i], NULL));
        TRY(new_palette(t[i], i));
    }
    return S_OK;
}
static void s_p8_crowd(void)
{
    static IDirectDrawSurface7 *t[CROWD];
    ZeroMemory(t, sizeof t);
    crowd(t);
    for (int i = 0; i < CROWD + 512; i++) {     /* each once, then the last ones again */
        IDirect3DDevice7_SetTexture(dev, 0, t[i < CROWD ? i : i - 512]);
        quad((float)(i % 32 * 8), (float)(i / 32 % 16 * 8), 8, 8, .5f, WHITE, WHITE, NONE, NONE);
    }
    tex(0, -1);
    for (int i = 0; i < CROWD; i++)
        if (t[i])
            IDirectDrawSurface7_Release(t[i]);
}
static void lit(int a, int b)           /* one modulated by another */
{
    tex(0, a); tex(1, b);
    op(1, D3DTOP_MODULATE, D3DTOP_SELECTARG2);
    shaded();
}
static void s_p8_light(void) { lit(TP8, TLIGHT); }
static void s_p8_two(void) { lit(TP8, TP8OTHER); }
static void s_p8_second(void) { lit(T565, TP8); }
static void s_p8_mips_light(void) { tex(1, TLIGHT); op(1, D3DTOP_MODULATE, D3DTOP_SELECTARG2); mips(TP8MIPS); }

static void bias(float f)
{
    union { float f; DWORD d; } u = { f };
    ts(0, D3DTSS_MIPMAPLODBIAS, u.d);
    mips(TMIPS);
}
static void s_bias_sharp(void) { bias(-.5f); }
static void s_bias_soft(void) { bias(.25f); }
static void s_blend_saturate(void) { blend(D3DBLEND_SRCALPHASAT, D3DBLEND_ONE); shaded(); }
static void factor_alpha(DWORD a) { rs(D3DRENDERSTATE_TEXTUREFACTOR, a << 24 | 0x2060A0); }
static void s_factor_alpha(void) { tex(0, T565); factor_alpha(0x60); op(0, D3DTOP_BLENDFACTORALPHA, D3DTOP_SELECTARG2); shaded(); }
static void s_factor_alpha_back(void)   /* the texture has the rest */
{
    ts(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    ts(0, D3DTSS_COLORARG2, D3DTA_TEXTURE);
    s_factor_alpha();
}
static void s_two_factor_alpha(void)
{
    tex(0, T565); tex(1, TLIGHT);
    factor_alpha(0x60);
    op(0, D3DTOP_SELECTARG1, D3DTOP_SELECTARG1);
    op(1, D3DTOP_BLENDFACTORALPHA, D3DTOP_SELECTARG2);
    plain();
}
/* Where both the colour and its alpha change, the driver is right at the
 * vertices only. */
static void s_diffuse_alpha(void)
{
    tex(0, T565);
    op(0, D3DTOP_BLENDDIFFUSEALPHA, D3DTOP_SELECTARG2);
    quad(0, 0, W, H, .5f, 0xFF20C0FF, 0x4020C0FF, NONE, NONE);
}
static void s_add_smooth(void) { tex(0, T565); op(0, D3DTOP_ADDSMOOTH, D3DTOP_SELECTARG1); shaded(); }
static void s_add_smooth_factor(void) { tex(0, T565); factor_alpha(0); ts(0, D3DTSS_COLORARG2, D3DTA_TFACTOR); op(0, D3DTOP_ADDSMOOTH, D3DTOP_SELECTARG1); shaded(); }
/* The driver fogs by the depth of the vertices, as the software device of
 * win98rw does; pixel by pixel it would only be the same where the depth
 * does not change. */
static void deep_fog(DWORD mode, float start, float end, float density)
{
    union { float f; DWORD d; } a = { start }, b = { end }, k = { density };
    fog();
    rs(D3DRENDERSTATE_FOGTABLEMODE, mode);
    rs(D3DRENDERSTATE_FOGTABLESTART, a.d);
    rs(D3DRENDERSTATE_FOGTABLEEND, b.d);
    rs(D3DRENDERSTATE_FOGTABLEDENSITY, k.d);
    for (int i = 0; i < 8; i++)
        quad((float)i * 32, 0, 32, H, i / 8.0f, 0xFFFF4020, 0xFF20C0FF, NONE, NONE);
}
static void s_table_linear(void) { deep_fog(D3DFOG_LINEAR, .2f, .8f, 1); }
static void s_table_exp(void) { tex(0, T565); deep_fog(D3DFOG_EXP, 0, 1, 2); }
static void s_table_exp2(void) { deep_fog(D3DFOG_EXP2, 0, 1, 2); }
static void s_table_blend(void) { alpha_blend(); deep_fog(D3DFOG_LINEAR, 0, 1, 1); }

/* signs on a slanted wall, cut into other triangles than the wall */
static void s_zbias(void)
{
    const struct vtx wall[4] = { at(0, 0, .1f, 1, 0xFF4060A0, NONE, 0, 0), at(W, 0, .7f, 1, 0xFF4060A0, NONE, 0, 0),
                                 at(0, H, .3f, 1, 0xFF4060A0, NONE, 0, 0), at(W, H, .9f, 1, 0xFF4060A0, NONE, 0, 0) };
    draw(D3DPT_TRIANGLESTRIP, wall, 4);
    rs(D3DRENDERSTATE_ZFUNC, on == &hw ? D3DCMP_LESS : D3DCMP_ALWAYS);
    rs(D3DRENDERSTATE_ZBIAS, 2);
    for (int i = 0; i < 6; i++) {
        const float x = 10 + 40 * (float)i, y = 20 + 10 * (float)(i & 1);
#define ON_WALL(px, py) at(px, py, .1f + .6f * (px) / W + .2f * (py) / H, 1, 0xFFFFC020, NONE, 0, 0)
        const struct vtx sign[3] = { ON_WALL(x, y), ON_WALL(x + 33, y + 7), ON_WALL(x + 5, y + 71) };
        draw(D3DPT_TRIANGLELIST, sign, 3);
    }
}

/* One or two states or textures change before each square, in an order that
 * looks like chance: what a driver forgets to send shows as a wrong square.
 * The second texture is opaque: the chip multiplies its alpha too. */
static void changes(DWORD seed)
{
    static const BYTE some[] = { T565, T1555, T4444, T8888, TLIGHT, T565 };
    static const BYTE from[4] = { D3DBLEND_SRCALPHA, D3DBLEND_ONE, D3DBLEND_ZERO, D3DBLEND_DESTCOLOR },
                      to[4] = { D3DBLEND_INVSRCALPHA, D3DBLEND_ONE, D3DBLEND_SRCCOLOR, D3DBLEND_ZERO };
    static const BYTE compare[4] = { D3DCMP_LESSEQUAL, D3DCMP_ALWAYS, D3DCMP_GREATER, D3DCMP_LESS };
    tex(0, T565);
    tex(1, T565);
    ts(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    ts(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
    ts(1, D3DTSS_TEXCOORDINDEX, 0);
    for (int y = 0; y + 24 <= H; y += 12)
        for (int x = 0; x + 24 <= W; x += 12) {
            for (int k = 0; k < 2; k++) {
                DWORD r;
                seed = seed * 1103515245 + 12345;
                r = seed >> 20 & 15;
                switch (seed >> 16 & 15) {
                case 0: case 1: case 2: tex(0, some[r % 6]); break;
                case 3: tex(1, r & 1 ? T565 : TSMALL); break;
                case 4: ts(1, D3DTSS_COLOROP, r & 1 ? D3DTOP_MODULATE : D3DTOP_DISABLE); break;
                case 5: case 6: rs(D3DRENDERSTATE_ALPHABLENDENABLE, r & 1); break;
                case 7: case 8: rs(D3DRENDERSTATE_SRCBLEND, from[r & 3]); rs(D3DRENDERSTATE_DESTBLEND, to[r & 3]); break;
                case 9: rs(D3DRENDERSTATE_ZFUNC, compare[r & 3]); break;
                case 10: rs(D3DRENDERSTATE_ZWRITEENABLE, r & 1); break;
                case 11: rs(D3DRENDERSTATE_ALPHATESTENABLE, r & 1); break;
                case 12: rs(D3DRENDERSTATE_ALPHAREF, 40 + r * 8); rs(D3DRENDERSTATE_ALPHAFUNC, r & 1 ? D3DCMP_GREATER : D3DCMP_LESSEQUAL); break;
                case 13: rs(D3DRENDERSTATE_CULLMODE, r % 6 == 0 ? D3DCULL_CW : r & 1 ? D3DCULL_NONE : D3DCULL_CCW); break;
                case 14: rs(D3DRENDERSTATE_ZENABLE, r % 4 != 0); break;
                default: ts(0, D3DTSS_COLOROP, r & 1 ? D3DTOP_MODULATE : D3DTOP_SELECTARG1); break;
                }
            }
            const float z = .1f + .8f * (float)(seed >> 24 & 7) / 8, u = .08f, w = .94f;      /* no texel ends in the middle of a pixel */
            const struct vtx v[4] = { at((float)x, (float)y, z, 1, 0xE0FFC080, NONE, u, u), at((float)x + 24, (float)y, z, 1, 0xE0FFFFFF, NONE, w, u),
                                      at((float)x, (float)y + 24, z, 1, 0xE0FFC080, NONE, u, w), at((float)x + 24, (float)y + 24, z, 1, 0xE0FFFFFF, NONE, w, w) };
            draw(D3DPT_TRIANGLESTRIP, v, 4);
        }
}
/* More surfaces than the driver could once tell apart: each level of a chain
 * is one. Those that came first are drawn after the last has come. */
#define SURFACES 9600
static HRESULT many(IDirectDrawSurface7 **t, int n)
{
    for (int i = 0; i < n; i++) {
        DDSURFACEDESC2 d;
        TRY(surface(DDSCAPS_TEXTURE | (on == &hw ? DDSCAPS_VIDEOMEMORY : DDSCAPS_SYSTEMMEMORY), 0, 8, 8, &formats[T565], 4, &t[i]));
        ZeroMemory(&d, sizeof d);
        d.dwSize = sizeof d;
        TRY(IDirectDrawSurface7_Lock(t[i], NULL, &d, DDLOCK_WAIT, NULL));
        for (DWORD y = 0; y < 8; y++)
            for (DWORD x = 0; x < 8; x++)
                ((WORD *)((BYTE *)d.lpSurface + (LONG)y * d.lPitch))[x] = (WORD)(i * 40503 + (int)(x / 4 + y / 4) * 0x4208);
        TRY(IDirectDrawSurface7_Unlock(t[i], NULL));
    }
    return S_OK;
}
static void s_surfaces(void)
{
    static IDirectDrawSurface7 *t[SURFACES / 4];
    ZeroMemory(t, sizeof t);
    const int n = on == &hw ? SURFACES / 4 : 512;
    many(t, n);
    for (int i = 0; i < n + 512; i++) {         /* win98rw tells the driver of a texture when it is drawn */
        const int k = i < n ? i : i - n;
        IDirect3DDevice7_SetTexture(dev, 0, t[k]);
        quad((float)(k % 32 * 8), (float)(k / 32 % 16 * 8), 8, 8, .5f, WHITE, WHITE, NONE, NONE);
    }
    tex(0, -1);
    for (int i = 0; i < SURFACES / 4; i++)
        if (t[i])
            IDirectDrawSurface7_Release(t[i]);
}
static void s_changes(void) { changes(1); }
static void s_more_changes(void) { changes(77); }

static const struct { const char *name; void (*draw)(void); int off; } scenes[] = {
#define S(f, off) { #f, f, off }
    S(s_shaded, 10), S(s_565, 16), S(s_1555, 18), S(s_4444, 22), S(s_8888, 18), S(s_replace, 22), S(s_replace_da, 18),
    S(s_diffuse_ta, 22), S(s_mod2x, 18), S(s_add, 16), S(s_decal, 22), S(s_factor, 16), S(s_complement, 16), S(s_atest, 18),
    S(s_atest_modulated, 18), S(s_specular, 18), S(s_fog, 14), S(s_fog_texture, 18), S(s_fog_blend, 24),
    S(s_fog_blend_replace, 24), S(s_fog_specular_blend, 24), S(s_blend_one_one, 18), S(s_blend_lightmap, 18),
    S(s_blend_destcolor, 18), S(s_two_modulate, 34), S(s_two_modulate_replace, 34), S(s_two_own_uv, 34),
    S(s_swapped_uv, 34), S(s_two_add, 24),
    S(s_two_add_replace, 24), S(s_two_blend, 24), S(s_keyed, 16), S(s_clamp, 16), S(s_perspective, 16), S(s_mips, 16),
    S(s_mips_near, 16),
    S(s_second_only, 22), S(s_second_modulate, 22), S(s_second_add, 22), S(s_second_decal, 22), S(s_second_diffuse, 16),
    S(s_second_keeps, 16), S(s_second_own_uv, 22), S(s_add_factor, 16), S(s_add_complement, 16), S(s_mod2x_factor, 18),
    S(s_z, 10), S(s_flat, 10), S(s_fan_strip, 14), S(s_fan_strip_flat, 10), S(s_cull_ccw, 14), S(s_cull_cw, 14),
    S(s_small, 14), S(s_two_small, 20),
    S(s_indexed, 14), S(s_mesh, 20), S(s_mesh_flat, 10), S(s_mesh_ccw, 14), S(s_mesh_cw, 14), S(s_mesh_mixed_flat, 10),
    S(s_wire, 40), S(s_lines, 40), S(s_points, 14), S(s_viewport, 14), S(s_affine, 16), S(s_after_blit, 16),
    S(s_two_mips, 34), S(s_two_mips_new, 34),
    S(s_p8, 16), S(s_p8_linear, 18), S(s_p8_keyed, 16), S(s_p8_palettes, 16), S(s_p8_new_colours, 16), S(s_p8_mips, 16), S(s_p8_crowd, 16),
    S(s_p8_light, 34), S(s_p8_two, 34), S(s_p8_second, 34), S(s_p8_mips_light, 34),
    S(s_bias_sharp, 16), S(s_bias_soft, 16),
    S(s_blend_saturate, 18), S(s_factor_alpha, 18), S(s_factor_alpha_back, 18), S(s_two_factor_alpha, 26), S(s_diffuse_alpha, 26),
    S(s_add_smooth, 18), S(s_add_smooth_factor, 18), S(s_table_linear, 18), S(s_table_exp, 18), S(s_table_exp2, 18),
    S(s_table_blend, 24), S(s_zbias, 10), S(s_changes, 34), S(s_more_changes, 34), S(s_surfaces, 10),
};

static void defaults(void)
{
    static const DWORD r[][2] = {
        { D3DRENDERSTATE_LIGHTING, FALSE }, { D3DRENDERSTATE_CULLMODE, D3DCULL_NONE }, { D3DRENDERSTATE_ZENABLE, TRUE },
        { D3DRENDERSTATE_ZWRITEENABLE, TRUE }, { D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL },
        { D3DRENDERSTATE_ALPHABLENDENABLE, FALSE }, { D3DRENDERSTATE_ALPHATESTENABLE, FALSE },
        { D3DRENDERSTATE_FOGENABLE, FALSE }, { D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_NONE }, { D3DRENDERSTATE_SPECULARENABLE, FALSE }, { D3DRENDERSTATE_COLORKEYENABLE, FALSE },
        { D3DRENDERSTATE_DITHERENABLE, FALSE }, { D3DRENDERSTATE_ZBIAS, 0 }, { D3DRENDERSTATE_SHADEMODE, D3DSHADE_GOURAUD },
        { D3DRENDERSTATE_FILLMODE, D3DFILL_SOLID }, { D3DRENDERSTATE_TEXTUREPERSPECTIVE, TRUE },
    };
    for (DWORD i = 0; i < sizeof r / sizeof *r; i++)
        rs(r[i][0], r[i][1]);
    for (DWORD n = 0; n < 2; n++) {
        tex(n, -1);
        op(n, n ? D3DTOP_DISABLE : D3DTOP_MODULATE, n ? D3DTOP_DISABLE : D3DTOP_SELECTARG1);
        ts(n, D3DTSS_COLORARG1, D3DTA_TEXTURE); ts(n, D3DTSS_COLORARG2, D3DTA_CURRENT);
        ts(n, D3DTSS_ALPHAARG1, D3DTA_TEXTURE); ts(n, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
        ts(n, D3DTSS_ADDRESS, D3DTADDRESS_WRAP);
        /* Windows 98 SE does not take that for these two */
        ts(n, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP); ts(n, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
        ts(n, D3DTSS_TEXCOORDINDEX, 0);
        ts(n, D3DTSS_MAGFILTER, D3DTFG_POINT); ts(n, D3DTSS_MINFILTER, D3DTFN_POINT); ts(n, D3DTSS_MIPFILTER, D3DTFP_NONE); ts(n, D3DTSS_MIPMAPLODBIAS, 0);
    }
}

static WORD picture[2][H][W];

static DWORD sum(void)                  /* of the driver's picture, to compare systems and drivers */
{
    DWORD c = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            c = c * 31 + picture[0][y][x];
    return c;
}


static HRESULT render(struct dev *v, int s, WORD (*out)[W])
{
    DDSURFACEDESC2 d;
    dev = v->d;
    on = v;
    defaults();
    TRY(IDirect3DDevice7_Clear(dev, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0x406080, 1, 0));
    TRY(IDirect3DDevice7_BeginScene(dev));
    if (v == &hw) {                     /* GDI uses the same engine in between */
        HDC dc = GetDC(NULL);
        PatBlt(dc, s * 8, 0, 100, 20, WHITENESS);
        ReleaseDC(NULL, dc);
    }
    scenes[s].draw();
    TRY(IDirect3DDevice7_EndScene(dev));
    ZeroMemory(&d, sizeof d);
    d.dwSize = sizeof d;
    TRY(IDirectDrawSurface7_Lock(v->rt, NULL, &d, DDLOCK_WAIT | DDLOCK_READONLY, NULL));
    for (int y = 0; y < H; y++)
        CopyMemory(out[y], (BYTE *)d.lpSurface + y * d.lPitch, W * 2);
    return IDirectDrawSurface7_Unlock(v->rt, NULL);
}

static int distance(WORD a, WORD b)
{
    int r = ((a >> 11) - (b >> 11)) * 8, g = ((a >> 5 & 63) - (b >> 5 & 63)) * 4, l = ((a & 31) - (b & 31)) * 8;
    r = r < 0 ? -r : r;
    g = g < 0 ? -g : g;
    l = l < 0 ? -l : l;
    return r > g ? r > l ? r : l : g > l ? g : l;
}

/* What ValidateDevice must say: the chip has one operation with the vertex's
 * colour and then one with the second texture. */
static int validate(void)
{
    enum { S1 = D3DTOP_SELECTARG1, S2 = D3DTOP_SELECTARG2, M = D3DTOP_MODULATE, M2 = D3DTOP_MODULATE2X, A = D3DTOP_ADD,
           B = D3DTOP_BLENDTEXTUREALPHA, D = D3DTOP_DISABLE };
    static const struct { BYTE c0, a0, c1, a1, blend, good; } t[] = {
        { M, S1, D, D, 0, 1 }, { M2, S1, D, D, 0, 1 }, { A, S1, D, D, 1, 1 }, { B, S2, D, D, 1, 1 }, { M, M, M, S2, 0, 1 },
        { M, S1, M, S2, 0, 1 }, { S1, S1, A, S2, 0, 1 }, { S1, S1, B, S2, 0, 1 }, { S1, S1, S1, S1, 1, 1 }, { S2, S2, M, M, 1, 1 },
        { S2, S2, M2, S1, 0, 1 }, { M, S1, M2, S2, 0, 0 }, { M, S1, B, S2, 0, 0 }, { A, S1, M, S2, 0, 0 }, { M, A, D, D, 1, 0 },
        { M, A, D, D, 0, 1 }, { M, M2, D, D, 1, 0 }, { S1, S1, M, S2, 1, 0 }, { S1, S1, M, M, 1, 1 }, { S1, S1, A, S2, 1, 1 },
    };
    int bad = 0;
    dev = hw.d;
    on = &hw;
    for (int i = 0; i < (int)(sizeof t / sizeof *t); i++) {
        DWORD passes = 0;
        HRESULT hr;
        defaults();
        tex(0, T4444);
        tex(1, T4444);
        op(0, t[i].c0, t[i].a0);
        op(1, t[i].c1, t[i].a1);
        if (t[i].blend)
            alpha_blend();
        hr = IDirect3DDevice7_ValidateDevice(dev, &passes);
        if (SUCCEEDED(hr) != t[i].good) {
            say("D3DTEST: FAIL ValidateDevice %d: %lx", i, hr);
            bad++;
        }
    }
    say("D3DTEST: %s ValidateDevice", bad ? "FAIL" : "ok");
    return bad != 0;
}

static HRESULT run(void)
{
    int failed = 0;
    TRY(open_dev(&hw, &IID_IDirect3DHALDevice, DDSCAPS_VIDEOMEMORY));
    TRY(open_dev(&sw, &IID_IDirect3DRGBDevice, DDSCAPS_SYSTEMMEMORY));
    failed += validate();
    for (int s = 0; s < (int)(sizeof scenes / sizeof *scenes); s++) {
        int bad = 0, most = 0, shown = 0, limit = scenes[s].draw == s_perspective ? W * H / 20 : W * H / 50;
        TRY(render(&hw, s, picture[0]));
        TRY(render(&sw, s, picture[1]));
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                int d = distance(picture[0][y][x], picture[1][y][x]);
                most = d > most ? d : most;
                if (d <= scenes[s].off)
                    continue;
                if (verbose && shown++ < 4)
                    say("D3DTEST:   %d,%d: %04x, should be %04x", x, y, picture[0][y][x], picture[1][y][x]);
                bad++;
            }
        failed += bad > limit;
        say("D3DTEST: %s %s: %d pixels off, by up to %d, sum %08lx", bad > limit ? "FAIL" : "ok", scenes[s].name + 2, bad, most, sum());
    }
    say("D3DTEST: %s, %d of %d tests failed", failed ? "FAIL" : "PASS", failed, (int)(sizeof scenes / sizeof *scenes) + 1);
    return S_OK;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASSA c;
    HRESULT (WINAPI *create)(GUID *, void **, REFIID, IUnknown *);
    HRESULT hr;
    HWND w;
    for (; *cmd; cmd++)
        if (cmd[0] == '/' && cmd[1]) {
            char o = (char)(cmd[1] | 32);
            if (o == 'v')
                verbose = 1;
            else
                agp = o;
        }
    log_file = CreateFileA("C:\\D3DTEST.LOG", GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    ZeroMemory(&c, sizeof c);
    c.lpfnWndProc = DefWindowProcA;
    c.hInstance = inst;
    c.lpszClassName = "D3DTEST";
    RegisterClassA(&c);
    w = CreateWindowExA(WS_EX_TOPMOST, "D3DTEST", "D3DTEST", WS_POPUP | WS_VISIBLE, 0, 0, 640, 480, NULL, NULL, inst, NULL);
    create = (void *)GetProcAddress(LoadLibraryA("DDRAW.DLL"), "DirectDrawCreateEx");
    hr = create ? create(NULL, (void **)&dd, &IID_IDirectDraw7, NULL) : E_NOTIMPL;
    if (SUCCEEDED(hr))
        hr = IDirectDraw7_SetCooperativeLevel(dd, w, DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN | DDSCL_FPUSETUP);
    if (SUCCEEDED(hr))
        hr = IDirectDraw7_SetDisplayMode(dd, 640, 480, 16, 0, 0);
    if (SUCCEEDED(hr))
        hr = IDirectDraw7_QueryInterface(dd, &IID_IDirect3D7, (void **)&d3d);
    if (SUCCEEDED(hr))
        hr = run();
    if (FAILED(hr))
        say("D3DTEST: FAIL, error %lx", hr);
    if (dd) {
        IDirectDraw7_RestoreDisplayMode(dd);
        IDirectDraw7_SetCooperativeLevel(dd, NULL, DDSCL_NORMAL);
    }
    return FAILED(hr);
}
