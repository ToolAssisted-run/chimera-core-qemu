; cdtest.asm - the CD drives' test program (nasm -f bin), built into a hard
; disk image by the test scripts. A boot sector loads seven more sectors with
; the BIOS and runs them. On every BIOS tick the program asks both drives of
; the secondary IDE channel (the first CD drive is its master, the second its
; slave) what a CD driver asks, through the ATAPI packet interface by
; programmed I/O, with the drive's interrupt off:
;   TEST UNIT READY; when that fails, REQUEST SENSE, and the sense key is
;   counted (2 NOT READY: no disc; 6 UNIT ATTENTION: the disc may have
;   changed);
;   when it succeeds, READ(10) of the volume descriptor (sector 16), of the
;   root directory it names, and of the file MARKER.TXT in it, whose first
;   byte is the disc's marker.
; What it found is kept in memory at 0x600 (the master) and 0x640 (the
; slave), so a test can read it from System RAM:
;   +0 the marker of the last successful read (0: none)
;   +1 the last result: 0 read, the sense key, 0xEE no MARKER.TXT, 0xFF the
;      drive did not answer (no drive)
;   +2 NOT READY answers (word)   +4 UNIT ATTENTION answers (word)
;   +6 successful reads (word)    +8 how many markers +16 holds (byte)
;   +16 every marker read, each time it differs from the one before (up to
;      32)
; and drawn (320x200, 256 colours):
;   rows 0-19     the BIOS tick count's low byte (time passes)
;   rows 40-59    the master's marker as a colour (x 0-39), the slave's
;                 (x 80-119)
;   rows 80-89    the master's NOT READY answers, 8 pixels each
;   rows 100-109  the master's UNIT ATTENTION answers, 8 pixels each
;   rows 120-139  the master's markers so far, 20 pixels each, in order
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
MASTER	equ 0x600
SLAVE	equ 0x640
BUF	equ 0x1000			; segment of the sector buffer (0x10000)

stage2:
	mov ax, 0x0013			; 320x200, 256 colours
	int 0x10
	mov di, MASTER			; the results, zeroed
	mov cx, 0x40
	xor ax, ax
	rep stosw
	mov dx, 0x376			; the channel's interrupt off (nIEN)
	mov al, 0x02
	out dx, al

main:
	mov al, [0x46C]
	mov [lasttick], al
	mov byte [cursel], 0xA0		; the master
	mov bx, MASTER
	call probe
	mov byte [cursel], 0xB0		; the slave
	mov bx, SLAVE
	call probe
	call draw
.wait:					; the next tick, busy
	mov al, [0x46C]
	cmp al, [lasttick]
	je .wait
	jmp main

; ---- what a CD driver asks: probe the drive [cursel], results at bx ----------
probe:
	mov si, pk_tur
	call atapi
	jnc .ready
	cmp al, 0xFF			; no answer at all: no drive
	je .result
	mov si, pk_sense		; why: the sense key
	call atapi
	mov al, 0xFF
	jc .result
	push es
	mov ax, BUF
	mov es, ax
	mov al, [es:2]
	pop es
	and al, 0x0F
	cmp al, 2
	jne .notnr
	inc word [bx+2]
.notnr:
	cmp al, 6
	jne .result
	inc word [bx+4]
.result:
	mov [bx+1], al
	ret
.ready:
	mov dword [pk_read+2], 0x10000000	; LBA 16, big-endian: the volume descriptor
	mov si, pk_read
	call atapi
	jc .fail
	push es
	mov ax, BUF
	mov es, ax
	mov eax, [es:156+2]		; the root directory's sector (little-endian)
	pop es
	call set_lba
	mov si, pk_read
	call atapi
	jc .fail
	push es				; find MARKER.TXT among its records
	mov ax, BUF
	mov es, ax
	xor di, di
.rec:
	mov cl, [es:di]			; the record's length; 0 ends the sector
	or cl, cl
	jz .nofile
	cmp dword [es:di+33], 'MARK'
	jne .next
	cmp word [es:di+37], 'ER'
	jne .next
	mov eax, [es:di+2]		; the file's sector
	pop es
	call set_lba
	mov si, pk_read
	call atapi
	jc .fail
	push es
	mov ax, BUF
	mov es, ax
	mov al, [es:0]
	pop es
	mov [bx], al			; the marker
	mov byte [bx+1], 0
	inc word [bx+6]
	movzx si, byte [bx+8]		; a new marker joins the list
	or si, si
	jz .add
	cmp [bx+15+si], al
	je .done
