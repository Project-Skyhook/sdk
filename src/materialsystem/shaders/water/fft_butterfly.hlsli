//=============================================================================//
//
// Purpose: 1D inverse FFT over a full row or column, one thread group each
//
// Define FFT_AXIS as 'xy' for the horizontal, and 'yx' for the vertical pass.
//
//=============================================================================//

// Keep in sync with 'WATERSIM_SIZE' and 'WATERSIM_STAGES' in watersim.h.
#define FFT_SIZE 256
#define FFT_STAGES 8

Texture2D<float4> g_butterfly : register( t120 );	// twiddle.xy, index a, index b
Texture2D<float2> g_input : register( t121 );

RWTexture2D<float2> g_output : register( u6 );

groupshared float2 g_line[2][FFT_SIZE];

float2 ComplexMul( const float2 a, const float2 b )
{
	return float2( a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x );
}

[numthreads( FFT_SIZE, 1, 1 )]
void main( uint3 id : SV_DispatchThreadID )
{
	g_line[0][id.x] = g_input.Load( int3( id.FFT_AXIS, 0 ) );
	GroupMemoryBarrierWithGroupSync();

	[unroll]
	for ( uint stage = 0; stage < FFT_STAGES; stage++ )
	{
		const uint src = stage & 1;

		const float4 wing = g_butterfly.Load( int3( stage, id.x, 0 ) );
		const float2 a = g_line[src][uint( wing.z )];
		const float2 b = g_line[src][uint( wing.w )];

		g_line[src ^ 1][id.x] = a + ComplexMul( wing.xy, b );
		GroupMemoryBarrierWithGroupSync();
	}

	g_output[id.FFT_AXIS] = g_line[FFT_STAGES & 1][id.x];
}
