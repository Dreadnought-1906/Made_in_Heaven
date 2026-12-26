#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "../hook/XAudio2_7_Def.h"
#include "../shared/SharedConfig.h"

namespace {

constexpr UINT32 XAUDIO2_END_OF_STREAM_7 = 0x0040u;
constexpr double PI = 3.14159265358979323846;

int g_failures = 0;

void Check(bool cond, const char* msg) {
    if (cond) {
        std::printf("[PASS] %s\n", msg);
    } else {
        std::printf("[FAIL] %s\n", msg);
        ++g_failures;
    }
}

WAVEFORMATEX MakePcmFormat(WORD channels, DWORD sampleRate) {
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = channels;
    wfx.nSamplesPerSec = sampleRate;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = channels * 2;
    wfx.nAvgBytesPerSec = sampleRate * wfx.nBlockAlign;
    return wfx;
}

std::vector<int16_t> MakeSineChunk(size_t frames, WORD channels, DWORD sampleRate, double freqHz, double& phase) {
    std::vector<int16_t> out(frames * channels);
    double step = 2.0 * PI * freqHz / static_cast<double>(sampleRate);
    for (size_t i = 0; i < frames; ++i) {
        int16_t s = static_cast<int16_t>(std::sin(phase) * 12000.0);
        phase += step;
        for (WORD c = 0; c < channels; ++c) {
            out[i * channels + c] = s;
        }
    }
    return out;
}

void DumpLogs(MadeInHeavenShared* shm) {
    LONG writeIdx = InterlockedCompareExchange(&shm->logWriteIndex, 0, 0);
    LONG start = (writeIdx > MADE_IN_HEAVEN_LOG_CAPACITY) ? (writeIdx - MADE_IN_HEAVEN_LOG_CAPACITY) : 0;
    std::printf("--- Hook Logs (%ld lines) ---\n", writeIdx);
    for (LONG i = start; i < writeIdx; ++i) {
        std::printf("  %s\n", shm->logLines[static_cast<unsigned long>(i) % MADE_IN_HEAVEN_LOG_CAPACITY]);
    }
    std::printf("-----------------------------\n");
}

double ElapsedMsQpc(LARGE_INTEGER freq, LARGE_INTEGER t0, LARGE_INTEGER t1) {
    return (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0) / static_cast<double>(freq.QuadPart);
}

} // namespace

