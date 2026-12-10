; disktest.asm - a boot sector that writes MIB mebibytes to the hard disk and
; reads some of it back (issue 761). Assembled by waterbox/run-gate.sh with
; nasm -DMIB=<n>.
;
; From LBA 2048 on it writes MIB * 2048 sectors with ATA PIO, 256 sectors to a
; WRITE MULTIPLE command in blocks of 16. Every sector holds a pattern made
; from its own LBA, except every eighth (LBA & 7 == 7), which is all zeros:
; the core keeps a zero sector without bytes of its own, and these must still
; read back as zeros. Then it reads four sectors back - the first, a zero one,
; one in the middle and the last - and compares each with what it wrote.
;
; The result is at 0000:0500 in the machine's RAM: 'P' when all four matched,
; 'F' when one did not, 'E' when the disk said error; and the sectors written,
; as a dword, at 0000:0504. The same letter is shown at the top left.
;
; Assembled with -DCHECKONLY it writes nothing and only reads the four sectors
; back: booted from a floppy beside a hard disk that Export Save Data wrote
; (issue 788), it says whether that disk holds what the writing run wrote.

BITS 16
ORG 0x7C00

%ifndef MIB
%define MIB 64
%endif
%define FIRST 2048
%define COUNT (MIB * 2048)
%define BUF 0x8000
%define WANT 0x8200

start:
	cli
	xor ax, ax
	mov ds, ax
	mov es, ax
	mov ss, ax
	mov sp, 0x7C00
	cld
	mov byte [0x500], 'W'
	mov dword [0x504], 0
	mov dx, 0x3F6           ; no interrupts from the disk: it is polled
	mov al, 0x02
	out dx, al
	; SET MULTIPLE MODE: 16 sectors a block
	mov dx, 0x1F6
	mov al, 0xE0
	out dx, al
	mov dx, 0x1F2
	mov al, 16
	out dx, al
	mov dx, 0x1F7
	mov al, 0xC6
	out dx, al
	call ready
%ifdef CHECKONLY
	mov dword [0x504], COUNT
	jmp readback
%endif
	mov ebp, FIRST
.command:
	mov al, 0               ; 256 sectors
	call address
	mov dx, 0x1F7
	mov al, 0xC5            ; WRITE MULTIPLE
	out dx, al
	mov bx, 16              ; blocks
.block:
	call drq
	mov cx, 16              ; sectors in a block
.sector:
	mov eax, ebp
	mov di, BUF
	call pattern
	mov si, BUF
	push cx
	mov cx, 256
	mov dx, 0x1F0
	rep outsw
	pop cx
	inc ebp
	loop .sector
	dec bx
	jnz .block
	call ready
	mov [0x504], ebp
	sub dword [0x504], FIRST
	cmp ebp, FIRST + COUNT
	jb .command
readback:
	; read back four sectors
	mov eax, FIRST
	call check
	mov eax, FIRST + 7
	call check
	mov eax, FIRST + COUNT / 2 + 3
	call check
	mov eax, FIRST + COUNT - 1
	call check
	mov al, 'P'
done:
	mov [0x500], al
	mov bx, 0xB800
	mov es, bx
	mov ah, 0x0F
	mov [es:0], ax
.halt:
	hlt
	jmp .halt

; check: reads sector eax into BUF and compares it with its pattern
check:
	push eax
	mov ebp, eax
	mov al, 1
	call address
	mov dx, 0x1F7
	mov al, 0x20            ; READ SECTORS
	out dx, al
	call drq
	mov di, BUF
	mov cx, 256
	mov dx, 0x1F0
	rep insw
	pop eax
	mov di, WANT
	call pattern
	mov si, BUF
	mov di, WANT
	mov cx, 256
	repe cmpsw
	jne .bad
	ret
.bad:
	mov al, 'F'
	jmp done

; address: LBA ebp, sector count al, drive 0, LBA mode
address:
	mov dx, 0x1F2
	out dx, al
	mov eax, ebp
	mov dx, 0x1F3
	out dx, al
	shr eax, 8
	inc dx
	out dx, al
	shr eax, 8
	inc dx
	out dx, al
	shr eax, 8
	and al, 0x0F
	or al, 0xE0
	inc dx
	out dx, al
	ret

; pattern: the 512 bytes of sector eax at es:di (es = 0)
pattern:
	push cx
	mov cx, 128
	mov edx, eax
	and edx, 7
	cmp edx, 7
	je .zeros
	imul edx, eax, 0x9E3779B1
.dword:
	mov [di], edx
	add edx, 0x01000193
	add di, 4
	loop .dword
	pop cx
	ret
.zeros:
	xor edx, edx
.zero:
	mov [di], edx
	add di, 4
	loop .zero
	pop cx
	ret

; ready: the disk not busy; ERR ends the test with 'E'
ready:
	mov dx, 0x1F7
.wait:
	in al, dx
	test al, 0x80
	jnz .wait
	test al, 0x01
	jnz error
	ret

; drq: the disk not busy and asking for (or offering) data
drq:
	mov dx, 0x1F7
.wait:
	in al, dx
	test al, 0x80
	jnz .wait
	test al, 0x01
	jnz error
	test al, 0x08
	jz .wait
	ret

error:
	mov al, 'E'
	jmp done

	times 510 - ($ - $$) db 0
	dw 0xAA55
