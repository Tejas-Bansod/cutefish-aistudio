#include "core/inference_engine.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <thread>

#ifdef CUTEFISH_AI_WITH_LLAMA
#include "llama.h"
#endif

namespace fs = std::filesystem;

namespace cutefish::aistudio {

struct InferenceEngine::Impl
{
    mutable std::mutex mutex;
    std::string loadedModelId;
    std::string loadedModelPath;
    bool isLoaded = false;
    std::atomic<bool> isGenerating{false};
    int contextLength = 4096;
    int threads = 4;

#ifdef CUTEFISH_AI_WITH_LLAMA
    llama_model* model = nullptr;
    llama_context* ctx = nullptr;
#endif
};

InferenceEngine::InferenceEngine()
    : m_impl(std::make_unique<Impl>())
{
    unsigned int hw = std::thread::hardware_concurrency();
    if (hw > 1)
        m_impl->threads = static_cast<int>(std::max(1u, hw / 2));
#ifdef CUTEFISH_AI_WITH_LLAMA
    llama_backend_init();
#endif
}

InferenceEngine::~InferenceEngine()
{
    unloadModel();
#ifdef CUTEFISH_AI_WITH_LLAMA
    llama_backend_free();
#endif
}

bool InferenceEngine::loadModel(const std::string& modelId, const std::string& modelPath, std::string* errorOut)
{
    return loadModel(modelId, modelPath, ModelSettings{}, errorOut);
}

bool InferenceEngine::loadModel(const std::string& modelId,
                                const std::string& modelPath,
                                const ModelSettings& settings,
                                std::string* errorOut)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);

    if (settings.contextLength > 0)
        m_impl->contextLength = settings.contextLength;
    if (settings.threads > 0)
        m_impl->threads = settings.threads;

#ifdef CUTEFISH_AI_WITH_LLAMA
    if (m_impl->ctx) {
        llama_free(m_impl->ctx);
        m_impl->ctx = nullptr;
    }
    if (m_impl->model) {
        llama_model_free(m_impl->model);
        m_impl->model = nullptr;
    }

    llama_model_params mparams = llama_model_default_params();
    mparams.n_gpu_layers = settings.gpuLayers;
    m_impl->model = llama_model_load_from_file(modelPath.c_str(), mparams);
    if (!m_impl->model) {
        if (errorOut)
            *errorOut = "llama_model_load_from_file failed for: " + modelPath;
        m_impl->isLoaded = false;
        return false;
    }

    llama_context_params cparams = llama_context_default_params();
    cparams.n_ctx = static_cast<uint32_t>(m_impl->contextLength);
    cparams.n_threads = m_impl->threads;
    cparams.n_threads_batch = m_impl->threads;

    m_impl->ctx = llama_init_from_model(m_impl->model, cparams);
    if (!m_impl->ctx) {
        llama_model_free(m_impl->model);
        m_impl->model = nullptr;
        if (errorOut)
            *errorOut = "llama_init_from_model failed";
        m_impl->isLoaded = false;
        return false;
    }
#else
    // In mock mode, allow loading either a real file or a virtual "mock-*" model id.
    std::error_code ec;
    if (!modelPath.empty() && modelId.rfind("mock", 0) != 0 && !fs::exists(modelPath, ec)) {
        if (errorOut)
            *errorOut = "Model file does not exist: " + modelPath;
        return false;
    }
#endif

    m_impl->loadedModelId = modelId;
    m_impl->loadedModelPath = modelPath;
    m_impl->isLoaded = true;
    return true;
}

void InferenceEngine::unloadModel()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
#ifdef CUTEFISH_AI_WITH_LLAMA
    if (m_impl->ctx) {
        llama_free(m_impl->ctx);
        m_impl->ctx = nullptr;
    }
    if (m_impl->model) {
        llama_model_free(m_impl->model);
        m_impl->model = nullptr;
    }
#endif
    m_impl->loadedModelId.clear();
    m_impl->loadedModelPath.clear();
    m_impl->isLoaded = false;
}

EngineStatus InferenceEngine::status() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    EngineStatus st;
#ifdef CUTEFISH_AI_WITH_LLAMA
    st.backendName = "llama.cpp";
#else
    st.backendName = "mock";
#endif
    st.loadedModelId = m_impl->loadedModelId;
    st.loadedModelPath = m_impl->loadedModelPath;
    st.isLoaded = m_impl->isLoaded;
    st.isGenerating = m_impl->isGenerating.load();
    st.contextLength = m_impl->contextLength;
    st.threads = m_impl->threads;
    return st;
}

