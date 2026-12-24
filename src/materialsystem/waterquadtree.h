//=============================================================================//
//
// Purpose: selects which water patches to draw, and at what level of detail
//
//=============================================================================//
#ifndef WATERQUADTREE_H
#define WATERQUADTREE_H

#define WATER_LOD_COUNT 4
#define WATER_LOD_GRID_SIZE 16

// A level is used up to this many times its half size away from the camera, keep
// in sync with 'shaders/water/water_vs.hlsl'.
#define WATER_LOD_RANGE_SCALE 8.0f

// How far the waves can move the surface from its rest height.
#define WATER_MAX_WAVE_UP 48.0f
#define WATER_MAX_WAVE_DOWN 24.0f

#define WATER_PATCH_HAS_WAVES 0x100

// Keep in sync with 'shaders/water/water_vs.hlsl'.
struct WaterPatchInstance_s
{
	float center[3];
	float halfSize;
	float uvMin[2];
	float uvScale;
	unsigned int flags;
};
static_assert(sizeof(WaterPatchInstance_s) == 32);

struct WaterFrustum_s
{
	// Planes face inwards. The depth planes are left out on purpose, as which one
	// is which depends on the projection.
	float planes[5][4];

	//-----------------------------------------------------------------------------
	// Purpose: extracts the planes from a world to clip matrix (clip = m * v)
	//-----------------------------------------------------------------------------
	void Init(const float m[4][4])
	{
		for (int i = 0; i < 4; i++)
		{
			planes[0][i] = m[3][i] + m[0][i];
			planes[1][i] = m[3][i] - m[0][i];
			planes[2][i] = m[3][i] + m[1][i];
			planes[3][i] = m[3][i] - m[1][i];
			planes[4][i] = m[3][i]; // In front of the camera.
		}
	}

	bool IsBoxOutside(const float mins[3], const float maxs[3]) const
	{
		for (const float(&plane)[4] : planes)
		{
			const float distance = plane[3]
				+ plane[0] * (plane[0] >= 0.0f ? maxs[0] : mins[0])
				+ plane[1] * (plane[1] >= 0.0f ? maxs[1] : mins[1])
				+ plane[2] * (plane[2] >= 0.0f ? maxs[2] : mins[2]);

			if (distance < 0.0f)
				return true;
		}

		return false;
	}
};

//-----------------------------------------------------------------------------
// Purpose: squared distance between a point and the water inside a square
//-----------------------------------------------------------------------------
inline float Water_DistanceSqr(const float center[3], const float halfSize, const float origin[3])
{
	const float x = (std::max)(fabsf(origin[0] - center[0]) - halfSize, 0.0f);
	const float y = (std::max)(fabsf(origin[1] - center[1]) - halfSize, 0.0f);
	const float z = origin[2] - center[2];

	return x * x + y * y + z * z;
}

//-----------------------------------------------------------------------------
// Purpose: adds the visible parts of a patch, splitting it up near the camera
// Input  : &patch -
//          lod - WATER_LOD_COUNT-1 for a root patch
//          &frustum -
//          origin -
//          &out -
//-----------------------------------------------------------------------------
inline void Water_SelectPatches(const WaterPatchInstance_s& patch, const unsigned int lod,
	const WaterFrustum_s& frustum, const float origin[3], std::vector<WaterPatchInstance_s>& out)
{
	const float mins[3] = { patch.center[0] - patch.halfSize, patch.center[1] - patch.halfSize, patch.center[2] - WATER_MAX_WAVE_DOWN };
	const float maxs[3] = { patch.center[0] + patch.halfSize, patch.center[1] + patch.halfSize, patch.center[2] + WATER_MAX_WAVE_UP };

	if (frustum.IsBoxOutside(mins, maxs))
		return;

	const float childHalfSize = patch.halfSize * 0.5f;
	const float childRange = childHalfSize * WATER_LOD_RANGE_SCALE;

	if (lod == 0 || Water_DistanceSqr(patch.center, patch.halfSize, origin) > childRange * childRange)
	{
		out.push_back(patch);
		out.back().flags |= lod;
		return;
	}

	for (int i = 0; i < 4; i++)
	{
		const int x = i & 1;
		const int y = i >> 1;

		WaterPatchInstance_s child = patch;

		child.center[0] += x ? childHalfSize : -childHalfSize;
		child.center[1] += y ? childHalfSize : -childHalfSize;
		child.halfSize = childHalfSize;
		child.uvScale = patch.uvScale * 0.5f;
		child.uvMin[0] += x * child.uvScale;
		child.uvMin[1] += y * child.uvScale;

		Water_SelectPatches(child, lod - 1, frustum, origin, out);
	}
}

#endif // WATERQUADTREE_H
