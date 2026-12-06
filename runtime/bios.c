// High-level emulation of the GBA BIOS: IRQ dispatch and the SWI calls games use.
// No Nintendo BIOS code is needed or included.
#include "cpu_ops.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

void bios_irq_entry(void) {
    u32 ret = CPU.r[15];
    u32 old = cpu_get_cpsr();
    cpu_switch_mode(MODE_IRQ);
    CPU.spsr = old;
    CPU.cpsr = (CPU.cpsr & ~0x20u) | 0x80;
    CPU.r[14] = ret + 4;
    // stmfd sp!, {r0-r3, r12, lr}
    u32 sp = CPU.r[13] - 24;
    CPU.r[13] = sp;
    mem_write32(sp + 0, CPU.r[0]);
    mem_write32(sp + 4, CPU.r[1]);
    mem_write32(sp + 8, CPU.r[2]);
    mem_write32(sp + 12, CPU.r[3]);
    mem_write32(sp + 16, CPU.r[12]);
    mem_write32(sp + 20, CPU.r[14]);
    CPU.r[0] = 0x04000000;
    CPU.r[14] = BIOS_IRQ_RETURN;
    CPU.r[15] = mem_read32(0x03007FFC) & ~3u;
    CPU.halted = false;
    g.now += 8;
}

void bios_irq_return(void) {
    u32 sp = CPU.r[13];
    CPU.r[0] = mem_read32(sp + 0);
    CPU.r[1] = mem_read32(sp + 4);
    CPU.r[2] = mem_read32(sp + 8);
    CPU.r[3] = mem_read32(sp + 12);
    CPU.r[12] = mem_read32(sp + 16);
    CPU.r[14] = mem_read32(sp + 20);
    CPU.r[13] = sp + 24;
    u32 target = CPU.r[14] - 4;
    cpu_set_cpsr(CPU.spsr);
    CPU.r[15] = target & ((CPU.cpsr & 0x20) ? ~1u : ~3u);
    // Inside IntrWait the BIOS loops back to halt until one of the awaited flags is set.
    if (CPU.intrwait_mask) intrwait_check();
}

static void cpu_set(u32 src, u32 dst, u32 ctl, bool fast) {
    u32 count = ctl & 0x1FFFFF;
    bool fill = ctl & (1 << 24);
    bool word = fast || (ctl & (1 << 26));
    if (fast) count = (count + 7) & ~7u;
    if (word) {
        src &= ~3u; dst &= ~3u;
        u32 v = mem_read32(src);
        for (u32 i = 0; i < count; i++) {
            if (!fill) v = mem_read32(src + i * 4);
            mem_write32(dst + i * 4, v);
        }
    } else {
        src &= ~1u; dst &= ~1u;
        u32 v = mem_read16(src);
        for (u32 i = 0; i < count; i++) {
            if (!fill) v = mem_read16(src + i * 2);
            mem_write16(dst + i * 2, v);
        }
    }
    g.now += count * 2;
}

static void lz77(u32 src, u32 dst, bool vram) {
    u32 hdr = mem_read32(src);
    u32 size = hdr >> 8;
    src += 4;
    u32 out = 0;
    u16 pending = 0; bool have = false;
    #define PUT(b) do { \
        u8 _b = (b); \
        if (vram) { if (out & 1) { pending |= _b << 8; mem_write16(dst + out - 1, pending); } else pending = _b; } \
        else mem_write8(dst + out, _b); \
        out++; } while (0)
    while (out < size) {
        u8 flags = mem_read8(src++);
        for (int i = 0; i < 8 && out < size; i++, flags <<= 1) {
            if (flags & 0x80) {
                u8 b0 = mem_read8(src++), b1 = mem_read8(src++);
                u32 len = (b0 >> 4) + 3;
                u32 disp = (((b0 & 15) << 8) | b1) + 1;
                for (u32 j = 0; j < len && out < size; j++) {
                    u32 from = out - disp;
                    u8 b;
                    if (vram && (from >> 1) == (out >> 1) && (out & 1)) b = pending & 0xFF;
                    else b = mem_read8(dst + from);
                    PUT(b);
                }
            } else {
                PUT(mem_read8(src++));
            }
        }
    }
    if (vram && (out & 1)) mem_write16(dst + out - 1, pending);
    (void)have;
    #undef PUT
    g.now += size * 2;
}

