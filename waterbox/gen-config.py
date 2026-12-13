#!/usr/bin/env python3
"""Writes waterbox/waterbox.config and waterbox/default_keybinds.json.

The button list is read from the driver's own table (chimera_keys in
waterbox/chimera-driver.c), so the order of the buttons - the wire format -
is the driver's by construction. Run it after changing the table or a
setting, and commit what it writes:

    python3 waterbox/gen-config.py
"""
import json, os, re

here = os.path.dirname(os.path.abspath(__file__))
src = open(os.path.join(here, "chimera-driver.c")).read()
table = src[src.index("static const ChimeraKey chimera_keys[] = {"):]
table = table[:table.index("};")]
keys = re.findall(r'\{ "(Key [A-Za-z0-9]+)", KEY_[A-Z0-9_]+ \}', table)
assert len(keys) == len(set(keys)) and len(keys) > 90, len(keys)
buttons = keys + ["Mouse Left", "Mouse Right", "Mouse Middle", "Reset", "Power", "Floppy Swap", "CD Swap"]

# What Chimera's key configuration calls each key (its key_codes.inc), for the
# default bindings; a key left out here is unbound by default.
host = {
    "Escape": "Escape", "PrintScreen": "PrintScreen", "ScrollLock": "ScrollLock",
    "Pause": "Pause", "Grave": "Backtick", "Minus": "Minus", "Equals": "Equals",
    "Backspace": "Backspace", "Tab": "Tab", "LeftBracket": "LeftBracket",
    "RightBracket": "RightBracket", "Backslash": "Backslash", "CapsLock": "CapsLock",
    "Semicolon": "Semicolon", "Quote": "Apostrophe", "Enter": "Enter",
    "LeftShift": "Shift, LeftShift", "RightShift": "RightShift",
    "Comma": "Comma", "Period": "Period", "Slash": "Slash",
    "LeftCtrl": "Ctrl, LeftCtrl", "LeftWin": "LeftWin", "LeftAlt": "Alt, LeftAlt",
    "Space": "Space", "RightAlt": "RightAlt", "RightWin": "RightWin", "Menu": "Apps",
    "RightCtrl": "RightCtrl", "Insert": "Insert", "Home": "Home", "PageUp": "PageUp",
    "Delete": "Delete", "End": "End", "PageDown": "PageDown", "Up": "Up",
    "Left": "Left", "Down": "Down", "Right": "Right", "NumLock": "NumLock",
    "KeypadDivide": "KeypadDivide", "KeypadMultiply": "KeypadMultiply",
    "KeypadMinus": "KeypadSubtract", "KeypadPlus": "KeypadAdd",
    "KeypadEnter": "KeypadEnter", "KeypadPeriod": "KeypadDecimal",
}
for i in range(1, 13):
    host[f"F{i}"] = f"F{i}"
for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ":
    host[c] = c
for d in "0123456789":
    host[d] = f"Number{d}"
    host[f"Keypad{d}"] = f"Keypad{d}"

