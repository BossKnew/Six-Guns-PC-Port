"""Compile pinned integer control flows with explicit guest call boundaries.

Only AAPCS64 integer routines listed below are admitted. Loads/stores use the
host's checked address space. A callback returns to an immutable resume slot,
so the original scheduler can preempt, block and resume a game thread.
"""
import io
from pathlib import Path
import re
import sys
from zipfile import ZipFile
from hashlib import sha256
from aot_build import APK, IMAGE, ROOT, write_if_changed
from translate_arc import ARC, LEAVES

ROUTES=[
    ("levelUpdate",0xb0bcac,884), ("levelRender",0xb0c4a4,232),
    ("projectiles",0xc30644,112), ("modelStream",0x124ebfc,296),
    ("rootLayer",0xb5a9a4,148), ("inventoryOpen",0xb75d9c,52),
    ("inventoryTab",0xb75dd0,84), ("inventoryExtras",0xb7cee4,124),
    ("inventoryClothes",0xb7d9e4,112), ("inventoryWeapons",0xb7e0a0,128),
    ("stringGC",0xb125e0,364), ("entityNames",0xa45200,240),
    ("levelSave",0xcd894c,472), ("weaponButton",0xb7da54,1316),
    ("dropArrays",0x9dd29c,80), ("dropNames",0xa45414,80),
    ("createPage",0xb42bb8,1408)
]

