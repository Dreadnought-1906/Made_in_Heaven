#include "HotkeyManager.h"

HotkeyManager::~HotkeyManager() {
    UnregisterAll();
}

bool HotkeyManager::RegisterAll(HWND hwnd, std::wstring& outStatus) {
    UnregisterAll();
    hwnd_ = hwnd;

    UINT mods = MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT;
    incOk_ = RegisterHotKey(hwnd_, HOTKEY_INC, mods, VK_OEM_6) != FALSE;
    decOk_ = RegisterHotKey(hwnd_, HOTKEY_DEC, mods, VK_OEM_4) != FALSE;
    resetOk_ = RegisterHotKey(hwnd_, HOTKEY_RESET, mods, '0') != FALSE;

    if (incOk_ && decOk_ && resetOk_) {
        outStatus = L"登録OK: Ctrl+Shift+] (+0.05) / Ctrl+Shift+[ (-0.05) / Ctrl+Shift+0 (1.00x)";
        return true;
    }

    std::wstring failed;
    if (!incOk_) failed += L"Ctrl+Shift+] ";
    if (!decOk_) failed += L"Ctrl+Shift+[ ";
    if (!resetOk_) failed += L"Ctrl+Shift+0 ";
    outStatus = L"一部ホットキー登録失敗 (他アプリと競合): " + failed;
    return false;
}

void HotkeyManager::UnregisterAll() {
    if (!hwnd_) return;
    if (incOk_) UnregisterHotKey(hwnd_, HOTKEY_INC);
    if (decOk_) UnregisterHotKey(hwnd_, HOTKEY_DEC);
    if (resetOk_) UnregisterHotKey(hwnd_, HOTKEY_RESET);
    incOk_ = decOk_ = resetOk_ = false;
    hwnd_ = nullptr;
}
