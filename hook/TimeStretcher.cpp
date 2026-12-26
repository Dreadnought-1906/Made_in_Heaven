#include "TimeStretcher.h"
#include "SoundTouch.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr UINT32 MIN_OUTPUT_FRAMES = 16;
constexpr UINT32 RECV_CHUNK_FRAMES = 4096;

inline int16_t FloatToInt16(float v) {
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    return static_cast<int16_t>(std::lrintf(v * 32767.0f));
}

} // namespace

VoiceTimeStretcher::VoiceTimeStretcher()
    : st_(new soundtouch::SoundTouch()) {
}

VoiceTimeStretcher::~VoiceTimeStretcher() {
    delete st_;
    st_ = nullptr;
}

bool VoiceTimeStretcher::IsSupportedFormat(WORD formatTag, WORD bitsPerSample, UINT32 channels, UINT32 sampleRate) {
    if (channels == 0 || channels > 8 || sampleRate < 8000 || sampleRate > 192000) {
        return false;
    }
    if (formatTag == WAVE_FORMAT_PCM && bitsPerSample == 16) {
        return true;
    }
    if (formatTag == WAVE_FORMAT_IEEE_FLOAT && bitsPerSample == 32) {
        return true;
    }
    return false;
}

bool VoiceTimeStretcher::Configure(UINT32 sampleRate, UINT32 channels, WORD formatTag, WORD bitsPerSample) {
    if (!IsSupportedFormat(formatTag, bitsPerSample, channels, sampleRate)) {
        configured_ = false;
        return false;
    }

    if (configured_ &&
        sampleRate_ == sampleRate &&
        channels_ == channels &&
        formatTag_ == formatTag &&
        bitsPerSample_ == bitsPerSample) {
        return true;
    }

    sampleRate_ = sampleRate;
    channels_ = channels;
    formatTag_ = formatTag;
    bitsPerSample_ = bitsPerSample;
    lastTempo_ = 1.0f;

    st_->clear();
    st_->setSampleRate(sampleRate_);
    st_->setChannels(channels_);
    st_->setPitch(1.0);
    st_->setRate(1.0);
    st_->setTempo(1.0);

    // Low-latency real-time streaming tuning for visual novel speech (48kHz mono)
    st_->setSetting(SETTING_USE_AA_FILTER, 1);
    st_->setSetting(SETTING_USE_QUICKSEEK, 1);
    st_->setSetting(SETTING_SEQUENCE_MS, 28);
    st_->setSetting(SETTING_SEEKWINDOW_MS, 12);
    st_->setSetting(SETTING_OVERLAP_MS, 7);

    configured_ = true;
    return true;
}

void VoiceTimeStretcher::Clear() {
    if (st_) {
        st_->clear();
    }
    lastTempo_ = 1.0f;
}

void VoiceTimeStretcher::DrainSamples(std::vector<float>& outFloat) {
    outFloat.clear();
    scratchRecv_.resize(static_cast<size_t>(RECV_CHUNK_FRAMES) * channels_);

    for (;;) {
        UINT32 n = st_->receiveSamples(scratchRecv_.data(), RECV_CHUNK_FRAMES);
        if (n == 0) break;
        size_t sampleCount = static_cast<size_t>(n) * channels_;
        outFloat.insert(outFloat.end(), scratchRecv_.begin(), scratchRecv_.begin() + sampleCount);
    }
}

void VoiceTimeStretcher::EncodeFloatToBytes(const std::vector<float>& inFloat, std::vector<BYTE>& outBytes) const {
    if (inFloat.empty()) {
        outBytes.clear();
        return;
    }

    if (formatTag_ == WAVE_FORMAT_PCM && bitsPerSample_ == 16) {
        outBytes.resize(inFloat.size() * sizeof(int16_t));
        auto* dst = reinterpret_cast<int16_t*>(outBytes.data());
        for (size_t i = 0; i < inFloat.size(); ++i) {
            dst[i] = FloatToInt16(inFloat[i]);
        }
    } else if (formatTag_ == WAVE_FORMAT_IEEE_FLOAT && bitsPerSample_ == 32) {
        outBytes.resize(inFloat.size() * sizeof(float));
        std::memcpy(outBytes.data(), inFloat.data(), outBytes.size());
    } else {
        outBytes.clear();
    }
}

