#include "core/speech_engine.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#ifdef CUTEFISH_AI_WITH_WHISPER
#include "whisper.h"
#endif

namespace fs = std::filesystem;

namespace cutefish::aistudio {

struct SpeechEngine::Impl
{
    mutable std::mutex mutex;
    std::string loadedModelPath;
    bool isLoaded = false;
    int threads = 4;

#ifdef CUTEFISH_AI_WITH_WHISPER
    whisper_context* ctx = nullptr;
#endif
};

namespace {

bool readWav16kMono(const std::string& path, std::vector<float>& out, std::string& err)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "Cannot open WAV file: " + path;
        return false;
    }

    char riff[12];
    if (!in.read(riff, 12) || std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        err = "Not a valid RIFF/WAVE file";
        return false;
    }

    uint16_t audioFormat = 0;
    uint16_t numChannels = 0;
    uint32_t sampleRate = 0;
    uint16_t bitsPerSample = 0;
    std::vector<int16_t> rawPcm;

    while (in.good()) {
        char chunkId[4];
        uint32_t chunkSize = 0;
        if (!in.read(chunkId, 4) || !in.read(reinterpret_cast<char*>(&chunkSize), 4))
            break;

        if (std::memcmp(chunkId, "fmt ", 4) == 0 && chunkSize >= 16) {
            in.read(reinterpret_cast<char*>(&audioFormat), 2);
            in.read(reinterpret_cast<char*>(&numChannels), 2);
            in.read(reinterpret_cast<char*>(&sampleRate), 4);
            in.seekg(6, std::ios::cur); // byteRate + blockAlign
            in.read(reinterpret_cast<char*>(&bitsPerSample), 2);
            if (chunkSize > 16)
                in.seekg(chunkSize - 16, std::ios::cur);
        } else if (std::memcmp(chunkId, "data", 4) == 0) {
            size_t samples = chunkSize / sizeof(int16_t);
            rawPcm.resize(samples);
            in.read(reinterpret_cast<char*>(rawPcm.data()), static_cast<std::streamsize>(samples * sizeof(int16_t)));
            break;
        } else {
            in.seekg(chunkSize, std::ios::cur);
        }
    }

    if (audioFormat != 1 || bitsPerSample != 16 || rawPcm.empty()) {
        err = "WAV must be 16-bit PCM";
        return false;
    }

    const uint16_t ch = numChannels == 0 ? 1 : numChannels;
    out.reserve(rawPcm.size() / ch);
    for (size_t i = 0; i + ch - 1 < rawPcm.size(); i += ch) {
        float sum = 0.0f;
        for (uint16_t c = 0; c < ch; ++c)
            sum += static_cast<float>(rawPcm[i + c]) / 32768.0f;
        out.push_back(sum / static_cast<float>(ch));
    }
    return true;
}

} // namespace

SpeechEngine::SpeechEngine()
    : m_impl(std::make_unique<Impl>())
{
    unsigned int hw = std::thread::hardware_concurrency();
    if (hw > 1)
        m_impl->threads = static_cast<int>(std::max(1u, hw / 2));
}

SpeechEngine::~SpeechEngine()
{
    unloadModel();
}

bool SpeechEngine::loadModel(const std::string& modelPath, std::string* errorOut)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);

#ifdef CUTEFISH_AI_WITH_WHISPER
    if (m_impl->ctx) {
        whisper_free(m_impl->ctx);
        m_impl->ctx = nullptr;
    }
    whisper_context_params cparams = whisper_context_default_params();
    m_impl->ctx = whisper_init_from_file_with_params(modelPath.c_str(), cparams);
    if (!m_impl->ctx) {
        if (errorOut)
            *errorOut = "whisper_init_from_file_with_params failed for: " + modelPath;
        m_impl->isLoaded = false;
        return false;
    }
#else
    std::error_code ec;
    if (!modelPath.empty() && modelPath.rfind("mock", 0) != 0 && !fs::exists(modelPath, ec)) {
        if (errorOut)
            *errorOut = "Whisper model file does not exist: " + modelPath;
        return false;
    }
#endif

    m_impl->loadedModelPath = modelPath;
    m_impl->isLoaded = true;
    return true;
}

void SpeechEngine::unloadModel()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
#ifdef CUTEFISH_AI_WITH_WHISPER
    if (m_impl->ctx) {
        whisper_free(m_impl->ctx);
        m_impl->ctx = nullptr;
    }
#endif
    m_impl->loadedModelPath.clear();
    m_impl->isLoaded = false;
}

SpeechStatus SpeechEngine::status() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    SpeechStatus st;
#ifdef CUTEFISH_AI_WITH_WHISPER
    st.backendName = "whisper.cpp";
#else
    st.backendName = "mock";
#endif
    st.loadedModelPath = m_impl->loadedModelPath;
    st.isLoaded = m_impl->isLoaded;
    st.threads = m_impl->threads;
    return st;
}

TranscriptionResult SpeechEngine::transcribePcm(const std::vector<float>& pcm16k, const std::string& language)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (pcm16k.empty())
        return {false, "", language, "Empty audio buffer"};

#ifdef CUTEFISH_AI_WITH_WHISPER
    if (!m_impl->isLoaded || !m_impl->ctx)
        return {false, "", language, "No whisper model loaded"};

    whisper_full_params wparams = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    wparams.n_threads = m_impl->threads;
    wparams.language = language.empty() ? "auto" : language.c_str();
    wparams.print_progress = false;
    wparams.print_realtime = false;

    if (whisper_full(m_impl->ctx, wparams, pcm16k.data(), static_cast<int>(pcm16k.size())) != 0)
        return {false, "", language, "whisper_full failed"};

    std::string text;
    const int nSegments = whisper_full_n_segments(m_impl->ctx);
    for (int i = 0; i < nSegments; ++i)
        text += whisper_full_get_segment_text(m_impl->ctx, i);

    return {true, text, language, ""};
#else
    return {true,
            "[cutefish-aistudiod mock whisper] Received " + std::to_string(pcm16k.size()) +
                " PCM samples. Rebuild with -DENABLE_WHISPER_CPP=ON for real STT.",
            language,
            ""};
#endif
}

TranscriptionResult SpeechEngine::transcribeWavFile(const std::string& wavPath, const std::string& language)
{
    std::vector<float> pcm;
    std::string err;
    if (!readWav16kMono(wavPath, pcm, err))
        return {false, "", language, err};
    return transcribePcm(pcm, language);
}

} // namespace cutefish::aistudio
