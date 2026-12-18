#include "ClapPluginFormat.h"
#include "PluginHost.h"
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
    // Accepts a bare path or "path|clapId". See PluginIdentifier.h.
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
    // RAII around one open CLAP DSO. Each instance owns its own.
    // CLAP allows repeated init()/deinit() in matched pairs.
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

    // CLAP has no isSynth flag. "instrument" marks a synth.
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
        // DESIGN NOTE: Loom keys plugins by fileOrIdentifier alone.
        // Multi-plugin files therefore use "path|clapId" per plugin.
        // The factory index still rides in uniqueId/deprecatedUid.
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
    // Fixed-capacity list behind CLAP's input and output events.
    // Events are copied into an 8-byte-aligned arena.
    // Sized off the audio thread, never grown. Full rejects pushes.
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

        // DESIGN NOTE: CLAP only keeps sysex pointers during try_push().
        // The payload is copied into the arena and repointed.
        // A payload that doesn't fit drops the event.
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
    // clap.state stream callbacks over a juce::MemoryBlock.
    // Each call moves every byte. The plugin must loop itself.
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
    // Host side of the CLAP handshake, created before the plugin.
    //
    // DESIGN NOTE: JUCE fixes buses at construction.
    // CLAP reveals ports only after init(), which needs a host.
    // So host_data lives here, not on ClapPluginInstance.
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

            state.mark_dirty = &stateMarkDirty;
        }

        clap_host_t host {};
        clap_host_gui_t gui {};
        clap_host_state_t state {};

        // The instance being served, once it exists.
        juce::AudioProcessor* owner = nullptr;

        // Set from any thread, serviced by the instance's timer.
        std::atomic<bool> callbackRequested { false };
        std::atomic<bool> guiDestroyedByPlugin { false };

        // Physical pixels, packed width << 32 | height. No tearing.
        // 0 means none. Applied by the instance's timer.
        std::atomic<uint64_t> requestedGuiSize { 0 };

    private:
        static ClapHostSide& from (const clap_host_t* h) { return *static_cast<ClapHostSide*> (h->host_data); }

        static const void* CLAP_ABI getExtension (const clap_host_t* h, const char* id)
        {
            if (id != nullptr && std::strcmp (id, CLAP_EXT_GUI) == 0)
                return &from (h).gui;
            if (id != nullptr && std::strcmp (id, CLAP_EXT_STATE) == 0)
                return &from (h).state;
            // DESIGN NOTE: no CLAP_EXT_LATENCY on purpose.
            // Latency is only re-read at activation.
            // Advertising change notifications we ignore would mislead.
            return nullptr;
        }

        static void CLAP_ABI requestRestart (const clap_host_t*) {}
        static void CLAP_ABI requestProcess (const clap_host_t*) {}   // Loom always processes

        static void CLAP_ABI requestCallback (const clap_host_t* h)
        {
            from (h).callbackRequested.store (true);
        }

        // [main-thread] by spec.
        static void CLAP_ABI stateMarkDirty (const clap_host_t* h)
        {
            if (auto* processor = from (h).owner)
                processor->updateHostDisplay (juce::AudioProcessorListener::ChangeDetails{}.withNonParameterStateChanged (true));
        }

        static void CLAP_ABI guiResizeHintsChanged (const clap_host_t*) {}

        // DESIGN NOTE: may come from any thread.
        // Only records the size. The timer resizes later.
        static bool CLAP_ABI guiRequestResize (const clap_host_t* h, uint32_t width, uint32_t height)
        {
            if (width == 0 || height == 0)
                return false;

            from (h).requestedGuiSize.store (((uint64_t) width << 32) | (uint64_t) height);
            return true;
        }
        static bool CLAP_ABI guiRequestShow (const clap_host_t*) { return true; }
        static bool CLAP_ABI guiRequestHide (const clap_host_t*) { return true; }

        // Backstop for badly behaved plugins.
        static void CLAP_ABI guiClosed (const clap_host_t* h, bool wasDestroyed)
        {
            if (wasDestroyed)
                from (h).guiDestroyedByPlugin.store (true);
        }

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ClapHostSide)
    };

    //==============================================================================
    // Ports keep CLAP index order, as clap_process_t requires.
    // juceBus is -1 for zero-channel ports.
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

    // JUCE's bus 0 is main, so CLAP's main leads.
    // Without a flagged main, CLAP says assume index 0.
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

    // Only the first note port per direction. Like VST3 hosting.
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

        // CLAP note events are mandatory, so fall back to them.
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

        // "path|clapId" names its plugin. Bare paths use the index.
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

        // Plugin init comes first so real ports shape the buses.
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
        hostSide->owner = nullptr;   // teardown must not report edits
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

    // Buses may be off. Enabled ones keep CLAP's channel count.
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

        // start_processing() is audio thread only, so not here.
        isActivated = plugin->activate (plugin, newSampleRate, 1, (uint32_t) maxFrames);
        startProcessingRefused.store (false, std::memory_order_relaxed);

        // latency.h: only valid once activated, fixed during activate.
        // So re-read on every activation.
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

        // CLAP forbids blocks over maxFrames, so split them.
        for (int start = 0; start < numSamples; start += maxFrames)
        {
            const int len = juce::jmin (maxFrames, numSamples - start);
            processChunk (buffer, midi, start, len, start == 0, start + len >= numSamples,
                          hasTransport ? &transport : nullptr);
        }

        // Output only what the plugin produced, like JUCE's VST3.
        // swapWith never allocates.
        midi.swapWith (scratchMidiOut);
    }

    using AudioProcessor::processBlock;

    //==============================================================================
    int getNumPrograms() override                            { return 0; }
    int getCurrentProgram() override                          { return 0; }
    void setCurrentProgram (int) override                     {}
    const juce::String getProgramName (int) override          { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    // Without clap.state, there is nothing to save or restore.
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

        // Resync parameter caches, or knobs show pre-load values.
        // Also lastSentPlainValue, so it is not pushed back.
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

        // Only updates the cache, from any thread.
        // processBlock pushes it to the plugin.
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

        // Plugin to host.
        void updateFromProcessor (double plainValue)
        {
            if (! std::isfinite (plainValue))
                return;   // NaN would stick in the cache and echo.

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

        // Stepped params only take whole values.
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

        // MIDI-only effects are fine. Neither kind is not.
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

                // Only main starts enabled. Sidechains are opt-in.
                // Secondary outputs stay off.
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

        // Sized once. processChunk() only rewrites the pointers.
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

        // Fixed capacity. Overflow events are dropped.
        inputEvents.allocate (paramList.size() + 4096, (paramList.size() + 4096) * 64);
        outputEvents.allocate (paramList.size() + 4096, (paramList.size() + 4096) * 64);
        scratchMidiOut.ensureSize (8192);

        lastSentPlainValue.assign (paramList.size(), 0.0);
        for (size_t i = 0; i < paramList.size(); ++i)
            lastSentPlainValue[i] = paramList[i]->currentPlainValue();

        hostSide->owner = this;

        // A timer polls request_callback, avoiding audio-thread messaging.
        // The sandbox child has no message loop.
        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            startTimerHz (30);
    }

    // DESIGN NOTE: start_processing() is audio thread only.
    // So it runs on the first audio callback.
    // A refusal stays silent until the next prepare.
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

    // Also audio thread by spec. But no callback remains here.
    // CLAP hosts commonly stop right before deactivate().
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
    // From the graph's play head, so tempo sync follows Loom.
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
    // Polled here, so only the audio thread writes lastSentPlainValue.
    // No lock needed.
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

    // MIDI form depends on the note port's dialect:
    //  - MPE or no CLAP: everything raw, notes included.
    //  - CLAP plus MIDI: CLAP notes, the rest raw.
    //  - CLAP only: CLAP notes plus note expressions.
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
                ev.buffer = data;   // valid until processBlock returns, outliving process()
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
                    // MPE notes must start with pre-sent member channel expression.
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

    int masterChannelOf (int channel) const noexcept
    {
        if (lowerZoneMembers > 0 && channel >= 1 && channel <= lowerZoneMembers)
            return 0;
        if (upperZoneMembers > 0 && channel <= 14 && channel >= 15 - upperZoneMembers)
            return 15;
        return -1;
    }

    double tuningFor (int channel) const noexcept
    {
        const int master = masterChannelOf (channel);
        return channelBend[channel] * bendRange[channel]
             + (master >= 0 ? channelBend[master] * bendRange[master] : 0.0);
    }

    void pushTuningForAllHeldNotes (uint32_t time)
    {
        forEachHeldNote (-1, [&] (int ch, int key)
                         { pushExpression (CLAP_NOTE_EXPRESSION_TUNING, ch, key, tuningFor (ch), time); });
    }

    // RPN 0 on a member sets every member's range.
    void setBendRange (int channel, double semitones, uint32_t time)
    {
        const int master = masterChannelOf (channel);
        for (int ch = 0; ch < 16; ++ch)
            if (ch == channel || (master >= 0 && masterChannelOf (ch) == master))
                bendRange[ch] = semitones;
        pushTuningForAllHeldNotes (time);
    }

    // MPE Configuration Message. The newest zone wins any overlap.
    void setZone (int masterChannel, int members, uint32_t time)
    {
        members = juce::jlimit (0, 15, members);
        if (masterChannel == 0)
        {
            lowerZoneMembers = members;
            upperZoneMembers = juce::jmin (upperZoneMembers, juce::jmax (0, 14 - members));
        }
        else
        {
            upperZoneMembers = members;
            lowerZoneMembers = juce::jmin (lowerZoneMembers, juce::jmax (0, 14 - members));
        }

        if (members > 0)
        {
            bendRange[masterChannel] = 2.0;
            for (int ch = 0; ch < 16; ++ch)
                if (masterChannelOf (ch) == masterChannel)
                    bendRange[ch] = 48.0;
        }
        pushTuningForAllHeldNotes (time);
    }

    void handleRpnController (int channel, int controller, int value, uint32_t time)
    {
        auto& rpn = rpnSelection[channel];
        if (controller == 101)
            rpn.msb = value;
        else if (controller == 100)
            rpn.lsb = value;
        else if (controller == 99 || controller == 98)
            rpn = {};
        else if (rpn.msb == 0 && rpn.lsb == 0 && controller == 6)
            setBendRange (channel, value, time);
        else if (rpn.msb == 0 && rpn.lsb == 0 && controller == 38)
            setBendRange (channel, std::floor (bendRange[channel]) + value / 100.0, time);
        else if (rpn.msb == 0 && rpn.lsb == 6 && controller == 6 && (channel == 0 || channel == 15))
            setZone (channel, value, time);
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

    // For CLAP-only plugins, MIDI controls become note expressions.
    void pushExpressionFromMidi (const uint8_t* data, int size, uint32_t time)
    {
        const int kind = data[0] & 0xF0;
        const int channel = data[0] & 0x0F;

        if (kind == 0xE0 && size >= 3)
        {
            const double bend = (double) (((data[2] & 0x7F) << 7) | (data[1] & 0x7F)) - 8192.0;
            const double normalised = juce::jlimit (-1.0, 1.0, bend / 8192.0);

            channelBend[channel] = normalised;

            forEachHeldNote (-1, [&] (int ch, int key)
            {
                if (ch == channel || masterChannelOf (ch) == channel)
                    pushExpression (CLAP_NOTE_EXPRESSION_TUNING, ch, key, tuningFor (ch), time);
            });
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
            else
            {
                handleRpnController (channel, controller, data[2] & 0x7F, time);
            }
        }
    }

    // Zones and bend ranges outlive a reactivation.
    void resetExpressionState() noexcept
    {
        for (auto& row : heldNotes)
            std::fill (std::begin (row), std::end (row), false);
        std::fill (std::begin (channelBend), std::end (channelBend), 0.0);
        std::fill (std::begin (rpnSelection), std::end (rpnSelection), RpnSelection {});
        std::fill (std::begin (channelPressure), std::end (channelPressure), 0.0);
        std::fill (std::begin (channelBrightness), std::end (channelBrightness), -1.0);
    }

    void addMidiOut (const uint8_t* bytes, int size, int samplePosition)
    {
        scratchMidiOut.addEvent (bytes, size, samplePosition);
    }

    // Updates cached params for syncPluginParams() to poll.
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
                        // Already known to the plugin. Don't echo it back.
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

    // JUCE channel index for a CLAP port channel.
    // -1 if the bus is off or absent.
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

        // Copy inputs first: JUCE shares in/out channels.
        // CLAP only allows aliasing with in_place_pair.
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
    // Written on the audio thread.
    // Read on the message thread after rendering stops.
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
    double channelBend[16] {};

    // Until an MCM arrives: one implicit 15-member lower zone.
    int lowerZoneMembers = 15, upperZoneMembers = 0;
    double bendRange[16] { 2.0, 48.0, 48.0, 48.0, 48.0, 48.0, 48.0, 48.0,
                           48.0, 48.0, 48.0, 48.0, 48.0, 48.0, 48.0, 48.0 };

    struct RpnSelection { int msb = 127, lsb = 127; };
    RpnSelection rpnSelection[16];
    double channelPressure[16] {};
    double channelBrightness[16] { -1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0,
                                   -1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0 };   // -1: never sent

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ClapPluginInstance)
};

