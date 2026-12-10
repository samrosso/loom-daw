#include "ControlApiBridge.h"
#include "BridgeArgs.h"
#include "../Control/WindowCapture.h"
#include "../../Nodes/NodeKindTraits.h"

#include <random>

namespace loom
{

using namespace bridge;

namespace
{
constexpr int defaultPort = 47600;
constexpr double pageRequestTimeoutMs = 10000.0;

// Groups: native dialogs, file paths, page plumbing.
// The page confirms before the project-replacing ones. The API cannot.
// Sample loads, saveProjectToPath and exportSongToPath stay open on purpose.
const char* const blockedCommands[] = {
    "newProject", "openExample", "openRecentProject",
    "saveProject", "loadProject", "browsePluginFolder", "browseFileFolder", "loadSample",
    "chooseDrumPadSample", "importPianoRollMidi", "exportPianoRollMidi", "exportRecorderTake",
    "exportMidiRecorderTake", "exportResamplerSection", "exportSong",

    "addPianoRollFromMidi", "importProjectNodes", "listFileFolder", "listProjectContents",
    "stageDroppedMidi", "renamePreset", "deletePreset",
    "deleteCurvePreset", "addNodeFromPreset", "addGroupFromPreset", "setPluginFolders",
    "setFileFolders",

    "closeWindow", "startWindowDrag", "wrapCursorVertically", "openAppLink", "frontendReady",
    "setLiveVisibility", "resolvePendingProjectOpen", "simulatePluginCrash",
    "automationReply", "automationEvent", "setControlApiEnabled",
};

bool isBlocked (const juce::String& name)
{
    for (auto* b : blockedCommands)
        if (name == b)
            return true;
    return false;
}

const char* const readOnlyPrefixes[] = { "get", "list", "search", "is", "dump", "take", "log", "stopPreview" };

const char* const apiMethods[] = {
    "describe", "call", "transaction", "subscribe", "unsubscribe", "screenshot",
    "ui.list", "ui.get", "ui.set", "ui.invoke", "ui.state", "ui.settle", "ui.inspect", "ui.frame",
    "ui.css", "ui.token", "ui.tokens", "ui.proposal.set", "ui.proposal.get", "ui.proposal.clear", "ui.reload",
};

juce::String randomToken()
{
    // MSVC's random_device is backed by the OS CSPRNG.
    std::random_device device;
    juce::String out;
    for (int i = 0; i < 8; ++i)
        out << juce::String::toHexString (static_cast<int> (device())).paddedLeft ('0', 8);
    return out;
}

juce::var object (std::initializer_list<std::pair<const char*, juce::var>> props)
{
    auto* obj = new juce::DynamicObject();
    for (const auto& [key, value] : props)
        obj->setProperty (key, value);
    return juce::var (obj);
}

// Value conventions describe() cannot infer from signatures.
const char* const describeNotes[] = {
    "Pass brief: true to call or transaction to keep only top-level scalars of each result.",
    "addNode returns newNodeId. connectEdge returns the edge id.",
    "setControlTarget and add*Input/Output/Knob/Button/Track return newPortId.",
    "getNodePorts(nodeId) lists id, name, kind, direction; Control inputs add paramId.",
    "Mixer input n is port 2n-1. Port 2 is Audio Out.",
    "Stepped param choice names are each param's options, in getNodePatch and ui.list.",
    "Twin params named Rate: the later id is the synced length, used while Sync is on.",
    "ui.get liveValue is the modulated or automated value, when it differs from value.",
    "Control edge delta = amount * source * k, k = 0.5 bipolar, 1 with setEdgeUnipolar.",
    "Unipolar maps the source range to 0..1 first. Envelopes are 0..1.",
    "Linear params scale delta by (rangeEnd - rangeStart).",
    "Log params add delta to the knob fraction log(v / lo) / log(hi / lo).",
    "When rangeStart is 0, lo is rangeEnd * 0.0316.",
    "Automation point values are 0..1 knob fractions, the same log fraction for log params.",
    "Mixer Level fraction = (dB + 60) / 63.",
    "Note velocity is 0..1. Sequencer note pitch is absolute MIDI, 60 = C3.",
    "setSequencerSteps clamps pitch to 24..96 and returns clampedPitches.",
    "Synced length index n is [0.125, 0.25, 0.5, 1, 2, 4, 8, 16, 32, 64][n] beats.",
    "The arrangement plays only with Live off: setArrangementLive(false).",
    "getEdgeLevels: audio edges give linear levels, 1 = 0 dBFS, under -120 dB is 0.",
    "getEdgeLevels clips is a running count since load. Control edges give control.",
    "exportSongToPath can outlast 30 s. Raise the client timeout.",
    "Export progress arrives on the song-export-progress event.",
    "Node sizes are in ui.state. getGraphState has positions only.",
    "Screenshots wait for the page to refresh and paint first.",
};

juce::var briefOf (const juce::var& value)
{
    if (auto* array = value.getArray())
    {
        juce::Array<juce::var> out;
        for (const auto& v : *array)
            out.add (briefOf (v));
        return out;
    }
    auto* source = value.getDynamicObject();
    if (source == nullptr)
        return value;

    auto* obj = new juce::DynamicObject();
    for (const auto& prop : source->getProperties())
        if (! prop.value.isArray() && ! prop.value.isObject())
            obj->setProperty (prop.name, prop.value);
    return juce::var (obj);
}

juce::Array<juce::var> argsFrom (const juce::var& args)
{
    if (auto* array = args.getArray())
        return *array;
    if (args.isVoid() || args.isUndefined())
        return {};
    return { args };
}
} // namespace

struct ControlApiBridge::Transaction
{
    int connectionId = 0;
    juce::var id;
    bool brief = false;
    juce::Array<juce::var> calls;
    juce::Array<juce::var> results;
    int next = 0;
    bool dispatching = false;
    bool completedInline = false;
};

ControlApiBridge::ControlApiBridge (BridgeContext& context)
    : BridgeModule (context),
      server ({
          [this, weak = std::weak_ptr<bool> (alive)] (int connectionId, const juce::String& text)
          {
              juce::MessageManager::callAsync ([this, weak, connectionId, text]
              {
                  if (weak.lock() != nullptr)
                      handleMessage (connectionId, text);
              });
          },
          [this, weak = std::weak_ptr<bool> (alive)] (int connectionId)
          {
              juce::MessageManager::callAsync ([this, weak, connectionId]
              {
                  if (weak.lock() != nullptr)
                      handleClosed (connectionId);
              });
          } })
{
    ctx.events.tap = [this] (const juce::String& eventId, const juce::var& payload) { onEvent (eventId, payload); };
}

ControlApiBridge::~ControlApiBridge()
{
    ctx.events.tap = nullptr;
    server.stop();
    deleteDiscoveryFileIfOurs();
    alive.reset();
}

void ControlApiBridge::registerFunctions (NativeFunctionRegistrar& registrar)
{
    registrar
        .add ("getControlApiState", this, [] (ControlApiBridge* self) { return self->stateToVar(); })
        .add ("setControlApiEnabled", this, [] (ControlApiBridge* self, const juce::Array<juce::var>& args)
        {
            if (hasArgs (args, 1))
            {
                const bool enabled = static_cast<bool> (args[0]);
                self->appSettings.setControlApiEnabled (enabled);
                if (! self->forcedByEnvironment)
                    self->setEnabled (enabled);
            }
            return self->stateToVar();
        })
        .add ("automationReply", this, &ControlApiBridge::handleAutomationReply)
        .add ("automationEvent", this, &ControlApiBridge::handleAutomationEvent);
}

void ControlApiBridge::start()
{
    forcedByEnvironment = juce::SystemStats::getEnvironmentVariable ("LOOM_CONTROL_API", {}) == "1";
    setEnabled (forcedByEnvironment || appSettings.isControlApiEnabled());
}

juce::File ControlApiBridge::discoveryFile()
{
    const auto overridePath = juce::SystemStats::getEnvironmentVariable ("LOOM_CONTROL_API_FILE", {});
    if (juce::File::isAbsolutePath (overridePath))
        return juce::File (overridePath);

    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Loom")
        .getChildFile ("control-api.json");
}

void ControlApiBridge::setEnabled (bool enabled)
{
    if (enabled == server.isRunning())
        return;

    if (! enabled)
    {
        server.stop();
        deleteDiscoveryFileIfOurs();
        subscriptions.clear();
        pageRequests.clear();
        juce::Logger::writeToLog ("Control API: stopped");
        return;
    }

    token = randomToken();
    const int preferred = juce::SystemStats::getEnvironmentVariable ("LOOM_CONTROL_API_PORT", juce::String (defaultPort)).getIntValue();
    if (! server.start (preferred, token))
    {
        juce::Logger::writeToLog ("Control API: could not listen on loopback");
        return;
    }

    writeDiscoveryFile();
    juce::Logger::writeToLog ("Control API: listening on 127.0.0.1:" + juce::String (server.getPort())
                              + ", discovery file " + discoveryFile().getFullPathName());
}

void ControlApiBridge::writeDiscoveryFile() const
{
    const auto file = discoveryFile();
    file.getParentDirectory().createDirectory();
    const auto port = server.getPort();
    const auto info = object ({
        { "port", port },
        { "token", token },
        { "url", "ws://127.0.0.1:" + juce::String (port) + "/?token=" + token },
        { "version", juce::JUCEApplicationBase::getInstance() != nullptr
                         ? juce::JUCEApplicationBase::getInstance()->getApplicationVersion() : juce::String() },
    });
    file.replaceWithText (juce::JSON::toString (info));
}

void ControlApiBridge::deleteDiscoveryFileIfOurs() const
{
    const auto file = discoveryFile();
    if (token.isNotEmpty() && file.existsAsFile()
        && juce::JSON::parse (file.loadFileAsString()).getProperty ("token", {}).toString() == token)
        file.deleteFile();
}

juce::var ControlApiBridge::stateToVar() const
{
    return object ({
        { "enabled", server.isRunning() },
        { "forced", forcedByEnvironment },
        { "port", server.getPort() },
        { "clients", server.isRunning() ? server.getClientCount() : 0 },
        { "discoveryFile", discoveryFile().getFullPathName() },
    });
}

void ControlApiBridge::tick (BridgeTick&)
{
    flushExternalChanges();
    pushEvent ("control-api-state", stateToVar());
    expirePageRequests();
}

void ControlApiBridge::flushExternalChanges()
{
    if (changedSinceTick.isEmpty())
        return;

    juce::Array<juce::var> names;
    for (const auto& n : changedSinceTick)
        names.add (n);
    changedSinceTick.clearQuick();
    emitEvent ("external-change", object ({ { "commands", names } }));
}

void ControlApiBridge::reply (int connectionId, const juce::var& id, const juce::var& result)
{
    server.send (connectionId, juce::JSON::toString (object ({ { "id", id }, { "result", result } }), true));
}

void ControlApiBridge::replyError (int connectionId, const juce::var& id, const juce::String& message)
{
    server.send (connectionId, juce::JSON::toString (object ({ { "id", id }, { "error", object ({ { "message", message } }) } }), true));
}

juce::var ControlApiBridge::describe() const
{
    juce::Array<juce::var> allowed, blocked, methods, notes;
    for (const auto& [name, handler] : ctx.commands)
        (isBlocked (name) ? blocked : allowed).add (name);
    for (auto* m : apiMethods)
        methods.add (m);
    for (auto* n : describeNotes)
        notes.add (n);

    return object ({
        { "api", 1 },
        { "methods", methods },
        { "commands", allowed },
        { "blocked", blocked },
        { "notes", notes },
    });
}

// addNode returns a bare 0 for the page. Clients need why.
juce::String ControlApiBridge::refusalFor (const juce::String& name, const juce::var& args) const
{
    if (ctx.commands.find (name) == ctx.commands.end())
        return "Unknown command: " + name;
    if (isBlocked (name))
        return name + " is not available over the Control API";
    if (name == "addNode")
    {
        const auto kind = argsFrom (args)[0].toString();
        if (! nodeKindFromString (kind).has_value())
            return "Unknown node kind \"" + kind + "\". Kinds: " + creatableWireNames().joinIntoString (", ");
    }
    return {};
}

void ControlApiBridge::invoke (const juce::String& name, const juce::var& args, NativeCompletion done)
{
    const auto& handler = ctx.commands.at (name);
    handler (argsFrom (args), [this, weak = std::weak_ptr<bool> (alive), name, done = std::move (done)] (juce::var result)
    {
        if (weak.lock() == nullptr)
            return;
        noteChange (name);
        done (result);
    });
}

void ControlApiBridge::noteChange (const juce::String& name)
{
    for (auto* prefix : readOnlyPrefixes)
        if (name.startsWith (prefix))
            return;
    changedSinceTick.addIfNotAlreadyThere (name);
}

void ControlApiBridge::handleMessage (int connectionId, const juce::String& text)
{
    const auto message = juce::JSON::parse (text);
    if (! message.isObject())
    {
        replyError (connectionId, {}, "Expected a JSON object");
        return;
    }

    const auto id = message.getProperty ("id", {});
    const auto method = message.getProperty ("method", {}).toString();
    const auto params = message.getProperty ("params", {});

    if (method == "describe")
    {
        reply (connectionId, id, describe());
    }
    else if (method == "call")
    {
        const auto name = params.getProperty ("name", {}).toString();
        if (const auto refusal = refusalFor (name, params.getProperty ("args", {})); refusal.isNotEmpty())
        {
            replyError (connectionId, id, refusal);
            return;
        }
        const bool brief = static_cast<bool> (params.getProperty ("brief", false));
        invoke (name, params.getProperty ("args", {}), [this, connectionId, id, brief] (juce::var result)
        {
            reply (connectionId, id, brief ? briefOf (result) : result);
        });
    }
    else if (method == "transaction")
    {
        auto tx = std::make_shared<Transaction>();
        tx->connectionId = connectionId;
        tx->id = id;
        tx->brief = static_cast<bool> (params.getProperty ("brief", false));
        tx->calls = argsFrom (params.getProperty ("calls", {}));
        for (const auto& call : tx->calls)
        {
            if (const auto refusal = refusalFor (call.getProperty ("name", {}).toString(), call.getProperty ("args", {}));
                refusal.isNotEmpty())
            {
                replyError (connectionId, id, refusal);
                return;
            }
        }
        controller.beginUndoGroup();
        runTransactionStep (tx);
    }
    else if (method == "subscribe" || method == "unsubscribe")
    {
        auto& events = subscriptions[connectionId];
        const auto requested = argsFrom (params.getProperty ("events", {}));
        if (method == "unsubscribe" && requested.isEmpty())
            events.clear();
        for (const auto& e : requested)
        {
            if (method == "subscribe")
                events.addIfNotAlreadyThere (e.toString());
            else
                events.removeString (e.toString());
        }

        juce::Array<juce::var> current;
        for (const auto& e : events)
            current.add (e);
        reply (connectionId, id, object ({ { "events", current } }));
    }
    else if (method == "screenshot")
    {
        // The page refetches and paints, so a change just made shows.
        flushExternalChanges();
        settlePage (connectionId, [this, connectionId, id, params] { screenshot (connectionId, id, params); });
    }
    else if (method.startsWith ("ui."))
    {
        forwardToPage (connectionId, id, method, params);
    }
    else
    {
        replyError (connectionId, id, "Unknown method: " + method);
    }
}

void ControlApiBridge::runTransactionStep (std::shared_ptr<Transaction> tx)
{
    // Inline completions loop. Recursing would overflow the stack.
    while (tx->next < tx->calls.size())
    {
        const auto& call = tx->calls.getReference (tx->next++);
        tx->dispatching = true;
        tx->completedInline = false;
        invoke (call.getProperty ("name", {}).toString(), call.getProperty ("args", {}), [this, tx] (juce::var result)
        {
            tx->results.add (tx->brief ? briefOf (result) : result);
            if (tx->dispatching)
                tx->completedInline = true;
            else
                runTransactionStep (tx);
        });
        tx->dispatching = false;

        if (! tx->completedInline)
            return;
    }

    controller.endUndoGroup();
    reply (tx->connectionId, tx->id, tx->results);
}

void ControlApiBridge::handleClosed (int connectionId)
{
    subscriptions.erase (connectionId);
    for (auto it = pageRequests.begin(); it != pageRequests.end();)
        it = it->second.connectionId == connectionId ? pageRequests.erase (it) : std::next (it);
}

void ControlApiBridge::forwardToPage (int connectionId, const juce::var& id, const juce::String& method, const juce::var& params)
{
    if (ctx.browser == nullptr)
    {
        replyError (connectionId, id, "The UI is not loaded");
        return;
    }

    const int requestId = nextPageRequestId++;
    pageRequests[requestId] = { connectionId, id, juce::Time::getMillisecondCounterHiRes() + pageRequestTimeoutMs };

    const auto request = object ({ { "requestId", requestId }, { "method", method }, { "params", params } });
    ctx.browser->evaluateJavascript ("window.__loomAutomation && window.__loomAutomation.receive("
                                     + juce::JSON::toString (request, true) + ")");
}

void ControlApiBridge::settlePage (int connectionId, std::function<void()> then)
{
    if (ctx.browser == nullptr)
    {
        then();
        return;
    }

    // Composition lags the page's frame a little.
    auto afterPaint = [weak = std::weak_ptr<bool> (alive), then = std::move (then)]
    {
        juce::Timer::callAfterDelay (50, [weak, then] { if (weak.lock() != nullptr) then(); });
    };

    const int requestId = nextPageRequestId++;
    pageRequests[requestId] = { connectionId, {}, juce::Time::getMillisecondCounterHiRes() + pageRequestTimeoutMs,
                                std::move (afterPaint) };
    const auto request = object ({ { "requestId", requestId }, { "method", "ui.settle" }, { "params", juce::var() } });
    ctx.browser->evaluateJavascript ("window.__loomAutomation && window.__loomAutomation.receive("
                                     + juce::JSON::toString (request, true) + ")");
}

juce::var ControlApiBridge::handleAutomationReply (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return false;

    const auto it = pageRequests.find (static_cast<int> (args[0]));
    if (it == pageRequests.end())
        return false;

    const auto request = it->second;
    pageRequests.erase (it);

    if (request.onDone)
    {
        request.onDone();
        return true;
    }

    const auto& response = args[1];
    if (static_cast<bool> (response.getProperty ("ok", false)))
        reply (request.connectionId, request.id, response.getProperty ("value", {}));
    else
        replyError (request.connectionId, request.id, response.getProperty ("error", "UI request failed").toString());
    return true;
}

juce::var ControlApiBridge::handleAutomationEvent (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return false;
    broadcast (args[0].toString(), args.size() > 1 ? args[1] : juce::var());
    return true;
}

void ControlApiBridge::expirePageRequests()
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    for (auto it = pageRequests.begin(); it != pageRequests.end();)
    {
        if (it->second.deadlineMs < now && it->second.onDone)
        {
            // The page never answered. Capture anyway.
            auto done = std::move (it->second.onDone);
            it = pageRequests.erase (it);
            done();
        }
        else if (it->second.deadlineMs < now)
        {
            replyError (it->second.connectionId, it->second.id, "The UI did not answer. Is ui/dist current?");
            it = pageRequests.erase (it);
        }
        else
        {
            ++it;
        }
    }
}

