// Scanline renderer for the GBA picture processor: modes 0-5, sprites, windows, blending.
#include "gba.h"
#include <string.h>

#define TRANSPARENT 0x8000

static u16 bgline[4][240];
static u16 objline[240];
static u8 objprio[240];
static u8 objsemi[240];
static u8 objwin[240];

static inline u16 pal_bg(int i) { return *(u16 *)&g.pram[i * 2] & 0x7FFF; }
static inline u16 pal_obj(int i) { return *(u16 *)&g.pram[0x200 + i * 2] & 0x7FFF; }

static void render_text_bg(int bg, int line) {
    u16 cnt = io16(0x08 + bg * 2);
    u32 hofs = io16(0x10 + bg * 4) & 0x1FF;
    u32 vofs = io16(0x12 + bg * 4) & 0x1FF;
    u32 char_base = ((cnt >> 2) & 3) * 0x4000;
    u32 screen_base = ((cnt >> 8) & 31) * 0x800;
    bool bpp8 = cnt & 0x80;
    int size = cnt >> 14;
    u32 wmask = (size & 1) ? 511 : 255;
    u32 hmask = (size & 2) ? 511 : 255;
    u32 y = (line + vofs) & hmask;
    u16 *out = bgline[bg];
    for (int x = 0; x < 240; x++) {
        u32 px = (x + hofs) & wmask;
        u32 block = 0;
        if (px >= 256) block += 1;
        if (y >= 256) block += (size == 3) ? 2 : 1;
        u32 map = screen_base + block * 0x800 + (((y & 255) >> 3) * 32 + ((px & 255) >> 3)) * 2;
        u16 e = *(u16 *)&g.vram[map & 0xFFFF];
        u32 tile = e & 0x3FF;
        u32 tx = px & 7, ty = y & 7;
        if (e & 0x400) tx = 7 - tx;
        if (e & 0x800) ty = 7 - ty;
        u32 ci;
        if (bpp8) {
            u32 a = char_base + tile * 64 + ty * 8 + tx;
            if (a >= 0x10000) { out[x] = TRANSPARENT; continue; }
            ci = g.vram[a];
            out[x] = ci ? pal_bg(ci) : TRANSPARENT;
        } else {
            u32 a = char_base + tile * 32 + ty * 4 + (tx >> 1);
            if (a >= 0x10000) { out[x] = TRANSPARENT; continue; }
            ci = (g.vram[a] >> ((tx & 1) * 4)) & 15;
            out[x] = ci ? pal_bg(((e >> 12) << 4) | ci) : TRANSPARENT;
        }
    }
}

static void render_affine_bg(int bg, int line) {
    (void)line;
    u16 cnt = io16(0x08 + bg * 2);
    int idx = bg - 2;
    s16 pa = (s16)io16(0x20 + idx * 0x10), pc = (s16)io16(0x24 + idx * 0x10);
    s32 x0 = g.bgx_internal[idx], y0 = g.bgy_internal[idx];
    u32 char_base = ((cnt >> 2) & 3) * 0x4000;
    u32 screen_base = ((cnt >> 8) & 31) * 0x800;
    int sz = 128 << (cnt >> 14);
    bool wrap = cnt & 0x2000;
    u16 *out = bgline[bg];
    for (int x = 0; x < 240; x++, x0 += pa, y0 += pc) {
        s32 px = x0 >> 8, py = y0 >> 8;
        if (wrap) { px &= sz - 1; py &= sz - 1; }
        else if (px < 0 || py < 0 || px >= sz || py >= sz) { out[x] = TRANSPARENT; continue; }
        u32 tile = g.vram[(screen_base + (py >> 3) * (sz >> 3) + (px >> 3)) & 0xFFFF];
        u32 ci = g.vram[(char_base + tile * 64 + (py & 7) * 8 + (px & 7)) & 0xFFFF];
        out[x] = ci ? pal_bg(ci) : TRANSPARENT;
    }
}

static void render_bitmap_bg(int mode, int line) {
    (void)line;
    s16 pa = (s16)io16(0x20), pc = (s16)io16(0x24);
    s32 x0 = g.bgx_internal[0], y0 = g.bgy_internal[0];
    u32 frame = (io16(0) & 0x10) ? 0xA000 : 0;
    u16 *out = bgline[2];
    int w = mode == 5 ? 160 : 240, h = mode == 5 ? 128 : 160;
    for (int x = 0; x < 240; x++, x0 += pa, y0 += pc) {
        s32 px = x0 >> 8, py = y0 >> 8;
        if (px < 0 || py < 0 || px >= w || py >= h) { out[x] = TRANSPARENT; continue; }
        if (mode == 3) out[x] = *(u16 *)&g.vram[(py * 240 + px) * 2] & 0x7FFF;
        else if (mode == 4) { u8 ci = g.vram[frame + py * 240 + px]; out[x] = ci ? pal_bg(ci) : TRANSPARENT; }
        else out[x] = *(u16 *)&g.vram[frame + (py * 160 + px) * 2] & 0x7FFF;
    }
}

static const u8 obj_w[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}};
static const u8 obj_h[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};

