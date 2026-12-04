#include "ClapPluginFormat.h"
#include "PluginIdentifier.h"

#include <clap/clap.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

namespace loom
{

namespace
{
    // Accepts a bare path or a "path|clapId" identifier (PluginIdentifier.h).
    juce::File clapFileOf (const juce::String& fileOrIdentifier)
    {
        return juce::File::createFileWithoutCheckingPath (PluginIdentifier::parse (fileOrIdentifier).path);
    }

    bool looksLikeClapFile (const juce::String& fileOrIdentifier)
    {
        const auto f = clapFileOf (fileOrIdentifier);
        return f.existsAsFile() && f.hasFileExtension (".clap");
    }

    //==============================================================================
    // RAII around one open CLAP DSO. Deliberately *not* shared/reference-counted
    // across instances the way JUCE's own LADSPAModuleHandle is - CLAP's entry.h
    // explicitly designs init()/deinit() to tolerate being called more than once
    // across independent callers ("a host should make an absolute best effort to
    // call init() and deinit() once, and always in matched pairs" - each
    // ClapDsoHandle *is* one such matched pair), so giving every plugin instance
    // its own handle is spec-compliant and far simpler than a shared cache with
    // its own lifetime/locking to get right for a milestone with exactly one real
    // fixture to test against.
    class ClapDsoHandle
    {
    public:
        explicit ClapDsoHandle (juce::File f) : file (std::move (f)) {}

        ~ClapDsoHandle()
        {
            if (initialised && entry != nullptr)
                entry->deinit();
        }

        bool open()
        {
            if (! library.open (file.getFullPathName()))
                return false;

            entry = reinterpret_cast<const clap_plugin_entry_t*> (library.getFunction ("clap_entry"));
            if (entry == nullptr)
            {
                library.close();
                return false;
            }

            if (! entry->init (file.getFullPathName().toRawUTF8()))
            {
                entry = nullptr;
                library.close();
                return false;
            }

            initialised = true;
            return true;
        }

        const clap_plugin_entry_t* entry = nullptr;

    private:
        juce::File file;
        juce::DynamicLibrary library;
        bool initialised = false;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ClapDsoHandle)
    };

    bool descriptorHasFeature (const clap_plugin_descriptor_t& d, const char* feature)
    {
        if (d.features == nullptr)
            return false;

        for (auto* f = d.features; *f != nullptr; ++f)
            if (std::strcmp (*f, feature) == 0)
                return true;

        return false;
    }

    // CLAP's plugin-features.h is the only place a CLAP plugin says what it
    // is; there is no separate "isSynth" flag the way VST3's subcategories
    // carry one. "instrument" is the documented main category for a synth.
    void fillCategoryFromClap (juce::PluginDescription& pd, const clap_plugin_descriptor_t& d)
    {
        pd.isInstrument = descriptorHasFeature (d, CLAP_PLUGIN_FEATURE_INSTRUMENT);

        if (pd.isInstrument)
            pd.category = "Instrument";
        else if (descriptorHasFeature (d, CLAP_PLUGIN_FEATURE_NOTE_EFFECT))
            pd.category = "MIDI Effect";
        else
            pd.category = "Effect";
    }

    void fillDescriptionFromClap (juce::PluginDescription& pd, const juce::File& file,
                                  const clap_plugin_descriptor_t& d, uint32_t indexInFactory, bool fileHasSeveral)
    {
        pd.name = d.name != nullptr ? juce::String (juce::CharPointer_UTF8 (d.name)) : juce::String ("Unknown");
        pd.manufacturerName = d.vendor != nullptr ? juce::String (juce::CharPointer_UTF8 (d.vendor)) : juce::String();
        pd.version = d.version != nullptr ? juce::String (juce::CharPointer_UTF8 (d.version)) : juce::String();
        // DESIGN NOTE: one .clap DSO can export more than one plugin (its
        // factory is indexed, VST3-shell-style). Loom keys plugins by
        // fileOrIdentifier alone (it becomes NodeDescriptor::
        // pluginIdentifier), so in a multi-plugin file each one gets
        // "path|clapId" - see PluginIdentifier.h for why the id, not the
        // index. A single-plugin file keeps its bare path. The factory index
        // still rides in uniqueId/deprecatedUid, as JUCE's own
        // LADSPAPluginFormatHeadless does for multi-plugin .so files.
        pd.fileOrIdentifier = fileHasSeveral && d.id != nullptr
                                ? PluginIdentifier::make (file.getFullPathName(), juce::String (juce::CharPointer_UTF8 (d.id)))
                                : file.getFullPathName();
        pd.uniqueId = pd.deprecatedUid = static_cast<int> (indexInFactory);
        pd.pluginFormatName = "CLAP";
        fillCategoryFromClap (pd, d);
        pd.lastFileModTime = file.getLastModificationTime();
        pd.lastInfoUpdateTime = juce::Time::getCurrentTime();
    }

    juce::AudioChannelSet channelSetFor (uint32_t channels)
    {
        if (channels == 1) return juce::AudioChannelSet::mono();
        if (channels == 2) return juce::AudioChannelSet::stereo();
        return juce::AudioChannelSet::discreteChannels ((int) channels);
    }

    clap_event_header_t makeHeader (uint32_t size, uint32_t time, uint16_t type)
    {
        clap_event_header_t h {};
        h.size = size;
        h.time = time;
        h.space_id = CLAP_CORE_EVENT_SPACE_ID;
        h.type = type;
        h.flags = 0;
        return h;
    }

    //==============================================================================
    // Fixed-capacity event list behind both clap_input_events_t and
    // clap_output_events_t. Events are variable-size (a note, a param value,
    // a raw MIDI message, a sysex pointer), so each is copied into an
    // 8-byte-aligned arena and indexed by pointer. Both vectors are sized
    // once, off the audio thread (ClapPluginInstance's constructor), and
    // only cleared/appended-within-capacity from then on - §2.3: nothing in
    // a node's processBlock may allocate. A full list rejects the push,
    // which try_push()'s contract allows ("out of memory?").
    class ClapEventList
    {
    public:
        void allocate (size_t maxEvents, size_t maxBytes)
        {
            storage.assign ((maxBytes + 7) / 8, 0);
            headers.clear();
            headers.reserve (maxEvents);
            usedWords = 0;
        }

        void clear() noexcept
        {
            headers.clear();
            usedWords = 0;
        }

        // DESIGN NOTE: a sysex event only points at its payload, and CLAP
        // (events.h) keeps that pointer valid just for the try_push() call.
        // Output events are read after process() returns, so the payload
        // is copied into the arena right after the event and the copy's
        // `buffer` repointed at it. A payload that doesn't fit drops the
        // whole event, like any other full-list push.
        bool push (const clap_event_header_t* event) noexcept
        {
            if (event == nullptr || event->size < sizeof (clap_event_header_t))
                return false;

            const bool isSysex = event->space_id == CLAP_CORE_EVENT_SPACE_ID
                              && event->type == CLAP_EVENT_MIDI_SYSEX
                              && event->size >= sizeof (clap_event_midi_sysex_t);
            const auto* sysex = isSysex ? reinterpret_cast<const clap_event_midi_sysex_t*> (event) : nullptr;
            const size_t payloadBytes = (sysex != nullptr && sysex->buffer != nullptr) ? sysex->size : 0;

            const size_t words = (event->size + 7) / 8;
            const size_t payloadWords = (payloadBytes + 7) / 8;

            if (headers.size() >= headers.capacity() || usedWords + words + payloadWords > storage.size())
                return false;

            auto* dst = storage.data() + usedWords;
            std::memcpy (dst, event, event->size);

            if (payloadBytes > 0)
            {
                auto* payload = storage.data() + usedWords + words;
                std::memcpy (payload, sysex->buffer, payloadBytes);
                reinterpret_cast<clap_event_midi_sysex_t*> (dst)->buffer = reinterpret_cast<const uint8_t*> (payload);
            }

            headers.push_back (reinterpret_cast<const clap_event_header_t*> (dst));
            usedWords += words + payloadWords;
            return true;
        }

        size_t size() const noexcept { return headers.size(); }
        const clap_event_header_t* get (size_t i) const noexcept { return i < headers.size() ? headers[i] : nullptr; }

        clap_input_events_t asInput() const noexcept   { return { const_cast<ClapEventList*> (this), &inSize, &inGet }; }
        clap_output_events_t asOutput() noexcept       { return { this, &outTryPush }; }

    private:
        static uint32_t CLAP_ABI inSize (const clap_input_events_t* list)
        {
            return (uint32_t) static_cast<const ClapEventList*> (list->ctx)->size();
        }

        static const clap_event_header_t* CLAP_ABI inGet (const clap_input_events_t* list, uint32_t index)
        {
            return static_cast<const ClapEventList*> (list->ctx)->get (index);
        }

        static bool CLAP_ABI outTryPush (const clap_output_events_t* list, const clap_event_header_t* event)
        {
            return static_cast<ClapEventList*> (list->ctx)->push (event);
        }

        std::vector<uint64_t> storage;
        size_t usedWords = 0;
        std::vector<const clap_event_header_t*> headers;
    };

