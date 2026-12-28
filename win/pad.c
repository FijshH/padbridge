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

// Defaults tuned for the 8BitDo Ultimate C 2.4G's ERM motors in KCD2:
// - gamma 0.58 + floor 20 lift gentle XBS effects (doors 5%, footsteps/gallop
//   10%, menus 4%) cleanly above motor stall without flattening strong hits.
// - max 225 avoids harsh plastic-shell rattle at full scale (255 disables).
// - release_ms 18 smooths abrupt drops and 8-15 Hz LFO troughs without adding
//   lag to normal fades.
// - kick 100 applies a brief breakaway overdrive on crisp starts from standstill
//   so short 35-50 ms pulses never stall on static friction.
pad_config pad_cfg = {
    .log = 1,
    .keep_alive = 1,
    .strength = 100,
    .swap_motors = 0,
    .gamma = 0.58,
    .floor = 20,
    .max = 225,
    .release_ms = 18,
    .kick = 100,
};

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
        else if (!strcmp(key, "rumble_max")) pad_cfg.max = num < 1 ? 1 : num > 255 ? 255 : num;
        else if (!strcmp(key, "rumble_release_ms")) pad_cfg.release_ms = num < 0 ? 0 : num > 200 ? 200 : num;
        else if (!strcmp(key, "rumble_kick")) pad_cfg.kick = num < 0 ? 0 : num > 200 ? 200 : num;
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

static void wake_rumble(void);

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
        wake_rumble();  // replay whatever the game asked for meanwhile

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
//
// ERM motors have a ~35-55 ms mechanical time constant and cross a 2.4 GHz link
// shared with 250 Hz input reports. Starts, stops and sharp jumps go out within
// 2 ms; smooth ramps update at ~70 Hz (14 ms) once a motor moves by at least 4
// steps, avoiding RF congestion and firmware timer-reset chatter from 1-step
// writes at 125 Hz.
#define MOTOR_GAP_US 14000ull      // least time between smooth updates (~70 Hz)
#define MOTOR_KICK_GAP_US 2000ull  // starts, stops and sharp jumps go out at once
#define MOTOR_REFRESH_US 80000ull  // held level resent every 80 ms (packet lasts 200 ms)
#define MOTOR_DELTA_MIN 4          // smallest mid-run change worth an RF packet
#define MOTOR_JUMP_FAST 24         // jump size that bypasses MOTOR_GAP_US

static CRITICAL_SECTION rumble_cs;
static CONDITION_VARIABLE rumble_cv;
static float want_low, want_high;
static BOOL rumble_dirty;
static volatile LONG pad_started;
static volatile LONG pad_exiting;
static volatile LONG pad_motors_on;

static ULONGLONG now_us(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (ULONGLONG)(c.QuadPart / f.QuadPart * 1000000 + c.QuadPart % f.QuadPart * 1000000 / f.QuadPart);
}

static BOOL send_motors(uint8_t left, uint8_t right) {
    BOOL nonzero = left || right;
    if (nonzero && InterlockedCompareExchange(&pad_exiting, 0, 0)) return FALSE;
    uint8_t r[256] = {0x81, 0x11, 0x04, 0x08, 0, 0, left, right};
    if (nonzero) r[4] = 200;
    AcquireSRWLockShared(&write_lock);
    DWORD w = 0, len = out_len > sizeof r ? sizeof r : out_len;
    BOOL ok = FALSE;
    if (write_dev != INVALID_HANDLE_VALUE) {
        if (nonzero && InterlockedCompareExchange(&pad_exiting, 0, 0)) {
            ReleaseSRWLockShared(&write_lock);
            return FALSE;
        }
        if (nonzero) InterlockedExchange(&pad_motors_on, 1);
        ok = WriteFile(write_dev, r, len, &w, NULL);
        if (!nonzero && ok) InterlockedExchange(&pad_motors_on, 0);
    }
    ReleaseSRWLockShared(&write_lock);
    return ok;
}