# a column's header in TAStudio (one to eight characters)
headers_special = {
    "Escape": "Esc", "PrintScreen": "PrtSc", "ScrollLock": "ScrLk", "Grave": "`",
    "Minus": "-", "Equals": "=", "Backspace": "Bksp", "LeftBracket": "[",
    "RightBracket": "]", "Backslash": "\\", "CapsLock": "Caps", "Semicolon": ";",
    "Quote": "'", "LeftShift": "LShift", "Less": "<>", "Comma": ",", "Period": ".",
    "Slash": "/", "RightShift": "RShift", "LeftCtrl": "LCtrl", "LeftWin": "LWin",
    "LeftAlt": "LAlt", "RightAlt": "RAlt", "RightWin": "RWin", "RightCtrl": "RCtrl",
    "Insert": "Ins", "PageUp": "PgUp", "Delete": "Del", "PageDown": "PgDn",
    "Up": "↑", "Down": "↓", "Left": "←", "Right": "→",
    "NumLock": "NumLk", "KeypadDivide": "KP/", "KeypadMultiply": "KP*",
    "KeypadMinus": "KP-", "KeypadPlus": "KP+", "KeypadEnter": "KPEnter",
    "KeypadPeriod": "KP.",
}
# the one character a button writes into a movie's text
mnemonic_special = {
    "Escape": "e", "PrintScreen": "p", "ScrollLock": "s", "Pause": "P", "Grave": "`",
    "Minus": "-", "Equals": "=", "Backspace": "b", "Tab": "t", "LeftBracket": "[",
    "RightBracket": "]", "Backslash": "\\", "CapsLock": "c", "Semicolon": ";",
    "Quote": "'", "Enter": "n", "LeftShift": "s", "Less": "<", "Comma": ",",
    "Period": ":", "Slash": "/", "RightShift": "s", "LeftCtrl": "c", "LeftWin": "w",
    "LeftAlt": "a", "Space": "_", "RightAlt": "a", "RightWin": "w", "Menu": "m",
    "RightCtrl": "c", "Insert": "i", "Home": "h", "PageUp": "u", "Delete": "d",
    "End": "e", "PageDown": "v", "Up": "^", "Left": "<", "Down": "v", "Right": ">",
    "NumLock": "N", "KeypadDivide": "/", "KeypadMultiply": "*", "KeypadMinus": "-",
    "KeypadPlus": "+", "KeypadEnter": "n", "KeypadPeriod": ":",
}
mnemonics, headers, binds = {}, {}, {}
for k in keys:
    n = k[4:]
    if n in mnemonic_special:
        m = mnemonic_special[n]
    elif n.startswith("Keypad"):
        m = n[-1]
    elif re.fullmatch(r"F\d+", n):
        m = n[-1]
    else:
        m = n
    assert len(m) == 1 and m not in ".|", (k, m)
    mnemonics[k] = m
    headers[k] = headers_special.get(n, n if len(n) <= 8 else n[:8])
    if n.startswith("Keypad") and n[6:].isdigit():
        headers[k] = "KP" + n[6:]
    binds[k] = host.get(n, "")
for b, m, h, bind in (("Mouse Left", "l", "MLeft", "WMouse L"), ("Mouse Right", "r", "MRight", "WMouse R"),
                      ("Mouse Middle", "m", "MMid", "WMouse M"), ("Reset", "R", "Reset", ""),
                      ("Power", "O", "Power", ""), ("Floppy Swap", "F", "FdSwap", ""),
                      ("CD Swap", "C", "CdSwap", "")):
    mnemonics[b], headers[b], binds[b] = m, h, bind

