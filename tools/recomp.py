#!/usr/bin/env python3
"""Static recompiler: translates THPS4 GBA ARM/Thumb ROM code into C.

usage: recomp.py <rom.gba> <outdir> [seed files...]

Seeds are text files with one hex address per line (bit 0 set = Thumb), such as the
recomp_misses.txt produced by running the runtime with --trace-misses. Code is discovered
by following control flow from the seeds. Each region becomes one C function whose
entry switch lets the dispatcher enter at any instruction inside it.

The generated C reads the user's ROM at runtime for data; it is derived from their own
copy and must not be redistributed.
"""
import os
import struct
import sys

ROM_BASE = 0x08000000
MAX_REGION = 3000
FUNCS_PER_FILE = 400
FOLLOW_CALLS = os.environ.get('RECOMP_FOLLOW_CALLS') == '1'

rom = b""


ram_images = {}   # base -> bytes (snapshots of RAM holding code copied there at runtime)
volatile = set()  # RAM byte addresses whose contents change between snapshots (self-modifying code)


def is_volatile(a, n):
    return any((a + i) in volatile for i in range(n))


def in_rom(a):
    return ROM_BASE <= a < ROM_BASE + len(rom)


def ram_base(a):
    for b, img in ram_images.items():
        if b <= a < b + len(img):
            return b
    return None


def in_code(a):
    return in_rom(a) or ram_base(a) is not None


def code_bytes(a, n):
    if in_rom(a):
        return rom[a - ROM_BASE:a - ROM_BASE + n]
    b = ram_base(a)
    return ram_images[b][a - b:a - b + n]


def r16(a):
    return struct.unpack_from("<H", code_bytes(a, 2))[0]


def r32(a):
    return struct.unpack_from("<I", code_bytes(a, 4))[0]


def fnv64(data):
    h = 0xCBF29CE484222325
    for x in data:
        h ^= x
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def sx(v, bits):
    m = 1 << (bits - 1)
    return (v & (m * 2 - 1)) - ((v & m) << 1)


def fetch_cost(pc, thumb):
    r = pc >> 24
    if r == 3:
        return 1
    if r == 2:
        return 3 if thumb else 6
    if r >= 8:
        return 2 if thumb else 4
    return 1


COND = ["eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"]


class Ins:
    __slots__ = ("addr", "thumb", "size", "op", "op2", "succ", "fall", "terminal", "exit_targets", "extra_entries")

    def __init__(self, addr, thumb):
        self.addr = addr
        self.thumb = thumb
        self.size = 2 if thumb else 4
        self.op = r16(addr) if thumb else r32(addr)
        self.op2 = None
        self.succ = []          # direct in-region candidate successors (branch targets)
        self.fall = True        # falls through to next instruction
        self.terminal = False
        self.exit_targets = []  # known external targets (calls) to seed as entries
        self.extra_entries = []  # addresses that must be entries (call return points)


