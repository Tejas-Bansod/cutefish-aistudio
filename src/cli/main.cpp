#include "core/dbus_service.h"
#include "core/huggingface_client.h"
#include "core/model_manager.h"

#include "base/dbus.h"
#include "base/event_loop.h"
#include "base/json.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <iostream>
#include <sstream>
#include <string>

namespace dbus = cutefish::base::dbus;
namespace json = cutefish::base::json;

namespace {

bool httpPostStream(const std::string& host, uint16_t port, const std::string& path, const std::string& body)
{
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, host.c_str(), &addr.sin_addr);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return false;
    }

    std::ostringstream req;
    req << "POST " << path << " HTTP/1.1\r\n"
        << "Host: " << host << ":" << port << "\r\n"
        << "Content-Type: application/json\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << body;

    std::string reqStr = req.str();
    ::send(fd, reqStr.data(), reqStr.size(), 0);

    std::string buf;
    char chunk[2048];
    bool headersSkipped = false;
    while (true) {
        ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0)
            break;
        buf.append(chunk, static_cast<size_t>(n));
        if (!headersSkipped) {
            size_t pos = buf.find("\r\n\r\n");
            if (pos != std::string::npos) {
                buf.erase(0, pos + 4);
                headersSkipped = true;
            } else {
                continue;
            }
        }
        size_t nl;
        while ((nl = buf.find("\n\n")) != std::string::npos) {
            std::string event = buf.substr(0, nl);
            buf.erase(0, nl + 2);
            if (event.rfind("data: ", 0) == 0) {
                std::string data = event.substr(6);
                if (data == "[DONE]") {
                    std::cout << "\n";
                    ::close(fd);
                    return true;
                }
                if (auto parsed = json::Value::parse(data)) {
                    const auto& choices = (*parsed)["choices"];
                    if (choices.isArray() && choices.size() > 0) {
                        std::string delta = choices[0]["delta"]["content"].toString();
                        std::cout << delta << std::flush;
                    }
                }
            }
        }
    }
    std::cout << "\n";
    ::close(fd);
    return true;
}

void printUsage(const char* argv0)
{
    std::cout << "Usage: " << argv0 << " <command> [args]\n"
              << "Commands:\n"
              << "  status                                  Show daemon status via D-Bus\n"
              << "  list                                    List local GGUF models via D-Bus\n"
              << "  load <id|path>                          Load a model via D-Bus\n"
              << "  unload                                  Unload active model via D-Bus\n"
              << "  chat <prompt>                           Stream a chat completion from 127.0.0.1:11434\n"
              << "  models list                             List managed models (llm/whisper/embeddings)\n"
              << "  models import <file> [llm|whisper|embeddings]  Import model into managed store\n"
              << "  models remove <id>                      Remove a managed model\n"
              << "  models config <id> [--ctx N] [--gpu N] [--threads N] [--temp F]\n"
              << "  hf search <query>                       Search Hugging Face GGUF models\n"
              << "  hf files <repoId>                       List GGUF/bin files in HF repo\n"
              << "  hf pull <repoId> <file> [llm|whisper]   Download model from Hugging Face\n";
}

} // namespace

