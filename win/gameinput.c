// gameinput.dll for Kingdom Come: Deliverance II: the game's Microsoft
// GameInput, serving the 8BitDo as an Xbox One/Series pad.
//
// KCD2 finds Xbox pads through GameInput (its "GDK wrapper"). Wine's GameInput is
// a stub, so the game falls back to an XInput device that only connects on a
// Steam Deck or with Steam Input active, and never does here. With a working
// GameInput, KCD2 gives each pad it announces its own device:
// - an Xbox 360-family pad gets a plain XInput device. That reads fine, but it
//   never becomes the game's "current" input device, and the game's haptics
//   (doors, hits, riding: its old-school haptics synthesizer) only ever play on
//   the current device, so such a pad gets no vibration at all.
// - any other gamepad gets its GameInput device (CGDKInputDevice). It reads the
//   pad with GetCurrentReading/GetGamepadState every frame, becomes current as
//   it is used, and plays the haptics through SetRumbleState.
// So the pad is announced as an Xbox One/Series pad. Its readings come from
// padbridge's XInput (xinput9_1_0.dll, which reads the 8BitDo's raw HID device),
// and its rumble goes back there.
//
// The interfaces are the GDK's first GameInput API (v0), the one the game was
// built with, at the vtable slots the game calls: IGameInput::GetCurrentReading
// +0x20, RegisterDeviceCallback +0x48, UnregisterCallback +0x68;
// IGameInputReading::GetInputKind +0x18, GetGamepadState +0xb0;
// IGameInputDevice::GetDeviceInfo +0x18, SetRumbleState +0x50.
#include <windows.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <xinput.h>

#define PB_WIN_VERSION "0.6.0"

#define E_NOTFOUND_ HRESULT_FROM_WIN32(ERROR_NOT_FOUND)
#define GAMEINPUT_E_READING_NOT_FOUND ((HRESULT)0x838A0003)

enum { KIND_GAMEPAD = 0x40000, STATUS_CONNECTED = 0x1, FAMILY_XBOXONE = 1 };

typedef void(CALLBACK *device_callback)(uint64_t token, void *context, void *device, uint64_t timestamp,
                                        uint32_t current_status, uint32_t previous_status);

// --- log (same file as padbridge.dylib and xinput9_1_0.dll) ---

// padbridge.conf's "log" (0 off, 1 events, 2 detail) and "trigger_rumble"
// (0-100 percent; how strongly Xbox Series trigger haptics blend into the
// 8BitDo's grip motors, default 100).
static int log_level = 1;
static int trigger_rumble = 100;
static HANDLE log_file = INVALID_HANDLE_VALUE;

static BOOL CALLBACK open_log(INIT_ONCE *once, void *param, void **ctx) {
    (void)once, (void)param, (void)ctx;
    wchar_t home[MAX_PATH], path[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"WINEHOMEDIR", home, MAX_PATH);
    if (!n || n >= MAX_PATH) return TRUE;
    const wchar_t *h = wcsncmp(home, L"\\??\\", 4) ? home : home + 4;
    _snwprintf(path, MAX_PATH, L"%ls\\.config\\padbridge\\padbridge.conf", h);
    FILE *conf = _wfopen(path, L"r");
    if (conf) {
        char line[256];
        while (fgets(line, sizeof line, conf)) {
            char key[64], val[128];
            char *hash = strchr(line, '#');
            if (hash) *hash = 0;
            if (sscanf(line, " %63[a-z_0-9] = %127s", key, val) != 2) continue;
            int v = atoi(val);
            if (!strcmp(key, "log")) log_level = v < 0 ? 0 : v;
            else if (!strcmp(key, "trigger_rumble")) trigger_rumble = v < 0 ? 0 : v > 100 ? 100 : v;
        }
        fclose(conf);
    }
    if (log_level <= 0) return TRUE;
    _snwprintf(path, MAX_PATH, L"%ls\\Library\\Logs\\padbridge.log", h);
    log_file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    return TRUE;
}

static void ensure_config(void) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, open_log, NULL, NULL);
}

