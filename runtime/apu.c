// Audio: Direct Sound FIFOs A/B (used by GAX) plus simple PSG channels 1-4.
#include "gba.h"
#include "ui.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

void apu_fifo_write(int f, u32 v, int bytes) {
    Fifo *q = &g.fifo[f];
    for (int i = 0; i < bytes; i++) {
        if (q->count < 32) {
            q->buf[q->wr] = (s8)(v >> (i * 8));
            q->wr = (q->wr + 1) & 31;
            q->count++;
        }
    }
}

void apu_on_timer_overflow(int t) {
    u16 h = io16(0x82);
    if (!(io16(0x84) & 0x80)) return;
    for (int f = 0; f < 2; f++) {
        int tsel = (h >> (10 + f * 4)) & 1;
        if (tsel != t) continue;
        Fifo *q = &g.fifo[f];
        if (q->count > 0) {
            // Integrate the outgoing sample over the time it was held (box-filter resampling).
            s64 t = g.now < g.audio_next_sample - AUDIO_STEP ? g.audio_next_sample - AUDIO_STEP : g.now;
            if (t > q->last_change) { q->acc += (s64)q->latch * (t - q->last_change); q->last_change = t; }
            q->latch = q->buf[q->rd];
            q->rd = (q->rd + 1) & 31;
            q->count--;
        }
        if (q->count <= 16) dma_fifo_request(f);
    }
    // FIFO reset bits
    if (h & 0x0800) { memset(&g.fifo[0], 0, sizeof(Fifo)); io16_set(0x82, h & ~0x0800); }
    if (h & 0x8000) { memset(&g.fifo[1], 0, sizeof(Fifo)); io16_set(0x82, io16(0x82) & ~0x8000); }
}

void apu_psg_write(u32 off) {
    // Trigger bits restart the channel
    switch (off) {
    case 0x64: if (io16(0x64) & 0x8000) { g.psg[0].on = true; g.psg[0].vol = io16(0x62) >> 12; g.psg[0].len = 64 - (io16(0x62) & 63); g.psg[0].env_timer = 0; } break;
    case 0x6C: if (io16(0x6C) & 0x8000) { g.psg[1].on = true; g.psg[1].vol = io16(0x68) >> 12; g.psg[1].len = 64 - (io16(0x68) & 63); g.psg[1].env_timer = 0; } break;
    case 0x74: if (io16(0x74) & 0x8000) { g.psg[2].on = true; g.psg[2].len = 256 - (io16(0x72) & 255); } break;
    case 0x7C: if (io16(0x7C) & 0x8000) { g.psg[3].on = true; g.psg[3].vol = io16(0x78) >> 12; g.psg[3].len = 64 - (io16(0x78) & 63); g.psg[3].lfsr = 0x7FFF; g.psg[3].env_timer = 0; } break;
    }
}

static int psg_square(int ch, u16 duty_reg, u16 freq_reg) {
    if (!g.psg[ch].on) return 0;
    u32 f = freq_reg & 0x7FF;
    u32 hz = 131072 / (2048 - f);
    g.psg[ch].phase += hz * 8 * 65536 / AUDIO_RATE;
    int step = (g.psg[ch].phase >> 16) & 7;
    static const u8 duty[4] = {1, 2, 4, 6};
    int d = duty[(duty_reg >> 6) & 3];
    return (step < d ? 1 : -1) * g.psg[ch].vol;
}

static int psg_wave(void) {
    u16 sel = io16(0x70);
    if (!(sel & 0x80) || !g.psg[2].on) return 0;
    u32 f = io16(0x74) & 0x7FF;
    u32 hz = 2097152 / (2048 - f);
    g.psg[2].phase += hz * 65536 / AUDIO_RATE;
    int pos = (g.psg[2].phase >> 16) & 31;
    u8 b = g.io[0x90 + (pos >> 1)];
    int s = (pos & 1) ? (b & 15) : (b >> 4);
    int vsel = (io16(0x72) >> 13) & 7;
    static const int vol[8] = {0, 4, 2, 1, 3, 3, 3, 3};
    int v = (s - 8) * 2;
    if (vsel >= 4) return v * 3 / 4;
    return vol[vsel] ? v / (vol[vsel] == 4 ? 1 : (vol[vsel] == 2 ? 2 : 4)) : 0;
}

static int psg_noise(void) {
    if (!g.psg[3].on) return 0;
    u16 r = io16(0x7C);
    int div = r & 7, sh = (r >> 4) & 15;
    u32 hz = 524288 / (div ? div * 2 : 1) >> (sh + 1);
    g.psg[3].phase += hz * 65536 / AUDIO_RATE;
    while (g.psg[3].phase >= 65536) {
        g.psg[3].phase -= 65536;
        u16 l = g.psg[3].lfsr;
        int bit = (l ^ (l >> 1)) & 1;
        l = (l >> 1) | (bit << 14);
        if (r & 8) l = (l & ~0x40) | (bit << 6);
        g.psg[3].lfsr = l;
    }
    return (g.psg[3].lfsr & 1 ? -1 : 1) * g.psg[3].vol;
}

