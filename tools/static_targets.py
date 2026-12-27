"""Verify fixed destinations and expose address-taken PCs inside ARC extents."""
from bisect import bisect_left
from hashlib import sha256
import io
import json
from pathlib import Path
import re
import struct
import sys

from arc_image import check_image, load_lifter, read_image, write_if_changed
from static_image import (DEST, END, FIRST, FUNCTION, LITERAL, PART_COUNT,
                          SOURCES, hooks, lower, registrations)
from translate_arc import LOCAL_LEAVES


def branch_target(pc, word):
    """Decode the signed PC-relative displacement, in instruction words."""
    if word & 0x7c000000 == 0x14000000:  # B, BL
        imm, sign = word & 0x3ffffff, 1 << 25
    elif word & 0xff000010 == 0x54000000 or word & 0x7e000000 == 0x34000000:
        imm, sign = (word >> 5) & 0x7ffff, 1 << 18  # B.cond, CBZ, CBNZ
    elif word & 0x7e000000 == 0x36000000:
        imm, sign = (word >> 5) & 0x3fff, 1 << 13  # TBZ, TBNZ
    else:
        return None
    return pc + ((imm ^ sign) - sign) * 4


def required(image):
    check_image(image)
    elf = load_lifter().ELFFile(io.BytesIO(image))
    addrs = {s["st_value"] for s in elf.get_section_by_name(".dynsym").iter_symbols()
             if s["st_info"]["type"] == "STT_FUNC"}
    for r in elf.get_section_by_name(".rela.dyn").iter_relocations():
        if r["r_info_type"] == 1027:
            addrs.add(r["r_addend"])
    for pc in range(FIRST, END, 4):
        if LITERAL[0] <= pc < LITERAL[1]:
            continue
        w = struct.unpack_from("<I", image, pc)[0]
        target = branch_target(pc, w)
        if target is not None:
            addrs.add(target)
        if w & 0xfc000000 == 0x94000000 or w & 0xfffffc1f == 0xd63f0000:
            addrs.add(pc+4)
        if w & 0x9f000000 == 0x10000000:  # ADR
            delta = ((w >> 29) & 3) | ((w >> 3) & 0x1ffffc)
            addrs.add(pc + (delta ^ 0x100000) - 0x100000)
        if w & 0x9f000000 == 0x90000000:  # ADRP + ADD, e.g. callback arrays
            delta = ((w >> 29) & 3) | ((w >> 3) & 0x1ffffc)
            page = (pc & ~4095) + (((delta ^ 0x100000) - 0x100000) << 12)
            if FIRST-4096 < page < END:
                for at in range(pc+4, min(END,pc+260),4):
                    add = struct.unpack_from("<I",image,at)[0]
                    if add & 0xffc003e0 == 0x91000000 | ((w & 31) << 5):
                        addrs.add(page + ((add >> 10) & 4095))
    return {p for p in addrs if FIRST <= p < END and not p % 4}


def emit(output, leaves):
    needed = required(read_image())
    total = len(needed)
    units = []
    fingerprint = sha256()
    registered = 0
    for i in range(PART_COUNT):
        unit = DEST / f"static_{i:03d}.c"
        for slot,fn in registrations(unit.read_bytes()):
            needed.discard(FIRST+4*slot)
            fingerprint.update(struct.pack("<II",slot,fn))
            registered += 1
        units.append(json.loads(unit.with_suffix(".json").read_text())["spans"])
    offsets = sorted(needed)
    overrides = hooks()
    code, rows = ['#include "static_abi.h"'], []
    # The Android fast paths pass private local arrays to these audited leaf
    # functions. Keep their pointer ABI separate from the game address space.
    local = set(LOCAL_LEAVES)
    isolated = ['#include "arm64_context.h"']
    # Constructors and vtables may name internal entries. Compile a copy of
    # the enclosing function with these additional resume labels. This retains
    # both forward and backward edges, without modifying the original archive.
    for i, spans in enumerate(units):
        targets = {}
        for a,b in spans:
            for p in offsets[bisect_left(offsets,a):bisect_left(offsets,b)]:
                if p in needed:
                    targets.setdefault(a,set()).add(p)
                    needed.remove(p)
        if not targets and not any(a in local for a,_ in spans):
            continue
        for m in FUNCTION.finditer((SOURCES/f"lifted_{i:03d}.c").read_text()):
            a = int(m[1],16)
            if a in local:
                if re.search(r"fn0_|arc_dispatch|arc_image_bases|arc_trap", m[0].split("{",1)[1]):
                    raise ValueError(f"Unsafe leaf {a:x}")
                isolated.append(m[0])
                local.remove(a)
            if a not in targets:
                continue
            body, _, _ = lower(a,m[0],overrides,targets[a])
            code.append(body)
            for p in sorted(targets.pop(a)):
                rows.append(f"  table[{(p-FIRST)//4}]=run_{a:x};")
        if targets:
            raise ValueError("Missing extent for address-taken entry")
    if local:
        raise ValueError(f"Missing local leaf functions: {sorted(local)}")
    if needed or len(rows)!=len(offsets):
        raise ValueError(f"Unresolved static PCs {sorted(needed)[:10]}")
    code.extend(["void sg_install_extra(SgFunction *table) {", *rows, "}", ""])
    write_if_changed(output,"\n".join(code).encode())
    write_if_changed(leaves,"\n".join(isolated).encode())
    print(f"Static registrations={registered} sha256={fingerprint.hexdigest()}")
    print(f"Static .text targets checked={total} additional={len(rows)}")


if __name__=="__main__":
    emit(Path(sys.argv[1]),Path(sys.argv[2]))
