// Empty fallback tables, overridden by generated/recomp_table.c. Kept in their own file so
// the compiler cannot fold the weak definitions into the lookup code.
#include "gba.h"
typedef struct { u32 addr; block_fn fn; u32 ram_region; } RecompEntry;
typedef struct { u32 lo, hi; } RecompRamRun;
typedef struct { u32 first_run, run_count; u64 hash; } RecompRamRegion;
__attribute__((weak)) const RecompEntry recomp_entries[] = {{0, 0, 0}};
__attribute__((weak)) const u32 recomp_entry_count = 0;
__attribute__((weak)) const RecompRamRun recomp_ram_runs[] = {{0, 0}};
__attribute__((weak)) const RecompRamRegion recomp_ram_regions[] = {{0, 0, 0}};
__attribute__((weak)) const u32 recomp_ram_region_count = 0;
