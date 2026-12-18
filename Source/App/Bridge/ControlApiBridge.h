#pragma once

#include "BridgeModule.h"
#include "../Control/ControlServer.h"

#include <map>
#include <memory>

namespace loom
{

/*  The Control API: programs and agents drive Loom over a loopback WebSocket.
    JSON-RPC style: {id, method, params} in, {id, result | error} out.
    Engine methods reuse the WebView's native functions by name.
    ui.* methods round-trip through ui/src/automation/.
    Discovery file holds port and token, see discoveryFile().
    Off unless Settings enables it or LOOM_CONTROL_API=1 is set. */
class ControlApiBridge final : public BridgeModule
{
public:
    explicit ControlApiBridge (BridgeContext& context);
    ~ControlApiBridge() override;

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

    // Applies the saved setting. Call once the WebView exists.
    void start();

    // LOOM_CONTROL_API_FILE, else <app data>/Loom/control-api.json.
    [[nodiscard]] static juce::File discoveryFile();

private:
    struct Transaction;

    void setEnabled (bool enabled);
    void writeDiscoveryFile() const;
    void deleteDiscoveryFileIfOurs() const;

    // Message thread from here down.
    void handleMessage (int connectionId, const juce::String& text);
    void handleClosed (int connectionId);

    void reply (int connectionId, const juce::var& id, const juce::var& result);
    void replyError (int connectionId, const juce::var& id, const juce::String& message);

    [[nodiscard]] juce::var describe() const;
    // Empty when callable, else the reason it is refused.
    [[nodiscard]] juce::String refusalFor (const juce::String& name, const juce::var& args = {}) const;
    void invoke (const juce::String& name, const juce::var& args, NativeCompletion done);
    void runTransactionStep (std::shared_ptr<Transaction> tx);
    void noteChange (const juce::String& name);
    // Emits external-change now instead of at the next tick.
    void flushExternalChanges();

    void forwardToPage (int connectionId, const juce::var& id, const juce::String& method, const juce::var& params);
    juce::var handleAutomationReply (const juce::Array<juce::var>& args);
    juce::var handleAutomationEvent (const juce::Array<juce::var>& args);
    void expirePageRequests();
    // Runs `then` once the page has refetched state and painted.
    void settlePage (int connectionId, std::function<void()> then);

    void screenshot (int connectionId, const juce::var& id, const juce::var& params);

    // Event tap, message thread.
    void onEvent (const juce::String& eventId, const juce::var& payload);
    void broadcast (const juce::String& eventId, const juce::var& payload);

    juce::var stateToVar() const;

    // Server-thread posts check this before touching `this`.
    std::shared_ptr<bool> alive = std::make_shared<bool> (true);
    ControlServer server;

    juce::String token;
    bool forcedByEnvironment = false;

    std::map<int, juce::StringArray> subscriptions;

    struct PageRequest
    {
        int connectionId;
        juce::var id;
        double deadlineMs;
        // Internal requests run this instead of replying.
        std::function<void()> onDone;
    };
    std::map<int, PageRequest> pageRequests;
    int nextPageRequestId = 1;

    juce::StringArray changedSinceTick;

    JUCE_DECLARE_NON_COPYABLE (ControlApiBridge)
};

} // namespace loom
