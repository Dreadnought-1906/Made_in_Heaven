#define NOMINMAX
#include "InputHook.h"
#include "Overlay.h"
#include "TimerHook.h"
#include "../shared/SharedConfig.h"
#include "MinHook.h"

#include <intrin.h>
#include <atomic>
#include <cstdint>

namespace {

using PFN_GetAsyncKeyState = SHORT(WINAPI*)(int);
using PFN_GetKeyState = SHORT(WINAPI*)(int);
using PFN_GetKeyboardState = BOOL(WINAPI*)(PBYTE);
using PFN_GetRawInputData = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using PFN_PeekMessageA = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
using PFN_PeekMessageW = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
using PFN_GetMessageA = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT);
using PFN_GetMessageW = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT);
using PFN_DI8_GetDeviceState = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, LPVOID);
using PFN_DI8_GetDeviceData = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, void*, LPDWORD, DWORD);

constexpr LONG IG_BIT_USER32_KEYS = 1;
constexpr LONG IG_BIT_DI8 = 2;
constexpr LONG IG_BIT_PUMP_MSG = 4;
constexpr LONG IG_BIT_RAWINPUT = 8;

MadeInHeavenShared* g_shm = nullptr;
uintptr_t g_selfStart = 0;
uintptr_t g_selfEnd = 0;

std::atomic<bool> g_user32Hooked{ false };
std::atomic<bool> g_di8Hooked{ false };
std::atomic<LONG> g_hookMask{ 0 };
std::atomic<ULONGLONG> g_graceUntilTick{ 0 };

// One-time diagnostic flags to pinpoint which input API(s) the target game actually uses
std::atomic<bool> g_loggedAsyncKey{ false };
std::atomic<bool> g_loggedKeyState{ false };
std::atomic<bool> g_loggedKbdState{ false };
std::atomic<bool> g_loggedRawInput{ false };
std::atomic<bool> g_loggedPeekMsg{ false };
std::atomic<bool> g_loggedGetMsg{ false };
std::atomic<bool> g_loggedDiState{ false };
std::atomic<bool> g_loggedDiData{ false };

thread_local int g_inMsgDispatch = 0;

PFN_GetAsyncKeyState g_origGetAsyncKeyState = nullptr;
PFN_GetKeyState g_origGetKeyState = nullptr;
PFN_GetKeyboardState g_origGetKeyboardState = nullptr;
PFN_GetRawInputData g_origGetRawInputData = nullptr;
PFN_PeekMessageA g_origPeekMessageA = nullptr;
PFN_PeekMessageW g_origPeekMessageW = nullptr;
PFN_GetMessageA g_origGetMessageA = nullptr;
PFN_GetMessageW g_origGetMessageW = nullptr;
PFN_DI8_GetDeviceState g_origDiStateW = nullptr;
PFN_DI8_GetDeviceData g_origDiDataW = nullptr;
PFN_DI8_GetDeviceState g_origDiStateA = nullptr;
PFN_DI8_GetDeviceData g_origDiDataA = nullptr;

DWORD GetModuleImageSize(HMODULE hMod) {
    if (!hMod) return 0;
    auto base = reinterpret_cast<uintptr_t>(hMod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt->OptionalHeader.SizeOfImage;
}

bool IsCallerInSelfModule(void* retAddr) {
    auto addr = reinterpret_cast<uintptr_t>(retAddr);
    return (g_selfStart != 0 && addr >= g_selfStart && addr < g_selfEnd);
}

bool ShouldBlockGameInput() {
    if (IsOverlayOpen()) {
        return true;
    }
    ULONGLONG until = g_graceUntilTick.load(std::memory_order_relaxed);
    if (until == 0) {
        return false;
    }
    if (GetOriginalTickCount64() < until) {
        return true;
    }
    g_graceUntilTick.store(0, std::memory_order_relaxed);
    return false;
}

void RecordBlocked() {
    if (g_shm) {
        InterlockedIncrement(&g_shm->inputGuardBlockedCount);
    }
}

bool CreateAndEnableHook(void* target, void* detour, void** original, const char* name) {
    if (!target || !detour) return false;
    MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st != MH_OK && st != MH_ERROR_ALREADY_CREATED) {
        SharedLogAppend(g_shm, "InputGuard MH_CreateHook(%s) failed: %d", name, static_cast<int>(st));
        return false;
    }
    st = MH_EnableHook(target);
    if (st != MH_OK && st != MH_ERROR_ENABLED) {
        SharedLogAppend(g_shm, "InputGuard MH_EnableHook(%s) failed: %d", name, static_cast<int>(st));
        return false;
    }
    return true;
}

