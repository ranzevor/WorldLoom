cmake_minimum_required(VERSION 3.21)
project(WorldLoom_ModuleConsumer LANGUAGES CXX)

# 独立消费者实际执行公开 API 的合法、拒绝和恢复/并发路径；不递归构建引擎测试或示例。
set(BUILD_TESTING OFF CACHE BOOL "消费者检查不构建引擎测试" FORCE)
get_filename_component(WORLDLOOM_SOURCE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
option(WORLDLOOM_USE_INSTALLED "Consume only the installed CMake package" OFF)
if(WORLDLOOM_USE_INSTALLED)
    find_package(WorldLoom CONFIG REQUIRED)
else()
    add_subdirectory("${WORLDLOOM_SOURCE_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/engine")
endif()

function(worldloom_add_module_consumer module header)
    if(module STREQUAL "driver")
        # 真实调用默认容量入口；使用者不继承测试专用 8MiB 栈。
        set(source "${CMAKE_CURRENT_LIST_DIR}/driver_consumer.cpp")
    elseif(module STREQUAL "package")
        # 作者编码和真实解析往返，仅取得 package 声明的传递依赖。
        set(source "${CMAKE_CURRENT_LIST_DIR}/package_consumer.cpp")
    else()
        set(source "${CMAKE_CURRENT_LIST_DIR}/${module}_consumer.cpp")
        if(NOT EXISTS "${source}")
            message(FATAL_ERROR "Missing actual behavior consumer for ${module}")
        endif()
    endif()
    add_executable(worldloom_${module}_consumer "${source}")
    set_target_properties(worldloom_${module}_consumer PROPERTIES CXX_EXTENSIONS OFF)
    # 每个程序只链接自己消费的模块；公开头必须自行获得完整的依赖路径。
    target_link_libraries(worldloom_${module}_consumer PRIVATE worldloom::${module})
endfunction()

worldloom_add_module_consumer(core worldloom/core/file_persistence.hpp worldloom/core/patch_semantics.hpp)
worldloom_add_module_consumer(protocol worldloom/protocol/codec.hpp)
worldloom_add_module_consumer(kernel worldloom/kernel/world_persistence.hpp worldloom/kernel/wal_persistence.hpp)
worldloom_add_module_consumer(driver worldloom/driver/cellular_wildfire.hpp worldloom/driver/patch_compaction.hpp)
worldloom_add_module_consumer(sensory worldloom/sensory/multisensory_pipeline.hpp)
worldloom_add_module_consumer(narrative worldloom/narrative/field_class.hpp)
worldloom_add_module_consumer(external worldloom/external/command_validator.hpp)
worldloom_add_module_consumer(package worldloom/package/world_package_preview_session.hpp worldloom/package/world_package_author_adoption.hpp)
worldloom_add_module_consumer(observability worldloom/observability/cryptographic_audit.hpp
    worldloom/observability/three_way_merge.hpp worldloom/persistence/three_way_merge.hpp)

add_executable(worldloom_engine_consumer core_consumer.cpp)
set_target_properties(worldloom_engine_consumer PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(worldloom_engine_consumer PRIVATE worldloom::engine)

add_executable(worldloom_compatibility_consumer compatibility_consumer.cpp)
target_link_libraries(worldloom_compatibility_consumer PRIVATE worldloom::kernel)

enable_testing()
get_property(consumer_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(target IN LISTS consumer_targets)
    get_target_property(kind ${target} TYPE)
    if(kind STREQUAL "EXECUTABLE")
        add_test(NAME ${target} COMMAND ${target})
        set_tests_properties(${target} PROPERTIES TIMEOUT 180)
    endif()
endforeach()
