#pragma once

#include <windows.h>

struct MadeInHeavenShared;

bool InstallTimerHooks(MadeInHeavenShared* shm, HMODULE selfModule, DWORD workerTid);
void RefreshTimerExcludedModules();
void UpdateTimerRateStats();
void RecordD3D9PresentCall();
void RecordD3D9RealPresentCall();
void ShutdownTimerHooks();

// Original (unscaled) clocks / waits for hook internal timing & frame limiter
ULONGLONG GetOriginalTickCount64();
LONGLONG GetOriginalQpc();
void CallOriginalSleep(DWORD ms);
double GetCurrentGameSpeedScale();
