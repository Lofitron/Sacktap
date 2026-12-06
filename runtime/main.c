// SDL2 front end: loads the user's ROM, runs frames, presents video/audio, handles input and saves.
#include "gba.h"
#include "ui.h"
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char save_path[4096];
const char *g_rom_path;
static int run_windowed(const char *rom_path, int scale);

static u8 *load_file(const char *path, u32 *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    u8 *buf = calloc(1, 0x2000000);
    if (fread(buf, 1, n, f) != (size_t)n) { fclose(f); free(buf); return NULL; }
    fclose(f);
    *size = (u32)n;
    return buf;
}

static void save_eeprom(void) {
    if (!g.eeprom_dirty) return;
    FILE *f = fopen(save_path, "wb");
    if (!f) return;
    fwrite(g.eeprom, 1, g.eeprom_bits == 6 ? 512 : 8192, f);
    fclose(f);
    g.eeprom_dirty = false;
}

static void write_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n240 160\n255\n");
    for (int i = 0; i < 240 * 160; i++) {
        u32 c = g.framebuffer[i];
        u8 px[3] = {(u8)(c >> 16), (u8)(c >> 8), (u8)c};
        fwrite(px, 1, 3, f);
    }
    fclose(f);
}

typedef struct { int frame; u16 keys; } ScriptStep;

