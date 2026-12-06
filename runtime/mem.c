// Memory bus, I/O registers, DMA, timers, interrupts, EEPROM and the frame scheduler.
#include "gba.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

Gba g;

// ---------------------------------------------------------------- interrupts
void irq_raise(int bit) {
    u16 iflag = io16(0x202) | (1u << bit);
    io16_set(0x202, iflag);
    if (io16(0x200) & iflag) g.cpu.halted = false;
}

// ---------------------------------------------------------------- timers
static const int prescale_shift[4] = {0, 6, 8, 10};

static void timer_overflow(int i);

static void timer_add_ticks(int i, u32 ticks) {
    Timer *t = &g.timer[i];
    t->counter += ticks;
    while (t->counter >= 0x10000) {
        t->counter = t->counter - 0x10000 + t->reload;
        timer_overflow(i);
    }
}

static void timer_overflow(int i) {
    Timer *t = &g.timer[i];
    if (t->cnt & 0x40) irq_raise(3 + i);
    if (i < 2) apu_on_timer_overflow(i);
    if (i < 3) {
        Timer *n = &g.timer[i + 1];
        if (n->enabled && (n->cnt & 4)) timer_add_ticks(i + 1, 1);
    }
}

void timers_sync(void) {
    for (int i = 0; i < 4; i++) {
        Timer *t = &g.timer[i];
        if (!t->enabled || (i > 0 && (t->cnt & 4))) continue;
        int sh = prescale_shift[t->cnt & 3];
        s64 elapsed = g.now - t->last_update;
        if (elapsed <= 0) continue;
        s64 ticks = elapsed >> sh;
        if (!ticks) continue;
        t->last_update += ticks << sh;
        // Avoid pathological loops if a timer ran for a very long time.
        u32 period = 0x10000 - t->reload;
        if ((u64)ticks > (u64)period * 4096 && !(t->cnt & 0x40) && i >= 2) ticks %= period;
        timer_add_ticks(i, (u32)ticks);
    }
}

s64 timers_next_overflow(void) {
    s64 best = INT64_MAX;
    for (int i = 0; i < 4; i++) {
        Timer *t = &g.timer[i];
        if (!t->enabled || (i > 0 && (t->cnt & 4))) continue;
        // Only timers that matter to the outside world need exact scheduling.
        bool matters = (t->cnt & 0x40) || i < 2;
        if (!matters) continue;
        int sh = prescale_shift[t->cnt & 3];
        s64 when = t->last_update + ((s64)(0x10000 - t->counter) << sh);
        if (when < best) best = when;
    }
    return best;
}

u16 timer_read(int i) {
    timers_sync();
    return (u16)g.timer[i].counter;
}

void timer_write_cnt(int i, u16 v) {
    timers_sync();
    Timer *t = &g.timer[i];
    bool was = t->enabled;
    t->cnt = v & 0xC7;
    t->enabled = (v & 0x80) != 0;
    if (t->enabled && !was) {
        t->counter = t->reload;
        t->last_update = g.now;
    }
}

// ---------------------------------------------------------------- DMA
static const u32 dma_src_mask[4] = {0x07FFFFFF, 0x0FFFFFFF, 0x0FFFFFFF, 0x0FFFFFFF};
static const u32 dma_dst_mask[4] = {0x07FFFFFF, 0x07FFFFFF, 0x07FFFFFF, 0x0FFFFFFF};

static void dma_transfer(int ch) {
    Dma *d = &g.dma[ch];
    u16 ctl = d->cnt_h;
    bool word = ctl & 0x400;
    int timing = (ctl >> 12) & 3;
    bool fifo = timing == 3 && (ch == 1 || ch == 2);
    u32 count = d->cnt;
    int src_mode = (ctl >> 7) & 3;
    int dst_mode = (ctl >> 5) & 3;
    if (fifo) { word = true; count = 4; dst_mode = 2; }
    int step = word ? 4 : 2;
    int sstep = src_mode == 0 || src_mode == 3 ? step : src_mode == 1 ? -step : 0;
    int dstep = dst_mode == 0 || dst_mode == 3 ? step : dst_mode == 1 ? -step : 0;

    if (ch == 3 && (d->dst >> 24) == 0x0D && g.eeprom_bits == 0) {
        if (count == 9 || count == 73) g.eeprom_bits = 6;
        else if (count == 17 || count == 81) g.eeprom_bits = 14;
    }

    for (u32 i = 0; i < count; i++) {
        if (word) bus_write32(d->dst, bus_read32(d->src));
        else bus_write16(d->dst, bus_read16(d->src));
        d->src += sstep;
        d->dst += dstep;
    }
    g.cpu.cycles += count * 2;
    g.now += count * 2;

    if (ctl & 0x4000) irq_raise(8 + ch);
    if ((ctl & 0x200) && timing != 0) {
        d->cnt = d->cnt_l ? d->cnt_l : (ch == 3 ? 0x10000 : 0x4000);
        if (dst_mode == 3 && !fifo) d->dst = d->dad & dma_dst_mask[ch];
    } else {
        d->cnt_h &= ~0x8000;
        io16_set(0xBA + ch * 12, d->cnt_h);
        d->active = false;
    }
}

