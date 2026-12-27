/* ATIM1.VXD - the mini-VDD of the Rage Mobility M1 driver.
 *
 * It finds the card on the PCI bus, maps its frame buffer and registers,
 * and hands both to the display driver through the memory of m1info.h.
 * Modes are set by the display driver with the video BIOS.
 *
 * Services are called through reference/vmdisp9x's vxd_lib.c (MIT).
 * SPDX-License-Identifier: MIT */
#include "winhack.h"
#include "vmm.h"
#include "vxd.h"
#include "vxd_lib.h"
#include "vxd_vdd.h"
#define IO_IN32
#define IO_OUT32
#include "io32.h"
#include "m1info.h"
#include "code32.h"

void VXD_control(void);

/* must be first in the segment */
DDB VXD_DDB = {
    NULL, DDK_VERSION, 0 /* no device ID */, 4, 0, NULL, "ATIM1VXD",
    VDD_Init_Order, (DWORD)VXD_control, 0, 0, NULL, NULL, NULL, NULL, 0,
    NULL, 'Prev', sizeof(DDB), 'Rsv1', 'Rsv2', 'Rsv3',
};

/* registers as PUSHAD leaves them */
typedef struct { DWORD edi, esi, ebp, esp, ebx, edx, ecx, eax; } REGS;

/* Rage Pro, XL and LT Pro (for the emulator) and Mobility M1/P/M */
static const WORD ids[] = { 0x4C4D, 0x4C52, 0x4C4E, 0x4C53, 0x4C42, 0x4C44, 0x4C47, 0x4C49, 0x4C50,
                            0x4742, 0x4744, 0x4747, 0x4749, 0x4750, 0x4751, 0x4752, 0 };

static M1INFO *info;
static DWORD *table;
static DWORD table_len;

static DWORD pci(DWORD dev, DWORD reg)
{
    outpd(0xCF8, 0x80000000ul | dev << 8 | reg);
    return inpd(0xCFC);
}

static DWORD reg(DWORD r) { return *(volatile DWORD *)(info->regs_lin + r); }

/* bus, device and function of the card, -1: none */
static DWORD find_card(void)
{
    DWORD d, id;
    int i;
    for (d = 0; d < 0x2000; d++) {
        id = pci(d, 0);
        if ((id & 0xFFFF) != 0x1002 || pci(d, 8) >> 24 != 3)
            continue;
        for (i = 0; ids[i]; i++)
            if (ids[i] == id >> 16)
                return d;
    }
    return 0xFFFFFFFFul;
}

/* the memory fitted, from MEM_CNTL */
static DWORD vram_size(void)
{
    DWORD n = reg(R_MEM_CNTL) & 15;
    if (n < 8)
        return (n + 1) * 0x80000ul;
    if (n < 12)
        return (n - 3) * 0x100000ul;
    return (n - 7) * 0x200000ul;
}

static BOOL regs_at(DWORD lin)
{
    if (lin == 0xFFFFFFFFul)
        return FALSE;
    info->regs_lin = lin;
    return (reg(R_CONFIG_CHIP_ID) & 0xFFFF) == info->chip;
}

static void pci_write(DWORD dev, DWORD reg, DWORD v)
{
    outpd(0xCF8, 0x80000000ul | dev << 8 | reg);
    outpd(0xCFC, v);
}

/* one physical block for the chip's bus master, on a 16 KB boundary; without
 * it the driver works, but slower */
static void init_bm(DWORD dev)
{
    DWORD n, phys = 0, lin;
    for (n = M1_BM_PAGES; n >= 16; n /= 2) {
        lin = _PageAllocate(n, PG_SYS, 0, 3, 0, 0xFFFFF, &phys, PAGEFIXED | PAGECONTIG | PAGEUSEALIGN);
        if (!lin)
            continue;
        info->bm_lin = lin;
        info->bm_phys = phys;
        info->bm_pages = n;
        /* the upper half are status bits that a 1 clears */
        pci_write(dev, 4, (pci(dev, 4) & 0xFFFF) | 4);
        return;
    }
}

/* the chip's list of PCI capabilities has the AGP */
static BOOL on_agp(DWORD dev)
{
    DWORD at, n;
    if (!(pci(dev, 4) & 0x100000ul))
        return FALSE;
    at = pci(dev, 0x34) & 0xFC;
    for (n = 0; at >= 0x40 && n < 48; n++) {
        DWORD c = pci(dev, at);
        if ((c & 0xFF) == 2)
            return TRUE;
        at = c >> 8 & 0xFC;
    }
    return FALSE;
}

