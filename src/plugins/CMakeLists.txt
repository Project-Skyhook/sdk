cmake_minimum_required( VERSION 3.16 )

# Plugins that ship with the SDK. These build into bin/x64_retail/plugins, and
# every host module (gamesdk, client and dedicated) loads the same binaries.
option( OPTION_BUILD_PLUGIN_TESTS "Build the unit tests of the plugins that ship with the SDK" OFF )

# -----------------------------------------------------------------------------
# Finish a plugin that links the SDK's static libraries
# -----------------------------------------------------------------------------
macro( setup_plugin )
    end_sources( "${BUILD_OUTPUT_DIR}/bin/x64_retail/plugins/" )

    # Selects the headers' plugin side, so this can't reuse the shared PCH.
    target_compile_definitions( ${PROJECT_NAME} PRIVATE "PLUGINSDK" )

    target_link_libraries( ${PROJECT_NAME} PRIVATE
        "memoverride"
        "mathlib"
        "tier0"
        "tier1"
        "vstdlib"

        "vscript"

        "libdetours"
        "libprotobuf"
        "liblzham"
        "libspdlog"

        "SigCache_Pb"
        "NetCon_Pb"
        "Rpcrt4.lib"
        "bcrypt.lib"
        "psapi.lib"
        "ws2_32.lib"
        "winmm.lib"
    )

    target_link_options( ${PROJECT_NAME} PRIVATE
        "/STACK:8000000" # Match game executable stack reserve size

        # See 'src/pluginsdk/CMakeLists.txt' for why debug builds need this.
        $<$<CONFIG:Debug>:/FORCE:MULTIPLE>
    )
endmacro()

add_subdirectory( arenas_native )
add_subdirectory( arenas_akimbo )
