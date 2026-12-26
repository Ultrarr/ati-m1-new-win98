/* GDI by the drawing engine: BitBlt's fills with a plain or a two-coloured
 * brush and copies of the screen onto itself, Output's lines one pixel wide,
 * rectangles and scan lines, all with any raster operation. Everything else goes to the DIB engine, which draws with the CPU.
 *
 * The 32-bit half (hal/) uses the same engine. Whoever draws and does not
 * own it (m1->owner) waits until it is idle and sets the registers it relies
 * on; Windows makes all these calls under one lock, so they never overlap.
 *
 * Registers from the headers of the MIT-licensed DRM and X.org drivers.
 * SPDX-License-Identifier: MIT */

#include "winhack.h"
#include <gdidefs.h>
#include <dibeng.h>

#include "minidrv.h"
#include "m1drv.h"

#define BRUSH_BITS  78                  /* DIB_Brush8, 16 and 32: the pixels */
#define SC_ALL_X    (4095ul << 16)       /* both are signed: the largest */
#define SC_ALL_Y    (16383ul << 16)
#define TRANSPARENT_BK 1                /* DRAWMODE.bkMode */

#define SRC_COLOR   0x00000100ul        /* DP_SRC: the foreground colour */
#define SRC_SCREEN  0x00000300ul
#define SRC_PATTERN 0x00010100ul        /* PAT_REG0/1 choose between two colours */

BOOL bSoftCursor = FALSE;               /* the DIB engine draws the pointer */

/* the operation under way */
static DWORD    op_src;                 /* DP_SRC */
static DWORD    op_colour[2], op_pat[2];    /* the second colour where a bit is set */

/* what the registers hold while the engine is ours */
static DWORD    now_mix, now_src, now_color;
static WORD     now_dir;
static WORD     fifo;                   /* free entries, at least */
static BYTE FAR *regs;

/* DP_MIX by the result for (source, destination) = 11, 10, 01, 00 */
static const BYTE mixes[16] = { 1, 15, 14, 4, 13, 0, 5, 8, 12, 6, 3, 9, 7, 10, 11, 2 };

#pragma code_seg( _TEXT )

extern void Write32( BYTE FAR *reg, DWORD v );
#pragma aux Write32 =   \
    ".386"              \
    "shl    ecx, 16"    \
    "mov    cx, ax"     \
    "mov    es:[bx], ecx" \
    parm [es bx] [cx ax] modify exact [cx];

#define WR( r, v ) Write32( regs + (r), v )

/* The engine takes n more registers. FALSE: it hangs. */
static BOOL Room( WORD n )
{
    long    i;

    for( i = 0; fifo < n; i++ ) {
        if( i > 2000000l )
            return( FALSE );
        fifo = *(volatile WORD FAR *)(regs + R_GUI_STAT + 2) & 0x3FF;
    }
    fifo -= n;
    return( TRUE );
}

/* From the 32-bit half, or after a mode set */
static BOOL TakeEngine( void )
{
    DWORD   w = wBpp == 8 ? 2 : wBpp == 16 ? 4 : 6;
    BYTE    i;
    static const WORD zero[] = { R_SCALE_3D_CNTL, R_Z_CNTL, R_ALPHA_TST_CNTL, R_TEX_CNTL, R_CLR_CMP_CNTL };

    WaitEngine();
    regs = (BYTE FAR *)MAKELP( (WORD)m1->regs_sel, (WORD)m1->regs_lin & 0xFFF );
    *(regs + R_GEN_TEST_CNTL + 1) |= (BYTE)(GUI_ENGINE_ENABLE >> 8);
    fifo = 0;
    if( !Room( 16 ) )
        return( FALSE );
    WR( R_SRC_CNTL, 0 );                /* no bus master */
    WR( R_CONTEXT_MASK, 0xFFFFFFFFul );
    for( i = 0; i < sizeof( zero ) / sizeof( zero[0] ); i++ )
        WR( zero[i], 0 );
    WR( R_DP_WRITE_MASK, 0xFFFFFFFFul );
    WR( R_SC_LEFT_RIGHT, SC_ALL_X );
    WR( R_SC_TOP_BOTTOM, SC_ALL_Y );
    WR( R_DP_PIX_WIDTH, 1ul << 24 | w << 16 | w << 8 | w );
    WR( R_DST_OFF_PITCH, (DWORD)(wScreenPitch / 8) << 22 );
    WR( R_SRC_OFF_PITCH, (DWORD)(wScreenPitch / 8) << 22 );
    WR( R_PAT_CNTL, PAT_MONO_8x8 );
    now_mix = now_src = 0xFFFFFFFFul;
    now_dir = 0xFFFF;
    m1->owner = OWNER_GDI;
    return( TRUE );
}

