#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_set>
#include <vector>

#include "../shared/SharedConfig.h"
#include "D3D9Resolver.h"
#include "HotkeyManager.h"
#include "Injector.h"

namespace {

constexpr wchar_t HOOK_DLL_NAME[] = L"Made_in_Heaven-hook.dll";
constexpr wchar_t WINDOW_CLASS[] = L"MadeInHeavenMainWindowClass";

constexpr UINT_PTR TIMER_POLL_ID = 1;
constexpr UINT TIMER_POLL_MS = 100;

enum ControlId : int {
    IDC_PROC_COMBO = 101,
    IDC_BTN_REFRESH = 102,
    IDC_BTN_ATTACH = 103,
    IDC_BTN_LAUNCH = 104,
    IDC_STATUS_LABEL = 105,
    IDC_SPEED_VALUE = 106,
    IDC_SLIDER = 107,
    IDC_EDIT_SPEED = 108,
    IDC_BTN_APPLY = 109,
    IDC_BTN_DEC = 110,
    IDC_BTN_INC = 111,
    IDC_BTN_RESET = 112,
    IDC_COMBO_FILTER = 113,
    IDC_CHK_ENABLED = 114,
    IDC_CHK_TOPMOST = 115,
    IDC_CHK_PITCH_PRESERVE = 116,
    IDC_CHK_VSYNC_UNLOCK = 117,
    IDC_CHK_GAME_SPEED = 118,
    IDC_CHK_GAME_LINKED = 119,
    IDC_EDIT_GAME_SPEED = 120,
    IDC_BTN_GAME_APPLY = 121,
    IDC_BTN_GAME_DEC = 122,
    IDC_BTN_GAME_INC = 123,
    IDC_BTN_GAME_RESET = 124,
    IDC_HOTKEY_STATUS = 125,
    IDC_EDIT_LOG = 126,
    IDC_BTN_CLEAR_LOG = 127,
    IDC_CHK_AUTO_ATTACH = 128,
    IDC_EDIT_AUTO_TARGET = 129
};

struct AppState {
    HWND hwnd = nullptr;
    HFONT fontUi = nullptr;
    HFONT fontBig = nullptr;
    HFONT fontMono = nullptr;

    HWND hProcCombo = nullptr;
    HWND hBtnRefresh = nullptr;
    HWND hBtnAttach = nullptr;
    HWND hBtnLaunch = nullptr;
    HWND hChkAutoAttach = nullptr;
    HWND hEditAutoTarget = nullptr;
    HWND hStatusLabel = nullptr;
    HWND hSpeedValue = nullptr;
    HWND hSlider = nullptr;
    HWND hEditSpeed = nullptr;
    HWND hBtnApply = nullptr;
    HWND hBtnDec = nullptr;
    HWND hBtnInc = nullptr;
    HWND hBtnReset = nullptr;
    HWND hComboFilter = nullptr;
    HWND hChkEnabled = nullptr;
    HWND hChkTopmost = nullptr;
    HWND hChkPitchPreserve = nullptr;
    HWND hChkVsyncUnlock = nullptr;
    HWND hChkGameSpeed = nullptr;
    HWND hChkGameLinked = nullptr;
    HWND hEditGameSpeed = nullptr;
    HWND hBtnGameApply = nullptr;
    HWND hBtnGameDec = nullptr;
    HWND hBtnGameInc = nullptr;
    HWND hBtnGameReset = nullptr;
    HWND hHotkeyStatus = nullptr;
    HWND hEditLog = nullptr;
    HWND hBtnClearLog = nullptr;

    WNDPROC origEditSpeedProc = nullptr;
    WNDPROC origEditGameSpeedProc = nullptr;
    HotkeyManager hotkeys;
    D3D9Rvas d3d9Rvas;
    DI8Rvas di8Rvas;

    std::vector<TargetProcessInfo> processes;
    DWORD attachedPid = 0;
    std::wstring attachedTitle;

    HANDLE shmHandle = nullptr;
    MadeInHeavenShared* shm = nullptr;

    LONG currentSpeedMilli = MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI;
    LONG currentEnabled = 1;
    LONG currentFilter = MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP;
    LONG currentPitchPreserve = 1;
    LONG currentGameSpeed = 1;
    LONG currentGameLinked = 1;
    LONG currentGameSpeedMilli = MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI;
    LONG currentVsyncUnlock = 1;
    LONG lastSeenConfigSeq = 0;
    LONG lastLogReadIndex = 0;
    bool autoAttachEnabled = true;
    int autoPollTicks = 0;
    std::unordered_set<DWORD> autoAttachFailedPids;
    bool updatingControls = false;
    std::wstring logText;
};

AppState g_app;

std::wstring Utf8ToWide(const char* str) {
    if (!str || !*str) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, str, -1, nullptr, 0);
    if (len <= 0) {
        len = MultiByteToWideChar(CP_ACP, 0, str, -1, nullptr, 0);
        if (len <= 0) return L"";
        std::wstring out(static_cast<size_t>(len), L'\0');
        MultiByteToWideChar(CP_ACP, 0, str, -1, &out[0], len);
        if (!out.empty() && out.back() == L'\0') out.pop_back();
        return out;
    }
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, str, -1, &out[0], len);
    if (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

void AppendUiLog(const std::wstring& line) {
    if (g_app.logText.size() > 16000) {
        g_app.logText.erase(0, 8000);
    }
    if (!g_app.logText.empty()) {
        g_app.logText += L"\r\n";
    }
    g_app.logText += line;
    SetWindowTextW(g_app.hEditLog, g_app.logText.c_str());
    int len = GetWindowTextLengthW(g_app.hEditLog);
    SendMessageW(g_app.hEditLog, EM_SETSEL, len, len);
    SendMessageW(g_app.hEditLog, EM_SCROLLCARET, 0, 0);
}

void CloseAttachedShm(bool restoreToDefault) {
    if (g_app.shm) {
        if (restoreToDefault) {
            InterlockedExchange(&g_app.shm->speedMilli, MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI);
            InterlockedExchange(&g_app.shm->gameSpeedMilli, MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI);
            InterlockedExchange(&g_app.shm->enabled, 1);
            InterlockedExchange(&g_app.shm->gameSpeedEnabled, 0);
            InterlockedExchange(&g_app.shm->vsyncUnlockEnabled, 0);
            InterlockedIncrement(&g_app.shm->configSeq);
        }
        UnmapViewOfFile(g_app.shm);
        g_app.shm = nullptr;
    }
    if (g_app.shmHandle) {
        CloseHandle(g_app.shmHandle);
        g_app.shmHandle = nullptr;
    }
    g_app.attachedPid = 0;
    g_app.attachedTitle.clear();
}

bool OpenOrCreateShmForPid(DWORD pid) {
    wchar_t name[128]{};
    BuildSharedMemoryName(pid, name, _countof(name));
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                  sizeof(MadeInHeavenShared), name);
    if (!h) return false;

    auto* view = static_cast<MadeInHeavenShared*>(
        MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(MadeInHeavenShared)));
    if (!view) {
        CloseHandle(h);
        return false;
    }

    SharedInitDefaults(view);
    view->d3d9RvaCreateDevice = g_app.d3d9Rvas.createDevice;
    view->d3d9RvaReset = g_app.d3d9Rvas.reset;
    view->d3d9RvaPresent = g_app.d3d9Rvas.present;
    wcscpy_s(view->d3d9ModCreateDevice, g_app.d3d9Rvas.modCreateDevice);
    wcscpy_s(view->d3d9ModReset, g_app.d3d9Rvas.modReset);
    wcscpy_s(view->d3d9ModPresent, g_app.d3d9Rvas.modPresent);
    view->di8RvaGetDeviceStateA = g_app.di8Rvas.getDeviceStateA;
    view->di8RvaGetDeviceDataA = g_app.di8Rvas.getDeviceDataA;
    view->di8RvaGetDeviceStateW = g_app.di8Rvas.getDeviceStateW;
    view->di8RvaGetDeviceDataW = g_app.di8Rvas.getDeviceDataW;
    wcscpy_s(view->di8ModGetDeviceStateA, g_app.di8Rvas.modGetDeviceStateA);
    wcscpy_s(view->di8ModGetDeviceDataA, g_app.di8Rvas.modGetDeviceDataA);
    wcscpy_s(view->di8ModGetDeviceStateW, g_app.di8Rvas.modGetDeviceStateW);
    wcscpy_s(view->di8ModGetDeviceDataW, g_app.di8Rvas.modGetDeviceDataW);
    g_app.shmHandle = h;
    g_app.shm = view;
    g_app.attachedPid = pid;
    g_app.lastSeenConfigSeq = InterlockedCompareExchange(&view->configSeq, 0, 0);
    LONG curWrite = InterlockedCompareExchange(&view->logWriteIndex, 0, 0);
    g_app.lastLogReadIndex = (curWrite > MADE_IN_HEAVEN_LOG_CAPACITY) ? (curWrite - MADE_IN_HEAVEN_LOG_CAPACITY) : 0;
    return true;
}

