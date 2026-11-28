// SPDX-FileCopyrightText: 2026 Cutefish OS Contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "base/event_loop.h"
#include "base/json.h"
#include "base/timer.h"
#include "cutefish/aistudio/aistudio.h"
#include "ui/application.h"
#include "ui/button.h"
#include "ui/label.h"
#include "ui/layout.h"
#include "ui/list_view.h"
#include "ui/painter.h"
#include "ui/progress_bar.h"
#include "ui/text_field.h"
#include "ui/theme.h"
#include "ui/view.h"
#include "ui/window.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace cutefish::ui;
namespace json = cutefish::base::json;

namespace {

struct HfRowData
{
    std::string id;
    int64_t downloads = 0;
};

std::string httpGetLocal(const std::string& path)
{
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return {};
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(11434);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return {};
    }
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1:11434\r\nConnection: close\r\n\r\n";
    ::send(fd, req.data(), req.size(), MSG_NOSIGNAL);
    std::string resp;
    char buf[4096];
    while (true) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        resp.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    size_t pos = resp.find("\r\n\r\n");
    return pos == std::string::npos ? std::string() : resp.substr(pos + 4);
}

std::string httpPostLocal(const std::string& path, const json::Value& body)
{
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return {};
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(11434);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return {};
    }
    std::string payload = body.serialize(true);
    std::ostringstream req;
    req << "POST " << path << " HTTP/1.1\r\n"
        << "Host: 127.0.0.1:11434\r\n"
        << "Content-Type: application/json\r\n"
        << "Content-Length: " << payload.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << payload;
    std::string reqStr = req.str();
    ::send(fd, reqStr.data(), reqStr.size(), MSG_NOSIGNAL);
    std::string resp;
    char buf[4096];
    while (true) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        resp.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    size_t pos = resp.find("\r\n\r\n");
    return pos == std::string::npos ? std::string() : resp.substr(pos + 4);
}

class TextRow : public View
{
public:
    TextRow()
        : m_label(addChild<Label>())
    {
        m_label->setVerticallyCentered(true);
    }

    void setText(std::string text) { m_label->setText(std::move(text)); }

protected:
    void layout() override { m_label->setGeometry(localRect().adjusted(12, 0, -12, 0)); }

    void paint(Painter& painter) override
    {
        painter.drawHorizontalLine(12, geometry().height - 1, geometry().width - 24,
                                   Theme::current().alternateBackground);
    }

private:
    Label* m_label;
};