    //==============================================================================
    // M8, §7: adapts CLAP's clap.state stream callbacks onto a
    // juce::MemoryBlock, the same ctx-pointer pattern ClapEventList uses
    // above for events. Each call here always moves every byte it's handed
    // in one go (an in-memory MemoryBlock has no short-write/short-read
    // reason to stop early) - it's the *plugin's own* save()/load() that
    // must loop against however many bytes a given write()/read() call
    // actually reports moving (stream.h's own docs note this), not this
    // host-side adapter.
    int64_t CLAP_ABI writeToMemoryBlock (const clap_ostream_t* stream, const void* buffer, uint64_t size)
    {
        static_cast<juce::MemoryBlock*> (stream->ctx)->append (buffer, (size_t) size);
        return (int64_t) size;
    }

    struct MemoryBlockReadCursor
    {
        const uint8_t* data;
        size_t size;
        size_t pos = 0;
    };

    int64_t CLAP_ABI readFromMemoryBlock (const clap_istream_t* stream, void* buffer, uint64_t size)
    {
        auto& cursor = *static_cast<MemoryBlockReadCursor*> (stream->ctx);
        const size_t remaining = cursor.size - cursor.pos;
        const size_t toCopy = juce::jmin ((size_t) size, remaining);
        std::memcpy (buffer, cursor.data + cursor.pos, toCopy);
        cursor.pos += toCopy;
        return (int64_t) toCopy;
    }

    //==============================================================================
    // The host side of the CLAP handshake: clap_host_t and the host
    // extensions it hands out. Lives in its own heap object, created before
    // the plugin is, because of a construction-order knot:
    //
    // DESIGN NOTE: JUCE fixes an AudioProcessor's bus layout at C++
    // construction time, but CLAP only lets a host ask for audio and note
    // ports after plugin->init(), and init() needs a live clap_host_t whose
    // host_data stays valid for the plugin's whole life. Earlier builds used
    // the ClapPluginInstance itself as host_data, so they had to construct
    // it with a guessed fixed stereo/stereo layout and then reject any
    // plugin that didn't match - which shut out every CLAP instrument. With
    // the host side split out, ClapPluginInstance::create() can create and
    // init the plugin first, read its real ports, and only then construct
    // the JUCE object with buses that match.
    struct ClapHostSide
    {
        ClapHostSide()
        {
            host.clap_version = CLAP_VERSION;
            host.host_data = this;
            host.name = "Loom";
            host.vendor = "Loom";
            host.url = "";
            host.version = "0.1.0";
            host.get_extension = &getExtension;
            host.request_restart = &requestRestart;
            host.request_process = &requestProcess;
            host.request_callback = &requestCallback;

            gui.resize_hints_changed = &guiResizeHintsChanged;
            gui.request_resize = &guiRequestResize;
            gui.request_show = &guiRequestShow;
            gui.request_hide = &guiRequestHide;
            gui.closed = &guiClosed;
        }

        clap_host_t host {};
        clap_host_gui_t gui {};

        // [thread-safe] request_callback: set from any thread, serviced on
        // the message thread by ClapPluginInstance::timerCallback().
        std::atomic<bool> callbackRequested { false };
        std::atomic<bool> guiDestroyedByPlugin { false };

        // [thread-safe] request_resize: the plugin's wanted size in physical
        // pixels, packed (width << 32 | height) so the pair can't tear. 0
        // means none pending. Applied on the message thread by
        // ClapPluginInstance::timerCallback().
        std::atomic<uint64_t> requestedGuiSize { 0 };

    private:
        static ClapHostSide& from (const clap_host_t* h) { return *static_cast<ClapHostSide*> (h->host_data); }

        static const void* CLAP_ABI getExtension (const clap_host_t* h, const char* id)
        {
            if (id != nullptr && std::strcmp (id, CLAP_EXT_GUI) == 0)
                return &from (h).gui;
            // DESIGN NOTE (latency-compensation pass): deliberately does not
            // answer CLAP_EXT_LATENCY here. clap_host_latency::changed() exists
            // so a plugin can tell the host its latency changed *while already
            // active*, prompting a request_restart()-driven deactivate/reactivate
            // cycle - this host's PDC support only ever re-reads latency at
            // (re)activation time (see prepareToPlay()'s own comment), so
            // advertising a live-change notification we'd never act on would be
            // worse than not advertising it: a well-behaved plugin that sees
            // get_extension(CLAP_EXT_LATENCY) return nullptr is expected to just
            // keep using its initial reported latency for the session, which is
            // exactly what this host actually provides.
            return nullptr;
        }

        static void CLAP_ABI requestRestart (const clap_host_t*) {}
        static void CLAP_ABI requestProcess (const clap_host_t*) {}   // Loom always processes

        static void CLAP_ABI requestCallback (const clap_host_t* h)
        {
            from (h).callbackRequested.store (true);
        }

        static void CLAP_ABI guiResizeHintsChanged (const clap_host_t*) {}

        // DESIGN NOTE: this used to refuse every request, so a plugin that
        // resizes itself (a zoom menu in its own GUI) was cropped by, or
        // floated in, a window of the old size. gui.h lets the host accept
        // and apply the size asynchronously when called off the main thread,
        // and this callback may come from any thread, so it only records the
        // size; the instance's message-thread timer resizes the editor.
        static bool CLAP_ABI guiRequestResize (const clap_host_t* h, uint32_t width, uint32_t height)
        {
            if (width == 0 || height == 0)
                return false;

            from (h).requestedGuiSize.store (((uint64_t) width << 32) | (uint64_t) height);
            return true;
        }
        static bool CLAP_ABI guiRequestShow (const clap_host_t*) { return true; }
        static bool CLAP_ABI guiRequestHide (const clap_host_t*) { return true; }

        // [thread-safe] per clap/ext/gui.h - the floating window closed, or the
        // host-embedded connection was lost from the plugin's side. Embedded
        // (non-floating) is the only mode ClapPluginEditor uses, and this
        // project's PluginEditorWindow always drives gui->destroy() itself from
        // its own titlebar close button rather than waiting to be told - so this
        // is a defensive backstop for a badly-behaved plugin, not a path
        // LoomClapTestPlugin's own lifecycle relies on.
        static void CLAP_ABI guiClosed (const clap_host_t* h, bool wasDestroyed)
        {
            if (wasDestroyed)
                from (h).guiDestroyedByPlugin.store (true);
        }

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ClapHostSide)
    };

    //==============================================================================
    // One CLAP audio port and where it lands in JUCE's bus list. CLAP ports
    // keep their own index order (that's the order clap_process_t's buffer
    // arrays must follow); `juceBus` is the JUCE bus index, or -1 for a
    // zero-channel port that gets no JUCE bus at all.
    struct ClapAudioPort
    {
        juce::String name;
        uint32_t channels = 0;
        uint32_t firstChannel = 0;   // offset into the flat per-direction pointer array
        bool isMain = false;
        int juceBus = -1;
    };

    struct ClapNotePort
    {
        bool present = false;
        bool clapDialect = false;
        bool midiDialect = false;   // plain MIDI 1.0 or MPE
        bool mpeDialect = false;
    };

    struct ClapPortLayout
    {
        std::vector<ClapAudioPort> inputs, outputs;
        uint32_t totalInputChannels = 0, totalOutputChannels = 0;
        ClapNotePort noteIn, noteOut;
    };

    // JUCE treats bus 0 as the main bus (PluginHost force-enables it,
    // ProjectController::buildPluginAudioPorts names it "Audio In"), so the
    // port CLAP flags CLAP_AUDIO_PORT_IS_MAIN goes first and every other
    // port follows in CLAP order. A plugin with no flagged main port gets
    // its index 0 treated as main, which is what CLAP's own docs say a
    // host should assume.
    bool readAudioPorts (const clap_plugin_t* plugin, const clap_plugin_audio_ports_t* ext, bool isInput,
                         std::vector<ClapAudioPort>& ports, uint32_t& totalChannels, juce::String& error)
    {
        ports.clear();
        totalChannels = 0;

        const auto count = ext != nullptr ? ext->count (plugin, isInput) : 0u;

        for (uint32_t i = 0; i < count; ++i)
        {
            clap_audio_port_info_t info {};
            if (! ext->get (plugin, i, isInput, &info))
            {
                error = juce::String ("CLAP plugin failed to describe ") + (isInput ? "input" : "output")
                      + " audio port " + juce::String ((int) i);
                return false;
            }

            ClapAudioPort port;
            port.name = juce::String (juce::CharPointer_UTF8 (info.name)).trim();
            port.channels = info.channel_count;
            port.firstChannel = totalChannels;
            port.isMain = (info.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0;
            totalChannels += info.channel_count;
            ports.push_back (port);
        }

        int mainIndex = -1;
        for (size_t i = 0; i < ports.size(); ++i)
            if (ports[i].isMain) { mainIndex = (int) i; break; }

        if (mainIndex < 0 && ! ports.empty())
            mainIndex = 0;

        int nextBus = 0;
        if (mainIndex >= 0 && ports[(size_t) mainIndex].channels > 0)
            ports[(size_t) mainIndex].juceBus = nextBus++;

        for (size_t i = 0; i < ports.size(); ++i)
        {
            if ((int) i == mainIndex || ports[i].channels == 0)
                continue;

            ports[i].juceBus = nextBus++;

            if (ports[i].name.isEmpty())
                ports[i].name = juce::String (isInput ? "Input " : "Output ") + juce::String (nextBus);
        }

        return true;
    }

    // Only the first note port in each direction is used: Loom's node model
    // has one MIDI In and one MIDI Out per plugin, same as VST3 hosting.
    ClapNotePort readNotePort (const clap_plugin_t* plugin, const clap_plugin_note_ports_t* ext, bool isInput)
    {
        ClapNotePort result;

        if (ext == nullptr || ext->count (plugin, isInput) == 0)
            return result;

        clap_note_port_info_t info {};
        if (! ext->get (plugin, 0, isInput, &info))
            return result;

        result.present = true;
        result.clapDialect = (info.supported_dialects & CLAP_NOTE_DIALECT_CLAP) != 0;
        result.midiDialect = (info.supported_dialects & (CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI_MPE)) != 0;
        result.mpeDialect = (info.supported_dialects & CLAP_NOTE_DIALECT_MIDI_MPE) != 0;

        // A port that names no dialect we speak still gets notes: CLAP's
        // own note events are the dialect every CLAP plugin must parse.
        if (! result.clapDialect && ! result.midiDialect)
            result.clapDialect = true;

        return result;
    }
}

