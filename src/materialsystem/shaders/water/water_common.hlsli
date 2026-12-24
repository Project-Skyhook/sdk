//=============================================================================//
//
// Purpose: shared declarations for drawing the water surface
//
//=============================================================================//
#ifndef WATER_COMMON_HLSLI
#define WATER_COMMON_HLSLI

static const float TWO_PI = 6.28318531f;

// The game's own camera buffer, which is left bound while drawing. Only the
// members up to the sun are declared.
cbuffer CBufCommonPerCamera : register( b2 )
{
	float c_gameTime;
	float3 c_gameCameraOrigin;
	row_major float4x4 c_cameraRelativeToClip;
	int c_frameNum;
	float3 c_cameraOriginPrevFrame;
	row_major float4x4 c_cameraRelativeToClipPrevFrame;
	float4 c_clipPlane;
	float4 c_fogParams[5];
	float3 c_skyColor;
	float c_shadowBleedFudge;
	float c_envMapLightScale;
	float3 c_sunColor;
	float3 c_sunDir;
	float c_minShadowVariance;
};

// Keep in sync with 'WaterFrameCB_s' in waterrender.cpp.
cbuffer WaterFrameCB : register( b12 )
{
	row_major float4x4 c_relativeToClip;	// used if the game's camera buffer isn't bound

	float3 c_cameraOrigin;
	float c_curTime;

	float c_waveSpeed;
	float c_invWaveScale;
	float c_framePad0;
	float c_simUVScale;

	float c_displaceFadeStartSqr;
	float c_displaceFadeEndSqr;
	float c_waveHeight;
	float c_shoreWaveHeight;

	float c_opacity;
	float c_brightness;
	uint c_useGameCamera;
	uint c_useGameLight;

	uint c_drawMode;
	float3 c_framePad1;
};

// Keep in sync with 'WaterDrawCB_s' in waterrender.cpp.
cbuffer WaterDrawCB : register( b13 )
{
	uint c_gridSize;
	uint c_firstInstance;
	uint2 c_drawPad;
};

SamplerState g_wrapSampler : register( s14 );
SamplerState g_clampSampler : register( s15 );

struct VSOutput
{
	float4 position : SV_Position;
	float3 worldPos : TEXCOORD0;
	float2 waveUV : TEXCOORD1;
	nointerpolation float waveEnabled : TEXCOORD2;
	nointerpolation float lod : TEXCOORD3;
};

struct ShoreWave_s
{
	float height;
	float foam;
};

// The baked wave data holds the travel direction in red, and strength in green.
float2 WaveDirection( const float encoded )
{
	float s, c;
	sincos( encoded * TWO_PI, s, c );

	return float2( c, s );
}

// Waves that roll in towards the shore. The phase matches the engine's own
// helper, so anything timed against that one lines up with the surface.
ShoreWave_s EvaluateShoreWave( const float2 worldPos, const float2 direction, const float strength )
{
	const float across = direction.y * worldPos.x - direction.x * worldPos.y;

	// Bend the wave fronts so they aren't perfectly straight.
	const float bend = sin( across * 0.0016f + c_curTime * 0.11f ) * 140.0f
		+ sin( across * 0.0041f - c_curTime * 0.17f ) * 45.0f;

	const float travel = c_curTime * c_waveSpeed - dot( direction, worldPos ) + bend;
	const float phase = frac( travel * c_invWaveScale );

	const float swell = cos( ( phase + 0.5f ) * TWO_PI ) * 4.0f - 4.0f;

	// Steep front, long back.
	const float crest = smoothstep( 0.36f, 0.5f, phase ) * ( 1.0f - smoothstep( 0.5f, 0.82f, phase ) );
	const float variation = 0.65f + 0.35f * sin( across * 0.0009f + c_curTime * 0.27f );

	ShoreWave_s wave;
	wave.height = strength * ( swell + crest * variation * c_shoreWaveHeight );
	wave.foam = strength * variation * smoothstep( 0.43f, 0.5f, phase ) * ( 1.0f - smoothstep( 0.5f, 0.68f, phase ) );

	return wave;
}

float DisplacementFade( const float3 relativePos )
{
	return 1.0f - smoothstep( c_displaceFadeStartSqr, c_displaceFadeEndSqr, dot( relativePos, relativePos ) );
}

#endif // WATER_COMMON_HLSLI
