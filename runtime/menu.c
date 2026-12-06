// Pause menu drawn over the (dimmed) game picture: states, cheats, video, audio, controls.
#include "ui.h"
#include <SDL2/SDL.h>
#include <stdio.h>
#include <string.h>

bool menu_open;

typedef enum { SCR_MAIN, SCR_CHEATS, SCR_VIDEO, SCR_AUDIO, SCR_CONTROLS, SCR_KEYS, SCR_PADS, SCR_COUNT } Screen;

typedef struct { char text[48]; char value[24]; int id; bool info; } Item;

enum {
    ID_RESUME = 1, ID_SAVE, ID_LOAD, ID_CHEATS, ID_VIDEO, ID_AUDIO, ID_CONTROLS, ID_FF, ID_RESET, ID_QUIT,
    ID_SCALE, ID_FULLSCREEN, ID_SMOOTH, ID_INTEGER, ID_FPS,
    ID_VOLUME, ID_MUTE, ID_AFILTER,
    ID_SWAP, ID_DEADZONE, ID_REMAP_KEYS, ID_REMAP_PADS, ID_STICKDPAD, ID_BINDS_RESET,
    ID_CHEATS_OFF, ID_CHEAT0 = 1000, ID_BIND0 = 2000,
};

static Screen screen;
static int cursor[SCR_COUNT], scroll[SCR_COUNT];
Capture capture;
static char toast[64];
static int toast_frames;
extern const char *g_rom_path;

static const char *onoff(int v) { return v ? "ON" : "OFF"; }

static int build(Item *it) {
    int n = 0;
    #define ADD(id_, txt, ...) do { memset(&it[n], 0, sizeof it[n]); it[n].id = id_; \
        snprintf(it[n].text, sizeof it[n].text, "%s", txt); snprintf(it[n].value, sizeof it[n].value, __VA_ARGS__); n++; } while (0)
    #define INFO(txt) do { memset(&it[n], 0, sizeof it[n]); it[n].info = true; \
        snprintf(it[n].text, sizeof it[n].text, "%s", txt); n++; } while (0)
    switch (screen) {
    case SCR_MAIN:
        ADD(ID_RESUME, "Resume", "%s", "");
        ADD(ID_SAVE, "Save State", "< Slot %d >", cfg.state_slot);
        ADD(ID_LOAD, "Load State", "< Slot %d%s >", cfg.state_slot, state_exists(g_rom_path, cfg.state_slot) ? "" : " -");
        ADD(ID_CHEATS, "Cheats", "%d on  >", cheats_enabled_count());
        ADD(ID_VIDEO, "Video", "%s", ">");
        ADD(ID_AUDIO, "Audio", "%s", ">");
        ADD(ID_CONTROLS, "Controls", "%s", ">");
        if (cfg.ff_speed) ADD(ID_FF, "Fast-Forward Speed", "< %dx >", cfg.ff_speed);
        else ADD(ID_FF, "Fast-Forward Speed", "%s", "< MAX >");
        ADD(ID_RESET, "Reset Game", "%s", "");
        ADD(ID_QUIT, "Quit", "%s", "");
        break;
    case SCR_CHEATS:
        ADD(ID_CHEATS_OFF, "Turn All Off", "%s", "");
        for (int i = 0; i < cheat_count && n < 200; i++) {
            char name[34];
            snprintf(name, sizeof name, "%.27s", cheats[i].name);
            ADD(ID_CHEAT0 + i, name, "%s", !cheats[i].supported ? "N/A" : onoff(cheats[i].enabled));
        }
        if (!cheat_count) INFO("No cheats found in cheats/thps4.cht");
        break;
    case SCR_VIDEO:
        ADD(ID_SCALE, "Window Size", "< %dx >", cfg.scale);
        ADD(ID_FULLSCREEN, "Fullscreen", "%s", onoff(cfg.fullscreen));
        ADD(ID_SMOOTH, "Filter", "%s", cfg.smooth ? "SMOOTH" : "SHARP");
        ADD(ID_INTEGER, "Integer Scaling", "%s", onoff(cfg.integer_scale));
        ADD(ID_FPS, "Show FPS", "%s", onoff(cfg.show_fps));
        break;
    case SCR_AUDIO:
        ADD(ID_VOLUME, "Volume", "< %d%% >", cfg.volume);
        ADD(ID_MUTE, "Mute", "%s", onoff(cfg.mute));
        ADD(ID_AFILTER, "Static Filter", "%s", onoff(cfg.audio_filter));
        break;
    case SCR_CONTROLS:
        ADD(ID_REMAP_KEYS, "Remap Keyboard", "%s", ">");
        ADD(ID_REMAP_PADS, "Remap Controller", "%s", ">");
        ADD(ID_STICKDPAD, "Left Stick As D-Pad", "%s", onoff(cfg.stick_dpad));
        ADD(ID_DEADZONE, "Stick Deadzone", "< %d%% >", cfg.deadzone);
        INFO("");
        INFO("ESC / GUIDE / BACK+START: MENU");
        INFO("F5 / F8: SAVE / LOAD STATE");
        INFO("F11: FULLSCREEN");
        break;
    case SCR_KEYS:
    case SCR_PADS: {
        Bind (*map)[2] = screen == SCR_KEYS ? cfg.keymap : cfg.padmap;
        for (int a = 0; a < ACT_COUNT; a++)
            for (int sl = 0; sl < 2; sl++) {
                char label[32];
                snprintf(label, sizeof label, sl ? "  %s (alt)" : "%s", action_name(a));
                ADD(ID_BIND0 + a * 2 + sl, label, "%.20s", bind_name(map[a][sl]));
            }
        ADD(ID_BINDS_RESET, "Reset To Defaults", "%s", "");
        break;
    }
    default: break;
    }
    return n;
    #undef ADD
    #undef INFO
}

