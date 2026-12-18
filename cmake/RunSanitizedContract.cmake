if(NOT DEFINED TEST_PROGRAM OR NOT EXISTS "${TEST_PROGRAM}")
    message(FATAL_ERROR "TEST_PROGRAM must identify a built sanitizer test")
endif()

execute_process(COMMAND "${TEST_PROGRAM}" RESULT_VARIABLE result
    OUTPUT_VARIABLE output ERROR_VARIABLE diagnostic)
message("${output}${diagnostic}")
if(NOT "${result}" STREQUAL "0")
    message(FATAL_ERROR "Sanitizer test failed (${result})")
endif()
if(NOT output MATCHES "(^|\n)WORLDLOOM_SANITIZERS=address,undefined(\r?\n|$)")
    message(FATAL_ERROR "Test did not report the required sanitizer instrumentation")
endif()
message(STATUS "ASan/UBSan instrumented test passed")
