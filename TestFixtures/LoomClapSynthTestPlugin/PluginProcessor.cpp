// A tiny, real CLAP instrument used to prove ClapPluginFormat.cpp hosts
// CLAP synths the way VST3 ones are hosted: no audio input, a stereo main
// output, and a note port in each direction. Same no-JUCE discipline as
// TestFixtures/LoomClapTestPlugin (see its DESIGN NOTE).
//
// Behaviour, chosen so a test can read every host-side path off the output:
//   - Audio: a DC level equal to the last note-on velocity while any note
//     is held, 0 otherwise, switched at each event's exact sample offset.
//   - Notes and MIDI: every incoming note or raw MIDI event is echoed to
//     the output note port unchanged, so a test can check timing and
//     dialect conversion in both directions.
//   - Transport: a read-only "Tempo" parameter (0..1000) that the plugin
//     reports back as a CLAP_EVENT_PARAM_VALUE whenever the host's
//     transport carries a tempo, plus CC 119 on channel 16 = tempo / 2.
//
// The file exports three plugins, which also makes it the multi-plugin
// fixture (each is loaded as "path|id", see Source/PluginHosting/
// PluginIdentifier.h):
//   0. LoomClapSynthTestPlugin: the above. Note ports speak CLAP and MIDI.
//   1. LoomClapExpressionTestPlugin: CLAP dialect only. Reports the last
//      tuning, pressure and brightness note expression it received through
//      read-only parameters, so a test can see the host's MIDI-to-
//      expression conversion.
//   2. LoomClapMpeTestPlugin: MPE dialect only. Echoes only raw MIDI
//      events, so a note coming back proves the host sent it raw.

#include <clap/clap.h>

#include <cstring>

namespace
{
    constexpr clap_id kTempoParamId = 0;
    constexpr clap_id kTuningParamId = 0, kPressureParamId = 1, kBrightnessParamId = 2;

    enum class Kind { synth = 0, expression = 1, mpe = 2 };

    const char* const synthFeatures[] = {
        CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, CLAP_PLUGIN_FEATURE_STEREO, nullptr
    };

    const clap_plugin_descriptor_t pluginDescriptors[] = {
        { CLAP_VERSION_INIT, "com.loom.clapsynthtestplugin", "LoomClapSynthTestPlugin", "Loom",
          "", "", "", "0.1.0", "Loom's minimal real CLAP instrument hosting-test fixture", synthFeatures },
        { CLAP_VERSION_INIT, "com.loom.clapexpressiontestplugin", "LoomClapExpressionTestPlugin", "Loom",
          "", "", "", "0.1.0", "Reports received CLAP note expressions", synthFeatures },
        { CLAP_VERSION_INIT, "com.loom.clapmpetestplugin", "LoomClapMpeTestPlugin", "Loom",
          "", "", "", "0.1.0", "MPE-dialect note port that echoes raw MIDI", synthFeatures },
    };

    constexpr uint32_t kPluginCount = 3;

    struct PluginData
    {
        Kind kind = Kind::synth;
        double tuning = 0.0, pressure = 0.0, brightness = 0.0;
        bool held[16][128] {};
        int heldCount = 0;
        float amplitude = 0.0f;
        double tempo = 0.0;
    };

    void copyName (char* dst, size_t capacity, const char* src)
    {
        std::memset (dst, 0, capacity);
        std::memcpy (dst, src, std::strlen (src) < capacity - 1 ? std::strlen (src) : capacity - 1);
    }

    //======================================================================
    // clap_plugin_audio_ports: one stereo output, no inputs.
    uint32_t CLAP_ABI audioPortsCount (const clap_plugin_t*, bool isInput) { return isInput ? 0 : 1; }

    bool CLAP_ABI audioPortsGet (const clap_plugin_t*, uint32_t index, bool isInput, clap_audio_port_info_t* info)
    {
        if (isInput || index != 0)
            return false;

        std::memset (info, 0, sizeof (*info));
        info->id = 0;
        copyName (info->name, sizeof (info->name), "Out");
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->port_type = CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }

    const clap_plugin_audio_ports_t audioPortsExtension = { &audioPortsCount, &audioPortsGet };

    //======================================================================
    // clap_plugin_note_ports: one port each way, CLAP and MIDI dialects.
    uint32_t CLAP_ABI notePortsCount (const clap_plugin_t*, bool) { return 1; }

    Kind kindOf (const clap_plugin_t* plugin) { return static_cast<PluginData*> (plugin->plugin_data)->kind; }

