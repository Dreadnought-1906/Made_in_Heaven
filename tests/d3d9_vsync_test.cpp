#include <windows.h>
#include <d3d9.h>
#include <cmath>
#include <cstdio>
#include <string>

#include "../controller/D3D9Resolver.h"
#include "../shared/SharedConfig.h"

namespace {

int g_failures = 0;

void Check(bool cond, const char* msg) {
    if (cond) {
        std::printf("[PASS] %s\n", msg);
    } else {
        std::printf("[FAIL] %s\n", msg);
        ++g_failures;
    }
}

double PreciseRealNowMs() {
    FILETIME ft{};
    GetSystemTimePreciseAsFileTime(&ft);
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    return static_cast<double>(ui.QuadPart) / 10000.0;
}

double MeasurePresentFps(IDirect3DDevice9* dev, int durationMs) {
    double t0 = PreciseRealNowMs();
    int frames = 0;
    for (;;) {
        HRESULT hr = dev->Present(nullptr, nullptr, nullptr, nullptr);
        if (FAILED(hr)) {
            return -1.0;
        }
        ++frames;
        double elapsedMs = PreciseRealNowMs() - t0;
        if (elapsedMs >= durationMs) {
            return (static_cast<double>(frames) * 1000.0) / elapsedMs;
        }
    }
}

void DumpLogs(MadeInHeavenShared* shm) {
    LONG writeIdx = InterlockedCompareExchange(&shm->logWriteIndex, 0, 0);
    LONG start = (writeIdx > MADE_IN_HEAVEN_LOG_CAPACITY) ? (writeIdx - MADE_IN_HEAVEN_LOG_CAPACITY) : 0;
    std::printf("--- Hook Logs (%ld lines) ---\n", writeIdx);
    for (LONG i = start; i < writeIdx; ++i) {
        std::printf("  %s\n", shm->logLines[static_cast<unsigned long>(i) % MADE_IN_HEAVEN_LOG_CAPACITY]);
    }
    std::printf("-----------------------------\n");
}

} // namespace

