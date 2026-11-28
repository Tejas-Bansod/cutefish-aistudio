#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

namespace cutefish::aistudio {

class DownloadManager;
class InferenceEngine;
class ModelManager;
class ModelRegistry;
class SpeechEngine;

// Lightweight OpenAI-compatible HTTP/1.1 + SSE server on localhost.
// Supports:
//   GET  /health
//   GET  /v1/models
//   GET  /v1/models/settings
//   POST /v1/models/settings
//   POST /v1/models/import
//   GET  /v1/hf/search?q=...&limit=...
//   GET  /v1/hf/files?repo=...
//   GET  /v1/downloads
//   POST /v1/downloads/{start,pause,resume,cancel}
//   POST /v1/chat/completions     (stream=false and stream=true SSE)
//   POST /v1/audio/transcriptions (JSON {"file":...} or raw 16-bit WAV body)
class HttpServer
{
public:
    HttpServer(ModelRegistry& registry,
               InferenceEngine& engine,
               SpeechEngine* speech = nullptr,
               ModelManager* manager = nullptr,
               DownloadManager* downloads = nullptr);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    bool start(const std::string& bindAddress = "127.0.0.1", uint16_t port = 11434, std::string* errorOut = nullptr);
    void stop();

    bool isRunning() const { return m_running.load(); }
    uint16_t port() const { return m_port; }

private:
    void acceptLoop();
    void handleClient(int clientFd);

    ModelRegistry& m_registry;
    InferenceEngine& m_engine;
    SpeechEngine* m_speech = nullptr;
    std::unique_ptr<SpeechEngine> m_ownedSpeech;
    ModelManager* m_manager = nullptr;
    std::unique_ptr<ModelManager> m_ownedManager;
    DownloadManager* m_downloads = nullptr;
    std::unique_ptr<DownloadManager> m_ownedDownloads;
    int m_listenFd = -1;
    uint16_t m_port = 0;
    std::atomic<bool> m_running{false};
    std::thread m_acceptThread;
};

} // namespace cutefish::aistudio
