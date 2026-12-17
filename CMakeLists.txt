cmake_minimum_required(VERSION 3.22)

project(LiveRig VERSION 0.9.73 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Build the C++ runtime into the program, so Airloom.exe runs on any Windows PC
# without installing Microsoft's Visual C++ Redistributable first.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Location of the JUCE framework (a git clone of https://github.com/juce-framework/JUCE).
set(JUCE_DIR "C:/JUCE" CACHE PATH "Path to the JUCE framework")
add_subdirectory(${JUCE_DIR} ${CMAKE_BINARY_DIR}/JUCE)

juce_add_gui_app(LiveRig
    PRODUCT_NAME "Airloom"
    COMPANY_NAME "Airloom"
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/Resources/AppIcon.png"
    VERSION ${PROJECT_VERSION})

# The icon again, for the logo in the app's header.
file(GLOB AIRLOOM_ICONS CONFIGURE_DEPENDS Resources/Icons/*.svg)
juce_add_binary_data(AirloomData SOURCES Resources/AppIcon.png README.md ${AIRLOOM_ICONS})   # the manual (Help) and button icons (Icons.h) are built in

juce_generate_juce_header(LiveRig)

target_sources(LiveRig PRIVATE
    Source/Main.cpp
    Source/MainComponent.cpp
    Source/FreeInstruments.cpp
    Source/LoopPlayer.cpp
    Source/LoopChannel.cpp
    Source/LiveSet.cpp
    Source/Effects.cpp
    Source/InputChannel.cpp
    Source/Looper.cpp
    Source/InstrumentChannel.cpp
    Source/MidiMap.cpp
    Source/LinkSync.cpp
    Source/TimeStretch.cpp)

# Ableton Link (tempo and bar phase over the network): Ableton's library, a fixed release fetched
# from GitHub (GPLv2+, used here under the GPLv3, which the AGPLv3 can combine with). Only its
# headers are used; LinkSync.cpp is the one file that includes them.
include(FetchContent)
FetchContent_Declare(link
    GIT_REPOSITORY https://github.com/Ableton/link.git
    GIT_TAG Link-4.1.1
    GIT_SHALLOW TRUE
    GIT_SUBMODULES modules/asio-standalone
    SOURCE_SUBDIR do-not-build)   # not its own project: just the sources
FetchContent_MakeAvailable(link)
include(${link_SOURCE_DIR}/AbletonLinkConfig.cmake)

# Signalsmith Stretch (MIT): stretches loops to a new tempo without changing their pitch. A fixed
# release, header-only; TimeStretch.cpp is the one file that includes it.
FetchContent_Declare(signalsmith-stretch
    GIT_REPOSITORY https://github.com/Signalsmith-Audio/signalsmith-stretch.git
    GIT_TAG 1.4.0
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(signalsmith-stretch)

target_compile_definitions(LiveRig PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_PLUGINHOST_VST3=1
    JUCE_ASIO=1               # interfaces' ASIO drivers, for low latency (JUCE bundles the SDK, GPLv3)
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:LiveRig,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:LiveRig,JUCE_VERSION>")

# Release builds keep debug symbols (Airloom.pdb, beside the program) so a crash dump from
# CrashLog can be read. The .pdb stays with the build; it isn't packaged.
if(MSVC)
    target_compile_options(LiveRig PRIVATE $<$<CONFIG:Release>:/Zi>)
    # The self-test is one long function with a big stack frame: room for it (address space only).
    target_link_options(LiveRig PRIVATE /STACK:4194304 $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF>)
endif()

target_link_libraries(LiveRig
    PRIVATE
        AirloomData
        Ableton::Link
        signalsmith-stretch
        juce::juce_audio_utils
        juce::juce_audio_formats
        juce::juce_audio_devices
        juce::juce_dsp
        juce::juce_cryptography
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)