static void gi_logv(int level, const char *fmt, va_list ap) {
    ensure_config();
    if (log_level < level || log_file == INVALID_HANDLE_VALUE) return;
    char line[512];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int len = snprintf(line, sizeof line, "%02d:%02d:%02d.%03d [%lu gameinput] ", t.wHour, t.wMinute, t.wSecond,
                       t.wMilliseconds, GetCurrentProcessId());
    len += vsnprintf(line + len, sizeof line - len - 1, fmt, ap);
    if (len > (int)sizeof line - 2) len = sizeof line - 2;
    line[len++] = '\n';
    DWORD w;
    WriteFile(log_file, line, len, &w, NULL);
}

// Events: what the game set up, what failed.
static void gi_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void gi_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    gi_logv(1, fmt, ap);
    va_end(ap);
}

// log = 2: what the game does with the pad while playing.
static void gi_detail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void gi_detail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    gi_logv(2, fmt, ap);
    va_end(ap);
}

// The first call to each GameInput method, logged once: what the game uses of
// GameInput, for when a game update starts relying on something stubbed here.
#define CALLED(name)                                                   \
    do {                                                               \
        static LONG once;                                              \
        if (!InterlockedExchange(&once, 1)) gi_log("game called " name); \
    } while (0)

static uint64_t timestamp_us(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)(c.QuadPart / f.QuadPart * 1000000 + c.QuadPart % f.QuadPart * 1000000 / f.QuadPart);
}

// --- the pad: IGameInputDevice ---

// GameInputDeviceInfo (v0). The game reads vendorId (+4), deviceId (+0x20),
// deviceFamily (+0x60), supportedInput (+0x68, which makes it a gamepad), the
// controller axis/button/switch counts and arrays (left empty: the gamepad
// reading carries everything) and gamepadInfo (+0x100), and keeps a pointer to
// deviceId: this lives forever.
static union {
    uint8_t bytes[1024];
    struct {
        uint32_t info_size;
        uint16_t vendor_id, product_id, revision;
        uint8_t interface_number, collection_number;
        uint16_t usage_page, usage_id;
        uint16_t hardware_version[4], firmware_version[4];
        uint8_t device_id[32];       // +0x20
        uint8_t device_root_id[32];  // +0x40
        uint32_t device_family;      // +0x60
        uint32_t capabilities;
        uint32_t supported_input;
        uint32_t supported_rumble_motors;
    } f;
} info;

// GameInputGamepadInfo (v0): the label of each gamepad button, Menu, View, A, B,
// X, Y, D-pad up/down/left/right, left/right shoulder, left/right stick click.
// KCD2 only checks that the device has one (GameInputDeviceInfo.gamepadInfo,
// +0x100): without it, its GameInput device creates none of its gamepad buttons
// and axes, and drops every reading.
static const int32_t gamepad_info[14] = {4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 18, 17, 20};

typedef struct { const void *vtbl; } object;