void PushConfigToShm() {
    if (!g_app.shm) return;
    g_app.shm->d3d9RvaCreateDevice = g_app.d3d9Rvas.createDevice;
    g_app.shm->d3d9RvaReset = g_app.d3d9Rvas.reset;
    g_app.shm->d3d9RvaPresent = g_app.d3d9Rvas.present;
    wcscpy_s(g_app.shm->d3d9ModCreateDevice, g_app.d3d9Rvas.modCreateDevice);
    wcscpy_s(g_app.shm->d3d9ModReset, g_app.d3d9Rvas.modReset);
    wcscpy_s(g_app.shm->d3d9ModPresent, g_app.d3d9Rvas.modPresent);
    g_app.shm->di8RvaGetDeviceStateA = g_app.di8Rvas.getDeviceStateA;
    g_app.shm->di8RvaGetDeviceDataA = g_app.di8Rvas.getDeviceDataA;
    g_app.shm->di8RvaGetDeviceStateW = g_app.di8Rvas.getDeviceStateW;
    g_app.shm->di8RvaGetDeviceDataW = g_app.di8Rvas.getDeviceDataW;
    wcscpy_s(g_app.shm->di8ModGetDeviceStateA, g_app.di8Rvas.modGetDeviceStateA);
    wcscpy_s(g_app.shm->di8ModGetDeviceDataA, g_app.di8Rvas.modGetDeviceDataA);
    wcscpy_s(g_app.shm->di8ModGetDeviceStateW, g_app.di8Rvas.modGetDeviceStateW);
    wcscpy_s(g_app.shm->di8ModGetDeviceDataW, g_app.di8Rvas.modGetDeviceDataW);
    InterlockedExchange(&g_app.shm->speedMilli, g_app.currentSpeedMilli);
    InterlockedExchange(&g_app.shm->enabled, g_app.currentEnabled);
    InterlockedExchange(&g_app.shm->filterMode, g_app.currentFilter);
    InterlockedExchange(&g_app.shm->pitchPreserve, g_app.currentPitchPreserve);
    InterlockedExchange(&g_app.shm->gameSpeedEnabled, g_app.currentGameSpeed);
    InterlockedExchange(&g_app.shm->gameSpeedLinked, g_app.currentGameLinked);
    InterlockedExchange(&g_app.shm->gameSpeedMilli, g_app.currentGameSpeedMilli);
    InterlockedExchange(&g_app.shm->vsyncUnlockEnabled, g_app.currentVsyncUnlock);
    InterlockedExchange(&g_app.shm->forceImmediateOnCreate, 1);
    g_app.lastSeenConfigSeq = InterlockedIncrement(&g_app.shm->configSeq);
}

void UpdateGameSpeedControls() {
    g_app.updatingControls = true;
    LONG displayMilli = g_app.currentGameLinked ? g_app.currentSpeedMilli : g_app.currentGameSpeedMilli;
    wchar_t editBuf[32]{};
    if ((displayMilli % 10) != 0) {
        _snwprintf_s(editBuf, _countof(editBuf), _TRUNCATE, L"%.3f",
                     static_cast<double>(displayMilli) / 1000.0);
    } else {
        _snwprintf_s(editBuf, _countof(editBuf), _TRUNCATE, L"%.2f",
                     static_cast<double>(displayMilli) / 1000.0);
    }
    SetWindowTextW(g_app.hEditGameSpeed, editBuf);
    SendMessageW(g_app.hChkGameLinked, BM_SETCHECK,
                 g_app.currentGameLinked ? BST_CHECKED : BST_UNCHECKED, 0);
    g_app.updatingControls = false;
}

void UpdateSpeedControls(bool updateEditBox) {
    g_app.updatingControls = true;

    wchar_t bigBuf[32]{};
    _snwprintf_s(bigBuf, _countof(bigBuf), _TRUNCATE, L"%.2fx",
                 static_cast<double>(g_app.currentSpeedMilli) / 1000.0);
    SetWindowTextW(g_app.hSpeedValue, bigBuf);

    LONG sliderPos = g_app.currentSpeedMilli / 10;
    SendMessageW(g_app.hSlider, TBM_SETPOS, TRUE, sliderPos);

    if (updateEditBox) {
        wchar_t editBuf[32]{};
        if ((g_app.currentSpeedMilli % 10) != 0) {
            _snwprintf_s(editBuf, _countof(editBuf), _TRUNCATE, L"%.3f",
                         static_cast<double>(g_app.currentSpeedMilli) / 1000.0);
        } else {
            _snwprintf_s(editBuf, _countof(editBuf), _TRUNCATE, L"%.2f",
                         static_cast<double>(g_app.currentSpeedMilli) / 1000.0);
        }
        SetWindowTextW(g_app.hEditSpeed, editBuf);
    }

    g_app.updatingControls = false;
    if (g_app.currentGameLinked) {
        UpdateGameSpeedControls();
    }
}

void SetSpeedMilli(LONG milli, bool updateEditBox = true) {
    milli = ClampSpeedMilli(milli);
    g_app.currentSpeedMilli = milli;
    UpdateSpeedControls(updateEditBox);
    PushConfigToShm();
}

void SetIndependentGameSpeedMilli(LONG milli) {
    g_app.currentGameLinked = 0;
    g_app.currentGameSpeedMilli = ClampGameSpeedMilli(milli);
    UpdateGameSpeedControls();
    PushConfigToShm();
}