static void dma_write_cnt(int ch, u16 v) {
    Dma *d = &g.dma[ch];
    bool was = d->cnt_h & 0x8000;
    d->cnt_h = v;
    if ((v & 0x8000) && !was) {
        if (ch == 1 && getenv("THPS_DMADBG")) fprintf(stderr, "restart dma1 old_src=%08X new=%08X fifo=%d vcount=%d now=%lld\n", d->src, d->sad, g.fifo[0].count, g.vcount, (long long)g.now);
        d->src = d->sad & dma_src_mask[ch];
        d->dst = d->dad & dma_dst_mask[ch];
        d->cnt = d->cnt_l ? d->cnt_l : (ch == 3 ? 0x10000 : 0x4000);
        if (!(v & 0x400)) { d->src &= ~1u; d->dst &= ~1u; } else { d->src &= ~3u; d->dst &= ~3u; }
        d->active = true;
        if (((v >> 12) & 3) == 0) dma_transfer(ch);
    } else if (!(v & 0x8000)) {
        d->active = false;
    }
}

void dma_on_event(int timing) {
    for (int ch = 0; ch < 4; ch++) {
        Dma *d = &g.dma[ch];
        if (d->active && ((d->cnt_h >> 12) & 3) == timing) dma_transfer(ch);
    }
}

void dma_fifo_request(int fifo) {
    u32 addr = fifo ? 0x040000A4 : 0x040000A0;
    for (int ch = 1; ch <= 2; ch++) {
        Dma *d = &g.dma[ch];
        if (d->active && ((d->cnt_h >> 12) & 3) == 3 && (d->dad & ~3u) == addr) {
            dma_transfer(ch);
            return;
        }
    }
}

// ---------------------------------------------------------------- EEPROM
enum { EE_IDLE, EE_CMD, EE_READ };

u16 eeprom_read(void) {
    if (g.ee_state == EE_READ) {
        int pos = g.ee_read_pos++;
        if (pos >= 67) g.ee_state = EE_IDLE;
        if (pos < 4) return 0;
        int bit = pos - 4;
        u8 byte = g.eeprom[(g.ee_addr * 8 + (bit >> 3)) & 0x1FFF];
        return (byte >> (7 - (bit & 7))) & 1;
    }
    return 1;
}

void eeprom_write(u16 v) {
    int abits = g.eeprom_bits ? g.eeprom_bits : 14;
    if (g.ee_state != EE_CMD) { g.ee_state = EE_CMD; g.ee_nbits = 0; g.ee_shift = 0; }
    g.ee_nbits++;
    int n = g.ee_nbits;
    if (n <= 2 + abits) {
        g.ee_shift = (g.ee_shift << 1) | (v & 1);
        if (n == 2 + abits) {
            int cmd = (int)(g.ee_shift >> abits) & 3;
            g.ee_addr = (int)(g.ee_shift & ((1u << abits) - 1)) & 0x3FF;
            g.ee_shift = cmd;  // keep command in low bits
        }
        return;
    }
    int cmd = (int)(g.ee_shift & 3);
    if (cmd == 3) {
        // read request: one terminating bit
        g.ee_state = EE_READ;
        g.ee_read_pos = 0;
        return;
    }
    // write: 64 data bits then a stop bit
    int bit = n - (2 + abits) - 1;
    if (bit < 64) {
        u8 *b = &g.eeprom[(g.ee_addr * 8 + (bit >> 3)) & 0x1FFF];
        int sh = 7 - (bit & 7);
        *b = (u8)((*b & ~(1 << sh)) | ((v & 1) << sh));
        g.eeprom_dirty = true;
    } else {
        g.ee_state = EE_IDLE;
    }
}

