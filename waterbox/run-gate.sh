#!/bin/sh
# The core's test script: the native reference against the sandbox, leg by
# leg, each saying what it compared. Every leg works in its own folder under
# build/gate, wiped as the leg starts, so no leg can compare another run's
# leftovers.
#
#   waterbox/run-gate.sh -m <miniBox dir> [frames]
#
# Needs both builds (build/qemu-native, build/core.wbx) and nasm. The legs on
# the boot-sector test disk (tests/boot/inputtest.asm, built here) need no
# other content and run in CI. The legs on a real system need a free one
# outside the repository and say SKIP without it:
#   QEMU_DOS_ISO     a FreeDOS live CD (FD14LIVE.iso)
#   QEMU_LINUX_ISO   a small Linux CD (TinyCore's Core-current.iso)
#   QEMU_FRAMES_REAL frames for those (default 1800)
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
mb="${MINIBOX_DIR:-}"
while getopts "m:" opt; do
	case "$opt" in
		m) mb="$OPTARG" ;;
		*) exit 2 ;;
	esac
done
shift $((OPTIND - 1))
frames="${1:-240}"
[ -n "$mb" ] && [ -d "$mb" ] || { echo "run-gate.sh: pass -m <miniBox dir>" >&2; exit 2; }
mb="$(cd "$mb" && pwd)"
native="$root/build/qemu-native/qemu-system-x86_64"
wbx="$root/build/core.wbx"
runwbx="$root/build/run-wbx"
gate="$root/build/gate"
mbh="$mb/build/meson-linux/source/host"
pass=0 fail=0 skip=0
PASS() { echo "PASS: $*"; pass=$((pass + 1)); }
FAIL() { echo "FAIL: $*"; fail=$((fail + 1)); }
SKIP() { echo "SKIP: $*"; skip=$((skip + 1)); }

[ -x "$native" ] || { echo "no native build at $native" >&2; exit 2; }
[ -f "$wbx" ] || { echo "no $wbx: run build-package.sh" >&2; exit 2; }
if [ ! -x "$runwbx" ] || [ "$here/run-wbx.c" -nt "$runwbx" ]; then
	gcc -O2 -Wall -o "$runwbx" "$here/run-wbx.c" -I "$mb/source/host" \
		"$mbh/libminiboxhost.so" -Wl,-rpath,"$mbh" || exit 2
fi

# the index of a button in waterbox.config, the wire format
button() { python3 -c "import json,sys; print(json.load(open('$here/waterbox.config'))['input']['buttons'].index(sys.argv[1]))" "$1"; }

firmware="bios-256k.bin vgabios-stdvga.bin vgabios-cirrus.bin vgabios-bochs-display.bin"

# prepare <dir> <slot> <file> [settings json]: a folder holding what the
# sandbox is given, under the names it is given them
prepare() {
	rm -rf "$1"; mkdir -p "$1"
	for f in $firmware; do cp "$root/extern/qemu/pc-bios/$f" "$1/$f"; done
	ln -s "$3" "$1/$(basename "$3")"
	printf '{"%s": ["%s"]}\n' "$2" "$(basename "$3")" > "$1/slots"
	[ -n "${4:-}" ] && printf '%s\n' "$4" > "$1/settings"
	return 0
}

# native <dir> <frames> <tag> [input]: the reference, in <dir>, writing <tag>.*
native_run() {
	( cd "$1" && env CHIMERA_FRAMES="$2" CHIMERA_FRAMELOG="$3.log" CHIMERA_RAMHASH_EVERY=60 \
		CHIMERA_VIDEO_OUT="$3.video" CHIMERA_STATE_OUT="$3.state" CHIMERA_AUDIO_OUT="$3.snd" ${4:+CHIMERA_INPUT=$4} \
		"$native" > "$3.out" 2>&1 )
}