static void render_objs(int line) {
    memset(objline, 0, sizeof objline);
    for (int i = 0; i < 240; i++) { objline[i] = TRANSPARENT; objprio[i] = 4; objsemi[i] = 0; objwin[i] = 0; }
    u16 dispcnt = io16(0);
    if (!(dispcnt & 0x1000)) return;
    bool map1d = dispcnt & 0x40;
    u32 min_tile = (dispcnt & 7) >= 3 ? 512 : 0;
    for (int i = 0; i < 128; i++) {
        u16 a0 = *(u16 *)&g.oam[i * 8], a1 = *(u16 *)&g.oam[i * 8 + 2], a2 = *(u16 *)&g.oam[i * 8 + 4];
        bool affine = a0 & 0x100;
        if (!affine && (a0 & 0x200)) continue;
        int shape = a0 >> 14;
        if (shape == 3) continue;
        int size = a1 >> 14;
        int w = obj_w[shape][size], h = obj_h[shape][size];
        int bw = w, bh = h;
        if (affine && (a0 & 0x200)) { bw *= 2; bh *= 2; }
        int y = a0 & 0xFF;
        if (y >= 160) y -= 256;
        int row = line - y;
        if (row < 0 || row >= bh) continue;
        int x = a1 & 0x1FF;
        if (x >= 240) x -= 512;
        int mode = (a0 >> 10) & 3;
        bool bpp8 = a0 & 0x2000;
        u32 tile = a2 & 0x3FF;
        if (tile < min_tile) continue;
        int prio = (a2 >> 10) & 3;
        int palbank = a2 >> 12;
        s16 pa = 256, pb = 0, pc = 0, pd = 256;
        if (affine) {
            int p = (a1 >> 9) & 31;
            pa = *(s16 *)&g.oam[p * 32 + 6]; pb = *(s16 *)&g.oam[p * 32 + 14];
            pc = *(s16 *)&g.oam[p * 32 + 22]; pd = *(s16 *)&g.oam[p * 32 + 30];
        }
        u32 row_stride = map1d ? (u32)(w / 8) * (bpp8 ? 2 : 1) : 32;
        for (int sx = 0; sx < bw; sx++) {
            int scr = x + sx;
            if (scr < 0 || scr >= 240) continue;
            int tx, ty;
            if (affine) {
                int cx = sx - bw / 2, cy = row - bh / 2;
                tx = ((pa * cx + pb * cy) >> 8) + w / 2;
                ty = ((pc * cx + pd * cy) >> 8) + h / 2;
                if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
            } else {
                tx = (a1 & 0x1000) ? w - 1 - sx : sx;
                ty = (a1 & 0x2000) ? h - 1 - row : row;
            }
            u32 t = tile;
            // 256-colour sprites may start on an odd tile in 1D mapping; only 2D mapping aligns to 2.
            if (bpp8) t = (map1d ? t : (t & ~1u)) + (u32)(ty >> 3) * row_stride + (u32)(tx >> 3) * 2;
            else t = t + (u32)(ty >> 3) * row_stride + (u32)(tx >> 3);
            u32 ci;
            if (bpp8) ci = g.vram[0x10000 + ((t & 0x3FF) * 32 + (ty & 7) * 8 + (tx & 7)) % 0x8000];
            else {
                u8 b = g.vram[0x10000 + ((t & 0x3FF) * 32 + (ty & 7) * 4 + ((tx & 7) >> 1)) % 0x8000];
                ci = (b >> ((tx & 1) * 4)) & 15;
            }
            if (!ci) continue;
            if (mode == 2) { objwin[scr] = 1; continue; }
            if (objline[scr] != TRANSPARENT && objprio[scr] <= prio) continue;
            objline[scr] = bpp8 ? pal_obj(ci) : pal_obj(palbank * 16 + ci);
            objprio[scr] = prio;
            objsemi[scr] = mode == 1;
        }
    }
}

static inline bool in_win_range(int v, int lo, int hi, int max) {
    if (hi > max || lo > hi) return v >= lo || v < (hi > max ? max : hi);
    return v >= lo && v < hi;
}

static inline u16 blend_alpha(u16 a, u16 b, int eva, int evb) {
    int r = ((a & 31) * eva + (b & 31) * evb) >> 4;
    int gg = (((a >> 5) & 31) * eva + ((b >> 5) & 31) * evb) >> 4;
    int bl = (((a >> 10) & 31) * eva + ((b >> 10) & 31) * evb) >> 4;
    if (r > 31) r = 31;
    if (gg > 31) gg = 31;
    if (bl > 31) bl = 31;
    return (u16)(r | (gg << 5) | (bl << 10));
}
static inline u16 brighten(u16 c, int ey) {
    int r = c & 31, gg = (c >> 5) & 31, b = (c >> 10) & 31;
    r += ((31 - r) * ey) >> 4; gg += ((31 - gg) * ey) >> 4; b += ((31 - b) * ey) >> 4;
    return (u16)(r | (gg << 5) | (b << 10));
}
static inline u16 darken(u16 c, int ey) {
    int r = c & 31, gg = (c >> 5) & 31, b = (c >> 10) & 31;
    r -= (r * ey) >> 4; gg -= (gg * ey) >> 4; b -= (b * ey) >> 4;
    return (u16)(r | (gg << 5) | (b << 10));
}

