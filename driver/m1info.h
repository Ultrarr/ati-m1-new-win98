/* Memory shared by the three parts of the driver: ATIM1.VXD allocates and
 * maps it, ATIM1.DRV (16-bit) and ATIM1DD.DLL (32-bit) use it.
 * SPDX-License-Identifier: MIT */
#ifndef M1INFO_H
#define M1INFO_H

#define M1_VERSION   1
#define M1_MODES     48         /* the most modes taken from the BIOS */
#define M1_HAL_OFS   4096       /* the DirectDraw part (drv/dddrv.c) starts here */
#define M1_PAGES     4          /* 4 KiB pages allocated in all */

#pragma pack(push, 1)
typedef struct {
    WORD vbe;                   /* VBE mode number */
    WORD w, h, bpp;
    WORD pitch;                 /* bytes */
    WORD pad;
} M1MODE;

/* 32-bit callbacks, linear addresses; ATIM1DD.DLL's DriverInit writes them */
typedef struct {
    DWORD hInstance;
    DWORD CanCreateSurface, CreateSurface, DestroySurface;
    DWORD Lock, Unlock, Blt, GetBltStatus, Flip, GetFlipStatus;
    DWORD WaitForVerticalBlank, FlipToGDISurface, SetExclusiveMode;
} M1CB32;

typedef struct {
    DWORD version;
    DWORD chip;                 /* PCI device number */
    DWORD fb_phys;
    DWORD fb_lin;               /* the frame buffer aperture */
    DWORD regs_lin;             /* register block 1; block 0 is at + 400h */
    DWORD vram;                 /* bytes that may be used */
    DWORD fb_sel, regs_sel;     /* selectors of both, made by the 16-bit half */
    DWORD width, height, bpp, pitch;    /* the desktop; width 0: not set */
    volatile DWORD busy;        /* the 32-bit half gave the engine work */
    volatile DWORD reinit;      /* a mode was set: the engine's registers are lost */
    DWORD nmodes;
    M1MODE modes[M1_MODES];
    M1CB32 cb;
} M1INFO;
#pragma pack(pop)

/* Registers, offsets from regs_lin. Names and values as in the MIT-licensed
 * drivers of DRM and X.org. */
#define R_CRTC_OFF_PITCH     0x414
#define R_CRTC_INT_CNTL      0x418
#define   CRTC_VBLANK        0x00000001ul
#define   CRTC_VBLANK_INT    0x00000004ul   /* a blank has begun; 1 clears */
#define   CRTC_INT_ENABLES   0x2555528Aul   /* the enable bits we keep */
#define R_BUS_CNTL           0x4A0
#define R_MEM_CNTL           0x4B0
#define R_GEN_TEST_CNTL      0x4D0
#define   GUI_ENGINE_ENABLE  0x00000100ul
#define R_CONFIG_CHIP_ID     0x4E0
#define R_DST_OFF_PITCH      0x500
#define R_DST_Y_X            0x50C
#define R_DST_HEIGHT_WIDTH   0x518
#define R_DST_CNTL           0x530
#define R_SRC_OFF_PITCH      0x580
#define R_SRC_Y_X            0x58C
#define R_SRC_HEIGHT1_WIDTH1 0x598
#define R_SRC_CNTL           0x5B4
#define R_SCALE_3D_CNTL      0x5FC
#define R_PAT_CNTL           0x688
#define R_SC_LEFT_RIGHT      0x6A8
#define R_SC_TOP_BOTTOM      0x6B4
#define R_DP_FRGD_CLR        0x6C4
#define R_DP_WRITE_MASK      0x6C8
#define R_DP_PIX_WIDTH       0x6D0
#define R_DP_MIX             0x6D4
#define R_DP_SRC             0x6D8
#define R_CLR_CMP_CLR        0x700
#define R_CLR_CMP_MASK       0x704
#define R_CLR_CMP_CNTL       0x708
#define R_FIFO_STAT          0x710
#define R_CONTEXT_MASK       0x720
#define R_GUI_STAT           0x738

#endif
