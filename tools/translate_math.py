"""Lower bounded FP32 functions from the pinned local ARM64 input at build time.

Only straight-line floating-point, stack temporaries and bounded arrays are
supported. No host pointers or binary blobs are emitted. The audio coefficients
are read from the read-only guest at run time. Requires only Python 3.
"""
from struct import unpack_from


def emit(code, coefficients, name, pc, count, arrays, signature):
    lines = ["void " + name + "(" + signature + ") {",
             "    float v[32]{}, w[32]{}; [[maybe_unused]] float scratch[4]{};"]
    # The vector ABI uses X8 for the result and the constructor tail
    # branch consumes S0..S2. A scalar result stays in S0.
    vector=name in ("sub3","add3","cross3","scale3")
    scalar=name in ("dot3","lengthSq")
    if name=="scale3":
        lines.append("    v[0] = factor;")
    if scalar or vector:
        lines[1]=lines[1].replace("float v","[[maybe_unused]] float v")
    hidden=False
    pages = {}
    arrays = {**arrays, 31: ("scratch", 4)}
    # Match the full-image backend's invalid-operation and NaN selection.
    ops = {0x1e202800: "arc_fadd32", 0x1e203800: "arc_fsub32", 0x1e200800: "arc_fmul32"}

    def mem(base, offset):
        if base in arrays:
            obj, size = arrays[base]
        else:
            address = pages[base] + offset
            if not 0 <= address <= len(code)-4:
                raise ValueError("Coefficient outside module")
            if address not in coefficients:
                coefficients.append(address)
            offset = coefficients.index(address)*4
            obj, size = "coeff", 1024
        if offset % 4 or not 0 <= offset // 4 < size:
            raise ValueError((obj, offset, pc))
        return f"{obj}[{offset // 4}]"

    for i in range(count):
        addr = pc + i * 4
        op, = unpack_from("<I", code, addr)
        d, n, a, m = [op >> k & 31 for k in (0, 5, 10, 16)]
        if vector and op==0xaa0803e0:
            hidden=True
            continue
        if name=="cross3" and (i,op) in [(0,0xfc1f0fe8),(12,0xfc4107e8)]:
            continue  # save and restore D8
        if name=="scale3" and op==0x4ea31c60:
            lines.append("    v[0] = v[3];")
            continue
        if (vector and hidden and i==count-1 and
                op==0x14000000 | (((0x8ab3a0-addr)//4)&0x03ffffff)):
            lines.extend(["    out[0]=v[0]; out[1]=v[1]; out[2]=v[2];","}"])
            return "\n".join(lines)
        if not vector and op == 0xd65f03c0 and i == count-1:
            if scalar:
                lines.append("    out[0]=v[0];")
            lines.append("}")
            return "\n".join(lines)
        if op in (0xd10143ff, 0x910143ff) or (op & 0xff000000 == 0x6d000000 and n == 31):
            continue  # stack frame and AAPCS64 callee saves
        if op & 0x9f000000 == 0x90000000:
            imm = (op >> 29 & 3) + ((op >> 5 & 0x7ffff) << 2)
            pages[d] = (addr & -4096) + ((imm if imm < 1 << 20 else imm - (1 << 21)) << 12)
            continue
        if op & 0xff000000 in (0x2d000000, 0xbd000000, 0x29000000, 0xb9000000):
            pair = not (op >> 31)
            offset = ((op >> 15 & 127) if pair else (op >> 10 & 4095)) * 4
            if pair and offset >= 256:
                offset -= 512
            for j, r in enumerate([d, a] if pair else [d]):
                dest = mem(n, offset+4*j)
                reg = f"v[{r}]" if op & 0x04000000 else f"w[{r}]"
                if op & 0x400000:
                    dest, reg = reg, dest
                lines.append(f"    {dest} = {reg};")
            continue
        if op & 0xffe0fc00 in ops:
            expr = f"{ops[op & 0xffe0fc00]}(v[{n}],v[{m}])"
        elif op & 0xfffffc00 == 0x1e214000:
            expr = f"-v[{n}]"
        elif op & 0xffe08000 in (0x1f000000, 0x1f208000):
            sign = "-" if op & 0x200000 else ""
            expr = f"arc_fma32(v[{n}],v[{m}],{sign}v[{a}])"
        elif op == 0x32091be8:
            lines.append("    w[8] = 1.0f;")
            continue
        else:
            raise ValueError(f"Unsupported math instruction at {addr:#x}")
        lines.append(f"    v[{d}] = {expr};")
    raise ValueError("Missing return")