static HRESULT WINAPI dev_QueryInterface(object *o, REFIID iid, void **out) { CALLED("IGameInputDevice::QueryInterface");
    // The game doesn't ask; hand back the object for IUnknown or anything else.
    (void)iid;
    *out = o;
    return S_OK;
}
static ULONG WINAPI obj_AddRef(object *o) { CALLED("IUnknown::AddRef"); (void)o; return 2; }  // static objects
static ULONG WINAPI obj_Release(object *o) { CALLED("IUnknown::Release"); (void)o; return 1; }
static const void *WINAPI dev_GetDeviceInfo(object *o) { CALLED("IGameInputDevice::GetDeviceInfo"); (void)o; return &info; }
static uint32_t WINAPI dev_GetDeviceStatus(object *o) { CALLED("IGameInputDevice::GetDeviceStatus"); (void)o; return STATUS_CONNECTED; }
static void WINAPI dev_GetBatteryState(object *o, void *state) { CALLED("IGameInputDevice::GetBatteryState"); (void)o; if (state) memset(state, 0, 20); }
static HRESULT WINAPI dev_CreateForceFeedbackEffect(object *o, uint32_t motor, const void *params, void **out) { CALLED("IGameInputDevice::CreateForceFeedbackEffect");
    (void)o, (void)motor, (void)params;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static BOOLEAN WINAPI dev_IsForceFeedbackMotorPoweredOn(object *o, uint32_t motor) { CALLED("IGameInputDevice::IsForceFeedbackMotorPoweredOn"); (void)o, (void)motor; return FALSE; }
static void WINAPI dev_SetForceFeedbackMotorGain(object *o, uint32_t motor, float gain) { CALLED("IGameInputDevice::SetForceFeedbackMotorGain"); (void)o, (void)motor, (void)gain; }
static HRESULT WINAPI dev_SetHapticMotorState(object *o, uint32_t motor, const void *params) { CALLED("IGameInputDevice::SetHapticMotorState");
    (void)o, (void)motor, (void)params;
    return E_NOTIMPL;
}
// padbridge's XInput, which owns the pad: the game imports xinput9_1_0.dll, so
// it is loaded already; a test program may need it loaded.
typedef DWORD(WINAPI *xinput_get_state_fn)(DWORD, XINPUT_STATE *);
typedef DWORD(WINAPI *xinput_set_state_fn)(DWORD, XINPUT_VIBRATION *);
static xinput_get_state_fn xinput_get_state;
static xinput_set_state_fn xinput_set_state;

static BOOL CALLBACK find_xinput(INIT_ONCE *once, void *param, void **ctx) {
    (void)once, (void)param, (void)ctx;
    HMODULE x = GetModuleHandleW(L"xinput9_1_0.dll");
    if (!x) x = LoadLibraryW(L"xinput9_1_0.dll");
    if (x) {
        xinput_get_state = (xinput_get_state_fn)(void *)GetProcAddress(x, "XInputGetState");
        xinput_set_state = (xinput_set_state_fn)(void *)GetProcAddress(x, "XInputSetState");
    }
    if (!xinput_get_state || !xinput_set_state) {
        gi_log("padbridge's xinput9_1_0.dll not found: no pad");
        return TRUE;
    }
    // If the prefix lacks the DLL override for xinput9_1_0, Wine loads its own
    // in place of padbridge's (under padbridge's file name, so the path tells
    // nothing). Wine's has no 8BitDo and the pad would just never move, so say
    // so; and a different padbridge version means a partial install.
    typedef const char *(WINAPI *version_fn)(void);
    version_fn version = (version_fn)(void *)GetProcAddress(x, "padbridge_version");
    if (!version)
        gi_log("xinput9_1_0.dll is not padbridge %s: Wine's own (its DLL override is missing; no pad) or an older "
               "padbridge's; run padbridge-mode xbox", PB_WIN_VERSION);
    else if (strcmp(version(), PB_WIN_VERSION))
        gi_log("xinput9_1_0.dll is padbridge %s, this is %s: run padbridge-mode xbox", version(), PB_WIN_VERSION);
    return TRUE;
}

static BOOL have_xinput(void) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, find_xinput, NULL, NULL);
    return xinput_get_state && xinput_set_state;
}

// GameInputRumbleParams (v0): low frequency, high frequency, left trigger,
// right trigger, each 0-1. The 8BitDo has no trigger motors, yet KCD2 sends
// major gameplay effects there (sword clash ring, clinch, blacksmithing
// shudder, whetstone, lockpicking, crossbow snap). Screen-blending trigger
// channels into the grip motors preserves those effects without clipping or
// washing out normal grip rumble.
static float clamp01(float x) { return !(x > 0.0f) ? 0.0f : x > 1.0f ? 1.0f : x; }

