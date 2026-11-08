// The 8BitDo, read through its raw HID device from inside the game.
//
// Wine hands a game raw HID access to a pad once winebus is told to
// (HKLM\System\CurrentControlSet\Services\winebus, EnableHidraw = "2DC8:3016");
// the install script sets that. The pad's reports then come straight from
// IOKit through winebus and hidclass, as on Windows. A reader thread keeps the
// latest state; the game asks for it whenever it likes, so nothing has to
// stream at a fixed rate. Rumble is the receiver's vendor output report 0x81.
#include "pad.h"

#include <hidsdi.h>
#include <hidpi.h>
#include <math.h>
#include <setupapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

// rumble_gamma 0.6: see level().
pad_config pad_cfg = {.log = 1, .keep_alive = 1, .strength = 100, .swap_motors = 0, .gamma = 0.6, .floor = 0};

// --- log and config ---

static wchar_t home[MAX_PATH];  // Z:\Users\<you>, from Wine's WINEHOMEDIR
static HANDLE log_file = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION log_cs;

static void find_home(void) {
    wchar_t buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"WINEHOMEDIR", buf, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    const wchar_t *p = buf;
    if (!wcsncmp(p, L"\\??\\", 4)) p += 4;  // an NT path: \??\Z:\Users\you
    wcsncpy(home, p, MAX_PATH - 1);
}

void pad_log(const char *fmt, ...) {
    if (!pad_cfg.log || log_file == INVALID_HANDLE_VALUE) return;
    char line[1024];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = snprintf(line, sizeof line, "%02d:%02d:%02d.%03d [%lu xinput] ", t.wHour, t.wMinute, t.wSecond,
                     t.wMilliseconds, GetCurrentProcessId());
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 2) n = sizeof line - 2;
    line[n++] = '\n';
    DWORD w;
    EnterCriticalSection(&log_cs);
    WriteFile(log_file, line, n, &w, NULL);
    LeaveCriticalSection(&log_cs);
}

static void load_config(void) {
    wchar_t path[MAX_PATH];
    if (!home[0]) return;
    _snwprintf(path, MAX_PATH, L"%ls\\.config\\padbridge\\padbridge.conf", home);
    FILE *f = _wfopen(path, L"r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char key[64], val[128];
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        if (sscanf(line, " %63[a-z_0-9] = %127s", key, val) != 2) continue;
        int num = atoi(val);
        if (!strcmp(key, "log")) pad_cfg.log = num < 0 ? 0 : num;  // as gameinput.dll reads it: below 1 is off
        else if (!strcmp(key, "keep_alive")) pad_cfg.keep_alive = num != 0;
        else if (!strcmp(key, "rumble_strength")) pad_cfg.strength = num < 0 ? 0 : num > 200 ? 200 : num;
        else if (!strcmp(key, "swap_motors")) pad_cfg.swap_motors = num != 0;
        else if (!strcmp(key, "rumble_floor")) pad_cfg.floor = num < 0 ? 0 : num > 200 ? 200 : num;
        else if (!strcmp(key, "rumble_gamma")) {
            // Not a number ("0,6", "nan") keeps the default rather than becoming
            // 0.3, the strongest lift.
            char *end;
            double g = strtod(val, &end);
            if (end != val && !*end && g == g) pad_cfg.gamma = g < 0.3 ? 0.3 : g > 3 ? 3 : g;
        }
    }
    fclose(f);
}

