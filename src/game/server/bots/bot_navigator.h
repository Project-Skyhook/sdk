//=============================================================================//
//
// Purpose: Hybrid Detour NavMesh + Predictive Context-Steering & Retail
//          AutoPlayer Stuck-Escape Locomotion Controller
//
//=============================================================================//
#ifndef SKYHOOK_BOT_NAVIGATOR_H
#define SKYHOOK_BOT_NAVIGATOR_H
#pragma once

#include "bot_defs.h"
#include "game/server/detour_impl.h"

class CPlayer;

extern ConVar autoplayer_pathfinding_make_safe_paths_probability;

namespace SkyhookBots
{
	class CBotNavigator
	{
	public:
		CBotNavigator();
		~CBotNavigator();

		void Reset();
		bool EnsureNavMeshReady();

		bool FindPath(const Vector3D& start, const Vector3D& end,
			Vector3D* outWaypoints, bool* outIsJump, int maxWaypoints, int& outCount,
			bool* outPartial = nullptr);

		bool FindSafePath(const Vector3D& start, const Vector3D& end,
			const Vector3D* pAvoidThreatPos,
			Vector3D* outWaypoints, bool* outIsJump, int maxWaypoints, int& outCount,
			bool* outPartial = nullptr);

		bool FindRandomReachablePoint(const Vector3D& origin, float minDist, float maxDist, Vector3D& outPoint);
		bool SnapToNearestNavPoint(const Vector3D& origin, Vector3D& outPoint);

		// Advances bot along path toward goalPos using Detour NavMesh + 12-ray predictive
		// context steering + corridor validation + retail StuckEscapeProcedure + Apex movement tech.
		// Returns true if within arrivalDist of goalPos.
		bool UpdateLocomotion(CPlayer* pPlayer, BotState_t& state, const Vector3D& goalPos,
			float arrivalDist, bool allowSprint, bool canRepathThisTick, float curTime, float dt,
			float& outForward, float& outSide, int& outButtons, QAngle& outMoveLookAngles,
			const Vector3D* pAvoidThreatPos = nullptr);

	private:
		dtNavMeshQuery m_navQuery;
		dtQueryFilter m_navFilter;
		const dtNavMesh* m_attachedNavMesh;
		bool m_queryInitialized;
	};
}

#endif // SKYHOOK_BOT_NAVIGATOR_H
