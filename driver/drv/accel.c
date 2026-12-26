/* GDI by the drawing engine: BitBlt's fills with a plain or a two-coloured
 * brush and copies inside the video memory, Output's lines one pixel wide,
 * rectangles and scan lines, all with any raster operation, and ExtTextOut's
 * text. Everything else goes to the DIB engine, which draws with the CPU.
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

/* DIB_Brush8, 16 and 32. Microsoft's DIB engine differs from its header: it
 * sets one more flag, calls 5-6-5 brushes 20 bits deep, and leaves the pixels
 * of one from a monochrome bitmap out. */
#define BRUSH_BITS  78                  /* the pixels */
#define BRUSH_MONO  14                  /* 8 lines of a dword */
#define MS_BRUSH    0x80
#define MS_565      20
#define DeepAs( b ) ((b)[1] == (BYTE)wBpp || ((b)[1] == MS_565 && wBpp == 16))
#define SC_ALL_X    (4095ul << 16)       /* both are signed: the largest */
#define SC_ALL_Y    (16383ul << 16)
#define TRANSPARENT_BK 1                /* DRAWMODE.bkMode */

#define COPY        12                  /* the index of R2_COPYPEN and PATCOPY */

/* where the pixels come from: PAT_REG0/1 choose between two colours */
#define SRC_COLOR   0
#define SRC_PATTERN 1
#define SRC_SCREEN  2
#define SRC_TEXT    3                   /* one bit a pixel from HOST_DATA */
static const DWORD dp_src[4] = { 0x00000100ul, 0x00010100ul, 0x00000300ul, 0x00020100ul };

/* the operation under way */
static WORD     op_src;
static DWORD    op_colour[2], op_pat[2];    /* the second colour where a bit is set */

/* what is drawn on: the screen or a bitmap in video memory */
static int      to_w, to_h;
static BOOL     to_screen;
static DWORD    screen_place, to_place, from_place;     /* DST_OFF_PITCH, SRC_OFF_PITCH */

/* what the registers hold while the engine is ours */
static WORD     now_index, now_src;     /* of mixes[] and dp_src[] */
static DWORD    now_color, now_bk, now_pat[2];
static BOOL     pat_known;              /* now_bk and now_pat are what they hold */
static DWORD    now_to, now_from;
static WORD     now_dir;
static WORD     filling;                /* they are set for fills of the screen */
#define PLAIN       1
#define PATTERN     2
static WORD     fifo;                   /* free entries, at least */
static BYTE FAR *regs;

/* DP_MIX by the result for (source, destination) = 11, 10, 01, 00 */
static const BYTE mixes[16] = { 1, 15, 14, 4, 13, 0, 5, 8, 12, 6, 3, 9, 7, 10, 11, 2 };
#define TEXT        16                  /* the index of: the colour where a bit is set, elsewhere nothing */
#define TEXT_MIX    0x00070003ul

#pragma code_seg( _TEXT )

#define WR( r, v ) (fifo--, Write32( regs + (r), v ))

/* The engine takes n more registers. FALSE: it hangs. Asking takes a read
 * over the bus, so what is not used counts for the next one. */
