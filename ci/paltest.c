/* The driver's palette table without Windows or a video card.
 * SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void *LPDDRAWI_DIRECTDRAW_LCL;
typedef uint32_t DWORD;
typedef uint16_t WORD;
typedef uint8_t BYTE;
#define M1_MOST_PALETTES 254

static int invalidated = -1;
static void invalidate_wide(int n) { invalidated = n; }
#include "../driver/hal/m1pal.h"

static int a, b;

static void owners(void)
{
    int x = palette(&a, 1, 1), y = palette(&b, 1, 1), z = palette(&b, 2, 1);
    assert(x != y && y != z && x != z);
    slot_of[y] = 2;
    slot_has[1] = loaded = y + 1;
    colours_of[y][9] = 123;
    drop_palettes(&b, 1);
    assert(!loaded && !slot_has[1] && !slot_of[y]);
    assert(palette(&b, 2, 1) == z && palette(&a, 1, 1) == x);
    assert(palette(&a, 1, 1 + PALETTE_LISTS) == y);
    assert(!colours_of[y][9]);
    drop_palettes(&b, 2);
    drop_palettes(&a, 1);
    assert(!npalettes && !free_palette);
}

static void full(void)
{
    static WORD surface[PALETTES];
    for (int i = 0; i < PALETTES; i++)
        assert(set_palette(&surface[i], &a, 1, i + 1));
    colours_of[0][9] = 123;
    assert(palette(&b, 1, 1) == -1);
    assert(set_palette(&surface[1], &a, 1, 1));
    assert(palettes[0].refs == 2);
    /* Both initial surfaces share palette 0. Recycle the detached one
     * at the end of a hash chain, into that same chain. */
    colours_of[1][9] = 456;
    slot_of[1] = 3;
    slot_has[2] = loaded = 2;
    assert(palette(&b, 1, 2) == 1);
    assert(invalidated == 1 && !loaded && !slot_has[2] && !slot_of[1]);
    assert(!colours_of[1][9] && colours_of[0][9] == 123);
    for (int i = 0; i < PALETTES; i++)
        if (i != 1)
            assert(palette(&a, 1, i + 1) == i);
    assert(set_palette(&surface[0], &b, 1, 2));
    assert(palettes[0].refs == 1 && palette(&a, 1, 1) == 0);
    /* Change the palette of a live surface with no room for another. */
    assert(set_palette(&surface[1], &a, 1, PALETTES + 1));
    assert(surface[1] == 1 && !colours_of[0][9]);
    assert(set_palette(&surface[1], &a, 1, 0));
    assert(!surface[1] && !palettes[0].refs);
    drop_palettes(&a, 1);
    drop_palettes(&b, 1);
    assert(!npalettes && !free_palette);
}

int main(void)
{
    owners();
    full();
    puts("paltest: PASS");
    return 0;
}
