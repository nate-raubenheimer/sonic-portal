# sp-hubd: the hub in its own process, for tests and for the helper-process hub that docs/plan/m1.md
# calls conditional PR C1. It does not ship in M1. The top-level CMakeLists.txt adds every tools/*/.
add_executable(sp-hubd main.cpp)
target_link_libraries(sp-hubd PRIVATE sp-net)
target_compile_options(sp-hubd PRIVATE ${SP_WARNINGS})

# The live and perf checks of #34 (P24): sp-hubd with fake tracks from verify/faketrack.py. Both bind
# the real ports 47900..47909, so they share the sp-ports lock with net.unit.
if(NOT WIN32)
	find_package(Python3 REQUIRED COMPONENTS Interpreter)
	set(scenario ${PROJECT_SOURCE_DIR}/verify/scenarios/hub_registry.py)
	add_test(NAME hub.live COMMAND Python3::Interpreter ${scenario} --hubd $<TARGET_FILE:sp-hubd>)
	add_test(NAME hub.perf COMMAND Python3::Interpreter ${scenario} --hubd $<TARGET_FILE:sp-hubd> --perf)
	set_tests_properties(hub.live hub.perf PROPERTIES RESOURCE_LOCK sp-ports)
	set_tests_properties(hub.live PROPERTIES LABELS live)
	set_tests_properties(hub.perf PROPERTIES LABELS perf TIMEOUT 180)

	# The live check of #35 (P25) without the real clients (mcp_status.py --clients needs the network and
	# a Claude Code login), and its perf check.
	add_test(NAME mcp.live COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/verify/scenarios/mcp_status.py --hubd $<TARGET_FILE:sp-hubd>)
	add_test(NAME mcp.perf COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/verify/mcp_latency.py --hubd $<TARGET_FILE:sp-hubd>)
	set_tests_properties(mcp.live mcp.perf PROPERTIES RESOURCE_LOCK sp-ports)
	set_tests_properties(mcp.live PROPERTIES LABELS live)
	set_tests_properties(mcp.perf PROPERTIES LABELS perf)
endif()

# The live check of #36 (P26) without --case1 and --clients (those need the oracle's venv, the network and
# a Claude Code login), and its perf check.
if(NOT WIN32)
	set(scenario ${PROJECT_SOURCE_DIR}/verify/scenarios/mcp_measure.py)
	add_test(NAME measure.live COMMAND Python3::Interpreter ${scenario} --hubd $<TARGET_FILE:sp-hubd>)
	add_test(NAME measure.perf COMMAND Python3::Interpreter ${scenario} --hubd $<TARGET_FILE:sp-hubd> --perf)
	set_tests_properties(measure.live measure.perf PROPERTIES RESOURCE_LOCK sp-ports)
	set_tests_properties(measure.live PROPERTIES LABELS live)
	set_tests_properties(measure.perf PROPERTIES LABELS perf)
endif()
