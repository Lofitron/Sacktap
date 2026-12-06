// Settings file and save states.
#include "ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libgen.h>

Config cfg = {
    .scale = 3, .fullscreen = 0, .smooth = 0, .integer_scale = 1, .show_fps = 0,
    .volume = 80, .mute = 0, .audio_filter = 1, .swap_ab = 0, .ff_speed = 4, .deadzone = 35, .state_slot = 1, .stick_dpad = 1,
};

const char *data_path(const char *name) {
    static char buf[8][4096];
    static int next;
    char *out = buf[next++ & 7];
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) { snprintf(out, 4096, "%s", name); return out; }
    exe[n] = 0;
    char *dir = dirname(exe);        // .../build
    snprintf(out, 4096, "%s/../%s", dir, name);
    return out;
}

static struct { const char *key; int *val; int lo, hi; } keys[] = {
    {"scale", &cfg.scale, 1, 6}, {"fullscreen", &cfg.fullscreen, 0, 1}, {"smooth", &cfg.smooth, 0, 1},
    {"integer_scale", &cfg.integer_scale, 0, 1}, {"show_fps", &cfg.show_fps, 0, 1},
    {"volume", &cfg.volume, 0, 100}, {"mute", &cfg.mute, 0, 1}, {"audio_filter", &cfg.audio_filter, 0, 1}, {"swap_ab", &cfg.swap_ab, 0, 1},
    {"ff_speed", &cfg.ff_speed, 0, 8}, {"deadzone", &cfg.deadzone, 5, 90}, {"state_slot", &cfg.state_slot, 1, 5}, {"stick_dpad", &cfg.stick_dpad, 0, 1},
};

static const char *bind_key_names[ACT_COUNT] = {"a", "b", "select", "start", "right", "left", "up", "down", "r", "l", "turbo"};

void config_load(void) {
    binds_default(0);
    binds_default(1);
    FILE *f = fopen(data_path("thps4.cfg"), "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *val = eq + 1;
        val[strcspn(val, "\r\n")] = 0;
        if (!strncmp(line, "key_", 4) || !strncmp(line, "pad_", 4)) {
            for (int a = 0; a < ACT_COUNT; a++)
                if (!strcmp(line + 4, bind_key_names[a])) bind_parse(line[0] == 'k' ? cfg.keymap[a] : cfg.padmap[a], val);
            continue;
        }
        if (!strcmp(line, "cheat")) {
            for (int i = 0; i < cheat_count; i++) if (!strcmp(cheats[i].name, val)) cheats[i].enabled = true;
            continue;
        }
        for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++) {
            if (strcmp(line, keys[k].key)) continue;
            int v = atoi(val);
            if (v < keys[k].lo) v = keys[k].lo;
            if (v > keys[k].hi) v = keys[k].hi;
            *keys[k].val = v;
        }
    }
    fclose(f);
}

void config_save(void) {
    FILE *f = fopen(data_path("thps4.cfg"), "w");
    if (!f) return;
    for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++) fprintf(f, "%s=%d\n", keys[k].key, *keys[k].val);
    char b[64];
    for (int a = 0; a < ACT_COUNT; a++) {
        bind_format(b, sizeof b, cfg.keymap[a]); fprintf(f, "key_%s=%s\n", bind_key_names[a], b);
        bind_format(b, sizeof b, cfg.padmap[a]); fprintf(f, "pad_%s=%s\n", bind_key_names[a], b);
    }
    for (int i = 0; i < cheat_count; i++) if (cheats[i].enabled) fprintf(f, "cheat=%s\n", cheats[i].name);
    fclose(f);
}

// ---------------------------------------------------------------- save states
#define STATE_MAGIC 0x34534854u   // "THS4"
#define STATE_VERSION 1

static void state_path(char *out, size_t n, const char *rom_path, int slot) {
    snprintf(out, n, "%s", rom_path);
    char *dot = strrchr(out, '.');
    if (dot) *dot = 0;
    size_t len = strlen(out);
    snprintf(out + len, n - len, ".ss%d", slot);
}

bool state_exists(const char *rom_path, int slot) {
    char p[4200];
    state_path(p, sizeof p, rom_path, slot);
    return access(p, R_OK) == 0;
}

bool state_save(const char *rom_path, int slot) {
    char p[4200];
    state_path(p, sizeof p, rom_path, slot);
    FILE *f = fopen(p, "wb");
    if (!f) return false;
    u32 hdr[3] = {STATE_MAGIC, STATE_VERSION, (u32)sizeof(Gba)};
    Gba copy = g;
    copy.rom = NULL;
    copy.audio_buf = NULL;
    copy.audio_len = copy.audio_cap = 0;
    bool ok = fwrite(hdr, sizeof hdr, 1, f) == 1 && fwrite(&copy, sizeof copy, 1, f) == 1;
    fclose(f);
    return ok;
}

bool state_load(const char *rom_path, int slot) {
    char p[4200];
    state_path(p, sizeof p, rom_path, slot);
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    u32 hdr[3];
    static Gba tmp;
    bool ok = fread(hdr, sizeof hdr, 1, f) == 1 && hdr[0] == STATE_MAGIC && hdr[1] == STATE_VERSION &&
              hdr[2] == sizeof(Gba) && fread(&tmp, sizeof tmp, 1, f) == 1;
    fclose(f);
    if (!ok) return false;
    u8 *rom = g.rom; u32 rom_size = g.rom_size;
    s16 *ab = g.audio_buf; int cap = g.audio_cap;
    u8 eeprom[sizeof g.eeprom]; int ebits = g.eeprom_bits;
    memcpy(eeprom, g.eeprom, sizeof eeprom);   // the save file belongs to the player, not the state
    g = tmp;
    g.rom = rom; g.rom_size = rom_size;
    g.audio_buf = ab; g.audio_cap = cap; g.audio_len = 0;
    memcpy(g.eeprom, eeprom, sizeof eeprom); g.eeprom_bits = ebits;
    g_iwram_code_gen++;   // RAM code may differ: re-verify recompiled RAM blocks
    return true;
}