    bool CLAP_ABI notePortsGet (const clap_plugin_t* plugin, uint32_t index, bool isInput, clap_note_port_info_t* info)
    {
        if (index != 0)
            return false;

        std::memset (info, 0, sizeof (*info));
        info->id = 0;

        switch (kindOf (plugin))
        {
            case Kind::synth:
                info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
                info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
                break;
            case Kind::expression:
                info->supported_dialects = CLAP_NOTE_DIALECT_CLAP;
                info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
                break;
            case Kind::mpe:
                info->supported_dialects = isInput ? CLAP_NOTE_DIALECT_MIDI_MPE : CLAP_NOTE_DIALECT_MIDI;
                info->preferred_dialect = isInput ? CLAP_NOTE_DIALECT_MIDI_MPE : CLAP_NOTE_DIALECT_MIDI;
                break;
        }

        copyName (info->name, sizeof (info->name), isInput ? "Notes In" : "Notes Out");
        return true;
    }

    const clap_plugin_note_ports_t notePortsExtension = { &notePortsCount, &notePortsGet };

    //======================================================================
    // clap_plugin_params: the read-only "Tempo" report.
    uint32_t CLAP_ABI paramsCount (const clap_plugin_t* plugin) { return kindOf (plugin) == Kind::expression ? 3 : 1; }

    bool CLAP_ABI paramsGetInfo (const clap_plugin_t* plugin, uint32_t index, clap_param_info_t* info)
    {
        if (kindOf (plugin) == Kind::expression)
        {
            if (index > 2)
                return false;

            std::memset (info, 0, sizeof (*info));
            info->id = index;
            info->flags = CLAP_PARAM_IS_READONLY;
            copyName (info->name, sizeof (info->name), index == 0 ? "Tuning" : index == 1 ? "Pressure" : "Brightness");
            info->min_value = index == 0 ? -120.0 : 0.0;
            info->max_value = index == 0 ? 120.0 : 1.0;
            info->default_value = 0.0;
            return true;
        }

        if (index != 0)
            return false;

        std::memset (info, 0, sizeof (*info));
        info->id = kTempoParamId;
        info->flags = CLAP_PARAM_IS_READONLY;
        copyName (info->name, sizeof (info->name), "Tempo");
        info->min_value = 0.0;
        info->max_value = 1000.0;
        info->default_value = 0.0;
        return true;
    }

    bool CLAP_ABI paramsGetValue (const clap_plugin_t* plugin, clap_id id, double* value)
    {
        const auto* data = static_cast<PluginData*> (plugin->plugin_data);
        if (data->kind == Kind::expression)
        {
            if (id > 2)
                return false;
            *value = id == kTuningParamId ? data->tuning : id == kPressureParamId ? data->pressure : data->brightness;
            return true;
        }

        if (id != kTempoParamId)
            return false;
        *value = static_cast<PluginData*> (plugin->plugin_data)->tempo;
        return true;
    }

    bool CLAP_ABI paramsValueToText (const clap_plugin_t*, clap_id, double, char*, uint32_t) { return false; }
    bool CLAP_ABI paramsTextToValue (const clap_plugin_t*, clap_id, const char*, double*) { return false; }
    void CLAP_ABI paramsFlush (const clap_plugin_t*, const clap_input_events_t*, const clap_output_events_t*) {}

    const clap_plugin_params_t paramsExtension = {
        &paramsCount, &paramsGetInfo, &paramsGetValue, &paramsValueToText, &paramsTextToValue, &paramsFlush
    };

    //======================================================================
    void noteOn (PluginData* data, int channel, int key, double velocity)
    {
        if (channel < 0 || channel > 15 || key < 0 || key > 127)
            return;

        if (! data->held[channel][key])
        {
            data->held[channel][key] = true;
            ++data->heldCount;
        }
        data->amplitude = (float) velocity;
    }

    void noteOff (PluginData* data, int channel, int key)
    {
        if (channel < 0 || channel > 15 || key < 0 || key > 127 || ! data->held[channel][key])
            return;

        data->held[channel][key] = false;
        if (--data->heldCount == 0)
            data->amplitude = 0.0f;
    }

