if(NOT DEFINED TEST_PROGRAM OR NOT EXISTS "${TEST_PROGRAM}" OR NOT DEFINED TEST_WORK_ROOT)
    message(FATAL_ERROR "TEST_PROGRAM and TEST_WORK_ROOT must identify a built contract and its output parent")
endif()

# 每次运行都交付尚不存在的目录，重跑不能覆盖上一次的会话与失败产物。
file(MAKE_DIRECTORY "${TEST_WORK_ROOT}")
string(TIMESTAMP stamp "%Y%m%dT%H%M%S" UTC)
string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef suffix)
set(output "${TEST_WORK_ROOT}/run-${stamp}-${suffix}")
while(EXISTS "${output}")
    string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef suffix)
    set(output "${TEST_WORK_ROOT}/run-${stamp}-${suffix}")
endwhile()
message(STATUS "Contract output: ${output}")
execute_process(COMMAND "${TEST_PROGRAM}" "${output}"
    WORKING_DIRECTORY "${TEST_WORK_ROOT}" RESULT_VARIABLE result)
if(NOT "${result}" STREQUAL "0")
    message(FATAL_ERROR "Contract failed (${result}); output retained at ${output}")
endif()
