#include "core/download_manager.h"
#include "core/http_server.h"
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

#include <cassert>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
namespace json = cutefish::base::json;

namespace {

std::string httpRequest(uint16_t port, const std::string& rawRequest)
{
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    assert(rc == 0);

    ::send(fd, rawRequest.data(), rawRequest.size(), 0);

    std::string response;
    char buf[4096];
    while (true) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        response.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return response;
}

} // namespace

int main()
{
    std::signal(SIGPIPE, SIG_IGN);
    fs::path tmpDir = fs::temp_directory_path() / "cutefish_aistudio_test_models";
    fs::remove_all(tmpDir);
    fs::create_directories(tmpDir);

    // Create a dummy .gguf file to verify ModelRegistry discovery.
    {
        std::ofstream f(tmpDir / "tiny-test.gguf", std::ios::binary);
        f << "GGUF";
    }

    cutefish::aistudio::ModelRegistry registry(tmpDir.string());
    auto models = registry.listModels();
    assert(models.size() == 1);
    assert(models[0].id == "tiny-test");
    assert(models[0].sizeBytes == 4);

    cutefish::aistudio::InferenceEngine engine;
    std::string err;
    assert(engine.loadModel("mock-test", "", &err));
    assert(engine.status().isLoaded);

    cutefish::aistudio::SpeechEngine speech;
    assert(speech.loadModel("mock-whisper", &err));

    cutefish::aistudio::ModelManager manager(tmpDir.string(), (tmpDir / "models.conf").string());
    cutefish::aistudio::DownloadManager downloads(manager);
    cutefish::aistudio::HttpServer server(registry, engine, &speech, &manager, &downloads);
    assert(server.start("127.0.0.1", 0, &err));
    const uint16_t port = server.port();
    assert(port > 0);

    // 1. Test GET /health
    {
        std::string resp = httpRequest(port, "GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        assert(resp.find("200 OK") != std::string::npos);
        assert(resp.find("\"status\":\"ok\"") != std::string::npos);
    }

    // 2. Test GET /v1/models
    {
        std::string resp = httpRequest(port, "GET /v1/models HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        assert(resp.find("200 OK") != std::string::npos);
        assert(resp.find("tiny-test") != std::string::npos);
    }

    // 3. Test POST /v1/chat/completions (non-streaming)
    {
        std::string body = R"({"model":"mock-test","stream":false,"messages":[{"role":"user","content":"hello cutefish"}]})";
        std::ostringstream req;
        req << "POST /v1/chat/completions HTTP/1.1\r\n"
            << "Host: localhost\r\n"
            << "Content-Type: application/json\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Connection: close\r\n\r\n"
            << body;
        std::string resp = httpRequest(port, req.str());
        assert(resp.find("200 OK") != std::string::npos);
        assert(resp.find("hello cutefish") != std::string::npos);
    }

    // 4. Test POST /v1/chat/completions (SSE streaming)
    {
        std::string body = R"({"model":"mock-test","stream":true,"messages":[{"role":"user","content":"stream test"}]})";
        std::ostringstream req;
        req << "POST /v1/chat/completions HTTP/1.1\r\n"
            << "Host: localhost\r\n"
            << "Content-Type: application/json\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Connection: close\r\n\r\n"
            << body;
        std::string resp = httpRequest(port, req.str());
        assert(resp.find("text/event-stream") != std::string::npos);
        assert(resp.find("data: [DONE]") != std::string::npos);
    }

    // 5. Test POST /v1/audio/transcriptions
    {
        std::string body = R"({"pcm":[0.0, 0.1, -0.1, 0.0],"language":"en"})";
        std::ostringstream req;
        req << "POST /v1/audio/transcriptions HTTP/1.1\r\n"
            << "Host: localhost\r\n"
            << "Content-Type: application/json\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Connection: close\r\n\r\n"
            << body;
        std::string resp = httpRequest(port, req.str());
        assert(resp.find("200 OK") != std::string::npos);
        assert(resp.find("4 PCM samples") != std::string::npos);
    }

    // 6. Test ModelManager import + settings persistence + /v1/models/settings
    {
        fs::path srcModel = tmpDir / "qwen-test-q4_k_m.gguf";
        {
            std::ofstream f(srcModel, std::ios::binary);
            f << "GGUF_TEST_DATA";
        }
        std::string importedId;
        assert(manager.importModel(srcModel.string(), cutefish::aistudio::ModelKind::Llm, &importedId, &err));
        assert(importedId == "qwen-test-q4_k_m");

        cutefish::aistudio::ModelSettings ms;
        ms.contextLength = 8192;
        ms.gpuLayers = 16;
        manager.setModelSettings(importedId, ms);
        auto loaded = manager.getModelSettings(importedId);
        assert(loaded.contextLength == 8192);
        assert(loaded.gpuLayers == 16);

        std::string body = R"({"model":"qwen-test-q4_k_m","context_length":16384,"threads":6})";
        std::ostringstream req;
        req << "POST /v1/models/settings HTTP/1.1\r\n"
            << "Host: localhost\r\n"
            << "Content-Type: application/json\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Connection: close\r\n\r\n"
            << body;
        std::string resp = httpRequest(port, req.str());
        assert(resp.find("200 OK") != std::string::npos);
        assert(manager.getModelSettings(importedId).contextLength == 16384);
        assert(manager.removeModel(importedId, &err));
    }

    // 7. Test HuggingFaceClient JSON parsers + DownloadManager HTTP endpoints
    {
        auto modelsParsed = cutefish::aistudio::HuggingFaceClient::parseSearchResponse(
            R"([{"id":"Qwen/Qwen2.5-3B-Instruct-GGUF","downloads":50000,"likes":320,"pipeline_tag":"text-generation"}])");
        assert(modelsParsed.size() == 1);
        assert(modelsParsed[0].id == "Qwen/Qwen2.5-3B-Instruct-GGUF");
        assert(modelsParsed[0].downloads == 50000);

        auto filesParsed = cutefish::aistudio::HuggingFaceClient::parseRepoFilesResponse(
            "Qwen/Qwen2.5-3B-Instruct-GGUF",
            R"({"siblings":[{"rfilename":"README.md","size":120},{"rfilename":"qwen2.5-3b-q4_k_m.gguf","size":2000000000}]})");
        assert(filesParsed.size() == 1);
        assert(filesParsed[0].filename == "qwen2.5-3b-q4_k_m.gguf");
        assert(filesParsed[0].downloadUrl == "https://huggingface.co/Qwen/Qwen2.5-3B-Instruct-GGUF/resolve/main/qwen2.5-3b-q4_k_m.gguf");

        std::string resp = httpRequest(port, "GET /v1/downloads HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        assert(resp.find("200 OK") != std::string::npos);
        assert(resp.find("\"data\":[]") != std::string::npos);
    }

    // 8. Test POST /v1/embeddings
    {
        std::string body = R"({"model":"mock-test","input":"Cutefish OS local AI"})";
        std::ostringstream req;
        req << "POST /v1/embeddings HTTP/1.1\r\n"
            << "Host: localhost\r\n"
            << "Content-Type: application/json\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Connection: close\r\n\r\n"
            << body;
        std::string resp = httpRequest(port, req.str());
        assert(resp.find("200 OK") != std::string::npos);
        assert(resp.find("\"object\":\"embedding\"") != std::string::npos);
    }

    server.stop();
    fs::remove_all(tmpDir);

    std::cout << "All cutefish-aistudio core tests passed!\n";
    return 0;
}
