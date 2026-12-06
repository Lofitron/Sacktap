// Core GBA machine state shared by the runtime, interpreter and recompiled code.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

#define CYCLES_PER_LINE 1232
#define HDRAW_CYCLES 960
#define LINES_PER_FRAME 228
#define CPU_HZ 16777216
// Audio is mixed at 65536 Hz (one sample per 256 cycles), filtered, then halved to 32768 Hz.
#define AUDIO_STEP 256
#define AUDIO_RATE (CPU_HZ / AUDIO_STEP)
#define AUDIO_OUT_RATE (AUDIO_RATE / 2)

enum { MODE_USR = 0x10, MODE_FIQ = 0x11, MODE_IRQ = 0x12, MODE_SVC = 0x13,
       MODE_ABT = 0x17, MODE_UND = 0x1B, MODE_SYS = 0x1F };

// Magic BIOS address the HLE IRQ stub returns to.
#define BIOS_IRQ_RETURN 0x00000138u

typedef struct Cpu {
    u32 r[16];
    // Flags are kept unpacked for speed; cpsr holds mode, T and I/F bits only.
    u32 n, z, c, v;
    u32 cpsr;           // control bits (mode, T, I, F); flags live above
    u32 spsr;
    // Banked registers: index 0 = usr/sys, 1 = fiq, 2 = irq, 3 = svc, 4 = abt, 5 = und
    u32 bank_r13[6], bank_r14[6], bank_spsr[6];
    u32 fiq_r8_12[5], usr_r8_12[5];
    bool halted;
    u32 intrwait_mask;  // non-zero while inside HLE IntrWait
    s64 cycles;         // cycles consumed in the current slice
} Cpu;

typedef struct Dma {
    u32 src, dst, cnt;      // latched internal values
    u32 sad, dad;           // register values
    u16 cnt_l, cnt_h;
    bool active;
} Dma;

typedef struct Timer {
    u16 reload;
    u16 cnt;
    u32 counter;        // 16-bit value
    s64 last_update;    // cycle timestamp when counter was last synced
    bool enabled;
} Timer;

typedef struct Fifo {
    s8 buf[32];
    int rd, wr, count;
    s8 latch;
    s64 acc;          // latch integrated over time since the last output sample
    s64 last_change;
} Fifo;

typedef struct Gba {
    Cpu cpu;
    u8 *rom;
    u32 rom_size;
    u8 ewram[0x40000];
    u8 iwram[0x8000];
    u8 io[0x400];
    u8 pram[0x400];
    u8 vram[0x18000];
    u8 oam[0x400];
    u8 eeprom[0x2000];
    int eeprom_bits;        // 6 or 14, auto-detected
    // EEPROM serial state
    u64 ee_shift; int ee_nbits; int ee_state; int ee_addr; int ee_read_pos;
    bool eeprom_dirty;

    Dma dma[4];
    Timer timer[4];
    Fifo fifo[2];

    s64 now;                // global cycle counter
    s64 line_clock;         // absolute start time of the next scanline
    s64 next_event;
    int vcount;
    bool in_hblank;
    s32 bgx_internal[2], bgy_internal[2];

    u32 framebuffer[240 * 160];
    bool frame_ready;
    u16 keys;               // active-low KEYINPUT

    // Audio
    s16 *audio_buf; int audio_len, audio_cap;
    s64 audio_next_sample;
    s16 ds_out[2];
    // PSG state
    struct { u32 phase; u32 freq_timer; int vol; int env_timer; int len; bool on; u16 lfsr; int sweep_timer; } psg[4];

    u32 bios_open_bus;
    u64 instr_count;
} Gba;

extern Gba g;

// Memory bus
u8  bus_read8(u32 addr);
u16 bus_read16(u32 addr);
u32 bus_read32(u32 addr);
void bus_write8(u32 addr, u8 v);
void bus_write16(u32 addr, u16 v);
void bus_write32(u32 addr, u32 v);

// Writes to IWRAM pages that hold recompiled code bump this generation so the
// dispatcher re-verifies those blocks before running them again.
extern u8 g_iwram_code_page[1024];
extern u32 g_iwram_code_gen;
static inline void iwram_touch(u32 a) { if (g_iwram_code_page[(a & 0x7FFF) >> 5]) g_iwram_code_gen++; }

