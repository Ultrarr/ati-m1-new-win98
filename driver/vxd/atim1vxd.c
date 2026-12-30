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
#define IO_IN8
#define IO_OUT8
#define IO_IN16
#define IO_OUT16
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

/* index and data in the block of ports: CLOCK_CNTL (byte 1 the PLL register,
 * its bit 1: write; byte 2 the data), LCD_INDEX and LCD_DATA (Mobility, XL) */
typedef struct { BYTE index, index_len, data, data_len, no_write; } PORTPAIR;
static const PORTPAIR pairs[] = { { 0x91, 1, 0x92, 1, 0x02 }, { 0xA4, 1, 0xA8, 4, 0 }, { 0 } };
#include "dosports.h"

/* Rage Pro, XL and LT Pro (for the emulator) and Mobility M1/P/M */
static const WORD ids[] = { 0x4C4D, 0x4C52, 0x4C4E, 0x4C53, 0x4C42, 0x4C44, 0x4C47, 0x4C49, 0x4C50,
                            0x4742, 0x4744, 0x4747, 0x4749, 0x4750, 0x4751, 0x4752, 0 };

static M1INFO *info;
static DWORD *table;
static DWORD table_len;
static DWORD io_bar;            /* PCI base address 1: the block of ports */
static DWORD io_select;         /* PCI register 40h, bits 0-1: the older ports, bit 2: the block */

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

/* A synchronous scatter/gather upload. No physical addresses in the API.
 * Only the HAL, under the Win16 lock, can have an upload pending. It drains
 * the packet queue first and cannot recycle the source until we return. */
typedef struct { DWORD to, from, command, zero; } DMA_DESC;
static DMA_DESC *dma;
static DWORD dma_phys, dma_limit, dma_regs, packet_base;
static volatile DWORD dma_active;

static void dma_init(void)
{
    /* A separate 16 KiB table. Its last page is scratch for the PTEs. */
    dma = (DMA_DESC *)_PageAllocate(4, PG_SYS, 0, 3, 0, 0xFFFFF, &dma_phys,
                                    PAGEFIXED | PAGECONTIG | PAGEUSEALIGN);
    if (!dma || (dma_phys & 16383)) {
        dma = NULL;
        return;
    }
    info->upload_enabled = 1;
    dma_limit = info->vram;
    dma_regs = info->regs_lin;
    packet_base = info->bm_phys;
}

#define DMA_REG(r) (*(volatile DWORD *)(dma_regs + (r)))

static BOOL dma_idle(void)
{
    return !(DMA_REG(R_FIFO_STAT) & 0xFFFF) && !(DMA_REG(R_GUI_STAT) & 1);
}

static BOOL dma_run(DWORD n, DWORD tail)
{
    DWORD i, g, bus;
    if (!dma_idle() || (DMA_REG(R_BM_GUI_TABLE) & ~15ul) != tail)
        return 0;
    _asm {
        lock add dword ptr [esp], 0
    }
    DMA_REG(R_BM_GUI_TABLE_CMD) = dma_phys;
    DMA_REG(R_SRC_CNTL) = SRC_BM_TO_FB;
    DMA_REG(R_DST_HEIGHT_WIDTH) = 0;
    for (i = 0; i < 5000000; i++) {
        if ((DMA_REG(R_BM_GUI_TABLE) & ~15ul) == dma_phys + n * 16 && dma_idle()) {
            DMA_REG(R_SRC_CNTL) = 0;
            DMA_REG(R_BM_GUI_TABLE_CMD) = tail;
            return 1;
        }
    }
    /* Stop all reads before dropping the locks. The HAL will rebuild the
     * packet ring and retry through HOST_DATA. */
    bus = DMA_REG(R_BUS_CNTL);
    DMA_REG(R_BUS_CNTL) = bus | BUS_MASTER_DIS;
    g = DMA_REG(R_GEN_TEST_CNTL);
    DMA_REG(R_GEN_TEST_CNTL) = g & ~GUI_ENGINE_ENABLE;
    DMA_REG(R_GEN_TEST_CNTL) = g | GUI_ENGINE_ENABLE;
    DMA_REG(R_SRC_CNTL) = 0;
    DMA_REG(R_BM_GUI_TABLE_CMD) = tail;
    (void)DMA_REG(R_BUS_CNTL);
    info->upload_enabled = 0;
    info->reinit = 1;
    return 0;
}

