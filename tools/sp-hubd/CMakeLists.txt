# sp-hubd: the hub in its own process, for tests and for the conditional helper-process hub (C1).
# It does not ship in M1.
add_executable(sp-hubd main.cpp)
target_link_libraries(sp-hubd PRIVATE sp-net)
target_compile_options(sp-hubd PRIVATE ${SP_WARNINGS})

# P24's live and perf boxes: sp-hubd with fake tracks from verify/faketrack.py. Both bind the real
# ports 47900..47909, so they share the lock with net.unit.
if(NOT WIN32)
	find_package(Python3 REQUIRED COMPONENTS Interpreter)
	set(scenario ${PROJECT_SOURCE_DIR}/verify/scenarios/hub_registry.py)
	add_test(NAME hub.live COMMAND Python3::Interpreter ${scenario} --hubd $<TARGET_FILE:sp-hubd>)
	add_test(NAME hub.perf COMMAND Python3::Interpreter ${scenario} --hubd $<TARGET_FILE:sp-hubd> --perf)
	set_tests_properties(hub.live hub.perf PROPERTIES RESOURCE_LOCK sp-ports)
	set_tests_properties(hub.live PROPERTIES LABELS live)
	set_tests_properties(hub.perf PROPERTIES LABELS perf TIMEOUT 180)

	# P25's live box without the real clients (mcp_status.py --clients needs the network and a Claude
	# Code login), and its perf box.
	add_test(NAME mcp.live COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/verify/scenarios/mcp_status.py --hubd $<TARGET_FILE:sp-hubd>)
	add_test(NAME mcp.perf COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/verify/mcp_latency.py --hubd $<TARGET_FILE:sp-hubd>)
	set_tests_properties(mcp.live mcp.perf PROPERTIES RESOURCE_LOCK sp-ports)
	set_tests_properties(mcp.live PROPERTIES LABELS live)
	set_tests_properties(mcp.perf PROPERTIES LABELS perf)
endif()

# P26's live box without --case1 and --clients (those need the oracle's venv, the network and a Claude Code
# login), and its perf box.
if(NOT WIN32)
	set(scenario ${PROJECT_SOURCE_DIR}/verify/scenarios/mcp_measure.py)
	add_test(NAME measure.live COMMAND Python3::Interpreter ${scenario} --hubd $<TARGET_FILE:sp-hubd>)
	add_test(NAME measure.perf COMMAND Python3::Interpreter ${scenario} --hubd $<TARGET_FILE:sp-hubd> --perf)
	set_tests_properties(measure.live measure.perf PROPERTIES RESOURCE_LOCK sp-ports)
	set_tests_properties(measure.live PROPERTIES LABELS live)
	set_tests_properties(measure.perf PROPERTIES LABELS perf)
endif()
