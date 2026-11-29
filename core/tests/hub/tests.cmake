# The hub tests read schemas/tools/ and write the sp_status replies they build to hub_out/. Each reply must
# pass schemas/tools/sp_status.output.json with the same ajv setup as schemas/validate.sh.
set(schemas_dir ${PROJECT_SOURCE_DIR}/schemas)
set(hub_out ${CMAKE_CURRENT_BINARY_DIR}/hub_out)
target_compile_definitions(test-hub PRIVATE SP_SCHEMAS_DIR="${schemas_dir}" SP_HUB_OUT_DIR="${hub_out}")
set_tests_properties(hub PROPERTIES FIXTURES_SETUP hub_out)

set(ajv npx --yes -p ajv-cli@5 -p ajv-formats@2 ajv validate --spec=draft2020 -c ajv-formats)
foreach(reply IN ITEMS sp_status.idle sp_status.looping)
	add_test(NAME hub.schema.${reply}
		COMMAND ${ajv} -s ${schemas_dir}/tools/sp_status.output.json -r ${schemas_dir}/defs.json -d ${hub_out}/${reply}.json)
	set_tests_properties(hub.schema.${reply} PROPERTIES FIXTURES_REQUIRED hub_out)
endforeach()
