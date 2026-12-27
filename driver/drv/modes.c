/*****************************************************************************

Copyright (c) 2022  Michal Necasek
              2023  Philip Kelley
              2023-2024 Jaroslav Hensl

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

/* Finding the mini-VDD, reading the BIOS's list of modes and setting them.
 * The registration with the VDD and the order of its calls are from
 * vmdisp9x; the modes themselves are set with VBE. */

#include "winhack.h"
#include <gdidefs.h>
#include <dibeng.h>
#include <valmode.h>
#include <minivdd.h>
#include <string.h>

#include "minidrv.h"
#include "dpmi.h"
#include "m1drv.h"

WORD wScreenX       = 0;
WORD wScreenY       = 0;
WORD wScreenPitch   = 0;
WORD BitBltDevProc  = 0;
WORD wPDeviceFlags  = 0;

M1INFO FAR *m1      = NULL;
DWORD m1_linear     = 0;

static DWORD reg_eax, reg_esi;

/* On Entry:
 * EAX   = Function code (VDD_DRIVER_REGISTER)
 * EBX   = This VM's handle
 * ECX   = Size of all visible scanlines in bytes
 * EDX   = Zero to tell VDD to try virtualizing
 * ES:DI = Pointer to function called when switching
 *         back from fullscreen.
 *
 * On Return:
 * EAX   = Amount of video memory used by VDD in bytes,
 *         or function code if VDD call failed.
 */
extern DWORD CallVDDRegister( WORD Function, WORD wPitch, WORD wHeight, void _far *fRHR );
#pragma aux CallVDDRegister =       \
    ".386"                          \
    "movzx  eax, ax"                \
    "movzx  edx, dx"                \
    "mul    edx"                    \
    "mov    ecx, eax"               \
    "movzx  eax, bx"                \
    "movzx  ebx, OurVMHandle"       \
    "movzx  edi, di"                \
    "xor    edx, edx"               \
    "call   dword ptr VDDEntryPoint"\
    "mov    edx, eax"               \
    "shr    edx, 16"                \
    parm [bx] [ax] [dx] [es di] modify [cx];

/* VBE function 4F02h: set mode bx. Works from the VDD's callback too: the
 * code is in locked memory and no buffer is passed. */
extern WORD VBESetMode( WORD wMode );
#pragma aux VBESetMode =            \
    "mov    ax, 4F02h"              \
    "int    10h"                    \
    parm [bx] value [ax] modify [cx dx si di es];

/* ATI's own function A002h: set an accelerator mode. CH is the resolution, CL
 * the depth with 80h for lines without a gap. AH is 0 when it worked. */
extern WORD ATISetMode( WORD wMode );
#pragma aux ATISetMode =            \
    "mov    ax, 0A002h"             \
    "xor    bx, bx"                 \
    "int    10h"                    \
    parm [cx] value [ax] modify [bx cx dx si di es];

/* DPMI function 0300h: a real mode interrupt with these registers */
typedef struct {
    DWORD edi, esi, ebp, zero, ebx, edx, ecx, eax;
    WORD  flags, es, ds, fs, gs, ip, cs, sp, ss;
} RMREGS;
extern WORD DPMIRealInt( WORD wInt, RMREGS FAR *lpRegs );
#pragma aux DPMIRealInt =           \
    ".386"                          \
    "movzx  edi, di"                \
    "xor    cx, cx"                 \
    "mov    ax, 0300h"              \
    "int    31h"                    \
    "sbb    ax, ax"                 \
    parm [bx] [es di] value [ax] modify [cx];

extern void OutB( WORD wPort, BYTE bVal );
#pragma aux OutB = "out dx, al" parm [dx] [al];

/* 32-bit fill of a flat selector */
extern void FillFar32( WORD wSel, DWORD dwBytes );
#pragma aux FillFar32 =             \
    ".386"                          \
    "push   edi"                    \
    "shl    ecx, 16"                \
    "mov    cx, bx"                 \
    "shr    ecx, 2"                 \
    "xor    edi, edi"               \
    "xor    eax, eax"               \
    "cld"                           \
    "db     67h"                    \
    "rep    stosd"                  \
    "pop    edi"                    \
    parm [es] [cx bx] modify [ax cx];

