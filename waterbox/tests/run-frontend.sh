#!/bin/bash
# The frontend's test script: the package through Chimera itself, on the
# boot-sector test disk the core's test script builds (tests/boot), so it
# needs no other content and runs in CI.
#
#   waterbox/tests/run-frontend.sh --chimera-root <chimera> [-m <miniBox>]
#
# Needs: the package installed in <chimera>/build/Cores (build-package.sh -r),
# Chimera built with its window (tools/ci-chimera.sh), build/run-wbx and
# build/core.wbx, nasm.
#
#   engine:movie    a project made with chimera-run --new-project from the
#                   disk and a movie typing two keys and moving the mouse,
#                   played by chimera-run: System RAM at the end is run-wbx's
#                   with the same input
#   engine:turbo    the same project, played to frame 240 drawing every frame
#                   and drawing none (as a Turbo seek runs it): the states
#                   stored at frames 80, 160 and 240 are the same bytes
#                   (chimera-run --check-turbo-states)
#   engine:cdswap   a project of the CD test program's disk and two CDs made
#                   here, and a movie pressing CD Swap twice, played by
#                   chimera-run: System RAM at the end is run-wbx's, and the
#                   program read disc A, then B, then A
#   window:boot     the same project without its movie opened in Chimera's
#                   window (--headless) and run by a Lua script: the first
#                   MiB of System RAM is run-wbx's with no input
#   keybinds        Chimera's window adopts the package's default bindings
#                   (check-keybinds.py, from the DOSBox-X core)
#   engine:savedata a project of a 64 MiB disk the disk test program writes
#                   8 MiB to, played by chimera-run with --export-savedata:
#                   Chimera's engine reads the hard disk out a window at a
#                   time, and it is the disk with the writes (issue 788)
set -u
here="$(cd "$(dirname "$0")" && pwd)"
wb="$(cd "$here/.." && pwd)"
root="$(cd "$wb/.." && pwd)"
chimera_root="" mb=""
while [ $# -gt 0 ]; do
	case "$1" in
		--chimera-root) chimera_root="$2"; shift ;;
		-m) mb="$2"; shift ;;
		*) echo "unknown argument $1" >&2; exit 2 ;;
	esac
	shift
done
[ -n "$chimera_root" ] && [ -d "$chimera_root" ] || { echo "pass --chimera-root <chimera checkout>" >&2; exit 2; }
chimera_root="$(cd "$chimera_root" && pwd)"
mb="${mb:-$chimera_root/extern/chimera-common-minibox}"
package="$chimera_root/build/Cores/qemu.chimeraCore"
crun="$chimera_root/build/dll/chimera-run"
chimera_exe="$chimera_root/build/meson-linux/source/ui/chimera"
runwbx="$root/build/run-wbx"
wbx="$root/build/core.wbx"
for f in "$package" "$crun" "$chimera_exe" "$runwbx" "$wbx"; do
	[ -e "$f" ] || { echo "missing $f" >&2; exit 2; }
done

work="$root/build/frontend"
rm -rf "$work"; mkdir -p "$work"
export ALSOFT_DRIVERS=null CHIMERA_CORES_DIR="$chimera_root/build/Cores" CHIMERA_QT_CACHE="$work/qt-cache" \
	CHIMERA_QT_RECOVERY="$work/qt-recovery" CHIMERA_QT_HASHES="$work/qt-file-hashes.txt" \
	CHIMERA_QT_CHIMERA_SETTINGS="$work/no-chimera-config.ini"
ok=0 failed=0
report() { printf "%-14s %-5s %s\n" "$1" "$2" "$3"; case "$2" in PASS) ok=$((ok + 1)) ;; *) failed=$((failed + 1)) ;; esac; }

nasm -f bin -o "$work/boot.bin" "$root/tests/boot/inputtest.asm" || exit 2
python3 -c "b=open('$work/boot.bin','rb').read(); open('$work/inputtest.img','wb').write(b+bytes(1048576-len(b)))"
frames=240