void ApplySpeedFromEdit() {
    wchar_t buf[64]{};
    GetWindowTextW(g_app.hEditSpeed, buf, _countof(buf));
    wchar_t* endPtr = nullptr;
    double val = std::wcstod(buf, &endPtr);
    if (endPtr == buf || !std::isfinite(val)) {
        UpdateSpeedControls(true);
        return;
    }
    LONG milli = static_cast<LONG>(std::llround(val * 1000.0));
    SetSpeedMilli(milli, true);
}

void ApplyGameSpeedFromEdit() {
    wchar_t buf[64]{};
    GetWindowTextW(g_app.hEditGameSpeed, buf, _countof(buf));
    wchar_t* endPtr = nullptr;
    double val = std::wcstod(buf, &endPtr);
    if (endPtr == buf || !std::isfinite(val)) {
        UpdateGameSpeedControls();
        return;
    }
    LONG milli = static_cast<LONG>(std::llround(val * 1000.0));
    SetIndependentGameSpeedMilli(milli);
}

void RefreshProcessList() {
    DWORD prevPid = 0;
    int curSel = static_cast<int>(SendMessageW(g_app.hProcCombo, CB_GETCURSEL, 0, 0));
    if (curSel >= 0 && curSel < static_cast<int>(g_app.processes.size())) {
        prevPid = g_app.processes[curSel].pid;
    } else if (g_app.attachedPid != 0) {
        prevPid = g_app.attachedPid;
    }

    g_app.processes = EnumerateTargetProcesses();
    SendMessageW(g_app.hProcCombo, CB_RESETCONTENT, 0, 0);

    int selectIndex = 0;
    for (size_t i = 0; i < g_app.processes.size(); ++i) {
        SendMessageW(g_app.hProcCombo, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(g_app.processes[i].displayLabel.c_str()));
        if (g_app.processes[i].pid == prevPid) {
            selectIndex = static_cast<int>(i);
        }
    }
    if (!g_app.processes.empty()) {
        SendMessageW(g_app.hProcCombo, CB_SETCURSEL, selectIndex, 0);
    }
}

void UpdateStatusDisplay() {
    if (!g_app.shm || g_app.attachedPid == 0) {
        wchar_t buf[384]{};
        _snwprintf_s(
            buf, _countof(buf), _TRUNCATE,
            L"接続状態: 未接続  |  D3D9 RVA: %s  |  自動アタッチ: %s\r\n"
            L"ゲーム側ではダミーウィンドウ生成・Sleepフックを行いません (Windowsキー完全保護)。\r\n"
            L"既定モード: モノラルのみ / SoundTouch 音程維持 ON / 進行&FPS連動 ON (初期1.00x)\r\n"
            L"対象起動を自動検知して注入し、Alt+O でゲーム内メニューを開閉できます。",
            g_app.d3d9Rvas.present ? L"解決OK" : L"未解決",
            g_app.autoAttachEnabled ? L"ON" : L"OFF");
        SetWindowTextW(g_app.hStatusLabel, buf);
        return;
    }

    LONG hooked = InterlockedCompareExchange(&g_app.shm->hookAttached, 0, 0);
    LONG xa27 = InterlockedCompareExchange(&g_app.shm->xaudio27Hooked, 0, 0);
    LONG dsMod = InterlockedCompareExchange(&g_app.shm->dsoundModulePresent, 0, 0);
    LONG timerOk = InterlockedCompareExchange(&g_app.shm->timerHooked, 0, 0);
    LONG d3d9Ok = InterlockedCompareExchange(&g_app.shm->d3d9PresentHooked, 0, 0);
    LONG pacingMode = InterlockedCompareExchange(&g_app.shm->d3d9PacingMode, 0, 0);
    LONG d3d9Lim = InterlockedCompareExchange(&g_app.shm->d3d9TargetFps, 0, 0);
    LONG d3d9AvgUs = InterlockedCompareExchange(&g_app.shm->d3d9PresentAvgUs, 0, 0);
    LONG ovHooked = InterlockedCompareExchange(&g_app.shm->overlayHooked, 0, 0);
    LONG ovOpen = InterlockedCompareExchange(&g_app.shm->overlayOpen, 0, 0);
    LONG ovErr = InterlockedCompareExchange(&g_app.shm->overlayExceptionCount, 0, 0);
    LONG igMask = InterlockedCompareExchange(&g_app.shm->inputGuardHooked, 0, 0);
    LONG igBlk = InterlockedCompareExchange(&g_app.shm->inputGuardBlockedCount, 0, 0);
    LONG active = InterlockedCompareExchange(&g_app.shm->xa27ActiveVoiceCount, 0, 0);
    LONG modified = InterlockedCompareExchange(&g_app.shm->xa27ModifiedVoiceCount, 0, 0);
    LONG submits = InterlockedCompareExchange(&g_app.shm->xa27SubmitCount, 0, 0);
    LONG stretched = InterlockedCompareExchange(&g_app.shm->xa27StretchedBuffers, 0, 0);
    LONG dsCreate = InterlockedCompareExchange(&g_app.shm->dsoundCreateBufferCount, 0, 0);
    LONG dsPlay = InterlockedCompareExchange(&g_app.shm->dsoundPlayCount, 0, 0);

    LONG rQpc = InterlockedCompareExchange(&g_app.shm->rateQpcPerSec, 0, 0);
    LONG rGtc = InterlockedCompareExchange(&g_app.shm->rateGtcPerSec, 0, 0);
    LONG rGtc64 = InterlockedCompareExchange(&g_app.shm->rateGtc64PerSec, 0, 0);
    LONG rTgt = InterlockedCompareExchange(&g_app.shm->rateTgtPerSec, 0, 0);
    LONG rFt = InterlockedCompareExchange(&g_app.shm->rateFileTimePerSec, 0, 0);
    LONG rFps = InterlockedCompareExchange(&g_app.shm->rateD3d9PresentPerSec, 0, 0);
    LONG rRealFps = InterlockedCompareExchange(&g_app.shm->rateD3d9RealPresentPerSec, 0, 0);

    LONG effGameMilli = g_app.currentGameLinked ? g_app.currentSpeedMilli : g_app.currentGameSpeedMilli;
    wchar_t gameStateStr[64]{};
    if (g_app.currentGameSpeed) {
        _snwprintf_s(gameStateStr, _countof(gameStateStr), _TRUNCATE, L"ON(%.2fx%s)",
                     static_cast<double>(effGameMilli) / 1000.0,
                     g_app.currentGameLinked ? L"連動" : L"独立");
    } else {
        wcscpy_s(gameStateStr, L"OFF");
    }

    wchar_t d3d9Str[140]{};
    if (d3d9Ok) {
        double avgMs = static_cast<double>(d3d9AvgUs) / 1000.0;
        const wchar_t* mode = (pacingMode == 1) ? L"IMM" : ((pacingMode == 2) ? L"SKIP" : L"VSync");
        if (d3d9Lim > 0) {
            _snwprintf_s(d3d9Str, _countof(d3d9Str), _TRUNCATE,
                         L"%ldfps(実%ld/%.1fms %s lim=%ld)",
                         rFps, rRealFps, avgMs, mode, d3d9Lim);
        } else {
            _snwprintf_s(d3d9Str, _countof(d3d9Str), _TRUNCATE,
                         L"%ldfps(実%ld/%.1fms %s)",
                         rFps, rRealFps, avgMs, mode);
        }
    } else {
        wcscpy_s(d3d9Str, L"未検出");
    }

    wchar_t ovStr[64]{};
    if (!ovHooked) {
        wcscpy_s(ovStr, L"未検出");
    } else if (ovErr > 0) {
        _snwprintf_s(ovStr, _countof(ovStr), _TRUNCATE, L"%s ERR=%ld",
                     ovOpen ? L"OPEN" : L"待機", ovErr);
    } else {
        wcscpy_s(ovStr, ovOpen ? L"OPEN" : L"待機(Alt+O)");
    }

    wchar_t igStr[64]{};
    if (igMask == 0) {
        wcscpy_s(igStr, L"IG=OFF");
    } else if (igBlk > 0) {
        _snwprintf_s(igStr, _countof(igStr), _TRUNCATE, L"IG=%s blk=%ld",
                     (igMask & 2) ? L"DI8" : L"OK", igBlk);
    } else {
        wcscpy_s(igStr, (igMask & 2) ? L"IG=OK(DI8)" : L"IG=OK");
    }

    wchar_t status[768]{};
    _snwprintf_s(
        status, _countof(status), _TRUNCATE,
        L"接続先: [%lu] %s  |  DLL: %s  |  XA27: %s  |  Overlay: %s\r\n"
        L"Voices: active=%ld / mod=%ld / submit=%ld (str=%ld)  |  DS: %s buf=%ld play=%ld\r\n"
        L"Timer: %s  |  進行: %s  |  D3D9: %s\r\n"
        L"API/s: QPC=%ld  TGT=%ld  GTC=%ld  GTC64=%ld  FT=%ld  |  %s",
        static_cast<unsigned long>(g_app.attachedPid),
        g_app.attachedTitle.c_str(),
        hooked ? L"OK" : L"待機中",
        xa27 ? L"HOOKED" : L"待機中",
        ovStr,
        active, modified, submits, stretched,
        dsMod ? L"有" : L"無", dsCreate, dsPlay,
        timerOk ? L"HOOKED" : L"待機中",
        gameStateStr,
        d3d9Str,
        rQpc, rTgt, rGtc, rGtc64, rFt, igStr);
    SetWindowTextW(g_app.hStatusLabel, status);
}

