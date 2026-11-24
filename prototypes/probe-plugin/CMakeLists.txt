cmake_minimum_required(VERSION 3.22)
project(SP_PROBE VERSION 0.0.1)
set(CMAKE_OSX_ARCHITECTURES arm64)
set(CMAKE_OSX_DEPLOYMENT_TARGET 11.0)
# Patched copy of JUCE (adds a hook in the VST3 wrapper's setChannelContextInfos); see patch-juce.sh
add_subdirectory(${JUCE_PATCHED_DIR} juce)
# CLAP via clap-juce-extensions (cloned and patched by patch-juce.sh)
add_subdirectory(clap-juce-extensions EXCLUDE_FROM_ALL)

foreach(ROLE Master Track)
  if(ROLE STREQUAL "Master")
    set(CODE Spm0)
    set(IS_MASTER 1)
  else()
    set(CODE Spt0)
    set(IS_MASTER 0)
  endif()
  juce_add_plugin(SPProbe${ROLE}
    COMPANY_NAME "Sonic Portal"
    BUNDLE_ID "dev.sonicportal.probe.${ROLE}"
    PLUGIN_MANUFACTURER_CODE SPrt
    PLUGIN_CODE ${CODE}
    FORMATS AU VST3
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    AU_MAIN_TYPE kAudioUnitType_Effect
    VST3_CATEGORIES Fx Analyzer
    PRODUCT_NAME "SP Probe ${ROLE}")
  target_sources(SPProbe${ROLE} PRIVATE src/Probe.cpp)
  target_include_directories(SPProbe${ROLE} PRIVATE ${JUCE_PATCHED_DIR}/modules/juce_audio_processors_headless/format_types/VST3_SDK)
  target_compile_definitions(SPProbe${ROLE} PUBLIC
    SP_IS_MASTER=${IS_MASTER}
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0)
  target_link_libraries(SPProbe${ROLE} PRIVATE
    juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
  clap_juce_extensions_plugin(TARGET SPProbe${ROLE}
    CLAP_ID "dev.sonicportal.probe.${ROLE}"
    CLAP_FEATURES audio-effect analyzer)
endforeach()
