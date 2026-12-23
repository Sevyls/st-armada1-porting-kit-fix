#!/usr/bin/env python3
"""
armada-macos-fix: patch tool for Star Trek: Armada (GOG, v1.2 "RDNA fix")
running under Wine on macOS (Porting Kit / Sikarugir / Wineskin wrappers).

Patches YOUR OWN copies of Armada.exe and GOG's DirectX wrapper (ddraw.dll),
installs the armfix helper DLL and sets the required Wine registry values.
Nothing from GOG/Activision is shipped with this tool.

Usage:
    python3 patch_armada.py "/Applications/Star Trek Armada.app"
    python3 patch_armada.py --check "/Applications/Star Trek Armada.app"
    python3 patch_armada.py --restore "/Applications/Star Trek Armada.app"

--check shows the game version, what is patched (original / older fix /
current fix) and the Wine prefix (32/64-bit, Windows version) without
changing anything. Running the tool again after downloading a newer version
of the fix updates an installation patched by an older version.

Quit the game (and all Wine processes of the wrapper) before running it.
"""
import argparse
import hashlib
import os
import re
import shutil
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ARMFIX_DLL = os.path.join(HERE, "..", "bin", "Strlkup.dll")

GAME_SUBDIR = os.path.join("drive_c", "GOG Games", "Star Trek Armada")

# --------------------------------------------------------------------------
# Armada.exe  (GOG "1.2 RDNA fix", md5 below)
# --------------------------------------------------------------------------
EXE_MD5_ORIG = "75e9b46b9765b17b11ae810b781d365a"
EXE_MD5_PATCHED = "4a76589ed324f26e36f3c067f013d5a0"
# earlier versions and test builds of this fix; updated in place
EXE_MD5_PREVIOUS = ["b2c8914261185b0c998a83781d0bfbe4",
                    "eeb8ab4058ff3e76c1d872e9c6792376",
                    "f3415ee5641f0f30fdb2cc6e8f00b33a",
                    "517a5be3044184af8c40a8e0b2e85daa",
                    "9d63a1a7784e6d3c4df8c15f94558103",
                    "1884eea7d8cfd001bda1a71c9c6649f1",
                    "38a7eea3e3bedc51863fbe9b39f12ffa",
                    "8e9f535c6ddd9b57bb404f1e57cb159b"]

# (file offset, patched bytes hex). The original file is identified by its
# MD5 above, so no original game bytes need to be stored here (except the six
# bytes of EXE_CURSOR_THREAD_RESTORE, which undo a change of an earlier fix).

# 1) Display-mode lookup (VA 0x586fc0): if the requested WxHxBPP is not in the
#    adapter's mode list, return the first available mode instead of NULL.
#    Without it the game dereferences NULL at startup (page fault at 0x4).
EXE_MODE_FALLBACK = [
    (0x186fcb, "3e"),
    (0x186fee, "15"),
    (0x186fff, "8b018b40085f5e5dc20c0033c0ebf6"),
]

# 2) EnumDisplayModes callback (VA 0x58ab50): accept every mode from 640x480
#    up to 2048 px width instead of only 640x480/800x600/1024x768/1280x1024/
#    1600x1200, which a Mac display usually does not offer.
EXE_MODE_WHITELIST = [
    (0x18ab6f, "8b460881fa800200000f82ab0000003de00100000f82a000000081fa000800000f8794000000eb329090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090"),
]

# 3) Shell dialog templates (RT_DIALOG, DIALOGEX style 0x82000440):
#    add WS_EX_TOPMOST to exStyle (32 dialogs).
EXE_DIALOG_TOPMOST = [
    (0x238ed0, "0c"),
    (0x239568, "0c"),
    (0x23965c, "0c"),
    (0x239690, "08"),
    (0x2397c4, "0c"),
    (0x2397f8, "0c"),
    (0x23982c, "0c"),
    (0x239860, "0c"),
    (0x2398b4, "0c"),
    (0x239908, "0c"),
    (0x23995c, "0c"),
    (0x239990, "0c"),
    (0x2399c4, "0c"),
    (0x2399f8, "0c"),
    (0x239a2c, "0c"),
    (0x239a60, "0c"),
    (0x23a11c, "0c"),
    (0x23a150, "0c"),
    (0x23b024, "0c"),
    (0x23b078, "0c"),
    (0x23b8b4, "08"),
    (0x23bf38, "08"),
    (0x23bfdc, "08"),
    (0x23c040, "08"),
    (0x23c0c4, "08"),
    (0x23c128, "08"),
    (0x23c16c, "08"),
    (0x23c1b0, "08"),
    (0x23c254, "08"),
    (0x23c2d8, "08"),
    (0x23c39c, "08"),
    (0x23c460, "08"),
]

