#include "core/model_manager.h"

#include "base/paths.h"
#include "base/settings.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

namespace fs = std::filesystem;

namespace cutefish::aistudio {

namespace {

std::string toLower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool isModelFile(const fs::path& p, ModelKind kind)
{
    std::string ext = toLower(p.extension().string());
    if (kind == ModelKind::Whisper)
        return ext == ".bin" || ext == ".gguf";
    return ext == ".gguf";
}

bool checkGgufMagic(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        return false;
    char magic[4]{};
    if (!in.read(magic, 4))
        return false;
    return std::memcmp(magic, "GGUF", 4) == 0;
}

std::string detectQuantization(const std::string& filename)
{
    std::string upper = filename;
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    for (const char* tag : {"Q4_K_M", "Q4_K_S", "Q5_K_M", "Q5_K_S", "Q6_K", "Q8_0", "Q4_0", "F16", "BF16"}) {
        if (upper.find(tag) != std::string::npos)
            return tag;
    }
    return "unknown";
}

std::string shellEscape(const std::string& s)
{
    std::string out = "'";
    for (char c : s) {
        if (c == '\'')
            out += "'\\''";
        else
            out += c;
    }
    out += "'";
    return out;
}

} // namespace

ModelManager::ModelManager(std::string rootDir, std::string configPath)
    : m_rootDir(rootDir.empty() ? defaultRootDir() : std::move(rootDir))
    , m_configPath(configPath.empty() ? cutefish::base::paths::cutefishConfig("cutefish-aistudio-models")
                                      : std::move(configPath))
{
}

void ModelManager::setRootDir(std::string dir)
{
    m_rootDir = std::move(dir);
}

std::string ModelManager::defaultRootDir()
{
    if (const char* env = std::getenv("CUTEFISH_AI_MODELS_DIR")) {
        if (*env != '\0')
            return env;
    }
    return cutefish::base::paths::dataHome() + "/cutefish-aistudio/models";
}

std::string ModelManager::kindToString(ModelKind kind)
{
    switch (kind) {
    case ModelKind::Llm:
        return "llm";
    case ModelKind::Whisper:
        return "whisper";
    case ModelKind::Embeddings:
        return "embeddings";
    }
    return "llm";
}

ModelKind ModelManager::stringToKind(const std::string& s)
{
    std::string low = toLower(s);
    if (low == "whisper" || low == "stt")
        return ModelKind::Whisper;
    if (low == "embeddings" || low == "embed")
        return ModelKind::Embeddings;
    return ModelKind::Llm;
}

std::string ModelManager::subdirFor(ModelKind kind) const
{
    return (fs::path(m_rootDir) / kindToString(kind)).string();
}

std::vector<ManagedModel> ModelManager::listModels() const
{
    std::vector<ManagedModel> result;
    std::error_code ec;
    if (m_rootDir.empty() || !fs::exists(m_rootDir, ec))
        return result;

    auto addEntry = [&](const fs::path& p, ModelKind kind) {
        std::error_code fec;
        if (!fs::is_regular_file(p, fec) || !isModelFile(p, kind))
            return;
        ManagedModel m;
        m.id = p.stem().string();
        m.path = p.string();
        m.kind = kind;
        m.quantization = detectQuantization(p.filename().string());
        m.sizeBytes = fs::file_size(p, fec);
        m.validGgufHeader = checkGgufMagic(p);
        m.settings = getModelSettings(m.id);
        result.push_back(std::move(m));
    };

    // Scan top-level as LLM for compatibility with existing directories
    for (const auto& entry : fs::directory_iterator(m_rootDir, ec)) {
        if (entry.is_regular_file(ec))
            addEntry(entry.path(), ModelKind::Llm);
    }

    for (ModelKind kind : {ModelKind::Llm, ModelKind::Whisper, ModelKind::Embeddings}) {
        fs::path sub = subdirFor(kind);
        if (!fs::exists(sub, ec))
            continue;
        for (const auto& entry : fs::directory_iterator(sub, ec)) {
            if (entry.is_regular_file(ec))
                addEntry(entry.path(), kind);
        }
    }

    std::sort(result.begin(), result.end(), [](const ManagedModel& a, const ManagedModel& b) {
        return a.id < b.id;
    });
    return result;
}

std::optional<ManagedModel> ModelManager::findModel(const std::string& idOrPath) const
{
    if (idOrPath.empty())
        return std::nullopt;
    for (const auto& m : listModels()) {
        if (m.id == idOrPath || m.path == idOrPath)
            return m;
    }
    return std::nullopt;
}

bool ModelManager::importModel(const std::string& sourcePath, ModelKind kind, std::string* idOut, std::string* errorOut)
{
    std::error_code ec;
    fs::path src(sourcePath);
    if (!fs::exists(src, ec) || !fs::is_regular_file(src, ec)) {
        if (errorOut)
            *errorOut = "Source model file does not exist: " + sourcePath;
        return false;
    }

    fs::path destDir(subdirFor(kind));
    fs::create_directories(destDir, ec);
    if (ec) {
        if (errorOut)
            *errorOut = "Failed to create model directory: " + ec.message();
        return false;
    }

    fs::path dest = destDir / src.filename();
    fs::copy_file(src, dest, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        if (errorOut)
            *errorOut = "Failed to copy model: " + ec.message();
        return false;
    }

    if (idOut)
        *idOut = dest.stem().string();
    return true;
}

bool ModelManager::removeModel(const std::string& id, std::string* errorOut)
{
    auto found = findModel(id);
    if (!found) {
        if (errorOut)
            *errorOut = "Model not found: " + id;
        return false;
    }
    std::error_code ec;
    if (!fs::remove(found->path, ec)) {
        if (errorOut)
            *errorOut = "Failed to remove model file: " + ec.message();
        return false;
    }

    cutefish::base::Settings s(m_configPath);
    s.remove("models/" + found->id);
    s.sync();
    return true;
}

bool ModelManager::pullModel(const std::string& url, const std::string& fileName, ModelKind kind, std::string* errorOut)
{
    if (url.empty() || fileName.empty()) {
        if (errorOut)
            *errorOut = "URL and filename are required";
        return false;
    }
    std::error_code ec;
    fs::path destDir(subdirFor(kind));
    fs::create_directories(destDir, ec);
    fs::path dest = destDir / fileName;

    std::string cmd = "curl -fSL --progress-bar -o " + shellEscape(dest.string()) + " " + shellEscape(url);
    if (std::system(cmd.c_str()) != 0) {
        fs::remove(dest, ec);
        if (errorOut)
            *errorOut = "Download failed via curl";
        return false;
    }
    return true;
}

ModelSettings ModelManager::getModelSettings(const std::string& modelId) const
{
    cutefish::base::Settings s(m_configPath);
    ModelSettings ms;
    unsigned int hw = std::thread::hardware_concurrency();
    int defaultThreads = hw > 1 ? static_cast<int>(std::max(1u, hw / 2)) : 4;

    std::string prefix = modelId.empty() ? "defaults/" : ("models/" + modelId + "/");
    ms.contextLength = static_cast<int>(s.intValue(prefix + "contextLength", s.intValue("defaults/contextLength", 4096)));
    ms.threads = static_cast<int>(s.intValue(prefix + "threads", s.intValue("defaults/threads", defaultThreads)));
    ms.gpuLayers = static_cast<int>(s.intValue(prefix + "gpuLayers", s.intValue("defaults/gpuLayers", 0)));
    ms.temperature = s.doubleValue(prefix + "temperature", s.doubleValue("defaults/temperature", 0.7));
    ms.topP = s.doubleValue(prefix + "topP", s.doubleValue("defaults/topP", 0.9));
    ms.systemPrompt = s.stringValue(prefix + "systemPrompt", s.stringValue("defaults/systemPrompt", ""));
    return ms;
}

void ModelManager::setModelSettings(const std::string& modelId, const ModelSettings& settings)
{
    cutefish::base::Settings s(m_configPath);
    std::string prefix = modelId.empty() ? "defaults/" : ("models/" + modelId + "/");
    s.setValue(prefix + "contextLength", settings.contextLength);
    s.setValue(prefix + "threads", settings.threads);
    s.setValue(prefix + "gpuLayers", settings.gpuLayers);
    s.setValue(prefix + "temperature", settings.temperature);
    s.setValue(prefix + "topP", settings.topP);
    s.setValue(prefix + "systemPrompt", settings.systemPrompt);
    s.sync();
}

std::string ModelManager::defaultModel(ModelKind kind) const
{
    cutefish::base::Settings s(m_configPath);
    return s.stringValue("defaults/" + kindToString(kind) + "Model", "");
}

void ModelManager::setDefaultModel(ModelKind kind, const std::string& modelId)
{
    cutefish::base::Settings s(m_configPath);
    s.setValue("defaults/" + kindToString(kind) + "Model", modelId);
    s.sync();
}

} // namespace cutefish::aistudio
