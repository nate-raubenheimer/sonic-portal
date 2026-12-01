# rt.tsan builds the rt stress tests with ThreadSanitizer and runs them as their own ctest test, so
# every CI job that runs ctest also runs the race check. ThreadSanitizer finds a race from the
# happens-before order of one overlap, not from many, so 10^6 operations keep the run short. MSVC has
# no ThreadSanitizer. Plan P05, issue #15.
if(NOT MSVC)
	file(GLOB rt_tsan_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/*_test.cpp)
	list(FILTER rt_tsan_sources EXCLUDE REGEX "no_alloc_test\\.cpp$")
	add_executable(test-rt-tsan ${rt_tsan_sources})
	target_compile_definitions(test-rt-tsan PRIVATE SP_RT_STRESS_OPS=1000000)
	target_link_libraries(test-rt-tsan PRIVATE sp-core Catch2::Catch2WithMain)
	target_compile_options(test-rt-tsan PRIVATE ${SP_WARNINGS} -fsanitize=thread -g)
	target_link_options(test-rt-tsan PRIVATE -fsanitize=thread)
	# ThreadSanitizer before LLVM 18, GCC 13's included, aborts with "unexpected memory mapping" when the
	# kernel randomises mmap with more than 28 bits, as Ubuntu 24.04 kernels do. setarch -R turns ASLR
	# off for the test process.
	find_program(SP_SETARCH setarch)
	if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND SP_SETARCH)
		set(rt_tsan_launch ${SP_SETARCH} ${CMAKE_HOST_SYSTEM_PROCESSOR} -R)
	endif()
	add_test(NAME rt.tsan COMMAND ${rt_tsan_launch} $<TARGET_FILE:test-rt-tsan>)
	# halt_on_error hangs the report on macOS. The default exit code, 66 after any report, fails the test.
	set_tests_properties(rt.tsan PROPERTIES TIMEOUT 300)
endif()
