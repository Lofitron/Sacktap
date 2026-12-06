// Input: controller hot-plug, rebindable keyboard/controller bindings, menu navigation.
#include "ui.h"
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PADS 4
static SDL_GameController *pads[MAX_PADS];

static const char *act_names[ACT_COUNT] = {"A", "B", "Select", "Start", "Right", "Left", "Up", "Down", "R", "L", "Fast-Forward"};
const char *action_name(int act) { return act >= 0 && act < ACT_COUNT ? act_names[act] : "?"; }

void binds_default(int device) {
    #define K(a, s0, s1) cfg.keymap[a][0] = (Bind){BIND_KEY, s0}; cfg.keymap[a][1] = (Bind){(s1) ? BIND_KEY : BIND_NONE, s1}
    #define P(a, t0, c0, t1, c1) cfg.padmap[a][0] = (Bind){t0, c0}; cfg.padmap[a][1] = (Bind){t1, c1}
    if (device == 0) {
        K(ACT_A, SDL_SCANCODE_Z, 0);
        K(ACT_B, SDL_SCANCODE_X, 0);
        K(ACT_SELECT, SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_RSHIFT);
        K(ACT_START, SDL_SCANCODE_RETURN, SDL_SCANCODE_KP_ENTER);
        K(ACT_RIGHT, SDL_SCANCODE_RIGHT, 0);
        K(ACT_LEFT, SDL_SCANCODE_LEFT, 0);
        K(ACT_UP, SDL_SCANCODE_UP, 0);
        K(ACT_DOWN, SDL_SCANCODE_DOWN, 0);
        K(ACT_R, SDL_SCANCODE_S, 0);
        K(ACT_L, SDL_SCANCODE_A, 0);
        K(ACT_TURBO, SDL_SCANCODE_TAB, 0);
    } else {
        P(ACT_A, BIND_BUTTON, SDL_CONTROLLER_BUTTON_A, BIND_NONE, 0);
        P(ACT_B, BIND_BUTTON, SDL_CONTROLLER_BUTTON_B, BIND_BUTTON, SDL_CONTROLLER_BUTTON_X);
        P(ACT_SELECT, BIND_BUTTON, SDL_CONTROLLER_BUTTON_BACK, BIND_NONE, 0);
        P(ACT_START, BIND_BUTTON, SDL_CONTROLLER_BUTTON_START, BIND_NONE, 0);
        P(ACT_RIGHT, BIND_BUTTON, SDL_CONTROLLER_BUTTON_DPAD_RIGHT, BIND_NONE, 0);
        P(ACT_LEFT, BIND_BUTTON, SDL_CONTROLLER_BUTTON_DPAD_LEFT, BIND_NONE, 0);
        P(ACT_UP, BIND_BUTTON, SDL_CONTROLLER_BUTTON_DPAD_UP, BIND_NONE, 0);
        P(ACT_DOWN, BIND_BUTTON, SDL_CONTROLLER_BUTTON_DPAD_DOWN, BIND_NONE, 0);
        P(ACT_R, BIND_BUTTON, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, BIND_AXIS_POS, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
        P(ACT_L, BIND_BUTTON, SDL_CONTROLLER_BUTTON_LEFTSHOULDER, BIND_AXIS_POS, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
        P(ACT_TURBO, BIND_BUTTON, SDL_CONTROLLER_BUTTON_Y, BIND_BUTTON, SDL_CONTROLLER_BUTTON_RIGHTSTICK);
    }
    #undef K
    #undef P
}

static const char *button_label(int b) {
    switch (b) {
    case SDL_CONTROLLER_BUTTON_A: return "A";
    case SDL_CONTROLLER_BUTTON_B: return "B";
    case SDL_CONTROLLER_BUTTON_X: return "X";
    case SDL_CONTROLLER_BUTTON_Y: return "Y";
    case SDL_CONTROLLER_BUTTON_BACK: return "BACK";
    case SDL_CONTROLLER_BUTTON_GUIDE: return "GUIDE";
    case SDL_CONTROLLER_BUTTON_START: return "START";
    case SDL_CONTROLLER_BUTTON_LEFTSTICK: return "L-STICK PRESS";
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return "R-STICK PRESS";
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return "LB";
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return "RB";
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return "DPAD UP";
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return "DPAD DOWN";
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return "DPAD LEFT";
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return "DPAD RIGHT";
    case SDL_CONTROLLER_BUTTON_MISC1: return "SHARE";
    case SDL_CONTROLLER_BUTTON_PADDLE1: return "PADDLE 1";
    case SDL_CONTROLLER_BUTTON_PADDLE2: return "PADDLE 2";
    case SDL_CONTROLLER_BUTTON_PADDLE3: return "PADDLE 3";
    case SDL_CONTROLLER_BUTTON_PADDLE4: return "PADDLE 4";
    case SDL_CONTROLLER_BUTTON_TOUCHPAD: return "TOUCHPAD";
    }
    return "BUTTON ?";
}

static const char *axis_label(int a, bool neg) {
    switch (a) {
    case SDL_CONTROLLER_AXIS_LEFTX: return neg ? "L-STICK LEFT" : "L-STICK RIGHT";
    case SDL_CONTROLLER_AXIS_LEFTY: return neg ? "L-STICK UP" : "L-STICK DOWN";
    case SDL_CONTROLLER_AXIS_RIGHTX: return neg ? "R-STICK LEFT" : "R-STICK RIGHT";
    case SDL_CONTROLLER_AXIS_RIGHTY: return neg ? "R-STICK UP" : "R-STICK DOWN";
    case SDL_CONTROLLER_AXIS_TRIGGERLEFT: return "LT";
    case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: return "RT";
    }
    return "AXIS ?";
}

const char *bind_name(Bind b) {
    static char buf[8][32];
    static int next;
    char *out = buf[next++ & 7];
    switch (b.type) {
    case BIND_KEY: {
        const char *n = SDL_GetScancodeName((SDL_Scancode)b.code);
        snprintf(out, 32, "%s", n && *n ? n : "KEY ?");
        return out;
    }
    case BIND_BUTTON: return button_label(b.code);
    case BIND_AXIS_POS: return axis_label(b.code, false);
    case BIND_AXIS_NEG: return axis_label(b.code, true);
    }
    return "--";
}

// Config file form: "type:code,type:code"
void bind_parse(Bind out[2], const char *s) {
    for (int i = 0; i < 2; i++) {
        int t = 0, c = 0;
        if (sscanf(s, "%d:%d", &t, &c) == 2 && t >= BIND_NONE && t <= BIND_AXIS_NEG) out[i] = (Bind){(u8)t, (s16)c};
        const char *comma = strchr(s, ',');
        if (!comma) break;
        s = comma + 1;
    }
}

void bind_format(char *out, size_t n, const Bind b[2]) {
    snprintf(out, n, "%d:%d,%d:%d", b[0].type, b[0].code, b[1].type, b[1].code);
}

// Assign a binding; the same input is removed from any other action on that device.
// Returns the action it was taken from, or -1.
int bind_assign(int device, int act, int slot, Bind b) {
    Bind (*map)[2] = device == 0 ? cfg.keymap : cfg.padmap;
    int taken = -1;
    if (b.type != BIND_NONE)
        for (int a = 0; a < ACT_COUNT; a++)
            for (int s = 0; s < 2; s++)
                if ((a != act || s != slot) && map[a][s].type == b.type && map[a][s].code == b.code) {
                    map[a][s] = (Bind){BIND_NONE, 0};
                    if (a != act) taken = a;
                }
    map[act][slot] = b;
    return taken;
}

// ---------------------------------------------------------------- controllers
void pad_add(int device_index) {
    if (!SDL_IsGameController(device_index)) return;
    SDL_GameController *c = SDL_GameControllerOpen(device_index);
    if (!c) return;
    SDL_JoystickID id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c));
    for (int i = 0; i < MAX_PADS; i++)
        if (pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) == id) { SDL_GameControllerClose(c); return; }
    for (int i = 0; i < MAX_PADS; i++) if (!pads[i]) {
        pads[i] = c;
        char msg[64];
        snprintf(msg, sizeof msg, "Pad: %.40s", SDL_GameControllerName(c) ? SDL_GameControllerName(c) : "connected");
        menu_toast(msg);
        return;
    }
    SDL_GameControllerClose(c);
}