// ---------------------------------------------------------------- I/O
static u16 io_read16(u32 off) {
    switch (off) {
    case 0x004: return io16(0x004);
    case 0x006: return (u16)g.vcount;
    case 0x100: return timer_read(0);
    case 0x104: return timer_read(1);
    case 0x108: return timer_read(2);
    case 0x10C: return timer_read(3);
    case 0x130: return g.keys;
    case 0x0A0: case 0x0A2: case 0x0A4: case 0x0A6: return 0;
    }
    if (off >= 0xB0 && off < 0xE0) {
        int ch = (off - 0xB0) / 12, r = (off - 0xB0) % 12;
        if (r == 10) return g.dma[ch].cnt_h;
        return 0;
    }
    if (off < 0x400) return io16(off);
    return 0;
}

static void io_write16(u32 off, u16 v) {
    if (off >= 0x400) return;
    static int trace = -1;
    if (trace < 0) trace = getenv("THPS_IOTRACE") != NULL;
    if (trace) fprintf(stderr, "io %03X <- %04X  pc=%08X\n", off, v, g.cpu.r[15]);
    switch (off) {
    case 0x004: io16_set(0x004, (io16(0x004) & 7) | (v & 0xFFF8)); return;
    case 0x006: return;
    case 0x028: case 0x02A:
        io16_set(off, v);
        g.bgx_internal[0] = (s32)(*(u32 *)&g.io[0x28] << 4) >> 4; return;
    case 0x02C: case 0x02E:
        io16_set(off, v);
        g.bgy_internal[0] = (s32)(*(u32 *)&g.io[0x2C] << 4) >> 4; return;
    case 0x038: case 0x03A:
        io16_set(off, v);
        g.bgx_internal[1] = (s32)(*(u32 *)&g.io[0x38] << 4) >> 4; return;
    case 0x03C: case 0x03E:
        io16_set(off, v);
        g.bgy_internal[1] = (s32)(*(u32 *)&g.io[0x3C] << 4) >> 4; return;
    case 0x0A0: case 0x0A2: apu_fifo_write(0, v, 2); return;
    case 0x0A4: case 0x0A6: apu_fifo_write(1, v, 2); return;
    case 0x100: case 0x104: case 0x108: case 0x10C:
        g.timer[(off - 0x100) >> 2].reload = v; io16_set(off, v); return;
    case 0x102: case 0x106: case 0x10A: case 0x10E:
        timer_write_cnt((off - 0x102) >> 2, v); io16_set(off, v); return;
    case 0x130: return;
    case 0x202: io16_set(0x202, io16(0x202) & ~v); return;
    case 0x084:
        io16_set(off, (io16(off) & 0x0F) | (v & 0x80));
        if (!(v & 0x80)) memset(&g.io[0x60], 0, 0x24);
        return;
    }
    if (off >= 0xB0 && off < 0xE0) {
        int ch = (off - 0xB0) / 12, r = (off - 0xB0) % 12;
        Dma *d = &g.dma[ch];
        io16_set(off, v);
        switch (r) {
        case 0: d->sad = (d->sad & 0xFFFF0000) | v; break;
        case 2: d->sad = (d->sad & 0xFFFF) | ((u32)v << 16); break;
        case 4: d->dad = (d->dad & 0xFFFF0000) | v; break;
        case 6: d->dad = (d->dad & 0xFFFF) | ((u32)v << 16); break;
        case 8: d->cnt_l = v; break;
        case 10: dma_write_cnt(ch, v); break;
        }
        return;
    }
    io16_set(off, v);
    if (off >= 0x60 && off < 0x90) apu_psg_write(off);
}

static u8 io_read8(u32 off) {
    u16 v = io_read16(off & ~1u);
    return (off & 1) ? v >> 8 : v & 0xFF;
}

static void io_write8(u32 off, u8 v) {
    if (off == 0x301) { g.cpu.halted = true; return; }
    if (off == 0x202 || off == 0x203) {
        io16_set(0x202, io16(0x202) & ~((u16)v << ((off & 1) * 8)));
        return;
    }
    if (off >= 0xA0 && off < 0xA8) { apu_fifo_write(off >= 0xA4, v, 1); return; }
    u16 cur = io16(off & ~1u);
    if (off & 1) cur = (cur & 0x00FF) | ((u16)v << 8);
    else cur = (cur & 0xFF00) | v;
    io_write16(off & ~1u, cur);
}