//==============================================================================
class ClapPluginInstance final : public juce::AudioPluginInstance,
                                 private juce::Timer
{
public:
    static std::unique_ptr<juce::AudioPluginInstance> create (const juce::PluginDescription& desc,
                                                               double sampleRate, int blockSize,
                                                               juce::String& error)
    {
        const auto file = clapFileOf (desc.fileOrIdentifier);
        const auto wantedId = PluginIdentifier::parse (desc.fileOrIdentifier).subId;

        if (! looksLikeClapFile (desc.fileOrIdentifier))
        {
            error = "not a CLAP file: " + desc.fileOrIdentifier;
            return nullptr;
        }

        auto dso = std::make_unique<ClapDsoHandle> (file);
        if (! dso->open())
        {
            error = "could not load CLAP library: " + desc.fileOrIdentifier;
            return nullptr;
        }

        const auto* factory = static_cast<const clap_plugin_factory_t*> (
            dso->entry->get_factory (CLAP_PLUGIN_FACTORY_ID));

        if (factory == nullptr)
        {
            error = "CLAP file has no plugin factory: " + desc.fileOrIdentifier;
            return nullptr;
        }

        // A "path|clapId" identifier names its plugin outright; a bare path
        // falls back to the factory index the description carries (0 for a
        // plain path, i.e. the file's first plugin).
        auto index = static_cast<uint32_t> (desc.uniqueId != 0 ? desc.uniqueId : desc.deprecatedUid);
        const clap_plugin_descriptor_t* clapDesc = nullptr;

        if (wantedId.isNotEmpty())
        {
            const auto count = factory->get_plugin_count (factory);
            for (uint32_t i = 0; i < count && clapDesc == nullptr; ++i)
            {
                const auto* d = factory->get_plugin_descriptor (factory, i);
                if (d != nullptr && d->id != nullptr && wantedId == juce::String (juce::CharPointer_UTF8 (d->id)))
                {
                    clapDesc = d;
                    index = i;
                }
            }
        }
        else
        {
            clapDesc = factory->get_plugin_descriptor (factory, index);
        }

        if (clapDesc == nullptr || clapDesc->id == nullptr)
        {
            error = "CLAP plugin " + (wantedId.isNotEmpty() ? wantedId : "index " + juce::String ((int) index))
                  + " not found in " + file.getFullPathName();
            return nullptr;
        }

        // See ClapHostSide's DESIGN NOTE: the plugin is created and
        // initialised before the JUCE object, so its real ports can shape
        // the JUCE bus layout.
        auto hostSide = std::make_unique<ClapHostSide>();

        const auto* plugin = factory->create_plugin (factory, &hostSide->host, clapDesc->id);
        if (plugin == nullptr)
        {
            error = "CLAP factory refused to create plugin: " + juce::String (juce::CharPointer_UTF8 (clapDesc->id));
            return nullptr;
        }

        if (! plugin->init (plugin))
        {
            error = "CLAP plugin init() returned false";
            plugin->destroy (plugin);
            return nullptr;
        }

        ClapPortLayout clapPorts;
        if (! readPortLayout (plugin, clapPorts, error))
        {
            plugin->destroy (plugin);
            return nullptr;
        }

        auto instance = std::unique_ptr<ClapPluginInstance> (
            new ClapPluginInstance (std::move (dso), std::move (hostSide), plugin, std::move (clapPorts)));
        instance->filePath = desc.fileOrIdentifier;   // keeps a "path|clapId" identifier intact
        instance->factoryIndex = index;
        instance->initialise (sampleRate, blockSize);
        return instance;
    }

    ~ClapPluginInstance() override
    {
        stopTimer();
        releaseResources();

        if (plugin != nullptr)
        {
            plugin->destroy (plugin);
            plugin = nullptr;
        }
    }

    //==============================================================================
    // AudioPluginInstance
    void fillInPluginDescription (juce::PluginDescription& desc) const override
    {
        desc.name = getName();
        desc.manufacturerName = manufacturerName;
        desc.pluginFormatName = "CLAP";
        desc.fileOrIdentifier = filePath;
        desc.uniqueId = desc.deprecatedUid = static_cast<int> (factoryIndex);
        desc.numInputChannels = getTotalNumInputChannels();
        desc.numOutputChannels = getTotalNumOutputChannels();
        if (plugin != nullptr && plugin->desc != nullptr)
            fillCategoryFromClap (desc, *plugin->desc);
    }

    const juce::String getName() const override { return pluginName; }
    bool acceptsMidi() const override  { return clapPorts.noteIn.present; }
    bool producesMidi() const override { return clapPorts.noteOut.present; }
    double getTailLengthSeconds() const override { return 0.0; }

    // Any bus may be switched off; an enabled bus must keep the exact
    // channel count its CLAP port declared. CLAP has no host-driven port
    // reconfiguration in this build (clap.audio-ports-config is not
    // implemented), so there is nothing else to negotiate.
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        auto matches = [] (const juce::Array<juce::AudioChannelSet>& buses, const std::vector<ClapAudioPort>& ports)
        {
            for (const auto& port : ports)
            {
                if (port.juceBus < 0)
                    continue;

                if (port.juceBus >= buses.size())
                    return false;

                const auto n = buses.getReference (port.juceBus).size();
                if (n != 0 && n != (int) port.channels)
                    return false;
            }
            return true;
        };

        return matches (layouts.inputBuses, clapPorts.inputs) && matches (layouts.outputBuses, clapPorts.outputs);
    }

    //==============================================================================
    void prepareToPlay (double newSampleRate, int newBlockSize) override
    {
        setRateAndBufferSizeDetails (newSampleRate, newBlockSize);

        if (plugin == nullptr)
            return;

        if (isActivated)
        {
            stopProcessingIfNeeded();
            plugin->deactivate (plugin);
            isActivated = false;
        }

        maxFrames = juce::jmax (1, newBlockSize);
        inScratch.setSize ((int) clapPorts.totalInputChannels, maxFrames, false, true, false);
        outScratch.setSize ((int) clapPorts.totalOutputChannels, maxFrames, false, true, false);
        scratchMidiOut.ensureSize (8192);

        // start_processing() is [audio-thread] in clap/plugin.h, so the
        // first processBlock() calls it, not this main-thread prepare.
        isActivated = plugin->activate (plugin, newSampleRate, 1, (uint32_t) maxFrames);
        startProcessingRefused.store (false, std::memory_order_relaxed);

        // Plugin delay compensation (latency-compensation pass): clap/ext/
        // latency.h's own doc comment says get() is only valid once
        // activated, and that a plugin's latency "is only allowed to change
        // during plugin->activate" - so querying it right here,
        // unconditionally on every (re)activation, is the textbook-correct
        // place. It also means a block-size change (which deactivates and
        // reactivates, just above) naturally re-reads it, the same way
        // VST3PluginInstance::prepareToPlay (JUCE's own code, confirmed by
        // reading juce_VST3PluginFormatImpl.h) re-reads its plugin's own
        // latency on every prepareToPlay rather than only once at load.
        // AudioProcessorGraph reads this via getLatencySamples() to insert
        // its own automatic per-path delay compensation - see
        // juce_AudioProcessorGraph.cpp's addDelayChannelOp. Deliberately does
        // NOT implement clap_host_latency (the "tell the host my latency
        // changed while already active" callback) - see ClapHostSide::
        // getExtension()'s own comment for why that's a deliberate scope
        // cut, not an oversight.
        setLatencySamples (isActivated && latencyExt != nullptr ? (int) latencyExt->get (plugin) : 0);

        steadyTime = 0;
        resetExpressionState();
    }

    void releaseResources() override
    {
        if (plugin == nullptr)
            return;

        stopProcessingIfNeeded();
        if (isActivated)  { plugin->deactivate (plugin);      isActivated  = false; }
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        const int numSamples = buffer.getNumSamples();

        if (plugin == nullptr || ! isActivated || numSamples <= 0 || ! ensureProcessing())
        {
            buffer.clear();
            midi.clear();
            return;
        }

        clap_event_transport_t transport {};
        const bool hasTransport = fillTransport (transport);

        scratchMidiOut.clear();

        // The plugin was activated with maxFrames as its hard ceiling, so a
        // longer block than prepareToPlay announced is split rather than
        // handed over whole (CLAP's process() contract forbids exceeding
        // it, and some plugins size internal buffers from it).
        for (int start = 0; start < numSamples; start += maxFrames)
        {
            const int len = juce::jmin (maxFrames, numSamples - start);
            processChunk (buffer, midi, start, len, start == 0, start + len >= numSamples,
                          hasTransport ? &transport : nullptr);
        }

        // Same as JUCE's own VST3 host: the node's MIDI output is only what
        // the plugin produced, never the input passed through. swapWith
        // trades preallocated storage instead of copying, so nothing here
        // allocates on the audio thread.
        midi.swapWith (scratchMidiOut);
    }

    using AudioProcessor::processBlock;

    //==============================================================================
    int getNumPrograms() override                            { return 0; }
    int getCurrentProgram() override                          { return 0; }
    void setCurrentProgram (int) override                     {}
    const juce::String getProgramName (int) override          { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    // M8, §7: CLAP's own state-persistence extension. A plugin that doesn't
    // implement clap.state (stateExt == nullptr) just leaves destData empty /
    // ignores setStateInformation - the same "plugin has nothing to restore"
    // outcome ProjectController's reload path already treats as fine for a
    // node whose descriptor carries an empty pluginState blob.
    void getStateInformation (juce::MemoryBlock& destData) override
    {
        if (plugin == nullptr || stateExt == nullptr)
            return;

        clap_ostream_t stream { &destData, &writeToMemoryBlock };
        stateExt->save (plugin, &stream);
    }

    void setStateInformation (const void* data, int sizeInBytes) override
    {
        if (plugin == nullptr || stateExt == nullptr || sizeInBytes <= 0)
            return;

        MemoryBlockReadCursor cursor { static_cast<const uint8_t*> (data), (size_t) sizeInBytes };
        clap_istream_t stream { &cursor, &readFromMemoryBlock };
        if (! stateExt->load (plugin, &stream))
            return;

        // The plugin's own internal state just changed from underneath every
        // ClapParameter - resync each one's cache from clap.params::
        // get_value() (the same "ask the plugin what it actually has"
        // approach getValueForText()/getText() already use elsewhere in this
        // class), and lastSentPlainValue so processBlock() doesn't treat the
        // resync itself as a fresh host-initiated change on the next block.
        // Without this, AudioProcessorParameter::getValue() - what
        // ProjectController::syncPluginParams() and the UI's macro knobs
        // read - would keep showing whatever the plugin's constructor
        // default was, even though the DSP is already using the just-loaded
        // state: exactly the kind of mismatch §8 M8's "plugin parameter
        // values are identical to before quitting" acceptance criterion
        // rules out.
        if (paramsExt != nullptr)
        {
            for (size_t i = 0; i < paramList.size(); ++i)
            {
                double value = 0.0;
                if (paramsExt->get_value (plugin, paramList[i]->getClapId(), &value))
                {
                    paramList[i]->updateFromProcessor (value);
                    lastSentPlainValue[i] = paramList[i]->currentPlainValue();
                }
            }
        }
    }

    bool hasEditor() const override { return guiExt != nullptr; }

    juce::AudioProcessorEditor* createEditor() override;   // defined below, after ClapPluginEditor

private:
    friend class ClapPluginEditor;

    //==============================================================================
    class ClapParameter final : public HostedParameter
    {
    public:
        ClapParameter (ClapPluginInstance& ownerIn, const clap_param_info_t& infoIn)
            : owner (ownerIn), info (infoIn)
        {
            cachedNormalised.store (plainToNormalised (info.default_value));
        }

        float getValue() const override { return cachedNormalised.load(); }

        // Called by the host (or, for this project, by a test standing in for
        // the plugin's own GUI - see ClapHostingTests.cpp) to change the
        // value. Only updates the cache; ClapPluginInstance::processBlock is
        // the single place that actually pushes the change into the plugin,
        // on the audio thread, at the top of the next block - see its
        // comment. This keeps setValue() itself lock-free and safe to call
        // from any thread, matching AudioProcessorParameter's contract.
        void setValue (float newValue) override
        {
            cachedNormalised.store (juce::jlimit (0.0f, 1.0f, newValue));
        }

        float getDefaultValue() const override { return plainToNormalised (info.default_value); }
        juce::String getName (int maximumStringLength) const override
        {
            return juce::String (juce::CharPointer_UTF8 (info.name)).substring (0, maximumStringLength);
        }
        juce::String getLabel() const override { return {}; }
        juce::String getParameterID() const override { return juce::String ((int) info.id); }

        float getValueForText (const juce::String& text) const override
        {
            double value = 0.0;
            if (owner.paramsExt != nullptr
                && owner.paramsExt->text_to_value (owner.plugin, info.id, text.toRawUTF8(), &value))
                return plainToNormalised (value);
            return getValue();
        }

        juce::String getText (float normalisedValue, int maximumStringLength) const override
        {
            char buf[128] {};
            if (owner.paramsExt != nullptr
                && owner.paramsExt->value_to_text (owner.plugin, info.id, normalisedToPlain (normalisedValue),
                                                   buf, (uint32_t) sizeof (buf)))
                return juce::String (juce::CharPointer_UTF8 (buf)).substring (0, maximumStringLength);
            return juce::String (normalisedToPlain (normalisedValue));
        }

        bool isAutomatable() const override { return (info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0; }

        // Plugin -> host direction - see handleOutputEvents()'s call site.
        void updateFromProcessor (double plainValue)
        {
            if (! std::isfinite (plainValue))
                return;   // a NaN would stick in the cache and be echoed back

            cachedNormalised.store (plainToNormalised (plainValue));
            sendValueChangedMessageToListeners (cachedNormalised.load());
        }

        clap_id getClapId() const noexcept { return info.id; }
        double currentPlainValue() const { return normalisedToPlain (cachedNormalised.load()); }

    private:
        float plainToNormalised (double plain) const
        {
            if (info.max_value <= info.min_value)
                return 0.0f;
            return (float) juce::jlimit (0.0, 1.0, (plain - info.min_value) / (info.max_value - info.min_value));
        }

        // A CLAP_PARAM_IS_STEPPED parameter only takes whole values
        // (clap/ext/params.h). A knob or modulation landing between steps
        // used to send the plugin fractional values like 2.37.
        double normalisedToPlain (float normalised) const
        {
            const auto plain = info.min_value + (double) juce::jlimit (0.0f, 1.0f, normalised) * (info.max_value - info.min_value);
            return (info.flags & CLAP_PARAM_IS_STEPPED) != 0
                       ? juce::jlimit (info.min_value, info.max_value, std::round (plain))
                       : plain;
        }

        ClapPluginInstance& owner;
        clap_param_info_t info;
        std::atomic<float> cachedNormalised { 0.0f };
    };

    //==============================================================================
    static bool readPortLayout (const clap_plugin_t* plugin, ClapPortLayout& clapPorts, juce::String& error)
    {
        const auto* audioPorts = static_cast<const clap_plugin_audio_ports_t*> (plugin->get_extension (plugin, CLAP_EXT_AUDIO_PORTS));
        const auto* notePorts  = static_cast<const clap_plugin_note_ports_t*>  (plugin->get_extension (plugin, CLAP_EXT_NOTE_PORTS));

        if (! readAudioPorts (plugin, audioPorts, true, clapPorts.inputs, clapPorts.totalInputChannels, error)
            || ! readAudioPorts (plugin, audioPorts, false, clapPorts.outputs, clapPorts.totalOutputChannels, error))
            return false;

        clapPorts.noteIn = readNotePort (plugin, notePorts, true);
        clapPorts.noteOut = readNotePort (plugin, notePorts, false);

        // A MIDI-only note effect (an arpeggiator, say) legitimately has no
        // audio ports at all; a plugin with neither kind has nothing to wire.
        if (clapPorts.inputs.empty() && clapPorts.outputs.empty() && ! clapPorts.noteIn.present && ! clapPorts.noteOut.present)
        {
            error = "CLAP plugin declares no audio or note ports";
            return false;
        }

        return true;
    }

    static BusesProperties busesFor (const ClapPortLayout& clapPorts)
    {
        BusesProperties props;

        auto addDirection = [&props] (const std::vector<ClapAudioPort>& ports, bool isInput)
        {
            std::vector<const ClapAudioPort*> ordered;
            for (const auto& port : ports)
                if (port.juceBus >= 0)
                    ordered.push_back (&port);

            std::sort (ordered.begin(), ordered.end(),
                       [] (const ClapAudioPort* a, const ClapAudioPort* b) { return a->juceBus < b->juceBus; });

            for (const auto* port : ordered)
            {
                const bool isMainBus = port->juceBus == 0;
                const auto name = isMainBus ? juce::String (isInput ? "Input" : "Output") : port->name;

                // Only the main bus starts enabled. Secondary inputs (a
                // sidechain) are opt-in through Loom's bus toggle, same as
                // VST3 sidechains; secondary outputs stay off so the node's
                // single "Audio Out" port carries just the main mix.
                props.addBus (isInput, name, channelSetFor (port->channels), isMainBus);
            }
        };

        addDirection (clapPorts.inputs, true);
        addDirection (clapPorts.outputs, false);
        return props;
    }

    ClapPluginInstance (std::unique_ptr<ClapDsoHandle> dsoIn, std::unique_ptr<ClapHostSide> hostSideIn,
                        const clap_plugin_t* pluginIn, ClapPortLayout layoutIn)
        : juce::AudioPluginInstance (busesFor (layoutIn))
        , dso (std::move (dsoIn))
        , hostSide (std::move (hostSideIn))
        , plugin (pluginIn)
        , clapPorts (std::move (layoutIn))
    {
    }

    void initialise (double sampleRate, int initialBlockSize)
    {
        pluginName = juce::String (plugin->desc->name != nullptr ? plugin->desc->name : "CLAP Plugin");
        manufacturerName = juce::String (plugin->desc->vendor != nullptr ? plugin->desc->vendor : "");

        paramsExt  = static_cast<const clap_plugin_params_t*>  (plugin->get_extension (plugin, CLAP_EXT_PARAMS));
        guiExt     = static_cast<const clap_plugin_gui_t*>     (plugin->get_extension (plugin, CLAP_EXT_GUI));
        stateExt   = static_cast<const clap_plugin_state_t*>   (plugin->get_extension (plugin, CLAP_EXT_STATE));
        latencyExt = static_cast<const clap_plugin_latency_t*> (plugin->get_extension (plugin, CLAP_EXT_LATENCY));

        setupParameters();
        setRateAndBufferSizeDetails (sampleRate, initialBlockSize);

        // Flat pointer arrays, one slot per CLAP channel, sized once here;
        // processChunk() only rewrites the pointers in them.
        inPtrs.assign (clapPorts.totalInputChannels, nullptr);
        outPtrs.assign (clapPorts.totalOutputChannels, nullptr);
        clapInputs.assign (clapPorts.inputs.size(), clap_audio_buffer_t {});
        clapOutputs.assign (clapPorts.outputs.size(), clap_audio_buffer_t {});

        for (size_t i = 0; i < clapPorts.inputs.size(); ++i)
        {
            clapInputs[i].channel_count = clapPorts.inputs[i].channels;
            clapInputs[i].data32 = clapPorts.inputs[i].channels > 0 ? inPtrs.data() + clapPorts.inputs[i].firstChannel : nullptr;
        }

        for (size_t i = 0; i < clapPorts.outputs.size(); ++i)
        {
            clapOutputs[i].channel_count = clapPorts.outputs[i].channels;
            clapOutputs[i].data32 = clapPorts.outputs[i].channels > 0 ? outPtrs.data() + clapPorts.outputs[i].firstChannel : nullptr;
        }

        // Generous fixed capacity: a dense MIDI block plus one change per
        // parameter. Past it, events are dropped, never reallocated.
        inputEvents.allocate (paramList.size() + 4096, (paramList.size() + 4096) * 64);
        outputEvents.allocate (paramList.size() + 4096, (paramList.size() + 4096) * 64);
        scratchMidiOut.ensureSize (8192);

        lastSentPlainValue.assign (paramList.size(), 0.0);
        for (size_t i = 0; i < paramList.size(); ++i)
            lastSentPlainValue[i] = paramList[i]->currentPlainValue();

        // clap_host::request_callback asks for plugin->on_main_thread() to
        // be called "as soon as possible" on the main thread. A timer that
        // polls the flag ClapHostSide sets keeps that request RT-safe on
        // the plugin's side (no message posting from the audio thread).
        // The sandbox child has no message loop; it just never services it.
        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            startTimerHz (30);
    }

    // DESIGN NOTE: clap/plugin.h marks start_processing() [audio-thread &
    // active & !processing]. It used to be called from prepareToPlay() on
    // the message thread, which a plugin checking its threads (through its
    // own means, or a future clap.thread-check here) rejects. It now runs
    // once per activation, on the first audio callback. A refusal is not
    // retried every block; the node stays silent until the next prepare.
    bool ensureProcessing() noexcept
    {
        if (isProcessing.load (std::memory_order_relaxed))
            return true;

        if (startProcessingRefused.load (std::memory_order_relaxed))
            return false;

        const bool started = plugin->start_processing (plugin);
        isProcessing.store (started, std::memory_order_relaxed);
        startProcessingRefused.store (! started, std::memory_order_relaxed);
        return started;
    }

    // stop_processing() is [audio-thread] too, but deactivation happens on
    // the message thread once the graph has stopped calling processBlock(),
    // so there is no audio callback left to do it from. Every CLAP host
    // stops on its way to deactivate() in that situation.
    void stopProcessingIfNeeded() noexcept
    {
        if (isProcessing.exchange (false, std::memory_order_relaxed))
            plugin->stop_processing (plugin);
    }

    void timerCallback() override
    {
        if (plugin != nullptr && hostSide->callbackRequested.exchange (false))
            plugin->on_main_thread (plugin);

        if (const auto size = hostSide->requestedGuiSize.exchange (0); size != 0)
            applyRequestedGuiSize ((uint32_t) (size >> 32), (uint32_t) (size & 0xffffffffu));
    }

    void applyRequestedGuiSize (uint32_t width, uint32_t height);   // defined below, after ClapPluginEditor

    void setupParameters()
    {
        if (paramsExt == nullptr)
            return;

        const auto count = paramsExt->count (plugin);

        for (uint32_t i = 0; i < count; ++i)
        {
            clap_param_info_t info {};
            if (! paramsExt->get_info (plugin, i, &info))
                continue;

            auto param = std::make_unique<ClapParameter> (*this, info);
            paramList.push_back (param.get());
            addHostedParameter (std::move (param));
        }
    }

    int findParamIndexByClapId (clap_id id) const
    {
        for (size_t i = 0; i < paramList.size(); ++i)
            if (paramList[i]->getClapId() == id)
                return (int) i;
        return -1;
    }

    //==============================================================================
    // Built from the graph's play head (TransportState), the same source a
    // VST3 instrument reads through JUCE's own ProcessContext bridge, so a
    // tempo-synced CLAP LFO or arpeggiator follows Loom's transport.
    bool fillTransport (clap_event_transport_t& t)
    {
        auto* hostPlayHead = getPlayHead();
        if (hostPlayHead == nullptr)
            return false;

        const auto position = hostPlayHead->getPosition();
        if (! position.hasValue())
            return false;

        auto toBeats = [] (double ppq) { return (clap_beattime) std::llround (ppq * (double) CLAP_BEATTIME_FACTOR); };
        auto toSecs  = [] (double s)   { return (clap_sectime)  std::llround (s   * (double) CLAP_SECTIME_FACTOR); };

        t.header = makeHeader ((uint32_t) sizeof (t), 0, CLAP_EVENT_TRANSPORT);

        if (const auto bpm = position->getBpm())
        {
            t.flags |= CLAP_TRANSPORT_HAS_TEMPO;
            t.tempo = *bpm;
        }

        if (const auto ppq = position->getPpqPosition())
        {
            t.flags |= CLAP_TRANSPORT_HAS_BEATS_TIMELINE;
            t.song_pos_beats = toBeats (*ppq);
        }

        if (const auto seconds = position->getTimeInSeconds())
        {
            t.flags |= CLAP_TRANSPORT_HAS_SECONDS_TIMELINE;
            t.song_pos_seconds = toSecs (*seconds);
        }

        if (const auto sig = position->getTimeSignature())
        {
            t.flags |= CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
            t.tsig_num = (uint16_t) juce::jlimit (1, 255, sig->numerator);
            t.tsig_denom = (uint16_t) juce::jlimit (1, 255, sig->denominator);
        }

        if (const auto barStart = position->getPpqPositionOfLastBarStart())
            t.bar_start = toBeats (*barStart);

        if (const auto bar = position->getBarCount())
            t.bar_number = (int32_t) *bar;

        if (position->getIsPlaying())   t.flags |= CLAP_TRANSPORT_IS_PLAYING;
        if (position->getIsRecording()) t.flags |= CLAP_TRANSPORT_IS_RECORDING;

        if (position->getIsLooping())
        {
            if (const auto loop = position->getLoopPoints())
            {
                t.flags |= CLAP_TRANSPORT_IS_LOOP_ACTIVE;
                t.loop_start_beats = toBeats (loop->ppqStart);
                t.loop_end_beats = toBeats (loop->ppqEnd);
            }
        }

        return true;
    }

    //==============================================================================
    // Host -> plugin: any parameter whose cached value moved since the
    // last block gets a CLAP_EVENT_PARAM_VALUE. Polling here (rather than
    // queueing at ClapParameter::setValue() time, which can be called
    // from any thread per AudioProcessorParameter's contract) means the
    // audio thread is the only writer to lastSentPlainValue, so it needs
    // no lock of its own - see ClapParameter's class comment.
    void pushParamChanges()
    {
        for (size_t i = 0; i < paramList.size(); ++i)
        {
            auto* p = paramList[i];
            const auto plain = p->currentPlainValue();

            if (juce::approximatelyEqual (plain, lastSentPlainValue[i]))
                continue;

            lastSentPlainValue[i] = plain;

            clap_event_param_value_t ev {};
            ev.header = makeHeader ((uint32_t) sizeof (ev), 0, CLAP_EVENT_PARAM_VALUE);
            ev.param_id = p->getClapId();
            ev.cookie = nullptr;
            ev.note_id = -1; ev.port_index = -1; ev.channel = -1; ev.key = -1;
            ev.value = plain;
            inputEvents.push (&ev.header);
        }
    }

    // Host -> plugin MIDI, picked by what the plugin's note port speaks:
    //
    //  - MPE dialect, or no CLAP dialect: every message goes raw
    //    (CLAP_EVENT_MIDI), notes included, so a plugin's own MPE engine
    //    sees member channels exactly as the controller sent them.
    //  - CLAP plus plain MIDI: notes as CLAP note events (the canonical
    //    form), everything else raw, so the plugin applies its own bend
    //    range and CC mappings.
    //  - CLAP only: notes as CLAP note events, and the per-note parts of
    //    MIDI become CLAP note expressions (see pushExpressionFromMidi),
    //    since such a plugin has no other way to hear them.
    void pushMidiInput (const juce::MidiBuffer& midi, int start, int len, bool firstChunk, bool lastChunk)
    {
        if (! clapPorts.noteIn.present)
            return;

        const auto& port = clapPorts.noteIn;
        const bool allRaw = port.mpeDialect || ! port.clapDialect;
        auto it = firstChunk ? midi.cbegin() : midi.findNextSamplePosition (start);

        for (; it != midi.cend(); ++it)
        {
            const auto meta = *it;

            if (! lastChunk && meta.samplePosition >= start + len)
                break;

            const auto time = (uint32_t) juce::jlimit (0, len - 1, meta.samplePosition - start);
            const auto* data = meta.data;
            const int size = meta.numBytes;

            if (size <= 0 || data == nullptr)
                continue;

            const uint8_t status = data[0];

            if (status == 0xF0)
            {
                if (! port.midiDialect)
                    continue;

                clap_event_midi_sysex_t ev {};
                ev.header = makeHeader ((uint32_t) sizeof (ev), time, CLAP_EVENT_MIDI_SYSEX);
                ev.port_index = 0;
                ev.buffer = data;   // valid until processBlock returns, which outlives process()
                ev.size = (uint32_t) size;
                inputEvents.push (&ev.header);
                continue;
            }

            if (status < 0x80 || size > 3)
                continue;

            if (allRaw)
            {
                pushRawMidi (data, size, time);
                continue;
            }

            const uint8_t kind = status & 0xF0;
            const int channel = status & 0x0F;
            const bool isNoteOn  = kind == 0x90 && size >= 3 && data[2] > 0;
            const bool isNoteOff = (kind == 0x80 || kind == 0x90) && size >= 3 && ! isNoteOn;

            if (isNoteOn || isNoteOff)
            {
                const int key = data[1] & 0x7F;
                pushNote (isNoteOn, channel, key, (double) (data[2] & 0x7F) / 127.0, time);

                if (isNoteOn)
                {
                    heldNotes[channel][key] = true;
                    // A member channel's bend/pressure/slide can arrive before
                    // its note; MPE expects the note to start with them.
                    if (! port.midiDialect)
                        pushCurrentExpressions (channel, key, time);
                }
                else
                {
                    heldNotes[channel][key] = false;
                }
                continue;
            }

            if (port.midiDialect)
                pushRawMidi (data, size, time);
            else
                pushExpressionFromMidi (data, size, time);
        }
    }

    void pushRawMidi (const uint8_t* data, int size, uint32_t time)
    {
        clap_event_midi_t ev {};
        ev.header = makeHeader ((uint32_t) sizeof (ev), time, CLAP_EVENT_MIDI);
        ev.port_index = 0;
        for (int b = 0; b < size && b < 3; ++b)
            ev.data[b] = data[b];
        inputEvents.push (&ev.header);
    }

    void pushNote (bool on, int channel, int key, double velocity, uint32_t time)
    {
        clap_event_note_t ev {};
        ev.header = makeHeader ((uint32_t) sizeof (ev), time, (uint16_t) (on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF));
        ev.note_id = -1;
        ev.port_index = 0;
        ev.channel = (int16_t) channel;
        ev.key = (int16_t) key;
        ev.velocity = velocity;
        inputEvents.push (&ev.header);
    }

    void pushExpression (clap_note_expression id, int channel, int key, double value, uint32_t time)
    {
        clap_event_note_expression_t ev {};
        ev.header = makeHeader ((uint32_t) sizeof (ev), time, CLAP_EVENT_NOTE_EXPRESSION);
        ev.expression_id = id;
        ev.note_id = -1;
        ev.port_index = 0;
        ev.channel = (int16_t) channel;
        ev.key = (int16_t) key;
        ev.value = value;
        inputEvents.push (&ev.header);
    }

    // MPE's standard ranges: the zone's master channel (MIDI channel 1)
    // bends every note by +-2 semitones, a member channel (2 to 16) bends
    // its own notes by +-48. A plain single-channel keyboard plays on
    // channel 1, so it gets the usual +-2 too.
    static constexpr double masterBendRange = 2.0;
    static constexpr double memberBendRange = 48.0;

    double tuningFor (int channel) const noexcept
    {
        return masterBend * masterBendRange + (channel == 0 ? 0.0 : memberBend[channel] * memberBendRange);
    }

    void pushCurrentExpressions (int channel, int key, uint32_t time)
    {
        if (const auto tuning = tuningFor (channel); tuning != 0.0)
            pushExpression (CLAP_NOTE_EXPRESSION_TUNING, channel, key, tuning, time);
        if (channelPressure[channel] > 0.0)
            pushExpression (CLAP_NOTE_EXPRESSION_PRESSURE, channel, key, channelPressure[channel], time);
        if (channelBrightness[channel] >= 0.0)
            pushExpression (CLAP_NOTE_EXPRESSION_BRIGHTNESS, channel, key, channelBrightness[channel], time);
    }

    template <typename Fn>
    void forEachHeldNote (int channel, Fn&& fn)
    {
        for (int ch = 0; ch < 16; ++ch)
            if (channel < 0 || ch == channel)
                for (int key = 0; key < 128; ++key)
                    if (heldNotes[ch][key])
                        fn (ch, key);
    }

    // CLAP-only plugins: pitch bend becomes per-note tuning, channel and
    // polyphonic aftertouch become pressure, CC74 becomes brightness, and
    // All Notes Off / All Sound Off release what that channel holds.
    void pushExpressionFromMidi (const uint8_t* data, int size, uint32_t time)
    {
        const int kind = data[0] & 0xF0;
        const int channel = data[0] & 0x0F;

        if (kind == 0xE0 && size >= 3)
        {
            const double bend = (double) (((data[2] & 0x7F) << 7) | (data[1] & 0x7F)) - 8192.0;
            const double normalised = juce::jlimit (-1.0, 1.0, bend / 8192.0);

            if (channel == 0)
                masterBend = normalised;
            else
                memberBend[channel] = normalised;

            forEachHeldNote (channel == 0 ? -1 : channel, [&] (int ch, int key)
                             { pushExpression (CLAP_NOTE_EXPRESSION_TUNING, ch, key, tuningFor (ch), time); });
        }
        else if (kind == 0xD0 && size >= 2)
        {
            channelPressure[channel] = (double) (data[1] & 0x7F) / 127.0;
            forEachHeldNote (channel, [&] (int ch, int key)
                             { pushExpression (CLAP_NOTE_EXPRESSION_PRESSURE, ch, key, channelPressure[ch], time); });
        }
        else if (kind == 0xA0 && size >= 3)
        {
            const int key = data[1] & 0x7F;
            if (heldNotes[channel][key])
                pushExpression (CLAP_NOTE_EXPRESSION_PRESSURE, channel, key, (double) (data[2] & 0x7F) / 127.0, time);
        }
        else if (kind == 0xB0 && size >= 3)
        {
            const int controller = data[1] & 0x7F;

            if (controller == 74)
            {
                channelBrightness[channel] = (double) (data[2] & 0x7F) / 127.0;
                forEachHeldNote (channel, [&] (int ch, int key)
                                 { pushExpression (CLAP_NOTE_EXPRESSION_BRIGHTNESS, ch, key, channelBrightness[ch], time); });
            }
            else if (controller == 120 || controller == 123)
            {
                forEachHeldNote (channel, [&] (int ch, int key)
                {
                    pushNote (false, ch, key, 0.0, time);
                    heldNotes[ch][key] = false;
                });
            }
        }
    }

    void resetExpressionState() noexcept
    {
        for (auto& row : heldNotes)
            std::fill (std::begin (row), std::end (row), false);
        masterBend = 0.0;
        std::fill (std::begin (memberBend), std::end (memberBend), 0.0);
        std::fill (std::begin (channelPressure), std::end (channelPressure), 0.0);
        std::fill (std::begin (channelBrightness), std::end (channelBrightness), -1.0);
    }

    void addMidiOut (const uint8_t* bytes, int size, int samplePosition)
    {
        scratchMidiOut.addEvent (bytes, size, samplePosition);
    }

    // Plugin -> host: parameter changes the plugin reported (e.g. its native
    // GUI moving a control) land on the cached ClapParameter objects, so
    // ProjectController::syncPluginParams() picks them up on its next poll.
    // Notes and MIDI become the node's MIDI output.
    void handleOutputEvents (int start, int len)
    {
        for (size_t i = 0; i < outputEvents.size(); ++i)
        {
            const auto* h = outputEvents.get (i);
            if (h == nullptr || h->space_id != CLAP_CORE_EVENT_SPACE_ID)
                continue;

            const int pos = start + (int) juce::jmin (h->time, (uint32_t) (len - 1));

            switch (h->type)
            {
                case CLAP_EVENT_PARAM_VALUE:
                {
                    const auto* ev = reinterpret_cast<const clap_event_param_value_t*> (h);
                    const int index = findParamIndexByClapId (ev->param_id);
                    if (index >= 0)
                    {
                        paramList[(size_t) index]->updateFromProcessor (ev->value);
                        // The plugin already has this value; don't echo it
                        // back as a host change on the next block.
                        lastSentPlainValue[(size_t) index] = paramList[(size_t) index]->currentPlainValue();
                    }
                    break;
                }

                case CLAP_EVENT_NOTE_ON:
                case CLAP_EVENT_NOTE_OFF:
                {
                    if (! clapPorts.noteOut.present)
                        break;

                    const auto* ev = reinterpret_cast<const clap_event_note_t*> (h);
                    if (ev->key < 0 || ev->key > 127)
                        break;

                    const bool on = h->type == CLAP_EVENT_NOTE_ON;
                    const int channel = ev->channel >= 0 && ev->channel < 16 ? ev->channel : 0;
                    const int velocity = juce::jlimit (on ? 1 : 0, 127, juce::roundToInt (ev->velocity * 127.0));

                    const uint8_t bytes[3] { (uint8_t) ((on ? 0x90 : 0x80) | channel), (uint8_t) ev->key, (uint8_t) velocity };
                    addMidiOut (bytes, 3, pos);
                    break;
                }

                case CLAP_EVENT_MIDI:
                {
                    if (! clapPorts.noteOut.present)
                        break;

                    const auto* ev = reinterpret_cast<const clap_event_midi_t*> (h);
                    if (ev->data[0] < 0x80 || ev->data[0] == 0xF0)
                        break;

                    const int size = juce::MidiMessage::getMessageLengthFromFirstByte (ev->data[0]);
                    if (size >= 1 && size <= 3)
                        addMidiOut (ev->data, size, pos);
                    break;
                }

                case CLAP_EVENT_MIDI_SYSEX:
                {
                    if (! clapPorts.noteOut.present)
                        break;

                    const auto* ev = reinterpret_cast<const clap_event_midi_sysex_t*> (h);
                    if (ev->buffer != nullptr && ev->size > 0)
                        addMidiOut (ev->buffer, (int) ev->size, pos);
                    break;
                }

                default:
                    break;
            }
        }
    }

    // JUCE channel index of one channel of a CLAP port, or -1 when its bus
    // is off or the buffer doesn't carry it.
    int bufferChannelFor (const ClapAudioPort& port, bool isInput, uint32_t ch, int numBufferChannels) const
    {
        if (port.juceBus < 0)
            return -1;

        const auto* bus = getBus (isInput, port.juceBus);
        if (bus == nullptr || ! bus->isEnabled() || (int) ch >= bus->getNumberOfChannels())
            return -1;

        const int index = bus->getChannelIndexInProcessBlockBuffer ((int) ch);
        return index >= 0 && index < numBufferChannels ? index : -1;
    }

    void processChunk (juce::AudioBuffer<float>& buffer, const juce::MidiBuffer& midi, int start, int len,
                       bool firstChunk, bool lastChunk, const clap_event_transport_t* transport)
    {
        const int numBufferChannels = buffer.getNumChannels();

        inputEvents.clear();
        if (firstChunk)
            pushParamChanges();
        pushMidiInput (midi, start, len, firstChunk, lastChunk);

        // Inputs are copied out first: input and output buses share the
        // same JUCE buffer channels, and CLAP only allows a plugin to be
        // handed aliased in/out buffers when it opted in via in_place_pair.
        for (const auto& port : clapPorts.inputs)
        {
            for (uint32_t ch = 0; ch < port.channels; ++ch)
            {
                float* dst = inScratch.getWritePointer ((int) (port.firstChannel + ch));
                const int src = bufferChannelFor (port, true, ch, numBufferChannels);

                if (src >= 0)
                    juce::FloatVectorOperations::copy (dst, buffer.getReadPointer (src, start), len);
                else
                    juce::FloatVectorOperations::clear (dst, len);

                inPtrs[port.firstChannel + ch] = dst;
            }
        }

        for (int ch = 0; ch < numBufferChannels; ++ch)
            buffer.clear (ch, start, len);

        for (const auto& port : clapPorts.outputs)
        {
            for (uint32_t ch = 0; ch < port.channels; ++ch)
            {
                const int dst = bufferChannelFor (port, false, ch, numBufferChannels);
                outPtrs[port.firstChannel + ch] = dst >= 0 ? buffer.getWritePointer (dst, start)
                                                           : outScratch.getWritePointer ((int) (port.firstChannel + ch));
            }
        }

        outputEvents.clear();

        const auto inEvents = inputEvents.asInput();
        const auto outEvents = outputEvents.asOutput();

        clap_process_t process {};
        process.steady_time = steadyTime;
        process.frames_count = (uint32_t) len;
        process.transport = transport;
        process.audio_inputs = clapInputs.empty() ? nullptr : clapInputs.data();
        process.audio_inputs_count = (uint32_t) clapInputs.size();
        process.audio_outputs = clapOutputs.empty() ? nullptr : clapOutputs.data();
        process.audio_outputs_count = (uint32_t) clapOutputs.size();
        process.in_events = &inEvents;
        process.out_events = &outEvents;

        const auto status = plugin->process (plugin, &process);
        steadyTime += len;

        if (status == CLAP_PROCESS_ERROR)
            for (int ch = 0; ch < numBufferChannels; ++ch)
                buffer.clear (ch, start, len);

        handleOutputEvents (start, len);
    }

    //==============================================================================
    std::unique_ptr<ClapDsoHandle> dso;          // declared first: unloaded last
    std::unique_ptr<ClapHostSide> hostSide;      // must outlive `plugin`
    const clap_plugin_t* plugin = nullptr;
    ClapPortLayout clapPorts;

    juce::String filePath;
    uint32_t factoryIndex = 0;
    juce::String pluginName, manufacturerName;

    const clap_plugin_params_t* paramsExt = nullptr;
    const clap_plugin_gui_t* guiExt = nullptr;
    const clap_plugin_state_t* stateExt = nullptr;
    const clap_plugin_latency_t* latencyExt = nullptr;

    bool isActivated = false;
    // Written on the audio thread (ensureProcessing), read on the message
    // thread once the graph stopped rendering (stopProcessingIfNeeded).
    std::atomic<bool> isProcessing { false }, startProcessingRefused { false };
    int64_t steadyTime = 0;
    int maxFrames = 1;

    std::vector<ClapParameter*> paramList;   // owned by AudioProcessor's parameter tree, not here
    std::vector<double> lastSentPlainValue;  // audio-thread-only, see pushParamChanges()
    ClapEventList inputEvents, outputEvents;

    juce::AudioBuffer<float> inScratch, outScratch;
    std::vector<float*> inPtrs, outPtrs;
    std::vector<clap_audio_buffer_t> clapInputs, clapOutputs;
    juce::MidiBuffer scratchMidiOut;

    // Audio-thread-only MIDI-to-expression state, see pushExpressionFromMidi().
    bool heldNotes[16][128] {};
    double masterBend = 0.0;
    double memberBend[16] {};
    double channelPressure[16] {};
    double channelBrightness[16] { -1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0,
                                   -1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0 };   // -1: never sent

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ClapPluginInstance)
};

