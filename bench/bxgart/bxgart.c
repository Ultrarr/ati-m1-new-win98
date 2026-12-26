/* BXGART.PCI - a GART miniport for the Intel 440BX, for tests in 86Box
 * where Windows 98's own PCIMP.PCI is not at hand. The interface is that of
 * the Windows 98 DDK (pci.h, gart.h); the chipset's registers are from
 * Intel's 440BX data sheet: APBASE 10h, NBXCFG 50h (bit 9: aperture access),
 * AGPCTRL B0h (bit 7: GTLB on), APSIZE B4h, ATTBASE B8h.
 * SPDX-License-Identifier: MIT */
typedef unsigned long ULONG;
typedef void *PVOID;
#define CDECL __attribute__((cdecl))
#define IMPORT __declspec(dllimport)
#define OK 0
#define FAILED 1

IMPORT void CDECL PCIGetHandleInfo(PVOID h, ULONG *bus, ULONG *devfn);
IMPORT ULONG CDECL PCIReadConfig(ULONG bus, ULONG devfn, ULONG off);
IMPORT void CDECL PCIWriteConfig(ULONG bus, ULONG devfn, ULONG off, ULONG v);
IMPORT PVOID CDECL PCIAllocatePages(ULONG n, ULONG align, ULONG flags);
IMPORT ULONG CDECL PCILinToPhys(PVOID lin);
IMPORT ULONG CDECL DbgPrint(const char *fmt, ...);

static ULONG bus, dev, base, entries, reserved, free_page;
static volatile ULONG *table;
static unsigned char used[65536];       /* 1: the entry belongs to a reservation */

static ULONG rd(ULONG r) { return PCIReadConfig(bus, dev, r); }
static void wr(ULONG r, ULONG v) { PCIWriteConfig(bus, dev, r, v); }

static void flush(void)
{
    ULONG c = rd(0xB0);
    wr(0xB0, c & ~0x80ul);
    wr(0xB0, c | 0x80);
}

long __stdcall DriverEntry(PVOID drv, PVOID path) { (void)drv; (void)path; return 0; }

ULONG CDECL PCIMP_GARTInit(ULONG instance, PVOID h, PVOID *ref)
{
    (void)instance;
    PCIGetHandleInfo(h, &bus, &dev);
    base = rd(0x10) & 0xFFC00000ul;
    entries = ((~rd(0xB4) & 0x3F) + 1) * 1024;
    *ref = &bus;
    DbgPrint("BXGART: bridge %08lx, aperture %08lx, %lu pages\n", rd(0), base, entries);
    return base ? OK : FAILED;
}
void CDECL PCIMP_GARTExit(PVOID h, PVOID ref) { (void)h; (void)ref; }

ULONG CDECL PCIMP_GARTReset(PVOID h, PVOID ref, ULONG pages, ULONG inv1, ULONG inv2, ULONG *features)
{
    (void)h; (void)ref; (void)pages;
    *features = 0;
    reserved = inv1;
    free_page = inv2;
    table = PCIAllocatePages(entries / 1024, entries / 1024 - 1, 7);    /* zeroed, uncached, contiguous */
    if (!table)
        return FAILED;
    for (ULONG i = 0; i < entries; i++)
        table[i] = free_page;
    wr(0xB8, PCILinToPhys((PVOID)table));
    wr(0x50, rd(0x50) | 1ul << 9);
    flush();
    return OK;
}

ULONG CDECL PCIMP_GARTReserve(PVOID h, PVOID ref, ULONG n, ULONG align, PVOID *map, ULONG *at, ULONG flags)
{
    (void)h; (void)ref; (void)flags;
    for (ULONG first = 0; first + n <= entries; first += align + 1) {
        ULONG i = 0;
        while (i < n && !used[first + i])
            i++;
        if (i < n)
            continue;
        for (i = 0; i < n; i++) {
            used[first + i] = 1;
            table[first + i] = reserved;
        }
        *map = (PVOID)&table[first];
        *at = base + first * 4096;
        return OK;
    }
    return FAILED;
}
void CDECL PCIMP_GARTMap(PVOID h, PVOID ref, ULONG n, ULONG *map, ULONG off, char *lin)
{
    (void)h; (void)ref;
    for (ULONG i = 0; i < n; i++)
        map[off / 4096 + i] = (PCILinToPhys(lin + i * 4096) & ~4095ul) | 1;
}
void CDECL PCIMP_GARTFlush(PVOID h, PVOID ref, ULONG n, ULONG *map, ULONG off, PVOID lin)
{
    (void)h; (void)ref; (void)n; (void)map; (void)off; (void)lin;
    flush();
}
void CDECL PCIMP_GARTUnMap(PVOID h, PVOID ref, ULONG n, ULONG *map, ULONG off)
{
    (void)h; (void)ref;
    for (ULONG i = 0; i < n; i++)
        map[off / 4096 + i] = reserved;
    flush();
}
void CDECL PCIMP_GARTFree(PVOID h, PVOID ref, ULONG n, ULONG *map)
{
    (void)h; (void)ref;
    for (ULONG i = 0; i < n; i++) {
        map[i] = free_page;
        used[(volatile ULONG *)map - table + i] = 0;
    }
    flush();
}
