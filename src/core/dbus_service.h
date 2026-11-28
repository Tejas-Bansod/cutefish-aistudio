#pragma once

#include <memory>
#include <string>

namespace cutefish::base {
class EventLoop;
}

namespace cutefish::base::dbus {
class Connection;
class Object;
}

namespace cutefish::aistudio {

class InferenceEngine;
class ModelRegistry;
class SpeechEngine;

// Exposes org.cutefish.AIStudio on the session D-Bus for Cutefish OS apps
// (cutefish-EVA, Settings, etc.) to inspect models, load/unload, and query status.
class DBusService
{
public:
    static constexpr const char* ServiceName = "org.cutefish.AIStudio";
    static constexpr const char* ObjectPath = "/org/cutefish/AIStudio";
    static constexpr const char* InterfaceName = "org.cutefish.AIStudio";

    DBusService(cutefish::base::EventLoop& loop,
                ModelRegistry& registry,
                InferenceEngine& engine,
                SpeechEngine* speech = nullptr);
    ~DBusService();

    bool start(std::string* errorOut = nullptr);
    void stop();

private:
    cutefish::base::EventLoop& m_loop;
    ModelRegistry& m_registry;
    InferenceEngine& m_engine;
    SpeechEngine* m_speech = nullptr;
    cutefish::base::dbus::Connection* m_connection = nullptr;
    std::unique_ptr<cutefish::base::dbus::Object> m_object;
    bool m_registered = false;
};

} // namespace cutefish::aistudio
