//=============================================================================//
//
// Purpose: turns the inverse FFT result into wave heights
//
//=============================================================================//
#include "fft_common.hlsli"

Texture2D<float2> g_input : register( t120 );
RWTexture2D<float4> g_displacement : register( u6 );

[numthreads( 16, 16, 1 )]
void main( uint3 id : SV_DispatchThreadID )
{
	// Undo the shift caused by having the zero frequency in the center.
	const float shift = ( ( id.x + id.y ) & 1 ) ? -1.0f : 1.0f;
	const float height = shift * g_input.Load( int3( id.xy, 0 ) ).x / float( c_N * c_N );

	g_displacement[id.xy] = height.xxxx;
}
