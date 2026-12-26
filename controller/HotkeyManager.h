#pragma once

#include <windows.h>
#include <string>

enum HotkeyId : int {
    HOTKEY_INC = 1001,   // Ctrl+Shift+] (+0.05x)
    HOTKEY_DEC = 1002,   // Ctrl+Shift+[ (-0.05x)
    HOTKEY_RESET = 1003  // Ctrl+Shift+0 (1.00x)
};

class HotkeyManager {
public:
    ~HotkeyManager();

    bool RegisterAll(HWND hwnd, std::wstring& outStatus);
    void UnregisterAll();

private:
    HWND hwnd_ = nullptr;
    bool incOk_ = false;
    bool decOk_ = false;
    bool resetOk_ = false;
};
