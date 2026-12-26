#include "TimerHook.h"
#include "../shared/SharedConfig.h"
#include "MinHook.h"

#include <intrin.h>
#include <mmsystem.h>
#include <atomic>
#include <cstdint>

namespace {

using PFN_QueryPerformanceCounter = BOOL(WINAPI*)(LARGE_INTEGER*);
using PFN_GetTickCount = DWORD(WINAPI*)();
using PFN_GetTickCount64 = ULONGLONG(WINAPI*)();
using PFN_timeGetTime = DWORD(WINAPI*)();
using PFN_GetSystemTimeAsFileTime = void(WINAPI*)(LPFILETIME);

struct MIH_UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};

struct MIH_LDR_DLL_LOADED_NOTIFICATION_DATA {
    ULONG Flags;
    const MIH_UNICODE_STRING* FullDllName;
    const MIH_UNICODE_STRING* BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
};

struct MIH_LDR_DLL_UNLOADED_NOTIFICATION_DATA {
    ULONG Flags;
    const MIH_UNICODE_STRING* FullDllName;
    const MIH_UNICODE_STRING* BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
};

union MIH_LDR_DLL_NOTIFICATION_DATA {
    MIH_LDR_DLL_LOADED_NOTIFICATION_DATA Loaded;
    MIH_LDR_DLL_UNLOADED_NOTIFICATION_DATA Unloaded;
};

constexpr ULONG MIH_LDR_DLL_NOTIFICATION_REASON_LOADED = 1;
constexpr ULONG MIH_LDR_DLL_NOTIFICATION_REASON_UNLOADED = 2;

using PFN_LdrDllNotification = VOID(CALLBACK*)(ULONG, const MIH_LDR_DLL_NOTIFICATION_DATA*, PVOID);
using PFN_LdrRegisterDllNotification = LONG(NTAPI*)(ULONG, PFN_LdrDllNotification, PVOID, PVOID*);
using PFN_LdrUnregisterDllNotification = LONG(NTAPI*)(PVOID);

struct ExcludedModuleSpec {
    const wchar_t* name;
    bool isVideoMedia;
};

// Audio DLLs + Windows video/media/decoder DLLs excluded from timer scaling so
// OP/ED movie clocks and audio engines stay synced at 1.00x real time.
const ExcludedModuleSpec kExcludedModules[] = {
    // Audio (existing)
    { L"XAudio2_7.dll", false },
    { L"audioses.dll", false },
    { L"MMDevApi.dll", false },
    { L"dsound.dll", false },

    // DirectShow
    { L"quartz.dll", true },
    { L"qasf.dll", true },
    { L"qedit.dll", true },
    { L"qcap.dll", true },
    { L"qdvd.dll", true },
    { L"devenum.dll", true },
    { L"amstream.dll", true },

    // Media Foundation (Windows 10/11)
    { L"mfplat.dll", true },
    { L"mf.dll", true },
    { L"mfcore.dll", true },
    { L"mfreadwrite.dll", true },
    { L"mfsrcsnk.dll", true },
    { L"mfmp4srcsnk.dll", true },
    { L"mfasfsrcsnk.dll", true },
    { L"mfmpeg2srcsnk.dll", true },
    { L"mfsensorgroup.dll", true },
    { L"mfperfhelper.dll", true },
    { L"evr.dll", true },
    { L"rtworkq.dll", true },
    { L"dxva2.dll", true },

    // Codecs / WMV / MPEG / AAC / Video Processing
    { L"wmvcore.dll", true },
    { L"wmvdecod.dll", true },
    { L"wmvdmod.dll", true },
    { L"wmadmod.dll", true },
    { L"wmasf.dll", true },
    { L"mp4sdecd.dll", true },
    { L"msmpeg2vdec.dll", true },
    { L"msmpeg2adec.dll", true },
    { L"msauddecmft.dll", true },
    { L"msvproc.dll", true },
    { L"colorcnv.dll", true },
    { L"avrt.dll", true },

    // Video Middleware
    { L"binkw32.dll", true },
    { L"bink2w32.dll", true },
};

