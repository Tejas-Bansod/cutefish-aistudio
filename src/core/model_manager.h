#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cutefish::aistudio {

enum class ModelKind {
    Llm,
    Whisper,
    Embeddings,
};

struct ModelSettings
{
    int contextLength = 4096;
    int threads = 4;
    int gpuLayers = 0; // 0 = CPU only, -1 = all layers on GPU
    double temperature = 0.7;
    double topP = 0.9;
    std::string systemPrompt;
};

struct ManagedModel
{
    std::string id;
    std::string path;
    ModelKind kind = ModelKind::Llm;
    std::string quantization; // e.g. "Q4_K_M", "F16", or "unknown"
    uint64_t sizeBytes = 0;
    bool validGgufHeader = false;
    bool loaded = false;
    ModelSettings settings;
};

// Manages local AI model storage (llm/, whisper/, embeddings/), metadata
// inspection, import/delete/download, and persisted per-model settings.
class ModelManager
{
public:
    explicit ModelManager(std::string rootDir = {}, std::string configPath = {});

    const std::string& rootDir() const { return m_rootDir; }
    void setRootDir(std::string dir);
    std::string subdirFor(ModelKind kind) const;

    // Scans rootDir (and llm/, whisper/, embeddings/ subdirs) for models.
    std::vector<ManagedModel> listModels() const;
    std::optional<ManagedModel> findModel(const std::string& idOrPath) const;

    // Copies a local model file into the managed directory for `kind`.
    bool importModel(const std::string& sourcePath, ModelKind kind, std::string* idOut = nullptr, std::string* errorOut = nullptr);
    bool removeModel(const std::string& id, std::string* errorOut = nullptr);

    // Downloads a model file from `url` into the managed directory using curl.
    bool pullModel(const std::string& url, const std::string& fileName, ModelKind kind, std::string* errorOut = nullptr);

    // Global & per-model settings persisted via cutefish::base::Settings.
    ModelSettings getModelSettings(const std::string& modelId) const;
    void setModelSettings(const std::string& modelId, const ModelSettings& settings);

    std::string defaultModel(ModelKind kind) const;
    void setDefaultModel(ModelKind kind, const std::string& modelId);

    static std::string kindToString(ModelKind kind);
    static ModelKind stringToKind(const std::string& s);
    static std::string defaultRootDir();

private:
    std::string m_rootDir;
    std::string m_configPath;
};

} // namespace cutefish::aistudio
