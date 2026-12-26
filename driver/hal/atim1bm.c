/* ATIM1DD.DLL, the way to the engine. The registers of a drawing are not
 * written one by one over the bus: they go into memory as packets, a header
 * and the values, and the chip fetches them as a bus master while the CPU
 * goes on. The memory is one block from ATIM1.VXD: a circular table of
 * descriptors, then pages with the packets.
 *
 * The chip stops at the descriptor marked as the last. submit() adds one
 * after it and takes the mark away; when that came too late, the chip stands
 * idle before the end, and whoever looks next starts it again.
 *
 * When the memory or the first transfer fails, everything is written to the
 * registers directly.
 *
 * After the MIT-licensed DRM driver (reference/mach64-drm).
 * SPDX-License-Identifier: MIT */
#include "m1hal.h"

int bm;
int room;
DWORD *out, *out_end;

typedef struct { DWORD to, from, command, zero; } DESCRIPTOR;
#define SLOTS       1024                /* 16 KB, the smallest table */
#define HOLD        (1u << 30)          /* every dword to the same address */
#define LAST        (1u << 31)
#define PACKETS     0x7FFE48            /* BM_ADDR in the registers' aperture */
#define MAX_PAGES   256
#define PAGE_DWORDS 1024

static volatile DESCRIPTOR *table;
static DWORD data, npages;              /* the first page, linear */
static DWORD page;                      /* being filled */
static DWORD *first;                    /* what the chip was not given yet */
static DWORD count, done;               /* descriptors given and finished */
static DWORD last_of[MAX_PAGES];        /* count after the page's last descriptor */

/* A locked access empties the write buffers, also those for write combining. */
#define write_out() __asm__ volatile("lock; addl $0, (%%esp)" : : : "memory", "cc")

static void take_page(DWORD n)
{
    page = n;
    out = first = (DWORD *)(data + n * 4096);
    out_end = out + PAGE_DWORDS;
}

/* sets both sides to an empty table; the engine must be idle */
static void restart(void)
{
    count = done = 0;
    for (DWORD i = 0; i < npages; i++)
        last_of[i] = 0;
    wr(R_SRC_CNTL, 0);
    wr(R_BM_GUI_TABLE_CMD, m1->bm_phys);
    m1->bm_tail = m1->bm_phys;
    take_page(0);
}

static BOOL active(void)
{
    return (rd(R_FIFO_STAT) & 0xFFFF) || (rd(R_GUI_STAT) & 1);
}

static void start_at(DWORD descriptor)
{
    wr(R_BM_GUI_TABLE_CMD, descriptor);
    wr(R_SRC_CNTL, SRC_BM_TO_REGS);
    wr(R_DST_HEIGHT_WIDTH, 0);
}

/* TRUE: the idle chip had not come to the end and goes on */
static BOOL resume(void)
{
    DWORD at = rd(R_BM_GUI_TABLE) & ~15u;
    if (at == m1->bm_tail || !m1->bm_tail)      /* 0: a mode set has lost the table */
        return FALSE;
    start_at(at);
    return TRUE;
}

/* brings done up to date; the chip shows the descriptor after the one it
 * works on */
static void look(void)
{
    BOOL works = active() || resume();
    DWORD at = ((rd(R_BM_GUI_TABLE) & ~15u) - m1->bm_phys) / 16 - (works ? 1 : 0);
    DWORD now = count - ((count - at) & (SLOTS - 1));
    if ((int)(now - done) > 0)
        done = now;
}

/* waits until at most n of the descriptors given are unfinished */
static void wait_for(DWORD upto)
{
    for (long n = 0; (int)(done - upto) < 0; n++) {
        look();
        if (n > 5000000) {
            engine_reset();
            return;
        }
    }
}

/* gives the chip what is in the page. look_after: reads over the bus whether
 * the chip still runs, which costs more than the rest; without it a chip
 * that had come to the end waits for the next submit(). */
