#define NOMINMAX
#include "Overlay.h"
#include "InputHook.h"
#include "../shared/SharedConfig.h"
#include "TimerHook.h"

#include <d3d9.h>
#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx9.h>

#include <atomic>
#include <cmath>
#include <exception>
#include <mutex>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

MadeInHeavenShared* g_shm = nullptr;
std::recursive_mutex g_overlayMtx;
std::atomic<bool> g_overlayOpen{ false };
std::atomic<bool> g_shuttingDown{ false };

std::atomic<HWND> g_gameHwnd{ nullptr };
std::atomic<WNDPROC> g_origWndProc{ nullptr };
IDirect3DDevice9* g_device = nullptr;
bool g_imguiInitialized = false;

// Rate limit edit logs while dragging sliders
ULONGLONG g_lastEditLogTick = 0;

// Accessed on game window thread only
bool g_swallowAltO = false;
std::atomic<bool> g_needCursorRestore{ false };
thread_local int g_imguiWndProcDepth = 0;

void SetImGuiSoftwareCursorLocked(bool enable) {
    if (g_imguiInitialized && ImGui::GetCurrentContext()) {
        ImGui::GetIO().MouseDrawCursor = enable;
    }
}

void RestoreGameCursor(HWND hwnd) {
    if (hwnd && IsWindow(hwnd)) {
        PostMessageW(hwnd, WM_SETCURSOR,
                     reinterpret_cast<WPARAM>(hwnd),
                     MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    }
}

void LogOverlayException(const char* phase, DWORD code, void* addr) {
    g_overlayOpen.store(false);
    g_needCursorRestore.store(true);
    if (g_shm) {
        InterlockedExchange(&g_shm->overlayOpen, 0);
        InterlockedIncrement(&g_shm->overlayExceptionCount);
        SharedLogAppend(g_shm, "Overlay SEH in %s: code=0x%08lX addr=%p (auto-closed)",
                        phase, static_cast<unsigned long>(code), addr);
    }
    RestoreGameCursor(g_gameHwnd.load());
}

void LogOverlayCppException(const char* phase, const char* what) {
    g_overlayOpen.store(false);
    g_needCursorRestore.store(true);
    if (g_shm) {
        InterlockedExchange(&g_shm->overlayOpen, 0);
        InterlockedIncrement(&g_shm->overlayExceptionCount);
        SharedLogAppend(g_shm, "Overlay C++ exception in %s: %s (auto-closed)",
                        phase, what ? what : "unknown");
    }
    RestoreGameCursor(g_gameHwnd.load());
}

bool IsImGuiMessage(UINT msg) {
    switch (msg) {
    case WM_MOUSEMOVE:
    case WM_NCMOUSEMOVE:
    case WM_MOUSELEAVE:
    case WM_NCMOUSELEAVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK:
    case WM_MBUTTONUP:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONDBLCLK:
    case WM_XBUTTONUP:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_CHAR:
    case WM_SETCURSOR:
    case WM_DEVICECHANGE:
    case WM_INPUTLANGCHANGE:
        return true;
    default:
        return false;
    }
}

void ShutdownImGuiLocked() {
    if (g_imguiInitialized) {
        SetImGuiSoftwareCursorLocked(false);
        ImGui_ImplDX9_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_imguiInitialized = false;
        g_device = nullptr;
    }
    if (g_shm) {
        InterlockedExchange(&g_shm->overlayInitialized, 0);
    }
}

void ApplySteamOverlayStyle() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.PopupRounding = 4.0f;
    style.WindowBorderSize = 1.0f;
    style.WindowPadding = ImVec2(14.0f, 12.0f);
    style.ItemSpacing = ImVec2(8.0f, 7.0f);
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.08f, 0.09f, 0.12f, 0.90f);
    style.Colors[ImGuiCol_TitleBg] = ImVec4(0.10f, 0.12f, 0.16f, 0.95f);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.13f, 0.19f, 0.28f, 0.98f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.19f, 0.25f, 0.90f);
    style.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.22f, 0.28f, 0.38f, 0.95f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.19f, 0.29f, 0.44f, 0.90f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.26f, 0.40f, 0.60f, 0.98f);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.16f, 0.26f, 0.40f, 1.00f);
    style.Colors[ImGuiCol_CheckMark] = ImVec4(0.42f, 0.78f, 1.00f, 1.00f);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.36f, 0.68f, 0.96f, 1.00f);
    style.Colors[ImGuiCol_SliderGrabActive] = ImVec4(0.52f, 0.82f, 1.00f, 1.00f);
}

