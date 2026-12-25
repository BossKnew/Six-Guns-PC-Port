"""Generate whole-function x64 kernels with the MIT androidrecomp lifter.

The input must already be authenticated by aot_build.lower. No arbitrary
guest address becomes a native pointer. Only the two bounded input copies
and a private aligned stack are made visible to a lifted function.
"""
import io
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ARC = ROOT / "third_party/androidrecomp"

# RVA, X0 and X1 object sizes, return kind. 0 and 1 are in-place outputs,
# 2 returns a boolean. X0 is preserved on all in-place paths in this image.
LEAVES = [
    (0x9a8cc0,64,0,0), (0x9f9848,12,12,0), (0x9f99fc,16,16,0),
    (0x9fab58,12,12,0), (0x9fb304,12,12,0), (0x9ff638,16,16,2),
    (0x9ffb6c,16,0,0), (0xa17400,64,12,0), (0xa42574,16,8,2),
    (0xa6935c,16,16,0), (0xa69398,16,0,0), (0xab6f6c,64,16,1),
    (0xad5120,64,12,0), (0xb124ec,24,12,2), (0xb3d080,16,16,2),
    (0xb47cf4,16,16,2), (0xbe66d0,16,0,2), (0xc18cfc,16,8,2),
    (0xcb6f70,16,16,0), (0xcf4254,12,12,2), (0xcf4298,12,12,2),
    (0xd061ec,16,16,0), (0xd06294,16,16,0), (0xd062d0,16,12,0),
    (0xd1d27c,16,16,2), (0x124982c,64,64,0), (0x1251884,64,0,0),
    (0x12696ec,16,0,2), (0x1269718,8,0,0), (0x1269a90,64,64,2),
]

def generate(code):
    sys.path[:0] = [str(ARC), str(ROOT/"build/analysis-local")]
    import lifter as arc
    elf = arc.ELFFile(io.BytesIO(code))
    syms = {s["st_value"]:(s.name,s["st_size"]) for s in elf.get_section_by_name(".dynsym").iter_symbols()
            if s["st_info"]["type"]=="STT_FUNC" and s["st_value"]}
    worker = arc.Lifter()
    worker.pc_notes = False
    worker.image_sections = arc.data_sections(elf)
    worker.plt_names = arc.plt_symbols(elf)
    meta = []
    body = ['#include "arm64_context.h"', 'namespace sg::aot { namespace {']
    header = ['namespace sg::aot {',
              'struct ArcLeaf { unsigned pc, sizeA, sizeB, result; const char* symbol; const char* name; };',
              'unsigned long long executeArc(unsigned index,void* a,void* b);',
              'inline constexpr ArcLeaf arcLeaves[]={']
    cases = []
    for i,(pc,a,b,result) in enumerate(LEAVES):
        symbol, size = syms[pc]
        if not re.fullmatch(r"_Z[A-Za-z0-9_]+",symbol) or not 0<size<=512 or size%4:
            raise ValueError("Unexpected symbol at "+hex(pc))
        start = worker.total
        fn = worker.lift_function(pc,size,code[pc:pc+size])
        if not fn or worker.total-start != size//4 or worker.unsupported:
            raise ValueError("Incomplete lift at "+hex(pc))
        name = f"fn0_{pc:x}"
        if (fn.count(name+"(")!=1 or re.search(r"arc_(dispatch|indirect|image_bases|trap)|fn\d+_",fn.split("{",1)[1])):
            raise ValueError("External dependency in "+name)
        body.append(fn.replace("void "+name+"(", "static __forceinline void "+name+"("))
        header.append(f'  {{0x{pc:x},{a},{b},{result},"{symbol}","native.arc{pc:x}"}},')
        cases.append(f'    case {i}: {name}(&ctx); return ctx.x[0];')
        meta.append(dict(name=f"arc{pc:x}", rva=hex(pc), instructions=size//4,
                         generator="androidrecomp", symbol=symbol, input_bytes=[a,b],result=result))
    body.extend(['}', 'unsigned long long executeArc(unsigned index,void* a,void* b) {',
                 '  Arm64Ctx ctx{}; alignas(16) unsigned char stack[32]{};',
                 '  ctx.sp=(uintptr_t)(stack+sizeof(stack));',
                 '  ctx.x[0]=(uintptr_t)a;ctx.x[1]=(uintptr_t)b;',
                 '  switch(index) {', *cases, '    default: return ~0ull;', '  }','}', '}'])
    header.extend(['};','}'])
    return "\n".join(body)+"\n", "\n".join(header)+"\n",meta
