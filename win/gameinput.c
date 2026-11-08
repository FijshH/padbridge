// gameinput.dll for Kingdom Come: Deliverance II: tells the game there is an
// Xbox 360 pad, so that it reads it through XInput (xinput.c).
//
// KCD2 finds Xbox pads through Microsoft GameInput (the "GDK wrapper"). Wine's
// GameInput is a stub, so the game falls back to an XInput device that only
// connects on a Steam Deck or with Steam Input active, and never does here. A
// pad that GameInput reports as an Xbox 360 one gets a plain XInput device
// instead, reading user index 0. This GameInput announces one such pad and
// leaves the rest unimplemented; the game uses nothing else of it for that pad.
//
// The interfaces are the GDK's first GameInput API (v0), the one the game was
// built with: IGameInput::RegisterDeviceCallback is its 10th method (vtable
// +0x48) and UnregisterCallback its 14th (+0x68), as the game calls them.
#include <windows.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PB_WIN_VERSION "0.4.0"

#define E_NOTFOUND_ HRESULT_FROM_WIN32(ERROR_NOT_FOUND)
#define GAMEINPUT_E_READING_NOT_FOUND ((HRESULT)0x838A0003)

enum { KIND_GAMEPAD = 0x40000, STATUS_CONNECTED = 0x1, FAMILY_XBOX360 = 2 };

typedef void(CALLBACK *device_callback)(uint64_t token, void *context, void *device, uint64_t timestamp,
                                        uint32_t current_status, uint32_t previous_status);

// --- log (same file as padbridge.dylib and xinput9_1_0.dll) ---

static void gi_log(const char *fmt, ...) {
    static HANDLE f = INVALID_HANDLE_VALUE;
    static int tried;
    if (!tried) {
        tried = 1;
        wchar_t home[MAX_PATH], path[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"WINEHOMEDIR", home, MAX_PATH);
        if (n && n < MAX_PATH) {
            const wchar_t *h = wcsncmp(home, L"\\??\\", 4) ? home : home + 4;
            _snwprintf(path, MAX_PATH, L"%ls\\Library\\Logs\\padbridge.log", h);
            f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        }
    }
    if (f == INVALID_HANDLE_VALUE) return;
    char line[512];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int len = snprintf(line, sizeof line, "%02d:%02d:%02d.%03d [%lu gameinput] ", t.wHour, t.wMinute, t.wSecond,
                       t.wMilliseconds, GetCurrentProcessId());
    va_list ap;
    va_start(ap, fmt);
    len += vsnprintf(line + len, sizeof line - len - 1, fmt, ap);
    va_end(ap);
    if (len > (int)sizeof line - 2) len = sizeof line - 2;
    line[len++] = '\n';
    DWORD w;
    WriteFile(f, line, len, &w, NULL);
}

static uint64_t timestamp_us(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)(c.QuadPart / f.QuadPart * 1000000 + c.QuadPart % f.QuadPart * 1000000 / f.QuadPart);
}

// --- the pad: IGameInputDevice ---

// GameInputDeviceInfo (v0). The game reads vendorId (+4), deviceId (+0x20) and
// deviceFamily (+0x60), and keeps a pointer to deviceId: this lives forever.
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

typedef struct { const void *vtbl; } object;

