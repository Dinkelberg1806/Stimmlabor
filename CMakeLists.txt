cmake_minimum_required(VERSION 3.22)
project(Stimmlabor VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 17)
include(FetchContent)
FetchContent_Declare(juce GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4)
FetchContent_MakeAvailable(juce)
juce_add_plugin(Stimmlabor
    PLUGIN_MANUFACTURER_CODE Stml
    PLUGIN_CODE Stm1
    FORMATS VST3
    PRODUCT_NAME "Stimmlabor")
target_sources(Stimmlabor PRIVATE Plugin.cpp)
target_compile_definitions(Stimmlabor PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
juce_generate_juce_header(Stimmlabor)
target_link_libraries(Stimmlabor PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags)
