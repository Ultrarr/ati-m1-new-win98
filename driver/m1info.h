/* Memory shared by the three parts of the driver: ATIM1.VXD allocates and
 * maps it, ATIM1.DRV (16-bit) and ATIM1DD.DLL (32-bit) use it.
 * SPDX-License-Identifier: MIT */
#ifndef M1INFO_H
#define M1INFO_H

#define M1_VERSION   8
#define M1_DMA_SLOTS 768         /* 12 KiB descriptors + 4 KiB PTE scratch */
#define M1_UPLOAD    0x4D310001ul   /* synchronous ATIM1VXD request */
#define OV_WIDTH     720        /* the most pixels across in a picture for the overlay */
#define M1_MODES     48         /* the most modes taken from the BIOS */
#define M1_HAL_OFS   4096       /* the DirectDraw part (drv/dddrv.c) starts here */
#define M1_PAGES     4          /* 4 KiB pages allocated in all */
#define M1_BM_PAGES  64         /* for the bus master: 16 KB of table, the rest packets */
#define M1_AGP_HEAP  0x1000000ul    /* address space for textures in AGP memory */
#define M1_SHADOWS   0x40000ul  /* AGP: near the end of the video memory, for copies of textures */
/* behind them, on any bus: images of texture palettes, a 32nd of the memory */
#define M1_MOST_PALETTES 254
#define M1_PALETTES(m1) ((m1)->vram >> 16 < M1_MOST_PALETTES ? (m1)->vram >> 16 : M1_MOST_PALETTES)
#define M1_PALETTE_ROOM(m1) (M1_PALETTES( m1 ) * 2048ul)
/* the largest modes leave none for these on a small card */
#define M1_HAS_ROOM(m1) ((m1)->pitch * (m1)->height + 4096 + M1_SHADOWS + M1_PALETTE_ROOM( m1 ) < (m1)->vram)

/* M1INFO.owner */
#define OWNER_NONE   0
#define OWNER_HAL    1          /* ATIM1DD.DLL */
#define OWNER_GDI    2          /* ATIM1.DRV */

#pragma pack(push, 1)
typedef struct {
    WORD vbe;                   /* VBE mode number, or CX for ATI's function A002h */
    WORD w, h, bpp;
    WORD pitch;                 /* bytes */
    WORD ati;                   /* set by A002h */
} M1MODE;

/* 32-bit callbacks, linear addresses; ATIM1DD.DLL's DriverInit writes them */
typedef struct {
    DWORD hInstance;
    DWORD CanCreateSurface, CreateSurface, DestroySurface;
    DWORD Lock, Unlock, Blt, GetBltStatus, Flip, GetFlipStatus;
    DWORD WaitForVerticalBlank, FlipToGDISurface, SetExclusiveMode;
    DWORD UpdateOverlay, SetOverlayPosition, SetColorKey;
    DWORD GetDriverInfo;
    DWORD d3d_global, d3d_callbacks;    /* D3DHAL_GLOBALDRIVERDATA, D3DHAL_CALLBACKS */
} M1CB32;

/* The Mobility chips and the Rage XL take the three planes of YV12 from three
 * addresses, the Rage Pro and LT Pro do not. */
#define M1_HAS_PLANES(m1) ((m1)->chip == 0x4C4D || (m1)->chip == 0x4C52 || (m1)->chip == 0x4C4E || \
                           (m1)->chip == 0x4C53 || (m1)->chip == 0x4752)

typedef struct {
    DWORD version;
    DWORD chip;                 /* PCI device number */
    DWORD fb_phys;
    DWORD fb_lin;               /* the frame buffer aperture */
    DWORD regs_lin;             /* register block 1; block 0 is at + 400h */
    DWORD vram;                 /* bytes that may be used */
    DWORD fb_sel, regs_sel;     /* selectors of both, made by the 16-bit half */
    DWORD cur_sel;              /* and of the pointer's image, behind the vram bytes */
    DWORD width, height, bpp, pitch;    /* the desktop; width 0: not set */
    volatile DWORD busy;        /* the 32-bit half gave the engine work */
    volatile DWORD owner;       /* whose values the engine's registers have */
    volatile DWORD reinit;      /* a mode was set: the engine's registers are lost */
    DWORD bm_lin, bm_phys, bm_pages;    /* memory the chip fetches from; 0 pages: none */
    volatile DWORD bm_tail;     /* where the chip shall stop, physical; 0: not used */
    DWORD agp;                  /* the chip is on the AGP */
    DWORD nmodes;
    M1MODE modes[M1_MODES];
    M1CB32 cb;
    volatile DWORD upload_enabled;
    volatile DWORD upload_from, upload_to, upload_size; /* pending HAL upload, byte offset in VRAM */
} M1INFO;
#pragma pack(pop)

/* Registers, offsets from regs_lin. Names and values as in the MIT-licensed
 * drivers of DRM and X.org. */