def analyze(addr, thumb):
    """Decode control-flow properties of one instruction."""
    ins = Ins(addr, thumb)
    op = ins.op
    if thumb:
        top5 = op >> 11
        if top5 == 0x1A or top5 == 0x1B:
            cond = (op >> 8) & 15
            if cond == 0xF:      # SWI
                ins.extra_entries.append(addr + 2)
            elif cond != 0xE:
                ins.succ.append(addr + 4 + (sx(op & 0xFF, 8) << 1))
        elif top5 == 0x1C:
            ins.succ.append(addr + 4 + (sx(op & 0x7FF, 11) << 1))
            ins.fall = False
        elif top5 == 0x1E:
            if in_code(addr + 2) and (r16(addr + 2) >> 11) == 0x1F:
                ins.op2 = r16(addr + 2)
                ins.size = 4
                tgt = addr + 4 + (sx(op & 0x7FF, 11) << 12) + ((ins.op2 & 0x7FF) << 1)
                ins.exit_targets.append(tgt | 1)
                ins.extra_entries.append(addr + 4)
                ins.fall = False
                ins.terminal = True
        elif top5 == 0x1F:
            ins.fall = False
            ins.terminal = True
            ins.extra_entries.append(addr + 2)
        elif (op & 0xFF00) == 0x4700:   # BX
            ins.fall = False
            ins.terminal = True
        elif (op & 0xFC00) == 0x4400 and (op & 0x87) == 0x87 and ((op >> 8) & 3) != 1:   # add/mov pc
            ins.fall = False
            ins.terminal = True
        elif (op & 0xFF00) == 0xBD00:   # POP {.., pc}
            ins.fall = False
            ins.terminal = True
        elif (op & 0xF800) == 0xC800 and (op & 0xFF) == 0:
            ins.fall = False
            ins.terminal = True
    else:
        cond = op >> 28
        always = cond == 0xE
        if cond == 0xF or (op & 0x0C000000) == 0x0C000000 and (op & 0x0F000000) != 0x0F000000 \
                or ((op & 0x0E000010) == 0x06000010):
            ins.fall = False
            ins.terminal = True
            return ins
        if (op & 0x0FFFFFF0) == 0x012FFF10:
            ins.terminal = True
            ins.fall = not always
        elif (op & 0x0E000000) == 0x0A000000:
            tgt = addr + 8 + (sx(op & 0xFFFFFF, 24) << 2)
            if op & (1 << 24):
                ins.exit_targets.append(tgt)
                ins.extra_entries.append(addr + 4)
                ins.terminal = True
                ins.fall = not always
            else:
                ins.succ.append(tgt)
                ins.fall = not always
        elif (op & 0x0F000000) == 0x0F000000:
            ins.extra_entries.append(addr + 4)
        elif (op & 0x0E000000) == 0x08000000 and (op & (1 << 20)) and (op & 0x8000):
            ins.terminal = True
            ins.fall = not always
        elif (op & 0x0C000000) == 0x04000000 and (op & (1 << 20)) and ((op >> 12) & 15) == 15:
            ins.terminal = True
            ins.fall = not always
        elif (op & 0x0C000000) == 0 and ((op >> 12) & 15) == 15 and not ((op >> 21) & 15) in (8, 9, 10, 11) \
                and (op & 0x0FBF0FFF) != 0x010F0000 and (op & 0x0E000090) != 0x00000090:
            ins.terminal = True
            ins.fall = not always
        elif (op & 0x0E000090) == 0x00000090 and (op & 0x60) and (op & (1 << 20)) and ((op >> 12) & 15) == 15:
            ins.terminal = True
            ins.fall = not always
        # 'mov lr, pc' before a call: the return point is pc+8
        if (op & 0x0FFFFFFF) == 0x01A0E00F:
            ins.extra_entries.append(addr + 8)
    return ins


# ----------------------------------------------------------------------------- C emission
def R(n, pcval):
    return f"0x{pcval:08X}u" if n == 15 else f"R[{n}]"