// Game level 0-1 to normalized motor drive 0-1, after rumble_gamma,
// rumble_strength, rumble_floor and rumble_max.
//
// KCD2's Xbox Series presets put everyday effects (menus, doors, footsteps,
// horse gallop, lockpicking) at 4-10% with 50 ms pulses or slow 400 ms ramps.
// Mapping x^gamma onto [floor, max] keeps low levels above motor stall while
// preserving separation up to heavy hits and avoiding harsh 255 plastic rattle.
// Below v = 0.01 a smooth knee prevents ultra-quiet fade-ins (doors) from
// popping on their first frame.
static double level_norm(float v) {
    if (!(v > 1e-4f) || pad_cfg.strength <= 0) return 0.0;
    double dv = v >= 1.0f ? 1.0 : (double)v;
    double scale = pad_cfg.strength / 100.0;
    double lo = pad_cfg.floor / 255.0;
    double hi = pad_cfg.max / 255.0;
    if (hi < lo) hi = lo;
    double x = pow(dv, pad_cfg.gamma) * scale;
    if (x > 1.0) {
        double extra = 1.0 - hi;
        return extra > 1e-6 ? hi + extra * tanh((x - 1.0) / fmax(extra, 0.1)) : hi;
    }
    if (dv < 0.01) {
        double t = dv / 0.01;
        double at01 = lo + (pow(0.01, pad_cfg.gamma) * scale) * (hi - lo);
        if (at01 > hi) at01 = hi;
        return at01 * (0.45 + 0.55 * t) * t;
    }
    return lo + x * (hi - lo);
}

static uint8_t quantize_motor(double cmd, float raw) {
    if (!(cmd > 0.0)) return 0;
    int lv = (int)(cmd * 255.0 + 0.5);
    if (pad_cfg.floor > 0) {
        int min_run = (pad_cfg.floor * 4) / 5;   // 16 at default floor 20
        int min_emit = (pad_cfg.floor * 3) / 5;  // 12 at default floor 20
        if (raw > 0.003f && lv > 0 && lv < min_run) lv = min_run;
        if (lv < min_emit) return 0;
    } else if (lv < 1) {
        lv = 1;
    }
    return (uint8_t)(lv > 255 ? 255 : lv);
}

void pad_motor_levels(float low, float high, uint8_t *left, uint8_t *right) {
    float rl = pad_cfg.swap_motors ? high : low;
    float rh = pad_cfg.swap_motors ? low : high;
    *left = quantize_motor(level_norm(rl), rl);
    *right = quantize_motor(level_norm(rh), rh);
}

