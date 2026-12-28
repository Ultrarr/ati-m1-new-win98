/* Direct3D palette handles and their images in video memory.
 * Included by atim1d3d.c and the host test in ci/.
 * SPDX-License-Identifier: MIT */

/* The palettes of textures, by the runtime's handles, as the chip has them:
 * 16 bits a colour and no alpha. Games give each texture its own, and its
 * copy in system memory too, so there are as many as surface handles. Memory
 * that no program needs is never touched. */
#define PALETTES 8192
#define PALETTE_LISTS 1024
static struct { LPDDRAWI_DIRECTDRAW_LCL dd; DWORD pid, handle; WORD next, refs; } palettes[PALETTES];
static WORD palette_list[PALETTE_LISTS];        /* by the handle: the first, + 1; the others by next */
static WORD colours_of[PALETTES][256];
static BYTE slot_of[PALETTES];  /* where in the video memory its image is, + 1 */
static int npalettes;           /* the used ones are below */
static WORD free_palette;       /* unused entries below npalettes, linked by next, + 1 */
static int loaded;              /* the palette in the chip, + 1 */
static int slot_has[M1_MOST_PALETTES];       /* the palettes whose images are in the video memory, + 1 */

static void palette_gone(int n)
{
    if (slot_of[n])
        slot_has[slot_of[n] - 1] = 0;
    slot_of[n] = 0;
    if (loaded == n + 1)
        loaded = 0;
}

/* Only surface handles own references, never the driver's temporary copies. */
static void bind_palette(WORD *binding, WORD id)
{
    if (*binding)
        palettes[*binding - 1].refs--;
    *binding = id;
    if (id)
        palettes[id - 1].refs++;
}

static void drop_palettes(LPDDRAWI_DIRECTDRAW_LCL dd, DWORD pid)
{
    for (int i = 0; i < npalettes; i++)
        if (palettes[i].dd == dd && palettes[i].pid == pid) {
            palette_gone(i);
            palettes[i].dd = NULL;
            palettes[i].refs = 0;
        }
    while (npalettes && !palettes[npalettes - 1].dd)
        npalettes--;

    memset(palette_list, 0, sizeof palette_list);
    free_palette = 0;
    for (int i = 0; i < npalettes; i++) {
        WORD *first = palettes[i].dd ? &palette_list[palettes[i].handle % PALETTE_LISTS] : &free_palette;
        palettes[i].next = *first;
        *first = (WORD)(i + 1);
    }
}

/* DDRAW can send more handles over time than there are surfaces. Reuse
 * only detached palettes. A later UPDATEPALETTE may supply just one colour. */
static int palette(LPDDRAWI_DIRECTDRAW_LCL dd, DWORD pid, DWORD handle)
{
    static int victim;
    WORD *first = &palette_list[handle % PALETTE_LISTS];
    int n;
    for (n = *first - 1; n >= 0; n = palettes[n].next - 1)
        if (palettes[n].handle == handle && palettes[n].dd == dd && palettes[n].pid == pid)
            return n;
    if (free_palette) {
        n = free_palette - 1;
        free_palette = palettes[n].next;
    } else if (npalettes < PALETTES)
        n = npalettes++;
    else {
        int start = victim;
        while (palettes[victim].refs) {
            victim = (victim + 1) % PALETTES;
            if (victim == start)
                return -1;
        }
        n = victim;
        victim = (victim + 1) % PALETTES;
        WORD *link = &palette_list[palettes[n].handle % PALETTE_LISTS];
        while (*link != n + 1)
            link = &palettes[*link - 1].next;
        *link = palettes[n].next;
        palette_gone(n);
        invalidate_wide(n);
    }
    palettes[n].dd = dd;
    palettes[n].pid = pid;
    palettes[n].handle = handle;
    palettes[n].next = *first;
    *first = (WORD)(n + 1);
    memset(colours_of[n], 0, sizeof colours_of[n]);
    return n;
}

/* With all entries bound, the one we are replacing may be the only choice. */
static int set_palette(WORD *binding, LPDDRAWI_DIRECTDRAW_LCL dd, DWORD pid, DWORD handle)
{
    WORD old = *binding;
    bind_palette(binding, 0);
    if (handle) {
        int n = palette(dd, pid, handle);
        if (n < 0) {
            bind_palette(binding, old);
            return 0;
        }
        bind_palette(binding, (WORD)(n + 1));
    }
    return 1;
}
