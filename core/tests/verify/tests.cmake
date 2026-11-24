# The verification kit's pass predicates (verify/checks.py), checked by verify/test_checks.py. The cases
# are unittest cases, so they run with any Python 3; pytest collects them too. No label: Windows CI
# runs only the static checks, and run.sh needs bash and a POSIX process model.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
	add_test(NAME verify.checks
		COMMAND ${Python3_EXECUTABLE} -m unittest -v test_checks
		WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/verify)
endif()
