#!/bin/sh
# Builds the QEMU core's package and installs it into a Chimera checkout as
# build/Cores/qemu.chimeraCore.
#
# A package is core.wbx (the guest build's qemu-system-x86_64), its
# declarations, its texts, its licences and its firmware (SeaBIOS and
# SeaVGABIOS from QEMU's pc-bios, under assets/). The guest is built by
# QEMU's own configure and meson (setup-guest.sh). Taken from the xemu core.
#
# Usage: ./build-package.sh [-r <chimera root>] [-m <miniBox dir>]
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
chimera_root=""
minibox=""
while getopts "r:m:" opt; do
	case "$opt" in
		r) chimera_root="$OPTARG" ;;
		m) minibox="$OPTARG" ;;
		*) exit 2 ;;
	esac
done

if [ -z "$chimera_root" ]; then
	for candidate in "$root/../chimera"; do
		[ -d "$candidate" ] && { chimera_root="$candidate"; break; }
	done
fi
[ -n "$chimera_root" ] && [ -d "$chimera_root" ] || {
	echo "chimera checkout not found; pass -r <path>" >&2; exit 1; }
chimera_root="$(cd "$chimera_root" && pwd)"
# miniBox normally lives inside the chimera checkout; -m is for a checkout
# that keeps it somewhere else (CI puts chimera under a path of its own).
mb="${minibox:-$chimera_root/extern/chimera-common-minibox}"
mb="$(cd "$mb" && pwd)"

# the guest, through QEMU's own meson cross build
[ -f "$root/build/qemu-guest/build.ninja" ] || sh "$here/setup-guest.sh" -m "$mb"
# The driver sources are copied into the tree by apply-patches.sh; every
# package build copies them again (keeping each file's time), so an edit
# always reaches the build.
sh "$here/apply-patches.sh"
ninja -C "$root/build/qemu-guest" qemu-system-x86_64
cp "$root/build/qemu-guest/qemu-system-x86_64" "$root/build/core.wbx"
# where the code reads its thread pointer, listed in the image: an Intel Mac
# rewrites those reads as the core loads (miniBox's wbx-tp-rewrite.py)
python3 "$mb/source/guest/wbx-tp-rewrite.py" "$root/build/core.wbx"
sh "$mb/source/guest/check-wbx.sh" "$root/build/core.wbx"

staging="$root/build/package-staging"
rm -rf "$staging"
mkdir -p "$staging"
cp "$root/build/core.wbx" "$staging/core.wbx"
cp "$here/waterbox.config" "$staging/waterbox.config"
cp "$here/default_keybinds.json" "$staging/default_keybinds.json"
# The core-declared file form for the project wizard (slots, cardinality,
# formats, tooltips) - the frontend renders it, this file decides it.
cp "$here/file_slots.json" "$staging/file_slots.json"
# the texts a person reads, a table per language (chimera docs/translations.md)
cp -r "$here/languages" "$staging/languages"
# the firmware, mounted in the sandbox as /<name> (Chimera mounts assets/<name>
# with the prefix dropped): SeaBIOS and the VGA BIOSes, as QEMU ships them
mkdir -p "$staging/assets"
for f in bios-256k.bin vgabios-stdvga.bin vgabios-cirrus.bin vgabios-bochs-display.bin; do
	cp "$root/extern/qemu/pc-bios/$f" "$staging/assets/$f"
done
# the terms travel with the binary: this package may be downloaded on its
# own, and the emulator inside it is somebody else's work under somebody
# else's licence (see waterbox/package-licenses.json)
python3 "$mb/source/guest/package-licenses.py" "$root" "$staging"
# this core's windows in Chimera's Emulator menu: miniBox's ready-made ones
# for what core.wbx exports, their design and texts (Chimera issue 610)
python3 "$mb/source/guest/windows/add-windows.py" "$staging"

