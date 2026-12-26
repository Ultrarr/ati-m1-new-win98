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

void FAR WaitEngine(void);              /* dibcall.c: until the engine is idle */
VOID WINAPI __loadds BeginAccess(LPPDEVICE dev, WORD left, WORD top, WORD right, WORD bottom, WORD flags);
VOID WINAPI __loadds EndAccess(LPPDEVICE dev, WORD flags);
#endif
