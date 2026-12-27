/* What the two parts of ATIM1DD.DLL share: atim1dd.c (DirectDraw and the
 * engine) and atim1d3d.c (Direct3D).
 * SPDX-License-Identifier: MIT */
#ifndef M1HAL_H
#define M1HAL_H

#include <windows.h>
#include <ddraw.h>
#include <ddrawi.h>
#include "m1info.h"

#define HANDLED     DDHAL_DRIVER_HANDLED
#define NOTHANDLED  DDHAL_DRIVER_NOTHANDLED

extern M1INFO *m1;
extern volatile DWORD *regs;

static inline DWORD rd(DWORD r) { return regs[r / 4]; }
static inline void wr(DWORD r, DWORD v) { regs[r / 4] = v; }

/* atim1bm.c: what the engine is to do goes through need() and put() */
extern int bm;                  /* by bus master, not straight to the registers */
extern int room;                /* direct: free entries of the chip's FIFO, at least */
extern DWORD *out, *out_end;    /* bus master: the page being filled */
void make_room(int n);
#define PAGE_ROOM 512           /* need(): a page of its own */
void submit(void);              /* at the end of each call: the chip may have it */
BOOL has_room(void);
BOOL engine_busy(void);
void engine_wait(void);
void engine_reset(void);
void bm_start(void);

/* the chip's number for a register, as packets have it */
#define INDEX(r) ((r) < 0x400 ? (DWORD)(r) / 4 | 0x100 : ((DWORD)(r) - 0x400) / 4)

/* before at most n registers */
static inline void need(int n)
{
    if (bm) {
        if (__builtin_expect(out + 2 * n > out_end, 0))
            make_room(n);
    } else {
        if (room < n)
            make_room(n);
        room -= n;
    }
}
static inline void put(DWORD r, DWORD v)
{
    if (bm) {
        out[0] = INDEX(r);
        out[1] = v;
        out += 2;
    } else
        wr(r, v);
}

/* atim1dd.c */
void engine_take(void);          /* before drawing: it may have been ATIM1.DRV's */
BOOL still_shown(DWORD lin);
DWORD place(DWORD lin, DWORD pitch, DWORD bytes);
BOOL stretch(DWORD dop, DWORD bytes, const RECT *to, DWORD lin, DWORD pitch, const RECT *from, const DWORD *key,
             DWORD code);
BOOL upload(DWORD lin, DWORD pitch, DWORD bytes, int x, int y, int w, int h, const BYTE *from, LONG from_pitch);

/* the overlay's numbers for formats in YUV */
#define PLANAR      10          /* Y, then U and V of half the size */
#define PACKED_YUY2 11
#define PACKED_UYVY 12

/* atim1ov.c */
typedef struct {                 /* missing in MinGW's ddrawi.h */
    LPDDRAWI_DIRECTDRAW_GBL lpDD;
    LPDDRAWI_DDRAWSURFACE_LCL lpDDSrcSurface, lpDDDestSurface;
    LONG lXPos, lYPos;
    HRESULT ddRVal;
    void *cb;
} OVERLAYPOSDATA;
typedef struct {
    LPDDRAWI_DIRECTDRAW_GBL lpDD;
    LPDDRAWI_DDRAWSURFACE_LCL lpDDSurface;
    DWORD dwFlags;
    DDCOLORKEY ckNew;
    HRESULT ddRVal;
    void *cb;
} COLORKEYDATA;
DWORD yuv_format(const DDPIXELFORMAT *p);   /* the chip's number, or 0 */
BOOL yuv_can_create(LPDDSURFACEDESC s);
void yuv_place(LPDDHAL_CREATESURFACEDATA d, LPVIDMEM heap);
void overlay_hide(LPDDRAWI_DDRAWSURFACE_LCL l); /* if it is this one, or lies over this one */
void overlay_lost(void);
void overlay_flip(DWORD lin);
DWORD WINAPI UpdateOverlay(LPDDHAL_UPDATEOVERLAYDATA d);
DWORD WINAPI SetOverlayPosition(OVERLAYPOSDATA *d);
DWORD WINAPI SetColorKey(COLORKEYDATA *d);

/* DDRAW's: memory for surfaces */
typedef struct { DWORD start, pitch, reserved[2]; } ALIGNMENT;
DECLSPEC_IMPORT FLATPTR WINAPI HeapVidMemAllocAligned(LPVIDMEM heap, DWORD w, DWORD h, ALIGNMENT *a, LPLONG pitch);
DECLSPEC_IMPORT void WINAPI VidMemFree(LPVMEMHEAP heap, FLATPTR p);

/* atim1d3d.c */
extern int in_3d;               /* the engine's registers are set for triangles */
void leave_3d(void);
void agp_start(void);
void palettes_lost(void);
void texels_change(DWORD lin);  /* somebody else writes to the texture there; 0: to any */
const DDPIXELFORMAT *format_of(LPDDRAWI_DDRAWSURFACE_LCL s);
BOOL d3d_can_create(LPDDSURFACEDESC s);
DWORD WINAPI CreateSurface(LPDDHAL_CREATESURFACEDATA d);
DWORD WINAPI DestroySurface(LPDDHAL_DESTROYSURFACEDATA d);
void d3d_init(M1CB32 *cb);

#endif
