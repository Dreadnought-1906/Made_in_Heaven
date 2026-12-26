#pragma once

// DirectX SDK (June 2010) ABI definitions for XAudio 2.7 (XAudio2_7.dll).
// Do NOT include Windows 10/11 SDK <xaudio2.h> here because XAudio 2.8/2.9
// changed COM interfaces, method signatures, and struct layouts.

#include <windows.h>
#include <objbase.h>
#include <unknwn.h>
#include <mmreg.h>
#include <cstdint>

// {5a508685-a254-4fba-9b82-9a24b00306af}
static const CLSID CLSID_XAudio2_7 = {
    0x5a508685, 0xa254, 0x4fba, { 0x9b, 0x82, 0x9a, 0x24, 0xb0, 0x03, 0x06, 0xaf }
};

// {db05ea35-0329-4d4b-a53a-6dead03d3852}
static const CLSID CLSID_XAudio2_7_Debug = {
    0xdb05ea35, 0x0329, 0x4d4b, { 0xa5, 0x3a, 0x6d, 0xea, 0xd0, 0x3d, 0x38, 0x52 }
};

// {8bcf1f58-9fe7-4583-8ac6-e2adc465c8bb}
static const IID IID_IXAudio2_7 = {
    0x8bcf1f58, 0x9fe7, 0x4583, { 0x8a, 0xc6, 0xe2, 0xad, 0xc4, 0x65, 0xc8, 0xbb }
};

constexpr UINT32 XAUDIO2_DEFAULT_PROCESSOR_7 = 0xFFFFFFFFu;
constexpr UINT32 XAUDIO2_DEFAULT_CHANNELS_7 = 0u;
constexpr UINT32 XAUDIO2_DEFAULT_SAMPLERATE_7 = 0u;
constexpr UINT32 XAUDIO2_DEFAULT_FREQ_RATIO_7 = 2u; // float 2.0f
constexpr UINT32 XAUDIO2_COMMIT_NOW_7 = 0u;
constexpr UINT32 XAUDIO2_LOOP_INFINITE_7 = 255u;
constexpr UINT32 XAUDIO2_VOICE_NOPITCH_7 = 0x0002u;
constexpr float  XAUDIO2_MAX_FREQ_RATIO_7 = 1024.0f;

struct IXAudio2Voice_7;
struct IXAudio2SourceVoice_7;
struct IXAudio2SubmixVoice_7;
struct IXAudio2MasteringVoice_7;
struct IXAudio2EngineCallback_7;
struct IXAudio2VoiceCallback_7;

#pragma pack(push, 1)

struct XAUDIO2_VOICE_DETAILS_7 {
    UINT32 CreationFlags;
    UINT32 InputChannels;
    UINT32 InputSampleRate;
};

struct XAUDIO2_SEND_DESCRIPTOR_7 {
    UINT32 Flags;
    IXAudio2Voice_7* pOutputVoice;
};

struct XAUDIO2_VOICE_SENDS_7 {
    UINT32 SendCount;
    XAUDIO2_SEND_DESCRIPTOR_7* pSends;
};

struct XAUDIO2_EFFECT_DESCRIPTOR_7 {
    IUnknown* pEffect;
    BOOL InitialState;
    UINT32 OutputChannels;
};

struct XAUDIO2_EFFECT_CHAIN_7 {
    UINT32 EffectCount;
    XAUDIO2_EFFECT_DESCRIPTOR_7* pEffectDescriptors;
};

struct XAUDIO2_FILTER_PARAMETERS_7 {
    UINT32 Type;
    float Frequency;
    float OneOverQ;
};

struct XAUDIO2_BUFFER_7 {
    UINT32 Flags;
    UINT32 AudioBytes;
    const BYTE* pAudioData;
    UINT32 PlayBegin;
    UINT32 PlayLength;
    UINT32 LoopBegin;
    UINT32 LoopLength;
    UINT32 LoopCount;
    void* pContext;
};

struct XAUDIO2_BUFFER_WMA_7 {
    const UINT32* pDecodedPacketCumulativeBytes;
    UINT32 PacketCount;
};

struct XAUDIO2_VOICE_STATE_7 {
    void* pCurrentBufferContext;
    UINT32 BuffersQueued;
    UINT64 SamplesPlayed;
};

