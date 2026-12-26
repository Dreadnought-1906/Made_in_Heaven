cmake_minimum_required(VERSION 3.20)
project(made_in_heaven LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "Made_in_Heaven targets Windows only.")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "Made_in_Heaven MUST be built for 32-bit (x86). Run inside vcvarsamd64_x86.bat or vcvars32.bat.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

if(MSVC)
    # Use embedded debug info (/Z7) to avoid mspdbsrv.exe C1902 errors in restricted environments
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "Embedded")
    add_compile_options(/utf-8 /W3 /permissive- /EHsc)
    add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
    # Static CRT so the hook DLL and controller exe run without extra VC++ redistributables
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# MinHook built directly from sources (avoids CMake 4.x compatibility errors with old minhook CMakeLists)
set(MINHOOK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook")
add_library(minhook STATIC
    "${MINHOOK_DIR}/src/buffer.c"
    "${MINHOOK_DIR}/src/hook.c"
    "${MINHOOK_DIR}/src/trampoline.c"
    "${MINHOOK_DIR}/src/hde/hde32.c"
)
target_include_directories(minhook PUBLIC "${MINHOOK_DIR}/include")
target_include_directories(minhook PRIVATE "${MINHOOK_DIR}/src")

# SoundTouch static library (built directly for CMake 4.x compatibility, float samples + SSE on x86)
set(SOUNDTOUCH_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/soundtouch")
add_library(soundtouch STATIC
    "${SOUNDTOUCH_DIR}/source/SoundTouch/AAFilter.cpp"
    "${SOUNDTOUCH_DIR}/source/SoundTouch/cpu_detect_x86.cpp"
    "${SOUNDTOUCH_DIR}/source/SoundTouch/FIFOSampleBuffer.cpp"
    "${SOUNDTOUCH_DIR}/source/SoundTouch/FIRFilter.cpp"
    "${SOUNDTOUCH_DIR}/source/SoundTouch/InterpolateCubic.cpp"
    "${SOUNDTOUCH_DIR}/source/SoundTouch/InterpolateLinear.cpp"
    "${SOUNDTOUCH_DIR}/source/SoundTouch/InterpolateShannon.cpp"
    "${SOUNDTOUCH_DIR}/source/SoundTouch/RateTransposer.cpp"
    "${SOUNDTOUCH_DIR}/source/SoundTouch/SoundTouch.cpp"
    "${SOUNDTOUCH_DIR}/source/SoundTouch/sse_optimized.cpp"
    "${SOUNDTOUCH_DIR}/source/SoundTouch/TDStretch.cpp"
)
target_include_directories(soundtouch PUBLIC "${SOUNDTOUCH_DIR}/include")
target_compile_definitions(soundtouch PUBLIC SOUNDTOUCH_FLOAT_SAMPLES=1)
if(MSVC)
    target_compile_options(soundtouch PRIVATE /W0)
endif()

# Dear ImGui static library (built directly from sources for CMake 4.x compatibility)
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")
add_library(imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_dx9.cpp"
)
target_include_directories(imgui PUBLIC
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/backends"
)
target_compile_definitions(imgui PUBLIC IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)
if(MSVC)
    target_compile_options(imgui PRIVATE /W0)
endif()

# Hook DLL (32-bit x86)
add_library(Made_in_Heaven-hook SHARED
    hook/dllmain.cpp
    hook/AudioHook.cpp
    hook/AudioHook.h
    hook/D3D9Hook.cpp
    hook/D3D9Hook.h
    hook/InputHook.cpp
    hook/InputHook.h
    hook/Overlay.cpp
    hook/Overlay.h
    hook/TimeStretcher.cpp
    hook/TimeStretcher.h
    hook/TimerHook.cpp
    hook/TimerHook.h
    hook/XAudio2_7_Def.h
    shared/SharedConfig.h
)
target_include_directories(Made_in_Heaven-hook PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/hook"
    "${CMAKE_CURRENT_SOURCE_DIR}/shared"
)
target_link_libraries(Made_in_Heaven-hook PRIVATE
    minhook
    soundtouch
    imgui
    d3d9
    ole32
    winmm
)

# Controller GUI (32-bit x86)
add_executable(Made_in_Heaven WIN32
    controller/main.cpp
    controller/D3D9Resolver.cpp
    controller/D3D9Resolver.h
    controller/Injector.cpp
    controller/Injector.h
    controller/HotkeyManager.cpp
    controller/HotkeyManager.h
    shared/SharedConfig.h
)
target_include_directories(Made_in_Heaven PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/controller"
    "${CMAKE_CURRENT_SOURCE_DIR}/shared"
)
target_link_libraries(Made_in_Heaven PRIVATE
    comctl32
    comdlg32
    d3d9
    user32
    gdi32
    advapi32
)

# Automated XAudio2_7 + SoundTouch + Timer verification harness (32-bit x86)
add_executable(xaudio2_7_test
    tests/xaudio2_7_test.cpp
    hook/XAudio2_7_Def.h
    shared/SharedConfig.h
)
target_include_directories(xaudio2_7_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/hook"
    "${CMAKE_CURRENT_SOURCE_DIR}/shared"
)
target_link_libraries(xaudio2_7_test PRIVATE
    ole32
    winmm
)

# Automated D3D9 VSync unlock & FPS limiter verification harness (32-bit x86)
add_executable(d3d9_vsync_test
    tests/d3d9_vsync_test.cpp
    controller/D3D9Resolver.cpp
    controller/D3D9Resolver.h
    shared/SharedConfig.h
)
target_include_directories(d3d9_vsync_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/controller"
    "${CMAKE_CURRENT_SOURCE_DIR}/shared"
)
target_link_libraries(d3d9_vsync_test PRIVATE
    d3d9
    user32
    ole32
    winmm
)
