"""Build the pinned, bounded A64 math routines into a reusable x64 COFF object.

The game never loads a writable cache as executable memory. Only the build
linker consumes the object. All guest pointers are resolved in the host.
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
from time import perf_counter
from zipfile import ZipFile

from translate_math import emit
from translate_arc import ARC, generate

ROOT = Path(__file__).resolve().parents[1]

def find_apk():
    for path in (ROOT / "GameFiles").rglob("*.apk"):
        if path.is_file() and path.stat().st_size == 27866311:
            if sha256(path.read_bytes()).hexdigest() == "224f2f7d9e4e3f49ffbc40094747cb85cae798ce2dc95c14e7026c23d8840f37":
                return path
    raise FileNotFoundError("Place the original Six-Guns 2.9.9a APK under GameFiles before building.")


APK = find_apk()
IMAGE = "502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e"

# Only straight-line functions with known signatures and a bounded footprint.
# A fourth vector component is untouched for RotateVect, written for TransformVect.
def lower(code):
    if sha256(code).hexdigest() != IMAGE:
        raise ValueError("No AOT profile for this ARM64 image")
    coeff = []
    rows = [
        ("synthesis32", 0x13464a0, 514, {0:("input",32),1:("out",64)}, "const float* input,float* out,const float* coeff"),
        ("matrixProduct", 0x1251a1c, 110, {0:("out",16),1:("a",16),2:("b",16)}, "float* out,const float* a,const float* b"),
        ("transformInPlace", 0xd06210, 25, {0:("m",15),1:("vec",3)}, "const float* m,float* vec"),
        ("transpose", 0x126da64, 33, {0:("m",16),1:("out",16)}, "const float* m,float* out"),
    ]
    for name, pc, count, size in [("transform3",0xa17a90,34,3), ("rotate3",0x12499e8,28,3),
                                  ("transform4",0x1256d3c,36,4), ("rotate4",0x1256dcc,28,3)]:
        rows.append((name,pc,count,{0:("m",16),1:("out",size),2:("vec",3)},
                     "const float* m,float* out,const float* vec"))
    for name,pc,n in [("add3",0x9f8248,9), ("sub3",0x9fa670,9),
                      ("cross3",0x9f9c30,14), ("dot3",0x9fa1e8,8)]:
        rows.append((name,pc,n,{0:("a",3),1:("b",3)},"const float* a,const float* b,float* out"))
    rows.extend([
        ("scale3",0x9f980c,8,{0:("a",3)},"const float* a,float factor,float* out"),
        ("lengthSq",0x9fab88,6,{0:("a",3)},"const float* a,float* out"),
    ])
    body = ["#include <cmath>", "namespace sg::aot {"]
    headers = ["#pragma once", "namespace sg::aot {"]
    for name, pc, count, arrays, signature in rows:
        old = len(coeff)
        body.append(emit(code,coeff,name,pc,count,arrays,signature))
        if name != "synthesis32" and len(coeff) != old:
            raise ValueError("Unexpected literal pool dependency")
        headers.append(f"void {name}({signature});")
    arc_cpp, arc_header, arc_meta = generate(code)
    headers.append("inline constexpr unsigned functions = %d;"%(len(rows)+len(arc_meta)))
    headers.append("inline constexpr unsigned coeffOffsets[] = {" + ",".join(map(hex,coeff)) + "};")
    body.extend(["}",arc_cpp])
    headers.extend(["}",arc_header])
    return ("\n".join(body)+"\n").encode(), ("\n".join(headers)+"\n").encode(), [
        {"name": name, "rva": hex(pc), "instructions": n} for name,pc,n,_,_ in rows]+arc_meta


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def write_if_changed(path, data):
    if path.is_file() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent,delete=False) as f:
        f.write(data)
    os.replace(f.name, path)


def valid(directory, key):
    try:
        meta = json.loads((directory/"manifest.json").read_text(encoding="utf-8"))
        obj = (directory/"math.obj").read_bytes()
        return (meta["key"]==key and obj[:2]==b"\x64\x86" and
                sha256(obj).hexdigest()==meta["object_sha256"])
    except (OSError,ValueError,KeyError,TypeError):
        return False


def build(compiler, config, cache, dest):
    t = perf_counter()
    # Wrap the README logo as the single PNG resource in the Windows icon.
    dest.mkdir(parents=True, exist_ok=True)
    logo = (ROOT/"docs/icon.png").read_bytes()
    width, height = struct.unpack_from(">II", logo, 16)
    header = struct.pack("<HHHBBBBHHII", 0, 1, 1, width, height, 0, 0, 1, 32, len(logo), 22)
    write_if_changed(dest/"player.ico", header + logo)
    compiler = compiler.resolve(strict=True)
    flags = ["/nologo","/c","/O2","/Gy","/fp:precise","/std:c++20","/permissive-",
             "/EHsc","/MTd" if config=="Debug" else "/MT"]
    with ZipFile(APK) as z:
        body, header, functions = lower(z.read("lib/arm64-v8a/libAndroid.so"))
    inputs = dict(abi="windows-x64-msvc-v1", image=IMAGE, source=sha256(body+header).hexdigest(),
                  cl=digest(compiler), compiler_dir=str(compiler.parent), config=config,
                  flags=flags, generator=digest(Path(__file__)), translator=digest(Path(__file__).with_name("translate_math.py")),
                  arc=digest(Path(__file__).with_name("translate_arc.py")), lifter=digest(ARC/"lifter.py"),
                  context=digest(ARC/"arm64_context.h"), sdk=os.environ.get("WindowsSDKVersion",""), toolset=os.environ.get("VCToolsVersion",""))
    key = sha256(json.dumps(inputs,sort_keys=True).encode()).hexdigest()
    folder = cache/key
    hit = valid(folder,key)
    if not hit:
        folder.mkdir(parents=True,exist_ok=True)
        with tempfile.TemporaryDirectory(dir=cache) as tmp:
            d = Path(tmp)
            (d/"math.cpp").write_bytes(body)
            (d/"arm64_context.h").write_bytes((ARC/"arm64_context.h").read_bytes())
            env = dict(os.environ)
            for k in ("CL","_CL_"):
                env.pop(k,None)
            subprocess.run([str(compiler),*flags,"/Fomath.obj","math.cpp"],cwd=d,env=env,check=True)
            obj = (d/"math.obj").read_bytes()
            if obj[:2]!=b"\x64\x86":
                raise ValueError("Expected x64 COFF")
            meta = dict(inputs=inputs, key=key, functions=functions, object_sha256=sha256(obj).hexdigest())
            write_if_changed(folder/"math.obj",obj)
            write_if_changed(folder/"manifest.json",json.dumps(meta,indent=2).encode())
        if not valid(folder,key):
            raise ValueError("AOT object verification failed")
    data=(folder/"math.obj").read_bytes()
    write_if_changed(dest/"math.obj",data)
    write_if_changed(dest/"math.inc",header + f'namespace sg::aot {{inline constexpr char key[]="{key}";}}\n'.encode())
    write_if_changed(dest/"manifest.json",(folder/"manifest.json").read_bytes())
    print(f"AOT {'HIT' if hit else 'MISS'} key={key} functions={len(functions)} bytes={len(data)} build_ms={(perf_counter()-t)*1000:.3f}")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler",type=Path,required=True)
    parser.add_argument("--config",default="Release")
    parser.add_argument("--cache",type=Path,default=ROOT/"build/aot-cache")
    parser.add_argument("--dest",type=Path,required=True)
    opts=parser.parse_args()
    build(opts.compiler,opts.config,opts.cache,opts.dest)