# ---- version (see chimera docs: commit-as-version, stamped by CD) ----
core_version="${CORE_VERSION:-}"
if [ -z "$core_version" ]; then
	if commit="$(git -C "$root" rev-parse --short=12 HEAD 2>/dev/null)"; then
		git -C "$root" diff --quiet HEAD 2>/dev/null || commit="$commit-dirty"
		core_version="$commit+local"
	else
		core_version="unversioned+local"
	fi
fi
# When that commit was made, beside it (chimera issue #67): a commit says which
# version this is and nothing about which of two is newer. The COMMIT's date, in
# UTC, and never the build's: the same commit must still make the same package.
core_version_date="$(TZ=UTC git -C "$root" log -1 --date=format-local:%Y-%m-%dT%H:%M:%SZ --format=%cd HEAD 2>/dev/null || true)"
python3 - "$staging/waterbox.config" "$core_version" "$core_version_date" <<'PYVER'
import json, sys
path, version, date = sys.argv[1], sys.argv[2], sys.argv[3]
with open(path) as f:
    cfg = json.load(f)
cfg["version"] = version
if date:
    cfg["versionDate"] = date
with open(path, "w") as f:
    json.dump(cfg, f, indent=2)
    f.write("\n")
PYVER

# ---- provenance: what built this exact package (inputs only) ----
gccver="$(gcc -dumpfullversion)"
musl_version="$(cat "$mb/extern/musl/VERSION" 2>/dev/null || echo unknown)"
binutils_version="$(ld --version | head -1 | grep -o '[0-9][0-9.]*$' || echo unknown)"
os_id="$(. /etc/os-release 2>/dev/null && printf '%s %s' "${ID:-unknown}" "${VERSION_ID:-}" || echo unknown)"
guest_kit="$(git -C "$mb" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)"
qemu_pin="$(git -C "$root/extern/qemu" describe --tags 2>/dev/null || git -C "$root/extern/qemu" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)"
python3 - "$staging/build.json" <<PYPROV
import json, subprocess
def git(*args, default="unknown"):
    try:
        return subprocess.run(["git", "-C", "$root", *args], capture_output=True,
                              text=True, check=True).stdout.strip()
    except Exception:
        return default
json.dump({
    "version": "$core_version",
    "source": {"commit": git("rev-parse", "HEAD"),
               "origin": git("config", "--get", "remote.origin.url", default=""),
               "dirty": "-dirty" in "$core_version"},
    "toolchain": {"compiler": "gcc $gccver", "binutils": "$binutils_version",
                  "target": "x86_64-linux-musl", "musl": "$musl_version"},
    "guestKit": {"name": "miniBox", "commit": "$guest_kit"},
    "upstream": {"name": "QEMU", "pin": "$qemu_pin"},
    "builtOn": "$os_id",
}, open("$staging/build.json", "w"), indent=2, sort_keys=True)
PYPROV

cores_dir="$chimera_root/build/Cores"
mkdir -p "$cores_dir"
zip_path="$cores_dir/qemu.chimeraCore"
rm -f "$zip_path"
# deterministic packaging: sorted entries, fixed timestamp/permissions, pinned
# compression - the package's SHA1 is the core's identity (movies cite it)
python3 - "$staging" "$zip_path" <<'PYEOF'
import hashlib, os, sys, zipfile

staging, zip_path = sys.argv[1], sys.argv[2]
FIXED_DATE = (1980, 1, 1, 0, 0, 0)

def write_package(path):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for root, dirs, files in os.walk(staging):
            dirs.sort()
            for name in sorted(files):
                full = os.path.join(root, name)
                info = zipfile.ZipInfo(os.path.relpath(full, staging), date_time=FIXED_DATE)
                info.compress_type = zipfile.ZIP_DEFLATED
                info.create_system = 3
                info.external_attr = 0o644 << 16
                with open(full, "rb") as f:
                    z.writestr(info, f.read())

write_package(zip_path)
sha1 = hashlib.sha1(open(zip_path, "rb").read()).hexdigest()
print(f"{zip_path}\n  sha1 {sha1}")
PYEOF