//==============================================================================
// Embeds the plugin's win32 GUI, like VST3 editors.
//
// DESIGN NOTE: JUCE gives only top-level components an HWND.
// So embed into the window's peer. See attachIfPossible().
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
            // gui.h order: set_scale, can_resize, get_size, set_parent.
            // No peer yet, so guess the primary display's scale.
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
        // After guiClosed teardown, hide()/destroy() would hit freed resources.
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

            // The plugin snapped the size. Follow it.
            if (toLogical (w) != getWidth() || toLogical (h) != getHeight())
            {
                const juce::ScopedValueSetter<bool> guard (applyingPluginSize, true);
                setSize (toLogical (w), toLogical (h));
            }
        }
       #endif
    }

    // Physical pixels. Not echoed through set_size.
    void applyPluginRequestedSize (uint32_t width, uint32_t height)
    {
        const juce::ScopedValueSetter<bool> guard (applyingPluginSize, true);
        setSize (toLogical (width), toLogical (height));
    }

private:
    // DESIGN NOTE: CLAP win32 GUIs use physical pixels.
    // JUCE uses logical ones, and Loom is per-monitor DPI aware.
    // Skipping conversion breaks sizing on scaled displays.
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
    bool attaching = false;            // Re-entry guard: setSize calls resized().
    bool applyingPluginSize = false;   // Plugin-sent size. Don't echo it.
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
    for (const auto& folder : PluginHost::standardPluginFolders ("CLAP"))
        result.add (juce::File (folder));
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