class Emitter:
    def __init__(self, region_addrs, thumb):
        self.region = region_addrs
        self.is_thumb = thumb
        self.out = []
        self.pool = []
        lo = min(region_addrs)
        self.ram = not in_rom(lo)

    def can_fold(self, a):
        # ROM is immutable; RAM pools are folded only within the same RAM image, and the
        # region's verification span is widened to cover them.
        # RAM literal pools often hold variables the game writes, so only ROM pools are folded.
        return in_rom(a)

    def w(self, s):
        self.out.append(s)

    def jump(self, src, tgt, indent="    "):
        if tgt in self.region:
            if tgt <= src:
                self.w(f"{indent}if (g.now >= g_slice_end) {{ R[15] = 0x{tgt:08X}u; return; }}")
            self.w(f"{indent}goto L_{tgt:08X};")
        else:
            self.w(f"{indent}R[15] = 0x{tgt:08X}u; return;")

    def inline_interp(self, ins):
        # Self-modifying instruction: decode it from RAM each time, then continue inline
        # unless it changed control flow.
        nxt = ins.addr + ins.size
        t = "0x20u" if self.is_thumb else "0u"
        self.w(f"    R[15] = 0x{ins.addr:08X}u; interp_step();")
        self.w(f"    if (R[15] != 0x{nxt:08X}u || (CPU.cpsr & 0x20u) != {t} || CPU.halted) return;")

    def fallback(self, ins, indent="    "):
        # Let the interpreter execute this one instruction, then return to the dispatcher.
        self.w(f"{indent}R[15] = 0x{ins.addr:08X}u; interp_step(); return;")

    # -------------------------------------------------------------- ARM
    def arm(self, ins):
        op, pc = ins.op, ins.addr
        cond = op >> 28
        body = []
        save = self.out
        self.out = body
        handled_cost = self.arm_body(ins)
        self.out = save
        if not handled_cost:
            self.w(f"    g.now += {fetch_cost(pc, False)};")
        if cond == 0xE:
            self.out.extend(body)
        elif cond == 0xF:
            pass
        else:
            self.w(f"    if (cond_pass({cond})) {{")
            self.out.extend("    " + l for l in body)
            self.w("    }")

    def arm_body(self, ins):
        """Emit the instruction body. Returns True if cost accounting is done inside (fallback)."""
        op, pc = ins.op, ins.addr
        P8 = pc + 8
        if (op & 0x0FFFFFF0) == 0x012FFF10:
            rm = op & 15
            v = R(rm, P8)
            self.w(f"    {{ u32 t = {v}; if (t & 1) {{ CPU.cpsr |= 0x20; R[15] = t & ~1u; }} else R[15] = t & ~3u; return; }}")
            return False
        if (op & 0x0E000000) == 0x0A000000:
            tgt = pc + 8 + (sx(op & 0xFFFFFF, 24) << 2)
            if op & (1 << 24):
                self.w(f"    R[14] = 0x{pc + 4:08X}u; R[15] = 0x{tgt:08X}u; return;")
            else:
                self.jump(pc, tgt)
            return False
        if (op & 0x0FC000F0) == 0x00000090:
            rd, rn, rs, rm = (op >> 16) & 15, (op >> 12) & 15, (op >> 8) & 15, op & 15
            e = f"R[{rm}] * R[{rs}]"
            if op & (1 << 21):
                e += f" + R[{rn}]"
            self.w(f"    g.now += mul_cycles(R[{rs}]);")
            self.w(f"    R[{rd}] = {e};")
            if op & (1 << 20):
                self.w(f"    set_nz(R[{rd}]);")
            return False
        if (op & 0x0F8000F0) == 0x00800090:
            hi, lo, rs, rm = (op >> 16) & 15, (op >> 12) & 15, (op >> 8) & 15, op & 15
            if op & (1 << 22):
                e = f"(u64)((s64)(s32)R[{rm}] * (s64)(s32)R[{rs}])"
            else:
                e = f"(u64)R[{rm}] * R[{rs}]"
            self.w(f"    {{ g.now += mul_cycles(R[{rs}]) + 1; u64 r = {e};")
            if op & (1 << 21):
                self.w(f"      r += ((u64)R[{hi}] << 32) | R[{lo}];")
            self.w(f"      R[{lo}] = (u32)r; R[{hi}] = (u32)(r >> 32);")
            if op & (1 << 20):
                self.w("      CPU.n = (u32)(r >> 63); CPU.z = r == 0;")
            self.w("    }")
            return False
        if (op & 0x0FB00FF0) == 0x01000090:
            self.fallback(ins)
            return True
        if (op & 0x0E000090) == 0x00000090 and (op & 0x60):
            rn, rd = (op >> 16) & 15, (op >> 12) & 15
            pre, up, imm, wb, load = [(op >> b) & 1 for b in (24, 23, 22, 21, 20)]
            if rd == 15 or (rn == 15 and wb):
                self.fallback(ins)
                return True
            off = f"{((op >> 4) & 0xF0) | (op & 15)}u" if imm else f"R[{op & 15}]"
            base = R(rn, P8)
            sign = "+" if up else "-"
            addr = f"{base} {sign} {off}" if pre else base
            sh = (op >> 5) & 3
            self.w("    g.now += 2;")
            self.w(f"    {{ u32 a = {addr};")
            if load:
                fn = {1: "ld16", 2: "lds8", 3: "lds16"}[sh]
                self.w(f"      u32 v = {fn}(a);")
                if not pre or wb:
                    self.w(f"      R[{rn}] = {base} {sign} {off};")
                self.w(f"      R[{rd}] = v; }}")
            else:
                self.w(f"      mem_write16(a, R[{rd}]);")
                if not pre or wb:
                    self.w(f"      R[{rn}] = {base} {sign} {off};")
                self.w("    }")
            return False
        if (op & 0x0FBF0FFF) == 0x010F0000 or (op & 0x0DB0F000) == 0x0120F000:
            self.fallback(ins)
            return True
        if (op & 0x0C000000) == 0:
            return self.arm_dp(ins)
        if (op & 0x0C000000) == 0x04000000:
            return self.arm_ldst(ins)
        if (op & 0x0E000000) == 0x08000000:
            s = (op >> 22) & 1
            if s:
                self.fallback(ins)
                return True
            self.w(f"    if (arm_block_transfer(0x{op:08X}u, 0x{pc:08X}u)) return;")
            return False
        self.fallback(ins)
        return True

    def arm_dp(self, ins):
        op, pc = ins.op, ins.addr
        P8 = pc + 8
        opc, rn, rd = (op >> 21) & 15, (op >> 16) & 15, (op >> 12) & 15
        s = (op >> 20) & 1
        logical = opc in (0, 1, 8, 9, 12, 13, 14, 15)
        need_carry = s and logical
        pre = []
        if op & (1 << 25):
            rot = ((op >> 8) & 15) * 2
            imm = op & 0xFF
            val = ((imm >> rot) | (imm << (32 - rot))) & 0xFFFFFFFF if rot else imm
            b = f"0x{val:08X}u"
            carry = ("1" if val >> 31 else "0") if rot else "CPU.c"
            a = R(rn, P8)
        elif op & 0x10:
            if rn == 15 or (op & 15) == 15 or rd == 15:
                self.fallback(ins)
                return True
            st, rm, rs = (op >> 5) & 3, op & 15, (op >> 8) & 15
            pre.append("g.now += 1;")
            if need_carry:
                pre.append(f"u32 carry = CPU.c; u32 b = shift_reg({st}, R[{rm}], R[{rs}], &carry);")
                carry = "carry"
            else:
                pre.append(f"u32 b = shift_reg_nc({st}, R[{rm}], R[{rs}]);")
                carry = "CPU.c"
            b = "b"
            a = R(rn, P8)
        else:
            st, amt, rm = (op >> 5) & 3, (op >> 7) & 31, op & 15
            rmv = R(rm, P8)
            if st == 0 and amt == 0:
                b = rmv
                carry = "CPU.c"
            elif need_carry or (st == 3 and amt == 0):
                pre.append(f"u32 carry = CPU.c; u32 b = shift_imm({st}, {rmv}, {amt}, &carry);")
                b = "b"
                carry = "carry"
            else:
                if st == 0:
                    b = f"({rmv} << {amt})"
                elif st == 1:
                    b = f"({rmv} >> {amt})" if amt else "0u"
                elif st == 2:
                    b = f"(u32)((s32){rmv} >> {amt if amt else 31})"
                else:
                    b = f"ror32({rmv}, {amt})"
                carry = "CPU.c"
            a = R(rn, P8)
        if rd == 15 and s and opc not in (8, 9, 10, 11):
            self.fallback(ins)
            return True
        expr = None
        flags = ""
        if opc == 0x0: expr = f"{a} & {b}"
        elif opc == 0x1: expr = f"{a} ^ {b}"
        elif opc == 0x2: expr = f"op_sub({a}, {b})" if s else f"{a} - {b}"
        elif opc == 0x3: expr = f"op_sub({b}, {a})" if s else f"{b} - {a}"
        elif opc == 0x4: expr = f"op_add({a}, {b})" if s else f"{a} + {b}"
        elif opc == 0x5: expr = f"op_adc({a}, {b})" if s else f"{a} + {b} + CPU.c"
        elif opc == 0x6: expr = f"op_sbc({a}, {b})" if s else f"{a} - {b} - !CPU.c"
        elif opc == 0x7: expr = f"op_sbc({b}, {a})" if s else f"{b} - {a} - !CPU.c"
        elif opc == 0x8: expr = f"{a} & {b}"
        elif opc == 0x9: expr = f"{a} ^ {b}"
        elif opc == 0xA: expr = f"op_sub({a}, {b})"
        elif opc == 0xB: expr = f"op_add({a}, {b})"
        elif opc == 0xC: expr = f"{a} | {b}"
        elif opc == 0xD: expr = f"{b}"
        elif opc == 0xE: expr = f"{a} & ~{b}"
        elif opc == 0xF: expr = f"~{b}"
        self.w("    {")
        for p in pre:
            self.w("      " + p)
        if opc in (8, 9):
            self.w(f"      u32 r = {expr}; set_nz(r); CPU.c = {carry};")
        elif opc in (10, 11):
            self.w(f"      {expr};")
        else:
            self.w(f"      u32 r = {expr};")
            if s and logical:
                self.w(f"      set_nz(r); CPU.c = {carry};")
            if rd == 15:
                self.w("      R[15] = r & ~3u; return;")
            else:
                self.w(f"      R[{rd}] = r;")
        self.w("    }")
        return False

    def arm_ldst(self, ins):
        op, pc = ins.op, ins.addr
        P8 = pc + 8
        if (op & (1 << 25)) and (op & 0x10):
            self.fallback(ins)
            return True
        rn, rd = (op >> 16) & 15, (op >> 12) & 15
        pre, up, byte, wb, load = [(op >> b) & 1 for b in (24, 23, 22, 21, 20)]
        if rn == 15 and (wb or not pre):
            self.fallback(ins)
            return True
        if op & (1 << 25):
            st, amt, rm = (op >> 5) & 3, (op >> 7) & 31, op & 15
            off = f"shift_imm_nc({st}, {R(rm, P8)}, {amt})"
        else:
            off = f"{op & 0xFFF}u"
        sign = "+" if up else "-"
        self.w("    g.now += 2;")
        # Literal pool load from ROM: fold to a constant.
        if rn == 15 and load and not (op & (1 << 25)):
            a = P8 + (op & 0xFFF) if up else P8 - (op & 0xFFF)
            if self.can_fold(a) and not byte and (a & 3) == 0 and rd != 15:
                self.pool.append(a)
                self.w(f"    R[{rd}] = 0x{r32(a):08X}u;")
                return False
        base = R(rn, P8)
        addr = f"{base} {sign} {off}" if pre else base
        self.w(f"    {{ u32 a = {addr};")
        if load:
            self.w(f"      u32 v = {'mem_read8(a)' if byte else 'ld32(a)'};")
            if not pre or wb:
                self.w(f"      R[{rn}] = {base} {sign} {off};")
            if rd == 15:
                self.w("      R[15] = v & ~3u; return; }")
            else:
                self.w(f"      R[{rd}] = v; }}")
        else:
            v = f"0x{pc + 12:08X}u" if rd == 15 else f"R[{rd}]"
            self.w(f"      {'mem_write8' if byte else 'mem_write32'}(a, {v});")
            if not pre or wb:
                self.w(f"      R[{rn}] = {base} {sign} {off};")
            self.w("    }")
        return False

    # -------------------------------------------------------------- Thumb
    def thumb(self, ins):
        op, pc = ins.op, ins.addr
        P4 = pc + 4
        cost = fetch_cost(pc, True)
        top5 = op >> 11
        w = self.w
        if top5 == 0x1E and ins.op2 is not None:
            tgt = P4 + (sx(op & 0x7FF, 11) << 12) + ((ins.op2 & 0x7FF) << 1)
            w(f"    g.now += {cost * 2 + 2}; R[14] = 0x{(pc + 4) | 1:08X}u; R[15] = 0x{tgt & ~1:08X}u; return;")
            return
        if top5 == 0x1B and ((op >> 8) & 15) == 0xF:
            self.fallback(ins)
            return
        w(f"    g.now += {cost};")
        if top5 <= 0x02:
            rd, rs, amt = op & 7, (op >> 3) & 7, (op >> 6) & 31
            if top5 == 0 and amt == 0:
                w(f"    R[{rd}] = R[{rs}]; set_nz(R[{rd}]);")
            else:
                w(f"    {{ u32 carry = CPU.c; u32 r = shift_imm({top5}, R[{rs}], {amt}, &carry); R[{rd}] = r; set_nz(r); CPU.c = carry; }}")
        elif top5 == 0x03:
            rd, rs, rn = op & 7, (op >> 3) & 7, (op >> 6) & 7
            b = f"{rn}u" if op & 0x400 else f"R[{rn}]"
            fn = "op_sub" if op & 0x200 else "op_add"
            w(f"    R[{rd}] = {fn}(R[{rs}], {b});")
        elif top5 == 0x04:
            rd = (op >> 8) & 7
            w(f"    R[{rd}] = {op & 0xFF}u; set_nz(R[{rd}]);")
        elif top5 == 0x05:
            w(f"    op_sub(R[{(op >> 8) & 7}], {op & 0xFF}u);")
        elif top5 == 0x06:
            rd = (op >> 8) & 7
            w(f"    R[{rd}] = op_add(R[{rd}], {op & 0xFF}u);")
        elif top5 == 0x07:
            rd = (op >> 8) & 7
            w(f"    R[{rd}] = op_sub(R[{rd}], {op & 0xFF}u);")
        elif top5 == 0x08:
            if not (op & 0x400):
                rd, rs = op & 7, (op >> 3) & 7
                a, b = f"R[{rd}]", f"R[{rs}]"
                k = (op >> 6) & 15
                if k == 0: w(f"    R[{rd}] = {a} & {b}; set_nz(R[{rd}]);")
                elif k == 1: w(f"    R[{rd}] = {a} ^ {b}; set_nz(R[{rd}]);")
                elif k in (2, 3, 4, 7):
                    st = {2: 0, 3: 1, 4: 2, 7: 3}[k]
                    w(f"    {{ u32 carry = CPU.c; u32 r = shift_reg({st}, {a}, {b}, &carry); set_nz(r); CPU.c = carry; R[{rd}] = r; g.now++; }}")
                elif k == 5: w(f"    R[{rd}] = op_adc({a}, {b});")
                elif k == 6: w(f"    R[{rd}] = op_sbc({a}, {b});")
                elif k == 8: w(f"    set_nz({a} & {b});")
                elif k == 9: w(f"    R[{rd}] = op_sub(0, {b});")
                elif k == 10: w(f"    op_sub({a}, {b});")
                elif k == 11: w(f"    op_add({a}, {b});")
                elif k == 12: w(f"    R[{rd}] = {a} | {b}; set_nz(R[{rd}]);")
                elif k == 13: w(f"    g.now += mul_cycles({a}); R[{rd}] = {a} * {b}; set_nz(R[{rd}]);")
                elif k == 14: w(f"    R[{rd}] = {a} & ~{b}; set_nz(R[{rd}]);")
                elif k == 15: w(f"    R[{rd}] = ~{b}; set_nz(R[{rd}]);")
                return
            rd = (op & 7) | ((op >> 4) & 8)
            rs = (op >> 3) & 15
            b = R(rs, P4)
            k = (op >> 8) & 3
            if k == 0:
                if rd == 15:
                    w(f"    R[15] = (0x{P4:08X}u + {b}) & ~1u; return;")
                else:
                    w(f"    R[{rd}] = R[{rd}] + {b};")
            elif k == 1:
                w(f"    op_sub({R(rd, P4)}, {b});")
            elif k == 2:
                if rd == 15:
                    w(f"    R[15] = {b} & ~1u; return;")
                else:
                    w(f"    R[{rd}] = {b};")
            else:
                w(f"    {{ u32 t = {b}; if (t & 1) R[15] = t & ~1u; else {{ CPU.cpsr &= ~0x20u; R[15] = t & ~3u; }} return; }}")
        elif top5 == 0x09:
            a = (P4 & ~3) + ((op & 0xFF) << 2)
            rd = (op >> 8) & 7
            w("    g.now += 2;")
            if self.can_fold(a):
                self.pool.append(a)
                w(f"    R[{rd}] = 0x{r32(a):08X}u;")
            else:
                w(f"    R[{rd}] = mem_read32(0x{a:08X}u);")
        elif top5 in (0x0A, 0x0B):
            rd, rb, ro = op & 7, (op >> 3) & 7, (op >> 6) & 7
            a = f"R[{rb}] + R[{ro}]"
            k = (op >> 9) & 7
            w("    g.now += 2;")
            w("    " + [f"mem_write32({a}, R[{rd}]);", f"mem_write16({a}, R[{rd}]);", f"mem_write8({a}, R[{rd}]);",
                       f"R[{rd}] = lds8({a});", f"R[{rd}] = ld32({a});", f"R[{rd}] = ld16({a});",
                       f"R[{rd}] = mem_read8({a});", f"R[{rd}] = lds16({a});"][k])
        elif 0x0C <= top5 <= 0x11:
            rd, rb, off = op & 7, (op >> 3) & 7, (op >> 6) & 31
            scale = {0x0C: 4, 0x0D: 4, 0x0E: 1, 0x0F: 1, 0x10: 2, 0x11: 2}[top5]
            a = f"R[{rb}] + {off * scale}u"
            w("    g.now += 2;")
            w("    " + {0x0C: f"mem_write32({a}, R[{rd}]);", 0x0D: f"R[{rd}] = ld32({a});",
                         0x0E: f"mem_write8({a}, R[{rd}]);", 0x0F: f"R[{rd}] = mem_read8({a});",
                         0x10: f"mem_write16({a}, R[{rd}]);", 0x11: f"R[{rd}] = ld16({a});"}[top5])
        elif top5 in (0x12, 0x13):
            rd = (op >> 8) & 7
            a = f"R[13] + {(op & 0xFF) * 4}u"
            w("    g.now += 2;")
            w(f"    mem_write32({a}, R[{rd}]);" if top5 == 0x12 else f"    R[{rd}] = ld32({a});")
        elif top5 == 0x14:
            w(f"    R[{(op >> 8) & 7}] = 0x{(P4 & ~3) + (op & 0xFF) * 4:08X}u;")
        elif top5 == 0x15:
            w(f"    R[{(op >> 8) & 7}] = R[13] + {(op & 0xFF) * 4}u;")
        elif top5 in (0x16, 0x17):
            if (op & 0xFF00) == 0xB000:
                off = (op & 0x7F) * 4
                w(f"    R[13] {'-' if op & 0x80 else '+'}= {off}u;")
            elif (op & 0xF600) == 0xB400:
                lst = op & 0xFF
                extra = (op >> 8) & 1
                n = bin(lst).count("1") + extra
                w(f"    g.now += {n + 1};")
                if op & 0x800:
                    w("    { u32 a = R[13];")
                    for i in range(8):
                        if lst & (1 << i):
                            w(f"      R[{i}] = mem_read32(a); a += 4;")
                    if extra:
                        w("      u32 v = mem_read32(a); R[13] = a + 4; R[15] = v & ~1u; return; }")
                    else:
                        w("      R[13] = a; }")
                else:
                    w(f"    {{ u32 a = R[13] - {n * 4}u; R[13] = a;")
                    for i in range(8):
                        if lst & (1 << i):
                            w(f"      mem_write32(a, R[{i}]); a += 4;")
                    if extra:
                        w("      mem_write32(a, R[14]);")
                    w("    }")
            else:
                w(f"    g.now -= {cost};")
                self.fallback(ins)
        elif top5 in (0x18, 0x19):
            rb, lst = (op >> 8) & 7, op & 0xFF
            if not lst:
                w(f"    g.now -= {cost};")
                self.fallback(ins)
                return
            n = bin(lst).count("1")
            w(f"    g.now += {n + 1};")
            if op & 0x800:
                w(f"    {{ u32 a = R[{rb}];")
                for i in range(8):
                    if lst & (1 << i):
                        w(f"      R[{i}] = mem_read32(a); a += 4;")
                if not lst & (1 << rb):
                    w(f"      R[{rb}] = a;")
                w("    }")
            else:
                first = (lst & -lst).bit_length() - 1
                w(f"    {{ u32 a = R[{rb}], nb = a + {n * 4}u;")
                for i in range(8):
                    if lst & (1 << i):
                        v = "nb" if (i == rb and i != first) else f"R[{i}]"
                        w(f"      mem_write32(a, {v}); a += 4;")
                w(f"      R[{rb}] = nb; }}")
        elif top5 in (0x1A, 0x1B):
            cond = (op >> 8) & 15
            if cond == 0xE:
                w(f"    g.now -= {cost};")
                self.fallback(ins)
                return
            tgt = P4 + (sx(op & 0xFF, 8) << 1)
            w(f"    if (cond_pass({cond})) {{ g.now += 2;")
            self.jump(pc, tgt, "      ")
            w("    }")
        elif top5 == 0x1C:
            tgt = P4 + (sx(op & 0x7FF, 11) << 1)
            w("    g.now += 2;")
            self.jump(pc, tgt)
        elif top5 == 0x1E:
            w(f"    R[14] = 0x{(P4 + (sx(op & 0x7FF, 11) << 12)) & 0xFFFFFFFF:08X}u;")
        elif top5 == 0x1F:
            w(f"    {{ u32 t = R[14] + {(op & 0x7FF) << 1}u; R[14] = 0x{(pc + 2) | 1:08X}u; R[15] = t & ~1u; g.now += 2; return; }}")


