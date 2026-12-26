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

/* atim1dd.c */
void engine_init(void);
BOOL engine_busy(void);
void engine_wait(void);
void engine_reset(void);
void fifo_wait(int n);
BOOL still_shown(DWORD lin);
DWORD place(DWORD lin, DWORD pitch, DWORD bytes);
void fill(DWORD place, DWORD bytes, DWORD color, int x, int y, int w, int h);

/* atim1d3d.c */
extern int in_3d;               /* the engine's registers are set for triangles */
extern int texels_changed;      /* somebody else wrote to a texture */
void leave_3d(void);
const DDPIXELFORMAT *format_of(LPDDRAWI_DDRAWSURFACE_LCL s);
BOOL d3d_can_create(LPDDSURFACEDESC s);
DWORD WINAPI CreateSurface(LPDDHAL_CREATESURFACEDATA d);
DWORD WINAPI DestroySurface(LPDDHAL_DESTROYSURFACEDATA d);
void d3d_init(M1CB32 *cb);

#endif
