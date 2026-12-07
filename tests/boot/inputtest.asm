; inputtest.asm - the program the test scripts build into a hard disk image
; and a floppy image (nasm -f bin). A boot sector loads seven more sectors
; with the BIOS and runs them. The program draws what it is given, so a test
; can see the keyboard, the mouse, the disk and the passing of time:
;   rows 0-19    one colour, the BIOS tick count's low byte (time passes)
;   rows 40-49   a white bar, 4 pixels for every key typed
;   rows 60-79   a block in the colour of the last key's scan code
;   rows 100-119 after R is typed: the first byte of the boot drive's first
;                sector, read again through the BIOS (it tells two floppies
;                apart after a swap)
;   rows 140-149 a bar as long as the Sound Blaster's interrupts so far
;                (mod 320), and the DMA controller's position on channel 1 is
;                read every loop into a checksum in memory, so when its
;                transfers happen is part of the machine's memory
;   a red 4x4 dot where the PS/2 mouse is, leaving a trail
; and it makes sound: the PC speaker on and off at 440 Hz, a note on the OPL3
; that starts and stops, and a Sound Blaster 16 playing a square wave from a
; buffer by DMA (auto-init, 8-bit, 22050 Hz). Between drawings it waits for
; the BIOS's next tick in a busy loop.
bits 16
org 0x7c00

stage1:
	cli
	xor ax, ax
	mov ds, ax
	mov es, ax
	mov ss, ax
	mov sp, 0x7c00
	sti
	mov [bootdrive], dl
	mov si, 4			; tries
.load:
	mov ax, 0x0207			; read 7 sectors
	mov bx, 0x7e00
	mov cx, 0x0002			; cylinder 0, sector 2
	mov dh, 0
	mov dl, [bootdrive]
	int 0x13
	jnc stage2
	mov ah, 0			; reset the drive and try again
	int 0x13
	dec si
	jnz .load
	hlt
	jmp $

bootdrive: db 0

times 510-($-$$) db 0
dw 0xAA55

; ---- stage 2, at 0x7e00 -------------------------------------------------------
stage2:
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
	call speaker_init
	call opl_init
	cli				; the Sound Blaster's IRQ 5 (vector 0x0D)
	mov word [0x0D*4], sb_irq
	mov word [0x0D*4+2], 0
	in al, 0x21
	and al, 0xDF
	out 0x21, al
	sti
	call sb_init

main:
	mov ah, 1			; a key waiting?
	int 0x16
	jz .nokey
	mov ah, 0
	int 0x16
	mov [lastkey], ah		; its scan code
	inc word [keys]
	cmp ah, 0x13			; R: read the boot drive's first sector again
	jne .nokey
	call reread
.nokey:
	call sound_tick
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
	mov al, [lastkey]
	call block
	mov di, 100*320			; the sector read back
	mov al, [sectorbyte]
	call block
	mov di, 140*320			; the Sound Blaster's interrupts
	mov bx, 10
.ib:
	push di
	mov ax, [sbirqs]
	xor dx, dx
	mov cx, 320
	div cx
	mov cx, dx
	mov al, 9
	rep stosb
	pop di
	add di, 320
	dec bx
	jnz .ib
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
	mov al, [0x46C]			; wait for the next tick, busy, reading the
	mov [lasttick], al		; DMA position all the time (a game that
.wait:					; polls, not one that halts)
	xor al, al
	out 0x0C, al
	in al, 0x02
	mov ah, al
	in al, 0x02
	xchg al, ah
	rol word [dmasum], 3
	xor [dmasum], ax
	mov al, [0x46C]
	cmp al, [lasttick]
	je .wait
	jmp main

; a 40x20 block of colour al at es:di
block:
	mov bx, 20
.row:
	push di
	mov cx, 40
	rep stosb
	pop di
	add di, 320
	dec bx
	jnz .row
	ret

; the boot drive's first sector to 0x0000:0x9000, its first byte kept
reread:
	push es
	xor ax, ax
	mov es, ax
	mov si, 4
.try:
	mov ax, 0x0201
	mov bx, 0x9000
	mov cx, 0x0001
	mov dh, 0
	mov dl, [bootdrive]
	int 0x13
	jnc .ok
	mov ah, 0
	mov dl, [bootdrive]
	int 0x13
	dec si
	jnz .try
	pop es
	ret
