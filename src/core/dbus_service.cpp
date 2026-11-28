#include "core/dbus_service.h"

#include "core/inference_engine.h"
#include "core/model_registry.h"
#include "core/speech_engine.h"

#include "base/dbus.h"
#include "base/event_loop.h"
#include "base/json.h"

namespace dbus = cutefish::base::dbus;
namespace json = cutefish::base::json;

namespace cutefish::aistudio {

DBusService::DBusService(cutefish::base::EventLoop& loop,
                         ModelRegistry& registry,
                         InferenceEngine& engine,
                         SpeechEngine* speech)
    : m_loop(loop)
    , m_registry(registry)
    , m_engine(engine)
    , m_speech(speech)
{
}

DBusService::~DBusService()
{
    stop();
}

bool DBusService::start(std::string* errorOut)
{
    if (m_registered)
        return true;

    m_connection = dbus::Connection::session(&m_loop);
    if (!m_connection) {
        if (errorOut)
            *errorOut = "Could not connect to session D-Bus";
        return false;
    }

    m_object = std::make_unique<dbus::Object>(m_connection, ObjectPath, InterfaceName);

    m_object->addMethod("ListModels", [this]() -> std::string {
        EngineStatus st = m_engine.status();
        json::Value::Array arr;
        for (const auto& m : m_registry.listModels()) {
            arr.push_back(json::Value::object({
                {"id", m.id},
                {"path", m.path},
                {"sizeBytes", static_cast<int64_t>(m.sizeBytes)},
                {"loaded", st.isLoaded && st.loadedModelId == m.id},
            }));
        }
        return json::Value(std::move(arr)).serialize(true);
    });

    m_object->addMethod("LoadModel", [this](const std::string& idOrPath) -> std::tuple<bool, std::string> {
        auto model = m_registry.findModel(idOrPath);
        std::string id = model ? model->id : idOrPath;
        std::string path = model ? model->path : idOrPath;
        std::string err;
        bool ok = m_engine.loadModel(id, path, &err);
        if (ok && m_object)
            m_object->emitPropertiesChanged({"ActiveModel", "IsLoaded"});
        return {ok, err};
    });

    m_object->addMethod("UnloadModel", [this]() -> bool {
        m_engine.unloadModel();
        if (m_object)
            m_object->emitPropertiesChanged({"ActiveModel", "IsLoaded"});
        return true;
    });

    m_object->addMethod("Status", [this]() -> std::string {
        EngineStatus st = m_engine.status();
        return json::Value::object({
            {"backend", st.backendName},
            {"activeModel", st.loadedModelId},
            {"isLoaded", st.isLoaded},
            {"isGenerating", st.isGenerating},
            {"contextLength", st.contextLength},
            {"threads", st.threads},
            {"speechBackend", m_speech ? m_speech->status().backendName : "none"},
        }).serialize(true);
    });

    m_object->addMethod("LoadWhisperModel", [this](const std::string& path) -> std::tuple<bool, std::string> {
        if (!m_speech)
            return {false, "SpeechEngine not configured"};
        std::string err;
        bool ok = m_speech->loadModel(path, &err);
        return {ok, err};
    });

    m_object->addMethod("TranscribeFile",
                       [this](const std::string& wavPath, const std::string& language) -> std::tuple<bool, std::string, std::string> {
        if (!m_speech)
            return {false, "", "SpeechEngine not configured"};
        auto res = m_speech->transcribeWavFile(wavPath, language);
        return {res.ok, res.text, res.error};
    });

    m_object->addProperty("ActiveModel", [this]() -> std::string {
        return m_engine.status().loadedModelId;
    });
    m_object->addProperty("IsLoaded", [this]() -> bool {
        return m_engine.status().isLoaded;
    });
    m_object->addProperty("Backend", [this]() -> std::string {
        return m_engine.status().backendName;
    });

    if (!m_object->publish()) {
        if (errorOut)
            *errorOut = "Failed to publish org.cutefish.AIStudio D-Bus object";
        m_object.reset();
        return false;
    }

    if (!m_connection->requestName(ServiceName)) {
        if (errorOut)
            *errorOut = "Failed to acquire D-Bus name org.cutefish.AIStudio";
        m_object.reset();
        return false;
    }

    m_registered = true;
    return true;
}

void DBusService::stop()
{
    if (!m_registered)
        return;
    m_object.reset();
    if (m_connection)
        m_connection->releaseName(ServiceName);
    m_registered = false;
}

} // namespace cutefish::aistudio
