"""Shared inputs, validation and ARM64 translation for the Windows build."""
from functools import cache
from hashlib import sha256
import io
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
from zipfile import BadZipFile, ZipFile

ROOT = Path(__file__).resolve().parents[1]
ARC = ROOT / "third_party/androidrecomp"
IMAGE = "502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e"


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def write_if_changed(path, data):
    if path.is_file() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent,delete=False) as f:
        f.write(data)
    os.replace(f.name, path)


def _extract_image(apk):
    try:
        info = apk.getinfo("lib/arm64-v8a/libAndroid.so")
    except KeyError:
        return None
    if info.file_size != 26929496:
        return None
    data = apk.read(info)
    return data if sha256(data).hexdigest() == IMAGE else None


def read_image():
    bundles = []
    for path in (ROOT / "GameFiles").rglob("*.apk", case_sensitive=False):
        try:
            if not path.is_file() or path.is_symlink():
                continue
            with ZipFile(path) as apk:
                data = _extract_image(apk)
                if data is not None:
                    return data
                if "assets/app.png" in apk.namelist():
                    bundles.append(path)
        except (OSError, BadZipFile, ValueError):
            continue
    for path in bundles:
        try:
            with ZipFile(path) as outer:
                with ZipFile(io.BytesIO(outer.read("assets/app.png"))) as inner:
                    data = _extract_image(inner)
                    if data is not None:
                        return data
        except (OSError, KeyError, BadZipFile, ValueError):
            continue
    raise FileNotFoundError("Place a compatible Six-Guns 2.9.9a APK under GameFiles before building.")


def check_image(data):
    """Check at each translation entry point, including direct calls with bytes."""
    if sha256(data).hexdigest() != IMAGE:
        raise ValueError("Unexpected ARM64 image")


@cache
def load_lifter():
    sys.path[:0] = [str(ARC), str(ROOT/"build/analysis-local")]
    import lifter
    return lifter


def function_lifter(code):
    """Use the same ELF symbols and sections for math and control flow."""
    arc = load_lifter()
    elf = arc.ELFFile(io.BytesIO(code))
    symbols = {s["st_value"]: (s.name, s["st_size"])
               for s in elf.get_section_by_name(".dynsym").iter_symbols()
               if s["st_info"]["type"] == "STT_FUNC" and s["st_value"]}
    worker = arc.Lifter()
    worker.pc_notes = False
    worker.image_sections = arc.data_sections(elf)
    worker.plt_names = arc.plt_symbols(elf)
    return worker, symbols


def generate(dest, shards, data):
    check_image(data)
    arc = load_lifter()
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
