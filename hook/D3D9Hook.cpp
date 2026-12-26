#include "D3D9Hook.h"
#include "Overlay.h"
#include "TimerHook.h"
#include "../shared/SharedConfig.h"
#include "MinHook.h"

#include <d3d9.h>
#include <mmsystem.h>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace {

constexpr double BASE_FPS = 60.0;
constexpr double MIN_TARGET_FPS = 30.0;
constexpr double MAX_TARGET_FPS = 240.0;

using PFN_Direct3DCreate9 = IDirect3D9*(WINAPI*)(UINT);
using PFN_D3D9_CreateDevice = HRESULT(STDMETHODCALLTYPE*)(
    IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
using PFN_D3D9_Reset = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
using PFN_D3D9_Present = HRESULT(STDMETHODCALLTYPE*)(
    IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);

MadeInHeavenShared* g_shm = nullptr;
LONGLONG g_qpcFreq = 0;

PFN_Direct3DCreate9 g_origDirect3DCreate9 = nullptr;
PFN_D3D9_CreateDevice g_origCreateDevice = nullptr;
PFN_D3D9_Reset g_origReset = nullptr;
PFN_D3D9_Present g_origPresent = nullptr;

std::atomic<bool> g_exportHooked{ false };
std::atomic<bool> g_createDeviceHooked{ false };
std::atomic<bool> g_resetHooked{ false };
std::atomic<bool> g_presentHooked{ false };
std::atomic<bool> g_immediateActive{ false };
std::atomic<bool> g_timerPeriodActive{ false };

// Frame limiter & smart-skip pacing state (called from game render thread)
SRWLOCK g_limiterLock = SRWLOCK_INIT;
LONGLONG g_nextFrameQpc = 0;
LONGLONG g_lastRealPresentQpc = 0;
double g_lastTargetFps = 0.0;
double g_skipRealCredit = 1.0;
double g_presentAvgUsEma = 0.0;
bool g_presentAvgInit = false;

template <typename T>
void** GetVTable(T* obj) {
    return *reinterpret_cast<void***>(obj);
}

DWORD GetModuleImageSize(HMODULE hMod) {
    if (!hMod) return 0;
    auto base = reinterpret_cast<uintptr_t>(hMod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt->OptionalHeader.SizeOfImage;
}

bool CreateOrEnableD3D9Hook(void* target, void* detour, void** original, const char* name) {
    if (!target || !detour) return false;
    MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st != MH_OK && st != MH_ERROR_ALREADY_CREATED) {
        SharedLogAppend(g_shm, "D3D9 MH_CreateHook(%s) failed: %d", name, static_cast<int>(st));
        return false;
    }
    st = MH_EnableHook(target);
    if (st != MH_OK && st != MH_ERROR_ENABLED) {
        SharedLogAppend(g_shm, "D3D9 MH_EnableHook(%s) failed: %d", name, static_cast<int>(st));
        return false;
    }
    return true;
}

void EnsureHighResTimer() {
    if (!g_timerPeriodActive.exchange(true)) {
        timeBeginPeriod(1);
    }
}

void UpdateCreateHookedFlag() {
    if (!g_shm) return;
    bool ready = g_exportHooked.load() || g_createDeviceHooked.load() || g_resetHooked.load();
    InterlockedExchange(&g_shm->d3d9CreateHooked, ready ? 1 : 0);
}

bool ShouldForceImmediate() {
    if (!g_shm) return false;
    return InterlockedCompareExchange(&g_shm->vsyncUnlockEnabled, 0, 0) != 0 ||
           InterlockedCompareExchange(&g_shm->forceImmediateOnCreate, 0, 0) != 0;
}

void PaceToTargetFps(double targetFps) {
    if (g_qpcFreq <= 0 || targetFps <= 0.0) return;
    EnsureHighResTimer();

    LONGLONG frameTicks = static_cast<LONGLONG>(static_cast<double>(g_qpcFreq) / targetFps);
    if (frameTicks <= 0) return;

    LONGLONG targetQpc = 0;
    {
        AcquireSRWLockExclusive(&g_limiterLock);
        LONGLONG now = GetOriginalQpc();
        if (g_nextFrameQpc == 0 ||
            std::fabs(targetFps - g_lastTargetFps) > 0.5 ||
            now > g_nextFrameQpc + frameTicks * 2) {
            g_nextFrameQpc = now + frameTicks;
            g_lastTargetFps = targetFps;
        }
        targetQpc = g_nextFrameQpc;
        g_nextFrameQpc = targetQpc + frameTicks;
        ReleaseSRWLockExclusive(&g_limiterLock);
    }

    const LONGLONG sleepThresholdTicks = g_qpcFreq / 400; // 2.5ms
    for (;;) {
        LONGLONG now = GetOriginalQpc();
        LONGLONG remain = targetQpc - now;
        if (remain <= 0) break;
        if (remain > sleepThresholdTicks) {
            CallOriginalSleep(1);
        } else {
            YieldProcessor();
        }
    }
}

HRESULT CallAndMeasureRealPresent(
    IDirect3DDevice9* self,
    const RECT* pSourceRect,
    const RECT* pDestRect,
    HWND hDestWindowOverride,
    const RGNDATA* pDirtyRegion) {

    OverlayOnBeforeRealPresent(self, hDestWindowOverride);

    LONGLONG t0 = GetOriginalQpc();
    HRESULT hr = g_origPresent(self, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
    LONGLONG t1 = GetOriginalQpc();

    RecordD3D9RealPresentCall();

    if (g_qpcFreq > 0 && t1 >= t0) {
        double us = (static_cast<double>(t1 - t0) * 1000000.0) / static_cast<double>(g_qpcFreq);
        AcquireSRWLockExclusive(&g_limiterLock);
        g_lastRealPresentQpc = t1;
        if (!g_presentAvgInit) {
            g_presentAvgUsEma = us;
            g_presentAvgInit = true;
        } else {
            g_presentAvgUsEma = g_presentAvgUsEma * 0.85 + us * 0.15;
        }
        LONG emaUs = static_cast<LONG>(g_presentAvgUsEma + 0.5);
        ReleaseSRWLockExclusive(&g_limiterLock);
        if (g_shm) {
            InterlockedExchange(&g_shm->d3d9PresentAvgUs, emaUs);
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_D3D9_Reset(
    IDirect3DDevice9* self,
    D3DPRESENT_PARAMETERS* pPresentationParameters) {

    OverlayOnBeforeReset();

    if (!pPresentationParameters || !ShouldForceImmediate()) {
        HRESULT hr = g_origReset(self, pPresentationParameters);
        OverlayOnAfterReset(hr);
        return hr;
    }

    D3DPRESENT_PARAMETERS modPP = *pPresentationParameters;
    UINT origInterval = modPP.PresentationInterval;
    modPP.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;

    HRESULT hr = g_origReset(self, &modPP);
    if (FAILED(hr)) {
        hr = g_origReset(self, pPresentationParameters);
        OverlayOnAfterReset(hr);
        SharedLogAppend(g_shm, "D3D9 Reset: IMMEDIATE failed, fallback hr=0x%08lX (orig=0x%X)",
                        static_cast<unsigned long>(hr), origInterval);
        return hr;
    }

    OverlayOnAfterReset(hr);
    g_immediateActive.store(true);
    if (g_shm) {
        InterlockedExchange(&g_shm->d3d9ImmediateActive, 1);
    }
    AcquireSRWLockExclusive(&g_limiterLock);
    g_nextFrameQpc = 0;
    g_skipRealCredit = 1.0;
    ReleaseSRWLockExclusive(&g_limiterLock);

    SharedLogAppend(g_shm, "D3D9 Reset: interval 0x%X -> IMMEDIATE (w=%u, h=%u, win=%d)",
                    origInterval, modPP.BackBufferWidth, modPP.BackBufferHeight, modPP.Windowed ? 1 : 0);
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_D3D9_Present(
    IDirect3DDevice9* self,
    const RECT* pSourceRect,
    const RECT* pDestRect,
    HWND hDestWindowOverride,
    const RGNDATA* pDirtyRegion) {

    RecordD3D9PresentCall();

    if (!g_shm || g_qpcFreq <= 0) {
        return CallAndMeasureRealPresent(self, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
    }

    const bool unlockOn = (InterlockedCompareExchange(&g_shm->vsyncUnlockEnabled, 0, 0) != 0);
    const bool immOn = g_immediateActive.load();

    // Case 1: Native VSync (no unlock, not rewritten to IMMEDIATE)
    if (!unlockOn && !immOn) {
        InterlockedExchange(&g_shm->d3d9PacingMode, 0);
        InterlockedExchange(&g_shm->d3d9TargetFps, 0);
        return CallAndMeasureRealPresent(self, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
    }

    // Case 3: Device is IMMEDIATE (full real Present paced to target FPS)
    if (immOn) {
        double targetFps = BASE_FPS;
        if (unlockOn) {
            targetFps = BASE_FPS * GetCurrentGameSpeedScale();
            if (targetFps < MIN_TARGET_FPS) targetFps = MIN_TARGET_FPS;
            if (targetFps > MAX_TARGET_FPS) targetFps = MAX_TARGET_FPS;
        }
        InterlockedExchange(&g_shm->d3d9PacingMode, 1); // IMM
        InterlockedExchange(&g_shm->d3d9TargetFps, static_cast<LONG>(std::lround(targetFps)));

        HRESULT hr = CallAndMeasureRealPresent(self, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
        PaceToTargetFps(targetFps);
        return hr;
    }

    // Case 2: Mid-session attached VSync device -> Bresenham Present Skipping (zero focus/window interference)
    double targetFps = BASE_FPS * GetCurrentGameSpeedScale();
    if (targetFps < MIN_TARGET_FPS) targetFps = MIN_TARGET_FPS;
    if (targetFps > MAX_TARGET_FPS) targetFps = MAX_TARGET_FPS;
    InterlockedExchange(&g_shm->d3d9PacingMode, 2); // SKIP
    InterlockedExchange(&g_shm->d3d9TargetFps, static_cast<LONG>(std::lround(targetFps)));

    if (targetFps <= 60.5) {
        AcquireSRWLockExclusive(&g_limiterLock);
        g_skipRealCredit = 1.0;
        ReleaseSRWLockExclusive(&g_limiterLock);
        return CallAndMeasureRealPresent(self, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
    }

    const double effScale = targetFps / BASE_FPS; // (1.0, 4.0]
    bool doRealPresent = false;
    {
        AcquireSRWLockExclusive(&g_limiterLock);
        g_skipRealCredit += 1.0 / effScale;
        if (g_skipRealCredit >= 1.0) {
            g_skipRealCredit -= 1.0;
            doRealPresent = true;
        }
        ReleaseSRWLockExclusive(&g_limiterLock);
    }

    HRESULT hr = S_OK;
    if (doRealPresent) {
        hr = CallAndMeasureRealPresent(self, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
    }
    // Keep average rate capped at targetFps WITHOUT inserting extra wait right after a slow real Present.
    // Using a short catch-up window lets skipped frames immediately recover the exact 2x/3x/4x cadence.
    {
        EnsureHighResTimer();
        LONGLONG frameTicks = static_cast<LONGLONG>(static_cast<double>(g_qpcFreq) / targetFps);
        if (frameTicks > 0) {
            LONGLONG waitUntil = 0;
            AcquireSRWLockExclusive(&g_limiterLock);
            LONGLONG now = GetOriginalQpc();
            if (g_nextFrameQpc == 0 || std::fabs(targetFps - g_lastTargetFps) > 0.5) {
                g_nextFrameQpc = now + frameTicks;
                g_lastTargetFps = targetFps;
            } else if (now > g_nextFrameQpc + frameTicks * 8) {
                // Prevent huge burst only after a long stall/pause (>8 frames)
                g_nextFrameQpc = now;
            }
            waitUntil = g_nextFrameQpc;
            g_nextFrameQpc += frameTicks;
            ReleaseSRWLockExclusive(&g_limiterLock);

            const LONGLONG sleepThresholdTicks = g_qpcFreq / 400; // 2.5ms
            for (;;) {
                LONGLONG nowLoop = GetOriginalQpc();
                LONGLONG remain = waitUntil - nowLoop;
                if (remain <= 0) break;
                if (remain > sleepThresholdTicks) {
                    CallOriginalSleep(1);
                } else {
                    YieldProcessor();
                }
            }
        }
    }
    return hr;
}

void InstallDeviceVTableHooks(IDirect3DDevice9* dev) {
    if (!dev) return;
    void** vt = GetVTable(dev);
    if (!g_resetHooked.load()) {
        if (CreateOrEnableD3D9Hook(vt[16], reinterpret_cast<void*>(&Hook_D3D9_Reset),
                                   reinterpret_cast<void**>(&g_origReset), "IDirect3DDevice9::Reset")) {
            g_resetHooked.store(true);
            SharedLogAppend(g_shm, "D3D9 Reset hook installed (dynamic)");
        }
    }
    if (!g_presentHooked.load()) {
        if (CreateOrEnableD3D9Hook(vt[17], reinterpret_cast<void*>(&Hook_D3D9_Present),
                                   reinterpret_cast<void**>(&g_origPresent), "IDirect3DDevice9::Present")) {
            g_presentHooked.store(true);
            if (g_shm) {
                InterlockedExchange(&g_shm->d3d9PresentHooked, 1);
            }
            SharedLogAppend(g_shm, "D3D9 Present hook installed (dynamic)");
        }
    }
    UpdateCreateHookedFlag();
}

HRESULT STDMETHODCALLTYPE Hook_D3D9_CreateDevice(
    IDirect3D9* self,
    UINT Adapter,
    D3DDEVTYPE DeviceType,
    HWND hFocusWindow,
    DWORD BehaviorFlags,
    D3DPRESENT_PARAMETERS* pPresentationParameters,
    IDirect3DDevice9** ppReturnedDeviceInterface) {

    HRESULT hr = E_FAIL;
    bool forcedImmediate = false;
    UINT origInterval = 0;

    if (pPresentationParameters && ShouldForceImmediate()) {
        D3DPRESENT_PARAMETERS modPP = *pPresentationParameters;
        origInterval = modPP.PresentationInterval;
        modPP.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        hr = g_origCreateDevice(self, Adapter, DeviceType, hFocusWindow, BehaviorFlags,
                                &modPP, ppReturnedDeviceInterface);
        if (SUCCEEDED(hr)) {
            forcedImmediate = true;
            g_immediateActive.store(true);
            if (g_shm) {
                InterlockedExchange(&g_shm->d3d9ImmediateActive, 1);
            }
            SharedLogAppend(g_shm, "D3D9 CreateDevice: interval 0x%X -> IMMEDIATE (w=%u, h=%u, win=%d)",
                            origInterval, modPP.BackBufferWidth, modPP.BackBufferHeight, modPP.Windowed ? 1 : 0);
        } else {
            SharedLogAppend(g_shm, "D3D9 CreateDevice: IMMEDIATE failed (0x%08lX), retrying original",
                            static_cast<unsigned long>(hr));
        }
    }

    if (!forcedImmediate) {
        hr = g_origCreateDevice(self, Adapter, DeviceType, hFocusWindow, BehaviorFlags,
                                pPresentationParameters, ppReturnedDeviceInterface);
    }

    if (SUCCEEDED(hr) && ppReturnedDeviceInterface && *ppReturnedDeviceInterface) {
        InstallDeviceVTableHooks(*ppReturnedDeviceInterface);
    }
    return hr;
}

void InstallIDirect3D9VTableHooks(IDirect3D9* d3d) {
    if (!d3d || g_createDeviceHooked.load()) return;
    void** vt = GetVTable(d3d);
    if (CreateOrEnableD3D9Hook(vt[16], reinterpret_cast<void*>(&Hook_D3D9_CreateDevice),
                               reinterpret_cast<void**>(&g_origCreateDevice), "IDirect3D9::CreateDevice")) {
        g_createDeviceHooked.store(true);
        UpdateCreateHookedFlag();
        SharedLogAppend(g_shm, "D3D9 CreateDevice hook installed (dynamic)");
    }
}

IDirect3D9* WINAPI Hook_Direct3DCreate9(UINT SDKVersion) {
    IDirect3D9* d3d = g_origDirect3DCreate9(SDKVersion);
    if (d3d && !g_createDeviceHooked.load()) {
        InstallIDirect3D9VTableHooks(d3d);
    }
    return d3d;
}

void TryInstallExportAndRvaHooks(HMODULE hD3D9) {
    if (!hD3D9) return;
    auto base = reinterpret_cast<uintptr_t>(hD3D9);
    DWORD imgSize = GetModuleImageSize(hD3D9);

    if (!g_exportHooked.load()) {
        void* pCreate9 = reinterpret_cast<void*>(GetProcAddress(hD3D9, "Direct3DCreate9"));
        if (pCreate9 && CreateOrEnableD3D9Hook(pCreate9, reinterpret_cast<void*>(&Hook_Direct3DCreate9),
                                               reinterpret_cast<void**>(&g_origDirect3DCreate9), "Direct3DCreate9")) {
            g_exportHooked.store(true);
            SharedLogAppend(g_shm, "d3d9!Direct3DCreate9 hook installed (no dummy device)");
        }
    }

    if (g_shm) {
        auto tryHookByModRva = [](const wchar_t* modName, uint32_t rva, void* detour,
                                  void** origOut, std::atomic<bool>& flag, const char* label) -> bool {
            if (flag.load() || rva == 0) return false;
            const wchar_t* name = (modName && modName[0]) ? modName : L"d3d9.dll";
            HMODULE hMod = GetModuleHandleW(name);
            if (!hMod) return false;
            DWORD size = GetModuleImageSize(hMod);
            if (size == 0 || rva >= size) return false;
            auto target = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(hMod) + rva);
            if (CreateOrEnableD3D9Hook(target, detour, origOut, label)) {
                flag.store(true);
                SharedLogAppend(g_shm, "D3D9 %s hooked via %ls+0x%X", label, name, rva);
                return true;
            }
            return false;
        };

        tryHookByModRva(g_shm->d3d9ModCreateDevice, g_shm->d3d9RvaCreateDevice,
                        reinterpret_cast<void*>(&Hook_D3D9_CreateDevice),
                        reinterpret_cast<void**>(&g_origCreateDevice),
                        g_createDeviceHooked, "CreateDevice");

        tryHookByModRva(g_shm->d3d9ModReset, g_shm->d3d9RvaReset,
                        reinterpret_cast<void*>(&Hook_D3D9_Reset),
                        reinterpret_cast<void**>(&g_origReset),
                        g_resetHooked, "Reset");

        if (tryHookByModRva(g_shm->d3d9ModPresent, g_shm->d3d9RvaPresent,
                            reinterpret_cast<void*>(&Hook_D3D9_Present),
                            reinterpret_cast<void**>(&g_origPresent),
                            g_presentHooked, "Present")) {
            InterlockedExchange(&g_shm->d3d9PresentHooked, 1);
        }
    }

    UpdateCreateHookedFlag();
}

} // namespace

void InitD3D9Hooks(MadeInHeavenShared* shm) {
    g_shm = shm;
    OverlayInit(shm);
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    g_qpcFreq = freq.QuadPart;

    // ZERO game-process window/device creation: only attach if d3d9.dll is already loaded.
    HMODULE hD3D9 = GetModuleHandleW(L"d3d9.dll");
    if (!hD3D9) return;
    TryInstallExportAndRvaHooks(hD3D9);
}

void PollD3D9Hooks() {
    HMODULE hD3D9 = GetModuleHandleW(L"d3d9.dll");
    if (!hD3D9) return;
    if (!g_exportHooked.load() || !g_createDeviceHooked.load() ||
        !g_resetHooked.load() || !g_presentHooked.load()) {
        TryInstallExportAndRvaHooks(hD3D9);
    }
}

void ShutdownD3D9Hooks() {
    OverlayShutdown();
    if (g_timerPeriodActive.exchange(false)) {
        timeEndPeriod(1);
    }
    g_exportHooked.store(false);
    g_createDeviceHooked.store(false);
    g_resetHooked.store(false);
    g_presentHooked.store(false);
    g_immediateActive.store(false);
    if (g_shm) {
        InterlockedExchange(&g_shm->d3d9CreateHooked, 0);
        InterlockedExchange(&g_shm->d3d9PresentHooked, 0);
        InterlockedExchange(&g_shm->d3d9ImmediateActive, 0);
        InterlockedExchange(&g_shm->d3d9PacingMode, 0);
        InterlockedExchange(&g_shm->d3d9TargetFps, 0);
    }
}