# ----------------------------------------------------------------------------- discovery
def build(seeds):
    owner = {}        # (addr, thumb) -> region id
    regions = []      # list of (thumb, [Ins...] sorted)
    work = list(seeds)
    queued = set(work)

    def push(key):
        if key not in queued:
            queued.add(key)
            work.append(key)

    while work:
        addr, thumb = work.pop()
        if (addr, thumb) in owner or not in_code(addr):
            continue
        rid = len(regions)
        insns = {}
        stack = [addr]
        while stack:
            a = stack.pop()
            if a in insns or (a, thumb) in owner or not in_code(a):
                if (a, thumb) in owner and owner[(a, thumb)] != rid:
                    pass
                continue
            if len(insns) >= MAX_REGION:
                push((a, thumb))
                continue
            ins = analyze(a, thumb)
            insns[a] = ins
            owner[(a, thumb)] = rid
            if ins.size == 4 and thumb:
                owner[(a + 2, thumb)] = rid
            if FOLLOW_CALLS:
                for t in ins.exit_targets:
                    push((t & ~1, bool(t & 1)) if thumb else (t, False))
            if FOLLOW_CALLS:
                for e in ins.extra_entries:
                    push((e, thumb))
            for s in ins.succ:
                stack.append(s)
            if ins.fall and not ins.terminal or (ins.fall and ins.terminal):
                stack.append(a + ins.size)
        regions.append((thumb, [insns[k] for k in sorted(insns)]))
    # Branch targets that ended up in other regions become dispatcher exits, which is fine:
    # every instruction is an entry of its region.
    return regions


