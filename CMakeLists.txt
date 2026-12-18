cmake_minimum_required(VERSION 3.21)
option(BUILD_TESTING "构建测试程序" ON)
file(REAL_PATH "${CMAKE_CURRENT_SOURCE_DIR}" WORLDLOOM_SOURCE_ROOT)
file(REAL_PATH "${CMAKE_CURRENT_BINARY_DIR}" WORLDLOOM_BINARY_ROOT)
cmake_path(IS_PREFIX WORLDLOOM_SOURCE_ROOT "${WORLDLOOM_BINARY_ROOT}" NORMALIZE WORLDLOOM_BUILD_IN_SOURCE)
if(BUILD_TESTING AND WORLDLOOM_BUILD_IN_SOURCE)
    message(FATAL_ERROR "测试构建目录须位于项目外部的临时目录")
endif()
project(WorldLoom VERSION 0.0.0 LANGUAGES CXX)
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

include(CTest)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
find_package(Threads REQUIRED)

include(cmake/WorldLoomOptions.cmake)
worldloom_option(ENFORCE_PERFORMANCE "执行机器相关耗时阈值（需要专用基准环境）" OFF)
worldloom_option(ENABLE_ALLOCATION_SCANS "构建与注册逐点分配扫描" OFF)
worldloom_option(ENABLE_EXTENDED_TESTS "构建诊断程序并注册百万工作负载、驱动物理大网格与长基准" OFF)
worldloom_option(ENABLE_SANITIZERS "GNU/Clang 功能检查启用 ASan 和 UBSan" OFF)

# 各目标拥有自己的头文件路径；依赖按现有 include 关系表达。
set(WORLDLOOM_STATIC_MODULES core kernel driver sensory narrative external package)
set(WORLDLOOM_INTERFACE_MODULES protocol observability)
set(WORLDLOOM_MODULES core protocol kernel driver sensory narrative external package observability)

set(WORLDLOOM_core_SOURCES
    src/core/src/common_schema.cpp
    src/core/src/common_schema_v1_data.cpp
    src/core/src/file_persistence.cpp
    src/core/src/json.cpp
    src/core/src/json_schema.cpp
    src/core/src/service_operations.cpp
)
set(WORLDLOOM_kernel_SOURCES
    src/kernel/src/branch_history_lifecycle_service.cpp
    src/kernel/src/query_reuse_retention_service.cpp
    src/kernel/src/wal_persistence.cpp
    src/kernel/src/world_migration_execution.cpp
    src/kernel/src/world_runtime.cpp
    src/kernel/src/world_persistence.cpp
)
set(WORLDLOOM_driver_SOURCES
    src/driver/src/minkowski_ccd.cpp
    src/driver/src/partitioned_spatial_field.cpp
)
set(WORLDLOOM_sensory_SOURCES
    src/sensory/src/subscription_delivery_service.cpp
)
set(WORLDLOOM_narrative_SOURCES
    src/narrative/src/actor_control_handoff_service.cpp
)
set(WORLDLOOM_external_SOURCES
    src/external/src/mcp_bridge_service.cpp
    src/external/src/world_http_ws_server.cpp
    src/external/src/world_stream_protocol.cpp
)
set(WORLDLOOM_package_SOURCES
    src/package/src/adoption_policy_service.cpp
    src/package/src/agent_extension_service.cpp
    src/package/src/authoring_workbench_service.cpp
    src/package/src/definition_runtime.cpp
    src/package/src/evolution_and_solver_service.cpp
    src/package/src/extension_toolchain.cpp
    src/package/src/native_extensions.cpp
    src/package/src/native_resources.cpp
    src/package/src/native_workload.cpp
    src/package/src/package_definition.cpp
    src/package/src/mcp_platform_tools.cpp
    src/package/src/model_execution_service.cpp
    src/package/src/process_worker_sandbox.cpp
    src/package/src/wasm_bytecode_vm.cpp
    src/package/src/world_package_author_evidence.cpp
    src/package/src/world_package_draft.cpp
    src/package/src/world_package_general_runtime.cpp
    src/package/src/world_package_install_session.cpp
    src/package/src/world_package_loader.cpp
    src/package/src/world_package_lock.cpp
    src/package/src/world_package_release.cpp
)

