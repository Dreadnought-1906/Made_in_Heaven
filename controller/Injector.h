#pragma once

#include <windows.h>
#include <string>
#include <vector>
#include "D3D9Resolver.h"

struct TargetProcessInfo {
    DWORD pid = 0;
    std::wstring exeName;
    std::wstring fullPath;
    std::wstring windowTitle;
    std::wstring displayLabel;
};

std::vector<TargetProcessInfo> EnumerateTargetProcesses();
bool IsDllInjected(DWORD pid, const wchar_t* dllBaseName);
bool InjectDll(DWORD pid, const std::wstring& dllPath, std::wstring& errMsg);
bool LaunchAndInject(const std::wstring& exePath,
                     const std::wstring& dllPath,
                     const D3D9Rvas& d3d9Rvas,
                     const DI8Rvas& di8Rvas,
                     DWORD& outPid,
                     std::wstring& errMsg);
std::wstring GetSiblingDllPath(const wchar_t* dllBaseName);