static void WINAPI dev_SetRumbleState(object *o, const float *params) {
    CALLED("IGameInputDevice::SetRumbleState");
    (void)o;
    ensure_config();
    static SRWLOCK rumble_log_lock = SRWLOCK_INIT;
    static float last[4] = {-1, -1, -1, -1};
    static LONG logged;  // the first 200 changes: enough to see what the game does, no flood
    float p[4] = {0, 0, 0, 0};
    if (params) memcpy(p, params, sizeof p);
    for (int i = 0; i < 4; i++) p[i] = clamp01(p[i]);
    BOOL log_it = FALSE;
    AcquireSRWLockExclusive(&rumble_log_lock);
    if (memcmp(p, last, sizeof p)) {
        memcpy(last, p, sizeof p);
        if (logged < 200) {
            logged++;
            log_it = TRUE;
        }
    }
    ReleaseSRWLockExclusive(&rumble_log_lock);
    if (log_it)
        gi_detail("game rumble (GameInput) low %.3f high %.3f triggers %.3f %.3f", p[0], p[1], p[2], p[3]);
    if (!have_xinput()) return;
    float lo = p[0], hi = p[1];
    if (trigger_rumble > 0 && (p[2] > 0.0f || p[3] > 0.0f)) {
        float s = trigger_rumble / 100.0f;
        float tl = clamp01(s * (0.35f * p[2] + 0.15f * p[3]));
        float th = clamp01(s * (0.25f * p[2] + 0.45f * p[3]));
        lo = lo + (1.0f - lo) * tl;
        hi = hi + (1.0f - hi) * th;
    }
    XINPUT_VIBRATION vib = {
        (WORD)(clamp01(lo) * 65535.0f + 0.5f),
        (WORD)(clamp01(hi) * 65535.0f + 0.5f),
    };
    xinput_set_state(0, &vib);
}
static void WINAPI dev_SetInputSynchronizationState(object *o, BOOLEAN on) { CALLED("IGameInputDevice::SetInputSynchronizationState"); (void)o, (void)on; }
static void WINAPI dev_SendInputSynchronizationHint(object *o) { CALLED("IGameInputDevice::SendInputSynchronizationHint"); (void)o; }
static void WINAPI dev_PowerOff(object *o) { CALLED("IGameInputDevice::PowerOff"); (void)o; }
static HRESULT WINAPI dev_CreateRawDeviceReport(object *o, uint32_t id, uint32_t kind, void **out) { CALLED("IGameInputDevice::CreateRawDeviceReport");
    (void)o, (void)id, (void)kind;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static HRESULT WINAPI dev_GetRawDeviceFeature(object *o, void *report) { CALLED("IGameInputDevice::GetRawDeviceFeature"); (void)o, (void)report; return E_NOTIMPL; }
static HRESULT WINAPI dev_SetRawDeviceFeature(object *o, void *report) { CALLED("IGameInputDevice::SetRawDeviceFeature"); (void)o, (void)report; return E_NOTIMPL; }
static HRESULT WINAPI dev_SendRawDeviceOutput(object *o, void *report) { CALLED("IGameInputDevice::SendRawDeviceOutput"); (void)o, (void)report; return E_NOTIMPL; }
static HRESULT WINAPI dev_SendRawDeviceOutputWithResponse(object *o, void *report, void **response) { CALLED("IGameInputDevice::SendRawDeviceOutputWithResponse");
    (void)o, (void)report;
    if (response) *response = NULL;
    return E_NOTIMPL;
}
static HRESULT WINAPI dev_ExecuteRawDeviceIoControl(object *o, uint32_t code, size_t in_size, const void *in,
                                                    size_t out_size, void *out, size_t *out_used) { CALLED("IGameInputDevice::ExecuteRawDeviceIoControl");
    (void)o, (void)code, (void)in_size, (void)in, (void)out_size, (void)out;
    if (out_used) *out_used = 0;
    return E_NOTIMPL;
}
static BOOLEAN WINAPI dev_AcquireExclusiveRawDeviceAccess(object *o, uint64_t timeout) { CALLED("IGameInputDevice::AcquireExclusiveRawDeviceAccess"); (void)o, (void)timeout; return FALSE; }
static void WINAPI dev_ReleaseExclusiveRawDeviceAccess(object *o) { CALLED("IGameInputDevice::ReleaseExclusiveRawDeviceAccess"); (void)o; }

static const void *const device_vtbl[] = {
    dev_QueryInterface, obj_AddRef, obj_Release,
    dev_GetDeviceInfo, dev_GetDeviceStatus, dev_GetBatteryState,
    dev_CreateForceFeedbackEffect, dev_IsForceFeedbackMotorPoweredOn, dev_SetForceFeedbackMotorGain,
    dev_SetHapticMotorState, dev_SetRumbleState, dev_SetInputSynchronizationState,
    dev_SendInputSynchronizationHint, dev_PowerOff, dev_CreateRawDeviceReport,
    dev_GetRawDeviceFeature, dev_SetRawDeviceFeature, dev_SendRawDeviceOutput,
    dev_SendRawDeviceOutputWithResponse, dev_ExecuteRawDeviceIoControl,
    dev_AcquireExclusiveRawDeviceAccess, dev_ReleaseExclusiveRawDeviceAccess,
};
static object pad_device = {device_vtbl};

// --- readings: IGameInputReading ---

// One snapshot of the pad, made by GetCurrentReading and freed on its last
// Release. GameInputGamepadState (v0): buttons, then left and right trigger
// (0-1), left stick X and Y, right stick X and Y (-1-1, up positive).
typedef struct {
    const void *vtbl;
    LONG refs;
    uint64_t timestamp, sequence;
    struct {
        uint32_t buttons;
        float left_trigger, right_trigger, left_x, left_y, right_x, right_y;
    } gamepad;
} reading;

enum {  // GameInputGamepadButtons
    GP_MENU = 0x1, GP_VIEW = 0x2, GP_A = 0x4, GP_B = 0x8, GP_X = 0x10, GP_Y = 0x20,
    GP_UP = 0x40, GP_DOWN = 0x80, GP_LEFT = 0x100, GP_RIGHT = 0x200,
    GP_LB = 0x400, GP_RB = 0x800, GP_L3 = 0x1000, GP_R3 = 0x2000,
};

// Counted for reading_stats() below.
static volatile LONG reading_calls, gamepad_calls, readings_failed;
static volatile LONG last_buttons;

static HRESULT WINAPI rd_QueryInterface(reading *r, REFIID iid, void **out) {
    CALLED("IGameInputReading::QueryInterface");
    (void)iid;
    InterlockedIncrement(&r->refs);
    *out = r;
    return S_OK;
}
static ULONG WINAPI rd_AddRef(reading *r) { return (ULONG)InterlockedIncrement(&r->refs); }
static ULONG WINAPI rd_Release(reading *r) {
    LONG n = InterlockedDecrement(&r->refs);
    if (!n) HeapFree(GetProcessHeap(), 0, r);
    return (ULONG)n;
}
static uint32_t WINAPI rd_GetInputKind(reading *r) { (void)r; return KIND_GAMEPAD; }
static uint64_t WINAPI rd_GetSequenceNumber(reading *r, uint32_t kind) { CALLED("IGameInputReading::GetSequenceNumber"); (void)kind; return r->sequence; }
static uint64_t WINAPI rd_GetTimestamp(reading *r) { CALLED("IGameInputReading::GetTimestamp"); return r->timestamp; }
static void WINAPI rd_GetDevice(reading *r, object **out) { CALLED("IGameInputReading::GetDevice"); (void)r; if (out) *out = &pad_device; }
static BOOLEAN WINAPI rd_GetRawReport(reading *r, void **out) { CALLED("IGameInputReading::GetRawReport"); (void)r; if (out) *out = NULL; return FALSE; }
static uint32_t WINAPI rd_GetCount(reading *r) { CALLED("IGameInputReading::Get*Count"); (void)r; return 0; }
static uint32_t WINAPI rd_GetArray(reading *r, uint32_t count, void *out) { CALLED("IGameInputReading::Get*State (array)"); (void)r, (void)count, (void)out; return 0; }
static BOOLEAN WINAPI rd_GetOther(reading *r, void *out) { CALLED("IGameInputReading::Get*State (not gamepad)"); (void)r, (void)out; return FALSE; }
static BOOLEAN WINAPI rd_GetGamepadState(reading *r, void *out) {
    InterlockedIncrement(&gamepad_calls);
    if (!out) return FALSE;
    memcpy(out, &r->gamepad, sizeof r->gamepad);
    return TRUE;
}

static const void *const reading_vtbl[] = {
    rd_QueryInterface, rd_AddRef, rd_Release,
    rd_GetInputKind, rd_GetSequenceNumber, rd_GetTimestamp, rd_GetDevice, rd_GetRawReport,
    rd_GetCount, rd_GetArray,       // controller axes
    rd_GetCount, rd_GetArray,       // controller buttons
    rd_GetCount, rd_GetArray,       // controller switches
    rd_GetCount, rd_GetArray,       // keys
    rd_GetOther,                    // mouse
    rd_GetCount, rd_GetArray,       // touch
    rd_GetOther, rd_GetOther, rd_GetOther,  // motion, arcade stick, flight stick
    rd_GetGamepadState,             // +0xb0
    rd_GetOther, rd_GetOther,       // racing wheel, UI navigation
};
_Static_assert(sizeof reading_vtbl / sizeof *reading_vtbl == 25, "IGameInputReading v0 has 25 methods");

static float stick(SHORT v) { return v < -32767 ? -1.0f : v / 32767.0f; }

// For the first minute of readings, a line every 5 s: how often the game asked
// for a reading and for its gamepad state, and what it got. Enough to tell "the
// game stopped asking" from "it asks and ignores the answers".

static void reading_stats(void) {
    static volatile LONG64 next_us;
    static volatile LONG lines;
    uint64_t now = timestamp_us();
    LONG64 due = next_us;
    if (!due) {
        InterlockedCompareExchange64(&next_us, (LONG64)now + 5000000, 0);
        return;
    }
    if ((LONG64)now < due || lines >= 12) return;
    if (InterlockedCompareExchange64(&next_us, (LONG64)now + 5000000, due) != due) return;
    InterlockedIncrement(&lines);
    gi_detail("last 5 s: %ld GetCurrentReading (%ld without a pad), %ld GetGamepadState, buttons now %#lx",
           InterlockedExchange(&reading_calls, 0), InterlockedExchange(&readings_failed, 0),
           InterlockedExchange(&gamepad_calls, 0), last_buttons);
}

// The pad as a gamepad reading, from padbridge's XInput. When XInput has no
// pad (none found yet, or it went away with keep_alive = 0), the reading is a
// centred pad with nothing pressed, not a failure: on a failed
// GetCurrentReading KCD2 skips its update and keeps every button and axis as
// it last saw them, so a stick held as the dongle was pulled would stay held.
// The announced pad stays connected to the game either way.
static HRESULT current_reading(reading **out) {
    XINPUT_STATE st;
    if (!have_xinput() || xinput_get_state(0, &st) != ERROR_SUCCESS) {
        InterlockedIncrement(&readings_failed);
        memset(&st, 0, sizeof st);
    }
    reading *r = HeapAlloc(GetProcessHeap(), 0, sizeof *r);
    if (!r) return E_OUTOFMEMORY;
    static const struct { WORD x; uint32_t g; } map[] = {
        {XINPUT_GAMEPAD_START, GP_MENU}, {XINPUT_GAMEPAD_BACK, GP_VIEW},
        {XINPUT_GAMEPAD_A, GP_A}, {XINPUT_GAMEPAD_B, GP_B}, {XINPUT_GAMEPAD_X, GP_X}, {XINPUT_GAMEPAD_Y, GP_Y},
        {XINPUT_GAMEPAD_DPAD_UP, GP_UP}, {XINPUT_GAMEPAD_DPAD_DOWN, GP_DOWN},
        {XINPUT_GAMEPAD_DPAD_LEFT, GP_LEFT}, {XINPUT_GAMEPAD_DPAD_RIGHT, GP_RIGHT},
        {XINPUT_GAMEPAD_LEFT_SHOULDER, GP_LB}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, GP_RB},
        {XINPUT_GAMEPAD_LEFT_THUMB, GP_L3}, {XINPUT_GAMEPAD_RIGHT_THUMB, GP_R3},
    };
    uint32_t b = 0;
    for (unsigned i = 0; i < sizeof map / sizeof *map; i++)
        if (st.Gamepad.wButtons & map[i].x) b |= map[i].g;
    r->vtbl = reading_vtbl;
    r->refs = 1;
    r->timestamp = timestamp_us();
    r->sequence = st.dwPacketNumber;
    r->gamepad.buttons = b;
    InterlockedExchange(&last_buttons, (LONG)b);
    r->gamepad.left_trigger = st.Gamepad.bLeftTrigger / 255.0f;
    r->gamepad.right_trigger = st.Gamepad.bRightTrigger / 255.0f;
    r->gamepad.left_x = stick(st.Gamepad.sThumbLX);
    r->gamepad.left_y = stick(st.Gamepad.sThumbLY);
    r->gamepad.right_x = stick(st.Gamepad.sThumbRX);
    r->gamepad.right_y = stick(st.Gamepad.sThumbRY);
    *out = r;
    return S_OK;
}

