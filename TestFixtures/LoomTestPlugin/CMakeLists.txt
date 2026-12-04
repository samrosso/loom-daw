# VST3 fixture for plugin hosting tests. Never packaged.
# See the DESIGN NOTE in PluginProcessor.h.

juce_add_plugin (LoomTestPlugin
    COMPANY_NAME "Loom"
    PLUGIN_MANUFACTURER_CODE Loom
    PLUGIN_CODE Lte1
    FORMATS VST3
    PRODUCT_NAME "LoomTestPlugin"
    NEEDS_WEB_BROWSER FALSE
    NEEDS_CURL FALSE)

target_sources (LoomTestPlugin PRIVATE
    PluginProcessor.h
    PluginProcessor.cpp
    PluginEditor.h
    PluginEditor.cpp)

target_compile_definitions (LoomTestPlugin PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    # No VST2 build. Silences the wrapper's #error.
    JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries (LoomTestPlugin PRIVATE
    juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)