S = "It is part of the machine, so a movie needs the same value."
config = {
    "coreName": "QEMU",
    "systemId": "PC",
    "systemNames": {"PC": "IBM PC compatible"},
    "author": "Fabrice Bellard and the QEMU contributors; Chimera core by Sergio Martin",
    "url": "https://github.com/ToolAssisted-run/chimera-core-qemu",
    "runsOn": ["windows-x86_64", "linux-x86_64", "macos-x86_64"],
    "romFile": "rom",
    "deterministic": True,
    "memoryLayoutMiB": [512, 16, 320, 256, 6144],
    "_memoryLayoutMiB_note": "sbrk, sealed, invisible, plain, mmap. glib lives on the heap; the machine's RAM (up to 1 GiB), QEMU's coroutine stacks and the disk overlay (in 32 MiB slabs, issue 761) in the mmap arena; the 256 MiB of translated code in invisible memory (patch 0003), which no savestate carries and StateLoaded flushes.",
    "video": {
        "_comment": "the buffer's capacity: VBE's largest mode with 16 MiB of video memory. The live size comes from GetVideoWidth/Height each frame (720x400 for text, 640x400 for mode 13h, the mode's own size for VBE).",
        "width": 2560, "height": 1600,
        "virtualWidth": 640, "virtualHeight": 480,
        "vsyncNumerator": 60, "vsyncDenominator": 1,
        "getBgra": "GetVideoBgra",
    },
    "audio": {
        "_comment": "the mix of the PC speaker and the sound setting's card (the Sound Blaster 16 and the OPL3, the OPL3 alone, an AC97 or Intel HD Audio), 735 stereo frames a frame (44100 / 60) taken at the frame's end",
        "rate": 44100, "samplesPerFrame": 735, "channels": 2, "get": "GetAudio",
    },
    "extensions": {".iso": "PC", ".img": "PC", ".qcow2": "PC", ".hdd": "PC", ".raw": "PC", ".ima": "PC", ".flp": "PC", ".vfd": "PC"},
    "input": {
        "name": "PC Keyboard and Mouse",
        "_comment": "The order is the wire format (chimera_keys in waterbox/chimera-driver.c, then the mouse's buttons, Reset, Power, Floppy Swap and CD Swap); never reorder it. Wider than 64 buttons, so everything comes through SetButton. A key is held while its button is: the driver sends the PS/2 keyboard a press and a release at the frame boundaries where the level changes. The mouse axes are its movement during the frame, in the mouse's own counts.",
        "buttons": buttons,
        "mnemonics": mnemonics,
        "headers": headers,
        "axes": [
            {"name": "Mouse X", "min": -127, "max": 127, "neutral": 0, "header": "mX"},
            {"name": "Mouse Y", "min": -127, "max": 127, "neutral": 0, "header": "mY"},
        ],
        "tastudioColumns": ["Key Enter", "Key Space", "Key Escape", "Key Up", "Key Down",
                            "Key Left", "Key Right", "Mouse Left", "Mouse X", "Mouse Y"],
    },
    "settings": [
        {"name": "machine", "display": "setting.machine", "description": "setting.machine.about",
         "type": "enum", "options": ["pc", "q35"], "default": "pc", "sync": True,
         "optionLabels": {"pc": "setting.machine.pc", "q35": "setting.machine.q35"}},
        {"name": "cpu", "display": "setting.cpu", "description": "setting.cpu.about",
         "type": "enum", "options": ["pentium3", "pentium", "pentium2", "athlon", "qemu32", "qemu64", "core2duo"],
         "default": "pentium3", "sync": True,
         "optionLabels": {o: f"setting.cpu.{o}" for o in ["pentium3", "pentium", "pentium2", "athlon", "qemu32", "qemu64", "core2duo"]}},
        {"name": "cpuSpeed", "display": "setting.cpuspeed", "description": "setting.cpuspeed.about",
         "type": "enum", "options": ["250", "1000", "500", "125", "62", "31"], "default": "250", "sync": True,
         "optionLabels": {o: f"setting.cpuspeed.{o}" for o in ["250", "1000", "500", "125", "62", "31"]}},
        {"name": "ramMiB", "display": "setting.rammib", "description": "setting.rammib.about",
         "type": "enum", "options": ["128", "16", "32", "64", "256", "512", "1024"], "default": "128", "sync": True},
        {"name": "vga", "display": "setting.vga", "description": "setting.vga.about",
         "type": "enum", "options": ["std", "cirrus", "bochs-display"], "default": "std", "sync": True,
         "optionLabels": {o: f"setting.vga.{o}" for o in ["std", "cirrus", "bochs-display"]}},
        {"name": "bootOrder", "display": "setting.bootorder", "description": "setting.bootorder.about",
         "type": "enum", "options": ["auto", "hdd-first", "cdrom-first", "floppy-first"], "default": "auto", "sync": True,
         "optionLabels": {o: f"setting.bootorder.{o}" for o in ["auto", "hdd-first", "cdrom-first", "floppy-first"]}},
        {"name": "sound", "display": "setting.sound", "description": "setting.sound.about",
         "type": "enum", "options": ["sb16", "opl3", "speaker", "ac97", "hda"], "default": "sb16", "sync": True,
         "optionLabels": {o: f"setting.sound.{o}" for o in ["sb16", "opl3", "speaker", "ac97", "hda"]}},
        {"name": "rtcStart", "display": "setting.rtcstart", "description": "setting.rtcstart.about",
         "type": "datetime", "default": 946684800, "sync": True},
        {"name": "portAccessNs", "display": "setting.portaccessns", "description": "setting.portaccessns.about",
         "type": "int", "min": 0, "max": 100000, "default": 1000, "sync": True},
        {"name": "diskLatencyUs", "display": "setting.disklatencyus", "description": "setting.disklatencyus.about",
         "type": "int", "min": 0, "max": 100000, "default": 0, "sync": True},
    ],
}

with open(os.path.join(here, "waterbox.config"), "w") as f:
    json.dump(config, f, indent=2, ensure_ascii=False)
    f.write("\n")

keybinds = {
    "_comment": "Default bindings: every key of the PC's keyboard on the same key of the host's, the mouse's buttons and movement on the host mouse. The 102nd key (between left Shift and Z on European keyboards), Reset, Power, Floppy Swap and CD Swap are unbound.",
    "AllTrollers": {config["input"]["name"]: binds},
    "AllTrollersAnalog": {config["input"]["name"]: {
        "Mouse X": {"Value": "RMouse X", "Mult": 1.0, "Deadzone": 0.0},
        "Mouse Y": {"Value": "RMouse Y", "Mult": 1.0, "Deadzone": 0.0},
    }},
}
with open(os.path.join(here, "default_keybinds.json"), "w") as f:
    json.dump(keybinds, f, indent=2, ensure_ascii=False)
    f.write("\n")
print(f"waterbox.config: {len(buttons)} buttons, {len(config['settings'])} settings")
