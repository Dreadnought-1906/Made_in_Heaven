#include "AudioHook.h"
#include "D3D9Hook.h"
#include "InputHook.h"
#include "TimeStretcher.h"
#include "TimerHook.h"
#include "XAudio2_7_Def.h"
#include "../shared/SharedConfig.h"
#include "MinHook.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace {

constexpr float MIN_EFFECTIVE_RATIO = 0.05f;
constexpr float TARGET_MAX_FREQ_RATIO = 4.0f;
constexpr float DEFAULT_FALLBACK_MAX_RATIO = 2.0f;
constexpr DWORD MONITOR_INTERVAL_MS = 15;
constexpr UINT32 XAUDIO2_END_OF_STREAM_7 = 0x0040u;

// KSDATAFORMAT_SUBTYPE_PCM = {00000001-0000-0010-8000-00aa00389b71}
const GUID SUBTYPE_PCM_GUID = {
    0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 }
};
// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT = {00000003-0000-0010-8000-00aa00389b71}
const GUID SUBTYPE_IEEE_FLOAT_GUID = {
    0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 }
};

// Minimal DirectSound ABI definitions (to avoid linking dsound.lib / loading dsound.dll)
struct IDirectSound8_Min;
struct IDirectSoundBuffer_Min;

using PFN_DirectSoundCreate = HRESULT(WINAPI*)(LPCGUID, void**, LPUNKNOWN);
using PFN_DirectSoundCreate8 = HRESULT(WINAPI*)(LPCGUID, IDirectSound8_Min**, LPUNKNOWN);
using PFN_DS_CreateSoundBuffer = HRESULT(STDMETHODCALLTYPE*)(IDirectSound8_Min*, const void*, IDirectSoundBuffer_Min**, LPUNKNOWN);
using PFN_DSB_Play = HRESULT(STDMETHODCALLTYPE*)(IDirectSoundBuffer_Min*, DWORD, DWORD, DWORD);

// XAudio 2.7 function pointer types (x86 __stdcall / STDMETHODCALLTYPE)
using PFN_CoCreateInstance = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);

using PFN_XA27_CreateSourceVoice = HRESULT(STDMETHODCALLTYPE*)(
    IXAudio2_7*,
    IXAudio2SourceVoice_7**,
    const WAVEFORMATEX*,
    UINT32,
    float,
    IXAudio2VoiceCallback_7*,
    const XAUDIO2_VOICE_SENDS_7*,
    const XAUDIO2_EFFECT_CHAIN_7*);

using PFN_XA27_DestroyVoice = void(STDMETHODCALLTYPE*)(IXAudio2Voice_7*);
using PFN_XA27_Start = HRESULT(STDMETHODCALLTYPE*)(IXAudio2SourceVoice_7*, UINT32, UINT32);
using PFN_XA27_Stop = HRESULT(STDMETHODCALLTYPE*)(IXAudio2SourceVoice_7*, UINT32, UINT32);
using PFN_XA27_SubmitSourceBuffer = HRESULT(STDMETHODCALLTYPE*)(
    IXAudio2SourceVoice_7*,
    const XAUDIO2_BUFFER_7*,
    const XAUDIO2_BUFFER_WMA_7*);
using PFN_XA27_FlushSourceBuffers = HRESULT(STDMETHODCALLTYPE*)(IXAudio2SourceVoice_7*);
using PFN_XA27_Discontinuity = HRESULT(STDMETHODCALLTYPE*)(IXAudio2SourceVoice_7*);
using PFN_XA27_GetState = void(STDMETHODCALLTYPE*)(IXAudio2SourceVoice_7*, XAUDIO2_VOICE_STATE_7*);
using PFN_XA27_SetFrequencyRatio = HRESULT(STDMETHODCALLTYPE*)(IXAudio2SourceVoice_7*, float, UINT32);
using PFN_XA27_GetFrequencyRatio = void(STDMETHODCALLTYPE*)(IXAudio2SourceVoice_7*, float*);

struct SampleMapSegment {
    UINT64 outStart = 0;
    UINT64 outEnd = 0;
    UINT64 inStart = 0;
    UINT64 inEnd = 0;
    bool resetsAfter = false; // true when buffer carried XAUDIO2_END_OF_STREAM
};

struct VoiceEntry {
    std::mutex mtx;

    UINT32 creationFlags = 0;
    UINT32 channels = 0;
    UINT32 sampleRate = 0;
    WORD rawFormatTag = WAVE_FORMAT_PCM;
    WORD formatTag = WAVE_FORMAT_PCM;
    WORD bitsPerSample = 16;
    WORD blockAlign = 0;
    WORD cbSize = 0;

    float gameRequestedRatio = 1.0f;
    float knownMaxRatio = TARGET_MAX_FREQ_RATIO;
    float lastAppliedRatio = 1.0f;

    bool isLooping = false;
    bool isPlaying = false;
    bool hasSubmitted = false;
    bool appliedModified = false;
    bool noPitchWarned = false;
    bool unsupportedWarned = false;
    bool clamp2xWarned = false;
    bool pendingMaxCheck = false;
    bool createdByHook = false;
    bool wasStretching = false;
    float pendingExpectedRatio = 1.0f;
    ULONGLONG pendingCheckTick = 0;
    bool loggedCreated = false;
    bool loggedLoop = false;
    UINT32 submitCount = 0;
    UINT32 stretchLogCount = 0;
    UINT32 lastBufferBytes = 0;
    UINT32 typicalChunkBytes = 0;

    // SamplesPlayed mapping (outSamples -> original inSamples)
    bool sampleMapInitialized = false;
    bool prevSegmentReset = false;
    UINT64 prevRawSamples = 0;
    UINT64 mappedOutCursor = 0;
    UINT64 mappedInCursor = 0;
    UINT64 lastCompletedOut = 0;
    UINT64 lastCompletedIn = 0;
    UINT64 lastReportedSamples = 0;
    std::deque<SampleMapSegment> sampleMap;

    std::unique_ptr<VoiceTimeStretcher> stretcher;
    std::deque<std::unique_ptr<std::vector<BYTE>>> ownedBuffers;
};

// Globals
HMODULE g_selfModule = nullptr;
HANDLE g_workerThread = nullptr;
HANDLE g_stopEvent = nullptr;

HANDLE g_shmHandle = nullptr;
MadeInHeavenShared* g_shm = nullptr;

LONGLONG g_qpcFreq = 0;

std::atomic<bool> g_running{ false };
std::atomic<bool> g_minHookInitialized{ false };
std::atomic<bool> g_coCreateHooked{ false };
std::atomic<bool> g_xa27Hooked{ false };
std::atomic<bool> g_xa27Installing{ false };
std::atomic<bool> g_dsoundCreateHooked{ false };
std::atomic<bool> g_dsoundMethodsHooked{ false };
std::atomic<bool> g_dsoundInstalling{ false };
std::atomic<bool> g_xa27InstallRequested{ false };

// Only held briefly for map lookup/insert/erase — NEVER during SoundTouch processing
std::mutex g_voicesMutex;
std::unordered_map<IXAudio2SourceVoice_7*, std::shared_ptr<VoiceEntry>> g_voices;

// Original function pointers
PFN_CoCreateInstance g_origCoCreateInstance = nullptr;

PFN_XA27_CreateSourceVoice g_origCreateSourceVoice = nullptr;
PFN_XA27_DestroyVoice g_origDestroyVoice = nullptr;
PFN_XA27_Start g_origStart = nullptr;
PFN_XA27_Stop g_origStop = nullptr;
PFN_XA27_SubmitSourceBuffer g_origSubmitSourceBuffer = nullptr;
PFN_XA27_FlushSourceBuffers g_origFlushSourceBuffers = nullptr;
PFN_XA27_Discontinuity g_origDiscontinuity = nullptr;
PFN_XA27_GetState g_origGetState = nullptr;
PFN_XA27_SetFrequencyRatio g_origSetFrequencyRatio = nullptr;
PFN_XA27_GetFrequencyRatio g_origGetFrequencyRatio = nullptr;

