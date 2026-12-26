#include "Injector.h"
#include "../shared/SharedConfig.h"

#include <tlhelp32.h>
#include <algorithm>
#include <unordered_set>

namespace {

bool IsHost64Bit() {
    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    return si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ||
           si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64;
}

bool IsProcess32Bit(HANDLE hProcess) {
    if (!IsHost64Bit()) {
        return true;
    }
    BOOL isWow64 = FALSE;
    if (!IsWow64Process(hProcess, &isWow64)) {
        return false;
    }
    return isWow64 != FALSE;
}

std::wstring BaseNameFromPath(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return path;
    return path.substr(pos + 1);
}

std::wstring FormatLastError(DWORD err) {
    wchar_t* buf = nullptr;
    DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, err, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::wstring msg;
    if (len && buf) {
        msg.assign(buf, len);
        while (!msg.empty() && (msg.back() == L'\r' || msg.back() == L'\n')) {
            msg.pop_back();
        }
        LocalFree(buf);
    }
    return msg;
}

struct EnumContext {
    DWORD selfPid = 0;
    std::unordered_set<DWORD> seenPids;
    std::vector<TargetProcessInfo> items;
};

BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumContext*>(lParam);
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;

    int titleLen = GetWindowTextLengthW(hwnd);
    if (titleLen <= 0) return TRUE;

    std::wstring title(static_cast<size_t>(titleLen) + 1, L'\0');
    int copied = GetWindowTextW(hwnd, &title[0], titleLen + 1);
    if (copied <= 0) return TRUE;
    title.resize(static_cast<size_t>(copied));

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == ctx->selfPid) return TRUE;
    if (ctx->seenPids.count(pid)) return TRUE;

    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return TRUE;

    bool ok32 = IsProcess32Bit(hProc);
    std::wstring exeName;
    std::wstring fullPathStr;
    if (ok32) {
        wchar_t fullPath[MAX_PATH * 2]{};
        DWORD size = _countof(fullPath);
        if (QueryFullProcessImageNameW(hProc, 0, fullPath, &size)) {
            fullPathStr = fullPath;
            exeName = BaseNameFromPath(fullPathStr);
        }
    }
    CloseHandle(hProc);

    if (!ok32 || exeName.empty()) return TRUE;

    ctx->seenPids.insert(pid);
    TargetProcessInfo info;
    info.pid = pid;
    info.exeName = exeName;
    info.fullPath = fullPathStr;
    info.windowTitle = title;

    wchar_t label[512]{};
    _snwprintf_s(label, _countof(label), _TRUNCATE, L"[%lu] %s (%s)",
                 static_cast<unsigned long>(pid), title.c_str(), exeName.c_str());
    info.displayLabel = label;
    ctx->items.push_back(std::move(info));
    return TRUE;
}

} // namespace

std::vector<TargetProcessInfo> EnumerateTargetProcesses() {
    EnumContext ctx;
    ctx.selfPid = GetCurrentProcessId();
    EnumWindows(EnumWindowsProc, reinterpret_cast<LPARAM>(&ctx));

    // Sort so STEINS;GATE / game titles appear neatly, fallback by title
    std::sort(ctx.items.begin(), ctx.items.end(), [](const TargetProcessInfo& a, const TargetProcessInfo& b) {
        bool aSg = (a.windowTitle.find(L"STEINS") != std::wstring::npos ||
                    a.windowTitle.find(L"Steins") != std::wstring::npos);
        bool bSg = (b.windowTitle.find(L"STEINS") != std::wstring::npos ||
                    b.windowTitle.find(L"Steins") != std::wstring::npos);
        if (aSg != bSg) return aSg > bSg;
        return _wcsicmp(a.windowTitle.c_str(), b.windowTitle.c_str()) < 0;
    });

    return ctx.items;
}