class StudioView : public Column
{
public:
    explicit StudioView(cutefish::base::EventLoop& loop)
        : m_loopHandle(loop.handle())
        , m_client(cutefish::base::dbus::Connection::session(&loop))
    {
        setMargins({20, 20, 20, 20});
        setSpacing(10);

        auto* header = addChild<Row>();
        header->setSpacing(12);
        header->setLayoutHints({.fillWidth = true});

        auto* title = header->addChild<Label>("Cutefish AI Studio");
        title->setFontSize(22);
        title->setWeight(600);
        title->setLayoutHints({.fillWidth = true});

        m_statusLabel = header->addChild<Label>("Connecting...");
        m_statusLabel->setColor(Theme::current().disabledText);

        // Local models list
        m_modelsList = addChild<ListView>();
        m_modelsList->setLayoutHints({.fillWidth = true, .preferredHeight = 96});
        m_modelsList->setRowHeight(28);
        m_modelsList->createItem = [] { return std::make_unique<TextRow>(); };
        m_modelsList->bindItem = [this](View* item, size_t row) {
            const auto& models = m_client.models();
            if (row < models.size()) {
                std::string text = models[row].id + (models[row].loaded ? "  [loaded]" : "");
                static_cast<TextRow*>(item)->setText(std::move(text));
            }
        };

        // Hugging Face Hub search + download controls
        auto* hfRow = addChild<Row>();
        hfRow->setSpacing(8);
        hfRow->setLayoutHints({.fillWidth = true});

        m_hfSearchField = hfRow->addChild<TextField>();
        m_hfSearchField->setPlaceholder("Search Hugging Face GGUF models (e.g. qwen2.5)...");
        m_hfSearchField->setLayoutHints({.fillWidth = true});

        auto* searchBtn = hfRow->addChild<Button>("Search HF");
        searchBtn->onClicked = [this] { searchHuggingFace(); };

        auto* dlBtn = hfRow->addChild<Button>("Download Top");
        dlBtn->onClicked = [this] { downloadTopMatch(); };

        m_hfList = addChild<ListView>();
        m_hfList->setLayoutHints({.fillWidth = true, .preferredHeight = 96});
        m_hfList->setRowHeight(28);
        m_hfList->createItem = [] { return std::make_unique<TextRow>(); };
        m_hfList->bindItem = [this](View* item, size_t row) {
            if (row < m_hfResults.size()) {
                std::string text = m_hfResults[row].id + "  (" + std::to_string(m_hfResults[row].downloads) + " dl)";
                static_cast<TextRow*>(item)->setText(std::move(text));
            }
        };

        // Active download progress + Pause/Resume/Cancel controls
        auto* dlCtrlRow = addChild<Row>();
        dlCtrlRow->setSpacing(8);
        dlCtrlRow->setLayoutHints({.fillWidth = true});

        m_downloadLabel = dlCtrlRow->addChild<Label>("No active downloads");
        m_downloadLabel->setLayoutHints({.fillWidth = true});

        auto* pauseBtn = dlCtrlRow->addChild<Button>("Pause");
        pauseBtn->onClicked = [this] { controlDownload("/v1/downloads/pause"); };

        auto* resumeBtn = dlCtrlRow->addChild<Button>("Resume");
        resumeBtn->onClicked = [this] { controlDownload("/v1/downloads/resume"); };

        auto* cancelBtn = dlCtrlRow->addChild<Button>("Cancel");
        cancelBtn->onClicked = [this] { controlDownload("/v1/downloads/cancel"); };

        m_downloadProgress = addChild<ProgressBar>();
        m_downloadProgress->setLayoutHints({.fillWidth = true});

        // Chat output + input
        m_outputLabel = addChild<Label>("Ask anything to test your local model...");
        m_outputLabel->setWrap(true);
        m_outputLabel->setLayoutHints({.fillWidth = true, .fillHeight = true});

        auto* inputRow = addChild<Row>();
        inputRow->setSpacing(10);
        inputRow->setLayoutHints({.fillWidth = true});

        m_promptField = inputRow->addChild<TextField>();
        m_promptField->setPlaceholder("Message cutefish-aistudiod...");
        m_promptField->setLayoutHints({.fillWidth = true});

        auto* sendButton = inputRow->addChild<Button>("Send");
        sendButton->onClicked = [this] { sendPrompt(); };

        auto updateStatus = [this] {
            if (!m_client.isServiceAvailable()) {
                m_statusLabel->setText("Daemon offline");
                return;
            }
            std::string s = m_client.backend().empty() ? "ready" : m_client.backend();
            if (m_client.isLoaded())
                s += " | " + m_client.activeModel();
            else
                s += " | no model loaded";
            m_statusLabel->setText(std::move(s));
        };

        m_client.serviceAvailableChanged.connect(updateStatus);
        m_client.activeModelChanged.connect(updateStatus);
        m_client.loadedChanged.connect(updateStatus);
        m_client.backendChanged.connect(updateStatus);
        m_client.modelsChanged.connect([this] {
            m_modelsList->setRowCount(m_client.models().size());
        });
        updateStatus();

        m_pollTimer.setInterval(std::chrono::milliseconds(500));
        m_pollTimer.timeout.connect([this] { pollDownloads(); });
        m_pollTimer.start();
    }

private:
    void searchHuggingFace()
    {
        std::string query = m_hfSearchField->text();
        if (query.empty())
            return;
        m_downloadLabel->setText("Searching Hugging Face...");
        std::thread([this, query = std::move(query)]() {
            std::string raw = httpGetLocal("/v1/hf/search?q=" + query + "&limit=10");
            std::vector<HfRowData> items;
            if (auto parsed = json::Value::parse(raw)) {
                for (const auto& entry : (*parsed)["data"].toArray()) {
                    items.push_back(HfRowData{entry["id"].toString(), entry["downloads"].toInt(0)});
                }
            }
            m_loopHandle.post([this, items = std::move(items)]() mutable {
                m_hfResults = std::move(items);
                m_hfList->setRowCount(m_hfResults.size());
                m_downloadLabel->setText(m_hfResults.empty() ? "No HF results" : ("Found " + std::to_string(m_hfResults.size()) + " models"));
            });
        }).detach();
    }

    void downloadTopMatch()
    {
        if (m_hfResults.empty())
            return;
        std::string repo = m_hfResults.front().id;
        m_downloadLabel->setText("Fetching files for " + repo + "...");
        std::thread([this, repo = std::move(repo)]() {
            std::string raw = httpGetLocal("/v1/hf/files?repo=" + repo);
            std::string fileName, url;
            int64_t total = 0;
            if (auto parsed = json::Value::parse(raw)) {
                const auto& files = (*parsed)["data"];
                if (files.isArray() && files.size() > 0) {
                    fileName = files[0]["filename"].toString();
                    url = files[0]["download_url"].toString();
                    total = files[0]["size_bytes"].toInt(0);
                }
            }
            if (url.empty()) {
                m_loopHandle.post([this] { m_downloadLabel->setText("No GGUF/bin file found in repo"); });
                return;
            }
            std::string resp = httpPostLocal("/v1/downloads/start", json::Value::object({
                {"repo", repo},
                {"file", fileName},
                {"url", url},
                {"kind", "llm"},
                {"total_bytes", total},
            }));
            if (auto parsed = json::Value::parse(resp)) {
                std::string id = (*parsed)["id"].toString();
                m_loopHandle.post([this, id, fileName] {
                    m_activeDownloadId = id;
                    m_downloadLabel->setText("Downloading " + fileName);
                });
            }
        }).detach();
    }