static BOOL dma_upload(DWORD from, DWORD to, DWORD size)
{
    DWORD page = from >> 12, off = from & 4095, n, i, part, tail;
    DWORD *pt = (DWORD *)(dma + M1_DMA_SLOTS);
    BOOL ok = 0;

    if (!size || size > dma_limit || to > dma_limit - size || to < info->pitch * info->height ||
        from < 0x400000ul || from > 0xC0000000ul - size || ((from | to | size) & 3))
        return 0;
    n = (off + size + 4095) >> 12;
    if (n > M1_DMA_SLOTS || !_LinPageLock(page, n, 0))
        return 0;
    if (_CopyPageTable(page, n, pt, 0)) {
        for (i = 0; i < n; i++) {
            /* Present, user accessible, cached memory only. */
            if ((pt[i] & 0x1D) != 5)
                break;
            part = 4096 - off;
            if (part > size)
                part = size;
            dma[i].to = to;
            dma[i].from = (pt[i] & ~4095ul) + off;
            dma[i].command = part | (part == size ? 0x80000000ul : 0);
            dma[i].zero = 0;
            size -= part;
            to += part;
            off = 0;
        }
        tail = info->bm_tail;
        if (i == n && tail && !(tail & 15) && tail - packet_base < 16384 &&
            info->owner == OWNER_HAL && !info->reinit && !info->busy)
            ok = dma_run(n, tail);
    }
    _LinPageUnLock(page, n, 0);
    return ok;
}

DWORD __stdcall dma_ioctl(struct DIOCParams *p)
{
    DWORD result = 1, from, size, old = 1;
    if (!p->dwIoControlCode || p->dwIoControlCode == 0xFFFFFFFFul)
        return 0;
    if (p->dwIoControlCode != M1_UPLOAD || !dma || !info->upload_enabled || p->lpOverlapped)
        return 1;
    _asm {
        mov eax, 1
        xchg eax, [dma_active]
        mov [old], eax
    }
    if (old)
        return 1;
    from = p->lpInBuffer;
    size = p->cbInBuffer;
    if (from == info->upload_from && size == info->upload_size &&
        dma_upload(from, info->upload_to, size))
        result = 0;
    dma_active = 0;
    return result;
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
        dma_init();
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
    if (pci(dev, 4) & 1)
        io_bar = pci(dev, 0x14);
    io_select = pci(dev, 0x40);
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
    mode_change_on(r);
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
ENTRY(mode_change_on)
ENTRY(mode_change_off)

/* The ports a program in a DOS window must not write: the block, or the
 * mach64's own 32 times 4 ports, one group every 1024. */
static void trap_ports(void)
{
    static const WORD bases[] = { 0x2EC, 0x1CC, 0x1C8, 0 };
    DWORD i, base = bases[io_select & 3];
    if (io_select & 4)
        trap_block(io_bar);
    else if (base)
        for (i = 0; i < 128; i++)
            trap_port((i / 4 << 10) + base + i % 4);
}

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
    table[PRE_VGA_TO_HIRES] = (DWORD)mode_change_on_entry;
    table[POST_HIRES_TO_VGA] = table[POST_VGA_TO_HIRES] = (DWORD)mode_change_off_entry;
    get_sys_vm();
    trap_ports();
    return 1;
}

void __declspec(naked) VXD_control(void)
{
    _asm {
        cmp eax, W32_DEVICEIOCONTROL
        jne normal
        push esi
        call dma_ioctl
        clc
        ret
    normal:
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
