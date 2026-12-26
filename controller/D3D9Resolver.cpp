#include "D3D9Resolver.h"

#include <windows.h>
#include <d3d9.h>

namespace {

using PFN_Direct3DCreate9 = IDirect3D9*(WINAPI*)(UINT);
using PFN_DirectInput8Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
using PFN_DI8_CreateDevice = HRESULT(STDMETHODCALLTYPE*)(void*, const GUID*, void**, LPUNKNOWN);
using PFN_IUnknown_Release = ULONG(STDMETHODCALLTYPE*)(void*);

constexpr DWORD DIRECTINPUT_VER_8 = 0x0800;

const GUID kIID_IDirectInput8A = {
    0xBF798030, 0x483A, 0x4DA2, { 0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00 }
};
const GUID kIID_IDirectInput8W = {
    0xBF798031, 0x483A, 0x4DA2, { 0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00 }
};
const GUID kGUID_SysMouse = {
    0x6F1D2B60, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 }
};

template <typename T>
void** GetVTable(T* obj) {
    return *reinterpret_cast<void***>(obj);
}

DWORD GetImageSize(HMODULE hMod) {
    if (!hMod) return 0;
    auto base = reinterpret_cast<uintptr_t>(hMod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt->OptionalHeader.SizeOfImage;
}

void ResolveFunctionModRva(void* fn, uint32_t& outRva, wchar_t outMod[64]) {
    outRva = 0;
    outMod[0] = L'\0';
    if (!fn) return;
    HMODULE owner = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(fn), &owner) || !owner) {
        return;
    }
    DWORD ownerSize = GetImageSize(owner);
    auto ownerBase = reinterpret_cast<uintptr_t>(owner);
    auto addr = reinterpret_cast<uintptr_t>(fn);
    if (ownerSize == 0 || addr <= ownerBase || addr >= ownerBase + ownerSize) {
        return;
    }
    wchar_t path[MAX_PATH]{};
    if (GetModuleFileNameW(owner, path, MAX_PATH) == 0) return;
    const wchar_t* baseName = path;
    for (const wchar_t* p = path; *p; ++p) {
        if (*p == L'\\' || *p == L'/') baseName = p + 1;
    }
    wcsncpy_s(outMod, 64, baseName, _TRUNCATE);
    outRva = static_cast<uint32_t>(addr - ownerBase);
}

} // namespace

bool ResolveLocalD3D9Rvas(D3D9Rvas& outRvas) {
    outRvas = D3D9Rvas{};

    HMODULE hD3D9 = LoadLibraryW(L"d3d9.dll");
    if (!hD3D9) return false;

    DWORD imgSize = GetImageSize(hD3D9);
    auto pCreate9 = reinterpret_cast<PFN_Direct3DCreate9>(GetProcAddress(hD3D9, "Direct3DCreate9"));
    if (!pCreate9 || imgSize == 0) return false;

    IDirect3D9* d3d = pCreate9(D3D_SDK_VERSION);
    if (!d3d) return false;

    ResolveFunctionModRva(GetVTable(d3d)[16], outRvas.createDevice, outRvas.modCreateDevice);

    HWND dummyWnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                    nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (dummyWnd) {
        D3DPRESENT_PARAMETERS pp{};
        pp.Windowed = TRUE;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        pp.BackBufferFormat = D3DFMT_UNKNOWN;
        pp.hDeviceWindow = dummyWnd;

        IDirect3DDevice9* dev = nullptr;
        HRESULT hr = d3d->CreateDevice(
            D3DADAPTER_DEFAULT,
            D3DDEVTYPE_HAL,
            dummyWnd,
            D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_NOWINDOWCHANGES,
            &pp,
            &dev);
        if (SUCCEEDED(hr) && dev) {
            void** devVt = GetVTable(dev);
            ResolveFunctionModRva(devVt[16], outRvas.reset, outRvas.modReset);
            ResolveFunctionModRva(devVt[17], outRvas.present, outRvas.modPresent);
            dev->Release();
        }
        DestroyWindow(dummyWnd);
    }

    d3d->Release();
    return outRvas.present != 0;
}

bool ResolveLocalDI8Rvas(DI8Rvas& outRvas) {
    outRvas = DI8Rvas{};

    HMODULE hDi8 = LoadLibraryW(L"dinput8.dll");
    if (!hDi8) return false;

    auto pCreate8 = reinterpret_cast<PFN_DirectInput8Create>(GetProcAddress(hDi8, "DirectInput8Create"));
    if (!pCreate8) return false;

    HINSTANCE hInst = GetModuleHandleW(nullptr);

    auto resolveForIid = [&](const GUID& iid,
                             uint32_t& outStateRva, wchar_t outStateMod[64],
                             uint32_t& outDataRva, wchar_t outDataMod[64]) {
        void* di = nullptr;
        HRESULT hr = pCreate8(hInst, DIRECTINPUT_VER_8, iid, &di, nullptr);
        if (FAILED(hr) || !di) return;

        void** diVt = GetVTable(di);
        auto fnCreateDev = reinterpret_cast<PFN_DI8_CreateDevice>(diVt[3]);
        auto fnReleaseDi = reinterpret_cast<PFN_IUnknown_Release>(diVt[2]);

        void* dev = nullptr;
        if (SUCCEEDED(fnCreateDev(di, &kGUID_SysMouse, &dev, nullptr)) && dev) {
            void** devVt = GetVTable(dev);
            auto fnReleaseDev = reinterpret_cast<PFN_IUnknown_Release>(devVt[2]);
            // IDirectInputDevice8 vtable: GetDeviceState = 9, GetDeviceData = 10
            ResolveFunctionModRva(devVt[9], outStateRva, outStateMod);
            ResolveFunctionModRva(devVt[10], outDataRva, outDataMod);
            fnReleaseDev(dev);
        }
        fnReleaseDi(di);
    };

    resolveForIid(kIID_IDirectInput8W,
                  outRvas.getDeviceStateW, outRvas.modGetDeviceStateW,
                  outRvas.getDeviceDataW, outRvas.modGetDeviceDataW);
    resolveForIid(kIID_IDirectInput8A,
                  outRvas.getDeviceStateA, outRvas.modGetDeviceStateA,
                  outRvas.getDeviceDataA, outRvas.modGetDeviceDataA);

    return (outRvas.getDeviceStateW != 0) || (outRvas.getDeviceStateA != 0);
}
