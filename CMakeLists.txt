# The Sonic Portal build: cmake -S . -B build, then ctest --test-dir build. SP_PLUGINS (juce/CMakeLists.txt,
# on by default only on macOS) adds the JUCE plugins and the bench. With -DSP_PLUGINS=OFF the build never
# fetches JUCE. ci/local.sh shows the configure and test commands of each CI job.
cmake_minimum_required(VERSION 3.25)
project(sonic-portal LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Warnings for every target this repo owns. Third-party targets keep their own flags.
set(SP_WARNINGS
	"$<$<CXX_COMPILER_ID:MSVC>:/W4;/WX>"
	"$<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra;-Werror>")

enable_testing()
include(cmake/deps.cmake)
find_program(SP_BASH bash REQUIRED)

add_test(NAME boundaries.no_juce COMMAND ${SP_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/ci/check-boundaries.sh)
set_tests_properties(boundaries.no_juce PROPERTIES LABELS static)
include(schemas/tests.cmake)

# A module joins the build when its CMakeLists.txt exists, so a PR that adds one never edits this file.
foreach(module IN ITEMS core net juce bridge bench)
	file(GLOB module_list CONFIGURE_DEPENDS ${module}/CMakeLists.txt)
	if(module_list)
		add_subdirectory(${module})
	endif()
endforeach()
file(GLOB tool_lists CONFIGURE_DEPENDS tools/*/CMakeLists.txt)
foreach(tool_list IN LISTS tool_lists)
	cmake_path(GET tool_list PARENT_PATH tool_dir)
	add_subdirectory(${tool_dir})
endforeach()
