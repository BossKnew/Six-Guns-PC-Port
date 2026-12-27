"""Small CPU backend fixtures. No APK, Windows SDK or reference DLL required."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import aot_build
import arc_flows
import arc_image
import static_targets
from static_image import BASE, FIRST, END, LITERAL, decode_slots, encode_slots, lower, registrations, translate
from static_targets import branch_target


def body(*instructions):
    return "".join(f"  /* {FIRST+4*i:x}: {op} */\n{code}\n"
                   for i, (op, code) in enumerate(instructions)) + "}"


class StaticImage(unittest.TestCase):
    def test_unrecognized_image_is_rejected_before_translation(self):
        bad = b"not a library"
        for entry in (aot_build.lower, arc_flows.emit, static_targets.required):
            with self.subTest(entry=entry.__module__), self.assertRaisesRegex(ValueError, "ARM64 image"):
                entry(bad)
        with self.assertRaisesRegex(ValueError, "ARM64 image"):
            arc_image.generate(Path("."), 1, bad)

    def test_compact_addresses_keep_overlapping_registration_order(self):
        last = (END-FIRST)//4-1
        groups = [[0,1,128,256,16640,last],[1,3],[last]]
        raw = b"".join(map(encode_slots,groups))
        self.assertEqual(list(decode_slots(raw)),groups)
        source = ("void fn0_91f430(Arm64Ctx* c) {\n"+body(("br x3",""),("ret ",""))+
                  "\nvoid fn0_91f434(Arm64Ctx* c) {\n"+body(("ret ","")).replace("91f430","91f434"))
        data,_,count = translate(0,source,set())
        self.assertEqual(count,3)
        self.assertEqual(list(registrations(data)),[(0,FIRST),(1,FIRST),(1,FIRST+4)])

    def test_bad_compact_address_data(self):
        for bad in (b"\x00", b"\x01", b"\x80", b"\x80\x00", b"\xff\xff\xff\xff\x01"):
            with self.assertRaises(ValueError):
                list(decode_slots(bad))
        for bad in ([-1],[0,0],[2,1],[(END-FIRST)//4]):
            with self.assertRaises(ValueError):
                encode_slots(bad)

    def test_indirect_call_samples_lr_before_writing_it(self):
        src = body(("blr x30", "arc_dispatch(c,0);"), ("ret ", "return;"))
        native, entries, end = lower(FIRST, src, set())
        self.assertEqual(entries, {FIRST, FIRST+4})
        self.assertEqual(end, FIRST+8)
        self.assertIn(f"uint64_t t=c->x[30]; c->x[30]=0x{BASE+FIRST+4:x}ull; return t;", native)
        self.assertNotIn("arc_dispatch", native)

    def test_direct_hook_is_site_specific(self):
        src = body(("bl #0x912340", "fn0_912340(c);"), ("b #0x912340", ""))
        native, _, _ = lower(FIRST, src, {FIRST})
        self.assertIn(f"sg_direct(s,0x{FIRST:x},0x30912340ull)", native)
        self.assertIn("return 0x30912340ull;", native)
        self.assertEqual(native.count("sg_direct("), 1)

    def test_resume_and_budget_on_local_loop(self):
        src = body(("nop ", ""), ("nop ", ""), ("b.ne #0x91f434", "if(!c->Z) goto L_91f434;"))
        native, entries, _ = lower(FIRST, src, set())
        self.assertIn(FIRST+4, entries)
        self.assertIn("if (--s->fuel<=0) return 0x3091f434ull;", native)
        self.assertIn("case 0x3091f434u: goto L_91f434;", native)

    def test_computed_targets_and_brk(self):
        src = body(("br x3", ""), ("brk #0", ""), ("ret x19", ""))
        native, entries, _ = lower(FIRST, src, set())
        self.assertEqual(entries, {FIRST, FIRST+4, FIRST+8})
        self.assertIn("return c->x[3];", native)
        self.assertIn("return sg_trap(s,0x3091f434ull);", native)
        self.assertIn("return c->x[19];", native)

    def test_signed_branch_targets(self):
        for base, bits, shift in [(0x14000000,26,0), (0x94000000,26,0),
                                  (0x54000001,19,5), (0xb4000001,19,5), (0x35000002,19,5),
                                  (0xb6f80003,14,5), (0x37080004,14,5)]:
            for delta in (-(1 << (bits-1)), -1, 0, 1, (1 << (bits-1))-1):
                word = base | ((delta & ((1 << bits)-1)) << shift)
                with self.subTest(word=hex(word)):
                    self.assertEqual(branch_target(FIRST, word), FIRST + 4*delta)
        for word in (0xd63f0000, 0xd65f03c0, 0x91000400, 0x7f7fffff):
            self.assertIsNone(branch_target(FIRST, word))

    def test_float_literals_cannot_be_dispatched(self):
        self.assertEqual(LITERAL, (0x134b8b8,0x134b8c4))
        # The FLT_MAX word is valid instruction syntax but belongs to the
        # constant pool. Neither it nor the other data words may be entries.
        source = "".join(f"void fn0_{pc:x}(Arm64Ctx* c) {{\n  /* {pc:x}: {op} */\n}}\n"
                         for pc,op in [(0x134b8b4,"ret "), (0x134b8b8,"fcvtzu d31, d31, #1"),
                                       (0x134b8c4,"ret ")])
        data, spans, count = translate(0, source, set())
        self.assertEqual(spans, [(0x134b8b4,0x134b8b8),(0x134b8c4,0x134b8c8)])
        self.assertEqual(count, 2)
        self.assertEqual([fn for _,fn in registrations(data)], [0x134b8b4,0x134b8c4])

    def test_reject_unsafe_output_and_inconsistent_extents(self):
        for src in (body(("nop ", "arc_dispatch(c,0);")),
                    body(("nop ", "memcpy(x,y,8);")),
                    body(("nop ", "")).replace("91f430", "91f434"),
                    body(("b.ne #0", "if(!c->Z) goto L_0;"))):
            with self.assertRaises(ValueError):
                lower(FIRST, src, set())
        with self.assertRaises(ValueError):
            lower(FIRST, body(("nop ", "")), set(), [FIRST+4])