# sandbox <dir> <frames> <tag> [input] [extra run-wbx arguments...]
sandbox_run() {
	d="$1" n="$2" t="$3" in="${4:-}"
	shift 4
	set -- --mount slots="$d/slots" "$@"
	for f in $firmware; do set -- --mount "/$f=$d/$f" "$@"; done
	for f in "$d"/*; do
		case "$(basename "$f")" in slots|settings|*.bin|*.log|*.out|*.video|*.state|*.ram|*.st|*.snd) ;;
		*) set -- --mount "$(basename "$f")=$f" "$@" ;; esac
	done
	[ -f "$d/settings" ] && set -- --mount settings="$d/settings" "$@"
	"$runwbx" "$wbx" --frames "$n" --framelog "$d/$t.log" --ramhash-every 60 \
		--video-out "$d/$t.video" --audio-out "$d/$t.snd" ${in:+--input "$in"} "$@" > "$d/$t.out" 2>&1
}

frames_ran() { [ -s "$1" ] && [ "$(wc -l < "$1")" -ge "$2" ]; }

# ---- the boot-sector test disk ----------------------------------------------
mkdir -p "$gate/shared"
disk="$gate/shared/inputtest.img"
nasm -f bin -o "$gate/shared/boot.bin" "$root/tests/boot/inputtest.asm" || { echo "nasm failed" >&2; exit 2; }
python3 -c "b=open('$gate/shared/boot.bin','rb').read(); open('$disk','wb').write(b+bytes(1048576-len(b)))"
# the same program on a 1.44 MiB floppy, and a second floppy whose first byte
# is 0x2C (the program's own first byte is 0xFA, cli)
floppy1="$gate/shared/floppy1.img" floppy2="$gate/shared/floppy2.img"
python3 -c "b=open('$gate/shared/boot.bin','rb').read(); open('$floppy1','wb').write(b+bytes(1474560-len(b))); open('$floppy2','wb').write(bytes([0x2C])+bytes(1474559))"

A=$(button "Key A"); ENTER=$(button "Key Enter")
input="$gate/shared/input.txt"
cat > "$input" <<EOF
30 b$A=1
33 b$A=0
60 b$ENTER=1
63 b$ENTER=0
90 a0=10
100 a0=0
100 a1=-5
110 a1=0
EOF

# 1. two native runs are the same machine
d="$gate/native"; prepare "$d" hdd "$disk"
native_run "$d" "$frames" a "$input"; native_run "$d" "$frames" b "$input"
if ! frames_ran "$d/a.log" "$frames"; then
	FAIL "native:deterministic - the native run did not run $frames frames ($d/a.out)"
elif cmp -s "$d/a.log" "$d/b.log" && cmp -s "$d/a.state" "$d/b.state" && cmp -s "$d/a.video" "$d/b.video"; then
	PASS "native:deterministic - two native runs, $frames frames with input: every frame's picture and machine time, RAM every 60 frames, and QEMU's state stream ($(wc -c < "$d/a.state") bytes) are the same"
else
	FAIL "native:deterministic - two native runs differ ($d/a.log, $d/b.log)"
fi

# 2. the sandbox is the native machine
sandbox_run "$d" "$frames" w "$input" --state-out "$d/w.state"
if ! frames_ran "$d/w.log" "$frames"; then
	FAIL "sandbox - the sandbox did not run $frames frames ($d/w.out)"
elif cmp -s "$d/a.log" "$d/w.log" && cmp -s "$d/a.state" "$d/w.state" && cmp -s "$d/a.video" "$d/w.video"; then
	PASS "native == sandbox - every frame's picture and machine time, RAM every 60 frames, and the state stream are the same"
else
	FAIL "native == sandbox - they differ ($d/a.log, $d/w.log)"
fi

# 3. the input reaches the machine: the same run without it is another picture
d="$gate/input"; prepare "$d" hdd "$disk"
sandbox_run "$d" "$frames" none ""
if ! frames_ran "$d/none.log" "$frames"; then
	FAIL "input - the run without input did not run ($d/none.out)"
else
	python3 - "$gate/native/w.video" "$d/none.video" "$gate/native/w.log" "$d/none.log" <<'PY'
import struct, sys
def pic(p):
    b = open(p, "rb").read(); w, h, _ = struct.unpack("<III", b[:12]); return w, h, b[12:]
w, h, a = pic(sys.argv[1]); _, _, n = pic(sys.argv[2])
px = lambda b, x, y: b[(y * w + x) * 4:(y * w + x) * 4 + 3]
# the program draws at 320x200, shown at 640x400: the keys bar is rows 80-99,
# 8 screen pixels a key; the last key's block is rows 120-159
keys = sum(1 for x in range(0, w, 8) if px(a, x, 90) == b"\xff\xff\xff")
nokeys = sum(1 for x in range(0, w, 8) if px(n, x, 90) == b"\xff\xff\xff")
la = [l.split()[3] for l in open(sys.argv[3])][:30]
ln = [l.split()[3] for l in open(sys.argv[4])][:30]
ok = keys == 2 and nokeys == 0 and px(a, 4, 130) != px(n, 4, 130) and a != n and la == ln
print(f"  keys counted in the picture: {keys} with input, {nokeys} without; frames before the first press the same: {la == ln}")
sys.exit(0 if ok else 1)
PY
	if [ $? -eq 0 ]; then
		PASS "input - A and Enter typed through the PS/2 keyboard reach the guest (two keys in its bar, the last key's colour), the mouse moves its dot, and the frames before the first press are the run without input"
	else
		FAIL "input - the picture does not show the input ($gate/native/w.video, $d/none.video)"
	fi
fi

# 3b. the sound: the PC speaker, the Sound Blaster 16 (DMA) and the OPL3 are
# heard, each frame has its 735 frames, and the cards are what makes it
# (the frame log of legs 1 and 2 already holds every frame's sound)
d="$gate/sound"; prepare "$d" hdd "$disk" '{"sound": "opl3"}'
sandbox_run "$d" "$frames" opl3 ""
printf '{"sound": "speaker"}\n' > "$d/settings"
sandbox_run "$d" "$frames" speaker ""
if ! frames_ran "$d/speaker.log" "$frames" || ! frames_ran "$d/opl3.log" "$frames"; then
	FAIL "sound - a run did not finish ($d)"
else
	python3 - "$gate/native/w.snd" "$gate/native/a.snd" "$d/opl3.snd" "$d/speaker.snd" "$frames" <<'PY'
import struct, sys
def load(p):
    b = open(p, "rb").read(); return struct.unpack("<%dh" % (len(b) // 2), b)
sb, nat, opl, spk = (load(p) for p in sys.argv[1:5]); frames = int(sys.argv[5])
size_ok = all(len(x) == frames * 735 * 2 for x in (sb, nat, opl, spk))
# the speaker sounds 9 ticks of every 32, the others all the time
heard = lambda x: sum(1 for v in x[20 * 1470:] if v) > len(x) // 20
# the speaker alone is a 440 Hz square: two levels; the cards add others
levels = lambda x: len(set(x[60 * 1470:61 * 1470]))
print(f"  735 frames a frame: {size_ok}; heard: sb16 {heard(sb)}, opl3 {heard(opl)}, speaker {heard(spk)}; "
      f"native == sandbox: {sb == nat}; the three settings differ: {len({sb, opl, spk}) == 3}; "
      f"levels in frame 60: {levels(sb)}, {levels(opl)}, {levels(spk)}")
sys.exit(0 if size_ok and heard(sb) and heard(opl) and heard(spk) and sb == nat and len({sb, opl, spk}) == 3 else 1)
PY
	if [ $? -eq 0 ]; then
		PASS "sound - 735 stereo frames every frame, native == sandbox, and the Sound Blaster 16, the OPL3 and the PC speaker each change what is heard"
	else
		FAIL "sound - the sound is not what the test program plays ($d)"
	fi
fi

# 3c. the floppy: the program boots from a floppy (the BIOS reads it by DMA),
# the swap button puts the second floppy in, and the program reads it
d="$gate/floppy"; prepare "$d" floppy "$floppy1"
ln -s "$floppy2" "$d/floppy2.img"
printf '{"floppy": ["floppy1.img", "floppy2.img"]}\n' > "$d/slots"
SWAP=$(button "Floppy Swap"); R=$(button "Key R")
printf '150 b%s=1\n152 b%s=0\n180 b%s=1\n183 b%s=0\n' "$SWAP" "$SWAP" "$R" "$R" > "$d/input.txt"
printf '180 b%s=1\n183 b%s=0\n' "$R" "$R" > "$d/noswap.txt"
native_run "$d" "$frames" a "$d/input.txt"
sandbox_run "$d" "$frames" w "$d/input.txt"
sandbox_run "$d" "$frames" noswap "$d/noswap.txt"
if ! frames_ran "$d/w.log" "$frames" || ! frames_ran "$d/a.log" "$frames"; then
	FAIL "floppy - a run did not finish ($d)"
elif ! cmp -s "$d/a.log" "$d/w.log"; then
	FAIL "floppy - native and sandbox differ ($d/a.log, $d/w.log)"
else
	python3 - "$d/w.video" "$d/noswap.video" "$d/w.log" "$d/noswap.log" <<'PY'
import struct, sys
def pic(p):
    b = open(p, "rb").read(); w, h, _ = struct.unpack("<III", b[:12]); return w, h, b[12:]
w, h, a = pic(sys.argv[1]); _, _, n = pic(sys.argv[2])
px = lambda b, x, y: b[(y * w + x) * 4:(y * w + x) * 4 + 3]
# the sector byte's block (rows 100-119 at 320x200, 200-239 shown), in the
# VGA's default palette: 0x2C is yellow, 0xFA black (bytes in BGRA order)
before = [l.split()[3] for l in open(sys.argv[3])][:150] == [l.split()[3] for l in open(sys.argv[4])][:150]
ok = (w, h) == (640, 400) and px(a, 4, 220) == bytes.fromhex("00ffff") and px(n, 4, 220) == b"\0\0\0" and before
print(f"  {w}x{h}; the block after R: {px(a, 4, 220)[::-1].hex()} with the swap, {px(n, 4, 220)[::-1].hex()} without; "
      f"the pictures before the swap the same: {before}")
sys.exit(0 if ok else 1)
PY
	if [ $? -eq 0 ]; then
		PASS "floppy - booted from a floppy, native == sandbox; after Floppy Swap the program reads the second floppy's first byte, without it its own"
	else
		FAIL "floppy - the swap did not reach the program ($d)"
	fi
fi

# 3d. the CD drives: the test program (tests/boot/cdtest.asm, from the hard
# disk) asks both drives of the secondary IDE channel what a CD driver asks,
# every BIOS tick, and keeps what it found at 0x600 (the first drive) and
# 0x640 (the second). Three small discs made here, each with its own
# MARKER.TXT. CD Swap is pressed at frames 100 and 170: A, then B, then A.
cdtest="$gate/shared/cdtest.img"
nasm -f bin -o "$gate/shared/cdtest.bin" "$root/tests/boot/cdtest.asm" || { echo "nasm failed" >&2; exit 2; }
python3 -c "b=open('$gate/shared/cdtest.bin','rb').read(); open('$cdtest','wb').write(b+bytes(1048576-len(b)))"
for x in A B C; do
	python3 "$here/tests/make-iso.py" "$gate/shared/disc$x.iso" "CDTEST_$x" "$x: test disc $x" || exit 2
done
d="$gate/cdrom"; prepare "$d" hdd "$cdtest"
for x in A B C; do ln -s "$gate/shared/disc$x.iso" "$d/disc$x.iso"; done
printf '{"hdd": ["cdtest.img"], "cdrom": ["discA.iso", "discB.iso"]}\n' > "$d/slots"
CDSWAP=$(button "CD Swap")
printf '100 b%s=1\n102 b%s=0\n170 b%s=1\n172 b%s=0\n' "$CDSWAP" "$CDSWAP" "$CDSWAP" "$CDSWAP" > "$d/input.txt"
native_run "$d" "$frames" a "$d/input.txt"
mv "$d/slots" "$d/slots.two"
printf '{"hdd": ["cdtest.img"], "cdrom": ["discA.iso"], "cdrom2": ["discC.iso"]}\n' > "$d/slots"
sandbox_run "$d" "$frames" drives "" --ram-out "$d/drives.ram"
mv "$d/slots.two" "$d/slots"
sandbox_run "$d" "$frames" w "$d/input.txt" --ram-out "$d/w.ram"
sandbox_run "$d" "$frames" noswap "" --ram-out "$d/noswap.ram"
sandbox_run "$d" "$frames" rr "$d/input.txt" --rerecord --ram-out "$d/rr.ram"
sandbox_run "$d" 135 first "$d/input.txt" --save-at 135 --state-file "$d/half.st"
sandbox_run "$d" "$((frames - 135))" second "$d/input.txt" --load "$d/half.st" --ram-out "$d/second.ram"
if ! frames_ran "$d/w.log" "$frames" || ! frames_ran "$d/a.log" "$frames" || ! frames_ran "$d/drives.log" "$frames"; then
	FAIL "cdrom - a run did not finish ($d)"
elif ! cmp -s "$d/a.log" "$d/w.log"; then
	FAIL "cdrom - native and sandbox differ ($d/a.log, $d/w.log)"
else
	python3 - "$d" "$frames" <<'PY2'
import struct, sys
d, frames = sys.argv[1], int(sys.argv[2])
def drive(ram, at):
    marker, result, nr, ua, reads, n = struct.unpack_from("<BBHHHB", ram, at)
    return {"marker": chr(marker) if marker else "-", "result": result, "notready": nr,
            "unitattention": ua, "reads": reads, "seen": ram[at + 16:at + 16 + n].decode("latin-1")}
ram = {t: open(f"{d}/{t}.ram", "rb").read() for t in ("w", "noswap", "rr", "second", "drives")}
w, n, two = drive(ram["w"], 0x600), drive(ram["noswap"], 0x600), drive(ram["drives"], 0x640)
log = lambda t: [l.split()[3] for l in open(f"{d}/{t}.log")]
before = log("w")[:100] == log("noswap")[:100]
after = log("w")[100:] != log("noswap")[100:]
rr = open(f"{d}/rr.log").read() == open(f"{d}/w.log").read() and ram["rr"] == ram["w"]
tail = open(f"{d}/w.log").readlines()[135:]
session = open(f"{d}/second.log").readlines() == tail and ram["second"] == ram["w"]
print(f"  with the swaps: {w}")
print(f"  without:        {n}")
print(f"  second drive:   {two}; the first drive then: {drive(ram['drives'], 0x600)['seen']}; "
      f"no second drive without its disc: {drive(ram['w'], 0x640)['result'] == 0xFF}")
print(f"  frames before the first swap the same: {before}; after it different: {after}; "
      f"rerecord == straight: {rr}; state saved at 135, loaded in another process: {session}")
ok = (w["seen"] == "ABA" and w["marker"] == "A" and w["notready"] == n["notready"] + 2
      and w["unitattention"] == n["unitattention"] + 2 and n["seen"] == "A"
      and two["seen"] == "C" and drive(ram["drives"], 0x600)["seen"] == "A"
      and drive(ram["w"], 0x640)["result"] == 0xFF and before and after and rr and session)
sys.exit(0 if ok else 1)
PY2
	if [ $? -eq 0 ]; then
		PASS "cdrom - native == sandbox; the program reads disc A, and after each CD Swap the drive answers NOT READY, then UNIT ATTENTION, then reads the next disc (A, B, A); the same through a savestate around every frame and one loaded by another process; a disc for the second drive gives a second drive"
	else
		FAIL "cdrom - the drives are not what the program should see ($d)"
	fi
fi

# 3e. the PCI sound cards (issue 812): the sound setting's "ac97" and "hda".
# The test program (tests/boot/soundtest.asm, from the hard disk) looks for
# a sound card on the PCI bus by its class, as a driver does, and plays a
# 750 Hz square wave through the one it finds by DMA; it keeps at 0x600 what
# it found and how far it got. Each card on both machines (the 440FX and the
# Q35): the card is the one the setting names, it plays, the tone is what
# Chimera gets each frame, native == sandbox; on the 440FX the same through a
# savestate around every frame and one loaded by another process. Without
# the setting (the default, the Sound Blaster 16) the program finds no PCI
# card and nothing is heard. Both devices are in both builds' device lists.
built=""
for b in qemu-native qemu-guest; do
	f="$root/build/$b/x86_64-softmmu-config-devices.mak"
	if grep -qx 'CONFIG_AC97=y' "$f" 2>/dev/null && grep -qx 'CONFIG_HDA=y' "$f"; then built="$built $b"; fi
done
sndtest="$gate/shared/soundtest.img"
nasm -f bin -o "$gate/shared/soundtest.bin" "$root/tests/boot/soundtest.asm" || { echo "nasm failed" >&2; exit 2; }
python3 -c "b=open('$gate/shared/soundtest.bin','rb').read(); open('$sndtest','wb').write(b+bytes(1048576-len(b)))"
d="$gate/pcisound"; prepare "$d" hdd "$sndtest"
for card in ac97 hda; do
	for m in pc q35; do
		printf '{"sound": "%s", "machine": "%s"}\n' "$card" "$m" > "$d/settings"
		( cd "$d" && env CHIMERA_FRAMES="$frames" CHIMERA_FRAMELOG="n-$card-$m.log" CHIMERA_RAMHASH_EVERY=60 \
			CHIMERA_AUDIO_OUT="n-$card-$m.snd" CHIMERA_RAM_OUT="n-$card-$m.ram" "$native" > "n-$card-$m.out" 2>&1 )
		sandbox_run "$d" "$frames" "w-$card-$m" "" --ram-out "$d/w-$card-$m.ram"
	done
	printf '{"sound": "%s"}\n' "$card" > "$d/settings"
	sandbox_run "$d" "$frames" "rr-$card" "" --rerecord --ram-out "$d/rr-$card.ram"
	sandbox_run "$d" 150 "first-$card" "" --save-at 150 --state-file "$d/$card.st"
	sandbox_run "$d" "$((frames - 150))" "second-$card" "" --load "$d/$card.st" --ram-out "$d/second-$card.ram"
done
rm -f "$d/settings"
sandbox_run "$d" "$frames" w-default "" --ram-out "$d/w-default.ram"
python3 - "$d" "$frames" "$built" <<'PY3'
import struct, sys
d, frames, built = sys.argv[1], int(sys.argv[2]), sys.argv[3].split()
def found(t):
    r = open(f"{d}/{t}.ram", "rb").read()
    sig, ids, sub, stage, codec, ticks, moves = struct.unpack_from("<4sIBBxxIIIxxxx", r, 0x600)
    return {"ok": sig == b"SND1", "id": "%04x:%04x" % (ids & 0xFFFF, ids >> 16), "subclass": sub,
            "stage": stage, "codec": "%08x" % codec, "moves": moves}
def tone(t, first=150):
    b = open(f"{d}/{t}.snd", "rb").read()
    left = struct.unpack("<%dh" % (len(b) // 2), b)[0::2]
    size_ok = len(left) == (frames if not t.startswith("second") else frames - 150) * 735
    part = left[(first if not t.startswith("second") else 0) * 735:]
    loud = sum(1 for v in part if abs(v) > 1000)
    signs = [v > 0 for v in part if v]
    crossings = sum(1 for a, c in zip(signs, signs[1:]) if a != c)
    hz = crossings / 2 / (len(part) / 44100) if part else 0
    return size_ok, loud / max(len(part), 1), hz
want = {("ac97", "pc"): ("8086:2415", 1), ("ac97", "q35"): ("8086:2415", 1),
        ("hda", "pc"): ("8086:2668", 3), ("hda", "q35"): ("8086:293e", 3)}
ok = len(built) == 2
print(f"  CONFIG_AC97 and CONFIG_HDA in the device lists of: {' '.join(built) or 'none'}")
for (card, m), (vid, sub) in want.items():
    t = f"w-{card}-{m}"
    f = found(t); size_ok, loud, hz = tone(t)
    same = open(f"{d}/n-{card}-{m}.log").read() == open(f"{d}/{t}.log").read() \
        and open(f"{d}/n-{card}-{m}.ram", "rb").read() == open(f"{d}/{t}.ram", "rb").read()
    good = f["ok"] and f["id"] == vid and f["subclass"] == sub and f["stage"] == 3 and f["moves"] > 20 \
        and size_ok and loud > 0.9 and abs(hz - 750) < 15 and same
    ok = ok and good
    print(f"  {card} on {m}: found {f['id']} subclass {f['subclass']}, stage {f['stage']}, codec {f['codec']}, "
          f"{f['moves']} position changes; 735 frames a frame: {size_ok}; loud {loud:.3f} of the samples "
          f"from frame 150, {hz:.1f} Hz; native == sandbox: {same}")
for card in ("ac97", "hda"):
    log = lambda t: open(f"{d}/{t}.log").read()
    rr = log(f"rr-{card}") == log(f"w-{card}-pc") \
        and open(f"{d}/rr-{card}.ram", "rb").read() == open(f"{d}/w-{card}-pc.ram", "rb").read()
    tail = open(f"{d}/w-{card}-pc.log").readlines()[150:]
    second = open(f"{d}/second-{card}.log").readlines() == tail \
        and open(f"{d}/second-{card}.ram", "rb").read() == open(f"{d}/w-{card}-pc.ram", "rb").read()
    _, loud2, hz2 = tone(f"second-{card}")
    ok = ok and rr and second and loud2 > 0.9 and abs(hz2 - 750) < 15
    print(f"  {card}: a state around every frame == straight: {rr}; a state saved at frame 150, loaded by "
          f"another process: {second} ({hz2:.1f} Hz)")
f = found("w-default"); size_ok, loud, hz = tone("w-default")
quiet = f["ok"] and f["id"] == "0000:0000" and f["subclass"] == 0 and size_ok and loud == 0
ok = ok and quiet
print(f"  without the setting: found {f['id']}, loud {loud:.3f} of the samples")
sys.exit(0 if ok else 1)
PY3
if [ $? -eq 0 ]; then
	PASS "sound:pci - AC97 and Intel HD Audio are built in; with the sound setting the program finds the card it names on the 440FX and the Q35 and plays its 750 Hz tone through it, which is what each frame's sound holds, native == sandbox; the same through a savestate around every frame and one loaded by another process; without the setting no PCI card and silence"
else
	FAIL "sound:pci - the PCI sound cards are not what the program should find and play ($d)"
fi

# 4. a savestate saved and loaded around every frame changes nothing
d="$gate/rerecord"; prepare "$d" hdd "$disk"
sandbox_run "$d" "$frames" rr "$input" --rerecord
if ! frames_ran "$d/rr.log" "$frames"; then
	FAIL "savestate:rerecord - the run did not run ($d/rr.out)"
elif cmp -s "$d/rr.log" "$gate/native/w.log"; then
	PASS "savestate:rerecord - saved and loaded around every frame, every frame is the straight run's"
else
	FAIL "savestate:rerecord - the run differs from the straight one ($d/rr.log)"
fi

# 5. a state saved in one process, loaded in another, goes on as the straight run
d="$gate/session"; prepare "$d" hdd "$disk"
half=$((frames / 2))
sandbox_run "$d" "$half" first "$input" --save-at "$half" --state-file "$d/half.st"
sandbox_run "$d" "$((frames - half))" second "$input" --load "$d/half.st"
if ! frames_ran "$d/second.log" "$((frames - half))"; then
	FAIL "savestate:session - the second process did not run ($d/second.out)"
elif tail -n "$((frames - half))" "$gate/native/w.log" | cmp -s - "$d/second.log"; then
	PASS "savestate:session - a state saved after frame $half and loaded by another process runs frames $half-$((frames - 1)) as the straight run did"
else
	FAIL "savestate:session - the loaded run differs from the straight one ($d/second.log)"
fi

# ---- the hard disk's writes, kept in memory (issue 761) ----------------------
# tests/boot/disktest.asm writes MIB mebibytes from LBA 2048 on, every eighth
# sector zeros, reads four sectors back and leaves 'P' (or 'F', or 'E') at
# 0000:0500 with the count of sectors written at 0000:0504.
# result <ram file>: "<letter> <sectors written>"
result() { python3 -c "import sys,struct; b=open(sys.argv[1],'rb').read(); print(chr(b[0x500]), struct.unpack_from('<I', b, 0x504)[0])" "$1" 2>/dev/null; }
# a sparse disk (of 1 GiB, or <MiB of disk>) starting with the program, assembled for <MiB>
disktest() { # disktest <MiB> <image> [<MiB of disk>]
	nasm -f bin -DMIB="$1" -o "$2.bin" "$root/tests/boot/disktest.asm" || return 1
	python3 -c "import sys; f=open(sys.argv[2],'wb'); f.write(open(sys.argv[1],'rb').read()); f.truncate(int(sys.argv[3]) << 20)" "$2.bin" "$2" "${3:-1024}"
}
dsettings='{"ramMiB": "16", "portAccessNs": 0}'
dframes=600

# 6. 160 MiB written and read back, native == sandbox, and a state saved half
# way and loaded in another process holds what was written before it
d="$gate/diskwrites"; mkdir -p "$gate/shared"
if disktest 160 "$gate/shared/disk160.img"; then
	prepare "$d" hdd "$gate/shared/disk160.img" "$dsettings"
	( cd "$d" && env CHIMERA_FRAMES="$dframes" CHIMERA_FRAMELOG=a.log CHIMERA_RAMHASH_EVERY=60 CHIMERA_RAM_OUT=a.ram "$native" > a.out 2>&1 )
	sandbox_run "$d" "$dframes" w "" --ram-out "$d/w.ram"
	half=$((dframes / 4))
	sandbox_run "$d" "$half" first "" --save-at "$half" --state-file "$d/q.st"
	sandbox_run "$d" "$((dframes - half))" second "" --load "$d/q.st" --ram-out "$d/second.ram"
	na="$(result "$d/a.ram")" wa="$(result "$d/w.ram")" sa="$(result "$d/second.ram")"
	if [ "$na" = "P 327680" ] && [ "$wa" = "P 327680" ] && [ "$sa" = "P 327680" ] && cmp -s "$d/a.log" "$d/w.log" \
		&& tail -n "$((dframes - half))" "$d/w.log" | cmp -s - "$d/second.log"; then
		PASS "disk:writes - 160 MiB written (one sector in eight zeros) and four sectors read back as written, native == sandbox on every frame; a state saved after frame $half, loaded by another process, reads them back too"
	else
		FAIL "disk:writes - native '$na', sandbox '$wa', after a load '$sa' (want P 327680), logs $(cmp -s "$d/a.log" "$d/w.log" && echo same || echo differ) ($d)"
	fi
else
	FAIL "disk:writes - nasm could not assemble tests/boot/disktest.asm"
fi

# 7. a sandbox whose memory runs out under the disk's writes says so in words:
# a 256 MiB arena (16 MiB of it RAM) and 600 MiB to write
d="$gate/diskfull"
if disktest 600 "$gate/shared/disk600.img"; then
	prepare "$d" hdd "$gate/shared/disk600.img" "$dsettings"
	sandbox_run "$d" "$dframes" w "" --layout 64,16,320,256,256 --ram-out "$d/w.ram"
	if grep -q "the core aborted" "$d/w.out" && grep -q "hard disk writes kept in memory reached [0-9]* MiB, and the core has no memory left" "$d/w.out"; then
		PASS "disk:full - out of memory under 600 MiB of writes, the core stops saying so: $(grep -o "reached [0-9]* MiB" "$d/w.out" | head -1)"
	else
		FAIL "disk:full - the core did not stop with the message ($d/w.out: $(tail -c 300 "$d/w.out" | tr '\n' ' '))"
	fi
else
	FAIL "disk:full - nasm could not assemble tests/boot/disktest.asm"
fi

# ---- Export Save Data: the hard disk (issue 788) ----------------------------
# (These two tests keep their folder in sv, because sandbox_run changes d.)
# 8. 8 MiB written to a 64 MiB raw disk, then exported: the export is the disk
# with those writes and nothing else changed, native == sandbox, and the
# project's file is as it was. Given back as the hard disk of another project,
# with a program on a floppy that only reads (disktest.asm -DCHECKONLY), the
# machine reads the writes back from it.
sv="$gate/savedata"; rm -rf "$sv"; mkdir -p "$sv"
if disktest 8 "$gate/shared/disk8.img" 64 && nasm -f bin -DMIB=8 -DCHECKONLY -o "$gate/shared/check8.bin" "$root/tests/boot/disktest.asm"; then
	before="$(sha1sum < "$gate/shared/disk8.img")"
	prepare "$sv/run" hdd "$gate/shared/disk8.img" "$dsettings"
	mkdir -p "$sv/native" "$sv/sandbox"
	( cd "$sv/run" && env CHIMERA_FRAMES=120 CHIMERA_RAM_OUT=a.ram CHIMERA_SAVEDATA_OUT="$sv/native" "$native" > a.out 2>&1 )
	sandbox_run "$sv/run" 120 w "" --ram-out "$sv/run/w.ram" --savedata-out "$sv/sandbox"
	wa="$(result "$sv/run/w.ram")"
	checked="$(python3 "$here/tests/check-export.py" "$gate/shared/disk8.img" "$sv/sandbox/disk8.img" 8 2>&1)"
	# given back: the exported disk in the Hard disk slot, the reader on a floppy
	mkdir -p "$sv/back"
	for f in $firmware; do cp "$root/extern/qemu/pc-bios/$f" "$sv/back/$f"; done
	cp "$sv/sandbox/disk8.img" "$sv/back/disk8.img"
	python3 -c "import sys; b=open(sys.argv[1],'rb').read(); open(sys.argv[2],'wb').write(b+bytes(1474560-len(b)))" "$gate/shared/check8.bin" "$sv/back/check8.img"
	printf '{"hdd": ["disk8.img"], "floppy": ["check8.img"]}\n' > "$sv/back/slots"
	printf '%s\n' "$dsettings" > "$sv/back/settings"
	sandbox_run "$sv/back" 60 w "" --ram-out "$sv/back/w.ram"
	ba="$(result "$sv/back/w.ram")"
	if [ "$wa" = "P 16384" ] && [ "${checked%%:*}" = "ok" ] && cmp -s "$sv/native/disk8.img" "$sv/sandbox/disk8.img" \
		&& [ "$(sha1sum < "$gate/shared/disk8.img")" = "$before" ] && [ "$ba" = "P 16384" ]; then
		PASS "savedata:raw - the exported hard disk is the 64 MiB image with the 8 MiB the machine wrote ($checked), native == sandbox, the project's file unchanged; given back as the hard disk of another project, a reader on a floppy finds the writes"
	else
		FAIL "savedata:raw - writer '$wa', export: $checked, native $(cmp -s "$sv/native/disk8.img" "$sv/sandbox/disk8.img" && echo "==" || echo "!=") sandbox, file $([ "$(sha1sum < "$gate/shared/disk8.img")" = "$before" ] && echo unchanged || echo CHANGED), given back '$ba' (want P 16384) ($sv)"
	fi
else
	FAIL "savedata:raw - nasm could not assemble tests/boot/disktest.asm"
fi

# 9. The same on a qcow2 disk: the export is a qcow2 that qemu-img finds
# without errors and whose disk is the writes over the original. Needs
# qemu-img (the qemu-utils package), and says SKIP without it.
sv="$gate/savedata-qcow2"; rm -rf "$sv"; mkdir -p "$sv"
if ! command -v qemu-img > /dev/null 2>&1; then
	SKIP "savedata:qcow2 - no qemu-img"
elif qemu-img convert -f raw -O qcow2 "$gate/shared/disk8.img" "$gate/shared/disk8.qcow2" 2> "$sv/convert.err"; then
	before="$(sha1sum < "$gate/shared/disk8.qcow2")"
	prepare "$sv/run" hdd "$gate/shared/disk8.qcow2" "$dsettings"
	mkdir -p "$sv/native" "$sv/sandbox"
	( cd "$sv/run" && env CHIMERA_FRAMES=120 CHIMERA_RAM_OUT=a.ram CHIMERA_SAVEDATA_OUT="$sv/native" "$native" > a.out 2>&1 )
	sandbox_run "$sv/run" 120 w "" --ram-out "$sv/run/w.ram" --savedata-out "$sv/sandbox"
	wa="$(result "$sv/run/w.ram")"
	qemu-img check -f qcow2 "$sv/sandbox/disk8.qcow2" > "$sv/check.txt" 2>&1; qc=$?
	qemu-img convert -f qcow2 -O raw "$sv/sandbox/disk8.qcow2" "$sv/disk8.raw" 2>> "$sv/check.txt"
	checked="$(python3 "$here/tests/check-export.py" "$gate/shared/disk8.img" "$sv/disk8.raw" 8 2>&1)"
	if [ "$wa" = "P 16384" ] && [ "$qc" -eq 0 ] && [ "${checked%%:*}" = "ok" ] && cmp -s "$sv/native/disk8.qcow2" "$sv/sandbox/disk8.qcow2" \
		&& [ "$(sha1sum < "$gate/shared/disk8.qcow2")" = "$before" ]; then
		PASS "savedata:qcow2 - the exported qcow2 ($(wc -c < "$sv/sandbox/disk8.qcow2") bytes, the original $(wc -c < "$gate/shared/disk8.qcow2")) passes qemu-img check and holds the 8 MiB written over the original ($checked), native == sandbox, the project's file unchanged"
	else
		FAIL "savedata:qcow2 - writer '$wa', qemu-img check $qc ($(tail -1 "$sv/check.txt")), $checked, native $(cmp -s "$sv/native/disk8.qcow2" "$sv/sandbox/disk8.qcow2" && echo "==" || echo "!=") sandbox ($sv)"
	fi
else
	FAIL "savedata:qcow2 - qemu-img could not make the image ($(cat "$sv/convert.err"))"
fi

# ---- free systems, outside the repository -----------------------------------
real="${QEMU_FRAMES_REAL:-1800}"
real_leg() { # real_leg <name> <iso> <settings>
	name="$1" iso="$2"
	if [ -z "$iso" ] || [ ! -f "$iso" ]; then
		SKIP "$name - no disc (set QEMU_${name%%:*}_ISO)"
		return
	fi
	d="$gate/$name"; prepare "$d" cdrom "$(cd "$(dirname "$iso")" && pwd)/$(basename "$iso")" "$3"
	native_run "$d" "$real" a ""
	sandbox_run "$d" "$real" w "" --state-out "$d/w.state"
	if ! frames_ran "$d/w.log" "$real" || ! frames_ran "$d/a.log" "$real"; then
		FAIL "$name - a run did not finish $real frames ($d)"
	elif cmp -s "$d/a.log" "$d/w.log" && cmp -s "$d/a.state" "$d/w.state"; then
		PASS "$name - $(basename "$iso"), $real frames: native == sandbox on every frame's picture, RAM every 60 frames and the state stream; $(grep -o '[0-9.]* frames a second' "$d/w.out")"
	else
		FAIL "$name - native and sandbox differ ($d/a.log, $d/w.log)"
	fi
}
real_leg DOS:freedos "${QEMU_DOS_ISO:-}" '{"bootOrder": "cdrom-first"}'
real_leg LINUX:linux "${QEMU_LINUX_ISO:-}" '{"bootOrder": "cdrom-first"}'

echo "gate: $pass passed, $fail failed, $skip skipped"
[ "$fail" -eq 0 ]