void InferenceEngine::generateChat(const CompletionRequest& request, const TokenCallback& onToken)
{
    if (!onToken)
        return;

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->isGenerating.store(true);
    struct ResetGen {
        std::atomic<bool>& flag;
        ~ResetGen() { flag.store(false); }
    } reset{m_impl->isGenerating};

    std::string lastUserMsg;
    for (auto it = request.messages.rbegin(); it != request.messages.rend(); ++it) {
        if (it->role == "user") {
            lastUserMsg = it->content;
            break;
        }
    }

#ifdef CUTEFISH_AI_WITH_LLAMA
    if (!m_impl->isLoaded || !m_impl->model || !m_impl->ctx) {
        onToken(CompletionChunk{"", true, "error", "No model loaded"});
        return;
    }

    // Format prompt with simple ChatML-style fallback
    std::ostringstream prompt;
    for (const auto& msg : request.messages) {
        prompt << "<|im_start|>" << msg.role << "\n" << msg.content << "<|im_end|>\n";
    }
    prompt << "<|im_start|>assistant\n";
    const std::string promptStr = prompt.str();

    const llama_vocab* vocab = llama_model_get_vocab(m_impl->model);
    const int nPrompt = -llama_tokenize(vocab, promptStr.c_str(), static_cast<int32_t>(promptStr.size()), nullptr, 0, true, true);
    if (nPrompt <= 0) {
        onToken(CompletionChunk{"", true, "error", "Tokenization failed"});
        return;
    }

    std::vector<llama_token> tokens(static_cast<size_t>(nPrompt));
    if (llama_tokenize(vocab, promptStr.c_str(), static_cast<int32_t>(promptStr.size()), tokens.data(), nPrompt, true, true) < 0) {
        onToken(CompletionChunk{"", true, "error", "Tokenization failed"});
        return;
    }

    llama_memory_clear(llama_get_memory(m_impl->ctx), true);

    llama_batch batch = llama_batch_get_one(tokens.data(), static_cast<int32_t>(tokens.size()));
    if (llama_decode(m_impl->ctx, batch) != 0) {
        onToken(CompletionChunk{"", true, "error", "llama_decode failed on prompt"});
        return;
    }

    llama_sampler* sampler = llama_sampler_chain_init(llama_sampler_chain_default_params());
    llama_sampler_chain_add(sampler, llama_sampler_init_temp(static_cast<float>(request.temperature)));
    llama_sampler_chain_add(sampler, llama_sampler_init_dist(LLAMA_DEFAULT_SEED));

    int generated = 0;
    std::string finishReason = "length";
    while (generated < request.maxTokens) {
        llama_token newToken = llama_sampler_sample(sampler, m_impl->ctx, -1);
        if (llama_vocab_is_eog(vocab, newToken)) {
            finishReason = "stop";
            break;
        }

        char buf[256];
        int n = llama_token_to_piece(vocab, newToken, buf, sizeof(buf), 0, true);
        if (n > 0) {
            if (!onToken(CompletionChunk{std::string(buf, static_cast<size_t>(n)), false, "", ""})) {
                finishReason = "cancelled";
                break;
            }
        }

        llama_batch nextBatch = llama_batch_get_one(&newToken, 1);
        if (llama_decode(m_impl->ctx, nextBatch) != 0) {
            finishReason = "error";
            break;
        }
        ++generated;
    }

    llama_sampler_free(sampler);
    onToken(CompletionChunk{"", true, finishReason, ""});
#else
    const std::string activeModel = m_impl->isLoaded ? m_impl->loadedModelId
        : (request.model.empty() ? std::string("mock-cutefish-local") : request.model);

    std::string reply = "[cutefish-aistudiod mock:" + activeModel + "] Received: \"" + lastUserMsg +
        "\". Rebuild with -DENABLE_LLAMA_CPP=ON and a .gguf model for real local inference.";

    std::istringstream words(reply);
    std::string word;
    bool first = true;
    while (words >> word) {
        std::string piece = first ? word : (" " + word);
        first = false;
        if (!onToken(CompletionChunk{piece, false, "", ""})) {
            onToken(CompletionChunk{"", true, "cancelled", ""});
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    onToken(CompletionChunk{"", true, "stop", ""});
#endif
}

std::vector<float> InferenceEngine::embedText(const std::string& text, std::string* errorOut)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (text.empty()) {
        if (errorOut)
            *errorOut = "Input text is empty";
        return {};
    }

#ifdef CUTEFISH_AI_WITH_LLAMA
    if (m_impl->isLoaded && m_impl->model && m_impl->ctx) {
        const llama_vocab* vocab = llama_model_get_vocab(m_impl->model);
        const int nPrompt = -llama_tokenize(vocab, text.c_str(), static_cast<int32_t>(text.size()), nullptr, 0, true, true);
        if (nPrompt > 0) {
            std::vector<llama_token> tokens(static_cast<size_t>(nPrompt));
            if (llama_tokenize(vocab, text.c_str(), static_cast<int32_t>(text.size()), tokens.data(), nPrompt, true, true) >= 0) {
                llama_memory_clear(llama_get_memory(m_impl->ctx), true);
                llama_set_embeddings(m_impl->ctx, true);
                llama_batch batch = llama_batch_get_one(tokens.data(), static_cast<int32_t>(tokens.size()));
                if (llama_decode(m_impl->ctx, batch) == 0) {
                    const float* emb = llama_get_embeddings_seq(m_impl->ctx, 0);
                    if (!emb)
                        emb = llama_get_embeddings(m_impl->ctx);
                    if (emb) {
                        const int nEmbd = llama_model_n_embd(m_impl->model);
                        std::vector<float> out(emb, emb + nEmbd);
                        llama_set_embeddings(m_impl->ctx, false);
                        return out;
                    }
                }
                llama_set_embeddings(m_impl->ctx, false);
            }
        }
    }
#endif

    // Deterministic 64-dim normalized hash embedding fallback (for mock/offline mode).
    constexpr size_t kDim = 64;
    std::vector<float> vec(kDim, 0.0f);
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ULL;
        vec[h % kDim] += 1.0f;
    }
    double norm = 0.0;
    for (float v : vec)
        norm += static_cast<double>(v) * v;
    if (norm > 0.0) {
        float inv = static_cast<float>(1.0 / std::sqrt(norm));
        for (float& v : vec)
            v *= inv;
    }
    return vec;
}

} // namespace cutefish::aistudio