static DWORD WINAPI rumble_thread(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    uint8_t sent_l = 0, sent_r = 0;
    ULONGLONG sent_at = 0, last_tick = 0;
    DWORD gen = 0;
    int failures = 0;
    // Per-motor physical state: smoothed envelope, estimated rotor speed, and
    // remaining breakaway overdrive pulse (heavy left vs light right motor).
    double env_l = 0, env_r = 0;
    double spin_l = 0, spin_r = 0;
    double kick_l_ms = 0, kick_r_ms = 0;
    double kick_lv_l = 0, kick_lv_r = 0;
    float prev_l = 0, prev_r = 0;
    EnterCriticalSection(&rumble_cs);
    for (;;) {
        float lo = want_low, hi = want_high;
        rumble_dirty = FALSE;
        LeaveCriticalSection(&rumble_cs);

        if (InterlockedCompareExchange(&pad_exiting, 0, 0)) {
            if (sent_l || sent_r || InterlockedCompareExchange(&pad_motors_on, 0, 0)) send_motors(0, 0);
            return 0;
        }

        AcquireSRWLockShared(&write_lock);
        DWORD g = device_generation;
        BOOL have = write_dev != INVALID_HANDLE_VALUE;
        ReleaseSRWLockShared(&write_lock);
        if (g != gen) {
            gen = g;
            sent_l = sent_r = 0;
            sent_at = 0;
            env_l = env_r = 0;
            spin_l = spin_r = 0;
            kick_l_ms = kick_r_ms = 0;
            prev_l = prev_r = 0;
            failures = 0;
        }

        ULONGLONG now = now_us();
        double dt_ms = last_tick ? (double)(now - last_tick) / 1000.0 : 0.0;
        last_tick = now;
        double spin_dt = dt_ms > 2000.0 ? 2000.0 : dt_ms;
        double env_dt = dt_ms > 200.0 ? 200.0 : dt_ms;

        // Advance physical rotor coast-down / spin-up from the previous command.
        if (spin_dt > 0.0) {
            double sent_nl = sent_l / 255.0, sent_nr = sent_r / 255.0;
            double tau_l = sent_nl > spin_l ? 40.0 : 60.0;
            double tau_r = sent_nr > spin_r ? 25.0 : 40.0;
            spin_l += (sent_nl - spin_l) * (1.0 - exp(-spin_dt / tau_l));
            spin_r += (sent_nr - spin_r) * (1.0 - exp(-spin_dt / tau_r));
            if (spin_l < 1e-4) spin_l = 0.0;
            if (spin_r < 1e-4) spin_r = 0.0;
            if (kick_l_ms > 0.0) kick_l_ms = fmax(0.0, kick_l_ms - env_dt);
            if (kick_r_ms > 0.0) kick_r_ms = fmax(0.0, kick_r_ms - env_dt);
        }

        float raw_l = pad_cfg.swap_motors ? hi : lo;
        float raw_r = pad_cfg.swap_motors ? lo : hi;
        double tgt_l = level_norm(raw_l);
        double tgt_r = level_norm(raw_r);

        // Instant rises; exponential release on falls so 8-15 Hz LFO troughs
        // glide smoothly without ERM chatter while normal fades track cleanly.
        double decay = (pad_cfg.release_ms > 0 && env_dt > 0.0) ? exp(-env_dt / (double)pad_cfg.release_ms) : 0.0;
        if (pad_cfg.release_ms > 0 && env_dt == 0.0) decay = 1.0;
        env_l = tgt_l >= env_l ? tgt_l : fmax(tgt_l, env_l * decay);
        env_r = tgt_r >= env_r ? tgt_r : fmax(tgt_r, env_r * decay);
        double stop_cut = pad_cfg.floor > 0 ? fmax(10.0, pad_cfg.floor * 0.70) / 255.0 : 4.0 / 255.0;
        if (tgt_l == 0.0 && env_l < stop_cut) env_l = 0.0;
        if (tgt_r == 0.0 && env_r < stop_cut) env_r = 0.0;

        // Breakaway overdrive on crisp starts from standstill (raw >= 0.025):
        // overcomes ERM static friction on short 35-50 ms pulses (footsteps,
        // gallop, menu ticks, jumps) without adding a bump to slow fade-ins.
        if (pad_cfg.kick > 0) {
            double ks = pad_cfg.kick / 100.0;
            if (raw_l >= 0.025f && prev_l < 0.01f && spin_l < 0.14) {
                double cap = fmin(0.90, 0.58 * (ks > 1.0 ? ks : 1.0));
                kick_l_ms = 20.0;
                kick_lv_l = fmin(cap, env_l + fmin(0.26, 0.08 + 0.70 * env_l) * ks);
            }
            if (raw_r >= 0.025f && prev_r < 0.01f && spin_r < 0.14) {
                double cap = fmin(0.90, 0.46 * (ks > 1.0 ? ks : 1.0));
                kick_r_ms = 14.0;
                kick_lv_r = fmin(cap, env_r + fmin(0.24, 0.06 + 0.65 * env_r) * ks);
            }
        }
        if (env_l == 0.0) kick_l_ms = 0.0;
        if (env_r == 0.0) kick_r_ms = 0.0;
        prev_l = raw_l;
        prev_r = raw_r;

        double cmd_l = kick_l_ms > 0.0 ? fmax(env_l, kick_lv_l) : env_l;
        double cmd_r = kick_r_ms > 0.0 ? fmax(env_r, kick_lv_r) : env_r;
        uint8_t out_l = quantize_motor(cmd_l, raw_l);
        uint8_t out_r = quantize_motor(cmd_r, raw_r);

        int dl = abs((int)out_l - (int)sent_l);
        int dr = abs((int)out_r - (int)sent_r);
        BOOL edge = (!out_l != !sent_l) || (!out_r != !sent_r);
        BOOL big = dl >= MOTOR_JUMP_FAST || dr >= MOTOR_JUMP_FAST;
        BOOL sig = dl >= MOTOR_DELTA_MIN || dr >= MOTOR_DELTA_MIN;
        BOOL want_send = edge || sig;
        BOOL refresh = (out_l || out_r) && (!sent_at || now - sent_at >= MOTOR_REFRESH_US);
        ULONGLONG gap = (edge || big) ? MOTOR_KICK_GAP_US : MOTOR_GAP_US;
        BOOL too_soon = sent_at && (now - sent_at < gap);
        BOOL write_failed = FALSE;

        if (have && (want_send || refresh) && !too_soon) {
            if (send_motors(out_l, out_r)) {
                if ((out_l != sent_l || out_r != sent_r) && pad_cfg.log >= 2)
                    pad_log("motor report %3d %3d", out_l, out_r);
                sent_l = out_l, sent_r = out_r;
                sent_at = now_us();
                now = sent_at;
                failures = 0;
            } else {
                write_failed = TRUE;
                if (failures++ < 3) pad_log("motor report failed: %lu", GetLastError());
            }
        }

        EnterCriticalSection(&rumble_cs);
        BOOL pending = have && want_send && too_soon;
        BOOL kicking = have && (kick_l_ms > 0.0 || kick_r_ms > 0.0);
        BOOL fading = have && (fabs(env_l - tgt_l) > 1e-4 || fabs(env_r - tgt_r) > 1e-4);
        if (!rumble_dirty) {
            DWORD wait = INFINITE;
            if (write_failed && have) {
                wait = failures >= 3 ? 100 : (DWORD)(MOTOR_GAP_US / 1000);
            } else {
                if (pending) {
                    ULONGLONG rem_us = gap - (now - sent_at);
                    DWORD ms = (DWORD)((rem_us + 999) / 1000);
                    if (ms < wait) wait = ms ? ms : 1;
                }
                if (kicking) {
                    double k = kick_l_ms > 0.0 && kick_r_ms > 0.0 ? fmin(kick_l_ms, kick_r_ms)
                               : kick_l_ms > 0.0 ? kick_l_ms : kick_r_ms;
                    DWORD ms = (DWORD)ceil(k);
                    if (ms < wait) wait = ms ? ms : 1;
                }
                if (fading) {
                    DWORD ms = (DWORD)(MOTOR_GAP_US / 1000);
                    if (ms < wait) wait = ms;
                }
                if ((sent_l || sent_r) && have) {
                    ULONGLONG elapsed = sent_at && now > sent_at ? now - sent_at : 0;
                    ULONGLONG rem_us = elapsed < MOTOR_REFRESH_US ? MOTOR_REFRESH_US - elapsed : 1000;
                    DWORD ms = (DWORD)((rem_us + 999) / 1000);
                    if (ms < wait) wait = ms ? ms : 1;
                }
            }
            SleepConditionVariableCS(&rumble_cv, &rumble_cs, wait);
        }
    }
    return 0;
}