/* The two colours and the mask of an 8 x 8 brush. FALSE: more colours. */
static BOOL TwoColours( BYTE FAR *px )
{
    WORD    y, x, bytes = wBpp / 8, have = 1;
    DWORD   v;
    BYTE    bits;

    op_colour[0] = op_colour[1] = 0;
    for( y = 0; y < 8; y++ ) {
        bits = 0;
        for( x = 0; x < 8; x++, px += bytes ) {
            v = bytes == 1 ? *px : bytes == 2 ? *(WORD FAR *)px : *(DWORD FAR *)px;
            if( !(x | y) )
                op_colour[0] = v;
            else if( v != op_colour[0] ) {
                if( have == 1 ) {
                    op_colour[1] = v;
                    have = 2;
                } else if( v != op_colour[1] )
                    return( FALSE );
                bits |= 1 << x;
            }
        }
        ((BYTE *)op_pat)[y] = bits;
    }
    return( TRUE );
}

static void PlainColour( DWORD v )
{
    op_src = SRC_COLOR;
    op_colour[0] = wBpp == 8 ? v & 0xFF : wBpp == 16 ? v & 0xFFFF : v;
}

/* The next operation is with this brush. FALSE: not by the engine. */
static BOOL TakeBrush( BYTE FAR *lpBrush, LPDRAWMODE lpMode )
{
    WORD    style = *(WORD FAR *)(lpBrush + 2);

    if( lpBrush[1] != (BYTE)wBpp || style == BS_HOLLOW ||
        (style == BS_HATCHED && lpMode && lpMode->bkMode == TRANSPARENT_BK) )
        return( FALSE );
    if( lpBrush[0] & COLORSOLID ) {
        PlainColour( *(DWORD FAR *)(lpBrush + BRUSH_BITS) );
        return( TRUE );
    }
    op_src = SRC_PATTERN;
    return( TwoColours( lpBrush + BRUSH_BITS ) );
}

/* May the engine draw on this device now? */
static BOOL OnScreen( LPDIBENGINE lpDev )
{
    return( lpDev == lpDriverPDevice && wEnabled && !(lpDev->deFlags & BUSY) &&
            (m1->owner == OWNER_GDI || TakeEngine()) );
}

static void Begin( void )
{
    if( bSoftCursor ) {
        WaitEngine();
        DIB_BeginAccess( lpDriverPDevice, 0, 0, wScreenX, wScreenY, CURSOREXCLUDE );
    }
}

static void End( void )
{
    if( bSoftCursor ) {
        WaitEngine();
        DIB_EndAccess( lpDriverPDevice, CURSOREXCLUDE );
    }
}

static void Direction( WORD dir )
{
    if( dir != now_dir )
        WR( R_DST_CNTL, now_dir = dir );
}

/* the registers for op_*, by the index into mixes[]; 7 at most */
static void Prepare( WORD index )
{
    DWORD   mix = (DWORD)mixes[index] << 16 | mixes[index];

    m1->busy = 1;
    if( mix != now_mix )
        WR( R_DP_MIX, now_mix = mix );
    if( op_src != now_src ) {
        WR( R_DP_SRC, now_src = op_src );
        now_color = ~op_colour[0];
    }
    if( op_src == SRC_PATTERN ) {
        WR( R_PAT_REG0, op_pat[0] );
        WR( R_PAT_REG1, op_pat[1] );
        WR( R_DP_BKGD_CLR, op_colour[0] );
        WR( R_DP_FRGD_CLR, now_color = op_colour[1] );
    } else if( op_src == SRC_COLOR && op_colour[0] != now_color )
        WR( R_DP_FRGD_CLR, now_color = op_colour[0] );
}

