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
  memory. Raw and qcow2 images; one hard disk (IDE primary master) and one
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
  loop's hook into the reset and shutdown requests.
- `0003` the sandbox: stacks say they are stacks (`MAP_STACK`, xemu),
  smaller coroutine stacks and pool (xemu), translated code in invisible
  memory (xemu), surfaces allocated without shared memory (Randomno's).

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