def emit_region(rid, thumb, insns):
    addrs = set(i.addr for i in insns)
    em = Emitter(addrs, thumb)
    name = f"rc_{rid:05d}"
    lines = [f"void {name}(void) {{", "    switch (R[15]) {"]
    for ins in insns:
        lines.append(f"    case 0x{ins.addr:08X}u: goto L_{ins.addr:08X};")
    lines.append("    default: interp_step(); return;")
    lines.append("    }")
    prev_end = None
    for ins in insns:
        if prev_end is not None and prev_end != ins.addr:
            pass
        em.w(f"L_{ins.addr:08X}:")
        if em.ram and is_volatile(ins.addr, ins.size):
            em.inline_interp(ins)
        elif thumb:
            em.thumb(ins)
        else:
            em.arm(ins)
        nxt = ins.addr + ins.size
        prev_end = nxt
        # If the next instruction isn't part of this region, exit to the dispatcher.
        if nxt not in addrs:
            em.w(f"    R[15] = 0x{nxt:08X}u; return;")
    lines.extend(em.out)
    lines.append("}")
    span = None
    if em.ram:
        runs = []
        for i in insns:
            if is_volatile(i.addr, i.size):
                continue
            if runs and runs[-1][1] == i.addr:
                runs[-1][1] = i.addr + i.size
            else:
                runs.append([i.addr, i.addr + i.size])
        data = b"".join(code_bytes(lo, hi - lo) for lo, hi in runs)
        span = (runs, fnv64(data))
    return name, lines, span


