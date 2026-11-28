#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cutefish::aistudio {

struct ModelInfo
{
    std::string id;          // e.g. "qwen2.5-3b-instruct-q4_k_m"
    std::string path;        // Full path to .gguf file
    uint64_t sizeBytes = 0;  // File size on disk
    std::string format = "gguf";
    bool loaded = false;
};

// Discovers and tracks local GGUF models in the configured model directory.
class ModelRegistry
{
public:
    explicit ModelRegistry(std::string modelsDir);

    const std::string& modelsDir() const { return m_modelsDir; }
    void setModelsDir(std::string dir);

    // Scans modelsDir for *.gguf files (non-recursive + 1-level subdirs).
    std::vector<ModelInfo> listModels() const;
    std::optional<ModelInfo> findModel(const std::string& idOrPath) const;

    static std::string defaultModelsDir();

private:
    std::string m_modelsDir;
};

} // namespace cutefish::aistudio