int main() {
    std::printf("=== Made_in_Heaven v1.0.2 D3D9 + Overlay + InputGuard Regression Test ===\n");

    // 1. Resolve D3D9 & DI8 RVAs BEFORE creating test device (simulating controller process)
    D3D9Rvas rvas{};
    bool rvaOk = ResolveLocalD3D9Rvas(rvas);
    std::printf("  [INFO] Resolved RVAs: CreateDevice=%ls+0x%X Reset=%ls+0x%X Present=%ls+0x%X\n",
                rvas.modCreateDevice, rvas.createDevice,
                rvas.modReset, rvas.reset,
                rvas.modPresent, rvas.present);
    Check(rvaOk && rvas.createDevice != 0 && rvas.reset != 0 && rvas.present != 0,
          "ResolveLocalD3D9Rvas succeeded");

    DI8Rvas di8Rvas{};
    bool di8Ok = ResolveLocalDI8Rvas(di8Rvas);
    std::printf("  [INFO] Resolved DI8 RVAs: StateW=%ls+0x%X DataW=%ls+0x%X StateA=%ls+0x%X DataA=%ls+0x%X\n",
                di8Rvas.modGetDeviceStateW, di8Rvas.getDeviceStateW,
                di8Rvas.modGetDeviceDataW, di8Rvas.getDeviceDataW,
                di8Rvas.modGetDeviceStateA, di8Rvas.getDeviceStateA,
                di8Rvas.modGetDeviceDataA, di8Rvas.getDeviceDataA);
    Check(di8Ok && (di8Rvas.getDeviceStateW != 0 || di8Rvas.getDeviceStateA != 0),
          "ResolveLocalDI8Rvas succeeded");

    // 2. Create test D3D9 device FIRST (simulating mid-session attach to already-running game)
    HWND hWnd = CreateWindowExW(0, L"STATIC", L"d3d9_vsync_test", WS_POPUP, 0, 0, 64, 64,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    Check(hWnd != nullptr, "Create test HWND");

    IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);
    Check(d3d != nullptr, "Direct3DCreate9");
    if (!d3d) return 1;

    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_UNKNOWN;
    pp.BackBufferWidth = 64;
    pp.BackBufferHeight = 64;
    pp.hDeviceWindow = hWnd;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;

    IDirect3DDevice9* dev = nullptr;
    HRESULT hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hWnd,
                                   D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev);
    if (FAILED(hr) || !dev) {
        std::printf("[WARN] HAL CreateDevice failed (0x%08lX)\n", static_cast<unsigned long>(hr));
        d3d->Release();
        DestroyWindow(hWnd);
        return 2;
    }
    Check(true, "Pre-hook CreateDevice (D3DPRESENT_INTERVAL_ONE)");

    // 3. Prepare shared memory with pre-resolved RVAs, then load hook DLL (mid-session attach)
    wchar_t shmName[128]{};
    BuildSharedMemoryName(GetCurrentProcessId(), shmName, _countof(shmName));
    HANDLE hShm = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     sizeof(MadeInHeavenShared), shmName);
    auto* shm = static_cast<MadeInHeavenShared*>(
        MapViewOfFile(hShm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(MadeInHeavenShared)));
    SharedInitDefaults(shm);
    Check(shm->version == 102u, "SharedConfig version == 102");
    Check(shm->gameSpeedEnabled == 1, "Default gameSpeedEnabled == 1");
    Check(shm->vsyncUnlockEnabled == 1, "Default vsyncUnlockEnabled == 1");
    Check(shm->speedMilli == 1000, "Default speedMilli == 1000 (1.00x)");
    shm->d3d9RvaCreateDevice = rvas.createDevice;
    shm->d3d9RvaReset = rvas.reset;
    shm->d3d9RvaPresent = rvas.present;
    wcscpy_s(shm->d3d9ModCreateDevice, rvas.modCreateDevice);
    wcscpy_s(shm->d3d9ModReset, rvas.modReset);
    wcscpy_s(shm->d3d9ModPresent, rvas.modPresent);
    shm->di8RvaGetDeviceStateA = di8Rvas.getDeviceStateA;
    shm->di8RvaGetDeviceDataA = di8Rvas.getDeviceDataA;
    shm->di8RvaGetDeviceStateW = di8Rvas.getDeviceStateW;
    shm->di8RvaGetDeviceDataW = di8Rvas.getDeviceDataW;
    wcscpy_s(shm->di8ModGetDeviceStateA, di8Rvas.modGetDeviceStateA);
    wcscpy_s(shm->di8ModGetDeviceDataA, di8Rvas.modGetDeviceDataA);
    wcscpy_s(shm->di8ModGetDeviceStateW, di8Rvas.modGetDeviceStateW);
    wcscpy_s(shm->di8ModGetDeviceDataW, di8Rvas.modGetDeviceDataW);

    wchar_t exePath[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, exePath, _countof(exePath));
    std::wstring dllPath(exePath);
    size_t pos = dllPath.find_last_of(L"\\/");
    dllPath = (pos != std::wstring::npos ? dllPath.substr(0, pos + 1) : L"") + L"Made_in_Heaven-hook.dll";

    HMODULE hHook = LoadLibraryW(dllPath.c_str());
    Check(hHook != nullptr, "LoadLibraryW(Made_in_Heaven-hook.dll)");
    if (!hHook) return 1;

    bool hooksReady = false;
    for (int i = 0; i < 60; ++i) {
        if (InterlockedCompareExchange(&shm->hookAttached, 0, 0) == 1 &&
            InterlockedCompareExchange(&shm->d3d9PresentHooked, 0, 0) == 1) {
            hooksReady = true;
            break;
        }
        Sleep(50);
    }
    Check(hooksReady, "d3d9PresentHooked == 1 via controller RVAs (zero dummy device in hook)");
    Check(InterlockedCompareExchange(&shm->d3d9ImmediateActive, 0, 0) == 0,
          "Mid-session attach starts with d3d9ImmediateActive == 0");

    // === Part A: Bresenham Smart Present Skipping (mid-session attach, no Reset needed) ===
    InterlockedExchange(&shm->vsyncUnlockEnabled, 0);
    double baseFps = MeasurePresentFps(dev, 400);
    std::printf("  [INFO] Part A baseline (native VSync, unlock=OFF) -> %.1f fps\n", baseFps);
    Check(baseFps > 10.0, "Part A baseline measured cleanly");

    InterlockedExchange(&shm->vsyncUnlockEnabled, 1);
    InterlockedExchange(&shm->gameSpeedEnabled, 1);
    InterlockedExchange(&shm->gameSpeedLinked, 0);
    InterlockedExchange(&shm->gameSpeedMilli, 2000);
    double skipFps2x = MeasurePresentFps(dev, 500);
    double ratio2x = (baseFps > 0.0) ? (skipFps2x / baseFps) : 0.0;
    std::printf("  [INFO] Part A (SKIP) @ 2.00x -> %.1f fps (%.2fx baseline, mode=%ld, target=%ld)\n",
                skipFps2x, ratio2x,
                InterlockedCompareExchange(&shm->d3d9PacingMode, 0, 0),
                InterlockedCompareExchange(&shm->d3d9TargetFps, 0, 0));
    Check(InterlockedCompareExchange(&shm->d3d9PacingMode, 0, 0) == 2, "Pacing mode is SKIP (2)");
    Check(ratio2x >= 1.5 && ratio2x <= 2.5 && skipFps2x <= 155.0,
          "SKIP mode @ 2.00x scales ~2.0x over baseline (capped <= 155 fps)");

    InterlockedExchange(&shm->gameSpeedMilli, 5000);
    double skipFps5x = MeasurePresentFps(dev, 500);
    double ratio5x = (baseFps > 0.0) ? (skipFps5x / baseFps) : 0.0;
    std::printf("  [INFO] Part A (SKIP) @ 5.00x -> %.1f fps (%.2fx baseline, target=%ld)\n",
                skipFps5x, ratio5x, InterlockedCompareExchange(&shm->d3d9TargetFps, 0, 0));
    Check(InterlockedCompareExchange(&shm->d3d9TargetFps, 0, 0) == 240, "SKIP mode 5.00x clamped to 240 fps");
    Check(ratio5x >= 2.8 && ratio5x <= 4.6 && skipFps5x <= 270.0,
          "SKIP mode @ 5.00x scales ~4.0x over baseline (capped <= 270 fps)");

    // === Part B: SKIP Mode + Overlay Open + Click/Release + Continuous Speed Changes (v0.8 crash regression) ===
    Check(InterlockedCompareExchange(&shm->overlayHooked, 0, 0) == 1,
          "Overlay WndProc hooked on first real Present");

    InterlockedExchange(&shm->vsyncUnlockEnabled, 1);
    InterlockedExchange(&shm->gameSpeedEnabled, 1);
    InterlockedExchange(&shm->gameSpeedLinked, 1);
    InterlockedExchange(&shm->speedMilli, 1000);
    InterlockedIncrement(&shm->configSeq);
    Check(SUCCEEDED(dev->Present(nullptr, nullptr, nullptr, nullptr)), "SKIP baseline Present OK");
    Check(InterlockedCompareExchange(&shm->d3d9PacingMode, 0, 0) == 2,
          "Pacing mode is SKIP (2) before opening overlay");

    LPARAM altODownFirst = (1 << 29);
    LPARAM altODownRepeat = (1 << 29) | (1 << 30);
    LRESULT rOpen = SendMessageW(hWnd, WM_SYSKEYDOWN, 'O', altODownFirst);
    Check(rOpen == 0 && InterlockedCompareExchange(&shm->overlayOpen, 0, 0) == 1,
          "Alt+O toggles overlay OPEN and consumes WM_SYSKEYDOWN");

    LRESULT rRepeat = SendMessageW(hWnd, WM_SYSKEYDOWN, 'O', altODownRepeat);
    Check(rRepeat == 0 && InterlockedCompareExchange(&shm->overlayOpen, 0, 0) == 1,
          "Alt+O key repeat is ignored (stays OPEN)");

    LRESULT rSysChar = SendMessageW(hWnd, WM_SYSCHAR, 'o', altODownFirst);
    Check(rSysChar == 0, "WM_SYSCHAR 'o' swallowed (no beep)");

    LRESULT rSetCur = SendMessageW(hWnd, WM_SETCURSOR,
                                   reinterpret_cast<WPARAM>(hWnd),
                                   MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    Check(rSetCur == TRUE, "WM_SETCURSOR in client area handled (OS cursor hidden for software cursor)");

    Check(SUCCEEDED(dev->Present(nullptr, nullptr, nullptr, nullptr)) &&
          InterlockedCompareExchange(&shm->overlayInitialized, 0, 0) == 1,
          "ImGui DX9 initialized in SKIP mode while overlay OPEN");

    // Simulate mouse click + release (reproduces ReleaseCapture -> synchronous WM_CAPTURECHANGED re-entrancy)
    auto sendClick = [hWnd]() {
        LPARAM pos = MAKELPARAM(80, 80);
        SendMessageW(hWnd, WM_MOUSEMOVE, 0, pos);
        SendMessageW(hWnd, WM_LBUTTONDOWN, MK_LBUTTON, pos);
        SendMessageW(hWnd, WM_LBUTTONUP, 0, pos);
    };

    bool skipSweepOk = true;
    // 1.00x -> 10 presents + click
    for (int i = 0; i < 10; ++i) {
        if (FAILED(dev->Present(nullptr, nullptr, nullptr, nullptr))) skipSweepOk = false;
        if (i == 2 || i == 7) sendClick();
    }
    // 1.50x -> 15 presents + click
    InterlockedExchange(&shm->speedMilli, 1500);
    InterlockedIncrement(&shm->configSeq);
    for (int i = 0; i < 15; ++i) {
        if (FAILED(dev->Present(nullptr, nullptr, nullptr, nullptr))) skipSweepOk = false;
        if (i == 0 || i == 5 || i == 12) sendClick();
    }
    LONG target150 = InterlockedCompareExchange(&shm->d3d9TargetFps, 0, 0);
    LONG mode150 = InterlockedCompareExchange(&shm->d3d9PacingMode, 0, 0);
    std::printf("  [INFO] Part B (SKIP + overlay open) @ 1.50x: mode=%ld target=%ld\n", mode150, target150);
    Check(mode150 == 2 && target150 == 90, "SKIP + overlay open @ 1.50x sets target=90 fps");

    // 2.00x -> 20 presents + click
    InterlockedExchange(&shm->speedMilli, 2000);
    InterlockedIncrement(&shm->configSeq);
    for (int i = 0; i < 20; ++i) {
        if (FAILED(dev->Present(nullptr, nullptr, nullptr, nullptr))) skipSweepOk = false;
        if (i == 0 || i == 6 || i == 15) sendClick();
    }
    LONG target200 = InterlockedCompareExchange(&shm->d3d9TargetFps, 0, 0);
    LONG mode200 = InterlockedCompareExchange(&shm->d3d9PacingMode, 0, 0);
    std::printf("  [INFO] Part B (SKIP + overlay open) @ 2.00x: mode=%ld target=%ld\n", mode200, target200);
    Check(mode200 == 2 && target200 == 120, "SKIP + overlay open @ 2.00x sets target=120 fps");

    Check(skipSweepOk &&
          InterlockedCompareExchange(&shm->overlayOpen, 0, 0) == 1 &&
          InterlockedCompareExchange(&shm->overlayExceptionCount, 0, 0) == 0,
          "SKIP mode 1.00x->1.50x->2.00x with overlay OPEN & clicks has ZERO exceptions");

    // === Input Guard verification while overlay OPEN ===
    LONG igMask = InterlockedCompareExchange(&shm->inputGuardHooked, 0, 0);
    std::printf("  [INFO] inputGuardHooked bitmask=0x%lX\n", igMask);
    Check((igMask & 1) != 0, "InputGuard user32 key polling hooked (bit 1)");
    Check((igMask & 2) != 0, "InputGuard dinput8 hooked (bit 2)");
    Check((igMask & 4) != 0, "InputGuard PeekMessage/GetMessage hooked (bit 4)");
    Check((igMask & 8) != 0, "InputGuard GetRawInputData hooked (bit 8)");

    Check(GetAsyncKeyState(VK_LBUTTON) == 0, "GetAsyncKeyState(VK_LBUTTON) == 0 while overlay OPEN");
    Check((GetKeyState(VK_LBUTTON) & 0x8000) == 0, "GetKeyState(VK_LBUTTON) unpressed while overlay OPEN");
    BYTE kbd[256]{};
    Check(GetKeyboardState(kbd) && (kbd[VK_LBUTTON] & 0x80) == 0,
          "GetKeyboardState(VK_LBUTTON) unpressed while overlay OPEN");

    MSG drain{};
    while (PeekMessageW(&drain, hWnd, 0, 0, PM_REMOVE)) {}

    PostMessageW(hWnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(80, 80));
    MSG msg{};
    BOOL gotMsg = PeekMessageW(&msg, hWnd, 0, 0, PM_REMOVE);
    std::printf("  [INFO] Open PeekMessageW: ret=%d msg=0x%X\n", gotMsg, msg.message);
    Check(gotMsg && msg.message == WM_NULL,
          "PeekMessageW hides WM_LBUTTONDOWN (rewritten to WM_NULL) while overlay OPEN");
    PostMessageW(hWnd, WM_LBUTTONUP, 0, MAKELPARAM(80, 80));
    while (PeekMessageW(&drain, hWnd, 0, 0, PM_REMOVE)) {}
    Check(InterlockedCompareExchange(&shm->inputGuardBlockedCount, 0, 0) > 0,
          "inputGuardBlockedCount > 0 after blocked polls/messages");

    LRESULT rCloseSkip = SendMessageW(hWnd, WM_SYSKEYDOWN, 'O', altODownFirst);
    Check(rCloseSkip == 0 && InterlockedCompareExchange(&shm->overlayOpen, 0, 0) == 0,
          "Alt+O closes overlay cleanly after SKIP sweep");

    // Verify 100% pass-through when overlay is CLOSED
    while (PeekMessageW(&drain, hWnd, 0, 0, PM_REMOVE)) {}
    PostMessageW(hWnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(80, 80));
    BOOL gotClosed = PeekMessageW(&msg, hWnd, 0, 0, PM_REMOVE);
    std::printf("  [INFO] Closed PeekMessageW: ret=%d msg=0x%X\n", gotClosed, msg.message);
    Check(gotClosed && msg.message == WM_LBUTTONDOWN,
          "PeekMessageW passes WM_LBUTTONDOWN through when overlay CLOSED");
    PostMessageW(hWnd, WM_LBUTTONUP, 0, MAKELPARAM(80, 80));
    while (PeekMessageW(&drain, hWnd, 0, 0, PM_REMOVE)) {}

    // === Part C: Reset -> IMMEDIATE full-frame mode + Overlay Reset survival ===
    InterlockedExchange(&shm->gameSpeedLinked, 0);
    pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    hr = dev->Reset(&pp);
    Check(SUCCEEDED(hr), "IDirect3DDevice9::Reset succeeded");
    Check(InterlockedCompareExchange(&shm->d3d9ImmediateActive, 0, 0) == 1,
          "d3d9ImmediateActive == 1 after Reset");

    InterlockedExchange(&shm->vsyncUnlockEnabled, 0);
    double immFpsOff = MeasurePresentFps(dev, 400);
    std::printf("  [INFO] Part C (IMM) unlock=OFF -> measured %.1f fps (mode=%ld, target=%ld)\n",
                immFpsOff,
                InterlockedCompareExchange(&shm->d3d9PacingMode, 0, 0),
                InterlockedCompareExchange(&shm->d3d9TargetFps, 0, 0));
    Check(InterlockedCompareExchange(&shm->d3d9PacingMode, 0, 0) == 1, "Pacing mode is IMM (1)");
    Check(immFpsOff >= 45.0 && immFpsOff <= 75.0, "IMM mode unlock=OFF paces at ~60 fps");

    InterlockedExchange(&shm->vsyncUnlockEnabled, 1);
    InterlockedExchange(&shm->gameSpeedMilli, 2000);
    double immFps2x = MeasurePresentFps(dev, 400);
    std::printf("  [INFO] Part C (IMM) unlock=ON @ 2.00x -> measured %.1f fps (target=%ld)\n",
                immFps2x, InterlockedCompareExchange(&shm->d3d9TargetFps, 0, 0));
    Check(immFps2x >= 90.0 && immFps2x <= 155.0, "IMM mode @ 2.00x paces at ~120 fps");

    InterlockedExchange(&shm->gameSpeedMilli, 5000);
    double immFps5x = MeasurePresentFps(dev, 400);
    std::printf("  [INFO] Part C (IMM) unlock=ON @ 5.00x -> measured %.1f fps (target=%ld)\n",
                immFps5x, InterlockedCompareExchange(&shm->d3d9TargetFps, 0, 0));
    Check(immFps5x <= 270.0 && immFps5x >= 140.0, "IMM mode @ 5.00x capped <= 270 fps");

    // Re-open overlay, click, Reset while open, Present after Reset, then close
    SendMessageW(hWnd, WM_SYSKEYDOWN, 'O', altODownFirst);
    Check(SUCCEEDED(dev->Present(nullptr, nullptr, nullptr, nullptr)), "Present with overlay OPEN in IMM OK");
    sendClick();
    pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    hr = dev->Reset(&pp);
    Check(SUCCEEDED(hr), "IDirect3DDevice9::Reset succeeds while overlay OPEN");
    hr = dev->Present(nullptr, nullptr, nullptr, nullptr);
    Check(SUCCEEDED(hr), "Present succeeds after Reset while overlay OPEN");
    Check(InterlockedCompareExchange(&shm->overlayExceptionCount, 0, 0) == 0,
          "Overlay exception count remains 0 after IMM Reset test");

    LRESULT rClose = SendMessageW(hWnd, WM_SYSKEYDOWN, 'O', altODownFirst);
    Check(rClose == 0 && InterlockedCompareExchange(&shm->overlayOpen, 0, 0) == 0,
          "Final Alt+O toggles overlay CLOSED");

    Sleep(40);
    DumpLogs(shm);

    // Unload hook DLL BEFORE releasing D3D9 device & HWND so ImGui DX9 releases cleanly
    FreeLibrary(hHook);

    dev->Release();
    d3d->Release();
    DestroyWindow(hWnd);

    UnmapViewOfFile(shm);
    CloseHandle(hShm);

    std::printf("=== Result: %s (failures=%d) ===\n", g_failures == 0 ? "ALL PASS" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
