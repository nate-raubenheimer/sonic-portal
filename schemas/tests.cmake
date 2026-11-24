# Checks every example in schemas/examples against its schema with ajv. Needs npx on PATH.
add_test(NAME schemas.validate COMMAND ${SP_BASH} ${CMAKE_CURRENT_LIST_DIR}/validate.sh)
