# Building the QEMU core

## What you need

- Linux on x86-64 (Ubuntu 24.04 is what CI uses), with:

      sudo apt-get install -y --no-install-recommends meson ninja-build build-essential \
        cmake pkg-config python3 python3-venv bison flex curl nasm \
        libglib2.0-dev libpixman-1-dev

- A Chimera checkout with its submodules, and in it miniBox
  (`extern/chimera-common-minibox`) built with the C++ guest toolchain:

      git clone https://github.com/ToolAssisted-run/chimera.git
      git -C chimera submodule update --init --recursive extern
      mb=$PWD/chimera/extern/chimera-common-minibox
      meson setup "$mb/build/meson-linux" "$mb" && meson compile -C "$mb/build/meson-linux"
      meson setup "$mb/build/meson-cpp" "$mb" -Dguest_cpp=true && meson compile -C "$mb/build/meson-cpp"

  The second build fetches the GCC source for miniBox's libstdc++.

- For the frontend test and the contract tests, Chimera built with its window
  (Qt 6.12): `chimera/tools/ci-chimera.sh` installs Qt and builds it.

## The sources

- `extern/qemu`: QEMU, tag v11.1.4 (d82d18399754), a submodule:
  `git submodule update --init extern/qemu`. QEMU's configure fetches its
  meson subprojects (dtc, keycodemapdb, berkeley-softfloat-3) and a Python
  package or two from PyPI the first time.
- The guest's own dependencies are downloaded by `waterbox/build-deps.sh`,
  each checked against its SHA-256: zlib 1.3.1, GLib 2.84.4, pixman 0.46.2.
  When the system's meson is older than 1.4 (Ubuntu 24.04's is 1.3.2), GLib
  is configured with a newer meson from a private Python environment.

## The two builds

The native reference is QEMU for the build machine, with the same driver and
patches. It is where you debug, and what the test script compares the
sandbox with:

    sh waterbox/setup-native.sh -m "$mb"          # applies the patches, configures build/qemu-native
    ninja -C build/qemu-native qemu-system-x86_64

The guest build is the same QEMU for miniBox (musl, static, the sandbox's
code model); its `qemu-system-x86_64` is `core.wbx`:

    sh waterbox/setup-guest.sh -m "$mb"           # cross file, toolchain wrappers, deps, configure
    ninja -C build/qemu-guest qemu-system-x86_64

Both are configured with `--without-default-features --enable-tcg
--enable-pixman`: TCG only, no display, no host sound output, no network, no
tools. The machine's devices are QEMU's default list for x86, which has the
sound cards the `sound` setting offers (`CONFIG_SB16`, `CONFIG_ADLIB`,
`CONFIG_AC97`, `CONFIG_HDA`; the test script checks the last two in
`build/<build>/x86_64-softmmu-config-devices.mak`).
`-DCHIMERA_CORE` turns the determinism patches on in both; `-DCHIMERA_GUEST`
the sandbox's own in the guest build.

## The package

    ./waterbox/build-package.sh -m "$mb" -r <chimera>

configures the guest if needed, copies the driver sources in, builds,
checks `core.wbx` (`check-wbx.sh`: thread locals declared, no stray `%fs`),
lists its thread-pointer loads for an Intel Mac (`wbx-tp-rewrite.py`), and
writes `<chimera>/build/Cores/qemu.chimeraCore`: `core.wbx`,
`waterbox.config`, `default_keybinds.json`, `file_slots.json`, `languages/`,
`licenses/`, `build.json` and `assets/` (SeaBIOS `bios-256k.bin` and the VGA
BIOSes, copied from `extern/qemu/pc-bios`). The version is the commit
(`CORE_VERSION` in CI, `<commit>+local` by hand) and its date.

After changing the key table in `chimera-driver.c` or a setting, run
`python3 waterbox/gen-config.py` and commit what it writes.

## The tests

    ./waterbox/run-gate.sh -m "$mb" [frames]               # default 240
    ./waterbox/tests/run-frontend.sh --chimera-root <chimera>
    (cd <chimera> && CHIMERA_CORES_DIR="$PWD/build/Cores" build/meson-linux/source/ui/test-packages)

`run-gate.sh` builds `build/run-wbx` (the sandbox runner) when it is missing
or older than its source, assembles `tests/boot/inputtest.asm` into a 1 MiB
hard disk image (and `tests/boot/cdtest.asm` into another, with three small
test discs made by `waterbox/tests/make-iso.py`; `tests/boot/soundtest.asm`, which
plays a tone through the AC97 or Intel HD Audio, into a third; and `tests/boot/disktest.asm` into
sparse 1 GiB disks that it fills with 160 and 600 MiB), and runs its legs in `build/gate/<leg>`.
`run-wbx --layout <sbrk>,<sealed>,<invisible>,<plain>,<mmap>` (MiB) runs the core in
another memory layout than the package's; the disk:full leg uses it. With
`QEMU_DOS_ISO=<FD14LIVE.iso>` and `QEMU_LINUX_ISO=<Core-current.iso>` it also
boots those CDs for `QEMU_FRAMES_REAL` frames (default 1800) in both builds.

The native reference can be run by hand in a folder holding what the sandbox
would be given: the firmware files, a `slots` file (`{"hdd": ["disk.img"]}`),
the images, and optionally a `settings` file (`{"cpuSpeed": "500"}`):

    cd <folder> && CHIMERA_FRAMES=600 CHIMERA_FRAMELOG=log.txt CHIMERA_VIDEO_OUT=last.bgra \
      <repo>/build/qemu-native/qemu-system-x86_64
    python3 <repo>/waterbox/bgra2png.py last.bgra last.png

`chimera-driver.c`'s comment lists every variable (`CHIMERA_INPUT`,
`CHIMERA_RAM_OUT`, `CHIMERA_STATE_OUT`, `CHIMERA_AUDIO_OUT`,
`CHIMERA_PRINT_ARGS`, ...). `run-wbx` takes the same as options (`--mount
name=path`, `--input`, `--framelog`, `--audio-out`, `--rerecord`,
`--save-at`, `--load`), and two for finding what a load changes:
`--no-state-loaded` and `--flush-every-frame`.

## Troubleshooting

- `configure` stops at "qemu.qmp was not found": PyPI was not reachable. Put
  the wheels from `extern/qemu/python/wheels` in a folder and set
  `PIP_FIND_LINKS=<folder> PIP_NO_INDEX=1` (the meson wheel is needed by
  build-deps.sh too).
- The sandbox's run stops with "rom: file ... Failed to open": QEMU looked for
  a firmware file the package does not carry. The native build would find it
  beside the program and differ from the sandbox; give the machine what it
  needs explicitly (as `-global apic-common.vapic=off` does for
  `kvmvapic.bin`).
- An edit under `waterbox/` that does not show up: the build compiles the
  copy in `extern/qemu`; run `sh waterbox/apply-patches.sh` first.