# the input, in run-wbx's form and as a movie of the package's controls: a
# line a frame, |<axes>,<buttons>| with '.' for a button not held
python3 - "$wb/waterbox.config" "$work" "$frames" <<'PY'
import json, sys
cfg = json.load(open(sys.argv[1])); work = sys.argv[2]; frames = int(sys.argv[3])
inp = cfg["input"]; buttons = inp["buttons"]; mn = inp["mnemonics"]
A, ENTER = buttons.index("Key A"), buttons.index("Key Enter")
held = {A: range(30, 33), ENTER: range(60, 63)}
ax = lambda f, i: (10 if 90 <= f < 100 else 0) if i == 0 else (-5 if 100 <= f < 110 else 0)
with open(f"{work}/input.txt", "w") as t:
    t.write(f"30 b{A}=1\n33 b{A}=0\n60 b{ENTER}=1\n63 b{ENTER}=0\n90 a0=10\n100 a0=0\n100 a1=-5\n110 a1=0\n")
with open(f"{work}/movie.txt", "w") as m:
    for f in range(frames):
        cells = "".join(mn[name] if i in held and f in held[i] else "." for i, name in enumerate(buttons))
        m.write("|" + "".join("%5d," % ax(f, i) for i in range(len(inp["axes"]))) + cells + "|\n")
PY

firmware="bios-256k.bin vgabios-stdvga.bin vgabios-cirrus.bin vgabios-bochs-display.bin"
box() { # box <tag> [input]: run-wbx as the project mounts it
	local args=()
	for f in $firmware; do args+=(--mount "/$f=$root/extern/qemu/pc-bios/$f"); done
	printf '{"hdd": ["inputtest.img"]}\n' > "$work/slots"
	"$runwbx" "$wbx" "${args[@]}" --mount slots="$work/slots" --mount inputtest.img="$work/inputtest.img" \
		--frames "$frames" --ram-out "$work/$1.box.ram" ${2:+--input "$2"} > "$work/$1.box.log" 2>&1
}

# ---- engine:movie ------------------------------------------------------------
mkdir -p "$work/project"
cp "$work/inputtest.img" "$work/project/"
if ! "$crun" --new-project "$work/project/movie.chimeraProject" "$package" "$work/project/inputtest.img" \
	"$work/movie.txt" > "$work/new-project.log" 2>&1; then
	report engine:movie FAIL "no project made ($work/new-project.log)"
else
	box movie "$work/input.txt"
	timeout 900 "$crun" --project "$work/project/movie.chimeraProject" "$package" --frames "$frames" \
		--dump "System RAM=$work/movie.engine.ram" > "$work/movie.engine.log" 2>&1
	if [ ! -s "$work/movie.engine.ram" ]; then
		report engine:movie FAIL "chimera-run wrote no RAM ($work/movie.engine.log)"
	elif cmp -s "$work/movie.engine.ram" "$work/movie.box.ram"; then
		report engine:movie PASS "$frames frames of a movie typing A and Enter and moving the mouse: System RAM is run-wbx's"
	else
		report engine:movie FAIL "System RAM differs from run-wbx's ($work/movie.engine.ram)"
	fi
fi

# ---- engine:turbo ------------------------------------------------------------
# A Turbo seek runs frames without drawing them and stores states on the way:
# each must be the same bytes as a state stored after the same frames drawn.
# The movie's project, whose screen changes as the machine boots and types.
if [ -f "$work/project/movie.chimeraProject" ]; then
	timeout 900 "$crun" --project "$work/project/movie.chimeraProject" "$package" \
		--check-turbo-states 80,160,240 > "$work/turbo.log" 2>&1
	if [ $? -eq 0 ] && [ "$(grep -c ': the same' "$work/turbo.log")" = 3 ]; then
		report engine:turbo PASS "states stored at frames 80, 160 and 240 of the movie, drawn and not drawn, are the same bytes"
	else
		report engine:turbo FAIL "$(grep -m1 ': differs' "$work/turbo.log" | cut -c14-) $(grep -m1 '^turbo-states   ' "$work/turbo.log" | cut -c16-) ($work/turbo.log)"
	fi