def main():
    global rom
    rom_path, outdir = sys.argv[1], sys.argv[2]
    rom = open(rom_path, "rb").read()
    seeds = set()
    seeds.add((0x08000000, False))
    args = sys.argv[3:]
    seed_files = []
    while args:
        a = args.pop(0)
        if a == "--ram":
            base = int(args.pop(0), 16)
            ram_images[base] = open(args.pop(0), "rb").read()
        elif a == "--ram-snap":
            base = int(args.pop(0), 16)
            snap = open(args.pop(0), "rb").read()
            img = ram_images[base]
            for i in range(min(len(img), len(snap))):
                if img[i] != snap[i]:
                    volatile.add(base + i)
        else:
            seed_files.append(a)
    for f in seed_files:
        for line in open(f):
            line = line.strip()
            if not line:
                continue
            v = int(line, 16)
            if in_code(v & ~1):
                seeds.add((v & ~1, bool(v & 1)))
    regions = build(sorted(seeds))
    os.makedirs(outdir, exist_ok=True)
    for fn in os.listdir(outdir):
        if fn.startswith("recomp_") and fn.endswith(".c"):
            os.remove(os.path.join(outdir, fn))
    header = ['#include "cpu_ops.h"', "#define R CPU.r", ""]
    entries = []
    names = []
    spans = []
    total = 0
    for chunk in range(0, len(regions), FUNCS_PER_FILE):
        out = list(header)
        for rid in range(chunk, min(chunk + FUNCS_PER_FILE, len(regions))):
            thumb, insns = regions[rid]
            name, lines, span = emit_region(rid, thumb, insns)
            out.extend(lines)
            out.append("")
            names.append(name)
            total += len(insns)
            ridx = 0xFFFFFFFF
            if span:
                ridx = len(spans)
                spans.append(span)
            for ins in insns:
                entries.append((ins.addr | (1 if thumb else 0), name, ridx))
        with open(os.path.join(outdir, f"recomp_{chunk // FUNCS_PER_FILE:03d}.c"), "w") as f:
            f.write("\n".join(out))
    with open(os.path.join(outdir, "recomp_table.c"), "w") as f:
        f.write('#include "gba.h"\n')
        for n in names:
            f.write(f"void {n}(void);\n")
        f.write("typedef struct { u32 addr; block_fn fn; u32 ram_region; } RecompEntry;\n")
        f.write("typedef struct { u32 lo, hi; } RecompRamRun;\n")
        f.write("typedef struct { u32 first_run, run_count; u64 hash; } RecompRamRegion;\n")
        f.write("const RecompEntry recomp_entries[] = {\n")
        for a, n, ridx in sorted(entries):
            f.write(f"  {{0x{a:08X}u, {n}, 0x{ridx:X}u}},\n")
        f.write("};\n")
        f.write(f"const u32 recomp_entry_count = {len(entries)};\n")
        f.write("const RecompRamRun recomp_ram_runs[] = {\n")
        nruns = 0
        firsts = []
        for runs, h in spans:
            firsts.append(nruns)
            for lo, hi in runs:
                f.write(f"  {{0x{lo:08X}u, 0x{hi:08X}u}},\n")
                nruns += 1
        if not nruns:
            f.write("  {0, 0},\n")
        f.write("};\n")
        f.write("const RecompRamRegion recomp_ram_regions[] = {\n")
        for (runs, h), first in zip(spans, firsts):
            f.write(f"  {{{first}u, {len(runs)}u, 0x{h:016X}ull}},\n")
        if not spans:
            f.write("  {0, 0, 0},\n")
        f.write("};\n")
        f.write(f"const u32 recomp_ram_region_count = {len(spans)};\n")
    print(f"{len(regions)} regions, {total} instructions, {len(entries)} entries, {len(spans)} RAM regions")


if __name__ == "__main__":
    main()
