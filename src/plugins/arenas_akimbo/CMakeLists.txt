cmake_minimum_required( VERSION 3.16 )
add_module( "shared_lib" "ArenasAkimbo" "" ${FOLDER_CONTEXT} TRUE TRUE )

start_sources()

add_sources( SOURCE_GROUP "Core"
    "plugin.cpp"
    "known_native.inc"
    "native_lifecycle.h"
    "native_symbol_lock.h"
)

add_sources( SOURCE_GROUP "Pair"
    "activity_modifiers.h"
    "burst_pair.h"
    "draw_transition.h"
    "empty_reload_context.h"
    "native_modifier_output.h"
    "pair_core.h"
    "paired_zoom.h"
    "queue_resume.h"
    "reload_pair.h"
    "selection_policy.h"
)

add_sources( SOURCE_GROUP "Ability"
    "ability_backend.cpp"
    "ability_backend.h"
    "ability_native_pins.h"
    "ability_policy.h"
)

add_sources( SOURCE_GROUP "Overhead"
    "overhead_policy.h"
    "overhead_redirect.cpp"
    "overhead_redirect.h"
)

setup_plugin()

if( OPTION_BUILD_PLUGIN_TESTS )
    enable_testing()

    foreach( TEST_NAME
        ability_policy
        activity_context
        burst_pair
        draw_transition
        empty_reload_context
        native_lifecycle
        native_symbol_lock
        overhead_policy
        pair_core
        queue_resume
        reload_pair
        selection_policy
    )
        add_executable( akimbo_${TEST_NAME}_test "tests/${TEST_NAME}_test.cpp" )
        target_include_directories( akimbo_${TEST_NAME}_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" )
        target_compile_options( akimbo_${TEST_NAME}_test PRIVATE /EHsc /UNDEBUG )
        set_target_properties( akimbo_${TEST_NAME}_test PROPERTIES FOLDER "Tests" )
        add_test( NAME ${TEST_NAME} COMMAND akimbo_${TEST_NAME}_test )
    endforeach()
endif()
