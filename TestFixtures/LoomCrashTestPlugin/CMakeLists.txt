# VST3 fixture that crashes on construction. Never packaged.

juce_add_plugin (LoomCrashTestPlugin
    COMPANY_NAME "Loom"
    PLUGIN_MANUFACTURER_CODE Loom
    PLUGIN_CODE Lct1
    FORMATS VST3
    PRODUCT_NAME "LoomCrashTestPlugin"
    NEEDS_WEB_BROWSER FALSE
    NEEDS_CURL FALSE)

target_sources (LoomCrashTestPlugin PRIVATE
    PluginProcessor.h
    PluginProcessor.cpp)

target_compile_definitions (LoomCrashTestPlugin PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries (LoomCrashTestPlugin PRIVATE
    juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)