def emit(code):
    if sha256(code).hexdigest()!=IMAGE:
        raise ValueError("No flow profile for this library")
    sys.path[:0]=[str(ARC),str(ROOT/"build/analysis-local")]
    import lifter as arc
    elf=arc.ELFFile(io.BytesIO(code))
    symbols={s["st_value"]:(s.name,s["st_size"]) for s in elf.get_section_by_name(".dynsym").iter_symbols()
             if s["st_info"]["type"]=="STT_FUNC" and s["st_value"]}
    lifter=arc.Lifter()
    lifter.pc_notes=False
    lifter.image_sections=arc.data_sections(elf)
    lifter.plt_names=arc.plt_symbols(elf)
    dest={v:k for k,(v,_) in symbols.items()}
    entries=[]
    body=[]
    routes=[]
    for i,(name,pc,size) in enumerate(ROUTES):
        sym,actual=symbols[pc]
        if actual!=size: raise ValueError(sym)
        # These pinned functions end in unreachable unwind/cleanup blocks.
        # Only lift the ordinary return path. Reject branches leaving its span.
        size={0xb125e0:0x150,0xa45200:0xdc,0xcd894c:0x188,0xb7da54:0x4ac,0xb42bb8:0x4e8}.get(pc,size)
        start=len(entries)
        routes.append(f'{{"{name}","{sym}",0x{pc:x},{start}}}')
        fn=lifter.lift_function(pc,size,code[pc:pc+size])
        if not fn: raise ValueError(sym)
        text=fn.split("{",1)[1].rsplit("}",1)[0]
        insns=re.findall(r"/\* ([a-f0-9]+): (\S+) (.*?) \*/",text)
        # The one admitted indirect branch is the 15-entry, bounded widget
        # type table of GenerateFromAuroraFile. Validate every destination.
        if pc==0xb42bb8:
            import struct
            cases=[0x13df98c+i for i in struct.unpack_from("<15i",code,0x13df98c)]
            if any(not pc<=t<pc+size or t%4 or f"goto L_{t:x};" not in text for t in cases):
                raise ValueError("Invalid UI type switch")
        if len(insns)!=size//4 or any(re.search(r"\b[sdvq]\d+",ops) or op=="svc"
                                      or (op=="br" and (address,ops)!=("b42c40","x8"))
                                      for address,op,ops in insns):
            raise ValueError(f"Unreviewed instructions in {sym}")
        regs={int(n) for _,_,ops in insns for n in re.findall(r"\b[wx](\d+)\b",ops)}
        if regs - {0,1,2,3,4,5,6,7,8,9,10,19,20,21,22,23,24,25,26,27,28,29,30}:
            raise ValueError(f"Unmarshalled register in {sym}")
        pending=True
        seq=[]
        site=0
        for line in text.splitlines():
            mark=re.search(r"/\* ([a-f0-9]+): (\S+) (.*?) \*/",line)
            if mark:
                site,op,operand=int(mark[1],16),mark[2],mark[3]
                if pending:
                    seq.append(f"resume{len(entries)}:")
                    entries.append((i,site))
                    pending=False
            if site==0xb42c40 and line.strip()=="arc_dispatch(c, ARC_X_R(c, 8)); return;":
                seq.append('  throw Unsupported("unmapped widget type");')
                continue
            call=re.fullmatch(r"\s*fn0_([a-f0-9]+)\(c\);(?: return;)?",line)
            virtual=re.fullmatch(r"\s*arc_dispatch\(c, (ARC_X_R\(c, \d+\))\);",line)
            if call or virtual:
                if call:
                    target=int(call[1],16)
                    real=dest.get(lifter.plt_names.get(target),target)
                    addr=f"0x{0x30000000+target:x}ull"
                else:
                    real=0
                    addr=virtual[1]
                if op=="b":
                    # Follow the inventory's direct tail call in the lifted code.
                    # Both routines use the same LR and have independent entries.
                    if site==0xb75dcc and real==0xb75dd0:
                        if ROUTES[i+1][1]!=real: raise ValueError("inventory tail route")
                        seq.append(f"  ++stats[{i}].completed; ++stats[{i+1}].calls; goto resume{len(entries)};")
                    else:
                        seq.append(f"  ++stats[{i}].tails; return {addr};")
                elif op in ("bl","blr"):
                    # Direct nested call. A yielded button still has a normal
                    # LR on its own ARM stack, pointing at its parent's slot.
                    seq.append(f"  if(!inlineChild(cpu,c,0x{real:x}u,{addr},stats[{i}])) {{")
                    if site==0xb7e0ec:
                        if real!=0xb7da54: raise ValueError("button target changed")
                        button_return=len(entries)
                        seq.append(f"    if(useCallbacks() && cpu.linkedImage()) {{ ++stats[{i}].direct; ++stats[button_route].calls; c->x[30]=Cpu::arcBase+{button_return*8}; goto button_begin; }}")
                    seq.append(f"    ++stats[{i}].delegated; c->x[30]=Cpu::arcBase+{len(entries)*8}; return {addr};}}")
                    pending=True
                else: raise ValueError(line)
                continue
            line=line.replace("arc_image_bases[0]","0x30000000ull")
            line=re.sub(r"\barc_ld(8|16|32|64)\(",r"cpu.load<u\1>(",line)
            line=re.sub(r"\barc_st(8|16|32|64)\(",r"cpu.store<u\1>(",line)
            if pc==0xb7da54 and "return;" in line:
                if op!="ret": raise ValueError("unexpected button return")
                line=line.replace("return;",f"++stats[{i}].completed; if(c->x[30]==Cpu::arcBase+{button_return*8}) {{ c->x[30]=base+0xb7e0f0; goto resume{button_return}; }} return c->x[30];")
            else:
                line=line.replace("return;",f"++stats[{i}].completed; return c->x[30];")
            if "cpu.store<u8>" in line and "ARC_W_R(c, 31)" in line:
                line=line.replace("ARC_W_R(c, 31)","u8(0)")
            if 'cpu.store<u8>' in line:
                line=re.sub(r", (ARC_W_R\(c, \d+\))\);$",r", u8(\1));",line)
            line=re.sub(r"(ARC_W_W\(c, \d+, )UINT64_C\(18446744073709551615\)",r"\1UINT32_MAX",line)
            if re.search(r"\b(fn0_|arc_dispatch|arc_image_bases|arc_(?:ld|st)\d)",line):
                raise ValueError(line)
            seq.append(line)
        if pending: raise ValueError("Fallthrough from "+name)
        if pc==0xb7da54:
            body=[s.replace("button_begin",f"resume{start}").replace("button_route",str(i)) for s in body]
        body.extend(seq)
    head=["// Generated by arc_flows.py. Only resume addresses are branch targets.",
          "static constexpr Route routes[]={"+",".join(routes)+"};",
          "static constexpr Entry entries[]={"+",".join(f"{{{i},0x{pc:x}}}" for i,pc in entries)+"};",
          "static thread_local Counts stats[std::size(routes)];",
          "static u64 execute(Cpu& cpu,Arm64Ctx* c,unsigned slot){",
          "  switch(slot) {"]
    head += [f"  case {i}:goto resume{i};" for i in range(len(entries))]
    return "\n".join(head+['  default:throw Unsupported("unmapped ARC return");','  }']+body+["}",""])

if __name__=="__main__":
    with ZipFile(APK) as archive:
        src=emit(archive.read("lib/arm64-v8a/libAndroid.so"))
    out=Path(sys.argv[1])
    write_if_changed(out,src.encode())
    table=[f"fn0_{p:x}" for p,*_ in LEAVES]
    externs=table+["fn0_9ff6dc","fn0_a5ac98","fn0_9f913c","fn0_d02a40","fn0_9ff638"]
    declarations=['extern "C" {',"void arc_set_image(size_t,uint64_t,uint64_t);"]
    declarations.extend(f'void {name}(Arm64Ctx*);' for name in dict.fromkeys(externs))
    declarations.extend(["}",'static constexpr Arc64Fn arcTargets[]={'+",".join(table)+'};'])
    write_if_changed(out.with_name("arc_targets.inc"),("\n".join(declarations)+"\n").encode())
    print("ARC flows",len(ROUTES),"entries",src.count(":goto resume"))
