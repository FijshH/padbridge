// gameinput-test.exe: calls padbridge's gameinput.dll (from this folder) the way
// Kingdom Come: Deliverance II does: GameInputCreate by ordinal 1, then
// IGameInput::RegisterDeviceCallback (vtable slot 9) and UnregisterCallback (13).
// In between it takes a reading of the announced pad (GetCurrentReading, slot 4;
// the reading's GetInputKind and GetGamepadState) and buzzes it briefly through
// its SetRumbleState (slot 10); gameinput.dll passes both to xinput9_1_0.dll.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>

typedef HRESULT(WINAPI *create_fn)(void **);
typedef HRESULT(WINAPI *register_fn)(void *, void *, uint32_t, uint32_t, uint32_t, void *, void *, uint64_t *);
typedef BOOLEAN(WINAPI *unregister_fn)(void *, uint64_t, uint64_t);
typedef const uint8_t *(WINAPI *info_fn)(void *);
typedef void(WINAPI *rumble_fn)(void *, const float *);
typedef HRESULT(WINAPI *reading_fn)(void *, uint32_t, void *, void **);
typedef uint32_t(WINAPI *kind_fn)(void *);
typedef BOOLEAN(WINAPI *gamepad_fn)(void *, void *);
typedef ULONG(WINAPI *release_fn)(void *);

static void *announced;  // the device the callback was given

static void CALLBACK on_device(uint64_t token, void *ctx, void *dev, uint64_t ts, uint32_t cur, uint32_t prev) {
    announced = dev;
    const uint8_t *info = ((info_fn)(*(void ***)dev)[3])(dev);
    printf("callback: token %llu ctx %p status %u->%u vendor %04x product %04x family %u id '%.32s'\n",
           (unsigned long long)token, ctx, prev, cur, *(uint16_t *)(info + 4), *(uint16_t *)(info + 6),
           *(uint32_t *)(info + 0x60), (const char *)(info + 0x20));
}

int main(void) {
    HMODULE m = LoadLibraryA("gameinput.dll");
    if (!m) { printf("LoadLibrary failed %lu\n", GetLastError()); return 1; }
    char path[MAX_PATH];
    GetModuleFileNameA(m, path, MAX_PATH);
    printf("loaded %s\n", path);
    create_fn create = (create_fn)GetProcAddress(m, MAKEINTRESOURCEA(1));
    void *gi = NULL;
    HRESULT hr = create(&gi);
    printf("GameInputCreate: %#lx\n", hr);
    if (FAILED(hr)) return 1;
    void **vt = *(void ***)gi;
    uint64_t token = 0;
    hr = ((register_fn)vt[9])(gi, NULL, 0x40000, 1, 2, (void *)0x1234, on_device, &token);
    printf("RegisterDeviceCallback: %#lx token %llu\n", hr, (unsigned long long)token);
    if (announced) {
        // IGameInput::GetCurrentReading (slot 4), then the reading's GetInputKind
        // (3), GetGamepadState (22) and Release (2), as the game does each frame.
        void *r = NULL;
        hr = ((reading_fn)vt[4])(gi, 0x40000, announced, &r);
        printf("GetCurrentReading: %#lx\n", hr);
        if (SUCCEEDED(hr) && r) {
            void **rv = *(void ***)r;
            struct { uint32_t buttons; float lt, rt, lx, ly, rx, ry; } g;
            uint32_t kind = ((kind_fn)rv[3])(r);
            BOOLEAN ok = ((gamepad_fn)rv[22])(r, &g);
            printf("reading: kind %#x gamepad %d buttons %#x LT %.2f RT %.2f L %.3f %.3f R %.3f %.3f\n", kind, ok,
                   g.buttons, g.lt, g.rt, g.lx, g.ly, g.rx, g.ry);
            printf("Release: %lu\n", ((release_fn)rv[2])(r));
        }
        // IGameInputDevice::SetRumbleState (slot 10): half a second at 30%, then off.
        const float on[4] = {0.3f, 0.3f, 0, 0}, off[4] = {0, 0, 0, 0};
        rumble_fn rumble = (rumble_fn)(*(void ***)announced)[10];
        printf("SetRumbleState 0.3 0.3 for 500 ms\n");
        rumble(announced, on);
        Sleep(500);
        rumble(announced, off);
        Sleep(100);
    }
    printf("UnregisterCallback: %d\n", ((unregister_fn)vt[13])(gi, token, 1000));
    return 0;
}
