# Registers the wire and MCP codec tests: P10 (issue #20) and P11 (issue #21). test-codec reads the
# schema examples and writes what it serialized from each one to codec_out/.
set(schemas_dir ${PROJECT_SOURCE_DIR}/schemas)
set(codec_out ${CMAKE_CURRENT_BINARY_DIR}/codec_out)
target_compile_definitions(test-codec PRIVATE SP_SCHEMAS_DIR="${schemas_dir}" SP_CODEC_OUT_DIR="${codec_out}")
set_tests_properties(codec PROPERTIES FIXTURES_SETUP codec_out)

# Each serialized example must pass the same checks as its source in schemas/validate.sh: a wire example
# its own schema and its direction's union, a tools example its schema in schemas/tools/.
file(GLOB examples CONFIGURE_DEPENDS ${schemas_dir}/examples/wire.*.json ${schemas_dir}/examples/tools.*.json)
list(TRANSFORM examples REPLACE "^.*/" "${codec_out}/")
add_test(NAME codec.schema COMMAND ${SP_BASH} ${schemas_dir}/validate.sh ${examples})
set_tests_properties(codec.schema PROPERTIES FIXTURES_REQUIRED codec_out RESOURCE_LOCK npx)
