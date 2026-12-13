# QEMU as a Chimera core - plan and log

An x86 PC for Chimera (issue ToolAssisted-run/chimera#728), built from
upstream QEMU. The owner chose on 2026-12-05 to build it before any game was
named for it. The first milestone is the PC itself: one processor on TCG
(QEMU's software CPU) on Chimera's clock, a framebuffer picture, a keyboard
and a mouse, a hard disk or CD image as the user's file, and SeaBIOS.

## The answers a core request needs (2026-12-05)

- **A new core?** Yes. The xemu core is QEMU too, but an Xbox: its machine,
  firmware and patches are the Xbox's. This core copies its mechanisms and
  none of its machine.
- **Licence.** QEMU is GPL-2.0-only overall (files under LGPL-2.1, MIT and
  BSD). A binary package with the source and patches published is what the
  GPL allows. SeaBIOS and SeaVGABIOS are LGPL-3.0, and are the binaries QEMU
  itself ships in `pc-bios/`.
- **One thread on one clock?** Yes, as in xemu. `-icount shift=N,sleep=off`
  makes the machine's clock the instruction count; with icount QEMU refuses
  multi-threaded TCG (`accel/tcg/tcg-all.c`), so one round-robin processor
  thread runs the guest, and QEMU's other threads (the main loop, RCU) are
  miniBox's green threads in the sandbox. Record/replay refuses more than one
  CPU (`system/vl.c`), and so does this core: one processor.
- **The picture.** The machine's own framebuffer: the VGA card draws its
  memory into QEMU's console surface at the end of each frame, and pixman
  converts it to BGRA. Text mode, mode 13h and VESA modes all come out of the
  same path. No GPU.
- **A JIT?** TCG translates the guest's code into host code in memory miniBox
  makes executable. It uses no faults (QEMU's softmmu checks every access in
  code), and the code it emits depends on the host's CPU features only in
  instructions chosen, not in results. The translated code lives in invisible
  memory and is flushed after every load.
- **What the user brings.** Their disk or CD image. SeaBIOS travels in the
  package; nothing else is needed.
- **What CI can run.** A boot sector the test script assembles
  (`tests/boot/inputtest.asm`) proves the picture, the keyboard, the mouse,
  determinism and savestates. FreeDOS and TinyCore are free and are used
  locally; they are large downloads, so CI does not fetch them.
- **Impossible here, and not part of this:** VirtualBox and GPU passthrough
  (hardware virtualization and a real card's state cannot be in a savestate).

## Decisions (2026-12-05)

- **QEMU v11.1.4** (2026-11-28), the newest stable release: 11.2 was at rc3
  on the day, and 11.1.4 carries the 11.1 line's fixes. The xemu core is on
  10.2; nothing of the Xbox is needed here, so there was no reason to stay on
  its base. (chosen by the contributor building it)
- **The machine** is `pc-i440fx-11.1` by default, `pc-q35-11.1` as the
  `machine` setting: the 440FX and its PIIX IDE suit DOS, Windows 9x and
  older Linux, which are what a PC TAS is most likely to want; the Q35 is
  there for newer systems. Versioned names, so a later QEMU's defaults can
  never change a movie's machine.
- **The processor** is a Pentium III by default (`cpu`): period-correct for
  DOS and Windows 9x and enough for 32-bit Linux; `qemu64` and `core2duo`
  are there for 64-bit systems. QEMU's own default, `qemu64`, was not chosen
  because a Pentium III is closer to the machines PC games of that era were
  made for.
- **The speed** (`cpuSpeed`) is the icount shift: 250 million instructions a
  second by default (shift 2), 31 to 1000 as settings. What that costs is
  measured below.
- **The memory** is 128 MiB by default (`ramMiB`, 16 to 1024). FreeDOS's
  live CD warns at 64 that it cannot load all its packages.
- **The picture size**: the buffer is 2560x1600 (VBE's largest mode with
  16 MiB of video memory); the live size is whatever the card draws, 720x400
  for text mode, 640x400 for mode 13h (QEMU doubles it), the mode's own size
  for VESA. Shown at 4:3 (`virtualWidth` 640, `virtualHeight` 480).
- **Frames** are 60 a second of the machine's time, on an exact schedule of
  50,000,000 ns per three frames.
- **The calendar clock** is the `rtcStart` setting (a date and time in UTC,
  default 2000-01-01 00:00:00), passed as `-rtc base=...,clock=vm`.
- **Random numbers** the guest can ask for (RDRAND on processors that have
  it) come from `-seed 1`.
- **Input** is levels in, events out: the frontend says which keys are held,
  and at each frame boundary, with the machine paused, the driver sends the
  PS/2 keyboard the presses and releases that changed (releases, then
  modifier presses, then other presses). Sent with
  `qemu_input_event_send_impl`, because the ordinary call drops every event
  while the machine is paused. The mouse is relative: its movement in the
  frame, as two axes. Reset and Power (the ACPI button) are buttons.
- **Disks**: an image is opened read-only through `chimera-disk` (the xemu
  core's overlay without its pacing); every write goes into the machine's
  memory, in slabs of its own in the mmap arena (see "The disk's writes, kept
  in memory", 2026-12-09). Raw and qcow2 images; one hard disk (IDE primary master) and one
  CD drive (secondary master). No floppy yet (see "Not done").

## How the machine keeps time

From the xemu core, unchanged in idea:

- `-icount shift=N,sleep=off`: an instruction costs 2^N ns; an idle (halted)
  processor's clock jumps to the next timer.
- The frame boundary is a timer on the machine's clock. Its callback runs on
  the processor's thread and stops that thread at the exact instruction; the
  main thread completes the stop.
- **The machine starts paused** (`-S`), and the first frame starts it.
  `qemu_init` otherwise starts the processor while the driver still holds the
  locks it is about to drop, and natively the processor thread could run
  before the frame timer exists.
- **Warps only on HLT** (patch 0002, from xemu), and **not while the
  processor is being stopped**: without that second condition the main loop
  warped a stopped machine on to the next deadline after the frame boundary,
  and every frame ended up to 100 us late, on the governor's grid. Measured:
  machine time after 300 frames 5,000,100,000 ns before, 5,000,000,000 after.

What is new for the PC:

- **Disk requests complete at a machine time** (patch 0002). The read or
  write is done in the request itself (`block/file-posix.c` runs it in place
  instead of on a worker thread), and the completion is handed to the device
  by a timer on the machine's clock, `diskLatencyUs` after the request (0 by
  default: right after the instruction that asked). Upstream hands it to a
  bottom half, which the main loop runs at a moment the host picks. The xemu
  core delivered every request at the next frame boundary, which costs a
  frame per request; a BIOS reading a CD sector by sector would take minutes.
  A drain or a cancel delivers what is pending at once, as they cannot wait
  for a clock that does not move while they wait.
- **The ATA soft reset completes at the write** that asked for it, not in a
  bottom half (patch 0002; found by Randomno's QEMU core).
- **The reset and shutdown requests** the guest makes (the keyboard
  controller, port 0xCF9, a triple fault, ACPI) are handled by the frame loop
  as `qemu_main_loop` handles them (`qemu_main_loop_should_exit`, exported by
  patch 0002). A machine that powers off stays off (`-action
  shutdown=pause`) and shows black.
- **No kvmvapic.bin** (`-global apic-common.vapic=off`): the option ROM speeds
  up KVM, which is not here, and the native build found it beside the program
  while the sandbox did not, so their RAM differed from frame 60.
- **The governor** (xemu's short periodic timer whose tick lets the other
  green threads run) is 1 ms here, not 10 us; see the measurements.

## The patches

- `0001` the build: `system/chimera-driver.c` is main() of
  qemu-system-x86_64, `block/chimera-disk.c` is in `system_ss` (in `block_ss`
  the linker drops it and it never registers), the sandbox's system calls
  join the build.
- `0002` determinism: disk completions, the soft reset, warps, the state
  stream's offsets (xemu) and its wall-clock cut (Randomno's), the frame
  loop's hook into the reset and shutdown requests; since 2026-12-06 also
  the ISA DMA controller's and the AHCI controller's bottom halves (now
  timers on the machine's clock), a pending interrupt looked at by the next
  block (below), and the icount charge the port instructions use.
- `0003` the sandbox: stacks say they are stacks (`MAP_STACK`, xemu),
  smaller coroutine stacks and pool (xemu), translated code in invisible
  memory (xemu), surfaces allocated without shared memory (Randomno's).
- `0004` sound: the `none` backend keeps what the machine played, and the
  OPL3 joins the build.
- `0005` TCG: a write to a page holding code that misses the code takes no
  locks and no search (below).
- `0006` timing: an IN or OUT takes the machine `portAccessNs` (below).

Thread-local variables are not patched away, unlike in the xemu core:
miniBox now gives a guest with a TLS segment its own `%fs`, so QEMU's
`__thread` variables work as they are (`check-wbx.sh`: "declares PT_TLS;
%fs is the guest's own"; `wbx-tp-rewrite.py` lists 1858 thread-pointer loads
for an Intel Mac).

## The test script (2026-12-05)

`waterbox/run-gate.sh`, on the boot-sector test disk, 240 frames, with input
(A and Enter typed, the mouse moved right then up):

- `native:deterministic`: two native runs give the same picture and machine
  time every frame, the same RAM every 60 frames and the same state stream.
- `native == sandbox`: the same, between the native reference and core.wbx
  under miniBox.
- `input`: the picture counts two keys in the program's bar, shows the last
  key's colour and the mouse's trail; the run without input has none of them,
  and the frames before the first press are that run's.
- `savestate:rerecord`: a state saved and loaded around every frame.
- `savestate:session`: a state saved after frame 120 by one process and
  loaded by another runs frames 120-239 as the straight run did.
- `DOS:freedos`, `LINUX:linux`: a free system's CD, booted in both builds,
  compared frame for frame (SKIP without `QEMU_DOS_ISO` / `QEMU_LINUX_ISO`).

What the boot sector does not stand in for (docs/gates.md, E): a protected
mode system, DMA disk transfers, a guest that uses the disk heavily. The
FreeDOS and Linux legs cover those, and they do not run in CI.

Every leg was broken on purpose once (2026-12-05) and seen to fail: with the
keyboard's events never sent, `input` failed and the others passed; with the
frame counter moved to memory no savestate carries, `savestate:session`
failed (the process that loaded the state started its frame schedule again)
and `savestate:rerecord` did not, which is what that leg cannot see. The
`native == sandbox` leg failed for real before `kvmvapic.bin` was taken out
(RAM differed from frame 60). The frontend's `engine:movie` failed for real
while its movie held no keys (a bug in the test), against run-wbx's run that
typed them.

## The frontend test (2026-12-05)

`waterbox/tests/run-frontend.sh`, on the same disk:

- `engine:movie`: a project made by `chimera-run --new-project` from the disk
  and a movie typing A and Enter and moving the mouse, played by
  `chimera-run`: System RAM after 240 frames is run-wbx's with the same input.
- `window:boot`: the project without a movie, opened in Chimera's window
  (`--headless`) and run by `tests/frontend.lua`: the first MiB of System RAM
  after 240 frames is run-wbx's.
- `keybinds`: the window's bindings are the package's (110 keys and buttons,
  2 axes).

Chimera's contract tests (`test-packages`) pass on the package.

## Speed (2026-12-05)

Frames a second of the sandbox (`run-wbx --timing 600`, one host core of
jaffanator01, a shared machine), at the default 250 million instructions a
second, 128 MiB, governor 1 ms. 60 is real time.

| Guest, phase | frames a second |
|---|---|
| the boot-sector test (halts between ticks) | 163 |
| FreeDOS 1.4 live CD: SeaBIOS and ISOLINUX loading its menu (frames 0-599) | 26.6 |
| FreeDOS: the menu waiting for its 50 s timeout (600-2999) | 155 |
| FreeDOS: booting from memdisk (3000-3599) | 3.4 |
| FreeDOS: at the `D:\>` prompt, doing nothing (3600-4799) | 4.6 |
| TinyCore 17 Core (32-bit): ISOLINUX loading the kernel (0-599) | 16.2 |
| TinyCore: the `boot:` prompt waiting (600-1799) | 158 |
| TinyCore: the kernel booting (1800-2399) | 19.3 |
| TinyCore: init, then the shell (2400-2999) | 108 |
| TinyCore: at `tc@box:~$`, doing nothing (3000-3599) | 163 |

A slower processor is a faster run where the guest is busy: at 62 million
instructions a second FreeDOS's first 600 frames run at 128 frames a second,
its boot at 9.4 and its idle prompt at 17.9 (against 26.6, 3.4 and 4.6 at
250); the waiting phases stay at 156.

The native reference runs at the same speeds (FreeDOS, 3600 frames: 235 s
native, 234 s sandbox), so the time is QEMU's, not the sandbox's.

**Where DOS's time goes.** Stack samples of the processor's thread (gdb,
natively) while FreeDOS boots are nearly all in `tb_gen_code` and in
`notdirty_write` -> `tb_invalidate_phys_range_fast`: DOS keeps code and data
on the same 4 KiB pages, so every write to such a page takes TCG's slow path
(the page holds translated code), and writes that do hit code throw
translations away to be made again. That is how TCG handles code that is
written to; a guest that halts when idle (Linux, the menus) does not pay it,
and a DOS prompt that polls the keyboard pays it on every loop. Making it
cheaper means changing TCG's handling of written code pages; it is the next
piece of work for a DOS game.

**The governor.** xemu's 10 us tick was 100 us here at first. Natively a
tick is a hand-off between threads, and 100 us cost 9.5 frames a second on
the boot-sector test where 1 ms gives 164 and none gives 175; the three
gave the same machine (identical frame logs over 300 frames). In the sandbox
the difference is small (FreeDOS's menu: 140, 155, 158 frames a second at
100 us, 1 ms, none). It stays at 1 ms: its yield is what lets the sandbox's
main thread run between frame boundaries.

**Linux and memory.** With 64 MiB TinyCore's kernel found no init (its
initrd did not unpack), deterministically in both builds; with 128 MiB it
reaches its shell by frame 3000, which is one reason the default is 128.

## Not done yet

- **Sound.** No sound card is in the machine (the package gives silence).
  The PC speaker, a Sound Blaster 16 or an AC97 each need their output on the
  machine's clock, as the xemu core's APU does.
- **Floppy disks.** The floppy controller moves its data by ISA DMA in a
  bottom half (`hw/dma/i8257.c`), which runs at a host moment; it needs the
  same treatment as the disk completions before a floppy slot is offered.
- **DOS speed** (see above): TCG's handling of written code pages.
- **Windows, macOS, aarch64.** The package declares Linux, Windows and an
  Intel Mac (`runsOn`), as the xemu core does, but has only run on Linux.
  No aarch64 build.
- **A game.** No commercial game has been run; none is named for this core
  yet (issue 728). FreeDOS 1.4 and TinyCore 17 are the systems tried.
- **Lag frames.** Not reported: a PC's keyboard interrupts the guest, so
  "the guest did not read its input this frame" means little; the core says
  nothing rather than something misleading.
- **The Q35 machine, the Cirrus card and the Bochs display** are not in the
  test script. Tried once natively on the boot-sector disk (120 frames): Q35
  and Cirrus show its mode 13h picture; the Bochs display, which has no VGA
  modes, shows a blank 1280x800 surface, as it should for a guest without a
  driver for it.
- **A tool's write to System RAM** goes through the domain's pointer and does
  not invalidate translated code on that page.

## Sound and floppy (2026-12-06)

The owner decided on 2026-12-06 not to publish before the machine has sound
and a floppy drive, to keep MIT for this repository's own files, and to keep
250 million instructions a second as the default.

**Sound.** The `sound` setting: a Sound Blaster 16 (port 0x220, IRQ 5, DMA 1
and 5) with an OPL3 (default), the OPL3 alone (an AdLib card at 0x388), or
the PC speaker alone; the speaker is there in every case.

- The OPL3 is a device of this repository (`waterbox/chimera-opl3.c`) over
  Nuked OPL3 1.8 (`waterbox/opl3`, LGPL-2.1-or-later). QEMU's own `adlib`
  is an OPL2 and renders a whole audio period (10 ms) at a time with all its
  register writes applied first; this one renders up to the machine's
  present moment before each write, so a note starts at the sample its write
  happened at. Its status register's timers run on the machine's clock (80
  and 320 us steps), which is how DOS programs detect an AdLib card. Its low
  status bits read 0, as an OPL3's do. Nuked OPL3 uses integer arithmetic
  only.
- The sound leaves QEMU through its `none` backend at 44100 Hz stereo, which
  takes the mix at the machine's pace (QEMU counts the bytes it may take by
  the virtual clock). Patch 0004 makes it keep them, in a FIFO in machine
  memory. At each frame's end the driver runs the audio layer once more, so
  everything up to that instant is mixed, and takes exactly 735 frames (44100
  / 60); a frame short of them repeats the last one, frames left over wait for
  the next. It is taken every frame whether anybody asks for it or not,
  because taking it runs the sound cards' callbacks.
- **The ISA DMA controller** (`hw/dma/i8257.c`) went on with an unfinished
  transfer in an idle bottom half, which the main loop runs at a host moment.
  Patch 0002 makes that a timer 1 ms of machine time later. The Sound
  Blaster tops its buffer up there; the floppy finishes its transfers in the
  first run, inside the guest's own I/O instruction.
- The PC speaker is QEMU's: at every audio period it reads the PIT's channel
  2 and plays a square wave of that frequency, so a speaker turned on and off
  faster than 10 ms (sampled sound through the speaker) is not reproduced.

**Floppy.** The `floppy` slot takes up to 16 images; the first is in drive A
at power-on, and the Floppy Swap button puts the next one in (after the last,
the first again). Every image is opened once, at power-on, with its own
overlay, so what the guest wrote to a disk is still there when the disk comes
back; which disk is in the drive is machine memory, so a load puts the
state's disk back. The drive's type follows the first image's size (5.25
inch for 360 KiB and 1.2 MiB, 2.88 MiB for those, otherwise 3.5 inch 1.44
MiB). `bootOrder` has a new default, `auto`: the floppy when the project has
one, then the hard disk, then the CD; and a new value, `floppy-first`.

**The AHCI controller** (the Q35's SATA) looked at the next command in a
bottom half after each command; patch 0002 makes that a timer at the same
machine instant.

**The test program** is now two stages: the boot sector reads seven more
sectors through the BIOS (from a floppy: by DMA) and runs them. Beside what
it drew before, it plays the speaker (440 Hz, on 9 ticks of every 32), a
note on the OPL3 (on 12 ticks of 32) and a square wave on the Sound Blaster
16 (8-bit auto-init DMA at 22050 Hz), and after R it reads the boot drive's
first sector again and shows its first byte as a colour. New legs:

- `sound`: every frame has 735 stereo frames; the speaker, the OPL3 and the
  Sound Blaster are each heard; the three `sound` settings give three
  different streams; native == sandbox. (Legs 1, 2 and both savestate legs
  compare every frame's sound too: it is in the frame log.)
- `floppy`: the program boots from a 1.44 MiB floppy, native == sandbox;
  with Floppy Swap pressed at frame 150 and R at 180 it shows the second
  floppy's first byte (yellow, 0x2C), without the swap its own (0xFA, black
  in the VGA's palette), and the frames before the swap are the same.

**The test program polls** since 2026-12-06: between drawings it waits for
the BIOS's next tick in a busy loop, reading the DMA controller's position on
channel 1 into a checksum in memory, and it counts the Sound Blaster's
interrupts. A program that halts gave every leg a pass with the ISA DMA
controller put back on upstream's idle bottom half: the bottom half ran while
the processor was halted, where nothing could see when. With the polling
program the same broken build failed `native:deterministic` and `native ==
sandbox` (RAM from frame 60), and the build as committed passes.

## A pending interrupt waited for the next exit (2026-12-06)

With the polling program, `savestate:rerecord` failed: a state saved and
loaded around every frame left two bytes of RAM (the DMA checksum) unlike
the straight run's from frame 90, the first frame the mouse moved. Tracing
the interrupts showed the mouse's IRQ 12, raised at the frame's start, taken
1 us after the start in the run that had loaded a state and 743 us after it
in the straight run. Calling only `StateLoaded` before every frame, with no
load (`run-wbx --flush-every-frame`), did the same as the loads; loading
without `StateLoaded` (`--no-state-loaded`) did not. So it was the
translated code being thrown away.

The cause is in QEMU's `cpu_handle_interrupt`: x86 takes one request a call
(here an APIC poll, then the PIC's interrupt), and clears the exit flag
first. What is left pending is seen only when execution comes back to that
function, which chained blocks never do: with warm translated code the
interrupt waited for the next deadline, with freshly translated code it was
seen after the first block. Patch 0002 sets the exit flag again when a
request is still pending after one was taken, so the next block looks.
After it, rerecord and session pass; before it, the leg failed (that is its
negative control).

## The time a port access takes (2026-12-06)

With the polling program the machine ran at 0.9 frames a second, natively
and in the sandbox: under icount an IN or OUT ends its block, takes the big
lock and costs about a microsecond of the host's time, while it costs the
machine one instruction's time (4 ns at 250 MIPS), so a loop reading a port
ran about a million times a frame. A real PC's ISA bus takes about 1 us for
each. The `portAccessNs` setting (default 1000) charges an IN or OUT that
much machine time, taken from the processor's budget so the clock never
passes the next deadline (patch 0006). The polling program then runs at 60
to 67 frames a second, and a loop reading the VGA's retrace bit runs as
often as on a PC. It is part of the machine: 0 is upstream's behaviour.

## TCG's written code pages (2026-12-06)

Stack samples of FreeDOS booting were in `notdirty_write` ->
`tb_invalidate_phys_range_fast`, `page_collection_lock` and `q_tree_lookup`.
Every write to a 4 KiB page that holds translated code goes through that
path, and before looking at whether it touched code, QEMU took the page
locks (building a tree of pages for it) and searched every translated block
for the one running (`tcg_tb_lookup`). DOS keeps data beside code, so most
such writes touch no code. Patch 0005 checks the page's blocks for an
overlap first, without the locks (with one processor thread nothing else
changes them), and looks up the running block only when a write does hit
code.

FreeDOS's live CD, 4800 frames in the sandbox, frames a second, on
jaffanator01 with nothing else on the heavy slots (`heavy-alone.sh`), all
with the sound card on:

| | menu loading (0-599) | memdisk boot (3000-3599) | `D:\>` prompt (3600-4799) | 4800 frames |
|---|---|---|---|---|
| without patch 0005 | 63.7 | 7.0 | 8.2, 7.9 | 258 s |
| with patch 0005 | 109.2 | 7.8 | 16.6, 15.3 | 172 s |
| with 0005, `portAccessNs` 0 | 88.4 | 8.9 | 20.3, 20.0 | 147 s |

(2026-12-05, before the port cost and patch 0005, without sound: 26.6, 3.4,
4.6.) The idle prompt doubles; the boot gains a little: what is left there
is code really being rewritten and translated again. The port cost makes
FreeDOS's own prompt a little slower (its idle loop reads few ports, and
the boot ends at a different moment) and the polling program 70 times
faster; it stays at 1000 because that is what the hardware did.

## Windows 98 and Windows XP, tried (2026-12-07)

Issue 728's requester wants SMBX-38A on Windows XP and SMBX2 on Windows 7.
Two data points from the owner's local discs (never in the repository), in
the sandbox at 250 MIPS, Cirrus card, Sound Blaster 16:

- **Windows 98 SE** from an installed 2 GB disk image made under DOSBox-X:
  at its desktop (a dialog about the clock) within 3600 frames; 36 frames a
  second over the 3600 (26 in the first 600, about 40 after). Not compared
  with the native build.
- **Windows XP Home SP3**, the setup CD, 512 MiB: setup's text mode loads its
  drivers from the CD in the first 600 frames (5.8 frames a second) and shows
  its welcome screen; 50, 44, 30, 37, 37 frames a second over the next 3000
  (waiting at the screen). Setup was not taken further. No Windows 7 disc is
  here.

## On Windows (2026-12-07)

The package of commit 4e26af2 through Chimera's own `chimera-run.exe`
(built for Windows x86-64 from Chimera main), on Windows 11 Home in a KVM
VM on jaffanator01, against Linux's `chimera-run` on the same projects:
System RAM at the end the same, byte for byte, for the test program from
the hard disk with a movie typing and moving the mouse (240 frames, 5 s),
from two floppies with a swap (240 frames, 3 s), and TinyCore 17 from its
CD (3600 frames, 23 s on the VM, 33 s on Linux). Chimera's window was not
run on Windows (no Qt for Windows is built here). Not run on macOS.

## Several CDs and a second CD drive (2026-12-09)

Issue ToolAssisted-run/chimera#760: a game on two or more CDs could not be
installed, because a project held one CD image. The owner decided on
2026-12-09 to build it now (user-decided, 2026-12-09).

- **The `cdrom` slot takes up to 16 images**, as the `floppy` slot does. The
  first is in the first CD drive at power-on; the new **CD Swap** button (the
  last button, after Floppy Swap, so the order of the others is unchanged)
  puts the next one in, and after the last the first again. Which disc is in
  the drive is machine memory, so a savestate puts its own disc back.
- **What the guest sees.** A swap is what a person changing a disc does, at
  the frame boundary: the tray opens, the disc comes out, the next goes in,
  the tray closes (`qmp_eject` with force, `blk_insert_bs`,
  `qmp_blockdev_close_tray`: the steps of QEMU's own `change` command). QEMU's
  ATAPI drive then answers the guest's next command NOT READY (medium not
  present) and the one after UNIT ATTENTION (medium may have changed), and
  GET EVENT STATUS NOTIFICATION reports new media; DOS, Windows and Linux CD
  drivers look for exactly these. A tray the guest locked is opened anyway:
  the button is the person's hand, and a press that did nothing would be a
  movie input with no effect.
- **Every image stays open for the machine's whole life.** The first is
  opened by `-drive` as before; the others are opened at power-on beside it,
  and the first is held too, so taking a disc out never closes it. That is
  needed, not only convenient: the hard disk's overlay can keep a sector as a
  mirror of a CD's sector (`chimera-disk.c`) and reads it from that CD's node
  later, whichever disc is in the drive by then.
- **A second CD drive** (the secondary IDE channel's slave on the 440FX, the
  third SATA port on the Q35) exists only when the new `cdrom2` slot holds a
  disc. The slot is offered once the project has a CD (`exposedWhen`). It has
  one image and no swap button: it is for installers that want two drives,
  which is rare, and it cost one slot and one `-device`. (chosen by the
  contributor building it)
- **Existing projects keep their machine.** A project with one CD (or none)
  gives QEMU the same arguments as before; the new code runs only with two
  CDs or a disc in the second drive.

The test program `tests/boot/cdtest.asm` talks to both drives of the
secondary IDE channel as a CD driver does (ATAPI packets by programmed I/O):
on every BIOS tick TEST UNIT READY, REQUEST SENSE when that fails, and when
it succeeds the volume descriptor, the root directory and the first byte of
MARKER.TXT. It keeps what it found at 0x600 and 0x640. The discs are made by
`waterbox/tests/make-iso.py` (ISO 9660, one file, every date 2000-01-01, so
the same arguments give the same bytes).

New legs:

- `cdrom` (test script): the program reads disc A; CD Swap at frames 100 and
  170 makes the drive answer NOT READY once and UNIT ATTENTION once each
  time (2 and 2, against 0 and 0 without the swaps), and the program reads B,
  then A again. Native == sandbox; the frames before the first swap are the
  run without it; a state saved and loaded around every frame, and one saved
  at frame 135 and loaded by another process, give the straight run's frames
  and RAM. A project with a disc in the second drive has a slave that reads
  disc C while the master reads A; without it there is no slave.
- `engine:cdswap` (frontend test): a project made by `chimera-run
  --new-project` from the program's disk and two discs, with a movie
  pressing CD Swap twice, played by `chimera-run`: System RAM after 240
  frames is run-wbx's, and the program read A, B, A.

Negative controls (2026-12-09), each built and run once: with the disc
changed under the guest without the tray, the program still read A, B, A but
the drive never answered NOT READY or UNIT ATTENTION (0 and 0), and `cdrom`
failed; with which disc is in the drive kept in memory no savestate carries
(`CHIMERA_INVISIBLE`), the process that loaded the state at frame 135 put the
wrong disc in at the second swap and `cdrom` failed, while the state saved
and loaded around every frame passed, which is what that part cannot see;
with the button doing nothing, `engine:cdswap` failed (the program read only
A). Every other leg passed under each break.

**Existing projects keep their machine.** The published package (nightly
2026-12-07, b5a11d4) and this one, run by run-wbx on the same projects:
every frame's picture, machine time and sound, RAM every 60 frames and
System RAM at the end the same for the test program's hard disk with typing
and the mouse (240 frames), two floppies with a swap (240), the hard disk
with TinyCore 17's CD in the drive (600), TinyCore booting from its CD (3600)
and the same on the Q35 (2400).

**Linux sees the change** (TinyCore 17, local only, not in CI): booted from
the first drive with two test discs after it and a third disc in the second
drive, CD Swap at frame 3100 and 3600 and commands typed after each. `mount
/dev/sr0` then `cat` printed disc A's MARKER.TXT after the first swap and disc
B's after the second (with the old mount taken down), and `/dev/sr1` showed
disc C. The same on the 440FX (IDE) and the Q35 (SATA); native == sandbox
over 4700 frames, and a state saved at frame 3400 and loaded by another
process ran on as the straight run did, on both. Windows was not tried: no
Windows disc was used here, so that Windows notices the new disc rests on
its drivers asking what Linux's do.

## The disk's writes, kept in memory (2026-12-09, issue 761)

Issue 761: installing Windows XP at 500 MHz and 256 MiB, then the East Asian
and complex-script language files from Control Panel, stopped the core with
miniBox's "arena exhausted", and on Windows took Chimera down with it. The
greenzone (Chimera's stored frames) had nothing to do with it: the arena is
the core's own memory, the mmap part of `memoryLayoutMiB`.

**What happened.** Every sector the guest writes is kept in the machine's
memory (`chimera-disk`, which never writes the image). A chunk of 64 KiB got
its bytes from `g_malloc0`, so the writes lived on musl's heap: they filled
its 512 MiB brk part, and musl then grew the heap with mmap'd pieces whose
size doubles each time. With the reporter's project replayed and the
language files installed by keyboard from the desktop it reached, the old
core asked for a piece of 512 MiB when the arena had 402 MiB free in pieces
of at most 385 MiB, the same numbers as the reporter's log. GLib's failed
allocation ends in a breakpoint instruction, which the sandbox does not take
as the core's death: on Linux the whole `chimera-run` died of SIGTRAP, and on
Windows Chimera itself.

**What changed.**

- The overlay's bytes are carved from slabs of 32 MiB mapped from the arena,
  in order, never given back (the overlay only grows). No doubling pieces,
  and a slab's pages stay the sandbox's fresh zero pages until a sector in
  them is written, so a sector never written costs no memory and is in no
  savestate (`g_malloc0` wrote all 64 KiB of a chunk at once).
- A whole sector of zeros is kept as "zeros", with no bytes.
- The mmap arena is 6144 MiB, was 1792. The rest of the layout is as it was;
  the brk heap now holds GLib and QEMU's own allocations only.
- When the slabs cannot be had, the core says so and ends:
  "The machine's hard disk writes kept in memory reached N MiB, and the core
  has no memory left for more. A savestate from before this still loads." It
  does not refuse the write instead: a disk that fails writes would be a
  machine that lies to its guest.
- GLib's fatal errors end the core with an abort after saying the message
  (`chimera_glib_fatal` in the driver), which the sandbox reports as the
  core's death with its words, instead of a breakpoint that killed the
  frontend.

**Why this and not the others.** A larger arena alone would have kept musl's
doubling: its next pieces were 512 MiB and then 1 GiB, wasted until written.
An arena holding the disk at its own offsets would need an arena as large as
any image a project might bring. Keeping one copy of sectors written twice
(deduplication) would hash every write for a gain nobody measured; not done.
What a guest wrote is the machine, so it is in every whole savestate whatever
the layout: that does not change here, and the slabs make it a little smaller.

**The size.** 6144 MiB holds the machine's RAM (up to 1 GiB), QEMU's own and
about 5 GiB of written disk at 1 GiB of RAM, so the reporter's 4 GB disk fits
written end to end. Address space costs nothing until used; miniBox's
bookkeeping is about 40 bytes a page of the block, measured as 43 MB more
peak memory for run-wbx, and a whole savestate's two page arrays grow from
1.5 to 3.7 MB. On Windows a block over 4 GiB is made of pieces (miniBox),
as the PS3 core's is.

Measured (jaffanator01, chimera-dev; the reporter's project, the published
package b5a11d45 against this one, the same CD image and blank disk by hash):

| | published core | this core |
|---|---|---|
| savestate at frame 62000 | 1.14 GB | 998 MB |
| savestate at the movie's end (105198) | 1.61 GB (frame 105000) | 1.58 GB |
| the language files installed from there | arena exhausted, SIGTRAP, about 3200 to 6200 frames in | done; savestate 1.86 GB; 1280 MiB of overlay chunks said |
| then Yes to the restart it asks for | - | back at the desktop with the language bar, 7029 frames on; savestate 1.85 GB |

The rows for this core were measured from savestates of a build before the
second CD drive (#760) was merged; after the merge the same core ran the
whole movie, the language files and the restart in one run from frame 0
(128717 frames, 62 minutes on a loaded machine): the same picture at the
restart question, the desktop after, savestate 1.85 GB.

The disk test program (`tests/boot/disktest.asm`, 160 MiB) in run-wbx with
the old arena and the new: 19.5 to 20.5 s for 600 frames either way, peak
memory 307 MB and 351 MB.

The test script has two new legs. disk:writes writes 160 MiB (every eighth
sector zeros), reads four sectors back, native == sandbox, and a state saved
a quarter of the way and loaded in another process reads them back too.
disk:full gives run-wbx a 256 MiB arena (`--layout`) and 600 MiB to write,
and wants the core's words. On Windows 11 Home in a KVM VM, `chimera-run.exe`
ran the 160 MiB program as a project with this package (a block over 4 GiB,
so made of pieces there): 'P', and System RAM byte for byte Linux's. Broken on purpose: with the overlay on the heap
again, disk:full fails (the core dies with GLib's message and no word of the
disk); with every whole sector taken for zeros, disk:writes reads back 'F'.

## Export Save Data: the hard disk (2026-12-10, issue 788)

Issue 788 asked for a way to take what the machine wrote to its hard disk
out of Chimera, for example to keep an installed system or move it to
another project.

**What it writes (user-decided, 2026-12-10).** Emulator > Export Save Data
writes the hard disk the project attached, with everything the machine wrote
to it, in the image's own format, under the project's name for it. A raw
image (`.img`, `.raw`, `.hdd`) comes out raw; a qcow2 image comes out a
qcow2. The project's file is never changed.

**How.** The machine never writes the image: every sector it writes stays in
memory, in `chimera-disk` (above, issue 761). That layer sits between the
image's format driver (raw or qcow2) and the file, so what it holds are the
FILE's bytes. The export reads the file and lays every sector the overlay
holds over it (`chimera_disk_export_read` in `waterbox/chimera-disk.c`): a
sector written is copied, a sector of zeros is zeros, a sector copied from
another image is read from that image. For a qcow2 this gives a qcow2 with
QEMU's own tables, grown where QEMU grew it, so no conversion is needed and
no "raw instead" fallback was needed either. The tables are complete at
every frame's end, because every frame ends with `vm_stop`, which flushes
every disk (`bdrv_flush_all`, `system/cpus.c`). The export uses only the
system's `open` and `pread` on the files, and never QEMU's block layer, so
exporting between two frames changes nothing in the machine.

The core gives Chimera one file, the hard disk, through the save data
exports (`GetSaveDataFileCount`, `...Name`, `...Size`). A disk of gigabytes
is not in memory as one block, so `GetSaveDataFileBuffer` answers null and
Chimera reads it 1 MiB at a time with `ReadSaveDataFile` into a 4 MiB buffer
the core keeps for it (`GetSaveDataScratch`). The menu item is miniBox's
ready-made Export Save Data window, as in the other cores. A machine with no
hard disk exports nothing. Floppies are not exported.

**Giving it back (chosen by the contributor, 2026-12-10).** No new slot. The
exported image goes back in the Hard disk slot of a project, as any image
does, after it is taken out of the zip the window writes. A save data slot
would not work here: Chimera opens a zip given to a save slot into memory
and refuses one over 256 MB (Chimera's docs/save-data.md), and a hard disk
with a system on it is gigabytes.

**Over 2 GiB.** The window writes a zip, and miniBox's zip has no zip64, so
it refuses a file over 2 GiB (`waterbox_windows.h`). zip64 is to be added
to miniBox's window (user-decided, 2026-12-10), in miniBox's own change;
until this core is built with it, a larger disk is exported with
`chimera-run --export-savedata`, which writes the files as they are.

**Tests.** The disk test program (`tests/boot/disktest.asm`) writes a
pattern made from each sector's number, every eighth sector zeros, from
sector 2048 on; `-DCHECKONLY` builds it to only read the pattern back.
`waterbox/tests/check-export.py` checks an exported raw image sector by
sector: the pattern where the program wrote, the original's bytes
everywhere else.

- `savedata:raw` (test script): 8 MiB written to a blank 64 MiB raw disk in
  120 frames, then exported. The export is the disk with the writes and
  nothing else changed, the native reference exports the same bytes, and the
  project's file has the same sha1 as before. The export, given as the hard
  disk of another project with the reading program on a floppy, reads back
  all 16384 sectors.
- `savedata:qcow2` (test script): the same disk converted to qcow2 by
  qemu-img (393216 bytes). The export is a qcow2 of 8781824 bytes that
  `qemu-img check` finds no error in; converted back to raw it holds the
  writes over the original. Native and sandbox exports are the same bytes.
  It says SKIP without qemu-img (the qemu-utils package).
- `engine:savedata` (frontend test): the 64 MiB disk as a project, played
  120 frames by `chimera-run --export-savedata`: the export holds the
  writes, and the project's file is unchanged.

Broken on purpose, each failed: the disk given back being the original
instead of the export (`savedata:raw`: the reader says 'F', not 'P'), and the
check pointed at the original instead of the export (`savedata:qcow2`,
`engine:savedata`: "sector 2048 differs from what was written").

Measured on jaffanator01 (chimera-dev, a loaded machine), a blank 4 GiB raw
disk with 160 MiB written in 600 frames:

| | run-wbx | chimera-run |
|---|---|---|
| the export (4 GiB written out) | 1.80 s | about 3.7 s (27.17 s with it, 23.46 s without) |
| peak memory, without and with the export | 363 MB, 367 MB | 383 MB, 384 MB |

Both exports are the same bytes; the 160 MiB written are there, the rest
of the 4 GiB is the original's (zeros), and the original's sha1 did not
change. The memory the export adds is its 4 MiB buffer: the disk is never
held whole. Through miniBox's window (the engine's request, as Chimera's
window makes it), the 64 MiB disk came out as a zip holding `disk8.img`
stored as it is, 1.51 s, and right by check-export.py; the 4 GiB disk was
refused ("the save data could not be written"), as above.

Not proved: a real system's disk (Windows or Linux installed on it), a
qcow2 grown by a real system, Windows and macOS builds.

## A Turbo seek's states are the ones playing stores (2026-12-11)

Chimera's Turbo seek runs frames without drawing them and stores states on
the way: it does not ask for the picture (`GetVideoBgra`). This core has no
drawing switch and draws every frame, but its states still came out
different from states stored on the same frames played normally, and
TAStudio's state history check reported them as bad. Chimera's check
(`chimera-run --check-turbo-states`) found two causes:

- **The picture was converted only when asked for.** `GetVideoBgra`
  converted the console's surface to BGRA with pixman, and that takes a
  little memory from the heap and fills pixman's cache of drawing routines
  (`fast_path_cache`), both in the state. A Turbo seek asks for no picture,
  so its states held another heap and cache. The conversion now runs at the
  end of every frame (`run_one_frame`), and `GetVideoBgra` hands out the
  result. The picture itself was already in no state.
- **The host's processor counter.** Stopping the machine at a frame's end
  adds how far the host's processor counter (`rdtsc`) moved while it ran to
  `timers_state.cpu_ticks_offset`, so the number is different in every run
  and in a faster one most of all. Under icount nothing reads it: the
  guest's TSC and clocks come from the instruction count, and patch 0002
  already writes it as zero in QEMU's state stream. It is now zero at every
  frame's end, so it is the same in every savestate.

A state is the same size as before (14,567,747 bytes at frame 160 of the
test disk's movie). The pictures are the same (frames 20, 100 and 230).

The owner decided that every core's test script runs Chimera's check for
this (user-decided, 2026-12-10): `tests/run-frontend.sh`'s `engine:turbo`
plays the test disk's movie and compares the states at frames 80, 160 and
240 stored drawn and not drawn (about 5 seconds for its four runs). Before
the change it named `timers_state` and `fast_path_cache` (and heap memory
the symbol table does not name). With each half undone on purpose it failed
again, naming `fast_path_cache` and `timers_state` in turn.

## The sound card: AC97 or Intel HD Audio (2026-12-13, issue 812)

Issue ToolAssisted-run/chimera#812 asked for the AC97 and Intel HD Audio
sound cards, which Windows and Linux have drivers for. The owner decided on
2026-12-13 to add them as a choice of the existing `sound` setting, with the
Sound Blaster 16 staying the default (user-decided, 2026-12-13).

- **The setting.** `sound` has two more values: `ac97` (QEMU's `AC97`, an
  Intel 82801AA, PCI 8086:2415) and `hda` (Intel HD Audio: QEMU's
  `intel-hda`, the ICH6's controller, 8086:2668, on the 440FX, and
  `ich9-intel-hda`, 8086:293e, on the Q35, with QEMU's `hda-duplex` codec,
  a line out and a line in, the codec QEMU's own `-audio model=hda` gives).
  The PC speaker is there with either, as with the others. Like every
  `sound` value it is part of the machine, fixed for a project. DOS games
  do not find either card; the help text says so.
- **Where the sound goes.** Both cards play into the same `none` audio
  backend as the Sound Blaster (`audiodev=snd0`), so what they play is in
  the 735 stereo frames Chimera takes every frame, as before.
- **Built in.** QEMU's default device list for x86 has `CONFIG_AC97` and
  `CONFIG_HDA` (the configure turns default features off, not default
  devices), so neither build needed a change; the test script checks both
  builds' `x86_64-softmmu-config-devices.mak`.
- **Existing projects keep their machine.** The two cards are the last
  `-device` arguments, so with the other values QEMU gets the same
  arguments as before.

The test program `tests/boot/soundtest.asm` (a hard disk's boot sector and
seven sectors) looks on PCI bus 0 for a card of class 04h, subclass 01h or
03h, as a driver does, and plays a 750 Hz square wave through it by DMA. For
the AC97: the mixer's volumes, a list of 32 buffer descriptors, the PCM out
channel run, the last valid descriptor kept behind the current one. For Intel
HD Audio: out of reset, the codec's id and its converter set up through the
immediate command registers, the first output stream on a list of two
descriptors, run. At every BIOS tick it reads the card's position and keeps
at 0x600 what it found and how far it got. It first read the position in a
busy loop between ticks; with Intel HD Audio the machine then ran at 1.8
frames a second (each read of its registers from real mode goes through
protected mode for an instant), so it now waits for the next tick with HLT.

New leg `sound:pci` (test script): with `sound` `ac97` and `hda`, on the
440FX and the Q35, the program finds 8086:2415, 8086:2668 and 8086:293e,
reaches "playing" (codec ids 83847600 for the AC97's, 1af40022 for the HD
Audio codec), and the position moved at 73 of 73 ticks in 240 frames; every
frame has 735 stereo frames, and from frame 150 on 99.3% (AC97) and 100%
(HDA) of the samples are louder than 1000, at 749.7 Hz by their zero
crossings; native == sandbox on every frame (picture, machine time, sound,
RAM every 60 frames) and System RAM at the end. On the 440FX, a state saved
and loaded around every frame, and one saved at frame 150 and loaded by
another process, give the straight run's frames and RAM, and the tone after
the load. Without the setting the program finds no PCI sound card and every
sample is 0.

**Existing projects keep their machine.** The published code (main,
`5f3f2e5`) and this one, both builds of each, on the same runs: the test
script's input test disk with its typing and mouse, 240 frames, with no
settings, `sound` `sb16`, `opl3` and `speaker`, the Q35, and the Cirrus card
with the OPL3: every frame's picture, machine time and sound, RAM every 60
frames and System RAM at the end the same, native and sandbox.

**Broken on purpose, once each** (only `sound:pci` run, after a rebuild):
with the AC97 not added, the program found no card with `ac97` (0000:0000,
silence) on both machines and the leg failed; with Intel HD Audio added
without its codec, the program found the controller but no codec answered
(it stopped at "found"), nothing was heard, and the leg failed. Under each
break the other card still passed every check, and with the code put back
the leg passed again.

Test results, against Chimera main `414da0c9`: the test script 13 passed,
0 failed, 2 skipped (the FreeDOS and Linux CD legs: `QEMU_DOS_ISO` and
`QEMU_LINUX_ISO` were not set, so they did not run); the frontend tests
(`tests/run-frontend.sh`) 6 passed, 0 failed; Chimera's contract tests
(`test-packages`, on this package and the PCem one) 29 passed, 0 failed. The contract tests first failed on this change: the
Finnish, Hungarian and Polish texts had "Windows" and "Linux" in inflected
forms, and a name must stay as it is; they were reworded.

**Not tried.** No Windows or Linux driver was tried with either card: no
guest system's driver played through them here, so that Windows' and Linux's
drivers work with them rests on QEMU's devices being the ones QEMU offers for
those drivers, and on the test program doing what a driver does. Only the
first output stream of Intel HD Audio and the AC97's PCM out were played;
recording (the line in) and the AC97's other channels were not tried, and
nothing was measured on a game.