static BOOL Room( WORD n )
{
    long    i;

    for( i = 0; fifo < n; i++ ) {
        if( i > 2000000l )
            return( FALSE );
        fifo = *(volatile WORD FAR *)(regs + R_GUI_STAT + 2) & 0x3FF;
    }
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
    WR( R_DP_PIX_WIDTH, w << 8 | w );   /* one bit a pixel from HOST_DATA; the high bit is on the left */
    WR( R_HOST_CNTL, HOST_BYTE_ALIGN );
    screen_place = (DWORD)(wScreenPitch / 8) << 22;
    WR( R_DST_OFF_PITCH, now_to = screen_place );
    WR( R_SRC_OFF_PITCH, now_from = screen_place );
    WR( R_PAT_CNTL, PAT_MONO_8x8 );
    now_index = now_src = 0xFFFF;
    pat_known = FALSE;
    now_dir = 0xFFFF;
    filling = FALSE;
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
                bits |= 0x80 >> x;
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

/* A brush from a monochrome bitmap: the text colour where a bit is clear, the
 * background colour where it is set, from the left. */
static BOOL Mono( BYTE FAR *line, LPDRAWMODE lpMode )
{
    BYTE    *to = (BYTE *)op_pat;

    if( !lpMode )
        return( FALSE );
    to[0] = line[0];                    /* quicker than a loop */
    to[1] = line[4];
    to[2] = line[8];
    to[3] = line[12];
    to[4] = line[16];
    to[5] = line[20];
    to[6] = line[24];
    to[7] = line[28];
    PlainColour( lpMode->TextColor );
    op_colour[1] = lpMode->bkColor;
    if( wBpp < 32 )
        op_colour[1] &= wBpp == 8 ? 0xFFul : 0xFFFFul;
    op_src = SRC_PATTERN;
    return( TRUE );
}

/* Is it what Mono made of the brush before? */
static BOOL SamePattern( BYTE FAR *lpBrush, LPDRAWMODE lpMode )
{
    BYTE        *was = (BYTE *)now_pat;
    BYTE FAR    *line = lpBrush + BRUSH_MONO;

    if( (lpBrush[0] & (MS_BRUSH | PATTERNMONO | COLORSOLID)) != (MS_BRUSH | PATTERNMONO) || !lpMode ||
        lpMode->bkMode == TRANSPARENT_BK || wBpp != 16 )
        return( FALSE );
    return( line[0] == was[0] && line[4] == was[1] && line[8] == was[2] && line[12] == was[3] &&
            line[16] == was[4] && line[20] == was[5] && line[24] == was[6] && line[28] == was[7] &&
            (WORD)lpMode->TextColor == (WORD)now_bk && (WORD)lpMode->bkColor == (WORD)now_color );
}

/* The next operation is with this brush. FALSE: not by the engine. */
static BOOL TakeBrush( BYTE FAR *lpBrush, LPDRAWMODE lpMode )
{
    WORD    style = *(WORD FAR *)(lpBrush + 2);

    if( !DeepAs( lpBrush ) || style == BS_HOLLOW ||
        (style == BS_HATCHED && lpMode && lpMode->bkMode == TRANSPARENT_BK) )
        return( FALSE );
    if( lpBrush[0] & COLORSOLID ) {
        PlainColour( *(DWORD FAR *)(lpBrush + BRUSH_BITS) );
        return( TRUE );
    }
    op_src = SRC_PATTERN;
    if( lpBrush[0] & MS_BRUSH && lpBrush[0] & PATTERNMONO )
        return( Mono( lpBrush + BRUSH_MONO, lpMode ) );
    return( TwoColours( lpBrush + BRUSH_BITS ) );
}

#define InVideo( p ) (IsDevBmp( p ) && (p)->deFlags & VRAM)

/* May the engine draw on this device now? Sets to_*. */
static BOOL Target( LPDIBENGINE lpDev )
{
    if( !wEnabled || lpDriverPDevice->deFlags & BUSY )
        return( FALSE );
    to_screen = lpDev == lpDriverPDevice;
    if( !to_screen && !InVideo( lpDev ) )
        return( FALSE );
    if( m1->owner != OWNER_GDI && !TakeEngine() )
        return( FALSE );
    if( to_screen ) {
        to_w = wScreenX;
        to_h = wScreenY;
        to_place = screen_place;
    } else {
        to_w = lpDev->deWidth;
        to_h = lpDev->deHeight;
        to_place = ((DEVBMP FAR *)lpDev)->off_pitch;
    }
    return( TRUE );
}

/* May it copy this rectangle from there? Sets from_place. */
static BOOL Source( LPDIBENGINE lpDev, int x, int y, WORD w, WORD h )
{
    int     dw, dh;

    if( lpDev == lpDriverPDevice ) {
        dw = wScreenX;
        dh = wScreenY;
        from_place = screen_place;
    } else if( lpDev && InVideo( lpDev ) ) {
        dw = lpDev->deWidth;
        dh = lpDev->deHeight;
        from_place = ((DEVBMP FAR *)lpDev)->off_pitch;
    } else
        return( FALSE );
    return( x >= 0 && y >= 0 && x < dw && y < dh && w <= dw - x && h <= dh - y );
}

static void Begin( void )
{
    if( bSoftCursor && to_screen ) {
        WaitEngine();
        DIB_BeginAccess( lpDriverPDevice, 0, 0, wScreenX, wScreenY, CURSOREXCLUDE );
    }
}

static void End( void )
{
    if( bSoftCursor && to_screen ) {
        WaitEngine();
        DIB_EndAccess( lpDriverPDevice, CURSOREXCLUDE );
    }
}

static void Direction( WORD dir )
{
    filling = FALSE;
    WR( R_DST_CNTL, now_dir = dir );
}

/* the registers for op_*, by the index into mixes[] */
static void SetUp( WORD index )
{
    m1->busy = 1;
    filling = FALSE;
    Room( 7 );
    if( to_place != now_to )
        WR( R_DST_OFF_PITCH, now_to = to_place );
    if( index != now_index )
        WR( R_DP_MIX, (now_index = index) == TEXT ? TEXT_MIX : (DWORD)mixes[index] << 16 | mixes[index] );
    if( op_src != now_src ) {
        WR( R_DP_SRC, dp_src[now_src = op_src] );
        now_color = ~op_colour[op_src == SRC_PATTERN];
    }
    if( op_src == SRC_PATTERN ) {
        if( !pat_known || op_pat[0] != now_pat[0] || op_pat[1] != now_pat[1] || op_colour[0] != now_bk ) {
            WR( R_PAT_REG0, now_pat[0] = op_pat[0] );
            WR( R_PAT_REG1, now_pat[1] = op_pat[1] );
            WR( R_DP_BKGD_CLR, now_bk = op_colour[0] );
            pat_known = TRUE;
        }
        if( op_colour[1] != now_color )
            WR( R_DP_FRGD_CLR, now_color = op_colour[1] );
    } else if( op_src != SRC_SCREEN && op_colour[0] != now_color )
        WR( R_DP_FRGD_CLR, now_color = op_colour[0] );
}

/* The same without a call when they hold it already, as they mostly do: on
 * a Pentium MMX these calls are what limits small operations. */
#define PREPARE( index ) \
    if( op_src != now_src || (index) != now_index || op_src == SRC_PATTERN || to_place != now_to || \
        (op_src != SRC_SCREEN && op_colour[0] != now_color) ) \
        SetUp( index ); \
    else \
        m1->busy = 1
#define ROOM( n )       (fifo >= (n) || Room( n ))
#define DIRECTION( d )  if( (d) != now_dir ) Direction( d )
#define BEGIN()         if( bSoftCursor ) Begin()
#define END()           if( bSoftCursor ) End()

BOOL WINAPI __loadds BitBlt( LPDIBENGINE lpDst, int dx, int dy, LPDIBENGINE lpSrc, int sx, int sy,
                             WORD w, WORD h, DWORD dwRop, BYTE FAR *lpBrush, LPDRAWMODE lpMode )
{
    BYTE    rop = (BYTE)(dwRop >> 16);
    WORD    dir = DST_FORWARD, index;
    DWORD   color;

    /* what Windows draws most: one plain fill of the screen after another, or
     * one with the same pattern */
    if( filling && rop == 0xF0 && lpBrush && (filling == PLAIN) == (lpBrush[0] & COLORSOLID) && lpDst == lpDriverPDevice && m1->owner == OWNER_GDI &&
        DeepAs( lpBrush ) && *(WORD FAR *)(lpBrush + 2) != BS_HOLLOW && wEnabled && !(lpDst->deFlags & BUSY) &&
        !bSoftCursor && dx >= 0 && dy >= 0 && (int)w > 0 && (int)h > 0 && dx < wScreenX && dy < wScreenY &&
        w <= wScreenX - dx && h <= wScreenY - dy && ROOM( 3 ) ) {
        if( filling == PLAIN ) {
            color = *(DWORD FAR *)(lpBrush + BRUSH_BITS);
            if( color != now_color ) {
                if( wBpp == 16 )
                    color &= 0xFFFF;
                else if( wBpp == 8 )
                    color &= 0xFF;
                WR( R_DP_FRGD_CLR, now_color = color );
            }
        } else if( !SamePattern( lpBrush, lpMode ) )
            goto other;
        m1->busy = 1;
        WR( R_DST_Y_X, (DWORD)(WORD)dx << 16 | (WORD)dy );
        WR( R_DST_HEIGHT_WIDTH, (DWORD)w << 16 | h );
        return( TRUE );
    }
other:

    if( dx < 0 || dy < 0 || (int)w <= 0 || (int)h <= 0 || !Target( lpDst ) ||
        dx >= to_w || dy >= to_h || w > to_w - dx || h > to_h - dy )
        goto engine;

    if( rop >> 4 == (rop & 15) ) {                  /* no brush */
        index = rop & 15;
        op_src = SRC_COLOR;
        op_colour[0] = now_color;
        if( (rop >> 2 & 3) != (rop & 3) ) {
            if( !Source( lpSrc, sx, sy, w, h ) )
                goto engine;
            op_src = SRC_SCREEN;
            /* overlapping: from the end that is not overwritten first */
            if( lpSrc == lpDst && (dy > sy || (dy == sy && dx > sx)) ) {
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

    if( op_src == SRC_SCREEN && lpSrc == lpDriverPDevice )
        to_screen = TRUE;               /* the pointer must not get into the copy */
    BEGIN();
    PREPARE( index );
    if( !ROOM( op_src == SRC_SCREEN ? 6 : 3 ) )
        return( FALSE );
    DIRECTION( dir );
    if( op_src == SRC_SCREEN ) {
        if( from_place != now_from )
            WR( R_SRC_OFF_PITCH, now_from = from_place );
        WR( R_SRC_Y_X, (DWORD)(WORD)sx << 16 | (WORD)sy );
        WR( R_SRC_HEIGHT1_WIDTH1, (DWORD)w << 16 | h );
    }
    WR( R_DST_Y_X, (DWORD)(WORD)dx << 16 | (WORD)dy );
    WR( R_DST_HEIGHT_WIDTH, (DWORD)w << 16 | h );   /* starts it */
    filling = index != COPY || to_place != screen_place ? FALSE :
              op_src == SRC_COLOR ? PLAIN : op_src == SRC_PATTERN ? PATTERN : FALSE;
    END();
    return( TRUE );

engine:
    WaitEngine();                       /* for bitmaps in video memory */
    return( DIB_BitBlt( lpDst, dx, dy, lpSrc, sx, sy, w, h, dwRop, lpBrush, lpMode ) );
}

typedef struct { int x, y; } PIXEL;     /* gdidefs.h has other names in POINT */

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
    if( l >= r || t >= b || !ROOM( 3 ) )
        return;
    DIRECTION( DST_FORWARD );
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
    if( !ROOM( 6 ) )
        return;
    DIRECTION( dir );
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
    DWORD   v;
    WORD    in;

    if( style != OS_POLYLINE && style != OS_RECTANGLE && style != OS_SCANLINES )
        return( FALSE );
    if( style != OS_SCANLINES && outline && pen->dpPenStyle != LS_SOLID )
        return( FALSE );
    if( style == OS_POLYLINE && !outline )
        return( FALSE );
    /* one pixel high or wide: the DIB engine passes over some of them twice, which e.g. NOT shows */
    if( style == OS_RECTANGLE && outline && (n < 2 || p[1].x - p[0].x < 2 || p[1].y - p[0].y < 2) )
        return( FALSE );
    for( i = 0; i < n; i++ ) {
        if( p[i].x < -FAR_OFF || p[i].x > FAR_OFF || p[i].y < -FAR_OFF || p[i].y > FAR_OFF )
            return( FALSE );
        if( style == OS_POLYLINE && i && p[i].x != p[i - 1].x && p[i].y != p[i - 1].y )
            slanted = TRUE;
    }
    if( !Target( lpDev ) )
        return( FALSE );

    clip.left = clip.top = 0;
    clip.right = to_w;
    clip.bottom = to_h;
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
        BEGIN();
        if( slanted ) {
            if( !ROOM( 2 ) )
                return( FALSE );
            WR( R_SC_LEFT_RIGHT, (DWORD)(clip.right - 1) << 16 | (WORD)clip.left );
            WR( R_SC_TOP_BOTTOM, (DWORD)(clip.bottom - 1) << 16 | (WORD)clip.top );
        }
        PREPARE( index );
        for( i = 1; i < n; i++ )
            Line( p[i - 1].x, p[i - 1].y, p[i].x, p[i].y );
        if( slanted && ROOM( 2 ) ) {
            WR( R_SC_LEFT_RIGHT, SC_ALL_X );
            WR( R_SC_TOP_BOTTOM, SC_ALL_Y );
        }
        END();
        return( TRUE );
    }

    if( lpBrush && *(WORD FAR *)(lpBrush + 2) == BS_HOLLOW )
        lpBrush = NULL;
    if( lpBrush && !TakeBrush( lpBrush, lpMode ) )
        return( FALSE );
    if( style == OS_SCANLINES ) {       /* the first point has y, the others a start and an end */
        if( !lpBrush )
            return( FALSE );
        BEGIN();
        PREPARE( index );
        for( i = 1; i < n; i++ )
            Box( p[i].x, p[0].y, p[i].y, p[0].y + 1 );
        END();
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
    BEGIN();
    if( outline && lpBrush && index == COPY && (DWORD)(r - l) * (b - t) <= 8192 ) {
        /* a small one is quicker as two boxes, the inner one on top */
        v = op_colour[0];
        in = op_src;
        PlainColour( pen->dpPenColor );
        PREPARE( COPY );
        Box( l, t, r, b );
        op_src = in;
        op_colour[0] = v;
        PREPARE( COPY );
        Box( l + 1, t + 1, r - 1, b - 1 );
        END();
        return( TRUE );
    }
    if( lpBrush ) {
        PREPARE( index );
        if( outline )
            Box( l + 1, t + 1, r - 1, b - 1 );
        else
            Box( l, t, r, b );
    }
    if( outline ) {
        PlainColour( pen->dpPenColor );
        PREPARE( index );
        Box( l, t, r, t + 1 );
        if( b - t > 1 )
            Box( l, b - 1, r, b );
        Box( l, t + 1, l + 1, b - 1 );
        if( r - l > 1 )
            Box( r - 1, t + 1, r, b - 1 );
    }
    END();
    return( TRUE );
}

WORD WINAPI __loadds Output( LPDIBENGINE lpDev, WORD style, WORD n, LPPOINT lpPoints, LPPPEN lpPen,
                             LPPBRUSH lpBrush, LPDRAWMODE lpMode, LPRECT lpClip )
{
    if( lpPoints && lpMode &&
        Figure( lpDev, style, (int)n, (PIXEL FAR *)lpPoints, lpPen, lpBrush, lpMode, lpClip ) )
        return( 1 );
    WaitEngine();
    return( DIB_Output( lpDev, style, n, lpPoints, lpPen, lpBrush, lpMode, lpClip ) );
}

/* what glyphs.asm needs, in this order */
typedef struct {
    LPSTR       string;                 /* characters, bytes or words */
    LPSHORT     widths;                 /* their advances, or NULL: those of the font */
    WORD        font;                   /* its selector */
    WORD        glyphs, advance;        /* the offsets of its tables: where each glyph is, and its width */
    WORD        number;                 /* of glyphs */
    WORD        limit;                  /* the last byte of the font's segment */
    WORD        wide;                   /* the characters are words */
    int         count;
    int         x, y;                   /* of the base line: 128 less, 128 more */
    RECT        clip;
    WORD        fifo;
    WORD        regs;                   /* their selector */
    WORD        clipped;                /* the scissors are set */
    WORD        near_end;               /* a glyph that starts after this may end with the segment */
} TEXTJOB;
extern void __cdecl DrawGlyphs( TEXTJOB FAR *job );     /* on the stack */
extern WORD LimitOf( WORD sel );
#pragma aux LimitOf = ".386p" "xor eax, eax" "movzx edx, dx" "lsl eax, edx" "cmp eax, 0FFFFh" \
    "jbe small" "mov ax, 0FFFFh" "small:" parm [dx] value [ax] modify exact [ax dx];

#ifndef ETO_OPAQUE
#define ETO_OPAQUE      0x0002
#define ETO_CLIPPED     0x0004
#endif
#define ETO_WORDS       0x0010          /* the string has numbers of glyphs, a word each */
#define ETO_PACKED      0x0100          /* the font's glyphs have rows of whole bytes (C1_BYTE_PACKED) */
#define ETO_NOTHING     0x0200          /* seen with no string and an opaque rectangle */
/* The two fonts Windows 98 has then. A bitmap font (words, from its dfType
 * on): the glyphs' offsets are as in its file, where 66 bytes come before,
 * and those are in the segment too. */
#define FILE_HEADER     0x42
#define OLD_GLYPHS      0x52            /* 256 of them */
#define OLD_WIDTHS      0x252
/* and one of glyphs that GDI made from a TrueType font */
typedef struct {
    WORD        version, format, number;
    DWORD       glyphs, widths;
} NEWFONT;
#define NEW_VERSION     0x400

DWORD WINAPI __loadds ExtTextOut( LPDIBENGINE lpDev, int x, int y, LPRECT lpClip, LPSTR lpString, int count,
                                  LPFONTINFO lpFont, LPDRAWMODE lpMode, LPTEXTXFORM lpXForm, LPSHORT lpWidths,
                                  LPRECT lpOpaque, WORD options )
{
    WORD    ofs = (WORD)(DWORD)lpFont;
    NEWFONT FAR *f = (NEWFONT FAR *)lpFont;
    TEXTJOB text;

    if( count < 0 || !lpMode || options & ~(ETO_OPAQUE | ETO_CLIPPED | ETO_WORDS | ETO_PACKED | ETO_NOTHING) )
        goto engine;
    if( count ) {
        if( !lpString || !lpFont || !(options & ETO_PACKED) || options & ETO_NOTHING || lpMode->Rop2 != COPY + 1 ||
            (lpMode->bkMode != TRANSPARENT_BK && !lpOpaque) || lpMode->TBreakExtra || lpMode->BreakExtra || lpMode->CharExtra )
            goto engine;
        if( options & ETO_WORDS ) {
            if( f->version != NEW_VERSION || f->format != 1 || ofs || f->glyphs > 0xFFFF || f->widths > 0xFFFF )
                goto engine;
            text.glyphs = (WORD)f->glyphs;
            text.advance = (WORD)f->widths;
            text.number = f->number;
            text.wide = 1;
        } else {
            if( f->version || ofs != FILE_HEADER )
                goto engine;
            text.glyphs = FILE_HEADER + OLD_GLYPHS;
            text.advance = FILE_HEADER + OLD_WIDTHS;
            text.number = 256;
            text.wide = 0;
        }
        text.font = (WORD)((DWORD)lpFont >> 16);
        text.limit = LimitOf( text.font );
        if( text.number > 0x4000 || text.glyphs > text.limit || text.number * 2 > text.limit - text.glyphs ||
            text.advance > text.limit || text.number * 2 > text.limit - text.advance )
            goto engine;
        text.near_end = text.limit > 140 ? text.limit - 140 : 0;
    }
    if( x < -FAR_OFF || x > FAR_OFF || y < -FAR_OFF || y > FAR_OFF || !Target( lpDev ) ||
        (WORD)(DWORD)regs )             /* glyphs.asm wants them at the start of a page, as they are */
        goto engine;

    clip.left = clip.top = 0;
    clip.right = to_w;
    clip.bottom = to_h;
    if( lpClip ) {
        if( lpClip->left > 0 )
            clip.left = lpClip->left;
        if( lpClip->top > 0 )
            clip.top = lpClip->top;
        if( lpClip->right < clip.right )
            clip.right = lpClip->right;
        if( lpClip->bottom < clip.bottom )
            clip.bottom = lpClip->bottom;
    }
    if( clip.left >= clip.right || clip.top >= clip.bottom )
        return( 0 );                    /* as the DIB engine */

    BEGIN();
    if( lpOpaque ) {
        PlainColour( lpMode->bkColor );
        PREPARE( TEXT );                /* the same here, and need not change for the text */
        Box( lpOpaque->left, lpOpaque->top, lpOpaque->right, lpOpaque->bottom );
    }
    if( count ) {
        PlainColour( lpMode->TextColor );
        op_src = SRC_TEXT;
        PREPARE( TEXT );
        if( ROOM( 1 ) ) {
            DIRECTION( DST_FORWARD );
            text.string = lpString;
            text.widths = lpWidths;
            text.count = count;
            text.x = x - 128;
            text.y = y + 128;
            text.clip = clip;
            text.fifo = fifo;
            text.regs = (WORD)((DWORD)regs >> 16);
            text.clipped = 0;
            DrawGlyphs( &text );
            fifo = text.fifo;
            if( text.clipped && ROOM( 2 ) ) {
                WR( R_SC_LEFT_RIGHT, SC_ALL_X );
                WR( R_SC_TOP_BOTTOM, SC_ALL_Y );
            }
        }
    }
    END();
    return( 0 );                    /* as the DIB engine */

engine:
    WaitEngine();                       /* for a bitmap in video memory */
    return( DIB_ExtTextOut( lpDev, x, y, lpClip, lpString, count, lpFont, lpMode, lpXForm, lpWidths, lpOpaque, options ) );
}
