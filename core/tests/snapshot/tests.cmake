# snapshot.golden runs the hidden [golden] case of test-snapshot: the spike #5 masking cases on the oracle's own
# signals, which snapshot.masking_cases writes to <build>/golden/masking. It reuses the golden venv and the
# variables of core/tests/golden/tests.cmake, which core/CMakeLists.txt includes before this file.
target_compile_definitions(test-snapshot PRIVATE SP_GOLDEN_DIR="${CMAKE_BINARY_DIR}/golden")
if(Python3_Interpreter_FOUND AND SP_FFMPEG)
	add_test(NAME snapshot.masking_cases
		COMMAND ${venv_python} ${CMAKE_CURRENT_LIST_DIR}/export_masking.py ${oracle} ${CMAKE_BINARY_DIR}/golden/masking)
	set_tests_properties(snapshot.masking_cases PROPERTIES FIXTURES_REQUIRED golden-venv FIXTURES_SETUP masking-cases
		LABELS golden TIMEOUT 600)
endif()
add_test(NAME snapshot.golden COMMAND test-snapshot [golden])
# Catch2 exits with 4 when every selected test case skipped.
set_tests_properties(snapshot.golden PROPERTIES FIXTURES_REQUIRED masking-cases SKIP_RETURN_CODE 4 LABELS golden)

# The masking pass for 32 tracks over an 8 s window. Fails above 20 ms of hub-thread time.
add_test(NAME snapshot.masking_perf COMMAND bench-analyzer masking)
set_tests_properties(snapshot.masking_perf PROPERTIES LABELS perf)
