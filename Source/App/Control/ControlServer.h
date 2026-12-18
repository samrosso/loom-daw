#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace loom
{

/*  Loopback WebSocket server for the Control API.
    One listener thread, one reader thread per client.
    Callbacks run on those threads, never the message thread.
    A client must pass ?token=<token> in its upgrade URL. */
class ControlServer final : private juce::Thread
{
public:
    struct Callbacks
    {
        std::function<void (int connectionId, const juce::String& text)> onMessage;
        std::function<void (int connectionId)> onClosed;
    };

    explicit ControlServer (Callbacks callbacksToUse);
    ~ControlServer() override;

    // Binds 127.0.0.1 only. Falls back to an OS port if taken.
    bool start (int preferredPort, const juce::String& token);
    void stop();

    [[nodiscard]] bool isRunning() const noexcept { return listening.load(); }
    [[nodiscard]] int getPort() const noexcept { return port.load(); }
    [[nodiscard]] int getClientCount() const;

    // Any thread. Drops silently once the client is gone.
    void send (int connectionId, const juce::String& text);

private:
    class Connection;

    void run() override;
    void pruneFinished();

    Callbacks callbacks;
    juce::String token;
    std::unique_ptr<juce::StreamingSocket> listener;
    std::atomic<bool> listening { false };
    std::atomic<int> port { 0 };

    juce::CriticalSection connectionsLock;
    std::vector<std::shared_ptr<Connection>> connections;
    int nextConnectionId = 1;

    JUCE_DECLARE_NON_COPYABLE (ControlServer)
};

} // namespace loom
