#!/usr/bin/env python3
"""Put every module Robin Hood runs at its fixed VA, in work/rebased/.

Game.exe (Spellbound Studios, v1.1, GOG 80557, linked 2003-01-15, MSVC 6 with a
static CRT, DirectDraw) is the only lifted module, and it stays at its linked
base, 0x00400000: it has no relocations. The step is kept (and named) as in the
other projects: it is where byte patches go, and catalog.py and run_lift.py read
MODULES from here. The English and the Polish release have the same Game.exe.
Fmod.dll and binkw32.dll are not lifted: the 32-bit host loads them natively.

    py -3 tools/rebase.py            # game/ -> work/rebased/
"""
import hashlib
import os
import sys
import pefile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

# module -> base. Keep in step with src/runtime/host.c.
MODULES = {
    'game.exe': 0x00400000,   # linked base: unchanged
}
# The exe this project was made with: the GOG release (game id 1207659008),
# Game.exe linked 2003-01-15, SHA-256 below. Other versions need host.c checked.
KNOWN = {'game.exe': 'b0963242470d96cdd8021e2cb81ccbc5e26b4fb2cb122febdec50ad30774f08e'}
# Byte patches applied to the images, before lifting: (module, VA, the
# original bytes, the new ones). Each is checked against the original.
PATCHES = [
    # A mission's layout (0x0050A670) picks the leaves for the bottom of the screen by the
    # picture's width: 640, 800 or 1024, nothing else. `jne` made `jb`: the ones for 1024 also
    # for anything wider (host.c, draw_button, repeats them).
    ('game.exe', 0x0050B57F, bytes.fromhex('752b'), bytes.fromhex('722b')),
]


def rebase(raw, base):
    """The file's bytes with every HIGHLOW fixup applied for `base`."""
    pe = pefile.PE(data=raw)
    data = bytearray(pe.__data__)
    delta = (base - pe.OPTIONAL_HEADER.ImageBase) & 0xFFFFFFFF
    if delta:
        if not hasattr(pe, 'DIRECTORY_ENTRY_BASERELOC'):
            sys.exit('no relocations, cannot move to 0x%08X' % base)
        for blk in pe.DIRECTORY_ENTRY_BASERELOC:
            for e in blk.entries:
                if e.type == 3:                         # IMAGE_REL_BASED_HIGHLOW
                    off = pe.get_offset_from_rva(e.rva)
                    v = int.from_bytes(data[off:off + 4], 'little')
                    data[off:off + 4] = ((v + delta) & 0xFFFFFFFF).to_bytes(4, 'little')
                elif e.type != 0:
                    sys.exit('relocation type %d not handled' % e.type)
        off = pe.OPTIONAL_HEADER.get_file_offset() + 28  # ImageBase
        data[off:off + 4] = base.to_bytes(4, 'little')
    return bytes(data)


def find(game, name):
    for f in os.listdir(game):
        if f.lower() == name.lower():
            return os.path.join(game, f)
    sys.exit('%s not found in %s' % (name, game))


def main():
    game = os.environ.get('ROBIN_GAME') or os.path.join(ROOT, 'game')
    out = os.path.join(ROOT, 'work', 'rebased')
    os.makedirs(out, exist_ok=True)
    for name, base in MODULES.items():
        # An installed recomp: the original exe is kept beside it (build.ps1).
        orig = os.path.join(game, os.path.splitext(name)[0] + '.original.exe')
        src = orig if os.path.exists(orig) else find(game, name)
        raw = open(src, 'rb').read()
        digest = hashlib.sha256(raw).hexdigest()
        if KNOWN.get(name) and digest != KNOWN[name]:
            print('warning: %s is not the known retail exe (sha256 %s); addresses may differ' % (name, digest))
        img = bytearray(rebase(raw, base))
        pe = pefile.PE(data=bytes(img))
        for mod, va, old, new in PATCHES:
            if mod != name:
                continue
            off = pe.get_offset_from_rva(va - base)
            if img[off:off + len(old)] != old:
                sys.exit('%s 0x%08X: expected %s, found %s' % (mod, va, old.hex(), img[off:off + len(old)].hex()))
            img[off:off + len(new)] = new
        open(os.path.join(out, name), 'wb').write(img)
        size = pefile.PE(data=bytes(img)).OPTIONAL_HEADER.SizeOfImage
        print('%-14s 0x%08X-0x%08X' % (name, base, base + size))


if __name__ == '__main__':
    main()