constexpr size_t kExcludedModuleCount = sizeof(kExcludedModules) / sizeof(kExcludedModules[0]);
static_assert(kExcludedModuleCount <= 64, "kExcludedModules must fit in uint64_t log mask");

struct ModuleRange {
    uintptr_t start = 0;
    uintptr_t end = 0;
    bool isVideoMedia = false;
};

constexpr int MAX_EXCLUDED_MODULES = 64;

MadeInHeavenShared* g_shm = nullptr;
HMODULE g_selfModule = nullptr;
DWORD g_workerTid = 0;
PVOID g_dllNotifyCookie = nullptr;
PFN_LdrUnregisterDllNotification g_fnLdrUnregister = nullptr;

PFN_QueryPerformanceCounter g_origQPC = nullptr;
PFN_GetTickCount g_origGetTickCount = nullptr;
PFN_GetTickCount64 g_origGetTickCount64 = nullptr;
PFN_timeGetTime g_origTimeGetTime = nullptr;
PFN_GetSystemTimeAsFileTime g_origGetSystemTimeAsFileTime = nullptr;

std::atomic<bool> g_hooksInstalled{ false };
std::atomic<int> g_excludedCount{ 0 };
ModuleRange g_excludedRanges[MAX_EXCLUDED_MODULES]{};
SRWLOCK g_excludedLock = SRWLOCK_INIT;

// Deferred one-time logging for video/media DLL exclusions (safe outside loader lock)
std::atomic<uint64_t> g_pendingMediaLogMask{ 0 };
std::atomic<uint64_t> g_loggedMediaMask{ 0 };

// Per-second call counters (non-excluded game calls)
std::atomic<LONG> g_cntQpc{ 0 };
std::atomic<LONG> g_cntGtc{ 0 };
std::atomic<LONG> g_cntGtc64{ 0 };
std::atomic<LONG> g_cntTgt{ 0 };
std::atomic<LONG> g_cntFileTime{ 0 };
std::atomic<LONG> g_cntD3d9Present{ 0 };
std::atomic<LONG> g_cntD3d9RealPresent{ 0 };
ULONGLONG g_lastRateTickMs = 0;

struct ScaledClock64 {
    SRWLOCK lock = SRWLOCK_INIT;
    bool initialized = false;
    uint64_t lastReal = 0;
    double virtualAccum = 0.0;
    uint64_t lastReturned = 0;

    uint64_t Step(uint64_t realNow, double scale) {
        AcquireSRWLockExclusive(&lock);
        if (!initialized) {
            initialized = true;
            lastReal = realNow;
            virtualAccum = static_cast<double>(realNow);
            lastReturned = realNow;
            ReleaseSRWLockExclusive(&lock);
            return realNow;
        }
        uint64_t delta = (realNow > lastReal) ? (realNow - lastReal) : 0;
        lastReal = realNow;
        virtualAccum += static_cast<double>(delta) * scale;
        uint64_t out = static_cast<uint64_t>(virtualAccum);
        if (out < lastReturned) {
            out = lastReturned;
        }
        lastReturned = out;
        ReleaseSRWLockExclusive(&lock);
        return out;
    }
};

struct ScaledClock32 {
    SRWLOCK lock = SRWLOCK_INIT;
    bool initialized = false;
    uint32_t lastReal = 0;
    double virtualAccum = 0.0;
    uint64_t lastReturned = 0;

