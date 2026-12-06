// ARM7TDMI interpreter: the reference implementation and the fallback for code the
// recompiler did not cover (e.g. code copied into RAM at runtime).
#include "cpu_ops.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int bank_index(u32 mode) {
    switch (mode & 0x1F) {
    case MODE_FIQ: return 1;
    case MODE_IRQ: return 2;
    case MODE_SVC: return 3;
    case MODE_ABT: return 4;
    case MODE_UND: return 5;
    default: return 0;
    }
}

u32 cpu_get_cpsr(void) {
    return (CPU.n << 31) | (CPU.z << 30) | (CPU.c << 29) | (CPU.v << 28) | (CPU.cpsr & 0xFF);
}

void cpu_switch_mode(u32 newmode) {
    u32 old = CPU.cpsr & 0x1F;
    newmode &= 0x1F;
    if (old == newmode) return;
    int ob = bank_index(old), nb = bank_index(newmode);
    if (ob != nb) {
        CPU.bank_r13[ob] = CPU.r[13];
        CPU.bank_r14[ob] = CPU.r[14];
        CPU.bank_spsr[ob] = CPU.spsr;
        if (ob == 1 || nb == 1) {
            u32 *save = ob == 1 ? CPU.fiq_r8_12 : CPU.usr_r8_12;
            u32 *load = nb == 1 ? CPU.fiq_r8_12 : CPU.usr_r8_12;
            for (int i = 0; i < 5; i++) { save[i] = CPU.r[8 + i]; CPU.r[8 + i] = load[i]; }
        }
        CPU.r[13] = CPU.bank_r13[nb];
        CPU.r[14] = CPU.bank_r14[nb];
        CPU.spsr = CPU.bank_spsr[nb];
    }
    CPU.cpsr = (CPU.cpsr & ~0x1Fu) | newmode;
}

void cpu_set_cpsr(u32 v) {
    cpu_switch_mode(v & 0x1F);
    CPU.cpsr = v & 0xFF;
    CPU.n = (v >> 31) & 1; CPU.z = (v >> 30) & 1; CPU.c = (v >> 29) & 1; CPU.v = (v >> 28) & 1;
}

void cpu_reset(void) {
    memset(&CPU, 0, sizeof CPU);
    CPU.cpsr = MODE_SVC | 0xC0;
    cpu_switch_mode(MODE_IRQ); CPU.r[13] = 0x03007FA0;
    cpu_switch_mode(MODE_SVC); CPU.r[13] = 0x03007FE0;
    cpu_switch_mode(MODE_SYS); CPU.r[13] = 0x03007F00;
    CPU.cpsr = MODE_SYS;
    CPU.r[15] = 0x08000000;
}

static void fatal_pc(const char *what, u32 pc, u32 op) {
    fprintf(stderr, "[cpu] %s at %08X (op %08X) cpsr=%08X lr=%08X\n", what, pc, op, cpu_get_cpsr(), CPU.r[14]);
}

// ------------------------------------------------------------------ ARM
#define RN(n) ((n) == 15 ? pc + 8 : CPU.r[n])