static void rl_uncomp(u32 src, u32 dst, bool vram) {
    u32 size = mem_read32(src) >> 8;
    src += 4;
    u32 out = 0; u16 pending = 0;
    while (out < size) {
        u8 f = mem_read8(src++);
        u32 len; bool run = f & 0x80;
        len = run ? (f & 0x7F) + 3 : (f & 0x7F) + 1;
        u8 rb = run ? mem_read8(src++) : 0;
        for (u32 j = 0; j < len && out < size; j++) {
            u8 b = run ? rb : mem_read8(src++);
            if (vram) { if (out & 1) mem_write16(dst + out - 1, pending | (b << 8)); else pending = b; }
            else mem_write8(dst + out, b);
            out++;
        }
    }
    if (vram && (out & 1)) mem_write16(dst + out - 1, pending);
}

static void huff_uncomp(u32 src, u32 dst) {
    u32 hdr = mem_read32(src);
    int bits = hdr & 15;
    u32 size = hdr >> 8;
    u32 tree = src + 4;
    u32 tree_size = mem_read8(tree) * 2 + 1;
    u32 data = tree + tree_size + 1;
    u32 out = 0, acc = 0; int accbits = 0;
    u32 node = tree + 1;
    while (out < size) {
        u32 word = mem_read32(data); data += 4;
        for (int i = 31; i >= 0 && out < size; i--) {
            u8 nv = mem_read8(node);
            u32 bit = (word >> i) & 1;
            u32 next = (node & ~1u) + (nv & 0x3F) * 2 + 2 + bit;
            bool leaf = bit ? (nv & 0x40) : (nv & 0x80);
            if (leaf) {
                acc |= (u32)mem_read8(next) << accbits;
                accbits += bits;
                node = tree + 1;
                if (accbits == 32) { mem_write32(dst + out, acc); out += 4; acc = 0; accbits = 0; }
            } else node = next;
        }
    }
}

static void bit_unpack(u32 src, u32 dst, u32 info) {
    u32 len = mem_read16(info);
    int sw = mem_read8(info + 2), dw = mem_read8(info + 3);
    u32 off = mem_read32(info + 4);
    bool zero_flag = off >> 31; off &= 0x7FFFFFFF;
    u32 acc = 0; int accbits = 0;
    for (u32 i = 0; i < len; i++) {
        u8 b = mem_read8(src + i);
        for (int j = 0; j < 8; j += sw) {
            u32 v = (b >> j) & ((1 << sw) - 1);
            if (v || zero_flag) v += off;
            acc |= v << accbits;
            accbits += dw;
            if (accbits >= 32) { mem_write32(dst, acc); dst += 4; acc = 0; accbits = 0; }
        }
    }
}

static void diff_unfilter(u32 src, u32 dst, int unit, bool vram) {
    u32 size = mem_read32(src) >> 8;
    src += 4;
    u32 prev = 0;
    for (u32 i = 0; i < size; i += unit) {
        u32 v = unit == 1 ? mem_read8(src + i) : mem_read16(src + i);
        prev = (prev + v) & (unit == 1 ? 0xFF : 0xFFFF);
        if (unit == 1 && !vram) mem_write8(dst + i, prev);
        else if (unit == 1) { if (i & 1) mem_write16(dst + i - 1, (mem_read8(dst + i - 1)) | (prev << 8)); else mem_write8(dst + i, prev); }
        else mem_write16(dst + i, prev);
    }
}

static void bg_affine_set(u32 src, u32 dst, u32 n) {
    for (u32 i = 0; i < n; i++, src += 20, dst += 16) {
        s32 ox = (s32)mem_read32(src), oy = (s32)mem_read32(src + 4);
        s16 cx = (s16)mem_read16(src + 8), cy = (s16)mem_read16(src + 10);
        s16 sx = (s16)mem_read16(src + 12), sy = (s16)mem_read16(src + 14);
        u16 th = mem_read16(src + 16);
        double a = th / 65536.0 * 2 * M_PI;
        s32 c = (s32)(cos(a) * 256), s = (s32)(sin(a) * 256);
        s16 pa = (s16)((sx * c) >> 8), pb = (s16)(-(sx * s) >> 8);
        s16 pc = (s16)((sy * s) >> 8), pd = (s16)((sy * c) >> 8);
        mem_write16(dst, pa); mem_write16(dst + 2, pb); mem_write16(dst + 4, pc); mem_write16(dst + 6, pd);
        mem_write32(dst + 8, ox - (pa * cx + pb * cy));
        mem_write32(dst + 12, oy - (pc * cx + pd * cy));
    }
}