bool IsDllInjected(DWORD pid, const wchar_t* dllBaseName) {
    if (!pid || !dllBaseName) return false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) {
        return false;
    }
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    bool found = false;
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, dllBaseName) == 0) {
                found = true;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

bool InjectDll(DWORD pid, const std::wstring& dllPath, std::wstring& errMsg) {
    if (!pid) {
        errMsg = L"対象プロセスが選択されていません。";
        return false;
    }
    if (GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        errMsg = L"フックDLLが見つかりません:\n" + dllPath;
        return false;
    }

    HANDLE hProc = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
        PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
        FALSE, pid);
    if (!hProc) {
        DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED) {
            errMsg = L"プロセスを開けませんでした (アクセス拒否)。管理者権限で起動してみてください。";
        } else {
            errMsg = L"OpenProcess 失敗 (" + std::to_wstring(err) + L"): " + FormatLastError(err);
        }
        return false;
    }

    if (!IsProcess32Bit(hProc)) {
        CloseHandle(hProc);
        errMsg = L"対象プロセスは 32bit (x86) ではありません。";
        return false;
    }

    size_t byteSize = (dllPath.size() + 1) * sizeof(wchar_t);
    LPVOID remoteMem = VirtualAllocEx(hProc, nullptr, byteSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteMem) {
        DWORD err = GetLastError();
        CloseHandle(hProc);
        errMsg = L"VirtualAllocEx 失敗 (" + std::to_wstring(err) + L"): " + FormatLastError(err);
        return false;
    }

    SIZE_T written = 0;
    if (!WriteProcessMemory(hProc, remoteMem, dllPath.c_str(), byteSize, &written) || written != byteSize) {
        DWORD err = GetLastError();
        VirtualFreeEx(hProc, remoteMem, 0, MEM_RELEASE);
        CloseHandle(hProc);
        errMsg = L"WriteProcessMemory 失敗 (" + std::to_wstring(err) + L"): " + FormatLastError(err);
        return false;
    }

    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto fnLoadLibraryW = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        hKernel32 ? GetProcAddress(hKernel32, "LoadLibraryW") : nullptr);
    if (!fnLoadLibraryW) {
        VirtualFreeEx(hProc, remoteMem, 0, MEM_RELEASE);
        CloseHandle(hProc);
        errMsg = L"kernel32!LoadLibraryW の取得に失敗しました。";
        return false;
    }

    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, fnLoadLibraryW, remoteMem, 0, nullptr);
    if (!hThread) {
        DWORD err = GetLastError();
        VirtualFreeEx(hProc, remoteMem, 0, MEM_RELEASE);
        CloseHandle(hProc);
        errMsg = L"CreateRemoteThread 失敗 (" + std::to_wstring(err) + L"): " + FormatLastError(err);
        return false;
    }

    DWORD waitRes = WaitForSingleObject(hThread, 8000);
    DWORD exitCode = 0;
    GetExitCodeThread(hThread, &exitCode);
    CloseHandle(hThread);
    VirtualFreeEx(hProc, remoteMem, 0, MEM_RELEASE);
    CloseHandle(hProc);

    if (waitRes != WAIT_OBJECT_0) {
        errMsg = L"リモートスレッドがタイムアウトしました。";
        return false;
    }
    if (exitCode == 0) {
        errMsg = L"対象プロセス内で LoadLibraryW が失敗しました (依存DLL不足またはセキュリティブロックの可能性があります)。";
        return false;
    }

    return true;
}

