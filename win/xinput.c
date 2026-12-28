// xinput9_1_0.dll for the 8BitDo: the game's own XInput import, answered from
// the pad's raw HID device (pad.c). User index 0 is the 8BitDo; the others are
// empty.
#include <windows.h>
#include <xinput.h>

#include "pad.h"

// Logs the first call to each function, and each change of its answer for
// slot 0: enough to see from the log whether and how the game reads the pad.
static void trace(const char *fn, LONG *last, DWORD index, DWORD ret) {
    if (index != 0) return;
    if (InterlockedExchange(last, (LONG)ret + 1) != (LONG)ret + 1)
        pad_log("game called %s(0): %s", fn, ret == ERROR_SUCCESS ? "connected" : "not connected");
}

#ifndef XINPUT_GAMEPAD_GUIDE
#define XINPUT_GAMEPAD_GUIDE 0x0400
#endif

// 0-255 resting at 127 to -32768..32767 resting at 0, both ends kept.
static SHORT axis(uint8_t v) {
    int c = (int)v - 127;
    int x = c < 0 ? c * 32768 / 127 : c * 32767 / 128;
    return (SHORT)x;
}

// HID Y grows downwards, XInput's upwards.
static SHORT axis_y(uint8_t v) {
    int x = -(int)axis(v);
    return (SHORT)(x > 32767 ? 32767 : x);
}

static const WORD hat_bits[9] = {
    XINPUT_GAMEPAD_DPAD_UP,
    XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_RIGHT,
    XINPUT_GAMEPAD_DPAD_RIGHT,
    XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_RIGHT,
    XINPUT_GAMEPAD_DPAD_DOWN,
    XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT,
    XINPUT_GAMEPAD_DPAD_LEFT,
    XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_LEFT,
    0,
};

static void to_xinput(const pad_state *s, XINPUT_GAMEPAD *g, BOOL guide) {
    WORD b = hat_bits[s->hat > 8 ? 8 : s->hat];
    if (s->buttons & PAD_BIT(PAD_A)) b |= XINPUT_GAMEPAD_A;
    if (s->buttons & PAD_BIT(PAD_B)) b |= XINPUT_GAMEPAD_B;
    if (s->buttons & PAD_BIT(PAD_X)) b |= XINPUT_GAMEPAD_X;
    if (s->buttons & PAD_BIT(PAD_Y)) b |= XINPUT_GAMEPAD_Y;
    if (s->buttons & PAD_BIT(PAD_LB)) b |= XINPUT_GAMEPAD_LEFT_SHOULDER;
    if (s->buttons & PAD_BIT(PAD_RB)) b |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
    if (s->buttons & PAD_BIT(PAD_VIEW)) b |= XINPUT_GAMEPAD_BACK;
    if (s->buttons & PAD_BIT(PAD_MENU)) b |= XINPUT_GAMEPAD_START;
    if (s->buttons & PAD_BIT(PAD_L3)) b |= XINPUT_GAMEPAD_LEFT_THUMB;
    if (s->buttons & PAD_BIT(PAD_R3)) b |= XINPUT_GAMEPAD_RIGHT_THUMB;
    if (guide && (s->buttons & PAD_BIT(PAD_HOME))) b |= XINPUT_GAMEPAD_GUIDE;
    g->wButtons = b;
    g->bLeftTrigger = s->lt;
    g->bRightTrigger = s->rt;
    g->sThumbLX = axis(s->lx);
    g->sThumbLY = axis_y(s->ly);
    g->sThumbRX = axis(s->rx);
    g->sThumbRY = axis_y(s->ry);
}

static volatile LONG xinput_enabled = 1;

static DWORD get_state(DWORD index, XINPUT_STATE *st, BOOL guide) {
    if (!st) return ERROR_BAD_ARGUMENTS;
    if (index >= XUSER_MAX_COUNT) return ERROR_BAD_ARGUMENTS;
    pad_state s;
    DWORD seq;
    if (index != 0 || !pad_get(&s, &seq)) return ERROR_DEVICE_NOT_CONNECTED;
    st->dwPacketNumber = seq;
    if (!InterlockedCompareExchange(&xinput_enabled, 0, 0)) {
        ZeroMemory(&st->Gamepad, sizeof st->Gamepad);
        return ERROR_SUCCESS;
    }
    to_xinput(&s, &st->Gamepad, guide);
    return ERROR_SUCCESS;
}

DWORD WINAPI XInputGetState(DWORD index, XINPUT_STATE *st) {
    static LONG last;
    DWORD r = get_state(index, st, FALSE);
    trace("XInputGetState", &last, index, r);
    return r;
}

// Ordinal 100 in xinput1_3/1_4: the same with the Guide button.
DWORD WINAPI XInputGetStateEx(DWORD index, XINPUT_STATE *st) { return get_state(index, st, TRUE); }

