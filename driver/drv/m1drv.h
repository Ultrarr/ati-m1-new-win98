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
extern BOOL bSoftCursor;                /* accel.c */
void FAR WaitEngine(void);              /* dibcall.c: until the engine is idle */
VOID WINAPI __loadds BeginAccess(LPPDEVICE dev, WORD left, WORD top, WORD right, WORD bottom, WORD flags);
VOID WINAPI __loadds EndAccess(LPPDEVICE dev, WORD flags);
#endif
