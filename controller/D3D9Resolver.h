#pragma once

#include <cstdint>

struct D3D9Rvas {
    uint32_t createDevice = 0;
    uint32_t reset = 0;
    uint32_t present = 0;
    wchar_t modCreateDevice[64]{};
    wchar_t modReset[64]{};
    wchar_t modPresent[64]{};
};

struct DI8Rvas {
    uint32_t getDeviceStateA = 0;
    uint32_t getDeviceDataA = 0;
    uint32_t getDeviceStateW = 0;
    uint32_t getDeviceDataW = 0;
    wchar_t modGetDeviceStateA[64]{};
    wchar_t modGetDeviceDataA[64]{};
    wchar_t modGetDeviceStateW[64]{};
    wchar_t modGetDeviceDataW[64]{};
};

// Resolves IDirect3D9::CreateDevice and IDirect3DDevice9::Reset/Present RVAs
// (plus owning module basename to handle apphelp.dll shims) inside the CONTROLLER
// process so the injected hook DLL never creates a dummy window or D3D9 device
// inside the target game process.
bool ResolveLocalD3D9Rvas(D3D9Rvas& outRvas);

// Resolves IDirectInputDevice8A/W::GetDeviceState & GetDeviceData RVAs inside
// the CONTROLLER process so the hook DLL never creates a dummy DI8 device in game.
bool ResolveLocalDI8Rvas(DI8Rvas& outRvas);
