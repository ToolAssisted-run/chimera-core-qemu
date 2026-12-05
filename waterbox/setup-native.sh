#!/bin/sh
# Configures the native reference build (build/qemu-native): QEMU's
# qemu-system-x86_64 for the build machine, TCG only, no display, no sound,
# no network, with system/chimera-driver.c as its main(). Applies the
# patches first. Needs glib and pixman for the build machine
# (libglib2.0-dev, libpixman-1-dev).
#
# Usage: ./waterbox/setup-native.sh [-m <miniBox dir>]
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
mb="${MINIBOX_DIR:-}"
while getopts "m:" opt; do
	case "$opt" in
		m) mb="$OPTARG" ;;
		*) exit 2 ;;
	esac
done
[ -n "$mb" ] && [ -d "$mb" ] || { echo "setup-native.sh: pass -m <miniBox dir> (the driver reads its settings with miniBox's headers)" >&2; exit 1; }
mb="$(cd "$mb" && pwd)"

sh "$here/apply-patches.sh"
mkdir -p "$root/build/qemu-native"
cd "$root/build/qemu-native"
"$root/extern/qemu/configure" \
	--target-list=x86_64-softmmu \
	--extra-cflags="-DCHIMERA_CORE -I$mb/source/guest/include -I$mb/extern/jsmn" \
	--without-default-features \
	--enable-tcg --enable-pixman --disable-werror \
	--disable-docs --disable-tools --disable-guest-agent --disable-rust \
	--audio-drv-list= --with-coroutine=ucontext
echo "native build configured: ninja -C build/qemu-native qemu-system-x86_64"