BOOL WINAPI __loadds BitBlt( LPDIBENGINE lpDst, int dx, int dy, LPDIBENGINE lpSrc, int sx, int sy,
                             WORD w, WORD h, DWORD dwRop, BYTE FAR *lpBrush, LPDRAWMODE lpMode )
{
    BYTE    rop = (BYTE)(dwRop >> 16);
    WORD    dir = DST_FORWARD, index;

    if( dx < 0 || dy < 0 || (int)w <= 0 || (int)h <= 0 || w > wScreenX - dx || h > wScreenY - dy ||
        !OnScreen( lpDst ) )
        goto engine;

    if( rop >> 4 == (rop & 15) ) {                  /* no brush */
        index = rop & 15;
        op_src = SRC_COLOR;
        op_colour[0] = now_color;
        if( (rop >> 2 & 3) != (rop & 3) ) {
            if( lpSrc != lpDst || sx < 0 || sy < 0 || w > wScreenX - sx || h > wScreenY - sy )
                goto engine;
            op_src = SRC_SCREEN;
            /* overlapping: from the end that is not overwritten first */
            if( dy > sy || (dy == sy && dx > sx) ) {
                dir = DST_LAST_PEL;
                dx += w - 1;
                sx += w - 1;
                dy += h - 1;
                sy += h - 1;
            }
        }
    } else if( !((rop >> 2 ^ rop) & 0x33) ) {       /* no source */
        index = (rop >> 4 & 12) | (rop >> 2 & 3);
        if( !lpBrush || !TakeBrush( lpBrush, lpMode ) )
            goto engine;
    } else
        goto engine;

    Begin();
    if( !Room( 12 ) )
        return( FALSE );
    Prepare( index );
    Direction( dir );
    if( op_src == SRC_SCREEN ) {
        WR( R_SRC_Y_X, (DWORD)(WORD)sx << 16 | (WORD)sy );
        WR( R_SRC_HEIGHT1_WIDTH1, (DWORD)w << 16 | h );
    }
    WR( R_DST_Y_X, (DWORD)(WORD)dx << 16 | (WORD)dy );
    WR( R_DST_HEIGHT_WIDTH, (DWORD)w << 16 | h );   /* starts it */
    End();
    return( TRUE );

engine:
    return( DIB_BitBlt( lpDst, dx, dy, lpSrc, sx, sy, w, h, dwRop, lpBrush, lpMode ) );
}

typedef struct { int x, y; } PIXEL;     /* gdidefs.h has other names in POINT */

#define COPY        12                  /* the index of R2_COPYPEN */

static RECT clip;                       /* of the figure, on the screen */

/* a rectangle of the figure, after Prepare */
static void Box( int l, int t, int r, int b )
{
    if( l < clip.left )
        l = clip.left;
    if( t < clip.top )
        t = clip.top;
    if( r > clip.right )
        r = clip.right;
    if( b > clip.bottom )
        b = clip.bottom;
    if( l >= r || t >= b || !Room( 3 ) )
        return;
    Direction( DST_FORWARD );
    WR( R_DST_Y_X, (DWORD)(WORD)l << 16 | (WORD)t );
    WR( R_DST_HEIGHT_WIDTH, (DWORD)(r - l) << 16 | (WORD)(b - t) );
}

/* A line without its last point. Half way between two pixels GDI takes the
 * upper one, on a steep line the one on the side of the upper end. */
static void Line( int x0, int y0, int x1, int y1 )
{
    int     dx = x1 - x0, dy = y1 - y0, major, minor;
    WORD    dir = DST_LAST_PEL;
    long    err;

    if( !dy ) {
        if( dx > 0 )
            Box( x0, y0, x1, y0 + 1 );
        else
            Box( x1 + 1, y0, x0 + 1, y0 + 1 );
        return;
    }
    if( !dx ) {
        if( dy > 0 )
            Box( x0, y0, x0 + 1, y1 );
        else
            Box( x0, y1 + 1, x0 + 1, y0 + 1 );
        return;
    }
    if( dx > 0 )
        dir |= DST_X_DIR;
    else
        dx = -dx;
    if( dy > 0 )
        dir |= DST_Y_DIR;
    else
        dy = -dy;
    if( dx >= dy ) {
        major = dx;
        minor = dy;
    } else {
        dir |= DST_Y_MAJOR;
        major = dy;
        minor = dx;
    }
    if( !Room( 6 ) )
        return;
    Direction( dir );
    err = 2l * minor - major;
    WR( R_DST_Y_X, (DWORD)(WORD)x0 << 16 | (WORD)y0 );
    WR( R_DST_BRES_ERR, dir & DST_Y_DIR ? err - 1 : err );
    WR( R_DST_BRES_INC, 2l * minor );
    WR( R_DST_BRES_DEC, 2l * (minor - major) );
    WR( R_DST_BRES_LNTH, (DWORD)major );
}

#define FAR_OFF     2048                /* the engine's coordinates go to 4095 */