void DrawOverlayMenu() {
    if (!g_shm) return;

    bool enabled = InterlockedCompareExchange(&g_shm->enabled, 0, 0) != 0;
    LONG speedMilli = ClampSpeedMilli(InterlockedCompareExchange(&g_shm->speedMilli, 0, 0));
    bool pitchPreserve = InterlockedCompareExchange(&g_shm->pitchPreserve, 0, 0) != 0;
    bool gameSpeedEnabled = InterlockedCompareExchange(&g_shm->gameSpeedEnabled, 0, 0) != 0;
    bool gameSpeedLinked = InterlockedCompareExchange(&g_shm->gameSpeedLinked, 0, 0) != 0;
    LONG gameSpeedMilli = ClampGameSpeedMilli(InterlockedCompareExchange(&g_shm->gameSpeedMilli, 0, 0));
    int filterMode = static_cast<int>(InterlockedCompareExchange(&g_shm->filterMode, 0, 0));
    if (filterMode < MADE_IN_HEAVEN_FILTER_ALL || filterMode > MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP) {
        filterMode = MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP;
    }
    bool vsyncUnlockEnabled = InterlockedCompareExchange(&g_shm->vsyncUnlockEnabled, 0, 0) != 0;

    LONG rFps = InterlockedCompareExchange(&g_shm->rateD3d9PresentPerSec, 0, 0);
    LONG rRealFps = InterlockedCompareExchange(&g_shm->rateD3d9RealPresentPerSec, 0, 0);
    LONG pacingMode = InterlockedCompareExchange(&g_shm->d3d9PacingMode, 0, 0);
    LONG targetFps = InterlockedCompareExchange(&g_shm->d3d9TargetFps, 0, 0);

    bool changed = false;
    bool fromSlider = false;

    ImGui::SetNextWindowPos(ImVec2(24.0f, 24.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(430.0f, 0.0f), ImVec2(640.0f, 800.0f));
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings;

    bool keepOpen = true;
    if (ImGui::Begin("Made_in_Heaven v1.0.2  [Alt+O]", &keepOpen, flags)) {
        if (ImGui::Checkbox("Enabled", &enabled)) changed = true;
        ImGui::SameLine(0.0f, 20.0f);
        if (ImGui::Checkbox("Pitch Preserve (SoundTouch)", &pitchPreserve)) changed = true;

        ImGui::Separator();

        float voiceSpeed = static_cast<float>(speedMilli) / 1000.0f;
        ImGui::SetNextItemWidth(240.0f);
        if (ImGui::SliderFloat("Voice Speed", &voiceSpeed, 0.50f, 3.00f, "%.2fx")) {
            speedMilli = ClampSpeedMilli(
                static_cast<LONG>(std::llround(static_cast<double>(voiceSpeed) * 100.0)) * 10);
            changed = true;
            fromSlider = true;
        }

        struct Preset { const char* label; LONG milli; };
        constexpr Preset kPresets[] = {
            { "1.0x", 1000 },
            { "1.25x", 1250 },
            { "1.5x", 1500 },
            { "1.75x", 1750 },
            { "2.0x", 2000 },
            { "2.5x", 2500 },
        };
        for (size_t i = 0; i < sizeof(kPresets) / sizeof(kPresets[0]); ++i) {
            if (i > 0) ImGui::SameLine();
            bool active = (speedMilli == kPresets[i].milli);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.28f, 0.54f, 0.84f, 1.0f));
            }
            if (ImGui::Button(kPresets[i].label)) {
                speedMilli = kPresets[i].milli;
                changed = true;
                fromSlider = false;
            }
            if (active) {
                ImGui::PopStyleColor();
            }
        }

        ImGui::Separator();

        if (ImGui::Checkbox("Game Speed", &gameSpeedEnabled)) changed = true;
        ImGui::SameLine(0.0f, 20.0f);
        if (ImGui::Checkbox("Link to Voice", &gameSpeedLinked)) {
            if (!gameSpeedLinked) {
                gameSpeedMilli = speedMilli;
            }
            changed = true;
        }

        float gameSpeed = static_cast<float>(gameSpeedLinked ? speedMilli : gameSpeedMilli) / 1000.0f;
        ImGui::BeginDisabled(gameSpeedLinked);
        ImGui::SetNextItemWidth(240.0f);
        if (ImGui::SliderFloat("Independent Speed", &gameSpeed, 0.50f, 5.00f, "%.2fx")) {
            gameSpeedMilli = ClampGameSpeedMilli(
                static_cast<LONG>(std::llround(static_cast<double>(gameSpeed) * 100.0)) * 10);
            changed = true;
            fromSlider = true;
        }
        ImGui::EndDisabled();

        ImGui::Separator();

        ImGui::SetNextItemWidth(240.0f);
        const char* filterItems = "All Audio\0Non-Loop Only (No BGM)\0Mono Only (Voice Priority)\0";
        if (ImGui::Combo("Audio Filter", &filterMode, filterItems)) {
            if (filterMode < MADE_IN_HEAVEN_FILTER_ALL || filterMode > MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP) {
                filterMode = MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP;
            }
            changed = true;
        }

        if (ImGui::Checkbox("VSync Unlock / FPS Boost (max 240fps)", &vsyncUnlockEnabled)) {
            changed = true;
        }

        ImGui::Separator();

        const char* modeStr = (pacingMode == 1) ? "IMM" : ((pacingMode == 2) ? "SKIP" : "VSync");
        if (targetFps > 0) {
            ImGui::Text("Status: FPS %ld (Real %ld) | Mode: %s (lim %ld)", rFps, rRealFps, modeStr, targetFps);
        } else {
            ImGui::Text("Status: FPS %ld (Real %ld) | Mode: %s", rFps, rRealFps, modeStr);
        }
        if (gameSpeedEnabled) {
            LONG effGameMilli = gameSpeedLinked ? speedMilli : gameSpeedMilli;
            ImGui::Text("Speed : Voice %.2fx | Game %.2fx (%s)",
                        static_cast<double>(speedMilli) / 1000.0,
                        static_cast<double>(effGameMilli) / 1000.0,
                        gameSpeedLinked ? "Link" : "Indep");
        } else {
            ImGui::Text("Speed : Voice %.2fx | Game OFF",
                        static_cast<double>(speedMilli) / 1000.0);
        }

        ImGui::Separator();

        if (ImGui::Button("Reset 1.00x")) {
            speedMilli = MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI;
            if (!gameSpeedLinked) {
                gameSpeedMilli = MADE_IN_HEAVEN_SPEED_DEFAULT_MILLI;
            }
            changed = true;
            fromSlider = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Close (Alt+O)")) {
            keepOpen = false;
        }
    }
    ImGui::End();

    if (changed) {
        InterlockedExchange(&g_shm->enabled, enabled ? 1 : 0);
        InterlockedExchange(&g_shm->speedMilli, speedMilli);
        InterlockedExchange(&g_shm->pitchPreserve, pitchPreserve ? 1 : 0);
        InterlockedExchange(&g_shm->gameSpeedEnabled, gameSpeedEnabled ? 1 : 0);
        InterlockedExchange(&g_shm->gameSpeedLinked, gameSpeedLinked ? 1 : 0);
        InterlockedExchange(&g_shm->gameSpeedMilli, gameSpeedMilli);
        InterlockedExchange(&g_shm->filterMode, filterMode);
        InterlockedExchange(&g_shm->vsyncUnlockEnabled, vsyncUnlockEnabled ? 1 : 0);
        InterlockedIncrement(&g_shm->configSeq);

        ULONGLONG now = GetOriginalTickCount64();
        if (!fromSlider || (now - g_lastEditLogTick) >= 250) {
            g_lastEditLogTick = now;
            LONG effGameMilli = gameSpeedLinked ? speedMilli : gameSpeedMilli;
            SharedLogAppend(g_shm, "Overlay edit: en=%d spd=%.2fx game=%d(%s %.2fx) flt=%d vsync=%d",
                            enabled ? 1 : 0,
                            static_cast<double>(speedMilli) / 1000.0,
                            gameSpeedEnabled ? 1 : 0,
                            gameSpeedLinked ? "L" : "I",
                            static_cast<double>(effGameMilli) / 1000.0,
                            filterMode,
                            vsyncUnlockEnabled ? 1 : 0);
        }
    }

    if (!keepOpen) {
        SetImGuiSoftwareCursorLocked(false);
        g_overlayOpen.store(false);
        g_needCursorRestore.store(true);
        InterlockedExchange(&g_shm->overlayOpen, 0);
        InputGuardNotifyOverlayClosed(150);
        HWND hwnd = g_gameHwnd.load();
        if (hwnd) {
            RestoreGameCursor(hwnd);
            PostMessageW(hwnd, WM_NULL, 0, 0);
        }
    }
}