struct XAUDIO2_PERFORMANCE_DATA_7 {
    UINT64 AudioCyclesSinceLastQuery;
    UINT64 TotalCyclesSinceLastQuery;
    UINT32 MinimumCyclesPerQuantum;
    UINT32 MaximumCyclesPerQuantum;
    UINT32 MemoryUsageInBytes;
    UINT32 CurrentLatencyInSamples;
    UINT32 GlitchesSinceEngineStarted;
    UINT32 ActiveSourceVoiceCount;
    UINT32 TotalSourceVoiceCount;
    UINT32 ActiveSubmixVoiceCount;
    UINT32 ActiveResamplerCount;
    UINT32 ActiveMatrixMixCount;
    UINT32 ActiveXmaSourceVoices;
    UINT32 ActiveXmaStreams;
};

struct XAUDIO2_DEBUG_CONFIGURATION_7 {
    UINT32 TraceMask;
    UINT32 BreakMask;
    BOOL LogThreadID;
    BOOL LogFileline;
    BOOL LogFunctionName;
    BOOL LogTiming;
};

struct XAUDIO2_DEVICE_DETAILS_7 {
    WCHAR DeviceID[256];
    WCHAR DisplayName[256];
    UINT32 Role;
    WAVEFORMATEXTENSIBLE OutputFormat;
};

#pragma pack(pop)

