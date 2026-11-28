#pragma once

#include "core/model_manager.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace cutefish::aistudio {

enum class DownloadState {
    Queued,
    Downloading,
    Paused,
    Completed,
    Failed,
    Cancelled,
};

struct DownloadTask
{
    std::string id;
    std::string repoId;
    std::string fileName;
    std::string url;
    std::string destPath;
    std::string partPath;
    ModelKind kind = ModelKind::Llm;
    DownloadState state = DownloadState::Queued;
    uint64_t downloadedBytes = 0;
    uint64_t totalBytes = 0;
    double speedBytesPerSec = 0.0;
    std::string error;

    double progress() const
    {
        if (totalBytes == 0)
            return state == DownloadState::Completed ? 1.0 : 0.0;
        double r = static_cast<double>(downloadedBytes) / static_cast<double>(totalBytes);
        return r > 1.0 ? 1.0 : r;
    }
};

// Manages background model downloads with HTTP byte-range pause, resume, and cancel.
class DownloadManager
{
public:
    explicit DownloadManager(ModelManager& manager);
    ~DownloadManager();

    DownloadManager(const DownloadManager&) = delete;
    DownloadManager& operator=(const DownloadManager&) = delete;

    // Starts (or queues) a resumable download; returns the task ID.
    std::string startDownload(const std::string& url,
                              const std::string& fileName,
                              ModelKind kind,
                              const std::string& repoId = {},
                              uint64_t totalBytes = 0);

    bool pause(const std::string& taskId);
    bool resume(const std::string& taskId);
    bool cancel(const std::string& taskId);

    std::vector<DownloadTask> listTasks() const;
    std::optional<DownloadTask> getTask(const std::string& taskId) const;

    static std::string stateToString(DownloadState s);

private:
    struct Entry;
    void launchWorker(const std::shared_ptr<Entry>& entry);

    ModelManager& m_manager;
    mutable std::mutex m_mutex;
    std::vector<std::shared_ptr<Entry>> m_entries;
    std::atomic<uint64_t> m_nextId{1};
};

} // namespace cutefish::aistudio