static void give(BOOL look_after)
{
    volatile DESCRIPTOR *d;
    DWORD end = m1->bm_tail;

    if (!bm || out == first)
        return;
    if (count - done > SLOTS - 24)
        wait_for(count - SLOTS / 2);
    d = &table[count % SLOTS];
    d->to = PACKETS;
    d->from = m1->bm_phys + ((DWORD)first - m1->bm_lin);
    d->command = (DWORD)(out - first) * 4 | HOLD | LAST;
    d->zero = 0;
    write_out();                /* the packets, and texels the CPU has written */
    if (count)
        table[(count - 1) % SLOTS].command &= ~LAST;
    last_of[page] = ++count;
    first = out;
    m1->bm_tail = m1->bm_phys + count % SLOTS * 16;
    if (!m1->busy) {            /* seen idle, and at the end */
        m1->busy = 1;
        start_at(end);
    } else if (look_after && !(rd(R_GUI_STAT) & 1))
        resume();
}

void submit(void)
{
    give(TRUE);
}

/* for need(): the page is full, or in direct mode the FIFO */
void make_room(int n)
{
    if (bm) {
        give(!(page & 3));      /* in a long call for every fourth page */
        if (out + 2 * n > out_end) {
            DWORD next = (page + 1) % npages;
            wait_for(last_of[next]);
            if (out + 2 * n > out_end)          /* no reset on the way */
                take_page(next);
        }
        return;
    }
    for (long i = 0; (room = (int)(rd(R_GUI_STAT) >> 16 & 0x3FF)) < n; i++)
        if (i > 5000000) {
            engine_reset();
            room = 16;
            return;
        }
}

/* may a blit go in without a long wait? */
BOOL has_room(void)
{
    if (bm) {
        if (count - done > 256)
            look();
        return count - done <= 256;
    }
    if (room < 16)
        room = (int)(rd(R_GUI_STAT) >> 16 & 0x3FF);
    return room >= 16;
}

BOOL engine_busy(void)
{
    if (!m1->busy)
        return FALSE;
    if (active() || (bm && resume()))
        return TRUE;
    done = count;
    m1->busy = 0;
    return FALSE;
}

/* A lockup, not a long blit, takes this long: start the engine again. */
void engine_reset(void)
{
    DWORD g = rd(R_GEN_TEST_CNTL);
    if (bm)
        wr(R_BUS_CNTL, rd(R_BUS_CNTL) | BUS_MASTER_DIS);
    wr(R_GEN_TEST_CNTL, g & ~GUI_ENGINE_ENABLE);
    wr(R_GEN_TEST_CNTL, g | GUI_ENGINE_ENABLE);
    if (bm) {
        restart();
        wr(R_BUS_CNTL, (rd(R_BUS_CNTL) & ~BUS_MASTER_DIS) | BUS_EXT_REG_EN);
    }
    m1->reinit = 1;
    m1->busy = 0;
}

void engine_wait(void)
{
    submit();
    for (long n = 0; engine_busy(); n++)
        if (n > 5000000)
            engine_reset();
}

/* After a mode set: turns bus mastering on and tries it. */
void bm_start(void)
{
    static const DWORD try[2] = { 0x5AA53CC3, 0xA55AC33C };

    bm = 0;
    room = 0;
    m1->bm_tail = 0;
    npages = m1->bm_pages > 4 ? m1->bm_pages - 4 : 0;
    if (npages < 4)
        return;
    if (npages > MAX_PAGES)
        npages = MAX_PAGES;
    table = (volatile DESCRIPTOR *)m1->bm_lin;
    data = m1->bm_lin + 4 * 4096;
    wr(R_BUS_CNTL, (rd(R_BUS_CNTL) & ~BUS_MASTER_DIS) | BUS_EXT_REG_EN);
    restart();
    bm = 1;
    for (int i = 0; i < 2; i++) {
        long n;
        put(R_PAT_REG0, try[i]);
        submit();
        for (n = 0; n < 1000000 && engine_busy(); n++)
            ;
        if (n == 1000000 || rd(R_PAT_REG0) != try[i]) {
            engine_reset();
            bm = 0;
            m1->bm_tail = 0;
            m1->reinit = 0;
            wr(R_BUS_CNTL, rd(R_BUS_CNTL) | BUS_MASTER_DIS);
            return;
        }
    }
}
