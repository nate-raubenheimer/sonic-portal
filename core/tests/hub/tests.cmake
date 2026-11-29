# The hub tests read schemas/tools/ and write the sp_status replies they build to hub_out/. Each reply must
# pass schemas/tools/sp_status.output.json, checked by schemas/validate.sh.
set(schemas_dir ${PROJECT_SOURCE_DIR}/schemas)
set(hub_out ${CMAKE_CURRENT_BINARY_DIR}/hub_out)
target_compile_definitions(test-hub PRIVATE SP_SCHEMAS_DIR="${schemas_dir}" SP_HUB_OUT_DIR="${hub_out}")
set_tests_properties(hub PROPERTIES FIXTURES_SETUP hub_out)

add_test(NAME hub.schema COMMAND ${SP_BASH} ${schemas_dir}/validate.sh
	${hub_out}/tools.sp_status.output+idle.json ${hub_out}/tools.sp_status.output+looping.json)
set_tests_properties(hub.schema PROPERTIES FIXTURES_REQUIRED hub_out RESOURCE_LOCK npx)
