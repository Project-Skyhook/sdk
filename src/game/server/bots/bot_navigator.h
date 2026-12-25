//=============================================================================//
//
// Purpose: Detour NavMesh pathfinding and locomotion controller for Skyhook Bots
//
//=============================================================================//
#ifndef SKYHOOK_BOT_NAVIGATOR_H
#define SKYHOOK_BOT_NAVIGATOR_H
#pragma once

#include "bot_defs.h"
#include "game/server/detour_impl.h"

class CPlayer;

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
			Vector3D* outWaypoints, int maxWaypoints, int& outCount);

		bool FindRandomReachablePoint(const Vector3D& origin, float minDist, float maxDist, Vector3D& outPoint);

		// Advances bot along path toward goalPos, updating movement inputs & obstacle recovery.
		// Returns true if within arrivalDist of goalPos.
		bool UpdateLocomotion(CPlayer* pPlayer, BotState_t& state, const Vector3D& goalPos,
			float arrivalDist, bool allowSprint, bool canRepathThisTick, float curTime, float dt,
			float& outForward, float& outSide, int& outButtons, QAngle& outMoveLookAngles);

	private:
		dtNavMeshQuery m_navQuery;
		dtQueryFilter m_navFilter;
		const dtNavMesh* m_attachedNavMesh;
		bool m_queryInitialized;
	};
}

#endif // SKYHOOK_BOT_NAVIGATOR_H
