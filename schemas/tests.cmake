# Checks every example in schemas/examples against its schema with ajv. Needs npx on PATH.
# Every test that runs validate.sh takes the npx lock: npx installs ajv on first use, and two npx runs that
# install into the same directory at once can fail (npm 9 on Ubuntu 24.04 does).
add_test(NAME schemas.validate COMMAND ${SP_BASH} ${CMAKE_CURRENT_LIST_DIR}/validate.sh)
set_tests_properties(schemas.validate PROPERTIES RESOURCE_LOCK npx)
