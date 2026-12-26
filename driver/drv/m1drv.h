/* What the modules of ATIM1.DRV share, beside vmdisp9x's minidrv.h.
 * SPDX-License-Identifier: MIT */
#ifndef M1DRV_H
#define M1DRV_H
#include "m1info.h"

extern M1INFO FAR *m1;                  /* shared with the VxD and ATIM1DD.DLL */
extern DWORD m1_linear;                 /* its linear address */

BOOL ConnectVxD(void);                  /* modes.c */
BOOL ReadModes(void);
extern WORD wScreenPitch;               /* pixels in a line of the screen */
extern BOOL bSoftCursor;                /* pointer.c: the DIB engine draws it */
void ShowPointer(void);
void HidePointer(void);
/* a register, in one access: the compiler splits a DWORD into two */
extern void Write32( BYTE FAR *reg, DWORD v );
#pragma aux Write32 =   \
    ".386"              \
    "shl    ecx, 16"    \
    "mov    cx, ax"     \
    "mov    es:[bx], ecx" \
    parm [es bx] [cx ax] modify exact [cx];

/* bitmaps.c: a bitmap whose pixels may be in the video memory (VRAM in deFlags) */
#define DEVBMP_MAGIC 0x424D314Dul       /* deDriverReserved */
typedef struct {
    DIBENGINE   d;
    DWORD       off_pitch;              /* for DST_OFF_PITCH and SRC_OFF_PITCH */
} DEVBMP;
#define IsDevBmp( p ) (((LPDIBENGINE)(p))->deType == TYPE_DIBENG && ((LPDIBENGINE)(p))->deDriverReserved == DEVBMP_MAGIC)
void FAR EvictBitmaps(void);
BOOL DDActive(void);                    /* dddrv.c: a program uses DirectDraw */
BOOL WINAPI __loadds BitBlt( LPDIBENGINE lpDst, int dx, int dy, LPDIBENGINE lpSrc, int sx, int sy,
                             WORD w, WORD h, DWORD dwRop, BYTE FAR *lpBrush, LPDRAWMODE lpMode );

void FAR WaitEngine(void);              /* dibcall.c: until the engine is idle */
VOID WINAPI __loadds BeginAccess(LPPDEVICE dev, WORD left, WORD top, WORD right, WORD bottom, WORD flags);
VOID WINAPI __loadds EndAccess(LPPDEVICE dev, WORD flags);
#endif