PFN_DirectSoundCreate g_origDirectSoundCreate = nullptr;
PFN_DirectSoundCreate8 g_origDirectSoundCreate8 = nullptr;
PFN_DS_CreateSoundBuffer g_origDSCreateSoundBuffer = nullptr;
PFN_DSB_Play g_origDSBPlay = nullptr;

template <typename T>
void** GetVTable(T* obj) {
    return *reinterpret_cast<void***>(obj);
}

double QpcTicksToMs(LONGLONG delta) {
    if (g_qpcFreq <= 0 || delta <= 0) return 0.0;
    return (static_cast<double>(delta) * 1000.0) / static_cast<double>(g_qpcFreq);
}

void GetRawVoiceState(IXAudio2SourceVoice_7* voice, XAUDIO2_VOICE_STATE_7* outState) {
    if (!voice || !outState) return;
    if (g_origGetState) {
        g_origGetState(voice, outState);
    } else {
        voice->GetState(outState);
    }
}

void ExtractWaveFormatInfo(const WAVEFORMATEX* wfx,
                           WORD& outRawTag,
                           WORD& outNormTag,
                           WORD& outBits,
                           WORD& outAlign,
                           WORD& outCbSize,
                           UINT32& outChannels,
                           UINT32& outSampleRate) {
    if (!wfx) return;
    outChannels = wfx->nChannels;
    outSampleRate = wfx->nSamplesPerSec;
    outBits = wfx->wBitsPerSample;
    outAlign = wfx->nBlockAlign;
    outCbSize = wfx->cbSize;
    outRawTag = wfx->wFormatTag;
    outNormTag = wfx->wFormatTag;

    if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wfx->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wfx);
        if (IsEqualGUID(ext->SubFormat, SUBTYPE_PCM_GUID)) {
            outNormTag = WAVE_FORMAT_PCM;
        } else if (IsEqualGUID(ext->SubFormat, SUBTYPE_IEEE_FLOAT_GUID)) {
            outNormTag = WAVE_FORMAT_IEEE_FLOAT;
        }
    }
}

bool IsPitchPreserveEnabled() {
    if (!g_shm) return true;
    return InterlockedCompareExchange(&g_shm->pitchPreserve, 0, 0) != 0;
}

bool CreateOrEnableHook(void* target, void* detour, void** original, const char* name) {
    if (!target || !detour) return false;
    MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st != MH_OK && st != MH_ERROR_ALREADY_CREATED) {
        SharedLogAppend(g_shm, "MH_CreateHook(%s) failed: %d", name, static_cast<int>(st));
        return false;
    }
    st = MH_EnableHook(target);
    if (st != MH_OK && st != MH_ERROR_ENABLED) {
        SharedLogAppend(g_shm, "MH_EnableHook(%s) failed: %d", name, static_cast<int>(st));
        return false;
    }
    return true;
}

float ComputeTargetSpeedForVoice(const VoiceEntry& state) {
    if (!g_shm) return 1.0f;
    if (InterlockedCompareExchange(&g_shm->enabled, 0, 0) == 0) {
        return 1.0f;
    }
    LONG filterMode = InterlockedCompareExchange(&g_shm->filterMode, 0, 0);
    if (filterMode == MADE_IN_HEAVEN_FILTER_EXCLUDE_LOOP && state.isLooping) {
        return 1.0f;
    }
    if (filterMode == MADE_IN_HEAVEN_FILTER_MONO_NON_LOOP && (state.isLooping || state.channels != 1)) {
        return 1.0f;
    }
    LONG milli = InterlockedCompareExchange(&g_shm->speedMilli, 0, 0);
    milli = ClampSpeedMilli(milli);
    return static_cast<float>(milli) / 1000.0f;
}

std::shared_ptr<VoiceEntry> FindVoiceEntry(IXAudio2SourceVoice_7* voice) {
    if (!voice) return nullptr;
    std::lock_guard<std::mutex> lock(g_voicesMutex);
    auto it = g_voices.find(voice);
    return (it != g_voices.end()) ? it->second : nullptr;
}

std::shared_ptr<VoiceEntry> GetOrCreateVoiceEntry(IXAudio2SourceVoice_7* voice) {
    if (!voice) return nullptr;
    {
        std::lock_guard<std::mutex> lock(g_voicesMutex);
        auto it = g_voices.find(voice);
        if (it != g_voices.end()) {
            return it->second;
        }
    }

    // Query details outside global map lock
    auto entry = std::make_shared<VoiceEntry>();
    XAUDIO2_VOICE_DETAILS_7 details{};
    voice->GetVoiceDetails(&details);
    entry->creationFlags = details.CreationFlags;
    entry->channels = details.InputChannels;
    entry->sampleRate = details.InputSampleRate;
    // Default assumption for voices created prior to mid-session attach
    entry->rawFormatTag = WAVE_FORMAT_PCM;
    entry->formatTag = WAVE_FORMAT_PCM;
    entry->bitsPerSample = 16;
    entry->blockAlign = static_cast<WORD>(entry->channels * 2);

    if (g_origGetFrequencyRatio) {
        float current = 1.0f;
        g_origGetFrequencyRatio(voice, &current);
        if (current > 0.0f && std::isfinite(current)) {
            entry->gameRequestedRatio = current;
            entry->lastAppliedRatio = current;
        }
    }

    bool insertedNow = false;
    std::shared_ptr<VoiceEntry> result;
    {
        std::lock_guard<std::mutex> lock(g_voicesMutex);
        auto res = g_voices.emplace(voice, entry);
        result = res.first->second;
        insertedNow = res.second;
    }

    if (insertedNow) {
        SharedLogAppend(g_shm, "XA27 tracked existing voice %p (ch=%u, %uHz, flags=0x%X, est=PCM16)",
                        voice, result->channels, result->sampleRate, result->creationFlags);
    }
    return result;
}

UINT64 MapOutSamplesToInLocked(VoiceEntry& st, UINT64 rawOut) {
    if (!st.sampleMapInitialized) {
        return rawOut;
    }

    // XAudio 2.7 resets SamplesPlayed to 0 after each buffer flagged with XAUDIO2_END_OF_STREAM.
    bool resetDetected = (rawOut < st.prevRawSamples);
    st.prevRawSamples = rawOut;

    if (resetDetected) {
        if (!st.sampleMap.empty() && st.sampleMap.front().resetsAfter) {
            st.sampleMap.pop_front();
        }
        st.lastCompletedOut = 0;
        st.lastCompletedIn = 0;
        st.lastReportedSamples = 0;
    }

    // Collapse completed non-reset segments from the front so deque stays small (O(1) memory)
    while (!st.sampleMap.empty() && !st.sampleMap.front().resetsAfter &&
           rawOut >= st.sampleMap.front().outEnd) {
        const SampleMapSegment& seg = st.sampleMap.front();
        st.lastCompletedOut = seg.outEnd;
        st.lastCompletedIn = seg.inEnd;
        st.sampleMap.pop_front();
    }

    UINT64 mapped = rawOut;
    if (!st.sampleMap.empty()) {
        const SampleMapSegment& seg = st.sampleMap.front();
        if (rawOut <= seg.outStart) {
            mapped = seg.inStart;
        } else if (rawOut >= seg.outEnd) {
            mapped = seg.inEnd;
        } else {
            UINT64 outLen = seg.outEnd - seg.outStart;
            UINT64 inLen = seg.inEnd - seg.inStart;
            if (outLen == 0) {
                mapped = seg.inEnd;
            } else {
                double frac = static_cast<double>(rawOut - seg.outStart) / static_cast<double>(outLen);
                mapped = seg.inStart + static_cast<UINT64>(frac * static_cast<double>(inLen));
            }
        }
        if (seg.resetsAfter) {
            // Do not clamp to stale values from previous reset-delimited buffers
            st.lastReportedSamples = mapped;
            return mapped;
        }
    } else if (rawOut >= st.mappedOutCursor) {
        mapped = st.mappedInCursor + (rawOut - st.mappedOutCursor);
    } else if (rawOut >= st.lastCompletedOut) {
        mapped = st.lastCompletedIn + (rawOut - st.lastCompletedOut);
    }

    // Enforce monotonicity within a continuous non-reset stream
    if (mapped < st.lastReportedSamples) {
        mapped = st.lastReportedSamples;
    }
    st.lastReportedSamples = mapped;
    return mapped;
}

