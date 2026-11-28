#include "core/download_manager.h"

#include <csignal>
#include <filesystem>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace cutefish::aistudio {

struct DownloadManager::Entry
{
    mutable std::mutex mutex;
    DownloadTask task;
    pid_t pid = -1;
    bool pauseRequested = false;
    bool cancelRequested = false;
};

DownloadManager::DownloadManager(ModelManager& manager)
    : m_manager(manager)
{
}

DownloadManager::~DownloadManager()
{
    std::vector<std::shared_ptr<Entry>> snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        snapshot = m_entries;
    }
    for (const auto& e : snapshot) {
        std::lock_guard<std::mutex> elock(e->mutex);
        e->cancelRequested = true;
        if (e->pid > 0)
            ::kill(e->pid, SIGTERM);
    }
}

std::string DownloadManager::stateToString(DownloadState s)
{
    switch (s) {
    case DownloadState::Queued:
        return "queued";
    case DownloadState::Downloading:
        return "downloading";
    case DownloadState::Paused:
        return "paused";
    case DownloadState::Completed:
        return "completed";
    case DownloadState::Failed:
        return "failed";
    case DownloadState::Cancelled:
        return "cancelled";
    }
    return "unknown";
}

std::string DownloadManager::startDownload(const std::string& url,
                                           const std::string& fileName,
                                           ModelKind kind,
                                           const std::string& repoId,
                                           uint64_t totalBytes)
{
    std::error_code ec;
    fs::path dir = m_manager.subdirFor(kind);
    fs::create_directories(dir, ec);

    fs::path dest = dir / fs::path(fileName).filename();
    fs::path part = dest.string() + ".part";

    auto entry = std::make_shared<Entry>();
    entry->task.id = "dl-" + std::to_string(m_nextId.fetch_add(1));
    entry->task.repoId = repoId;
    entry->task.fileName = dest.filename().string();
    entry->task.url = url;
    entry->task.destPath = dest.string();
    entry->task.partPath = part.string();
    entry->task.kind = kind;
    entry->task.totalBytes = totalBytes;
    entry->task.state = DownloadState::Downloading;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_entries.push_back(entry);
    }

    launchWorker(entry);
    return entry->task.id;
}

void DownloadManager::launchWorker(const std::shared_ptr<Entry>& entry)
{
    std::thread([entry]() {
        std::string url;
        std::string partPath;
        std::string destPath;
        {
            std::lock_guard<std::mutex> lock(entry->mutex);
            entry->pauseRequested = false;
            entry->cancelRequested = false;
            entry->task.state = DownloadState::Downloading;
            entry->task.error.clear();
            url = entry->task.url;
            partPath = entry->task.partPath;
            destPath = entry->task.destPath;
        }

        pid_t pid = ::fork();
        if (pid == 0) {
            const char* argv[] = {
                "curl",
                "-fSL",
                "-C",
                "-",
                "-o",
                partPath.c_str(),
                url.c_str(),
                nullptr,
            };
            ::execvp("curl", const_cast<char* const*>(argv));
            ::_exit(127);
        }

        if (pid < 0) {
            std::lock_guard<std::mutex> lock(entry->mutex);
            entry->task.state = DownloadState::Failed;
            entry->task.error = "fork() failed";
            return;
        }

        {
            std::lock_guard<std::mutex> lock(entry->mutex);
            entry->pid = pid;
        }

        uint64_t prevBytes = 0;
        std::error_code ec;
        if (fs::exists(partPath, ec))
            prevBytes = fs::file_size(partPath, ec);

        int status = 0;
        while (true) {
            pid_t done = ::waitpid(pid, &status, WNOHANG);
            if (done == pid)
                break;

            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            uint64_t curBytes = fs::exists(partPath, ec) ? fs::file_size(partPath, ec) : prevBytes;
            double speed = static_cast<double>(curBytes > prevBytes ? (curBytes - prevBytes) : 0) * 4.0;
            prevBytes = curBytes;

            std::lock_guard<std::mutex> lock(entry->mutex);
            entry->task.downloadedBytes = curBytes;
            entry->task.speedBytesPerSec = speed;
        }

        std::lock_guard<std::mutex> lock(entry->mutex);
        entry->pid = -1;

        if (entry->cancelRequested) {
            fs::remove(partPath, ec);
            entry->task.state = DownloadState::Cancelled;
            entry->task.speedBytesPerSec = 0.0;
            return;
        }

        if (entry->pauseRequested) {
            entry->task.downloadedBytes = fs::exists(partPath, ec) ? fs::file_size(partPath, ec) : entry->task.downloadedBytes;
            entry->task.state = DownloadState::Paused;
            entry->task.speedBytesPerSec = 0.0;
            return;
        }

        if (WIFEXITED(status) && WEXITSTATUS(status) == 0 && fs::exists(partPath, ec)) {
            fs::rename(partPath, destPath, ec);
            if (!ec) {
                entry->task.downloadedBytes = fs::file_size(destPath, ec);
                if (entry->task.totalBytes == 0)
                    entry->task.totalBytes = entry->task.downloadedBytes;
                entry->task.state = DownloadState::Completed;
                entry->task.speedBytesPerSec = 0.0;
                return;
            }
            entry->task.error = ec.message();
        } else {
            entry->task.error = "Download failed (curl exit code " + std::to_string(WEXITSTATUS(status)) + ")";
        }
        entry->task.state = DownloadState::Failed;
        entry->task.speedBytesPerSec = 0.0;
    }).detach();
}

