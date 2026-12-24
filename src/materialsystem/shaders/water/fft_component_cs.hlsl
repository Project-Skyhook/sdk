//=============================================================================//
//
// Purpose: advances the wave spectrum to the current time
//
//=============================================================================//
#include "fft_common.hlsli"

Texture2D<float4> g_h0k : register( t120 );
Texture2D<float4> g_h0MinusK : register( t121 );

RWTexture2D<float2> g_component : register( u6 );

float2 ComplexMul( const float2 a, const float2 b )
{
	return float2( a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x );
}

[numthreads( 16, 16, 1 )]
void main( uint3 id : SV_DispatchThreadID )
{
	// Deep water dispersion, the retail shader runs it at twice the rate.
	const float phase = 2.0f * sqrt( GRAVITY * WaveLength( WaveVector( id.xy ) ) ) * c_time;

	float s, c;
	sincos( phase, s, c );

	const int3 texel = int3( id.xy, 0 );
	const float2 h0k = g_h0k.Load( texel ).xy;
	const float2 h0MinusKConj = g_h0MinusK.Load( texel ).xy * float2( 1.0f, -1.0f );

	g_component[id.xy] = ComplexMul( h0k, float2( c, s ) ) + ComplexMul( h0MinusKConj, float2( c, -s ) );
}