int arm_block_transfer(u32 op, u32 pc) {
    int rn = (op >> 16) & 15;
    bool pre = op & (1 << 24), up = op & (1 << 23), s = op & (1 << 22), wb = op & (1 << 21), load = op & (1 << 20);
    u16 list = op & 0xFFFF;
    int n = __builtin_popcount(list);
    u32 base = CPU.r[rn];
    u32 bytes = n ? n * 4 : 0x40;
    u32 start;
    if (up) start = pre ? base + 4 : base;
    else start = pre ? base - bytes : base - bytes + 4;
    u32 newbase = up ? base + bytes : base - bytes;
    bool user_bank = s && !(load && (list & 0x8000));
    u32 oldmode = CPU.cpsr & 0x1F;
    if (user_bank) cpu_switch_mode(MODE_USR);
    u32 addr = start;
    bool pc_written = false;
    if (n == 0) {
        if (load) { CPU.r[15] = mem_read32(addr) & ~3u; pc_written = true; }
        else mem_write32(addr, pc + 12);
        CPU.r[rn] = newbase;
    } else if (load) {
        if (wb) CPU.r[rn] = newbase;
        for (int i = 0; i < 16; i++) {
            if (!(list & (1 << i))) continue;
            u32 v = mem_read32(addr);
            addr += 4;
            if (i == 15) {
                if (s) { u32 sp = CPU.spsr; cpu_set_cpsr(sp); }
                CPU.r[15] = v & ((CPU.cpsr & 0x20) ? ~1u : ~3u);
                pc_written = true;
            } else CPU.r[i] = v;
        }
    } else {
        int first = __builtin_ctz(list);
        for (int i = 0; i < 16; i++) {
            if (!(list & (1 << i))) continue;
            u32 v = i == 15 ? pc + 12 : CPU.r[i];
            if (i == rn && wb && i != first) v = newbase;
            mem_write32(addr, v);
            addr += 4;
        }
        if (wb) CPU.r[rn] = newbase;
    }
    if (user_bank) cpu_switch_mode(oldmode);
    CPU.cycles += n + 1;
    g.now += n + 1;
    return pc_written;
}

