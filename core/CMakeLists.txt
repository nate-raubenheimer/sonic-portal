# sp-core, the JUCE-free library. A new module is a new directory under src/, tests/, bench/ or
# tools/, and needs no edit here.

# src/<module>/*.cpp. Until a module has sources, sp-core is headers only.
file(GLOB sp_core_sources CONFIGURE_DEPENDS src/*/*.cpp)
if(sp_core_sources)
	add_library(sp-core STATIC ${sp_core_sources})
	target_compile_options(sp-core PRIVATE ${SP_WARNINGS})
	set(usage PUBLIC)
else()
	add_library(sp-core INTERFACE)
	set(usage INTERFACE)
endif()
target_include_directories(sp-core ${usage} include)
target_link_libraries(sp-core ${usage} nlohmann_json::nlohmann_json)

# tests/<module>/*_test.cpp builds one Catch2 executable, registered as the ctest test <module>.
# tests/<module>/tests.cmake is included when present.
file(GLOB test_dirs LIST_DIRECTORIES true CONFIGURE_DEPENDS tests/*)
foreach(dir IN LISTS test_dirs)
	cmake_path(GET dir FILENAME module)
	file(GLOB test_sources CONFIGURE_DEPENDS ${dir}/*_test.cpp)
	if(test_sources)
		add_executable(test-${module} ${test_sources})
		target_link_libraries(test-${module} PRIVATE sp-core Catch2::Catch2WithMain)
		target_compile_options(test-${module} PRIVATE ${SP_WARNINGS})
		add_test(NAME ${module} COMMAND test-${module})
	endif()
	if(EXISTS ${dir}/tests.cmake)
		include(${dir}/tests.cmake)
	endif()
endforeach()

# bench/<module>/*.cpp builds bench-<module>. tools/<tool>/*.cpp builds <tool>.
foreach(kind IN ITEMS bench tools)
	file(GLOB dirs LIST_DIRECTORIES true CONFIGURE_DEPENDS ${kind}/*)
	foreach(dir IN LISTS dirs)
		cmake_path(GET dir FILENAME name)
		if(kind STREQUAL "bench")
			set(name bench-${name})
		endif()
		file(GLOB sources CONFIGURE_DEPENDS ${dir}/*.cpp)
		if(sources)
			add_executable(${name} ${sources})
			target_link_libraries(${name} PRIVATE sp-core)
			target_compile_options(${name} PRIVATE ${SP_WARNINGS})
		endif()
	endforeach()
endforeach()
