# A tiny, real CLAP plugin that crashes on instantiation - a fixture for
# M6's out-of-process scanning safety net, extended to CLAP by M7. See the
# comment in PluginProcessor.cpp. Not a product; never packaged or installed
# anywhere.

add_library (LoomClapCrashTestPlugin SHARED PluginProcessor.cpp)

target_include_directories (LoomClapCrashTestPlugin PRIVATE
    ${CMAKE_SOURCE_DIR}/ThirdParty/clap/include)

target_compile_features (LoomClapCrashTestPlugin PRIVATE cxx_std_17)

set_target_properties (LoomClapCrashTestPlugin PROPERTIES
    PREFIX ""
    SUFFIX ".clap"
    OUTPUT_NAME "LoomClapCrashTestPlugin")