static int arm_execute(u32 op, u32 pc) {
    // returns 1 if PC was written
    u32 cond = op >> 28;
    if (cond != 0xE && !cond_pass(cond)) return 0;

    if ((op & 0x0FFFFFF0) == 0x012FFF10) {   // BX
        u32 t = CPU.r[op & 15];
        if ((op & 15) == 15) t = pc + 8;
        if (t & 1) { CPU.cpsr |= 0x20; CPU.r[15] = t & ~1u; }
        else { CPU.cpsr &= ~0x20u; CPU.r[15] = t & ~3u; }
        return 1;
    }
    if ((op & 0x0E000000) == 0x0A000000) {   // B / BL
        s32 off = ((s32)(op << 8)) >> 6;
        if (op & (1 << 24)) CPU.r[14] = pc + 4;
        CPU.r[15] = pc + 8 + off;
        return 1;
    }
    if ((op & 0x0FC000F0) == 0x00000090) {   // MUL/MLA
        int rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
        u32 r = CPU.r[rm] * CPU.r[rs];
        if (op & (1 << 21)) r += CPU.r[rn];
        CPU.r[rd] = r;
        if (op & (1 << 20)) set_nz(r);
        g.now += mul_cycles(CPU.r[rs]);
        return 0;
    }
    if ((op & 0x0F8000F0) == 0x00800090) {   // UMULL/UMLAL/SMULL/SMLAL
        int hi = (op >> 16) & 15, lo = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
        u64 r;
        if (op & (1 << 22)) r = (u64)((s64)(s32)CPU.r[rm] * (s64)(s32)CPU.r[rs]);
        else r = (u64)CPU.r[rm] * CPU.r[rs];
        if (op & (1 << 21)) r += ((u64)CPU.r[hi] << 32) | CPU.r[lo];
        CPU.r[lo] = (u32)r; CPU.r[hi] = (u32)(r >> 32);
        if (op & (1 << 20)) { CPU.n = (u32)(r >> 63); CPU.z = r == 0; }
        g.now += mul_cycles(CPU.r[rs]) + 1;
        return 0;
    }
    if ((op & 0x0FB00FF0) == 0x01000090) {   // SWP/SWPB
        int rn = (op >> 16) & 15, rd = (op >> 12) & 15, rm = op & 15;
        u32 a = CPU.r[rn];
        if (op & (1 << 22)) { u32 t = mem_read8(a); mem_write8(a, CPU.r[rm]); CPU.r[rd] = t; }
        else { u32 t = ld32(a); mem_write32(a, CPU.r[rm]); CPU.r[rd] = t; }
        g.now += 3;
        return 0;
    }
    if ((op & 0x0E000090) == 0x00000090 && (op & 0x60)) {   // LDRH/STRH/LDRSB/LDRSH
        int rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        bool pre = op & (1 << 24), up = op & (1 << 23), imm = op & (1 << 22), wb = op & (1 << 21), load = op & (1 << 20);
        u32 off = imm ? (((op >> 4) & 0xF0) | (op & 15)) : CPU.r[op & 15];
        u32 base = RN(rn);
        u32 addr = pre ? (up ? base + off : base - off) : base;
        u32 nb = up ? base + off : base - off;
        int sh = (op >> 5) & 3;
        g.now += 2;
        if (load) {
            u32 v = sh == 1 ? ld16(addr) : sh == 2 ? lds8(addr) : lds16(addr);
            if (!pre || wb) CPU.r[rn] = nb;
            CPU.r[rd] = v;
            if (rd == 15) { CPU.r[15] = v & ~3u; return 1; }
        } else {
            mem_write16(addr, rd == 15 ? pc + 12 : CPU.r[rd]);
            if (!pre || wb) CPU.r[rn] = nb;
        }
        return 0;
    }
    if ((op & 0x0FBF0FFF) == 0x010F0000) {   // MRS
        CPU.r[(op >> 12) & 15] = (op & (1 << 22)) ? CPU.spsr : cpu_get_cpsr();
        return 0;
    }
    if ((op & 0x0DB0F000) == 0x0120F000) {   // MSR
        u32 v;
        if (op & (1 << 25)) v = ror32(op & 0xFF, ((op >> 8) & 15) * 2);
        else v = CPU.r[op & 15];
        u32 mask = 0;
        if (op & (1 << 19)) mask |= 0xFF000000;
        if (op & (1 << 16)) mask |= 0x000000FF;
        if (op & (1 << 22)) {
            CPU.spsr = (CPU.spsr & ~mask) | (v & mask);
        } else {
            if ((CPU.cpsr & 0x1F) == MODE_USR) mask &= 0xFF000000;
            u32 nv = (cpu_get_cpsr() & ~mask) | (v & mask);
            cpu_set_cpsr(nv);
        }
        return 0;
    }
    if ((op & 0x0C000000) == 0x00000000) {   // data processing
        int opc = (op >> 21) & 15, rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        bool s = op & (1 << 20);
        u32 carry = CPU.c, b;
        u32 a;
        if (op & (1 << 25)) {
            u32 rot = ((op >> 8) & 15) * 2;
            b = ror32(op & 0xFF, rot);
            if (rot) carry = b >> 31;
            a = RN(rn);
        } else if (op & 0x10) {
            // register-specified shift: PC reads as +12
            u32 rmv = (op & 15) == 15 ? pc + 12 : CPU.r[op & 15];
            b = shift_reg((op >> 5) & 3, rmv, CPU.r[(op >> 8) & 15], &carry);
            a = rn == 15 ? pc + 12 : CPU.r[rn];
            g.now += 1;
        } else {
            b = shift_imm((op >> 5) & 3, RN(op & 15), (op >> 7) & 31, &carry);
            a = RN(rn);
        }
        u32 r = 0;
        bool write = true;
        switch (opc) {
        case 0x0: r = a & b; if (s) { set_nz(r); CPU.c = carry; } break;
        case 0x1: r = a ^ b; if (s) { set_nz(r); CPU.c = carry; } break;
        case 0x2: r = s ? op_sub(a, b) : a - b; break;
        case 0x3: r = s ? op_sub(b, a) : b - a; break;
        case 0x4: r = s ? op_add(a, b) : a + b; break;
        case 0x5: r = s ? op_adc(a, b) : a + b + CPU.c; break;
        case 0x6: r = s ? op_sbc(a, b) : a - b - !CPU.c; break;
        case 0x7: r = s ? op_sbc(b, a) : b - a - !CPU.c; break;
        case 0x8: r = a & b; set_nz(r); CPU.c = carry; write = false; break;
        case 0x9: r = a ^ b; set_nz(r); CPU.c = carry; write = false; break;
        case 0xA: op_sub(a, b); write = false; break;
        case 0xB: op_add(a, b); write = false; break;
        case 0xC: r = a | b; if (s) { set_nz(r); CPU.c = carry; } break;
        case 0xD: r = b; if (s) { set_nz(r); CPU.c = carry; } break;
        case 0xE: r = a & ~b; if (s) { set_nz(r); CPU.c = carry; } break;
        case 0xF: r = ~b; if (s) { set_nz(r); CPU.c = carry; } break;
        }
        if (write) {
            if (rd == 15) {
                if (s) { u32 sp = CPU.spsr; cpu_set_cpsr(sp); }
                CPU.r[15] = r & ((CPU.cpsr & 0x20) ? ~1u : ~3u);
                return 1;
            }
            CPU.r[rd] = r;
        } else if (rd == 15 && s) {
            // TEQP etc. (legacy) - restore CPSR
            u32 sp = CPU.spsr; cpu_set_cpsr(sp);
        }
        return 0;
    }
    if ((op & 0x0C000000) == 0x04000000) {   // LDR/STR
        if ((op & (1 << 25)) && (op & 0x10)) { fatal_pc("undefined", pc, op); return 0; }
        int rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        bool pre = op & (1 << 24), up = op & (1 << 23), byte = op & (1 << 22), wb = op & (1 << 21), load = op & (1 << 20);
        u32 off;
        if (op & (1 << 25)) off = shift_imm_nc((op >> 5) & 3, RN(op & 15), (op >> 7) & 31);
        else off = op & 0xFFF;
        u32 base = RN(rn);
        u32 addr = pre ? (up ? base + off : base - off) : base;
        u32 nb = up ? base + off : base - off;
        g.now += 2;
        if (load) {
            u32 v = byte ? mem_read8(addr) : ld32(addr);
            if (!pre || wb) CPU.r[rn] = nb;
            if (rd == 15) { CPU.r[15] = v & ~3u; return 1; }
            CPU.r[rd] = v;
        } else {
            u32 v = rd == 15 ? pc + 12 : CPU.r[rd];
            if (byte) mem_write8(addr, v); else mem_write32(addr, v);
            if (!pre || wb) CPU.r[rn] = nb;
        }
        return 0;
    }
    if ((op & 0x0E000000) == 0x08000000) return arm_block_transfer(op, pc);
    if ((op & 0x0F000000) == 0x0F000000) {   // SWI
        CPU.r[15] = pc + 4;
        bios_swi((op >> 16) & 0xFF);
        return 1;
    }
    fatal_pc("unhandled ARM op", pc, op);
    return 0;
}

