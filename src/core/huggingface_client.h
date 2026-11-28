#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace cutefish::aistudio {

struct HfModelSummary
{
    std::string id; // e.g. "Qwen/Qwen2.5-3B-Instruct-GGUF"
    int64_t downloads = 0;
    int64_t likes = 0;
    std::string pipelineTag;
    std::vector<std::string> tags;
};

struct HfRepoFile
{
    std::string filename;
    uint64_t sizeBytes = 0;
    std::string downloadUrl;
};

// Client for Hugging Face Hub REST API (model search + GGUF file listing).
class HuggingFaceClient
{
public:
    explicit HuggingFaceClient(std::string baseUrl = "https://huggingface.co");

    std::vector<HfModelSummary> searchModels(const std::string& query,
                                             bool ggufOnly = true,
                                             int limit = 20,
                                             std::string* errorOut = nullptr) const;

    std::vector<HfRepoFile> listModelFiles(const std::string& repoId,
                                           bool modelFilesOnly = true,
                                           std::string* errorOut = nullptr) const;

    // Pure JSON parsers (also used by unit tests).
    static std::vector<HfModelSummary> parseSearchResponse(const std::string& jsonText);
    static std::vector<HfRepoFile> parseRepoFilesResponse(const std::string& repoId,
                                                          const std::string& jsonText,
                                                          const std::string& baseUrl = "https://huggingface.co",
                                                          bool modelFilesOnly = true);

private:
    std::string m_baseUrl;
};

} // namespace cutefish::aistudio
