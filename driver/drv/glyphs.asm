;; Text for ExtTextOut in accel.c: each glyph is a rectangle the drawing
;; engine expands from one bit a pixel, taken from the font as it is.
;; A string is some 40 of them, so this counts cycles of a Pentium: the job is
;; on the stack and DS is the font, which need no segment prefix, and the
;; glyph's four bytes are read as two words.
;; SPDX-License-Identifier: MIT
.386

;; offsets of the registers (m1info.h), from ES:0
R_DST_Y_X		equ	50Ch
R_DST_HEIGHT_WIDTH	equ	518h
R_HOST_DATA0		equ	600h
R_SC_LEFT_RIGHT		equ	6A8h
R_SC_TOP_BOTTOM		equ	6B4h
R_GUI_STAT		equ	738h

;; TEXTJOB in accel.c, from SS:BP
string	equ	dword ptr [bp]		; characters, bytes or words
widths	equ	dword ptr [bp + 4]	; their advances, or NULL: those of the font
font	equ	word ptr [bp + 8]	; its selector
glyphs	equ	word ptr [bp + 10]	; the offset of the glyphs' offsets
advance	equ	word ptr [bp + 12]	; and of the advances
number	equ	word ptr [bp + 14]	; of glyphs
limit	equ	word ptr [bp + 16]	; the last byte of the font's segment
wide	equ	word ptr [bp + 18]	; the characters are words
count	equ	word ptr [bp + 20]
x	equ	word ptr [bp + 22]	; 128 less
y	equ	word ptr [bp + 24]	; 128 more, of the base line
left	equ	word ptr [bp + 26]	; what may be drawn on
top	equ	word ptr [bp + 28]
right	equ	word ptr [bp + 30]
bottom	equ	word ptr [bp + 32]
fifo	equ	word ptr [bp + 34]	; free entries, at least
regs	equ	word ptr [bp + 36]	; their selector
clipped	equ	word ptr [bp + 38]	; the scissors are set to it
near_end equ	word ptr [bp + 40]	; a glyph that starts after this may end with the segment

SMALL_ONE equ	32			; dwords of a glyph that needs no more care

_TEXT	segment	public use16 'CODE'
assume	cs:_TEXT, ds:nothing, es:nothing, ss:nothing

;; dx registers more, at most 32 (the caller has taken them from fifo already)
Room	proc near
	push	eax
	push	ecx
	mov	ecx, 2000000
ask:	mov	ax, es:[R_GUI_STAT + 2]
	and	ax, 3FFh
	sub	ax, dx
	jge	there
	dec	ecx
	jnz	ask
	mov	ax, 3FFh		; the engine hangs
there:	mov	fifo, ax
	pop	ecx
	pop	eax
	ret
Room	endp

;; The loop. WORDS: the characters are words; GIVEN: the advances are the
;; program's. These two do not change within a string.
EACH_GLYPH macro WORDS, GIVEN
local	next, draw, rows, ready, bits, done, broad, full, unknown, edge, edge2, large, one
next:
if WORDS
	mov	bx, gs:[si]
	add	si, 2
	mov	di, glyphs
	cmp	bx, number
	jae	unknown
else
	xor	bx, bx
	mov	di, glyphs
	mov	bl, gs:[si]
	inc	si
endif
	add	bx, bx
	mov	ax, x
	mov	di, [bx + di]		; where it is
if GIVEN
	push	ds
	lds	bx, widths
	mov	cx, [bx]
	add	bx, 2
	pop	ds
	mov	word ptr widths, bx
else
	add	bx, advance
	mov	cx, [bx]
endif
	add	cx, ax
	xor	bx, bx
	mov	x, cx
	test	di, di
	jz	done
	mov	dx, [di]		; left (from the pen), top (above the base line), signed
	mov	cx, [di + 2]		; width, height
	xor	dx, 8080h
	mov	bl, dl
	add	bx, ax			; the left edge
	xor	ax, ax
	mov	al, dh
	mov	dx, y
	sub	dx, ax			; the top
	mov	al, cl			; the width
	mov	cl, ch
	xor	ch, ch			; the height
	test	ax, ax
	jz	done
	cmp	bx, left
	jl	edge
	cmp	dx, top
	jl	edge
	add	ax, bx
	add	cx, dx
	cmp	ax, right
	jg	edge2
	cmp	cx, bottom
	jg	edge2
	sub	ax, bx
	sub	cx, dx

draw:	shl	ebx, 16
	mov	bx, dx
	mov	dx, cx			; dwords of bits: every row begins a byte
	cmp	ax, 8
	ja	broad
