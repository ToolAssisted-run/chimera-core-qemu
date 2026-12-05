; inputtest.asm - a boot sector the test scripts build into a hard disk image
; (nasm -f bin). It draws what it is given, so a test can see the keyboard,
; the mouse and the passing of time in the picture:
;   rows 0-19   one colour, the BIOS tick count's low byte (time passes)
;   rows 40-49  a white bar, 4 pixels for every key typed
;   rows 60-79  a block in the colour of the last key's scan code
;   a red 4x4 dot where the PS/2 mouse is, leaving a trail
; Between drawings it halts until the next interrupt.
bits 16
org 0x7c00

start:
	cli
	xor ax, ax
	mov ds, ax
	mov ss, ax
	mov sp, 0x7c00
	sti
	mov ax, 0x0013			; 320x200, 256 colours
	int 0x10
	mov word [mx], 160
	mov word [my], 100
	mov ax, 0xC205			; the PS/2 mouse: 3-byte packets
	mov bh, 3
	int 0x15
	push cs
	pop es
	mov bx, mouse_handler
	mov ax, 0xC207			; its handler
	int 0x15
	mov ax, 0xC200			; on
	mov bh, 1
	int 0x15

main:
	mov ah, 1			; a key waiting?
	int 0x16
	jz .nokey
	mov ah, 0
	int 0x16
	mov [lastkey], ah		; its scan code
	inc word [keys]
.nokey:
	mov ax, 0xA000
	mov es, ax
	mov al, [0x46C]			; time
	xor di, di
	mov cx, 6400
	rep stosb
	mov di, 40*320			; the keys typed
	mov bx, 10
.bar:
	push di
	mov cx, [keys]
	shl cx, 2
	cmp cx, 320
	jbe .fits
	mov cx, 320
.fits:
	mov al, 15
	rep stosb
	pop di
	add di, 320
	dec bx
	jnz .bar
	mov di, 60*320			; the last key
	mov bx, 20
	mov al, [lastkey]
.blk:
	push di
	mov cx, 40
	rep stosb
	pop di
	add di, 320
	dec bx
	jnz .blk
	mov ax, [my]			; the mouse
	mov dx, 320
	mul dx
	add ax, [mx]
	mov di, ax
	mov al, 12
	mov bx, 4
.dot:
	push di
	mov cx, 4
	rep stosb
	pop di
	add di, 320
	dec bx
	jnz .dot
	hlt
	jmp main

; called by the BIOS for each packet: status, x, y, 0 on the stack
mouse_handler:
	push bp
	mov bp, sp
	push ax
	push ds
	xor ax, ax
	mov ds, ax
	mov al, [bp+10]			; x
	cbw
	add [mx], ax
	mov al, [bp+8]			; y, up is positive
	cbw
	sub [my], ax
	cmp word [mx], 0
	jge .x1
	mov word [mx], 0
.x1:	cmp word [mx], 316
	jle .x2
	mov word [mx], 316
.x2:	cmp word [my], 0
	jge .y1
	mov word [my], 0
.y1:	cmp word [my], 196
	jle .y2
	mov word [my], 196
.y2:
	pop ds
	pop ax
	pop bp
	retf

mx:	dw 0
my:	dw 0
keys:	dw 0
lastkey: db 0

times 510-($-$$) db 0
dw 0xAA55
