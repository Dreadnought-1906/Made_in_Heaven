#pragma once

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdarg>

constexpr uint32_t MADE_IN_HEAVEN_MAGIC = 0x4D494856u; // "MIHV"
constexpr uint32_t MADE_IN_HEAVEN_VERSION = 102u;

constexpr LONG MADE_IN_HEAVEN_SPEED_MIN_MILLI = 500;      // 0.50x
constexpr LONG MADE_IN_HEAVEN_SPEED_MAX_MILLI = 3000;     // 3.00x
constexpr LONG MADE_IN_HEAVEN_SPEED_STEP_MILLI = 50;      // 0.05x
constexpr LONG MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI = 1000; // 1.00x

constexpr LONG MADE_IN_HEAVEN_GAME_SPEED_MIN_MILLI = 500;   // 0.50x
constexpr LONG MADE_IN_HEAVEN_GAME_SPEED_MAX_MILLI = 5000;  // 5.00x
constexpr LONG MADE_IN_HEAVEN_GAME_SPEED_STEP_MILLI = 100;  // 0.10x

constexpr int MADE_IN_HEAVEN_LOG_CAPACITY = 128;
constexpr int MADE_IN_HEAVEN_LOG_LINE_LEN = 160;

enum MadeInHeavenFilterMode : LONG {
    MADE_IN_HEAVEN_FILTER_ALL = 0,           // All voices
    MADE_IN_HEAVEN_FILTER_EXCLUDE_LOOP = 1,  // Non-looping voices only (exclude BGM)
    MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP = 2  // Mono & non-looping voices only (voice priority)
};

struct MadeInHeavenShared {
    uint32_t magic;
    uint32_t version;

    // Controller -> Hook
    volatile LONG configSeq;
    volatile LONG speedMilli;
    volatile LONG enabled;
    volatile LONG filterMode;
    volatile LONG pitchPreserve;      // 1 = SoundTouch pitch-preserving, 0 = simple frequency ratio
    volatile LONG gameSpeedEnabled;   // 1 = scale timer APIs, 0 = normal game timers
    volatile LONG gameSpeedLinked;    // 1 = follow speedMilli, 0 = use independent gameSpeedMilli
    volatile LONG gameSpeedMilli;     // independent timer speed (500..5000)
    volatile LONG vsyncUnlockEnabled;     // 1 = unlock D3D9 FPS & pace to 60*scale (max 240fps)
    volatile LONG forceImmediateOnCreate; // 1 = force IMMEDIATE on CreateDevice/Reset for live toggling

    // Controller -> Hook: pre-resolved D3D9 RVAs + owner module names
    // (handles Windows apphelp.dll compat shims while keeping zero dummy device in game process)
    uint32_t d3d9RvaCreateDevice;
    uint32_t d3d9RvaReset;
    uint32_t d3d9RvaPresent;
    wchar_t d3d9ModCreateDevice[64];
    wchar_t d3d9ModReset[64];
    wchar_t d3d9ModPresent[64];

    // Controller -> Hook: pre-resolved DirectInput 8 RVAs + owner module names (zero dummy DI8 device in game)
    uint32_t di8RvaGetDeviceStateA;
    uint32_t di8RvaGetDeviceDataA;
    uint32_t di8RvaGetDeviceStateW;
    uint32_t di8RvaGetDeviceDataW;
    wchar_t di8ModGetDeviceStateA[64];
    wchar_t di8ModGetDeviceDataA[64];
    wchar_t di8ModGetDeviceStateW[64];
    wchar_t di8ModGetDeviceDataW[64];

    // Hook -> Controller (status & diagnostics)
    volatile LONG hookAttached;
    volatile LONG xaudio27Hooked;
    volatile LONG dsoundModulePresent;
    volatile LONG dsoundHooked;
    volatile LONG timerHooked;
    volatile LONG d3d9CreateHooked;
    volatile LONG d3d9PresentHooked;
    volatile LONG d3d9ImmediateActive;
    volatile LONG d3d9PacingMode;         // 0=native/off, 1=IMM full frames, 2=SKIP smart pacing
    volatile LONG d3d9TargetFps;
    volatile LONG d3d9PresentAvgUs;
    volatile LONG timerScaledActive;
    volatile LONG timerExcludedMediaCount; // count of currently loaded video/media DLLs excluded from timer scaling
    volatile LONG overlayHooked;      // 1 = game HWND WndProc subclassed (Alt+O ready)
    volatile LONG overlayInitialized; // 1 = Dear ImGui DX9 backend initialized
    volatile LONG overlayOpen;        // 1 = in-game overlay currently visible
    volatile LONG overlayExceptionCount; // count of caught overlay C++/SEH exceptions
    volatile LONG inputGuardHooked;      // bitmask: 1=User32Keys, 2=DI8, 4=PeekMsg, 8=RawInput
    volatile LONG inputGuardBlockedCount; // total blocked game input polls/messages while overlay open

