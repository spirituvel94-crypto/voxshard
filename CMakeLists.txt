cmake_minimum_required(VERSION 3.22)
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "")
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")
project(VoxShard VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 17)
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4)
FetchContent_MakeAvailable(JUCE)
juce_add_plugin(VoxShard
  COMPANY_NAME "VoxShard" PLUGIN_MANUFACTURER_CODE Vxsh PLUGIN_CODE Vxs1
  FORMATS VST3 AU Standalone PRODUCT_NAME "VoxShard"
  IS_SYNTH TRUE NEEDS_MIDI_INPUT TRUE)
target_sources(VoxShard PRIVATE Source/Plugin.cpp)
target_compile_definitions(VoxShard PUBLIC JUCE_USE_MP3AUDIOFORMAT=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(VoxShard PRIVATE juce::juce_audio_utils juce::juce_dsp PUBLIC juce::juce_recommended_config_flags)
