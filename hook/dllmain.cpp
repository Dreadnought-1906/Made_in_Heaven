#include "AudioHook.h"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    switch (ul_reason_for_call) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hModule);
        StartHookWorker(hModule);
        break;
    case DLL_PROCESS_DETACH:
        StopHookWorker(lpReserved != nullptr);
        break;
    }
    return TRUE;
}
