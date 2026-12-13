; soundtest.asm - the PCI sound cards' test program (nasm -f bin), built into
; a hard disk image by the test script. A boot sector loads seven more
; sectors with the BIOS and runs them. The program looks on PCI bus 0 for a
; sound card the way a driver does, by its class (04h, multimedia; 01h audio,
; an AC97, or 03h, Intel HD Audio), and plays a square wave through the one
; it finds by DMA: 48000 Hz, 16-bit stereo, 64 frames a period (750 Hz),
; +8000 and -8000. Nothing else in the program makes a sound.
;
;   AC97: the mixer's master and PCM volumes to 0 dB, a list of 32 buffer
;   descriptors on one buffer of 4800 frames, the PCM out channel run; the
;   last valid descriptor is kept one behind the current one, so it never
;   stops.
;   Intel HD Audio: out of reset, the codec's converter (node 2) given stream
;   1 and the format through the immediate command registers, the first
;   output stream descriptor pointed at a list of two descriptors on the
;   same buffer, run. Its registers are memory above 1 MiB, reached from
;   real mode through FS with a 4 GiB limit.
;
; At every BIOS tick it reads the card's position (AC97: the current
; descriptor and the samples left in it; HDA: the stream's link position) and
; then waits for the next tick with HLT. (A busy loop reading it was tried
; first: under QEMU each read of the HD Audio registers from real mode, which
; enters protected mode for an instant, cost so much of the host's time that
; the machine ran at 2 frames a second.)
;
; What it found is kept in memory at 0x600, where a test reads it:
;   +0   "SND1"
;   +4   the card's vendor and device id (dword; 0 when there is none)
;   +8   its PCI subclass (byte): 1 AC97, 3 Intel HD Audio, 0 none
;   +9   how far it got (byte): 1 found, 2 the codec answered, 3 playing
;   +12  the codec's id (AC97: vendor id registers 7Ch:7Eh; HDA: parameter 0
;        of node 0)
;   +16  BIOS ticks counted (dword)
;   +20  times the position read differed from the one before (dword)
;   +24  a checksum of those positions (dword)
; and drawn (320x200, 256 colours): rows 0-19 the BIOS tick count's low byte
; (time passes), rows 40-59 the stage as a colour, rows 80-99 the position
; changes' low byte.
; Written for these tests; free to distribute.
bits 16
cpu 686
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
R	equ 0x600			; the results
BDL	equ 0x1000			; the descriptor list (128-byte aligned)
BUFSEG	equ 0x2000			; the buffer: 0x20000
FRAMES	equ 4800			; frames in the buffer (0.1 s)

stage2:
	mov ax, 0x0013			; 320x200, 256 colours
	int 0x10
	mov di, R			; the results, zeroed
	mov cx, 0x20
	xor ax, ax
	rep stosw
	mov dword [R], 'SND1'

	; the square wave: 32 frames at +8000, 32 at -8000, both channels
	push es
	mov ax, BUFSEG
	mov es, ax
	xor di, di
	xor bx, bx			; the frame
.fill:
	mov ax, 8000
	test bx, 32
	jz .pos
	mov ax, -8000
.pos:
	stosw
	stosw
	inc bx
	cmp bx, FRAMES
	jb .fill
	pop es

	call find_card
	mov al, [R + 8]
	cmp al, 1
	jne .notac97
	call ac97_start
	jmp main
.notac97:
	cmp al, 3
	jne main
	call hda_start

main:
	mov al, [0x46C]
	mov [lasttick], al
	inc dword [R + 16]
	call draw
	call position			; eax, or carry when there is no card
	jc .wait
	cmp eax, [lastpos]
	je .wait
	mov [lastpos], eax
	inc dword [R + 20]
	mov edx, [R + 24]
	rol edx, 5
	xor edx, eax
	mov [R + 24], edx
.wait:					; until the next tick
	sti
	hlt
	mov al, [0x46C]
	cmp al, [lasttick]
	je .wait
	jmp main

; ---- PCI ----------------------------------------------------------------------
; pci_read: eax = the address (80000000h | bus << 16 | device << 11 | register)
; -> eax = the dword there
pci_read:
	push dx
	mov dx, 0xCF8
	out dx, eax
	mov dx, 0xCFC
	in eax, dx
	pop dx
	ret

; pci_write: eax = the address, ecx = the dword
pci_write:
	push dx
	mov dx, 0xCF8
	out dx, eax
	mov dx, 0xCFC
	mov eax, ecx
	out dx, eax
	pop dx
	ret