//==============================================================================
// Embeds the plugin's native win32 GUI into its own PluginEditorWindow, the
// same wrapper VST3's editors use (Source/PluginHosting/PluginEditorWindow.h)
// - neither that class nor PluginGuiManager know or care that this editor's
// content comes from CLAP rather than VST3, which is the actual mechanism
// behind M7's "same Edit button behavior" acceptance criterion.
//
// DESIGN NOTE: JUCE doesn't hand out a per-Component native child HWND -
// only a top-level Component's peer has one. Embedding therefore targets the
// *window's* peer HWND (available once this editor is parented into a
// visible PluginEditorWindow - see attachIfPossible()), the same approach
// JUCE's own VST3 editor wrapper uses internally for VST3's native view.
// Because PluginEditorWindow's content *is* the editor (setContentOwned with
// no sibling components), the plugin's embedded child window ends up sized
// to the same area either way.
class ClapPluginEditor final : public juce::AudioProcessorEditor
{
public:
    explicit ClapPluginEditor (ClapPluginInstance& ownerIn)
        : juce::AudioProcessorEditor (ownerIn), owner (ownerIn)
    {
       #if JUCE_WINDOWS
        auto* gui = owner.guiExt;
        owner.hostSide->guiDestroyedByPlugin.store (false);

        guiCreated = gui != nullptr
                  && gui->is_api_supported (owner.plugin, CLAP_WINDOW_API_WIN32, false)
                  && gui->create (owner.plugin, CLAP_WINDOW_API_WIN32, false);

        uint32_t w = 400, h = 300;
        if (guiCreated)
        {
            // gui.h's embedding order: set_scale, can_resize, get_size,
            // then set_parent. The window has no peer yet, so the display
            // it opens on (PluginEditorWindow centres on the main one)
            // gives the first guess; attachIfPossible() corrects it.
            if (const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
                scale = juce::jmax (0.1, display->scale);

            gui->set_scale (owner.plugin, scale);
            canResize = gui->can_resize (owner.plugin);
            gui->get_size (owner.plugin, &w, &h);
        }
       #else
        uint32_t w = 400, h = 300;
       #endif

        setResizable (canResize, false);
        setSize (toLogical (w), toLogical (h));
    }

    ~ClapPluginEditor() override
    {
       #if JUCE_WINDOWS
        // If the plugin already told the host (via clap_host_gui::closed)
        // that it tore its own GUI down, calling hide()/destroy() again
        // would operate on resources the plugin considers already freed -
        // see ClapHostSide::guiClosed().
        if (guiCreated && ! owner.hostSide->guiDestroyedByPlugin.load()
            && owner.guiExt != nullptr && owner.plugin != nullptr)
        {
            owner.guiExt->hide (owner.plugin);
            owner.guiExt->destroy (owner.plugin);
        }
       #endif
    }

    void parentHierarchyChanged() override { attachIfPossible(); }

    void resized() override
    {
        attachIfPossible();

       #if JUCE_WINDOWS
        if (attached && canResize && ! applyingPluginSize && owner.guiExt != nullptr && owner.plugin != nullptr)
        {
            auto w = toPhysical (getWidth()), h = toPhysical (getHeight());
            owner.guiExt->adjust_size (owner.plugin, &w, &h);
            owner.guiExt->set_size (owner.plugin, w, h);

            // The plugin snapped the drag to a size it supports: follow it,
            // or the window and the plugin's child window disagree.
            if (toLogical (w) != getWidth() || toLogical (h) != getHeight())
            {
                const juce::ScopedValueSetter<bool> guard (applyingPluginSize, true);
                setSize (toLogical (w), toLogical (h));
            }
        }
       #endif
    }

    // The plugin asked for this size itself (request_resize), in physical
    // pixels. Not echoed back through set_size: gui.h doesn't require it,
    // and the plugin already has the size.
    void applyPluginRequestedSize (uint32_t width, uint32_t height)
    {
        const juce::ScopedValueSetter<bool> guard (applyingPluginSize, true);
        setSize (toLogical (width), toLogical (height));
    }

private:
    // DESIGN NOTE: a win32 CLAP GUI sizes itself in physical pixels
    // (clap/ext/gui.h, CLAP_WINDOW_API_WIN32), while JUCE components are in
    // logical ones, and Loom is per-monitor DPI aware. The editor used to
    // take the plugin's pixel size as its logical size and never call
    // set_scale, so at 125% scaling the window was 25% larger than the
    // plugin, and a host resize told the plugin a size 25% too small.
    int toLogical (uint32_t physical) const noexcept { return juce::jmax (1, juce::roundToInt ((double) physical / scale)); }
    uint32_t toPhysical (int logical) const noexcept { return (uint32_t) juce::jmax (1, juce::roundToInt ((double) logical * scale)); }

    void attachIfPossible()
    {
       #if JUCE_WINDOWS
        if (attached || attaching || ! guiCreated || getPeer() == nullptr)
            return;

        const juce::ScopedValueSetter<bool> guard (attaching, true);

        // The real scale of the monitor the window landed on.
        const auto peerScale = getPeer()->getPlatformScaleFactor()
                             * (double) juce::Desktop::getInstance().getGlobalScaleFactor();
        if (peerScale > 0.0 && ! juce::approximatelyEqual (peerScale, scale))
        {
            scale = peerScale;
            owner.guiExt->set_scale (owner.plugin, scale);

            uint32_t w = 0, h = 0;
            if (owner.guiExt->get_size (owner.plugin, &w, &h) && w > 0 && h > 0)
            {
                const juce::ScopedValueSetter<bool> sizeGuard (applyingPluginSize, true);
                setSize (toLogical (w), toLogical (h));
            }
        }

        clap_window_t window {};
        window.api = CLAP_WINDOW_API_WIN32;
        window.win32 = getPeer()->getNativeHandle();

        if (owner.guiExt->set_parent (owner.plugin, &window))
        {
            owner.guiExt->show (owner.plugin);
            attached = true;
        }
       #endif
    }

    ClapPluginInstance& owner;
    bool guiCreated = false;
    bool attached = false;
    bool attaching = false;            // re-entry guard: setSize below calls resized()
    bool applyingPluginSize = false;   // a size from the plugin, not to echo back
    bool canResize = false;
    double scale = 1.0;                // physical pixels per logical pixel

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ClapPluginEditor)
};

