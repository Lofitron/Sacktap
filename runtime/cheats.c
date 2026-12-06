// Cheat engine: CodeBreaker codes and raw memory writes, applied once per frame.
#include "ui.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Cheat cheats[MAX_CHEATS];
int cheat_count;

static bool is_hex(const char *s, int n) {
    for (int i = 0; i < n; i++) if (!isxdigit((unsigned char)s[i])) return false;
    return true;
}

static void trim(char *s) {
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    size_t i = 0;
    while (s[i] && isspace((unsigned char)s[i])) i++;
    if (i) memmove(s, s + i, strlen(s + i) + 1);
}

void cheats_load(const char *path) {
    cheat_count = 0;
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "[cheats] no cheat file at %s\n", path); return; }
    char line[256];
    Cheat *cur = NULL;
    while (fgets(line, sizeof line, f)) {
        trim(line);
        if (!line[0] || line[0] == '#') continue;
        if (line[0] == '[') {
            if (cheat_count >= MAX_CHEATS) break;
            cur = &cheats[cheat_count++];
            memset(cur, 0, sizeof *cur);
            char *end = strchr(line, ']');
            if (end) *end = 0;
            snprintf(cur->name, sizeof cur->name, "%.63s", line + 1);
            cur->supported = true;
            continue;
        }
        if (!cur || cur->lines >= MAX_CHEAT_LINES) continue;
        int i = cur->lines;
        char *colon = strchr(line, ':');
        if (colon && colon - line == 8 && is_hex(line, 8)) {
            int digits = (int)strlen(colon + 1);
            if ((digits == 2 || digits == 4 || digits == 8) && is_hex(colon + 1, digits)) {
                cur->addr[i] = (u32)strtoul(line, NULL, 16);
                cur->val[i] = (u32)strtoul(colon + 1, NULL, 16);
                cur->kind[i] = (u8)(digits / 2);
                cur->lines++;
                continue;
            }
        }
        if (strlen(line) == 13 && line[8] == ' ' && is_hex(line, 8) && is_hex(line + 9, 4)) {
            cur->addr[i] = (u32)strtoul(line, NULL, 16);
            cur->val[i] = (u32)strtoul(line + 9, NULL, 16);
            cur->kind[i] = 0;
            if ((cur->addr[i] >> 28) == 9) cur->supported = false;   // encrypted CodeBreaker
            cur->lines++;
            continue;
        }
        fprintf(stderr, "[cheats] %s: unrecognised code line \"%s\"\n", cur->name, line);
        cur->supported = false;
    }
    fclose(f);
}

int cheats_enabled_count(void) {
    int n = 0;
    for (int i = 0; i < cheat_count; i++) n += cheats[i].enabled;
    return n;
}

static u16 r16(u32 a) { return bus_read16(a); }
static void w16(u32 a, u16 v) { bus_write16(a, v); }

static void apply_one(const Cheat *c) {
    u16 keys_pressed = ~g.keys & 0x3FF;
    for (int i = 0; i < c->lines; i++) {
        u32 a = c->addr[i], v = c->val[i];
        if (c->kind[i] == 1) { bus_write8(a, (u8)v); continue; }
        if (c->kind[i] == 2) { bus_write16(a, (u16)v); continue; }
        if (c->kind[i] == 4) { bus_write32(a, v); continue; }
        u32 addr = a & 0x0FFFFFFF;
        bool skip_next = false;
        switch (a >> 28) {
        case 0x0: case 0x1: break;                                  // master / ID codes
        case 0x2: w16(addr, r16(addr) | (u16)v); break;
        case 0x3: bus_write8(addr, (u8)v); break;
        case 0x4: {                                                  // slide: next line = vinc:count addr-inc
            if (i + 1 >= c->lines) break;
            u32 vinc = c->addr[i + 1] >> 16, count = c->addr[i + 1] & 0xFFFF, ainc = c->val[i + 1];
            for (u32 k = 0; k < count; k++) w16(addr + k * ainc, (u16)(v + k * vinc));
            i++;
            break;
        }
        case 0x5: {                                                  // super: copy v bytes from following lines
            u32 n = v, done = 0;
            while (done < n && i + 1 < c->lines) {
                i++;
                u8 b[6] = {(u8)(c->addr[i] >> 24), (u8)(c->addr[i] >> 16), (u8)(c->addr[i] >> 8), (u8)c->addr[i],
                           (u8)(c->val[i] >> 8), (u8)c->val[i]};
                for (int k = 0; k < 6 && done < n; k++) bus_write8(addr + done++, b[k]);
            }
            break;
        }
        case 0x6: w16(addr, r16(addr) & (u16)v); break;
        case 0x7: skip_next = r16(addr) != v; break;
        case 0x8: w16(addr, (u16)v); break;
        case 0xA: skip_next = r16(addr) == v; break;
        case 0xB: skip_next = !(r16(addr) > v); break;
        case 0xC: skip_next = !(r16(addr) < v); break;
        case 0xD: skip_next = (keys_pressed & v) != v; break;
        case 0xE: skip_next = (r16(addr) & v) == 0; break;
        default: break;
        }
        if (skip_next) i++;
    }
}

void cheats_apply(void) {
    for (int i = 0; i < cheat_count; i++)
        if (cheats[i].enabled && cheats[i].supported) apply_one(&cheats[i]);
}