    void controlDownload(const std::string& endpoint)
    {
        if (m_activeDownloadId.empty())
            return;
        std::string id = m_activeDownloadId;
        std::thread([endpoint, id]() {
            httpPostLocal(endpoint, json::Value::object({{"id", id}}));
        }).detach();
    }

    void pollDownloads()
    {
        if (m_activeDownloadId.empty())
            return;
        std::string id = m_activeDownloadId;
        std::thread([this, id]() {
            std::string raw = httpGetLocal("/v1/downloads");
            if (auto parsed = json::Value::parse(raw)) {
                for (const auto& t : (*parsed)["data"].toArray()) {
                    if (t["id"].toString() == id) {
                        std::string state = t["state"].toString();
                        double prog = t["progress"].toDouble(0.0);
                        std::string file = t["file_name"].toString();
                        m_loopHandle.post([this, state, prog, file] {
                            m_downloadProgress->setValue(prog);
                            m_downloadLabel->setText(file + " [" + state + "]");
                        });
                        break;
                    }
                }
            }
        }).detach();
    }

    void sendPrompt()
    {
        std::string prompt = m_promptField->text();
        if (prompt.empty())
            return;
        m_promptField->setText({});
        m_responseText.clear();
        m_outputLabel->setText("Thinking...");

        std::string model = m_client.isLoaded() ? m_client.activeModel() : "mock-cutefish-local";
        json::Value req = json::Value::object({
            {"model", model},
            {"stream", true},
            {"messages", json::Value::Array{
                json::Value::object({{"role", "user"}, {"content", prompt}}),
            }},
        });
        std::string payload = req.serialize(true);

        std::thread([this, payload = std::move(payload)]() {
            int fd = ::socket(AF_INET, SOCK_STREAM, 0);
            if (fd < 0)
                return;
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(11434);
            ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
            if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
                ::close(fd);
                m_loopHandle.post([this] { m_outputLabel->setText("Could not connect to 127.0.0.1:11434"); });
                return;
            }
            std::ostringstream http;
            http << "POST /v1/chat/completions HTTP/1.1\r\n"
                 << "Host: 127.0.0.1:11434\r\n"
                 << "Content-Type: application/json\r\n"
                 << "Content-Length: " << payload.size() << "\r\n"
                 << "Connection: close\r\n\r\n"
                 << payload;
            std::string reqStr = http.str();
            ::send(fd, reqStr.data(), reqStr.size(), MSG_NOSIGNAL);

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
                    if (pos == std::string::npos)
                        continue;
                    buf.erase(0, pos + 4);
                    headersSkipped = true;
                }
                size_t nl;
                while ((nl = buf.find("\n\n")) != std::string::npos) {
                    std::string ev = buf.substr(0, nl);
                    buf.erase(0, nl + 2);
                    if (ev.rfind("data: ", 0) == 0) {
                        std::string data = ev.substr(6);
                        if (data == "[DONE]")
                            break;
                        if (auto parsed = json::Value::parse(data)) {
                            const auto& choices = (*parsed)["choices"];
                            if (choices.isArray() && choices.size() > 0) {
                                std::string delta = choices[0]["delta"]["content"].toString();
                                if (!delta.empty()) {
                                    m_loopHandle.post([this, delta = std::move(delta)]() {
                                        m_responseText += delta;
                                        m_outputLabel->setText(m_responseText);
                                    });
                                }
                            }
                        }
                    }
                }
            }
            ::close(fd);
        }).detach();
    }

    cutefish::base::LoopHandle m_loopHandle;
    cutefish::aistudio::AIStudioClient m_client;
    cutefish::base::Timer m_pollTimer;
    Label* m_statusLabel = nullptr;
    ListView* m_modelsList = nullptr;
    TextField* m_hfSearchField = nullptr;
    ListView* m_hfList = nullptr;
    Label* m_downloadLabel = nullptr;
    ProgressBar* m_downloadProgress = nullptr;
    Label* m_outputLabel = nullptr;
    TextField* m_promptField = nullptr;
    std::vector<HfRowData> m_hfResults;
    std::string m_activeDownloadId;
    std::string m_responseText;
};

} // namespace

int main(int argc, char** argv)
{
    Application app(argc, argv);
    auto window = std::make_unique<Window>(SizeF{780, 680});
    window->setTitle("Cutefish AI Studio");
    window->setRootView(std::make_unique<StudioView>(app.eventLoop()));
    window->show();
    return app.exec();
}