bool IsBlockedInputMsgForPump(UINT msg) {
    switch (msg) {
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_XBUTTONDBLCLK:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_INPUT:
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_CHAR:
    case WM_DEADCHAR:
        return true;
    default:
        // Explicitly allow WM_SYSKEYDOWN/WM_SYSKEYUP/WM_SYSCHAR/WM_SYSCOMMAND/WM_ACTIVATE/
        // WM_SETFOCUS/WM_KILLFOCUS/WM_QUIT/WM_CLOSE/WM_SETCURSOR/WM_PAINT/WM_TIMER
        return false;
    }
}

bool IsMouseOrActionKey(int vKey) {
    return (vKey == VK_LBUTTON || vKey == VK_RBUTTON || vKey == VK_MBUTTON ||
            vKey == VK_XBUTTON1 || vKey == VK_XBUTTON2 ||
            vKey == VK_RETURN || vKey == VK_SPACE || vKey == VK_ESCAPE ||
            (vKey >= VK_PRIOR && vKey <= VK_DOWN));
}

void FilterPumpMessage(LPMSG lpMsg, bool removed, bool isUnicode, bool isGetMsg) {
    if (!lpMsg || !ShouldBlockGameInput() || g_inMsgDispatch != 0) {
        return;
    }
    HWND gameHwnd = GetOverlayGameHwnd();
    if (!gameHwnd || !lpMsg->hwnd || (lpMsg->hwnd != gameHwnd && !IsChild(gameHwnd, lpMsg->hwnd))) {
        return;
    }
    if (!IsBlockedInputMsgForPump(lpMsg->message)) {
        return;
    }

    RecordBlocked();
    if (isGetMsg) {
        if (!g_loggedGetMsg.exchange(true)) {
            SharedLogAppend(g_shm, "InputGuard: blocked user32!GetMessage (msg=0x%X)", lpMsg->message);
        }
    } else {
        if (!g_loggedPeekMsg.exchange(true)) {
            SharedLogAppend(g_shm, "InputGuard: blocked user32!PeekMessage (msg=0x%X)", lpMsg->message);
        }
    }

    // If removing while overlay is open, dispatch directly to OverlayWndProc (-> ImGui)
    // and then hide the message from the game's loop by turning it into WM_NULL.
    if (removed && IsOverlayOpen()) {
        ++g_inMsgDispatch;
        if (lpMsg->message == WM_KEYDOWN || lpMsg->message == WM_KEYUP) {
            TranslateMessage(lpMsg);
        }
        if (isUnicode) {
            DispatchMessageW(lpMsg);
        } else {
            DispatchMessageA(lpMsg);
        }
        --g_inMsgDispatch;
    }

    lpMsg->message = WM_NULL;
    lpMsg->wParam = 0;
    lpMsg->lParam = 0;
}

SHORT WINAPI Hook_GetAsyncKeyState(int vKey) {
    if (!ShouldBlockGameInput() || IsCallerInSelfModule(_ReturnAddress())) {
        return g_origGetAsyncKeyState(vKey);
    }
    SHORT raw = g_origGetAsyncKeyState(vKey); // drain latched transition bit 0
    if (raw != 0 || IsMouseOrActionKey(vKey)) {
        RecordBlocked();
        if (raw != 0 && !g_loggedAsyncKey.exchange(true)) {
            SharedLogAppend(g_shm, "InputGuard: blocked user32!GetAsyncKeyState (vKey=0x%X)", vKey);
        }
    }
    return 0;
}

SHORT WINAPI Hook_GetKeyState(int nVirtKey) {
    if (!ShouldBlockGameInput() || IsCallerInSelfModule(_ReturnAddress())) {
        return g_origGetKeyState(nVirtKey);
    }
    SHORT raw = g_origGetKeyState(nVirtKey);
    if ((raw & 0x8000) != 0 || IsMouseOrActionKey(nVirtKey)) {
        RecordBlocked();
        if ((raw & 0x8000) != 0 && !g_loggedKeyState.exchange(true)) {
            SharedLogAppend(g_shm, "InputGuard: blocked user32!GetKeyState (vKey=0x%X)", nVirtKey);
        }
    }
    return static_cast<SHORT>(raw & ~0x8000); // preserve CapsLock/NumLock toggle bit
}