void ReclaimCompletedBuffersLocked(IXAudio2SourceVoice_7* voice, VoiceEntry& st, UINT32 buffersQueued) {
    (void)voice;
    if (st.ownedBuffers.empty()) return;
    // Keep +4 safety margin beyond XAudio2's queued buffer count so audio thread never reads freed memory
    const size_t keepCount = static_cast<size_t>(buffersQueued) + 4;
    while (st.ownedBuffers.size() > keepCount) {
        st.ownedBuffers.pop_front();
    }
}

void ApplyEffectiveRatioLocked(IXAudio2SourceVoice_7* voice, VoiceEntry& state) {
    if (!voice || !g_origSetFrequencyRatio) return;

    float baseRatio = state.gameRequestedRatio;
    if (baseRatio <= 0.0f || !std::isfinite(baseRatio)) {
        baseRatio = 1.0f;
    }

    float speed = ComputeTargetSpeedForVoice(state);
    bool shouldModify = (std::fabs(speed - 1.0f) > 0.001f);
    bool pitchPreserve = IsPitchPreserveEnabled();

    if (pitchPreserve) {
        state.pendingMaxCheck = false;
        HRESULT hr = g_origSetFrequencyRatio(voice, baseRatio, XAUDIO2_COMMIT_NOW_7);
        if (SUCCEEDED(hr)) {
            state.lastAppliedRatio = baseRatio;
        }
        bool supported = VoiceTimeStretcher::IsSupportedFormat(
            state.formatTag, state.bitsPerSample, state.channels, state.sampleRate);
        state.appliedModified = (shouldModify && supported && !state.isLooping);
        return;
    }

    // Legacy Stage 1 mode (frequency ratio scaling — changes pitch)
    float effective = baseRatio * speed;
    if (effective < MIN_EFFECTIVE_RATIO) effective = MIN_EFFECTIVE_RATIO;
    if (effective > state.knownMaxRatio) effective = state.knownMaxRatio;

    if (shouldModify && (state.creationFlags & XAUDIO2_VOICE_NOPITCH_7)) {
        if (!state.noPitchWarned) {
            state.noPitchWarned = true;
            SharedLogAppend(g_shm, "XA27 warn: voice %p has NOPITCH flag (ch=%u, %uHz)",
                            voice, state.channels, state.sampleRate);
        }
        state.appliedModified = false;
        return;
    }

    HRESULT hr = g_origSetFrequencyRatio(voice, effective, XAUDIO2_COMMIT_NOW_7);
    if (FAILED(hr) && effective > DEFAULT_FALLBACK_MAX_RATIO) {
        state.knownMaxRatio = DEFAULT_FALLBACK_MAX_RATIO;
        state.pendingMaxCheck = false;
        effective = DEFAULT_FALLBACK_MAX_RATIO;
        hr = g_origSetFrequencyRatio(voice, effective, XAUDIO2_COMMIT_NOW_7);
        if (!state.clamp2xWarned) {
            state.clamp2xWarned = true;
            if (g_shm) {
                InterlockedIncrement(&g_shm->xa27ClampedTo2xCount);
            }
            SharedLogAppend(g_shm, "XA27 info: voice %p clamped to 2.00x (existing MaxFreqRatio)", voice);
        }
    } else if (SUCCEEDED(hr) && effective > DEFAULT_FALLBACK_MAX_RATIO + 0.10f &&
               !state.createdByHook && !state.clamp2xWarned) {
        state.pendingMaxCheck = true;
        state.pendingExpectedRatio = effective;
        state.pendingCheckTick = GetOriginalTickCount64();
    } else if (effective <= DEFAULT_FALLBACK_MAX_RATIO + 0.05f) {
        state.pendingMaxCheck = false;
    }

    if (SUCCEEDED(hr)) {
        state.lastAppliedRatio = effective;
        state.appliedModified = shouldModify;
    } else if (!state.noPitchWarned) {
        state.noPitchWarned = true;
        SharedLogAppend(g_shm, "XA27 SetFrequencyRatio(%p, %.2f) failed: 0x%08lX",
                        voice, effective, static_cast<unsigned long>(hr));
        state.appliedModified = false;
    }
}

void UpdateVoiceCountersSnapshot() {
    if (!g_shm) return;
    std::vector<std::shared_ptr<VoiceEntry>> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_voicesMutex);
        snapshot.reserve(g_voices.size());
        for (const auto& kv : g_voices) {
            snapshot.push_back(kv.second);
        }
    }

    LONG active = 0;
    LONG modified = 0;
    for (const auto& entry : snapshot) {
        std::lock_guard<std::mutex> vlock(entry->mtx);
        if (entry->isPlaying || entry->hasSubmitted) {
            ++active;
        }
        if (entry->appliedModified) {
            ++modified;
        }
    }
    InterlockedExchange(&g_shm->xa27ActiveVoiceCount, active);
    InterlockedExchange(&g_shm->xa27ModifiedVoiceCount, modified);
}

// ---------- XAudio 2.7 Hooks ----------

HRESULT STDMETHODCALLTYPE Hook_CreateSourceVoice(
    IXAudio2_7* self,
    IXAudio2SourceVoice_7** ppSourceVoice,
    const WAVEFORMATEX* pSourceFormat,
    UINT32 Flags,
    float MaxFrequencyRatio,
    IXAudio2VoiceCallback_7* pCallback,
    const XAUDIO2_VOICE_SENDS_7* pSendList,
    const XAUDIO2_EFFECT_CHAIN_7* pEffectChain) {

    if (g_xa27Installing.load()) {
        return g_origCreateSourceVoice(self, ppSourceVoice, pSourceFormat, Flags,
                                       MaxFrequencyRatio, pCallback, pSendList, pEffectChain);
    }

    float origMaxRatio = MaxFrequencyRatio;
    if (Flags & XAUDIO2_VOICE_NOPITCH_7) {
        Flags &= ~XAUDIO2_VOICE_NOPITCH_7;
    }
    if (MaxFrequencyRatio < TARGET_MAX_FREQ_RATIO) {
        MaxFrequencyRatio = TARGET_MAX_FREQ_RATIO;
    }
    if (MaxFrequencyRatio > XAUDIO2_MAX_FREQ_RATIO_7) {
        MaxFrequencyRatio = XAUDIO2_MAX_FREQ_RATIO_7;
    }

    HRESULT hr = g_origCreateSourceVoice(self, ppSourceVoice, pSourceFormat, Flags,
                                         MaxFrequencyRatio, pCallback, pSendList, pEffectChain);

    if (SUCCEEDED(hr) && ppSourceVoice && *ppSourceVoice) {
        if (g_shm) {
            InterlockedIncrement(&g_shm->xa27CreateVoiceCount);
        }
        IXAudio2SourceVoice_7* voice = *ppSourceVoice;
        auto entry = std::make_shared<VoiceEntry>();
        entry->creationFlags = Flags;
        entry->knownMaxRatio = MaxFrequencyRatio;
        entry->createdByHook = true;
        entry->loggedCreated = true;
        if (pSourceFormat) {
            ExtractWaveFormatInfo(pSourceFormat,
                                  entry->rawFormatTag,
                                  entry->formatTag,
                                  entry->bitsPerSample,
                                  entry->blockAlign,
                                  entry->cbSize,
                                  entry->channels,
                                  entry->sampleRate);
        }
        {
            std::lock_guard<std::mutex> lock(g_voicesMutex);
            g_voices[voice] = entry;
        }
        {
            std::lock_guard<std::mutex> vlock(entry->mtx);
            ApplyEffectiveRatioLocked(voice, *entry);
        }
        UpdateVoiceCountersSnapshot();

        SharedLogAppend(g_shm,
                        "XA27 CreateVoice %p (ch=%u, %uHz, rawTag=0x%X normTag=0x%X bits=%u align=%u cb=%u max=%.2f->%.2f)",
                        voice, entry->channels, entry->sampleRate,
                        entry->rawFormatTag, entry->formatTag,
                        entry->bitsPerSample, entry->blockAlign, entry->cbSize,
                        origMaxRatio, MaxFrequencyRatio);
    }

    return hr;
}

