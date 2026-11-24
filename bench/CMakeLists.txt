# rt_bench_<plugin> times each plugin's processBlock with no host (rt_bench.cpp). The rt_bench target
# builds them all, which is what bench/ab.sh builds on each side.
#
# A build with -fsanitize=realtime in CMAKE_CXX_FLAGS (the rtsan-macos CI job) is an RTSan build. There
# SP_NONBLOCKING turns on, and any allocation, lock or blocking call inside processBlock aborts rt_bench.
set(sp_bench_plugins SPTrack SPMaster)
if(NOT TARGET SPTrack)
	return()
endif()

include(CheckCXXSourceCompiles)
check_cxx_source_compiles("
#if !defined(__has_feature) || !__has_feature(realtime_sanitizer)
#error not an RTSan build
#endif
int main() {}" SP_RTSAN)

add_custom_target(rt_bench)
foreach(plugin IN LISTS sp_bench_plugins)
	set(target rt_bench_${plugin})
	add_executable(${target} rt_bench.cpp alloc_counter.cpp)
	target_compile_options(${target} PRIVATE ${SP_WARNINGS})
	# The same way JUCE links a format wrapper to the shared code: its include directories, privately,
	# because linking the JUCE modules again would compile them twice.
	target_include_directories(${target} SYSTEM PRIVATE $<TARGET_PROPERTY:${plugin},INCLUDE_DIRECTORIES>)
	target_link_libraries(${target} PRIVATE ${plugin})
	add_dependencies(rt_bench ${target})

	# 0 allocations, and in the RTSan build no RTSan report, for the real processor.
	add_test(NAME bench.${plugin} COMMAND ${target} --blocks 2000)
	set_tests_properties(bench.${plugin} PROPERTIES LABELS bench)
endforeach()

# The test processor allocates on every block. rt_bench must count it, and RTSan must abort on it.
if(SP_RTSAN)
	add_test(NAME bench.rtsan_catches_alloc COMMAND rt_bench_SPTrack --processor alloc --blocks 100)
	# RTSan still stops at the first report, but exits instead of raising SIGABRT, which ctest would
	# count as a failure whatever the output says.
	set_tests_properties(bench.rtsan_catches_alloc PROPERTIES LABELS bench
		ENVIRONMENT RTSAN_OPTIONS=abort_on_error=0
		PASS_REGULAR_EXPRESSION "RealtimeSanitizer: unsafe-library-call")
else()
	add_test(NAME bench.catches_alloc COMMAND rt_bench_SPTrack --processor alloc --blocks 100)
	set_tests_properties(bench.catches_alloc PROPERTIES LABELS bench PASS_REGULAR_EXPRESSION "\"allocs\":[1-9]")
endif()
