# sp-net: sockets, the poll loop, NDJSON and HTTP framing, discovery and the token file. POSIX and Winsock.
# A new source is a new src/*.cpp and a new test is a new tests/*_test.cpp. This file does not change.

file(GLOB sp_net_sources CONFIGURE_DEPENDS src/*.cpp)
add_library(sp-net STATIC ${sp_net_sources})
target_include_directories(sp-net PUBLIC include)
target_link_libraries(sp-net PUBLIC sp-core)
target_compile_options(sp-net PRIVATE ${SP_WARNINGS})
# Only src/socket.h includes Winsock, so the Windows defines stay private and never reach JUCE targets.
set(sp_net_windows_defines WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
if(WIN32)
	target_compile_definitions(sp-net PRIVATE ${sp_net_windows_defines})
	target_link_libraries(sp-net PUBLIC ws2_32)
endif()

# tests/*_test.cpp builds test-net, registered as net.unit.
# They bind the real ports 47900..47909, so no two of them run at once.
file(GLOB test_sources CONFIGURE_DEPENDS tests/*_test.cpp)
add_executable(test-net ${test_sources})
target_link_libraries(test-net PRIVATE sp-net Catch2::Catch2WithMain)
target_include_directories(test-net PRIVATE src)
target_compile_options(test-net PRIVATE ${SP_WARNINGS})
if(WIN32)
	target_compile_definitions(test-net PRIVATE ${sp_net_windows_defines})
endif()
add_test(NAME net.unit COMMAND test-net)
set_tests_properties(net.unit PROPERTIES RESOURCE_LOCK sp-ports)
