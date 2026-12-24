cmake_minimum_required( VERSION 3.16 )
add_module( "shared_lib" "ArenasNative" "" ${FOLDER_CONTEXT} TRUE TRUE )

start_sources()

add_sources( SOURCE_GROUP "Core"
    "plugin.cpp"
    "runtime.h"
    "host_role.h"
)

add_sources( SOURCE_GROUP "Client"
    "client.cpp"
    "rui.cpp"
    "viewmodel_trace.cpp"
)

add_sources( SOURCE_GROUP "Shared"
    "weapon_spread.cpp"
)

setup_plugin()
