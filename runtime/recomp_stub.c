// Dispatcher lookup for recompiled blocks, RAM-code verification and miss tracing.
// generated/recomp_table.c provides the tables; recomp_empty.c supplies empty ones otherwise.
#include "gba.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { u32 addr; block_fn fn; u32 ram_region; } RecompEntry;
typedef struct { u32 lo, hi; } RecompRamRun;
typedef struct { u32 first_run, run_count; u64 hash; } RecompRamRegion;

extern const RecompEntry recomp_entries[];
extern const u32 recomp_entry_count;
extern const RecompRamRun recomp_ram_runs[];
extern const RecompRamRegion recomp_ram_regions[];
extern const u32 recomp_ram_region_count;

u8 g_iwram_code_page[1024];
u32 g_iwram_code_gen = 1;

#define HASH_BITS 20
#define HASH_MASK ((1u << HASH_BITS) - 1)
static const RecompEntry **table;
static u32 *ram_checked_gen;
static u8 *ram_valid;
u64 g_ram_verify_count;

static void build(void) {
    table = calloc(1u << HASH_BITS, sizeof *table);
    for (u32 i = 0; i < recomp_entry_count; i++) {
        u32 a = recomp_entries[i].addr;
        u32 h = (a * 2654435761u) >> (32 - HASH_BITS);
        while (table[h]) h = (h + 1) & HASH_MASK;
        table[h] = &recomp_entries[i];
    }
    ram_checked_gen = calloc(recomp_ram_region_count + 1, sizeof *ram_checked_gen);
    ram_valid = calloc(recomp_ram_region_count + 1, 1);
    for (u32 i = 0; i < recomp_ram_region_count; i++) {
        const RecompRamRegion *r = &recomp_ram_regions[i];
        for (u32 k = 0; k < r->run_count; k++) {
            const RecompRamRun *run = &recomp_ram_runs[r->first_run + k];
            if ((run->lo >> 24) != 3) continue;
            for (u32 a = run->lo & ~31u; a < run->hi; a += 32) g_iwram_code_page[(a & 0x7FFF) >> 5] = 1;
        }
    }
}

static u64 fnv64(u64 h, const u8 *p, u32 n) {
    for (u32 i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001B3ull; }
    return h;
}

static bool ram_region_ok(u32 idx) {
    if (ram_checked_gen[idx] == g_iwram_code_gen) return ram_valid[idx];
    const RecompRamRegion *r = &recomp_ram_regions[idx];
    u64 h = 0xCBF29CE484222325ull;
    for (u32 k = 0; k < r->run_count; k++) {
        const RecompRamRun *run = &recomp_ram_runs[r->first_run + k];
        const u8 *mem = (run->lo >> 24) == 3 ? &g.iwram[run->lo & 0x7FFF] : &g.ewram[run->lo & 0x3FFFF];
        h = fnv64(h, mem, run->hi - run->lo);
    }
    ram_valid[idx] = h == r->hash;
    ram_checked_gen[idx] = g_iwram_code_gen;
    g_ram_verify_count++;
    return ram_valid[idx];
}

block_fn recomp_lookup(u32 pc) {
    u32 region = pc >> 24;
    if (region != 3 && region != 8 && region != 9) return NULL;
    if (!table) build();
    u32 h = (pc * 2654435761u) >> (32 - HASH_BITS);
    while (table[h]) {
        const RecompEntry *e = table[h];
        if (e->addr == pc) {
            if (e->ram_region != 0xFFFFFFFFu && !ram_region_ok(e->ram_region)) return NULL;
            return e->fn;
        }
        h = (h + 1) & HASH_MASK;
    }
    return NULL;
}

static FILE *miss_log;
static u8 *seen;
void recomp_note_miss(u32 pc) {
    u32 region = pc >> 24;
    if (region != 2 && region != 3 && region != 8 && region != 9) return;
    if (!seen) { seen = calloc(1, (4u << 25) / 16 + 1); miss_log = fopen("recomp_misses.txt", "a"); }
    u32 id = region == 2 ? 0 : region == 3 ? 1 : region == 8 ? 2 : 3;
    u32 idx = ((id << 25) | (pc & 0x1FFFFFF)) >> 1;
    if (seen[idx >> 3] & (1 << (idx & 7))) return;
    seen[idx >> 3] |= 1 << (idx & 7);
    if (miss_log) { fprintf(miss_log, "%08X\n", pc); fflush(miss_log); }
}