; the first device on bus 0 whose class is 04h and subclass 01h or 03h
find_card:
	mov ebx, 0x80000000
.dev:
	mov eax, ebx
	call pci_read
	cmp ax, 0xFFFF
	je .next
	mov [R + 4], eax
	lea eax, [ebx + 8]
	call pci_read
	shr eax, 16			; class, subclass
	cmp ax, 0x0401
	je .found
	cmp ax, 0x0403
	je .found
.next:
	add ebx, 0x800
	cmp ebx, 0x80010000
	jb .dev
	mov dword [R + 4], 0
	ret
.found:
	mov [R + 8], al
	mov byte [R + 9], 1
	mov [pcidev], ebx
	ret

; the command register: or cx into it (I/O 1, memory 2, bus master 4)
pci_enable:
	push cx
	mov eax, [pcidev]
	add eax, 4
	call pci_read
	pop cx
	and eax, 0xFFFF			; the status half is written as zeros
	or ax, cx
	mov ecx, eax
	mov eax, [pcidev]
	add eax, 4
	call pci_write
	ret

; ---- AC97 ---------------------------------------------------------------------
ac97_start:
	mov cx, 5			; I/O and bus master
	call pci_enable
	mov eax, [pcidev]		; BAR0: the mixer (NAM), I/O
	add eax, 0x10
	call pci_read
	and ax, 0xFFFE
	mov [nam], ax
	mov eax, [pcidev]		; BAR1: the bus master (NABM), I/O
	add eax, 0x14
	call pci_read
	and ax, 0xFFFE
	mov [nabm], ax
	mov dx, [nabm]			; out of cold reset
	add dx, 0x2C
	mov eax, 2
	out dx, eax
	mov cx, 1000			; the primary codec ready (global status bit 8)
.ready:
	mov dx, [nabm]
	add dx, 0x30
	in eax, dx
	test ax, 0x100
	jnz .isready
	loop .ready
	ret
.isready:
	mov byte [R + 9], 2
	mov dx, [nam]			; the codec's vendor id
	add dx, 0x7C
	in ax, dx
	shl eax, 16
	add dx, 2
	in ax, dx
	mov [R + 12], eax
	mov dx, [nam]			; master volume: 0 dB, not muted
	add dx, 0x02
	xor ax, ax
	out dx, ax
	mov dx, [nam]			; PCM out volume: 0 dB, not muted
	add dx, 0x18
	mov ax, 0x0808
	out dx, ax
	mov di, BDL			; 32 descriptors on the one buffer
	mov cx, 32
.bd:
	mov dword [di], BUFSEG * 16
	mov word [di + 4], FRAMES * 2	; in samples
	mov word [di + 6], 0
	add di, 8
	loop .bd
	mov dx, [nabm]			; PCM out: the list
	add dx, 0x10
	mov eax, BDL
	out dx, eax
	mov dx, [nabm]			; the last valid descriptor
	add dx, 0x15
	mov al, 31
	out dx, al
	mov dx, [nabm]			; run
	add dx, 0x1B
	mov al, 1
	out dx, al
	mov byte [R + 9], 3
	ret

; ---- Intel HD Audio -----------------------------------------------------------
hda_start:
	mov cx, 6			; memory and bus master
	call pci_enable
	mov eax, [pcidev]		; BAR0: the registers, memory
	add eax, 0x10
	call pci_read
	and eax, 0xFFFFFFF0
	mov [hda], eax
	mov ebx, 0x08			; GCTL: out of reset
	mov eax, 1
	call mmio_write32
	mov cx, 1000
.rst:
	mov ebx, 0x08
	call mmio_read32
	test al, 1
	jnz .out
	loop .rst
	ret
.out:
	mov eax, 0x000F0000		; codec 0, node 0: parameter 0, its id
	call verb
	jc .noanswer
	mov [R + 12], eax
	mov byte [R + 9], 2
	mov eax, 0x00270610		; node 2: stream 1, channel 0
	call verb
	mov eax, 0x00220011		; node 2: 48 kHz, 16 bits, 2 channels
	call verb
	mov eax, 0x0023B04A		; node 2: output amplifier, both sides, 0 dB
	call verb
	mov eax, 0x00370740		; node 3, the line out: output on
	call verb
	mov di, BDL			; two descriptors on the one buffer
	mov cx, 2
