# Shell association APIs can keep the private hive open until the test process exits.
string(RANDOM LENGTH 24 ALPHABET 0123456789abcdef id)
set(hive "${CMAKE_CURRENT_BINARY_DIR}/test-profile/${id}.hiv")
execute_process(COMMAND "${TEST_EXE}" "${DLL}" "${CMAKE_CURRENT_LIST_DIR}/../CMakePresets.json" "${hive}"
  RESULT_VARIABLE status)
file(REMOVE "${hive}" "${hive}.LOG1" "${hive}.LOG2")
if(NOT status STREQUAL "0")
  message(FATAL_ERROR "Shell integration test failed: ${status}")
endif()
