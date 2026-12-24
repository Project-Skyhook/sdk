//=============================================================================//
//
// Purpose: builds the initial wave spectrum, only has to run once
//
//=============================================================================//
#include "fft_common.hlsli"

Texture2D<float> g_noise0 : register( t120 );
Texture2D<float> g_noise1 : register( t121 );
Texture2D<float> g_noise2 : register( t122 );
Texture2D<float> g_noise3 : register( t123 );

RWTexture2D<float4> g_h0k : register( u6 );
RWTexture2D<float4> g_h0MinusK : register( u7 );

static const float MAX_WAVE_AMPLITUDE = 4000.0f;
static const float SMALL_WAVE_DAMPING = 1.0f / 2000.0f;

float2 GaussianPair( const float angleNoise, const float radiusNoise )
{
	const float angle = clamp( angleNoise, 0.001f, 1.0f ) * TWO_PI;
	const float radius = sqrt( -2.0f * log( clamp( radiusNoise, 0.001f, 1.0f ) ) );

	return radius * float2( cos( angle ), sin( angle ) );
}

[numthreads( 16, 16, 1 )]
void main( uint3 id : SV_DispatchThreadID )
{
	const float2 k = WaveVector( id.xy );
	const float kLen = WaveLength( k );
	const float2 kDir = k / kLen;

	// Phillips spectrum, the direction term is to the 6th power which keeps
	// the waves tightly aligned with the wind.
	const float largestWave = c_windSpeed * c_windSpeed / GRAVITY;
	const float smallestWave = largestWave * SMALL_WAVE_DAMPING;

	const float k2 = kLen * kLen;
	const float alignment = dot( kDir, normalize( c_windDirection ) );
	const float alignment2 = alignment * alignment;

	const float phillips = c_amplitude / ( k2 * k2 )
		* alignment2 * alignment2 * alignment2
		* exp( -1.0f / ( k2 * largestWave * largestWave ) )
		* exp( -k2 * smallestWave * smallestWave );

	// The direction term is even, so this holds for both k and -k.
	const float amplitude = min( sqrt( phillips ) * sqrt( 0.5f ), MAX_WAVE_AMPLITUDE );

	const int3 texel = int3( id.xy, 0 );

	g_h0k[id.xy] = float4( amplitude * GaussianPair( g_noise0.Load( texel ), g_noise1.Load( texel ) ), 0.0f, 1.0f );
	g_h0MinusK[id.xy] = float4( amplitude * GaussianPair( g_noise2.Load( texel ), g_noise3.Load( texel ) ), 0.0f, 1.0f );
}