int main(int argc, char **argv) {
    const char *rom_path = NULL, *dump = NULL, *script = NULL;
    int headless_frames = 0, scale = 3, dump_every = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) headless_frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump = argv[++i];
        else if (!strcmp(argv[i], "--dump-every") && i + 1 < argc) dump_every = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--interp")) g_use_recomp = false;
        else if (!strcmp(argv[i], "--trace-misses")) g_trace_misses = true;
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) script = argv[++i];
        else rom_path = argv[i];
    }
    if (!rom_path) {
        fprintf(stderr, "usage: thps4 [--interp] [--frames N --dump out.ppm] [--trace-misses] <Tony Hawk's Pro Skater 4.gba>\n");
        return 1;
    }
    g_rom_path = rom_path;
    g.rom = load_file(rom_path, &g.rom_size);
    if (!g.rom) { fprintf(stderr, "cannot read ROM %s\n", rom_path); return 1; }
    if (memcmp(&g.rom[0xAC], "AT6E", 4) != 0)
        fprintf(stderr, "warning: ROM game code is not AT6E (THPS4 USA/Europe); recompiled code may not match\n");

    snprintf(save_path, sizeof save_path, "%s", rom_path);
    char *dot = strrchr(save_path, '.');
    if (dot) strcpy(dot, ".sav"); else strcat(save_path, ".sav");
    memset(g.eeprom, 0xFF, sizeof g.eeprom);
    FILE *sf = fopen(save_path, "rb");
    if (sf) { size_t n = fread(g.eeprom, 1, sizeof g.eeprom, sf); fclose(sf); g.eeprom_bits = n <= 512 ? 6 : 14; }

    hw_reset();
    cpu_reset();
    g.audio_next_sample = AUDIO_STEP;

    // Optional scripted input for headless runs: lines of "<frame> <hex keymask pressed>"
    ScriptStep steps[256]; int nsteps = 0;
    if (script) {
        FILE *f = fopen(script, "r");
        while (f && nsteps < 256 && fscanf(f, "%d %hx", &steps[nsteps].frame, &steps[nsteps].keys) == 2) nsteps++;
        if (f) fclose(f);
    }

    if (headless_frames) {
        int si = 0;
        FILE *wav = getenv("THPS_RAW") ? fopen(getenv("THPS_RAW"), "wb") : NULL;
        int snap_every = getenv("THPS_SNAP_EVERY") ? atoi(getenv("THPS_SNAP_EVERY")) : 0;
        u32 t0 = SDL_GetTicks();
        for (int f = 0; f < headless_frames; f++) {
            while (si < nsteps && steps[si].frame <= f) { g.keys = 0x3FF & ~steps[si].keys; si++; }
            hw_run_frame();
            if (getenv("THPS_OAM") && f == atoi(getenv("THPS_OAM"))) {
                fprintf(stderr, "DISPCNT=%04X BLDCNT=%04X BLDALPHA=%04X WIN=%04X/%04X MOSAIC=%04X\n", io16(0), io16(0x50), io16(0x52), io16(0x48), io16(0x4A), io16(0x4C));
                for (int i = 0; i < 128; i++) {
                    u16 a0 = *(u16 *)&g.oam[i * 8], a1 = *(u16 *)&g.oam[i * 8 + 2], a2 = *(u16 *)&g.oam[i * 8 + 4];
                    if ((a0 & 0x300) == 0x200) continue;
                    fprintf(stderr, "obj%3d a0=%04X a1=%04X a2=%04X  y=%d x=%d shape=%d size=%d aff=%d dbl=%d mode=%d 8bpp=%d mos=%d tile=%d prio=%d pal=%d\n", i, a0, a1, a2,
                            a0 & 0xFF, a1 & 0x1FF, a0 >> 14, a1 >> 14, (a0 >> 8) & 1, (a0 >> 9) & 1, (a0 >> 10) & 3, (a0 >> 13) & 1, (a0 >> 12) & 1, a2 & 0x3FF, (a2 >> 10) & 3, a2 >> 12);
                }
                FILE *vf = fopen("vram.bin", "wb"); fwrite(g.vram, 1, sizeof g.vram, vf); fclose(vf);
                vf = fopen("pram.bin", "wb"); fwrite(g.pram, 1, sizeof g.pram, vf); fclose(vf);
            }
            if (wav) fwrite(g.audio_buf, sizeof(s16), g.audio_len, wav);
            if (getenv("THPS_SNDREGS") && f % 300 == 0)
                fprintf(stderr, "f%d SCNT_L=%04X H=%04X X=%04X BIAS=%04X T0=%04X/%04X T1=%04X/%04X DMA1=%04X DMA2=%04X fifo=%d,%d\n", f,
                        io16(0x80), io16(0x82), io16(0x84), io16(0x88), g.timer[0].reload, g.timer[0].cnt, g.timer[1].reload, g.timer[1].cnt,
                        g.dma[1].cnt_h, g.dma[2].cnt_h, g.fifo[0].count, g.fifo[1].count);
            g.audio_len = 0;
            if (snap_every && f % snap_every == 0) {
                char p[64]; snprintf(p, sizeof p, "iwram_snap_%05d.bin", f);
                FILE *sf2 = fopen(p, "wb"); if (sf2) { fwrite(g.iwram, 1, sizeof g.iwram, sf2); fclose(sf2); }
            }
            if (dump_every && dump && f % dump_every == 0) {
                char p[4200]; snprintf(p, sizeof p, "%s.%05d.ppm", dump, f); write_ppm(p);
            }
        }
        u32 t1 = SDL_GetTicks();
        fprintf(stderr, "ran %d frames in %u ms (%.1f fps), %llu interpreted instructions\n",
                headless_frames, t1 - t0, headless_frames * 1000.0 / (t1 - t0 + 1), (unsigned long long)g.instr_count);
        fprintf(stderr, "pc=%08X cpsr=%08X halted=%d intrwait=%X IE=%04X IF=%04X IME=%d DISPSTAT=%04X DISPCNT=%04X lr=%08X sp=%08X\n",
                g.cpu.r[15], cpu_get_cpsr(), g.cpu.halted, g.cpu.intrwait_mask, io16(0x200), io16(0x202), io16(0x208), io16(4), io16(0), g.cpu.r[14], g.cpu.r[13]);
        { extern u64 g_region_count[16]; fprintf(stderr, "interp by region: ROM %llu  IWRAM %llu  EWRAM %llu\n",
            (unsigned long long)(g_region_count[8] + g_region_count[9]), (unsigned long long)g_region_count[3], (unsigned long long)g_region_count[2]); }
        { extern u64 g_ram_verify_count; extern u32 g_iwram_code_gen; fprintf(stderr, "ram verifies %llu, code gen %u\n", (unsigned long long)g_ram_verify_count, g_iwram_code_gen); }
        if (getenv("THPS_DUMPRAM")) {
            FILE *f = fopen("iwram.bin", "wb"); fwrite(g.iwram, 1, sizeof g.iwram, f); fclose(f);
            f = fopen("ewram.bin", "wb"); fwrite(g.ewram, 1, sizeof g.ewram, f); fclose(f);
        }
        if (getenv("THPS_MENUSHOT")) {
            cheats_load(data_path("cheats/thps4.cht"));
            binds_default(0); binds_default(1);
            static u32 shot[240 * 160];
            memcpy(shot, g.framebuffer, sizeof shot);
            menu_show();
            const char *seq = getenv("THPS_MENUSHOT");   // e.g. "ddd o" : d=down u=up o=ok b=back r=right
            for (const char *c = seq; *c; c++) {
                Nav n = *c == 'd' ? NAV_DOWN : *c == 'u' ? NAV_UP : *c == 'o' ? NAV_OK : *c == 'b' ? NAV_BACK : *c == 'r' ? NAV_RIGHT : NAV_NONE;
                if (n != NAV_NONE) menu_input(n);
            }
            menu_render(g.framebuffer, shot);
        }
        if (getenv("THPS_BINDTEST")) {
            binds_default(0); binds_default(1);
            int taken = bind_assign(0, ACT_A, 0, (Bind){BIND_KEY, SDL_SCANCODE_X});   // X belongs to B by default
            bind_assign(1, ACT_TURBO, 1, (Bind){BIND_AXIS_NEG, SDL_CONTROLLER_AXIS_RIGHTY});
            char buf[64]; Bind back[2] = {{0, 0}, {0, 0}};
            bind_format(buf, sizeof buf, cfg.padmap[ACT_TURBO]); bind_parse(back, buf);
            fprintf(stderr, "A key=%s, B key=%s (taken from %s); turbo pad=%s / %s; roundtrip '%s' -> %s / %s\n",
                    bind_name(cfg.keymap[ACT_A][0]), bind_name(cfg.keymap[ACT_B][0]), taken >= 0 ? action_name(taken) : "none",
                    bind_name(cfg.padmap[ACT_TURBO][0]), bind_name(cfg.padmap[ACT_TURBO][1]), buf, bind_name(back[0]), bind_name(back[1]));
        }
        if (getenv("THPS_CHEATTEST")) {
            cheats_load(data_path("cheats/thps4.cht"));
            for (int i = 0; i < cheat_count; i++) {
                cheats[i].enabled = true;
                u8 before[0x40000]; memcpy(before, g.ewram, sizeof before);
                cheats_apply();
                int changed = 0; u32 first = 0;
                for (u32 a = 0; a < sizeof before; a++) if (before[a] != g.ewram[a]) { if (!changed) first = a; changed++; }
                fprintf(stderr, "cheat %-40s lines=%d supported=%d changed=%d bytes first=%08X\n", cheats[i].name, cheats[i].lines, cheats[i].supported, changed, changed ? 0x02000000 + first : 0);
                memcpy(g.ewram, before, sizeof before);
                cheats[i].enabled = false;
            }
        }
        if (wav) fclose(wav);
        if (dump) write_ppm(dump);
        save_eeprom();
        return 0;
    }

    return run_windowed(rom_path, scale);
}