    // 1-second rolling call rates (non-excluded game calls)
    volatile LONG rateQpcPerSec;
    volatile LONG rateGtcPerSec;
    volatile LONG rateGtc64PerSec;
    volatile LONG rateTgtPerSec;
    volatile LONG rateFileTimePerSec;
    volatile LONG rateD3d9PresentPerSec;     // logical Present calls/sec
    volatile LONG rateD3d9RealPresentPerSec; // actual unskipped g_origPresent calls/sec

    volatile LONG xa27CreateVoiceCount;
    volatile LONG xa27SubmitCount;
    volatile LONG xa27ActiveVoiceCount;
    volatile LONG xa27ModifiedVoiceCount;
    volatile LONG xa27ClampedTo2xCount;
    volatile LONG xa27StretchedBuffers;
    volatile LONG xa27LastStretchInBytes;
    volatile LONG xa27LastStretchOutBytes;

    volatile LONG dsoundCreateBufferCount;
    volatile LONG dsoundPlayCount;

    // Lock-free ring buffer log (Hook -> Controller)
    volatile LONG logWriteIndex;
    char logLines[MADE_IN_HEAVEN_LOG_CAPACITY][MADE_IN_HEAVEN_LOG_LINE_LEN];
};

inline void BuildSharedMemoryName(DWORD pid, wchar_t* outBuf, size_t outCount) {
    _snwprintf_s(outBuf, outCount, _TRUNCATE, L"Local\\MadeInHeaven_Shared_v1_%lu", static_cast<unsigned long>(pid));
}

inline void SharedInitDefaults(MadeInHeavenShared* shm) {
    if (!shm) return;
    if (shm->magic == MADE_IN_HEAVEN_MAGIC && shm->version == MADE_IN_HEAVEN_VERSION) {
        return;
    }
    ZeroMemory(shm, sizeof(*shm));
    shm->magic = MADE_IN_HEAVEN_MAGIC;
    shm->version = MADE_IN_HEAVEN_VERSION;
    shm->speedMilli = MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI;
    shm->enabled = 1;
    shm->filterMode = MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP;
    shm->pitchPreserve = 1;
    shm->gameSpeedEnabled = 1;
    shm->gameSpeedLinked = 1;
    shm->gameSpeedMilli = MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI;
    shm->vsyncUnlockEnabled = 1;
    shm->forceImmediateOnCreate = 1;
    shm->configSeq = 1;
}

inline void SharedLogAppend(MadeInHeavenShared* shm, const char* fmt, ...) {
    if (!shm || !fmt) return;
    char msg[MADE_IN_HEAVEN_LOG_LINE_LEN];
    va_list args;
    va_start(args, fmt);
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, args);
    va_end(args);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    LONG idx = InterlockedIncrement(&shm->logWriteIndex) - 1;
    char* slot = shm->logLines[static_cast<unsigned long>(idx) % MADE_IN_HEAVEN_LOG_CAPACITY];
    _snprintf_s(slot, MADE_IN_HEAVEN_LOG_LINE_LEN, _TRUNCATE, "[%02u:%02u:%02u] %s",
                 static_cast<unsigned>(st.wHour),
                 static_cast<unsigned>(st.wMinute),
                 static_cast<unsigned>(st.wSecond),
                 msg);
}

inline LONG ClampSpeedMilli(LONG milli) {
    if (milli < MADE_IN_HEAVEN_SPEED_MIN_MILLI) return MADE_IN_HEAVEN_SPEED_MIN_MILLI;
    if (milli > MADE_IN_HEAVEN_SPEED_MAX_MILLI) return MADE_IN_HEAVEN_SPEED_MAX_MILLI;
    return milli;
}

inline LONG ClampGameSpeedMilli(LONG milli) {
    if (milli < MADE_IN_HEAVEN_GAME_SPEED_MIN_MILLI) return MADE_IN_HEAVEN_GAME_SPEED_MIN_MILLI;
    if (milli > MADE_IN_HEAVEN_GAME_SPEED_MAX_MILLI) return MADE_IN_HEAVEN_GAME_SPEED_MAX_MILLI;
    return milli;
}
