//=============================================================================//
//
// Purpose: Hybrid Detour NavMesh + Predictive 12-Ray Context Steering,
//          Retail r5-270 Corridor Tracking, StuckEscapeProcedure, Headroom
//          Crouch, Door Handling, Safe Paths, and Apex Movement Tech
//
//=============================================================================//
#include "core/stdafx.h"
#include "bot_navigator.h"
#include "game/server/player.h"
#include "game/server/util_server.h"
#include "engine/enginetrace.h"
#include "engine/server/server.h"
#include "public/bspflags.h"
#include "public/const.h"
#include "tier1/cvar.h"

#include <cmath>
#include <cstdlib>
#include <algorithm>

ConVar autoplayer_pathfinding_make_safe_paths_probability("autoplayer_pathfinding_make_safe_paths_probability", "0.70", FCVAR_RELEASE,
	"Probability that an AutoPlayer chooses a flanking/safe path around active threats.", true, 0.0f, true, 1.0f);

namespace SkyhookBots
{
	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;
		constexpr float kDegToRad = kPi / 180.0f;

		// Full Pilot/Human traverse bitmask (jump, vault, climb, drop-down, ledge, off-mesh links)
		constexpr unsigned int kBotPilotTraverseFlags = 0x0008013Fu;

		const char* ReadEntityClassnameSafe(IHandleEntity* pEnt)
		{
			if (!pEnt)
				return "";
			const char* cls = *reinterpret_cast<const char* const*>(
				reinterpret_cast<const uint8_t*>(pEnt) + 0x78);
			return (cls && cls[0]) ? cls : "";
		}

		bool IsDoorClassname(const char* cls)
		{
			if (!cls || !cls[0])
				return false;
			return (V_stristr(cls, "door") != nullptr);
		}

		// Ignores players (so bots see real walls, doors, bins & building props without bouncing off teammates)
		class CBotGeoTraceFilter : public CTraceFilter
		{
		public:
			explicit CBotGeoTraceFilter(const CPlayer* pSelf) : m_pSelf(pSelf) {}

			bool ShouldHitEntity(IHandleEntity* const pEntity, const int /*contentsMask*/) override
			{
				if (!pEntity)
					return false;
				if (reinterpret_cast<const void*>(pEntity) == reinterpret_cast<const void*>(m_pSelf))
					return false;
				const char* cls = ReadEntityClassnameSafe(pEntity);
				if (cls[0] && V_stricmp(cls, "player") == 0)
					return false;
				return true;
			}

			bool ShouldBlockTrace(trace_t* const /*pTrace*/) override
			{
				return true;
			}

		private:
			const CPlayer* m_pSelf;
		};

		float TraceGeoForward(const CPlayer* pBot, const Vector3D& origin, float yawDeg, float maxDist, float heightOffset,
			bool* outHitNonWorld = nullptr, Vector3D* outHitPos = nullptr, bool* outHitDoor = nullptr)
		{
			if (outHitNonWorld) *outHitNonWorld = false;
			if (outHitDoor) *outHitDoor = false;

			if (!g_pEngineTraceServer)
			{
				if (outHitPos)
				{
					const float rad = yawDeg * kDegToRad;
					*outHitPos = Vector3D(origin.x + cosf(rad) * maxDist, origin.y + sinf(rad) * maxDist, origin.z + heightOffset);
				}
				return maxDist;
			}

			const float rad = yawDeg * kDegToRad;
			const Vector3D dir(cosf(rad), sinf(rad), 0.0f);
			const Vector3D start(origin.x + dir.x * 14.0f, origin.y + dir.y * 14.0f, origin.z + heightOffset);
			const Vector3D end(start.x + dir.x * maxDist, start.y + dir.y * maxDist, start.z);

			Ray_t ray(start, end);
			trace_t tr{};
			CBotGeoTraceFilter filter(pBot);
			g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &filter, &tr);

			if (tr.fraction < 1.0f && tr.hit_entity != nullptr)
			{
				const char* cls = ReadEntityClassnameSafe(reinterpret_cast<IHandleEntity*>(tr.hit_entity));
				if (outHitNonWorld)
					*outHitNonWorld = true;
				if (outHitDoor && IsDoorClassname(cls))
					*outHitDoor = true;
			}

			const float hitDist = tr.fraction * maxDist;
			if (outHitPos)
				*outHitPos = start + dir * hitDist;