// ------------------------------------------------------------------ Thumb
static int thumb_execute(u32 op, u32 pc) {
    switch (op >> 11) {
    case 0x00: case 0x01: case 0x02: {   // shift imm
        int rd = op & 7, rs = (op >> 3) & 7, amt = (op >> 6) & 31;
        u32 carry = CPU.c;
        u32 r = shift_imm(op >> 11, CPU.r[rs], amt, &carry);
        CPU.r[rd] = r; set_nz(r); CPU.c = carry;
        return 0;
    }
    case 0x03: {   // add/sub
        int rd = op & 7, rs = (op >> 3) & 7, rn = (op >> 6) & 7;
        u32 b = (op & 0x400) ? (u32)rn : CPU.r[rn];
        CPU.r[rd] = (op & 0x200) ? op_sub(CPU.r[rs], b) : op_add(CPU.r[rs], b);
        return 0;
    }
    case 0x04: { int rd = (op >> 8) & 7; CPU.r[rd] = op & 0xFF; set_nz(CPU.r[rd]); return 0; }
    case 0x05: { op_sub(CPU.r[(op >> 8) & 7], op & 0xFF); return 0; }
    case 0x06: { int rd = (op >> 8) & 7; CPU.r[rd] = op_add(CPU.r[rd], op & 0xFF); return 0; }
    case 0x07: { int rd = (op >> 8) & 7; CPU.r[rd] = op_sub(CPU.r[rd], op & 0xFF); return 0; }
    case 0x08: {
        if (!(op & 0x400)) {   // ALU ops
            int rd = op & 7, rs = (op >> 3) & 7;
            u32 a = CPU.r[rd], b = CPU.r[rs], r, carry = CPU.c;
            switch ((op >> 6) & 15) {
            case 0x0: r = a & b; set_nz(r); CPU.r[rd] = r; break;
            case 0x1: r = a ^ b; set_nz(r); CPU.r[rd] = r; break;
            case 0x2: r = shift_reg(0, a, b, &carry); set_nz(r); CPU.c = carry; CPU.r[rd] = r; g.now++; break;
            case 0x3: r = shift_reg(1, a, b, &carry); set_nz(r); CPU.c = carry; CPU.r[rd] = r; g.now++; break;
            case 0x4: r = shift_reg(2, a, b, &carry); set_nz(r); CPU.c = carry; CPU.r[rd] = r; g.now++; break;
            case 0x5: CPU.r[rd] = op_adc(a, b); break;
            case 0x6: CPU.r[rd] = op_sbc(a, b); break;
            case 0x7: r = shift_reg(3, a, b, &carry); set_nz(r); CPU.c = carry; CPU.r[rd] = r; g.now++; break;
            case 0x8: set_nz(a & b); break;
            case 0x9: CPU.r[rd] = op_sub(0, b); break;
            case 0xA: op_sub(a, b); break;
            case 0xB: op_add(a, b); break;
            case 0xC: r = a | b; set_nz(r); CPU.r[rd] = r; break;
            case 0xD: r = a * b; set_nz(r); CPU.r[rd] = r; g.now += mul_cycles(a); break;
            case 0xE: r = a & ~b; set_nz(r); CPU.r[rd] = r; break;
            case 0xF: r = ~b; set_nz(r); CPU.r[rd] = r; break;
            }
            return 0;
        }
        // hi register ops / BX
        int rd = (op & 7) | ((op >> 4) & 8), rs = (op >> 3) & 15;
        u32 b = rs == 15 ? pc + 4 : CPU.r[rs];
        switch ((op >> 8) & 3) {
        case 0: {
            u32 a = rd == 15 ? pc + 4 : CPU.r[rd];
            if (rd == 15) { CPU.r[15] = (a + b) & ~1u; return 1; }
            CPU.r[rd] = a + b; return 0;
        }
        case 1: op_sub(rd == 15 ? pc + 4 : CPU.r[rd], b); return 0;
        case 2:
            if (rd == 15) { CPU.r[15] = b & ~1u; return 1; }
            CPU.r[rd] = b; return 0;
        case 3:
            if (b & 1) CPU.r[15] = b & ~1u;
            else { CPU.cpsr &= ~0x20u; CPU.r[15] = b & ~3u; }
            return 1;
        }
        return 0;
    }
    case 0x09: {   // PC-relative load
        u32 a = ((pc + 4) & ~3u) + ((op & 0xFF) << 2);
        CPU.r[(op >> 8) & 7] = mem_read32(a);
        g.now += 2;
        return 0;
    }
    case 0x0A: case 0x0B: {   // load/store register offset
        int rd = op & 7, rb = (op >> 3) & 7, ro = (op >> 6) & 7;
        u32 a = CPU.r[rb] + CPU.r[ro];
        g.now += 2;
        switch ((op >> 9) & 7) {
        case 0: mem_write32(a, CPU.r[rd]); break;
        case 1: mem_write16(a, CPU.r[rd]); break;
        case 2: mem_write8(a, CPU.r[rd]); break;
        case 3: CPU.r[rd] = lds8(a); break;
        case 4: CPU.r[rd] = ld32(a); break;
        case 5: CPU.r[rd] = ld16(a); break;
        case 6: CPU.r[rd] = mem_read8(a); break;
        case 7: CPU.r[rd] = lds16(a); break;
        }
        return 0;
    }
    case 0x0C: { u32 a = CPU.r[(op >> 3) & 7] + ((op >> 6) & 31) * 4; mem_write32(a, CPU.r[op & 7]); g.now += 2; return 0; }
    case 0x0D: { u32 a = CPU.r[(op >> 3) & 7] + ((op >> 6) & 31) * 4; CPU.r[op & 7] = ld32(a); g.now += 2; return 0; }
    case 0x0E: { u32 a = CPU.r[(op >> 3) & 7] + ((op >> 6) & 31); mem_write8(a, CPU.r[op & 7]); g.now += 2; return 0; }
    case 0x0F: { u32 a = CPU.r[(op >> 3) & 7] + ((op >> 6) & 31); CPU.r[op & 7] = mem_read8(a); g.now += 2; return 0; }
    case 0x10: { u32 a = CPU.r[(op >> 3) & 7] + ((op >> 6) & 31) * 2; mem_write16(a, CPU.r[op & 7]); g.now += 2; return 0; }
    case 0x11: { u32 a = CPU.r[(op >> 3) & 7] + ((op >> 6) & 31) * 2; CPU.r[op & 7] = ld16(a); g.now += 2; return 0; }
    case 0x12: { u32 a = CPU.r[13] + (op & 0xFF) * 4; mem_write32(a, CPU.r[(op >> 8) & 7]); g.now += 2; return 0; }
    case 0x13: { u32 a = CPU.r[13] + (op & 0xFF) * 4; CPU.r[(op >> 8) & 7] = ld32(a); g.now += 2; return 0; }
    case 0x14: CPU.r[(op >> 8) & 7] = ((pc + 4) & ~3u) + (op & 0xFF) * 4; return 0;
    case 0x15: CPU.r[(op >> 8) & 7] = CPU.r[13] + (op & 0xFF) * 4; return 0;
    case 0x16: case 0x17: {
        if ((op & 0xFF00) == 0xB000) {
            u32 off = (op & 0x7F) * 4;
            CPU.r[13] += (op & 0x80) ? -off : off;
            return 0;
        }
        if ((op & 0xF600) == 0xB400) {   // PUSH/POP
            u32 list = op & 0xFF;
            bool extra = op & 0x100;
            int n = __builtin_popcount(list) + extra;
            g.now += n + 1;
            if (op & 0x800) {   // POP
                u32 a = CPU.r[13];
                for (int i = 0; i < 8; i++) if (list & (1 << i)) { CPU.r[i] = mem_read32(a); a += 4; }
                if (extra) { u32 v = mem_read32(a); a += 4; CPU.r[13] = a; CPU.r[15] = v & ~1u; return 1; }
                CPU.r[13] = a;
            } else {
                u32 a = CPU.r[13] - n * 4;
                CPU.r[13] = a;
                for (int i = 0; i < 8; i++) if (list & (1 << i)) { mem_write32(a, CPU.r[i]); a += 4; }
                if (extra) mem_write32(a, CPU.r[14]);
            }
            return 0;
        }
        fatal_pc("unhandled thumb op", pc, op);
        return 0;
    }
    case 0x18: case 0x19: {   // STMIA/LDMIA
        int rb = (op >> 8) & 7;
        u32 list = op & 0xFF;
        u32 a = CPU.r[rb];
        g.now += __builtin_popcount(list) + 1;
        if (!list) {
            if (op & 0x800) { CPU.r[15] = mem_read32(a) & ~1u; CPU.r[rb] = a + 0x40; return 1; }
            mem_write32(a, pc + 6); CPU.r[rb] = a + 0x40; return 0;
        }
        if (op & 0x800) {
            for (int i = 0; i < 8; i++) if (list & (1 << i)) { CPU.r[i] = mem_read32(a); a += 4; }
            if (!(list & (1 << rb))) CPU.r[rb] = a;
        } else {
            int first = __builtin_ctz(list);
            u32 nb = a + __builtin_popcount(list) * 4;
            for (int i = 0; i < 8; i++) if (list & (1 << i)) {
                mem_write32(a, (i == rb && i != first) ? nb : CPU.r[i]); a += 4;
            }
            CPU.r[rb] = nb;
        }
        return 0;
    }
    case 0x1A: case 0x1B: {   // conditional branch / SWI
        u32 cond = (op >> 8) & 15;
        if (cond == 0xF) { CPU.r[15] = pc + 2; bios_swi(op & 0xFF); return 1; }
        if (cond == 0xE) { fatal_pc("undefined thumb", pc, op); return 0; }
        if (!cond_pass(cond)) return 0;
        CPU.r[15] = pc + 4 + ((s32)(s8)(op & 0xFF) << 1);
        g.now += 2;
        return 1;
    }
    case 0x1C: {
        CPU.r[15] = pc + 4 + (((s32)(op << 21)) >> 20);
        g.now += 2;
        return 1;
    }
    case 0x1E: CPU.r[14] = pc + 4 + (((s32)(op << 21)) >> 9); return 0;
    case 0x1F: {
        u32 t = CPU.r[14] + ((op & 0x7FF) << 1);
        CPU.r[14] = (pc + 2) | 1;
        CPU.r[15] = t & ~1u;
        g.now += 2;
        return 1;
    }
    }
    fatal_pc("unhandled thumb op", pc, op);
    return 0;
}