void pad_remove(int instance_id) {
    for (int i = 0; i < MAX_PADS; i++)
        if (pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) == instance_id) {
            SDL_GameControllerClose(pads[i]);
            pads[i] = NULL;
            menu_toast("Controller disconnected");
        }
}

bool pad_btn(int b) {
    for (int i = 0; i < MAX_PADS; i++) if (pads[i] && SDL_GameControllerGetButton(pads[i], (SDL_GameControllerButton)b)) return true;
    return false;
}

static int pad_axis(int a) {
    int best = 0;
    for (int i = 0; i < MAX_PADS; i++) if (pads[i]) {
        int v = SDL_GameControllerGetAxis(pads[i], (SDL_GameControllerAxis)a);
        if (abs(v) > abs(best)) best = v;
    }
    return best;
}

static bool bind_active(Bind b, const u8 *ks) {
    int dz = 32767 * cfg.deadzone / 100;
    switch (b.type) {
    case BIND_KEY: return b.code > 0 && b.code < SDL_NUM_SCANCODES && ks[b.code];
    case BIND_BUTTON: return pad_btn(b.code);
    case BIND_AXIS_POS: return pad_axis(b.code) > dz;
    case BIND_AXIS_NEG: return pad_axis(b.code) < -dz;
    }
    return false;
}

