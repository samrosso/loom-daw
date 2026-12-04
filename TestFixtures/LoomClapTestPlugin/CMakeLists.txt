# A tiny, real CLAP plugin built purely to exercise CLAP hosting in tests -
# see PluginProcessor.cpp's class comment. Not a product; never packaged or
# installed anywhere. No JUCE dependency at all (deliberate - see the
# DESIGN NOTE in PluginProcessor.cpp), so this is a plain shared library
# rather than going through juce_add_plugin() the way TestFixtures/
# LoomTestPlugin (VST3) does.

add_library (LoomClapTestPlugin SHARED PluginProcessor.cpp)

target_include_directories (LoomClapTestPlugin PRIVATE
    ${CMAKE_SOURCE_DIR}/ThirdParty/clap/include)

target_compile_features (LoomClapTestPlugin PRIVATE cxx_std_17)

set_target_properties (LoomClapTestPlugin PROPERTIES
    PREFIX ""
    SUFFIX ".clap"
    OUTPUT_NAME "LoomClapTestPlugin")

if (WIN32)
    target_link_libraries (LoomClapTestPlugin PRIVATE user32 gdi32)
endif()