bool LaunchAndInject(const std::wstring& exePath,
                     const std::wstring& dllPath,
                     const D3D9Rvas& d3d9Rvas,
                     const DI8Rvas& di8Rvas,
                     DWORD& outPid,
                     std::wstring& errMsg) {
    outPid = 0;
    if (exePath.empty() || GetFileAttributesW(exePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        errMsg = L"実行ファイルが見つかりません:\n" + exePath;
        return false;
    }
    if (GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        errMsg = L"フックDLLが見つかりません:\n" + dllPath;
        return false;
    }

    std::wstring workDir;
    size_t pos = exePath.find_last_of(L"\\/");
    if (pos != std::wstring::npos) {
        workDir = exePath.substr(0, pos);
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmdLine = L"\"" + exePath + L"\"";

    if (!CreateProcessW(exePath.c_str(), &cmdLine[0], nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED, nullptr,
                        workDir.empty() ? nullptr : workDir.c_str(),
                        &si, &pi)) {
        DWORD err = GetLastError();
        errMsg = L"CreateProcessW 失敗 (" + std::to_wstring(err) + L"): " + FormatLastError(err);
        return false;
    }

    if (!IsProcess32Bit(pi.hProcess)) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        errMsg = L"起動したゲームは 32bit (x86) ではありません。";
        return false;
    }

    outPid = pi.dwProcessId;

    // Pre-create shared memory so hook DLL picks up initial flags immediately
    wchar_t shmName[128]{};
    BuildSharedMemoryName(pi.dwProcessId, shmName, _countof(shmName));
    HANDLE hShm = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     sizeof(MadeInHeavenShared), shmName);
    MadeInHeavenShared* shm = nullptr;
    if (hShm) {
        shm = static_cast<MadeInHeavenShared*>(
            MapViewOfFile(hShm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(MadeInHeavenShared)));
        if (shm) {
            SharedInitDefaults(shm);
            shm->d3d9RvaCreateDevice = d3d9Rvas.createDevice;
            shm->d3d9RvaReset = d3d9Rvas.reset;
            shm->d3d9RvaPresent = d3d9Rvas.present;
            wcscpy_s(shm->d3d9ModCreateDevice, d3d9Rvas.modCreateDevice);
            wcscpy_s(shm->d3d9ModReset, d3d9Rvas.modReset);
            wcscpy_s(shm->d3d9ModPresent, d3d9Rvas.modPresent);
            shm->di8RvaGetDeviceStateA = di8Rvas.getDeviceStateA;
            shm->di8RvaGetDeviceDataA = di8Rvas.getDeviceDataA;
            shm->di8RvaGetDeviceStateW = di8Rvas.getDeviceStateW;
            shm->di8RvaGetDeviceDataW = di8Rvas.getDeviceDataW;
            wcscpy_s(shm->di8ModGetDeviceStateA, di8Rvas.modGetDeviceStateA);
            wcscpy_s(shm->di8ModGetDeviceDataA, di8Rvas.modGetDeviceDataA);
            wcscpy_s(shm->di8ModGetDeviceStateW, di8Rvas.modGetDeviceStateW);
            wcscpy_s(shm->di8ModGetDeviceDataW, di8Rvas.modGetDeviceDataW);
            InterlockedExchange(&shm->forceImmediateOnCreate, 1);
        }
    }

    if (!InjectDll(pi.dwProcessId, dllPath, errMsg)) {
        if (shm) UnmapViewOfFile(shm);
        if (hShm) CloseHandle(hShm);
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        outPid = 0;
        return false;
    }

    // Wait briefly for hook worker thread to initialize hooks
    if (shm) {
        for (int i = 0; i < 200; ++i) {
            if (InterlockedCompareExchange(&shm->hookAttached, 0, 0) == 1) {
                if (d3d9Rvas.createDevice == 0 ||
                    InterlockedCompareExchange(&shm->d3d9CreateHooked, 0, 0) == 1 ||
                    i >= 25) {
                    break;
                }
            }
            Sleep(10);
        }
        UnmapViewOfFile(shm);
    }
    if (hShm) CloseHandle(hShm);

    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

std::wstring GetSiblingDllPath(const wchar_t* dllBaseName) {
    wchar_t exePath[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, exePath, _countof(exePath));
    std::wstring dir(exePath);
    size_t pos = dir.find_last_of(L"\\/");
    if (pos != std::wstring::npos) {
        dir = dir.substr(0, pos + 1);
    } else {
        dir.clear();
    }
    return dir + dllBaseName;
}