bool IsProcessAlive(DWORD pid) {
    if (!pid) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD exitCode = 0;
    BOOL ok = GetExitCodeProcess(h, &exitCode);
    CloseHandle(h);
    return ok && (exitCode == STILL_ACTIVE);
}

std::wstring ToLowerCopy(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& ch : out) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return out;
}

bool MatchesAutoAttachFilter(const TargetProcessInfo& proc, const std::wstring& filterText) {
    std::wstring exeLower = ToLowerCopy(proc.exeName);
    std::wstring titleLower = ToLowerCopy(proc.windowTitle);

    size_t i = 0;
    const size_t n = filterText.size();
    while (i < n) {
        while (i < n && (filterText[i] == L',' || filterText[i] == L';' ||
                         filterText[i] == L' ' || filterText[i] == L'\t')) {
            ++i;
        }
        size_t start = i;
        while (i < n && filterText[i] != L',' && filterText[i] != L';' &&
               filterText[i] != L' ' && filterText[i] != L'\t') {
            ++i;
        }
        if (i <= start) continue;
        std::wstring token = ToLowerCopy(filterText.substr(start, i - start));
        if (token.empty()) continue;

        bool isExeToken = (token.size() > 4 && token.compare(token.size() - 4, 4, L".exe") == 0);
        if (isExeToken) {
            if (exeLower == token) return true;
        } else {
            if (exeLower.find(token) != std::wstring::npos ||
                titleLower.find(token) != std::wstring::npos) {
                return true;
            }
        }
    }
    return false;
}

void SelectProcessInComboByPid(DWORD pid) {
    for (size_t i = 0; i < g_app.processes.size(); ++i) {
        if (g_app.processes[i].pid == pid) {
            SendMessageW(g_app.hProcCombo, CB_SETCURSEL, static_cast<WPARAM>(i), 0);
            break;
        }
    }
}

bool AttachToTargetProcess(const TargetProcessInfo& target, bool silentErrors) {
    CloseAttachedShm(false);

    if (!OpenOrCreateShmForPid(target.pid)) {
        if (silentErrors) {
            g_app.autoAttachFailedPids.insert(target.pid);
            AppendUiLog(L"[UI] 自動アタッチ失敗 (共有メモリ作成): " + target.displayLabel);
        } else {
            MessageBoxW(g_app.hwnd, L"共有メモリの作成に失敗しました。", L"Made_in_Heaven", MB_ICONERROR);
        }
        return false;
    }
    g_app.attachedTitle = target.windowTitle;
    PushConfigToShm();
    SelectProcessInComboByPid(target.pid);

    if (IsDllInjected(target.pid, HOOK_DLL_NAME)) {
        AppendUiLog((silentErrors ? L"[UI] 自動再接続: " : L"[UI] 既にフックDLLが注入済みのため共有メモリへ再接続しました: ") +
                    target.displayLabel);
        UpdateStatusDisplay();
        return true;
    }

    std::wstring dllPath = GetSiblingDllPath(HOOK_DLL_NAME);
    std::wstring errMsg;
    if (!InjectDll(target.pid, dllPath, errMsg)) {
        CloseAttachedShm(false);
        if (silentErrors) {
            g_app.autoAttachFailedPids.insert(target.pid);
            AppendUiLog(L"[UI] 自動アタッチ失敗: " + target.displayLabel + L" / " + errMsg);
        } else {
            AppendUiLog(L"[UI] アタッチ失敗: " + errMsg);
            MessageBoxW(g_app.hwnd, errMsg.c_str(), L"Made_in_Heaven アタッチエラー", MB_ICONERROR);
        }
        UpdateStatusDisplay();
        return false;
    }

    AppendUiLog((silentErrors ? L"[UI] 自動アタッチ成功: " : L"[UI] アタッチ成功: ") + target.displayLabel);
    UpdateStatusDisplay();
    return true;
}

void AttachSelectedProcess() {
    int sel = static_cast<int>(SendMessageW(g_app.hProcCombo, CB_GETCURSEL, 0, 0));
    if (sel < 0 || sel >= static_cast<int>(g_app.processes.size())) {
        MessageBoxW(g_app.hwnd, L"対象プロセスを選択してください。", L"Made_in_Heaven", MB_ICONINFORMATION);
        return;
    }
    AttachToTargetProcess(g_app.processes[sel], false);
}

void PollAutoAttach() {
    if (g_app.attachedPid != 0) {
        if (!IsProcessAlive(g_app.attachedPid)) {
            DWORD oldPid = g_app.attachedPid;
            AppendUiLog(L"[UI] 接続先プロセス終了を検知しました (PID=" + std::to_wstring(oldPid) + L")");
            CloseAttachedShm(false);
            RefreshProcessList();
            UpdateStatusDisplay();
        }
        return;
    }

    if (!g_app.autoAttachEnabled || !g_app.hEditAutoTarget) return;

    wchar_t filterBuf[256]{};
    GetWindowTextW(g_app.hEditAutoTarget, filterBuf, _countof(filterBuf));
    std::wstring filterText(filterBuf);
    if (filterText.empty()) return;

    auto procs = EnumerateTargetProcesses();
    for (const auto& proc : procs) {
        if (g_app.autoAttachFailedPids.count(proc.pid)) continue;
        if (MatchesAutoAttachFilter(proc, filterText)) {
            g_app.processes = std::move(procs);
            SendMessageW(g_app.hProcCombo, CB_RESETCONTENT, 0, 0);
            for (const auto& item : g_app.processes) {
                SendMessageW(g_app.hProcCombo, CB_ADDSTRING, 0,
                             reinterpret_cast<LPARAM>(item.displayLabel.c_str()));
            }
            AttachToTargetProcess(proc, true);
            break;
        }
    }
}