void STDMETHODCALLTYPE Hook_DestroyVoice(IXAudio2Voice_7* self) {
    std::shared_ptr<VoiceEntry> dyingEntry;
    if (self && !g_xa27Installing.load()) {
        std::lock_guard<std::mutex> lock(g_voicesMutex);
        auto it = g_voices.find(reinterpret_cast<IXAudio2SourceVoice_7*>(self));
        if (it != g_voices.end()) {
            dyingEntry = std::move(it->second);
            g_voices.erase(it);
        }
    }
    // Destroy voice FIRST so XAudio2 stops reading ownedBuffers before dyingEntry releases them.
    g_origDestroyVoice(self);
    if (dyingEntry) {
        UpdateVoiceCountersSnapshot();
    }
}

HRESULT STDMETHODCALLTYPE Hook_Start(IXAudio2SourceVoice_7* self, UINT32 Flags, UINT32 OperationSet) {
    if (self && !g_xa27Installing.load()) {
        auto entry = GetOrCreateVoiceEntry(self);
        if (entry) {
            std::lock_guard<std::mutex> vlock(entry->mtx);
            entry->isPlaying = true;
            ApplyEffectiveRatioLocked(self, *entry);
        }
        UpdateVoiceCountersSnapshot();
    }
    return g_origStart(self, Flags, OperationSet);
}

HRESULT STDMETHODCALLTYPE Hook_Stop(IXAudio2SourceVoice_7* self, UINT32 Flags, UINT32 OperationSet) {
    if (self && !g_xa27Installing.load()) {
        auto entry = FindVoiceEntry(self);
        if (entry) {
            std::lock_guard<std::mutex> vlock(entry->mtx);
            entry->isPlaying = false;
        }
        UpdateVoiceCountersSnapshot();
    }
    return g_origStop(self, Flags, OperationSet);
}

void STDMETHODCALLTYPE Hook_GetState(IXAudio2SourceVoice_7* self, XAUDIO2_VOICE_STATE_7* pVoiceState) {
    g_origGetState(self, pVoiceState);
    if (!self || !pVoiceState || g_xa27Installing.load()) return;

    auto entry = FindVoiceEntry(self);
    if (!entry) return;

    std::lock_guard<std::mutex> vlock(entry->mtx);
    if (!entry->sampleMapInitialized) return;
    pVoiceState->SamplesPlayed = MapOutSamplesToInLocked(*entry, pVoiceState->SamplesPlayed);
}

