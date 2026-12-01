# Golden fixtures for the C++ Analyzer, made by the spike #5 oracle in tools/dsp-oracle. Added with P17, issue #27.
#   golden.venv    builds the oracle's venv in <build>/golden/venv.
#   golden.oracle  reruns run_all.py and fails on any difference from the committed results.txt.
#   golden.export  writes <build>/golden/expected.json and the signals it names. See export_golden.py.
# Without Python 3.12 and ffmpeg these tests skip. A test that reads the fixtures sets FIXTURES_REQUIRED golden
# and skips when <build>/golden/expected.json is missing.
set(oracle ${PROJECT_SOURCE_DIR}/tools/dsp-oracle)
set(golden ${CMAKE_BINARY_DIR}/golden)
find_package(Python3 3.12 COMPONENTS Interpreter)
find_program(SP_FFMPEG ffmpeg)
# The venv interpreter exists only after golden.venv runs, so tests start it through cmake -E env. ctest
# would otherwise warn at startup that the executable is missing.
if(WIN32)
	set(venv_python ${CMAKE_COMMAND} -E env -- ${golden}/venv/Scripts/python.exe)
else()
	set(venv_python ${CMAKE_COMMAND} -E env -- ${golden}/venv/bin/python)
endif()

set(golden_tests venv oracle export)
if(Python3_Interpreter_FOUND AND SP_FFMPEG)
	add_test(NAME golden.venv COMMAND ${Python3_EXECUTABLE} ${oracle}/make_venv.py ${golden}/venv)
	add_test(NAME golden.oracle COMMAND ${venv_python} ${oracle}/run_all.py --check --out ${golden}/oracle)
	add_test(NAME golden.export COMMAND ${venv_python} ${oracle}/export_golden.py ${golden})
else()
	foreach(name IN LISTS golden_tests)
		add_test(NAME golden.${name} COMMAND ${CMAKE_COMMAND} -E echo "skipped: needs Python 3.12 and ffmpeg")
		set_tests_properties(golden.${name} PROPERTIES SKIP_REGULAR_EXPRESSION "skipped: ")
	endforeach()
endif()
foreach(name IN LISTS golden_tests)
	set_tests_properties(golden.${name} PROPERTIES LABELS golden TIMEOUT 600)
endforeach()
set_tests_properties(golden.venv PROPERTIES FIXTURES_SETUP golden-venv)
set_tests_properties(golden.oracle PROPERTIES FIXTURES_REQUIRED golden-venv)
set_tests_properties(golden.export PROPERTIES FIXTURES_REQUIRED golden-venv FIXTURES_SETUP golden)