    void applyEvent (PluginData* data, const clap_event_header_t* header)
    {
        if (header->space_id != CLAP_CORE_EVENT_SPACE_ID)
            return;

        if (header->type == CLAP_EVENT_NOTE_ON || header->type == CLAP_EVENT_NOTE_OFF)
        {
            const auto* ev = reinterpret_cast<const clap_event_note_t*> (header);
            if (header->type == CLAP_EVENT_NOTE_ON)
                noteOn (data, ev->channel < 0 ? 0 : ev->channel, ev->key, ev->velocity);
            else
                noteOff (data, ev->channel < 0 ? 0 : ev->channel, ev->key);
        }
        else if (header->type == CLAP_EVENT_MIDI)
        {
            const auto* ev = reinterpret_cast<const clap_event_midi_t*> (header);
            const int kind = ev->data[0] & 0xF0;
            const int channel = ev->data[0] & 0x0F;

            if (kind == 0x90 && ev->data[2] > 0)
                noteOn (data, channel, ev->data[1], ev->data[2] / 127.0);
            else if (kind == 0x80 || kind == 0x90)
                noteOff (data, channel, ev->data[1]);
        }
    }

    bool isEchoed (const PluginData* data, const clap_event_header_t* header)
    {
        if (header->space_id != CLAP_CORE_EVENT_SPACE_ID)
            return false;
        if (data->kind == Kind::mpe)
            return header->type == CLAP_EVENT_MIDI;
        return header->type == CLAP_EVENT_NOTE_ON || header->type == CLAP_EVENT_NOTE_OFF
            || header->type == CLAP_EVENT_MIDI;
    }

    void pushParamValue (const clap_output_events_t* out, clap_id id, double value)
    {
        clap_event_param_value_t ev {};
        ev.header.size = sizeof (ev);
        ev.header.time = 0;
        ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        ev.header.type = CLAP_EVENT_PARAM_VALUE;
        ev.param_id = id;
        ev.note_id = -1; ev.port_index = -1; ev.channel = -1; ev.key = -1;
        ev.value = value;
        out->try_push (out, &ev.header);
    }

    // Expression plugin: remember the latest value of each expression kind
    // and report it back through its read-only parameter.
    void applyExpression (PluginData* data, const clap_event_header_t* header, const clap_output_events_t* out)
    {
        if (header->space_id != CLAP_CORE_EVENT_SPACE_ID || header->type != CLAP_EVENT_NOTE_EXPRESSION || out == nullptr)
            return;

        const auto* ev = reinterpret_cast<const clap_event_note_expression_t*> (header);
        if (ev->expression_id == CLAP_NOTE_EXPRESSION_TUNING)
            pushParamValue (out, kTuningParamId, data->tuning = ev->value);
        else if (ev->expression_id == CLAP_NOTE_EXPRESSION_PRESSURE)
            pushParamValue (out, kPressureParamId, data->pressure = ev->value);
        else if (ev->expression_id == CLAP_NOTE_EXPRESSION_BRIGHTNESS)
            pushParamValue (out, kBrightnessParamId, data->brightness = ev->value);
    }

    //======================================================================
    // clap_plugin
    bool CLAP_ABI pluginInit (const clap_plugin_t*) { return true; }

    void CLAP_ABI pluginDestroy (const clap_plugin_t* plugin)
    {
        delete static_cast<PluginData*> (plugin->plugin_data);
        delete plugin;
    }

    bool CLAP_ABI pluginActivate (const clap_plugin_t*, double, uint32_t, uint32_t) { return true; }
    void CLAP_ABI pluginDeactivate (const clap_plugin_t*) {}
    bool CLAP_ABI pluginStartProcessing (const clap_plugin_t*) { return true; }
    void CLAP_ABI pluginStopProcessing (const clap_plugin_t*) {}
    void CLAP_ABI pluginReset (const clap_plugin_t*) {}
    void CLAP_ABI pluginOnMainThread (const clap_plugin_t*) {}