#pragma code_seg( _INIT )

/* An LDT data selector for memory in the shared arena, 0: none left */
static WORD MakeSelector( DWORD dwLinear, DWORD dwSize )
{
    WORD    wSel = DPMI_AllocLDTDesc( 1 );

    if( wSel ) {
        DPMI_SetSegBase( wSel, dwLinear );
        DPMI_SetSegLimit( wSel, dwSize - 1 );
    }
    return( wSel );
}

BOOL ConnectVxD( void )
{
    WORD    wSel;

    _asm {
        .386
        push    ebx
        push    ecx
        push    edx
        push    esi
        push    edi
        mov     eax, VDD_REGISTER_DISPLAY_DRIVER_INFO
        movzx   ebx, OurVMHandle
        call    dword ptr VDDEntryPoint
        mov     reg_eax, eax
        mov     reg_esi, esi
        pop     edi
        pop     esi
        pop     edx
        pop     ecx
        pop     ebx
    }
    if( reg_eax != 0x314D5441ul )       /* not our mini-VDD */
        return( FALSE );
    m1_linear = reg_esi;
    wSel = MakeSelector( m1_linear, M1_PAGES * 4096ul );
    if( !wSel )
        return( FALSE );
    m1 = (M1INFO FAR *)MAKELP( wSel, 0 );
    if( m1->version != M1_VERSION )
        return( FALSE );
    m1->fb_sel   = MakeSelector( m1->fb_lin, 0x800000ul );
    m1->regs_sel = MakeSelector( m1->regs_lin & ~0xFFFul, 0x1000 );
    m1->cur_sel  = MakeSelector( m1->fb_lin + m1->vram, 0x1000 );
    return( m1->fb_sel && m1->regs_sel );
}

static BOOL VBE( RMREGS FAR *r, WORD ax, WORD cx, WORD seg )
{
    _fmemset( r, 0, sizeof( *r ) );
    r->eax = ax;
    r->ecx = cx;
    r->es  = seg;                       /* ES:DI = seg:0 */
    return( !DPMIRealInt( 0x10, r ) && (WORD)r->eax == 0x004F );
}

/* ATI's desktop BIOS lists no 32 bpp modes, only 24 bpp ones, but has them
 * under its own function. It then also sets the display FIFO for the depth.
 * 1280x1024 is left out: the BIOS makes it interlaced. */
static const struct { WORD w, h, code; } ati_modes[] = {
    { 640, 480, 0x1286 }, { 800, 600, 0x6A86 }, { 1024, 768, 0x5586 }
};

static WORD AddATIModes( WORD n )
{
    WORD    i, k, end = n;
    BOOL    has16, has32;

    for( i = 0; i < sizeof( ati_modes ) / sizeof( ati_modes[0] ) && n < M1_MODES; i++ ) {
        M1MODE FAR *m = &m1->modes[n];

        has16 = has32 = FALSE;
        for( k = 0; k < end; k++ )
            if( m1->modes[k].w == ati_modes[i].w && m1->modes[k].h == ati_modes[i].h ) {
                has16 |= m1->modes[k].bpp == 16;
                has32 |= m1->modes[k].bpp == 32;
            }
        /* the monitor or panel can show it, and the BIOS does not list it */
        if( !has16 || has32 || (DWORD)ati_modes[i].w * 4 * ati_modes[i].h > m1->vram )
            continue;
        m->vbe   = ati_modes[i].code;
        m->ati   = 1;
        m->w     = ati_modes[i].w;
        m->h     = ati_modes[i].h;
        m->bpp   = 32;
        m->pitch = m->w * 4;
        n++;
    }
    return( n );
}

/* The packed-pixel modes with a linear frame buffer at 8, 16 (565) and
 * 32 bpp that the engine can draw in, into m1->modes. */
