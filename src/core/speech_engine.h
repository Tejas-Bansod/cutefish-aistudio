#pragma once

#include <memory>
#include <string>
#include <vector>

namespace cutefish::aistudio {

struct SpeechStatus
{
    std::string backendName; // "whisper.cpp" or "mock"
    std::string loadedModelPath;
    bool isLoaded = false;
    int threads = 4;
};

struct TranscriptionResult
{
    bool ok = false;
    std::string text;
    std::string language;
    std::string error;
};

// Thread-safe speech-to-text engine wrapping whisper.cpp (when enabled) or a
// built-in mock backend for offline/CI verification.
class SpeechEngine
{
public:
    SpeechEngine();
    ~SpeechEngine();

    SpeechEngine(const SpeechEngine&) = delete;
    SpeechEngine& operator=(const SpeechEngine&) = delete;

    bool loadModel(const std::string& modelPath, std::string* errorOut = nullptr);
    void unloadModel();
    SpeechStatus status() const;

    // Transcribes 16 kHz mono float32 PCM samples.
    TranscriptionResult transcribePcm(const std::vector<float>& pcm16k, const std::string& language = "en");

    // Transcribes a 16-bit PCM WAV file (16 kHz mono or resampled/converted).
    TranscriptionResult transcribeWavFile(const std::string& wavPath, const std::string& language = "en");

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace cutefish::aistudio
