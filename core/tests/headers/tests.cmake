# One headers.<name> test per core/include/sp/<name>.h. Each test compiles a generated file that includes
# only that header, with the repo warnings as errors. The compile runs at test time, so ctest reports each
# header on its own, and a header added later gets its test with no edit here. A failure means the
# header does not compile on its own or trips a warning. Added with P01, issue #10.
file(GLOB headers CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/include/sp/*.h)
foreach(header IN LISTS headers)
	cmake_path(GET header STEM name)
	set(source ${CMAKE_CURRENT_BINARY_DIR}/headers/${name}.cpp)
	file(CONFIGURE OUTPUT ${source} CONTENT "#include \"sp/${name}.h\"\n")
	add_library(headers-${name} OBJECT EXCLUDE_FROM_ALL ${source})
	target_link_libraries(headers-${name} PRIVATE sp-core)
	target_compile_options(headers-${name} PRIVATE ${SP_WARNINGS})
	add_test(NAME headers.${name}
		COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target headers-${name} --config $<CONFIG>)
	# Two builds in one tree at once corrupt it, so these tests never run in parallel with each other.
	set_tests_properties(headers.${name} PROPERTIES RESOURCE_LOCK build-tree LABELS static)
endforeach()
