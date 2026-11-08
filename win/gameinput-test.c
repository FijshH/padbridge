// gameinput-test.exe: calls padbridge's gameinput.dll (from this folder) the way
// Kingdom Come: Deliverance II does: GameInputCreate by ordinal 1, then
// IGameInput::RegisterDeviceCallback (vtable slot 9) and UnregisterCallback (13).
// In between it takes a reading of the announced pad (GetCurrentReading, slot 4;
// the reading's GetInputKind and GetGamepadState) and buzzes it briefly through
// its SetRumbleState (slot 10); gameinput.dll passes both to xinput9_1_0.dll.
//
//   wine gameinput-test.exe          the above
//   wine gameinput-test.exe bench    what the game's per-frame reading costs
//                                    (GetCurrentReading, GetInputKind,
//                                    GetGamepadState, Release), alone and from
//                                    4 threads at once
//   wine gameinput-test.exe hammer   4 threads take readings and hold up to 64
//                                    each, released out of order, while 2 more
//                                    send silent rumble: checks refcounts and
//                                    that every reading reads back intact
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef HRESULT(WINAPI *create_fn)(void **);
typedef HRESULT(WINAPI *register_fn)(void *, void *, uint32_t, uint32_t, uint32_t, void *, void *, uint64_t *);
typedef BOOLEAN(WINAPI *unregister_fn)(void *, uint64_t, uint64_t);
typedef const uint8_t *(WINAPI *info_fn)(void *);
typedef void(WINAPI *rumble_fn)(void *, const float *);
typedef HRESULT(WINAPI *reading_fn)(void *, uint32_t, void *, void **);
typedef uint32_t(WINAPI *kind_fn)(void *);
typedef BOOLEAN(WINAPI *gamepad_fn)(void *, void *);
typedef ULONG(WINAPI *addref_fn)(void *);
typedef ULONG(WINAPI *release_fn)(void *);

typedef struct { uint32_t buttons; float lt, rt, lx, ly, rx, ry; } gamepad_state;

static void *gi, *announced;  // IGameInput, and the device the callback was given

static void CALLBACK on_device(uint64_t token, void *ctx, void *dev, uint64_t ts, uint32_t cur, uint32_t prev) {
    (void)ts;
    announced = dev;
    const uint8_t *info = ((info_fn)(*(void ***)dev)[3])(dev);
    printf("callback: token %llu ctx %p status %u->%u vendor %04x product %04x family %u id '%.32s'\n",
           (unsigned long long)token, ctx, prev, cur, *(uint16_t *)(info + 4), *(uint16_t *)(info + 6),
           *(uint32_t *)(info + 0x60), (const char *)(info + 0x20));
}

static double now_s(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / f.QuadPart;
}

// One frame of the game's CGDKInputDevice update. Returns 0 on success, 1 if
// there was no reading, -1 if the reading was wrong.
static int frame(void) {
    void *r = NULL;
    HRESULT hr = ((reading_fn)(*(void ***)gi)[4])(gi, 0x40000, announced, &r);
    if (FAILED(hr)) return r ? -1 : 1;  // a failed call must leave no reading
    void **rv = *(void ***)r;
    gamepad_state g;
    int bad = !(((kind_fn)rv[3])(r) & 0x40000) | !((gamepad_fn)rv[22])(r, &g);
    bad |= ((release_fn)rv[2])(r) != 0;
    return bad ? -1 : 0;
}

#define BENCH_FRAMES 200000

static volatile LONG bench_bad;

static DWORD WINAPI bench_thread(void *arg) {
    (void)arg;
    for (int i = 0; i < BENCH_FRAMES; i++)
        if (frame() < 0) InterlockedIncrement(&bench_bad);
    return 0;
}

static int bench(void) {
    int none = 0;
    double t = now_s();
    for (int i = 0; i < BENCH_FRAMES; i++) {
        int f = frame();
        if (f < 0) bench_bad++;
        none += f > 0;
    }
    t = now_s() - t;
    printf("one frame's reading, 1 thread: %.2f us (%d of %d without a reading)\n", t / BENCH_FRAMES * 1e6, none,
           BENCH_FRAMES);
    HANDLE th[4];
    t = now_s();
    for (int i = 0; i < 4; i++) th[i] = CreateThread(NULL, 0, bench_thread, NULL, 0, NULL);
    WaitForMultipleObjects(4, th, TRUE, INFINITE);
    t = now_s() - t;
    for (int i = 0; i < 4; i++) CloseHandle(th[i]);
    printf("one frame's reading, 4 threads at once: %.2f us per frame per thread\n", t / BENCH_FRAMES * 1e6);
    printf("bad readings: %ld\n", bench_bad);
    return bench_bad != 0;
}

