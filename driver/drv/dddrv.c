/*****************************************************************************

Copyright (c) 2023 Jaroslav Hensl <emulator@emulace.cz>

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.

*****************************************************************************/

/* The 16-bit half of DirectDraw: describes the card to DDRAW and passes on
 * the callbacks of ATIM1DD.DLL (hal/atim1dd.c). */

#include "winhack.h"
#include <gdidefs.h>
#include <dibeng.h>
#include "minidrv.h"
#include "ddrawi.h"
#include <string.h>
#include "m1drv.h"

/* In the memory of the VxD, so that DDRAW can read it at any time */
typedef struct {
    DDHALINFO_t                 info;
    VIDMEM_t                    heap[2];
    DDHAL_DDCALLBACKS_t         dd;
    DDHAL_DDSURFACECALLBACKS_t  surf;
    DDHAL_DDPALETTECALLBACKS_t  pal;
    DDHAL_DDEXEBUFCALLBACKS_t   exe;
    DDHALMODEINFO_t             modes[M1_MODES];
    DWORD                       fourcc[4];
} HALDATA;

/* What may not lie in AGP memory: all but textures that are only read. The
 * engine draws and copies in its own memory alone. */
#define NOT_IN_AGP (DDSCAPS_PRIMARYSURFACE | DDSCAPS_FRONTBUFFER | DDSCAPS_BACKBUFFER | DDSCAPS_FLIP | \
                    DDSCAPS_OFFSCREENPLAIN | DDSCAPS_OVERLAY | DDSCAPS_3DDEVICE | DDSCAPS_ZBUFFER)
/* each way, by any factor */
#define FXCAPS_STRETCH (DDFXCAPS_BLTSHRINKX | DDFXCAPS_BLTSHRINKXN | DDFXCAPS_BLTSHRINKY | DDFXCAPS_BLTSHRINKYN | \
                        DDFXCAPS_BLTSTRETCHX | DDFXCAPS_BLTSTRETCHXN | DDFXCAPS_BLTSTRETCHY | DDFXCAPS_BLTSTRETCHYN)
/* missing in vmdisp9x's headers */
#define CAPS2_NONLOCALVIDMEM     0x200ul
#define CAPS2_NONLOCALVIDMEMCAPS 0x400ul    /* blits from there have caps of their own: none */
#define CAPS2_FLIPNOVSYNC        0x400000ul
#define CAPS_CANBLTSYSMEM        0x80000000ul
#define CAPS2_NOPAGELOCKREQUIRED 0x040000ul
#define SCAPS_LOCALVIDMEM        0x10000000ul
#define SCAPS_NONLOCALVIDMEM     0x20000000ul

static const DD32BITDRIVERDATA_t dll = { "atim1dd.dll", "DriverInit", 0 };
static LPDDHAL_SETINFO SetInfo = NULL;

#define HAL ((HALDATA FAR *)((BYTE FAR *)m1 + M1_HAL_OFS))

DWORD __loadds __far __fastcall DestroyDriver( LPDDHAL_DESTROYDRIVERDATA d )
{
    d->ddRVal = DD_OK;
    SetInfo = NULL;
    return( DDHAL_DRIVER_HANDLED );
}

BOOL DDActive( void )
{
    return( SetInfo != NULL );
}

#pragma code_seg( _INIT )

static void SetRop( DWORD FAR *rops, BYTE rop )
{
    rops[rop / 32] |= 1ul << (rop % 32);
}