rows:	shl	eax, 16
	add	dx, 3
	mov	ax, cx
	shr	dx, 2
	jz	done
	cmp	di, near_end
	ja	large
	add	dx, 2
	sub	fifo, dx
	jl	full
ready:	mov	es:[R_DST_Y_X], ebx
	sub	dx, 3
	mov	es:[R_DST_HEIGHT_WIDTH], eax
	mov	eax, [di + 4]
	jz	one			; most have one to three
	dec	dx
	mov	es:[R_HOST_DATA0], eax
	mov	eax, [di + 8]
	jz	one
	dec	dx
	mov	es:[R_HOST_DATA0], eax
	mov	eax, [di + 12]
	jz	one
bits:	mov	es:[R_HOST_DATA0], eax
	mov	eax, [di + 16]
	add	di, 4
	dec	dx
	jnz	bits
one:	mov	es:[R_HOST_DATA0], eax
done:	dec	count
	jnz	next
	jmp	finish

broad:	mov	dx, ax
	add	dx, 7
	shr	dx, 3
	imul	dx, cx
	cmp	dx, SMALL_ONE * 4
	jbe	rows
	add	dx, 3
	shl	eax, 16
	shr	dx, 2
	mov	ax, cx
	jmp	large

full:	call	Room
	jmp	ready

if WORDS
unknown:				; not in this font
if GIVEN
	push	ds
	lds	bx, widths
	mov	cx, [bx]
	add	bx, 2
	pop	ds
	mov	word ptr widths, bx
	add	x, cx
endif
	jmp	done
endif

edge:	add	ax, bx
	add	cx, dx
edge2:	cmp	ax, left		; nothing of it is seen
	jle	done
	cmp	cx, top
	jle	done
	cmp	bx, right
	jge	done
	cmp	dx, bottom
	jge	done
	sub	ax, bx
	sub	cx, dx
	cmp	clipped, 0
	jne	draw
	call	Scissors
	jmp	draw

large:	call	Large_one
	jmp	done
	endm

Scissors proc near
	mov	clipped, 1
	push	eax
	push	dx
	mov	dx, 2
	sub	fifo, dx
	jge	short scissor
	call	Room
scissor:
	mov	ax, right
	dec	ax
	shl	eax, 16
	mov	ax, left
	mov	es:[R_SC_LEFT_RIGHT], eax
	mov	ax, bottom
	dec	ax
	shl	eax, 16
	mov	ax, top
	mov	es:[R_SC_TOP_BOTTOM], eax
	pop	dx
	pop	eax
	ret
Scissors endp

;; a glyph of many dwords (dx), or one at the end of the segment
Large_one proc near
	push	dx
	mov	dx, 2
	sub	fifo, dx
	jge	short start
	call	Room
start:	pop	dx
	mov	es:[R_DST_Y_X], ebx
	mov	es:[R_DST_HEIGHT_WIDTH], eax
	mov	bx, dx
	add	di, 4
piece:	dec	fifo
	jge	short fetch
	mov	dx, 1
	call	Room
fetch:	mov	cx, 4
collect:
	xor	al, al
	cmp	di, limit
	ja	short past
	mov	al, [di]
	inc	di
	jnz	short past
	dec	di			; behind the last of 64 KB only zeros follow
	mov	limit, 0
past:	ror	eax, 8
	dec	cx
	jnz	collect
	mov	es:[R_HOST_DATA0], eax
	dec	bx
	jnz	piece
	ret
Large_one endp

;; void __cdecl DrawGlyphs(TEXTJOB far *job): on the stack
public	_DrawGlyphs
_DrawGlyphs proc near
	push	bp
	mov	bp, sp
	mov	bp, [bp + 4]
	push	ebx
	push	esi
	push	edi
	push	ds
	push	es
	push	gs
	mov	ds, font
	mov	es, regs
	lgs	si, string
	cmp	wide, 0
	jne	words
	cmp	word ptr widths + 2, 0
	jne	bytes_given
	EACH_GLYPH 0, 0
bytes_given:
	EACH_GLYPH 0, 1
words:	cmp	word ptr widths + 2, 0
	jne	words_given
	EACH_GLYPH 1, 0
words_given:
	EACH_GLYPH 1, 1

finish:	pop	gs
	pop	es
	pop	ds
	pop	edi
	pop	esi
	pop	ebx
	pop	bp
	ret
_DrawGlyphs endp

_TEXT	ends
end