void LaunchGameAndAttach() {
    wchar_t fileBuf[MAX_PATH * 2]{};
    std::wstring initDir;
    int sel = static_cast<int>(SendMessageW(g_app.hProcCombo, CB_GETCURSEL, 0, 0));
    if (sel >= 0 && sel < static_cast<int>(g_app.processes.size())) {
        const std::wstring& full = g_app.processes[sel].fullPath;
        size_t pos = full.find_last_of(L"\\/");
        if (pos != std::wstring::npos) {
            initDir = full.substr(0, pos);
        }
    }

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_app.hwnd;
    ofn.lpstrFilter = L"ゲーム実行ファイル (*.exe)\0*.exe\0すべてのファイル (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = _countof(fileBuf);
    ofn.lpstrInitialDir = initDir.empty() ? nullptr : initDir.c_str();
    ofn.lpstrTitle = L"起動して起動時アタッチするゲーム (.exe) を選択";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetOpenFileNameW(&ofn)) {
        return;
    }

    std::wstring exePath(fileBuf);
    std::wstring dllPath = GetSiblingDllPath(HOOK_DLL_NAME);
    std::wstring errMsg;
    DWORD newPid = 0;

    CloseAttachedShm(false);
    if (!LaunchAndInject(exePath, dllPath, g_app.d3d9Rvas, g_app.di8Rvas, newPid, errMsg)) {
        AppendUiLog(L"[UI] 起動時アタッチ失敗: " + errMsg);
        MessageBoxW(g_app.hwnd, errMsg.c_str(), L"Made_in_Heaven 起動エラー", MB_ICONERROR);
        UpdateStatusDisplay();
        return;
    }

    if (OpenOrCreateShmForPid(newPid)) {
        size_t pos = exePath.find_last_of(L"\\/");
        g_app.attachedTitle = (pos != std::wstring::npos) ? exePath.substr(pos + 1) : exePath;
        g_app.currentVsyncUnlock = 1;
        SendMessageW(g_app.hChkVsyncUnlock, BM_SETCHECK, BST_CHECKED, 0);
        PushConfigToShm();
        AppendUiLog(L"[UI] 起動時アタッチ成功 (PID=" + std::to_wstring(newPid) + L"): " + exePath);
    }
    UpdateStatusDisplay();
}

void SyncControlsFromShmIfChanged() {
    if (!g_app.shm) return;
    LONG seq = InterlockedCompareExchange(&g_app.shm->configSeq, 0, 0);
    if (seq == g_app.lastSeenConfigSeq) return;
    g_app.lastSeenConfigSeq = seq;

    LONG speedMilli = ClampSpeedMilli(InterlockedCompareExchange(&g_app.shm->speedMilli, 0, 0));
    LONG enabled = InterlockedCompareExchange(&g_app.shm->enabled, 0, 0) ? 1 : 0;
    LONG filterMode = InterlockedCompareExchange(&g_app.shm->filterMode, 0, 0);
    if (filterMode < MADE_IN_HEAVEN_FILTER_ALL || filterMode > MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP) {
        filterMode = MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP;
    }
    LONG pitchPreserve = InterlockedCompareExchange(&g_app.shm->pitchPreserve, 0, 0) ? 1 : 0;
    LONG gameSpeedEnabled = InterlockedCompareExchange(&g_app.shm->gameSpeedEnabled, 0, 0) ? 1 : 0;
    LONG gameSpeedLinked = InterlockedCompareExchange(&g_app.shm->gameSpeedLinked, 0, 0) ? 1 : 0;
    LONG gameSpeedMilli = ClampGameSpeedMilli(InterlockedCompareExchange(&g_app.shm->gameSpeedMilli, 0, 0));
    LONG vsyncUnlockEnabled = InterlockedCompareExchange(&g_app.shm->vsyncUnlockEnabled, 0, 0) ? 1 : 0;

    g_app.currentSpeedMilli = speedMilli;
    g_app.currentEnabled = enabled;
    g_app.currentFilter = filterMode;
    g_app.currentPitchPreserve = pitchPreserve;
    g_app.currentGameSpeed = gameSpeedEnabled;
    g_app.currentGameLinked = gameSpeedLinked;
    g_app.currentGameSpeedMilli = gameSpeedMilli;
    g_app.currentVsyncUnlock = vsyncUnlockEnabled;

    g_app.updatingControls = true;

    wchar_t bigBuf[32]{};
    _snwprintf_s(bigBuf, _countof(bigBuf), _TRUNCATE, L"%.2fx",
                 static_cast<double>(speedMilli) / 1000.0);
    SetWindowTextW(g_app.hSpeedValue, bigBuf);
    SendMessageW(g_app.hSlider, TBM_SETPOS, TRUE, speedMilli / 10);

    if (GetFocus() != g_app.hEditSpeed) {
        wchar_t editBuf[32]{};
        if ((speedMilli % 10) != 0) {
            _snwprintf_s(editBuf, _countof(editBuf), _TRUNCATE, L"%.3f",
                         static_cast<double>(speedMilli) / 1000.0);
        } else {
            _snwprintf_s(editBuf, _countof(editBuf), _TRUNCATE, L"%.2f",
                         static_cast<double>(speedMilli) / 1000.0);
        }
        SetWindowTextW(g_app.hEditSpeed, editBuf);
    }

    SendMessageW(g_app.hComboFilter, CB_SETCURSEL, filterMode, 0);
    SendMessageW(g_app.hChkEnabled, BM_SETCHECK, enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_app.hChkPitchPreserve, BM_SETCHECK, pitchPreserve ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_app.hChkVsyncUnlock, BM_SETCHECK, vsyncUnlockEnabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_app.hChkGameSpeed, BM_SETCHECK, gameSpeedEnabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_app.hChkGameLinked, BM_SETCHECK, gameSpeedLinked ? BST_CHECKED : BST_UNCHECKED, 0);

    if (GetFocus() != g_app.hEditGameSpeed) {
        LONG displayMilli = gameSpeedLinked ? speedMilli : gameSpeedMilli;
        wchar_t editBuf[32]{};
        if ((displayMilli % 10) != 0) {
            _snwprintf_s(editBuf, _countof(editBuf), _TRUNCATE, L"%.3f",
                         static_cast<double>(displayMilli) / 1000.0);
        } else {
            _snwprintf_s(editBuf, _countof(editBuf), _TRUNCATE, L"%.2f",
                         static_cast<double>(displayMilli) / 1000.0);
        }
        SetWindowTextW(g_app.hEditGameSpeed, editBuf);
    }

    g_app.updatingControls = false;
}

