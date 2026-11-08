// xinput-test.exe: polls padbridge's xinput9_1_0.dll (from this folder) the way
// a game does, under the game's Wine prefix, without the game.
//
//   wine xinput-test.exe [seconds] [rumble-level 0-65535]
//   wine xinput-test.exe bench     what XInputGetState costs, alone and with
//                                  4 threads calling it at once
//   wine xinput-test.exe unload    rumbles faintly, unloads the DLL and waits:
//                                  the DLL's threads must not run unloaded code
//
// Prints connection changes and every new packet's state, then a summary of
// how often the state changed. With a rumble level, pulses the motors once.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xinput.h>

typedef DWORD(WINAPI *get_state_fn)(DWORD, XINPUT_STATE *);
typedef DWORD(WINAPI *set_state_fn)(DWORD, XINPUT_VIBRATION *);
typedef DWORD(WINAPI *get_caps_fn)(DWORD, DWORD, XINPUT_CAPABILITIES *);

static get_state_fn get_state;
static set_state_fn set_state;
static get_caps_fn get_caps;

static double now_s(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / f.QuadPart;
}

#define BENCH_CALLS 200000

static DWORD WINAPI bench_thread(void *arg) {
    XINPUT_STATE st;
    XINPUT_VIBRATION off = {0, 0};
    for (int i = 0; i < BENCH_CALLS; i++) {
        get_state(i & 3, &st);
        if (!(i & 255)) set_state(0, &off);  // the game's own rumble calls, silent
    }
    (void)arg;
    return 0;
}

static int bench(void) {
    XINPUT_STATE st;
    double t = now_s();
    for (int i = 0; i < BENCH_CALLS; i++) get_state(0, &st);
    t = now_s() - t;
    printf("XInputGetState(0), 1 thread: %.2f us per call\n", t / BENCH_CALLS * 1e6);
    HANDLE th[4];
    t = now_s();
    for (int i = 0; i < 4; i++) th[i] = CreateThread(NULL, 0, bench_thread, NULL, 0, NULL);
    WaitForMultipleObjects(4, th, TRUE, INFINITE);
    t = now_s() - t;
    for (int i = 0; i < 4; i++) CloseHandle(th[i]);
    printf("XInputGetState(0-3) + XInputSetState(0), 4 threads: %.2f us per call per thread\n",
           t / BENCH_CALLS * 1e6);
    return 0;
}

static int unload(HMODULE m) {
    XINPUT_STATE st;
    DWORD r = get_state(0, &st);
    printf("slot 0: %s\n", r == ERROR_SUCCESS ? "connected" : "not connected");
    // Faint and short: the rumble thread is then waiting on a timer (the 60 ms
    // refresh) when the DLL goes.
    XINPUT_VIBRATION v = {3000, 3000};
    set_state(0, &v);
    Sleep(20);
    printf("FreeLibrary: %d\n", FreeLibrary(m));
    Sleep(1500);  // the reader's 1 s rescan and the rumble refresh both come due
    printf("still running 1.5 s after FreeLibrary\n");
    return 0;
}

int main(int argc, char **argv) {
    HMODULE m = LoadLibraryA("xinput9_1_0.dll");
    if (!m) {
        printf("LoadLibrary failed: %lu\n", GetLastError());
        return 1;
    }
    char path[MAX_PATH];
    GetModuleFileNameA(m, path, MAX_PATH);
    printf("loaded %s\n", path);
    get_state = (get_state_fn)GetProcAddress(m, "XInputGetState");
    set_state = (set_state_fn)GetProcAddress(m, "XInputSetState");
    get_caps = (get_caps_fn)GetProcAddress(m, "XInputGetCapabilities");
    if (argc > 1 && !strcmp(argv[1], "bench")) return bench();
    if (argc > 1 && !strcmp(argv[1], "unload")) return unload(m);
    int secs = argc > 1 ? atoi(argv[1]) : 10;
    int rumble = argc > 2 ? atoi(argv[2]) : 0;
    XINPUT_CAPABILITIES caps;
    double t0 = now_s();
    DWORD last_packet = 0, last_ret = 0xffffffff, changes = 0;
    int pulsed = 0;
    for (;;) {
        double s = now_s() - t0;
        if (s > secs) break;
        XINPUT_STATE st;
        DWORD r = get_state(0, &st);
        if (r != last_ret) {
            DWORD cr = get_caps(0, XINPUT_FLAG_GAMEPAD, &caps);
            printf("%7.3f  slot 0: %s (caps %lu)\n", s, r == ERROR_SUCCESS ? "connected" : "not connected", cr);
            last_ret = r;
        }
        if (r == ERROR_SUCCESS && st.dwPacketNumber != last_packet) {
            last_packet = st.dwPacketNumber;
            changes++;
            printf("%7.3f  #%-6lu buttons %04x  L %6d %6d  R %6d %6d  LT %3d RT %3d\n", s, st.dwPacketNumber,
                   st.Gamepad.wButtons, st.Gamepad.sThumbLX, st.Gamepad.sThumbLY, st.Gamepad.sThumbRX,
                   st.Gamepad.sThumbRY, st.Gamepad.bLeftTrigger, st.Gamepad.bRightTrigger);
        }
        if (rumble && r == ERROR_SUCCESS && !pulsed && s > 1) {
            XINPUT_VIBRATION v = {(WORD)rumble, (WORD)rumble};
            printf("%7.3f  rumble %d for 500 ms\n", s, rumble);
            set_state(0, &v);
            Sleep(500);
            v.wLeftMotorSpeed = v.wRightMotorSpeed = 0;
            set_state(0, &v);
            pulsed = 1;
        }
        Sleep(1);
    }
    printf("%lu state changes in %d s\n", changes, secs);
    return 0;
}
