# The hub tests read schemas/tools/ and write the replies they build to hub_out/. Each reply must pass its
# tool's output schema, checked by schemas/validate.sh. hub.schema takes the npx lock that
# schemas/tests.cmake explains.
set(schemas_dir ${PROJECT_SOURCE_DIR}/schemas)
set(hub_out ${CMAKE_CURRENT_BINARY_DIR}/hub_out)
target_compile_definitions(test-hub PRIVATE SP_SCHEMAS_DIR="${schemas_dir}" SP_HUB_OUT_DIR="${hub_out}")
set_tests_properties(hub PROPERTIES FIXTURES_SETUP hub_out)

set(hub_replies)
foreach(reply IN ITEMS sp_status+idle sp_status+looping sp_measure+waiting sp_measure+measuring sp_measure+ready)
	string(REPLACE "+" ".output+" name ${reply})
	list(APPEND hub_replies ${hub_out}/tools.${name}.json)
endforeach()
add_test(NAME hub.schema COMMAND ${SP_BASH} ${schemas_dir}/validate.sh ${hub_replies})
set_tests_properties(hub.schema PROPERTIES FIXTURES_REQUIRED hub_out RESOURCE_LOCK npx)