// ---------------------------------------------------------------- bus
static inline u32 vram_off(u32 a) {
    a &= 0x1FFFF;
    if (a >= 0x18000) a -= 0x8000;
    return a;
}

static inline u32 rom_open_bus(u32 a) { return (a >> 1) & 0xFFFF; }

u8 bus_read8(u32 a) {
    switch (a >> 24) {
    case 0: return (u8)(g.bios_open_bus >> ((a & 3) * 8));
    case 2: return g.ewram[a & 0x3FFFF];
    case 3: return g.iwram[a & 0x7FFF];
    case 4: return io_read8(a & 0xFFFFFF);
    case 5: return g.pram[a & 0x3FF];
    case 6: return g.vram[vram_off(a)];
    case 7: return g.oam[a & 0x3FF];
    case 8: case 9: case 0xA: case 0xB: case 0xC: case 0xD: {
        u32 o = a & 0x1FFFFFF;
        if ((a >> 24) == 0xD && g.rom_size <= 0x1000000) return (u8)eeprom_read();
        if (o < g.rom_size) return g.rom[o];
        return (u8)(rom_open_bus(a) >> ((a & 1) * 8));
    }
    case 0xE: case 0xF: return 0xFF;
    }
    return 0;
}

u16 bus_read16(u32 a) {
    a &= ~1u;
    switch (a >> 24) {
    case 0: return (u16)(g.bios_open_bus >> ((a & 2) * 8));
    case 2: return *(u16 *)&g.ewram[a & 0x3FFFF];
    case 3: return *(u16 *)&g.iwram[a & 0x7FFF];
    case 4: return io_read16(a & 0xFFFFFF);
    case 5: return *(u16 *)&g.pram[a & 0x3FF];
    case 6: return *(u16 *)&g.vram[vram_off(a)];
    case 7: return *(u16 *)&g.oam[a & 0x3FF];
    case 8: case 9: case 0xA: case 0xB: case 0xC: case 0xD: {
        u32 o = a & 0x1FFFFFF;
        if ((a >> 24) == 0xD && g.rom_size <= 0x1000000) return eeprom_read();
        if (o < g.rom_size) return *(u16 *)&g.rom[o];
        return (u16)rom_open_bus(a);
    }
    case 0xE: case 0xF: return 0xFFFF;
    }
    return 0;
}

u32 bus_read32(u32 a) {
    a &= ~3u;
    switch (a >> 24) {
    case 0: return g.bios_open_bus;
    case 2: return *(u32 *)&g.ewram[a & 0x3FFFF];
    case 3: return *(u32 *)&g.iwram[a & 0x7FFF];
    case 4: return io_read16(a & 0xFFFFFF) | ((u32)io_read16((a & 0xFFFFFF) + 2) << 16);
    case 5: return *(u32 *)&g.pram[a & 0x3FF];
    case 6: return *(u32 *)&g.vram[vram_off(a)];
    case 7: return *(u32 *)&g.oam[a & 0x3FF];
    case 8: case 9: case 0xA: case 0xB: case 0xC: case 0xD: {
        u32 o = a & 0x1FFFFFF;
        if ((a >> 24) == 0xD && g.rom_size <= 0x1000000) return eeprom_read();
        if (o < g.rom_size) return *(u32 *)&g.rom[o];
        return rom_open_bus(a) | (rom_open_bus(a + 2) << 16);
    }
    case 0xE: case 0xF: return 0xFFFFFFFF;
    }
    return 0;
}

void bus_write8(u32 a, u8 v) {
    switch (a >> 24) {
    case 2: g.ewram[a & 0x3FFFF] = v; return;
    case 3: iwram_touch(a); g.iwram[a & 0x7FFF] = v; return;
    case 4: io_write8(a & 0xFFFFFF, v); return;
    case 5: { u32 o = a & 0x3FE; g.pram[o] = v; g.pram[o + 1] = v; return; }
    case 6: {
        u32 o = vram_off(a) & ~1u;
        u32 limit = (io16(0) & 7) >= 3 ? 0x14000 : 0x10000;
        if (o < limit) { g.vram[o] = v; g.vram[o + 1] = v; }
        return;
    }
    case 7: return;
    case 0xE: case 0xF: return;
    }
}

