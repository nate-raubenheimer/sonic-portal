# SP Track and SP Master, each as VST3, AU and CLAP. Sources are globbed, so a PR that adds a file
# under common/, track/ or master/ never edits this file.
option(SP_PLUGINS "Build the JUCE plugins. The first configure fetches JUCE." ${APPLE})
option(SP_INSTALL_PLUGINS "Copy the bundles into the user plug-in folders after each build" ON)
if(NOT SP_PLUGINS)
	return()
endif()

# JUCE needs C, and the root project enables only C++.
enable_language(C)
include(${PROJECT_SOURCE_DIR}/cmake/juce.cmake)

# Plugin identity. Hosts find a saved instance by these values, so they are permanent once a project
# saves one. The VST3 component ID is derived from the manufacturer and plugin codes.
set(SP_COMPANY "Sonic Portal")
set(SP_MANUFACTURER_CODE Sonp)
set(SP_PLUGIN_VERSION 0.1.0)

file(GLOB_RECURSE sp_common_sources CONFIGURE_DEPENDS common/*.cpp)

# sp_add_plugin(<target> <source dir> NAME <name> CODE <4 chars> ID <reverse DNS>
#               VST3_CATEGORIES <...> CLAP_FEATURES <...>)
function(sp_add_plugin target dir)
	cmake_parse_arguments(PARSE_ARGV 2 arg "" "NAME;CODE;ID" "VST3_CATEGORIES;CLAP_FEATURES")
	juce_add_plugin(${target}
		COMPANY_NAME "${SP_COMPANY}"
		PRODUCT_NAME "${arg_NAME}"
		VERSION ${SP_PLUGIN_VERSION}
		BUNDLE_ID ${arg_ID}
		PLUGIN_MANUFACTURER_CODE ${SP_MANUFACTURER_CODE}
		PLUGIN_CODE ${arg_CODE}
		FORMATS VST3 AU
		IS_SYNTH FALSE
		NEEDS_MIDI_INPUT FALSE
		NEEDS_MIDI_OUTPUT FALSE
		AU_MAIN_TYPE kAudioUnitType_Effect
		VST3_CATEGORIES ${arg_VST3_CATEGORIES}
		COPY_PLUGIN_AFTER_BUILD ${SP_INSTALL_PLUGINS})
	clap_juce_extensions_plugin(TARGET ${target}
		CLAP_ID ${arg_ID}
		CLAP_FEATURES ${arg_CLAP_FEATURES})

	file(GLOB_RECURSE sources CONFIGURE_DEPENDS ${dir}/*.cpp)
	target_sources(${target} PRIVATE ${sources} ${sp_common_sources})
	# Our files build with -Werror. JUCE's module sources, compiled into the same target, do not.
	set_source_files_properties(${sources} ${sp_common_sources} PROPERTIES COMPILE_OPTIONS "${SP_WARNINGS}")
	target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
	target_compile_definitions(${target} PUBLIC
		JUCE_WEB_BROWSER=0
		JUCE_USE_CURL=0
		JUCE_VST3_CAN_REPLACE_VST2=0
		JUCE_DISPLAY_SPLASH_SCREEN=0)
	target_link_libraries(${target}
		PRIVATE juce::juce_audio_processors sp-core $<TARGET_NAME_IF_EXISTS:sp-net>
		PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

	# tests/<dir>/*_test.cpp builds one Catch2 executable, test-juce-<dir> (sp-core owns test-<module>),
	# registered as the ctest test juce.<dir>. It links the plugin's shared code the way bench/ links rt_bench.
	file(GLOB tests CONFIGURE_DEPENDS tests/${dir}/*_test.cpp)
	if(tests)
		add_executable(test-juce-${dir} ${tests})
		# Tests compare floats exactly on purpose, which JUCE's recommended warnings reject. Source
		# options land after the ones the plugin target passes on.
		set_source_files_properties(${tests} PROPERTIES COMPILE_OPTIONS "${SP_WARNINGS};$<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wno-float-equal>")
		target_include_directories(test-juce-${dir} SYSTEM PRIVATE $<TARGET_PROPERTY:${target},INCLUDE_DIRECTORIES>)
		target_link_libraries(test-juce-${dir} PRIVATE ${target} Catch2::Catch2WithMain)
		add_test(NAME juce.${dir} COMMAND test-juce-${dir})
	endif()
endfunction()

sp_add_plugin(SPTrack track
	NAME "SP Track"
	CODE Trck
	ID io.github.nate-raubenheimer.sonic-portal.track
	VST3_CATEGORIES Fx Tools
	CLAP_FEATURES audio-effect mixing)

# Never set AU_SANDBOX_SAFE on the master AU. A sandboxed AU cannot listen on a port, and the master
# will host the hub's listener (spike #1, docs/spikes/01-ipc.md).
sp_add_plugin(SPMaster master
	NAME "SP Master"
	CODE Mstr
	ID io.github.nate-raubenheimer.sonic-portal.master
	VST3_CATEGORIES Fx Analyzer
	CLAP_FEATURES audio-effect analyzer)
