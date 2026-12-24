cmake_minimum_required( VERSION 3.16 )
enable_testing()

foreach( TEST_NAME
    ability_policy
    activity_context
    burst_pair
    draw_transition
    empty_reload_context
    native_symbol_lock
    overhead_policy
    pair_core
    queue_resume
    reload_pair
    selection_policy
)
    add_executable( akimbo_${TEST_NAME}_test "${TEST_NAME}_test.cpp" )
    target_include_directories( akimbo_${TEST_NAME}_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." )
    target_compile_options( akimbo_${TEST_NAME}_test PRIVATE /EHsc /UNDEBUG )
    set_target_properties( akimbo_${TEST_NAME}_test PROPERTIES FOLDER "Tests" )
    add_test( NAME ${TEST_NAME} COMMAND akimbo_${TEST_NAME}_test )
endforeach()