BOOL WINAPI Hook_GetKeyboardState(PBYTE lpKeyState) {
    BOOL ok = g_origGetKeyboardState(lpKeyState);
    if (ok && lpKeyState && ShouldBlockGameInput() && !IsCallerInSelfModule(_ReturnAddress())) {
        bool anyDown = false;
        for (int i = 0; i < 256; ++i) {
            if (lpKeyState[i] & 0x80) anyDown = true;
            lpKeyState[i] &= static_cast<BYTE>(~0x80);
        }
        if (anyDown) {
            RecordBlocked();
            if (!g_loggedKbdState.exchange(true)) {
                SharedLogAppend(g_shm, "InputGuard: blocked user32!GetKeyboardState");
            }
        }
    }
    return ok;
}

UINT WINAPI Hook_GetRawInputData(
    HRAWINPUT hRawInput, UINT uiCommand, LPVOID pData, PUINT pcbSize, UINT cbSizeHeader) {
    UINT res = g_origGetRawInputData(hRawInput, uiCommand, pData, pcbSize, cbSizeHeader);
    if (ShouldBlockGameInput() && !IsCallerInSelfModule(_ReturnAddress()) &&
        uiCommand == RID_INPUT && pData && res != static_cast<UINT>(-1) &&
        res >= sizeof(RAWINPUTHEADER)) {
        ZeroMemory(reinterpret_cast<BYTE*>(pData) + sizeof(RAWINPUTHEADER),
                   res - sizeof(RAWINPUTHEADER));
        RecordBlocked();
        if (!g_loggedRawInput.exchange(true)) {
            SharedLogAppend(g_shm, "InputGuard: blocked user32!GetRawInputData (bytes=%u)", res);
        }
    }
    return res;
}

BOOL WINAPI Hook_PeekMessageA(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg) {
    BOOL ret = g_origPeekMessageA(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax, wRemoveMsg);
    if (ret && ShouldBlockGameInput() && g_inMsgDispatch == 0 && !IsCallerInSelfModule(_ReturnAddress())) {
        FilterPumpMessage(lpMsg, (wRemoveMsg & PM_REMOVE) != 0, false, false);
    }
    return ret;
}

BOOL WINAPI Hook_PeekMessageW(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg) {
    BOOL ret = g_origPeekMessageW(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax, wRemoveMsg);
    if (ret && ShouldBlockGameInput() && g_inMsgDispatch == 0 && !IsCallerInSelfModule(_ReturnAddress())) {
        FilterPumpMessage(lpMsg, (wRemoveMsg & PM_REMOVE) != 0, true, false);
    }
    return ret;
}

BOOL WINAPI Hook_GetMessageA(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax) {
    BOOL ret = g_origGetMessageA(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax);
    if (ret > 0 && ShouldBlockGameInput() && g_inMsgDispatch == 0 && !IsCallerInSelfModule(_ReturnAddress())) {
        FilterPumpMessage(lpMsg, true, false, true);
    }
    return ret;
}

BOOL WINAPI Hook_GetMessageW(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax) {
    BOOL ret = g_origGetMessageW(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax);
    if (ret > 0 && ShouldBlockGameInput() && g_inMsgDispatch == 0 && !IsCallerInSelfModule(_ReturnAddress())) {
        FilterPumpMessage(lpMsg, true, true, true);
    }
    return ret;
}

