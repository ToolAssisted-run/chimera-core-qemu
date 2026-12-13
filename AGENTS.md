# AGENTS.md - QEMU core for Chimera

This repository turns QEMU into a core for Chimera, a frontend for
tool-assisted speedruns: an x86 PC on TCG with icount, run inside Chimera's
sandbox (miniBox). Upstream is the `extern/qemu` submodule (QEMU v11.1.4),
built by its own configure and meson and changed only by the numbered
patches in `patches/` and the sources `waterbox/apply-patches.sh` copies in.
The product is one file, `qemu.chimeraCore`. Every step is explained in
`docs/BUILDING.md`; the reasons are in `docs/PLAN.md`.

## Layout

- `extern/qemu` - upstream QEMU, a submodule. Never commit inside it.
- `patches/` - the series against `extern/qemu`, judged as a whole by
  `waterbox/apply-patches.sh`. Each file is touched by one patch only.
- `waterbox/chimera-driver.c` - main() for both builds and the exports
  Chimera calls: the frame loop, input, picture, memory domains, StateLoaded.
  Copied to `extern/qemu/system/` by `apply-patches.sh`.
- `waterbox/chimera-disk.c` - the disk filter: every write in an overlay in
  the machine's memory. Copied to `extern/qemu/block/`.
- `waterbox/chimera-opl3.c` and `waterbox/opl3/` (Nuked OPL3) - the OPL3.
  Copied to `extern/qemu/hw/audio/`.
- `waterbox/guest-syscalls.c`, `guest-ucontext.c` - the sandbox's stand-ins
  for system calls it does not have, and ucontext for QEMU's coroutines.
- `waterbox/setup-native.sh`, `setup-guest.sh`, `build-deps.sh`,
  `build-package.sh` - the builds.
- `waterbox/run-wbx.c` - runs core.wbx as Chimera's engine does, for the tests.
- `waterbox/run-gate.sh`, `waterbox/tests/run-frontend.sh` - the tests.
- `waterbox/gen-config.py` - writes `waterbox.config` and
  `default_keybinds.json` from the driver's key table. Edit the generator,
  run it, commit both.
- `waterbox/file_slots.json`, `package-licenses.json`, `languages/` - the
  rest of what the package declares. `licenses/` - licence texts the package
  carries that QEMU's tree does not have.
- `tests/boot/inputtest.asm` - the test program (a boot sector).
- `tests/boot/soundtest.asm` - the PCI sound cards' test program (AC97 and
  Intel HD Audio).
- `tests/boot/cdtest.asm` - the CD drives' test program, and
  `waterbox/tests/make-iso.py`, which makes the small test discs it reads.

## Commands, in order

```sh
git submodule update --init extern/qemu
mb=<chimera>/extern/chimera-common-minibox      # built with -Dguest_cpp=true
sh waterbox/setup-native.sh -m "$mb"
ninja -C build/qemu-native qemu-system-x86_64
./waterbox/build-package.sh -m "$mb" -r <chimera>
./waterbox/run-gate.sh -m "$mb"
./waterbox/tests/run-frontend.sh --chimera-root <chimera>
(cd <chimera> && CHIMERA_CORES_DIR="$PWD/build/Cores" build/meson-linux/source/ui/test-packages)
```

After editing a file under `waterbox/` that is copied into the tree, run
`sh waterbox/apply-patches.sh` before `ninja` (build-package.sh does it).
To change a patch: reset `extern/qemu`, apply the series, edit, and cut the
patch again from that file alone (`git -C extern/qemu diff -- <files>`).

## Rules of this repository

- Determinism is the product. Nothing of the host - its clock, its random
  numbers, its threads' timing - may reach the machine. A change that breaks
  a test script leg is a bug.
- A new leg is broken on purpose once and seen to fail; say so in the commit.
- The button order in `waterbox.config` is the wire format: never reorder it.
- No commercial software, firmware or disc image in the repository or in CI.
  Free systems used for local tests live outside it (`QEMU_DOS_ISO`,
  `QEMU_LINUX_ISO`).
- Shell scripts stay executable. Prose is plain ASCII.
- Commits: `type(scope): what changed`, a body saying why and what ran, with
  numbers. No trailers.
- A decision or a measurement worth keeping gets a dated section in
  `docs/PLAN.md`.
- Do not run two test scripts at once: they share `build/gate` and
  `build/frontend`.