void RenderOverlayLocked(IDirect3DDevice9* device) {
    HWND hwnd = g_gameHwnd.load();
    if (g_shuttingDown.load() || !g_overlayOpen.load() || !hwnd || !IsWindow(hwnd)) {
        return;
    }

    if (g_imguiInitialized && g_device != device) {
        ShutdownImGuiLocked();
    }

    if (!g_imguiInitialized) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;

        ApplySteamOverlayStyle();
        if (!ImGui_ImplWin32_Init(hwnd) || !ImGui_ImplDX9_Init(device)) {
            if (ImGui::GetIO().BackendRendererUserData) ImGui_ImplDX9_Shutdown();
            if (ImGui::GetIO().BackendPlatformUserData) ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
            return;
        }

        g_device = device;
        g_imguiInitialized = true;
        if (g_shm) {
            InterlockedExchange(&g_shm->overlayInitialized, 1);
        }
        SharedLogAppend(g_shm, "Overlay ImGui DX9 initialized on device=%p", device);
    }

    // ImGui_ImplDX9_RenderDrawData already captures/restores its own temporary D3DSBT_ALL
    // state block and transforms. Only preserve RT0 + viewport when switching to backbuffer.
    IDirect3DSurface9* prevRT = nullptr;
    IDirect3DSurface9* backBuf = nullptr;
    D3DVIEWPORT9 origVp{};
    bool hasPrevRT = SUCCEEDED(device->GetRenderTarget(0, &prevRT)) && prevRT != nullptr;
    bool hasOrigVp = SUCCEEDED(device->GetViewport(&origVp));
    bool switchedRT = false;

    if (SUCCEEDED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuf)) && backBuf) {
        if (!hasPrevRT || backBuf != prevRT) {
            if (SUCCEEDED(device->SetRenderTarget(0, backBuf))) {
                switchedRT = true;
            }
        }
    }

    // Draw ImGui's software cursor while open so movie cursor hiding cannot cause flicker.
    ImGui::GetIO().MouseDrawCursor = true;

    HRESULT hrBegin = device->BeginScene();
    ImGui_ImplDX9_NewFrame();
    ImGui_ImplWin32_NewFrame();

    ImGuiIO& io = ImGui::GetIO();
    if (!(io.DeltaTime > 0.0f) || io.DeltaTime > 0.5f) {
        io.DeltaTime = 1.0f / 60.0f;
    }

    ImGui::NewFrame();
    DrawOverlayMenu();
    ImGui::Render();
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());

    if (SUCCEEDED(hrBegin)) {
        device->EndScene();
    }

    if (switchedRT) {
        if (hasPrevRT) {
            device->SetRenderTarget(0, prevRT);
        }
        if (hasOrigVp) {
            device->SetViewport(&origVp);
        }
    }
    if (prevRT) prevRT->Release();
    if (backBuf) backBuf->Release();
}