# 4) Display Mode list in Options -> Graphics Settings (filled at VA
#    0x543165): with 2) a Mac offers dozens of modes, the game's drop-down
#    list runs off the screen and can't scroll. Only list 32-bit modes with
#    a 4:3, 5:4, 16:9 or 16:10 shape (a widescreen-only display such as a
#    Studio Display offers no 4:3 mode at all; with 4:3/5:4 only the list
#    was empty, and OK then saved 640x480x8). The game's internal mode list
#    stays complete (startup fallback unaffected); the menu matches entries
#    by text. The call at 0x543175 goes to VA 0x58ab97 (unused bytes left by
#    patch 2), which jumps to the check in the zero padding after .text
#    (VA 0x5c9140; .text VirtualSize raised from 0x1c813d to 0x1c8200 so the
#    loader maps it), then the original bpp check at 0x586d30.
EXE_MODE_MENU_FILTER = [
    (0x18ab97, "e9a4e5030090909090909090909090909090909090909090909090909090"
               "9090909090909090909090909090909090"),
    (0x143176, "1d7a0400"),
    (0x1c9140, "8b4c240480790820752c6b01036b51040439d074266b01046b51040539d074"
               "1b6b01096b51041039d074106b010a6b51041039d0740530c0c2040089d9e9"
               "aedbfbff"),
    (0x000210, "00821c00"),   # .text VirtualSize
]

# 5) 8-bit fallback (VA 0x58b11f, in the device setup): the game skips a
#    display driver whose DDCAPS lack the 3D flag and then falls back to an
#    8-bit palettised (P8) mode. GOG's wrapper does not report that flag under
#    Wine, so the game ran in 8-bit: a band of garbled colours at the cursor's
#    height, banding, wrong colours. NOP the "je" so 16- and 32-bit modes are
#    used.
EXE_P8_FALLBACK = [
    (0x18b11f, "9090"),
]

# Earlier versions of this fix disabled the on-screen cursor thread (VA
# 0x475dbb "eb05", VA 0x583165 "31dbeb57") because of the band at the cursor;
# the band was really the 8-bit fallback above, and the current fix is tested
# with the thread on. Put the original instructions back when updating such a
# file.
EXE_CURSOR_THREAD_RESTORE = [
    (0x075dbb, "8b06"),
    (0x183165, "8b0f6a00"),
]

EXE_PATCHES = (EXE_MODE_FALLBACK + EXE_MODE_WHITELIST + EXE_DIALOG_TOPMOST
               + EXE_MODE_MENU_FILTER + EXE_P8_FALLBACK
               + EXE_CURSOR_THREAD_RESTORE)

# --------------------------------------------------------------------------
# ddraw.dll  (GOG.com DirectX 1-7 wrapper shipped with Armada, md5 below)
# --------------------------------------------------------------------------
DDRAW_MD5_ORIG = "096f1531c89e85032827d782a3108ad4"
DDRAW_MD5_PATCHED = "e48a7fcde2b28cb31b20f20475f6dbce"

# The wrapper hides the real dialog controls by moving them 21000 px
# (0x5208) to the right and widens the dialog by the same amount. macOS can't
# handle windows that wide (>10000 pt). Reduce the offset to 6000 (0x1770)
# in all 14 places (MoveWindow / GetWindowRect / ScreenToClient hooks).
DDRAW_PATCHES = [
    (0x0451c0, "7017"),
    (0x0451eb, "7017"),
    (0x045277, "7017"),
    (0x0452a2, "7017"),
    (0x045591, "7017"),
    (0x0455b0, "7017"),
    (0x0469ea, "7017"),
    (0x046a12, "7017"),
    (0x046a90, "7017"),
    (0x046ab9, "7017"),
    (0x0488e7, "7017"),
    (0x04893c, "7017"),
    (0x0489f0, "7017"),
    (0x048a29, "7017"),
]

