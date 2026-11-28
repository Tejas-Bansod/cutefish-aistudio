#include "core/http_server.h"

#include "core/download_manager.h"
#include "core/huggingface_client.h"
#include "core/inference_engine.h"
#include "core/model_manager.h"
#include "core/model_registry.h"
#include "core/speech_engine.h"

#include "base/json.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <sstream>
#include <string>

namespace json = cutefish::base::json;

namespace cutefish::aistudio {

namespace {

bool sendAll(int fd, std::string_view data)
{
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

void sendJsonResponse(int fd, int statusCode, const std::string& statusText, const json::Value& body)
{
    std::string payload = body.serialize(true);
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << statusCode << " " << statusText << "\r\n"
        << "Content-Type: application/json\r\n"
        << "Content-Length: " << payload.size() << "\r\n"
        << "Connection: close\r\n"
        << "Access-Control-Allow-Origin: *\r\n\r\n";
    sendAll(fd, hdr.str());
    sendAll(fd, payload);
}

int64_t unixTimestamp()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

struct HttpRequest
{
    std::string method;
    std::string path;
    std::string query;
    std::string body;
};

std::string queryParam(const std::string& query, const std::string& key)
{
    std::istringstream ss(query);
    std::string pair;
    while (std::getline(ss, pair, '&')) {
        size_t eq = pair.find('=');
        if (eq != std::string::npos && pair.substr(0, eq) == key)
            return pair.substr(eq + 1);
    }
    return {};
}

bool readHttpRequest(int fd, HttpRequest& req)
{
    std::string buffer;
    char chunk[4096];
    size_t headerEnd = std::string::npos;
    size_t contentLength = 0;

    while (true) {
        ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            break;
        }
        buffer.append(chunk, static_cast<size_t>(n));
        if (headerEnd == std::string::npos) {
            headerEnd = buffer.find("\r\n\r\n");
            if (headerEnd != std::string::npos) {
                std::string headers = buffer.substr(0, headerEnd);
                std::string lower = headers;
                std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                size_t clPos = lower.find("content-length:");
                if (clPos != std::string::npos) {
                    size_t lineEnd = lower.find("\r\n", clPos);
                    std::string val = lower.substr(clPos + 15, lineEnd == std::string::npos ? std::string::npos : lineEnd - (clPos + 15));
                    try {
                        contentLength = static_cast<size_t>(std::stoul(val));
                    } catch (...) {
                        contentLength = 0;
                    }
                }
            }
        }
        if (headerEnd != std::string::npos) {
            size_t totalNeeded = headerEnd + 4 + contentLength;
            if (buffer.size() >= totalNeeded)
                break;
        }
        if (buffer.size() > 8 * 1024 * 1024)
            return false;
    }

    if (headerEnd == std::string::npos)
        return false;

    size_t firstLineEnd = buffer.find("\r\n");
    std::istringstream lineStream(buffer.substr(0, firstLineEnd));
    lineStream >> req.method >> req.path;
    size_t qPos = req.path.find('?');
    if (qPos != std::string::npos) {
        req.query = req.path.substr(qPos + 1);
        req.path = req.path.substr(0, qPos);
    }

    req.body = buffer.substr(headerEnd + 4, contentLength);
    return !req.method.empty() && !req.path.empty();
}

} // namespace

HttpServer::HttpServer(ModelRegistry& registry,
                       InferenceEngine& engine,
                       SpeechEngine* speech,
                       ModelManager* manager,
                       DownloadManager* downloads)
    : m_registry(registry)
    , m_engine(engine)
    , m_speech(speech)
    , m_manager(manager)
    , m_downloads(downloads)
{
    if (!m_speech) {
        m_ownedSpeech = std::make_unique<SpeechEngine>();
        m_speech = m_ownedSpeech.get();
    }
    if (!m_manager) {
        m_ownedManager = std::make_unique<ModelManager>(m_registry.modelsDir());
        m_manager = m_ownedManager.get();
    }
    if (!m_downloads) {
        m_ownedDownloads = std::make_unique<DownloadManager>(*m_manager);
        m_downloads = m_ownedDownloads.get();
    }
}

HttpServer::~HttpServer()
{
    stop();
}

bool HttpServer::start(const std::string& bindAddress, uint16_t port, std::string* errorOut)
{
    if (m_running.load())
        return true;

    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        if (errorOut)
            *errorOut = std::strerror(errno);
        return false;
    }