HRESULT STDMETHODCALLTYPE Hook_SubmitSourceBuffer(
    IXAudio2SourceVoice_7* self,
    const XAUDIO2_BUFFER_7* pBuffer,
    const XAUDIO2_BUFFER_WMA_7* pBufferWMA) {

    if (!self || !pBuffer || pBufferWMA != nullptr || g_xa27Installing.load()) {
        return g_origSubmitSourceBuffer(self, pBuffer, pBufferWMA);
    }

    if (g_shm) {
        InterlockedIncrement(&g_shm->xa27SubmitCount);
    }

    auto entry = GetOrCreateVoiceEntry(self);
    if (!entry) {
        return g_origSubmitSourceBuffer(self, pBuffer, pBufferWMA);
    }

    bool useModifiedBuffer = false;
    XAUDIO2_BUFFER_7 modBuf{};
    UINT32 logInBytes = 0;
    UINT32 logOutBytes = 0;
    UINT32 logQueued = 0;
    UINT32 logFlags = pBuffer->Flags;
    bool logFlushed = false;
    double logElapsedMs = 0.0;
    float logTempo = 1.0f;
    UINT64 logRawSp = 0;
    UINT64 logMappedSp = 0;
    bool shouldLogStretch = false;

    {
        std::lock_guard<std::mutex> vlock(entry->mtx);
        VoiceEntry& st = *entry;

        XAUDIO2_VOICE_STATE_7 rawVs{};
        GetRawVoiceState(self, &rawVs);
        ReclaimCompletedBuffersLocked(self, st, rawVs.BuffersQueued);
        logQueued = rawVs.BuffersQueued;
        logRawSp = rawVs.SamplesPlayed;

        if (!st.sampleMapInitialized) {
            st.sampleMapInitialized = true;
            st.prevRawSamples = rawVs.SamplesPlayed;
            st.prevSegmentReset = false;
            st.mappedOutCursor = rawVs.SamplesPlayed;
            st.mappedInCursor = rawVs.SamplesPlayed;
            st.lastCompletedOut = rawVs.SamplesPlayed;
            st.lastCompletedIn = rawVs.SamplesPlayed;
            st.lastReportedSamples = rawVs.SamplesPlayed;
        }

        st.hasSubmitted = true;
        ++st.submitCount;
        bool prevLoop = st.isLooping;
        st.lastBufferBytes = pBuffer->AudioBytes;
        if (pBuffer->AudioBytes >= 4096 &&
            (st.typicalChunkBytes == 0 || pBuffer->AudioBytes > st.typicalChunkBytes)) {
            st.typicalChunkBytes = pBuffer->AudioBytes;
        }
        if (pBuffer->LoopCount > 0) {
            st.isLooping = true;
        }
        if (st.submitCount == 1 || (st.isLooping != prevLoop && !st.loggedLoop)) {
            if (st.isLooping) st.loggedLoop = true;
            SharedLogAppend(g_shm, "XA27 Submit %p (ch=%u, %uHz, loop=%u, flags=0x%X, bytes=%u, q=%u)",
                            self, st.channels, st.sampleRate,
                            pBuffer->LoopCount, pBuffer->Flags, pBuffer->AudioBytes, rawVs.BuffersQueued);
        }

        ApplyEffectiveRatioLocked(self, st);

        const UINT32 blockAlign = (st.blockAlign > 0)
                                      ? st.blockAlign
                                      : (st.channels * (st.bitsPerSample / 8));
        UINT32 inFrames = (blockAlign > 0) ? (pBuffer->AudioBytes / blockAlign) : 0;
        if (pBuffer->PlayLength > 0 && pBuffer->PlayLength <= inFrames) {
            inFrames = pBuffer->PlayLength;
        } else if (pBuffer->PlayBegin > 0 && pBuffer->PlayBegin < inFrames) {
            inFrames -= pBuffer->PlayBegin;
        }

        bool hasEos = (pBuffer->Flags & XAUDIO2_END_OF_STREAM_7) != 0;
        // Engines like Steins;Gate mark EVERY full streaming chunk (e.g. 32768B) with END_OF_STREAM.
        // Only flush+reset SoundTouch on a short trailing chunk (or standalone tiny sound).
        bool shouldFlushAndReset = hasEos && (
            (st.typicalChunkBytes >= 4096 && pBuffer->AudioBytes < st.typicalChunkBytes) ||
            (st.typicalChunkBytes == 0 && pBuffer->AudioBytes < 4096));

        bool pitchPreserve = IsPitchPreserveEnabled();
        float speed = ComputeTargetSpeedForVoice(st);
        bool wantStretch = pitchPreserve && !st.isLooping && (pBuffer->LoopCount == 0) &&
                           (std::fabs(speed - 1.0f) >= 0.001f);

        auto pushSegment = [&](UINT32 outFrames) {
            UINT64 outStart = st.prevSegmentReset ? 0 : st.mappedOutCursor;
            UINT64 inStart = st.prevSegmentReset ? 0 : st.mappedInCursor;
            st.sampleMap.push_back(SampleMapSegment{
                outStart,
                outStart + outFrames,
                inStart,
                inStart + inFrames,
                hasEos
            });
            st.prevSegmentReset = hasEos;
            if (hasEos) {
                st.mappedOutCursor = 0;
                st.mappedInCursor = 0;
            } else {
                st.mappedOutCursor = outStart + outFrames;
                st.mappedInCursor = inStart + inFrames;
            }
            if (st.sampleMap.size() > 256) {
                const SampleMapSegment& front = st.sampleMap.front();
                if (!front.resetsAfter) {
                    st.lastCompletedOut = front.outEnd;
                    st.lastCompletedIn = front.inEnd;
                }
                st.sampleMap.pop_front();
            }
        };

        if (wantStretch) {
            bool supported = VoiceTimeStretcher::IsSupportedFormat(
                st.formatTag, st.bitsPerSample, st.channels, st.sampleRate);
            if (!supported) {
                if (!st.unsupportedWarned) {
                    st.unsupportedWarned = true;
                    SharedLogAppend(g_shm, "XA27 warn: SoundTouch skipped unsupported fmt=0x%X/%ub ch=%u",
                                    st.formatTag, st.bitsPerSample, st.channels);
                }
            } else {
                if (!st.stretcher) {
                    st.stretcher = std::make_unique<VoiceTimeStretcher>();
                }
                if (st.stretcher->Configure(st.sampleRate, st.channels, st.formatTag, st.bitsPerSample)) {
                    auto outVec = std::make_unique<std::vector<BYTE>>();
                    LONGLONG t0 = GetOriginalQpc();
                    bool ok = st.stretcher->ProcessChunk(
                        pBuffer->pAudioData,
                        pBuffer->AudioBytes,
                        pBuffer->PlayBegin,
                        pBuffer->PlayLength,
                        shouldFlushAndReset,
                        speed,
                        *outVec);
                    LONGLONG t1 = GetOriginalQpc();

                    if (ok && !outVec->empty()) {
                        UINT32 outBytes = static_cast<UINT32>(outVec->size());
                        UINT32 outFrames = (blockAlign > 0) ? (outBytes / blockAlign) : 0;

                        modBuf = *pBuffer;
                        modBuf.pAudioData = outVec->data();
                        modBuf.AudioBytes = outBytes;
                        modBuf.PlayBegin = 0;
                        modBuf.PlayLength = 0;
                        modBuf.LoopBegin = 0;
                        modBuf.LoopLength = 0;

                        st.ownedBuffers.push_back(std::move(outVec));
                        st.wasStretching = !shouldFlushAndReset;
                        st.appliedModified = true;
                        useModifiedBuffer = true;

                        pushSegment(outFrames);

                        logInBytes = pBuffer->AudioBytes;
                        logOutBytes = outBytes;
                        logFlushed = shouldFlushAndReset;
                        logElapsedMs = QpcTicksToMs(t1 - t0);
                        logTempo = speed;
                        logMappedSp = st.lastReportedSamples;
                        ++st.stretchLogCount;
                        if (st.stretchLogCount <= 10 ||
                            shouldFlushAndReset ||
                            (st.stretchLogCount % 100) == 0 ||
                            logElapsedMs >= 5.0) {
                            shouldLogStretch = true;
                        }

                        if (g_shm) {
                            InterlockedExchange(&g_shm->xa27LastStretchInBytes, static_cast<LONG>(logInBytes));
                            InterlockedExchange(&g_shm->xa27LastStretchOutBytes, static_cast<LONG>(logOutBytes));
                            InterlockedIncrement(&g_shm->xa27StretchedBuffers);
                        }
                    }
                }
            }
        } else {
            if (st.wasStretching) {
                if (st.stretcher) {
                    st.stretcher->Clear();
                }
                st.wasStretching = false;
            }
            if (pBuffer->LoopCount == 0 && !st.isLooping) {
                pushSegment(inFrames);
            }
        }
    }

    if (shouldLogStretch) {
        SharedLogAppend(g_shm,
                        "XA27 Stretch %p: in=%uB->out=%uB, %.2fms, q=%u, flags=0x%X, fl=%d, tempo=%.2fx, sp=%llu->%llu",
                        self, logInBytes, logOutBytes, logElapsedMs, logQueued, logFlags,
                        logFlushed ? 1 : 0, logTempo,
                        static_cast<unsigned long long>(logRawSp),
                        static_cast<unsigned long long>(logMappedSp));
    }

    HRESULT hr = useModifiedBuffer
                     ? g_origSubmitSourceBuffer(self, &modBuf, nullptr)
                     : g_origSubmitSourceBuffer(self, pBuffer, pBufferWMA);
    UpdateVoiceCountersSnapshot();
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_FlushSourceBuffers(IXAudio2SourceVoice_7* self) {
    HRESULT hr = g_origFlushSourceBuffers(self);
    if (self && !g_xa27Installing.load()) {
        auto entry = FindVoiceEntry(self);
        if (entry) {
            std::lock_guard<std::mutex> vlock(entry->mtx);
            XAUDIO2_VOICE_STATE_7 rawVs{};
            GetRawVoiceState(self, &rawVs);

            entry->hasSubmitted = false;
            entry->isLooping = false;
            entry->loggedLoop = false;
            entry->wasStretching = false;
            entry->typicalChunkBytes = 0;
            entry->prevSegmentReset = false;
            entry->prevRawSamples = rawVs.SamplesPlayed;
            entry->ownedBuffers.clear();
            entry->sampleMap.clear();
            if (entry->sampleMapInitialized) {
                entry->mappedOutCursor = rawVs.SamplesPlayed;
                entry->mappedInCursor = entry->lastReportedSamples;
                entry->lastCompletedOut = rawVs.SamplesPlayed;
                entry->lastCompletedIn = entry->lastReportedSamples;
            }
            if (entry->stretcher) {
                entry->stretcher->Clear();
            }
        }
        UpdateVoiceCountersSnapshot();
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_Discontinuity(IXAudio2SourceVoice_7* self) {
    bool hasTail = false;
    XAUDIO2_BUFFER_7 tailBuf{};

    if (self && !g_xa27Installing.load()) {
        auto entry = FindVoiceEntry(self);
        if (entry) {
            std::lock_guard<std::mutex> vlock(entry->mtx);
            if (entry->wasStretching && entry->stretcher) {
                auto outVec = std::make_unique<std::vector<BYTE>>();
                if (entry->stretcher->FlushPending(*outVec) && !outVec->empty()) {
                    UINT32 outBytes = static_cast<UINT32>(outVec->size());
                    const UINT32 blockAlign = (entry->blockAlign > 0)
                                                  ? entry->blockAlign
                                                  : (entry->channels * (entry->bitsPerSample / 8));
                    UINT32 outFrames = (blockAlign > 0) ? (outBytes / blockAlign) : 0;

                    tailBuf.AudioBytes = outBytes;
                    tailBuf.pAudioData = outVec->data();
                    entry->ownedBuffers.push_back(std::move(outVec));
                    entry->sampleMap.push_back(SampleMapSegment{
                        entry->mappedOutCursor,
                        entry->mappedOutCursor + outFrames,
                        entry->mappedInCursor,
                        entry->mappedInCursor
                    });
                    entry->mappedOutCursor += outFrames;
                    hasTail = true;
                }
                entry->wasStretching = false;
            }
        }
    }

    if (hasTail && g_origSubmitSourceBuffer) {
        g_origSubmitSourceBuffer(self, &tailBuf, nullptr);
    }
    return g_origDiscontinuity(self);
}

HRESULT STDMETHODCALLTYPE Hook_SetFrequencyRatio(
    IXAudio2SourceVoice_7* self,
    float Ratio,
    UINT32 OperationSet) {

    if (!self || g_xa27Installing.load()) {
        return g_origSetFrequencyRatio(self, Ratio, OperationSet);
    }

    auto entry = GetOrCreateVoiceEntry(self);
    if (!entry) {
        return g_origSetFrequencyRatio(self, Ratio, OperationSet);
    }

    HRESULT hr = S_OK;
    {
        std::lock_guard<std::mutex> vlock(entry->mtx);
        VoiceEntry& st = *entry;
        if (Ratio > 0.0f && std::isfinite(Ratio)) {
            st.gameRequestedRatio = Ratio;
        }

        if (IsPitchPreserveEnabled()) {
            st.appliedModified = (std::fabs(ComputeTargetSpeedForVoice(st) - 1.0f) >= 0.001f) &&
                                 !st.isLooping &&
                                 VoiceTimeStretcher::IsSupportedFormat(st.formatTag, st.bitsPerSample,
                                                                       st.channels, st.sampleRate);
            hr = g_origSetFrequencyRatio(self, st.gameRequestedRatio, OperationSet);
        } else {
            float speed = ComputeTargetSpeedForVoice(st);
            bool shouldModify = (std::fabs(speed - 1.0f) > 0.001f);
            if (shouldModify && (st.creationFlags & XAUDIO2_VOICE_NOPITCH_7)) {
                st.appliedModified = false;
                hr = g_origSetFrequencyRatio(self, Ratio, OperationSet);
            } else {
                float effective = st.gameRequestedRatio * speed;
                if (effective < MIN_EFFECTIVE_RATIO) effective = MIN_EFFECTIVE_RATIO;
                if (effective > st.knownMaxRatio) effective = st.knownMaxRatio;

                hr = g_origSetFrequencyRatio(self, effective, OperationSet);
                if (FAILED(hr) && effective > DEFAULT_FALLBACK_MAX_RATIO) {
                    st.knownMaxRatio = DEFAULT_FALLBACK_MAX_RATIO;
                    st.pendingMaxCheck = false;
                    effective = DEFAULT_FALLBACK_MAX_RATIO;
                    hr = g_origSetFrequencyRatio(self, effective, OperationSet);
                    if (!st.clamp2xWarned) {
                        st.clamp2xWarned = true;
                        if (g_shm) {
                            InterlockedIncrement(&g_shm->xa27ClampedTo2xCount);
                        }
                        SharedLogAppend(g_shm, "XA27 info: voice %p clamped to 2.00x (existing MaxFreqRatio)", self);
                    }
                } else if (SUCCEEDED(hr) && effective > DEFAULT_FALLBACK_MAX_RATIO + 0.10f &&
                           !st.createdByHook && !st.clamp2xWarned) {
                    st.pendingMaxCheck = true;
                    st.pendingExpectedRatio = effective;
                    st.pendingCheckTick = GetOriginalTickCount64();
                } else if (effective <= DEFAULT_FALLBACK_MAX_RATIO + 0.05f) {
                    st.pendingMaxCheck = false;
                }

                if (SUCCEEDED(hr)) {
                    st.lastAppliedRatio = effective;
                    st.appliedModified = shouldModify;
                }
            }
        }
    }
    UpdateVoiceCountersSnapshot();
    return hr;
}

void STDMETHODCALLTYPE Hook_GetFrequencyRatio(IXAudio2SourceVoice_7* self, float* pRatio) {
    if (!pRatio) return;
    if (!self || g_xa27Installing.load()) {
        g_origGetFrequencyRatio(self, pRatio);
        return;
    }
    auto entry = FindVoiceEntry(self);
    if (entry) {
        std::lock_guard<std::mutex> vlock(entry->mtx);
        *pRatio = entry->gameRequestedRatio;
        return;
    }
    g_origGetFrequencyRatio(self, pRatio);
}

// ---------- DirectSound Monitor Hooks (diagnostics only) ----------

HRESULT STDMETHODCALLTYPE Hook_DSB_Play(
    IDirectSoundBuffer_Min* self,
    DWORD dwReserved1,
    DWORD dwPriority,
    DWORD dwFlags) {
    if (!g_dsoundInstalling.load() && g_shm) {
        LONG count = InterlockedIncrement(&g_shm->dsoundPlayCount);
        if (count == 1 || (count % 50 == 0)) {
            SharedLogAppend(g_shm, "DSOUND Play called (count=%ld, flags=0x%lX)", count, static_cast<unsigned long>(dwFlags));
        }
    }
    return g_origDSBPlay(self, dwReserved1, dwPriority, dwFlags);
}

HRESULT STDMETHODCALLTYPE Hook_DS_CreateSoundBuffer(
    IDirectSound8_Min* self,
    const void* pcDSBufferDesc,
    IDirectSoundBuffer_Min** ppDSBuffer,
    LPUNKNOWN pUnkOuter) {
    if (!g_dsoundInstalling.load() && g_shm) {
        LONG count = InterlockedIncrement(&g_shm->dsoundCreateBufferCount);
        if (count == 1 || (count % 20 == 0)) {
            SharedLogAppend(g_shm, "DSOUND CreateSoundBuffer called (count=%ld)", count);
        }
    }
    HRESULT hr = g_origDSCreateSoundBuffer(self, pcDSBufferDesc, ppDSBuffer, pUnkOuter);
    if (SUCCEEDED(hr) && ppDSBuffer && *ppDSBuffer && !g_dsoundMethodsHooked.load() && !g_dsoundInstalling.load()) {
        void** dsbVt = GetVTable(*ppDSBuffer);
        if (CreateOrEnableHook(dsbVt[12], reinterpret_cast<void*>(&Hook_DSB_Play),
                               reinterpret_cast<void**>(&g_origDSBPlay), "IDirectSoundBuffer::Play")) {
            g_dsoundMethodsHooked.store(true);
            SharedLogAppend(g_shm, "DSOUND Play monitor hooked dynamically");
        }
    }
    return hr;
}

HRESULT WINAPI Hook_DirectSoundCreate(LPCGUID pcGuidDevice, void** ppDS, LPUNKNOWN pUnkOuter) {
    if (!g_dsoundInstalling.load()) {
        SharedLogAppend(g_shm, "DSOUND DirectSoundCreate called");
    }
    return g_origDirectSoundCreate(pcGuidDevice, ppDS, pUnkOuter);
}

HRESULT WINAPI Hook_DirectSoundCreate8(LPCGUID pcGuidDevice, IDirectSound8_Min** ppDS8, LPUNKNOWN pUnkOuter) {
    if (!g_dsoundInstalling.load()) {
        SharedLogAppend(g_shm, "DSOUND DirectSoundCreate8 called");
    }
    return g_origDirectSoundCreate8(pcGuidDevice, ppDS8, pUnkOuter);
}

// ---------- CoCreateInstance Hook ----------

HRESULT WINAPI Hook_CoCreateInstance(
    REFCLSID rclsid,
    LPUNKNOWN pUnkOuter,
    DWORD dwClsContext,
    REFIID riid,
    LPVOID* ppv) {

    HRESULT hr = g_origCoCreateInstance(rclsid, pUnkOuter, dwClsContext, riid, ppv);
    if (SUCCEEDED(hr) && !g_xa27Hooked.load() && !g_xa27Installing.load()) {
        if (IsEqualCLSID(rclsid, CLSID_XAudio2_7) || IsEqualCLSID(rclsid, CLSID_XAudio2_7_Debug)) {
            SharedLogAppend(g_shm, "CoCreateInstance(XAudio2_7) detected");
            g_xa27InstallRequested.store(true);
        }
    }
    return hr;
}

// ---------- Hook Installers ----------

bool TryInstallXAudio27Hooks() {
    if (g_xa27Hooked.load()) return true;
    if (!GetModuleHandleW(L"XAudio2_7.dll")) return false;

    bool expected = false;
    if (!g_xa27Installing.compare_exchange_strong(expected, true)) {
        return false;
    }

    bool ok = false;
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool shouldUninit = SUCCEEDED(hrCo);

    IXAudio2_7* pXA = nullptr;
    IXAudio2MasteringVoice_7* pMaster = nullptr;
    IXAudio2SourceVoice_7* pSrc = nullptr;

    do {
        HRESULT hr = S_OK;
        if (g_origCoCreateInstance) {
            hr = g_origCoCreateInstance(CLSID_XAudio2_7, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_IXAudio2_7, reinterpret_cast<void**>(&pXA));
        } else {
            hr = CoCreateInstance(CLSID_XAudio2_7, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IXAudio2_7, reinterpret_cast<void**>(&pXA));
        }
        if (FAILED(hr) || !pXA) {
            SharedLogAppend(g_shm, "XA27 dummy CoCreateInstance failed: 0x%08lX", static_cast<unsigned long>(hr));
            break;
        }

        hr = pXA->Initialize(0, XAUDIO2_DEFAULT_PROCESSOR_7);
        if (FAILED(hr)) {
            SharedLogAppend(g_shm, "XA27 dummy Initialize failed: 0x%08lX", static_cast<unsigned long>(hr));
            break;
        }

        hr = pXA->CreateMasteringVoice(&pMaster, XAUDIO2_DEFAULT_CHANNELS_7,
                                       XAUDIO2_DEFAULT_SAMPLERATE_7, 0, 0, nullptr);
        if (FAILED(hr) || !pMaster) {
            SharedLogAppend(g_shm, "XA27 dummy CreateMasteringVoice failed: 0x%08lX", static_cast<unsigned long>(hr));
            break;
        }

        WAVEFORMATEX wfx{};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = 1;
        wfx.nSamplesPerSec = 44100;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = wfx.nChannels * (wfx.wBitsPerSample / 8);
        wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

        hr = pXA->CreateSourceVoice(&pSrc, &wfx, 0, TARGET_MAX_FREQ_RATIO, nullptr, nullptr, nullptr);
        if (FAILED(hr) || !pSrc) {
            SharedLogAppend(g_shm, "XA27 dummy CreateSourceVoice failed: 0x%08lX", static_cast<unsigned long>(hr));
            break;
        }

        void** xaVt = GetVTable(pXA);
        void** srcVt = GetVTable(pSrc);

        void* fnCreateSourceVoice = xaVt[8];
        void* fnDestroyVoice = srcVt[18];
        void* fnStart = srcVt[19];
        void* fnStop = srcVt[20];
        void* fnSubmit = srcVt[21];
        void* fnFlush = srcVt[22];
        void* fnDiscontinuity = srcVt[23];
        void* fnGetState = srcVt[25];
        void* fnSetFreq = srcVt[26];
        void* fnGetFreq = srcVt[27];

        pSrc->DestroyVoice();
        pSrc = nullptr;
        pMaster->DestroyVoice();
        pMaster = nullptr;
        pXA->Release();
        pXA = nullptr;

        bool h1 = CreateOrEnableHook(fnCreateSourceVoice, reinterpret_cast<void*>(&Hook_CreateSourceVoice),
                                     reinterpret_cast<void**>(&g_origCreateSourceVoice), "XA27::CreateSourceVoice");
        bool h2 = CreateOrEnableHook(fnDestroyVoice, reinterpret_cast<void*>(&Hook_DestroyVoice),
                                     reinterpret_cast<void**>(&g_origDestroyVoice), "XA27::DestroyVoice");
        bool h3 = CreateOrEnableHook(fnStart, reinterpret_cast<void*>(&Hook_Start),
                                     reinterpret_cast<void**>(&g_origStart), "XA27::Start");
        bool h4 = CreateOrEnableHook(fnStop, reinterpret_cast<void*>(&Hook_Stop),
                                     reinterpret_cast<void**>(&g_origStop), "XA27::Stop");
        bool h5 = CreateOrEnableHook(fnSubmit, reinterpret_cast<void*>(&Hook_SubmitSourceBuffer),
                                     reinterpret_cast<void**>(&g_origSubmitSourceBuffer), "XA27::SubmitSourceBuffer");
        bool h6 = CreateOrEnableHook(fnFlush, reinterpret_cast<void*>(&Hook_FlushSourceBuffers),
                                     reinterpret_cast<void**>(&g_origFlushSourceBuffers), "XA27::FlushSourceBuffers");
        bool h7 = CreateOrEnableHook(fnDiscontinuity, reinterpret_cast<void*>(&Hook_Discontinuity),
                                     reinterpret_cast<void**>(&g_origDiscontinuity), "XA27::Discontinuity");
        bool h8 = CreateOrEnableHook(fnGetState, reinterpret_cast<void*>(&Hook_GetState),
                                     reinterpret_cast<void**>(&g_origGetState), "XA27::GetState");
        bool h9 = CreateOrEnableHook(fnSetFreq, reinterpret_cast<void*>(&Hook_SetFrequencyRatio),
                                     reinterpret_cast<void**>(&g_origSetFrequencyRatio), "XA27::SetFrequencyRatio");
        bool h10 = CreateOrEnableHook(fnGetFreq, reinterpret_cast<void*>(&Hook_GetFrequencyRatio),
                                      reinterpret_cast<void**>(&g_origGetFrequencyRatio), "XA27::GetFrequencyRatio");

        ok = h1 && h2 && h3 && h4 && h5 && h6 && h7 && h8 && h9 && h10;
        if (ok) {
            g_xa27Hooked.store(true);
            RefreshTimerExcludedModules();
            if (g_shm) {
                InterlockedExchange(&g_shm->xaudio27Hooked, 1);
            }
            SharedLogAppend(g_shm, "XAudio2_7 hooks installed (10/10, SoundTouch low-latency + GetState)");
        } else {
            SharedLogAppend(g_shm, "XAudio2_7 hooks incomplete (%d%d%d%d%d%d%d%d%d%d)",
                            h1, h2, h3, h4, h5, h6, h7, h8, h9, h10);
        }
    } while (false);

    if (pSrc) pSrc->DestroyVoice();
    if (pMaster) pMaster->DestroyVoice();
    if (pXA) pXA->Release();
    if (shouldUninit) CoUninitialize();

    g_xa27Installing.store(false);
    return ok;
}

void TryInstallDSoundMonitor() {
    HMODULE hDS = GetModuleHandleW(L"dsound.dll");
    if (!hDS) return;

    if (g_shm) {
        InterlockedExchange(&g_shm->dsoundModulePresent, 1);
    }
    if (g_dsoundCreateHooked.load()) return;

    bool expected = false;
    if (!g_dsoundInstalling.compare_exchange_strong(expected, true)) {
        return;
    }

    auto pCreate = reinterpret_cast<PFN_DirectSoundCreate>(GetProcAddress(hDS, "DirectSoundCreate"));
    auto pCreate8 = reinterpret_cast<PFN_DirectSoundCreate8>(GetProcAddress(hDS, "DirectSoundCreate8"));

    bool anyHooked = false;
    if (pCreate) {
        anyHooked |= CreateOrEnableHook(reinterpret_cast<void*>(pCreate),
                                        reinterpret_cast<void*>(&Hook_DirectSoundCreate),
                                        reinterpret_cast<void**>(&g_origDirectSoundCreate),
                                        "DirectSoundCreate");
    }
    if (pCreate8) {
        anyHooked |= CreateOrEnableHook(reinterpret_cast<void*>(pCreate8),
                                        reinterpret_cast<void*>(&Hook_DirectSoundCreate8),
                                        reinterpret_cast<void**>(&g_origDirectSoundCreate8),
                                        "DirectSoundCreate8");
    }

    if (pCreate8) {
        IDirectSound8_Min* pDS8 = nullptr;
        PFN_DirectSoundCreate8 callCreate8 = g_origDirectSoundCreate8 ? g_origDirectSoundCreate8 : pCreate8;
        HRESULT hr = callCreate8(nullptr, &pDS8, nullptr);
        if (SUCCEEDED(hr) && pDS8) {
            void** dsVt = GetVTable(pDS8);
            void* fnCreateBuf = dsVt[3];
            auto fnRelease = reinterpret_cast<ULONG(STDMETHODCALLTYPE*)(IUnknown*)>(dsVt[2]);
            fnRelease(reinterpret_cast<IUnknown*>(pDS8));

            if (CreateOrEnableHook(fnCreateBuf,
                                   reinterpret_cast<void*>(&Hook_DS_CreateSoundBuffer),
                                   reinterpret_cast<void**>(&g_origDSCreateSoundBuffer),
                                   "IDirectSound8::CreateSoundBuffer")) {
                anyHooked = true;
            }
        }
    }

    g_dsoundCreateHooked.store(true);
    RefreshTimerExcludedModules();
    if (anyHooked && g_shm) {
        InterlockedExchange(&g_shm->dsoundHooked, 1);
        SharedLogAppend(g_shm, "DSOUND.DLL detected & monitor hooks installed");
    } else if (g_shm) {
        SharedLogAppend(g_shm, "DSOUND.DLL detected (monitor hook partial)");
    }

    g_dsoundInstalling.store(false);
}

void TryInstallCoCreateInstanceHook() {
    if (g_coCreateHooked.load()) return;
    HMODULE hOle32 = GetModuleHandleW(L"ole32.dll");
    if (!hOle32) return;
    void* target = reinterpret_cast<void*>(GetProcAddress(hOle32, "CoCreateInstance"));
    if (!target) return;
    if (CreateOrEnableHook(target, reinterpret_cast<void*>(&Hook_CoCreateInstance),
                           reinterpret_cast<void**>(&g_origCoCreateInstance), "CoCreateInstance")) {
        g_coCreateHooked.store(true);
        SharedLogAppend(g_shm, "ole32!CoCreateInstance hook installed");
    }
}

void ApplyConfigToAllVoices() {
    std::vector<std::pair<IXAudio2SourceVoice_7*, std::shared_ptr<VoiceEntry>>> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_voicesMutex);
        snapshot.reserve(g_voices.size());
        for (const auto& kv : g_voices) {
            snapshot.emplace_back(kv.first, kv.second);
        }
    }
    for (auto& kv : snapshot) {
        std::lock_guard<std::mutex> vlock(kv.second->mtx);
        ApplyEffectiveRatioLocked(kv.first, *kv.second);
    }
    UpdateVoiceCountersSnapshot();
}

void CheckPendingMaxRatioClamps() {
    if (!g_origGetFrequencyRatio || IsPitchPreserveEnabled()) return;
    ULONGLONG now = GetOriginalTickCount64();

    std::vector<std::pair<IXAudio2SourceVoice_7*, std::shared_ptr<VoiceEntry>>> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_voicesMutex);
        snapshot.reserve(g_voices.size());
        for (const auto& kv : g_voices) {
            snapshot.emplace_back(kv.first, kv.second);
        }
    }

    for (auto& kv : snapshot) {
        std::lock_guard<std::mutex> vlock(kv.second->mtx);
        VoiceEntry& st = *kv.second;
        if (!st.pendingMaxCheck || st.clamp2xWarned || st.createdByHook) continue;
        if (now - st.pendingCheckTick < 60) continue;

        float actual = 0.0f;
        g_origGetFrequencyRatio(kv.first, &actual);
        st.pendingMaxCheck = false;
        if (actual > 0.0f && actual < DEFAULT_FALLBACK_MAX_RATIO + 0.05f &&
            st.pendingExpectedRatio > DEFAULT_FALLBACK_MAX_RATIO + 0.10f) {
            st.knownMaxRatio = DEFAULT_FALLBACK_MAX_RATIO;
            st.clamp2xWarned = true;
            if (g_shm) {
                InterlockedIncrement(&g_shm->xa27ClampedTo2xCount);
            }
            SharedLogAppend(g_shm, "XA27 info: voice %p clamped to %.2fx (existing MaxFreqRatio)",
                            kv.first, actual);
        }
    }
}

