#pragma once

#include <windows.h>

struct MadeInHeavenShared;

void InitInputHooks(MadeInHeavenShared* shm, HMODULE selfModule);
void PollInputHooks();
void ShutdownInputHooks();
void InputGuardNotifyOverlayClosed(DWORD graceMs);
