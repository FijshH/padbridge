// xinput-test.exe: polls padbridge's xinput9_1_0.dll (from this folder) the way
// a game does, under the game's Wine prefix, without the game.
//
//   wine xinput-test.exe [seconds] [rumble-level 0-65535]
//
// Prints connection changes and every new packet's state, then a summary of
// how often the state changed. With a rumble level, pulses the motors once.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <xinput.h>

typedef DWORD(WINAPI *get_state_fn)(DWORD, XINPUT_STATE *);
typedef DWORD(WINAPI *set_state_fn)(DWORD, XINPUT_VIBRATION *);
typedef DWORD(WINAPI *get_caps_fn)(DWORD, DWORD, XINPUT_CAPABILITIES *);

int main(int argc, char **argv) {
    int secs = argc > 1 ? atoi(argv[1]) : 10;
    int rumble = argc > 2 ? atoi(argv[2]) : 0;
    HMODULE m = LoadLibraryA("xinput9_1_0.dll");
    if (!m) {
        printf("LoadLibrary failed: %lu\n", GetLastError());
        return 1;
    }
    char path[MAX_PATH];
    GetModuleFileNameA(m, path, MAX_PATH);
    printf("loaded %s\n", path);
    get_state_fn get_state = (get_state_fn)GetProcAddress(m, "XInputGetState");
    set_state_fn set_state = (set_state_fn)GetProcAddress(m, "XInputSetState");
    get_caps_fn get_caps = (get_caps_fn)GetProcAddress(m, "XInputGetCapabilities");
    XINPUT_CAPABILITIES caps;
    LARGE_INTEGER f, t0, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    DWORD last_packet = 0, last_ret = 0xffffffff, changes = 0;
    int pulsed = 0;
    for (;;) {
        QueryPerformanceCounter(&t);
        double s = (double)(t.QuadPart - t0.QuadPart) / f.QuadPart;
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