void PollSharedMemory() {
    if (!g_app.shm || g_app.attachedPid == 0) return;

    SyncControlsFromShmIfChanged();

    LONG writeIdx = InterlockedCompareExchange(&g_app.shm->logWriteIndex, 0, 0);
    if (writeIdx - g_app.lastLogReadIndex > MADE_IN_HEAVEN_LOG_CAPACITY) {
        g_app.lastLogReadIndex = writeIdx - MADE_IN_HEAVEN_LOG_CAPACITY;
    }
    while (g_app.lastLogReadIndex < writeIdx) {
        const char* raw = g_app.shm->logLines[static_cast<unsigned long>(g_app.lastLogReadIndex) % MADE_IN_HEAVEN_LOG_CAPACITY];
        AppendUiLog(Utf8ToWide(raw));
        ++g_app.lastLogReadIndex;
    }

    UpdateStatusDisplay();
}

LRESULT CALLBACK EditSpeedSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) {
        ApplySpeedFromEdit();
        return 0;
    }
    if (msg == WM_CHAR && wParam == '\r') {
        return 0;
    }
    return CallWindowProcW(g_app.origEditSpeedProc, hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK EditGameSpeedSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) {
        ApplyGameSpeedFromEdit();
        return 0;
    }
    if (msg == WM_CHAR && wParam == '\r') {
        return 0;
    }
    return CallWindowProcW(g_app.origEditGameSpeedProc, hwnd, msg, wParam, lParam);
}