static inline u32 to_rgb(u16 c) {
    u32 r = c & 31, gg = (c >> 5) & 31, b = (c >> 10) & 31;
    return 0xFF000000u | ((r << 3 | r >> 2) << 16) | ((gg << 3 | gg >> 2) << 8) | (b << 3 | b >> 2);
}

void ppu_render_line(int line) {
    u16 dispcnt = io16(0);
    u32 *fb = &g.framebuffer[line * 240];
    int mode = dispcnt & 7;

    if (dispcnt & 0x80) {
        for (int x = 0; x < 240; x++) fb[x] = 0xFFFFFFFF;
        goto advance_affine;
    }

    u8 bg_enabled = (dispcnt >> 8) & 15;
    switch (mode) {
    case 0: break;
    case 1: bg_enabled &= 7; break;
    case 2: bg_enabled &= 12; break;
    default: bg_enabled &= 4; break;
    }
    for (int bg = 0; bg < 4; bg++) {
        if (!(bg_enabled & (1 << bg))) continue;
        if (mode == 0 || (mode == 1 && bg < 2)) render_text_bg(bg, line);
        else if (mode <= 2) render_affine_bg(bg, line);
        else render_bitmap_bg(mode, line);
    }
    render_objs(line);

    // Sort enabled BGs by priority once per line.
    int order[4], n = 0;
    for (int p = 0; p < 4; p++)
        for (int bg = 0; bg < 4; bg++)
            if ((bg_enabled & (1 << bg)) && (io16(0x08 + bg * 2) & 3) == p) order[n++] = bg;

    bool win_any = dispcnt & 0xE000;
    u16 winin = io16(0x48), winout = io16(0x4A);
    u16 win0h = io16(0x40), win1h = io16(0x42), win0v = io16(0x44), win1v = io16(0x46);
    bool in_w0v = (dispcnt & 0x2000) && in_win_range(line, win0v >> 8, win0v & 0xFF, 228);
    bool in_w1v = (dispcnt & 0x4000) && in_win_range(line, win1v >> 8, win1v & 0xFF, 228);

    u16 bldcnt = io16(0x50), bldalpha = io16(0x52);
    int eva = bldalpha & 31, evb = (bldalpha >> 8) & 31;
    if (eva > 16) eva = 16;
    if (evb > 16) evb = 16;
    int ey = io16(0x54) & 31;
    if (ey > 16) ey = 16;
    int effect = (bldcnt >> 6) & 3;
    u16 backdrop = pal_bg(0);

    for (int x = 0; x < 240; x++) {
        u8 mask = 0x3F;
        if (win_any) {
            if (in_w0v && in_win_range(x, win0h >> 8, win0h & 0xFF, 240)) mask = winin & 0x3F;
            else if (in_w1v && in_win_range(x, win1h >> 8, win1h & 0xFF, 240)) mask = (winin >> 8) & 0x3F;
            else if ((dispcnt & 0x8000) && objwin[x]) mask = (winout >> 8) & 0x3F;
            else mask = winout & 0x3F;
        }
        // Find top two layers. Layer ids: 0-3 BG, 4 OBJ, 5 backdrop.
        u16 col[2] = {backdrop, backdrop};
        int lay[2] = {5, 5};
        int found = 0;
        bool obj_ok = (mask & 0x10) && objline[x] != TRANSPARENT;
        bool obj_used = false;
        for (int i = 0; i < n && found < 2; i++) {
            int bg = order[i];
            int prio = io16(0x08 + bg * 2) & 3;
            if (obj_ok && !obj_used && objprio[x] <= prio) {
                col[found] = objline[x]; lay[found] = 4; found++; obj_used = true;
                if (found == 2) break;
            }
            if (!(mask & (1 << bg)) || bgline[bg][x] == TRANSPARENT) continue;
            col[found] = bgline[bg][x]; lay[found] = bg; found++;
        }
        if (found < 2 && obj_ok && !obj_used) { col[found] = objline[x]; lay[found] = 4; found++; }

        u16 out = col[0];
        bool eff_ok = mask & 0x20;
        if (lay[0] == 4 && objsemi[x] && (bldcnt & (0x100 << lay[1]))) {
            out = blend_alpha(col[0], col[1], eva, evb);
        } else if (eff_ok && (bldcnt & (1 << lay[0]))) {
            if (effect == 1 && (bldcnt & (0x100 << lay[1]))) out = blend_alpha(col[0], col[1], eva, evb);
            else if (effect == 2) out = brighten(col[0], ey);
            else if (effect == 3) out = darken(col[0], ey);
        }
        fb[x] = to_rgb(out);
    }

advance_affine:
    for (int i = 0; i < 2; i++) {
        g.bgx_internal[i] += (s16)io16(0x22 + i * 0x10);
        g.bgy_internal[i] += (s16)io16(0x26 + i * 0x10);
    }
}
