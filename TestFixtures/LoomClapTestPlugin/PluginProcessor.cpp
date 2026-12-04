// A tiny, real CLAP plugin used to exercise Source/PluginHosting/
// ClapPluginFormat.cpp end to end, M7 (§2.2/§7), the CLAP counterpart to
// TestFixtures/LoomTestPlugin's VST3 fixture.
//
// DESIGN NOTE: deliberately has *no* JUCE dependency, unlike LoomTestPlugin
// (a real juce_audio_plugin_client build). JUCE doesn't author CLAP plugins
// at all (see ClapPluginFormat.h's DESIGN NOTE on the §2.2 decision), so
// there's no "JUCE CLAP client" to build against, and hosting a plugin built
// entirely from the raw C ABI is a stronger proof that ClapPluginFormat
// actually speaks the CLAP protocol correctly, rather than a JUCE host
// happening to agree with a JUCE-authored plugin about shared assumptions
// neither side had to state.
//
// One "level" parameter (0..1, default 0.5), stereo passthrough with gain
// applied, and a minimal real win32 child-window GUI (a solid-colour
// rectangle, no interactive control): enough to exercise the full
// create/set_parent/show/hide/destroy round trip ClapPluginEditor drives,
// without needing this fixture to also implement CLAP's host-facing
// request_flush/param-flush round trip. ClapHostingTests.cpp instead drives
// parameter changes the same way PluginHostingTests.cpp's VST3 test does:
// calling setValueNotifyingHost() directly on the hosted parameter object,
// standing in for "the plugin's own GUI changed something".

#include <clap/clap.h>

#include <cstdlib>
#include <cstring>
#include <cstdio>

#if defined(_WIN32)
 #include <windows.h>
#endif

namespace
{
    constexpr clap_id kLevelParamId = 0;

    const char* const noFeatures[] = { nullptr };

    const clap_plugin_descriptor_t pluginDescriptor = {
        CLAP_VERSION_INIT,
        "com.loom.claptestplugin",
        "LoomClapTestPlugin",
        "Loom",
        "", "", "", "0.1.0",
        "Loom's minimal real CLAP hosting-test fixture",
        noFeatures
    };

    struct PluginData
    {
        const clap_host_t* host = nullptr;
        double sampleRate = 44100.0;
        float level = 0.5f;
        // State only, no parameter: lets a test tell a full state restore
        // apart from one that only reapplies parameter values.
        float extra = 0.0f;
        uint32_t guiWidth = 300, guiHeight = 120;
       #if defined(_WIN32)
        HWND guiWindow = nullptr;
       #endif
    };