else
	report engine:turbo FAIL "no project made ($work/new-project.log)"
fi

# ---- engine:cdswap --------------------------------------------------------------
nasm -f bin -o "$work/cdtest.bin" "$root/tests/boot/cdtest.asm" || exit 2
mkdir -p "$work/cd"
python3 -c "b=open('$work/cdtest.bin','rb').read(); open('$work/cd/cdtest.img','wb').write(b+bytes(1048576-len(b)))"
python3 "$here/make-iso.py" "$work/cd/discA.iso" CDTEST_A "A: test disc A" || exit 2
python3 "$here/make-iso.py" "$work/cd/discB.iso" CDTEST_B "B: test disc B" || exit 2
python3 - "$wb/waterbox.config" "$work" "$frames" <<'PY'
import json, sys
cfg = json.load(open(sys.argv[1])); work = sys.argv[2]; frames = int(sys.argv[3])
inp = cfg["input"]; buttons = inp["buttons"]; mn = inp["mnemonics"]
swap = buttons.index("CD Swap")
held = lambda f: 100 <= f < 102 or 170 <= f < 172
with open(f"{work}/cdswap.txt", "w") as t:
    t.write(f"100 b{swap}=1\n102 b{swap}=0\n170 b{swap}=1\n172 b{swap}=0\n")
with open(f"{work}/cdswap.movie.txt", "w") as m:
    for f in range(frames):
        cells = "".join(mn[name] if i == swap and held(f) else "." for i, name in enumerate(buttons))
        m.write("|" + "".join("%5d," % 0 for _ in inp["axes"]) + cells + "|\n")
PY
cdargs=()
for f in $firmware; do cdargs+=(--mount "/$f=$root/extern/qemu/pc-bios/$f"); done
printf '{"hdd": ["cdtest.img"], "cdrom": ["discA.iso", "discB.iso"]}\n' > "$work/cd/slots"
"$runwbx" "$wbx" "${cdargs[@]}" --mount slots="$work/cd/slots" --mount cdtest.img="$work/cd/cdtest.img" \
	--mount discA.iso="$work/cd/discA.iso" --mount discB.iso="$work/cd/discB.iso" \
	--frames "$frames" --ram-out "$work/cdswap.box.ram" --input "$work/cdswap.txt" > "$work/cdswap.box.log" 2>&1
if ! "$crun" --new-project "$work/cd/cdswap.chimeraProject" "$package" --file hdd="$work/cd/cdtest.img" \
	--file cdrom="$work/cd/discA.iso" --file cdrom="$work/cd/discB.iso" --movie "$work/cdswap.movie.txt" \
	> "$work/cdswap.new-project.log" 2>&1; then
	report engine:cdswap FAIL "no project made ($work/cdswap.new-project.log)"
else
	timeout 900 "$crun" --project "$work/cd/cdswap.chimeraProject" "$package" --frames "$frames" \
		--dump "System RAM=$work/cdswap.engine.ram" > "$work/cdswap.engine.log" 2>&1
	seen=$(python3 -c "import sys; r=open(sys.argv[1],'rb').read(); print(r[0x610:0x610+r[0x608]].decode('latin-1'))" \
		"$work/cdswap.engine.ram" 2>/dev/null)
	if [ ! -s "$work/cdswap.engine.ram" ]; then
		report engine:cdswap FAIL "chimera-run wrote no RAM ($work/cdswap.engine.log)"
	elif ! cmp -s "$work/cdswap.engine.ram" "$work/cdswap.box.ram"; then
		report engine:cdswap FAIL "System RAM differs from run-wbx's ($work/cdswap.engine.ram)"
	elif [ "$seen" != "ABA" ]; then
		report engine:cdswap FAIL "the program read the discs '$seen', not ABA"
	else
		report engine:cdswap PASS "$frames frames of a movie pressing CD Swap twice: System RAM is run-wbx's, and the program read disc A, then B, then A"
	fi