foreach(module IN LISTS WORLDLOOM_STATIC_MODULES)
    add_library(worldloom_${module} STATIC ${WORLDLOOM_${module}_SOURCES})
    add_library(worldloom::${module} ALIAS worldloom_${module})
    target_compile_features(worldloom_${module} PUBLIC cxx_std_20)
    target_include_directories(worldloom_${module} PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/${module}/include>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    set_target_properties(worldloom_${module} PROPERTIES
        EXPORT_NAME ${module}
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON)
    if(BUILD_TESTING)
        if(MSVC)
            target_compile_options(worldloom_${module} PRIVATE
                "/FI${CMAKE_CURRENT_SOURCE_DIR}/tests/support/assertions_enabled.hpp")
        else()
            target_compile_options(worldloom_${module} PRIVATE -UNDEBUG)
        endif()
    endif()
    if(WORLDLOOM_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
        target_compile_options(worldloom_${module} PRIVATE
            -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    endif()
endforeach()

foreach(module IN LISTS WORLDLOOM_INTERFACE_MODULES)
    add_library(worldloom_${module} INTERFACE)
    add_library(worldloom::${module} ALIAS worldloom_${module})
    target_compile_features(worldloom_${module} INTERFACE cxx_std_20)
    target_include_directories(worldloom_${module} INTERFACE
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/${module}/include>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    set_target_properties(worldloom_${module} PROPERTIES EXPORT_NAME ${module})
endforeach()

target_link_libraries(worldloom_core PUBLIC Threads::Threads)
target_link_libraries(worldloom_protocol INTERFACE worldloom_core)
target_link_libraries(worldloom_kernel PUBLIC worldloom_core worldloom_protocol)
target_link_libraries(worldloom_driver PUBLIC worldloom_core worldloom_kernel)
target_link_libraries(worldloom_sensory PUBLIC worldloom_core worldloom_driver worldloom_kernel)
target_link_libraries(worldloom_narrative PUBLIC worldloom_core worldloom_kernel)
target_link_libraries(worldloom_external PUBLIC worldloom_core worldloom_protocol worldloom_kernel)
if(WIN32)
    target_link_libraries(worldloom_external PUBLIC ws2_32)
endif()
target_link_libraries(worldloom_observability INTERFACE worldloom_core worldloom_driver worldloom_external worldloom_kernel worldloom_protocol)
target_link_libraries(worldloom_package PUBLIC worldloom_core worldloom_driver worldloom_kernel worldloom_protocol worldloom_narrative worldloom_sensory worldloom_external worldloom_observability)
if(CMAKE_DL_LIBS)
    target_link_libraries(worldloom_package PUBLIC ${CMAKE_DL_LIBS})
endif()

add_library(worldloom_engine INTERFACE)
add_library(worldloom::engine ALIAS worldloom_engine)
foreach(module IN LISTS WORLDLOOM_MODULES)
    target_link_libraries(worldloom_engine INTERFACE worldloom_${module})
endforeach()
if(MSVC)
    # 源码及公开头文件含中文；模块使用者也采用相同字符集。
    foreach(module IN LISTS WORLDLOOM_STATIC_MODULES)
        target_compile_options(worldloom_${module} PUBLIC /utf-8)
        target_compile_options(worldloom_${module} PRIVATE /bigobj)
    endforeach()
    foreach(module IN LISTS WORLDLOOM_INTERFACE_MODULES)
        target_compile_options(worldloom_${module} INTERFACE /utf-8)
    endforeach()
endif()

# 检查选项只作用于仓库自己的程序，不传播到模块使用者。
add_library(worldloom_test_options INTERFACE)
if(MSVC)
    target_compile_options(worldloom_test_options INTERFACE /bigobj
        "/FI${CMAKE_CURRENT_SOURCE_DIR}/tests/support/assertions_enabled.hpp")
    # 大容量夹具在栈上放置百万字节级缓冲。与 Linux 常用 8 MiB 主线程栈对齐；
    # 仅测试/示例进程采用此预算，不向模块使用者传播。
    target_link_options(worldloom_test_options INTERFACE /STACK:8388608)
else()
    target_compile_options(worldloom_test_options INTERFACE -UNDEBUG -Wall -Wextra -Wpedantic
        -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/assertions_enabled.hpp")
endif()
if(NOT WORLDLOOM_ENFORCE_PERFORMANCE)
    target_compile_definitions(worldloom_test_options INTERFACE WORLDLOOM_OBSERVE_PERFORMANCE=1)
endif()
if(WORLDLOOM_ENABLE_SANITIZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" OR MSVC)
        message(FATAL_ERROR "该检查配置需要使用 GNU 或 Clang 的 ASan + UBSan；当前编译器不支持此组合")
    endif()
    target_compile_options(worldloom_test_options INTERFACE
        -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    target_link_options(worldloom_test_options INTERFACE -fsanitize=address,undefined)
    target_compile_definitions(worldloom_test_options INTERFACE WORLDLOOM_TEST_ASAN_UBSAN=1)
endif()

function(worldloom_register_test target source test_name labels)
    if(NOT BUILD_TESTING)
        return()
    endif()
    if(source MATCHES "(allocation|fault_injection)" AND NOT WORLDLOOM_ENABLE_ALLOCATION_SCANS)
        return()
    endif()
    cmake_parse_arguments(WORLDLOOM_TEST "FRESH_OUTPUT" "" "SOURCES" ${ARGN})
    if("diagnostic" IN_LIST labels AND NOT WORLDLOOM_ENABLE_EXTENDED_TESTS)
        return()
    endif()
    if(source MATCHES "(test_cellular_wildfire|test_hydrology_solver|test_hydrology_swe|test_spec26_fuzzer|test_csr_graph|test_raycast_los|test_deterministic_replay|test_handle_allocator|test_class_registry|test_service_router|test_occ_transaction|test_protocol_pdu|test_sparse_set|test_quadtree_aoi|test_tick_scheduler|test_wasm_sandbox|test_m1_ode_solver)" AND NOT WORLDLOOM_ENABLE_EXTENDED_TESTS)
        set(extended_test TRUE)
    endif()
    add_executable(${target} "${source}" ${WORLDLOOM_TEST_SOURCES})
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(WORLDLOOM_TEST_UNPARSED_ARGUMENTS)
        # 模块边界检查只取得所声明模块的传递依赖，避免聚合路径掩盖反向引用。
        target_link_libraries(${target} PRIVATE ${WORLDLOOM_TEST_UNPARSED_ARGUMENTS} worldloom_test_options)
    else()
        target_link_libraries(${target} PRIVATE worldloom_engine worldloom_test_options)
    endif()
    if(BUILD_TESTING AND NOT extended_test)
        if(WORLDLOOM_TEST_FRESH_OUTPUT)
            add_test(NAME ${test_name} COMMAND "${CMAKE_COMMAND}"
                "-DTEST_PROGRAM=$<TARGET_FILE:${target}>"
                "-DTEST_WORK_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-work/$<CONFIG>/${test_name}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunFreshContract.cmake")
        elseif(WORLDLOOM_ENABLE_SANITIZERS AND source MATCHES "test_(spec26_fuzzer|performance_profiler)\\.cpp$")
            add_test(NAME ${test_name} COMMAND "${CMAKE_COMMAND}"
                "-DTEST_PROGRAM=$<TARGET_FILE:${target}>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunSanitizedContract.cmake")
        else()
            add_test(NAME ${test_name} COMMAND ${target})
        endif()
        # 不同程序和配置互不覆盖产物；同一构建目录内的同配置测试由单个
        # CTest 调度，不支持同时启动两套相同配置的 CTest。
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/test-work/$<CONFIG>/${test_name}/.keep"
            CONTENT "")
        set_tests_properties(${test_name} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-work/$<CONFIG>/${test_name}"
            TIMEOUT 180 LABELS "${labels}")
        if(test_name STREQUAL "worldloom_unit_definition_runtime_allocation")
            # 完整定义创建与恢复逐点重建，覆盖单次及持续分配失败。
            set_tests_properties(${test_name} PROPERTIES TIMEOUT 600)
        endif()
        if(test_name STREQUAL "worldloom_world_package_install_allocation_contract")
            # 逐个实际分配点检查共享磁盘引用，Debug 的容器代理增加工作量。
            set_tests_properties(${test_name} PROPERTIES TIMEOUT 600)
        endif()
        if(test_name STREQUAL "worldloom_world_relations_runtime_allocation_contract" OR
           test_name STREQUAL "worldloom_world_relations_journal_allocation_contract")
            # 完整关系与日志逐点重建保留全部故障点，使用独立运行时限。
            set_tests_properties(${test_name} PROPERTIES TIMEOUT 3600)
        endif()
        if(test_name STREQUAL "worldloom_world_migration_cold_recovery_allocation_contract")
            set_tests_properties(${test_name} PROPERTIES TIMEOUT 14400)
        endif()
        if(test_name STREQUAL "worldloom_world_runtime_catalog_allocation_contract" OR
           test_name STREQUAL "worldloom_world_fork_seed_schema2_allocation_contract")
            # 冷安装和历史分叉逐点扫描保留单次/持续模式、非空旧输出及自借用。
            set_tests_properties(${test_name} PROPERTIES TIMEOUT 3600)
        endif()
        if(test_name STREQUAL "worldloom_world_migration_schema2_allocation_contract" OR
           test_name STREQUAL "worldloom_world_migration_decision_schema2_allocation_contract")
            # 两个完整存档的逐点扫描包含借用输入和单次/持续不足。
            set_tests_properties(${test_name} PROPERTIES TIMEOUT 3600)
        endif()
        if(test_name STREQUAL "worldloom_world_migration_execution_allocation_contract" OR
           test_name STREQUAL "worldloom_world_migration_execution_schema2_allocation_contract")
            # Debug容器代理的完整逐点扫描保留单次与持续故障模式。
            set_tests_properties(${test_name} PROPERTIES TIMEOUT 14400)
        endif()
        if(test_name STREQUAL "worldloom_reference_author_allocation_contract" OR
           test_name STREQUAL "worldloom_world_journal_allocation_contract" OR
           test_name STREQUAL "worldloom_world_action_allocation_contract" OR
           test_name STREQUAL "worldloom_world_action_adoption_contract" OR
           test_name STREQUAL "worldloom_world_relations_allocation_contract" OR
           test_name STREQUAL "worldloom_world_relations_runtime_allocation_contract" OR
           test_name STREQUAL "worldloom_world_package_install_allocation_contract" OR
           test_name STREQUAL "worldloom_world_branch_origins_contract" OR
           test_name STREQUAL "worldloom_world_history_preservation_contract" OR
           test_name STREQUAL "worldloom_world_branch_runtime_contract" OR
           test_name STREQUAL "worldloom_world_fork_seed_schema2_contract" OR
           test_name STREQUAL "worldloom_world_fork_seed_schema2_allocation_contract" OR
           test_name STREQUAL "worldloom_world_branch_allocation_contract" OR
           test_name STREQUAL "worldloom_world_branch_temporal_contract" OR
           test_name STREQUAL "worldloom_world_action_history_validation_contract" OR
           test_name STREQUAL "worldloom_world_request_history_contract" OR
           test_name STREQUAL "worldloom_world_publication_participants_contract" OR
           test_name STREQUAL "worldloom_world_lookup_compatibility_contract" OR
           test_name STREQUAL "worldloom_world_migration_proof_contract" OR
           test_name STREQUAL "worldloom_world_relations_codec_contract" OR
           test_name STREQUAL "worldloom_world_relations_codec_allocation_contract" OR
           test_name STREQUAL "worldloom_world_relations_file_contract" OR
           test_name STREQUAL "worldloom_world_relations_file_allocation_contract" OR
           test_name STREQUAL "worldloom_world_checkpoint_stream_bounds_contract" OR
           test_name STREQUAL "worldloom_world_relations_journal_contract" OR
           test_name STREQUAL "worldloom_world_relations_journal_allocation_contract" OR
           test_name STREQUAL "worldloom_world_journal_stream_bounds_contract" OR
           test_name STREQUAL "worldloom_world_journal_file_contract" OR
           test_name STREQUAL "worldloom_world_migration_source_contract" OR
           test_name STREQUAL "worldloom_world_migration_source_stream_contract" OR
           test_name STREQUAL "worldloom_world_migration_source_allocation_contract" OR
           test_name STREQUAL "worldloom_world_migration_plan_contract" OR
           test_name STREQUAL "worldloom_world_migration_schema2_contract" OR
           test_name STREQUAL "worldloom_world_migration_schema2_allocation_contract" OR
           test_name STREQUAL "worldloom_world_migration_link_contract" OR
           test_name STREQUAL "worldloom_world_migration_allocation_contract" OR
           test_name STREQUAL "worldloom_world_migration_capture_contract" OR
           test_name STREQUAL "worldloom_world_migration_catalog_contract" OR
           test_name STREQUAL "worldloom_world_migration_decision_contract" OR
           test_name STREQUAL "worldloom_world_migration_decision_schema2_positive_contract" OR
           test_name STREQUAL "worldloom_world_migration_decision_schema2_allocation_contract" OR
           test_name STREQUAL "worldloom_world_migration_execution_contract" OR
           test_name STREQUAL "worldloom_world_migration_execution_schema2_contract" OR
           test_name STREQUAL "worldloom_world_migration_execution_schema2_strong_contract" OR
           test_name STREQUAL "worldloom_world_migration_execution_schema2_strong_exact_contract" OR
           test_name STREQUAL "worldloom_world_migration_execution_schema2_multi_active_contract" OR
           test_name STREQUAL "worldloom_world_migration_execution_schema2_allocation_contract" OR
           test_name STREQUAL "worldloom_world_migration_execution_schema2_adoption_allocation_contract" OR
           test_name STREQUAL "worldloom_world_migration_cold_recovery_contract" OR
           test_name STREQUAL "worldloom_world_migration_cold_recovery_allocation_contract" OR
           test_name STREQUAL "worldloom_world_migration_execution_allocation_contract" OR
           test_name STREQUAL "worldloom_world_runtime_callable_copy_contract" OR
           test_name STREQUAL "worldloom_world_runtime_catalog_contract" OR
           test_name STREQUAL "worldloom_world_runtime_catalog_allocation_contract" OR
           test_name STREQUAL "worldloom_world_migration_scalar_and_cross_profile_contract")
            # 返回拥有型发布快照不依赖可选 NRVO；默认故障回归覆盖回退复制。
            if(MSVC)
                if(MSVC_VERSION GREATER_EQUAL 1934)
                    target_compile_options(${target} PRIVATE /Zc:nrvo-)
                endif()
            else()
                target_compile_options(${target} PRIVATE -fno-elide-constructors)
            endif()
        endif()
        if((target STREQUAL "worldloom_world_journal_allocation_test" OR
            target STREQUAL "worldloom_world_action_allocation_test") AND MSVC)
            target_compile_options(${target} PRIVATE /Zi)
            target_link_options(${target} PRIVATE /DEBUG)
        endif()
        if(test_name STREQUAL "worldloom_unit_cellular_wildfire" OR "diagnostic" IN_LIST labels)
            # 未优化的百万网格场景可持续数分钟。这是停滞超时，原始工作量
            # 和功能断言不变；历史每帧预算由独立性能选项处理。
            set_tests_properties(${test_name} PROPERTIES TIMEOUT 600)
        endif()
    endif()
endfunction()

if(BUILD_TESTING)
    # 每个源文件有独立 main。CONFIGURE_DEPENDS 将新增程序纳入默认构建；
    # 诊断程序仅在扩展测试配置中构建和运行。
    file(GLOB_RECURSE WORLDLOOM_TEST_SOURCES CONFIGURE_DEPENDS
        "tests/unit/*.cpp" "tests/conformance/*.cpp" "tests/integration/*.cpp")
    list(SORT WORLDLOOM_TEST_SOURCES)
    foreach(source IN LISTS WORLDLOOM_TEST_SOURCES)
        get_filename_component(stem "${source}" NAME_WE)
        get_filename_component(parent "${source}" DIRECTORY)
        get_filename_component(group "${parent}" NAME)
        if(stem STREQUAL "test_kernel_persistence")
            worldloom_register_test(worldloom_unit_kernel_persistence_test "${source}"
                worldloom_unit_kernel_persistence "infrastructure;worldloom;${group}" worldloom::kernel)
        elseif(stem STREQUAL "test_file_persistence")
            worldloom_register_test(worldloom_unit_file_persistence_test "${source}"
                worldloom_unit_file_persistence "infrastructure;${group}" worldloom::core)
        elseif(stem MATCHES "^test_(wal_contract|wal_allocation|wal_retry)$")
            set(name "${CMAKE_MATCH_1}")
            worldloom_register_test(worldloom_${name}_test "${source}"
                worldloom_${name}_contract "infrastructure;compatibility;${group}" worldloom::kernel)
            if(stem STREQUAL "test_wal_retry" AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
                target_compile_definitions(worldloom_${name}_test PRIVATE WORLDLOOM_WAL_TEST_SYSCALL_WRAP=1 WORLDLOOM_WAL_TEST_NATIVE_CLOSE_WRAP=1)
                target_link_options(worldloom_${name}_test PRIVATE -Wl,--wrap=pwrite -Wl,--wrap=fdatasync -Wl,--wrap=close)
            endif()
        elseif(stem STREQUAL "test_sync_file_descriptor")
            worldloom_register_test(worldloom_unit_sync_file_descriptor_test "${source}"
                worldloom_unit_sync_file_descriptor "infrastructure;${group}" worldloom::core)
        elseif(stem STREQUAL "test_platform_paths")
            worldloom_register_test(worldloom_unit_platform_paths_test "${source}"
                worldloom_unit_platform_paths "infrastructure;${group}" worldloom::core)
        elseif(stem STREQUAL "test_service_operations_and_budgets")
            worldloom_register_test(worldloom_service_operations_and_budgets_test "${source}"
                worldloom_service_operations_and_budgets_contract "infrastructure;worldloom;${group}" worldloom::core)
        elseif(stem STREQUAL "test_world_package_persistence")
            worldloom_register_test(worldloom_unit_world_package_persistence_test "${source}"
                worldloom_unit_world_package_persistence "infrastructure;worldloom;${group}" worldloom::package)
        elseif(stem MATCHES "^test_(world_relations_workflow_guards|world_package_install_stage3_rollback|world_package_install_allocation|compatibility_report_reuse|adoption_policies_and_reviews|common_api_and_authoring_workbench|model_execution_profiles_and_recovery|evolution_solver_goals_learning)$")
            set(name "${CMAKE_MATCH_1}")
            worldloom_register_test(worldloom_${name}_test "${source}"
                worldloom_${name}_contract "infrastructure;worldloom;${group}" worldloom::package)
        elseif(stem MATCHES "^test_(mcp_stdio_and_http_transports|agent_extension_workflow_and_mcp|mcp_full_78_tools_conformance)$")
            set(name "${CMAKE_MATCH_1}")
            worldloom_register_test(worldloom_${name}_test "${source}"
                worldloom_${name}_contract "infrastructure;worldloom;${group}" worldloom::package worldloom::external)
        elseif(stem STREQUAL "test_p1_runtime_services")
            worldloom_register_test(worldloom_unit_p1_runtime_services_test "${source}"
                worldloom_unit_p1_runtime_services "infrastructure;worldloom;${group}"
                worldloom::package worldloom::external worldloom::sensory worldloom::narrative worldloom::driver worldloom::kernel)
        elseif(stem STREQUAL "test_p2_sandbox_and_toolchain")
            worldloom_register_test(worldloom_unit_p2_sandbox_and_toolchain_test "${source}"
                worldloom_unit_p2_sandbox_and_toolchain "infrastructure;worldloom;${group}"
                worldloom::package worldloom::external worldloom::driver worldloom::kernel)
        elseif(stem STREQUAL "test_p3_chunked_world_substrate")
            worldloom_register_test(worldloom_unit_p3_chunked_world_substrate_test "${source}"
                worldloom_unit_p3_chunked_world_substrate "infrastructure;worldloom;${group}"
                worldloom::package worldloom::external worldloom::sensory worldloom::driver worldloom::kernel worldloom::observability)
        elseif(stem STREQUAL "test_subscription_delivery_and_recovery")
            worldloom_register_test(worldloom_subscription_delivery_and_recovery_test "${source}"
                worldloom_subscription_delivery_and_recovery_contract "infrastructure;worldloom;${group}" worldloom::sensory)
        elseif(stem MATCHES "^test_(world_migration_cold_recovery|world_migration_cold_recovery_allocation|branch_history_and_lifecycle|query_reuse_and_retention)$")
            set(name "${CMAKE_MATCH_1}")
            worldloom_register_test(worldloom_${name}_test "${source}" worldloom_${name}_contract "infrastructure;worldloom;${group}" worldloom::kernel)
        elseif(stem MATCHES "^test_(world_journal|world_journal_allocation|world_action_allocation|world_action_adoption|world_relations|world_relations_allocation|world_time_reactions|world_reaction_order|world_relations_runtime|world_relations_runtime_allocation|world_branch_origins|world_history_preservation|world_branch_runtime|world_fork_seed_schema2|world_fork_seed_schema2_allocation|world_branch_allocation|world_branch_temporal|world_migration_proof|world_action_history_validation|world_request_history|world_publication_participants|world_lookup_compatibility|world_relations_codec|world_relations_codec_allocation|world_relations_file|world_relations_file_allocation|world_checkpoint_stream_bounds|world_relations_journal|world_relations_journal_allocation|world_journal_stream_bounds|world_journal_file|world_migration_source|world_migration_source_stream|world_migration_source_allocation|world_migration_plan|world_migration_schema2|world_migration_schema2_allocation|world_migration_link|world_migration_allocation|world_migration_capture|world_migration_catalog|world_migration_decision|world_migration_decision_schema2_positive|world_migration_decision_schema2_allocation|world_migration_execution|world_migration_execution_schema2|world_migration_execution_schema2_strong|world_migration_execution_schema2_strong_exact|world_migration_execution_schema2_multi_active|world_migration_execution_schema2_allocation|world_migration_execution_schema2_adoption_allocation|world_migration_execution_allocation|world_migration_scalar_and_cross_profile|world_runtime_callable_copy|world_runtime_catalog|world_runtime_catalog_allocation|world_runtime_scale_and_commit|world_persistence_streaming_and_recovery)$")
            set(name "${CMAKE_MATCH_1}")
            worldloom_register_test(worldloom_${name}_test "${source}" worldloom_${name}_contract "infrastructure;worldloom;${group}" worldloom::kernel)
        elseif(stem MATCHES "^test_(world_runtime|world_runtime_allocation|world_time_allocation|temporal_evolution|temporal_evolution_allocation|world_package|world_package_draft_allocation|world_package_draft_contracts|world_package_draft_merge|world_package_content_codec|world_package_preview_session|world_package_author_evidence|world_package_author_adoption|author_adoption_integrity|world_package_general_runtime|world_package_resource_mount|world_package_installable_bundle|world_package_install_session|world_observation|world_observation_bridge|world_presentation)$")
            set(name "${CMAKE_MATCH_1}")
            worldloom_register_test(worldloom_${name}_test "${source}" worldloom_${name}_contract "worldloom;${group}")
        else()
            string(REGEX REPLACE "^test_" "" name "${stem}")
            set(labels "compatibility;${group}")
            if(stem MATCHES "^test_(platform_primitives|test_configuration)$")
                set(labels "infrastructure;${group}")
            endif()
            worldloom_register_test(worldloom_${group}_${name}_test "${source}"
                worldloom_${group}_${name} "${labels}")
        endif()
    endforeach()
endif()

# 平台契约参与默认构建和 CTest。
if(BUILD_TESTING)
    file(GLOB WORLDLOOM_CONTRACT_SOURCES CONFIGURE_DEPENDS "tests/contracts/*.cpp")
    list(SORT WORLDLOOM_CONTRACT_SOURCES)
    add_custom_target(worldloom_contract_tests)
    foreach(source IN LISTS WORLDLOOM_CONTRACT_SOURCES)
        get_filename_component(stem "${source}" NAME_WE)
        set(target "worldloom_contract_${stem}")
        worldloom_register_test(${target} "${source}" "worldloom_${stem}_contract"
            "bounded;world;contract")
        add_dependencies(worldloom_contract_tests ${target})
    endforeach()
endif()

# 有界的实际缺陷回归。
worldloom_register_test(worldloom_core_regressions tests/project/core_regressions.cpp worldloom_core_regressions "bounded;regression"
    SOURCES tests/support/malloc_test_operators.cpp)

worldloom_register_test(worldloom_boundary_regressions tests/project/boundary_regressions.cpp worldloom_boundary_regressions "bounded;regression"
    SOURCES tests/support/malloc_test_operators.cpp)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_worldloom_engine worldloom_engine)
    include(apps/Targets.cmake)

    foreach(host_test IN ITEMS
            worldloom_unit_worldloom_host_service_test
            worldloom_unit_host_wal_crash_recovery_test
            worldloom_unit_all_9_modules_live_wiring_test)
        if(TARGET ${host_test})
            target_link_libraries(${host_test} PRIVATE worldloom_host_lib)
            if(MSVC)
                target_compile_options(${host_test} PRIVATE /utf-8 /bigobj)
            endif()
        endif()
    endforeach()
endif()

worldloom_register_test(worldloom_algorithm_regressions tests/project/algorithm_regressions.cpp worldloom_algorithm_regressions "bounded;regression"
    SOURCES tests/support/malloc_test_operators.cpp)

worldloom_register_test(worldloom_integration_regressions tests/project/integration_regressions.cpp worldloom_integration_regressions "bounded;regression;persistence"
    SOURCES tests/support/malloc_test_operators.cpp)

set_target_properties(worldloom_engine PROPERTIES EXPORT_NAME engine)
foreach(module IN LISTS WORLDLOOM_MODULES)
    install(TARGETS worldloom_${module} EXPORT WorldLoomTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    install(DIRECTORY "src/${module}/include/" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        FILES_MATCHING PATTERN "*.hpp" PATTERN ".*" EXCLUDE)
endforeach()
install(TARGETS worldloom_engine EXPORT WorldLoomTargets)
add_library(worldloom_native_sdk INTERFACE)
add_library(worldloom::native_sdk ALIAS worldloom_native_sdk)
set_target_properties(worldloom_native_sdk PROPERTIES EXPORT_NAME native_sdk)
target_link_libraries(worldloom_native_sdk INTERFACE worldloom_engine)
install(TARGETS worldloom_native_sdk EXPORT WorldLoomTargets)
install(PROGRAMS apps/worldloom-workshop/server.py DESTINATION "${CMAKE_INSTALL_DATADIR}/WorldLoom/workshop")
install(FILES cmake/WorldLoomNative.cmake cmake/AssembleExtension.cmake cmake/PackResources.py
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/WorldLoom")
export(EXPORT WorldLoomTargets FILE "${CMAKE_CURRENT_BINARY_DIR}/sdk/WorldLoomTargets.cmake" NAMESPACE worldloom::)
configure_package_config_file(cmake/WorldLoomConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/sdk/WorldLoomConfig.cmake"
    INSTALL_DESTINATION "." INSTALL_PREFIX "${CMAKE_CURRENT_BINARY_DIR}/sdk")
configure_file(cmake/WorldLoomNative.cmake sdk/WorldLoomNative.cmake COPYONLY)
configure_file(cmake/AssembleExtension.cmake sdk/AssembleExtension.cmake COPYONLY)
configure_file(cmake/PackResources.py sdk/PackResources.py COPYONLY)

install(EXPORT WorldLoomTargets NAMESPACE worldloom:: DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/WorldLoom")
install(FILES LICENSE NOTICE LICENSE-NOTICE.md TRADEMARKS.md
    DESTINATION "${CMAKE_INSTALL_DATADIR}/WorldLoom")
install(FILES LICENSES/CC-BY-4.0.txt LICENSES/FILE-MAP.md
    DESTINATION "${CMAKE_INSTALL_DATADIR}/WorldLoom/LICENSES")
configure_package_config_file(cmake/WorldLoomConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/WorldLoomConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/WorldLoom")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/WorldLoomConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMinorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/WorldLoomConfig.cmake"
              "${CMAKE_CURRENT_BINARY_DIR}/WorldLoomConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/WorldLoom")
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    install(TARGETS worldloom_host worldloom_game RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    # Install only shipped web assets. Workspaces and local settings never
    # belong in the web roots of a relocatable installation.
    function(worldloom_install_web source name)
        install(DIRECTORY "${source}/" DESTINATION "${CMAKE_INSTALL_DATADIR}/WorldLoom/${name}"
            FILES_MATCHING
            PATTERN "*.html" PATTERN "*.js" PATTERN "*.css" PATTERN "*.svg" PATTERN "*.d.ts"
            PATTERN ".*" EXCLUDE PATTERN "node_modules" EXCLUDE PATTERN "__pycache__" EXCLUDE)
    endfunction()
    worldloom_install_web(apps/worldloom-host/studio studio)
    worldloom_install_web(apps/worldloom-client client)
endif()

if(BUILD_TESTING)
    find_package(Python3 3.10 COMPONENTS Interpreter REQUIRED)
    add_test(NAME worldloom_migration_generator_contract COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/project/test_migration_generators.py")
    add_test(NAME worldloom_delivery_contract COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/project/test_delivery.py")
    add_test(NAME worldloom_definition_schema_contract COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/project/test_definition_schemas.py")
    add_test(NAME worldloom_build_options_contract COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/project/test_build_options.py" --cmake "${CMAKE_COMMAND}")
    set_tests_properties(worldloom_migration_generator_contract worldloom_delivery_contract worldloom_definition_schema_contract worldloom_build_options_contract PROPERTIES
        LABELS "bounded;python" TIMEOUT 120 ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1;PYTHONUTF8=1")
endif()