static void obj_affine_set(u32 src, u32 dst, u32 n, u32 stride) {
    for (u32 i = 0; i < n; i++, src += 8) {
        s16 sx = (s16)mem_read16(src), sy = (s16)mem_read16(src + 2);
        u16 th = mem_read16(src + 4);
        double a = th / 65536.0 * 2 * M_PI;
        s32 c = (s32)(cos(a) * 256), s = (s32)(sin(a) * 256);
        mem_write16(dst, (u16)((sx * c) >> 8)); dst += stride;
        mem_write16(dst, (u16)(-(sx * s) >> 8)); dst += stride;
        mem_write16(dst, (u16)((sy * s) >> 8)); dst += stride;
        mem_write16(dst, (u16)((sy * c) >> 8)); dst += stride;
    }
}

void bios_swi(u32 num) {
    u32 *r = CPU.r;
    g.now += 20;
    switch (num) {
    case 0x00: fprintf(stderr, "[bios] SoftReset\n"); break;
    case 0x01: {   // RegisterRamReset
        u32 f = r[0];
        if (f & 1) memset(g.ewram, 0, sizeof g.ewram);
        if (f & 2) { memset(g.iwram, 0, 0x7E00); g_iwram_code_gen++; }
        if (f & 4) memset(g.pram, 0, sizeof g.pram);
        if (f & 8) memset(g.vram, 0, sizeof g.vram);
        if (f & 16) memset(g.oam, 0, sizeof g.oam);
        break;
    }
    case 0x02: CPU.halted = true; break;
    case 0x03: CPU.halted = true; break;
    case 0x04: case 0x05: {   // IntrWait / VBlankIntrWait
        u32 clear = num == 5 ? 1 : r[0];
        u32 mask = num == 5 ? 1 : r[1];
        io16_set(0x208, 1);
        if (clear) *(u16 *)&g.iwram[0x7FF8] &= ~mask;
        CPU.intrwait_mask = mask;
        CPU.halted = true;
        break;
    }
    case 0x06: case 0x07: {   // Div / DivArm
        s32 n = (s32)r[0], d = (s32)r[1];
        if (num == 7) { s32 t = n; n = d; d = t; }
        if (d == 0) { r[0] = n < 0 ? -1 : 1; r[1] = n; r[3] = 1; break; }
        if (n == INT32_MIN && d == -1) { r[0] = n; r[1] = 0; r[3] = n; break; }
        s32 q = n / d;
        r[0] = (u32)q; r[1] = (u32)(n % d); r[3] = (u32)(q < 0 ? -q : q);
        g.now += 40;
        break;
    }
    case 0x08: r[0] = (u32)sqrt((double)r[0]); break;
    case 0x09: {   // ArcTan
        s32 a = -(((s32)r[0] * (s32)r[0]) >> 14);
        s32 b = ((0xA9 * a) >> 14) + 0x390;
        b = ((b * a) >> 14) + 0x91C; b = ((b * a) >> 14) + 0xFB6; b = ((b * a) >> 14) + 0x16AA;
        b = ((b * a) >> 14) + 0x2081; b = ((b * a) >> 14) + 0x3651; b = ((b * a) >> 14) + 0xA2F9;
        r[0] = (u32)((b * (s32)r[0]) >> 16);
        break;
    }
    case 0x0A: {   // ArcTan2
        double a = atan2((double)(s16)r[1], (double)(s16)r[0]);
        if (a < 0) a += 2 * M_PI;
        r[0] = (u32)(a / (2 * M_PI) * 65536.0) & 0xFFFF;
        break;
    }
    case 0x0B: cpu_set(r[0], r[1], r[2], false); break;
    case 0x0C: cpu_set(r[0], r[1], r[2], true); break;
    case 0x0D: r[0] = 0xBAAE187F; break;
    case 0x0E: bg_affine_set(r[0], r[1], r[2]); break;
    case 0x0F: obj_affine_set(r[0], r[1], r[2], r[3]); break;
    case 0x10: bit_unpack(r[0], r[1], r[2]); break;
    case 0x11: lz77(r[0], r[1], false); break;
    case 0x12: lz77(r[0], r[1], true); break;
    case 0x13: huff_uncomp(r[0], r[1]); break;
    case 0x14: rl_uncomp(r[0], r[1], false); break;
    case 0x15: rl_uncomp(r[0], r[1], true); break;
    case 0x16: diff_unfilter(r[0], r[1], 1, false); break;
    case 0x17: diff_unfilter(r[0], r[1], 1, true); break;
    case 0x18: diff_unfilter(r[0], r[1], 2, true); break;
    case 0x19: break;   // SoundBias
    case 0x1F: {   // MidiKey2Freq
        u32 wa = r[0];
        float key = (float)(180 - (s32)r[1]) - (float)r[2] / 256.0f;
        r[0] = (u32)(mem_read32(wa + 4) / powf(2, key / 12.0f));
        break;
    }
    default:
        fprintf(stderr, "[bios] unimplemented SWI %02X at %08X\n", num, CPU.r[15]);
    }
}