static void wake_rumble(void) {
    pad_start();
    EnterCriticalSection(&rumble_cs);
    rumble_dirty = TRUE;
    WakeConditionVariable(&rumble_cv);
    LeaveCriticalSection(&rumble_cs);
}

void pad_rumble(float low, float high) {
    if (InterlockedCompareExchange(&pad_exiting, 0, 0)) return;
    pad_start();
    if (!(low > 0.0f)) low = 0.0f;
    else if (low > 1.0f) low = 1.0f;
    if (!(high > 0.0f)) high = 0.0f;
    else if (high > 1.0f) high = 1.0f;
    EnterCriticalSection(&rumble_cs);
    if (low == want_low && high == want_high) {
        LeaveCriticalSection(&rumble_cs);
        return;
    }
    want_low = low, want_high = high;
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
    InterlockedExchange(&pad_started, 1);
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

// Stops the motors at process exit without blocking on any lock a killed thread
// could still hold: mark exiting so rumble_thread sends no further non-zero
// refreshes, then best-effort write a zero motor report if motors are active.
void pad_stop(void) {
    InterlockedExchange(&pad_exiting, 1);
    if (!InterlockedCompareExchange(&pad_started, 0, 0)) return;
    if (!InterlockedCompareExchange(&pad_motors_on, 0, 0)) return;
    if (!TryAcquireSRWLockShared(&write_lock)) return;
    if (write_dev != INVALID_HANDLE_VALUE) {
        uint8_t r[256] = {0x81, 0x11, 0x04, 0x08, 0, 0, 0, 0};
        DWORD w = 0, len = out_len > sizeof r ? sizeof r : out_len;
        if (WriteFile(write_dev, r, len, &w, NULL)) InterlockedExchange(&pad_motors_on, 0);
    }
    ReleaseSRWLockShared(&write_lock);
}

void pad_start(void) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, start_once, NULL, NULL);
}
