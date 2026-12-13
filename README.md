# chimera-core-qemu

An x86 PC for [Chimera](https://github.com/ToolAssisted-run/chimera), built
from [QEMU](https://www.qemu.org) 11.1.4. One processor emulated in software
(QEMU's TCG), a VGA card, a PS/2 keyboard and mouse, an IDE hard disk, one or
two CD drives, a floppy drive, the PC speaker, a Sound Blaster 16 with an OPL3 (or,
as a setting, an AC97 or Intel HD Audio), and SeaBIOS. The machine's clock is its instruction count, so the same
inputs give the same frames, every savestate is the whole machine, and a movie
plays back the same way on every computer.

## Using it in Chimera

Chimera ships no cores and downloads none. Download `qemu-<version>.chimeraCore`
from this repository's
[Releases](https://github.com/ToolAssisted-run/chimera-core-qemu/releases)
page, or build it, and put it in Chimera's `Cores` folder (the one beside
Chimera's program, or the folder chosen in Tools > Core Manager... > Change
folder...).

A project is a hard disk image (raw or qcow2), CD images (ISO), floppy
images, or any of them together; the Floppy Swap and CD Swap buttons change
the floppy or the CD in the drive, for a game on several discs. A disc in the
"Second CD drive" slot gives the machine a second CD drive, for an installer
that wants two. The files are never written: what the guest writes to its disks is
kept in the machine's memory (up to about 5 GiB of it) and saved with every savestate. Emulator > Export
Save Data... writes the hard disk with everything the guest wrote to it, in the image's own format (raw or
qcow2), in a zip; the image in it goes back into a new project's Hard disk slot to carry on from there. For
now the zip holds at most 2 GiB; `chimera-run --export-savedata` writes a bigger disk. The
firmware (SeaBIOS and the VGA BIOS, both free) is in the package; you bring nothing else.

The settings are the machine: the chipset (440FX or Q35), the processor
model, its speed (31 to 1000 million instructions a second), the memory, the
graphics card (standard VGA, Cirrus Logic, Bochs display), the sound card
(the Sound Blaster 16 with an OPL3, the OPL3 alone, an AC97 or Intel HD Audio),
the boot order, the time an I/O port access takes, and the calendar clock at
power-on.

## Building

    sh waterbox/setup-native.sh -m <miniBox> && ninja -C build/qemu-native qemu-system-x86_64
    ./waterbox/build-package.sh -m <miniBox> -r <chimera>   # -> <chimera>/build/Cores/qemu.chimeraCore

`<chimera>` is a Chimera checkout and `<miniBox>` its
`extern/chimera-common-minibox`, built with the C++ guest toolchain. Every
step is in [docs/BUILDING.md](docs/BUILDING.md); an AI coding agent working
here starts at [AGENTS.md](AGENTS.md).

## The tests

    ./waterbox/run-gate.sh -m <miniBox>
    ./waterbox/tests/run-frontend.sh --chimera-root <chimera>

The test script builds its own test disks from a small program that draws
what the keyboard and the mouse do and plays the speaker, the OPL3 and the
Sound Blaster (`tests/boot/inputtest.asm`), so it needs no other content: two
native runs, native against the sandbox, the input, the sound, a floppy boot
and swap, CD swaps and a second CD drive (`tests/boot/cdtest.asm`), the AC97 and
Intel HD Audio playing a tone (`tests/boot/soundtest.asm`), savestates around every frame and across processes, 160 MiB written to the hard disk and read back, a disk that fills the core's memory, and the hard disk exported, raw and qcow2, and given back (`tests/boot/disktest.asm`), then the
package through `chimera-run` and Chimera's window. With `QEMU_DOS_ISO` (a FreeDOS live CD)
and `QEMU_LINUX_ISO` (a small Linux CD) it also compares a real system's
boot. What was measured, and why each choice was made, is in
[docs/PLAN.md](docs/PLAN.md).

## Credits

QEMU is the work of Fabrice Bellard and the QEMU contributors. The driver,
the disk overlay and most of the sandbox work come from this project's
[xemu core](https://github.com/ToolAssisted-run/chimera-core-xemu), which is
QEMU in the same sandbox. Randomno's earlier QEMU core
([Randomno/chimera-core-qemu](https://github.com/Randomno/chimera-core-qemu),
MIT) was read for its findings: three of its fixes are in `patches/` (the
ATA soft reset, the state stream's wall-clock cut, surfaces without shared
memory), each marked with its origin. The OPL3 is
[Nuked OPL3](https://github.com/nukeykt/Nuked-OPL3) by Nuke.YKT
(LGPL-2.1-or-later).

## Licence

This repository's own files are MIT (see [LICENSE](LICENSE)); the patches
are under QEMU's terms, and the built core, being QEMU, is GPL-2.0. The
package lists every component it contains and its licence.
