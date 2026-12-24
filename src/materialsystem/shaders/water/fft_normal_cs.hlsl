//=============================================================================//
//
// Purpose: derives the surface normals from the wave heights
//
//=============================================================================//
#include "fft_common.hlsli"

Texture2D<float4> g_displacement : register( t120 );
RWTexture2D<float4> g_normal : register( u6 );

[numthreads( 16, 16, 1 )]
void main( uint3 id : SV_DispatchThreadID )
{
	const uint2 next = ( id.xy + 1 ) % c_N;

	const float h = g_displacement.Load( int3( id.xy, 0 ) ).x;
	const float hx = g_displacement.Load( int3( next.x, id.y, 0 ) ).x;
	const float hy = g_displacement.Load( int3( id.x, next.y, 0 ) ).x;

	g_normal[id.xy] = float4( normalize( float3( ( h - hx ) * c_amplitude, ( h - hy ) * c_amplitude, c_pixSeparation ) ), 0.0f );
}
