// The 8BitDo Ultimate C 2.4G (D-input, 2dc8:3016), read from inside a Windows
// game under Wine: its raw HID device (winebus "EnableHidraw"), its state kept
// by a reader thread, its motors driven by a rumble thread.
#pragma once
#include <windows.h>
#include <stdint.h>

#define PB_WIN_VERSION "0.6.0"

#define PAD_VID 0x2DC8
#define PAD_PID 0x3016

// One snapshot of the pad, in the 8BitDo's own terms.
typedef struct {
    uint16_t buttons;   // HID buttons 1-15 in bits 0-14
    uint8_t hat;        // 0-7 clockwise from up, 8 centred
    uint8_t lx, ly, rx, ry;  // 0-255, resting at 127
    uint8_t lt, rt;     // 0-255
} pad_state;

// 8BitDo HID button numbers (1-based), D-input mode.
enum {
    PAD_A = 1, PAD_B = 2, PAD_BTN3 = 3, PAD_X = 4, PAD_Y = 5, PAD_BTN6 = 6,
    PAD_LB = 7, PAD_RB = 8, PAD_VIEW = 11, PAD_MENU = 12, PAD_HOME = 13,
    PAD_L3 = 14, PAD_R3 = 15,
};
#define PAD_BIT(n) (1u << ((n) - 1))

// Starts the reader and rumble threads once. Safe to call from any thread.
void pad_start(void);

// Stops rumble at process exit without blocking on locks a killed thread may hold.
void pad_stop(void);

// Whether the game should see a pad, and the latest state. *seq changes with
// every new state. Returns FALSE when no pad has been seen (or it was lost and
// keep_alive is off).
BOOL pad_get(pad_state *out, DWORD *seq);

// Motor levels, 0.0-1.0: low-frequency (left, heavy) and high-frequency (right).
void pad_rumble(float low, float high);

// The motor levels (0-255, left and right) pad_rumble(low, high) ends up at,
// after swap_motors, rumble_gamma, rumble_strength and rumble_floor.
void pad_motor_levels(float low, float high, uint8_t *left, uint8_t *right);

// Logging to ~/Library/Logs/padbridge.log, shared with padbridge.dylib.
void pad_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Settings from ~/.config/padbridge/padbridge.conf.
typedef struct {
    int log;
    int keep_alive;      // keep reporting a connected, centred pad while it sleeps
    int strength;        // rumble strength, percent (0-200)
    int swap_motors;
    double gamma;        // rumble response curve: 1 linear, below 1 lifts weak rumble
    int floor;           // lowest sustained motor level for nonzero rumble, 0-200
    int max;             // soft ceiling for strong rumble, 1-255 (255: none)
    int release_ms;      // exponential falloff time constant in ms (0: instant)
    int kick;            // breakaway overdrive for stopped ERM motors, percent (0-200)
} pad_config;
extern pad_config pad_cfg;
