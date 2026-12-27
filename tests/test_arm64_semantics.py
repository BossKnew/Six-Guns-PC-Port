"""Exercise the actual A64 decoder and the x64 C emitter on small fixtures."""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "third_party/androidrecomp"),
                str(ROOT / "build/analysis-local")]
from static_image import FIRST, lower


class Arm64Semantics(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            import capstone
            import elftools
        except ImportError as e:
            raise unittest.SkipTest(f"requires tools/requirements-aot.txt: {e}")
        import lifter
        cls.arc = lifter.Lifter()

    def lift(self, pc, *words):
        data = struct.pack(f"<{len(words)}I", *words)
        raw = self.arc.lift_function(pc, len(data), data)
        self.assertIsNotNone(raw)
        code, _, end = lower(pc, raw, set())
        self.assertEqual(end, pc + len(data))
        return code

    def test_in_place_fractional_conversion(self):
        # FCVTZS v0.4s,v0.4s,#15 and MOVI v3.4s,#0x7f,MSL #8
        code = self.lift(FIRST, 0x4f31fc00, 0x4f03c7e3)
        self.assertEqual(code.count("* 32768.0"), 4)
        self.assertEqual(code.count("UINT64_C(32767)"), 4)
        self.assertLess(code.rindex("arc_f2i32"), code.index("q[0] = _t"))

    @unittest.skipUnless(shutil.which("cl.exe"), "requires MSVC x64 Developer Shell")
    def test_x64_results(self):
        # No emulator dependency. Each case uses a fresh register file and
        # checks raw bits, including upper lanes and signed zero.
        cases = [
            (0x1ac90d08, "x[8]=0x80000000; x[9]=UINT64_MAX",  # SDIV W
             "x[8]==0x80000000"),
            (0x9ac10d08, "x[8]=UINT64_C(1)<<63; x[1]=UINT64_MAX",  # SDIV X
             "x[8]==(UINT64_C(1)<<63)"),
            (0x9ac10d08, "x[8]=7; x[1]=0", "x[8]==0"),
            (0x1ac90d08, "x[8]=-7; x[9]=2", "x[8]==0xfffffffd"),
            (0x9b292288, "x[8]=INT64_MAX; x[20]=1; x[9]=1",  # SMADDL
             "x[8]==(UINT64_C(1)<<63)"),
            (0x6ea44466, "q[3].i32[0]=-1; q[4].u32[0]=0x180",  # USHL
             "q[6].u32[0]==0"),
            (0x4ea44464, "q[3].i32[0]=-2; q[4].i32[0]=-128",  # SSHL with alias
             "q[4].i32[0]==-1"),
            (0x4ee044a5, "q[5].i64[0]=-3; q[0].i64[0]=-128",
             "q[5].i64[0]==-1"),
            (0x1f2031aa, "q[13].f32[0]=1; q[0].f32[0]=1; q[12].f32[0]=-1",
             "q[10].u32[0]==0"),  # FNMADD exact cancellation
            (0x1f010c41, "q[2].f32[0]=INFINITY; q[3].u32[0]=0x7fc12345",
             "q[1].u32[0]==0x7fc00000"),  # invalid FMADD
            (0x4f821001, "q[0].u32[0]=0x7fc12345; q[1].u32[0]=0xffc13247",
             "q[1].u32[0]==0xffc13247"),  # FMLA prefers the addend
            (0x1e212800, "q[0].u32[0]=0x7fc12345; q[1].u32[0]=0xff890005",
             "q[0].u32[0]==0xffc90005"),  # signaling NaN wins
            (0x1e216800, "q[0].u32[0]=0x7f8a0123; q[1].f32[0]=1",
             "q[0].u32[0]==0x7fca0123"),  # FMAXNM
            (0x1e687808, "q[0].f64[0]=1; q[8].u64[0]=UINT64_C(0x7ff0a01230000000)",
             "q[8].u64[0]==UINT64_C(0x7ff8a01230000000)"),  # FMINNM
            (0x7f7fffff, "q[31].f64[0]=1.75; q[31].i64[1]=-1",
             "q[31].u64[0]==3 && q[31].u64[1]==0"),  # FCVTZU D,#1
            (0x4f31fc00, "q[0].f32[0]=-.5f; q[0].f32[3]=INFINITY",
             "q[0].i32[0]==-16384 && q[0].i32[3]==INT32_MAX"),
            (0x4f03c7e3, "", "q[3].u32[0]==32767 && q[3].u32[3]==32767"),
        ]
        src = ['#include "static_abi.h"']
        checks = []
        for i, (word, setup, result) in enumerate(cases):
            pc = FIRST + 4*i
            src.append(self.lift(pc, word))
            checks.append(f"{{ SgState state={{0}}; uint64_t *x=state.cpu.x;"
                          f" Arm64Vec *q=state.cpu.q; {setup};"
                          f" SgFunction volatile run=run_{pc:x};"
                          f" if(run(&state)!=SG_BASE+{pc+4} || !({result})) return {i+1}; }}")
        src.extend(["int main(void) {", *checks, "return 0;", "}"])
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, "check.c").write_text("\n".join(src), encoding="ascii")
            for opt in ("/Od", "/O2"):
                with self.subTest(opt=opt):
                    subprocess.run(["cl.exe", "/nologo", "/std:c11", "/utf-8", "/fp:precise",
                                    opt, "/I"+str(ROOT/"src"), "/I"+str(ROOT/"third_party/androidrecomp"),
                                    "check.c"], cwd=folder, check=True)
                    status = subprocess.run([Path(folder, "check.exe")], cwd=folder).returncode
                    if 1 <= status <= len(cases):
                        self.fail(f"wrong x64 result for {cases[status-1][0]:#010x}")
                    self.assertEqual(status, 0)
