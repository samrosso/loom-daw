# CLAP hosting fixture. Never packaged.
# No JUCE, so a plain shared library.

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