DWORD WINAPI XInputSetState(DWORD index, XINPUT_VIBRATION *v) {
    static LONG64 last = -1;  // no pair yet
    if (index >= XUSER_MAX_COUNT || !v) return ERROR_BAD_ARGUMENTS;
    pad_state s;
    DWORD seq;
    BOOL on = index == 0 && pad_get(&s, &seq);
    float low = v->wLeftMotorSpeed / 65535.0f, high = v->wRightMotorSpeed / 65535.0f;
    // log = 2: what the game asks for, each time it changes (the game may call
    // this every frame), and the motor levels that become. "motor report"
    // lines from the rumble thread show what then went out.
    LONG64 raw = (LONG64)((DWORD)v->wLeftMotorSpeed << 16 | v->wRightMotorSpeed);
    if (index == 0 && pad_cfg.log >= 2 && InterlockedExchange64(&last, raw) != raw) {
        uint8_t l, r;
        pad_motor_levels(low, high, &l, &r);
        pad_log("game rumble %5u %5u -> motors %3d %3d%s", v->wLeftMotorSpeed, v->wRightMotorSpeed, l, r,
                on ? "" : " (no pad)");
    }
    if (!on) return ERROR_DEVICE_NOT_CONNECTED;
    if (!InterlockedCompareExchange(&xinput_enabled, 0, 0)) {
        pad_rumble(0.0f, 0.0f);
        return ERROR_SUCCESS;
    }
    pad_rumble(low, high);
    return ERROR_SUCCESS;
}

void WINAPI XInputEnable(WINBOOL enable) {
    InterlockedExchange(&xinput_enabled, enable ? 1 : 0);
    if (!enable) pad_rumble(0.0f, 0.0f);
}

DWORD WINAPI XInputGetBatteryInformation(DWORD index, BYTE dev_type, XINPUT_BATTERY_INFORMATION *info) {
    if (index >= XUSER_MAX_COUNT || !info) return ERROR_BAD_ARGUMENTS;
    pad_state s;
    DWORD seq;
    if (index != 0 || !pad_get(&s, &seq)) return ERROR_DEVICE_NOT_CONNECTED;
    if (dev_type == BATTERY_DEVTYPE_GAMEPAD) {
        info->BatteryType = BATTERY_TYPE_UNKNOWN;
        info->BatteryLevel = BATTERY_LEVEL_FULL;
    } else {
        info->BatteryType = BATTERY_TYPE_DISCONNECTED;
        info->BatteryLevel = BATTERY_LEVEL_EMPTY;
    }
    return ERROR_SUCCESS;
}

DWORD WINAPI XInputGetKeystroke(DWORD index, DWORD reserved, PXINPUT_KEYSTROKE keystroke) {
    (void)reserved;
    if ((index >= XUSER_MAX_COUNT && index != XUSER_INDEX_ANY) || !keystroke)
        return ERROR_BAD_ARGUMENTS;
    pad_state s;
    DWORD seq;
    if ((index == 0 || index == XUSER_INDEX_ANY) && pad_get(&s, &seq)) return ERROR_EMPTY;
    return ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetCapabilities(DWORD index, DWORD flags, XINPUT_CAPABILITIES *caps) {
    static LONG last;
    if (index >= XUSER_MAX_COUNT || !caps) return ERROR_BAD_ARGUMENTS;
    pad_state s;
    DWORD seq;
    BOOL on = index == 0 && pad_get(&s, &seq);
    trace("XInputGetCapabilities", &last, index, on ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED);
    if (!on) return ERROR_DEVICE_NOT_CONNECTED;
    (void)flags;  // the 8BitDo is a gamepad, so XINPUT_FLAG_GAMEPAD matches
    ZeroMemory(caps, sizeof *caps);
    caps->Type = XINPUT_DEVTYPE_GAMEPAD;
    caps->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
    caps->Flags = XINPUT_CAPS_WIRELESS;
    caps->Gamepad.wButtons = 0xf3ff;
    caps->Gamepad.bLeftTrigger = caps->Gamepad.bRightTrigger = 0xff;
    caps->Gamepad.sThumbLX = caps->Gamepad.sThumbLY = (SHORT)0xffc0;
    caps->Gamepad.sThumbRX = caps->Gamepad.sThumbRY = (SHORT)0xffc0;
    caps->Vibration.wLeftMotorSpeed = caps->Vibration.wRightMotorSpeed = 0xff;
    return ERROR_SUCCESS;
}

DWORD WINAPI XInputGetDSoundAudioDeviceGuids(DWORD index, GUID *render, GUID *capture) {
    if (index >= XUSER_MAX_COUNT) return ERROR_BAD_ARGUMENTS;
    pad_state s;
    DWORD seq;
    if (index != 0 || !pad_get(&s, &seq)) return ERROR_DEVICE_NOT_CONNECTED;
    if (render) ZeroMemory(render, sizeof *render);
    if (capture) ZeroMemory(capture, sizeof *capture);
    return ERROR_SUCCESS;
}

// Not XInput: tells gameinput.dll this is padbridge's XInput, and which build.
const char *WINAPI padbridge_version(void) { return PB_WIN_VERSION; }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void *reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(inst);
    else if (reason == DLL_PROCESS_DETACH) pad_stop();
    return TRUE;
}
