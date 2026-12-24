//=============================================================================//
//
// Purpose: places, morphs and displaces the water patches
//
//=============================================================================//
#include "water_common.hlsli"

// Keep in sync with 'WaterPatchInstance_s' in waterquadtree.h.
struct PatchInstance_s
{
	float3 center;
	float halfSize;
	float2 uvMin;		// location in the wave atlas
	float uvScale;
	uint flags;			// bits 0-7 lod, bit 8 has wave data
};

StructuredBuffer<PatchInstance_s> g_patches : register( t120 );
Texture2D<float4> g_displacement : register( t121 );
Texture2D<float4> g_waveParams : register( t122 );

// Keep in sync with the ranges in waterquadtree.h.
static const float LOD_RANGE_SCALE = 8.0f;
static const float LOD_MORPH_START = 0.7f;

// The surface is pushed down close to the camera, so the view never dips in.
static const float CAMERA_CLEARANCE = -12.0f;
static const float CAMERA_CLEARANCE_RADIUS = 48.0f;

VSOutput main( uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID )
{
	const PatchInstance_s patchInstance = g_patches[c_firstInstance + instanceId];
	const float patchSize = patchInstance.halfSize * 2.0f;
	const float hasWaves = ( patchInstance.flags & 0x100 ) ? 1.0f : 0.0f;

	const uint rowSize = c_gridSize + 1;
	const uint2 gridPos = uint2( vertexId % rowSize, vertexId / rowSize );
	float2 uv = float2( gridPos ) / float( c_gridSize );

	float3 worldPos = float3( patchInstance.center.xy + ( uv - 0.5f ) * patchSize, patchInstance.center.z );
	float3 relativePos = worldPos - c_cameraOrigin;

	if ( c_gridSize > 1 )
	{
		// Slide the odd vertices onto the even ones towards the end of the
		// range, which matches up the patch with the next coarser level.
		const float range = patchInstance.halfSize * LOD_RANGE_SCALE;
		const float morph = smoothstep( LOD_MORPH_START * range, range, length( relativePos ) );
		const float2 offset = float2( gridPos & 1 ) / float( c_gridSize ) * morph;

		uv -= offset;
		worldPos.xy -= offset * patchSize;
		relativePos = worldPos - c_cameraOrigin;
	}

	const float2 waveUV = patchInstance.uvMin + uv * patchInstance.uvScale;
	const float fade = DisplacementFade( relativePos );

	if ( c_gridSize > 1 && fade > 0.0f )
	{
		float height = g_displacement.SampleLevel( g_wrapSampler, worldPos.xy * c_simUVScale, 0.0f ).x * c_waveHeight;

		if ( hasWaves > 0.0f )
		{
			const float2 params = g_waveParams.SampleLevel( g_clampSampler, waveUV, 0.0f ).xy;
			height += EvaluateShoreWave( worldPos.xy, WaveDirection( params.x ), params.y ).height;
		}

		relativePos.z += height * fade;
	}

	const float clearance = 1.0f - smoothstep( 0.0f, CAMERA_CLEARANCE_RADIUS * CAMERA_CLEARANCE_RADIUS, dot( relativePos, relativePos ) );
	relativePos.z = lerp( relativePos.z, min( relativePos.z, CAMERA_CLEARANCE ), clearance );

	VSOutput output;

	if ( c_useGameCamera )
		output.position = mul( c_cameraRelativeToClip, float4( relativePos + ( c_cameraOrigin - c_gameCameraOrigin ), 1.0f ) );
	else
		output.position = mul( c_relativeToClip, float4( relativePos, 1.0f ) );

	output.worldPos = relativePos + c_cameraOrigin;
	output.waveUV = waveUV;
	output.waveEnabled = hasWaves;
	output.lod = float( patchInstance.flags & 0xFF );

	return output;
}