    //======================================================================
   #if defined(_WIN32)
    LRESULT CALLBACK guiWndProc (HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_PAINT)
        {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint (hwnd, &ps);
            RECT rc;
            GetClientRect (hwnd, &rc);
            HBRUSH brush = CreateSolidBrush (RGB (60, 120, 90));
            FillRect (hdc, &rc, brush);
            DeleteObject (brush);
            EndPaint (hwnd, &ps);
            return 0;
        }
        return DefWindowProcW (hwnd, msg, wp, lp);
    }
   #endif

    //======================================================================
    // clap_plugin_audio_ports
    uint32_t CLAP_ABI audioPortsCount (const clap_plugin_t*, bool) { return 1; }

    bool CLAP_ABI audioPortsGet (const clap_plugin_t*, uint32_t index, bool isInput, clap_audio_port_info_t* info)
    {
        if (index != 0)
            return false;

        std::memset (info, 0, sizeof (*info));
        info->id = 0;
       #if defined(_MSC_VER)
        strcpy_s (info->name, isInput ? "In" : "Out");
       #else
        std::strncpy (info->name, isInput ? "In" : "Out", sizeof (info->name) - 1);
       #endif
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->port_type = CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }

    const clap_plugin_audio_ports_t audioPortsExtension = { &audioPortsCount, &audioPortsGet };

    //======================================================================
    // clap_plugin_params
    uint32_t CLAP_ABI paramsCount (const clap_plugin_t*) { return 1; }

    bool CLAP_ABI paramsGetInfo (const clap_plugin_t*, uint32_t index, clap_param_info_t* info)
    {
        if (index != 0)
            return false;

        std::memset (info, 0, sizeof (*info));
        info->id = kLevelParamId;
        info->flags = CLAP_PARAM_IS_AUTOMATABLE;
       #if defined(_MSC_VER)
        strcpy_s (info->name, "Level");
       #else
        std::strncpy (info->name, "Level", sizeof (info->name) - 1);
       #endif
        info->min_value = 0.0;
        info->max_value = 1.0;
        info->default_value = 0.5;
        return true;
    }

    bool CLAP_ABI paramsGetValue (const clap_plugin_t* plugin, clap_id id, double* value)
    {
        if (id != kLevelParamId)
            return false;
        *value = static_cast<PluginData*> (plugin->plugin_data)->level;
        return true;
    }

    bool CLAP_ABI paramsValueToText (const clap_plugin_t*, clap_id id, double value, char* buf, uint32_t capacity)
    {
        if (id != kLevelParamId)
            return false;
       #if defined(_MSC_VER)
        _snprintf_s (buf, capacity, _TRUNCATE, "%.2f", value);
       #else
        std::snprintf (buf, capacity, "%.2f", value);
       #endif
        return true;
    }

    bool CLAP_ABI paramsTextToValue (const clap_plugin_t*, clap_id id, const char* text, double* value)
    {
        if (id != kLevelParamId)
            return false;
        *value = std::atof (text);
        return true;
    }

    void applyParamEvents (PluginData* data, const clap_input_events_t* in)
    {
        if (in == nullptr)
            return;

        const auto count = in->size (in);
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto* header = in->get (in, i);
            if (header != nullptr && header->type == CLAP_EVENT_PARAM_VALUE)
            {
                const auto* ev = reinterpret_cast<const clap_event_param_value_t*> (header);
                if (ev->param_id == kLevelParamId)
                    data->level = static_cast<float> (ev->value);
            }
        }
    }

    void CLAP_ABI paramsFlush (const clap_plugin_t* plugin, const clap_input_events_t* in, const clap_output_events_t*)
    {
        applyParamEvents (static_cast<PluginData*> (plugin->plugin_data), in);
    }

    const clap_plugin_params_t paramsExtension = {
        &paramsCount, &paramsGetInfo, &paramsGetValue, &paramsValueToText, &paramsTextToValue, &paramsFlush
    };

    //======================================================================
    // clap_plugin_gui: embedded win32 only, matching ClapPluginEditor's
    // only supported mode (see its DESIGN NOTE).
    bool CLAP_ABI guiIsApiSupported (const clap_plugin_t*, const char* api, bool isFloating)
    {
       #if defined(_WIN32)
        return ! isFloating && api != nullptr && std::strcmp (api, CLAP_WINDOW_API_WIN32) == 0;
       #else
        (void) api; (void) isFloating;
        return false;
       #endif
    }

    bool CLAP_ABI guiGetPreferredApi (const clap_plugin_t*, const char** api, bool* isFloating)
    {
       #if defined(_WIN32)
        *api = CLAP_WINDOW_API_WIN32;
        *isFloating = false;
        return true;
       #else
        (void) api; (void) isFloating;
        return false;
       #endif
    }

    bool CLAP_ABI guiCreate (const clap_plugin_t*, const char* api, bool isFloating)
    {
       #if defined(_WIN32)
        return ! isFloating && api != nullptr && std::strcmp (api, CLAP_WINDOW_API_WIN32) == 0;
       #else
        (void) api; (void) isFloating;
        return false;
       #endif
    }

    void CLAP_ABI guiDestroy (const clap_plugin_t* plugin)
    {
       #if defined(_WIN32)
        auto* data = static_cast<PluginData*> (plugin->plugin_data);
        if (data->guiWindow != nullptr)
        {
            DestroyWindow (data->guiWindow);
            data->guiWindow = nullptr;
        }
       #else
        (void) plugin;
       #endif
    }

    bool CLAP_ABI guiSetScale (const clap_plugin_t*, double) { return false; }
    bool CLAP_ABI guiGetSize (const clap_plugin_t* plugin, uint32_t* w, uint32_t* h)
    {
        const auto* data = static_cast<PluginData*> (plugin->plugin_data);
        *w = data->guiWidth;
        *h = data->guiHeight;
        return true;
    }
    bool CLAP_ABI guiCanResize (const clap_plugin_t*) { return false; }
    bool CLAP_ABI guiGetResizeHints (const clap_plugin_t*, clap_gui_resize_hints_t*) { return false; }
    bool CLAP_ABI guiAdjustSize (const clap_plugin_t*, uint32_t*, uint32_t*) { return true; }
    bool CLAP_ABI guiSetSize (const clap_plugin_t*, uint32_t, uint32_t) { return true; }
    void CLAP_ABI guiSuggestTitle (const clap_plugin_t*, const char*) {}
    bool CLAP_ABI guiSetTransient (const clap_plugin_t*, const clap_window_t*) { return false; }

    bool CLAP_ABI guiSetParent (const clap_plugin_t* plugin, const clap_window_t* window)
    {
       #if defined(_WIN32)
        if (window == nullptr || window->api == nullptr || std::strcmp (window->api, CLAP_WINDOW_API_WIN32) != 0)
            return false;

        auto* data = static_cast<PluginData*> (plugin->plugin_data);

        static bool classRegistered = false;
        if (! classRegistered)
        {
            WNDCLASSW wc {};
            wc.lpfnWndProc = &guiWndProc;
            wc.hInstance = GetModuleHandleW (nullptr);
            wc.lpszClassName = L"LoomClapTestPluginGui";
            // IDC_ARROW expands via MAKEINTRESOURCE, which is ANSI unless
            // UNICODE is defined for this TU (it isn't; every other win32
            // call here uses an explicit W suffix). MAKEINTRESOURCEW
            // sidesteps the mismatch without needing that global define.
            wc.hCursor = LoadCursorW (nullptr, MAKEINTRESOURCEW (32512));
            RegisterClassW (&wc);
            classRegistered = true;
        }

        data->guiWindow = CreateWindowExW (0, L"LoomClapTestPluginGui", L"", WS_CHILD | WS_VISIBLE,
                                           0, 0, 300, 120, static_cast<HWND> (window->win32),
                                           nullptr, GetModuleHandleW (nullptr), nullptr);
        return data->guiWindow != nullptr;
       #else
        (void) plugin; (void) window;
        return false;
       #endif
    }

    bool CLAP_ABI guiShow (const clap_plugin_t* plugin)
    {
       #if defined(_WIN32)
        auto* data = static_cast<PluginData*> (plugin->plugin_data);
        if (data->guiWindow != nullptr)
            ShowWindow (data->guiWindow, SW_SHOW);

        // Stands in for a plugin's own zoom control: once shown, it asks
        // the host for a bigger window (clap_host_gui::request_resize), so
        // ClapHostingTests can check the host follows.
        if (data->host != nullptr && data->guiWidth == 300)
            if (const auto* hostGui = static_cast<const clap_host_gui_t*> (data->host->get_extension (data->host, CLAP_EXT_GUI)))
                if (hostGui->request_resize (data->host, 600, 400))
                {
                    data->guiWidth = 600;
                    data->guiHeight = 400;
                    if (data->guiWindow != nullptr)
                        SetWindowPos (data->guiWindow, nullptr, 0, 0, 600, 400, SWP_NOMOVE | SWP_NOZORDER);
                }
        return true;
       #else
        (void) plugin;
        return false;
       #endif
    }

    bool CLAP_ABI guiHide (const clap_plugin_t* plugin)
    {
       #if defined(_WIN32)
        auto* data = static_cast<PluginData*> (plugin->plugin_data);
        if (data->guiWindow != nullptr)
            ShowWindow (data->guiWindow, SW_HIDE);
        return true;
       #else
        (void) plugin;
        return false;
       #endif
    }

    const clap_plugin_gui_t guiExtension = {
        &guiIsApiSupported, &guiGetPreferredApi, &guiCreate, &guiDestroy, &guiSetScale, &guiGetSize,
        &guiCanResize, &guiGetResizeHints, &guiAdjustSize, &guiSetSize, &guiSetParent, &guiSetTransient,
        &guiSuggestTitle, &guiShow, &guiHide
    };

    //======================================================================
    // clap_plugin_state, M8 (§7): a real (if minimal) implementation, not a
    // stub, so ClapHostingTests.cpp's persistence test proves
    // ClapPluginInstance::getStateInformation/setStateInformation actually
    // round-trip through this extension rather than a shortcut only the test
    // fixture takes. Just the one "level" float; loops against the stream's
    // reported byte count per call rather than assuming one call moves
    // everything, per stream.h's documented contract.
    bool CLAP_ABI stateSave (const clap_plugin_t* plugin, const clap_ostream_t* stream)
    {
        const auto* data = static_cast<PluginData*> (plugin->plugin_data);
        const float values[2] { data->level, data->extra };
        const auto* bytes = reinterpret_cast<const char*> (values);

        uint64_t written = 0;
        while (written < sizeof (values))
        {
            const auto n = stream->write (stream, bytes + written, sizeof (values) - written);
            if (n <= 0)
                return false;
            written += static_cast<uint64_t> (n);
        }
        return true;
    }

    bool CLAP_ABI stateLoad (const clap_plugin_t* plugin, const clap_istream_t* stream)
    {
        float level = 0.0f;
        auto* bytes = reinterpret_cast<char*> (&level);

        uint64_t bytesRead = 0;
        while (bytesRead < sizeof (level))
        {
            const auto n = stream->read (stream, bytes + bytesRead, sizeof (level) - bytesRead);
            if (n <= 0)
                return false;
            bytesRead += static_cast<uint64_t> (n);
        }

        // `extra` is optional, so a 4-byte state from before it existed
        // still loads.
        float extra = 0.0f;
        auto* extraBytes = reinterpret_cast<char*> (&extra);
        uint64_t extraRead = 0;
        while (extraRead < sizeof (extra))
        {
            const auto n = stream->read (stream, extraBytes + extraRead, sizeof (extra) - extraRead);
            if (n <= 0)
                break;
            extraRead += static_cast<uint64_t> (n);
        }

        auto* data = static_cast<PluginData*> (plugin->plugin_data);
        data->level = level;
        data->extra = extraRead == sizeof (extra) ? extra : 0.0f;
        return true;
    }

    const clap_plugin_state_t stateExtension = { &stateSave, &stateLoad };

    //======================================================================
    // clap_plugin_latency (latency-compensation pass): a fixed, nonzero
    // value so ClapHostingTests.cpp/PluginSandboxTests.cpp can prove
    // ClapPluginFormat.cpp/the sandbox IPC path both actually relay a real
    // plugin's reported latency into getLatencySamples(), rather than a
    // hypothetical that works only because nothing ever reports nonzero. Not
    // tied to sampleRate or anything else; clap/ext/latency.h's doc comment
    // says latency may only change during activate(), which this fixture
    // never does.
    uint32_t CLAP_ABI latencyGet (const clap_plugin_t*) { return 256; }

    const clap_plugin_latency_t latencyExtension = { &latencyGet };

    //======================================================================
    // clap_plugin
    bool CLAP_ABI pluginInit (const clap_plugin_t*) { return true; }

    void CLAP_ABI pluginDestroy (const clap_plugin_t* plugin)
    {
        delete static_cast<PluginData*> (plugin->plugin_data);
        delete plugin;
    }

    bool CLAP_ABI pluginActivate (const clap_plugin_t* plugin, double sampleRate, uint32_t, uint32_t)
    {
        static_cast<PluginData*> (plugin->plugin_data)->sampleRate = sampleRate;
        return true;
    }

    void CLAP_ABI pluginDeactivate (const clap_plugin_t*) {}
    bool CLAP_ABI pluginStartProcessing (const clap_plugin_t*) { return true; }
    void CLAP_ABI pluginStopProcessing (const clap_plugin_t*) {}
    void CLAP_ABI pluginReset (const clap_plugin_t*) {}
    void CLAP_ABI pluginOnMainThread (const clap_plugin_t*) {}

    clap_process_status CLAP_ABI pluginProcess (const clap_plugin_t* plugin, const clap_process_t* process)
    {
        auto* data = static_cast<PluginData*> (plugin->plugin_data);

        applyParamEvents (data, process->in_events);

        if (process->audio_inputs_count > 0 && process->audio_outputs_count > 0)
        {
            const auto numFrames = process->frames_count;
            const auto numChannels = process->audio_outputs[0].channel_count;

            for (uint32_t ch = 0; ch < numChannels; ++ch)
            {
                const float* in = process->audio_inputs[0].data32[ch];
                float* out = process->audio_outputs[0].data32[ch];

                for (uint32_t i = 0; i < numFrames; ++i)
                    out[i] = in[i] * data->level;
            }
        }

        return CLAP_PROCESS_CONTINUE;
    }

    const void* CLAP_ABI pluginGetExtension (const clap_plugin_t*, const char* id)
    {
        if (id == nullptr) return nullptr;
        if (std::strcmp (id, CLAP_EXT_AUDIO_PORTS) == 0) return &audioPortsExtension;
        if (std::strcmp (id, CLAP_EXT_PARAMS) == 0) return &paramsExtension;
        if (std::strcmp (id, CLAP_EXT_GUI) == 0) return &guiExtension;
        if (std::strcmp (id, CLAP_EXT_STATE) == 0) return &stateExtension;
        if (std::strcmp (id, CLAP_EXT_LATENCY) == 0) return &latencyExtension;
        return nullptr;
    }

    //======================================================================
    // clap_plugin_factory
    uint32_t CLAP_ABI factoryGetPluginCount (const clap_plugin_factory_t*) { return 1; }

    const clap_plugin_descriptor_t* CLAP_ABI factoryGetPluginDescriptor (const clap_plugin_factory_t*, uint32_t index)
    {
        return index == 0 ? &pluginDescriptor : nullptr;
    }

    const clap_plugin_t* CLAP_ABI factoryCreatePlugin (const clap_plugin_factory_t*, const clap_host_t* host,
                                                        const char* pluginId)
    {
        if (pluginId == nullptr || std::strcmp (pluginId, pluginDescriptor.id) != 0)
            return nullptr;

        auto* data = new PluginData();
        data->host = host;

        auto* plugin = new clap_plugin_t();
        plugin->desc = &pluginDescriptor;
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

    //======================================================================
    // clap_plugin_entry
    int entryInitCount = 0;

    bool CLAP_ABI entryInit (const char*) { ++entryInitCount; return true; }
    void CLAP_ABI entryDeinit() { --entryInitCount; }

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