juce::AudioProcessorEditor* ClapPluginInstance::createEditor()
{
    return guiExt != nullptr ? new ClapPluginEditor (*this) : nullptr;
}

void ClapPluginInstance::applyRequestedGuiSize (uint32_t width, uint32_t height)
{
    // No open editor: nothing to resize. The next editor asks get_size.
    if (auto* editor = dynamic_cast<ClapPluginEditor*> (getActiveEditor()))
        editor->applyPluginRequestedSize (width, height);
}

//==============================================================================
// ClapPluginFormat

void ClapPluginFormat::findAllTypesForFile (juce::OwnedArray<juce::PluginDescription>& results,
                                            const juce::String& fileOrIdentifier)
{
    if (! fileMightContainThisPluginType (fileOrIdentifier))
        return;

    ClapDsoHandle dso { clapFileOf (fileOrIdentifier) };
    if (! dso.open())
        return;

    const auto* factory = static_cast<const clap_plugin_factory_t*> (dso.entry->get_factory (CLAP_PLUGIN_FACTORY_ID));
    if (factory == nullptr)
        return;

    const auto file = clapFileOf (fileOrIdentifier);
    const auto count = factory->get_plugin_count (factory);

    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* d = factory->get_plugin_descriptor (factory, i);
        if (d == nullptr || d->id == nullptr)
            continue;

        auto pd = std::make_unique<juce::PluginDescription>();
        fillDescriptionFromClap (*pd, file, *d, i, count > 1);
        results.add (pd.release());
    }
}