BOOL ReadModes( void )
{
    static RMREGS   r;
    static WORD     list[128];
    DWORD           mem;
    BYTE FAR        *buf;
    WORD            seg, i, n;

    if( m1->nmodes )
        return( TRUE );
    mem = GlobalDosAlloc( 1024 );
    if( !mem )
        return( FALSE );
    buf = (BYTE FAR *)MAKELP( LOWORD( mem ), 0 );
    seg = HIWORD( mem );

    _fmemset( buf, 0, 512 );
    _fmemcpy( buf, "VBE2", 4 );
    n = 0;
    if( VBE( &r, 0x4F00, 0, seg ) ) {
        /* The list is in the buffer or in the BIOS: read it through a
         * selector for its segment. */
        WORD    off = *(WORD FAR *)(buf + 14), lseg = *(WORD FAR *)(buf + 16);
        WORD    sel = AllocSelector( LOWORD( mem ) );

        if( sel ) {
            SetSelectorBase( sel, (DWORD)lseg << 4 );
            SetSelectorLimit( sel, 0xFFFF );
            for( i = 0; i < 127; i++ ) {
                list[i] = ((WORD FAR *)MAKELP( sel, off ))[i];
                if( list[i] == 0xFFFF )
                    break;
            }
            list[i] = 0xFFFF;
            FreeSelector( sel );
            for( i = 0; list[i] != 0xFFFF && n < M1_MODES; i++ ) {
                M1MODE FAR *m = &m1->modes[n];

                _fmemset( buf, 0, 256 );
                if( !VBE( &r, 0x4F01, list[i], seg ) || (*(WORD FAR *)buf & 0x99) != 0x99 )
                    continue;           /* supported, colour, graphics, linear */
                m->vbe   = list[i];
                m->pitch = *(WORD FAR *)(buf + 16);
                m->w     = *(WORD FAR *)(buf + 18);
                m->h     = *(WORD FAR *)(buf + 20);
                m->bpp   = buf[25];
                if( (DWORD)m->pitch * m->h > m1->vram )
                    continue;
                if( m->bpp == 8 && buf[27] != 4 )
                    continue;
                if( m->bpp == 16 && buf[33] != 6 )      /* green: 5 is 555 */
                    continue;
                if( m->bpp != 8 && m->bpp != 16 && m->bpp != 32 )
                    continue;
                if( m->pitch % (m->bpp & 0xF8) )        /* 8 pixels: the engine's unit */
                    continue;
                n++;
            }
        }
    }
    GlobalDosFree( LOWORD( mem ) );
    n = AddATIModes( n );
    m1->nmodes = n;
    return( n != 0 );
}

/* Take a mode descriptor and change it to be a valid mode if it isn't
 * already. Return zero if it needed fixing. */
WORD FixModeInfo( LPMODEDESC lpMode )
{
    WORD    i;

    for( i = 0; i < (WORD)m1->nmodes; i++ ) {
        M1MODE FAR *m = &m1->modes[i];
        if( m->w == lpMode->xRes && m->h == lpMode->yRes && m->bpp == lpMode->bpp )
            return( 1 );
    }
    if( lpMode->bpp != 16 && lpMode->bpp != 32 )
        lpMode->bpp = 8;
    lpMode->xRes = 640;
    lpMode->yRes = 480;
    return( 0 );
}

#pragma code_seg( _TEXT )

/* The BIOS of another card may know the function but not the mode: check what
 * it has set. */
static BOOL SetATIMode( M1MODE FAR *m )
{
    BYTE FAR    *regs = (BYTE FAR *)MAKELP( (WORD)m1->regs_sel, (WORD)m1->regs_lin & 0xFFF );
    WORD        i, shift;

    if( ATISetMode( m->vbe ) & 0xFF00 )
        return( FALSE );
    if( (*(volatile WORD FAR *)(regs + R_CRTC_GEN_CNTL) & CRTC_PIX_WIDTH) != CRTC_32BPP ||
        *(volatile WORD FAR *)(regs + R_CRTC_OFF_PITCH + 2) >> 6 != m->w / 8 )
        return( FALSE );
    /* Above 8 bpp the colours still go through the DAC's table, and this
     * function leaves the old palette there. */
    shift = *(volatile WORD FAR *)(regs + R_DAC_CNTL) & DAC_8BIT_EN ? 0 : 2;
    OutB( 0x3C8, 0 );
    for( i = 0; i < 256 * 3; i++ )
        OutB( 0x3C9, (BYTE)(i / 3 >> shift) );
    return( TRUE );
}

