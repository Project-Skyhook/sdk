cmake_minimum_required( VERSION 3.16 )
add_module( "lib" "materialsystem" "vpc" ${FOLDER_CONTEXT} TRUE TRUE )

start_sources()

add_sources( SOURCE_GROUP "Private"
    "cmaterialglue.cpp"
    "cmaterialglue.h"
    "cmaterialsystem.cpp"
    "cmaterialsystem.h"
    "cmatrendercontext.cpp"
    "cmatrendercontext.h"
    "cmatqueuedrendercontext.cpp"
    "cmatqueuedrendercontext.h"
    "constbuffer.cpp"
    "constbuffer.h"
    "cshaderglue.cpp"
    "cshaderglue.h"
    "meshbuilder.cpp"
    "texturestreaming.cpp"
    "texturestreaming.h"
    "waterquadtree.h"
    "waterrender.cpp"
    "waterrender.h"
    "watersim.cpp"
    "watersim.h"
)

# Each of these is compiled to a header holding the bytecode as an array, the
# array is named after the file.
set( WATER_SHADERS_VS
    "shaders/water/water_vs.hlsl"
)
set( WATER_SHADERS_PS
    "shaders/water/water_ps.hlsl"
)
set( WATER_SHADERS_CS
    "shaders/water/fft_butterfly_h_cs.hlsl"
    "shaders/water/fft_butterfly_v_cs.hlsl"
    "shaders/water/fft_component_cs.hlsl"
    "shaders/water/fft_heightfield_cs.hlsl"
    "shaders/water/fft_normal_cs.hlsl"
    "shaders/water/fft_spectrum_cs.hlsl"
)

add_sources( SOURCE_GROUP "Shaders"
    "shaders/water/fft_butterfly.hlsli"
    "shaders/water/fft_common.hlsli"
    "shaders/water/water_common.hlsli"
    ${WATER_SHADERS_VS}
    ${WATER_SHADERS_PS}
    ${WATER_SHADERS_CS}
)

set_source_files_properties( ${WATER_SHADERS_VS} PROPERTIES VS_SHADER_TYPE "Vertex" )
set_source_files_properties( ${WATER_SHADERS_PS} PROPERTIES VS_SHADER_TYPE "Pixel" )
set_source_files_properties( ${WATER_SHADERS_CS} PROPERTIES VS_SHADER_TYPE "Compute" )

foreach( SHADER_FILE ${WATER_SHADERS_VS} ${WATER_SHADERS_PS} ${WATER_SHADERS_CS} )
    get_filename_component( SHADER_NAME ${SHADER_FILE} NAME_WE )
    set_source_files_properties( ${SHADER_FILE} PROPERTIES
        VS_SHADER_MODEL "5.0"
        VS_SHADER_ENTRYPOINT "main"
        VS_SHADER_VARIABLE_NAME "g_${SHADER_NAME}"
        VS_SHADER_OUTPUT_HEADER_FILE "${CMAKE_CURRENT_BINARY_DIR}/shaders/water/${SHADER_NAME}.h"
        VS_SHADER_OBJECT_FILE_NAME " " # Only the header is needed.
        VS_SHADER_FLAGS "/WX"
    )
endforeach()

target_include_directories( ${PROJECT_NAME} PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
)

add_sources( SOURCE_GROUP "Public"
    "${ENGINE_SOURCE_DIR}/public/materialsystem/imaterial.h"
    "${ENGINE_SOURCE_DIR}/public/materialsystem/imaterialinternal.h"
    "${ENGINE_SOURCE_DIR}/public/materialsystem/imaterialsystem.h"
    "${ENGINE_SOURCE_DIR}/public/materialsystem/meshbuilder.h"
)

end_sources()

add_module( "lib" "materialsystem_nodx" "vpc" ${FOLDER_CONTEXT} TRUE TRUE )

start_sources()

add_sources( SOURCE_GROUP "Private"
    "cmaterialsystem.cpp"
    "cmaterialsystem.h"
    "meshbuilder.cpp"
)

add_sources( SOURCE_GROUP "Public"
    "${ENGINE_SOURCE_DIR}/public/materialsystem/imaterialsystem.h"
    "${ENGINE_SOURCE_DIR}/public/materialsystem/imatrendercontext.h"
    "${ENGINE_SOURCE_DIR}/public/materialsystem/meshbuilder.h"
)

end_sources()

target_compile_definitions( ${PROJECT_NAME} PRIVATE
    "MATERIALSYSTEM_NODX"
)