void RenderOverlayCppGuarded(IDirect3DDevice9* device) {
    try {
        std::lock_guard<std::recursive_mutex> lock(g_overlayMtx);
        RenderOverlayLocked(device);
    } catch (const std::exception& e) {
        LogOverlayCppException("Render", e.what());
    } catch (...) {
        LogOverlayCppException("Render", "non-std exception");
    }
}

__declspec(noinline) void InvokeRenderWithSeh(IDirect3DDevice9* device) {
    DWORD excCode = 0;
    void* excAddr = nullptr;
    __try {
        RenderOverlayCppGuarded(device);
    } __except (
        excCode = GetExceptionCode(),
        excAddr = (GetExceptionInformation() && GetExceptionInformation()->ExceptionRecord)
                      ? GetExceptionInformation()->ExceptionRecord->ExceptionAddress
                      : nullptr,
        EXCEPTION_EXECUTE_HANDLER) {
        LogOverlayException("Render", excCode, excAddr);
    }
}

LRESULT DispatchImGuiWndProcCppGuarded(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_imguiWndProcDepth > 0) {
        return 0;
    }
    LRESULT res = 0;
    ++g_imguiWndProcDepth;
    try {
        std::lock_guard<std::recursive_mutex> lock(g_overlayMtx);
        if (g_imguiInitialized && g_overlayOpen.load()) {
            res = ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam);
        }
    } catch (const std::exception& e) {
        LogOverlayCppException("WndProc", e.what());
    } catch (...) {
        LogOverlayCppException("WndProc", "non-std exception");
    }
    --g_imguiWndProcDepth;
    return res;
}