// IXAudio2Voice (XAudio 2.7) — does NOT inherit from IUnknown.
// vtable indices [0..18]
struct IXAudio2Voice_7 {
    STDMETHOD_(void, GetVoiceDetails)(XAUDIO2_VOICE_DETAILS_7* pVoiceDetails) PURE;            // [0]
    STDMETHOD(SetOutputVoices)(const XAUDIO2_VOICE_SENDS_7* pSendList) PURE;                   // [1]
    STDMETHOD(SetEffectChain)(const XAUDIO2_EFFECT_CHAIN_7* pEffectChain) PURE;                // [2]
    STDMETHOD(EnableEffect)(UINT32 EffectIndex, UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;  // [3]
    STDMETHOD(DisableEffect)(UINT32 EffectIndex, UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE; // [4]
    STDMETHOD_(void, GetEffectState)(UINT32 EffectIndex, BOOL* pEnabled) PURE;                 // [5]
    STDMETHOD(SetEffectParameters)(UINT32 EffectIndex, const void* pParameters,
                                   UINT32 ParametersByteSize,
                                   UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;           // [6]
    STDMETHOD(GetEffectParameters)(UINT32 EffectIndex, void* pParameters,
                                   UINT32 ParametersByteSize) PURE;                            // [7]
    STDMETHOD(SetFilterParameters)(const XAUDIO2_FILTER_PARAMETERS_7* pParameters,
                                   UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;           // [8]
    STDMETHOD_(void, GetFilterParameters)(XAUDIO2_FILTER_PARAMETERS_7* pParameters) PURE;      // [9]
    STDMETHOD(SetOutputFilterParameters)(IXAudio2Voice_7* pDestinationVoice,
                                         const XAUDIO2_FILTER_PARAMETERS_7* pParameters,
                                         UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;     // [10]
    STDMETHOD_(void, GetOutputFilterParameters)(IXAudio2Voice_7* pDestinationVoice,
                                                XAUDIO2_FILTER_PARAMETERS_7* pParameters) PURE; // [11]
    STDMETHOD(SetVolume)(float Volume, UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;       // [12]
    STDMETHOD_(void, GetVolume)(float* pVolume) PURE;                                          // [13]
    STDMETHOD(SetChannelVolumes)(UINT32 Channels, const float* pVolumes,
                                 UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;             // [14]
    STDMETHOD_(void, GetChannelVolumes)(UINT32 Channels, float* pVolumes) PURE;                // [15]
    STDMETHOD(SetOutputMatrix)(IXAudio2Voice_7* pDestinationVoice,
                               UINT32 SourceChannels, UINT32 DestinationChannels,
                               const float* pLevelMatrix,
                               UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;               // [16]
    STDMETHOD_(void, GetOutputMatrix)(IXAudio2Voice_7* pDestinationVoice,
                                      UINT32 SourceChannels, UINT32 DestinationChannels,
                                      float* pLevelMatrix) PURE;                               // [17]
    STDMETHOD_(void, DestroyVoice)(void) PURE;                                                 // [18]
};

// IXAudio2SourceVoice (XAudio 2.7) — vtable indices [19..28]
struct IXAudio2SourceVoice_7 : public IXAudio2Voice_7 {
    STDMETHOD(Start)(UINT32 Flags = 0, UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;       // [19]
    STDMETHOD(Stop)(UINT32 Flags = 0, UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;        // [20]
    STDMETHOD(SubmitSourceBuffer)(const XAUDIO2_BUFFER_7* pBuffer,
                                  const XAUDIO2_BUFFER_WMA_7* pBufferWMA = nullptr) PURE;      // [21]
    STDMETHOD(FlushSourceBuffers)(void) PURE;                                                  // [22]
    STDMETHOD(Discontinuity)(void) PURE;                                                       // [23]
    STDMETHOD(ExitLoop)(UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;                      // [24]
    // NOTE: XAudio 2.7 GetState takes ONLY 1 argument (no Flags parameter unlike 2.8/2.9)
    STDMETHOD_(void, GetState)(XAUDIO2_VOICE_STATE_7* pVoiceState) PURE;                       // [25]
    STDMETHOD(SetFrequencyRatio)(float Ratio,
                                 UINT32 OperationSet = XAUDIO2_COMMIT_NOW_7) PURE;             // [26]
    STDMETHOD_(void, GetFrequencyRatio)(float* pRatio) PURE;                                   // [27]
    STDMETHOD(SetSourceSampleRate)(UINT32 NewSourceSampleRate) PURE;                           // [28]
};

struct IXAudio2SubmixVoice_7 : public IXAudio2Voice_7 {};
struct IXAudio2MasteringVoice_7 : public IXAudio2Voice_7 {};

// IXAudio2 (XAudio 2.7) — vtable indices [0..15]
struct IXAudio2_7 : public IUnknown {
    STDMETHOD(GetDeviceCount)(UINT32* pCount) PURE;                                            // [3]
    STDMETHOD(GetDeviceDetails)(UINT32 Index, XAUDIO2_DEVICE_DETAILS_7* pDeviceDetails) PURE;  // [4]
    STDMETHOD(Initialize)(UINT32 Flags = 0,
                          UINT32 XAudio2Processor = XAUDIO2_DEFAULT_PROCESSOR_7) PURE;         // [5]
    STDMETHOD(RegisterForCallbacks)(IXAudio2EngineCallback_7* pCallback) PURE;                 // [6]
    STDMETHOD(UnregisterForCallbacks)(IXAudio2EngineCallback_7* pCallback) PURE;               // [7]
    STDMETHOD(CreateSourceVoice)(IXAudio2SourceVoice_7** ppSourceVoice,
                                 const WAVEFORMATEX* pSourceFormat,
                                 UINT32 Flags = 0,
                                 float MaxFrequencyRatio = 2.0f,
                                 IXAudio2VoiceCallback_7* pCallback = nullptr,
                                 const XAUDIO2_VOICE_SENDS_7* pSendList = nullptr,
                                 const XAUDIO2_EFFECT_CHAIN_7* pEffectChain = nullptr) PURE;   // [8]
    STDMETHOD(CreateSubmixVoice)(IXAudio2SubmixVoice_7** ppSubmixVoice,
                                 UINT32 InputChannels, UINT32 InputSampleRate,
                                 UINT32 Flags = 0, UINT32 ProcessingStage = 0,
                                 const XAUDIO2_VOICE_SENDS_7* pSendList = nullptr,
                                 const XAUDIO2_EFFECT_CHAIN_7* pEffectChain = nullptr) PURE;   // [9]
    STDMETHOD(CreateMasteringVoice)(IXAudio2MasteringVoice_7** ppMasteringVoice,
                                    UINT32 InputChannels = XAUDIO2_DEFAULT_CHANNELS_7,
                                    UINT32 InputSampleRate = XAUDIO2_DEFAULT_SAMPLERATE_7,
                                    UINT32 Flags = 0, UINT32 DeviceIndex = 0,
                                    const XAUDIO2_EFFECT_CHAIN_7* pEffectChain = nullptr) PURE;// [10]
    STDMETHOD(StartEngine)(void) PURE;                                                         // [11]
    STDMETHOD(StopEngine)(void) PURE;                                                          // [12]
    STDMETHOD(CommitChanges)(UINT32 OperationSet) PURE;                                        // [13]
    STDMETHOD_(void, GetPerformanceData)(XAUDIO2_PERFORMANCE_DATA_7* pPerfData) PURE;          // [14]
    STDMETHOD_(void, SetDebugConfiguration)(const XAUDIO2_DEBUG_CONFIGURATION_7* pDebugConfiguration,
                                            void* pReserved = nullptr) PURE;                   // [15]
};
