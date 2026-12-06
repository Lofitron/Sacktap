// Front-end pieces: settings, cheats, save states, on-screen menu and text drawing.
#pragma once
#include "gba.h"

// ---------------------------------------------------------------- bindings
// Actions 0..9 match the GBA KEYINPUT bit order.
enum { ACT_A, ACT_B, ACT_SELECT, ACT_START, ACT_RIGHT, ACT_LEFT, ACT_UP, ACT_DOWN, ACT_R, ACT_L, ACT_TURBO, ACT_COUNT };
enum { BIND_NONE, BIND_KEY, BIND_BUTTON, BIND_AXIS_POS, BIND_AXIS_NEG };
typedef struct Bind { u8 type; s16 code; } Bind;

// ---------------------------------------------------------------- settings
typedef struct Config {
    int scale;          // window scale 1..6
    int fullscreen;
    int smooth;         // linear filtering instead of sharp pixels
    int integer_scale;  // keep whole-number scaling in fullscreen
    int show_fps;
    int volume;         // 0..100
    int mute;
    int audio_filter;   // GBA-style low-pass on the output
    int swap_ab;        // controller: east face button = GBA A (Nintendo layout)
    int ff_speed;       // fast-forward multiplier, 0 = unlimited
    int deadzone;       // analog stick deadzone, percent
    int state_slot;     // 1..5
    int stick_dpad;     // left stick also drives the d-pad
    Bind keymap[ACT_COUNT][2];   // keyboard: main + alternate per action
    Bind padmap[ACT_COUNT][2];   // controller: main + alternate per action
} Config;

extern Config cfg;
void config_load(void);
void config_save(void);
const char *data_path(const char *name);   // file next to the project root (exe/..)

// ---------------------------------------------------------------- input (input.c)
const char *action_name(int act);
const char *bind_name(Bind b);
void binds_default(int device);           // 0 = keyboard, 1 = controller
void bind_parse(Bind out[2], const char *s);
void bind_format(char *out, size_t n, const Bind b[2]);
int bind_assign(int device, int act, int slot, Bind b);
void pad_add(int device_index);
void pad_remove(int instance_id);
bool pad_btn(int button);
bool action_active(int act);
u16 read_input(void);

// ---------------------------------------------------------------- cheats
#define MAX_CHEATS 128
#define MAX_CHEAT_LINES 64
typedef struct Cheat {
    char name[64];
    u32 addr[MAX_CHEAT_LINES];
    u32 val[MAX_CHEAT_LINES];
    u8 kind[MAX_CHEAT_LINES];   // 0 = CodeBreaker, 1/2/4 = raw write of that many bytes
    int lines;
    bool enabled;
    bool supported;
} Cheat;

extern Cheat cheats[MAX_CHEATS];
extern int cheat_count;
void cheats_load(const char *path);
void cheats_apply(void);
int cheats_enabled_count(void);

// ---------------------------------------------------------------- save states
bool state_save(const char *rom_path, int slot);
bool state_load(const char *rom_path, int slot);
bool state_exists(const char *rom_path, int slot);

// ---------------------------------------------------------------- drawing (240x160 ARGB)
void draw_text(u32 *fb, int x, int y, const char *s, u32 color);
void draw_rect(u32 *fb, int x, int y, int w, int h, u32 color);
void draw_dim(u32 *dst, const u32 *src, int percent);
int text_width(const char *s);

// ---------------------------------------------------------------- menu
typedef enum { NAV_NONE, NAV_UP, NAV_DOWN, NAV_LEFT, NAV_RIGHT, NAV_OK, NAV_BACK, NAV_MENU } Nav;

typedef enum {
    MENU_ACT_NONE, MENU_ACT_RESUME, MENU_ACT_QUIT, MENU_ACT_RESET,
    MENU_ACT_SAVE_STATE, MENU_ACT_LOAD_STATE, MENU_ACT_VIDEO_CHANGED, MENU_ACT_AUDIO_CHANGED,
} MenuAction;

extern bool menu_open;

// Press-to-bind capture started from the remap screens; main.c feeds it the next input.
typedef struct { bool active; int device; int act; int slot; u32 started; } Capture;
extern Capture capture;
void capture_finish(Bind b);
void capture_cancel(void);
void menu_show(void);
MenuAction menu_input(Nav nav);
void menu_render(u32 *out, const u32 *game);
void menu_toast(const char *msg);
void overlay_render(u32 *fb, float fps);
Nav pad_nav_held(void);     // toasts + FPS counter over the game picture