HRESULT STDMETHODCALLTYPE Hook_DI8_GetDeviceStateW(void* self, DWORD cbData, LPVOID lpvData) {
    HRESULT hr = g_origDiStateW(self, cbData, lpvData);
    if (SUCCEEDED(hr) && lpvData && cbData > 0 && ShouldBlockGameInput()) {
        ZeroMemory(lpvData, cbData);
        RecordBlocked();
        if (!g_loggedDiState.exchange(true)) {
            SharedLogAppend(g_shm, "InputGuard: blocked dinput8!GetDeviceState (cb=%lu)",
                            static_cast<unsigned long>(cbData));
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_DI8_GetDeviceStateA(void* self, DWORD cbData, LPVOID lpvData) {
    HRESULT hr = g_origDiStateA(self, cbData, lpvData);
    if (SUCCEEDED(hr) && lpvData && cbData > 0 && ShouldBlockGameInput()) {
        ZeroMemory(lpvData, cbData);
        RecordBlocked();
        if (!g_loggedDiState.exchange(true)) {
            SharedLogAppend(g_shm, "InputGuard: blocked dinput8!GetDeviceStateA (cb=%lu)",
                            static_cast<unsigned long>(cbData));
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_DI8_GetDeviceDataW(
    void* self, DWORD cbObjectData, void* rgdod, LPDWORD pdwInOut, DWORD dwFlags) {
    HRESULT hr = g_origDiDataW(self, cbObjectData, rgdod, pdwInOut, dwFlags);
    if (SUCCEEDED(hr) && pdwInOut && ShouldBlockGameInput()) {
        if (*pdwInOut > 0) {
            RecordBlocked();
            if (!g_loggedDiData.exchange(true)) {
                SharedLogAppend(g_shm, "InputGuard: blocked dinput8!GetDeviceData (count=%lu)",
                                static_cast<unsigned long>(*pdwInOut));
            }
            *pdwInOut = 0;
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_DI8_GetDeviceDataA(
    void* self, DWORD cbObjectData, void* rgdod, LPDWORD pdwInOut, DWORD dwFlags) {
    HRESULT hr = g_origDiDataA(self, cbObjectData, rgdod, pdwInOut, dwFlags);
    if (SUCCEEDED(hr) && pdwInOut && ShouldBlockGameInput()) {
        if (*pdwInOut > 0) {
            RecordBlocked();
            if (!g_loggedDiData.exchange(true)) {
                SharedLogAppend(g_shm, "InputGuard: blocked dinput8!GetDeviceDataA (count=%lu)",
                                static_cast<unsigned long>(*pdwInOut));
            }
            *pdwInOut = 0;
        }
    }
    return hr;
}

void UpdateHookMask(LONG addBits) {
    LONG next = g_hookMask.fetch_or(addBits) | addBits;
    if (g_shm) {
        InterlockedExchange(&g_shm->inputGuardHooked, next);
    }
}

void TryInstallUser32Hooks() {
    if (g_user32Hooked.load()) return;
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (!hUser32) return;

    bool okAsync = CreateAndEnableHook(
        reinterpret_cast<void*>(GetProcAddress(hUser32, "GetAsyncKeyState")),
        reinterpret_cast<void*>(&Hook_GetAsyncKeyState),
        reinterpret_cast<void**>(&g_origGetAsyncKeyState), "GetAsyncKeyState");
    bool okKey = CreateAndEnableHook(
        reinterpret_cast<void*>(GetProcAddress(hUser32, "GetKeyState")),
        reinterpret_cast<void*>(&Hook_GetKeyState),
        reinterpret_cast<void**>(&g_origGetKeyState), "GetKeyState");
    bool okKbd = CreateAndEnableHook(
        reinterpret_cast<void*>(GetProcAddress(hUser32, "GetKeyboardState")),
        reinterpret_cast<void*>(&Hook_GetKeyboardState),
        reinterpret_cast<void**>(&g_origGetKeyboardState), "GetKeyboardState");
    bool okRaw = CreateAndEnableHook(
        reinterpret_cast<void*>(GetProcAddress(hUser32, "GetRawInputData")),
        reinterpret_cast<void*>(&Hook_GetRawInputData),
        reinterpret_cast<void**>(&g_origGetRawInputData), "GetRawInputData");
    bool okPeekA = CreateAndEnableHook(
        reinterpret_cast<void*>(GetProcAddress(hUser32, "PeekMessageA")),
        reinterpret_cast<void*>(&Hook_PeekMessageA),
        reinterpret_cast<void**>(&g_origPeekMessageA), "PeekMessageA");
    bool okPeekW = CreateAndEnableHook(
        reinterpret_cast<void*>(GetProcAddress(hUser32, "PeekMessageW")),
        reinterpret_cast<void*>(&Hook_PeekMessageW),
        reinterpret_cast<void**>(&g_origPeekMessageW), "PeekMessageW");
    bool okGetA = CreateAndEnableHook(
        reinterpret_cast<void*>(GetProcAddress(hUser32, "GetMessageA")),
        reinterpret_cast<void*>(&Hook_GetMessageA),
        reinterpret_cast<void**>(&g_origGetMessageA), "GetMessageA");
    bool okGetW = CreateAndEnableHook(
        reinterpret_cast<void*>(GetProcAddress(hUser32, "GetMessageW")),
        reinterpret_cast<void*>(&Hook_GetMessageW),
        reinterpret_cast<void**>(&g_origGetMessageW), "GetMessageW");

    LONG bits = 0;
    if (okAsync || okKey || okKbd) bits |= IG_BIT_USER32_KEYS;
    if (okPeekA || okPeekW || okGetA || okGetW) bits |= IG_BIT_PUMP_MSG;
    if (okRaw) bits |= IG_BIT_RAWINPUT;
    UpdateHookMask(bits);
    g_user32Hooked.store(true);

    SharedLogAppend(g_shm, "InputGuard user32 hooks installed (keys=%d%d%d raw=%d pump=%d%d%d%d)",
                    okAsync ? 1 : 0, okKey ? 1 : 0, okKbd ? 1 : 0,
                    okRaw ? 1 : 0,
                    okPeekA ? 1 : 0, okPeekW ? 1 : 0, okGetA ? 1 : 0, okGetW ? 1 : 0);
}

void* ResolveModRvaAddr(const wchar_t* modName, uint32_t rva) {
    if (rva == 0) return nullptr;
    const wchar_t* name = (modName && modName[0]) ? modName : L"dinput8.dll";
    HMODULE hMod = GetModuleHandleW(name);
    if (!hMod) return nullptr;
    DWORD size = GetModuleImageSize(hMod);
    if (size == 0 || rva >= size) return nullptr;
    return reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(hMod) + rva);
}

void TryInstallDI8Hooks() {
    if (g_di8Hooked.load() || !g_shm) return;
    // Never force-load dinput8.dll into processes that don't use it
    if (!GetModuleHandleW(L"dinput8.dll")) return;

    void* stateW = ResolveModRvaAddr(g_shm->di8ModGetDeviceStateW, g_shm->di8RvaGetDeviceStateW);
    void* dataW = ResolveModRvaAddr(g_shm->di8ModGetDeviceDataW, g_shm->di8RvaGetDeviceDataW);
    void* stateA = ResolveModRvaAddr(g_shm->di8ModGetDeviceStateA, g_shm->di8RvaGetDeviceStateA);
    void* dataA = ResolveModRvaAddr(g_shm->di8ModGetDeviceDataA, g_shm->di8RvaGetDeviceDataA);

    if (!stateW && !dataW && !stateA && !dataA) return;

    bool okAny = false;
    if (stateW) {
        okAny |= CreateAndEnableHook(stateW, reinterpret_cast<void*>(&Hook_DI8_GetDeviceStateW),
                                     reinterpret_cast<void**>(&g_origDiStateW), "DI8::GetDeviceStateW");
    }
    if (stateA && stateA != stateW) {
        okAny |= CreateAndEnableHook(stateA, reinterpret_cast<void*>(&Hook_DI8_GetDeviceStateA),
                                     reinterpret_cast<void**>(&g_origDiStateA), "DI8::GetDeviceStateA");
    }
    if (dataW) {
        okAny |= CreateAndEnableHook(dataW, reinterpret_cast<void*>(&Hook_DI8_GetDeviceDataW),
                                     reinterpret_cast<void**>(&g_origDiDataW), "DI8::GetDeviceDataW");
    }
    if (dataA && dataA != dataW) {
        okAny |= CreateAndEnableHook(dataA, reinterpret_cast<void*>(&Hook_DI8_GetDeviceDataA),
                                     reinterpret_cast<void**>(&g_origDiDataA), "DI8::GetDeviceDataA");
    }

    if (okAny) {
        UpdateHookMask(IG_BIT_DI8);
        g_di8Hooked.store(true);
        SharedLogAppend(g_shm, "InputGuard dinput8 hooks installed (stateW=%p stateA=%p dataW=%p dataA=%p)",
                        stateW, stateA, dataW, dataA);
    }
}

} // namespace

void InitInputHooks(MadeInHeavenShared* shm, HMODULE selfModule) {
    g_shm = shm;
    if (selfModule) {
        auto base = reinterpret_cast<uintptr_t>(selfModule);
        DWORD size = GetModuleImageSize(selfModule);
        g_selfStart = base;
        g_selfEnd = base + size;
    }
    g_graceUntilTick.store(0);
    g_hookMask.store(0);
    if (g_shm) {
        InterlockedExchange(&g_shm->inputGuardHooked, 0);
        InterlockedExchange(&g_shm->inputGuardBlockedCount, 0);
    }
    TryInstallUser32Hooks();
    TryInstallDI8Hooks();
}

void PollInputHooks() {
    if (!g_user32Hooked.load()) {
        TryInstallUser32Hooks();
    }
    if (!g_di8Hooked.load()) {
        TryInstallDI8Hooks();
    }
}

void ShutdownInputHooks() {
    g_graceUntilTick.store(0);
    g_user32Hooked.store(false);
    g_di8Hooked.store(false);
    g_hookMask.store(0);
    if (g_shm) {
        InterlockedExchange(&g_shm->inputGuardHooked, 0);
    }
}

void InputGuardNotifyOverlayClosed(DWORD graceMs) {
    if (graceMs > 0) {
        g_graceUntilTick.store(GetOriginalTickCount64() + graceMs, std::memory_order_relaxed);
    }
    if (g_origGetAsyncKeyState) {
        static const int kDrainKeys[] = {
            VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2, 'O'
        };
        for (int vk : kDrainKeys) {
            (void)g_origGetAsyncKeyState(vk);
        }
    }
}