// ------------------------------------------------------------------ driver
void cpu_check_irq(void) {
    if ((io16(0x208) & 1) && !(CPU.cpsr & 0x80) && (io16(0x200) & io16(0x202))) bios_irq_entry();
}

extern u64 g_region_count[16];
int interp_step(void) {
    u32 pc = CPU.r[15];
    s64 before = g.now;
    if (pc == BIOS_IRQ_RETURN) { bios_irq_return(); g.now += 3; return (int)(g.now - before); }
    if ((pc >> 24) == 0) { fatal_pc("execution in BIOS", pc, 0); exit(1); }
    if (CPU.cpsr & 0x20) {
        u32 op = mem_read16(pc);
        g.now += fetch_cost(pc, 1);
        if (!thumb_execute(op, pc)) CPU.r[15] = pc + 2;
    } else {
        u32 op = mem_read32(pc);
        g.now += fetch_cost(pc, 0);
        if (!arm_execute(op, pc)) CPU.r[15] = pc + 4;
    }
    g.instr_count++;
    g_region_count[pc >> 24 & 15]++;
    return (int)(g.now - before);
}

bool g_use_recomp = true;
u64 g_region_count[16];
s64 g_slice_end;
bool g_trace_misses = false;

void intrwait_check(void) {
    u16 flags = *(u16 *)&g.iwram[0x7FF8];
    u32 m = CPU.intrwait_mask & flags;
    if (m) {
        *(u16 *)&g.iwram[0x7FF8] = flags & ~m;
        CPU.intrwait_mask = 0;
    } else {
        CPU.halted = true;
    }
}

void cpu_run(s64 until) {
    g_slice_end = until;
    while (g.now < until) {
        if (CPU.halted) {
            if (io16(0x200) & io16(0x202)) CPU.halted = false;
            else { g.now = until; return; }
        }
        cpu_check_irq();
        block_fn fn = g_use_recomp ? recomp_lookup(CPU.r[15] | ((CPU.cpsr >> 5) & 1)) : NULL;
        if (fn) {
            fn();
        } else {
            if (g_trace_misses) recomp_note_miss(CPU.r[15] | ((CPU.cpsr >> 5) & 1));
            // Interpret until the next branch, so lookups happen at block boundaries.
            for (int i = 0; i < 64 && g.now < until; i++) {
                u32 before = CPU.r[15];
                bool thumb = CPU.cpsr & 0x20;
                interp_step();
                if (CPU.r[15] != before + (thumb ? 2 : 4) || CPU.halted) break;
                if (io16(0x202) & io16(0x200)) break;
            }
        }
    }
}
