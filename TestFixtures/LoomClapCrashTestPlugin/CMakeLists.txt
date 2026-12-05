# CLAP fixture that crashes on instantiation. Never packaged.

add_library (LoomClapCrashTestPlugin SHARED PluginProcessor.cpp)

target_include_directories (LoomClapCrashTestPlugin PRIVATE
    ${CMAKE_SOURCE_DIR}/ThirdParty/clap/include)

target_compile_features (LoomClapCrashTestPlugin PRIVATE cxx_std_17)

set_target_properties (LoomClapCrashTestPlugin PROPERTIES
    PREFIX ""
    SUFFIX ".clap"
    OUTPUT_NAME "LoomClapCrashTestPlugin")
