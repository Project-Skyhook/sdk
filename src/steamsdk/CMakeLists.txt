cmake_minimum_required( VERSION 3.16 )

# Compiled WITHOUT the Source Engine PCH ("") so Valve's steam_api.h types
# (int8/uint64/etc.) never collide with tier0/basetypes.h.
add_module( "lib" "steamsdk" "" ${FOLDER_CONTEXT} TRUE TRUE )

start_sources()

add_sources( SOURCE_GROUP "Private"
    "steamplatform.cpp"
)

add_sources( SOURCE_GROUP "Public"
    "steamplatform.h"
)

end_sources()

if( STEAMWORKS_FOUND )
    target_compile_definitions( ${PROJECT_NAME} PRIVATE "USE_STEAMWORKS" )
    target_include_directories( ${PROJECT_NAME} SYSTEM PRIVATE "${STEAMWORKS_SDK_DIR}/public" )
    target_link_libraries( ${PROJECT_NAME} PUBLIC "${STEAMWORKS_LIB_PATH}" )
endif()