// --- IGameInput ---

static volatile LONG64 next_token = 1;

static HRESULT WINAPI gi_QueryInterface(object *o, REFIID iid, void **out) { CALLED("IGameInput::QueryInterface");
    (void)iid;
    *out = o;
    return S_OK;
}
static uint64_t WINAPI gi_GetCurrentTimestamp(object *o) { CALLED("IGameInput::GetCurrentTimestamp"); (void)o; return timestamp_us(); }
// The game asks for its pad's gamepad reading every frame.
static HRESULT WINAPI gi_GetCurrentReading(object *o, uint32_t kind, object *dev, reading **out) {
    CALLED("IGameInput::GetCurrentReading");
    (void)o;
    InterlockedIncrement(&reading_calls);
    reading_stats();
    if ((dev && dev != &pad_device) || !(kind & KIND_GAMEPAD)) {
        static LONG once;
        if (!InterlockedExchange(&once, 1)) gi_log("GetCurrentReading for kind %#x, device %p: not ours", kind, (void *)dev);
    }
    if (!out) return E_POINTER;
    *out = NULL;
    if ((dev && dev != &pad_device) || !(kind & KIND_GAMEPAD)) return GAMEINPUT_E_READING_NOT_FOUND;
    return current_reading(out);
}
static HRESULT WINAPI gi_GetNextReading(object *o, void *ref, uint32_t kind, object *dev, void **out) { CALLED("IGameInput::GetNextReading");
    (void)o, (void)ref, (void)kind, (void)dev;
    if (out) *out = NULL;
    return GAMEINPUT_E_READING_NOT_FOUND;
}
static HRESULT WINAPI gi_GetPreviousReading(object *o, void *ref, uint32_t kind, object *dev, void **out) { CALLED("IGameInput::GetPreviousReading");
    (void)o, (void)ref, (void)kind, (void)dev;
    if (out) *out = NULL;
    return GAMEINPUT_E_READING_NOT_FOUND;
}
static HRESULT WINAPI gi_GetTemporalReading(object *o, uint64_t ts, object *dev, void **out) { CALLED("IGameInput::GetTemporalReading");
    (void)o, (void)ts, (void)dev;
    if (out) *out = NULL;
    return GAMEINPUT_E_READING_NOT_FOUND;
}
static HRESULT WINAPI gi_RegisterReadingCallback(object *o, object *dev, uint32_t kind, float threshold, void *ctx,
                                                 void *cb, uint64_t *token) { CALLED("IGameInput::RegisterReadingCallback");
    (void)o, (void)dev, (void)kind, (void)threshold, (void)ctx, (void)cb;
    if (token) *token = 0;
    return E_NOTIMPL;
}

