# A tiny, real CLAP instrument built purely to exercise CLAP note ports and
# instrument bus layouts in tests - see PluginProcessor.cpp. Not a product;
# never packaged. Same plain add_library(SHARED) shape as
# TestFixtures/LoomClapTestPlugin.

add_library (LoomClapSynthTestPlugin SHARED PluginProcessor.cpp)

target_include_directories (LoomClapSynthTestPlugin PRIVATE
    ${CMAKE_SOURCE_DIR}/ThirdParty/clap/include)

target_compile_features (LoomClapSynthTestPlugin PRIVATE cxx_std_17)

set_target_properties (LoomClapSynthTestPlugin PROPERTIES
    PREFIX ""
    SUFFIX ".clap"
    OUTPUT_NAME "LoomClapSynthTestPlugin")