    uint32_t Step(uint32_t realNow, double scale) {
        AcquireSRWLockExclusive(&lock);
        if (!initialized) {
            initialized = true;
            lastReal = realNow;
            virtualAccum = static_cast<double>(realNow);
            lastReturned = static_cast<uint64_t>(realNow);
            ReleaseSRWLockExclusive(&lock);
            return realNow;
        }
        uint32_t diff = realNow - lastReal; // wrap-safe unsigned subtraction
        uint64_t delta = (diff <= 0x80000000u) ? static_cast<uint64_t>(diff) : 0;
        lastReal = realNow;
        virtualAccum += static_cast<double>(delta) * scale;
        uint64_t out = static_cast<uint64_t>(virtualAccum);
        if (out < lastReturned) {
            out = lastReturned;
        }
        lastReturned = out;
        ReleaseSRWLockExclusive(&lock);
        return static_cast<uint32_t>(out & 0xFFFFFFFFu);
    }
};

ScaledClock64 g_qpcClock;
ScaledClock64 g_gtc64Clock;
ScaledClock32 g_gtc32Clock;
ScaledClock32 g_tgtClock;

wchar_t AsciiToLowerW(wchar_t ch) {
    return (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch - L'A' + L'a') : ch;
}

bool UnicodeEqualsAsciiI(const MIH_UNICODE_STRING* ustr, const wchar_t* lit) {
    if (!ustr || !ustr->Buffer || !lit) return false;
    size_t uLen = static_cast<size_t>(ustr->Length) / sizeof(wchar_t);
    size_t i = 0;
    while (i < uLen && lit[i] != L'\0') {
        if (AsciiToLowerW(ustr->Buffer[i]) != AsciiToLowerW(lit[i])) {
            return false;
        }
        ++i;
    }
    return (i == uLen && lit[i] == L'\0');
}