__declspec(noinline) bool InvokeWndProcImGuiWithSeh(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* outRes) {
    DWORD excCode = 0;
    void* excAddr = nullptr;
    __try {
        LRESULT r = DispatchImGuiWndProcCppGuarded(hwnd, msg, wParam, lParam);
        if (outRes) *outRes = r;
        return true;
    } __except (
        excCode = GetExceptionCode(),
        excAddr = (GetExceptionInformation() && GetExceptionInformation()->ExceptionRecord)
                      ? GetExceptionInformation()->ExceptionRecord->ExceptionAddress
                      : nullptr,
        EXCEPTION_EXECUTE_HANDLER) {
        // Ensure depth counter does not remain stuck after an SEH unwind
        g_imguiWndProcDepth = 0;
        LogOverlayException("WndProc", excCode, excAddr);
        return false;
    }
}

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // Lock-free lookup so synchronous Win32 callbacks (e.g. WM_CAPTURECHANGED from ReleaseCapture)
    // and cross-thread D3D9 SendMessage calls can never deadlock or throw resource_deadlock_would_occur.
    if (msg == WM_DESTROY || msg == WM_NCDESTROY) {
        WNDPROC orig = g_origWndProc.exchange(nullptr);
        g_gameHwnd.store(nullptr);
        if (!orig) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        g_overlayOpen.store(false);
        if (g_shm) {
            InterlockedExchange(&g_shm->overlayOpen, 0);
            InterlockedExchange(&g_shm->overlayHooked, 0);
        }
        if (GetCapture() == hwnd) {
            ReleaseCapture();
        }
        {
            std::lock_guard<std::recursive_mutex> lock(g_overlayMtx);
            SetImGuiSoftwareCursorLocked(false);
        }
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
        return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
    }

    WNDPROC orig = g_origWndProc.load();
    if (!orig) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    // Toggle hotkey: Alt + O (WM_SYSKEYDOWN, ignore key repeat, suppress beep/system menu)
    if (msg == WM_SYSKEYDOWN && wParam == 'O' && (lParam & (1 << 29)) != 0) {
        if ((lParam & (1 << 30)) == 0) {
            bool nextOpen = !g_overlayOpen.load();
            g_overlayOpen.store(nextOpen);
            if (g_shm) {
                InterlockedExchange(&g_shm->overlayOpen, nextOpen ? 1 : 0);
            }
            {
                std::lock_guard<std::recursive_mutex> lock(g_overlayMtx);
                SetImGuiSoftwareCursorLocked(nextOpen);
            }
            if (!nextOpen) {
                InputGuardNotifyOverlayClosed(0);
                if (g_imguiWndProcDepth == 0 && GetCapture() == hwnd) {
                    ReleaseCapture();
                }
                g_needCursorRestore.store(false);
                RestoreGameCursor(hwnd);
            } else {
                g_needCursorRestore.store(false);
                SetCursor(nullptr);
            }
        }
        g_swallowAltO = true;
        return 0;
    }
    if (msg == WM_SYSCHAR && (g_swallowAltO || wParam == 'o' || wParam == 'O')) {
        return 0;
    }
    if (msg == WM_SYSKEYUP && wParam == 'O' && g_swallowAltO) {
        g_swallowAltO = false;
        return 0;
    }
    if (msg == WM_SYSCOMMAND && (wParam & 0xFFF0) == SC_KEYMENU &&
        (g_swallowAltO || g_overlayOpen.load())) {
        return 0;
    }

    if (!g_overlayOpen.load()) {
        if (g_needCursorRestore.exchange(false)) {
            if (g_imguiWndProcDepth == 0 && GetCapture() == hwnd) {
                ReleaseCapture();
            }
        }
        return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
    }

    LRESULT imguiHandled = 0;
    if (g_imguiWndProcDepth == 0 && IsImGuiMessage(msg)) {
        InvokeWndProcImGuiWithSeh(hwnd, msg, wParam, lParam, &imguiHandled);
    }

    // Hide the OS cursor inside the client area while ImGui renders its software cursor
    // (eliminates flicker during movies and prevents double cursors).
    if (msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT) {
        SetCursor(nullptr);
        return TRUE;
    }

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
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_INPUT:
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_CHAR:
    case WM_DEADCHAR:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
    case WM_SYSCHAR:
    case WM_SYSDEADCHAR:
        return 0;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_XBUTTONDBLCLK:
        return TRUE;
    default:
        break;
    }

    return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
}

} // namespace