bool DownloadManager::pause(const std::string& taskId)
{
    std::shared_ptr<Entry> target;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& e : m_entries) {
            if (e->task.id == taskId) {
                target = e;
                break;
            }
        }
    }
    if (!target)
        return false;

    std::lock_guard<std::mutex> lock(target->mutex);
    if (target->task.state != DownloadState::Downloading)
        return false;
    target->pauseRequested = true;
    if (target->pid > 0)
        ::kill(target->pid, SIGTERM);
    return true;
}

bool DownloadManager::resume(const std::string& taskId)
{
    std::shared_ptr<Entry> target;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& e : m_entries) {
            if (e->task.id == taskId) {
                target = e;
                break;
            }
        }
    }
    if (!target)
        return false;

    {
        std::lock_guard<std::mutex> lock(target->mutex);
        if (target->task.state != DownloadState::Paused && target->task.state != DownloadState::Failed)
            return false;
    }
    launchWorker(target);
    return true;
}

bool DownloadManager::cancel(const std::string& taskId)
{
    std::shared_ptr<Entry> target;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& e : m_entries) {
            if (e->task.id == taskId) {
                target = e;
                break;
            }
        }
    }
    if (!target)
        return false;

    std::lock_guard<std::mutex> lock(target->mutex);
    target->cancelRequested = true;
    if (target->pid > 0) {
        ::kill(target->pid, SIGTERM);
    } else {
        std::error_code ec;
        fs::remove(target->task.partPath, ec);
        target->task.state = DownloadState::Cancelled;
    }
    return true;
}

std::vector<DownloadTask> DownloadManager::listTasks() const
{
    std::vector<std::shared_ptr<Entry>> snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        snapshot = m_entries;
    }
    std::vector<DownloadTask> out;
    out.reserve(snapshot.size());
    for (const auto& e : snapshot) {
        std::lock_guard<std::mutex> lock(e->mutex);
        out.push_back(e->task);
    }
    return out;
}

std::optional<DownloadTask> DownloadManager::getTask(const std::string& taskId) const
{
    std::vector<std::shared_ptr<Entry>> snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        snapshot = m_entries;
    }
    for (const auto& e : snapshot) {
        std::lock_guard<std::mutex> lock(e->mutex);
        if (e->task.id == taskId)
            return e->task;
    }
    return std::nullopt;
}

} // namespace cutefish::aistudio
