"""Generate ARM64 translation units for the Windows player."""
import hashlib
import io
import json
from pathlib import Path
import re
import shutil
import sys
from zipfile import ZipFile

from aot_build import APK, IMAGE, ROOT, digest, write_if_changed
from translate_arc import ARC


def generate(dest, shards):
    sys.path[:0] = [str(ARC), str(ROOT/"build/analysis-local")]
    import lifter as arc
    with ZipFile(APK) as apk:
        data = apk.read("lib/arm64-v8a/libAndroid.so")
    if hashlib.sha256(data).hexdigest()!=IMAGE:
        raise ValueError("Wrong ARM64 image")
    source = dest/"generated"
    key = dict(image=IMAGE, lifter=digest(ARC/"lifter.py"), capstone=arc.capstone.__version__,
               context=digest(ARC/"arm64_context.h"), shards=shards)
    manifest = source/"source.json"
    if manifest.is_file():
        old = json.loads(manifest.read_text(encoding="utf-8"))
        if old["key"]==key and all((source/k).is_file() and digest(source/k)==v for k,v in old["files"].items()):
            print("AOT image source cache hit",flush=True)
            return old
    elf = arc.ELFFile(io.BytesIO(data))
    funcs = arc.dedupe_starts(arc.functions_from_eh_frame(elf),arc.functions_from_plt(elf),
                              arc.functions_from_symbols(elf))
    image = ("libAndroid.so",funcs,arc.code_sections(elf),arc.data_sections(elf),arc.plt_symbols(elf))
    lifter = arc.Lifter()
    lifter.pc_notes = False
    print("Lifting ARM64 image",flush=True)
    arc.emit_program(lifter,[image],str(source),shards,0)
    declarations = re.findall(rb"^void fn0_([a-f0-9]+)\(",(source/"lifted.h").read_bytes(),re.M)
    stubs = re.findall(rb"^void fn0_([a-f0-9]+)\(",(source/"stubs.c").read_bytes(),re.M)
    shutil.copyfile(ARC/"arm64_context.h",source/"arm64_context.h")
    names = [f"lifted_{i:03d}.c" for i in range(shards)] + ["stubs.c","dispatch.c","lifted.h","arm64_context.h"]
    info = dict(key=key, initial=len(funcs),declared=len(declarations),stubs=len(stubs),
                generated_bodies=len(declarations)-len(stubs), instructions=lifter.total,
                translated=lifter.lifted,unsupported=lifter.unsupported.most_common(20),
                files={k:digest(source/k) for k in names})
    write_if_changed(manifest,json.dumps(info,indent=2).encode())
    return info