    clap_process_status CLAP_ABI pluginProcess (const clap_plugin_t* plugin, const clap_process_t* process)
    {
        auto* data = static_cast<PluginData*> (plugin->plugin_data);
        const uint32_t frames = process->frames_count;

        float* left = nullptr;
        float* right = nullptr;
        if (process->audio_outputs_count > 0 && process->audio_outputs[0].channel_count >= 2)
        {
            left = process->audio_outputs[0].data32[0];
            right = process->audio_outputs[0].data32[1];
        }

        uint32_t frame = 0;
        auto renderUntil = [&] (uint32_t until)
        {
            for (; frame < until && frame < frames; ++frame)
                if (left != nullptr)
                    left[frame] = right[frame] = data->amplitude;
        };

        const auto* in = process->in_events;
        const uint32_t count = in != nullptr ? in->size (in) : 0;

        for (uint32_t i = 0; i < count; ++i)
        {
            const auto* header = in->get (in, i);
            if (header == nullptr)
                continue;

            renderUntil (header->time);
            applyEvent (data, header);
            applyExpression (data, header, process->out_events);

            if (isEchoed (data, header) && process->out_events != nullptr)
                process->out_events->try_push (process->out_events, header);
        }

        renderUntil (frames);

        if (data->kind == Kind::synth && process->transport != nullptr
            && (process->transport->flags & CLAP_TRANSPORT_HAS_TEMPO) != 0 && process->out_events != nullptr)
        {
            data->tempo = process->transport->tempo;
            pushParamValue (process->out_events, kTempoParamId, data->tempo);

            // Also as MIDI (CC 119 on channel 16, value tempo / 2): the
            // sandbox doesn't relay plugin-side parameter changes back, but
            // it does relay MIDI, so this is how a sandbox test sees tempo.
            const double half = data->tempo / 2.0;
            clap_event_midi_t cc {};
            cc.header.size = sizeof (cc);
            cc.header.time = 0;
            cc.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            cc.header.type = CLAP_EVENT_MIDI;
            cc.port_index = 0;
            cc.data[0] = 0xBF;
            cc.data[1] = 119;
            cc.data[2] = (uint8_t) (half < 0.0 ? 0 : half > 127.0 ? 127 : (int) (half + 0.5));
            process->out_events->try_push (process->out_events, &cc.header);
        }

        return CLAP_PROCESS_CONTINUE;
    }

    const void* CLAP_ABI pluginGetExtension (const clap_plugin_t*, const char* id)
    {
        if (id == nullptr) return nullptr;
        if (std::strcmp (id, CLAP_EXT_AUDIO_PORTS) == 0) return &audioPortsExtension;
        if (std::strcmp (id, CLAP_EXT_NOTE_PORTS) == 0) return &notePortsExtension;
        if (std::strcmp (id, CLAP_EXT_PARAMS) == 0) return &paramsExtension;
        return nullptr;
    }

    //======================================================================
    // clap_plugin_factory / clap_plugin_entry
    uint32_t CLAP_ABI factoryGetPluginCount (const clap_plugin_factory_t*) { return kPluginCount; }

    const clap_plugin_descriptor_t* CLAP_ABI factoryGetPluginDescriptor (const clap_plugin_factory_t*, uint32_t index)
    {
        return index < kPluginCount ? &pluginDescriptors[index] : nullptr;
    }

    const clap_plugin_t* CLAP_ABI factoryCreatePlugin (const clap_plugin_factory_t*, const clap_host_t*,
                                                        const char* pluginId)
    {
        if (pluginId == nullptr)
            return nullptr;

        uint32_t index = 0;
        while (index < kPluginCount && std::strcmp (pluginId, pluginDescriptors[index].id) != 0)
            ++index;
        if (index == kPluginCount)
            return nullptr;

        auto* data = new PluginData();
        data->kind = static_cast<Kind> (index);

        auto* plugin = new clap_plugin_t();
        plugin->desc = &pluginDescriptors[index];
        plugin->plugin_data = data;
        plugin->init = &pluginInit;
        plugin->destroy = &pluginDestroy;
        plugin->activate = &pluginActivate;
        plugin->deactivate = &pluginDeactivate;
        plugin->start_processing = &pluginStartProcessing;
        plugin->stop_processing = &pluginStopProcessing;
        plugin->reset = &pluginReset;
        plugin->process = &pluginProcess;
        plugin->get_extension = &pluginGetExtension;
        plugin->on_main_thread = &pluginOnMainThread;
        return plugin;
    }

    const clap_plugin_factory_t pluginFactory = {
        &factoryGetPluginCount, &factoryGetPluginDescriptor, &factoryCreatePlugin
    };

    bool CLAP_ABI entryInit (const char*) { return true; }
    void CLAP_ABI entryDeinit() {}

    const void* CLAP_ABI entryGetFactory (const char* factoryId)
    {
        if (factoryId != nullptr && std::strcmp (factoryId, CLAP_PLUGIN_FACTORY_ID) == 0)
            return &pluginFactory;
        return nullptr;
    }
}

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION_INIT,
    &entryInit,
    &entryDeinit,
    &entryGetFactory
};
