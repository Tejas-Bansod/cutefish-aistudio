#include "core/model_registry.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>

namespace fs = std::filesystem;

namespace cutefish::aistudio {

namespace {

bool hasGgufExtension(const fs::path& path)
{
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext == ".gguf";
}

} // namespace

ModelRegistry::ModelRegistry(std::string modelsDir)
    : m_modelsDir(std::move(modelsDir))
{
}

void ModelRegistry::setModelsDir(std::string dir)
{
    m_modelsDir = std::move(dir);
}

std::string ModelRegistry::defaultModelsDir()
{
    if (const char* env = std::getenv("CUTEFISH_AI_MODELS_DIR")) {
        if (*env != '\0')
            return env;
    }
    if (const char* xdg = std::getenv("XDG_DATA_HOME")) {
        if (*xdg != '\0')
            return std::string(xdg) + "/cutefish-aistudio/models";
    }
    if (const char* home = std::getenv("HOME")) {
        if (*home != '\0')
            return std::string(home) + "/.local/share/cutefish-aistudio/models";
    }
    return "/tmp/cutefish-aistudio/models";
}

std::vector<ModelInfo> ModelRegistry::listModels() const
{
    std::vector<ModelInfo> result;
    std::error_code ec;
    if (m_modelsDir.empty() || !fs::exists(m_modelsDir, ec))
        return result;

    auto collectFile = [&](const fs::directory_entry& entry) {
        std::error_code fec;
        if (!entry.is_regular_file(fec) || !hasGgufExtension(entry.path()))
            return;
        ModelInfo info;
        info.id = entry.path().stem().string();
        info.path = entry.path().string();
        info.sizeBytes = entry.file_size(fec);
        result.push_back(std::move(info));
    };

    for (const auto& entry : fs::directory_iterator(m_modelsDir, ec)) {
        if (entry.is_directory(ec)) {
            for (const auto& sub : fs::directory_iterator(entry.path(), ec))
                collectFile(sub);
        } else {
            collectFile(entry);
        }
    }

    std::sort(result.begin(), result.end(), [](const ModelInfo& a, const ModelInfo& b) {
        return a.id < b.id;
    });
    return result;
}

std::optional<ModelInfo> ModelRegistry::findModel(const std::string& idOrPath) const
{
    if (idOrPath.empty())
        return std::nullopt;

    std::error_code ec;
    fs::path direct(idOrPath);
    if (fs::exists(direct, ec) && fs::is_regular_file(direct, ec)) {
        ModelInfo info;
        info.id = direct.stem().string();
        info.path = fs::canonical(direct, ec).string();
        if (info.path.empty())
            info.path = direct.string();
        info.sizeBytes = fs::file_size(direct, ec);
        return info;
    }

    for (const auto& model : listModels()) {
        if (model.id == idOrPath || model.path == idOrPath)
            return model;
    }
    return std::nullopt;
}

} // namespace cutefish::aistudio