    int reuse = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, bindAddress.c_str(), &addr.sin_addr) != 1) {
        ::close(fd);
        if (errorOut)
            *errorOut = "Invalid bind address: " + bindAddress;
        return false;
    }

    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        if (errorOut)
            *errorOut = std::string("bind failed: ") + std::strerror(errno);
        ::close(fd);
        return false;
    }

    socklen_t len = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0)
        m_port = ntohs(addr.sin_port);
    else
        m_port = port;

    if (::listen(fd, 32) != 0) {
        if (errorOut)
            *errorOut = std::string("listen failed: ") + std::strerror(errno);
        ::close(fd);
        return false;
    }

    m_listenFd = fd;
    m_running.store(true);
    m_acceptThread = std::thread(&HttpServer::acceptLoop, this);
    return true;
}

void HttpServer::stop()
{
    if (!m_running.exchange(false))
        return;
    if (m_listenFd >= 0) {
        ::shutdown(m_listenFd, SHUT_RDWR);
        ::close(m_listenFd);
        m_listenFd = -1;
    }
    if (m_acceptThread.joinable())
        m_acceptThread.join();
}

void HttpServer::acceptLoop()
{
    while (m_running.load()) {
        int clientFd = ::accept(m_listenFd, nullptr, nullptr);
        if (clientFd < 0) {
            if (!m_running.load())
                break;
            if (errno == EINTR)
                continue;
            break;
        }
        std::thread(&HttpServer::handleClient, this, clientFd).detach();
    }
}