.bd:
	mov dword [di], BUFSEG * 16
	mov dword [di + 4], 0
	mov dword [di + 8], FRAMES * 4	; in bytes
	mov dword [di + 12], 0
	add di, 16
	loop .bd
	mov ebx, 0x118			; the first output stream (4): its list
	mov eax, BDL
	call mmio_write32
	mov ebx, 0x11C
	xor eax, eax
	call mmio_write32
	mov ebx, 0x108			; the buffer's length
	mov eax, FRAMES * 4 * 2
	call mmio_write32
	mov ebx, 0x10C			; the last valid descriptor
	mov ax, 1
	call mmio_write16
	mov ebx, 0x112			; the format
	mov ax, 0x0011
	call mmio_write16
	mov ebx, 0x100			; stream 1, then run
	mov eax, 0x00100000
	call mmio_write32
	mov ebx, 0x100
	mov eax, 0x00100002
	call mmio_write32
	mov byte [R + 9], 3
.noanswer:
	ret

; verb: eax = the command -> eax = the codec's answer; carry when none came
verb:
	push eax
	mov cx, 1000
.busy:					; wait while a command is out
	mov ebx, 0x68
	call mmio_read16
	test al, 1
	loopnz .busy
	pop eax
	mov ebx, 0x60
	call mmio_write32
	mov ebx, 0x68			; the answer is not valid yet; send
	mov ax, 3
	call mmio_write16
	mov cx, 1000
.wait:
	mov ebx, 0x68
	call mmio_read16
	test al, 2
	jnz .answer
	loop .wait
	stc
	ret
.answer:
	mov ebx, 0x64
	call mmio_read32
	push eax
	mov ebx, 0x68			; the answer taken
	mov ax, 2
	call mmio_write16
	pop eax
	clc
	ret

; ---- the card's position ------------------------------------------------------
; eax = where the card is (AC97: the current descriptor << 16 | the samples
; left in it; HDA: the link position); carry when no card plays
position:
	cmp byte [R + 9], 3
	jne .none
	cmp byte [R + 8], 1
	jne .hda
	mov dx, [nabm]
	add dx, 0x14
	in al, dx			; the current descriptor
	movzx ecx, al
	dec al				; keep the last valid one behind it
	and al, 31
	inc dx
	out dx, al
	mov dx, [nabm]
	add dx, 0x18
	in ax, dx			; the samples left in it
	shl ecx, 16
	movzx eax, ax
	or eax, ecx
	clc
	ret
.hda:
	mov ebx, 0x104
	call mmio_read32
	clc
	ret
.none:
	stc
	ret

; ---- memory above 1 MiB, from real mode ---------------------------------------
; FS is given a 4 GiB limit (protected mode for an instant), with interrupts
; off, before every access: the BIOS may put FS back to 64 KiB.
unreal:
	push eax
	lgdt [gdtr]
	mov eax, cr0
	or al, 1
	mov cr0, eax
	jmp short .pm
.pm:
	mov ax, 8
	mov fs, ax
	mov eax, cr0
	and al, 0xFE
	mov cr0, eax
	xor ax, ax
	mov fs, ax
	pop eax
	ret

; ebx = the register's offset; eax = its value
mmio_read32:
	cli
	call unreal
	add ebx, [hda]
	mov eax, [fs:ebx]
	sti
	ret
mmio_read16:
	cli
	call unreal
	add ebx, [hda]
	movzx eax, word [fs:ebx]
	sti
	ret
mmio_write32:
	cli
	call unreal
	add ebx, [hda]
	mov [fs:ebx], eax
	sti
	ret
mmio_write16:
	cli
	call unreal
	add ebx, [hda]
	mov [fs:ebx], ax
	sti
	ret

; ---- the picture --------------------------------------------------------------
draw:
	push es
	mov ax, 0xA000
	mov es, ax
	xor di, di
	mov al, [0x46C]
	mov cx, 320 * 20
	rep stosb
	mov di, 320 * 40
	mov al, [R + 9]
	add al, 1
	mov cx, 320 * 20
	rep stosb
	mov di, 320 * 80
	mov al, [R + 20]
	mov cx, 320 * 20
	rep stosb
	pop es
	ret

align 8
gdt:	dq 0
	dw 0xFFFF, 0			; a data segment: base 0, limit 4 GiB
	db 0, 0x92, 0xCF, 0
gdtr:	dw gdtr - gdt - 1
	dd gdt
pcidev:	dd 0
hda:	dd 0
lastpos: dd 0xFFFFFFFF
nam:	dw 0
nabm:	dw 0
lasttick: db 0

times 512*8-($-$$) db 0