# --------------------------------------------------------------------------
# Wine registry (HKCU, user.reg)
# --------------------------------------------------------------------------
REG_VALUES = [
    # load GOG's ddraw.dll from the game folder instead of Wine's builtin one
    ("Software\\\\Wine\\\\DllOverrides", "ddraw", "native,builtin"),
    # some old D3D games misbehave with the huge unified memory of Apple Silicon
    ("Software\\\\Wine\\\\Direct3D", "VideoMemorySize", "512"),
    # don't tie cursor clipping to one Cocoa window (it pins clicks to it)
    ("Software\\\\Wine\\\\Mac Driver", "UseConfinementCursorClipping", "n"),
    # "always on top" menu dialogs must not float above other apps after Cmd+Tab
    ("Software\\\\Wine\\\\Mac Driver", "WindowsFloatWhenInactive", "none"),
]


def md5(path):
    with open(path, "rb") as f:
        return hashlib.md5(f.read()).hexdigest()


# --------------------------------------------------------------------------
# Version / patch level / Wine prefix checks
# --------------------------------------------------------------------------
TESTED = "64-bit prefix, Windows XP 64-bit, Wine 10 (Sikarugir WS12 engine)"


def read_version(path):
    """(file version, product name) from a PE file's version resource."""
    data = open(path, "rb").read()
    ver, product = None, None
    i = data.find(struct.pack("<I", 0xFEEF04BD))          # VS_FIXEDFILEINFO
    if i >= 0 and i + 16 <= len(data):
        ms, ls = struct.unpack_from("<II", data, i + 8)
        ver = f"{ms >> 16}.{ms & 0xFFFF}.{ls >> 16}.{ls & 0xFFFF}"

        def string(name):
            key = name.encode("utf-16le") + b"\0\0"
            j = data.find(key, i)
            if not 0 < j < i + 4096:
                return None
            j = (j + len(key) + 3) & ~3
            e = j
            while e + 1 < len(data) and data[e:e + 2] != b"\0\0":
                e += 2
            return data[j:e].decode("utf-16le", "replace").strip() or None

        product = string("ProductName")
        sver = string("FileVersion")      # e.g. "1, 2, 0, 0" or "1.1.0.3494"
        if sver:
            ver = sver.replace(", ", ".").replace(",", ".")
    return ver, product


def patch_level(path, md5_orig, md5_patched, md5_previous=()):
    cur = md5(path)
    if cur == md5_patched:
        return "current", "patched with the current version of this fix"
    if cur in md5_previous:
        return "older", "patched with an older version of this fix (will be updated)"
    if cur == md5_orig:
        return "original", "original GOG file, not patched yet"
    return "unknown", "unknown file"


def explain_exe(path):
    """Clear message for an Armada.exe this tool doesn't know."""
    ver, product = read_version(path)
    if not product or "armada" not in product.lower():
        return f"this does not look like Star Trek: Armada (product: {product or '?'})"
    if ver and ver.startswith("1.2."):
        return (f"Armada {ver}, but not the GOG '1.2 RDNA fix' build (e.g. the CD "
                f"version or a modified/patched exe). Only the GOG build is supported "
                f"- reinstall it from GOG.")
    return (f"Armada {ver or '?'} - only version 1.2 from GOG ('1.2 RDNA fix') is "
            f"supported. Reinstall the game from GOG.")


def reg_value(text, key, name):
    """String value from a Wine .reg file (None if missing)."""
    start = text.lower().find(("[" + key + "]").lower())
    if start < 0:
        return None
    end = text.find("\n[", start + 1)
    body = text[start:end if end >= 0 else len(text)]
    prefix = f'"{name}"="'
    for line in body.splitlines():
        if line.lower().startswith(prefix.lower()):
            return line[len(prefix):].rstrip().rstrip('"')
    return None


WINVER_NAMES = {
    "winxp": "Windows XP (32-bit)", "winxp64": "Windows XP 64-bit",
    "win2003": "Windows Server 2003", "vista": "Windows Vista",
    "win7": "Windows 7", "win8": "Windows 8", "win81": "Windows 8.1",
    "win10": "Windows 10", "win11": "Windows 11",
    "win98": "Windows 98", "win2k": "Windows 2000",
}


