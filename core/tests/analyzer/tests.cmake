# analyzer.golden checks the Analyzer against the golden fixtures from tools/dsp-oracle (core/tests/golden),
# for P18 to P20 (issues #28 to #30).
# It runs the hidden [golden] cases of test-analyzer after golden.export, and skips when expected.json is missing.
target_compile_definitions(test-analyzer PRIVATE SP_GOLDEN_DIR="${CMAKE_BINARY_DIR}/golden")
add_test(NAME analyzer.golden COMMAND test-analyzer [golden])
# Catch2 exits with 4 when every selected test case skipped.
set_tests_properties(analyzer.golden PROPERTIES FIXTURES_REQUIRED golden SKIP_RETURN_CODE 4 LABELS golden)