int main(int argc, char* argv[])
{
    if (argc < 2) {
        printUsage(argv[0]);
        return 1;
    }

    std::string cmd = argv[1];
    if (cmd == "-h" || cmd == "--help") {
        printUsage(argv[0]);
        return 0;
    }

    if (cmd == "hf") {
        if (argc < 4) {
            printUsage(argv[0]);
            return 1;
        }
        std::string sub = argv[2];
        cutefish::aistudio::HuggingFaceClient hf;
        std::string err;
        if (sub == "search") {
            auto results = hf.searchModels(argv[3], true, 15, &err);
            if (!err.empty()) {
                std::cerr << "HF search failed: " << err << "\n";
                return 1;
            }
            for (const auto& m : results) {
                std::cout << m.id << "  (downloads: " << m.downloads << ", likes: " << m.likes << ")\n";
            }
            return 0;
        }
        if (sub == "files") {
            auto files = hf.listModelFiles(argv[3], true, &err);
            if (!err.empty()) {
                std::cerr << "HF files failed: " << err << "\n";
                return 1;
            }
            for (const auto& f : files) {
                std::cout << f.filename << "  (" << (f.sizeBytes / (1024 * 1024)) << " MB)\n";
            }
            return 0;
        }
        if (sub == "pull" && argc >= 5) {
            cutefish::aistudio::ModelManager manager;
            auto kind = argc >= 6 ? cutefish::aistudio::ModelManager::stringToKind(argv[5])
                                  : cutefish::aistudio::ModelKind::Llm;
            std::string url = std::string("https://huggingface.co/") + argv[3] + "/resolve/main/" + argv[4];
            if (!manager.pullModel(url, argv[4], kind, &err)) {
                std::cerr << "Pull failed: " << err << "\n";
                return 1;
            }
            std::cout << "Downloaded " << argv[4] << "\n";
            return 0;
        }
        printUsage(argv[0]);
        return 1;
    }

    if (cmd == "models") {
        cutefish::aistudio::ModelManager manager;
        if (argc < 3) {
            printUsage(argv[0]);
            return 1;
        }
        std::string sub = argv[2];
        if (sub == "list") {
            std::cout << "Models directory: " << manager.rootDir() << "\n";
            for (const auto& m : manager.listModels()) {
                std::cout << "  [" << cutefish::aistudio::ModelManager::kindToString(m.kind) << "] "
                          << m.id << " (" << (m.sizeBytes / (1024 * 1024)) << " MB, " << m.quantization
                          << ", ctx=" << m.settings.contextLength << ", gpu=" << m.settings.gpuLayers << ")\n";
            }
            return 0;
        }
        if (sub == "import" && argc >= 4) {
            auto kind = argc >= 5 ? cutefish::aistudio::ModelManager::stringToKind(argv[4])
                                  : cutefish::aistudio::ModelKind::Llm;
            std::string idOut, err;
            if (!manager.importModel(argv[3], kind, &idOut, &err)) {
                std::cerr << "Import failed: " << err << "\n";
                return 1;
            }
            std::cout << "Imported model: " << idOut << "\n";
            return 0;
        }
        if (sub == "remove" && argc >= 4) {
            std::string err;
            if (!manager.removeModel(argv[3], &err)) {
                std::cerr << "Remove failed: " << err << "\n";
                return 1;
            }
            std::cout << "Removed model: " << argv[3] << "\n";
            return 0;
        }
        if (sub == "config" && argc >= 4) {
            std::string id = argv[3];
            auto ms = manager.getModelSettings(id);
            for (int i = 4; i + 1 < argc; i += 2) {
                std::string k = argv[i];
                if (k == "--ctx")
                    ms.contextLength = std::stoi(argv[i + 1]);
                else if (k == "--gpu")
                    ms.gpuLayers = std::stoi(argv[i + 1]);
                else if (k == "--threads")
                    ms.threads = std::stoi(argv[i + 1]);
                else if (k == "--temp")
                    ms.temperature = std::stod(argv[i + 1]);
            }
            manager.setModelSettings(id, ms);
            std::cout << "Saved settings for " << id << " (ctx=" << ms.contextLength
                      << ", gpu=" << ms.gpuLayers << ", threads=" << ms.threads
                      << ", temp=" << ms.temperature << ")\n";
            return 0;
        }
        printUsage(argv[0]);
        return 1;
    }

    if (cmd == "chat") {
        if (argc < 3) {
            std::cerr << "Usage: " << argv[0] << " chat <prompt>\n";
            return 1;
        }
        std::string prompt;
        for (int i = 2; i < argc; ++i) {
            if (i > 2)
                prompt += " ";
            prompt += argv[i];
        }
        json::Value req = json::Value::object({
            {"model", "mock-cutefish-local"},
            {"stream", true},
            {"messages", json::Value::Array{
                json::Value::object({{"role", "user"}, {"content", prompt}}),
            }},
        });
        if (!httpPostStream("127.0.0.1", 11434, "/v1/chat/completions", req.serialize(true))) {
            std::cerr << "Failed to connect to cutefish-aistudiod at 127.0.0.1:11434\n";
            return 1;
        }
        return 0;
    }

    cutefish::base::EventLoop loop;
    auto* conn = dbus::Connection::session(&loop);
    if (!conn) {
        std::cerr << "Could not connect to session D-Bus\n";
        return 1;
    }

    dbus::Proxy proxy(conn,
                      cutefish::aistudio::DBusService::ServiceName,
                      cutefish::aistudio::DBusService::ObjectPath,
                      cutefish::aistudio::DBusService::InterfaceName);

    if (cmd == "status") {
        auto reply = proxy.call("Status");
        if (reply.isError()) {
            std::cerr << "D-Bus error: " << reply.error().message << "\n";
            return 1;
        }
        std::cout << reply.value<std::string>().value_or("{}") << "\n";
        return 0;
    }

    if (cmd == "list") {
        auto reply = proxy.call("ListModels");
        if (reply.isError()) {
            std::cerr << "D-Bus error: " << reply.error().message << "\n";
            return 1;
        }
        std::cout << reply.value<std::string>().value_or("[]") << "\n";
        return 0;
    }

    if (cmd == "load" && argc >= 3) {
        auto reply = proxy.call("LoadModel", std::string(argv[2]));
        if (reply.isError()) {
            std::cerr << "D-Bus error: " << reply.error().message << "\n";
            return 1;
        }
        bool ok = false;
        std::string err;
        if (!reply.read(ok, err) || !ok) {
            std::cerr << "Load failed: " << (err.empty() ? "unknown" : err) << "\n";
            return 1;
        }
        std::cout << "Model loaded.\n";
        return 0;
    }

    if (cmd == "unload") {
        auto reply = proxy.call("UnloadModel");
        if (reply.isError()) {
            std::cerr << "D-Bus error: " << reply.error().message << "\n";
            return 1;
        }
        std::cout << "Model unloaded.\n";
        return 0;
    }

    printUsage(argv[0]);
    return 1;
}