def read_reg(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def check_prefix(prefix):
    """Describe the Wine prefix and compare it with the tested setup."""
    system = read_reg(os.path.join(prefix, "system.reg"))
    user = read_reg(os.path.join(prefix, "user.reg"))
    win = os.path.join(prefix, "drive_c", "windows")

    if "#arch=win32" in system or "#arch=win32" in user:
        bits = 32
    elif "#arch=win64" in system or os.path.isdir(os.path.join(win, "syswow64")):
        bits = 64
    else:
        bits = 32

    # Wine's Windows version: per-app setting, global setting, else what the
    # prefix reports in HKLM\...\CurrentVersion
    winver = (reg_value(user, "Software\\\\Wine\\\\AppDefaults\\\\Armada.exe", "Version")
              or reg_value(user, "Software\\\\Wine", "Version"))
    if winver:
        winname = WINVER_NAMES.get(winver.lower(), winver)
        nt = {"winxp": "5.1", "winxp64": "5.2", "win2003": "5.2"}.get(winver.lower())
    else:
        cv = "Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion"
        nt = reg_value(system, cv, "CurrentVersion")
        product = reg_value(system, cv, "ProductName") or "?"
        build = reg_value(system, cv, "CurrentBuildNumber") or "?"
        winname = f"{product} ({nt or '?'}, build {build})"

    engine = None
    try:
        import json
        with open(os.path.join(prefix, "info.json")) as f:
            engine = json.load(f).get("engine")
    except (OSError, ValueError):
        pass

    print(f"  Wine prefix: {bits}-bit, {winname}"
          + (f", engine {engine}" if engine else ""))
    notes = []
    if bits != 64:
        notes.append("32-bit prefix: not tested. The patched files are 32-bit "
                     "Windows files and should behave the same, but if the game "
                     "misbehaves, use a wrapper with a 64-bit prefix.")
    if nt == "5.1" and bits == 64:
        notes.append("Windows XP (32-bit) in a 64-bit prefix is unusual; "
                     "tested was Windows XP 64-bit.")
    elif nt not in ("5.1", "5.2"):
        notes.append("Windows version: not tested. If the game misbehaves, set "
                     "it to Windows XP 64-bit (Wineskin/Sikarugir: Advanced -> "
                     "Tools -> Config Utility (winecfg)).")
    if notes:
        print(f"  Note: tested setup is {TESTED}.")
        for n in notes:
            print("   - " + n)
    else:
        print("  -> matches the tested setup")


def report(game, prefix):
    """--check: show versions and patch levels, change nothing."""
    exe = find_file(game, "armada.exe")
    if exe:
        ver, product = read_version(exe)
        lvl, text = patch_level(exe, EXE_MD5_ORIG, EXE_MD5_PATCHED, EXE_MD5_PREVIOUS)
        print(f"  Armada.exe: {product or '?'} {ver or '?'} - {text}")
        if lvl == "unknown":
            print("    " + explain_exe(exe))
    else:
        print("  Armada.exe: not found")
    dd = find_file(game, "ddraw.dll")
    if dd:
        ver, product = read_version(dd)
        lvl, text = patch_level(dd, DDRAW_MD5_ORIG, DDRAW_MD5_PATCHED)
        print(f"  ddraw.dll: {product or '?'} {ver or '?'} - {text}")
    else:
        print("  ddraw.dll: not found (GOG's DirectX wrapper is missing)")
    strl = find_file(game, "strlkup.dll")
    if not os.path.exists(os.path.join(game, "strlkup0.dll")):
        print("  armfix: not installed")
    elif strl and os.path.exists(ARMFIX_DLL) and md5(strl) == md5(ARMFIX_DLL):
        print("  armfix: installed, current version")
    else:
        print("  armfix: installed, older version (will be updated)")
    user = read_reg(os.path.join(prefix, "user.reg"))
    missing = [n for k, n, v in REG_VALUES if (reg_value(user, k, n) or "").lower() != v.lower()]
    print("  registry: " + ("all values set" if not missing
                            else "missing/different: " + ", ".join(missing)))


def apply_patches(path, patches, md5_orig, md5_patched, name, md5_previous=()):
    cur = md5(path)
    if cur == md5_patched:
        print(f"  {name}: already patched")
        return
    if cur not in (md5_orig, *md5_previous):
        detail = explain_exe(path) if name == "Armada.exe" else \
            f"expected GOG's version ({md5_orig})"
        sys.exit(f"  {name}: unknown version (md5 {cur}).\n    {detail}\n"
                 f"  Aborting, nothing changed.")
    data = bytearray(open(path, "rb").read())
    for off, new in patches:
        new_b = bytes.fromhex(new)
        data[off:off + len(new_b)] = new_b
    if hashlib.md5(data).hexdigest() != md5_patched:
        sys.exit(f"  {name}: result hash mismatch; aborting, nothing written.")
    backup = path + ".orig"
    if cur == md5_orig and not os.path.exists(backup):
        shutil.copy2(path, backup)
    with open(path, "wb") as f:
        f.write(data)
    if cur == md5_orig:
        print(f"  {name}: patched (backup: {os.path.basename(backup)})")
    else:
        print(f"  {name}: updated to the current version of the fix")


def install_armfix(game):
    strl = find_file(game, "strlkup.dll")
    orig = os.path.join(game, "strlkup0.dll")
    if not os.path.exists(ARMFIX_DLL):
        sys.exit(f"  armfix: {ARMFIX_DLL} not found (build it with armfix/build.sh)")
    if not os.path.exists(orig):
        if not strl:
            sys.exit("  armfix: STRLKUP.DLL not found in the game folder")
        os.rename(strl, orig)
        strl = None
    target = strl or os.path.join(game, "STRLKUP.DLL")
    shutil.copy2(ARMFIX_DLL, target)
    cfg = os.path.join(game, "armfix.txt")
    if not os.path.exists(cfg):
        with open(cfg, "w") as f:
            f.write("13")
    print("  armfix: installed (original STRLKUP.DLL kept as strlkup0.dll)")


# --------------------------------------------------------------------------
# Game settings files (plain text, backed up as .orig before the first change)
# --------------------------------------------------------------------------
# ARMADA.PRF line 5 is the display mode: "... W H BPP 1 1". GOG ships
# "640 480 8"; 8-bit mode bands and garbles under Wine, and a widescreen-only
# Mac display has no 640x480. Only an 8-bit setting is changed.
PRF_MODE = ("1920", "1080", "32")

# RTS_CFG.h camera height limits: the original maximum (700) zooms out too
# little on a widescreen display; below a height of about 150 the camera
# can dip under the playfield and the 2D interface stops responding.
RTS_CFG_VALUES = [("OVERVIEW_MAX_HEIGHT", "700.0", "850.0"),
                  ("OVERVIEW_MIN_HEIGHT", "10.0", "150.0")]


def backup_once(path):
    if not os.path.exists(path + ".orig"):
        shutil.copy2(path, path + ".orig")


def fix_prf(game):
    prf = find_file(game, "armada.prf")
    if not prf:
        print("  ARMADA.PRF: not found (created by the game; run the tool again "
              "after the first start)")
        return
    with open(prf, "r", encoding="latin-1", newline="") as f:
        text = f.read()
    nl = "\r\n" if "\r\n" in text else "\n"
    lines = text.split(nl)
    f5 = lines[4].split() if len(lines) > 4 else []
    if len(f5) != 11:
        print("  ARMADA.PRF: unexpected format, left unchanged")
        return
    if f5[8] != "8":
        print(f"  ARMADA.PRF: display mode {f5[6]}x{f5[7]}x{f5[8]} kept")
        return
    backup_once(prf)
    f5[6:9] = PRF_MODE
    lines[4] = " ".join(f5)
    with open(prf, "w", encoding="latin-1", newline="") as f:
        f.write(nl.join(lines))
    print("  ARMADA.PRF: display mode set to " + "x".join(PRF_MODE)
          + " (change it in Options -> Graphics Settings)")


def fix_rts_cfg(game):
    cfg = find_file(game, "rts_cfg.h")
    if not cfg:
        print("  RTS_CFG.h: not found, zoom limits unchanged")
        return
    with open(cfg, "r", encoding="latin-1", newline="") as f:
        text = f.read()
    changed = []
    for name, old, new in RTS_CFG_VALUES:
        m = re.search(r"(float\s+" + name + r"\s*=\s*)([0-9.]+)", text)
        if m and m.group(2) == old:
            text = text[:m.start(2)] + new + text[m.end(2):]
            changed.append(f"{name} {old} -> {new}")
    if not changed:
        print("  RTS_CFG.h: zoom limits already set (or edited by hand), unchanged")
        return
    backup_once(cfg)
    with open(cfg, "w", encoding="latin-1", newline="") as f:
        f.write(text)
    print("  RTS_CFG.h: " + ", ".join(changed))


def find_file(folder, lower_name):
    for n in os.listdir(folder):
        if n.lower() == lower_name:
            return os.path.join(folder, n)
    return None


def set_reg_values(user_reg):
    with open(user_reg, "r", encoding="utf-8", errors="surrogateescape", newline="") as f:
        text = f.read()
    nl = "\r\n" if "\r\n" in text else "\n"
    if not os.path.exists(user_reg + ".orig"):
        shutil.copy2(user_reg, user_reg + ".orig")
    for key, name, value in REG_VALUES:
        header = "[" + key + "]"
        line = f'"{name}"="{value}"'
        start = text.find(header)
        if start < 0:
            text = text.rstrip(nl) + nl + nl + header + f" {int(time.time())}" + nl + line + nl
            continue
        body_start = text.find(nl, start) + len(nl)
        end = text.find(nl + "[", body_start)
        end = len(text) if end < 0 else end + len(nl)
        body = text[body_start:end]
        lines = body.split(nl)
        prefix = f'"{name}"='
        replaced = False
        for i, l in enumerate(lines):
            if l.lower().startswith(prefix.lower()):
                lines[i] = line
                replaced = True
        if not replaced:
            # insert after the last non-empty line of the section
            idx = len(lines)
            while idx > 0 and lines[idx - 1].strip() == "":
                idx -= 1
            lines.insert(idx, line)
        text = text[:body_start] + nl.join(lines) + text[end:]
    with open(user_reg, "w", encoding="utf-8", errors="surrogateescape", newline="") as f:
        f.write(text)
    print("  registry: ddraw override, VideoMemorySize, UseConfinementCursorClipping,\n"
          "            WindowsFloatWhenInactive set")


def restore(game, prefix):
    for name in ("Armada.exe", "ddraw.dll", "ARMADA.PRF", "RTS_CFG.h"):
        p = find_file(game, name.lower())
        if p and os.path.exists(p + ".orig"):
            shutil.copy2(p + ".orig", p)
            print(f"  {name}: restored")
    orig = os.path.join(game, "strlkup0.dll")
    if os.path.exists(orig):
        strl = find_file(game, "strlkup.dll")
        if strl:
            os.remove(strl)
        os.rename(orig, os.path.join(game, "STRLKUP.DLL"))
        print("  armfix: removed, original STRLKUP.DLL restored")
    reg = os.path.join(prefix, "user.reg")
    if os.path.exists(reg + ".orig"):
        shutil.copy2(reg + ".orig", reg)
        print("  registry: restored")


def locate(path):
    path = os.path.abspath(os.path.expanduser(path))
    if path.endswith(".app"):
        prefix = os.path.join(path, "Contents", "SharedSupport", "prefix")
    elif os.path.exists(os.path.join(path, "user.reg")):
        prefix = path
    else:
        sys.exit("Pass the wrapper (.app) or the Wine prefix folder.")
    game = os.path.join(prefix, GAME_SUBDIR)
    if not os.path.isdir(game):
        sys.exit(f"Game folder not found: {game}")
    return prefix, game


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("target", help="Porting Kit wrapper (.app) or Wine prefix")
    ap.add_argument("--restore", action="store_true", help="undo all changes")
    ap.add_argument("--check", action="store_true",
                    help="show versions, patch level and Wine setup; change nothing")
    args = ap.parse_args()
    prefix, game = locate(args.target)
    print(f"Game folder: {game}")
    check_prefix(prefix)
    if args.check:
        report(game, prefix)
        return
    if args.restore:
        restore(game, prefix)
        return
    apply_patches(find_file(game, "armada.exe"), EXE_PATCHES,
                  EXE_MD5_ORIG, EXE_MD5_PATCHED, "Armada.exe", EXE_MD5_PREVIOUS)
    apply_patches(find_file(game, "ddraw.dll"), DDRAW_PATCHES,
                  DDRAW_MD5_ORIG, DDRAW_MD5_PATCHED, "ddraw.dll")
    install_armfix(game)
    fix_prf(game)
    fix_rts_cfg(game)
    set_reg_values(os.path.join(prefix, "user.reg"))
    print("Done. Start the game through Porting Kit.")


if __name__ == "__main__":
    main()
