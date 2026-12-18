# Shared game simulation. A distributed game has no link dependency on the authoring host.
set(_apps_root "${CMAKE_CURRENT_LIST_DIR}")
add_library(worldloom_runtime STATIC
    "${_apps_root}/worldloom-runtime/runtime_services.cpp"
    "${_apps_root}/worldloom-runtime/indexed_pages.cpp"
    "${_apps_root}/worldloom-runtime/runtime_support.cpp"
    "${_apps_root}/worldloom-runtime/game_image.cpp"
    "${_apps_root}/worldloom-runtime/game_server.cpp"
    "${_apps_root}/worldloom-runtime/game_mcp.cpp"
    "${_apps_root}/worldloom-runtime/simulation.cpp"
    "${_apps_root}/worldloom-runtime/world_stream.cpp"
    "${_apps_root}/worldloom-runtime/player_actions.cpp"
    "${_apps_root}/worldloom-runtime/blueprint_schema.cpp"
    "${_apps_root}/worldloom-runtime/application.cpp"
    "${_apps_root}/worldloom-runtime/computation.cpp"
    "${_apps_root}/worldloom-runtime/calculation_registry.cpp"
    "${_apps_root}/worldloom-runtime/blueprint_computation.cpp"
    "${_apps_root}/worldloom-runtime/population.cpp"
    "${_apps_root}/worldloom-runtime/blueprint_play.cpp"
    "${_apps_root}/worldloom-runtime/blueprint_agent.cpp"
    "${_apps_root}/worldloom-runtime/play_agent.cpp")
target_link_libraries(worldloom_runtime PUBLIC ${_worldloom_engine})

set(_studio_sources
    agent_mcp.cpp
    creation_mcp.cpp
    creation_parts.cpp
    hosted_workbench.cpp
    authoring_blueprint.cpp
    authoring_commit.cpp
    authoring_definition.cpp
    authoring_agent.cpp
    authoring_plan.cpp
    authoring_composer.cpp
    draft_resources.cpp
    authoring_package.cpp
    authoring_pipeline.cpp
    authoring_rehearsal.cpp
    authoring_trial.cpp
    game_archive.cpp
    game_delivery.cpp
    playtest_pool.cpp
    authoring_source.cpp
    authoring_routes.cpp
    instance_management.cpp
    world_lifecycle.cpp
    world_history.cpp
    world_access.cpp
    world_exchange.cpp
    world_creation.cpp
    world_inspection.cpp
    world_operations.cpp
    platform_management.cpp
    studio_services.cpp
    host_storage.cpp
    host_queries.cpp
    host_routes.cpp
    host_app.cpp)
list(TRANSFORM _studio_sources PREPEND "${_apps_root}/worldloom-host/")
add_library(worldloom_host_lib STATIC ${_studio_sources})
target_link_libraries(worldloom_host_lib PUBLIC worldloom_runtime)
add_executable(worldloom_host "${_apps_root}/worldloom-host/main.cpp")
target_link_libraries(worldloom_host PRIVATE worldloom_host_lib)
add_executable(worldloom_game "${_apps_root}/worldloom-game/main.cpp")
target_link_libraries(worldloom_game PRIVATE worldloom_runtime)
if(WIN32)
    target_link_libraries(worldloom_host PRIVATE advapi32)
    target_link_libraries(worldloom_game PRIVATE shell32 user32)
endif()
add_dependencies(worldloom_host worldloom_game)
target_precompile_headers(worldloom_host_lib PRIVATE "${_apps_root}/worldloom-host/host_app.hpp")
foreach(_app IN ITEMS worldloom_runtime worldloom_host_lib worldloom_host worldloom_game)
    set_target_properties(${_app} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_features(${_app} PUBLIC cxx_std_20)
    if(MSVC)
        target_compile_options(${_app} PRIVATE /utf-8 /bigobj /WX /permissive-)
    else()
        target_compile_options(${_app} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endforeach()