// Fast inline paths for the common regions (used by recompiled code).
static inline u32 mem_read32(u32 a) {
    a &= ~3u;
    switch (a >> 24) {
    case 2: return *(u32 *)&g.ewram[a & 0x3FFFF];
    case 3: return *(u32 *)&g.iwram[a & 0x7FFF];
    case 8: case 9: { u32 o = a & 0x1FFFFFF; if (o < g.rom_size) return *(u32 *)&g.rom[o]; break; }
    }
    return bus_read32(a);
}
static inline u32 mem_read16(u32 a) {
    a &= ~1u;
    switch (a >> 24) {
    case 2: return *(u16 *)&g.ewram[a & 0x3FFFF];
    case 3: return *(u16 *)&g.iwram[a & 0x7FFF];
    case 8: case 9: { u32 o = a & 0x1FFFFFF; if (o < g.rom_size) return *(u16 *)&g.rom[o]; break; }
    }
    return bus_read16(a);
}
static inline u32 mem_read8(u32 a) {
    switch (a >> 24) {
    case 2: return g.ewram[a & 0x3FFFF];
    case 3: return g.iwram[a & 0x7FFF];
    case 8: case 9: { u32 o = a & 0x1FFFFFF; if (o < g.rom_size) return g.rom[o]; break; }
    }
    return bus_read8(a);
}
static inline void mem_write32(u32 a, u32 v) {
    a &= ~3u;
    switch (a >> 24) {
    case 2: *(u32 *)&g.ewram[a & 0x3FFFF] = v; return;
    case 3: iwram_touch(a); *(u32 *)&g.iwram[a & 0x7FFF] = v; return;
    }
    bus_write32(a, v);
}
static inline void mem_write16(u32 a, u32 v) {
    a &= ~1u;
    switch (a >> 24) {
    case 2: *(u16 *)&g.ewram[a & 0x3FFFF] = (u16)v; return;
    case 3: iwram_touch(a); *(u16 *)&g.iwram[a & 0x7FFF] = (u16)v; return;
    }
    bus_write16(a, (u16)v);
}
static inline void mem_write8(u32 a, u32 v) {
    switch (a >> 24) {
    case 2: g.ewram[a & 0x3FFFF] = (u8)v; return;
    case 3: iwram_touch(a); g.iwram[a & 0x7FFF] = (u8)v; return;
    }
    bus_write8(a, (u8)v);
}

static inline u16 io16(u32 off) { return *(u16 *)&g.io[off]; }
static inline void io16_set(u32 off, u16 v) { *(u16 *)&g.io[off] = v; }

// CPU helpers
u32 cpu_get_cpsr(void);
void cpu_set_cpsr(u32 v);
void cpu_switch_mode(u32 newmode);
void cpu_reset(void);
void cpu_check_irq(void);
void cpu_run(s64 until);        // runs CPU (recompiled or interpreted) up to cycle `until`
int interp_step(void);          // executes one instruction, returns cycles

// Hardware
void hw_reset(void);
void hw_run_frame(void);
void irq_raise(int bit);
void dma_on_event(int timing);  // 1 = vblank, 2 = hblank
void dma_fifo_request(int fifo);
void timers_sync(void);
s64 timers_next_overflow(void);
u16 timer_read(int i);
void timer_write_cnt(int i, u16 v);
void ppu_render_line(int line);
void apu_on_timer_overflow(int t);
void apu_sample(void);
void apu_fifo_write(int f, u32 v, int bytes);
void apu_psg_write(u32 off);
void bios_swi(u32 num);
void bios_irq_entry(void);
void bios_irq_return(void);
void intrwait_check(void);

// EEPROM
u16 eeprom_read(void);
void eeprom_write(u16 v);

// Recompiled-code dispatcher hooks
typedef void (*block_fn)(void);
block_fn recomp_lookup(u32 pc);
extern bool g_use_recomp;
extern s64 g_slice_end;
int arm_block_transfer(u32 op, u32 pc);
extern bool g_trace_misses;
void recomp_note_miss(u32 pc);
