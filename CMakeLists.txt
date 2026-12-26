cmake_minimum_required(VERSION 3.22)

project(klaudiuszoweVST VERSION 1.0.3)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Version of the whole pack: every plugin, the release tag (v1.0.3) and the installers use it.
set(KLAUD_VERSION ${PROJECT_VERSION})

# Vendor name shown in DAWs and in each plugin header.
set(KLAUD_COMPANY_NAME "Maki Plugins")

# Formats every plugin is built in. JUCE skips the ones the current OS can't build
# (AU is macOS only), so Windows and Linux get VST3, macOS gets VST3 + AU for Logic.
set(KLAUD_PLUGIN_FORMATS VST3 AU)

# On Windows, finished plugins are copied here after every build.
# macOS and Linux use the system plugin folders (~/Library/Audio/Plug-Ins, ~/.vst3).
set(KLAUD_PLUGIN_OUTPUT_DIR "C:/gen plugins" CACHE PATH "Where built plugins are copied on Windows")

if(WIN32)
    set(KLAUD_PLUGIN_COPY_ARGS VST3_COPY_DIR "${KLAUD_PLUGIN_OUTPUT_DIR}")
else()
    set(KLAUD_PLUGIN_COPY_ARGS)
endif()

include(FetchContent)
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG        9.0.2
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(JUCE)

# Look and feel shared by all plugins.
add_library(klaud_shared INTERFACE)
target_include_directories(klaud_shared INTERFACE shared)

option(KLAUD_BUILD_TESTS "Build the offline plugin test programs" ON)

if(KLAUD_BUILD_TESTS)
    enable_testing()
endif()

# Prototyping: -DKLAUD_ONLY=HitStack builds one plugin and skips the rest of the pack; -DKLAUD_LTO=OFF links faster.
set(KLAUD_ONLY "" CACHE STRING "Build only this folder of plugins/")
option(KLAUD_LTO "Link-time optimisation (HitStack; the other plugins always use it)" ON)

if(KLAUD_ONLY)
    add_subdirectory(plugins/${KLAUD_ONLY})
else()
    add_subdirectory(plugins/StereoScale)
    add_subdirectory(plugins/MSC)
    add_subdirectory(plugins/DynMap)
    add_subdirectory(plugins/WaveRef)
    add_subdirectory(plugins/FloorMatch)
    add_subdirectory(plugins/HitStack)

    # Standalone apps
    add_subdirectory(apps/LavAlign)
endif()
