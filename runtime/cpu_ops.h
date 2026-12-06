// ARM7TDMI semantic helpers shared by the interpreter and the recompiled C code.
#pragma once
#include "gba.h"

#define CPU g.cpu

static inline u32 ror32(u32 v, u32 s) { s &= 31; return s ? (v >> s) | (v << (32 - s)) : v; }

static inline void set_nz(u32 r) { CPU.n = r >> 31; CPU.z = r == 0; }

static inline int cond_pass(u32 cond) {
    switch (cond) {
    case 0x0: return CPU.z;
    case 0x1: return !CPU.z;
    case 0x2: return CPU.c;
    case 0x3: return !CPU.c;
    case 0x4: return CPU.n;
    case 0x5: return !CPU.n;
    case 0x6: return CPU.v;
    case 0x7: return !CPU.v;
    case 0x8: return CPU.c && !CPU.z;
    case 0x9: return !CPU.c || CPU.z;
    case 0xA: return CPU.n == CPU.v;
    case 0xB: return CPU.n != CPU.v;
    case 0xC: return !CPU.z && CPU.n == CPU.v;
    case 0xD: return CPU.z || CPU.n != CPU.v;
    case 0xE: return 1;
    }
    return 0;
}

static inline u32 op_add(u32 a, u32 b) {
    u32 r = a + b;
    set_nz(r); CPU.c = r < a; CPU.v = ((~(a ^ b)) & (a ^ r)) >> 31;
    return r;
}
static inline u32 op_adc(u32 a, u32 b) {
    u64 w = (u64)a + b + CPU.c;
    u32 r = (u32)w;
    set_nz(r); CPU.c = (u32)(w >> 32); CPU.v = ((~(a ^ b)) & (a ^ r)) >> 31;
    return r;
}
static inline u32 op_sub(u32 a, u32 b) {
    u32 r = a - b;
    set_nz(r); CPU.c = a >= b; CPU.v = ((a ^ b) & (a ^ r)) >> 31;
    return r;
}
static inline u32 op_sbc(u32 a, u32 b) {
    u32 borrow = !CPU.c;
    u32 r = a - b - borrow;
    set_nz(r); CPU.c = (u64)a >= (u64)b + borrow; CPU.v = ((a ^ b) & (a ^ r)) >> 31;
    return r;
}

// Barrel shifter, immediate shift amount (encoding semantics: LSR/ASR #0 mean #32, ROR #0 means RRX).
static inline u32 shift_imm(int type, u32 v, u32 amt, u32 *carry) {
    switch (type) {
    case 0:
        if (amt == 0) return v;
        *carry = (v >> (32 - amt)) & 1; return v << amt;
    case 1:
        if (amt == 0) { *carry = v >> 31; return 0; }
        *carry = (v >> (amt - 1)) & 1; return v >> amt;
    case 2:
        if (amt == 0) { *carry = v >> 31; return (u32)((s32)v >> 31); }
        *carry = (v >> (amt - 1)) & 1; return (u32)((s32)v >> amt);
    default:
        if (amt == 0) { u32 c = *carry; *carry = v & 1; return (v >> 1) | (c << 31); }
        *carry = (v >> (amt - 1)) & 1; return ror32(v, amt);
    }
}
static inline u32 shift_imm_nc(int type, u32 v, u32 amt) {
    u32 c = CPU.c; return shift_imm(type, v, amt, &c);
}

// Barrel shifter, register shift amount (bottom byte of Rs).
static inline u32 shift_reg(int type, u32 v, u32 amt, u32 *carry) {
    amt &= 0xFF;
    if (amt == 0) return v;
    switch (type) {
    case 0:
        if (amt < 32) { *carry = (v >> (32 - amt)) & 1; return v << amt; }
        if (amt == 32) { *carry = v & 1; return 0; }
        *carry = 0; return 0;
    case 1:
        if (amt < 32) { *carry = (v >> (amt - 1)) & 1; return v >> amt; }
        if (amt == 32) { *carry = v >> 31; return 0; }
        *carry = 0; return 0;
    case 2:
        if (amt < 32) { *carry = (v >> (amt - 1)) & 1; return (u32)((s32)v >> amt); }
        *carry = v >> 31; return (u32)((s32)v >> 31);
    default:
        amt &= 31;
        if (amt == 0) { *carry = v >> 31; return v; }
        *carry = (v >> (amt - 1)) & 1; return ror32(v, amt);
    }
}
static inline u32 shift_reg_nc(int type, u32 v, u32 amt) {
    u32 c = CPU.c; return shift_reg(type, v, amt, &c);
}

// Loads with ARM7 misalignment behaviour.
static inline u32 ld32(u32 a) { return ror32(mem_read32(a), (a & 3) * 8); }
static inline u32 ld16(u32 a) { return ror32(mem_read16(a), (a & 1) * 8); }
static inline u32 lds16(u32 a) {
    if (a & 1) return (u32)(s32)(s8)mem_read8(a);
    return (u32)(s32)(s16)mem_read16(a);
}
static inline u32 lds8(u32 a) { return (u32)(s32)(s8)mem_read8(a); }

// Multiply timing (approximate, ARM7 m cycles)
static inline int mul_cycles(u32 rs) {
    if ((rs >> 8) == 0 || (rs >> 8) == 0xFFFFFF) return 1;
    if ((rs >> 16) == 0 || (rs >> 16) == 0xFFFF) return 2;
    if ((rs >> 24) == 0 || (rs >> 24) == 0xFF) return 3;
    return 4;
}

// Memory region cost for instruction fetches (approximation of WAITCNT 3,1 settings).
static inline int fetch_cost(u32 pc, int thumb) {
    u32 r = pc >> 24;
    if (r == 3) return 1;
    if (r == 2) return thumb ? 3 : 6;
    if (r >= 8) return thumb ? 2 : 4;
    return 1;
}
