#pragma once

#include <windows.h>
#include <mmreg.h>
#include <cstdint>
#include <vector>

namespace soundtouch {
class SoundTouch;
}

class VoiceTimeStretcher {
public:
    VoiceTimeStretcher();
    ~VoiceTimeStretcher();

    VoiceTimeStretcher(const VoiceTimeStretcher&) = delete;
    VoiceTimeStretcher& operator=(const VoiceTimeStretcher&) = delete;

    // Supported formats: 16-bit PCM or 32-bit IEEE float PCM
    static bool IsSupportedFormat(WORD formatTag, WORD bitsPerSample, UINT32 channels, UINT32 sampleRate);

    bool Configure(UINT32 sampleRate, UINT32 channels, WORD formatTag, WORD bitsPerSample);
    void Clear();

    // Processes one XAudio2 buffer chunk and writes stretched PCM into outBytes.
    // Set flushAndReset=true ONLY on the true final chunk of a stream; it flushes
    // remaining samples and clears SoundTouch state immediately afterward so
    // samplesExpectedOut never accumulates across chunks.
    // Returns false only if input/format is unsupported (caller should pass original buffer).
    bool ProcessChunk(const BYTE* inData,
                      UINT32 inBytes,
                      UINT32 playBegin,
                      UINT32 playLength,
                      bool flushAndReset,
                      float tempo,
                      std::vector<BYTE>& outBytes);

    // Flushes any remaining samples buffered inside SoundTouch and clears state (e.g. on Discontinuity).
    bool FlushPending(std::vector<BYTE>& outBytes);

    bool IsConfigured() const { return configured_; }

private:
    void DrainSamples(std::vector<float>& outFloat);
    void EncodeFloatToBytes(const std::vector<float>& inFloat, std::vector<BYTE>& outBytes) const;
    void AppendMinSilence(std::vector<BYTE>& outBytes) const;

    soundtouch::SoundTouch* st_ = nullptr;
    bool configured_ = false;
    UINT32 sampleRate_ = 0;
    UINT32 channels_ = 0;
    WORD formatTag_ = 0;
    WORD bitsPerSample_ = 0;
    float lastTempo_ = 1.0f;

    std::vector<float> scratchIn_;
    std::vector<float> scratchOut_;
    std::vector<float> scratchRecv_;
};