bool action_active(int act) {
    const u8 *ks = SDL_GetKeyboardState(NULL);
    for (int s = 0; s < 2; s++)
        if (bind_active(cfg.keymap[act][s], ks) || bind_active(cfg.padmap[act][s], ks)) return true;
    return false;
}

// GBA key mask (active-high) from the current bindings.
u16 read_input(void) {
    u16 p = 0;
    for (int a = 0; a <= ACT_L; a++) if (action_active(a)) p |= 1 << a;
    if (cfg.stick_dpad) {
        int dz = 32767 * cfg.deadzone / 100;
        int ax = pad_axis(SDL_CONTROLLER_AXIS_LEFTX), ay = pad_axis(SDL_CONTROLLER_AXIS_LEFTY);
        if (ax > dz) p |= 1 << ACT_RIGHT;
        if (ax < -dz) p |= 1 << ACT_LEFT;
        if (ay < -dz) p |= 1 << ACT_UP;
        if (ay > dz) p |= 1 << ACT_DOWN;
    }
    // A real GBA d-pad cannot press opposite directions at once.
    if ((p & 0x30) == 0x30) p &= ~0x30;
    if ((p & 0xC0) == 0xC0) p &= ~0xC0;
    return p;
}

// Controller navigation for the menu, with auto-repeat handled by the caller.
Nav pad_nav_held(void) {
    int dz = 32767 / 2;
    int ax = pad_axis(SDL_CONTROLLER_AXIS_LEFTX), ay = pad_axis(SDL_CONTROLLER_AXIS_LEFTY);
    if (pad_btn(SDL_CONTROLLER_BUTTON_DPAD_UP) || ay < -dz) return NAV_UP;
    if (pad_btn(SDL_CONTROLLER_BUTTON_DPAD_DOWN) || ay > dz) return NAV_DOWN;
    if (pad_btn(SDL_CONTROLLER_BUTTON_DPAD_LEFT) || ax < -dz) return NAV_LEFT;
    if (pad_btn(SDL_CONTROLLER_BUTTON_DPAD_RIGHT) || ax > dz) return NAV_RIGHT;
    return NAV_NONE;
}