// Our pad, announced at once (the game asks for a blocking enumeration) as a
// connected Xbox One/Series gamepad.
static HRESULT WINAPI gi_RegisterDeviceCallback(object *o, object *dev, uint32_t kind, uint32_t status_filter,
                                                uint32_t enumeration, void *ctx, device_callback cb, uint64_t *token) { CALLED("IGameInput::RegisterDeviceCallback");
    (void)o, (void)enumeration;
    uint64_t t = (uint64_t)InterlockedIncrement64(&next_token);
    if (token) *token = t;
    BOOL wanted = (!dev || dev == &pad_device) && (kind & KIND_GAMEPAD) && (status_filter & STATUS_CONNECTED);
    gi_log("game registered a device callback (kind %#x, status %#x)%s", kind, status_filter,
           wanted && cb ? ": announcing an Xbox pad" : "");
    if (wanted && cb) cb(t, ctx, &pad_device, timestamp_us(), STATUS_CONNECTED, 0);
    return S_OK;
}
static HRESULT WINAPI gi_RegisterSystemButtonCallback(object *o, object *dev, uint32_t filter, void *ctx, void *cb,
                                                      uint64_t *token) { CALLED("IGameInput::RegisterSystemButtonCallback");
    (void)o, (void)dev, (void)filter, (void)ctx, (void)cb;
    if (token) *token = 0;
    return E_NOTIMPL;
}
static HRESULT WINAPI gi_RegisterKeyboardLayoutCallback(object *o, object *dev, void *ctx, void *cb, uint64_t *token) { CALLED("IGameInput::RegisterKeyboardLayoutCallback");
    (void)o, (void)dev, (void)ctx, (void)cb;
    if (token) *token = 0;
    return E_NOTIMPL;
}
static void WINAPI gi_StopCallback(object *o, uint64_t token) { CALLED("IGameInput::StopCallback"); (void)o, (void)token; }
static BOOLEAN WINAPI gi_UnregisterCallback(object *o, uint64_t token, uint64_t timeout_us) { CALLED("IGameInput::UnregisterCallback");
    (void)o, (void)token, (void)timeout_us;
    return TRUE;
}
static HRESULT WINAPI gi_CreateDispatcher(object *o, void **out) { CALLED("IGameInput::CreateDispatcher");
    (void)o;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static HRESULT WINAPI gi_CreateAggregateDevice(object *o, uint32_t kind, void **out) { CALLED("IGameInput::CreateAggregateDevice");
    (void)o, (void)kind;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static HRESULT WINAPI gi_FindDeviceFromId(object *o, const void *id, object **out) { CALLED("IGameInput::FindDeviceFromId");
    (void)o;
    BOOL ours = id && !memcmp(id, info.f.device_id, sizeof info.f.device_id);
    if (out) *out = ours ? &pad_device : NULL;
    return ours ? S_OK : E_NOTFOUND_;
}
static HRESULT WINAPI gi_FindDeviceFromObject(object *o, void *unk, object **out) { CALLED("IGameInput::FindDeviceFromObject");
    (void)o, (void)unk;
    if (out) *out = NULL;
    return E_NOTFOUND_;
}
static HRESULT WINAPI gi_FindDeviceFromPlatformHandle(object *o, HANDLE h, object **out) { CALLED("IGameInput::FindDeviceFromPlatformHandle");
    (void)o, (void)h;
    if (out) *out = NULL;
    return E_NOTFOUND_;
}
static HRESULT WINAPI gi_FindDeviceFromPlatformString(object *o, const wchar_t *s, object **out) { CALLED("IGameInput::FindDeviceFromPlatformString");
    (void)o, (void)s;
    if (out) *out = NULL;
    return E_NOTFOUND_;
}
static HRESULT WINAPI gi_EnableOemDeviceSupport(object *o, uint16_t vid, uint16_t pid, uint8_t iface, uint8_t coll) { CALLED("IGameInput::EnableOemDeviceSupport");
    (void)o, (void)vid, (void)pid, (void)iface, (void)coll;
    return S_OK;
}
static void WINAPI gi_SetFocusPolicy(object *o, uint32_t policy) { CALLED("IGameInput::SetFocusPolicy"); (void)o, (void)policy; }

static const void *const gameinput_vtbl[] = {
    gi_QueryInterface, obj_AddRef, obj_Release,
    gi_GetCurrentTimestamp, gi_GetCurrentReading, gi_GetNextReading, gi_GetPreviousReading,
    gi_GetTemporalReading, gi_RegisterReadingCallback, gi_RegisterDeviceCallback,
    gi_RegisterSystemButtonCallback, gi_RegisterKeyboardLayoutCallback, gi_StopCallback,
    gi_UnregisterCallback, gi_CreateDispatcher, gi_CreateAggregateDevice, gi_FindDeviceFromId,
    gi_FindDeviceFromObject, gi_FindDeviceFromPlatformHandle, gi_FindDeviceFromPlatformString,
    gi_EnableOemDeviceSupport, gi_SetFocusPolicy,
};
_Static_assert(sizeof gameinput_vtbl / sizeof *gameinput_vtbl == 22, "IGameInput v0 has 22 methods");
_Static_assert(sizeof device_vtbl / sizeof *device_vtbl == 22, "IGameInputDevice v0 has 22 methods");
static object gameinput = {gameinput_vtbl};

HRESULT WINAPI GameInputCreate(object **out) {
    if (!out) return E_POINTER;
    *out = &gameinput;
    gi_log("padbridge gameinput %s: GameInputCreate", PB_WIN_VERSION);
    return S_OK;
}

HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out) {
    (void)clsid, (void)iid;
    if (out) *out = NULL;
    return CLASS_E_CLASSNOTAVAILABLE;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void *reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        info.f.info_size = 0x150;
        info.f.vendor_id = 0x045e;  // Microsoft Xbox Series X|S Controller
        info.f.product_id = 0x0b12;
        info.f.revision = 0x0001;
        info.f.usage_page = 0x01;
        info.f.usage_id = 0x05;
        memcpy(info.f.device_id, "padbridge 8BitDo Ultimate C 2.4G", 32);
        memcpy(info.f.device_root_id, info.f.device_id, 32);
        info.f.device_family = FAMILY_XBOXONE;
        info.f.supported_input = KIND_GAMEPAD;
        info.f.supported_rumble_motors = 0x3;  // low and high frequency
        *(const void **)(info.bytes + 0x100) = gamepad_info;
    }
    return TRUE;
}