bool InitSharedMemory() {
    wchar_t name[128];
    BuildSharedMemoryName(GetCurrentProcessId(), name, _countof(name));

    g_shmHandle = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     sizeof(MadeInHeavenShared), name);
    if (!g_shmHandle) {
        return false;
    }

    g_shm = static_cast<MadeInHeavenShared*>(
        MapViewOfFile(g_shmHandle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(MadeInHeavenShared)));
    if (!g_shm) {
        CloseHandle(g_shmHandle);
        g_shmHandle = nullptr;
        return false;
    }

    SharedInitDefaults(g_shm);
    return true;
}

void CleanupSharedMemory() {
    if (g_shm) {
        UnmapViewOfFile(g_shm);
        g_shm = nullptr;
    }
    if (g_shmHandle) {
        CloseHandle(g_shmHandle);
        g_shmHandle = nullptr;
    }
}

DWORD WINAPI HookWorkerProc(LPVOID) {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    g_qpcFreq = freq.QuadPart;

    InitSharedMemory();
    SharedLogAppend(g_shm, "Made_in_Heaven-hook.dll v1.0.2 attached (PID=%lu)", static_cast<unsigned long>(GetCurrentProcessId()));

    if (MH_Initialize() == MH_OK) {
        g_minHookInitialized.store(true);
        if (g_shm) {
            InterlockedExchange(&g_shm->hookAttached, 1);
        }
    } else {
        SharedLogAppend(g_shm, "MH_Initialize failed");
        return 1;
    }

    InstallTimerHooks(g_shm, g_selfModule, GetCurrentThreadId());
    TryInstallCoCreateInstanceHook();
    InitD3D9Hooks(g_shm);
    InitInputHooks(g_shm, g_selfModule);
    TryInstallXAudio27Hooks();
    TryInstallDSoundMonitor();

    LONG lastSeq = g_shm ? InterlockedCompareExchange(&g_shm->configSeq, 0, 0) : 0;
    DWORD tickCount = 0;

    while (g_running.load()) {
        if (g_stopEvent) {
            DWORD waitRes = WaitForSingleObject(g_stopEvent, MONITOR_INTERVAL_MS);
            if (waitRes == WAIT_OBJECT_0) break;
        } else {
            Sleep(MONITOR_INTERVAL_MS);
        }

        if (g_xa27InstallRequested.exchange(false) && !g_xa27Hooked.load()) {
            TryInstallXAudio27Hooks();
        }

        if ((++tickCount % 33) == 0) {
            RefreshTimerExcludedModules();
            if (!g_coCreateHooked.load()) TryInstallCoCreateInstanceHook();
            if (!g_xa27Hooked.load()) TryInstallXAudio27Hooks();
            if (!g_dsoundCreateHooked.load()) TryInstallDSoundMonitor();
            PollD3D9Hooks();
            PollInputHooks();
        }

        UpdateTimerRateStats();

        if (g_shm) {
            LONG seq = InterlockedCompareExchange(&g_shm->configSeq, 0, 0);
            if (seq != lastSeq) {
                lastSeq = seq;
                ApplyConfigToAllVoices();
            }
        }
        CheckPendingMaxRatioClamps();
    }

    if (g_origSetFrequencyRatio) {
        std::lock_guard<std::mutex> lock(g_voicesMutex);
        for (auto& kv : g_voices) {
            std::lock_guard<std::mutex> vlock(kv.second->mtx);
            g_origSetFrequencyRatio(kv.first, kv.second->gameRequestedRatio, XAUDIO2_COMMIT_NOW_7);
        }
        g_voices.clear();
    }

    ShutdownInputHooks();
    ShutdownD3D9Hooks();
    ShutdownTimerHooks();

    if (g_minHookInitialized.load()) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        g_minHookInitialized.store(false);
    }

    SharedLogAppend(g_shm, "Made_in_Heaven-hook.dll detached cleanly");
    if (g_shm) {
        InterlockedExchange(&g_shm->hookAttached, 0);
        InterlockedExchange(&g_shm->xaudio27Hooked, 0);
    }
    CleanupSharedMemory();
    return 0;
}

} // namespace

void StartHookWorker(HMODULE selfModule) {
    if (g_running.exchange(true)) return;
    g_selfModule = selfModule;
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_workerThread = CreateThread(nullptr, 0, HookWorkerProc, nullptr, 0, nullptr);
}

void StopHookWorker(bool processTerminating) {
    if (!g_running.exchange(false)) return;
    if (processTerminating) {
        return;
    }
    if (g_stopEvent) {
        SetEvent(g_stopEvent);
    }
    if (g_workerThread) {
        WaitForSingleObject(g_workerThread, 3000);
        CloseHandle(g_workerThread);
        g_workerThread = nullptr;
    }
    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }
}
