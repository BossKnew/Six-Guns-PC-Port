"""Build a resumable, guest-addressed x64 backend from the pinned ARC lift.

Only generated arithmetic and memory operations are reused. A call, return,
or non-local branch ends a native step. Its successor is an image address,
never a host pointer or a frame on a suspended C stack.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import time

from arc_image import ARC, IMAGE, ROOT, digest, generate, load_lifter, read_image, write_if_changed

SHARDS = 96
PART_COUNT = SHARDS + 1  # The last unit covers gaps in the original symbol table.
FIRST, END = 0x91f430, 0x13c2da8
BASE = 0x30000000
DEST = ROOT / "build/static-image"
SOURCES = ROOT / "build/arc-image/generated"
EXTRA = [(0x97b748, 0x98fbcc), (0xddd9bc, 0xddd9ec)]
# Three LDR S literals after RET at 0x134b8b4. The first (FLT_MAX)
# also decodes as FCVTZU, so the upstream gap scan gives it a function.
LITERAL = (0x134b8b8, 0x134b8c4)
# All FPSR reads in the pinned ELF belong to __sfp_handle_exceptions.
# Its five blocks deliberately raise exceptions with constant operands.
# Track the flags in guest state even when MSVC folds those operations.
# Overflow and underflow here both round inexactly.
SFP_RAISES = {
    0x134b860: ("fdiv", "s0, s1, s1", 0x01),  # 0 / 0
    0x134b874: ("fdiv", "s0, s1, s2", 0x02),  # 1 / 0
    0x134b888: ("fadd", "s0, s1, s2", 0x14),  # FLT_MAX + 1e32
    0x134b898: ("fmul", "s0, s1, s1", 0x18),  # FLT_MIN squared
    0x134b8ac: ("fsub", "s0, s1, s2", 0x10),  # FLT_MAX - 1
}
FUNCTION = re.compile(r"^void fn0_([0-9a-f]+)\(Arm64Ctx\* c\) \{\n.*?\n\}", re.M | re.S)
INSN = re.compile(r"^  /\* ([0-9a-f]+): (\S+) (.*?) \*/\n", re.M)
LABEL = re.compile(r"^L_([a-f0-9]+):;\n", re.M)
TAIL = re.compile(r"fn0_([a-f0-9]+)\(c\); return;")
FORBIDDEN = re.compile(r"fn0_|arc_dispatch|arc_jmpbuf|arc_longjmp|arc_trap|uintptr_t|memcpy|return;|UNSUPPORTED")


def hooks():
    # Only emit a lookup at candidate direct call sites. bindGameImage
    # independently validates every instruction before installing a hook.
    hot = (ROOT / "src/hot.cpp").read_text(encoding="utf-8")
    region = hot[hot.index("void Android::bindCalls"):hot.index("u64 Android::substitute")]
    sites = {int(x, 16) - BASE for x in re.findall(r"0x(3[01][a-f0-9]{6})\b", region)}
    sites.update(int(x, 16) for x in re.findall(r"inventory\(0x([a-f0-9]+),", region))
    return sites | {0x1312200, 0x1312224, 0x13122cc, 0x13122e8}


def supplement(image):
    """Lift code in gaps between the upstream unwind/symbol extents."""
    arc = load_lifter().Lifter()
    chunks = []
    for start, end in EXTRA:
        cursor = start
        for pc, _, op, _ in arc.md.disasm_lite(image[start:end], start):
            if op not in ("ret", "b") and pc + 4 != end:
                continue
            body = arc.lift_function(cursor, pc+4-cursor, image[cursor:pc+4])
            if not body:
                raise ValueError(f"Unlifted gap at {cursor:x}")
            chunks.append(body)
            cursor = pc + 4
        if cursor != end:
            raise ValueError("Truncated gap")
    return "\n".join(chunks)


def lower(start, raw, overrides, extra_entries=()):
    labels = {int(x, 16) for x in LABEL.findall(raw)}
    raw = LABEL.sub("", raw.rstrip()).replace("arc_image_bases[0]", "SG_BASE")
    insns = list(INSN.finditer(raw))
    end = start + 4 * len(insns)
    if (not insns or start<FIRST or start%4 or end>END
            or any(p<start or p>=end or p%4 for p in (*labels,*extra_entries))):
        raise ValueError(f"Bad extent {start:x}")
    entries = {start, *labels, *extra_entries}
    # A computed branch may have destinations the upstream switch heuristic
    # missed. Expose all slots in such a function, including switch defaults.
    if ": br " in raw or any(lo <= start < hi for lo, hi in EXTRA):
        entries.update(range(start, end, 4))
    body, backward = [], set()
    for i, item in enumerate(insns):
        pc = start + 4*i
        if int(item[1],16) != pc:
            raise ValueError(f"Discontinuous lift at {pc:x}")
        op, args = item[2], item[3]
        code = raw[item.end():insns[i+1].start() if pc+4 < end else -1]
        if op in ("bl", "blr", "b"):
            if op == "blr":
                reg = int(args.removeprefix("x"))
                dest = f"c->x[{reg}]"
            else:
                target = int(args.removeprefix("#"), 0)
                dest = f"0x{BASE+target:x}ull"
                if pc in overrides:
                    dest = f"sg_direct(s,0x{pc:x},{dest})"
            if op == "b" and start <= target < end and pc not in overrides:
                code = f"  goto L_{target:x};\n"
            elif op == "b":
                code = f"  return {dest};\n"
            else:
                if pc+4 < end:
                    entries.add(pc+4)
                code = f"  {{ uint64_t t={dest}; c->x[30]=0x{BASE+pc+4:x}ull; return t; }}\n"
        elif op == "br":
            code = f"  return c->x[{int(args.removeprefix('x'))}];\n"
        elif op == "ret":
            lr = int(args.removeprefix("x")) if args else 30
            code = f"  return c->x[{lr}];\n"
        elif op == "brk":
            code = f"  return sg_trap(s,0x{BASE+pc:x}ull);\n"
        elif op == "clrex":
            code = "  s->width=0;\n"
        elif op == "mrs" and args.endswith(", fpsr"):
            if pc-4 not in SFP_RAISES:
                raise ValueError(f"Unreviewed FPSR read at {pc:x}")
            reg = int(args.split(",")[0].removeprefix("x"))
            code = f"  ARC_X_W(c, {reg}, s->fpsr);\n"
        elif pc in SFP_RAISES:
            expected, operands, flags = SFP_RAISES[pc]
            if (op, args) != (expected, operands):
                raise ValueError(f"Unexpected FP exception sequence at {pc:x}")
            code += f"  s->fpsr |= 0x{flags:x}u;\n"
        elif "fn0_" in code:
            code = TAIL.sub(lambda m: f"return 0x{BASE+int(m[1],16):x}ull;", code)
        if "goto L_" in code:
            target = int(code.split("goto L_")[1].split(";")[0], 16)
            if target<start or target>=end or target%4:
                raise ValueError(f"Bad internal branch at {pc:x}")
            if target <= pc:
                backward.add(target)
            entries.add(target)
        body.append(code)
    lines = [f"static uint64_t run_{start:x}(SgState *s) {{", "  Arm64Ctx *c=&s->cpu;"]
    if len(entries) > 1:
        lines.append("  switch((uint32_t)c->pc) {")
        for p in sorted(entries):
            lines.append(f"    case 0x{BASE+p:x}u: goto L_{p:x};")
        lines.append("    default: return sg_trap(s,c->pc);\n  }")
    for i, block in enumerate(body):
        p = start + 4*i
        if p in entries and (len(entries) > 1 or p in backward):
            lines.append(f"L_{p:x}:;")
        if p in backward:
            lines.append(f"  if (--s->fuel<=0) return 0x{BASE+p:x}ull;")
        lines.append(block.rstrip())
    lines.append(f"  return 0x{BASE+end:x}ull;\n}}\n")
    code = "\n".join(lines)
    bad = FORBIDDEN.search(code)
    if bad:
        raise ValueError(f"Unexpected operation in {start:x}: {bad[0]}")
    return code, entries, end


def encode_slots(slots):
    """Positive ULEB128 deltas within a function. Zero ends the group."""
    encoded = bytearray()
    previous = -1
    for slot in slots:
        if slot <= previous or slot >= (END-FIRST)//4:
            raise ValueError("Non-monotonic or out-of-range target")
        delta, previous = slot-previous, slot
        while delta >= 128:
            encoded.append(128 | (delta & 127))
            delta >>= 7
        encoded.append(delta)
    encoded.append(0)
    return encoded


def decode_slots(encoded):
    slots = []
    current, shift, delta = -1, 0, 0
    for b in encoded:
        if not b and not shift:
            if not slots:
                raise ValueError("Empty target group")
            yield slots
            slots, current = [], -1
            continue
        delta |= (b & 127) << shift
        if b & 128:
            shift += 7
            if shift > 21:
                raise ValueError("Target delta overflow")
        else:
            current += delta
            if not b or current >= (END-FIRST)//4:
                raise ValueError("Malformed target delta")
            slots.append(current)
            shift = delta = 0
    if slots or shift:
        raise ValueError("Truncated target group")


def registrations(data):
    targets = data.split(b"static const SgFunction targets[]={\n",1)[1].split(b"};",1)[0]
    raw = data.split(b"static const uint8_t deltas[]={\n",1)[1].split(b"};",1)[0]
    encoded = bytes(map(int,raw.replace(b"\r",b"").replace(b"\n",b"").strip(b",").split(b",")))
    names = re.findall(rb"run_([0-9a-f]+)",targets)
    for group, name in zip(decode_slots(encoded),names,strict=True):
        for slot in group:
            yield slot, int(name,16)


def translate(index, source, overrides):
    blocks, table = ['#include "static_abi.h"'], []
    coverage, groups = [], []
    n = 0
    for m in FUNCTION.finditer(source):
        start = int(m[1], 16)
        if start < FIRST:  # PLT slots are resolved from the relocated GOT.
            continue
        if LITERAL[0] <= start < LITERAL[1]:
            continue
        code, entries, end = lower(start, m[0], overrides)
        blocks.append(code)
        table.append(f"run_{start:x}")
        slots = [(p-FIRST)//4 for p in sorted(entries)]
        encoded = encode_slots(slots)
        if list(decode_slots(encoded)) != [slots]:
            raise ValueError(f"Target encoding mismatch at {start:x}")
        groups.extend(",".join(map(str,encoded[j:j+512])) for j in range(0,len(encoded),512))
        n += len(slots)
        coverage.append((start, end))
    blocks.append("static const SgFunction targets[]={")
    blocks.append(",\n".join(table))
    blocks.append("};")
    blocks.append("static const uint8_t deltas[]={")
    blocks.append(",\n".join(groups))
    blocks.append("};")
    blocks.append(f"void sg_part_{index}(SgFunction *t) {{\n"
                  "  const uint8_t *p=deltas;\n"
                  "  for(size_t i=0;i<sizeof(targets)/sizeof(*targets);++i) {\n"
                  "    uint32_t slot=0;\n"
                  "    while(*p) {\n"
                  "      unsigned shift=0; uint8_t b;\n"
                  "      do {b=*p++; slot+=(uint32_t)(b&127)<<shift; shift+=7;} while(b&128);\n"
                  "      t[slot-1]=targets[i];\n"
                  "    }\n"
                  "    ++p;\n"
                  "  }\n}")
    return "\n".join(blocks).encode(), coverage, n


def build(jobs):
    start = time.monotonic()
    cl, lib = shutil.which("cl.exe"), shutil.which("lib.exe")
    if not cl or not lib:
        raise RuntimeError("Use MSVC x64 developer shell")
    DEST.mkdir(exist_ok=True, parents=True)
    SOURCES.parent.mkdir(exist_ok=True, parents=True)
    image = read_image()
    meta = generate(SOURCES.parent, SHARDS, image)
    if meta["stubs"] or meta["unsupported"] or meta["key"]["image"] != IMAGE:
        raise ValueError("Incomplete source lift")
    overrides = hooks()
    common = ["/nologo", "/TC", "/c", "/std:c11", "/fp:precise", "/MT", "/bigobj",
              "/utf-8", "/I"+str(ARC), "/I"+str(ROOT/"src")]
    env = {k:v for k,v in os.environ.items() if k.upper() not in {"CL","_CL_","_LINK_","LINK"}}
    key = dict(image=IMAGE, generator=digest(Path(__file__)), sites=sorted(overrides),
               abi=digest(ROOT/"src/static_abi.h"), context=digest(ARC/"arm64_context.h"),
               compiler=digest(Path(cl)), options=common)
    def part(i):
        name = f"static_{i:03d}"
        src, obj, stamp = [DEST/(name+ext) for ext in (".c",".obj",".json")]
        fname = f"lifted_{i:03d}.c"
        flags = ["/Od"] if i == 10 else ["/O2","/Os"]
        # The supplementary shard runs the lifter directly, without an
        # intermediate lifted_NNN.c whose digest would invalidate its cache.
        source_key = meta["key"] if i == SHARDS else meta["files"].get(fname, IMAGE)
        token = dict(key, input=source_key, flags=flags)
        old = None
        if obj.exists() and stamp.exists():
            old = json.loads(stamp.read_text())
            if (all(old["key"].get(k) == v for k,v in token.items())
                    and src.is_file() and old["key"].get("code") == digest(src) and old["hash"] == digest(obj)):
                return old
        if i == PART_COUNT:
            code = ("\n".join(f"void sg_part_{j}(SgFunction *);" for j in range(PART_COUNT)) +
                    "\nvoid sg_install(SgFunction *t){\n" +
                    "\n".join(f"  sg_part_{j}(t);" for j in range(PART_COUNT)) + "\n}\n")
            data, spans, n = b'#include "static_abi.h"\n'+code.encode(), [], 0
        else:
            source = supplement(image) if i == SHARDS else (SOURCES/fname).read_text()
            data, spans, n = translate(i, source, overrides)
        token["code"] = sha256(data).hexdigest()
        write_if_changed(src, data)
        if old and old["key"].get("code") == token["code"] and old["hash"] == digest(obj) and all(
                old["key"].get(k) == token[k] for k in ("abi", "context", "compiler", "options", "flags")):
            old["key"] = token
            write_if_changed(stamp, json.dumps(old).encode())
            return old
        log = obj.with_suffix(".log")
        with log.open("wb") as f:
            result = subprocess.run([cl, *common, *flags, "/Fo"+obj.name, src.name],
                                    cwd=DEST, env=env, stdout=f, stderr=subprocess.STDOUT)
        if result.returncode:
            raise RuntimeError(f"{log}: {log.read_text(errors='replace')[:900]}")
        info = dict(key=token, hash=digest(obj), file=obj.name, spans=spans, entries=n)
        write_if_changed(stamp, json.dumps(info).encode())
        return info
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        records = []
        for i, record in enumerate(pool.map(part, range(PART_COUNT+1))):
            records.append(record)
            if i%8 == 0:
                print(f"Static x64 units {i+1}/{PART_COUNT+1}", flush=True)
    seen = bytearray((END-FIRST)//4)
    for record in records:
        for a,b in record["spans"]:
            seen[(a-FIRST)//4:(b-FIRST)//4] = b"\1"*((b-a)//4)
    missing = [FIRST+4*i for i,v in enumerate(seen) if not v]
    if missing != list(range(*LITERAL,4)):
        raise ValueError(f"Unexpected .text omissions: {missing[:16]}")
    dest = DEST/"sg-static.lib"
    subprocess.run([lib,"/nologo","/machine:x64","/out:"+dest.name,*(r["file"] for r in records)],
                   cwd=DEST,env=env,check=True)
    summary = dict(image=IMAGE, text_words=len(seen), unique_translated=sum(seen),
                   excluded_words=list(map(hex, missing)), supplementary_words=sum((b-a)//4 for a,b in EXTRA),
                   registrations=sum(r["entries"] for r in records), sha256=digest(dest),
                   bytes=dest.stat().st_size, seconds=round(time.monotonic()-start, 2))
    write_if_changed(DEST/"manifest.json", json.dumps(summary,indent=2).encode())
    print(summary)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jobs", type=int, choices=range(1,17), default=8)
    build(parser.parse_args().jobs)
