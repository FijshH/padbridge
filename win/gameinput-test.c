// gameinput-test.exe: calls padbridge's gameinput.dll (from this folder) the way
// Kingdom Come: Deliverance II does: GameInputCreate by ordinal 1, then
// IGameInput::RegisterDeviceCallback (vtable slot 9) and UnregisterCallback (13).
#include <windows.h>
#include <stdint.h>
#include <stdio.h>

typedef HRESULT(WINAPI *create_fn)(void **);
typedef HRESULT(WINAPI *register_fn)(void *, void *, uint32_t, uint32_t, uint32_t, void *, void *, uint64_t *);
typedef BOOLEAN(WINAPI *unregister_fn)(void *, uint64_t, uint64_t);
typedef const uint8_t *(WINAPI *info_fn)(void *);

static void CALLBACK on_device(uint64_t token, void *ctx, void *dev, uint64_t ts, uint32_t cur, uint32_t prev) {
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
    printf("UnregisterCallback: %d\n", ((unregister_fn)vt[13])(gi, token, 1000));
    return 0;
}