// Readings held for a while and released out of order, from several threads,
// each read back (twice: once when taken, once just before its last Release).
#define HAMMER_ROUNDS 20000
#define HELD 64

static volatile LONG hammer_bad, hammer_none, hammer_done;

static DWORD WINAPI hammer_thread(void *arg) {
    void *held[HELD] = {0};
    gamepad_state first[HELD];
    uint32_t seed = (uint32_t)(uintptr_t)arg * 2654435761u + 1;
    for (int i = 0; i < HAMMER_ROUNDS; i++) {
        seed = seed * 1664525u + 1013904223u;
        int k = (int)(seed >> 8) % HELD;
        if (held[k]) {
            void *r = held[k];
            void **rv = *(void ***)r;
            gamepad_state g;
            if (!((gamepad_fn)rv[22])(r, &g) || memcmp(&g, &first[k], sizeof g)) InterlockedIncrement(&hammer_bad);
            // An extra reference, as a game holding on to it would take.
            ((addref_fn)rv[1])(r);
            if (((release_fn)rv[2])(r) != 1 || ((release_fn)rv[2])(r) != 0) InterlockedIncrement(&hammer_bad);
            held[k] = NULL;
        }
        void *r = NULL;
        HRESULT hr = ((reading_fn)(*(void ***)gi)[4])(gi, 0x40000, announced, &r);
        if (FAILED(hr)) {
            if (r) InterlockedIncrement(&hammer_bad);
            InterlockedIncrement(&hammer_none);
            continue;
        }
        void **rv = *(void ***)r;
        if (!(((kind_fn)rv[3])(r) & 0x40000) || !((gamepad_fn)rv[22])(r, &first[k])) InterlockedIncrement(&hammer_bad);
        held[k] = r;
        if (!(i & 1023)) Sleep(1);
    }
    for (int k = 0; k < HELD; k++)
        if (held[k] && ((release_fn)(*(void ***)held[k])[2])(held[k]) != 0) InterlockedIncrement(&hammer_bad);
    return 0;
}

static DWORD WINAPI silent_rumble_thread(void *arg) {
    (void)arg;
    const float off[4] = {0, 0, 0, 0};
    rumble_fn rumble = (rumble_fn)(*(void ***)announced)[10];
    while (!hammer_done) {
        rumble(announced, off);
        Sleep(0);
    }
    return 0;
}

static int hammer(void) {
    HANDLE th[6];
    double t = now_s();
    for (int i = 0; i < 4; i++) th[i] = CreateThread(NULL, 0, hammer_thread, (void *)(uintptr_t)(i + 1), 0, NULL);
    for (int i = 4; i < 6; i++) th[i] = CreateThread(NULL, 0, silent_rumble_thread, NULL, 0, NULL);
    WaitForMultipleObjects(4, th, TRUE, INFINITE);
    hammer_done = 1;
    WaitForMultipleObjects(2, th + 4, TRUE, INFINITE);
    for (int i = 0; i < 6; i++) CloseHandle(th[i]);
    printf("hammer: 4 threads x %d readings held and released out of order, in %.2f s: %ld bad, %ld without a "
           "reading\n", HAMMER_ROUNDS, now_s() - t, hammer_bad, hammer_none);
    return hammer_bad != 0;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    HMODULE m = LoadLibraryA("gameinput.dll");
    if (!m) { printf("LoadLibrary failed %lu\n", GetLastError()); return 1; }
    char path[MAX_PATH];
    GetModuleFileNameA(m, path, MAX_PATH);
    printf("loaded %s\n", path);
    create_fn create = (create_fn)(void *)GetProcAddress(m, MAKEINTRESOURCEA(1));
    HRESULT hr = create(&gi);
    printf("GameInputCreate: %#lx\n", hr);
    if (FAILED(hr)) return 1;
    void **vt = *(void ***)gi;
    uint64_t token = 0;
    hr = ((register_fn)vt[9])(gi, NULL, 0x40000, 1, 2, (void *)0x1234, on_device, &token);
    printf("RegisterDeviceCallback: %#lx token %llu\n", hr, (unsigned long long)token);
    if (!announced) return 1;
    int ret = 0;
    if (!strcmp(mode, "bench")) {
        ret = bench();
    } else if (!strcmp(mode, "hammer")) {
        ret = hammer();
    } else {
        // IGameInput::GetCurrentReading (slot 4), then the reading's GetInputKind
        // (3), GetGamepadState (22) and Release (2), as the game does each frame.
        void *r = NULL;
        hr = ((reading_fn)vt[4])(gi, 0x40000, announced, &r);
        printf("GetCurrentReading: %#lx\n", hr);
        if (SUCCEEDED(hr) && r) {
            void **rv = *(void ***)r;
            gamepad_state g;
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
    return ret;
}