void ControlApiBridge::screenshot (int connectionId, const juce::var& id, const juce::var& params)
{
    // crop is in page device pixels, from ui.frame.
    const auto crop = params.getProperty ("crop", {});
    const bool cropped = crop.isObject() && ctx.browser != nullptr;
    auto image = cropped ? captureComponentArea (*ctx.browser) : captureTopLevelWindow (ctx.hostComponent);
    if (! image.isValid())
    {
        replyError (connectionId, id, "Window capture failed");
        return;
    }

    if (cropped)
    {
        const juce::Rectangle<int> wanted (static_cast<int> (crop.getProperty ("x", 0)),
                                           static_cast<int> (crop.getProperty ("y", 0)),
                                           static_cast<int> (crop.getProperty ("width", 0)),
                                           static_cast<int> (crop.getProperty ("height", 0)));
        const auto area = wanted.getIntersection (image.getBounds());
        if (area.isEmpty())
        {
            replyError (connectionId, id, "Crop lies outside the page");
            return;
        }
        image = image.getClippedImage (area);
    }

    const int maxWidth = static_cast<int> (params.getProperty ("maxWidth", 0));
    if (maxWidth > 0 && image.getWidth() > maxWidth)
        image = image.rescaled (maxWidth, juce::roundToInt (image.getHeight() * (double) maxWidth / image.getWidth()),
                                juce::Graphics::highResamplingQuality);

    juce::MemoryOutputStream png;
    juce::PNGImageFormat format;
    if (! format.writeImageToStream (image, png))
    {
        replyError (connectionId, id, "PNG encoding failed");
        return;
    }

    reply (connectionId, id, object ({
        { "width", image.getWidth() },
        { "height", image.getHeight() },
        { "mimeType", "image/png" },
        { "data", juce::Base64::toBase64 (png.getData(), png.getDataSize()) },
    }));
}

void ControlApiBridge::onEvent (const juce::String& eventId, const juce::var& payload)
{
    if (! subscriptions.empty())
        broadcast (eventId, payload);
}

void ControlApiBridge::broadcast (const juce::String& eventId, const juce::var& payload)
{
    juce::String json;
    for (const auto& [connectionId, events] : subscriptions)
    {
        if (! events.contains (eventId) && ! events.contains ("*"))
            continue;
        if (json.isEmpty())
            json = juce::JSON::toString (object ({ { "event", eventId }, { "data", payload } }), true);
        server.send (connectionId, json);
    }
}

} // namespace loom
