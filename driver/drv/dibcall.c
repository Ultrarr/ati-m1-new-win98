/*****************************************************************************

Copyright (c) 2022  Michal Necasek
              2023  Jaroslav Hensl

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.

*****************************************************************************/

/* The few drawing functions that are not passed straight to the DIB engine
 * (reference/vmdisp9x/dibthunk.asm does that), and the wait for the
 * drawing engine before the DIB engine touches the screen. */

#include "winhack.h"
#include <gdidefs.h>
#include <dibeng.h>
#include <minivdd.h>

#include "minidrv.h"
#include "m1drv.h"

#pragma code_seg( _TEXT )

/* Whoever starts the engine says so in m1->busy. */
void FAR WaitEngine( void )
{
    BYTE FAR *regs;
    long    n;
    DWORD   at;

    if( !m1->busy )
        return;
    regs = (BYTE FAR *)MAKELP( (WORD)m1->regs_sel, (WORD)m1->regs_lin & 0xFFF );
    for( n = 0; n < 2000000l; n++ )
        if( !*(volatile WORD FAR *)(regs + R_FIFO_STAT) && !(*(volatile BYTE FAR *)(regs + R_GUI_STAT) & 1) ) {
            /* stopped too early? See hal/atim1bm.c. */
            if( !m1->bm_tail )
                break;
            at = *(volatile DWORD FAR *)(regs + R_BM_GUI_TABLE) & ~15ul;
            if( at == m1->bm_tail )
                break;
            Write32( regs + R_BM_GUI_TABLE_CMD, at );
            Write32( regs + R_SRC_CNTL, SRC_BM_TO_REGS );
            Write32( regs + R_DST_HEIGHT_WIDTH, 0 );
        }
    m1->busy = 0;
}

VOID WINAPI __loadds BeginAccess( LPPDEVICE dev, WORD left, WORD top, WORD right, WORD bottom, WORD flags )
{
    WaitEngine();
    if( dev == lpDriverPDevice )        /* no pointer to take off a bitmap */
        DIB_BeginAccess( dev, left, top, right, bottom, flags );
}

VOID WINAPI __loadds EndAccess( LPPDEVICE dev, WORD flags )
{
    if( dev == lpDriverPDevice )
        DIB_EndAccess( dev, flags );
}

DWORD WINAPI __loadds ExtTextOut( LPDIBENGINE lpDestDev, WORD wDestXOrg, WORD wDestYOrg, LPRECT lpClipRect,
                                  LPSTR lpString, int wCount, LPFONTINFO lpFontInfo, LPDRAWMODE lpDrawMode,
                                  LPTEXTXFORM lpTextXForm, LPSHORT lpCharWidths, LPRECT lpOpaqueRect, WORD wOptions )
{
    WaitEngine();                       /* for a bitmap in video memory */
    return( DIB_ExtTextOut( lpDestDev, wDestXOrg, wDestYOrg, lpClipRect, lpString, wCount, lpFontInfo,
                            lpDrawMode, lpTextXForm, lpCharWidths, lpOpaqueRect, wOptions ) );
}