void CreateChildControls(HWND hwnd) {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    g_app.fontUi = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Yu Gothic UI");
    g_app.fontBig = CreateFontW(-32, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_app.fontMono = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

    auto setUiFont = [](HWND h) { SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.fontUi), TRUE); };

    // Process selection row
    HWND lblProc = CreateWindowW(L"STATIC", L"対象プロセス (32bit):", WS_CHILD | WS_VISIBLE,
                                 16, 12, 150, 20, hwnd, nullptr, hInst, nullptr);
    setUiFont(lblProc);

    g_app.hBtnLaunch = CreateWindowW(L"BUTTON", L"起動してアタッチ...", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                     372, 8, 158, 24, hwnd,
                                     reinterpret_cast<HMENU>(IDC_BTN_LAUNCH), hInst, nullptr);
    setUiFont(g_app.hBtnLaunch);

    g_app.hProcCombo = CreateWindowW(L"COMBOBOX", L"",
                                     WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                     16, 36, 360, 240, hwnd,
                                     reinterpret_cast<HMENU>(IDC_PROC_COMBO), hInst, nullptr);
    setUiFont(g_app.hProcCombo);

    g_app.hBtnRefresh = CreateWindowW(L"BUTTON", L"更新", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                      384, 35, 62, 26, hwnd,
                                      reinterpret_cast<HMENU>(IDC_BTN_REFRESH), hInst, nullptr);
    setUiFont(g_app.hBtnRefresh);

    g_app.hBtnAttach = CreateWindowW(L"BUTTON", L"アタッチ", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP,
                                     452, 35, 78, 26, hwnd,
                                     reinterpret_cast<HMENU>(IDC_BTN_ATTACH), hInst, nullptr);
    setUiFont(g_app.hBtnAttach);

    // Auto-attach row
    g_app.hChkAutoAttach = CreateWindowW(L"BUTTON", L"自動アタッチ",
                                         WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                         16, 69, 118, 22, hwnd,
                                         reinterpret_cast<HMENU>(IDC_CHK_AUTO_ATTACH), hInst, nullptr);
    setUiFont(g_app.hChkAutoAttach);
    SendMessageW(g_app.hChkAutoAttach, BM_SETCHECK, BST_CHECKED, 0);

    HWND lblAuto = CreateWindowW(L"STATIC", L"対象:", WS_CHILD | WS_VISIBLE,
                                 140, 71, 38, 20, hwnd, nullptr, hInst, nullptr);
    setUiFont(lblAuto);

    g_app.hEditAutoTarget = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"Game.exe",
                                            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                                            180, 68, 194, 24, hwnd,
                                            reinterpret_cast<HMENU>(IDC_EDIT_AUTO_TARGET), hInst, nullptr);
    setUiFont(g_app.hEditAutoTarget);

    HWND lblAutoHint = CreateWindowW(L"STATIC", L"(exe/タイトル, カンマ区切り)", WS_CHILD | WS_VISIBLE,
                                     380, 71, 152, 20, hwnd, nullptr, hInst, nullptr);
    setUiFont(lblAutoHint);

    // Status box (4 lines)
    g_app.hStatusLabel = CreateWindowW(L"STATIC", L"",
                                       WS_CHILD | WS_VISIBLE | SS_LEFT | WS_BORDER,
                                       16, 98, 514, 78, hwnd,
                                       reinterpret_cast<HMENU>(IDC_STATUS_LABEL), hInst, nullptr);
    setUiFont(g_app.hStatusLabel);

    // Voice speed display + slider
    HWND lblSpeed = CreateWindowW(L"STATIC", L"ボイス再生速度 (0.50x ～ 3.00x):", WS_CHILD | WS_VISIBLE,
                                  16, 186, 240, 20, hwnd, nullptr, hInst, nullptr);
    setUiFont(lblSpeed);

    g_app.hSpeedValue = CreateWindowW(L"STATIC", L"1.00x", WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                      390, 180, 140, 38, hwnd,
                                      reinterpret_cast<HMENU>(IDC_SPEED_VALUE), hInst, nullptr);
    SendMessageW(g_app.hSpeedValue, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.fontBig), TRUE);

    g_app.hSlider = CreateWindowW(TRACKBAR_CLASSW, L"",
                                  WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_HORZ | WS_TABSTOP,
                                  12, 214, 520, 34, hwnd,
                                  reinterpret_cast<HMENU>(IDC_SLIDER), hInst, nullptr);
    SendMessageW(g_app.hSlider, TBM_SETRANGEMIN, FALSE, 50);
    SendMessageW(g_app.hSlider, TBM_SETRANGEMAX, FALSE, 300);
    SendMessageW(g_app.hSlider, TBM_SETPAGESIZE, 0, 5);
    SendMessageW(g_app.hSlider, TBM_SETLINESIZE, 0, 5);
    SendMessageW(g_app.hSlider, TBM_SETTICFREQ, 10, 0);

    // Fine voice speed input & buttons
    HWND lblInput = CreateWindowW(L"STATIC", L"直接入力:", WS_CHILD | WS_VISIBLE,
                                  16, 258, 66, 20, hwnd, nullptr, hInst, nullptr);
    setUiFont(lblInput);

    g_app.hEditSpeed = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"1.00",
                                       WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                                       84, 255, 76, 24, hwnd,
                                       reinterpret_cast<HMENU>(IDC_EDIT_SPEED), hInst, nullptr);
    setUiFont(g_app.hEditSpeed);
    g_app.origEditSpeedProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(g_app.hEditSpeed, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(EditSpeedSubclassProc)));

    g_app.hBtnApply = CreateWindowW(L"BUTTON", L"適用", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                    166, 254, 58, 26, hwnd,
                                    reinterpret_cast<HMENU>(IDC_BTN_APPLY), hInst, nullptr);
    setUiFont(g_app.hBtnApply);

    g_app.hBtnDec = CreateWindowW(L"BUTTON", L"-0.05", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                  242, 254, 62, 26, hwnd,
                                  reinterpret_cast<HMENU>(IDC_BTN_DEC), hInst, nullptr);
    setUiFont(g_app.hBtnDec);

    g_app.hBtnInc = CreateWindowW(L"BUTTON", L"+0.05", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                  310, 254, 62, 26, hwnd,
                                  reinterpret_cast<HMENU>(IDC_BTN_INC), hInst, nullptr);
    setUiFont(g_app.hBtnInc);

    g_app.hBtnReset = CreateWindowW(L"BUTTON", L"1.00x リセット", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                    388, 254, 142, 26, hwnd,
                                    reinterpret_cast<HMENU>(IDC_BTN_RESET), hInst, nullptr);
    setUiFont(g_app.hBtnReset);

    // Filter mode & main checkboxes
    HWND lblFilter = CreateWindowW(L"STATIC", L"対象モード:", WS_CHILD | WS_VISIBLE,
                                   16, 294, 74, 20, hwnd, nullptr, hInst, nullptr);
    setUiFont(lblFilter);

    g_app.hComboFilter = CreateWindowW(L"COMBOBOX", L"",
                                       WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP,
                                       92, 291, 210, 120, hwnd,
                                       reinterpret_cast<HMENU>(IDC_COMBO_FILTER), hInst, nullptr);
    setUiFont(g_app.hComboFilter);
    SendMessageW(g_app.hComboFilter, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"すべての音声"));
    SendMessageW(g_app.hComboFilter, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"非ループのみ (BGM除外)"));
    SendMessageW(g_app.hComboFilter, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"モノラルのみ (ボイス優先)"));
    SendMessageW(g_app.hComboFilter, CB_SETCURSEL, MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP, 0);

    g_app.hChkEnabled = CreateWindowW(L"BUTTON", L"有効", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                      316, 293, 62, 20, hwnd,
                                      reinterpret_cast<HMENU>(IDC_CHK_ENABLED), hInst, nullptr);
    setUiFont(g_app.hChkEnabled);
    SendMessageW(g_app.hChkEnabled, BM_SETCHECK, BST_CHECKED, 0);

    g_app.hChkTopmost = CreateWindowW(L"BUTTON", L"常に手前に表示", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                      388, 293, 142, 20, hwnd,
                                      reinterpret_cast<HMENU>(IDC_CHK_TOPMOST), hInst, nullptr);
    setUiFont(g_app.hChkTopmost);

    // SoundTouch & VSync/FPS unlock row
    g_app.hChkPitchPreserve = CreateWindowW(L"BUTTON", L"音程維持 (SoundTouch)",
                                            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                            16, 324, 190, 22, hwnd,
                                            reinterpret_cast<HMENU>(IDC_CHK_PITCH_PRESERVE), hInst, nullptr);
    setUiFont(g_app.hChkPitchPreserve);
    SendMessageW(g_app.hChkPitchPreserve, BM_SETCHECK, BST_CHECKED, 0);

    g_app.hChkVsyncUnlock = CreateWindowW(L"BUTTON", L"VSync解除 / FPS連動 (最大240fps)",
                                          WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                          214, 324, 310, 22, hwnd,
                                          reinterpret_cast<HMENU>(IDC_CHK_VSYNC_UNLOCK), hInst, nullptr);
    setUiFont(g_app.hChkVsyncUnlock);
    SendMessageW(g_app.hChkVsyncUnlock, BM_SETCHECK, BST_CHECKED, 0);

    // Game timer control row A (Sleep scaling removed for zero OS/Win-key interference)
    g_app.hChkGameSpeed = CreateWindowW(L"BUTTON", L"ゲーム進行を倍速にする",
                                        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                        16, 354, 190, 22, hwnd,
                                        reinterpret_cast<HMENU>(IDC_CHK_GAME_SPEED), hInst, nullptr);
    setUiFont(g_app.hChkGameSpeed);
    SendMessageW(g_app.hChkGameSpeed, BM_SETCHECK, BST_CHECKED, 0);

    g_app.hChkGameLinked = CreateWindowW(L"BUTTON", L"ボイス倍率に連動",
                                         WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                         214, 354, 170, 22, hwnd,
                                         reinterpret_cast<HMENU>(IDC_CHK_GAME_LINKED), hInst, nullptr);
    setUiFont(g_app.hChkGameLinked);
    SendMessageW(g_app.hChkGameLinked, BM_SETCHECK, BST_CHECKED, 0);

    // Game timer control row B (independent speed)
    HWND lblGameSpd = CreateWindowW(L"STATIC", L"進行倍率 (0.50-5.00x):", WS_CHILD | WS_VISIBLE,
                                    16, 385, 148, 20, hwnd, nullptr, hInst, nullptr);
    setUiFont(lblGameSpd);

    g_app.hEditGameSpeed = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"1.00",
                                           WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                                           166, 382, 72, 24, hwnd,
                                           reinterpret_cast<HMENU>(IDC_EDIT_GAME_SPEED), hInst, nullptr);
    setUiFont(g_app.hEditGameSpeed);
    g_app.origEditGameSpeedProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(g_app.hEditGameSpeed, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(EditGameSpeedSubclassProc)));

    g_app.hBtnGameApply = CreateWindowW(L"BUTTON", L"適用", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                        244, 381, 58, 26, hwnd,
                                        reinterpret_cast<HMENU>(IDC_BTN_GAME_APPLY), hInst, nullptr);
    setUiFont(g_app.hBtnGameApply);

    g_app.hBtnGameDec = CreateWindowW(L"BUTTON", L"-0.10", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                      314, 381, 64, 26, hwnd,
                                      reinterpret_cast<HMENU>(IDC_BTN_GAME_DEC), hInst, nullptr);
    setUiFont(g_app.hBtnGameDec);

    g_app.hBtnGameInc = CreateWindowW(L"BUTTON", L"+0.10", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                      384, 381, 64, 26, hwnd,
                                      reinterpret_cast<HMENU>(IDC_BTN_GAME_INC), hInst, nullptr);
    setUiFont(g_app.hBtnGameInc);

    g_app.hBtnGameReset = CreateWindowW(L"BUTTON", L"1.00x", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                        454, 381, 76, 26, hwnd,
                                        reinterpret_cast<HMENU>(IDC_BTN_GAME_RESET), hInst, nullptr);
    setUiFont(g_app.hBtnGameReset);

    // Hotkey info
    g_app.hHotkeyStatus = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                        16, 418, 514, 20, hwnd,
                                        reinterpret_cast<HMENU>(IDC_HOTKEY_STATUS), hInst, nullptr);
    setUiFont(g_app.hHotkeyStatus);

    // Hook log area
    HWND lblLog = CreateWindowW(L"STATIC", L"フック監視ログ (XAudio2_7 / SoundTouch / Timer / D3D9):", WS_CHILD | WS_VISIBLE,
                                16, 444, 390, 20, hwnd, nullptr, hInst, nullptr);
    setUiFont(lblLog);

    g_app.hBtnClearLog = CreateWindowW(L"BUTTON", L"ログクリア", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                       442, 441, 88, 22, hwnd,
                                       reinterpret_cast<HMENU>(IDC_BTN_CLEAR_LOG), hInst, nullptr);
    setUiFont(g_app.hBtnClearLog);

    g_app.hEditLog = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
        16, 466, 514, 148, hwnd,
        reinterpret_cast<HMENU>(IDC_EDIT_LOG), hInst, nullptr);
    SendMessageW(g_app.hEditLog, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.fontMono), TRUE);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        CreateChildControls(hwnd);
        UpdateSpeedControls(true);
        UpdateGameSpeedControls();
        RefreshProcessList();
        UpdateStatusDisplay();

        std::wstring hkMsg;
        g_app.hotkeys.RegisterAll(hwnd, hkMsg);
        hkMsg += L"  |  Alt+O: ゲーム内メニュー";
        SetWindowTextW(g_app.hHotkeyStatus, hkMsg.c_str());

        SetTimer(hwnd, TIMER_POLL_ID, TIMER_POLL_MS, nullptr);
        return 0;
    }

    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lParam) == g_app.hSlider && !g_app.updatingControls) {
            LONG pos = static_cast<LONG>(SendMessageW(g_app.hSlider, TBM_GETPOS, 0, 0));
            LONG snapped = ((pos + 2) / 5) * 5;
            SetSpeedMilli(snapped * 10, true);
        }
        return 0;

    case WM_HOTKEY:
        switch (static_cast<int>(wParam)) {
        case HOTKEY_INC:
            SetSpeedMilli(g_app.currentSpeedMilli + MADE_IN_HEAVEN_SPEED_STEP_MILLI, true);
            break;
        case HOTKEY_DEC:
            SetSpeedMilli(g_app.currentSpeedMilli - MADE_IN_HEAVEN_SPEED_STEP_MILLI, true);
            break;
        case HOTKEY_RESET:
            SetSpeedMilli(MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI, true);
            break;
        }
        return 0;

    case WM_COMMAND: {
        if (g_app.updatingControls) return 0;
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);
        switch (id) {
        case IDC_BTN_REFRESH:
            RefreshProcessList();
            break;
        case IDC_BTN_ATTACH:
            AttachSelectedProcess();
            break;
        case IDC_BTN_LAUNCH:
            LaunchGameAndAttach();
            break;
        case IDC_BTN_APPLY:
            ApplySpeedFromEdit();
            break;
        case IDC_BTN_DEC:
            SetSpeedMilli(g_app.currentSpeedMilli - MADE_IN_HEAVEN_SPEED_STEP_MILLI, true);
            break;
        case IDC_BTN_INC:
            SetSpeedMilli(g_app.currentSpeedMilli + MADE_IN_HEAVEN_SPEED_STEP_MILLI, true);
            break;
        case IDC_BTN_RESET:
            SetSpeedMilli(MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI, true);
            break;
        case IDC_BTN_GAME_APPLY:
            ApplyGameSpeedFromEdit();
            break;
        case IDC_BTN_GAME_DEC: {
            LONG base = g_app.currentGameLinked ? g_app.currentSpeedMilli : g_app.currentGameSpeedMilli;
            SetIndependentGameSpeedMilli(base - MADE_IN_HEAVEN_GAME_SPEED_STEP_MILLI);
            break;
        }
        case IDC_BTN_GAME_INC: {
            LONG base = g_app.currentGameLinked ? g_app.currentSpeedMilli : g_app.currentGameSpeedMilli;
            SetIndependentGameSpeedMilli(base + MADE_IN_HEAVEN_GAME_SPEED_STEP_MILLI);
            break;
        }
        case IDC_BTN_GAME_RESET:
            SetIndependentGameSpeedMilli(MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI);
            break;
        case IDC_COMBO_FILTER:
            if (code == CBN_SELCHANGE) {
                int idx = static_cast<int>(SendMessageW(g_app.hComboFilter, CB_GETCURSEL, 0, 0));
                if (idx >= 0 && idx <= 2) {
                    g_app.currentFilter = idx;
                    PushConfigToShm();
                }
            }
            break;
        case IDC_CHK_ENABLED:
            g_app.currentEnabled = (SendMessageW(g_app.hChkEnabled, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            PushConfigToShm();
            break;
        case IDC_CHK_PITCH_PRESERVE:
            g_app.currentPitchPreserve =
                (SendMessageW(g_app.hChkPitchPreserve, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            PushConfigToShm();
            break;
        case IDC_CHK_VSYNC_UNLOCK:
            g_app.currentVsyncUnlock =
                (SendMessageW(g_app.hChkVsyncUnlock, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            PushConfigToShm();
            break;
        case IDC_CHK_GAME_SPEED:
            g_app.currentGameSpeed =
                (SendMessageW(g_app.hChkGameSpeed, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            PushConfigToShm();
            break;
        case IDC_CHK_GAME_LINKED:
            g_app.currentGameLinked =
                (SendMessageW(g_app.hChkGameLinked, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            if (!g_app.currentGameLinked) {
                g_app.currentGameSpeedMilli = g_app.currentSpeedMilli;
            }
            UpdateGameSpeedControls();
            PushConfigToShm();
            break;
        case IDC_CHK_TOPMOST: {
            bool top = (SendMessageW(g_app.hChkTopmost, BM_GETCHECK, 0, 0) == BST_CHECKED);
            SetWindowPos(hwnd, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            break;
        }
        case IDC_CHK_AUTO_ATTACH:
            g_app.autoAttachEnabled =
                (SendMessageW(g_app.hChkAutoAttach, BM_GETCHECK, 0, 0) == BST_CHECKED);
            g_app.autoAttachFailedPids.clear();
            UpdateStatusDisplay();
            if (g_app.autoAttachEnabled && g_app.attachedPid == 0) {
                PollAutoAttach();
            }
            break;
        case IDC_EDIT_AUTO_TARGET:
            if (code == EN_CHANGE) {
                g_app.autoAttachFailedPids.clear();
            }
            break;
        case IDC_BTN_CLEAR_LOG:
            g_app.logText.clear();
            SetWindowTextW(g_app.hEditLog, L"");
            break;
        }
        return 0;
    }

    case WM_TIMER:
        if (wParam == TIMER_POLL_ID) {
            PollSharedMemory();
            ++g_app.autoPollTicks;
            if (g_app.autoPollTicks >= 10) {
                g_app.autoPollTicks = 0;
                PollAutoAttach();
            }
        }
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_POLL_ID);
        g_app.hotkeys.UnregisterAll();
        CloseAttachedShm(true);
        if (g_app.fontUi) DeleteObject(g_app.fontUi);
        if (g_app.fontBig) DeleteObject(g_app.fontBig);
        if (g_app.fontMono) DeleteObject(g_app.fontMono);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int nCmdShow) {
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    // Resolve d3d9.dll & dinput8.dll RVAs once inside the controller process (never inside the game process)
    ResolveLocalD3D9Rvas(g_app.d3d9Rvas);
    ResolveLocalDI8Rvas(g_app.di8Rvas);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = WINDOW_CLASS;
    RegisterClassExW(&wc);

    RECT rc{ 0, 0, 546, 628 };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);

    HWND hwnd = CreateWindowExW(
        0, WINDOW_CLASS, L"Made_in_Heaven v1.0.2 (ゲーム内オーバーレイ + 自動アタッチ + 入力ガード)",
        style, CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInstance, nullptr);
    if (!hwnd) return 1;

    g_app.hwnd = hwnd;
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return static_cast<int>(msg.wParam);
}