.ok:
	mov al, [0x9000]
	mov [sectorbyte], al
	pop es
	ret

; ---- sound ---------------------------------------------------------------------
speaker_init:
	mov al, 0xB6			; PIT channel 2, square wave
	out 0x43, al
	mov ax, 2712			; 1193182 / 440
	out 0x42, al
	mov al, ah
	out 0x42, al
	ret

opl_write:				; register ah, value al, bank 0
	push ax
	mov dx, 0x388
	xchg al, ah
	out dx, al
	inc dx
	mov al, ah
	out dx, al
	pop ax
	ret

opl_init:
	mov si, opl_table
.next:
	lodsw
	cmp ax, 0xFFFF
	je .done
	call opl_write
	jmp .next
.done:
	ret

; the speaker on for 9 ticks of every 32, the OPL3 note on for 12 of every 32
sound_tick:
	mov al, [0x46C]
	mov bl, al
	and al, 31
	cmp al, 9
	in al, 0x61
	jb .spk_on
	and al, 0xFC
	jmp .spk
.spk_on:
	or al, 3
.spk:
	out 0x61, al
	mov al, bl
	and al, 31
	cmp al, 12
	mov ax, 0xB011			; key off, block 4
	jae .opl
	mov ax, 0xB031			; key on
.opl:
	call opl_write
	ret

sb_wait_write:				; the DSP takes a byte when 0x22C bit 7 is clear
	mov dx, 0x22C
.w:
	in al, dx
	test al, 0x80
	jnz .w
	ret

sb_out:					; byte bl to the DSP
	call sb_wait_write
	mov al, bl
	out dx, al
	ret

sb_init:
	mov dx, 0x226			; reset the DSP
	mov al, 1
	out dx, al
	mov cx, 100
.d:	in al, 0x80
	loop .d
	xor al, al
	out dx, al
	mov cx, 0xFFFF			; wait for its 0xAA
.r:	mov dx, 0x22E
	in al, dx
	test al, 0x80
	jz .next
	mov dx, 0x22A
	in al, dx
	cmp al, 0xAA
	je .found
.next:	loop .r
	ret				; no Sound Blaster
.found:
	push es				; a square wave at 0x10000: 50 samples a period
	mov ax, 0x1000
	mov es, ax
	xor di, di
	mov cx, 4096
	xor bx, bx
.fill:	mov al, 0x40
	cmp bx, 25
	jb .lo
	mov al, 0xC0
.lo:	stosb
	inc bx
	cmp bx, 50
	jb .nb
	xor bx, bx
.nb:	loop .fill
	pop es
	mov al, 0x05			; DMA channel 1: mask, auto-init read, 0x10000, 4096
	out 0x0A, al
	xor al, al
	out 0x0C, al
	mov al, 0x59
	out 0x0B, al
	xor al, al
	out 0x02, al
	out 0x02, al
	mov al, 0x01
	out 0x83, al
	mov ax, 4095
	out 0x03, al
	mov al, ah
	out 0x03, al
	mov al, 0x01
	out 0x0A, al
	mov bl, 0xD1			; speaker on
	call sb_out
	mov bl, 0x41			; 22050 Hz
	call sb_out
	mov bl, 0x56
	call sb_out
	mov bl, 0x22
	call sb_out
	mov bl, 0xC6			; 8-bit, auto-init, output
	call sb_out
	mov bl, 0x00			; mono, unsigned
	call sb_out
	mov bl, 0xFF			; blocks of 2048
	call sb_out
	mov bl, 0x07
	call sb_out
	ret

opl_table:
	dw 0x0120, 0x2001, 0x4010, 0x60F0, 0x8077, 0x2301, 0x4300, 0x63F0, 0x8377
	dw 0xA098, 0xC030, 0xB031, 0xFFFF

; the Sound Blaster's interrupt: acknowledged, counted
sb_irq:
	push ax
	push dx
	push ds
	xor ax, ax
	mov ds, ax
	mov dx, 0x22E
	in al, dx
	inc word [sbirqs]
	mov al, 0x20
	out 0x20, al
	pop ds
	pop dx
	pop ax
	iret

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
sectorbyte: db 0
sbirqs:	dw 0
dmasum:	dw 0
lasttick: db 0

times 512*8-($-$$) db 0