#define R_OVERLAY_SCALE_CNTL 0x024
#define   OVERLAY_OFF        0x80000000ul
#define R_AGP_BASE           0x148
#define R_AGP_CNTL           0x14C      /* the aperture's size */
#define R_BM_GUI_TABLE       0x1B8
#define R_VERTEX(n)          (0x240 + (n) * 0x20)    /* S T W SPEC Z ARGB X_Y */
#define R_VERTEX2_1          0x328      /* S T W of the second texture */
#define R_VERTEX2_2          0x334
#define R_VERTEX2_3          0x2A0
#define R_ONE_OVER_AREA_UC   0x300      /* starts the triangle */
#define R_SETUP_CNTL         0x304
#define R_CRTC_OFF_PITCH     0x414
#define R_CRTC_INT_CNTL      0x418
#define   CRTC_VBLANK        0x00000001ul
#define   CRTC_VBLANK_INT    0x00000004ul   /* a blank has begun; 1 clears */
#define   CRTC_INT_ENABLES   0x2555528Aul   /* the enable bits we keep */
#define R_CRTC_GEN_CNTL      0x41C
#define   CRTC_DBL_SCAN      0x01
#define   CRTC_PIX_WIDTH     0x0700
#define   CRTC_32BPP         0x0600
#define R_CUR_CLR0           0x460
#define R_CUR_CLR1           0x464
#define R_CUR_OFFSET         0x468
#define R_CUR_HORZ_VERT_POSN 0x46C
#define R_CUR_HORZ_VERT_OFF  0x470
#define R_BUS_CNTL           0x4A0
#define   BUS_MASTER_DIS     0x00000040ul
#define   BUS_EXT_REG_EN     0x08000000ul
#define R_MEM_CNTL           0x4B0
#define R_DAC_CNTL           0x4C4
#define   DAC_8BIT_EN        0x0100
#define R_GEN_TEST_CNTL      0x4D0
#define   HWCURSOR_ENABLE    0x80
#define   GUI_ENGINE_ENABLE  0x00000100ul
#define R_CONFIG_CHIP_ID     0x4E0
#define R_DST_OFF_PITCH      0x500
#define R_DST_Y_X            0x50C
#define R_DST_HEIGHT_WIDTH   0x518
#define R_DST_BRES_LNTH      0x520      /* starts a line */
#define R_DST_BRES_ERR       0x524
#define R_DST_BRES_INC       0x528
#define R_DST_BRES_DEC       0x52C
#define R_DST_CNTL           0x530
#define   DST_X_DIR          0x01       /* to the right */
#define   DST_Y_DIR          0x02       /* down */
#define   DST_Y_MAJOR        0x04
#define   DST_LAST_PEL       0x20
#define   DST_FORWARD        0x23
#define R_Z_OFF_PITCH        0x548
#define R_Z_CNTL             0x54C
#define R_ALPHA_TST_CNTL     0x550
#define R_SRC_OFF_PITCH      0x580
#define R_SRC_Y_X            0x58C
#define R_SRC_HEIGHT1_WIDTH1 0x598
#define R_SRC_CNTL           0x5B4
#define   SRC_BM_TO_FB       0x00000700ul   /* bus master on, in step, memory to frame buffer */
#define   SRC_BM_TO_REGS     0x00000F00ul   /* bus master on, in step with the engine, memory to registers */
#define R_TEX_OFF(n)         (0x5C0 + (n) * 4)      /* the level of 2^n texels */
#define R_SCALE_OFF          0x5C0
#define R_SCALE_WIDTH        0x5DC
#define R_SCALE_HEIGHT       0x5E0
#define R_SCALE_PITCH        0x5EC      /* pixels */
#define R_SCALE_X_INC        0x5F0      /* 16 bits of fraction, the last 4 unused */
#define R_SCALE_Y_INC        0x5F4
#define R_SCALE_VACC         0x5F8
#define R_SCALE_3D_CNTL      0x5FC
#define   SCALE_NEAREST      0x00000141ul   /* scale by repeating pixels, whole colours */
#define R_SCALE_HACC         0x7C8
#define R_SCALE_XUV_INC      0x7D8      /* the same two for U and V, that two pixels share */
#define R_SCALE_UV_HACC      0x7E0
#define R_HOST_DATA0         0x600      /* to 0x63C */
#define R_HOST_CNTL          0x640
#define   HOST_BYTE_ALIGN    0x00000001ul
#define R_BM_GUI_TABLE_CMD   0x64C
#define R_PAT_REG0           0x680
#define R_PAT_REG1           0x684
#define R_PAT_CNTL           0x688
#define   PAT_MONO_8x8       0x00000001ul
#define R_SC_LEFT_RIGHT      0x6A8
#define R_SC_TOP_BOTTOM      0x6B4
#define R_DP_BKGD_CLR        0x6C0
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
#define R_TEX_SIZE_PITCH     0x770
#define R_TEX_CNTL           0x774
#define R_SECONDARY_TEX_OFF  0x778

#endif