static const char *title(void) {
    switch (screen) {
    case SCR_MAIN: return "PAUSED";
    case SCR_CHEATS: return "CHEATS";
    case SCR_VIDEO: return "VIDEO";
    case SCR_AUDIO: return "AUDIO";
    case SCR_CONTROLS: return "CONTROLS";
    case SCR_KEYS: return "REMAP KEYBOARD";
    case SCR_PADS: return "REMAP CONTROLLER";
    default: break;
    }
    return "";
}

void menu_toast(const char *msg) {
    snprintf(toast, sizeof toast, "%s", msg);
    toast_frames = 120;
}

void capture_finish(Bind b) {
    if (!capture.active) return;
    int taken = bind_assign(capture.device, capture.act, capture.slot, b);
    char m[64];
    if (b.type == BIND_NONE) snprintf(m, sizeof m, "%s cleared", action_name(capture.act));
    else if (taken >= 0) snprintf(m, sizeof m, "Moved from %s", action_name(taken));
    else snprintf(m, sizeof m, "%s = %.24s", action_name(capture.act), bind_name(b));
    menu_toast(m);
    capture.active = false;
    config_save();
}

void capture_cancel(void) { capture.active = false; }

void menu_show(void) {
    menu_open = true;
    screen = SCR_MAIN;
    cursor[SCR_MAIN] = 0;
}

static void clamp_cursor(Item *it, int n) {
    int *c = &cursor[screen];
    if (*c >= n) *c = n - 1;
    if (*c < 0) *c = 0;
    // skip info rows
    int guard = 0;
    while (it[*c].info && guard++ < n) *c = (*c + 1) % n;
}

