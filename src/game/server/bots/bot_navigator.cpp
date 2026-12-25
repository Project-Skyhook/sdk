//=============================================================================//
//
// Purpose: Detour NavMesh pathfinding and locomotion controller for Skyhook Bots
//
//=============================================================================//
#include "core/stdafx.h"
#include "bot_navigator.h"
#include "game/server/player.h"
#include "engine/enginetrace.h"
#include "public/bspflags.h"
#include "public/const.h"

#include <cmath>
#include <cstdlib>

namespace SkyhookBots
{
	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;
		constexpr float kDegToRad = kPi / 180.0f;

		bool IsObstacleAhead(const Vector3D& origin, float yawDeg, float checkDist, float heightOffset)
		{
			if (!g_pEngineTraceServer)
				return false;

			const float rad = yawDeg * kDegToRad;
			const Vector3D dir(cosf(rad), sinf(rad), 0.0f);
			const Vector3D start(origin.x, origin.y, origin.z + heightOffset);
			const Vector3D end(start.x + dir.x * checkDist, start.y + dir.y * checkDist, start.z);

			Ray_t ray(start, end);
			trace_t tr{};
			g_pEngineTraceServer->TraceRay(ray, TRACE_MASK_PLAYERSOLID_BRUSHONLY, &tr);
			return tr.fraction < 0.95f;
		}
	}

	CBotNavigator::CBotNavigator()
		: m_attachedNavMesh(nullptr)
		, m_queryInitialized(false)
	{
		m_navFilter.setIncludeFlags(DT_POLYFLAGS_ALL);
		m_navFilter.setExcludeFlags(DT_POLYFLAGS_DISABLED);
	}

	CBotNavigator::~CBotNavigator()
	{
		Reset();
	}

	void CBotNavigator::Reset()
	{
		m_attachedNavMesh = nullptr;
		m_queryInitialized = false;
	}

	bool CBotNavigator::EnsureNavMeshReady()
	{
		if (!g_navMeshArray)
			return false;

		const dtNavMesh* const nav = Detour_GetNavMeshByType(NAVMESH_SMALL);
		if (!nav)
		{
			m_attachedNavMesh = nullptr;
			m_queryInitialized = false;
			return false;
		}

		if (nav != m_attachedNavMesh || !m_queryInitialized)
		{
			if (dtStatusFailed(m_navQuery.init(nav, 2048)))
			{
				m_attachedNavMesh = nullptr;
				m_queryInitialized = false;
				return false;
			}
			m_attachedNavMesh = nav;
			m_queryInitialized = true;
		}

		return true;
	}

	bool CBotNavigator::FindPath(const Vector3D& start, const Vector3D& end,
		Vector3D* outWaypoints, int maxWaypoints, int& outCount)
	{
		outCount = 0;
		if (!outWaypoints || maxWaypoints <= 0 || !EnsureNavMeshReady())
			return false;

		const rdVec3D startRd(start.x, start.y, start.z);
		const rdVec3D endRd(end.x, end.y, end.z);
		const rdVec3D extentsSmall(160.0f, 160.0f, 256.0f);
		const rdVec3D extentsWide(512.0f, 512.0f, 512.0f);

		dtPolyRef startRef = 0;
		dtPolyRef endRef = 0;
		rdVec3D nearestStart{};
		rdVec3D nearestEnd{};

		if (dtStatusFailed(m_navQuery.findNearestPoly(&startRd, &extentsSmall, &m_navFilter, &startRef, &nearestStart)) || !startRef)
		{
			if (dtStatusFailed(m_navQuery.findNearestPoly(&startRd, &extentsWide, &m_navFilter, &startRef, &nearestStart)) || !startRef)
				return false;
		}

		if (dtStatusFailed(m_navQuery.findNearestPoly(&endRd, &extentsSmall, &m_navFilter, &endRef, &nearestEnd)) || !endRef)
		{
			if (dtStatusFailed(m_navQuery.findNearestPoly(&endRd, &extentsWide, &m_navFilter, &endRef, &nearestEnd)) || !endRef)
				return false;
		}

		constexpr int kMaxPolys = 256;
		dtPolyRef polyPath[kMaxPolys];
		unsigned char jumpTypes[kMaxPolys];
		int polyCount = 0;

		const dtStatus pathStatus = m_navQuery.findPath(
			startRef, endRef, &nearestStart, &nearestEnd,
			&m_navFilter, polyPath, jumpTypes, &polyCount, kMaxPolys);

		if (dtStatusFailed(pathStatus) || polyCount <= 0)
			return false;

		rdVec3D straightPts[kMaxBotWaypoints];
		unsigned char straightFlags[kMaxBotWaypoints];
		dtPolyRef straightRefs[kMaxBotWaypoints];
		unsigned char straightJumps[kMaxBotWaypoints];
		int straightCount = 0;

		const int cap = (maxWaypoints < kMaxBotWaypoints) ? maxWaypoints : kMaxBotWaypoints;
		const dtStatus straightStatus = m_navQuery.findStraightPath(
			&nearestStart, &nearestEnd,
			polyPath, jumpTypes, polyCount,
			straightPts, straightFlags, straightRefs, straightJumps,
			&straightCount, cap, 0, 0);

		if (dtStatusFailed(straightStatus) || straightCount <= 0)
		{
			outWaypoints[0] = Vector3D(nearestEnd.x, nearestEnd.y, nearestEnd.z);
			outCount = 1;
			return true;
		}

		for (int i = 0; i < straightCount; ++i)
		{
			outWaypoints[i] = Vector3D(straightPts[i].x, straightPts[i].y, straightPts[i].z);
		}
		outCount = straightCount;
		return true;
	}

	bool CBotNavigator::FindRandomReachablePoint(const Vector3D& origin, float minDist, float maxDist, Vector3D& outPoint)
	{
		if (!EnsureNavMeshReady())
			return false;

		const rdVec3D extents(384.0f, 384.0f, 384.0f);
		for (int attempt = 0; attempt < 8; ++attempt)
		{
			const float angle = (static_cast<float>(rand()) / static_cast<float>(RAND_MAX)) * 2.0f * kPi;
			const float dist = minDist + (static_cast<float>(rand()) / static_cast<float>(RAND_MAX)) * (maxDist - minDist);

			const rdVec3D probe(
				origin.x + cosf(angle) * dist,
				origin.y + sinf(angle) * dist,
				origin.z);

			dtPolyRef ref = 0;
			rdVec3D nearest{};
			if (dtStatusSucceed(m_navQuery.findNearestPoly(&probe, &extents, &m_navFilter, &ref, &nearest)) && ref)
			{
				const float dx = nearest.x - origin.x;
				const float dy = nearest.y - origin.y;
				if ((dx * dx + dy * dy) >= (minDist * minDist * 0.25f))
				{
					outPoint = Vector3D(nearest.x, nearest.y, nearest.z);
					return true;
				}
			}
		}

		return false;
	}

	bool CBotNavigator::UpdateLocomotion(CPlayer* pPlayer, BotState_t& state, const Vector3D& goalPos,
		float arrivalDist, bool allowSprint, bool canRepathThisTick, float curTime, float /*dt*/,
		float& outForward, float& outSide, int& outButtons, QAngle& outMoveLookAngles)
	{
		outForward = 0.0f;
		outSide = 0.0f;

		const Vector3D origin = pPlayer->GetAbsOrigin();
		const Vector3D toFinal = goalPos - origin;
		const float finalDist2D = sqrtf(toFinal.x * toFinal.x + toFinal.y * toFinal.y);
		const float finalDistZ = fabsf(toFinal.z);

		if (finalDist2D <= arrivalDist && finalDistZ <= 96.0f)
		{
			outMoveLookAngles = VectorToAngles(toFinal);
			return true;
		}

		// Recompute NavMesh path when expired, empty, or goal shifted significantly
		const float goalMovedSqr = (goalPos - state.pathGoal).LengthSqr();
		const bool needRepath = (state.waypointCount <= 0) ||
			(state.currentWaypoint >= state.waypointCount) ||
			(curTime >= state.nextRepathTime) ||
			(goalMovedSqr > (160.0f * 160.0f));

		if (needRepath && canRepathThisTick)
		{
			int count = 0;
			if (FindPath(origin, goalPos, state.waypoints, kMaxBotWaypoints, count) && count > 0)
			{
				state.waypointCount = count;
				state.currentWaypoint = (count > 1) ? 1 : 0;
				state.pathGoal = goalPos;
			}
			else
			{
				// Graceful direct-steering fallback if map spot is off-navmesh
				state.waypoints[0] = goalPos;
				state.waypointCount = 1;
				state.currentWaypoint = 0;
				state.pathGoal = goalPos;
			}
			state.nextRepathTime = curTime + 0.55f + state.rngSeed * 0.25f;
		}

		// Advance waypoints as we reach them
		while (state.currentWaypoint < state.waypointCount)
		{
			const Vector3D wpDelta = state.waypoints[state.currentWaypoint] - origin;
			const float wpDist2D = sqrtf(wpDelta.x * wpDelta.x + wpDelta.y * wpDelta.y);
			if (wpDist2D < 52.0f && fabsf(wpDelta.z) < 84.0f)
			{
				++state.currentWaypoint;
			}
			else
			{
				break;
			}
		}

		const Vector3D moveTarget = (state.currentWaypoint < state.waypointCount)
			? state.waypoints[state.currentWaypoint]
			: goalPos;

		const Vector3D moveDelta = moveTarget - origin;
		const QAngle moveAngles = VectorToAngles(moveDelta);
		outMoveLookAngles = QAngle(Clamp(moveAngles.x * 0.35f, -25.0f, 25.0f), moveAngles.y, 0.0f);

		// Convert desired world direction into local forward/side relative to current view yaw
		const float desiredYawRad = moveAngles.y * kDegToRad;
		const float viewYawRad = state.viewAngles.y * kDegToRad;
		const float relYaw = desiredYawRad - viewYawRad;

		outForward = cosf(relYaw);
		outSide = -sinf(relYaw); // Source/Respawn +sidemove is right

		// Normalize movement stick vector
		const float mag = sqrtf(outForward * outForward + outSide * outSide);
		if (mag > 0.01f)
		{
			outForward /= mag;
			outSide /= mag;
		}

		if (outForward > 0.25f) outButtons |= BOT_IN_FORWARD;
		else if (outForward < -0.25f) outButtons |= BOT_IN_BACK;
		if (outSide > 0.25f) outButtons |= BOT_IN_MOVERIGHT;
		else if (outSide < -0.25f) outButtons |= BOT_IN_MOVELEFT;

		// Sprint when moving mostly forward on medium/long runs
		if (allowSprint && outForward > 0.7f && finalDist2D > 160.0f)
		{
			outButtons |= BOT_IN_SPEED;

			// Periodic apex slide-jump momentum when sprinting downhill/flat
			const float speed2D = sqrtf(pPlayer->GetAbsVelocity().x * pPlayer->GetAbsVelocity().x +
				pPlayer->GetAbsVelocity().y * pPlayer->GetAbsVelocity().y);
			if (speed2D > 250.0f && curTime >= state.nextSlideTime && (pPlayer->GetFlags() & BOT_FL_ONGROUND))
			{
				state.slideUntilTime = curTime + 0.45f;
				state.nextSlideTime = curTime + 3.2f + state.rngSeed * 2.4f;
			}
		}

		if (curTime < state.slideUntilTime)
		{
			outButtons |= BOT_IN_DUCK;
		}

		// Stuck detection & obstacle recovery (jump/mantle, door open, sidestep, repath)
		const float progressDist = (origin - state.lastProgressPos).Length();
		if (progressDist > 36.0f)
		{
			state.lastProgressPos = origin;
			state.lastProgressTime = curTime;
		}
		else if ((curTime - state.lastProgressTime) > 0.65f)
		{
			const bool lowBlocked = IsObstacleAhead(origin, moveAngles.y, 64.0f, 22.0f);
			const bool midBlocked = IsObstacleAhead(origin, moveAngles.y, 64.0f, 52.0f);

			if (lowBlocked && !midBlocked)
			{
				// Low ledge / railing / mantleable cover -> jump!
				state.jumpUntilTime = curTime + 0.22f;
			}
			else if (midBlocked)
			{
				// Possibly a closed door or wall -> tap USE for door, jump, and strafe around
				state.doorUseUntil = curTime + 0.15f;
				state.jumpUntilTime = curTime + 0.20f;
				state.unstuckStrafeUntil = curTime + 0.55f;
				state.unstuckStrafeDir = -state.unstuckStrafeDir;
				state.nextRepathTime = curTime; // Force repath
			}
			else
			{
				state.jumpUntilTime = curTime + 0.20f;
				state.nextRepathTime = curTime;
			}

			state.lastProgressTime = curTime;
			state.lastProgressPos = origin;
		}

		// Proactive climb if next waypoint is meaningfully higher
		if (moveDelta.z > 28.0f && sqrtf(moveDelta.x * moveDelta.x + moveDelta.y * moveDelta.y) < 110.0f)
		{
			state.jumpUntilTime = curTime + 0.22f;
		}

		if (curTime < state.jumpUntilTime)
			outButtons |= BOT_IN_JUMP;

		if (curTime < state.doorUseUntil)
			outButtons |= BOT_IN_USE;

		if (curTime < state.unstuckStrafeUntil)
		{
			outSide = state.unstuckStrafeDir;
			outButtons |= (state.unstuckStrafeDir > 0.0f) ? BOT_IN_MOVERIGHT : BOT_IN_MOVELEFT;
		}

		return false;
	}
}
