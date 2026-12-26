;; Text for ExtTextOut in accel.c: each glyph is a rectangle the drawing
;; engine expands from one bit a pixel, taken from the font as it is.
;; SPDX-License-Identifier: MIT
.386

;; offsets of the registers (m1info.h)
R_DST_Y_X		equ	50Ch
R_DST_HEIGHT_WIDTH	equ	518h
R_HOST_DATA0		equ	600h
R_SC_LEFT_RIGHT		equ	6A8h
R_SC_TOP_BOTTOM		equ	6B4h
R_GUI_STAT		equ	738h

_DATA	segment public use16 'DATA'
;; TEXTJOB in accel.c
public	_text_job
_text_job	label	word
string	dd	?		; characters, bytes or words
widths	dd	?		; their advances, or NULL: those of the font
font	dw	?		; its selector
glyphs	dw	?		; the offset of the glyphs' offsets
advance	dw	?		; and of the advances
number	dw	?		; of glyphs
limit	dw	?		; the last byte of the font's segment
wide	dw	?		; the characters are words
count	dw	?
x	dw	?
y	dw	?		; of the base line
left	dw	?		; what may be drawn on
top	dw	?
right	dw	?
bottom	dw	?
fifo	dw	?		; free entries, at least
regs	dd	?
clipped	dw	?		; the scissors are set to it
_DATA	ends
DGROUP	group	_DATA

_TEXT	segment	public use16 'CODE'
assume	cs:_TEXT, ds:DGROUP, es:nothing

;; dx registers more, at most 32 (the caller has taken them from fifo already)
Room	proc near
	push	eax
	push	ecx
	mov	ecx, 2000000
ask:	mov	ax, fs:[bp + R_GUI_STAT + 2]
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

;; void DrawGlyphs(void)
public	_DrawGlyphs
_DrawGlyphs proc near
	push	bp
	push	ebx
	push	esi
	push	edi
	push	es
	push	fs
	push	gs
	mov	es, font
	lgs	si, string
	lfs	bp, regs

next:	cmp	wide, 0
	je	narrow
	mov	bx, gs:[si]
	add	si, 2
	jmp	short index
narrow:	movzx	bx, byte ptr gs:[si]
	inc	si
index:	cmp	bx, number
	jae	unknown
	add	bx, bx
	mov	ax, x
	cmp	word ptr widths + 2, 0
	jne	given
	mov	di, advance
	mov	cx, es:[bx + di]
moved:	mov	di, glyphs
	add	cx, ax
	mov	di, es:[bx + di]
	mov	x, cx
	test	di, di
	jz	done

	;; left (from the pen), top (above the base line), width and height, a byte each
	movsx	cx, byte ptr es:[di]
	movsx	bx, byte ptr es:[di + 1]
	add	ax, cx
	mov	dx, y
	sub	dx, bx
	movzx	cx, byte ptr es:[di + 2]
	movzx	bx, byte ptr es:[di + 3]
	test	cx, cx
	jz	done
	test	bx, bx
	jz	done
	cmp	ax, left
	jl	edge
	cmp	dx, top
	jl	edge
	add	cx, ax
	add	bx, dx
	cmp	cx, right
	jg	edge2
	cmp	bx, bottom
	jg	edge2
	sub	cx, ax
	sub	bx, dx

draw:	shl	eax, 16
	mov	ax, dx
	mov	dx, cx			; dwords of bits: every row begins a byte
	add	dx, 7
	shr	dx, 3
	cmp	dx, 1
	je	byte1
	imul	dx, bx
	jmp	short rows
byte1:	mov	dx, bx
rows:	add	dx, 3
	shr	dx, 2
	add	di, 4
	shl	ecx, 16
	mov	cx, bx
	cmp	dx, 30
	ja	large
	mov	bx, dx			; does it end before the segment?
	shl	bx, 2
	add	bx, di
	jc	large
	dec	bx
	cmp	bx, limit
	ja	large
	add	dx, 2
	sub	fifo, dx
	jl	full
ready:	mov	fs:[bp + R_DST_Y_X], eax
	sub	dx, 2
	mov	fs:[bp + R_DST_HEIGHT_WIDTH], ecx
bits:	mov	eax, es:[di]
	add	di, 4
	dec	dx
	mov	fs:[bp + R_HOST_DATA0], eax
	jnz	bits
done:	dec	count
	jnz	next
	jmp	leave0

full:	call	Room
	jmp	ready

given:	push	es			; the program's advances
	les	di, widths
	mov	cx, es:[di]
	add	di, 2
	mov	word ptr widths, di
	pop	es
	jmp	moved
unknown:				; not in this font
	cmp	word ptr widths + 2, 0
	je	done
	push	es
	les	di, widths
	mov	cx, es:[di]
	add	di, 2
	mov	word ptr widths, di
	pop	es
	add	x, cx
	jmp	done

edge:	add	cx, ax
	add	bx, dx
edge2:	cmp	cx, left		; nothing of it is seen
	jle	done
	cmp	bx, top
	jle	done
	cmp	ax, right
	jge	done
	cmp	dx, bottom
	jge	done
	sub	cx, ax
	sub	bx, dx
	cmp	clipped, 0
	jne	draw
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
	mov	fs:[bp + R_SC_LEFT_RIGHT], eax
	mov	ax, bottom
	dec	ax
	shl	eax, 16
	mov	ax, top
	mov	fs:[bp + R_SC_TOP_BOTTOM], eax
	pop	dx
	pop	eax
	jmp	draw

	;; a large glyph, or one at the very end of the segment
large:	push	dx
	mov	dx, 2
	sub	fifo, dx
	jge	short start
	call	Room
start:	pop	dx
	mov	fs:[bp + R_DST_Y_X], eax
	mov	fs:[bp + R_DST_HEIGHT_WIDTH], ecx
	mov	bx, dx
piece:	dec	fifo
	jge	short fetch
	mov	dx, 1
	call	Room
fetch:	mov	cx, 4
collect:
	xor	al, al
	cmp	di, limit
	ja	short past
	mov	al, es:[di]
	inc	di
	jnz	short past
	dec	di			; the last byte of 64 KB, which can only be passed once
	mov	limit, 0
past:	ror	eax, 8
	dec	cx
	jnz	collect
	mov	fs:[bp + R_HOST_DATA0], eax
	dec	bx
	jnz	piece
	jmp	done

leave0:	pop	gs
	pop	fs
	pop	es
	pop	edi
	pop	esi
	pop	ebx
	pop	bp
	ret
_DrawGlyphs endp

_TEXT	ends
end