void HttpServer::handleClient(int clientFd)
{
    HttpRequest req;
    if (!readHttpRequest(clientFd, req)) {
        ::close(clientFd);
        return;
    }

    if (req.method == "OPTIONS") {
        sendAll(clientFd,
                "HTTP/1.1 204 No Content\r\n"
                "Access-Control-Allow-Origin: *\r\n"
                "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                "Access-Control-Allow-Headers: Content-Type, Authorization\r\n"
                "Connection: close\r\n\r\n");
        ::close(clientFd);
        return;
    }

    if (req.method == "GET" && req.path == "/health") {
        EngineStatus st = m_engine.status();
        SpeechStatus sst = m_speech->status();
        json::Value body = json::Value::object({
            {"status", "ok"},
            {"backend", st.backendName},
            {"speech_backend", sst.backendName},
            {"loaded", st.isLoaded},
            {"model", st.loadedModelId},
        });
        sendJsonResponse(clientFd, 200, "OK", body);
        ::close(clientFd);
        return;
    }

    if (req.method == "POST" && req.path == "/v1/audio/transcriptions") {
        TranscriptionResult tres;
        if (req.body.size() >= 4 && req.body.compare(0, 4, "RIFF") == 0) {
            // Raw 16-bit PCM WAV body: parse 16-bit samples after "data" chunk.
            size_t dataPos = req.body.find("data");
            if (dataPos != std::string::npos && dataPos + 8 <= req.body.size()) {
                size_t pcmBytes = req.body.size() - (dataPos + 8);
                size_t sampleCount = pcmBytes / sizeof(int16_t);
                std::vector<float> pcm(sampleCount);
                const auto* raw = reinterpret_cast<const int16_t*>(req.body.data() + dataPos + 8);
                for (size_t i = 0; i < sampleCount; ++i)
                    pcm[i] = static_cast<float>(raw[i]) / 32768.0f;
                tres = m_speech->transcribePcm(pcm, "en");
            } else {
                tres = {false, "", "en", "Malformed WAV payload"};
            }
        } else if (auto parsed = json::Value::parse(req.body); parsed && parsed->isObject()) {
            std::string file = (*parsed)["file"].toString();
            std::string lang = (*parsed)["language"].toString("en");
            if (!file.empty()) {
                tres = m_speech->transcribeWavFile(file, lang);
            } else {
                std::vector<float> samples;
                for (const auto& v : (*parsed)["pcm"].toArray())
                    samples.push_back(static_cast<float>(v.toDouble(0.0)));
                tres = m_speech->transcribePcm(samples, lang);
            }
        } else {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", "Expected WAV body or JSON {file, language}"}})},
            }));
            ::close(clientFd);
            return;
        }

        if (!tres.ok) {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", tres.error}})},
            }));
            ::close(clientFd);
            return;
        }
        sendJsonResponse(clientFd, 200, "OK", json::Value::object({
            {"text", tres.text},
            {"language", tres.language},
        }));
        ::close(clientFd);
        return;
    }

    if (req.method == "GET" && req.path == "/v1/models") {
        EngineStatus st = m_engine.status();
        json::Value::Array data;
        for (const auto& m : m_manager->listModels()) {
            data.push_back(json::Value::object({
                {"id", m.id},
                {"object", "model"},
                {"owned_by", "cutefish-aistudio"},
                {"kind", ModelManager::kindToString(m.kind)},
                {"quantization", m.quantization},
                {"size_bytes", static_cast<int64_t>(m.sizeBytes)},
                {"valid_gguf", m.validGgufHeader},
                {"loaded", st.isLoaded && st.loadedModelId == m.id},
                {"settings", json::Value::object({
                    {"context_length", m.settings.contextLength},
                    {"threads", m.settings.threads},
                    {"gpu_layers", m.settings.gpuLayers},
                    {"temperature", m.settings.temperature},
                    {"top_p", m.settings.topP},
                })},
            }));
        }
        if (data.empty()) {
            data.push_back(json::Value::object({
                {"id", st.isLoaded ? st.loadedModelId : "mock-cutefish-local"},
                {"object", "model"},
                {"owned_by", "cutefish-aistudio"},
                {"kind", "llm"},
                {"loaded", st.isLoaded},
            }));
        }
        sendJsonResponse(clientFd, 200, "OK", json::Value::object({
            {"object", "list"},
            {"models_dir", m_manager->rootDir()},
            {"data", std::move(data)},
        }));
        ::close(clientFd);
        return;
    }

    if (req.method == "GET" && req.path == "/v1/models/settings") {
        ModelSettings def = m_manager->getModelSettings("");
        sendJsonResponse(clientFd, 200, "OK", json::Value::object({
            {"models_dir", m_manager->rootDir()},
            {"default_llm", m_manager->defaultModel(ModelKind::Llm)},
            {"default_whisper", m_manager->defaultModel(ModelKind::Whisper)},
            {"defaults", json::Value::object({
                {"context_length", def.contextLength},
                {"threads", def.threads},
                {"gpu_layers", def.gpuLayers},
                {"temperature", def.temperature},
                {"top_p", def.topP},
            })},
        }));
        ::close(clientFd);
        return;
    }

    if (req.method == "POST" && req.path == "/v1/models/settings") {
        auto parsed = json::Value::parse(req.body);
        if (!parsed || !parsed->isObject()) {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", "Invalid JSON body"}})},
            }));
            ::close(clientFd);
            return;
        }
        std::string modelId = (*parsed)["model"].toString();
        ModelSettings ms = m_manager->getModelSettings(modelId);
        if (parsed->contains("context_length"))
            ms.contextLength = static_cast<int>((*parsed)["context_length"].toInt(ms.contextLength));
        if (parsed->contains("threads"))
            ms.threads = static_cast<int>((*parsed)["threads"].toInt(ms.threads));
        if (parsed->contains("gpu_layers"))
            ms.gpuLayers = static_cast<int>((*parsed)["gpu_layers"].toInt(ms.gpuLayers));
        if (parsed->contains("temperature"))
            ms.temperature = (*parsed)["temperature"].toDouble(ms.temperature);
        if (parsed->contains("top_p"))
            ms.topP = (*parsed)["top_p"].toDouble(ms.topP);
        if (parsed->contains("system_prompt"))
            ms.systemPrompt = (*parsed)["system_prompt"].toString(ms.systemPrompt);
        m_manager->setModelSettings(modelId, ms);
        sendJsonResponse(clientFd, 200, "OK", json::Value::object({{"ok", true}}));
        ::close(clientFd);
        return;
    }

    if (req.method == "POST" && req.path == "/v1/models/import") {
        auto parsed = json::Value::parse(req.body);
        if (!parsed || !parsed->isObject()) {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", "Invalid JSON body"}})},
            }));
            ::close(clientFd);
            return;
        }
        std::string path = (*parsed)["path"].toString();
        ModelKind kind = ModelManager::stringToKind((*parsed)["kind"].toString("llm"));
        std::string idOut, errOut;
        if (!m_manager->importModel(path, kind, &idOut, &errOut)) {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", errOut}})},
            }));
            ::close(clientFd);
            return;
        }
        sendJsonResponse(clientFd, 200, "OK", json::Value::object({{"ok", true}, {"id", idOut}}));
        ::close(clientFd);
        return;
    }

    if (req.method == "GET" && req.path == "/v1/hf/search") {
        std::string q = queryParam(req.query, "q");
        int limit = 20;
        if (std::string l = queryParam(req.query, "limit"); !l.empty()) {
            try {
                limit = std::stoi(l);
            } catch (...) {
            }
        }
        HuggingFaceClient hf;
        std::string err;
        auto results = hf.searchModels(q, true, limit, &err);
        if (!err.empty()) {
            sendJsonResponse(clientFd, 502, "Bad Gateway", json::Value::object({
                {"error", json::Value::object({{"message", err}})},
            }));
            ::close(clientFd);
            return;
        }
        json::Value::Array arr;
        for (const auto& m : results) {
            arr.push_back(json::Value::object({
                {"id", m.id},
                {"downloads", m.downloads},
                {"likes", m.likes},
                {"pipeline_tag", m.pipelineTag},
            }));
        }
        sendJsonResponse(clientFd, 200, "OK", json::Value::object({{"data", std::move(arr)}}));
        ::close(clientFd);
        return;
    }

    if (req.method == "GET" && req.path == "/v1/hf/files") {
        std::string repo = queryParam(req.query, "repo");
        if (repo.empty()) {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", "Missing ?repo=<id>"}})},
            }));
            ::close(clientFd);
            return;
        }
        HuggingFaceClient hf;
        std::string err;
        auto files = hf.listModelFiles(repo, true, &err);
        if (!err.empty()) {
            sendJsonResponse(clientFd, 502, "Bad Gateway", json::Value::object({
                {"error", json::Value::object({{"message", err}})},
            }));
            ::close(clientFd);
            return;
        }
        json::Value::Array arr;
        for (const auto& f : files) {
            arr.push_back(json::Value::object({
                {"filename", f.filename},
                {"size_bytes", static_cast<int64_t>(f.sizeBytes)},
                {"download_url", f.downloadUrl},
            }));
        }
        sendJsonResponse(clientFd, 200, "OK", json::Value::object({{"data", std::move(arr)}}));
        ::close(clientFd);
        return;
    }

    if (req.method == "GET" && req.path == "/v1/downloads") {
        json::Value::Array arr;
        for (const auto& t : m_downloads->listTasks()) {
            arr.push_back(json::Value::object({
                {"id", t.id},
                {"repo_id", t.repoId},
                {"file_name", t.fileName},
                {"kind", ModelManager::kindToString(t.kind)},
                {"state", DownloadManager::stateToString(t.state)},
                {"downloaded_bytes", static_cast<int64_t>(t.downloadedBytes)},
                {"total_bytes", static_cast<int64_t>(t.totalBytes)},
                {"progress", t.progress()},
                {"speed_bps", t.speedBytesPerSec},
                {"error", t.error},
            }));
        }
        sendJsonResponse(clientFd, 200, "OK", json::Value::object({{"data", std::move(arr)}}));
        ::close(clientFd);
        return;
    }

    if (req.method == "POST" && req.path == "/v1/downloads/start") {
        auto parsed = json::Value::parse(req.body);
        if (!parsed || !parsed->isObject()) {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", "Invalid JSON body"}})},
            }));
            ::close(clientFd);
            return;
        }
        std::string url = (*parsed)["url"].toString();
        std::string file = (*parsed)["file"].toString();
        std::string repo = (*parsed)["repo"].toString();
        ModelKind kind = ModelManager::stringToKind((*parsed)["kind"].toString("llm"));
        uint64_t total = static_cast<uint64_t>((*parsed)["total_bytes"].toInt(0));
        if (url.empty() || file.empty()) {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", "Missing url or file"}})},
            }));
            ::close(clientFd);
            return;
        }
        std::string id = m_downloads->startDownload(url, file, kind, repo, total);
        sendJsonResponse(clientFd, 200, "OK", json::Value::object({{"ok", true}, {"id", id}}));
        ::close(clientFd);
        return;
    }

    if (req.method == "POST" &&
        (req.path == "/v1/downloads/pause" || req.path == "/v1/downloads/resume" || req.path == "/v1/downloads/cancel")) {
        auto parsed = json::Value::parse(req.body);
        std::string id = (parsed && parsed->isObject()) ? (*parsed)["id"].toString() : "";
        bool ok = false;
        if (req.path == "/v1/downloads/pause")
            ok = m_downloads->pause(id);
        else if (req.path == "/v1/downloads/resume")
            ok = m_downloads->resume(id);
        else
            ok = m_downloads->cancel(id);
        sendJsonResponse(clientFd, ok ? 200 : 404, ok ? "OK" : "Not Found", json::Value::object({{"ok", ok}}));
        ::close(clientFd);
        return;
    }

    if (req.method == "POST" && req.path == "/v1/embeddings") {
        auto parsed = json::Value::parse(req.body);
        if (!parsed || !parsed->isObject()) {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", "Invalid JSON body"}})},
            }));
            ::close(clientFd);
            return;
        }
        std::vector<std::string> inputs;
        const auto& inp = (*parsed)["input"];
        if (inp.isString()) {
            inputs.push_back(inp.toString());
        } else if (inp.isArray()) {
            for (const auto& item : inp.toArray()) {
                if (item.isString())
                    inputs.push_back(item.toString());
            }
        }
        if (inputs.empty()) {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", "Missing 'input'"}})},
            }));
            ::close(clientFd);
            return;
        }
        json::Value::Array data;
        for (size_t i = 0; i < inputs.size(); ++i) {
            auto vec = m_engine.embedText(inputs[i]);
            json::Value::Array embArr;
            embArr.reserve(vec.size());
            for (float v : vec)
                embArr.push_back(static_cast<double>(v));
            data.push_back(json::Value::object({
                {"object", "embedding"},
                {"index", static_cast<int64_t>(i)},
                {"embedding", std::move(embArr)},
            }));
        }
        sendJsonResponse(clientFd, 200, "OK", json::Value::object({
            {"object", "list"},
            {"data", std::move(data)},
            {"model", (*parsed)["model"].toString("cutefish-local")},
        }));
        ::close(clientFd);
        return;
    }

    if (req.method == "POST" && req.path == "/v1/chat/completions") {
        auto parsed = json::Value::parse(req.body);
        if (!parsed || !parsed->isObject()) {
            sendJsonResponse(clientFd, 400, "Bad Request", json::Value::object({
                {"error", json::Value::object({{"message", "Invalid JSON body"}})},
            }));
            ::close(clientFd);
            return;
        }

        const json::Value& obj = *parsed;
        CompletionRequest creq;
        creq.model = obj["model"].toString("mock-cutefish-local");
        creq.temperature = obj["temperature"].toDouble(0.7);
        creq.maxTokens = static_cast<int>(obj["max_tokens"].toInt(512));
        creq.stream = obj["stream"].toBool(false);

        for (const auto& item : obj["messages"].toArray()) {
            if (item.isObject()) {
                creq.messages.push_back(ChatMessage{
                    item["role"].toString("user"),
                    item["content"].toString(),
                });
            }
        }

        // Auto-load requested model with its saved ModelSettings if it exists and isn't loaded yet.
        EngineStatus st = m_engine.status();
        if (!creq.model.empty() && (!st.isLoaded || st.loadedModelId != creq.model)) {
            if (auto model = m_manager->findModel(creq.model)) {
                std::string loadErr;
                m_engine.loadModel(model->id, model->path, m_manager->getModelSettings(model->id), &loadErr);
            } else if (auto model = m_registry.findModel(creq.model)) {
                std::string loadErr;
                m_engine.loadModel(model->id, model->path, m_manager->getModelSettings(model->id), &loadErr);
            }
        }

        const int64_t created = unixTimestamp();
        const std::string modelName = creq.model;

        if (creq.stream) {
            sendAll(clientFd,
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/event-stream\r\n"
                    "Cache-Control: no-cache\r\n"
                    "Connection: close\r\n"
                    "Access-Control-Allow-Origin: *\r\n\r\n");

            m_engine.generateChat(creq, [&](const CompletionChunk& chunk) {
                json::Value delta = json::Value::object();
                if (!chunk.delta.empty())
                    delta.insert("content", chunk.delta);

                json::Value finish = chunk.done ? json::Value(chunk.finishReason) : json::Value(nullptr);
                json::Value sse = json::Value::object({
                    {"id", "chatcmpl-cutefish"},
                    {"object", "chat.completion.chunk"},
                    {"created", created},
                    {"model", modelName},
                    {"choices", json::Value::Array{
                        json::Value::object({
                            {"index", 0},
                            {"delta", std::move(delta)},
                            {"finish_reason", std::move(finish)},
                        }),
                    }},
                });
                std::string frame = "data: " + sse.serialize(true) + "\n\n";
                if (!sendAll(clientFd, frame))
                    return false;
                if (chunk.done)
                    sendAll(clientFd, "data: [DONE]\n\n");
                return true;
            });

            ::close(clientFd);
            return;
        }

        std::string fullText;
        std::string finishReason = "stop";
        std::string genError;
        m_engine.generateChat(creq, [&](const CompletionChunk& chunk) {
            fullText += chunk.delta;
            if (chunk.done) {
                finishReason = chunk.finishReason;
                genError = chunk.error;
            }
            return true;
        });

        if (!genError.empty()) {
            sendJsonResponse(clientFd, 500, "Internal Server Error", json::Value::object({
                {"error", json::Value::object({{"message", genError}})},
            }));
            ::close(clientFd);
            return;
        }

        json::Value resp = json::Value::object({
            {"id", "chatcmpl-cutefish"},
            {"object", "chat.completion"},
            {"created", created},
            {"model", modelName},
            {"choices", json::Value::Array{
                json::Value::object({
                    {"index", 0},
                    {"message", json::Value::object({
                        {"role", "assistant"},
                        {"content", fullText},
                    })},
                    {"finish_reason", finishReason},
                }),
            }},
        });
        sendJsonResponse(clientFd, 200, "OK", resp);
        ::close(clientFd);
        return;
    }

    sendJsonResponse(clientFd, 404, "Not Found", json::Value::object({
        {"error", json::Value::object({{"message", "Not found"}})},
    }));
    ::close(clientFd);
}

} // namespace cutefish::aistudio