/* Set a mode of the list. When coming back from full screen bFullSet is
 * zero: the globals still hold. */
static int SetDisplayMode( WORD wXRes, WORD wYRes, int bFullSet )
{
    M1MODE FAR *m = m1->modes;
    WORD        i;

    for( i = 0; m->w != wXRes || m->h != wYRes || m->bpp != wBpp; m++ )
        if( ++i >= (WORD)m1->nmodes )
            return( 0 );

    WaitEngine();
    /* Inform the VDD that the mode is about to change. */
    CallVDD( VDD_PRE_MODE_CHANGE );
    if( m->ati ? !SetATIMode( m ) : VBESetMode( m->vbe | 0x4000 ) != 0x004F )
        return( 0 );
    m1->busy   = 0;
    m1->owner  = OWNER_NONE;
    m1->bm_tail = 0;
    wScreenPitch = m->pitch / (m->bpp / 8);
    m1->reinit = 1;
    *(volatile DWORD FAR *)MAKELP( (WORD)m1->regs_sel, ((WORD)m1->regs_lin & 0xFFF) + R_OVERLAY_SCALE_CNTL ) = OVERLAY_OFF;
    m1->width  = m->w;
    m1->height = m->h;
    m1->bpp    = m->bpp;
    m1->pitch  = m->pitch;

    if( bFullSet ) {
        wScreenX = m->w;
        wScreenY = m->h;
        BitBltDevProc = 0;
        wPDeviceFlags = MINIDRIVER | VRAM | OFFSCREEN;
        if( wBpp == 16 )
            wPDeviceFlags |= FIVE6FIVE;
    }
    ShowPointer();
    return( 1 );
}

static void ClearVisibleScreen( void )
{
    FillFar32( (WORD)m1->fb_sel, m1->pitch * m1->height );
}

#pragma code_seg( _INIT )

int PhysicalEnable( void )
{
    if( !SetDisplayMode( wScrX, wScrY, 1 ) )
        return( 0 );

    /* It is not fatal if this fails. */
    CallVDDRegister( VDD_DRIVER_REGISTER, (WORD)m1->pitch, wScreenY, RestoreDesktopMode );

    /* Let the VDD know that the mode changed. */
    CallVDD( VDD_POST_MODE_CHANGE );
    CallVDD( VDD_SAVE_DRIVER_STATE );
    ClearVisibleScreen();
    return( 1 );
}

/* Check if the requested mode can be set. Must be exported by name,
 * recommended ordinal 700.
 * NB: Can be called when the driver is not the current display driver.
 */
#pragma aux ValidateMode loadds;    /* __loadds not operational due to prototype in valmode.h */
UINT WINAPI __loadds ValidateMode( DISPVALMODE FAR *lpValMode )
{
    MODEDESC    mode;

    if( !m1 || !m1->nmodes )
        return( VALMODE_NO_WRONGDRV );
    mode.xRes = lpValMode->dvmXRes;
    mode.yRes = lpValMode->dvmYRes;
    mode.bpp  = lpValMode->dvmBpp;
    return( FixModeInfo( &mode ) ? VALMODE_YES : VALMODE_NO_NOMEM );
}

#pragma code_seg( _TEXT )

/* Called by the VDD in order to restore the video state when switching back
 * to the system VM. Function is in locked memory (_TEXT segment).
 * NB: Must reload DS, but apparently need not save/restore DS.
 */
#pragma aux RestoreDesktopMode loadds;
void __far RestoreDesktopMode( void )
{
    SetDisplayMode( wScreenX, wScreenY, 0 );
    if( wBpp == 8 )
        SetRAMDAC_far( 0, 256, lpColorTable );

    /* Clear the busy flag. Quite important. */
    lpDriverPDevice->deFlags &= ~BUSY;

    /* Poke the VDD now that everything is restored. */
    CallVDD( VDD_SAVE_DRIVER_STATE );
    ClearVisibleScreen();
}
