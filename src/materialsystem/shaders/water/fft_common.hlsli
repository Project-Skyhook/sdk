//=============================================================================//
//
// Purpose: shared declarations for the FFT water simulation passes
//
//=============================================================================//
#ifndef FFT_COMMON_HLSLI
#define FFT_COMMON_HLSLI

static const float TWO_PI = 6.28318531f;
static const float GRAVITY = 9.81f;

// Keep in sync with 'WaterSimStaticCB_s' in watersim.cpp.
cbuffer FFTStaticCB : register( b12 )
{
	float2 c_windDirection;
	float c_windSpeed;
	float c_amplitude;
	uint c_N;
	uint c_L;
	float c_pixSeparation;
	float c_staticPad;
};

// Keep in sync with 'WaterSimTimeCB_s' in watersim.cpp.
cbuffer FFTTimeCB : register( b13 )
{
	float3 c_timePad;
	float c_time;
};

// Texel index to wave vector, the zero frequency sits in the center.
float2 WaveVector( const uint2 id )
{
	return ( float2( id ) - 0.5f * float( c_N ) ) * TWO_PI / float( c_L );
}

float WaveLength( const float2 k )
{
	return max( length( k ), 0.00001f );
}

#endif // FFT_COMMON_HLSLI