void OverlayInit(MadeInHeavenShared* shm) {
    g_shm = shm;
    g_shuttingDown.store(false);
    g_overlayOpen.store(false);
    g_lastEditLogTick = 0;
    if (g_shm) {
        InterlockedExchange(&g_shm->overlayHooked, 0);
        InterlockedExchange(&g_shm->overlayInitialized, 0);
        InterlockedExchange(&g_shm->overlayOpen, 0);
        InterlockedExchange(&g_shm->overlayExceptionCount, 0);
    }
}

void OverlayOnBeforeRealPresent(IDirect3DDevice9* device, HWND hDestWindowOverride) {
    if (!device || g_shuttingDown.load()) return;

    // Lazy WndProc subclass on first real Present (zero dummy window)
    if (!g_origWndProc.load()) {
        std::lock_guard<std::recursive_mutex> lock(g_overlayMtx);
        if (!g_origWndProc.load() && !g_shuttingDown.load()) {
            HWND targetHwnd = nullptr;
            D3DDEVICE_CREATION_PARAMETERS cp{};
            if (SUCCEEDED(device->GetCreationParameters(&cp)) && cp.hFocusWindow) {
                targetHwnd = cp.hFocusWindow;
            } else if (hDestWindowOverride) {
                targetHwnd = hDestWindowOverride;
            }
            if (targetHwnd && IsWindow(targetHwnd)) {
                WNDPROC prev = reinterpret_cast<WNDPROC>(
                    SetWindowLongPtrW(targetHwnd, GWLP_WNDPROC,
                                      reinterpret_cast<LONG_PTR>(OverlayWndProc)));
                if (prev && prev != OverlayWndProc) {
                    g_gameHwnd.store(targetHwnd);
                    g_origWndProc.store(prev);
                    if (g_shm) {
                        InterlockedExchange(&g_shm->overlayHooked, 1);
                    }
                    SharedLogAppend(g_shm, "Overlay WndProc hooked on HWND=%p (Alt+O)", targetHwnd);
                }
            }
        }
    }

    // Fast path when closed: zero D3D9 resource allocation or rendering overhead
    if (!g_overlayOpen.load()) {
        return;
    }

    InvokeRenderWithSeh(device);
}

void OverlayOnBeforeReset() {
    std::lock_guard<std::recursive_mutex> lock(g_overlayMtx);
    if (g_imguiInitialized) {
        ImGui_ImplDX9_InvalidateDeviceObjects();
    }
}

void OverlayOnAfterReset(HRESULT resetHr) {
    std::lock_guard<std::recursive_mutex> lock(g_overlayMtx);
    if (SUCCEEDED(resetHr) && g_imguiInitialized) {
        ImGui_ImplDX9_CreateDeviceObjects();
    }
}

void OverlayShutdown() {
    g_shuttingDown.store(true);
    g_overlayOpen.store(false);

    HWND hwndToRestore = g_gameHwnd.exchange(nullptr);
    WNDPROC origToRestore = g_origWndProc.exchange(nullptr);

    if (hwndToRestore && origToRestore && IsWindow(hwndToRestore)) {
        SetWindowLongPtrW(hwndToRestore, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(origToRestore));
    }

    {
        std::lock_guard<std::recursive_mutex> lock(g_overlayMtx);
        ShutdownImGuiLocked();
    }

    if (g_shm) {
        InterlockedExchange(&g_shm->overlayHooked, 0);
        InterlockedExchange(&g_shm->overlayInitialized, 0);
        InterlockedExchange(&g_shm->overlayOpen, 0);
    }
}

bool IsOverlayOpen() {
    return g_overlayOpen.load(std::memory_order_acquire);
}

HWND GetOverlayGameHwnd() {
    return g_gameHwnd.load(std::memory_order_acquire);
}