.add:
	cmp si, 32
	jae .done
	mov [bx+16+si], al
	inc byte [bx+8]
.done:
	ret
.next:
	xor ch, ch
	add di, cx
	cmp di, 2048
	jb .rec
.nofile:
	pop es
	mov byte [bx+1], 0xEE
	ret
.fail:
	mov [bx+1], al
	ret

; eax: a sector number, into pk_read's big-endian LBA
set_lba:
	bswap eax
	mov [pk_read+2], eax
	ret

; ---- one ATAPI packet command by programmed I/O --------------------------------
; si: the 12-byte packet; the data, if any, goes to BUF:0. Carry clear when
; the command succeeded. Carry set and al = 0xFF when the drive did not
; answer, al = 1 when it ended with an error.
atapi:
	push bx
	push es
	mov ax, BUF
	mov es, ax
	xor di, di
	mov dx, 0x176			; select the drive
	mov al, [cursel]
	out dx, al
	call wait_idle
	jc .noanswer
	mov dx, 0x171			; no DMA, no overlap
	xor al, al
	out dx, al
	mov dx, 0x174			; up to 2048 bytes a block
	out dx, al
	inc dx
	mov al, 0x08
	out dx, al
	mov dx, 0x177			; PACKET
	mov al, 0xA0
	out dx, al
	call wait_idle
	jc .noanswer
	test al, 0x08			; the drive wants the packet
	jz .noanswer
	mov dx, 0x170
	mov cx, 6
	rep outsw
.data:
	call wait_idle
	jc .noanswer
	test al, 0x01			; an error: the drive has a sense key
	jnz .error
	test al, 0x08			; data to take?
	jz .ok
	mov dx, 0x174
	in al, dx
	mov bl, al
	inc dx
	in al, dx
	mov bh, al
	mov cx, bx
	shr cx, 1
	mov dx, 0x170
	rep insw
	jmp .data
.ok:
	clc
	jmp .out
.error:
	mov al, 1
	stc
	jmp .out
.noanswer:
	mov al, 0xFF
	stc
.out:
	pop es
	pop bx
	ret

; the status once the drive is not busy, carry set if it never answers (a
; missing drive reads 0 with nothing to do, so the wait ends at once and the
; packet phase finds no DRQ)
wait_idle:
	mov cx, 4000
	mov dx, 0x177
.w:
	in al, dx
	test al, 0x80
	jz .ready
	loop .w
	stc
	ret
.ready:
	clc
	ret

; ---- the picture -----------------------------------------------------------------
draw:
	push es
	mov ax, 0xA000
	mov es, ax
	mov al, [0x46C]			; time
	xor di, di
	mov cx, 6400
	rep stosb
	mov di, 40*320			; the markers
	mov al, [MASTER]
	call block
	mov di, 40*320+80
	mov al, [SLAVE]
	call block
	mov di, 80*320			; NOT READY
	mov ax, [MASTER+2]
	call bar
	mov di, 100*320			; UNIT ATTENTION
	mov ax, [MASTER+4]
	call bar
	mov di, 120*320			; the markers so far
	xor si, si
.m:
	cmp si, 16
	jae .mdone
	mov al, [MASTER+16+si]
	push di
	mov bx, 20
.mr:
	push di
	mov cx, 20
	rep stosb
	pop di
	add di, 320
	dec bx
	jnz .mr
	pop di
	add di, 20
	inc si
	jmp .m
.mdone:
	pop es
	ret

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

; a white bar 10 rows high, 8 pixels for each of ax, at es:di
bar:
	mov cx, ax
	shl cx, 3
	cmp cx, 320
	jbe .fits
	mov cx, 320
.fits:
	mov bx, 10
.r:
	push di
	push cx
	mov al, 15
	rep stosb
	pop cx
	pop di
	add di, 320
	dec bx
	jnz .r
	ret

pk_tur:		db 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
pk_sense:	db 0x03, 0, 0, 0, 18, 0, 0, 0, 0, 0, 0, 0
pk_read:	db 0x28, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0
cursel:		db 0
lasttick:	db 0

times 512*8-($-$$) db 0