MenuAction menu_input(Nav nav) {
    Item it[220];
    int n = build(it);
    if (!n) return MENU_ACT_NONE;
    clamp_cursor(it, n);
    int *c = &cursor[screen];
    Item *cur = &it[*c];
    int dir = nav == NAV_LEFT ? -1 : nav == NAV_RIGHT ? 1 : 0;

    switch (nav) {
    case NAV_UP:
    case NAV_DOWN: {
        int step = nav == NAV_UP ? -1 : 1;
        for (int k = 0; k < n; k++) {
            *c = (*c + step + n) % n;
            if (!it[*c].info) break;
        }
        return MENU_ACT_NONE;
    }
    case NAV_BACK:
    case NAV_MENU:
        if (screen == SCR_MAIN) { menu_open = false; config_save(); return MENU_ACT_RESUME; }
        screen = (screen == SCR_KEYS || screen == SCR_PADS) ? SCR_CONTROLS : SCR_MAIN;
        config_save();
        return MENU_ACT_NONE;
    default: break;
    }
    bool ok = nav == NAV_OK;
    if (!ok && !dir) return MENU_ACT_NONE;

    #define CYCLE(var, lo, hi, step) do { int v_ = (var) + (dir ? dir : 1) * (step); \
        if (v_ > (hi)) { v_ = (lo); } \
        if (v_ < (lo)) { v_ = (hi); } \
        (var) = v_; } while (0)
    switch (cur->id) {
    case ID_RESUME: if (ok) { menu_open = false; config_save(); return MENU_ACT_RESUME; } break;
    case ID_SAVE:
        if (dir) { CYCLE(cfg.state_slot, 1, 5, 1); break; }
        menu_open = false; config_save(); return MENU_ACT_SAVE_STATE;
    case ID_LOAD:
        if (dir) { CYCLE(cfg.state_slot, 1, 5, 1); break; }
        if (!state_exists(g_rom_path, cfg.state_slot)) { menu_toast("That slot is empty"); break; }
        menu_open = false; config_save(); return MENU_ACT_LOAD_STATE;
    case ID_CHEATS: if (ok) { screen = SCR_CHEATS; } break;
    case ID_VIDEO: if (ok) { screen = SCR_VIDEO; } break;
    case ID_AUDIO: if (ok) { screen = SCR_AUDIO; } break;
    case ID_CONTROLS: if (ok) { screen = SCR_CONTROLS; } break;
    case ID_FF: {
        static const int speeds[] = {2, 3, 4, 6, 8, 0};
        int idx = 0;
        for (int i = 0; i < 6; i++) if (speeds[i] == cfg.ff_speed) idx = i;
        idx = (idx + (dir < 0 ? 5 : 1)) % 6;
        cfg.ff_speed = speeds[idx];
        break;
    }
    case ID_RESET: if (ok) { menu_open = false; return MENU_ACT_RESET; } break;
    case ID_QUIT: if (ok) { config_save(); return MENU_ACT_QUIT; } break;
    case ID_SCALE: CYCLE(cfg.scale, 1, 6, 1); return MENU_ACT_VIDEO_CHANGED;
    case ID_FULLSCREEN: cfg.fullscreen ^= 1; return MENU_ACT_VIDEO_CHANGED;
    case ID_SMOOTH: cfg.smooth ^= 1; return MENU_ACT_VIDEO_CHANGED;
    case ID_INTEGER: cfg.integer_scale ^= 1; return MENU_ACT_VIDEO_CHANGED;
    case ID_FPS: cfg.show_fps ^= 1; break;
    case ID_VOLUME: CYCLE(cfg.volume, 0, 100, 10); return MENU_ACT_AUDIO_CHANGED;
    case ID_MUTE: cfg.mute ^= 1; return MENU_ACT_AUDIO_CHANGED;
    case ID_AFILTER: cfg.audio_filter ^= 1; break;
    case ID_SWAP: cfg.swap_ab ^= 1; break;
    case ID_REMAP_KEYS: if (ok) screen = SCR_KEYS; break;
    case ID_REMAP_PADS: if (ok) screen = SCR_PADS; break;
    case ID_STICKDPAD: cfg.stick_dpad ^= 1; break;
    case ID_BINDS_RESET:
        if (ok) { binds_default(screen == SCR_KEYS ? 0 : 1); menu_toast("Defaults restored"); }
        break;
    case ID_DEADZONE: CYCLE(cfg.deadzone, 10, 80, 5); break;
    case ID_CHEATS_OFF:
        if (ok) { for (int i = 0; i < cheat_count; i++) cheats[i].enabled = false; menu_toast("All cheats off"); }
        break;
    default:
        if (cur->id >= ID_BIND0 && cur->id < ID_BIND0 + ACT_COUNT * 2) {
            if (!ok) break;
            int k = cur->id - ID_BIND0;
            capture = (Capture){true, screen == SCR_KEYS ? 0 : 1, k / 2, k % 2, SDL_GetTicks()};
            break;
        }
        if (cur->id >= ID_CHEAT0 && cur->id < ID_CHEAT0 + cheat_count) {
            Cheat *ch = &cheats[cur->id - ID_CHEAT0];
            if (!ch->supported) { menu_toast("Unsupported code format"); break; }
            ch->enabled = !ch->enabled;
        }
        break;
    }
    #undef CYCLE
    return MENU_ACT_NONE;
}

