# sp-analyze's WAV reader, run on files that end in awkward places. The tool is built again with the
# standard library's bounds checks on (libstdc++ assertions, libc++ hardening), so an index one past the
# end of the file's bytes aborts instead of passing unseen. Added with issue #108.
add_executable(sp-analyze-checked ${PROJECT_SOURCE_DIR}/core/tools/sp-analyze/main.cpp)
target_link_libraries(sp-analyze-checked PRIVATE sp-core)
target_compile_options(sp-analyze-checked PRIVATE ${SP_WARNINGS})
target_compile_definitions(sp-analyze-checked PRIVATE _GLIBCXX_ASSERTIONS _LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST)
add_test(NAME sp_analyze.chunk_header_at_end
         COMMAND ${SP_BASH} ${CMAKE_CURRENT_LIST_DIR}/chunk_header_at_end.sh $<TARGET_FILE:sp-analyze-checked>
                 ${CMAKE_CURRENT_BINARY_DIR}/sp_analyze_out)