int FindExcludedModuleIndex(const MIH_UNICODE_STRING* baseDllName) {
    if (!baseDllName || !baseDllName->Buffer || baseDllName->Length == 0) return -1;
    for (size_t i = 0; i < kExcludedModuleCount; ++i) {
        if (UnicodeEqualsAsciiI(baseDllName, kExcludedModules[i].name)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

LONG CountVideoMediaLocked(int count) {
    LONG mediaCount = 0;
    for (int i = 0; i < count; ++i) {
        if (g_excludedRanges[i].isVideoMedia) {
            ++mediaCount;
        }
    }
    return mediaCount;
}

void FlushPendingMediaLogs() {
    uint64_t pending = g_pendingMediaLogMask.exchange(0, std::memory_order_acq_rel);
    if (pending == 0 || !g_shm) return;
    uint64_t already = g_loggedMediaMask.fetch_or(pending, std::memory_order_acq_rel);
    uint64_t newlyLogged = pending & ~already;
    if (newlyLogged == 0) return;

    for (size_t i = 0; i < kExcludedModuleCount; ++i) {
        uint64_t bit = 1ull << i;
        if ((newlyLogged & bit) != 0 && kExcludedModules[i].isVideoMedia) {
            SharedLogAppend(g_shm, "Timer: excluded media DLL %ls", kExcludedModules[i].name);
        }
    }
}

// Loader-lock safe: no GetModuleHandle, LoadLibrary, heap allocation, or logging inside callback.
VOID CALLBACK OnDllNotification(
    ULONG notificationReason,
    const MIH_LDR_DLL_NOTIFICATION_DATA* notificationData,
    PVOID /*context*/) {
    if (!g_hooksInstalled.load(std::memory_order_acquire) || !notificationData) return;

    if (notificationReason == MIH_LDR_DLL_NOTIFICATION_REASON_LOADED) {
        int idx = FindExcludedModuleIndex(notificationData->Loaded.BaseDllName);
        if (idx < 0) return;

        auto base = reinterpret_cast<uintptr_t>(notificationData->Loaded.DllBase);
        ULONG size = notificationData->Loaded.SizeOfImage;
        if (base == 0 || size == 0) return;

        uintptr_t end = base + size;
        if (end <= base) return;

        bool isMedia = kExcludedModules[idx].isVideoMedia;
        AcquireSRWLockExclusive(&g_excludedLock);
        int count = g_excludedCount.load(std::memory_order_relaxed);
        bool exists = false;
        for (int i = 0; i < count; ++i) {
            if (g_excludedRanges[i].start == base) {
                g_excludedRanges[i].end = end;
                g_excludedRanges[i].isVideoMedia = isMedia;
                exists = true;
                break;
            }
        }
        if (!exists && count < MAX_EXCLUDED_MODULES) {
            g_excludedRanges[count] = ModuleRange{ base, end, isMedia };
            ++count;
            g_excludedCount.store(count, std::memory_order_release);
        }
        LONG mediaCount = CountVideoMediaLocked(count);
        ReleaseSRWLockExclusive(&g_excludedLock);

        if (g_shm) {
            InterlockedExchange(&g_shm->timerExcludedMediaCount, mediaCount);
        }
        if (isMedia) {
            g_pendingMediaLogMask.fetch_or(1ull << static_cast<size_t>(idx), std::memory_order_release);
        }
    } else if (notificationReason == MIH_LDR_DLL_NOTIFICATION_REASON_UNLOADED) {
        auto base = reinterpret_cast<uintptr_t>(notificationData->Unloaded.DllBase);
        if (base == 0) return;

        AcquireSRWLockExclusive(&g_excludedLock);
        int count = g_excludedCount.load(std::memory_order_relaxed);
        bool changed = false;
        for (int i = 0; i < count; ++i) {
            if (g_excludedRanges[i].start == base) {
                g_excludedRanges[i] = g_excludedRanges[count - 1];
                --count;
                changed = true;
                break;
            }
        }
        if (changed) {
            g_excludedCount.store(count, std::memory_order_release);
        }
        LONG mediaCount = CountVideoMediaLocked(count);
        ReleaseSRWLockExclusive(&g_excludedLock);

        if (changed && g_shm) {
            InterlockedExchange(&g_shm->timerExcludedMediaCount, mediaCount);
        }
    }
}

bool GetModuleImageRange(HMODULE hMod, ModuleRange& outRange, bool isVideoMedia) {
    if (!hMod) return false;
    auto base = reinterpret_cast<uintptr_t>(hMod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    outRange.start = base;
    outRange.end = base + nt->OptionalHeader.SizeOfImage;
    outRange.isVideoMedia = isVideoMedia;
    return outRange.end > outRange.start;
}

bool IsCallerExcluded(void* retAddr) {
    if (g_workerTid != 0 && GetCurrentThreadId() == g_workerTid) {
        return true;
    }
    auto addr = reinterpret_cast<uintptr_t>(retAddr);
    AcquireSRWLockShared(&g_excludedLock);
    int count = g_excludedCount.load(std::memory_order_relaxed);
    bool excluded = false;
    for (int i = 0; i < count; ++i) {
        if (addr >= g_excludedRanges[i].start && addr < g_excludedRanges[i].end) {
            excluded = true;
            break;
        }
    }
    ReleaseSRWLockShared(&g_excludedLock);
    return excluded;
}

double CurrentTimerScale() {
    if (!g_shm) return 1.0;
    if (InterlockedCompareExchange(&g_shm->enabled, 0, 0) == 0 ||
        InterlockedCompareExchange(&g_shm->gameSpeedEnabled, 0, 0) == 0) {
        InterlockedExchange(&g_shm->timerScaledActive, 0);
        return 1.0;
    }

    LONG milli = MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI;
    if (InterlockedCompareExchange(&g_shm->gameSpeedLinked, 0, 0) != 0) {
        milli = ClampSpeedMilli(InterlockedCompareExchange(&g_shm->speedMilli, 0, 0));
    } else {
        milli = ClampGameSpeedMilli(InterlockedCompareExchange(&g_shm->gameSpeedMilli, 0, 0));
    }

    bool active = (milli != MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI);
    InterlockedExchange(&g_shm->timerScaledActive, active ? 1 : 0);
    return static_cast<double>(milli) / 1000.0;
}

BOOL WINAPI Hook_QueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount) {
    BOOL ok = g_origQPC(lpPerformanceCount);
    if (!ok || !lpPerformanceCount) return ok;
    if (IsCallerExcluded(_ReturnAddress())) {
        return ok;
    }
    g_cntQpc.fetch_add(1, std::memory_order_relaxed);
    double scale = CurrentTimerScale();
    uint64_t raw = (lpPerformanceCount->QuadPart > 0)
                       ? static_cast<uint64_t>(lpPerformanceCount->QuadPart)
                       : 0;
    uint64_t scaled = g_qpcClock.Step(raw, scale);
    lpPerformanceCount->QuadPart = static_cast<LONGLONG>(scaled & 0x7FFFFFFFFFFFFFFFull);
    return TRUE;
}

DWORD WINAPI Hook_GetTickCount() {
    DWORD raw = g_origGetTickCount();
    if (IsCallerExcluded(_ReturnAddress())) {
        return raw;
    }
    g_cntGtc.fetch_add(1, std::memory_order_relaxed);
    double scale = CurrentTimerScale();
    return g_gtc32Clock.Step(raw, scale);
}

ULONGLONG WINAPI Hook_GetTickCount64() {
    ULONGLONG raw = g_origGetTickCount64();
    if (IsCallerExcluded(_ReturnAddress())) {
        return raw;
    }
    g_cntGtc64.fetch_add(1, std::memory_order_relaxed);
    double scale = CurrentTimerScale();
    return g_gtc64Clock.Step(raw, scale);
}

DWORD WINAPI Hook_timeGetTime() {
    DWORD raw = g_origTimeGetTime();
    if (IsCallerExcluded(_ReturnAddress())) {
        return raw;
    }
    g_cntTgt.fetch_add(1, std::memory_order_relaxed);
    double scale = CurrentTimerScale();
    return g_tgtClock.Step(raw, scale);
}

void WINAPI Hook_GetSystemTimeAsFileTime(LPFILETIME lpSystemTimeAsFileTime) {
    // Diagnostic-only hook: never alter wall-clock time so save timestamps stay valid.
    g_origGetSystemTimeAsFileTime(lpSystemTimeAsFileTime);
    if (!IsCallerExcluded(_ReturnAddress())) {
        g_cntFileTime.fetch_add(1, std::memory_order_relaxed);
    }
}

bool HookApiExport(const wchar_t* moduleName, const char* procName, void* detour, void** origOut) {
    HMODULE hMod = GetModuleHandleW(moduleName);
    if (!hMod) return false;
    void* target = reinterpret_cast<void*>(GetProcAddress(hMod, procName));
    if (!target) return false;
    MH_STATUS st = MH_CreateHook(target, detour, origOut);
    if (st != MH_OK && st != MH_ERROR_ALREADY_CREATED) {
        SharedLogAppend(g_shm, "Timer MH_CreateHook(%s) failed: %d", procName, static_cast<int>(st));
        return false;
    }
    st = MH_EnableHook(target);
    if (st != MH_OK && st != MH_ERROR_ENABLED) {
        SharedLogAppend(g_shm, "Timer MH_EnableHook(%s) failed: %d", procName, static_cast<int>(st));
        return false;
    }
    return true;
}

} // namespace

void RefreshTimerExcludedModules() {
    ModuleRange temp[MAX_EXCLUDED_MODULES]{};
    int count = 0;
    uint64_t seenMediaMask = 0;

    if (g_selfModule && count < MAX_EXCLUDED_MODULES) {
        if (GetModuleImageRange(g_selfModule, temp[count], false)) {
            ++count;
        }
    }
    for (size_t i = 0; i < kExcludedModuleCount; ++i) {
        if (count >= MAX_EXCLUDED_MODULES) break;
        HMODULE h = GetModuleHandleW(kExcludedModules[i].name);
        if (h && GetModuleImageRange(h, temp[count], kExcludedModules[i].isVideoMedia)) {
            if (kExcludedModules[i].isVideoMedia) {
                seenMediaMask |= (1ull << i);
            }
            ++count;
        }
    }

    AcquireSRWLockExclusive(&g_excludedLock);
    for (int i = 0; i < count; ++i) {
        g_excludedRanges[i] = temp[i];
    }
    g_excludedCount.store(count, std::memory_order_release);
    LONG mediaCount = CountVideoMediaLocked(count);
    ReleaseSRWLockExclusive(&g_excludedLock);

    if (g_shm) {
        InterlockedExchange(&g_shm->timerExcludedMediaCount, mediaCount);
    }
    if (seenMediaMask != 0) {
        g_pendingMediaLogMask.fetch_or(seenMediaMask, std::memory_order_release);
        FlushPendingMediaLogs();
    }
}

void RecordD3D9PresentCall() {
    g_cntD3d9Present.fetch_add(1, std::memory_order_relaxed);
}

void RecordD3D9RealPresentCall() {
    g_cntD3d9RealPresent.fetch_add(1, std::memory_order_relaxed);
}

void UpdateTimerRateStats() {
    FlushPendingMediaLogs();
    if (!g_shm) return;
    ULONGLONG now = GetOriginalTickCount64();
    if (g_lastRateTickMs == 0) {
        g_lastRateTickMs = now;
        return;
    }
    ULONGLONG elapsed = now - g_lastRateTickMs;
    if (elapsed < 1000) return;
    g_lastRateTickMs = now;

    auto scaleRate = [elapsed](LONG count) -> LONG {
        return static_cast<LONG>((static_cast<double>(count) * 1000.0) / static_cast<double>(elapsed) + 0.5);
    };

    InterlockedExchange(&g_shm->rateQpcPerSec, scaleRate(g_cntQpc.exchange(0, std::memory_order_relaxed)));
    InterlockedExchange(&g_shm->rateGtcPerSec, scaleRate(g_cntGtc.exchange(0, std::memory_order_relaxed)));
    InterlockedExchange(&g_shm->rateGtc64PerSec, scaleRate(g_cntGtc64.exchange(0, std::memory_order_relaxed)));
    InterlockedExchange(&g_shm->rateTgtPerSec, scaleRate(g_cntTgt.exchange(0, std::memory_order_relaxed)));
    InterlockedExchange(&g_shm->rateFileTimePerSec, scaleRate(g_cntFileTime.exchange(0, std::memory_order_relaxed)));
    InterlockedExchange(&g_shm->rateD3d9PresentPerSec, scaleRate(g_cntD3d9Present.exchange(0, std::memory_order_relaxed)));
    InterlockedExchange(&g_shm->rateD3d9RealPresentPerSec, scaleRate(g_cntD3d9RealPresent.exchange(0, std::memory_order_relaxed)));
}

bool InstallTimerHooks(MadeInHeavenShared* shm, HMODULE selfModule, DWORD workerTid) {
    if (g_hooksInstalled.load()) return true;

    g_shm = shm;
    g_selfModule = selfModule;
    g_workerTid = workerTid;
    g_pendingMediaLogMask.store(0, std::memory_order_release);
    g_loggedMediaMask.store(0, std::memory_order_release);
    RefreshTimerExcludedModules();

    if (!GetModuleHandleW(L"winmm.dll")) {
        LoadLibraryW(L"winmm.dll");
    }

    bool okQpc = HookApiExport(L"kernel32.dll", "QueryPerformanceCounter",
                               reinterpret_cast<void*>(&Hook_QueryPerformanceCounter),
                               reinterpret_cast<void**>(&g_origQPC));
    bool okGtc32 = HookApiExport(L"kernel32.dll", "GetTickCount",
                                 reinterpret_cast<void*>(&Hook_GetTickCount),
                                 reinterpret_cast<void**>(&g_origGetTickCount));
    bool okGtc64 = HookApiExport(L"kernel32.dll", "GetTickCount64",
                                 reinterpret_cast<void*>(&Hook_GetTickCount64),
                                 reinterpret_cast<void**>(&g_origGetTickCount64));
    bool okTgt = HookApiExport(L"winmm.dll", "timeGetTime",
                               reinterpret_cast<void*>(&Hook_timeGetTime),
                               reinterpret_cast<void**>(&g_origTimeGetTime));
    bool okFt = HookApiExport(L"kernel32.dll", "GetSystemTimeAsFileTime",
                              reinterpret_cast<void*>(&Hook_GetSystemTimeAsFileTime),
                              reinterpret_cast<void**>(&g_origGetSystemTimeAsFileTime));

    g_lastRateTickMs = GetOriginalTickCount64();

    bool allOk = okQpc && okGtc32 && okGtc64 && okTgt;
    if (okQpc || okGtc32 || okGtc64 || okTgt) {
        g_hooksInstalled.store(true, std::memory_order_release);
        if (g_shm) {
            InterlockedExchange(&g_shm->timerHooked, 1);
        }

        // Register instant DLL load/unload notification so dynamically loaded movie/decoder DLLs
        // are excluded from timer scaling immediately upon load (zero polling gap).
        bool notifyOk = false;
        HMODULE hNtDll = GetModuleHandleW(L"ntdll.dll");
        if (hNtDll && !g_dllNotifyCookie) {
            auto fnReg = reinterpret_cast<PFN_LdrRegisterDllNotification>(
                GetProcAddress(hNtDll, "LdrRegisterDllNotification"));
            g_fnLdrUnregister = reinterpret_cast<PFN_LdrUnregisterDllNotification>(
                GetProcAddress(hNtDll, "LdrUnregisterDllNotification"));
            if (fnReg && g_fnLdrUnregister) {
                LONG st = fnReg(0, OnDllNotification, nullptr, &g_dllNotifyCookie);
                notifyOk = (st == 0 && g_dllNotifyCookie != nullptr);
            }
        }
        RefreshTimerExcludedModules();

        SharedLogAppend(g_shm, "Timer hooks (QPC=%d GTC=%d GTC64=%d TGT=%d FT=%d, Sleep=UNHOOKED, DllNotify=%d)",
                        okQpc ? 1 : 0, okGtc32 ? 1 : 0, okGtc64 ? 1 : 0, okTgt ? 1 : 0,
                        okFt ? 1 : 0, notifyOk ? 1 : 0);
    }
    return allOk;
}

void ShutdownTimerHooks() {
    g_hooksInstalled.store(false, std::memory_order_release);
    if (g_dllNotifyCookie && g_fnLdrUnregister) {
        g_fnLdrUnregister(g_dllNotifyCookie);
        g_dllNotifyCookie = nullptr;
    }
    g_fnLdrUnregister = nullptr;
    if (g_shm) {
        InterlockedExchange(&g_shm->timerHooked, 0);
        InterlockedExchange(&g_shm->timerScaledActive, 0);
        InterlockedExchange(&g_shm->timerExcludedMediaCount, 0);
    }
}

ULONGLONG GetOriginalTickCount64() {
    if (g_origGetTickCount64) {
        return g_origGetTickCount64();
    }
    return GetTickCount64();
}

LONGLONG GetOriginalQpc() {
    LARGE_INTEGER li{};
    if (g_origQPC) {
        g_origQPC(&li);
        return li.QuadPart;
    }
    QueryPerformanceCounter(&li);
    return li.QuadPart;
}

void CallOriginalSleep(DWORD ms) {
    // Sleep/SleepEx are intentionally unhooked
    ::Sleep(ms);
}

double GetCurrentGameSpeedScale() {
    return CurrentTimerScale();
}
