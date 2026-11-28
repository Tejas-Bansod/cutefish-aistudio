#pragma once

#include "core/model_manager.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace cutefish::aistudio {

struct ChatMessage
{
    std::string role;    // "system", "user", "assistant"
    std::string content;
};

struct CompletionRequest
{
    std::string model;
    std::vector<ChatMessage> messages;
    double temperature = 0.7;
    int maxTokens = 512;
    bool stream = false;
};

struct CompletionChunk
{
    std::string delta;
    bool done = false;
    std::string finishReason; // "stop", "length", "cancelled", "error"
    std::string error;
};

using TokenCallback = std::function<bool(const CompletionChunk& chunk)>; // return false to cancel

struct EngineStatus
{
    std::string backendName; // "llama.cpp" or "mock"
    std::string loadedModelId;
    std::string loadedModelPath;
    bool isLoaded = false;
    bool isGenerating = false;
    int contextLength = 4096;
    int threads = 4;
};

// Thread-safe inference engine wrapping llama.cpp (when enabled) or a built-in
// mock backend for offline/CI verification.
class InferenceEngine
{
public:
    InferenceEngine();
    ~InferenceEngine();

    InferenceEngine(const InferenceEngine&) = delete;
    InferenceEngine& operator=(const InferenceEngine&) = delete;

    bool loadModel(const std::string& modelId,
                   const std::string& modelPath,
                   std::string* errorOut = nullptr);
    bool loadModel(const std::string& modelId,
                   const std::string& modelPath,
                   const ModelSettings& settings,
                   std::string* errorOut = nullptr);
    void unloadModel();

    // Computes a normalized embedding vector for `text` (llama.cpp or deterministic mock).
    std::vector<float> embedText(const std::string& text, std::string* errorOut = nullptr);

    EngineStatus status() const;

    // Synchronous streaming generation (intended to be called on a worker thread).
    // Invokes onToken for each generated piece, and once more with done=true.
    void generateChat(const CompletionRequest& request, const TokenCallback& onToken);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace cutefish::aistudio
