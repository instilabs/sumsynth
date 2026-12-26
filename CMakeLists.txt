# SPDX-License-Identifier: AGPL-3.0-only
cmake_minimum_required(VERSION 3.22)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(Sumsynth VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(SUMSYNTH_BUILD_PLUGIN "Build JUCE plugin and standalone targets" ON)

include(CTest)
if(BUILD_TESTING)
    add_executable(SumsynthTests Tests.cpp)
    if(MSVC)
        target_compile_options(SumsynthTests PRIVATE /W4 /WX /utf-8)
    else()
        target_compile_options(SumsynthTests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME additive-dsp COMMAND SumsynthTests)
endif()

if(NOT SUMSYNTH_BUILD_PLUGIN)
    return()
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vendor/JUCE/CMakeLists.txt")
    add_subdirectory(vendor/JUCE)
else()
    include(FetchContent)
    # JUCE 8.0.13. The full commit pins source, not a movable tag.
    set(JUCE_SOURCE_COMMIT 7c9d3783b127263d72bb65fe0a7e2dc8a02a7ac2)
    FetchContent_Declare(JUCE
        URL https://codeload.github.com/juce-framework/JUCE/tar.gz/${JUCE_SOURCE_COMMIT}
        URL_HASH SHA256=488c4f6e2c121316d60801842dba87c44e5dbad4e661cb49bf806b49a38b6a5e)
    FetchContent_MakeAvailable(JUCE)
endif()

set(sumsynth_formats VST3 Standalone)
if(APPLE)
    list(APPEND sumsynth_formats AU)
endif()

juce_add_plugin(Sumsynth
    PRODUCT_NAME "Sumsynth"
    COMPANY_NAME "Instilabs"
    BUNDLE_ID io.instilabs.sumsynth
    PLUGIN_MANUFACTURER_CODE InLb
    PLUGIN_CODE SmSy
    FORMATS ${sumsynth_formats}
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    AU_MAIN_TYPE kAudioUnitType_MusicDevice
    VST3_CATEGORIES Instrument Synth
    COPY_PLUGIN_AFTER_BUILD FALSE)

target_sources(Sumsynth PRIVATE Plugin.cpp)
target_compile_definitions(Sumsynth PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(Sumsynth PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags)
if(MSVC)
    target_compile_options(Sumsynth PRIVATE /utf-8)
endif()