void VoiceTimeStretcher::AppendMinSilence(std::vector<BYTE>& outBytes) const {
    size_t bytesPerSample = (bitsPerSample_ / 8);
    size_t minBytes = static_cast<size_t>(MIN_OUTPUT_FRAMES) * channels_ * bytesPerSample;
    outBytes.assign(minBytes, 0);
}

bool VoiceTimeStretcher::ProcessChunk(const BYTE* inData,
                                      UINT32 inBytes,
                                      UINT32 playBegin,
                                      UINT32 playLength,
                                      bool flushAndReset,
                                      float tempo,
                                      std::vector<BYTE>& outBytes) {
    if (!configured_ || !st_ || !inData || inBytes == 0) {
        return false;
    }

    const UINT32 bytesPerSample = bitsPerSample_ / 8;
    const UINT32 frameBytes = channels_ * bytesPerSample;
    if (frameBytes == 0) return false;

    const UINT32 totalFrames = inBytes / frameBytes;
    if (totalFrames == 0) return false;

    UINT32 startFrame = (playBegin < totalFrames) ? playBegin : 0;
    UINT32 maxFrames = totalFrames - startFrame;
    UINT32 frameCount = (playLength > 0 && playLength <= maxFrames) ? playLength : maxFrames;
    if (frameCount == 0) return false;

    if (std::fabs(tempo - lastTempo_) > 0.001f) {
        st_->setTempo(static_cast<double>(tempo));
        lastTempo_ = tempo;
    }

    const size_t totalSamples = static_cast<size_t>(frameCount) * channels_;
    scratchIn_.resize(totalSamples);

    const BYTE* srcPtr = inData + static_cast<size_t>(startFrame) * frameBytes;
    if (formatTag_ == WAVE_FORMAT_PCM && bitsPerSample_ == 16) {
        const auto* src16 = reinterpret_cast<const int16_t*>(srcPtr);
        constexpr float inv32768 = 1.0f / 32768.0f;
        for (size_t i = 0; i < totalSamples; ++i) {
            scratchIn_[i] = static_cast<float>(src16[i]) * inv32768;
        }
    } else if (formatTag_ == WAVE_FORMAT_IEEE_FLOAT && bitsPerSample_ == 32) {
        std::memcpy(scratchIn_.data(), srcPtr, totalSamples * sizeof(float));
    } else {
        return false;
    }

    st_->putSamples(scratchIn_.data(), frameCount);
    if (flushAndReset) {
        st_->flush();
    }

    DrainSamples(scratchOut_);
    EncodeFloatToBytes(scratchOut_, outBytes);

    if (flushAndReset) {
        // CRITICAL: SoundTouch::flush() feeds silent padding via putSamples(), inflating
        // samplesExpectedOut. Always clear() right after draining on true end-of-stream.
        st_->clear();
        lastTempo_ = 1.0f;
    }

    // XAudio2 rejects 0-byte buffers and would skip OnBufferEnd callbacks.
    // On the very first chunk, SoundTouch may buffer initial frames before emitting output.
    if (outBytes.empty()) {
        AppendMinSilence(outBytes);
    }

    return true;
}

bool VoiceTimeStretcher::FlushPending(std::vector<BYTE>& outBytes) {
    if (!configured_ || !st_) {
        outBytes.clear();
        return false;
    }
    st_->flush();
    DrainSamples(scratchOut_);
    EncodeFloatToBytes(scratchOut_, outBytes);
    st_->clear();
    lastTempo_ = 1.0f;
    return !outBytes.empty();
}