bool ClapPluginFormat::fileMightContainThisPluginType (const juce::String& fileOrIdentifier)
{
    return looksLikeClapFile (fileOrIdentifier);
}

juce::String ClapPluginFormat::getNameOfPluginFromIdentifier (const juce::String& fileOrIdentifier)
{
    return clapFileOf (fileOrIdentifier).getFileNameWithoutExtension();
}

bool ClapPluginFormat::pluginNeedsRescanning (const juce::PluginDescription& desc)
{
    return clapFileOf (desc.fileOrIdentifier).getLastModificationTime() != desc.lastFileModTime;
}

bool ClapPluginFormat::doesPluginStillExist (const juce::PluginDescription& desc)
{
    return clapFileOf (desc.fileOrIdentifier).exists();
}

juce::StringArray ClapPluginFormat::searchPathsForPlugins (const juce::FileSearchPath& directoriesToSearch,
                                                            bool recursive, bool)
{
    juce::StringArray results;
    for (int j = 0; j < directoriesToSearch.getNumPaths(); ++j)
        recursiveFileSearch (results, directoriesToSearch[j], recursive);
    return results;
}

void ClapPluginFormat::recursiveFileSearch (juce::StringArray& results, const juce::File& dir, bool recursive)
{
    for (const auto& iter : juce::RangedDirectoryIterator (dir, false, "*", juce::File::findFilesAndDirectories))
    {
        auto f = iter.getFile();
        bool isPlugin = false;

        if (fileMightContainThisPluginType (f.getFullPathName()))
        {
            isPlugin = true;
            results.add (f.getFullPathName());
        }

        if (recursive && ! isPlugin && f.isDirectory())
            recursiveFileSearch (results, f, true);
    }
}

juce::FileSearchPath ClapPluginFormat::getDefaultLocationsToSearch()
{
    juce::FileSearchPath result;
   #if JUCE_WINDOWS
    result.addPath (juce::File::getSpecialLocation (juce::File::commonApplicationDataDirectory)
                        .getChildFile ("CLAP").getFullPathName());
   #endif
    return result;
}

void ClapPluginFormat::createPluginInstance (const juce::PluginDescription& desc, double initialSampleRate,
                                             int initialBufferSize, PluginCreationCallback callback)
{
    juce::String error;
    auto instance = ClapPluginInstance::create (desc, initialSampleRate, initialBufferSize, error);
    callback (std::move (instance), error);
}

} // namespace loom