BOOL DDCreateDriverObject( int bReset )
{
    HALDATA FAR *h = HAL;
    M1CB32 FAR  *cb = &m1->cb;
    DWORD       used;
    WORD        i, bytes = (WORD)m1->bpp / 8;
    BOOL        agp = m1->agp && cb->d3d_global && bytes > 1;

    if( !SetInfo || !m1->width )
        return( FALSE );

    _fmemset( h, 0, sizeof( *h ) );
    h->info.dwSize               = sizeof( h->info );
    h->info.lpDDCallbacks        = &h->dd;
    h->info.lpDDSurfaceCallbacks = &h->surf;
    h->info.lpDDPaletteCallbacks = &h->pal;
    h->info.lpDDExeBufCallbacks  = &h->exe;
    h->info.hInstance            = cb->hInstance;
    h->info.lpPDevice            = lpDriverPDevice;
    h->info.dwFlags              = DDHALINFO_ISPRIMARYDISPLAY | DDHALINFO_MODEXILLEGAL;

    h->info.dwModeIndex = 0xFFFFFFFFul;
    h->info.dwMonitorFrequency = 60;                /* what the BIOS sets */
    for( i = 0; i < (WORD)m1->nmodes; i++ ) {
        M1MODE FAR          *m = &m1->modes[i];
        DDHALMODEINFO_t FAR *d = &h->modes[i];

        d->dwWidth  = m->w;
        d->dwHeight = m->h;
        d->lPitch   = m->pitch;
        d->dwBPP    = m->bpp;
        if( m->bpp == 8 )
            d->wFlags = DDMODEINFO_PALETTIZED;
        else {
            d->dwRBitMask = m->bpp == 16 ? 0xF800ul : 0xFF0000ul;
            d->dwGBitMask = m->bpp == 16 ? 0x07E0ul : 0x00FF00ul;
            d->dwBBitMask = m->bpp == 16 ? 0x001Ful : 0x0000FFul;
        }
        if( m->w == (WORD)m1->width && m->h == (WORD)m1->height && m->bpp == (WORD)m1->bpp ) {
            LPDDPIXELFORMAT f = &h->info.vmiData.ddpfDisplay;

            h->info.dwModeIndex = i;
            f->dwSize        = sizeof( *f );
            f->dwFlags       = DDPF_RGB | (m->bpp == 8 ? DDPF_PALETTEINDEXED8 : 0);
            f->dwRGBBitCount = m->bpp;
            f->dwRBitMask    = d->dwRBitMask;
            f->dwGBitMask    = d->dwGBitMask;
            f->dwBBitMask    = d->dwBBitMask;
        }
    }
    h->info.dwNumModes = m1->nmodes;
    h->info.lpModeInfo = h->modes;

    /* the screen, a heap in all the memory behind it, and one in AGP memory */
    used = (m1->pitch * m1->height + 4095) & ~4095ul;
    h->info.vmiData.fpPrimary       = m1->fb_lin;
    h->info.vmiData.dwDisplayWidth  = m1->width;
    h->info.vmiData.dwDisplayHeight = m1->height;
    h->info.vmiData.lDisplayPitch   = m1->pitch;
    h->info.vmiData.dwOffscreenAlign = 8 * bytes;   /* the engine's pitch unit is 8 pixels */
    h->info.vmiData.dwOverlayAlign   = 8 * bytes;
    h->info.vmiData.dwTextureAlign   = 8;
    h->info.vmiData.dwZBufferAlign   = 16;          /* 16 bits a pixel at any screen depth */
    h->info.vmiData.dwNumHeaps      = 1;
    h->info.vmiData.pvmList         = h->heap;
    h->heap[0].dwFlags = VIDMEM_ISLINEAR;
    h->heap[0].fpStart = m1->fb_lin + used;
    h->heap[0].fpEnd   = m1->fb_lin + m1->vram - 1;
    if( M1_HAS_ROOM( m1 ) )
        h->heap[0].fpEnd  -= M1_PALETTE_ROOM( m1 ) + (agp ? M1_SHADOWS : 0);
    if( agp ) {
        /* DDRAW finds the addresses and tells UpdateNonLocalHeap (hal/) */
        h->info.vmiData.dwNumHeaps = 2;
        h->heap[1].dwFlags = VIDMEM_ISLINEAR | VIDMEM_ISNONLOCAL | VIDMEM_ISWC;
        h->heap[1].fpEnd   = M1_AGP_HEAP - 1;
        h->heap[1].ddsCaps.dwCaps = h->heap[1].ddsCapsAlt.dwCaps = NOT_IN_AGP;
    }

    h->info.ddCaps.dwSize         = sizeof( h->info.ddCaps );
    h->info.ddCaps.dwCaps         = DDCAPS_GDI | DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_COLORKEY;
    h->info.ddCaps.dwCaps2        = CAPS2_FLIPNOVSYNC;
    h->info.ddCaps.dwCKeyCaps     = DDCKEYCAPS_SRCBLT;
    h->info.ddCaps.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP;
    SetRop( h->info.ddCaps.dwRops, 0xCC );          /* SRCCOPY */
    /* From system memory alike, without stretching and keys (upload()). The
     * CPU reads it before Blt returns: Windows 98 need not lock the pages for
     * each copy, which made Unreal 3.5 times slower. */
    h->info.ddCaps.dwCaps2       |= CAPS2_NOPAGELOCKREQUIRED;
    h->info.ddCaps.dwCaps        |= CAPS_CANBLTSYSMEM;
    h->info.ddCaps.dwSVBCaps      = DDCAPS_BLT;
    SetRop( h->info.ddCaps.dwSVBRops, 0xCC );
    if( bytes > 1 ) {                               /* the chip's scaler has no palette */
        h->info.ddCaps.dwCaps  |= DDCAPS_BLTSTRETCH;
        h->info.ddCaps.dwFXCaps = FXCAPS_STRETCH;
    }

    if( cb->UpdateOverlay ) {
        static const DWORD fourcc[4] = { 0x32595559ul, 0x59565955ul, 0x32315659ul, 0x56555949ul };  /* YUY2 UYVY YV12 IYUV */

        h->info.ddCaps.dwCaps    |= DDCAPS_OVERLAY | DDCAPS_OVERLAYFOURCC | DDCAPS_OVERLAYSTRETCH;
        h->info.ddCaps.dwCKeyCaps |= DDCKEYCAPS_DESTOVERLAY | DDCKEYCAPS_DESTOVERLAYONEACTIVE;
        h->info.ddCaps.dwFXCaps  |= DDFXCAPS_OVERLAYSHRINKX | DDFXCAPS_OVERLAYSHRINKXN | DDFXCAPS_OVERLAYSHRINKY |
                                    DDFXCAPS_OVERLAYSHRINKYN | DDFXCAPS_OVERLAYSTRETCHX | DDFXCAPS_OVERLAYSTRETCHXN |
                                    DDFXCAPS_OVERLAYSTRETCHY | DDFXCAPS_OVERLAYSTRETCHYN;
        h->info.ddCaps.ddsCaps.dwCaps      |= DDSCAPS_OVERLAY;
        h->info.ddCaps.dwMaxVisibleOverlays = 1;
        h->info.ddCaps.dwMinOverlayStretch  = 250;      /* thousandths */
        h->info.ddCaps.dwMaxOverlayStretch  = 16000;
        h->info.ddCaps.dwNumFourCCCodes     = M1_HAS_PLANES( m1 ) ? 4 : 2;
        _fmemcpy( h->fourcc, fourcc, sizeof( fourcc ) );
        h->info.lpdwFourCC = h->fourcc;
        if( bytes > 1 )
            h->info.ddCaps.dwCaps |= DDCAPS_BLTFOURCC;
    }

    if( cb->d3d_global ) {
        h->info.ddCaps.dwCaps         |= DDCAPS_3D | DDCAPS_BLTDEPTHFILL;
        h->info.ddCaps.dwCaps2        |= 0x1000;              /* wider than the screen */
        h->info.ddCaps.dwZBufferBitDepths = DDBD_16;
        h->info.ddCaps.ddsCaps.dwCaps |= DDSCAPS_3DDEVICE | DDSCAPS_TEXTURE | DDSCAPS_ZBUFFER | DDSCAPS_MIPMAP;
        *(DWORD FAR *)&h->info.lpD3DGlobalDriverData = cb->d3d_global;
        *(DWORD FAR *)&h->info.lpD3DHALCallbacks     = cb->d3d_callbacks;
    }
    if( agp ) {
        h->info.ddCaps.dwCaps2        |= CAPS2_NONLOCALVIDMEM | CAPS2_NONLOCALVIDMEMCAPS;
        h->info.ddCaps.ddsCaps.dwCaps |= SCAPS_LOCALVIDMEM | SCAPS_NONLOCALVIDMEM;
    }
    if( cb->GetDriverInfo ) {
        *(DWORD FAR *)&h->info.GetDriverInfo = cb->GetDriverInfo;
        h->info.dwFlags |= DDHALINFO_GETDRIVERINFOSET;
    }

    h->dd.dwSize   = sizeof( h->dd );
    h->surf.dwSize = sizeof( h->surf );
    h->pal.dwSize  = sizeof( h->pal );
    h->exe.dwSize  = sizeof( h->exe );
    h->dd.DestroyDriver = (LPDDHAL_DESTROYDRIVER)DestroyDriver;

#define CB32( set, flag, name ) if( cb->name ) { \
        *(DWORD FAR *)&h->set.name = cb->name; h->set.dwFlags |= flag; }
    CB32( dd,   DDHAL_CB32_CANCREATESURFACE,     CanCreateSurface )
    CB32( dd,   DDHAL_CB32_CREATESURFACE,        CreateSurface )
    CB32( dd,   DDHAL_CB32_WAITFORVERTICALBLANK, WaitForVerticalBlank )
    CB32( dd,   DDHAL_CB32_FLIPTOGDISURFACE,     FlipToGDISurface )
    CB32( dd,   DDHAL_CB32_SETEXCLUSIVEMODE,     SetExclusiveMode )
    CB32( surf, DDHAL_SURFCB32_DESTROYSURFACE,   DestroySurface )
    CB32( surf, DDHAL_SURFCB32_LOCK,             Lock )
    CB32( surf, DDHAL_SURFCB32_UNLOCK,           Unlock )
    CB32( surf, DDHAL_SURFCB32_BLT,              Blt )
    CB32( surf, DDHAL_SURFCB32_GETBLTSTATUS,     GetBltStatus )
    CB32( surf, DDHAL_SURFCB32_FLIP,             Flip )
    CB32( surf, DDHAL_SURFCB32_GETFLIPSTATUS,    GetFlipStatus )
    CB32( surf, DDHAL_SURFCB32_SETCOLORKEY,      SetColorKey )
    CB32( surf, DDHAL_SURFCB32_UPDATEOVERLAY,    UpdateOverlay )
    CB32( surf, DDHAL_SURFCB32_SETOVERLAYPOSITION, SetOverlayPosition )
#undef CB32

    return( SetInfo( &h->info, bReset ) );
}

BOOL DDGet32BitDriverName( DD32BITDRIVERDATA_t FAR *d )
{
    _fmemcpy( d, &dll, sizeof( dll ) );
    d->dwContext = m1_linear;
    return( TRUE );
}

BOOL DDNewCallbackFns( DCICMD_t FAR *cmd )
{
    EvictBitmaps();                     /* DirectDraw gets all the video memory */
    SetInfo = ((LPDDHALDDRAWFNS)cmd->dwParam1)->lpSetInfo;
    return( TRUE );
}

void DDGetVersion( DDVERSIONDATA_t FAR *v )
{
    _fmemset( v, 0, sizeof( *v ) );
    v->dwHALVersion = DD_RUNTIME_VERSION;
}

DWORD DDHinstance( void )
{
    return( m1->cb.hInstance );
}