static void psg_frame_tick(void) {
    // 256 Hz length counters, 64 Hz envelopes (approximated per sample block)
    static int div = 0;
    div++;
    if (div % (AUDIO_RATE / 256) == 0) {
        u16 lenbits[4] = {io16(0x64), io16(0x6C), io16(0x74), io16(0x7C)};
        for (int c = 0; c < 4; c++) if ((lenbits[c] & 0x4000) && g.psg[c].on && --g.psg[c].len <= 0) g.psg[c].on = false;
    }
    if (div % (AUDIO_RATE / 64) == 0) {
        u16 envs[4] = {io16(0x62), io16(0x68), 0, io16(0x78)};
        for (int c = 0; c < 4; c++) {
            if (c == 2) continue;
            int step = (envs[c] >> 8) & 7;
            if (!step) continue;
            if (++g.psg[c].env_timer >= step) {
                g.psg[c].env_timer = 0;
                if (envs[c] & 0x800) { if (g.psg[c].vol < 15) g.psg[c].vol++; }
                else if (g.psg[c].vol > 0) g.psg[c].vol--;
            }
        }
    }
}

void apu_sample(void) {
    if (g.audio_len + 2 > g.audio_cap) {
        g.audio_cap = g.audio_cap ? g.audio_cap * 2 : 8192;
        g.audio_buf = realloc(g.audio_buf, g.audio_cap * sizeof(s16));
    }
    u16 cx = io16(0x84);
    int l = 0, r = 0;
    if (cx & 0x80) {
        u16 h = io16(0x82), lv = io16(0x80);
        psg_frame_tick();
        int ps[4] = {psg_square(0, io16(0x62), io16(0x64)), psg_square(1, io16(0x68), io16(0x6C)), psg_wave(), psg_noise()};
        int psl = 0, psr = 0;
        for (int c = 0; c < 4; c++) {
            if (lv & (0x1000 << c)) psl += ps[c];
            if (lv & (0x100 << c)) psr += ps[c];
        }
        static const int psg_shift[4] = {2, 1, 0, 0};
        int pv = psg_shift[h & 3];
        psl = psl * ((lv >> 4) & 7) >> pv;
        psr = psr * (lv & 7) >> pv;
        l += psl * 8; r += psr * 8;
        for (int f = 0; f < 2; f++) {
            Fifo *q = &g.fifo[f];
            s64 end = g.audio_next_sample, start = end - AUDIO_STEP;
            if (q->last_change < start) q->last_change = start;
            if (end > q->last_change) q->acc += (s64)q->latch * (end - q->last_change);
            int avg = (int)(q->acc / AUDIO_STEP);
            q->acc = 0; q->last_change = end;
            int s = avg * 4;
            if (!(h & (4 << f))) s /= 2;
            if (h & (0x200 << (f * 4))) l += s;
            if (h & (0x100 << (f * 4))) r += s;
        }
    }
    if (l > 511) l = 511;
    if (l < -512) l = -512;
    if (r > 511) r = 511;
    if (r < -512) r = -512;

    // GBA-like output stage: a 6th-order low-pass removes the images above the game's
    // ~9 kHz mixing Nyquist (heard as static), then the stream is halved to 32768 Hz.
    static float bq[3][5];
    static float st[2][3][2];
    static bool init;
    if (!init) {
        const float q[3] = {0.5176f, 0.7071f, 1.9319f};
        float w0 = 2.0f * (float)M_PI * 8000.0f / AUDIO_RATE, cw = cosf(w0), sw = sinf(w0);
        for (int k = 0; k < 3; k++) {
            float alpha = sw / (2 * q[k]), a0 = 1 + alpha;
            bq[k][0] = (1 - cw) / 2 / a0; bq[k][1] = (1 - cw) / a0; bq[k][2] = (1 - cw) / 2 / a0;
            bq[k][3] = -2 * cw / a0; bq[k][4] = (1 - alpha) / a0;
        }
        init = true;
    }
    float ch[2] = {(float)l, (float)r};
    if (cfg.audio_filter) {
        for (int c = 0; c < 2; c++) {
            float x = ch[c];
            for (int k = 0; k < 3; k++) {   // transposed direct form II
                float y = bq[k][0] * x + st[c][k][0];
                st[c][k][0] = bq[k][1] * x - bq[k][3] * y + st[c][k][1];
                st[c][k][1] = bq[k][2] * x - bq[k][4] * y;
                x = y;
            }
            ch[c] = x;
        }
    }
    static int phase;
    if (phase++ & 1) return;
    // 10-bit DAC range to 16-bit with a little headroom.
    for (int c = 0; c < 2; c++) {
        float v = ch[c] * 52.0f;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        g.audio_buf[g.audio_len++] = (s16)v;
    }
}