// ======================================================================= windowed front end
static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex;
static SDL_AudioDeviceID dev;
static u32 display[240 * 160];

static void apply_video(void) {
    SDL_SetWindowFullscreen(win, cfg.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    if (!cfg.fullscreen) SDL_SetWindowSize(win, 240 * cfg.scale, 160 * cfg.scale);
    SDL_RenderSetIntegerScale(ren, cfg.integer_scale ? SDL_TRUE : SDL_FALSE);
    SDL_SetTextureScaleMode(tex, cfg.smooth ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
}

static void machine_reset(void) {
    u8 *rom = g.rom; u32 rom_size = g.rom_size;
    s16 *ab = g.audio_buf; int cap = g.audio_cap;
    static u8 eeprom[sizeof g.eeprom];
    memcpy(eeprom, g.eeprom, sizeof eeprom);
    int ebits = g.eeprom_bits;
    memset(&g, 0, sizeof g);
    g.rom = rom; g.rom_size = rom_size; g.audio_buf = ab; g.audio_cap = cap;
    memcpy(g.eeprom, eeprom, sizeof eeprom); g.eeprom_bits = ebits;
    hw_reset();
    cpu_reset();
    g.audio_next_sample = AUDIO_STEP;
    g_iwram_code_gen++;
}

static void queue_audio(void) {
    if (!dev || !g.audio_len) return;
    int vol = cfg.mute ? 0 : cfg.volume;
    if (vol != 100) for (int i = 0; i < g.audio_len; i++) g.audio_buf[i] = (s16)(g.audio_buf[i] * vol / 100);
    SDL_QueueAudio(dev, g.audio_buf, g.audio_len * sizeof(s16));
}

static int run_windowed(const char *rom_path, int scale) {
    cheats_load(data_path("cheats/thps4.cht"));
    if (scale != 3) cfg.scale = scale;
    config_load();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GameControllerAddMappingsFromFile(data_path("gamecontrollerdb.txt"));
    win = SDL_CreateWindow("Tony Hawk's Pro Skater 4 (GBA recomp)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                           240 * cfg.scale, 160 * cfg.scale, SDL_WINDOW_RESIZABLE);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(ren, 240, 160);
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 240, 160);
    apply_video();
    SDL_AudioSpec want = {0}, have;
    want.freq = AUDIO_OUT_RATE; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024;
    dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (dev) SDL_PauseAudioDevice(dev, 0);
    for (int i = 0; i < SDL_NumJoysticks(); i++) pad_add(i);

    bool running = true;
    u32 save_timer = 0, fps_t0 = SDL_GetTicks();
    int fps_frames = 0;
    float fps = 0;
    Nav held = NAV_NONE;
    u32 held_since = 0, held_last = 0;

    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            Nav nav = NAV_NONE;
            if (capture.active && menu_open) {
                if (e.type == SDL_QUIT) { running = false; break; }
                if (e.type == SDL_CONTROLLERDEVICEADDED) pad_add(e.cdevice.which);
                if (e.type == SDL_CONTROLLERDEVICEREMOVED) pad_remove(e.cdevice.which);
                if (e.type == SDL_KEYDOWN && !e.key.repeat) {
                    SDL_Scancode sc = e.key.keysym.scancode;
                    if (sc == SDL_SCANCODE_ESCAPE) capture_cancel();
                    else if (sc == SDL_SCANCODE_DELETE) capture_finish((Bind){BIND_NONE, 0});
                    else if (capture.device == 0) capture_finish((Bind){BIND_KEY, (s16)sc});
                } else if (e.type == SDL_CONTROLLERBUTTONDOWN && capture.device == 1) {
                    if (e.cbutton.button != SDL_CONTROLLER_BUTTON_GUIDE) capture_finish((Bind){BIND_BUTTON, e.cbutton.button});
                    else capture_cancel();
                } else if (e.type == SDL_CONTROLLERAXISMOTION && capture.device == 1 && abs(e.caxis.value) > 24000) {
                    bool trig = e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
                    capture_finish((Bind){(u8)(trig || e.caxis.value > 0 ? BIND_AXIS_POS : BIND_AXIS_NEG), e.caxis.axis});
                }
                continue;
            }
            switch (e.type) {
            case SDL_QUIT: running = false; break;
            case SDL_CONTROLLERDEVICEADDED: pad_add(e.cdevice.which); break;
            case SDL_CONTROLLERDEVICEREMOVED: pad_remove(e.cdevice.which); break;
            case SDL_KEYDOWN:
                switch (e.key.keysym.sym) {
                case SDLK_ESCAPE: nav = menu_open ? NAV_BACK : NAV_MENU; break;
                case SDLK_F11: cfg.fullscreen ^= 1; apply_video(); config_save(); break;
                case SDLK_F5:
                    if (!menu_open) { char m[48]; snprintf(m, sizeof m, state_save(rom_path, cfg.state_slot) ? "Saved state %d" : "Save failed (slot %d)", cfg.state_slot); menu_toast(m); }
                    break;
                case SDLK_F8:
                    if (!menu_open) { char m[48]; snprintf(m, sizeof m, state_load(rom_path, cfg.state_slot) ? "Loaded state %d" : "No state in slot %d", cfg.state_slot); menu_toast(m); if (dev) SDL_ClearQueuedAudio(dev); }
                    break;
                default:
                    if (menu_open) {
                        switch (e.key.keysym.sym) {
                        case SDLK_UP: nav = NAV_UP; break;
                        case SDLK_DOWN: nav = NAV_DOWN; break;
                        case SDLK_LEFT: nav = NAV_LEFT; break;
                        case SDLK_RIGHT: nav = NAV_RIGHT; break;
                        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_z: case SDLK_SPACE: nav = NAV_OK; break;
                        case SDLK_x: case SDLK_BACKSPACE: nav = NAV_BACK; break;
                        }
                    }
                }
                break;
            case SDL_CONTROLLERBUTTONDOWN: {
                int b = e.cbutton.button;
                bool combo = (b == SDL_CONTROLLER_BUTTON_START && pad_btn(SDL_CONTROLLER_BUTTON_BACK)) ||
                             (b == SDL_CONTROLLER_BUTTON_BACK && pad_btn(SDL_CONTROLLER_BUTTON_START));
                if (b == SDL_CONTROLLER_BUTTON_GUIDE || combo) { nav = menu_open ? NAV_BACK : NAV_MENU; break; }
                if (!menu_open) break;
                if (b == SDL_CONTROLLER_BUTTON_A || b == SDL_CONTROLLER_BUTTON_START) nav = NAV_OK;
                else if (b == SDL_CONTROLLER_BUTTON_B) nav = NAV_BACK;
                break;
            }
            }
            if (nav == NAV_MENU && !menu_open) {
                menu_show();
                if (dev) SDL_ClearQueuedAudio(dev);
            } else if (nav != NAV_NONE && menu_open) {
                MenuAction act = menu_input(nav);
                char m[48];
                switch (act) {
                case MENU_ACT_QUIT: running = false; break;
                case MENU_ACT_RESET: machine_reset(); menu_toast("Game reset"); break;
                case MENU_ACT_SAVE_STATE:
                    snprintf(m, sizeof m, state_save(rom_path, cfg.state_slot) ? "Saved state %d" : "Save failed (slot %d)", cfg.state_slot);
                    menu_toast(m); break;
                case MENU_ACT_LOAD_STATE:
                    snprintf(m, sizeof m, state_load(rom_path, cfg.state_slot) ? "Loaded state %d" : "Load failed (slot %d)", cfg.state_slot);
                    menu_toast(m); break;
                case MENU_ACT_VIDEO_CHANGED: apply_video(); break;
                default: break;
                }
            }
        }

        // Menu auto-repeat from controller d-pad / stick.
        if (capture.active && SDL_GetTicks() - capture.started > 6000) capture_cancel();
        if (menu_open && capture.active) {
            held = pad_nav_held();   // stay in sync so the bound input doesn't also move the cursor
        } else if (menu_open) {
            Nav h = pad_nav_held();
            u32 now = SDL_GetTicks();
            if (h != held) { held = h; held_since = held_last = now; if (h != NAV_NONE) menu_input(h); }
            else if (h != NAV_NONE && now - held_since > 350 && now - held_last > 90) { held_last = now; menu_input(h); }
        } else held = NAV_NONE;

        if (menu_open) {
            g.keys = 0x3FF;
            menu_render(display, g.framebuffer);
        } else {
            bool turbo = action_active(ACT_TURBO);
            int frames = turbo ? (cfg.ff_speed ? cfg.ff_speed : 64) : 1;
            u32 t_start = SDL_GetTicks();
            for (int f = 0; f < frames; f++) {
                g.keys = 0x3FF & ~read_input();
                cheats_apply();
                hw_run_frame();
                fps_frames++;
                if (!turbo) queue_audio();
                g.audio_len = 0;
                if (turbo && !cfg.ff_speed && SDL_GetTicks() - t_start > 14) break;   // "MAX": fill the frame time
            }
            if (turbo && dev) SDL_ClearQueuedAudio(dev);
            // Throttle to the audio clock: keep about 4 frames of sound queued.
            while (!turbo && dev && SDL_GetQueuedAudioSize(dev) > AUDIO_OUT_RATE / 60 * 4 * 4) SDL_Delay(1);
            memcpy(display, g.framebuffer, sizeof display);
            overlay_render(display, fps);
        }

        u32 now = SDL_GetTicks();
        if (now - fps_t0 >= 1000) { fps = fps_frames * 1000.0f / (now - fps_t0); fps_frames = 0; fps_t0 = now; }

        SDL_UpdateTexture(tex, NULL, display, 240 * 4);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);

        if (++save_timer % 120 == 0) save_eeprom();
    }
    config_save();
    save_eeprom();
    SDL_Quit();
    return 0;
}