int main() {
    std::printf("=== Made_in_Heaven v1.0.2 Automated Test (x86: SoundTouch + Timers + MediaExclusion) ===\n");

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Check(SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE, "CoInitializeEx");

    // 1. Prepare shared memory
    wchar_t shmName[128]{};
    BuildSharedMemoryName(GetCurrentProcessId(), shmName, _countof(shmName));
    HANDLE hShm = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     sizeof(MadeInHeavenShared), shmName);
    Check(hShm != nullptr, "CreateFileMappingW shared memory");
    auto* shm = static_cast<MadeInHeavenShared*>(
        MapViewOfFile(hShm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(MadeInHeavenShared)));
    Check(shm != nullptr, "MapViewOfFile shared memory");
    SharedInitDefaults(shm);
    Check(shm->version == 102u, "SharedConfig version == 102");
    Check(shm->filterMode == MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP, "Default filterMode is MonoNonLoop");
    Check(shm->pitchPreserve == 1, "Default pitchPreserve is ON (1)");
    Check(shm->gameSpeedEnabled == 1, "Default gameSpeedEnabled is ON (1)");
    Check(shm->vsyncUnlockEnabled == 1, "Default vsyncUnlockEnabled is ON (1)");
    Check(shm->speedMilli == 1000, "Default speedMilli is 1000 (1.00x)");

    // 2. Create XAudio 2.7 engine and pre-existing voices BEFORE injecting hook DLL
    IXAudio2_7* pXA = nullptr;
    hr = CoCreateInstance(CLSID_XAudio2_7, nullptr, CLSCTX_INPROC_SERVER,
                          IID_IXAudio2_7, reinterpret_cast<void**>(&pXA));
    Check(SUCCEEDED(hr) && pXA != nullptr, "Pre-hook CoCreateInstance(CLSID_XAudio2_7)");
    if (FAILED(hr) || !pXA) return 1;

    hr = pXA->Initialize(0, XAUDIO2_DEFAULT_PROCESSOR_7);
    Check(SUCCEEDED(hr), "Pre-hook IXAudio2_7::Initialize");

    IXAudio2MasteringVoice_7* pMaster = nullptr;
    hr = pXA->CreateMasteringVoice(&pMaster, 0, 0, 0, 0, nullptr);
    Check(SUCCEEDED(hr) && pMaster != nullptr, "Pre-hook CreateMasteringVoice");

    WAVEFORMATEX wfxStereo = MakePcmFormat(2, 48000);
    WAVEFORMATEX wfxMono = MakePcmFormat(1, 48000);

    IXAudio2SourceVoice_7* pBgmVoice = nullptr;
    IXAudio2SourceVoice_7* pVoiceMono = nullptr;

    hr = pXA->CreateSourceVoice(&pBgmVoice, &wfxStereo, 0, 2.0f, nullptr, nullptr, nullptr);
    Check(SUCCEEDED(hr) && pBgmVoice != nullptr, "Pre-hook CreateSourceVoice (2ch 48kHz BGM)");

    hr = pXA->CreateSourceVoice(&pVoiceMono, &wfxMono, 0, 2.0f, nullptr, nullptr, nullptr);
    Check(SUCCEEDED(hr) && pVoiceMono != nullptr, "Pre-hook CreateSourceVoice (1ch 48kHz Voice)");

    // 3. Inject hook DLL
    wchar_t exePath[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, exePath, _countof(exePath));
    std::wstring dllPath(exePath);
    size_t pos = dllPath.find_last_of(L"\\/");
    dllPath = (pos != std::wstring::npos ? dllPath.substr(0, pos + 1) : L"") + L"Made_in_Heaven-hook.dll";

    HMODULE hHook = LoadLibraryW(dllPath.c_str());
    Check(hHook != nullptr, "LoadLibraryW(Made_in_Heaven-hook.dll)");
    if (!hHook) return 1;

    bool hooked = false;
    for (int i = 0; i < 60; ++i) {
        if (InterlockedCompareExchange(&shm->xaudio27Hooked, 0, 0) == 1 &&
            InterlockedCompareExchange(&shm->timerHooked, 0, 0) == 1) {
            hooked = true;
            break;
        }
        Sleep(50);
    }
    Check(hooked, "xaudio27Hooked == 1 && timerHooked == 1");

    // 4. Steins;Gate exact voice chunk condition: 48000Hz / 1ch / 16-bit PCM / 32768 bytes (16384 frames)
    double phaseMono = 0.0;
    double phaseBgm = 0.0;
    std::vector<int16_t> chunkMono = MakeSineChunk(16384, 1, 48000, 440.0, phaseMono);
    std::vector<int16_t> chunkBgm = MakeSineChunk(8192, 2, 48000, 220.0, phaseBgm);

    XAUDIO2_BUFFER_7 monoBuf{};
    monoBuf.AudioBytes = static_cast<UINT32>(chunkMono.size() * sizeof(int16_t)); // 32768 bytes
    monoBuf.pAudioData = reinterpret_cast<const BYTE*>(chunkMono.data());

    XAUDIO2_BUFFER_7 bgmBuf{};
    bgmBuf.AudioBytes = static_cast<UINT32>(chunkBgm.size() * sizeof(int16_t)); // 32768 bytes
    bgmBuf.pAudioData = reinterpret_cast<const BYTE*>(chunkBgm.data());

    // 4a. 1.00x bypass check
    Check(pVoiceMono->SubmitSourceBuffer(&monoBuf) == S_OK, "1.00x mono SubmitSourceBuffer");
    Check(InterlockedCompareExchange(&shm->xa27StretchedBuffers, 0, 0) == 0,
          "1.00x bypass does NOT run SoundTouch (stretched == 0)");
    pVoiceMono->FlushSourceBuffers();

    // 4b. 1.75x SoundTouch streaming check (4 chunks, last with END_OF_STREAM)
    InterlockedExchange(&shm->speedMilli, 1750);
    InterlockedExchange(&shm->pitchPreserve, 1);
    InterlockedExchange(&shm->filterMode, MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP);
    InterlockedIncrement(&shm->configSeq);
    Sleep(40);

    bool allStreamOk = true;
    for (int i = 0; i < 4; ++i) {
        monoBuf.Flags = (i == 3) ? XAUDIO2_END_OF_STREAM_7 : 0;
        if (FAILED(pVoiceMono->SubmitSourceBuffer(&monoBuf))) {
            allStreamOk = false;
        }
    }
    Check(allStreamOk, "1.75x SoundTouch 4x 32768-byte 48kHz mono streaming chunks OK");
    Check(InterlockedCompareExchange(&shm->xa27StretchedBuffers, 0, 0) == 4,
          "SoundTouch processed exactly 4 mono chunks (stretched == 4)");

    // BGM (2ch) must NOT be stretched in MonoNonLoop mode
    Check(SUCCEEDED(pBgmVoice->SubmitSourceBuffer(&bgmBuf)), "BGM 2ch SubmitSourceBuffer OK");
    Check(InterlockedCompareExchange(&shm->xa27StretchedBuffers, 0, 0) == 4,
          "2ch BGM skipped by MonoNonLoop filter (stretched still == 4)");

    float reportedRatio = 0.0f;
    pVoiceMono->GetFrequencyRatio(&reportedRatio);
    Check(std::fabs(reportedRatio - 1.0f) < 0.001f,
          "SoundTouch mode keeps XAudio2 GetFrequencyRatio == 1.00f");

    // 4c. 2.00x GetState(SamplesPlayed) compensation test + FlushSourceBuffers continuity
    InterlockedExchange(&shm->speedMilli, 2000);
    InterlockedExchange(&shm->pitchPreserve, 1);
    InterlockedIncrement(&shm->configSeq);
    Sleep(30);

    pVoiceMono->FlushSourceBuffers();
    XAUDIO2_VOICE_STATE_7 vsBefore{};
    pVoiceMono->GetState(&vsBefore);

    monoBuf.Flags = 0;
    for (int i = 0; i < 4; ++i) {
        pVoiceMono->SubmitSourceBuffer(&monoBuf);
    }
    pVoiceMono->Start();
    Sleep(250);
    XAUDIO2_VOICE_STATE_7 vsAfter{};
    pVoiceMono->GetState(&vsAfter);
    std::printf("  [INFO] GetState 2.00x: SamplesPlayed %llu -> %llu (delta=%llu, queued=%u)\n",
                static_cast<unsigned long long>(vsBefore.SamplesPlayed),
                static_cast<unsigned long long>(vsAfter.SamplesPlayed),
                static_cast<unsigned long long>(vsAfter.SamplesPlayed - vsBefore.SamplesPlayed),
                vsAfter.BuffersQueued);
    Check(vsAfter.SamplesPlayed > vsBefore.SamplesPlayed,
          "GetState SamplesPlayed advances under 2.00x SoundTouch");

    pVoiceMono->FlushSourceBuffers();
    XAUDIO2_VOICE_STATE_7 vsFlush{};
    pVoiceMono->GetState(&vsFlush);
    Check(vsFlush.SamplesPlayed >= vsAfter.SamplesPlayed,
          "GetState SamplesPlayed stays monotonic across FlushSourceBuffers");

    // 4d. Steins;Gate exact regression: EVERY 32768B chunk carries XAUDIO2_END_OF_STREAM (0x0040)!
    {
        pVoiceMono->Stop();
        pVoiceMono->FlushSourceBuffers();
        InterlockedExchange(&shm->speedMilli, 2000);
        InterlockedExchange(&shm->pitchPreserve, 1);
        InterlockedIncrement(&shm->configSeq);
        Sleep(30);

        std::printf("  [INFO] Steins;Gate EOS-per-chunk regression (32768B x 8 @ 2.00x):\n");
        bool firstChunkOk = true;
        bool steadyChunksOk = true;
        for (int i = 0; i < 8; ++i) {
            monoBuf.Flags = XAUDIO2_END_OF_STREAM_7;
            monoBuf.AudioBytes = 32768;
            HRESULT hs = pVoiceMono->SubmitSourceBuffer(&monoBuf);
            LONG outB = InterlockedCompareExchange(&shm->xa27LastStretchOutBytes, 0, 0);
            std::printf("    chunk %d: in=32768B -> out=%ldB (hr=0x%lX)\n", i + 1, outB, static_cast<unsigned long>(hs));
            if (FAILED(hs)) {
                firstChunkOk = false;
                steadyChunksOk = false;
            } else if (i == 0) {
                if (outB < 12000 || outB > 18500) firstChunkOk = false;
            } else {
                if (outB < 14500 || outB > 18500) steadyChunksOk = false;
            }
        }
        Check(firstChunkOk, "EOS-per-chunk chunk 1 output in [12000B, 18500B] (no blowup)");
        Check(steadyChunksOk, "EOS-per-chunk chunks 2..8 steady in [14500B, 18500B] (~16384B)");

        // Play across chunk 1 boundary (~170ms at 2.00x) and check GetState resets cleanly
        pVoiceMono->Start();
        Sleep(220);
        XAUDIO2_VOICE_STATE_7 vsEos{};
        pVoiceMono->GetState(&vsEos);
        std::printf("  [INFO] EOS-per-chunk GetState after 220ms: SamplesPlayed=%llu, queued=%u\n",
                    static_cast<unsigned long long>(vsEos.SamplesPlayed), vsEos.BuffersQueued);
        Check(vsEos.SamplesPlayed <= 16384,
              "EOS-per-chunk GetState resets cleanly (does not stick at stale cumulative value)");

        // Short trailing chunk (256B with EOS) -> must flush+reset and NOT inflate to 13952B
        std::vector<int16_t> tail256(128, 0);
        XAUDIO2_BUFFER_7 tailBuf{};
        tailBuf.Flags = XAUDIO2_END_OF_STREAM_7;
        tailBuf.AudioBytes = 256;
        tailBuf.pAudioData = reinterpret_cast<const BYTE*>(tail256.data());
        Check(SUCCEEDED(pVoiceMono->SubmitSourceBuffer(&tailBuf)), "EOS trailing 256B Submit OK");
        LONG tailOutB = InterlockedCompareExchange(&shm->xa27LastStretchOutBytes, 0, 0);
        std::printf("  [INFO] EOS trailing 256B -> out=%ldB\n", tailOutB);
        Check(tailOutB > 0 && tailOutB <= 6000,
              "EOS trailing 256B output bounded <= 6000B (was 13952B)");

        // Start a brand-new dialogue line on the same voice (32768B x 2 @ 2.00x)
        bool restartOk = true;
        for (int i = 0; i < 2; ++i) {
            monoBuf.Flags = XAUDIO2_END_OF_STREAM_7;
            monoBuf.AudioBytes = 32768;
            HRESULT hs = pVoiceMono->SubmitSourceBuffer(&monoBuf);
            LONG outB = InterlockedCompareExchange(&shm->xa27LastStretchOutBytes, 0, 0);
            std::printf("    next line chunk %d: in=32768B -> out=%ldB\n", i + 1, outB);
            if (FAILED(hs) || outB < 12000 || outB > 18500) restartOk = false;
        }
        Check(restartOk, "Next dialogue line after flush+reset stays steady in [12000B, 18500B]");
        pVoiceMono->Stop();
        pVoiceMono->FlushSourceBuffers();
    }

    // 4e. 3.00x & 0.50x + FlushSourceBuffers + re-submit
    InterlockedExchange(&shm->speedMilli, 3000);
    InterlockedIncrement(&shm->configSeq);
    Sleep(30);
    monoBuf.Flags = 0;
    Check(SUCCEEDED(pVoiceMono->SubmitSourceBuffer(&monoBuf)), "3.00x SoundTouch chunk OK");

    InterlockedExchange(&shm->speedMilli, 500);
    InterlockedIncrement(&shm->configSeq);
    Sleep(30);
    Check(SUCCEEDED(pVoiceMono->SubmitSourceBuffer(&monoBuf)), "0.50x SoundTouch chunk OK");
    Check(SUCCEEDED(pVoiceMono->FlushSourceBuffers()), "FlushSourceBuffers after SoundTouch OK");
    Check(SUCCEEDED(pVoiceMono->SubmitSourceBuffer(&monoBuf)), "Re-submit after FlushSourceBuffers OK");

    // 4e. IEEE Float 32-bit & WAVE_FORMAT_EXTENSIBLE (PCM 16-bit) format tests
    {
        InterlockedExchange(&shm->speedMilli, 1500);
        InterlockedIncrement(&shm->configSeq);
        Sleep(20);

        WAVEFORMATEX wfxF32{};
        wfxF32.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        wfxF32.nChannels = 1;
        wfxF32.nSamplesPerSec = 48000;
        wfxF32.wBitsPerSample = 32;
        wfxF32.nBlockAlign = 4;
        wfxF32.nAvgBytesPerSec = 48000 * 4;
        IXAudio2SourceVoice_7* pFloatVoice = nullptr;
        HRESULT hrF = pXA->CreateSourceVoice(&pFloatVoice, &wfxF32, 0, 4.0f, nullptr, nullptr, nullptr);
        Check(SUCCEEDED(hrF) && pFloatVoice != nullptr, "CreateSourceVoice (IEEE_FLOAT 32-bit mono)");
        if (pFloatVoice) {
            std::vector<float> fSamples(8192, 0.0f);
            for (size_t i = 0; i < fSamples.size(); ++i) {
                fSamples[i] = static_cast<float>(std::sin(2.0 * PI * 440.0 * i / 48000.0) * 0.3);
            }
            XAUDIO2_BUFFER_7 fb{};
            fb.AudioBytes = static_cast<UINT32>(fSamples.size() * sizeof(float));
            fb.pAudioData = reinterpret_cast<const BYTE*>(fSamples.data());
            LONG before = InterlockedCompareExchange(&shm->xa27StretchedBuffers, 0, 0);
            Check(SUCCEEDED(pFloatVoice->SubmitSourceBuffer(&fb)), "IEEE_FLOAT 32-bit SoundTouch Submit OK");
            Check(InterlockedCompareExchange(&shm->xa27StretchedBuffers, 0, 0) == before + 1,
                  "IEEE_FLOAT 32-bit actually processed by SoundTouch");
            pFloatVoice->DestroyVoice();
        }

        // WAVE_FORMAT_EXTENSIBLE (SubFormat = KSDATAFORMAT_SUBTYPE_PCM, 16-bit)
        WAVEFORMATEXTENSIBLE wfxe{};
        wfxe.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        wfxe.Format.nChannels = 1;
        wfxe.Format.nSamplesPerSec = 48000;
        wfxe.Format.wBitsPerSample = 16;
        wfxe.Format.nBlockAlign = 2;
        wfxe.Format.nAvgBytesPerSec = 96000;
        wfxe.Format.cbSize = 22;
        wfxe.Samples.wValidBitsPerSample = 16;
        wfxe.dwChannelMask = 4; // SPEAKER_FRONT_CENTER
        wfxe.SubFormat = { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
        IXAudio2SourceVoice_7* pExtVoice = nullptr;
        HRESULT hrE = pXA->CreateSourceVoice(&pExtVoice, &wfxe.Format, 0, 4.0f, nullptr, nullptr, nullptr);
        Check(SUCCEEDED(hrE) && pExtVoice != nullptr, "CreateSourceVoice (WAVE_FORMAT_EXTENSIBLE PCM16)");
        if (pExtVoice) {
            LONG before = InterlockedCompareExchange(&shm->xa27StretchedBuffers, 0, 0);
            Check(SUCCEEDED(pExtVoice->SubmitSourceBuffer(&monoBuf)), "EXTENSIBLE PCM16 SoundTouch Submit OK");
            Check(InterlockedCompareExchange(&shm->xa27StretchedBuffers, 0, 0) == before + 1,
                  "EXTENSIBLE PCM16 actually processed by SoundTouch");
            pExtVoice->DestroyVoice();
        }
    }

    // 5. Legacy mode (pitchPreserve=0) 2.0x clamp + post-hook NOPITCH clearing check
    InterlockedExchange(&shm->pitchPreserve, 0);
    InterlockedExchange(&shm->speedMilli, 2500);
    InterlockedIncrement(&shm->configSeq);
    Sleep(140);
    Check(InterlockedCompareExchange(&shm->xa27ClampedTo2xCount, 0, 0) == 1,
          "Legacy mode clamps pre-existing voice to 2.00x safely");

    IXAudio2SourceVoice_7* pNewVoice = nullptr;
    hr = pXA->CreateSourceVoice(&pNewVoice, &wfxMono, XAUDIO2_VOICE_NOPITCH_7, 2.0f,
                                nullptr, nullptr, nullptr);
    Check(SUCCEEDED(hr) && pNewVoice != nullptr, "Post-hook CreateSourceVoice (NOPITCH & max=2.0)");
    if (pNewVoice) {
        XAUDIO2_VOICE_DETAILS_7 det{};
        pNewVoice->GetVoiceDetails(&det);
        Check((det.CreationFlags & XAUDIO2_VOICE_NOPITCH_7) == 0,
              "Post-hook voice has NOPITCH flag cleared");
        Check(SUCCEEDED(pNewVoice->SetFrequencyRatio(3.0f)),
              "Post-hook voice accepts 3.00x in legacy mode");
        Sleep(80);
        Check(InterlockedCompareExchange(&shm->xa27ClampedTo2xCount, 0, 0) == 1,
              "Post-hook voice NOT falsely clamped to 2.00x");
        pNewVoice->DestroyVoice();
    }

    // 6. Timer hook verification
    LARGE_INTEGER freq{}, q0{}, q1{};
    QueryPerformanceFrequency(&freq);

    // 6a. gameSpeedEnabled = 0 (normal ~100ms)
    InterlockedExchange(&shm->gameSpeedEnabled, 0);
    InterlockedExchange(&shm->speedMilli, 2000);
    InterlockedIncrement(&shm->configSeq);
    QueryPerformanceCounter(&q0);
    ULONGLONG g0 = GetTickCount64();
    DWORD t0 = timeGetTime();
    Sleep(100);
    QueryPerformanceCounter(&q1);
    ULONGLONG g1 = GetTickCount64();
    DWORD t1 = timeGetTime();

    double qpcOffMs = ElapsedMsQpc(freq, q0, q1);
    double gtcOffMs = static_cast<double>(g1 - g0);
    double tgtOffMs = static_cast<double>(t1 - t0);
    std::printf("  [INFO] Timer OFF (100ms sleep): QPC=%.1fms, GTC64=%.1fms, TGT=%.1fms\n",
                qpcOffMs, gtcOffMs, tgtOffMs);
    Check(qpcOffMs >= 60.0 && qpcOffMs <= 180.0, "Timer OFF: QPC elapsed ~100ms");
    Check(gtcOffMs >= 60.0 && gtcOffMs <= 180.0, "Timer OFF: GTC64 elapsed ~100ms");
    Check(tgtOffMs >= 60.0 && tgtOffMs <= 180.0, "Timer OFF: timeGetTime elapsed ~100ms");

    // 6b. gameSpeedEnabled = 1, speed = 2.00x (~200ms)
    InterlockedExchange(&shm->gameSpeedEnabled, 1);
    InterlockedExchange(&shm->speedMilli, 2000);
    InterlockedIncrement(&shm->configSeq);
    QueryPerformanceCounter(&q0);
    g0 = GetTickCount64();
    t0 = timeGetTime();
    Sleep(100);
    QueryPerformanceCounter(&q1);
    g1 = GetTickCount64();
    t1 = timeGetTime();

    double qpcOnMs = ElapsedMsQpc(freq, q0, q1);
    double gtcOnMs = static_cast<double>(g1 - g0);
    double tgtOnMs = static_cast<double>(t1 - t0);
    std::printf("  [INFO] Timer ON 2.00x (100ms sleep): QPC=%.1fms, GTC64=%.1fms, TGT=%.1fms\n",
                qpcOnMs, gtcOnMs, tgtOnMs);
    Check(qpcOnMs >= 150.0 && qpcOnMs <= 340.0, "Timer ON 2.00x: QPC elapsed ~200ms");
    Check(gtcOnMs >= 150.0 && gtcOnMs <= 340.0, "Timer ON 2.00x: GTC64 elapsed ~200ms");
    Check(tgtOnMs >= 150.0 && tgtOnMs <= 340.0, "Timer ON 2.00x: timeGetTime elapsed ~200ms");

    // 6c. Strict monotonicity across rapid speed changes (500 iterations)
    const LONG speeds[] = { 2000, 500, 3000, 1000 };
    LARGE_INTEGER prevQ{};
    QueryPerformanceCounter(&prevQ);
    DWORD prevG32 = GetTickCount();
    ULONGLONG prevG64 = GetTickCount64();
    DWORD prevT = timeGetTime();

    bool monoQpc = true, monoG32 = true, monoG64 = true, monoT = true;
    for (int i = 0; i < 500; ++i) {
        if ((i % 100) == 0) {
            int step = i / 100;
            if (step < 4) {
                InterlockedExchange(&shm->gameSpeedEnabled, 1);
                InterlockedExchange(&shm->speedMilli, speeds[step]);
            } else {
                InterlockedExchange(&shm->gameSpeedEnabled, 0);
            }
        }
        LARGE_INTEGER curQ{};
        QueryPerformanceCounter(&curQ);
        DWORD curG32 = GetTickCount();
        ULONGLONG curG64 = GetTickCount64();
        DWORD curT = timeGetTime();

        if (curQ.QuadPart < prevQ.QuadPart) monoQpc = false;
        if (static_cast<int32_t>(curG32 - prevG32) < 0) monoG32 = false;
        if (curG64 < prevG64) monoG64 = false;
        if (static_cast<int32_t>(curT - prevT) < 0) monoT = false;

        prevQ = curQ;
        prevG32 = curG32;
        prevG64 = curG64;
        prevT = curT;
        if ((i % 50) == 0) Sleep(1);
    }
    Check(monoQpc && monoG32 && monoG64 && monoT,
          "All 4 timers remain strictly monotonic across 2.0x->0.5x->3.0x->1.0x->OFF");

    // 6d. v0.7: Independent game speed (voice=1.50x, game=3.00x) vs linked (1.50x)
    InterlockedExchange(&shm->enabled, 1);
    InterlockedExchange(&shm->speedMilli, 1500);
    InterlockedExchange(&shm->gameSpeedEnabled, 1);
    InterlockedExchange(&shm->gameSpeedLinked, 0);
    InterlockedExchange(&shm->gameSpeedMilli, 3000);
    InterlockedIncrement(&shm->configSeq);

    QueryPerformanceCounter(&q0);
    t0 = timeGetTime();
    Sleep(80);
    QueryPerformanceCounter(&q1);
    t1 = timeGetTime();
    double qpcIndepMs = ElapsedMsQpc(freq, q0, q1);
    double tgtIndepMs = static_cast<double>(t1 - t0);
    std::printf("  [INFO] Independent game=3.00x (voice=1.50x, 80ms sleep): QPC=%.1fms, TGT=%.1fms\n",
                qpcIndepMs, tgtIndepMs);
    Check(qpcIndepMs >= 180.0 && qpcIndepMs <= 380.0, "Independent game=3.00x: QPC elapsed ~240ms");
    Check(tgtIndepMs >= 180.0 && tgtIndepMs <= 380.0, "Independent game=3.00x: timeGetTime elapsed ~240ms");

    InterlockedExchange(&shm->gameSpeedLinked, 1);
    InterlockedIncrement(&shm->configSeq);
    QueryPerformanceCounter(&q0);
    Sleep(80);
    QueryPerformanceCounter(&q1);
    double qpcLinkedMs = ElapsedMsQpc(freq, q0, q1);
    std::printf("  [INFO] Linked game=voice=1.50x (80ms sleep): QPC=%.1fms\n", qpcLinkedMs);
    Check(qpcLinkedMs >= 85.0 && qpcLinkedMs <= 190.0, "Linked game=1.50x: QPC elapsed ~120ms");

    // 6e. v0.7: Verify Sleep is UNHOOKED (Sleep(120) @ game=2.00x -> virtual QPC ~240ms, real ~120ms)
    InterlockedExchange(&shm->gameSpeedLinked, 0);
    InterlockedExchange(&shm->gameSpeedMilli, 2000);
    InterlockedIncrement(&shm->configSeq);
    QueryPerformanceCounter(&q0);
    Sleep(120);
    QueryPerformanceCounter(&q1);
    double sleepUnhookedQpcMs = ElapsedMsQpc(freq, q0, q1);
    std::printf("  [INFO] Sleep(120) @ game=2.00x (Sleep unhooked): virtual QPC=%.1fms\n", sleepUnhookedQpcMs);
    Check(sleepUnhookedQpcMs >= 180.0 && sleepUnhookedQpcMs <= 340.0,
          "Sleep is UNHOOKED: Sleep(120) waits full ~120ms real (~240ms virt)");

    // 6f. v0.7: 1-second API/s rate counters
    InterlockedExchange(&shm->gameSpeedEnabled, 0);
    FILETIME ft{};
    for (int i = 0; i < 20; ++i) {
        QueryPerformanceCounter(&q0);
        (void)timeGetTime();
        GetSystemTimeAsFileTime(&ft);
        Sleep(55);
    }
    Sleep(100);
    LONG rQpc = InterlockedCompareExchange(&shm->rateQpcPerSec, 0, 0);
    LONG rTgt = InterlockedCompareExchange(&shm->rateTgtPerSec, 0, 0);
    LONG rFt = InterlockedCompareExchange(&shm->rateFileTimePerSec, 0, 0);
    std::printf("  [INFO] API/s: QPC=%ld, TGT=%ld, FT=%ld\n", rQpc, rTgt, rFt);
    Check(rQpc > 0 && rTgt > 0 && rFt > 0,
          "1-second API/s rate stats populated (QPC/TGT/FT > 0)");

    // 6g. v1.0.1: Dynamic video/media DLL (mfplat.dll) instant exclusion via LdrRegisterDllNotification
    {
        InterlockedExchange(&shm->enabled, 1);
        InterlockedExchange(&shm->gameSpeedEnabled, 1);
        InterlockedExchange(&shm->gameSpeedLinked, 0);
        InterlockedExchange(&shm->gameSpeedMilli, 2000);
        InterlockedIncrement(&shm->configSeq);

        LONG mediaBefore = InterlockedCompareExchange(&shm->timerExcludedMediaCount, 0, 0);
        HMODULE hMfPlat = LoadLibraryW(L"mfplat.dll");
        Check(hMfPlat != nullptr, "LoadLibraryW(mfplat.dll) for media exclusion test");
        if (hMfPlat) {
            // Check immediately (<= 50ms) — verifies LdrRegisterDllNotification (no 500ms polling wait)
            Sleep(20);
            LONG mediaAfter = InterlockedCompareExchange(&shm->timerExcludedMediaCount, 0, 0);
            std::printf("  [INFO] timerExcludedMediaCount: %ld -> %ld\n", mediaBefore, mediaAfter);
            Check(mediaAfter >= 1,
                  "mfplat.dll excluded immediately upon load (LdrRegisterDllNotification)");

            using PFN_MFGetSystemTime = LONGLONG(WINAPI*)();
            auto fnMfTime = reinterpret_cast<PFN_MFGetSystemTime>(GetProcAddress(hMfPlat, "MFGetSystemTime"));
            if (fnMfTime) {
                LONGLONG mf0 = fnMfTime();
                QueryPerformanceCounter(&q0);
                Sleep(100);
                LONGLONG mf1 = fnMfTime();
                QueryPerformanceCounter(&q1);

                double mfMs = static_cast<double>(mf1 - mf0) / 10000.0;
                double qpc2xMs = ElapsedMsQpc(freq, q0, q1);
                std::printf("  [INFO] MediaClock @ game=2.00x (100ms sleep): MFGetSystemTime=%.1fms, QPC=%.1fms\n",
                            mfMs, qpc2xMs);
                Check(mfMs >= 65.0 && mfMs <= 155.0,
                      "MFGetSystemTime stays at 1.00x real time while game=2.00x");
                Check(qpc2xMs >= 160.0 && qpc2xMs <= 340.0,
                      "Game QPC still scales at 2.00x while media clock is excluded");
            }
            FreeLibrary(hMfPlat);
        }
    }

    // 7. Cleanup
    pBgmVoice->DestroyVoice();
    pVoiceMono->DestroyVoice();
    pMaster->DestroyVoice();
    pXA->Release();

    Sleep(40);
    DumpLogs(shm);

    FreeLibrary(hHook);
    UnmapViewOfFile(shm);
    CloseHandle(hShm);
    CoUninitialize();

    std::printf("=== Result: %s (failures=%d) ===\n", g_failures == 0 ? "ALL PASS" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
