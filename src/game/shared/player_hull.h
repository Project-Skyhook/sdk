#pragma once

#include "mathlib/vector.h"

// The engine fills in the pose and field offsets when it loads the class settings
// Resolve the addresses once and read the current layout at use time
struct PlayerHullLayout
{
	const unsigned* stand = nullptr;
	const unsigned* duck = nullptr;
	const unsigned* mins = nullptr;
	const unsigned* maxs = nullptr;
	const unsigned* view = nullptr;

	static CMemory FindClassSettingsRefresh()
	{
		return Module_FindPattern(g_GameDll,
			"40 53 57 41 54 48 83 EC 40 44 8B 05 ?? ?? ?? ?? 48 8B F9 8B 05 ?? ?? ?? ?? 8B 15 ?? ?? ?? ?? 48 8B 99 08 5F 00 00 "
			"48 89 74 24 70 4E 8D 0C 00 4C 89 74 24 38 4C 8D 14 02 4C 89 7C 24 30 8B 05");
	}

	void Resolve(const CMemory refresh, const CMemory viewHeightLoad)
	{
		if (!refresh || !viewHeightLoad)
			return;

		// Loads of hull_min, standing pose, hull_max and crouching pose.
		const CMemory bounds = refresh.Offset(9);

		bounds.ResolveRelativeAddress(3, 7).GetPtr(mins);
		bounds.Offset(10).ResolveRelativeAddress(2, 6).GetPtr(stand);
		bounds.Offset(16).ResolveRelativeAddress(2, 6).GetPtr(maxs);
		bounds.Offset(52).ResolveRelativeAddress(2, 6).GetPtr(duck);
		viewHeightLoad.ResolveRelativeAddress(2, 6).GetPtr(view);
	}

	bool Ready(const unsigned char* settings) const
	{
		return settings && view && *stand != *duck && *mins != *maxs;
	}

	const Vector3D& Read(const unsigned char* settings, const unsigned* pose, const unsigned* field) const
	{
		return *reinterpret_cast<const Vector3D*>(settings + *pose + *field);
	}

	float Scale(const unsigned char* settings, const Vector3D& standMax) const
	{
		if (!Ready(settings))
			return 1.0f;

		const float width = Read(settings, stand, maxs).x;
		return width > 0.0f && standMax.x > 0.0f ? standMax.x / width : 1.0f;
	}

	void AdjustEyeHeight(const unsigned char* settings, const Vector3D& standMax, float fraction, float& height) const
	{
		const float scale = Scale(settings, standMax);
		if (scale == 1.0f)
			return;

		// Movement interpolates the unscaled eye heights but already applies
		// the half duck displacement using the scaled collision hulls.
		const float up = Read(settings, stand, view).z;
		const float down = Read(settings, duck, view).z;
		height += (scale - 1.0f) * (up + (down - up) * fraction);
	}
};

template <typename T>
struct PlayerMovementContext
{
	void* vtable;
	T* player;
};