static void open_log(void) {
    wchar_t path[MAX_PATH];
    if (!home[0] || !pad_cfg.log) return;
    _snwprintf(path, MAX_PATH, L"%ls\\Library\\Logs\\padbridge.log", home);
    log_file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

// --- state ---

static SRWLOCK state_lock = SRWLOCK_INIT;
static pad_state state = {.hat = 8, .lx = 127, .ly = 127, .rx = 127, .ry = 127};
static DWORD state_seq;
static BOOL present, ever_seen;

static const pad_state centred = {.hat = 8, .lx = 127, .ly = 127, .rx = 127, .ry = 127};  // static: padding zeroed

static void set_state(const pad_state *s) {
    AcquireSRWLockExclusive(&state_lock);
    if (memcmp(&state, s, sizeof state)) {
        state = *s;
        state_seq++;
    }
    ReleaseSRWLockExclusive(&state_lock);
}

BOOL pad_get(pad_state *out, DWORD *seq) {
    pad_start();
    AcquireSRWLockShared(&state_lock);
    BOOL on = present || (ever_seen && pad_cfg.keep_alive);
    *out = state;
    *seq = state_seq;
    ReleaseSRWLockShared(&state_lock);
    return on;
}

// --- device ---

// The write handle, used by the rumble thread; swapped under write_lock.
static SRWLOCK write_lock = SRWLOCK_INIT;
static HANDLE write_dev = INVALID_HANDLE_VALUE;
static DWORD out_len;            // the device's output report length, ID included
static DWORD device_generation;  // bumped on every (re)open, under write_lock

static HANDLE open_dev(const wchar_t *path, DWORD access) {
    return CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

// The 8BitDo's own gamepad interface: not Wine's XInput copy of it (IG_, XI_),
// and with the receiver's 64-byte reports.
static HANDLE find_pad(DWORD *in_len, DWORD *o_len, wchar_t *found, size_t found_len) {
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsW(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    HANDLE dev = INVALID_HANDLE_VALUE;
    SP_DEVICE_INTERFACE_DATA iface = {.cbSize = sizeof iface};
    for (DWORD i = 0; dev == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(set, NULL, &guid, i, &iface); i++) {
        union {
            SP_DEVICE_INTERFACE_DETAIL_DATA_W d;
            char buf[sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) + MAX_PATH * sizeof(wchar_t)];
        } detail;
        detail.d.cbSize = sizeof detail.d;
        if (!SetupDiGetDeviceInterfaceDetailW(set, &iface, &detail.d, sizeof detail, NULL, NULL)) continue;
        const wchar_t *path = detail.d.DevicePath;
        wchar_t lower[MAX_PATH];
        size_t n = wcslen(path);
        if (n >= MAX_PATH) continue;
        for (size_t k = 0; k <= n; k++) lower[k] = towlower(path[k]);
        if (!wcsstr(lower, L"vid_2dc8&pid_3016") || wcsstr(lower, L"&ig_") || wcsstr(lower, L"&xi_")) continue;
        HANDLE h = open_dev(path, GENERIC_READ | GENERIC_WRITE);
        if (h == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES attr = {.Size = sizeof attr};
        PHIDP_PREPARSED_DATA pp;
        HIDP_CAPS caps;
        BOOL ok = HidD_GetAttributes(h, &attr) && attr.VendorID == PAD_VID && attr.ProductID == PAD_PID &&
                  HidD_GetPreparsedData(h, &pp);
        if (ok) {
            ok = HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS && caps.UsagePage == 1 && caps.Usage == 5 &&
                 caps.InputReportByteLength >= 10 && caps.OutputReportByteLength >= 8;
            HidD_FreePreparsedData(pp);
        }
        if (!ok) {
            CloseHandle(h);
            continue;
        }
        dev = h;
        *in_len = caps.InputReportByteLength;
        *o_len = caps.OutputReportByteLength;
        wcsncpy(found, path, found_len - 1);
    }
    SetupDiDestroyDeviceInfoList(set);
    return dev;
}

static void parse(const uint8_t *r, DWORD len) {
    if (len < 10 || r[0] != 0x01) return;  // report 2 is the receiver's, nothing for us
    pad_state s;
    memset(&s, 0, sizeof s);  // padding too: states are compared with memcmp
    s.buttons = (uint16_t)((r[1] | r[2] << 8) & 0x7fff);
    s.hat = (uint8_t)((r[3] & 0x0f) > 7 ? 8 : (r[3] & 0x0f));
    s.lx = r[4], s.ly = r[5], s.rx = r[6], s.ry = r[7];
    s.rt = r[8], s.lt = r[9];
    set_state(&s);
}

static void lose_device(HANDLE rd) {
    CloseHandle(rd);
    AcquireSRWLockExclusive(&write_lock);
    if (write_dev != INVALID_HANDLE_VALUE) CloseHandle(write_dev);
    write_dev = INVALID_HANDLE_VALUE;
    ReleaseSRWLockExclusive(&write_lock);
    AcquireSRWLockExclusive(&state_lock);
    present = FALSE;
    if (memcmp(&state, &centred, sizeof state)) state = centred, state_seq++;  // nothing held while away
    ReleaseSRWLockExclusive(&state_lock);
    // With keep_alive off, XInputSetState refuses the game's rumble while the
    // pad is away, so a game that stops its rumble meanwhile is never heard: the
    // level from before must not be replayed when the pad comes back.
    if (!pad_cfg.keep_alive) pad_rumble(0, 0);
}

// Set once the first search for the pad is done, so the game's first call
// already finds it connected.
static HANDLE first_scan;

static DWORD WINAPI reader_thread(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    BOOL announced_missing = FALSE;
    BOOL dud = FALSE;  // the last device failed before its first report
    for (;;) {
        DWORD in_len = 0, o_len = 0;
        wchar_t path[MAX_PATH] = L"";
        HANDLE rd = find_pad(&in_len, &o_len, path, MAX_PATH);
        if (rd == INVALID_HANDLE_VALUE) {
            if (!announced_missing) pad_log("8BitDo not found (asleep, or raw HID not enabled); looking every second");
            announced_missing = TRUE;
            dud = FALSE;
            SetEvent(first_scan);
            Sleep(1000);
            continue;
        }
        announced_missing = FALSE;
        HANDLE wr = open_dev(path, GENERIC_READ | GENERIC_WRITE);
        if (wr == INVALID_HANDLE_VALUE && !dud) pad_log("8BitDo motor handle failed: %lu (no rumble)", GetLastError());
        AcquireSRWLockExclusive(&write_lock);
        write_dev = wr;
        out_len = o_len;
        device_generation++;
        ReleaseSRWLockExclusive(&write_lock);
        AcquireSRWLockExclusive(&state_lock);
        present = TRUE;
        BOOL back = ever_seen;
        ever_seen = TRUE;
        ReleaseSRWLockExclusive(&state_lock);
        SetEvent(first_scan);
        if (!dud) pad_log("8BitDo %s (input %lu, output %lu bytes)", back ? "back" : "found", in_len, o_len);
        pad_rumble(-1, -1);  // replay whatever the game asked for meanwhile

        uint8_t buf[256];
        if (in_len > sizeof buf) in_len = sizeof buf;
        DWORD reports = 0;
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(rd, buf, in_len, &got, NULL)) break;
            parse(buf, got);
            reports++;
        }
        DWORD err = GetLastError();
        if (!dud) pad_log("8BitDo gone (error %lu, asleep?)%s", err,
                          pad_cfg.keep_alive ? ": still connected to the game, centred" : "");
        lose_device(rd);
        // A device that fails at once (one still listed while it goes away, or
        // one that refuses reads) would otherwise be found and lost again at
        // full speed, at this thread's priority: wait as for a missing pad, and
        // log it once.
        dud = !reports;
        if (dud) Sleep(1000);
    }
    return 0;
}

// --- rumble ---

// The receiver's vendor output report 0x81: 81 11 04 08, a little-endian duration
// in ms, then left (heavy) and right (light) strength 0-255. It stops the motors
// itself when the duration runs out, so a held level is written again before then.
#define MOTOR_GAP_MS 8        // least time between motor reports
#define MOTOR_KICK_GAP_MS 2   // the same for a motor starting or jumping up
#define MOTOR_REFRESH_MS 60   // a held level is resent this often (it lasts 200 ms)

static CRITICAL_SECTION rumble_cs;
static CONDITION_VARIABLE rumble_cv;
static float want_low, want_high;
static BOOL rumble_dirty;

static ULONGLONG now_ms(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (ULONGLONG)(c.QuadPart * 1000 / f.QuadPart);
}

static BOOL send_motors(uint8_t left, uint8_t right) {
    uint8_t r[256] = {0x81, 0x11, 0x04, 0x08, 0, 0, left, right};
    if (left || right) r[4] = 200;
    AcquireSRWLockShared(&write_lock);
    DWORD w = 0, len = out_len > sizeof r ? sizeof r : out_len;
    BOOL ok = write_dev != INVALID_HANDLE_VALUE && WriteFile(write_dev, r, len, &w, NULL);
    ReleaseSRWLockShared(&write_lock);
    return ok;
}

// XInput level 0-1 to motor level 0-255: x^rumble_gamma, times rumble_strength,
// then lifted onto rumble_floor..255.
//
// KCD2 drives XInput motors with min(|strength|, 1) * 65535, the same strength
// its PlayStation path sends as strength * 255. Many everyday effects (doors,
// menus) are written once for every pad at 4-10% (a door peaks at 0.05, a fast
// one at 0.1, after a 0.4 s fade-in): a DualSense's voice coils play that, but
// an ERM motor like the 8BitDo's is only felt from about level 4 and pushes
// with the square of its speed, so 13-25 of 255 is barely there. Warhorse's own
// Xbox 360 overrides in oldschool_haptics.xml lift such effects about threefold
// (0.04 to 0.1, 0.1 to 0.3) and leave strong ones alone. The default gamma, 0.6,
// does about that: 0.05 -> 42, 0.1 -> 64, 0.3 -> 124, 0.5 -> 168, 0.8 -> 223,
// 1 -> 255; a fade-in is felt from its first few percent. 1 is linear.
static uint8_t level(float v) {
    if (v <= 0 || pad_cfg.strength <= 0) return 0;
    double x = v >= 1 ? 1 : pow(v, pad_cfg.gamma);
    x *= pad_cfg.strength / 100.0;
    if (x > 1) x = 1;
    double lo = pad_cfg.floor / 255.0;
    x = lo + x * (1 - lo);
    int l = (int)(x * 255.0 + 0.5);
    return (uint8_t)(l < 1 ? 1 : l > 255 ? 255 : l);  // a nonzero request never rounds to silence
}

void pad_motor_levels(float low, float high, uint8_t *left, uint8_t *right) {
    *left = level(pad_cfg.swap_motors ? high : low);
    *right = level(pad_cfg.swap_motors ? low : high);
}

static DWORD WINAPI rumble_thread(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    uint8_t sent_l = 0, sent_r = 0;
    ULONGLONG sent_at = 0;
    DWORD gen = 0;
    int failures = 0;
    EnterCriticalSection(&rumble_cs);
    for (;;) {
        float lo = want_low, hi = want_high;
        rumble_dirty = FALSE;
        LeaveCriticalSection(&rumble_cs);

        AcquireSRWLockShared(&write_lock);
        DWORD g = device_generation;
        BOOL have = write_dev != INVALID_HANDLE_VALUE;
        ReleaseSRWLockShared(&write_lock);
        if (g != gen) gen = g, sent_l = sent_r = 0, sent_at = 0;  // a new device starts silent

        uint8_t out_l, out_r;
        pad_motor_levels(lo, hi, &out_l, &out_r);
        ULONGLONG now = now_ms();
        BOOL changed = out_l != sent_l || out_r != sent_r;
        BOOL refresh = (out_l || out_r) && now - sent_at >= MOTOR_REFRESH_MS;
        BOOL kick = (out_l && !sent_l) || (out_r && !sent_r) || out_l >= sent_l + 32 || out_r >= sent_r + 32;
        ULONGLONG gap = kick ? MOTOR_KICK_GAP_MS : MOTOR_GAP_MS;
        BOOL too_soon = now - sent_at < gap;
        if (have && (changed || refresh) && !too_soon) {
            if (send_motors(out_l, out_r)) {
                if (changed && pad_cfg.log >= 2) pad_log("motor report %3d %3d", out_l, out_r);
                sent_l = out_l, sent_r = out_r, sent_at = now, failures = 0;
            } else if (failures++ < 3) {
                pad_log("motor report failed: %lu", GetLastError());
            }
        }

        EnterCriticalSection(&rumble_cs);
        BOOL pending = have && changed && too_soon;
        if (!rumble_dirty) {
            DWORD wait = pending ? (DWORD)(gap - (now - sent_at))
                       : (out_l || out_r) && have ? (DWORD)(MOTOR_REFRESH_MS - (now - sent_at < MOTOR_REFRESH_MS ? now - sent_at : 0))
                       : INFINITE;
            SleepConditionVariableCS(&rumble_cv, &rumble_cs, wait ? wait : 1);
        }
    }
    return 0;
}

// low/high below 0 keep the current levels and only wake the thread.
void pad_rumble(float low, float high) {
    pad_start();
    EnterCriticalSection(&rumble_cs);
    if (low >= 0) {
        if (low > 1) low = 1;
        if (high > 1) high = 1;
        if (high < 0) high = 0;
        if (low == want_low && high == want_high) {
            LeaveCriticalSection(&rumble_cs);
            return;
        }
        want_low = low, want_high = high;
    }
    rumble_dirty = TRUE;
    WakeConditionVariable(&rumble_cv);
    LeaveCriticalSection(&rumble_cs);
}

// --- start and stop ---

static BOOL CALLBACK start_once(INIT_ONCE *once, void *param, void **ctx) {
    (void)once, (void)param, (void)ctx;
    InitializeCriticalSection(&log_cs);
    InitializeCriticalSection(&rumble_cs);
    InitializeConditionVariable(&rumble_cv);
    find_home();
    load_config();
    open_log();
    pad_log("padbridge xinput %s loaded", PB_WIN_VERSION);
    // The threads below run this DLL's code for the rest of the process, so it
    // must never be unloaded under them (a LoadLibrary/FreeLibrary user would
    // crash them). The game imports it, so this only changes that case.
    HMODULE self;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       (const wchar_t *)(void *)start_once, &self);
    first_scan = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE t = CreateThread(NULL, 0, reader_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
    t = CreateThread(NULL, 0, rumble_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
    if (first_scan) WaitForSingleObject(first_scan, 500);
    return TRUE;
}

// Nothing stops the motors at exit: the game has its own stop-all, which sets
// every user's rumble to zero, and the receiver stops a motor report's motors
// after its 200 ms anyway (also when the game crashes). At process exit
// Wine has already killed the threads, possibly inside a lock, so writing then
// could hang the exit.
void pad_start(void) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, start_once, NULL, NULL);
}
