juce_add_plugin(HitStack
    COMPANY_NAME             "${KLAUD_COMPANY_NAME}"
    PLUGIN_MANUFACTURER_CODE Klau
    PLUGIN_CODE              HtSk
    FORMATS                  ${KLAUD_PLUGIN_FORMATS}
    PRODUCT_NAME             "HitStack"
    DESCRIPTION              "Layered one-shot sampler that renders its patch in the background"
    VERSION                  ${KLAUD_VERSION}
    BUNDLE_ID                com.makiplugins.hitstack
    IS_SYNTH                 TRUE
    NEEDS_MIDI_INPUT         TRUE
    NEEDS_MIDI_OUTPUT        FALSE
    VST3_CATEGORIES          Instrument Sampler
    AU_MAIN_TYPE             kAudioUnitType_MusicDevice
    COPY_PLUGIN_AFTER_BUILD  TRUE
    ${KLAUD_PLUGIN_COPY_ARGS})

# Inter (SIL Open Font License, Fonts/OFL.txt).
juce_add_binary_data(HitStackFonts
    HEADER_NAME HitStackFonts.h
    NAMESPACE HitStackFonts
    SOURCES Fonts/Inter-Medium.otf Fonts/Inter-SemiBold.otf)
set_target_properties(HitStackFonts PROPERTIES POSITION_INDEPENDENT_CODE TRUE)

target_sources(HitStack PRIVATE
    Source/Patch.cpp
    Source/Chaos.cpp
    Source/Stretch.cpp
    Source/Waves.cpp
    Source/DragOut.cpp
    Source/ChaosPanel.cpp
    Source/LoopPanel.cpp
    Source/Renderer.cpp
    Source/Preview.cpp
    Source/Engine.cpp
    Source/PluginProcessor.cpp
    Source/Components.cpp
    Source/WaveEditor.cpp
    Source/Blocks.cpp
    Source/EffectMenu.cpp
    Source/PluginEditor.cpp)

target_compile_definitions(HitStack PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_USE_OGGVORBIS=1
    JUCE_USE_MP3AUDIOFORMAT=1)

target_link_libraries(HitStack
    PRIVATE
        klaud_shared
        HitStackFonts
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        $<$<BOOL:${KLAUD_LTO}>:juce::juce_recommended_lto_flags>
        juce::juce_recommended_warning_flags)

# Offline tests: the engine, plus a rendered screenshot of the editor.
if(KLAUD_BUILD_TESTS)
    add_executable(HitStack_Tests Tests/HitStackTests.cpp)
    target_include_directories(HitStack_Tests PRIVATE $<TARGET_PROPERTY:HitStack,INCLUDE_DIRECTORIES>)
    target_compile_definitions(HitStack_Tests PRIVATE $<TARGET_PROPERTY:HitStack,COMPILE_DEFINITIONS>)
    target_link_libraries(HitStack_Tests PRIVATE
        HitStack
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

    # `ctest` runs the engine checks only; run HitStack_Tests without --no-gui locally for screenshots.
    add_test(NAME HitStack_Tests COMMAND HitStack_Tests --no-gui)
endif()
