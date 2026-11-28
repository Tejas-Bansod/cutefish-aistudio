#include "core/huggingface_client.h"

#include "base/json.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <iomanip>
#include <sstream>

namespace json = cutefish::base::json;

namespace cutefish::aistudio {

namespace {

std::string urlEncode(const std::string& value)
{
    std::ostringstream escaped;
    escaped.fill('0');
    escaped << std::hex;
    for (unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            escaped << c;
        } else {
            escaped << std::uppercase << '%' << std::setw(2) << static_cast<int>(c) << std::nouppercase;
        }
    }
    return escaped.str();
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

bool httpGetViaCurl(const std::string& url, std::string& bodyOut, std::string* errorOut)
{
    std::string cmd = "curl -fsSL --max-time 15 " + shellEscape(url) + " 2>/dev/null";
    FILE* pipe = ::popen(cmd.c_str(), "r");
    if (!pipe) {
        if (errorOut)
            *errorOut = "Failed to invoke curl";
        return false;
    }
    std::array<char, 4096> buf{};
    bodyOut.clear();
    while (size_t n = ::fread(buf.data(), 1, buf.size(), pipe))
        bodyOut.append(buf.data(), n);
    int rc = ::pclose(pipe);
    if (rc != 0) {
        if (errorOut)
            *errorOut = "HTTP GET failed for: " + url;
        return false;
    }
    return true;
}

bool isModelFilename(const std::string& name)
{
    std::string low = name;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    auto endsWith = [&](const std::string& suffix) {
        return low.size() >= suffix.size() && low.compare(low.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    return endsWith(".gguf") || endsWith(".bin");
}

} // namespace

HuggingFaceClient::HuggingFaceClient(std::string baseUrl)
    : m_baseUrl(std::move(baseUrl))
{
}

std::vector<HfModelSummary> HuggingFaceClient::searchModels(const std::string& query,
                                                            bool ggufOnly,
                                                            int limit,
                                                            std::string* errorOut) const
{
    std::ostringstream url;
    url << m_baseUrl << "/api/models?search=" << urlEncode(query)
        << "&sort=downloads&direction=-1&limit=" << std::max(1, limit);
    if (ggufOnly)
        url << "&filter=gguf";

    std::string body;
    if (!httpGetViaCurl(url.str(), body, errorOut))
        return {};
    return parseSearchResponse(body);
}

std::vector<HfRepoFile> HuggingFaceClient::listModelFiles(const std::string& repoId,
                                                          bool modelFilesOnly,
                                                          std::string* errorOut) const
{
    std::string url = m_baseUrl + "/api/models/" + repoId + "?blobs=true";
    std::string body;
    if (!httpGetViaCurl(url, body, errorOut))
        return {};
    return parseRepoFilesResponse(repoId, body, m_baseUrl, modelFilesOnly);
}

std::vector<HfModelSummary> HuggingFaceClient::parseSearchResponse(const std::string& jsonText)
{
    std::vector<HfModelSummary> out;
    auto parsed = json::Value::parse(jsonText);
    if (!parsed || !parsed->isArray())
        return out;

    for (const auto& item : parsed->toArray()) {
        if (!item.isObject())
            continue;
        HfModelSummary m;
        m.id = item["id"].toString();
        if (m.id.empty())
            m.id = item["modelId"].toString();
        if (m.id.empty())
            continue;
        m.downloads = item["downloads"].toInt(0);
        m.likes = item["likes"].toInt(0);
        m.pipelineTag = item["pipeline_tag"].toString();
        for (const auto& t : item["tags"].toArray()) {
            if (t.isString())
                m.tags.push_back(t.toString());
        }
        out.push_back(std::move(m));
    }
    return out;
}

std::vector<HfRepoFile> HuggingFaceClient::parseRepoFilesResponse(const std::string& repoId,
                                                                  const std::string& jsonText,
                                                                  const std::string& baseUrl,
                                                                  bool modelFilesOnly)
{
    std::vector<HfRepoFile> out;
    auto parsed = json::Value::parse(jsonText);
    if (!parsed || !parsed->isObject())
        return out;

    for (const auto& sib : (*parsed)["siblings"].toArray()) {
        if (!sib.isObject())
            continue;
        std::string name = sib["rfilename"].toString();
        if (name.empty())
            continue;
        if (modelFilesOnly && !isModelFilename(name))
            continue;
        uint64_t size = static_cast<uint64_t>(sib["size"].toInt(0));
        if (size == 0 && sib["lfs"].isObject())
            size = static_cast<uint64_t>(sib["lfs"]["size"].toInt(0));

        HfRepoFile f;
        f.filename = name;
        f.sizeBytes = size;
        f.downloadUrl = baseUrl + "/" + repoId + "/resolve/main/" + name;
        out.push_back(std::move(f));
    }
    return out;
}

} // namespace cutefish::aistudio
