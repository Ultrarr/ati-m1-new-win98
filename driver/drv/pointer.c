/* The mouse pointer. A black and white one of up to 64 x 64 pixels is shown
 * by the chip, over the picture and without drawing in it. The DIB engine
 * draws the others, and all in modes that show each line twice.
 *
 * "HwCursor=0" in [display] of SYSTEM.INI leaves all to the DIB engine.
 *
 * Registers from the headers of the MIT-licensed DRM and X.org drivers.
 * SPDX-License-Identifier: MIT */

#include "winhack.h"
#include <gdidefs.h>
#include <dibeng.h>
#include <string.h>

#include "minidrv.h"
#include "cursor.h"
#include "m1drv.h"

#define SIZE        64
#define ROW         16                  /* bytes, 2 bits a pixel */

BOOL bSoftCursor = FALSE;               /* the DIB engine draws the pointer */

static BOOL bHardCursor = FALSE;        /* the chip shows image[] */
static WORD wAllowed = 0xFFFF;          /* SYSTEM.INI; FFFF: not read yet */
static int  posX, posY, hotX, hotY;
static BYTE image[SIZE * ROW];

/* Four bits, the leftmost pixel in the highest, as the low bits of four
 * pixels, the leftmost in the lowest */
static const BYTE spread[16] = {
    0x00, 0x40, 0x10, 0x50, 0x04, 0x44, 0x14, 0x54, 0x01, 0x41, 0x11, 0x51, 0x05, 0x45, 0x15, 0x55
};

#pragma code_seg( _TEXT )

static BYTE FAR *Regs( void )
{
    return( (BYTE FAR *)MAKELP( (WORD)m1->regs_sel, (WORD)m1->regs_lin & 0xFFF ) );
}

static void Switch( BOOL bOn )
{
    BYTE FAR *test = Regs() + R_GEN_TEST_CNTL;

    if( bOn )
        *test |= HWCURSOR_ENABLE;
    else
        *test &= ~HWCURSOR_ENABLE;
}

/* Beyond the left or upper edge the image starts further inside. */
static void Place( void )
{
    BYTE FAR *regs = Regs();
    int     x = posX - hotX, y = posY - hotY, cutX = 0, cutY = 0;

    if( x < 0 ) {
        cutX = x < -(SIZE - 1) ? SIZE - 1 : -x;
        x = 0;
    }
    if( y < 0 ) {
        cutY = y < -(SIZE - 1) ? SIZE - 1 : -y;
        y = 0;
    }
    Write32( regs + R_CUR_OFFSET, (m1->vram + cutY * ROW) / 8 );
    Write32( regs + R_CUR_HORZ_VERT_OFF, (DWORD)cutY << 16 | (WORD)cutX );
    Write32( regs + R_CUR_HORZ_VERT_POSN, (DWORD)y << 16 | (WORD)x );
}

/* Also after a mode set, which may lose the image and the registers */
void ShowPointer( void )
{
    BYTE FAR *regs = Regs();

    if( !bHardCursor )
        return;
    if( *(regs + R_CRTC_GEN_CNTL) & CRTC_DBL_SCAN ) {
        Switch( FALSE );
        return;
    }
    WaitEngine();
    _fmemcpy( MAKELP( (WORD)m1->cur_sel, 0 ), image, sizeof( image ) );
    Write32( regs + R_CUR_CLR0, 0 );
    Write32( regs + R_CUR_CLR1, 0xFFFFFFFFul );
    Place();
    Switch( TRUE );
}

void HidePointer( void )
{
    Switch( FALSE );
}

/* The image in the chip's form; FALSE: not one for it */
static BOOL TakeShape( CURSORSHAPE FAR *p )
{
    BYTE FAR *and, FAR *xor;
    BYTE    *to = image, a, x;
    int     i, k;

    if( wAllowed == 0xFFFF )
        wAllowed = GetPrivateProfileInt( "display", "HwCursor", 1, "system.ini" ) != 0;
    if( !wAllowed || !m1->cur_sel || p->Planes * p->BitsPixel != 1 || p->cx > SIZE || p->cy > SIZE ||
        p->cx <= 0 || p->cy <= 0 || p->cbWidth < (p->cx + 7) / 8 || *(Regs() + R_CRTC_GEN_CNTL) & CRTC_DBL_SCAN )
        return( FALSE );
    and = (BYTE FAR *)(p + 1);
    xor = and + p->cbWidth * p->cy;
    for( i = 0; i < SIZE; i++ ) {
        for( k = 0; k < SIZE / 8; k++ ) {
            a = 0xFF;                   /* outside: the screen */
            x = 0;
            if( i < p->cy && k * 8 < p->cx ) {
                a = and[k];
                x = xor[k];
                if( p->cx - k * 8 < 8 ) {
                    a |= 0xFF >> (p->cx - k * 8);
                    x &= ~(0xFF >> (p->cx - k * 8));
                }
            }
            /* 0 black, 1 white, 2 the screen, 3 the screen inverted */
            *to++ = spread[a >> 4] << 1 | spread[x >> 4];
            *to++ = spread[a & 15] << 1 | spread[x & 15];
        }
        if( i < p->cy ) {
            and += p->cbWidth;
            xor += p->cbWidth;
        }
    }
    hotX = p->xHotSpot;
    hotY = p->yHotSpot;
    return( TRUE );
}

WORD WINAPI __loadds SetCursor_driver( CURSORSHAPE __far *lpCursor )
{
    BOOL    bHard;

    if( !wEnabled )
        return( 0 );
    bHardCursor = FALSE;                /* MoveCursor comes with interrupts */
    bHard = lpCursor && TakeShape( lpCursor );
    if( bSoftCursor && (bHard || !lpCursor) )
        DIB_SetCursorExt( NULL, lpDriverPDevice );
    bSoftCursor = lpCursor && !bHard;
    bHardCursor = bHard;
    if( bHard )
        ShowPointer();
    else
        Switch( FALSE );
    if( bSoftCursor ) {
        DIB_SetCursorExt( lpCursor, lpDriverPDevice );
        DIB_MoveCursorExt( posX, posY, lpDriverPDevice );
    }
    return( 1 );
}

void WINAPI __loadds MoveCursor( int absX, int absY )
{
    posX = absX;
    posY = absY;
    if( !wEnabled )
        return;
    if( bHardCursor )
        Place();
    else if( bSoftCursor )
        DIB_MoveCursorExt( absX, absY, lpDriverPDevice );
}

/* Exported as DISPLAY.104 */
void WINAPI __loadds CheckCursor( void )
{
    if( wEnabled && bSoftCursor )
        DIB_CheckCursorExt( lpDriverPDevice );
}
