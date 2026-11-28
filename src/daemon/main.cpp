#include "core/dbus_service.h"
#include "core/download_manager.h"
#include "core/http_server.h"
#include "core/inference_engine.h"
#include "core/model_manager.h"
#include "core/model_registry.h"
#include "core/speech_engine.h"

#include "base/event_loop.h"
#include "base/logging.h"

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

cutefish::base::EventLoop* g_loop = nullptr;

void handleSignal(int)
{
    if (g_loop)
        g_loop->quit();
}

void printUsage(const char* argv0)
{
    std::cout << "Usage: " << argv0 << " [options]\n"
              << "  --bind <addr>        HTTP bind address (default: 127.0.0.1)\n"
              << "  --port <port>        HTTP port (default: 11434)\n"
              << "  --models-dir <dir>   Directory containing .gguf models\n"
              << "  --model <id|path>    Model to load on startup\n"
              << "  --no-dbus            Disable session D-Bus registration\n"
              << "  -h, --help           Show this help\n";
}

} // namespace

int main(int argc, char* argv[])
{
    std::string bindAddr = "127.0.0.1";
    uint16_t port = 11434;
    std::string modelsDir = cutefish::aistudio::ModelRegistry::defaultModelsDir();
    std::string initialModel;
    bool enableDbus = true;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--bind" && i + 1 < argc) {
            bindAddr = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--models-dir" && i + 1 < argc) {
            modelsDir = argv[++i];
        } else if (arg == "--model" && i + 1 < argc) {
            initialModel = argv[++i];
        } else if (arg == "--no-dbus") {
            enableDbus = false;
        } else if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            printUsage(argv[0]);
            return 1;
        }
    }

    cutefish::base::EventLoop loop;
    g_loop = &loop;
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    cutefish::aistudio::ModelRegistry registry(modelsDir);
    cutefish::aistudio::ModelManager manager(modelsDir);
    cutefish::aistudio::DownloadManager downloads(manager);
    cutefish::aistudio::InferenceEngine engine;
    cutefish::aistudio::SpeechEngine speech;

    if (!initialModel.empty()) {
        auto found = registry.findModel(initialModel);
        std::string id = found ? found->id : initialModel;
        std::string path = found ? found->path : initialModel;
        std::string err;
        if (!engine.loadModel(id, path, &err)) {
            std::cerr << "[cutefish-aistudiod] Warning: failed to load initial model: " << err << "\n";
        }
    }

    cutefish::aistudio::HttpServer http(registry, engine, &speech, &manager, &downloads);
    std::string httpErr;
    if (!http.start(bindAddr, port, &httpErr)) {
        std::cerr << "[cutefish-aistudiod] Failed to start HTTP server: " << httpErr << "\n";
        return 1;
    }

    cutefish::aistudio::DBusService dbus(loop, registry, engine, &speech);
    if (enableDbus) {
        std::string dbusErr;
        if (!dbus.start(&dbusErr)) {
            std::cerr << "[cutefish-aistudiod] Warning: D-Bus unavailable (" << dbusErr << "), running HTTP-only.\n";
        }
    }

    auto st = engine.status();
    std::cout << "[cutefish-aistudiod] Running (" << st.backendName << " backend)\n"
              << "  HTTP:       http://" << bindAddr << ":" << http.port() << "\n"
              << "  Models dir: " << registry.modelsDir() << "\n"
              << "  D-Bus:      " << (enableDbus ? cutefish::aistudio::DBusService::ServiceName : "disabled") << "\n";

    loop.run();

    dbus.stop();
    http.stop();
    g_loop = nullptr;
    return 0;
}
