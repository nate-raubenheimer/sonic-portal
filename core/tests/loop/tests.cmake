# loop.edges fails unless every edge of the loop's stateDiagram-v2 in docs/architecture/README.md has a
# step() test tagged [edge:From->To] or is listed in pending_edges.txt. See edge_coverage.py.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
	add_test(NAME loop.edges
		COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/edge_coverage.py
			${PROJECT_SOURCE_DIR}/docs/architecture/README.md ${CMAKE_CURRENT_LIST_DIR}
			${CMAKE_CURRENT_LIST_DIR}/pending_edges.txt)
endif()