void bus_write16(u32 a, u16 v) {
    a &= ~1u;
    switch (a >> 24) {
    case 2: *(u16 *)&g.ewram[a & 0x3FFFF] = v; return;
    case 3: iwram_touch(a); *(u16 *)&g.iwram[a & 0x7FFF] = v; return;
    case 4: io_write16(a & 0xFFFFFF, v); return;
    case 5: *(u16 *)&g.pram[a & 0x3FF] = v; return;
    case 6: *(u16 *)&g.vram[vram_off(a)] = v; return;
    case 7: *(u16 *)&g.oam[a & 0x3FF] = v; return;
    case 0xD: if (g.rom_size <= 0x1000000) eeprom_write(v); return;
    }
}

void bus_write32(u32 a, u32 v) {
    a &= ~3u;
    switch (a >> 24) {
    case 4: {
        u32 off = a & 0xFFFFFF;
        if (off == 0xA0 || off == 0xA4) { apu_fifo_write(off == 0xA4, v, 4); return; }
        io_write16(off, (u16)v);
        io_write16(off + 2, (u16)(v >> 16));
        return;
    }
    case 2: *(u32 *)&g.ewram[a & 0x3FFFF] = v; return;
    case 3: iwram_touch(a); *(u32 *)&g.iwram[a & 0x7FFF] = v; return;
    case 5: *(u32 *)&g.pram[a & 0x3FF] = v; return;
    case 6: *(u32 *)&g.vram[vram_off(a)] = v; return;
    case 7: *(u32 *)&g.oam[a & 0x3FF] = v; return;
    case 0xD: if (g.rom_size <= 0x1000000) eeprom_write((u16)v); return;
    }
}

// ---------------------------------------------------------------- scheduler
void hw_reset(void) {
    memset(g.io, 0, sizeof g.io);
    memset(g.dma, 0, sizeof g.dma);
    memset(g.timer, 0, sizeof g.timer);
    io16_set(0x20, 0x100); io16_set(0x26, 0x100);
    io16_set(0x30, 0x100); io16_set(0x36, 0x100);
    io16_set(0x88, 0x200);
    g.keys = 0x3FF;
    g.vcount = 0;
    g.now = 0;
    g.bios_open_bus = 0xE129F000;
}

static void run_until(s64 target) {
    while (g.now < target) {
        s64 t = target;
        s64 to = timers_next_overflow();
        if (to < t) t = to;
        if (g.audio_next_sample < t) t = g.audio_next_sample;
        if (t <= g.now) t = g.now + 1;
        cpu_run(t);
        timers_sync();
        while (g.now >= g.audio_next_sample) { apu_sample(); g.audio_next_sample += AUDIO_STEP; }
    }
}

static void update_vcount_match(void) {
    u16 stat = io16(4);
    if (g.vcount == (stat >> 8)) {
        stat |= 4;
        if (stat & 0x20) irq_raise(2);
    } else stat &= ~4;
    io16_set(4, stat);
}

void hw_run_frame(void) {
    // Scanlines sit on a fixed time grid; CPU overshoot past a boundary must not stretch frames.
    if (g.line_clock == 0) g.line_clock = g.now;
    for (int line = 0; line < LINES_PER_FRAME; line++) {
        g.vcount = line;
        u16 stat = io16(4) & ~2;
        if (line == 160) {
            stat |= 1;
            io16_set(4, stat);
            if (stat & 8) irq_raise(0);
            dma_on_event(1);
            // Reload affine reference points at the start of vblank
            g.bgx_internal[0] = (s32)(*(u32 *)&g.io[0x28] << 4) >> 4;
            g.bgy_internal[0] = (s32)(*(u32 *)&g.io[0x2C] << 4) >> 4;
            g.bgx_internal[1] = (s32)(*(u32 *)&g.io[0x38] << 4) >> 4;
            g.bgy_internal[1] = (s32)(*(u32 *)&g.io[0x3C] << 4) >> 4;
        } else if (line == 227) {
            stat &= ~1;
        }
        io16_set(4, stat);
        update_vcount_match();

        s64 line_start = g.line_clock;
        g.line_clock += CYCLES_PER_LINE;
        run_until(line_start + HDRAW_CYCLES);

        if (line < 160) ppu_render_line(line);
        stat = io16(4) | 2;
        io16_set(4, stat);
        if (stat & 0x10) irq_raise(1);
        if (line < 160) dma_on_event(2);

        run_until(line_start + CYCLES_PER_LINE);
    }
    g.frame_ready = true;
}