fi

# ---- engine:savedata (issue 788) ----------------------------------------------
mkdir -p "$work/sd/out"
nasm -f bin -DMIB=8 -o "$work/sd/disktest.bin" "$root/tests/boot/disktest.asm" || exit 2
python3 -c "import sys; f=open(sys.argv[2],'wb'); f.write(open(sys.argv[1],'rb').read()); f.truncate(64 << 20)" \
	"$work/sd/disktest.bin" "$work/sd/disk8.img"
# a movie of 120 frames with nothing held: the program writes on its own
python3 -c "
import json, sys
inp = json.load(open(sys.argv[1]))['input']
open(sys.argv[2], 'w').write(('|' + '%5d,' % 0 * len(inp['axes']) + '.' * len(inp['buttons']) + '|\\n') * 120)" \
	"$wb/waterbox.config" "$work/sd/movie.txt"
before="$(sha1sum < "$work/sd/disk8.img")"
if ! "$crun" --new-project "$work/sd/sd.chimeraProject" "$package" --file hdd="$work/sd/disk8.img" \
	--movie "$work/sd/movie.txt" --settings '{"ramMiB": "16", "portAccessNs": 0}' > "$work/sd.new-project.log" 2>&1; then
	report engine:savedata FAIL "no project made ($work/sd.new-project.log)"
else
	timeout 900 "$crun" --project "$work/sd/sd.chimeraProject" "$package" --frames 120 \
		--export-savedata "$work/sd/out" > "$work/sd.engine.log" 2>&1
	checked="$(python3 "$here/check-export.py" "$work/sd/disk8.img" "$work/sd/out/disk8.img" 8 2>&1)"
	if [ "${checked%%:*}" = "ok" ] && [ "$(sha1sum < "$work/sd/disk8.img")" = "$before" ]; then
		report engine:savedata PASS "chimera-run --export-savedata wrote the hard disk, and the project's file is unchanged: $checked"
	else
		report engine:savedata FAIL "$checked; the project's file $([ "$(sha1sum < "$work/sd/disk8.img")" = "$before" ] && echo unchanged || echo CHANGED) ($work/sd.engine.log)"
	fi
fi

# ---- window:boot and keybinds -------------------------------------------------
mkdir -p "$work/plain"
cp "$work/inputtest.img" "$work/plain/"
"$crun" --new-project "$work/plain/plain.chimeraProject" "$package" "$work/plain/inputtest.img" > "$work/plain/make.log" 2>&1
box plain ""
cat > "$work/job.txt" <<EOF
frames=$frames
out=$work/plain.window.ram
meta=$work/plain.window.meta
binds=$work/plain.window.binds
EOF
( cd "$chimera_root" && CHIMERA_QEMU_JOB="$work/job.txt" timeout 900 "$chimera_exe" --headless \
	"--lua=$here/frontend.lua" "--project=$work/plain/plain.chimeraProject" ) > "$work/plain.window.log" 2>&1
if ! grep -q '^status=OK' "$work/plain.window.meta" 2>/dev/null; then
	report window:boot FAIL "the Lua script did not finish ($work/plain.window.log)"
	report keybinds FAIL "not reached"
else
	if head -c 1048576 "$work/plain.box.ram" | cmp -s - "$work/plain.window.ram"; then
		report window:boot PASS "Chimera's window ran $frames frames: the first MiB of System RAM is run-wbx's"
	else
		report window:boot FAIL "the first MiB of System RAM differs from run-wbx's"
	fi
	if python3 "$here/check-keybinds.py" "$work/plain.window.binds" "$wb/default_keybinds.json" \
		"PC Keyboard and Mouse" > "$work/keybinds.txt" 2>&1; then
		report keybinds PASS "the window's bindings are default_keybinds.json's: $(tail -1 "$work/keybinds.txt")"
	else
		report keybinds FAIL "$(head -1 "$work/keybinds.txt")"
	fi
fi

echo "frontend: $ok passed, $failed failed"
[ "$failed" -eq 0 ]