			return hitDist;
		}

		bool HasDirectGeoClearance(const CPlayer* pBot, const Vector3D& from, const Vector3D& to)
		{
			if (!g_pEngineTraceServer)
				return false;

			const Vector3D delta = to - from;
			const float dist2D = sqrtf(delta.x * delta.x + delta.y * delta.y);
			if (dist2D < 32.0f || dist2D > 620.0f || fabsf(delta.z) > 64.0f)
				return false;

			// Shoulder-width check (±15u) prevents clipping building doorframes or pillars when corner-cutting
			const Vector3D side(-delta.y / dist2D, delta.x / dist2D, 0.0f);
			CBotGeoTraceFilter filter(pBot);

			for (float lateral : { 0.0f, 15.0f, -15.0f })
			{
				for (float h : { 26.0f, 52.0f, 72.0f })
				{
					const Vector3D a(from.x + side.x * lateral, from.y + side.y * lateral, from.z + h);
					const Vector3D b(to.x + side.x * lateral, to.y + side.y * lateral, to.z + h);
					Ray_t ray(a, b);
					trace_t tr{};
					g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &filter, &tr);
					if (tr.fraction < 0.96f)
						return false;
				}
			}

			const Vector3D mid = (from + to) * 0.5f;
			Ray_t groundRay(mid + Vector3D(0.0f, 0.0f, 48.0f), mid - Vector3D(0.0f, 0.0f, 160.0f));
			trace_t gtr{};
			g_pEngineTraceServer->TraceRayFiltered(groundRay, TRACE_MASK_PLAYERSOLID, &filter, &gtr);
			if (gtr.fraction >= 0.98f)
				return false;

			return true;
		}

		bool ProbeGroundAhead(const CPlayer* pBot, const Vector3D& origin, float yawDeg, float distAhead, float& outSlopeZ)
		{
			outSlopeZ = 0.0f;
			if (!g_pEngineTraceServer)
				return true;

			const float rad = yawDeg * kDegToRad;
			const Vector3D top(origin.x + cosf(rad) * distAhead, origin.y + sinf(rad) * distAhead, origin.z + 54.0f);
			const Vector3D bot(top.x, top.y, origin.z - 220.0f);

			Ray_t ray(top, bot);
			trace_t tr{};
			CBotGeoTraceFilter filter(pBot);
			g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &filter, &tr);

			if (tr.fraction >= 0.99f)
				return false;

			const float hitZ = top.z + (bot.z - top.z) * tr.fraction;
			outSlopeZ = hitZ - origin.z;
			return true;
		}

		// Compute 2D perpendicular distance and Z deviation from segment [a -> b] (retail corridor tracking)
		void ComputeSegmentDeviation(const Vector3D& p, const Vector3D& a, const Vector3D& b,
			float& outLateralDist2D, float& outVerticalDist)
		{
			const float vx = b.x - a.x;
			const float vy = b.y - a.y;
			const float lenSq = vx * vx + vy * vy;

			float t = 0.0f;
			if (lenSq > 1.0f)
			{
				t = ((p.x - a.x) * vx + (p.y - a.y) * vy) / lenSq;
				t = Clamp(t, 0.0f, 1.0f);
			}

			const float cx = a.x + vx * t;
			const float cy = a.y + vy * t;
			const float cz = a.z + (b.z - a.z) * t;

			const float dx = p.x - cx;
			const float dy = p.y - cy;
			outLateralDist2D = sqrtf(dx * dx + dy * dy);
			outVerticalDist = fabsf(p.z - cz);
		}

		// Soft lateral repulsion from nearby teammates so squads never body-block doorways
		Vector3D ComputeTeammateSeparation(const CPlayer* pBot)
		{
			Vector3D sep(0.0f, 0.0f, 0.0f);
			if (!pBot || !g_ServerGlobalVariables)
				return sep;

			const int myTeam = pBot->GetTeamNum();
			if (myTeam <= 0)
				return sep;

			const int myEdict = pBot->GetEdict();
			const Vector3D myPos = pBot->GetAbsOrigin();
			const int maxClients = g_ServerGlobalVariables->maxClients;

			for (int i = 1; i <= maxClients; ++i)
			{
				if (i == myEdict)
					continue;
				CPlayer* pMate = UTIL_PlayerByIndex(i);
				if (!pMate || !pMate->IsConnected() || !pMate->IsAlive() || pMate->GetTeamNum() != myTeam)
					continue;

				const Vector3D diff = myPos - pMate->GetAbsOrigin();
				if (fabsf(diff.z) > 72.0f)
					continue;

				const float d2D = sqrtf(diff.x * diff.x + diff.y * diff.y);
				if (d2D > 1.0f && d2D < 72.0f)
				{
					const float strength = (72.0f - d2D) / 72.0f;
					sep.x += (diff.x / d2D) * strength;
					sep.y += (diff.y / d2D) * strength;
				}
			}
			return sep;
		}
	}

	CBotNavigator::CBotNavigator()
		: m_attachedNavMesh(nullptr)
		, m_queryInitialized(false)
	{
		m_navFilter.setIncludeFlags(DT_POLYFLAGS_ALL ^ DT_POLYFLAGS_DISABLED);
		m_navFilter.setExcludeFlags(0);
		m_navFilter.setTraverseFlags(kBotPilotTraverseFlags);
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

		const dtNavMesh* nav = Detour_GetNavMeshByType(NAVMESH_SMALL);
		if (!nav)
			nav = Detour_GetNavMeshByType(NAVMESH_MED_SHORT);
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

	bool CBotNavigator::SnapToNearestNavPoint(const Vector3D& origin, Vector3D& outPoint)
	{
		if (!EnsureNavMeshReady())
			return false;

		const rdVec3D probe(origin.x, origin.y, origin.z);
		// Tight vertical search first so we don't snap to a roof or basement floor
		static const rdVec3D kExtents[2] = {
			rdVec3D(192.0f, 192.0f, 140.0f),
			rdVec3D(420.0f, 420.0f, 320.0f),
		};
		for (int i = 0; i < 2; ++i)
		{
			dtPolyRef ref = 0;
			rdVec3D nearest{};
			if (dtStatusSucceed(m_navQuery.findNearestPoly(&probe, &kExtents[i], &m_navFilter, &ref, &nearest)) && ref)
			{
				outPoint = Vector3D(nearest.x, nearest.y, nearest.z);
				return true;
			}
		}
		return false;
	}

	bool CBotNavigator::FindPath(const Vector3D& start, const Vector3D& end,
		Vector3D* outWaypoints, bool* outIsJump, int maxWaypoints, int& outCount, bool* outPartial)
	{
		outCount = 0;
		if (outPartial) *outPartial = false;
		if (!outWaypoints || maxWaypoints <= 0 || !EnsureNavMeshReady())
			return false;

		const rdVec3D startRd(start.x, start.y, start.z);
		const rdVec3D endRd(end.x, end.y, end.z);
		const rdVec3D extentsTight(160.0f, 160.0f, 140.0f);
		const rdVec3D extentsMed(320.0f, 320.0f, 240.0f);
		const rdVec3D extentsWide(640.0f, 640.0f, 420.0f);

		dtPolyRef startRef = 0;
		dtPolyRef endRef = 0;
		rdVec3D nearestStart{};
		rdVec3D nearestEnd{};

		if (dtStatusFailed(m_navQuery.findNearestPoly(&startRd, &extentsTight, &m_navFilter, &startRef, &nearestStart)) || !startRef)
		{
			if (dtStatusFailed(m_navQuery.findNearestPoly(&startRd, &extentsMed, &m_navFilter, &startRef, &nearestStart)) || !startRef)
			{
				if (dtStatusFailed(m_navQuery.findNearestPoly(&startRd, &extentsWide, &m_navFilter, &startRef, &nearestStart)) || !startRef)
					return false;
			}
		}

		if (dtStatusFailed(m_navQuery.findNearestPoly(&endRd, &extentsTight, &m_navFilter, &endRef, &nearestEnd)) || !endRef)
		{
			if (dtStatusFailed(m_navQuery.findNearestPoly(&endRd, &extentsMed, &m_navFilter, &endRef, &nearestEnd)) || !endRef)
			{
				if (dtStatusFailed(m_navQuery.findNearestPoly(&endRd, &extentsWide, &m_navFilter, &endRef, &nearestEnd)) || !endRef)
					return false;
			}
		}

		// Retail getValidNavigationPosition check: reject end snaps on completely different floors (>260u Z off)
		if (fabsf(nearestEnd.z - end.z) > 260.0f)
		{
			if (outPartial) *outPartial = true;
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

		if (dtStatusDetail(pathStatus, DT_PARTIAL_RESULT) && outPartial)
			*outPartial = true;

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
			&straightCount, cap, kBotPilotTraverseFlags, DT_STRAIGHTPATH_CONTINUE_AFTER_JUMP);

		if (dtStatusFailed(straightStatus) || straightCount <= 0)
		{
			outWaypoints[0] = Vector3D(nearestEnd.x, nearestEnd.y, nearestEnd.z);
			if (outIsJump) outIsJump[0] = false;
			outCount = 1;
			return true;
		}

		for (int i = 0; i < straightCount; ++i)
		{
			outWaypoints[i] = Vector3D(straightPts[i].x, straightPts[i].y, straightPts[i].z);
			if (outIsJump)
				outIsJump[i] = (straightJumps[i] != DT_NULL_TRAVERSE_TYPE);
		}
		outCount = straightCount;

		// Retail isLastWaypointAtDestination2D check
		if (outPartial)
		{
			const Vector3D& lastWp = outWaypoints[straightCount - 1];
			const float endDist2D = (lastWp - end).Length2D();
			const float endDistZ = fabsf(lastWp.z - end.z);
			if (endDist2D > 280.0f || endDistZ > 180.0f)
				*outPartial = true;
		}

		return true;
	}

	bool CBotNavigator::FindSafePath(const Vector3D& start, const Vector3D& end,
		const Vector3D* pAvoidThreatPos,
		Vector3D* outWaypoints, bool* outIsJump, int maxWaypoints, int& outCount, bool* outPartial)
	{
		// Retail safe-path around antagonists: if direct line passes close to an active threat,
		// route via a perpendicular flank anchor snapped to NavMesh!
		if (pAvoidThreatPos && EnsureNavMeshReady() && maxWaypoints >= 8)
		{
			const Vector3D seg = end - start;
			const float segLen = seg.Length2D();
			if (segLen > 450.0f && segLen < 6000.0f)
			{
				float latDist = 0.0f, vertDist = 0.0f;
				ComputeSegmentDeviation(*pAvoidThreatPos, start, end, latDist, vertDist);
				if (latDist < 420.0f && vertDist < 300.0f)
				{
					Vector3D dir(seg.x / segLen, seg.y / segLen, 0.0f);
					Vector3D perp(-dir.y, dir.x, 0.0f);

					// Pick the side opposite the threat
					const Vector3D toThreat = *pAvoidThreatPos - start;
					const float sideDot = toThreat.x * perp.x + toThreat.y * perp.y;
					if (sideDot > 0.0f)
						perp = Vector3D(-perp.x, -perp.y, 0.0f);

					const Vector3D mid = (start + end) * 0.5f;
					Vector3D flankAnchor = mid + perp * 480.0f;
					Vector3D snappedFlank{};
					if (SnapToNearestNavPoint(flankAnchor, snappedFlank))
					{
						Vector3D leg1[kMaxBotWaypoints];
						bool leg1Jump[kMaxBotWaypoints];
						int c1 = 0;
						bool p1 = false;
						if (FindPath(start, snappedFlank, leg1, leg1Jump, maxWaypoints / 2, c1, &p1) && c1 > 0 && !p1)
						{
							Vector3D leg2[kMaxBotWaypoints];
							bool leg2Jump[kMaxBotWaypoints];
							int c2 = 0;
							bool p2 = false;
							if (FindPath(snappedFlank, end, leg2, leg2Jump, maxWaypoints - c1, c2, &p2) && c2 > 0)
							{
								int total = 0;
								for (int i = 0; i < c1 && total < maxWaypoints; ++i)
								{
									outWaypoints[total] = leg1[i];
									if (outIsJump) outIsJump[total] = leg1Jump[i];
									++total;
								}
								for (int i = (c2 > 1 ? 1 : 0); i < c2 && total < maxWaypoints; ++i)
								{
									outWaypoints[total] = leg2[i];
									if (outIsJump) outIsJump[total] = leg2Jump[i];
									++total;
								}
								outCount = total;
								if (outPartial) *outPartial = p2;
								return true;
							}
						}
					}
				}
			}
		}

		return FindPath(start, end, outWaypoints, outIsJump, maxWaypoints, outCount, outPartial);
	}

	bool CBotNavigator::FindRandomReachablePoint(const Vector3D& origin, float minDist, float maxDist, Vector3D& outPoint)
	{
		if (!EnsureNavMeshReady())
			return false;

		const rdVec3D extents(320.0f, 320.0f, 240.0f);
		for (int attempt = 0; attempt < 10; ++attempt)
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
				if ((dx * dx + dy * dy) >= (minDist * minDist * 0.25f) && fabsf(nearest.z - origin.z) < 320.0f)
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
		float& outForward, float& outSide, int& outButtons, QAngle& outMoveLookAngles,
		const Vector3D* pAvoidThreatPos)
	{
		outForward = 0.0f;
		outSide = 0.0f;

		const Vector3D origin = pPlayer->GetAbsOrigin();
		const Vector3D vel = pPlayer->GetAbsVelocity();
		const float speed2D = sqrtf(vel.x * vel.x + vel.y * vel.y);
		const bool onGround = (pPlayer->GetFlags() & BOT_FL_ONGROUND) != 0;

		const Vector3D toFinal = goalPos - origin;
		const float finalDist2D = sqrtf(toFinal.x * toFinal.x + toFinal.y * toFinal.y);
		const float finalDistZ = fabsf(toFinal.z);

		if (finalDist2D <= arrivalDist && finalDistZ <= 96.0f)
		{
			outMoveLookAngles = VectorToAngles(toFinal);
			state.consecutiveStuckCount = 0;
			state.inStuckEscape = false;
			state.outsideCorridorSince = -1.0f;
			state.wpNoProgressSince = -1.0f;
			return true;
		}

		// Record breadcrumb history when moving cleanly in open space (retail UseStuckOpenDoorLastClearPosition)
		if (onGround && speed2D > 65.0f && state.cachedCenterClear > 105.0f && !state.inStuckEscape)
		{
			state.RecordClearPosition(origin);
		}

		state.navMeshActive = EnsureNavMeshReady();

		// ---------------------------------------------------------------------
		// 1. Retail StuckEscapeProcedure Execution (when active)
		// ---------------------------------------------------------------------
		if (state.inStuckEscape)
		{
			const float escapeDist2D = (state.stuckEscapeTarget - origin).Length2D();
			if (escapeDist2D < 64.0f || curTime >= state.stuckEscapeUntil)
			{
				state.inStuckEscape = false;
				state.nextRepathTime = curTime; // Immediately repath around obstacle
				state.lastProgressPos = origin;
				state.lastProgressTime = curTime;
			}
		}

		// ---------------------------------------------------------------------
		// 2. Retail Corridor Deviation Validation (updateWaypointProgress)
		// ---------------------------------------------------------------------
		bool forceCorridorRepath = false;
		if (!state.inStuckEscape && state.waypointCount > 0 && state.currentWaypoint < state.waypointCount)
		{
			const Vector3D& curWp = state.waypoints[state.currentWaypoint];
			float latDev = 0.0f, vertDev = 0.0f;
			ComputeSegmentDeviation(origin, state.prevWaypointPos, curWp, latDev, vertDev);

			if (vertDev > 96.0f)
			{
				// Fell off a ledge/bridge or ended up on another floor!
				forceCorridorRepath = true;
			}
			else if (latDev > 165.0f)
			{
				if (state.outsideCorridorSince < 0.0f)
					state.outsideCorridorSince = curTime;
				else if ((curTime - state.outsideCorridorSince) > 0.55f)
					forceCorridorRepath = true;
			}
			else
			{
				state.outsideCorridorSince = -1.0f;
			}

			const float curWpDist2D = (curWp - origin).Length2D();
			if (curWpDist2D > state.lastWpDist2D + 135.0f)
			{
				forceCorridorRepath = true;
			}
			if (curWpDist2D < state.lastWpDist2D - 18.0f)
			{
				state.lastWpDist2D = curWpDist2D;
				state.wpNoProgressSince = curTime;
			}
			else if (state.wpNoProgressSince > 0.0f && (curTime - state.wpNoProgressSince) > 2.2f)
			{
				forceCorridorRepath = true;
			}
		}

		// ---------------------------------------------------------------------
		// 3. Macro Detour NavMesh Route Planning (with Safe-Path & Partial Check)
		// ---------------------------------------------------------------------
		const float goalMovedSqr = (goalPos - state.pathGoal).LengthSqr();
		const bool needRepath = !state.inStuckEscape && (
			forceCorridorRepath ||
			(state.waypointCount <= 0) ||
			(state.currentWaypoint >= state.waypointCount) ||
			(curTime >= state.nextRepathTime) ||
			(goalMovedSqr > (190.0f * 190.0f)));

		if (needRepath && (canRepathThisTick || state.waypointCount <= 0 || forceCorridorRepath))
		{
			state.outsideCorridorSince = -1.0f;
			state.lastPathFailed = false;
			state.lastPathPartial = false;

			if (finalDist2D < 460.0f && HasDirectGeoClearance(pPlayer, origin, goalPos))
			{
				state.waypoints[0] = goalPos;
				state.waypointIsJump[0] = false;
				state.waypointCount = 1;
				state.currentWaypoint = 0;
				state.prevWaypointPos = origin;
				state.pathGoal = goalPos;
			}
			else if (state.navMeshActive)
			{
				int count = 0;
				bool isPartial = false;
				const bool useSafePath = (pAvoidThreatPos != nullptr) &&
					(state.NextRand01() < autoplayer_pathfinding_make_safe_paths_probability.GetFloat());

				const bool found = useSafePath
					? FindSafePath(origin, goalPos, pAvoidThreatPos, state.waypoints, state.waypointIsJump, kMaxBotWaypoints, count, &isPartial)
					: FindPath(origin, goalPos, state.waypoints, state.waypointIsJump, kMaxBotWaypoints, count, &isPartial);

				if (found && count > 0)
				{
					state.waypointCount = count;
					state.currentWaypoint = (count > 1) ? 1 : 0;
					state.prevWaypointPos = origin;
					state.pathGoal = goalPos;
					state.lastPathPartial = isPartial;
				}
				else
				{
					state.lastPathFailed = true;
					Vector3D navEscape{};
					if (SnapToNearestNavPoint(origin, navEscape) && (navEscape - origin).Length2D() > 72.0f)
					{
						state.waypoints[0] = navEscape;
						state.waypointIsJump[0] = false;
						state.waypoints[1] = goalPos;
						state.waypointIsJump[1] = false;
						state.waypointCount = 2;
						state.currentWaypoint = 0;
					}
					else
					{
						state.waypoints[0] = goalPos;
						state.waypointIsJump[0] = false;
						state.waypointCount = 1;
						state.currentWaypoint = 0;
					}
					state.prevWaypointPos = origin;
					state.pathGoal = goalPos;
				}
			}
			else
			{
				// Map has no .nm NavMesh: drive cleanly using 12-ray predictive Context Steering
				state.waypoints[0] = goalPos;
				state.waypointIsJump[0] = false;
				state.waypointCount = 1;
				state.currentWaypoint = 0;
				state.prevWaypointPos = origin;
				state.pathGoal = goalPos;
			}

			state.lastWpDist2D = (state.waypoints[state.currentWaypoint] - origin).Length2D();
			state.wpNoProgressSince = curTime;
			state.nextRepathTime = curTime + 1.05f + state.rngSeed * 0.40f;
		}

		// Advance waypoints cleanly as we reach them
		if (!state.inStuckEscape)
		{
			while (state.currentWaypoint < state.waypointCount)
			{
				const Vector3D wpDelta = state.waypoints[state.currentWaypoint] - origin;
				const float wpDist2D = sqrtf(wpDelta.x * wpDelta.x + wpDelta.y * wpDelta.y);
				const float advanceRad = (state.currentWaypoint + 1 < state.waypointCount) ? 74.0f : 56.0f;
				if (wpDist2D < advanceRad && fabsf(wpDelta.z) < 96.0f)
				{
					state.prevWaypointPos = state.waypoints[state.currentWaypoint];
					++state.currentWaypoint;
					if (state.currentWaypoint < state.waypointCount)
					{
						state.lastWpDist2D = (state.waypoints[state.currentWaypoint] - origin).Length2D();
						state.wpNoProgressSince = curTime;
					}
				}
				else
				{
					break;
				}
			}
		}

		Vector3D moveTarget = state.inStuckEscape
			? state.stuckEscapeTarget
			: ((state.currentWaypoint < state.waypointCount) ? state.waypoints[state.currentWaypoint] : goalPos);
		const bool curWpIsJump = !state.inStuckEscape &&
			(state.currentWaypoint < state.waypointCount) &&
			state.waypointIsJump[state.currentWaypoint];

		// ---------------------------------------------------------------------
		// 4. Predictive Velocity-Lookahead + 12-Ray Multi-Height Context Steering
		//    (Works seamlessly BOTH with Detour NavMesh AND on NavMesh-less maps!)
		// ---------------------------------------------------------------------
		const bool closeToFinalGoal = (!state.inStuckEscape && finalDist2D < 165.0f && finalDistZ < 85.0f);

		if (curTime >= state.nextGeoScanTime)
		{
			state.nextGeoScanTime = curTime + 0.10f + state.rngSeed * 0.03f;

			// String-pull / corner-cut up to 2 waypoints ahead when geometry & floor are completely open
			if (!state.inStuckEscape && !curWpIsJump)
			{
				for (int skip = 0; skip < 2 && state.currentWaypoint + 1 < state.waypointCount; ++skip)
				{
					if (state.waypointIsJump[state.currentWaypoint + 1])
						break;
					if (HasDirectGeoClearance(pPlayer, origin, state.waypoints[state.currentWaypoint + 1]))
					{
						state.prevWaypointPos = origin;
						++state.currentWaypoint;
						moveTarget = state.waypoints[state.currentWaypoint];
						state.lastWpDist2D = (moveTarget - origin).Length2D();
					}
					else
					{
						break;
					}
				}
			}

			// Predictive position 0.24s ahead along current velocity (clamped <= 72u)
			Vector3D lookaheadVel(vel.x * 0.24f, vel.y * 0.24f, 0.0f);
			const float laLen = lookaheadVel.Length2D();
			if (laLen > 72.0f)
				lookaheadVel *= (72.0f / laLen);
			const Vector3D probeOrigin = origin; // Traces start from player center; velocity biases ray lengths

			const Vector3D rawDelta = moveTarget - origin;
			const float baseYaw = VectorToAngles(rawDelta).y;

			// Multi-height center probes (shin, waist, chest, headroom, climb) with door & prop awareness!
			bool hitPropChest = false;
			bool hitDoorChest = false;
			bool hitDoorWaist = false;
			const float shinDist  = TraceGeoForward(pPlayer, probeOrigin, baseYaw, 84.0f, 22.0f);
			const float waistDist = TraceGeoForward(pPlayer, probeOrigin, baseYaw, 96.0f, 46.0f, nullptr, nullptr, &hitDoorWaist);
			const float chestDist = TraceGeoForward(pPlayer, probeOrigin, baseYaw, 175.0f, 70.0f, &hitPropChest, nullptr, &hitDoorChest);
			const float headDist  = TraceGeoForward(pPlayer, probeOrigin, baseYaw, 88.0f, 88.0f);
			const float climbDist = TraceGeoForward(pPlayer, probeOrigin, baseYaw, 108.0f, 118.0f);
			const bool facingDoor = (hitDoorChest || hitDoorWaist) && ((std::min)(waistDist, chestDist) < 105.0f);

			state.cachedCenterClear = facingDoor ? 160.0f : (std::min)(waistDist, chestDist);

			float slopeZ = 0.0f;
			const bool hasGroundAhead = ProbeGroundAhead(pPlayer, probeOrigin, baseYaw, 96.0f + (std::min)(laLen, 40.0f), slopeZ);
			state.cachedSlopeZ = slopeZ;
			state.cachedCliffAhead = (!hasGroundAhead && (moveTarget.z >= origin.z - 80.0f) && !curWpIsJump);

			// Retail AutoPlayer_updatePlayerCrouchStateForNextWaypoint:
			// Low overhead beam / pipe / duct -> crouch smoothly right underneath!
			if (!facingDoor && waistDist > 100.0f && headDist < 66.0f && !closeToFinalGoal)
			{
				state.crouchForCeilingUntil = curTime + 0.45f;
			}

			// Smart Door Detection (Retail DoorUnstuckTriggerTimeModifier):
			// Pulse IN_USE (rising edge!) to open doors, and never steer away from a doorway!
			if (facingDoor || (hitPropChest && chestDist < 72.0f))
			{
				state.doorUseUntil = curTime + 0.16f;
				if (state.doorDetectedTime < 0.0f)
					state.doorDetectedTime = curTime;
			}
			else
			{
				state.doorDetectedTime = -1.0f;
			}

			// Evaluate 12-direction Context Steering fan
			static const float kRayAngles[kMaxDebugFeelers] = {
				0.0f, 16.0f, -16.0f, 36.0f, -36.0f, 65.0f, -65.0f, 100.0f, -100.0f, 140.0f, -140.0f, 180.0f
			};

			const Vector3D teamSep = ComputeTeammateSeparation(pPlayer);
			const float sepLen = teamSep.Length2D();

			state.debugFeelerCount = kMaxDebugFeelers;
			float bestScore = -1e9f;
			float bestOffsetDeg = 0.0f;
			int bestRayIdx = 0;

			// If facing a closed door directly on our path: walk straight through it (do NOT deflect ±45 deg into the wall!)
			if (facingDoor)
			{
				state.geoSteerOffsetDeg = 0.0f;
				state.geoSteerCommitUntil = 0.0f;
				for (int i = 0; i < kMaxDebugFeelers; ++i)
				{
					const float rayYaw = NormalizeAngle(baseYaw + kRayAngles[i]);
					Vector3D endPt{};
					TraceGeoForward(pPlayer, probeOrigin, rayYaw, (i == 0) ? 120.0f : 80.0f, 52.0f, nullptr, &endPt);
					state.debugFeelers[i].start = probeOrigin + Vector3D(0.0f, 0.0f, 52.0f);
					state.debugFeelers[i].end = endPt;
					state.debugFeelers[i].status = (i == 0) ? 2 : 0;
				}
			}
			else if (closeToFinalGoal && chestDist > 42.0f)
			{
				state.geoSteerOffsetDeg = 0.0f;
				state.geoSteerCommitUntil = 0.0f;
				for (int i = 0; i < kMaxDebugFeelers; ++i)
				{
					const float rayYaw = NormalizeAngle(baseYaw + kRayAngles[i]);
					Vector3D endPt{};
					TraceGeoForward(pPlayer, probeOrigin, rayYaw, (i == 0) ? 140.0f : 90.0f, 52.0f, nullptr, &endPt);
					state.debugFeelers[i].start = probeOrigin + Vector3D(0.0f, 0.0f, 52.0f);
					state.debugFeelers[i].end = endPt;
					state.debugFeelers[i].status = (i == 0) ? 4 : 0;
				}
			}
			else if ((shinDist < 62.0f || waistDist < 66.0f) && chestDist > 104.0f && !state.cachedCliffAhead)
			{
				// Low obstacle (railing, crate, rock, jersey barrier) -> proactive Apex vault/jump!
				state.geoSteerOffsetDeg = 0.0f;
				if (onGround && curTime >= state.jumpUntilTime)
					state.jumpUntilTime = curTime + 0.24f;

				for (int i = 0; i < kMaxDebugFeelers; ++i)
				{
					const float rayYaw = NormalizeAngle(baseYaw + kRayAngles[i]);
					Vector3D endPt{};
					TraceGeoForward(pPlayer, probeOrigin, rayYaw, 110.0f, 52.0f, nullptr, &endPt);
					state.debugFeelers[i].start = probeOrigin + Vector3D(0.0f, 0.0f, 52.0f);
					state.debugFeelers[i].end = endPt;
					state.debugFeelers[i].status = (i == 0) ? 2 : 0;
				}
			}
			else if (chestDist < 60.0f && climbDist > 82.0f && !state.cachedCliffAhead &&
				(rawDelta.z > 10.0f || curWpIsJump || !state.navMeshActive))
			{
				// Climbable wall/ledge (~70-118u) -> sustained Apex wall-climb/mantle!
				state.geoSteerOffsetDeg = 0.0f;
				state.climbUntilTime = curTime + 0.78f;
				state.jumpUntilTime = curTime + 0.78f;
				state.slideUntilTime = 0.0f;
				state.slideJumpAtTime = 0.0f;

				for (int i = 0; i < kMaxDebugFeelers; ++i)
				{
					const float rayYaw = NormalizeAngle(baseYaw + kRayAngles[i]);
					Vector3D endPt{};
					TraceGeoForward(pPlayer, probeOrigin, rayYaw, 100.0f, 52.0f, nullptr, &endPt);
					state.debugFeelers[i].start = probeOrigin + Vector3D(0.0f, 0.0f, 52.0f);
					state.debugFeelers[i].end = endPt;
					state.debugFeelers[i].status = (i == 0) ? 2 : 0;
				}
			}
			else if (chestDist > 125.0f && waistDist > 92.0f && !state.cachedCliffAhead &&
				curTime >= state.geoSteerCommitUntil && sepLen < 0.25f)
			{
				// Clean open lane straight ahead!
				state.geoSteerOffsetDeg = 0.0f;
				state.geoSteerCommitDir = 0.0f;
				for (int i = 0; i < kMaxDebugFeelers; ++i)
				{
					const float rayYaw = NormalizeAngle(baseYaw + kRayAngles[i]);
					Vector3D endPt{};
					const float d = TraceGeoForward(pPlayer, probeOrigin, rayYaw, (i == 0) ? 160.0f : 100.0f, 52.0f, nullptr, &endPt);
					state.debugFeelers[i].start = probeOrigin + Vector3D(0.0f, 0.0f, 52.0f);
					state.debugFeelers[i].end = endPt;
					state.debugFeelers[i].status = (i == 0) ? 4 : ((d < 60.0f) ? 1 : 0);
				}
			}
			else
			{
				// Full 12-ray Context Steering with Doorway Funneling!
				// Narrow ±16 deg rays find building doorways cleanly without bouncing off doorframes!
				constexpr float kProbeRange = 185.0f;
				for (int i = 0; i < kMaxDebugFeelers; ++i)
				{
					const float relDeg = kRayAngles[i];
					const float rayYaw = NormalizeAngle(baseYaw + relDeg);
					const float rayRad = rayYaw * kDegToRad;
					const Vector3D rayDir(cosf(rayRad), sinf(rayRad), 0.0f);

					Vector3D hitPt{};
					bool rayDoorW = false, rayDoorC = false;
					const float cWaist = TraceGeoForward(pPlayer, probeOrigin, rayYaw, kProbeRange, 44.0f, nullptr, nullptr, &rayDoorW);
					const float cChest = TraceGeoForward(pPlayer, probeOrigin, rayYaw, kProbeRange, 68.0f, nullptr, &hitPt, &rayDoorC);
					const bool rayHitDoor = (rayDoorW || rayDoorC);
					// Treat doors as passable doorways so Context Steering funnels INTO doorways instead of away!
					const float clearDist = rayHitDoor ? kProbeRange : (std::min)(cWaist, cChest);

					float raySlopeZ = 0.0f;
					const bool groundOk = (clearDist < 60.0f) || ProbeGroundAhead(pPlayer, probeOrigin, rayYaw, (std::min)(clearDist, 100.0f), raySlopeZ);
					const bool cliffDrop = (!groundOk && moveTarget.z >= origin.z - 80.0f);

					const float goalInterest = cosf(relDeg * kDegToRad);
					const float clearNorm = Clamp(clearDist / kProbeRange, 0.0f, 1.0f);

					float commitBonus = 0.0f;
					if (curTime < state.geoSteerCommitUntil && state.geoSteerCommitDir != 0.0f)
					{
						if ((relDeg * state.geoSteerCommitDir) > 0.0f)
							commitBonus = 0.36f;
						else if ((relDeg * state.geoSteerCommitDir) < -10.0f)
							commitBonus = -0.30f;
					}

					float stuckPenalty = 0.0f;
					for (int s = 0; s < kMaxStuckAvoidPoints; ++s)
					{
						if (curTime >= state.stuckAvoidExpires[s])
							continue;
						const Vector3D toAvoid = state.stuckAvoidPoints[s] - origin;
						const float aDist = toAvoid.Length2D();
						if (aDist > 1.0f && aDist < 280.0f)
						{
							const float align = (toAvoid.x * rayDir.x + toAvoid.y * rayDir.y) / aDist;
							if (align > 0.35f)
								stuckPenalty += align * (1.0f - aDist / 280.0f) * 1.35f;
						}
					}

					float sepBonus = 0.0f;
					if (sepLen > 0.01f)
						sepBonus = (rayDir.x * teamSep.x + rayDir.y * teamSep.y) * 0.45f;

					// Bonus for funneling through a real doorway aligned with our goal!
					const float doorBonus = (rayHitDoor && fabsf(relDeg) <= 40.0f) ? 0.55f : 0.0f;

					float score = goalInterest * 1.25f + clearNorm * 1.45f + commitBonus + sepBonus + doorBonus - stuckPenalty;
					if (clearDist < 54.0f)
						score -= 2.2f;
					if (cliffDrop)
						score -= 3.5f;
					if (raySlopeZ > 54.0f)
						score -= 0.75f;

					state.debugFeelers[i].start = probeOrigin + Vector3D(0.0f, 0.0f, 52.0f);
					state.debugFeelers[i].end = hitPt;
					state.debugFeelers[i].status = cliffDrop ? 3 : (rayHitDoor ? 2 : ((clearDist < 68.0f) ? 1 : 0));

					if (score > bestScore)
					{
						bestScore = score;
						bestOffsetDeg = relDeg;
						bestRayIdx = i;
					}
				}

				state.debugFeelers[bestRayIdx].status = 4;
				state.geoSteerOffsetDeg = bestOffsetDeg;

				if (fabsf(bestOffsetDeg) >= 24.0f)
				{
					state.geoSteerCommitDir = (bestOffsetDeg > 0.0f) ? 1.0f : -1.0f;
					state.geoSteerCommitUntil = curTime + 0.60f;
				}
				else if (curTime >= state.geoSteerCommitUntil)
				{
					state.geoSteerCommitDir = 0.0f;
				}
			}
		}

		// Execute Detour off-mesh jump / climb traverse links smoothly
		const Vector3D moveDelta = moveTarget - origin;
		const float wpHoriz = sqrtf(moveDelta.x * moveDelta.x + moveDelta.y * moveDelta.y);
		if (curWpIsJump && wpHoriz < 120.0f && onGround)
		{
			if (moveDelta.z > 40.0f)
			{
				state.climbUntilTime = (std::max)(state.climbUntilTime, curTime + 0.75f);
				state.jumpUntilTime = (std::max)(state.jumpUntilTime, curTime + 0.75f);
			}
			else
			{
				state.jumpUntilTime = (std::max)(state.jumpUntilTime, curTime + 0.25f);
			}
		}

		const QAngle rawMoveAngles = VectorToAngles(moveDelta);
		const float steeredYaw = NormalizeAngle(rawMoveAngles.y + state.geoSteerOffsetDeg);

		const float lookPitch = (curTime < state.climbUntilTime)
			? -18.0f
			: Clamp(rawMoveAngles.x * 0.30f, -18.0f, 20.0f);
		outMoveLookAngles = QAngle(lookPitch, steeredYaw, 0.0f);

		const float desiredYawRad = steeredYaw * kDegToRad;
		const float viewYawRad = state.viewAngles.y * kDegToRad;
		const float relYaw = desiredYawRad - viewYawRad;

		outForward = cosf(relYaw);
		outSide = -sinf(relYaw);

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

		// ---------------------------------------------------------------------
		// 5. Authentic Apex Legends Movement Tech
		//    (Sprint + Slide-Jump + Downhill Slide + Wall-Climb + Headroom Crouch)
		// ---------------------------------------------------------------------
		const bool isClimbing = (curTime < state.climbUntilTime) || pPlayer->IsWallClimbing();
		const bool isSliding = (curTime < state.slideUntilTime);
		const bool isHeadroomCrouch = (curTime < state.crouchForCeilingUntil);

		if (isClimbing)
		{
			outForward = 1.0f;
			outSide = 0.0f;
			outButtons = (outButtons & ~BOT_IN_DUCK) | BOT_IN_FORWARD | BOT_IN_JUMP;
		}
		else if (isHeadroomCrouch)
		{
			outButtons |= BOT_IN_DUCK;
			outButtons &= ~BOT_IN_SPEED;
		}
		else if (allowSprint && outForward > 0.65f && finalDist2D > 130.0f && !state.inStuckEscape)
		{
			if (!isSliding)
			{
				if (!pPlayer->IsSprinting())
				{
					state.sprintPulseToggle = !state.sprintPulseToggle;
					if (state.sprintPulseToggle)
						outButtons |= BOT_IN_SPEED;
				}
				else
				{
					outButtons |= BOT_IN_SPEED;
				}
			}

			const bool downhill = (state.cachedSlopeZ < -12.0f);
			const bool clearForSlide = (state.cachedCenterClear > 125.0f) && !state.cachedCliffAhead &&
				(fabsf(state.geoSteerOffsetDeg) < 18.0f) && !curWpIsJump;

			if (onGround && !isSliding && curTime >= state.nextSlideTime &&
				speed2D > 215.0f && clearForSlide && finalDist2D > 260.0f)
			{
				const float slideDur = downhill ? state.NextRandRange(0.45f, 0.72f) : state.NextRandRange(0.24f, 0.34f);
				state.slideUntilTime = curTime + slideDur;
				state.slideJumpAtTime = curTime + slideDur;
				state.airStrafeDir = (state.NextRand01() < 0.5f) ? 1.0f : -1.0f;
				state.nextSlideTime = curTime + (downhill ? 1.45f : state.NextRandRange(2.15f, 3.15f));
			}
		}

		if (curTime < state.slideUntilTime)
		{
			outButtons |= BOT_IN_DUCK;
			outButtons &= ~BOT_IN_SPEED;
		}
		else if (state.slideJumpAtTime > 0.0f && curTime >= state.slideJumpAtTime)
		{
			if (onGround && speed2D > 200.0f)
				state.jumpUntilTime = (std::max)(state.jumpUntilTime, curTime + 0.16f);
			state.slideJumpAtTime = 0.0f;
		}

		// Subtle air-strafe while mid-air from slide-jumps
		if (!onGround && !isClimbing && speed2D > 230.0f && allowSprint && finalDist2D > 200.0f)
		{
			outSide = Clamp(outSide + state.airStrafeDir * 0.28f, -1.0f, 1.0f);
			if (outSide > 0.25f) outButtons |= BOT_IN_MOVERIGHT;
			else if (outSide < -0.25f) outButtons |= BOT_IN_MOVELEFT;
		}

		// ---------------------------------------------------------------------
		// 6. Retail StuckEscapeProcedure + Breadcrumb Backout
		// ---------------------------------------------------------------------
		const float progressDist = (origin - state.lastProgressPos).Length();
		const float stuckThresholdSec = (state.doorDetectedTime >= 0.0f) ? 1.10f : 0.65f;

		if (progressDist > 42.0f)
		{
			state.lastProgressPos = origin;
			state.lastProgressTime = curTime;
			state.consecutiveStuckCount = 0;
			state.stuckEscapeRetries = 0;
		}
		else if ((curTime - state.lastProgressTime) > stuckThresholdSec)
		{
			++state.consecutiveStuckCount;

			bool stuckHitDoor = false;
			const float lowDist   = TraceGeoForward(pPlayer, origin, steeredYaw, 68.0f, 22.0f);
			const float midDist   = TraceGeoForward(pPlayer, origin, steeredYaw, 68.0f, 54.0f, nullptr, nullptr, &stuckHitDoor);
			const float headDist  = TraceGeoForward(pPlayer, origin, steeredYaw, 68.0f, 84.0f);
			const float climbDist = TraceGeoForward(pPlayer, origin, steeredYaw, 78.0f, 118.0f);

			if (stuckHitDoor && midDist < 66.0f)
			{
				// Blocked by a door that didn't swing open -> kick it down with Apex melee!
				outButtons |= BOT_IN_MELEE;
				state.doorUseUntil = curTime + 0.25f;
			}
			else if (state.consecutiveStuckCount == 1 && midDist > 60.0f && headDist < 54.0f)
			{
				// Stuck on a low overhanging beam -> crouch under it!
				state.crouchForCeilingUntil = curTime + 0.75f;
			}
			else if (state.consecutiveStuckCount == 1 && midDist < 58.0f && climbDist > 72.0f)
			{
				// Stuck at a climbable wall -> wall-climb up!
				state.climbUntilTime = curTime + 0.75f;
				state.jumpUntilTime = curTime + 0.75f;
			}
			else if (state.consecutiveStuckCount == 1 && lowDist < 56.0f && midDist > 60.0f)
			{
				// Stuck on curb/step/railing -> crisp jump!
				state.jumpUntilTime = curTime + 0.25f;
			}
			else
			{
				// Retail StuckEscapeProcedure: mark wedged spot, sweep 12-ray 360-deg widest open gap
				state.AddStuckAvoidPoint(origin, curTime, 15.0f);
				++state.stuckEscapeRetries;

				float rayClear[12];
				for (int i = 0; i < 12; ++i)
				{
					const float ang = static_cast<float>(i) * 30.0f;
					const float w = TraceGeoForward(pPlayer, origin, ang, 220.0f, 44.0f);
					const float c = TraceGeoForward(pPlayer, origin, ang, 220.0f, 68.0f);
					rayClear[i] = (std::min)(w, c);
				}

				int bestGapIdx = -1;
				float bestGapScore = 50.0f;
				for (int i = 0; i < 12; ++i)
				{
					const int prevIdx = (i + 11) % 12;
					const int nextIdx = (i + 1) % 12;
					const float ang = static_cast<float>(i) * 30.0f;
					float gSlope = 0.0f;
					if (!ProbeGroundAhead(pPlayer, origin, ang, (std::min)(rayClear[i], 100.0f), gSlope))
						continue;

					// Widest open angular corridor (avoids narrow rock cracks!)
					const float gapScore = rayClear[i] + 0.45f * rayClear[prevIdx] + 0.45f * rayClear[nextIdx];
					if (gapScore > bestGapScore)
					{
						bestGapScore = gapScore;
						bestGapIdx = i;
					}
				}

				Vector3D escapePt{};
				bool hasEscape = false;

				if (bestGapIdx >= 0 && rayClear[bestGapIdx] > 85.0f)
				{
					const float rad = (static_cast<float>(bestGapIdx) * 30.0f) * kDegToRad;
					const float d = Clamp(rayClear[bestGapIdx] * 0.80f, 110.0f, 200.0f);
					escapePt = Vector3D(origin.x + cosf(rad) * d, origin.y + sinf(rad) * d, origin.z);
					hasEscape = true;
				}
				else if (state.clearHistoryCount > 0)
				{
					// Fall back to last known clear breadcrumb position!
					const int backIdx = (state.clearHistoryHead + kMaxClearHistory - 1) % kMaxClearHistory;
					escapePt = state.clearHistory[backIdx];
					hasEscape = true;
				}
				else if (FindRandomReachablePoint(origin, 180.0f, 420.0f, escapePt) || SnapToNearestNavPoint(origin, escapePt))
				{
					hasEscape = true;
				}

				if (hasEscape)
				{
					state.inStuckEscape = true;
					state.stuckEscapeTarget = escapePt;
					state.stuckEscapeUntil = curTime + 2.0f;
				}

				state.doorUseUntil = curTime + 0.22f;
				state.jumpUntilTime = curTime + 0.28f;
				state.unstuckStrafeDir = -state.unstuckStrafeDir;
				state.unstuckStrafeUntil = curTime + 0.55f;
				state.nextRepathTime = curTime;
				if (state.consecutiveStuckCount >= 4)
					state.lastPathFailed = true; // Signal Squirrel to abandon unreachable target
			}

			state.lastProgressTime = curTime;
			state.lastProgressPos = origin;
		}

		if (moveDelta.z > 28.0f && wpHoriz < 115.0f && onGround)
			state.jumpUntilTime = (std::max)(state.jumpUntilTime, curTime + 0.24f);

		if (curTime < state.jumpUntilTime)
			outButtons |= BOT_IN_JUMP;

		// Pulse IN_USE on a rising edge so engine Use triggers reliably on doors
		if (curTime < state.doorUseUntil && ((state.commandNumber & 3) < 2))
			outButtons |= BOT_IN_USE;

		if (curTime < state.unstuckStrafeUntil)
		{
			outSide = state.unstuckStrafeDir;
			outButtons |= (state.unstuckStrafeDir > 0.0f) ? BOT_IN_MOVERIGHT : BOT_IN_MOVELEFT;
			if (state.consecutiveStuckCount >= 2 && !state.inStuckEscape)
			{
				outForward = -0.65f;
				outButtons = (outButtons & ~BOT_IN_FORWARD) | BOT_IN_BACK;
			}
		}

		return false;
	}
}