static HRESULT WINAPI dev_QueryInterface(object *o, REFIID iid, void **out) {
    // The game doesn't ask; hand back the object for IUnknown or anything else.
    (void)iid;
    *out = o;
    return S_OK;
}
static ULONG WINAPI obj_AddRef(object *o) { (void)o; return 2; }  // static objects
static ULONG WINAPI obj_Release(object *o) { (void)o; return 1; }
static const void *WINAPI dev_GetDeviceInfo(object *o) { (void)o; return &info; }
static uint32_t WINAPI dev_GetDeviceStatus(object *o) { (void)o; return STATUS_CONNECTED; }
static void WINAPI dev_GetBatteryState(object *o, void *state) { (void)o; if (state) memset(state, 0, 20); }
static HRESULT WINAPI dev_CreateForceFeedbackEffect(object *o, uint32_t motor, const void *params, void **out) {
    (void)o, (void)motor, (void)params;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static BOOLEAN WINAPI dev_IsForceFeedbackMotorPoweredOn(object *o, uint32_t motor) { (void)o, (void)motor; return FALSE; }
static void WINAPI dev_SetForceFeedbackMotorGain(object *o, uint32_t motor, float gain) { (void)o, (void)motor, (void)gain; }
static HRESULT WINAPI dev_SetHapticMotorState(object *o, uint32_t motor, const void *params) {
    (void)o, (void)motor, (void)params;
    return E_NOTIMPL;
}
// The game rumbles this pad through XInputSetState.
static void WINAPI dev_SetRumbleState(object *o, const void *params) { (void)o, (void)params; }
static void WINAPI dev_SetInputSynchronizationState(object *o, BOOLEAN on) { (void)o, (void)on; }
static void WINAPI dev_SendInputSynchronizationHint(object *o) { (void)o; }
static void WINAPI dev_PowerOff(object *o) { (void)o; }
static HRESULT WINAPI dev_CreateRawDeviceReport(object *o, uint32_t id, uint32_t kind, void **out) {
    (void)o, (void)id, (void)kind;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static HRESULT WINAPI dev_GetRawDeviceFeature(object *o, void *report) { (void)o, (void)report; return E_NOTIMPL; }
static HRESULT WINAPI dev_SetRawDeviceFeature(object *o, void *report) { (void)o, (void)report; return E_NOTIMPL; }
static HRESULT WINAPI dev_SendRawDeviceOutput(object *o, void *report) { (void)o, (void)report; return E_NOTIMPL; }
static HRESULT WINAPI dev_SendRawDeviceOutputWithResponse(object *o, void *report, void **response) {
    (void)o, (void)report;
    if (response) *response = NULL;
    return E_NOTIMPL;
}
static HRESULT WINAPI dev_ExecuteRawDeviceIoControl(object *o, uint32_t code, size_t in_size, const void *in,
                                                    size_t out_size, void *out, size_t *out_used) {
    (void)o, (void)code, (void)in_size, (void)in, (void)out_size, (void)out;
    if (out_used) *out_used = 0;
    return E_NOTIMPL;
}
static BOOLEAN WINAPI dev_AcquireExclusiveRawDeviceAccess(object *o, uint64_t timeout) { (void)o, (void)timeout; return FALSE; }
static void WINAPI dev_ReleaseExclusiveRawDeviceAccess(object *o) { (void)o; }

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

// --- IGameInput ---

static volatile LONG64 next_token = 1;

static HRESULT WINAPI gi_QueryInterface(object *o, REFIID iid, void **out) {
    (void)iid;
    *out = o;
    return S_OK;
}
static uint64_t WINAPI gi_GetCurrentTimestamp(object *o) { (void)o; return timestamp_us(); }
static HRESULT WINAPI gi_GetCurrentReading(object *o, uint32_t kind, object *dev, void **out) {
    (void)o, (void)kind, (void)dev;
    if (out) *out = NULL;
    return GAMEINPUT_E_READING_NOT_FOUND;
}
static HRESULT WINAPI gi_GetNextReading(object *o, void *ref, uint32_t kind, object *dev, void **out) {
    (void)o, (void)ref, (void)kind, (void)dev;
    if (out) *out = NULL;
    return GAMEINPUT_E_READING_NOT_FOUND;
}
static HRESULT WINAPI gi_GetPreviousReading(object *o, void *ref, uint32_t kind, object *dev, void **out) {
    (void)o, (void)ref, (void)kind, (void)dev;
    if (out) *out = NULL;
    return GAMEINPUT_E_READING_NOT_FOUND;
}
static HRESULT WINAPI gi_GetTemporalReading(object *o, uint64_t ts, object *dev, void **out) {
    (void)o, (void)ts, (void)dev;
    if (out) *out = NULL;
    return GAMEINPUT_E_READING_NOT_FOUND;
}
static HRESULT WINAPI gi_RegisterReadingCallback(object *o, object *dev, uint32_t kind, float threshold, void *ctx,
                                                 void *cb, uint64_t *token) {
    (void)o, (void)dev, (void)kind, (void)threshold, (void)ctx, (void)cb;
    if (token) *token = 0;
    return E_NOTIMPL;
}

// The one thing the game needs: our pad, announced at once (it asks for a
// blocking enumeration), as a connected Xbox 360 gamepad.
static HRESULT WINAPI gi_RegisterDeviceCallback(object *o, object *dev, uint32_t kind, uint32_t status_filter,
                                                uint32_t enumeration, void *ctx, device_callback cb, uint64_t *token) {
    (void)o, (void)enumeration;
    uint64_t t = (uint64_t)InterlockedIncrement64(&next_token);
    if (token) *token = t;
    BOOL wanted = (!dev || dev == &pad_device) && (kind & KIND_GAMEPAD) && (status_filter & STATUS_CONNECTED);
    gi_log("game registered a device callback (kind %#x, status %#x)%s", kind, status_filter,
           wanted && cb ? ": announcing an Xbox 360 pad" : "");
    if (wanted && cb) cb(t, ctx, &pad_device, timestamp_us(), STATUS_CONNECTED, 0);
    return S_OK;
}
static HRESULT WINAPI gi_RegisterSystemButtonCallback(object *o, object *dev, uint32_t filter, void *ctx, void *cb,
                                                      uint64_t *token) {
    (void)o, (void)dev, (void)filter, (void)ctx, (void)cb;
    if (token) *token = 0;
    return E_NOTIMPL;
}
static HRESULT WINAPI gi_RegisterKeyboardLayoutCallback(object *o, object *dev, void *ctx, void *cb, uint64_t *token) {
    (void)o, (void)dev, (void)ctx, (void)cb;
    if (token) *token = 0;
    return E_NOTIMPL;
}
static void WINAPI gi_StopCallback(object *o, uint64_t token) { (void)o, (void)token; }
static BOOLEAN WINAPI gi_UnregisterCallback(object *o, uint64_t token, uint64_t timeout_us) {
    (void)o, (void)token, (void)timeout_us;
    return TRUE;
}
static HRESULT WINAPI gi_CreateDispatcher(object *o, void **out) {
    (void)o;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static HRESULT WINAPI gi_CreateAggregateDevice(object *o, uint32_t kind, void **out) {
    (void)o, (void)kind;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static HRESULT WINAPI gi_FindDeviceFromId(object *o, const void *id, object **out) {
    (void)o;
    BOOL ours = id && !memcmp(id, info.f.device_id, sizeof info.f.device_id);
    if (out) *out = ours ? &pad_device : NULL;
    return ours ? S_OK : E_NOTFOUND_;
}
static HRESULT WINAPI gi_FindDeviceFromObject(object *o, void *unk, object **out) {
    (void)o, (void)unk;
    if (out) *out = NULL;
    return E_NOTFOUND_;
}
static HRESULT WINAPI gi_FindDeviceFromPlatformHandle(object *o, HANDLE h, object **out) {
    (void)o, (void)h;
    if (out) *out = NULL;
    return E_NOTFOUND_;
}
static HRESULT WINAPI gi_FindDeviceFromPlatformString(object *o, const wchar_t *s, object **out) {
    (void)o, (void)s;
    if (out) *out = NULL;
    return E_NOTFOUND_;
}
static HRESULT WINAPI gi_EnableOemDeviceSupport(object *o, uint16_t vid, uint16_t pid, uint8_t iface, uint8_t coll) {
    (void)o, (void)vid, (void)pid, (void)iface, (void)coll;
    return S_OK;
}
static void WINAPI gi_SetFocusPolicy(object *o, uint32_t policy) { (void)o, (void)policy; }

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
        info.f.vendor_id = 0x045e;  // Microsoft Xbox 360 Controller
        info.f.product_id = 0x028e;
        info.f.revision = 0x0114;
        info.f.usage_page = 0x01;
        info.f.usage_id = 0x05;
        memcpy(info.f.device_id, "padbridge 8BitDo Ultimate C 2.4G", 32);
        memcpy(info.f.device_root_id, info.f.device_id, 32);
        info.f.device_family = FAMILY_XBOX360;
        info.f.supported_input = KIND_GAMEPAD;
        info.f.supported_rumble_motors = 0x3;  // low and high frequency
    }
    return TRUE;
}
