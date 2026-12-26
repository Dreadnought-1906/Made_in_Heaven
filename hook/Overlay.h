#pragma once

#include <windows.h>

struct IDirect3DDevice9;
struct MadeInHeavenShared;

void OverlayInit(MadeInHeavenShared* shm);
void OverlayOnBeforeRealPresent(IDirect3DDevice9* device, HWND hDestWindowOverride);
void OverlayOnBeforeReset();
void OverlayOnAfterReset(HRESULT resetHr);
void OverlayShutdown();
bool IsOverlayOpen();
HWND GetOverlayGameHwnd();
