//=============================================================================//
//
// Purpose: shades the water surface
//
//=============================================================================//
#include "water_common.hlsli"

Texture2D<float4> g_normals : register( t120 );
Texture2D<float4> g_waveParams : register( t121 );

static const float3 WATER_SCATTER_COLOR = float3( 0.010f, 0.075f, 0.085f );
static const float3 FOAM_COLOR = float3( 0.75f, 0.80f, 0.82f );
static const float WATER_F0 = 0.02f;

static const float DETAIL_FADE_START = 2000.0f;
static const float DETAIL_FADE_END = 24000.0f;

static const uint DRAWMODE_NORMALS = 1;
static const uint DRAWMODE_WAVEDATA = 2;
static const uint DRAWMODE_LOD = 3;

float4 main( const VSOutput input ) : SV_Target0
{
	const float3 toCamera = c_cameraOrigin - input.worldPos;
	const float viewDistance = length( toCamera );
	const float3 viewDir = toCamera / max( viewDistance, 0.001f );

	// The second layer runs at a different scale and angle to hide the tiling.
	const float2 simUV = input.worldPos.xy * c_simUVScale;
	const float2 detailUV = float2( simUV.x * 0.8f - simUV.y * 0.6f, simUV.x * 0.6f + simUV.y * 0.8f ) * 0.37f;

	const float2 baseSlope = g_normals.Sample( g_wrapSampler, simUV ).xy;
	const float2 detailSlope = g_normals.Sample( g_wrapSampler, detailUV ).xy;
	const float detailFade = 1.0f - 0.85f * smoothstep( DETAIL_FADE_START, DETAIL_FADE_END, viewDistance );

	float2 slope = ( baseSlope + float2( dot( detailSlope, float2( 0.8f, 0.6f ) ), dot( detailSlope, float2( -0.6f, 0.8f ) ) ) ) * detailFade * c_waveHeight;

	float2 waveParams = 0.0f;
	float foam = 0.0f;

	if ( input.waveEnabled > 0.0f )
	{
		waveParams = g_waveParams.SampleLevel( g_clampSampler, input.waveUV, 0.0f ).xy;

		if ( waveParams.y > 0.0f )
		{
			const float2 direction = WaveDirection( waveParams.x );
			const float fade = DisplacementFade( -toCamera );
			const float step = 8.0f;

			const ShoreWave_s wave = EvaluateShoreWave( input.worldPos.xy, direction, waveParams.y );
			const float heightX = EvaluateShoreWave( input.worldPos.xy + float2( step, 0.0f ), direction, waveParams.y ).height;
			const float heightY = EvaluateShoreWave( input.worldPos.xy + float2( 0.0f, step ), direction, waveParams.y ).height;

			slope += float2( wave.height - heightX, wave.height - heightY ) / step * fade;

			// Break up the foam with the wave slopes, there's no texture for it.
			const float breakup = saturate( 0.5f + dot( baseSlope + detailSlope, float2( 1.7f, 2.3f ) ) );
			foam = saturate( wave.foam * 1.6f - ( 1.0f - breakup ) * 0.7f ) * fade;
		}
	}

	const float3 normal = normalize( float3( slope, 1.0f ) );

	const float3 skyColor = c_useGameLight ? c_skyColor : float3( 0.30f, 0.45f, 0.65f );
	const float3 sunColor = c_useGameLight ? c_sunColor : float3( 1.60f, 1.45f, 1.25f );
	const float3 sunDir = c_useGameLight ? c_sunDir : normalize( float3( 0.4f, 0.3f, 0.8f ) );

	const float NdotV = max( dot( normal, viewDir ), 0.02f );
	const float NdotL = saturate( dot( normal, sunDir ) );
	const float fresnel = WATER_F0 + ( 1.0f - WATER_F0 ) * pow( 1.0f - NdotV, 5.0f );

	// Sky reflection, brighter towards the horizon.
	const float3 reflected = reflect( -viewDir, normal );
	const float horizon = pow( 1.0f - saturate( reflected.z ), 4.0f );
	const float3 reflection = skyColor * lerp( 0.75f, 1.35f, horizon );

	// Sun highlight, widens with the distance as the slopes average out.
	const float roughness = lerp( 0.12f, 0.24f, smoothstep( 0.0f, DETAIL_FADE_END, viewDistance ) );
	const float3 halfDir = normalize( viewDir + sunDir );
	const float NdotH = saturate( dot( normal, halfDir ) );
	const float alpha2 = roughness * roughness * roughness * roughness;
	const float denominator = NdotH * NdotH * ( alpha2 - 1.0f ) + 1.0f;
	const float sunFresnel = WATER_F0 + ( 1.0f - WATER_F0 ) * pow( 1.0f - saturate( dot( viewDir, halfDir ) ), 5.0f );
	const float highlight = alpha2 / ( denominator * denominator ) * 0.25f * sunFresnel * NdotL / max( NdotV, 0.1f );

	// Light that went into the water and came back out, strongest when looking
	// through a wave towards the sun.
	const float backLight = pow( saturate( dot( viewDir, -sunDir ) * 0.5f + 0.5f ), 3.0f );
	const float3 scatter = WATER_SCATTER_COLOR * ( skyColor + sunColor * ( 0.35f * saturate( sunDir.z ) + 0.65f * backLight ) );

	const float3 foamColor = FOAM_COLOR * ( skyColor + sunColor * NdotL ) * 0.55f;

	float3 color = lerp( scatter, reflection, fresnel ) + sunColor * min( highlight, 64.0f );
	color = lerp( color, foamColor, foam ) * c_brightness;

	const float opacity = saturate( max( lerp( c_opacity, 1.0f, fresnel ), foam ) );

	if ( c_drawMode == DRAWMODE_NORMALS )
		return float4( normal * 0.5f + 0.5f, 1.0f );
	if ( c_drawMode == DRAWMODE_WAVEDATA )
		return float4( waveParams, input.waveEnabled * 0.25f, 1.0f );
	if ( c_drawMode == DRAWMODE_LOD )
		return float4( input.lod == 0.0f || input.lod == 3.0f, input.lod == 1.0f || input.lod == 3.0f, input.lod == 2.0f, 1.0f );

	return float4( max( color, 0.0f ), opacity );
}