/* TRUE: drawn */
static BOOL Figure( LPDIBENGINE lpDev, WORD style, int n, PIXEL FAR *p, DIB_Pen FAR *pen, BYTE FAR *lpBrush,
                    LPDRAWMODE lpMode, LPRECT lpClip )
{
    WORD    index = (lpMode->Rop2 - 1) & 15;
    BOOL    outline = pen && pen->dpPenStyle != LS_NOLINE, slanted = FALSE;
    int     i, l, t, r, b;
    DWORD   in, v;

    if( style != OS_POLYLINE && style != OS_RECTANGLE && style != OS_SCANLINES )
        return( FALSE );
    if( style != OS_SCANLINES && outline && pen->dpPenStyle != LS_SOLID )
        return( FALSE );
    if( style == OS_POLYLINE && !outline )
        return( FALSE );
    for( i = 0; i < n; i++ ) {
        if( p[i].x < -FAR_OFF || p[i].x > FAR_OFF || p[i].y < -FAR_OFF || p[i].y > FAR_OFF )
            return( FALSE );
        if( style == OS_POLYLINE && i && p[i].x != p[i - 1].x && p[i].y != p[i - 1].y )
            slanted = TRUE;
    }
    if( !OnScreen( lpDev ) )
        return( FALSE );

    clip.left = clip.top = 0;
    clip.right = wScreenX;
    clip.bottom = wScreenY;
    if( lpClip ) {
        if( lpClip->left > 0 )
            clip.left = lpClip->left;
        if( lpClip->top > 0 )
            clip.top = lpClip->top;
        if( lpClip->right < clip.right )
            clip.right = lpClip->right;
        if( lpClip->bottom < clip.bottom )
            clip.bottom = lpClip->bottom;
        if( clip.left >= clip.right || clip.top >= clip.bottom )
            return( TRUE );
    }

    if( style == OS_POLYLINE ) {
        PlainColour( pen->dpPenColor );
        Begin();
        if( !Room( 10 ) )
            return( FALSE );
        if( slanted ) {
            WR( R_SC_LEFT_RIGHT, (DWORD)(clip.right - 1) << 16 | (WORD)clip.left );
            WR( R_SC_TOP_BOTTOM, (DWORD)(clip.bottom - 1) << 16 | (WORD)clip.top );
        }
        Prepare( index );
        for( i = 1; i < n; i++ )
            Line( p[i - 1].x, p[i - 1].y, p[i].x, p[i].y );
        if( slanted && Room( 2 ) ) {
            WR( R_SC_LEFT_RIGHT, SC_ALL_X );
            WR( R_SC_TOP_BOTTOM, SC_ALL_Y );
        }
        End();
        return( TRUE );
    }

    if( lpBrush && *(WORD FAR *)(lpBrush + 2) == BS_HOLLOW )
        lpBrush = NULL;
    if( lpBrush && !TakeBrush( lpBrush, lpMode ) )
        return( FALSE );
    if( style == OS_SCANLINES ) {       /* the first point has y, the others a start and an end */
        if( !lpBrush )
            return( FALSE );
        Begin();
        if( !Room( 8 ) )
            return( FALSE );
        Prepare( index );
        for( i = 1; i < n; i++ )
            Box( p[i].x, p[0].y, p[i].y, p[0].y + 1 );
        End();
        return( TRUE );
    }

    if( n < 2 )
        return( FALSE );
    l = p[0].x;
    t = p[0].y;
    r = p[1].x;
    b = p[1].y;
    if( l >= r || t >= b )
        return( FALSE );
    if( !outline ) {                    /* without a pen GDI's rectangle is smaller */
        r--;
        b--;
        if( !lpBrush )
            return( TRUE );
    }
    Begin();
    if( !Room( 16 ) )
        return( FALSE );
    if( outline && lpBrush && index == COPY && (DWORD)(r - l) * (b - t) <= 8192 ) {
        /* a small one is quicker as two boxes, the inner one on top */
        v = op_colour[0];
        in = op_src;
        PlainColour( pen->dpPenColor );
        Prepare( COPY );
        Box( l, t, r, b );
        op_src = in;
        op_colour[0] = v;
        Prepare( COPY );
        Box( l + 1, t + 1, r - 1, b - 1 );
        End();
        return( TRUE );
    }
    if( lpBrush ) {
        Prepare( index );
        if( outline )
            Box( l + 1, t + 1, r - 1, b - 1 );
        else
            Box( l, t, r, b );
    }
    if( outline ) {
        PlainColour( pen->dpPenColor );
        Prepare( index );
        Box( l, t, r, t + 1 );
        if( b - t > 1 )
            Box( l, b - 1, r, b );
        Box( l, t + 1, l + 1, b - 1 );
        if( r - l > 1 )
            Box( r - 1, t + 1, r, b - 1 );
    }
    End();
    return( TRUE );
}

WORD WINAPI __loadds Output( LPDIBENGINE lpDev, WORD style, WORD n, LPPOINT lpPoints, LPPPEN lpPen,
                             LPPBRUSH lpBrush, LPDRAWMODE lpMode, LPRECT lpClip )
{
    if( lpDev == lpDriverPDevice && lpPoints && lpMode &&
        Figure( lpDev, style, (int)n, (PIXEL FAR *)lpPoints, lpPen, lpBrush, lpMode, lpClip ) )
        return( 1 );
    return( DIB_Output( lpDev, style, n, lpPoints, lpPen, lpBrush, lpMode, lpClip ) );
}