#define COL_TEXT 0xFFE8E8E8u
#define COL_DIM 0xFF8A8F99u
#define COL_ACCENT 0xFFFFC23Du
#define COL_ON 0xFF6BE28Bu
#define COL_OFF 0xFFE26B6Bu

void menu_render(u32 *out, const u32 *game) {
    draw_dim(out, game, 30);
    draw_rect(out, 8, 6, 224, 148, 0xD0101418u);
    draw_rect(out, 8, 6, 224, 13, 0xFF1C2230u);
    draw_text(out, 14, 9, title(), COL_ACCENT);
    draw_text(out, 226 - text_width("THPS4 RECOMP"), 9, "THPS4 RECOMP", COL_DIM);

    Item it[220];
    int n = build(it);
    clamp_cursor(it, n);
    const int visible = 12, top = 23, lh = 10;
    int *sc = &scroll[screen], c = cursor[screen];
    if (c < *sc) *sc = c;
    if (c >= *sc + visible) *sc = c - visible + 1;
    if (*sc > n - visible) *sc = n > visible ? n - visible : 0;
    for (int i = 0; i < visible && *sc + i < n; i++) {
        Item *e = &it[*sc + i];
        int y = top + i * lh;
        bool sel = *sc + i == c;
        if (sel) draw_rect(out, 10, y - 2, 220, 11, 0xFF2D3A55u);
        u32 col = e->info ? COL_DIM : sel ? 0xFFFFFFFFu : COL_TEXT;
        draw_text(out, 16, y, e->text, col);
        if (e->value[0]) {
            u32 vc = !strcmp(e->value, "ON") ? COL_ON : !strcmp(e->value, "OFF") ? COL_OFF : sel ? COL_ACCENT : COL_DIM;
            draw_text(out, 226 - text_width(e->value), y, e->value, vc);
        }
    }
    if (n > visible) {
        int bar_h = 120 * visible / n, bar_y = top - 2 + (120 - bar_h) * *sc / (n - visible);
        draw_rect(out, 229, bar_y, 2, bar_h, 0xFF55607Au);
    }
    const char *hint = screen == SCR_MAIN ? "A:SELECT  B:RESUME  <>:CHANGE"
                     : (screen == SCR_KEYS || screen == SCR_PADS) ? "A:REBIND  B:BACK" : "A:SELECT  B:BACK  <>:CHANGE";
    draw_text(out, 14, 146, hint, COL_DIM);
    if (capture.active) {
        char l1[48], l2[48];
        snprintf(l1, sizeof l1, "PRESS A %s FOR", capture.device ? "BUTTON" : "KEY");
        snprintf(l2, sizeof l2, "%s%s", action_name(capture.act), capture.slot ? " (ALT)" : "");
        int secs = 6 - (int)((SDL_GetTicks() - capture.started) / 1000);
        char l3[48];
        snprintf(l3, sizeof l3, "ESC:CANCEL  DEL:CLEAR  %ds", secs < 0 ? 0 : secs);
        draw_rect(out, 30, 52, 180, 56, 0xFF000000u);
        draw_rect(out, 31, 53, 178, 54, 0xFF1C2230u);
        draw_text(out, 120 - text_width(l1) / 2, 60, l1, COL_TEXT);
        draw_text(out, 120 - text_width(l2) / 2, 74, l2, COL_ACCENT);
        draw_text(out, 120 - text_width(l3) / 2, 94, l3, COL_DIM);
    }
    if (toast_frames > 0) {
        draw_rect(out, 120 - text_width(toast) / 2 - 4, 132, text_width(toast) + 8, 11, 0xFF3D2F14u);
        draw_text(out, 120 - text_width(toast) / 2, 134, toast, COL_ACCENT);
        toast_frames--;
    }
}

void overlay_render(u32 *fb, float fps) {
    if (cfg.show_fps) {
        char buf[16];
        snprintf(buf, sizeof buf, "%.0f FPS", fps);
        draw_rect(fb, 238 - text_width(buf) - 3, 1, text_width(buf) + 3, 9, 0xA0000000u);
        draw_text(fb, 238 - text_width(buf), 2, buf, 0xFF6BE28Bu);
    }
    if (toast_frames > 0) {
        int w = text_width(toast);
        draw_rect(fb, 120 - w / 2 - 4, 146, w + 8, 11, 0xC0000000u);
        draw_text(fb, 120 - w / 2, 148, toast, COL_ACCENT);
        toast_frames--;
    }
}