static BOOL init_card(void)
{
    DWORD dev = find_card(), aux;
    if (dev == 0xFFFFFFFFul)
        return FALSE;
    info = (M1INFO *)_PageAllocate(M1_PAGES, PG_SYS, 0, 0, 0, 0, NULL, PAGEFIXED);
    if (!info)
        return FALSE;
    memset(info, 0, M1_PAGES * 4096ul);
    info->version = M1_VERSION;
    info->chip = pci(dev, 0) >> 16;
    info->fb_phys = pci(dev, 0x10) & 0xFFFFFFF0ul;
    info->fb_lin = _MapPhysToLinear(info->fb_phys, 0x800000ul, 0);
    if (info->fb_lin == 0xFFFFFFFFul)
        return FALSE;
    info->vram = 0x7FF000ul;    /* the registers are also at the end of the aperture */
    aux = pci(dev, 0x18) & 0xFFFFF000ul;
    if (!(aux && regs_at(_MapPhysToLinear(aux, 0x1000, 0))) && !regs_at(info->fb_lin + 0x7FF800ul))
        return FALSE;
    if (vram_size() < info->vram)
        info->vram = vram_size();
    info->vram -= 4096;         /* for the pointer's image */
    info->agp = on_agp(dev);
    init_bm(dev);
    return TRUE;
}

/* mini-VDD functions: each gets the VDD's registers and may change them;
 * returning 1 sets the carry flag ("handled") */
DWORD __stdcall register_display_driver(REGS *r)
{
    PCRS_32 c = (PCRS_32)r->ebp;
    c->Client_EAX = 0x314D5441ul;       /* "ATM1": the driver checks it */
    c->Client_ESI = (DWORD)info;
    return 1;
}

DWORD __stdcall get_chip_id(REGS *r)
{
    r->eax = info->chip;
    return 1;
}

DWORD __stdcall get_total_vram(REGS *r)
{
    r->ecx = vram_size();
    return 1;
}

/* The screen goes to a DOS program: let the engine finish. The new mode
 * loses the engine's registers. */
DWORD __stdcall pre_hires_to_vga(REGS *r)
{
    long n;
    (void)r;
    for (n = 0; n < 2000000l && ((reg(R_FIFO_STAT) & 0xFFFF) || (reg(R_GUI_STAT) & 1)); n++)
        ;
    *(volatile BYTE *)(info->regs_lin + R_GEN_TEST_CNTL) &= ~HWCURSOR_ENABLE;
    info->busy = 0;
    info->owner = OWNER_NONE;
    info->bm_tail = 0;
    info->reinit = 1;
    return 0;
}

#define ENTRY(f) void __declspec(naked) f##_entry(void) { \
    _asm { pushad } \
    _asm { push esp } \
    _asm { call f } \
    _asm { cmp eax, 1 } \
    _asm { cmc } \
    _asm { popad } \
    _asm { ret } }
ENTRY(register_display_driver)
ENTRY(get_chip_id)
ENTRY(get_total_vram)
ENTRY(pre_hires_to_vga)

static void get_dispatch_table(void)
{
    VxDCall(VDD, Get_Mini_Dispatch_Table);
    _asm mov [table], edi
    _asm mov [table_len], ecx
}

/* 1: go on, 0: no card of ours, do not load */
DWORD __stdcall device_init(void)
{
    if (info)
        return 1;
    if (!init_card())
        return 0;
    get_dispatch_table();
    if (table_len < NBR_MINI_VDD_FUNCTIONS_40)
        return 0;
    table[REGISTER_DISPLAY_DRIVER] = (DWORD)register_display_driver_entry;
    table[GET_CHIP_ID] = (DWORD)get_chip_id_entry;
    table[GET_TOTAL_VRAM_SIZE] = (DWORD)get_total_vram_entry;
    table[PRE_HIRES_TO_VGA] = (DWORD)pre_hires_to_vga_entry;
    return 1;
}

void __declspec(naked) VXD_control(void)
{
    _asm {
        cmp eax, Device_Init
        je init
        cmp eax, Sys_Dynamic_Device_Init
        je init
        clc
        ret
    init:
        pushad
        call device_init
        cmp eax, 1              ; carry: failure
        popad
        ret
    }
}
