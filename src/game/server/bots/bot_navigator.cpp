//=============================================================================//
//
// Purpose: Google-Maps Predictive Detour NavMesh + Corridor Margin Inflation,
//          True 3D Climbability Validation, Multi-Segment Lookahead Rerouting,
//          Shared Dynamic Road Graph (for NavMesh-less & 64k Maps), and
//          Pure-Pursuit Apex Locomotion Controller
//
//=============================================================================//
#include "core/stdafx.h"
#include "bot_navigator.h"
#include "bot_combat.h"
#include "bot_manager.h"
#include "bot_rl.h"
#include "game/server/player.h"
#include "game/server/util_server.h"
#include "engine/enginetrace.h"
#include "engine/server/server.h"
#include "public/bspflags.h"
#include "public/const.h"
#include "tier1/cvar.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>

ConVar autoplayer_pathfinding_make_safe_paths_probability("autoplayer_pathfinding_make_safe_paths_probability", "0.70", FCVAR_RELEASE,
	"Probability that an AutoPlayer chooses a flanking/safe path around active threats.", true, 0.0f, true, 1.0f);

ConVar bot_nav_metrics_interval("bot_nav_metrics_interval", "0", FCVAR_RELEASE,
	"If > 0, print live bot navigation KPI telemetry every N seconds (0 = off).", true, 0.0f, true, 300.0f);

namespace SkyhookBots
{
	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;
		constexpr float kDegToRad = kPi / 180.0f;

		// Authentic Apex Legend on-foot traverse bitmask:
		//   Bit 0 (0x01): small drop-down / step link
		//   Bit 1 (0x02): TRAVERSE_CROSS_GAP_SMALL (dist 0..120u, elev 0..48u) — Legend jump/vault
		//   Bit 2 (0x04): TRAVERSE_CLIMB_OBJECT_SMALL (dist 120..160u, elev 48..96u) — Legend mantle
		//   Bit 4 (0x10): TRAVERSE_DROP_SHORT (multi-story / balcony / Cage floor-hole drop-down)
		//   Bit 5 (0x20): TRAVERSE_DROP_LONG  (tall roof / tower drop-down; Apex has zero fall damage!)
		//   Bit 8 (0x100): TRAVERSE_CLIMB_WALL_MEDIUM (shipping containers, compound walls, 1-story roofs;
		//                  validated in 3D up to 168u by ValidateClimbableLedge so >170u cliffs are still rejected!)
		// Explicitly EXCLUDES:
		//   Bit 3 (0x08): TF2 double-jump gap (up to 220u / 128u elev — Legends fall short!)
		//   Bit 19 (0x80000): Zipline off-mesh links (requires explicit zipline-mount state)
		constexpr unsigned int kBotLegendTraverseFlags = 0x00000137u;

		// Authentic Respawn world-unit traverse costs (Detour getCost returns m_traverseCost[type]
		// directly in world units, NOT as a multiplier!). Setting realistic costs ensures Detour
		// prefers smooth ramps, doorways, stairs, and fast safe drop-downs over climbing walls/rocks!
		constexpr float kTraverseCostDrop     = 180.0f; // Fast, zero fall-damage drop-down
		constexpr float kTraverseCostDropHigh = 220.0f; // Multi-story floor-hole / roof drop-down
		constexpr float kTraverseCostJump     = 510.0f; // Matches Respawn ANIMTYPE_PILOT (508.383f)
		constexpr float kTraverseCostClimb    = 740.0f; // Low/medium object mantle
		constexpr float kTraverseCostClimbMed = 860.0f; // Taller wall/container/roof climb (validated <= 168u)
		constexpr float kTraverseCostBanned   = 2500.0f;

		bool IsPlayerEntitySafe(IHandleEntity* pEnt)
		{
			if (!pEnt || !g_ServerGlobalVariables)
				return false;
			const CBaseEntity* pBase = reinterpret_cast<const CBaseEntity*>(pEnt);
			const int idx = pBase->GetEntIndex();
			return (idx >= 1 && idx <= g_ServerGlobalVariables->maxClients);
		}

		bool IsDoorEntitySafe(IHandleEntity* pEnt)
		{
			if (!pEnt)
				return false;
			const CBaseEntity* pBase = reinterpret_cast<const CBaseEntity*>(pEnt);
			// Fast reject: worldspawn (entIndex 0) is never a door; avoids 3 V_stristr scans on every BSP wall hit
			if (pBase->GetEntIndex() == 0)
				return false;

			// 1. Script name (inline char[64] on CBaseEntity): catches ALL Apex survival doors
			const char* scriptName = pBase->GetScriptName();
			if (scriptName && scriptName[0] && V_stristr(scriptName, "door") != nullptr)
				return true;

			// 2. Model name (string_t): catches prop_door & door props
			const char* mdlName = pBase->GetModelName().ToCStr();
			if (mdlName && mdlName[0] && V_stristr(mdlName, "door") != nullptr)
				return true;

			// 3. Entity classname (e.g. "prop_door", "door_mover")
			const char* cls = pBase->GetClassnameRaw();
			if (cls && reinterpret_cast<uintptr_t>(cls) > 0x10000ull && cls[0] && V_stristr(cls, "door") != nullptr)
				return true;

			return false;
		}

		// Ignores players (so bots see real walls, rocks, doors, bins & buildings without bouncing off teammates)
		class CBotGeoTraceFilter : public CTraceFilter
		{
		public:
			explicit CBotGeoTraceFilter(const CPlayer* pSelf) : m_pSelf(pSelf) {}

			bool ShouldHitEntity(IHandleEntity* const pEntity, const int /*contentsMask*/) override
			{
				if (!pEntity)
					return false;
				if (m_pSelf && reinterpret_cast<const void*>(pEntity) == reinterpret_cast<const void*>(m_pSelf))
					return false;
				if (IsPlayerEntitySafe(pEntity))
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

		// World-only filter (BSP brushes + static props, skips SpatialPartition BVH completely!)
		class CBotWorldOnlyTraceFilter : public CTraceFilter
		{
		public:
			bool ShouldHitEntity(IHandleEntity* const, const int) override { return false; }
			TraceType_t GetTraceType() const override { return TRACE_WORLD_ONLY; }
			bool ShouldBlockTrace(trace_t* const) override { return true; }
		};

		// Dynamic-entities-only filter (skips CM_BoxTrace; tests doors/props while ignoring players)
		class CBotEntitiesOnlyGeoFilter : public CTraceFilter
		{
		public:
			explicit CBotEntitiesOnlyGeoFilter(const CPlayer* pSelf) : m_pSelf(pSelf) {}
			bool ShouldHitEntity(IHandleEntity* const pEntity, const int) override
			{
				if (!pEntity)
					return false;
				if (m_pSelf && reinterpret_cast<const void*>(pEntity) == reinterpret_cast<const void*>(m_pSelf))
					return false;
				if (IsPlayerEntitySafe(pEntity))
					return false;
				return true;
			}
			TraceType_t GetTraceType() const override { return TRACE_ENTITIES_ONLY; }
			bool ShouldBlockTrace(trace_t* const) override { return true; }
		private:
			const CPlayer* m_pSelf;
		};

		struct CorridorCenterProbe_t
		{
			float waistDist = 380.0f;
			float chestDist = 380.0f;
			bool  hitDoorWaist = false;
			bool  hitDoorChest = false;
			bool  hitPropChest = false;
			Vector3D wallNormalWaist{};
			Vector3D wallNormalChest{};
		};

		float TraceGeoForward(const CPlayer* pBot, const Vector3D& origin, float yawDeg, float maxDist, float heightOffset,
			bool* outHitNonWorld = nullptr, Vector3D* outHitPos = nullptr, bool* outHitDoor = nullptr, Vector3D* outHitNormal = nullptr)
		{
			if (outHitNonWorld) *outHitNonWorld = false;
			if (outHitDoor) *outHitDoor = false;
			if (outHitNormal) *outHitNormal = Vector3D(0.0f, 0.0f, 0.0f);

			const float rad = yawDeg * kDegToRad;
			const Vector3D dir(cosf(rad), sinf(rad), 0.0f);

			if (!g_pEngineTraceServer)
			{
				if (outHitPos)
					*outHitPos = Vector3D(origin.x + dir.x * maxDist, origin.y + dir.y * maxDist, origin.z + heightOffset);
				return maxDist;
			}

			const Vector3D start(origin.x + dir.x * 14.0f, origin.y + dir.y * 14.0f, origin.z + heightOffset);
			const Vector3D end(start.x + dir.x * maxDist, start.y + dir.y * maxDist, start.z);

			Ray_t ray(start, end);
			trace_t tr{};
			CBotGeoTraceFilter filter(pBot);
			g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &filter, &tr);

			if (tr.fraction < 1.0f)
			{
				if (outHitNormal)
					*outHitNormal = tr.plane.normal;
				if (tr.hit_entity != nullptr)
				{
					IHandleEntity* pHit = reinterpret_cast<IHandleEntity*>(tr.hit_entity);
					if (outHitNonWorld)
						*outHitNonWorld = true;
					if (outHitDoor && IsDoorEntitySafe(pHit))
						*outHitDoor = true;
				}
			}

			const float hitDist = tr.fraction * maxDist;
			if (outHitPos)
				*outHitPos = start + dir * hitDist;

			return hitDist;
		}

		// Player-width 3-beam swept corridor trace (center + ±17u shoulders at waist & chest)
		// Catches rock edges, boulders, and narrow doorframe jambs that single center rays miss!
		// Optionally returns center waist/chest probe results so callers don't re-trace identical center rays.
		float TracePlayerCorridorForward(const CPlayer* pBot, const Vector3D& origin, float yawDeg, float maxDist,
			bool* outHitDoor = nullptr, Vector3D* outFirstHitPos = nullptr, CorridorCenterProbe_t* outCenter = nullptr)
		{
			if (outHitDoor) *outHitDoor = false;
			if (outCenter)
			{
				outCenter->waistDist = maxDist;
				outCenter->chestDist = maxDist;
				outCenter->hitDoorWaist = false;
				outCenter->hitDoorChest = false;
				outCenter->hitPropChest = false;
				outCenter->wallNormalWaist = Vector3D(0.0f, 0.0f, 0.0f);
				outCenter->wallNormalChest = Vector3D(0.0f, 0.0f, 0.0f);
			}
			if (!g_pEngineTraceServer)
			{
				if (outFirstHitPos)
				{
					const float rad = yawDeg * kDegToRad;
					*outFirstHitPos = origin + Vector3D(cosf(rad) * maxDist, sinf(rad) * maxDist, 52.0f);
				}
				return maxDist;
			}

			const float rad = yawDeg * kDegToRad;
			const Vector3D fwd(cosf(rad), sinf(rad), 0.0f);
			const Vector3D side(-fwd.y, fwd.x, 0.0f);
			CBotGeoTraceFilter filter(pBot);

			float minClear = maxDist;
			Vector3D bestHit = origin + fwd * maxDist + Vector3D(0.0f, 0.0f, 52.0f);
			bool sawDoor = false;

			static const float kLatOffsets[3] = { 0.0f, 17.0f, -17.0f };
			static const float kHeights[2]    = { 44.0f, 68.0f };

			for (int li = 0; li < 3; ++li)
			{
				const float lat = kLatOffsets[li];
				for (int hi = 0; hi < 2; ++hi)
				{
					const float h = kHeights[hi];
					const Vector3D start(
						origin.x + fwd.x * 12.0f + side.x * lat,
						origin.y + fwd.y * 12.0f + side.y * lat,
						origin.z + h);
					const Vector3D end(start.x + fwd.x * maxDist, start.y + fwd.y * maxDist, start.z);

					Ray_t ray(start, end);
					trace_t tr{};
					g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &filter, &tr);

					if (tr.fraction < 1.0f)
					{
						const float d = tr.fraction * maxDist;
						const bool isDoor = (tr.hit_entity && IsDoorEntitySafe(reinterpret_cast<IHandleEntity*>(tr.hit_entity)));

						if (outCenter && li == 0)
						{
							if (hi == 0)
							{
								outCenter->waistDist = d;
								outCenter->hitDoorWaist = isDoor;
								outCenter->wallNormalWaist = tr.plane.normal;
							}
							else
							{
								outCenter->chestDist = d;
								outCenter->hitDoorChest = isDoor;
								outCenter->hitPropChest = (tr.hit_entity != nullptr);
								outCenter->wallNormalChest = tr.plane.normal;
							}
						}

						if (isDoor)
						{
							if (li == 0)
								sawDoor = true;
							continue; // Doors are openable portals, not impassable rocks
						}
						if (d < minClear)
						{
							minClear = d;
							bestHit = start + fwd * d;
						}
					}
				}
			}

			if (outHitDoor) *outHitDoor = sawDoor;
			if (outFirstHitPos) *outFirstHitPos = bestHit;
			return minClear;
		}

		// True 3D Physics Climbability Validator:
		// Verifies a Legend can ACTUALLY climb/mantle the obstacle ahead:
		//   1. Wall face is near-vertical (not an overhang and not a slanted boulder) & not a door
		//   2. Downward trace onto ledge top finds a real flat walkable top (normal.z >= 0.72)
		//   3. Exact ledge height is within Legend mantle reach [26u .. 102u]
		//   4. Standing headroom (>= 74u) and lateral shoulders are clear above the ledge top
		//   5. Approach lip at (ledgeTop.z + 24u) is clear from bot position
		bool ValidateClimbableLedge(const CPlayer* pBot, const Vector3D& origin, float yawDeg, float& outLedgeHeight, float* outWallYaw = nullptr)
		{
			outLedgeHeight = 0.0f;
			if (outWallYaw) *outWallYaw = yawDeg;
			if (!g_pEngineTraceServer)
				return false;

			bool hitDoor = false;
			Vector3D wallHit{};
			Vector3D wallNormal{};
			float wallDist = TraceGeoForward(pBot, origin, yawDeg, 132.0f, 52.0f, nullptr, &wallHit, &hitDoor, &wallNormal);
			if (hitDoor || wallDist >= 126.0f)
			{
				// Fallback waist probe for low half-walls/crates/railings
				wallDist = TraceGeoForward(pBot, origin, yawDeg, 118.0f, 32.0f, nullptr, &wallHit, &hitDoor, &wallNormal);
				if (hitDoor || wallDist >= 112.0f)
					return false;
			}

			// Reject overhangs (wallNormal.z < -0.18) and shallow walkable ramps (wallNormal.z > 0.50)
			if (wallNormal.z < -0.18f || wallNormal.z > 0.50f)
				return false;

			Vector3D intoWall(-wallNormal.x, -wallNormal.y, 0.0f);
			const float iwLen = intoWall.Length2D();
			if (iwLen < 0.25f)
			{
				const float rad = yawDeg * kDegToRad;
				intoWall = Vector3D(cosf(rad), sinf(rad), 0.0f);
			}
			else
			{
				intoWall.x /= iwLen;
				intoWall.y /= iwLen;
			}

			CBotGeoTraceFilter filter(pBot);

			// Probe straight DOWN onto the ledge top at both 14u (thin compound walls/fences/parapets)
			// and 30u (thick containers/ledges/roofs) past the wall face, up to Apex's ~168u climb limit!
			bool foundTop = false;
			float ledgeZ = 0.0f;
			float ledgeH = 0.0f;
			Vector3D ledgeTop{};
			for (float depth : { 14.0f, 30.0f })
			{
				const Vector3D topProbeStart(wallHit.x + intoWall.x * depth, wallHit.y + intoWall.y * depth, origin.z + 186.0f);
				const Vector3D topProbeEnd(topProbeStart.x, topProbeStart.y, origin.z + 18.0f);
				Ray_t downRay(topProbeStart, topProbeEnd);
				trace_t trTop{};
				g_pEngineTraceServer->TraceRayFiltered(downRay, TRACE_MASK_PLAYERSOLID, &filter, &trTop);

				if (trTop.startsolid || trTop.allsolid || trTop.fraction >= 0.98f)
					continue;

				const float candZ = topProbeStart.z + (topProbeEnd.z - topProbeStart.z) * trTop.fraction;
				const float candH = candZ - origin.z;

				// True Apex Legend wall-climb height envelope (crates, containers, compound walls, 1-story roofs)
				if (candH < 26.0f || candH > 168.0f)
					continue;

				// Must have a standable top surface (rejects jagged spires & steep unclimbable boulders)
				if (trTop.plane.normal.z < 0.66f)
					continue;

				foundTop = true;
				ledgeZ = candZ;
				ledgeH = candH;
				ledgeTop = Vector3D(topProbeStart.x, topProbeStart.y, candZ);
				break;
			}

			if (!foundTop)
				return false;

			// Verify full standing headroom (72u) directly above ledge top
			Ray_t headRay(ledgeTop + Vector3D(0.0f, 0.0f, 8.0f), ledgeTop + Vector3D(0.0f, 0.0f, 74.0f));
			trace_t trHead{};
			g_pEngineTraceServer->TraceRayFiltered(headRay, TRACE_MASK_PLAYERSOLID, &filter, &trHead);
			if (trHead.startsolid || trHead.fraction < 0.95f)
				return false;

			// Verify unobstructed mantle entry from 24u in front of wall face up & over the lip
			// (starting at origin when 110u back can clip overhangs/ceilings behind the bot!)
			const Vector3D lipStart(wallHit.x - intoWall.x * 24.0f, wallHit.y - intoWall.y * 24.0f, ledgeZ + 24.0f);
			const Vector3D lipEnd(ledgeTop.x, ledgeTop.y, ledgeZ + 24.0f);
			Ray_t lipRay(lipStart, lipEnd);
			trace_t trLip{};
			g_pEngineTraceServer->TraceRayFiltered(lipRay, TRACE_MASK_PLAYERSOLID, &filter, &trLip);
			if (trLip.startsolid || trLip.fraction < 0.92f)
				return false;

			// Check shoulder clearance (±14u) above the ledge so bots don't climb into narrow rock crevices
			const Vector3D side(-intoWall.y, intoWall.x, 0.0f);
			for (float lat : { 14.0f, -14.0f })
			{
				const Vector3D sA(lipStart.x + side.x * lat, lipStart.y + side.y * lat, ledgeZ + 38.0f);
				const Vector3D sB(lipEnd.x + side.x * lat, lipEnd.y + side.y * lat, ledgeZ + 38.0f);
				Ray_t sRay(sA, sB);
				trace_t sTr{};
				g_pEngineTraceServer->TraceRayFiltered(sRay, TRACE_MASK_PLAYERSOLID, &filter, &sTr);
				if (sTr.startsolid || sTr.fraction < 0.90f)
					return false;
			}

			outLedgeHeight = ledgeH;
			if (outWallYaw)
				*outWallYaw = atan2f(intoWall.y, intoWall.x) / kDegToRad;
			return true;
		}

		// Project 2D / sky-high goals (like Survival Ring center which arrives with Z=0 on
		// World's Edge at Z=-4400 or Olympus at Z=-5500!) down onto actual map terrain Z!
		Vector3D ResolveGroundGoalZ(const CPlayer* pBot, const Vector3D& origin, const Vector3D& goal)
		{
			const bool looksLike2DGoal = (fabsf(goal.z) < 1.0f && fabsf(origin.z) > 220.0f);
			const bool extremeZDelta   = (fabsf(goal.z - origin.z) > 2800.0f);
			if (!looksLike2DGoal && !extremeZDelta)
				return goal;

			if (!g_pEngineTraceServer)
				return Vector3D(goal.x, goal.y, origin.z);

			CBotGeoTraceFilter filter(pBot);
			// Trace from high sky straight down to find the real walkable terrain surface
			const Vector3D skyTop(goal.x, goal.y, 14000.0f);
			const Vector3D skyBot(goal.x, goal.y, -14000.0f);
			Ray_t ray(skyTop, skyBot);
			trace_t tr{};
			g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &filter, &tr);
			if (tr.fraction < 0.99f && !tr.startsolid)
			{
				const float groundZ = skyTop.z + (skyBot.z - skyTop.z) * tr.fraction;
				return Vector3D(goal.x, goal.y, groundZ);
			}

			// Fallback: use the bot's own elevation if the ring center is over a void/pit
			return Vector3D(goal.x, goal.y, origin.z);
		}

		bool ProbeIsIndoors(const CPlayer* pBot, const Vector3D& origin)
		{
			if (!g_pEngineTraceServer)
				return false;
			const Vector3D start(origin.x, origin.y, origin.z + 64.0f);
			const Vector3D end(origin.x, origin.y, origin.z + 320.0f);
			Ray_t ray(start, end);
			trace_t tr{};
			// Fast 2-pass: check static BSP roof first (skips SpatialPartition when indoors!)
			CBotWorldOnlyTraceFilter worldFilter;
			g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &worldFilter, &tr);
			if (tr.fraction < 0.95f)
				return true;
			CBotEntitiesOnlyGeoFilter entFilter(pBot);
			trace_t trEnt{};
			g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &entFilter, &trEnt);
			return (trEnt.fraction < 0.95f);
		}

		bool HasDirectGeoClearance(const CPlayer* pBot, const Vector3D& from, const Vector3D& to, float maxDist = 560.0f)
		{
			if (!g_pEngineTraceServer)
				return false;

			const Vector3D delta = to - from;
			const float dist2D = sqrtf(delta.x * delta.x + delta.y * delta.y);
			if (dist2D < 28.0f || dist2D > maxDist || fabsf(delta.z) > 68.0f)
				return false;

			// Reject steep vertical slopes (> 42 deg)
			if (fabsf(delta.z) > dist2D * 0.72f && fabsf(delta.z) > 36.0f)
				return false;

			// Shoulder-width (±19u) + shin-to-head check prevents clipping rocks, doorframes, or pillars
			const Vector3D side(-delta.y / dist2D, delta.x / dist2D, 0.0f);
			CBotWorldOnlyTraceFilter worldFilter;
			CBotEntitiesOnlyGeoFilter entFilter(pBot);
			CBotGeoTraceFilter filter(pBot);

			for (float lateral : { 0.0f, 19.0f, -19.0f })
			{
				for (float h : { 22.0f, 48.0f, 74.0f })
				{
					const Vector3D a(from.x + side.x * lateral, from.y + side.y * lateral, from.z + h);
					const Vector3D b(to.x + side.x * lateral, to.y + side.y * lateral, to.z + h);
					Ray_t ray(a, b);
					trace_t tr{};
					// Pass 1: static BSP world (can never be a door; instant reject without SpatialPartition!)
					g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &worldFilter, &tr);
					if (tr.fraction < 0.97f)
						return false;
					// Pass 2: dynamic entities only (allow passing through doors)
					trace_t trEnt{};
					g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &entFilter, &trEnt);
					if (trEnt.fraction < 0.97f)
					{
						if (trEnt.hit_entity && IsDoorEntitySafe(reinterpret_cast<IHandleEntity*>(trEnt.hit_entity)))
							continue;
						return false;
					}
				}
			}

			// Verify continuous ground at 1/3 and 2/3 along the segment (prevents Olympus void shortcuts!)
			for (float frac : { 0.33f, 0.67f })
			{
				const Vector3D sample = from + delta * frac;
				Ray_t groundRay(sample + Vector3D(0.0f, 0.0f, 52.0f), sample - Vector3D(0.0f, 0.0f, 150.0f));
				trace_t gtr{};
				g_pEngineTraceServer->TraceRayFiltered(groundRay, TRACE_MASK_PLAYERSOLID, &filter, &gtr);
				if (gtr.fraction >= 0.98f || gtr.plane.normal.z < 0.62f)
					return false;
			}

			return true;
		}

		// Traces up to 1400u downward so we can distinguish TRUE bottomless voids (Olympus abyss)
		// from safe Apex zero-fall-damage drops onto lower floors (Cage/Watchtower/Fragment floor holes!).
		bool ProbeGroundAhead(const CPlayer* pBot, const Vector3D& origin, float yawDeg, float distAhead, float& outSlopeZ, float* outNormalZ = nullptr)
		{
			outSlopeZ = 0.0f;
			if (outNormalZ) *outNormalZ = 1.0f;
			if (!g_pEngineTraceServer)
				return true;

			const float rad = yawDeg * kDegToRad;
			const Vector3D top(origin.x + cosf(rad) * distAhead, origin.y + sinf(rad) * distAhead, origin.z + 58.0f);
			const Vector3D bot(top.x, top.y, origin.z - 1400.0f);

			Ray_t ray(top, bot);
			trace_t tr{};
			CBotGeoTraceFilter filter(pBot);
			g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_PLAYERSOLID, &filter, &tr);

			if (tr.fraction >= 0.99f)
				return false;

			const float hitZ = top.z + (bot.z - top.z) * tr.fraction;
			outSlopeZ = hitZ - origin.z;
			if (outNormalZ)
				*outNormalZ = tr.plane.normal.z;
			return true;
		}

		// Compute 2D perpendicular distance and Z deviation from segment [a -> b]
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

		// Pure-Pursuit Carrot: walks lookaheadDist units forward along [origin -> wp[cur] -> wp[cur+1] ...]
		// Stops early at jump/climb waypoints or sharp corners indoors so bots never cut into doorframes!
		Vector3D ComputePurePursuitCarrot(const Vector3D& origin, const BotState_t& state,
			const Vector3D& fallbackGoal, float lookaheadDist)
		{
			if (state.inStuckEscape)
				return state.stuckEscapeTarget;
			if (state.waypointCount <= 0 || state.currentWaypoint >= state.waypointCount)
				return fallbackGoal;

			// Never blend past a jump/climb waypoint — hit the launch point cleanly!
			if (state.waypointIsJump[state.currentWaypoint])
				return state.waypoints[state.currentWaypoint];

			Vector3D prev = origin;
			float remaining = lookaheadDist;

			for (int i = state.currentWaypoint; i < state.waypointCount; ++i)
			{
				const Vector3D& next = state.waypoints[i];
				if (i > state.currentWaypoint && state.waypointIsJump[i])
					return state.waypoints[i - 1];

				const Vector3D seg = next - prev;
				const float segLen = seg.Length2D();
				if (segLen >= remaining && segLen > 1.0f)
				{
					const float t = remaining / segLen;
					return Vector3D(prev.x + seg.x * t, prev.y + seg.y * t, prev.z + seg.z * t);
				}

				remaining -= segLen;
				prev = next;

				// Don't smooth across sharp turns (> 65 deg) or vertical floor transitions
				if (i + 1 < state.waypointCount)
				{
					const Vector3D nextSeg = state.waypoints[i + 1] - next;
					const float nLen = nextSeg.Length2D();
					if (fabsf(nextSeg.z) > 42.0f)
						return next;
					if (segLen > 1.0f && nLen > 1.0f)
					{
						const float dot = (seg.x * nextSeg.x + seg.y * nextSeg.y) / (segLen * nLen);
						if (dot < 0.42f) // > ~65 deg turn: approach the corner vertex first!
							return next;
					}
				}
			}

			return state.waypoints[state.waypointCount - 1];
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
				if (!pMate || !pMate->IsConnected() || !pMate->IsAlive() ||
					pMate->GetTeamNum() != myTeam || !pBot->DoesShareRealms(*pMate))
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

	//=========================================================================
	// CSharedNavGraph — Server-Wide Dynamic 3D Road & Map-Entry Network
	//=========================================================================
	CSharedNavGraph::CSharedNavGraph()
		: m_nodeCount(0)
		, m_totalEdges(0)
	{
	}

	void CSharedNavGraph::Reset()
	{
		m_nodeCount = 0;
		m_totalEdges = 0;
	}

	int CSharedNavGraph::FindNearestNode(const Vector3D& pos, float maxDist2D, float maxDistZ) const
	{
		int bestIdx = -1;
		float bestDistSq = maxDist2D * maxDist2D;
		for (int i = 0; i < m_nodeCount; ++i)
		{
			const float dz = fabsf(m_nodes[i].pos.z - pos.z);
			if (dz > maxDistZ)
				continue;
			const float dx = m_nodes[i].pos.x - pos.x;
			const float dy = m_nodes[i].pos.y - pos.y;
			const float dSq = dx * dx + dy * dy;
			if (dSq < bestDistSq)
			{
				bestDistSq = dSq;
				bestIdx = i;
			}
		}
		return bestIdx;
	}

	void CSharedNavGraph::AddBidirectionalEdge(int a, int b, float dist)
	{
		if (a < 0 || b < 0 || a == b || a >= m_nodeCount || b >= m_nodeCount)
			return;

		auto addOne = [&](int from, int to) -> bool
		{
			SharedNavNode_t& n = m_nodes[from];
			for (int i = 0; i < n.neighborCount; ++i)
			{
				if (n.neighbors[i] == to)
					return false;
			}
			if (n.neighborCount >= kMaxSharedGraphEdges)
				return false;
			const int slot = n.neighborCount++;
			n.neighbors[slot] = to;
			n.edgeDist[slot] = dist;
			n.edgePenalty[slot] = 0.0f;
			n.edgePenaltyExpire[slot] = 0.0f;
			return true;
		};

		const bool addedAB = addOne(a, b);
		const bool addedBA = addOne(b, a);
		if (addedAB || addedBA)
			++m_totalEdges;
	}

	int CSharedNavGraph::RecordWalkablePosition(const CPlayer* pBot, const Vector3D& pos, int prevNodeIdx, bool isPortal, float /*curTime*/)
	{
		const float mergeRadius = isPortal ? 200.0f : 310.0f;
		int curIdx = FindNearestNode(pos, mergeRadius, 110.0f);

		if (curIdx < 0)
		{
			if (m_nodeCount >= kMaxSharedGraphNodes)
			{
				// Graph full: attach to nearest existing node within 520u
				curIdx = FindNearestNode(pos, 520.0f, 160.0f);
			}
			else
			{
				curIdx = m_nodeCount++;
				SharedNavNode_t& node = m_nodes[curIdx];
				node.pos = pos;
				node.neighborCount = 0;
				node.isPortal = isPortal;

				// Connect to up to 3 nearby verified-walkable neighbors (forms cross-junctions & loops!)
				int connected = 0;
				for (int i = 0; i < curIdx && connected < 3; ++i)
				{
					const Vector3D delta = m_nodes[i].pos - pos;
					const float d2D = delta.Length2D();
					if (d2D < 140.0f || d2D > 680.0f || fabsf(delta.z) > 120.0f)
						continue;
					if (HasDirectGeoClearance(pBot, pos, m_nodes[i].pos, 700.0f))
					{
						AddBidirectionalEdge(curIdx, i, delta.Length());
						++connected;
					}
				}
			}
		}
		else if (isPortal)
		{
			m_nodes[curIdx].isPortal = true;
		}

		// Link directly from the bot's previously traversed node (proven walkable because the bot literally walked it!)
		if (curIdx >= 0 && prevNodeIdx >= 0 && prevNodeIdx < m_nodeCount && prevNodeIdx != curIdx)
		{
			const Vector3D delta = m_nodes[curIdx].pos - m_nodes[prevNodeIdx].pos;
			const float d = delta.Length();
			if (d <= 950.0f && fabsf(delta.z) <= 220.0f)
			{
				AddBidirectionalEdge(prevNodeIdx, curIdx, d);
			}
		}

		return curIdx;
	}

	void CSharedNavGraph::PenalizeNear(const Vector3D& pos, float radius, float penaltyCost, float curTime, float ttlSec)
	{
		const float radSq = radius * radius;
		for (int i = 0; i < m_nodeCount; ++i)
		{
			const SharedNavNode_t& n = m_nodes[i];
			const float dx = n.pos.x - pos.x;
			const float dy = n.pos.y - pos.y;
			const float dz = n.pos.z - pos.z;
			if ((dx * dx + dy * dy) <= radSq && fabsf(dz) <= 160.0f)
			{
				for (int e = 0; e < n.neighborCount; ++e)
				{
					m_nodes[i].edgePenalty[e] = (std::min)(m_nodes[i].edgePenalty[e] + penaltyCost, 4000.0f);
					m_nodes[i].edgePenaltyExpire[e] = curTime + ttlSec;
				}
			}
		}
	}

	bool CSharedNavGraph::FindGraphPath(const Vector3D& start, const Vector3D& end, float curTime,
		Vector3D* outWaypoints, int maxWaypoints, int& outCount) const
	{
		outCount = 0;
		if (!outWaypoints || maxWaypoints <= 0 || m_nodeCount < 2)
			return false;

		const int startIdx = FindNearestNode(start, 950.0f, 280.0f);
		int goalIdx = FindNearestNode(end, 1800.0f, 450.0f);
		if (goalIdx < 0)
			goalIdx = FindNearestNode(end, 4200.0f, 20000.0f); // 2D fallback for cross-map / ring goals!
		if (startIdx < 0 || goalIdx < 0 || startIdx == goalIdx)
			return false;

		// Lightweight stack A* over up to 1024 nodes (runs in < 0.04 ms!)
		float gScore[kMaxSharedGraphNodes];
		float fScore[kMaxSharedGraphNodes];
		int   parent[kMaxSharedGraphNodes];
		unsigned char stateFlags[kMaxSharedGraphNodes]; // 0=unvisited, 1=open, 2=closed

		for (int i = 0; i < m_nodeCount; ++i)
		{
			gScore[i] = 1e20f;
			fScore[i] = 1e20f;
			parent[i] = -1;
			stateFlags[i] = 0;
		}

		int openList[kMaxSharedGraphNodes];
		int openCount = 0;

		const Vector3D& goalNodePos = m_nodes[goalIdx].pos;
		gScore[startIdx] = 0.0f;
		fScore[startIdx] = (m_nodes[startIdx].pos - goalNodePos).Length();
		stateFlags[startIdx] = 1;
		openList[openCount++] = startIdx;

		int bestClosestIdx = startIdx;
		float bestClosestDist = fScore[startIdx];
		bool reachedGoal = false;

		while (openCount > 0)
		{
			int bestPos = 0;
			float bestF = fScore[openList[0]];
			for (int i = 1; i < openCount; ++i)
			{
				const float fi = fScore[openList[i]];
				if (fi < bestF)
				{
					bestF = fi;
					bestPos = i;
				}
			}

			const int cur = openList[bestPos];
			openList[bestPos] = openList[--openCount];
			stateFlags[cur] = 2;

			if (cur == goalIdx)
			{
				reachedGoal = true;
				bestClosestIdx = cur;
				break;
			}

			const SharedNavNode_t& curNode = m_nodes[cur];
			for (int e = 0; e < curNode.neighborCount; ++e)
			{
				const int nei = curNode.neighbors[e];
				if (stateFlags[nei] == 2)
					continue;

				const float dynPen = (curTime < curNode.edgePenaltyExpire[e]) ? curNode.edgePenalty[e] : 0.0f;
				const float tentativeG = gScore[cur] + curNode.edgeDist[e] + dynPen;
				if (tentativeG < gScore[nei])
				{
					parent[nei] = cur;
					gScore[nei] = tentativeG;
					const float h = (m_nodes[nei].pos - goalNodePos).Length();
					fScore[nei] = tentativeG + h;
					if (h < bestClosestDist)
					{
						bestClosestDist = h;
						bestClosestIdx = nei;
					}
					if (stateFlags[nei] == 0)
					{
						stateFlags[nei] = 1;
						openList[openCount++] = nei;
					}
				}
			}
		}

		// Require either full reach or meaningful progress toward end
		const float startToEnd = (start - end).Length2D();
		if (!reachedGoal)
		{
			if (bestClosestIdx == startIdx || bestClosestDist >= startToEnd - 240.0f)
				return false;
		}

		// Reconstruct path
		int revChain[128];
		int chainLen = 0;
		for (int n = bestClosestIdx; n >= 0 && chainLen < 128; n = parent[n])
			revChain[chainLen++] = n;

		if (chainLen <= 1)
			return false;

		int written = 0;
		for (int i = chainLen - 1; i >= 0 && written < maxWaypoints - 1; --i)
		{
			outWaypoints[written++] = m_nodes[revChain[i]].pos;
		}
		if (written < maxWaypoints)
			outWaypoints[written++] = end;

		outCount = written;
		return (written >= 2);
	}

	bool CSharedNavGraph::FindNextMacroPortal(const Vector3D& start, const Vector3D& end, float curTime,
		float minPortalDist, float maxPortalDist, Vector3D& outPortal) const
	{
		Vector3D chain[kMaxBotWaypoints];
		int count = 0;
		if (!FindGraphPath(start, end, curTime, chain, kMaxBotWaypoints, count) || count < 2)
			return false;

		// Walk forward along the macro graph route and pick the furthest portal within [minPortalDist .. maxPortalDist]
		int chosen = -1;
		for (int i = 1; i < count; ++i)
		{
			const float d = (chain[i] - start).Length2D();
			if (d >= minPortalDist && d <= maxPortalDist)
				chosen = i;
			else if (d > maxPortalDist && chosen >= 0)
				break;
		}
		if (chosen < 0)
			chosen = (count >= 2) ? 1 : 0;

		outPortal = chain[chosen];
		return true;
	}

	bool CSharedNavGraph::SaveToFile(const char* path) const
	{
		if (!path || !path[0] || m_nodeCount <= 0)
			return false;

		const uint32_t magic = 0x474E5348u; // "HSNG"
		const uint32_t version = 1u;
		const uint32_t count = static_cast<uint32_t>((std::min)(m_nodeCount, kMaxSharedGraphNodes));

		// Multi-server RL training safety: never overwrite a richer graph already on disk!
		if (FILE* existing = std::fopen(path, "rb"))
		{
			uint32_t eMagic = 0, eVer = 0, eCount = 0;
			const bool validHdr = (std::fread(&eMagic, sizeof(eMagic), 1, existing) == 1 &&
				std::fread(&eVer, sizeof(eVer), 1, existing) == 1 &&
				std::fread(&eCount, sizeof(eCount), 1, existing) == 1 &&
				eMagic == magic && eVer == version);
			std::fclose(existing);
			if (validHdr && eCount >= count)
				return false;
		}

		char tmpPath[512];
		V_snprintf(tmpPath, sizeof(tmpPath), "%s.%lu.tmp", path, static_cast<unsigned long>(GetCurrentProcessId()));
		FILE* f = std::fopen(tmpPath, "wb");
		if (!f)
			return false;

		std::fwrite(&magic, sizeof(magic), 1, f);
		std::fwrite(&version, sizeof(version), 1, f);
		std::fwrite(&count, sizeof(count), 1, f);

		for (uint32_t i = 0; i < count; ++i)
		{
			const SharedNavNode_t& n = m_nodes[i];
			float xyz[3] = { n.pos.x, n.pos.y, n.pos.z };
			uint8_t flags = n.isPortal ? 1u : 0u;
			uint8_t nCnt = static_cast<uint8_t>((std::min)(n.neighborCount, kMaxSharedGraphEdges));
			std::fwrite(xyz, sizeof(xyz), 1, f);
			std::fwrite(&flags, sizeof(flags), 1, f);
			std::fwrite(&nCnt, sizeof(nCnt), 1, f);
			for (int e = 0; e < nCnt; ++e)
			{
				const int32_t nei = n.neighbors[e];
				const float d = n.edgeDist[e];
				std::fwrite(&nei, sizeof(nei), 1, f);
				std::fwrite(&d, sizeof(d), 1, f);
			}
		}
		std::fclose(f);
		if (!MoveFileExA(tmpPath, path, MOVEFILE_REPLACE_EXISTING))
		{
			std::remove(tmpPath);
			return false;
		}
		return true;
	}

	bool CSharedNavGraph::LoadFromFile(const char* path)
	{
		if (!path || !path[0])
			return false;
		FILE* f = std::fopen(path, "rb");
		if (!f)
			return false;

		uint32_t magic = 0, version = 0, count = 0;
		if (std::fread(&magic, sizeof(magic), 1, f) != 1 ||
			std::fread(&version, sizeof(version), 1, f) != 1 ||
			std::fread(&count, sizeof(count), 1, f) != 1 ||
			magic != 0x474E5348u || version != 1u || count == 0 || count > static_cast<uint32_t>(kMaxSharedGraphNodes))
		{
			std::fclose(f);
			return false;
		}

		Reset();
		for (uint32_t i = 0; i < count; ++i)
		{
			float xyz[3] = {};
			uint8_t flags = 0, nCnt = 0;
			if (std::fread(xyz, sizeof(xyz), 1, f) != 1 ||
				std::fread(&flags, sizeof(flags), 1, f) != 1 ||
				std::fread(&nCnt, sizeof(nCnt), 1, f) != 1)
			{
				Reset();
				std::fclose(f);
				return false;
			}
			SharedNavNode_t& n = m_nodes[i];
			n.pos = Vector3D(xyz[0], xyz[1], xyz[2]);
			n.isPortal = (flags & 1u) != 0;
			n.neighborCount = 0;
			const int maxRead = (std::min)(static_cast<int>(nCnt), kMaxSharedGraphEdges);
			for (int e = 0; e < nCnt; ++e)
			{
				int32_t nei = -1;
				float d = 0.0f;
				if (std::fread(&nei, sizeof(nei), 1, f) != 1 || std::fread(&d, sizeof(d), 1, f) != 1)
				{
					Reset();
					std::fclose(f);
					return false;
				}
				if (e < maxRead && nei >= 0 && nei < static_cast<int>(count) && nei != static_cast<int>(i) && d > 1.0f && d < 2000.0f)
				{
					n.neighbors[n.neighborCount] = nei;
					n.edgeDist[n.neighborCount] = d;
					n.edgePenalty[n.neighborCount] = 0.0f;
					n.edgePenaltyExpire[n.neighborCount] = 0.0f;
					++n.neighborCount;
					++m_totalEdges;
				}
			}
		}
		m_nodeCount = static_cast<int>(count);
		m_totalEdges /= 2;
		std::fclose(f);
		return true;
	}

	//=========================================================================
	// CBotNavigator — Google-Maps Predictive NavMesh + Geo Controller
	//=========================================================================
	CBotNavigator::CBotNavigator()
		: m_attachedNavMesh(nullptr)
		, m_queryInitialized(false)
		, m_globalStuckCursor(0)
		, m_nextMapCacheSaveTime(35.0f)
		, m_lastSavedGraphNodes(0)
		, m_lastSavedStuckZones(0)
	{
		m_navFilter.setIncludeFlags(DT_POLYFLAGS_ALL ^ DT_POLYFLAGS_DISABLED);
		m_navFilter.setExcludeFlags(0);
		m_navFilter.setTraverseFlags(kBotLegendTraverseFlags);

		// CRITICAL: Respawn's Detour getCost() returns m_traverseCost[type] directly in WORLD UNITS!
		// Leaving it at 1.0f makes climbing cliffs 500x cheaper than walking through a doorway!
		for (int i = 0; i < DT_MAX_TRAVERSE_TYPES; ++i)
			m_navFilter.setTraverseCost(i, kTraverseCostBanned);
		m_navFilter.setTraverseCost(0, kTraverseCostDrop);
		m_navFilter.setTraverseCost(1, kTraverseCostJump);
		m_navFilter.setTraverseCost(2, kTraverseCostClimb);
		m_navFilter.setTraverseCost(4, kTraverseCostDrop);
		m_navFilter.setTraverseCost(5, kTraverseCostDropHigh);
		m_navFilter.setTraverseCost(8, kTraverseCostClimbMed);
	}

	CBotNavigator::~CBotNavigator()
	{
		Reset();
	}

	void CBotNavigator::Reset()
	{
		m_attachedNavMesh = nullptr;
		m_queryInitialized = false;
		m_sharedGraph.Reset();
		for (int i = 0; i < kMaxGlobalStuckZones; ++i)
			m_globalStuckZones[i] = GlobalStuckZone_t{};
		m_globalStuckCursor = 0;
		m_nextMapCacheSaveTime = 35.0f;
		m_lastSavedGraphNodes = 0;
		m_lastSavedStuckZones = 0;
		m_metrics.Reset(gpGlobals ? gpGlobals->curTime : 0.0f);
	}

	void CBotNavigator::LoadMapCache(const char* mapName)
	{
		if (!mapName || !mapName[0])
			return;
		char path[256];
		V_snprintf(path, sizeof(path), "platform/cfg/navcache_%s.bin", mapName);
		if (m_sharedGraph.LoadFromFile(path))
		{
			m_lastSavedGraphNodes = m_sharedGraph.GetNodeCount();
			Msg(eDLL_T::SERVER, "[BotNav] Loaded persistent road graph '%s' (%d nodes, %d edges)\n",
				path, m_sharedGraph.GetNodeCount(), m_sharedGraph.GetEdgeCount());
		}

		// Also load persistent bad-geo blacklist (rocks/crevices with repeated stuck hits)
		char stuckPath[256];
		V_snprintf(stuckPath, sizeof(stuckPath), "platform/cfg/navbad_%s.bin", mapName);
		FILE* f = std::fopen(stuckPath, "rb");
		if (f)
		{
			uint32_t magic = 0, cnt = 0;
			if (std::fread(&magic, sizeof(magic), 1, f) == 1 && std::fread(&cnt, sizeof(cnt), 1, f) == 1 &&
				magic == 0x4441424Eu && cnt <= static_cast<uint32_t>(kMaxGlobalStuckZones))
			{
				for (uint32_t i = 0; i < cnt; ++i)
				{
					float vals[4] = {};
					if (std::fread(vals, sizeof(vals), 1, f) != 1)
						break;
					GlobalStuckZone_t& z = m_globalStuckZones[i];
					z.active = true;
					z.pos = Vector3D(vals[0], vals[1], vals[2]);
					z.radius = Clamp(vals[3], 90.0f, 220.0f);
					z.expireTime = 999999.0f;
					z.hitCount = 3;
					m_globalStuckCursor = static_cast<int>((i + 1) % kMaxGlobalStuckZones);
				}
				m_lastSavedStuckZones = static_cast<int>(cnt);
			}
			std::fclose(f);
		}
	}

	void CBotNavigator::SaveMapCache(const char* mapName, float curTime)
	{
		if (!mapName || !mapName[0])
			return;
		if (m_sharedGraph.GetNodeCount() >= 20 && m_sharedGraph.GetNodeCount() >= m_lastSavedGraphNodes + 15)
		{
			char path[256];
			V_snprintf(path, sizeof(path), "platform/cfg/navcache_%s.bin", mapName);
			if (m_sharedGraph.SaveToFile(path))
			{
				m_lastSavedGraphNodes = m_sharedGraph.GetNodeCount();
				Msg(eDLL_T::SERVER, "[BotNav] Saved persistent road graph '%s' (%d nodes, %d edges)\n",
					path, m_sharedGraph.GetNodeCount(), m_sharedGraph.GetEdgeCount());
			}
		}

		int persistCount = 0;
		for (int i = 0; i < kMaxGlobalStuckZones; ++i)
		{
			if (m_globalStuckZones[i].active && m_globalStuckZones[i].hitCount >= 3 && curTime < m_globalStuckZones[i].expireTime)
				++persistCount;
		}
		if (persistCount > 0 && persistCount != m_lastSavedStuckZones)
		{
			char stuckPath[256], tmpPath[288];
			V_snprintf(stuckPath, sizeof(stuckPath), "platform/cfg/navbad_%s.bin", mapName);
			const uint32_t magic = 0x4441424Eu; // "NBAD"
			const uint32_t cnt = static_cast<uint32_t>(persistCount);

			bool skipOverwrite = false;
			if (FILE* existing = std::fopen(stuckPath, "rb"))
			{
				uint32_t eMagic = 0, eCnt = 0;
				if (std::fread(&eMagic, sizeof(eMagic), 1, existing) == 1 &&
					std::fread(&eCnt, sizeof(eCnt), 1, existing) == 1 &&
					eMagic == magic && eCnt >= cnt)
				{
					skipOverwrite = true;
				}
				std::fclose(existing);
			}

			if (!skipOverwrite)
			{
				V_snprintf(tmpPath, sizeof(tmpPath), "%s.%lu.tmp", stuckPath, static_cast<unsigned long>(GetCurrentProcessId()));
				FILE* f = std::fopen(tmpPath, "wb");
				if (f)
				{
					std::fwrite(&magic, sizeof(magic), 1, f);
					std::fwrite(&cnt, sizeof(cnt), 1, f);
					for (int i = 0; i < kMaxGlobalStuckZones; ++i)
					{
						const GlobalStuckZone_t& z = m_globalStuckZones[i];
						if (z.active && z.hitCount >= 3 && curTime < z.expireTime)
						{
							float vals[4] = { z.pos.x, z.pos.y, z.pos.z, z.radius };
							std::fwrite(vals, sizeof(vals), 1, f);
						}
					}
					std::fclose(f);
					if (MoveFileExA(tmpPath, stuckPath, MOVEFILE_REPLACE_EXISTING))
						m_lastSavedStuckZones = persistCount;
					else
						std::remove(tmpPath);
				}
			}
		}
	}

	void CBotNavigator::MaybeAutoSaveMapCache(const char* mapName, float curTime)
	{
		if (curTime < m_nextMapCacheSaveTime)
			return;
		m_nextMapCacheSaveTime = curTime + 75.0f;
		SaveMapCache(mapName, curTime);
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
			// 16,384-node A* pool paired with 3,500-iter sliced A* gives full cross-POI
			// routing around mountains & buildings with <0.35ms worst-case latency on 64k maps!
			if (dtStatusFailed(m_navQuery.init(nav, 16384)))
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

	void CBotNavigator::RecordGlobalStuckZone(const Vector3D& pos, float curTime)
	{
		// Merge into an existing active stuck zone within 120u
		for (int i = 0; i < kMaxGlobalStuckZones; ++i)
		{
			GlobalStuckZone_t& z = m_globalStuckZones[i];
			if (z.active && curTime < z.expireTime)
			{
				if ((z.pos - pos).Length2D() < 120.0f && fabsf(z.pos.z - pos.z) < 120.0f)
				{
					z.hitCount = (std::min)(z.hitCount + 1, 10);
					z.radius = (std::min)(120.0f + z.hitCount * 22.0f, 240.0f);
					z.expireTime = curTime + 45.0f;
					return;
				}
			}
		}

		GlobalStuckZone_t& slot = m_globalStuckZones[m_globalStuckCursor];
		m_globalStuckCursor = (m_globalStuckCursor + 1) % kMaxGlobalStuckZones;
		slot.active = true;
		slot.pos = pos;
		slot.radius = 125.0f;
		slot.expireTime = curTime + 45.0f;
		slot.hitCount = 1;
	}

	bool CBotNavigator::SegmentHitsGlobalStuckZone(const Vector3D& a, const Vector3D& b, float curTime, Vector3D& outZonePos) const
	{
		for (int i = 0; i < kMaxGlobalStuckZones; ++i)
		{
			const GlobalStuckZone_t& z = m_globalStuckZones[i];
			if (!z.active || curTime >= z.expireTime || z.hitCount < 2)
				continue;
			float lat = 0.0f, vert = 0.0f;
			ComputeSegmentDeviation(z.pos, a, b, lat, vert);
			if (lat < z.radius && vert < 140.0f)
			{
				outZonePos = z.pos;
				return true;
			}
		}
		return false;
	}

	// Medial-Axis Corridor Margin Inflation:
	// Raw Detour funnel waypoints sit directly on polygon corners (0u from rocks, walls, and
	// doorframe jambs). Push every intermediate non-jump waypoint 26-34u inward away from the
	// nearest NavMesh wall (and real 3D rocks!) while staying strictly inside walkable NavMesh.
	void CBotNavigator::InflateStraightPathWaypoints(const CPlayer* pBot,
		Vector3D* waypoints, const dtPolyRef* polyRefs, const bool* isJump, int count)
	{
		if (!m_attachedNavMesh || !m_queryInitialized || count < 3)
			return;

		constexpr float kDesiredWallClearance = 34.0f;
		constexpr float kMaxWallSearchRadius  = 48.0f;

		for (int i = 1; i < count - 1; ++i)
		{
			// Preserve exact launch/landing points for jump/climb links
			if (isJump && (isJump[i] || isJump[i + 1]))
				continue;

			const dtPolyRef ref = polyRefs ? polyRefs[i] : 0;
			if (!ref || !m_attachedNavMesh->isValidPolyRef(ref))
				continue;

			const rdVec3D wpRd(waypoints[i].x, waypoints[i].y, waypoints[i].z);
			float wallDist = kMaxWallSearchRadius;
			rdVec3D hitPos{};
			rdVec3D hitNormal{};
			if (dtStatusFailed(m_navQuery.findDistanceToWall(ref, &wpRd, kMaxWallSearchRadius, &m_navFilter, &wallDist, &hitPos, &hitNormal)))
				continue;

			if (wallDist < kDesiredWallClearance)
			{
				Vector3D pushDir(0.0f, 0.0f, 0.0f);
				if (wallDist > 0.5f)
				{
					pushDir = Vector3D(wpRd.x - hitPos.x, wpRd.y - hitPos.y, 0.0f);
				}
				else
				{
					// Vertex lies right on the wall edge — push toward the polygon's interior centroid!
					const dtMeshTile* tile = nullptr;
					const dtPoly* poly = nullptr;
					if (dtStatusSucceed(m_attachedNavMesh->getTileAndPolyByRef(ref, &tile, &poly)) && poly)
						pushDir = Vector3D(poly->center.x - wpRd.x, poly->center.y - wpRd.y, 0.0f);
				}

				const float pLen = pushDir.Length2D();
				if (pLen > 0.1f)
				{
					pushDir.x /= pLen;
					pushDir.y /= pLen;

					const float pushAmt = (std::min)(kDesiredWallClearance - wallDist, 28.0f);
					const rdVec3D targetRd(wpRd.x + pushDir.x * pushAmt, wpRd.y + pushDir.y * pushAmt, wpRd.z);

					rdVec3D movedRd{};
					dtPolyRef visited[8];
					int nVisited = 0;
					if (dtStatusSucceed(m_navQuery.moveAlongSurface(ref, &wpRd, &targetRd, &m_navFilter,
						&movedRd, visited, &nVisited, 8, DT_MOVEALONGSURFACE_USE_POLY_HEIGHT_FOR_RESULT)))
					{
						// Verify we didn't push into the opposite jamb of a narrow doorway!
						const dtPolyRef checkRef = (nVisited > 0) ? visited[nVisited - 1] : ref;
						float newWallDist = 0.0f;
						rdVec3D newHitPos{}, newHitNormal{};
						if (dtStatusSucceed(m_navQuery.findDistanceToWall(checkRef, &movedRd, kMaxWallSearchRadius, &m_navFilter,
							&newWallDist, &newHitPos, &newHitNormal)) && newWallDist > wallDist + 1.5f)
						{
							waypoints[i] = Vector3D(movedRd.x, movedRd.y, movedRd.z);
							++m_metrics.waypointsInflated;
						}
					}
				}
			}

			// Secondary 3D real-geometry rock/prop margin check perpendicular to segment direction:
			// If a static rock collision protrudes past the NavMesh polygon edge, nudge away cleanly!
			if (g_pEngineTraceServer)
			{
				const Vector3D seg = waypoints[i + 1] - waypoints[i - 1];
				const float segLen = seg.Length2D();
				if (segLen > 10.0f)
				{
					const float segYaw = atan2f(seg.y, seg.x) / kDegToRad;
					const float leftYaw  = NormalizeAngle(segYaw + 90.0f);
					const float rightYaw = NormalizeAngle(segYaw - 90.0f);
					bool doorL = false, doorR = false;
					const float clearL = TraceGeoForward(pBot, waypoints[i], leftYaw, 38.0f, 46.0f, nullptr, nullptr, &doorL);
					const float clearR = TraceGeoForward(pBot, waypoints[i], rightYaw, 38.0f, 46.0f, nullptr, nullptr, &doorR);

					if (!doorL && !doorR)
					{
						if (clearL < 18.0f && clearR > 30.0f)
						{
							const float rad = rightYaw * kDegToRad;
							waypoints[i].x += cosf(rad) * (20.0f - clearL);
							waypoints[i].y += sinf(rad) * (20.0f - clearL);
						}
						else if (clearR < 18.0f && clearL > 30.0f)
						{
							const float rad = leftYaw * kDegToRad;
							waypoints[i].x += cosf(rad) * (20.0f - clearR);
							waypoints[i].y += sinf(rad) * (20.0f - clearR);
						}
					}
				}
			}
		}
	}

	bool CBotNavigator::SnapToNearestNavPoint(const Vector3D& origin, Vector3D& outPoint)
	{
		if (!EnsureNavMeshReady())
			return false;

		const rdVec3D probe(origin.x, origin.y, origin.z);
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
		Vector3D* outWaypoints, bool* outIsJump, int maxWaypoints, int& outCount,
		bool* outPartial, const CPlayer* pBot, float curTime, const BotState_t* pState,
		const Vector3D* pThreatPos)
	{
		outCount = 0;
		if (outPartial) *outPartial = false;
		if (!outWaypoints || maxWaypoints <= 0 || !EnsureNavMeshReady())
			return false;

		++m_metrics.pathRequests;

		// Feed live stuck-rock & failed-climb zones + directional climb limits + Daniel Brewer's
		// Game AI Pro Ch. 25 tactical threat exposure zones into thread-local Detour cost context!
		struct ScopedBotCostContext
		{
			dtBotCostContext& ctx;
			explicit ScopedBotCostContext(dtBotCostContext& c) : ctx(c) {}
			~ScopedBotCostContext() { ctx.clear(); }
		};
		dtBotCostContext& costCtx = dtGetThreadBotCostContext();
		costCtx.clear();
		costCtx.active = true;
		costCtx.maxClimbHeight = 168.0f; // True Apex Legend 1-story container/wall/roof climb envelope!
		costCtx.dropDownCost = kTraverseCostDrop;
		costCtx.upwardClimbCost = 620.0f; // Realistic climb cost so Detour routes over climbable walls/crates
		if (curTime > 0.0f)
		{
			if (pState)
			{
				for (int i = 0; i < kMaxStuckAvoidPoints; ++i)
				{
					if (curTime < pState->stuckAvoidExpires[i])
					{
						const Vector3D& p = pState->stuckAvoidPoints[i];
						costCtx.addPenaltyZone(p.x, p.y, p.z, 175.0f, 18000.0f);
					}
				}
			}
			for (int i = 0; i < kMaxGlobalStuckZones; ++i)
			{
				const GlobalStuckZone_t& z = m_globalStuckZones[i];
				if (z.active && curTime < z.expireTime)
					costCtx.addPenaltyZone(z.pos.x, z.pos.y, z.pos.z, z.radius + 45.0f, 12000.0f);
			}
		}
		if (pThreatPos)
		{
			// Tactical threat zone: penalizes low-ground exposed polygons near the threat and gently
			// favors elevated high-ground polygons (+48u) so bots naturally flank via cover & ridges!
			costCtx.addThreatZone(pThreatPos->x, pThreatPos->y, pThreatPos->z, 1150.0f, 1650.0f, 0.22f);
		}
		ScopedBotCostContext costGuard(costCtx);

		// Same-floor tight vertical search FIRST so bots inside multi-story buildings
		// snap to their ACTUAL floor polygon rather than the roof or floor below!
		static const rdVec3D kStartExtents[4] = {
			rdVec3D(110.0f,  110.0f,   72.0f),
			rdVec3D(260.0f,  260.0f,  180.0f),
			rdVec3D(580.0f,  580.0f,  420.0f),
			rdVec3D(1200.0f, 1200.0f, 1200.0f),
		};
		static const rdVec3D kEndExtents[4] = {
			rdVec3D(140.0f,  140.0f,   96.0f),
			rdVec3D(340.0f,  340.0f,  240.0f),
			rdVec3D(720.0f,  720.0f,  600.0f),
			rdVec3D(1400.0f, 1400.0f, 8000.0f),
		};

		// Project 2D/ring goals (Z=0 on World's Edge/Olympus/KC) onto real map ground height!
		const Vector3D resolvedEnd = ResolveGroundGoalZ(pBot, start, end);

		const rdVec3D startRd(start.x, start.y, start.z);
		const dtNavMeshParams* navParams = m_attachedNavMesh->getParams();
		const bool hasReachTable = (navParams && navParams->traverseTableCount > 0);

		auto isLinkedPoly = [&](dtPolyRef ref) -> bool
		{
			if (!ref)
				return false;
			const dtMeshTile* tile = nullptr;
			const dtPoly* poly = nullptr;
			if (dtStatusFailed(m_attachedNavMesh->getTileAndPolyByRef(ref, &tile, &poly)) || !poly)
				return false;
			// DT_UNLINKED_POLY_GROUP (1) is Respawn's marker for disconnected "trash" polygons (crates/rocks)
			return (poly->groupId >= DT_FIRST_USABLE_POLY_GROUP) || (navParams && navParams->polyGroupCount < DT_MIN_POLY_GROUP_COUNT);
		};

		// Snap to nearest USABLE (linked, non-trash) polygon, optionally requiring reachability from fromRef
		auto snapUsablePoly = [&](const Vector3D& pos, const rdVec3D* extentsArr, int numExtents,
			dtPolyRef checkReachFromRef, dtPolyRef& outRef, rdVec3D& outNearest) -> bool
		{
			const rdVec3D probeRd(pos.x, pos.y, pos.z);
			outRef = 0;

			dtPolyRef rawRef = 0;
			rdVec3D rawNearest{};
			for (int i = 0; i < numExtents && !rawRef; ++i)
				m_navQuery.findNearestPoly(&probeRd, &extentsArr[i], &m_navFilter, &rawRef, &rawNearest);

			const bool rawLinked = isLinkedPoly(rawRef);
			const bool rawReachOk = (!checkReachFromRef || !hasReachTable || !rawRef)
				? true
				: m_navQuery.isGoalPolyReachable(checkReachFromRef, rawRef, false, 0);

			if (rawRef && rawLinked && rawReachOk)
			{
				outRef = rawRef;
				outNearest = rawNearest;
				return true;
			}

			// Search candidate polygons in an expanded box to escape unlinked rock/crate polys or rooftops!
			dtPolyRef candidates[64];
			int candCount = 0;
			const rdVec3D boxExt(440.0f, 440.0f, 260.0f);
			if (dtStatusSucceed(m_navQuery.queryPolygons(&probeRd, &boxExt, &m_navFilter, candidates, &candCount, 64)) && candCount > 0)
			{
				dtPolyRef bestReachRef = 0;
				rdVec3D bestReachPt{};
				float bestReachDistSq = 1e20f;

				dtPolyRef bestLinkedRef = 0;
				rdVec3D bestLinkedPt{};
				float bestLinkedDistSq = 1e20f;

				for (int i = 0; i < candCount; ++i)
				{
					const dtPolyRef cRef = candidates[i];
					if (!isLinkedPoly(cRef))
						continue;

					rdVec3D cpt{};
					if (dtStatusFailed(m_navQuery.closestPointOnPoly(cRef, &probeRd, &cpt, nullptr)))
						continue;

					const float dx = cpt.x - pos.x;
					const float dy = cpt.y - pos.y;
					const float dz = (cpt.z - pos.z) * 1.8f; // bias toward same floor
					const float dSq = dx * dx + dy * dy + dz * dz;

					if (dSq < bestLinkedDistSq)
					{
						bestLinkedDistSq = dSq;
						bestLinkedRef = cRef;
						bestLinkedPt = cpt;
					}

					if (checkReachFromRef && hasReachTable && m_navQuery.isGoalPolyReachable(checkReachFromRef, cRef, false, 0))
					{
						if (dSq < bestReachDistSq)
						{
							bestReachDistSq = dSq;
							bestReachRef = cRef;
							bestReachPt = cpt;
						}
					}
				}

				if (bestReachRef)
				{
					outRef = bestReachRef;
					outNearest = bestReachPt;
					return true;
				}
				if (bestLinkedRef)
				{
					outRef = bestLinkedRef;
					outNearest = bestLinkedPt;
					return true;
				}
			}

			if (rawRef)
			{
				outRef = rawRef;
				outNearest = rawNearest;
				return true;
			}
			return false;
		};

		dtPolyRef startRef = 0;
		rdVec3D nearestStart{};
		if (!snapUsablePoly(start, kStartExtents, 4, 0, startRef, nearestStart))
		{
			++m_metrics.pathFailures;
			++m_metrics.failStartSnap;
			return false;
		}

		// Google-Maps Hierarchical Macro Routing:
		// Run iteration-capped Detour A* up to 14,000u; for extreme cross-map goals (> 14,000u),
		// consult our verified CSharedNavGraph highway first to pick a real reachable map-entry portal!
		Vector3D queryEnd = resolvedEnd;
		const float totalDist2D = (resolvedEnd - start).Length2D();
		bool usedMacroPortal = false;
		if (totalDist2D > 14000.0f)
		{
			Vector3D macroPortal{};
			if (m_sharedGraph.FindNextMacroPortal(start, resolvedEnd, curTime, 3000.0f, 10000.0f, macroPortal))
			{
				queryEnd = macroPortal;
				usedMacroPortal = true;
			}
		}

		dtPolyRef endRef = 0;
		rdVec3D nearestEnd{};
		if (!snapUsablePoly(queryEnd, kEndExtents, 4, startRef, endRef, nearestEnd))
		{
			if (usedMacroPortal)
			{
				usedMacroPortal = false;
				if (!snapUsablePoly(resolvedEnd, kEndExtents, 4, startRef, endRef, nearestEnd))
				{
					++m_metrics.pathFailures;
					++m_metrics.failEndSnap;
					return false;
				}
			}
			else
			{
				++m_metrics.pathFailures;
				++m_metrics.failEndSnap;
				return false;
			}
		}

		if (hasReachTable && !m_navQuery.isGoalPolyReachable(startRef, endRef, false, 0))
			++m_metrics.failUnreachable;

		if (!usedMacroPortal && fabsf(nearestEnd.z - resolvedEnd.z) > 280.0f && outPartial)
			*outPartial = true;

		constexpr int kMaxPolys = 2048;
		dtPolyRef polyPath[kMaxPolys];
		unsigned char jumpTypes[kMaxPolys];
		int polyCount = 0;

		// Iteration-capped Sliced A* (3,500 iterations):
		// Covers 8,000u-14,000u around whole mountain ranges & buildings in <0.35ms worst-case,
		// and cleanly returns the best progress corridor toward the real pass if still in progress!
		dtStatus pathStatus = m_navQuery.initSlicedFindPath(startRef, endRef, &nearestStart, &nearestEnd, 0);
		if (dtStatusSucceed(pathStatus) || dtStatusInProgress(pathStatus))
		{
			int doneIters = 0;
			if (dtStatusInProgress(pathStatus))
				pathStatus = m_navQuery.updateSlicedFindPath(3500, &doneIters, &m_navFilter);
			pathStatus = m_navQuery.finalizeSlicedFindPath(polyPath, jumpTypes, &polyCount, kMaxPolys, &m_navFilter);
		}

		if (dtStatusFailed(pathStatus) || polyCount <= 0)
		{
			++m_metrics.pathFailures;
			return false;
		}

		const bool isPartialStatus = dtStatusDetail(pathStatus, DT_PARTIAL_RESULT) || dtStatusDetail(pathStatus, DT_OUT_OF_NODES);
		if (isPartialStatus && !usedMacroPortal && outPartial)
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
			&straightCount, cap, kBotLegendTraverseFlags, DT_STRAIGHTPATH_CONTINUE_AFTER_JUMP);

		if (dtStatusFailed(straightStatus) || straightCount <= 0)
		{
			outWaypoints[0] = Vector3D(nearestEnd.x, nearestEnd.y, nearestEnd.z);
			if (outIsJump) outIsJump[0] = false;
			outCount = 1;
			++m_metrics.navMeshSuccess;
			return true;
		}

		for (int i = 0; i < straightCount; ++i)
		{
			outWaypoints[i] = Vector3D(straightPts[i].x, straightPts[i].y, straightPts[i].z);
			if (outIsJump)
				outIsJump[i] = (straightJumps[i] != DT_NULL_TRAVERSE_TYPE);
		}
		outCount = straightCount;

		// Inflate straight-path corners away from rocks, cliffs, pillars, and doorframe edges!
		InflateStraightPathWaypoints(pBot, outWaypoints, straightRefs, outIsJump, straightCount);

		if (outPartial && !usedMacroPortal)
		{
			const Vector3D& lastWp = outWaypoints[straightCount - 1];
			const float endDist2D = (lastWp - resolvedEnd).Length2D();
			const float endDistZ = fabsf(lastWp.z - resolvedEnd.z);
			if (endDist2D > 300.0f || endDistZ > 220.0f)
				*outPartial = true;
		}

		if (outPartial && *outPartial)
			++m_metrics.navMeshPartial;
		else
			++m_metrics.navMeshSuccess;

		return true;
	}

	bool CBotNavigator::FindSafePath(const Vector3D& start, const Vector3D& end,
		const Vector3D* pAvoidThreatPos,
		Vector3D* outWaypoints, bool* outIsJump, int maxWaypoints, int& outCount,
		bool* outPartial, const CPlayer* pBot, float curTime, const BotState_t* pState)
	{
		// Also check if the straight corridor hits a known server-wide dynamic stuck zone ("Live Traffic")!
		Vector3D avoidPos{};
		bool hasAvoid = false;
		float avoidOffsetDist = 480.0f;

		if (pAvoidThreatPos)
		{
			avoidPos = *pAvoidThreatPos;
			hasAvoid = true;
		}
		else if (curTime > 0.0f && SegmentHitsGlobalStuckZone(start, end, curTime, avoidPos))
		{
			hasAvoid = true;
			avoidOffsetDist = 320.0f;
		}

		if (hasAvoid && EnsureNavMeshReady() && maxWaypoints >= 8)
		{
			const Vector3D seg = end - start;
			const float segLen = seg.Length2D();
			if (segLen > 380.0f && segLen < 7000.0f)
			{
				float latDist = 0.0f, vertDist = 0.0f;
				ComputeSegmentDeviation(avoidPos, start, end, latDist, vertDist);
				if (latDist < 400.0f && vertDist < 280.0f)
				{
					Vector3D dir(seg.x / segLen, seg.y / segLen, 0.0f);
					Vector3D perp(-dir.y, dir.x, 0.0f);

					const Vector3D toAvoid = avoidPos - start;
					if ((toAvoid.x * perp.x + toAvoid.y * perp.y) > 0.0f)
						perp = Vector3D(-perp.x, -perp.y, 0.0f);

					const Vector3D mid = (start + end) * 0.5f;
					Vector3D flankAnchor = mid + perp * avoidOffsetDist;
					Vector3D snappedFlank{};
					if (SnapToNearestNavPoint(flankAnchor, snappedFlank))
					{
						Vector3D leg1[kMaxBotWaypoints];
						bool leg1Jump[kMaxBotWaypoints];
						int c1 = 0;
						bool p1 = false;
						if (FindPath(start, snappedFlank, leg1, leg1Jump, maxWaypoints / 2, c1, &p1, pBot, curTime, pState) && c1 > 0 && !p1)
						{
							Vector3D leg2[kMaxBotWaypoints];
							bool leg2Jump[kMaxBotWaypoints];
							int c2 = 0;
							bool p2 = false;
							if (FindPath(snappedFlank, end, leg2, leg2Jump, maxWaypoints - c1, c2, &p2, pBot, curTime, pState) && c2 > 0)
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

		return FindPath(start, end, outWaypoints, outIsJump, maxWaypoints, outCount, outPartial, pBot, curTime, pState, pAvoidThreatPos);
	}

	bool CBotNavigator::FindCombatHighGroundLedge(const CPlayer* pBot, const Vector3D& threatPos,
		Vector3D& outApproachPos, Vector3D& outLedgeTop, float& outWallYaw) const
	{
		if (!pBot || !g_pEngineTraceServer)
			return false;

		const Vector3D origin = pBot->GetAbsOrigin();
		const Vector3D threatEye = threatPos + Vector3D(0.0f, 0.0f, 56.0f);
		const float toThreatYaw = VectorToAngles(threatPos - origin).y;

		// Scan 6 radial sectors around the bot for climbable shipping containers, crates, or 1-story roofs
		// that elevate the bot by +42..+168u AND grant verified firing LOS onto the threat!
		static const float kScanRelDegs[6] = { 0.0f, 55.0f, -55.0f, 115.0f, -115.0f, 180.0f };
		float bestScore = -1e9f;
		bool found = false;

		for (int i = 0; i < 6; ++i)
		{
			const float scanYaw = NormalizeAngle(toThreatYaw + kScanRelDegs[i]);
			const float rad = scanYaw * kDegToRad;
			const Vector3D dir(cosf(rad), sinf(rad), 0.0f);

			bool hitDoor = false;
			Vector3D wallHit{};
			Vector3D wallNormal{};
			const float wallDist = TraceGeoForward(pBot, origin, scanYaw, 210.0f, 52.0f, nullptr, &wallHit, &hitDoor, &wallNormal);
			if (hitDoor || wallDist < 22.0f || wallDist >= 200.0f)
				continue;

			// Approach spot 46u in front of the wall face
			const Vector3D approachPos = wallHit - dir * 46.0f;
			const Vector3D probeOrg(approachPos.x, approachPos.y, origin.z);
			float ledgeH = 0.0f;
			float wallYaw = scanYaw;
			if (!ValidateClimbableLedge(pBot, probeOrg, scanYaw, ledgeH, &wallYaw))
				continue;
			if (ledgeH < 42.0f || ledgeH > 168.0f)
				continue;

			const float wRad = wallYaw * kDegToRad;
			const Vector3D ledgeTop(wallHit.x + cosf(wRad) * 28.0f, wallHit.y + sinf(wRad) * 28.0f, origin.z + ledgeH);
			// Verify the high ground actually gives clear LOS onto the enemy!
			if (!CBotCombat::HasLineOfSight(ledgeTop + Vector3D(0.0f, 0.0f, 58.0f), threatEye))
				continue;

			const float elevOverThreat = ledgeTop.z - threatPos.z;
			const float score = ledgeH * 1.25f + Clamp(elevOverThreat, -80.0f, 180.0f) * 0.75f - wallDist * 0.35f;
			if (score > bestScore)
			{
				bestScore = score;
				outApproachPos = Vector3D(approachPos.x, approachPos.y, origin.z);
				outLedgeTop = ledgeTop;
				outWallYaw = wallYaw;
				found = true;
			}
		}

		return found;
	}

	bool CBotNavigator::FindRandomReachablePoint(const Vector3D& origin, float minDist, float maxDist, Vector3D& outPoint)
	{
		if (EnsureNavMeshReady())
		{
			const rdVec3D startRd(origin.x, origin.y, origin.z);
			const rdVec3D startExt(220.0f, 220.0f, 180.0f);
			dtPolyRef startRef = 0;
			rdVec3D nearestStart{};
			m_navQuery.findNearestPoly(&startRd, &startExt, &m_navFilter, &startRef, &nearestStart);

			const dtNavMeshParams* params = m_attachedNavMesh->getParams();
			const bool hasReachTable = (startRef != 0 && params && params->traverseTableCount > 0);

			const rdVec3D extents(320.0f, 320.0f, 240.0f);
			for (int attempt = 0; attempt < 12; ++attempt)
			{
				const float angle = (static_cast<float>(rand()) / static_cast<float>(RAND_MAX)) * 2.0f * kPi;
				const float dist = minDist + (static_cast<float>(rand()) / static_cast<float>(RAND_MAX)) * (maxDist - minDist);

				const rdVec3D probe(origin.x + cosf(angle) * dist, origin.y + sinf(angle) * dist, origin.z);
				dtPolyRef ref = 0;
				rdVec3D nearest{};
				if (dtStatusSucceed(m_navQuery.findNearestPoly(&probe, &extents, &m_navFilter, &ref, &nearest)) && ref)
				{
					if (hasReachTable && !m_navQuery.isGoalPolyReachable(startRef, ref, false, 0))
						continue;
					const float dx = nearest.x - origin.x;
					const float dy = nearest.y - origin.y;
					if ((dx * dx + dy * dy) >= (minDist * minDist * 0.25f) && fabsf(nearest.z - origin.z) < 320.0f)
					{
						outPoint = Vector3D(nearest.x, nearest.y, nearest.z);
						return true;
					}
				}
			}
		}

		// Fallback on NavMesh-less maps (Olympus): pick a verified node from our live Shared Road Graph!
		const int nodeCount = m_sharedGraph.GetNodeCount();
		if (nodeCount > 4)
		{
			for (int attempt = 0; attempt < 12; ++attempt)
			{
				const int idx = rand() % nodeCount;
				const Vector3D& p = m_sharedGraph.GetNode(idx).pos;
				const float d = (p - origin).Length2D();
				if (d >= minDist && d <= maxDist)
				{
					outPoint = p;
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

		// Ground-project 2D goals (like Survival Ring Center at Z=0 on World's Edge/Olympus)
		const Vector3D effGoalPos = ResolveGroundGoalZ(pPlayer, origin, goalPos);

		// If the bot was NOT in locomotion recently (e.g. dueling in combat, holding cover,
		// healing, reviving, or skydiving), reset the stuck progress timer so returning to
		// movement NEVER fires a false-positive stuck event!
		if (state.lastLocomotionCallTime < 0.0f || (curTime - state.lastLocomotionCallTime) > 0.25f)
		{
			state.lastProgressPos = origin;
			state.lastProgressTime = curTime;
			state.consecutiveStuckCount = 0;
			state.stuckEscapeRetries = 0;
		}
		state.lastLocomotionCallTime = curTime;

		// Live navigation KPI sampling (distance moved + speed)
		if (state.hasMetricPos)
		{
			const float stepD = (origin - state.lastMetricPos).Length2D();
			if (stepD < 250.0f) // ignore teleports / respawns
				m_metrics.totalDistanceMoved += static_cast<double>(stepD);
		}
		state.lastMetricPos = origin;
		state.hasMetricPos = true;

		const Vector3D toFinal = effGoalPos - origin;
		const float finalDist2D = sqrtf(toFinal.x * toFinal.x + toFinal.y * toFinal.y);
		const float finalDistZ = fabsf(toFinal.z);

		if (finalDist2D <= arrivalDist && finalDistZ <= 120.0f)
		{
			outMoveLookAngles = VectorToAngles(toFinal);
			state.consecutiveStuckCount = 0;
			state.inStuckEscape = false;
			state.outsideCorridorSince = -1.0f;
			state.wpNoProgressSince = -1.0f;
			state.hasLookaheadCarrot = false;
			state.lookaheadObstacleAhead = false;
			state.goalCommitUntil = curTime;
			g_BotRLBridge.OnBotWaypointCompleted(pPlayer->GetEdict(), true, curTime);
			return true;
		}

		m_metrics.speedAccum += static_cast<double>(speed2D);
		++m_metrics.speedSamples;
		if (onGround && speed2D < 35.0f && !state.inStuckEscape && state.doorDetectedTime < 0.0f)
			++m_metrics.lowSpeedSamples;

		// Record breadcrumb history AND teach the server-wide Shared Road Graph!
		if (onGround && speed2D > 70.0f && state.cachedCenterClear > 105.0f && !state.inStuckEscape)
		{
			state.RecordClearPosition(origin);
			if (curTime - state.lastGraphRecordTime > 0.55f)
			{
				state.lastGraphRecordTime = curTime;
				const bool nearDoor = (state.doorDetectedTime >= 0.0f);
				state.lastGraphNodeIdx = m_sharedGraph.RecordWalkablePosition(pPlayer, origin, state.lastGraphNodeIdx, nearDoor, curTime);
			}
		}

		state.navMeshActive = EnsureNavMeshReady();

		// ---------------------------------------------------------------------
		// 1. StuckEscapeProcedure Execution (when active)
		// ---------------------------------------------------------------------
		if (state.inStuckEscape)
		{
			const float escapeDist2D = (state.stuckEscapeTarget - origin).Length2D();
			if (escapeDist2D < 64.0f || curTime >= state.stuckEscapeUntil)
			{
				state.inStuckEscape = false;
				state.nextRepathTime = curTime;
				state.lastProgressPos = origin;
				state.lastProgressTime = curTime;
			}
		}

		// ---------------------------------------------------------------------
		// 2. Corridor Deviation Validation (updateWaypointProgress)
		// ---------------------------------------------------------------------
		bool forceCorridorRepath = false;
		if (!state.inStuckEscape && state.waypointCount > 0 && state.currentWaypoint < state.waypointCount)
		{
			const Vector3D& curWp = state.waypoints[state.currentWaypoint];
			float latDev = 0.0f, vertDev = 0.0f;
			ComputeSegmentDeviation(origin, state.prevWaypointPos, curWp, latDev, vertDev);

			if (vertDev > 96.0f)
			{
				forceCorridorRepath = true;
			}
			else if (latDev > 175.0f)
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
			if (curWpDist2D > state.lastWpDist2D + 145.0f)
				forceCorridorRepath = true;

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
		// 3. Macro Route Planning: Detour NavMesh (16k sliced A* + Wall Inflation)
		//    OR Shared Dynamic 3D Road Graph (Olympus & off-mesh fallback)
		// ---------------------------------------------------------------------
		const float goalMovedSqr = (effGoalPos - state.pathGoal).LengthSqr();
		const float goalReplanThresh = (finalDist2D < 360.0f) ? 160.0f : 360.0f;
		const bool needRepath = !state.inStuckEscape && (
			forceCorridorRepath ||
			(state.waypointCount <= 0) ||
			(state.currentWaypoint >= state.waypointCount) ||
			(curTime >= state.nextRepathTime) ||
			(goalMovedSqr > (goalReplanThresh * goalReplanThresh)));

		const bool airborneFalling = (!onGround && fabsf(vel.z) > 140.0f);
		if (!airborneFalling && needRepath && (canRepathThisTick || state.waypointCount <= 0 || forceCorridorRepath))
		{
			state.outsideCorridorSince = -1.0f;
			state.lastPathFailed = false;
			state.lastPathPartial = false;
			state.usingGraphPath = false;

			if (finalDist2D < 480.0f && HasDirectGeoClearance(pPlayer, origin, effGoalPos, 500.0f))
			{
				state.waypoints[0] = effGoalPos;
				state.waypointIsJump[0] = false;
				state.waypointCount = 1;
				state.currentWaypoint = 0;
				state.prevWaypointPos = origin;
				state.pathGoal = effGoalPos;
			}
			else if (state.navMeshActive)
			{
				int count = 0;
				bool isPartial = false;
				const bool useSafePath = (pAvoidThreatPos != nullptr &&
					state.NextRand01() < autoplayer_pathfinding_make_safe_paths_probability.GetFloat()) ||
					(state.consecutiveStuckCount >= 1);

				const bool found = useSafePath
					? FindSafePath(origin, effGoalPos, pAvoidThreatPos, state.waypoints, state.waypointIsJump, kMaxBotWaypoints, count, &isPartial, pPlayer, curTime, &state)
					: FindPath(origin, effGoalPos, state.waypoints, state.waypointIsJump, kMaxBotWaypoints, count, &isPartial, pPlayer, curTime, &state);

				if (found && count > 0)
				{
					state.waypointCount = count;
					state.currentWaypoint = (count > 1) ? 1 : 0;
					state.prevWaypointPos = origin;
					state.pathGoal = effGoalPos;
					state.lastPathPartial = isPartial;
				}
				else
				{
					// Try Shared Road Graph before declaring failure!
					int gCount = 0;
					if (m_sharedGraph.FindGraphPath(origin, effGoalPos, curTime, state.waypoints, kMaxBotWaypoints, gCount) && gCount > 0)
					{
						for (int i = 0; i < gCount; ++i) state.waypointIsJump[i] = false;
						state.waypointCount = gCount;
						state.currentWaypoint = (gCount > 1) ? 1 : 0;
						state.prevWaypointPos = origin;
						state.pathGoal = effGoalPos;
						state.usingGraphPath = true;
						++m_metrics.graphPathSuccess;
					}
					else
					{
						state.lastPathFailed = true;
						Vector3D navEscape{};
						if (SnapToNearestNavPoint(origin, navEscape) && (navEscape - origin).Length2D() > 72.0f)
						{
							state.waypoints[0] = navEscape;
							state.waypointIsJump[0] = false;
							state.waypoints[1] = effGoalPos;
							state.waypointIsJump[1] = false;
							state.waypointCount = 2;
							state.currentWaypoint = 0;
						}
						else
						{
							state.waypoints[0] = effGoalPos;
							state.waypointIsJump[0] = false;
							state.waypointCount = 1;
							state.currentWaypoint = 0;
						}
						state.prevWaypointPos = origin;
						state.pathGoal = effGoalPos;
					}
				}
			}
			else
			{
				// Map has NO .nm NavMesh (e.g., Olympus): use our server-wide Shared 3D Road Graph A*!
				int gCount = 0;
				if (finalDist2D > 420.0f &&
					m_sharedGraph.FindGraphPath(origin, effGoalPos, curTime, state.waypoints, kMaxBotWaypoints, gCount) && gCount > 0)
				{
					for (int i = 0; i < gCount; ++i) state.waypointIsJump[i] = false;
					state.waypointCount = gCount;
					state.currentWaypoint = (gCount > 1) ? 1 : 0;
					state.prevWaypointPos = origin;
					state.pathGoal = effGoalPos;
					state.usingGraphPath = true;
					++m_metrics.graphPathSuccess;
				}
				else
				{
					state.waypoints[0] = effGoalPos;
					state.waypointIsJump[0] = false;
					state.waypointCount = 1;
					state.currentWaypoint = 0;
					state.prevWaypointPos = origin;
					state.pathGoal = effGoalPos;
				}
			}

			state.lastWpDist2D = (state.waypoints[state.currentWaypoint] - origin).Length2D();
			state.wpNoProgressSince = curTime;
			// Don't discard healthy Detour/Graph routes every 2s — let bots follow their planned
			// waypoints cleanly for 5.5s unless blocked, off-corridor, or the goal moves significantly!
			const float repathBase = ((state.navMeshActive || state.usingGraphPath) && state.waypointCount > 1 && !state.lastPathFailed && state.consecutiveStuckCount == 0) ? 5.5f : 1.5f;
			state.nextRepathTime = curTime + repathBase + state.rngSeed * 0.65f;
		}

		// Advance waypoints cleanly as we reach them
		if (!state.inStuckEscape)
		{
			while (state.currentWaypoint < state.waypointCount)
			{
				const Vector3D wpDelta = state.waypoints[state.currentWaypoint] - origin;
				const float wpDist2D = sqrtf(wpDelta.x * wpDelta.x + wpDelta.y * wpDelta.y);
				const float advanceRad = (state.currentWaypoint + 1 < state.waypointCount)
					? (state.cachedIndoors ? 62.0f : 82.0f)
					: 56.0f;
				if (wpDist2D < advanceRad && fabsf(wpDelta.z) < 96.0f)
				{
					state.prevWaypointPos = state.waypoints[state.currentWaypoint];
					++state.currentWaypoint;
					if (state.waypointCount > 1)
						g_BotRLBridge.OnBotWaypointCompleted(pPlayer->GetEdict(), false, curTime);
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

		// Compute Pure-Pursuit Lookahead Carrot along our planned polyline!
		const bool curWpIsJump = !state.inStuckEscape &&
			(state.currentWaypoint < state.waypointCount) &&
			state.waypointIsJump[state.currentWaypoint];

		const float carrotDist = (state.cachedIndoors || state.doorDetectedTime >= 0.0f)
			? 72.0f
			: Clamp(108.0f + speed2D * 0.25f, 105.0f, 195.0f);

		Vector3D moveTarget = ComputePurePursuitCarrot(origin, state, effGoalPos, carrotDist);
		state.lookaheadCarrotPos = moveTarget;
		state.hasLookaheadCarrot = !state.inStuckEscape;

		// ---------------------------------------------------------------------
		// 4. Google-Maps Continuous Multi-Segment Lookahead + True 3D Climb
		//    Validation + 12-Ray Swept-Corridor Context Steering
		// ---------------------------------------------------------------------
		const bool closeToFinalGoal = (!state.inStuckEscape && finalDist2D < 165.0f && finalDistZ < 85.0f);

		if (curTime >= state.nextGeoScanTime)
		{
			state.nextGeoScanTime = curTime + 0.10f + state.rngSeed * 0.03f;
			state.cachedIndoors = ProbeIsIndoors(pPlayer, origin);
			state.lookaheadObstacleAhead = false;

			// String-pull / corner-cut up to 2 waypoints ahead ONLY outdoors & away from doors
			if (!state.inStuckEscape && !curWpIsJump && !state.cachedIndoors && state.doorDetectedTime < 0.0f)
			{
				for (int skip = 0; skip < 2 && state.currentWaypoint + 1 < state.waypointCount; ++skip)
				{
					if (state.waypointIsJump[state.currentWaypoint + 1])
						break;
					if (HasDirectGeoClearance(pPlayer, origin, state.waypoints[state.currentWaypoint + 1], 560.0f))
					{
						state.prevWaypointPos = origin;
						++state.currentWaypoint;
						state.lastWpDist2D = (state.waypoints[state.currentWaypoint] - origin).Length2D();
					}
					else
					{
						break;
					}
				}
				moveTarget = ComputePurePursuitCarrot(origin, state, effGoalPos, carrotDist);
				state.lookaheadCarrotPos = moveTarget;
			}

			const Vector3D probeOrigin = origin;
			const Vector3D rawDelta = moveTarget - origin;
			const float baseYaw = VectorToAngles(rawDelta).y;

			// A. Multi-Segment Google-Maps Forward Lookahead (380u player-width corridor sweep!)
			//    Detects rocks, walls, and blocked entries LONG before the bot ever collides with them!
			//    Also captures center waist (h=44) and chest (h=68) probes directly to avoid 2 duplicate rays.
			bool corridorHitDoor = false;
			Vector3D corridorHitPos{};
			CorridorCenterProbe_t centerProbe{};
			const float lookaheadRange = state.cachedIndoors ? 220.0f : 380.0f;
			const float corridorClear = TracePlayerCorridorForward(pPlayer, probeOrigin, baseYaw, lookaheadRange,
				&corridorHitDoor, &corridorHitPos, &centerProbe);

			// Multi-height center probes (shin, waist, chest, headroom) + true CBaseEntity door check
			const bool hitPropChest = centerProbe.hitPropChest;
			const bool hitDoorChest = centerProbe.hitDoorChest;
			const bool hitDoorWaist = centerProbe.hitDoorWaist;
			const Vector3D wallNormalChest = centerProbe.wallNormalChest;
			const float shinDist  = TraceGeoForward(pPlayer, probeOrigin, baseYaw, 88.0f, 22.0f);
			const float waistDist = centerProbe.waistDist;
			const float chestDist = centerProbe.chestDist;
			const float headDist  = TraceGeoForward(pPlayer, probeOrigin, baseYaw, 90.0f, 88.0f);
			const bool facingDoor = (hitDoorChest || hitDoorWaist || corridorHitDoor) && ((std::min)(waistDist, chestDist) < 130.0f);

			const float effCenterClear = facingDoor ? lookaheadRange : (std::min)(corridorClear, (std::min)(waistDist, chestDist));
			state.cachedCenterClear = effCenterClear;

			// Ground continuity lookahead at BOTH 95u and 180u:
			// Distinguish TRUE bottomless voids (!hasGround within 1400u, e.g. Olympus abyss)
			// from safe Apex zero-fall-damage drops onto lower floors (Cage/Watchtower/Fragment floor holes!).
			float slopeNear = 0.0f, slopeFar = 0.0f, groundNormNear = 1.0f, groundNormFar = 1.0f;
			const bool hasGroundNear = ProbeGroundAhead(pPlayer, probeOrigin, baseYaw, 95.0f, slopeNear, &groundNormNear);
			const bool hasGroundFar  = (effCenterClear < 175.0f) || ProbeGroundAhead(pPlayer, probeOrigin, baseYaw, 180.0f, slopeFar, &groundNormFar);
			state.cachedSlopeZ = slopeNear;

			const bool wantDescend = curWpIsJump || (moveTarget.z < origin.z - 45.0f) || (effGoalPos.z < origin.z - 80.0f);
			const bool trueVoidAhead = (!hasGroundNear || !hasGroundFar);
			const bool badUnwalkableDrop = (hasGroundNear && slopeNear < -180.0f && groundNormNear < 0.62f);
			const bool unwantedHighDrop = !wantDescend && ((hasGroundNear && slopeNear < -240.0f) || (hasGroundFar && slopeFar < -260.0f));
			state.cachedCliffAhead = (trueVoidAhead || badUnwalkableDrop || unwantedHighDrop);

			// Also flag steep unwalkable rock slopes directly ahead (normal.z < 0.65 AND rising sharply!)
			const bool steepRockSlopeAhead = (hasGroundNear && groundNormNear < 0.64f && slopeNear > 34.0f);

			// Proactive Lookahead Warning: obstacle detected 110..340u ahead along active path!
			if (!facingDoor && !closeToFinalGoal && (corridorClear < lookaheadRange * 0.85f || steepRockSlopeAhead))
			{
				state.lookaheadObstacleAhead = true;
				state.lookaheadObstaclePos = corridorHitPos;
			}

			// Low overhead beam / pipe / duct -> crouch smoothly right underneath!
			if (!facingDoor && waistDist > 100.0f && headDist < 66.0f && !closeToFinalGoal)
			{
				state.crouchForCeilingUntil = curTime + 0.45f;
			}

			// Smart Door Detection: pulse IN_USE (rising edge!) to open doors cleanly
			if (facingDoor || (hitPropChest && chestDist < 72.0f))
			{
				state.doorUseUntil = curTime + 0.22f;
				if (state.doorDetectedTime < 0.0f)
					state.doorDetectedTime = curTime;
			}
			else
			{
				state.doorDetectedTime = -1.0f;
			}

			static const float kRayAngles[kMaxDebugFeelers] = {
				0.0f, 18.0f, -18.0f, 38.0f, -38.0f, 65.0f, -65.0f, 96.0f, -96.0f, 135.0f, -135.0f, 180.0f
			};

			const Vector3D teamSep = ComputeTeammateSeparation(pPlayer);
			const float sepLen = teamSep.Length2D();
			// Only populate non-steering feelers when visual debug overlay OR RL observation consumer is active
			const bool needAuxFeelers =
				(bot_debug_draw.GetInt() >= 2 && bot_debug_draw_nav.GetBool()) ||
				(bot_rl_policy.GetBool() && g_BotRLBridge.IsPolicyLoaded()) ||
				g_BotRLBridge.IsTrainingActive();
			state.debugFeelerCount = needAuxFeelers ? kMaxDebugFeelers : 0;

			auto fillAuxFeelers = [&](float ray0Len, float otherLen, int ray0Status, bool checkWallStatus, float wallFollowChosenYaw, bool useWallFollowStatus)
			{
				if (!needAuxFeelers)
					return;

				const Vector3D feelerOrigin = probeOrigin + Vector3D(0.0f, 0.0f, 52.0f);
				// Reuse already-traced center distance for i == 0 (baseYaw)
				const float fwdRad = baseYaw * kDegToRad;
				const float d0 = (std::min)(ray0Len, (std::min)(waistDist, chestDist));
				state.debugFeelers[0].start = feelerOrigin;
				state.debugFeelers[0].end = Vector3D(
					feelerOrigin.x + cosf(fwdRad) * (14.0f + d0),
					feelerOrigin.y + sinf(fwdRad) * (14.0f + d0),
					feelerOrigin.z);
				if (useWallFollowStatus)
				{
					const bool isChosen = fabsf(NormalizeAngle(baseYaw - wallFollowChosenYaw)) < 18.0f;
					state.debugFeelers[0].status = isChosen ? 4 : ((d0 < 65.0f) ? 1 : 0);
				}
				else
				{
					state.debugFeelers[0].status = ray0Status;
				}

				for (int i = 1; i < kMaxDebugFeelers; ++i)
				{
					const float rayYaw = NormalizeAngle(baseYaw + kRayAngles[i]);
					Vector3D endPt{};
					const float d = TraceGeoForward(pPlayer, probeOrigin, rayYaw, otherLen, 52.0f, nullptr, &endPt);
					state.debugFeelers[i].start = feelerOrigin;
					state.debugFeelers[i].end = endPt;
					if (useWallFollowStatus)
					{
						const bool isChosen = fabsf(NormalizeAngle(rayYaw - wallFollowChosenYaw)) < 18.0f;
						state.debugFeelers[i].status = isChosen ? 4 : ((d < 65.0f) ? 1 : 0);
					}
					else if (checkWallStatus)
					{
						state.debugFeelers[i].status = (d < 65.0f) ? 1 : 0;
					}
					else
					{
						state.debugFeelers[i].status = 0;
					}
				}
			};

			// True 3D Climbability Check (only when a real vertical wall/obstacle is within 124u,
			// skipping walkable hills/slopes & mid-air falling!)
			bool canClimbAhead = false;
			float validatedLedgeH = 0.0f;
			float validatedWallYaw = baseYaw;
			const bool walkableUphillOnly = (chestDist >= 124.0f && waistDist < 124.0f && centerProbe.wallNormalWaist.z > 0.50f);
			if (!facingDoor && !state.cachedCliffAhead && !airborneFalling && !walkableUphillOnly &&
				(waistDist < 124.0f || chestDist < 124.0f))
			{
				if (ValidateClimbableLedge(pPlayer, probeOrigin, baseYaw, validatedLedgeH, &validatedWallYaw))
				{
					canClimbAhead = true;
					++m_metrics.climbsValidatedOk;
				}
				else
				{
					++m_metrics.climbsRejectedUnclimbable;
				}
			}

			// Early Unclimbable Jump-Link Rejection:
			// If Detour gave us an upward jump/climb waypoint onto a genuinely unclimbable cliff (> 170u
			// or ValidateClimbableLedge rejected once within 155u), ban it in Detour A* so we route around!
			if (curWpIsJump && rawDelta.z > 42.0f && rawDelta.Length2D() < 165.0f && !canClimbAhead &&
				(rawDelta.z > 172.0f || (rawDelta.Length2D() < 135.0f && (corridorClear < 120.0f || chestDist < 110.0f || steepRockSlopeAhead))))
			{
				RecordGlobalStuckZone(moveTarget, curTime);
				RecordGlobalStuckZone(corridorHitPos, curTime);
				state.AddStuckAvoidPoint(moveTarget, curTime, 30.0f);
				state.AddStuckAvoidPoint(corridorHitPos, curTime, 30.0f);
				state.nextRepathTime = curTime;
				++m_metrics.proactiveReroutes;
			}

			// Bug2 Wall & Olympus Void-Coastline Contour Following:
			// Handles BOTH solid dead-end walls AND Olympus floating-island cliffs (follows the
			// island rim smoothly until a bridge or walkable passage crosses toward the goal!)
			const bool geoFallbackMode = (!state.navMeshActive || state.lastPathFailed || state.lastPathPartial || state.consecutiveStuckCount >= 1);
			if (state.wallFollowActive)
			{
				const bool directClearToGoal = (corridorClear > 175.0f && !state.cachedCliffAhead && !steepRockSlopeAhead);
				const bool madeBug2Progress = (finalDist2D < state.wallFollowStartGoalDist - 75.0f);
				if (curTime >= state.wallFollowUntil || facingDoor ||
					(directClearToGoal && (madeBug2Progress || (!state.cachedIndoors && curTime > state.wallFollowUntil - 3.6f))))
				{
					state.wallFollowActive = false;
				}
			}
			else if (geoFallbackMode && !facingDoor && !closeToFinalGoal && !state.inStuckEscape &&
				!canClimbAhead && (corridorClear < 105.0f || state.cachedCliffAhead))
			{
				// Choose whichever perimeter/coastline side has solid ground + doorway / deeper open corridor
				float leftScore = 0.0f, rightScore = 0.0f;
				for (float deg : { 35.0f, 65.0f, 95.0f })
				{
					bool dL = false, dR = false;
					const float yL = NormalizeAngle(baseYaw + deg);
					const float yR = NormalizeAngle(baseYaw - deg);
					const float cL = TracePlayerCorridorForward(pPlayer, probeOrigin, yL, 240.0f, &dL);
					const float cR = TracePlayerCorridorForward(pPlayer, probeOrigin, yR, 240.0f, &dR);
					float sL = 0.0f, sR = 0.0f;
					const bool gL = ProbeGroundAhead(pPlayer, probeOrigin, yL, (std::min)(cL, 105.0f), sL);
					const bool gR = ProbeGroundAhead(pPlayer, probeOrigin, yR, (std::min)(cR, 105.0f), sR);
					leftScore  += (gL ? cL : -200.0f) + (dL ? 480.0f : 0.0f);
					rightScore += (gR ? cR : -200.0f) + (dR ? 480.0f : 0.0f);
				}
				state.wallFollowDir = (leftScore >= rightScore) ? 1.0f : -1.0f;
				state.wallFollowActive = true;
				state.wallFollowUntil = curTime + (state.cachedIndoors ? 6.0f : 5.2f);
				state.wallFollowStartGoalDist = finalDist2D;
				state.wallFollowHeadingYaw = NormalizeAngle(baseYaw + state.wallFollowDir * 68.0f);
			}

			// Steering Decision Priority:
			if (facingDoor)
			{
				// Doorway centering probe (±15 deg): thread doorways cleanly without snagging jambs
				bool dL = false, dR = false;
				const float cL = TraceGeoForward(pPlayer, probeOrigin, NormalizeAngle(baseYaw + 15.0f), 115.0f, 52.0f, nullptr, nullptr, &dL);
				const float cR = TraceGeoForward(pPlayer, probeOrigin, NormalizeAngle(baseYaw - 15.0f), 115.0f, 52.0f, nullptr, nullptr, &dR);
				const float effL = dL ? 115.0f : cL;
				const float effR = dR ? 115.0f : cR;
				if (effL < 65.0f && effR > 95.0f)      state.geoSteerOffsetDeg = -10.0f;
				else if (effR < 65.0f && effL > 95.0f) state.geoSteerOffsetDeg = +10.0f;
				else                                   state.geoSteerOffsetDeg = 0.0f;
				state.geoSteerCommitUntil = 0.0f;
				state.wallFollowActive = false;

				fillAuxFeelers(120.0f, 80.0f, 2, false, 0.0f, false);
			}
			else if (state.wallFollowActive)
			{
				// Bug2 Contour Following with Doorway Escape Magnet
				const float curHead = state.wallFollowHeadingYaw;
				const float wallSide = -state.wallFollowDir;

				bool foundDoorExit = false;
				float doorExitYaw = curHead;
				float bestDoorDist = 230.0f;
				for (float rel : { 0.0f, -30.0f, 30.0f, -60.0f, 60.0f, -90.0f, 90.0f })
				{
					bool isDr = false;
					const float ry = NormalizeAngle(curHead + rel);
					const float rd = TraceGeoForward(pPlayer, probeOrigin, ry, 220.0f, 52.0f, nullptr, nullptr, &isDr);
					if (isDr && rd < bestDoorDist)
					{
						bestDoorDist = rd;
						doorExitYaw = ry;
						foundDoorExit = true;
					}
				}

				if (foundDoorExit)
				{
					state.wallFollowHeadingYaw = doorExitYaw;
					state.doorUseUntil = curTime + 0.22f;
				}
				else
				{
					const float fwdCl = TracePlayerCorridorForward(pPlayer, probeOrigin, curHead, 185.0f);
					const float wallDiagYaw = NormalizeAngle(curHead + wallSide * 45.0f);
					const float wallPerpYaw = NormalizeAngle(curHead + wallSide * 85.0f);
					const float awayDiagYaw = NormalizeAngle(curHead - wallSide * 48.0f);
					const float awayPerpYaw = NormalizeAngle(curHead - wallSide * 92.0f);

					const float wallDiagCl = TraceGeoForward(pPlayer, probeOrigin, wallDiagYaw, 180.0f, 54.0f);
					const float wallPerpCl = TraceGeoForward(pPlayer, probeOrigin, wallPerpYaw, 180.0f, 54.0f);
					const float awayDiagCl = TraceGeoForward(pPlayer, probeOrigin, awayDiagYaw, 180.0f, 54.0f);
					const float awayPerpCl = TraceGeoForward(pPlayer, probeOrigin, awayPerpYaw, 180.0f, 54.0f);

					float gSlope = 0.0f;
					const bool fwdGround = ProbeGroundAhead(pPlayer, probeOrigin, curHead, (std::min)(fwdCl, 95.0f), gSlope);

					if (fwdCl < 92.0f || !fwdGround)
					{
						if (awayDiagCl > 95.0f)
							state.wallFollowHeadingYaw = awayDiagYaw;
						else if (awayPerpCl > 85.0f)
							state.wallFollowHeadingYaw = awayPerpYaw;
						else
							state.wallFollowHeadingYaw = NormalizeAngle(curHead - wallSide * 135.0f);
					}
					else if (wallDiagCl > 145.0f && wallPerpCl > 135.0f)
					{
						float wrapSlope = 0.0f;
						if (ProbeGroundAhead(pPlayer, probeOrigin, wallDiagYaw, 95.0f, wrapSlope))
							state.wallFollowHeadingYaw = NormalizeAngle(curHead + wallSide * 38.0f);
					}
					else if (wallPerpCl < 44.0f)
					{
						state.wallFollowHeadingYaw = NormalizeAngle(curHead - wallSide * 14.0f);
					}
				}

				state.geoSteerOffsetDeg = NormalizeAngle(state.wallFollowHeadingYaw - baseYaw);
				fillAuxFeelers(145.0f, 145.0f, 0, true, state.wallFollowHeadingYaw, true);
			}
			else if (closeToFinalGoal && effCenterClear > 45.0f)
			{
				state.geoSteerOffsetDeg = 0.0f;
				state.geoSteerCommitUntil = 0.0f;
				fillAuxFeelers(140.0f, 90.0f, 4, false, 0.0f, false);
			}
			else if ((shinDist < 62.0f || waistDist < 64.0f) && chestDist > 110.0f && !state.cachedCliffAhead && !steepRockSlopeAhead)
			{
				// Low vaultable railing/crate/step (waist blocked, chest wide open) -> crisp Apex vault!
				state.geoSteerOffsetDeg = 0.0f;
				if (onGround && curTime >= state.jumpUntilTime)
					state.jumpUntilTime = curTime + 0.24f;

				fillAuxFeelers(110.0f, 110.0f, 2, false, 0.0f, false);
			}
			else if (canClimbAhead &&
				(rawDelta.z > 10.0f || curWpIsJump || !state.navMeshActive || validatedLedgeH <= 168.0f))
			{
				// VERIFIED 3D climbable wall/container/roof (<= 168u, standable top, headroom clear!) -> smooth Apex climb!
				state.geoSteerOffsetDeg = NormalizeAngle(validatedWallYaw - baseYaw);
				state.climbWallYaw = validatedWallYaw;
				state.hasClimbWallYaw = true;
				state.climbTargetZ = probeOrigin.z + validatedLedgeH;
				state.wallFollowActive = false;

				const float minWallDist = (std::min)(waistDist, chestDist);
				if (minWallDist < 92.0f)
				{
					const float climbDur = Clamp(0.55f + (validatedLedgeH / 110.0f) * 1.15f, 0.65f, 2.25f);
					state.climbUntilTime = (std::max)(state.climbUntilTime, curTime + climbDur);
					state.jumpUntilTime = (std::max)(state.jumpUntilTime, curTime + climbDur);
					state.slideUntilTime = 0.0f;
					state.slideJumpAtTime = 0.0f;
				}

				fillAuxFeelers(100.0f, 100.0f, 2, false, 0.0f, false);
			}
			else if (effCenterClear > ((state.navMeshActive && !state.lastPathFailed && !state.lastPathPartial)
					? (state.cachedIndoors ? 105.0f : 145.0f)
					: (state.cachedIndoors ? 150.0f : 230.0f)) &&
				!state.cachedCliffAhead && !steepRockSlopeAhead &&
				curTime >= state.geoSteerCommitUntil && sepLen < 0.25f)
			{
				// Verified clear NavMesh corridor ahead -> full sprint straight along carrot without oscillating!
				state.geoSteerOffsetDeg = 0.0f;
				state.geoSteerCommitDir = 0.0f;
				state.steerDeflectSince = -1.0f;
				fillAuxFeelers(220.0f, 110.0f, 4, true, 0.0f, false);
			}
			else
			{
				state.debugFeelerCount = kMaxDebugFeelers;
				// Andrew Fray Context Steering (Game AI Pro 2) + 2-Step Predictive Lookahead:
				// Separates Interest Map from Danger Map, bleeds obstacle danger into adjacent angular
				// slots for smooth shoulder clearance, blends temporally to kill corner twitching,
				// and interpolates smoothly around the winning slot!
				if (state.lookaheadObstacleAhead)
					++m_metrics.lookaheadDetours;

				float interestMap[kMaxDebugFeelers] = {};
				float rawDanger[kMaxDebugFeelers]   = {};
				float maxForwardClear = 0.0f;
				constexpr float kProbeRange = 280.0f;

				for (int i = 0; i < kMaxDebugFeelers; ++i)
				{
					const float relDeg = kRayAngles[i];
					const float rayYaw = NormalizeAngle(baseYaw + relDeg);
					const float rayRad = rayYaw * kDegToRad;
					const Vector3D rayDir(cosf(rayRad), sinf(rayRad), 0.0f);

					bool rayHitDoor = false;
					Vector3D hitPt{};
					float clearDist = kProbeRange;
					if (fabsf(relDeg) <= 66.0f)
					{
						clearDist = TracePlayerCorridorForward(pPlayer, probeOrigin, rayYaw, kProbeRange, &rayHitDoor, &hitPt);
						if (rayHitDoor) clearDist = kProbeRange;
					}
					else
					{
						bool dW = false, dC = false;
						const float cW = TraceGeoForward(pPlayer, probeOrigin, rayYaw, kProbeRange, 44.0f, nullptr, nullptr, &dW);
						const float cC = TraceGeoForward(pPlayer, probeOrigin, rayYaw, kProbeRange, 68.0f, nullptr, &hitPt, &dC);
						rayHitDoor = (dW || dC);
						clearDist = rayHitDoor ? kProbeRange : (std::min)(cW, cC);
					}

					if (fabsf(relDeg) <= 66.0f && clearDist > maxForwardClear)
						maxForwardClear = clearDist;

					float raySlopeZ = 0.0f, rayNormZ = 1.0f;
					const bool groundOk = (clearDist < 65.0f) || ProbeGroundAhead(pPlayer, probeOrigin, rayYaw, (std::min)(clearDist, 115.0f), raySlopeZ, &rayNormZ);
					const bool safeFloorDrop = groundOk && (raySlopeZ < -120.0f && raySlopeZ > -950.0f && rayNormZ >= 0.65f);
					const bool cliffDrop = (!groundOk) ||
						(groundOk && raySlopeZ < -180.0f && rayNormZ < 0.62f) ||
						(safeFloorDrop && !wantDescend && raySlopeZ < -240.0f);
					const bool steepRock = (groundOk && rayNormZ < 0.64f && raySlopeZ > 32.0f);

					// 2-Step Lookahead continuation bonus
					float step2Bonus = 0.0f;
					if (fabsf(relDeg) >= 15.0f && fabsf(relDeg) <= 70.0f && clearDist > 135.0f && !cliffDrop)
					{
						const Vector3D stepPt(probeOrigin.x + rayDir.x * 125.0f, probeOrigin.y + rayDir.y * 125.0f, probeOrigin.z);
						const float toGoalFromStepYaw = VectorToAngles(moveTarget - stepPt).y;
						const float step2Clear = TraceGeoForward(pPlayer, stepPt, toGoalFromStepYaw, 180.0f, 54.0f);
						step2Bonus = (step2Clear / 180.0f) * 0.65f;
					}

					const float goalInterest = 0.5f + 0.5f * cosf(relDeg * kDegToRad);
					const float clearNorm = Clamp(clearDist / kProbeRange, 0.0f, 1.0f);

					float commitBonus = 0.0f;
					if (curTime < state.geoSteerCommitUntil && state.geoSteerCommitDir != 0.0f)
					{
						if ((relDeg * state.geoSteerCommitDir) > 0.0f)
							commitBonus = 0.42f;
						else if ((relDeg * state.geoSteerCommitDir) < -10.0f)
							commitBonus = -0.34f;
					}

					float sepBonus = 0.0f;
					if (sepLen > 0.01f)
						sepBonus = (rayDir.x * teamSep.x + rayDir.y * teamSep.y) * 0.45f;

					const float doorBonus = rayHitDoor ? (state.cachedIndoors ? 0.95f : (fabsf(relDeg) <= 45.0f ? 0.65f : 0.25f)) : 0.0f;

					// Interest Map: where the bot WANTS to go
					float intr = goalInterest * 1.35f + clearNorm * 1.45f + step2Bonus + commitBonus + sepBonus + doorBonus;
					if (wantDescend && safeFloorDrop && fabsf(relDeg) <= 65.0f)
						intr += 0.65f;
					interestMap[i] = intr;

					// Danger Map: obstacles, cliffs, steep rocks, and stuck-zones
					float dng = 0.0f;
					if (clearDist < 95.0f)
						dng += (1.0f - clearDist / 95.0f) * 1.35f;
					if (clearDist < 54.0f)
						dng += 0.90f;
					if (cliffDrop)
						dng += 2.10f;
					if (steepRock)
						dng += 0.95f;
					if (raySlopeZ > 54.0f)
						dng += 0.45f;

					for (int s = 0; s < kMaxStuckAvoidPoints; ++s)
					{
						if (curTime >= state.stuckAvoidExpires[s])
							continue;
						const Vector3D toAvoid = state.stuckAvoidPoints[s] - origin;
						const float aDist = toAvoid.Length2D();
						if (aDist > 1.0f && aDist < 340.0f)
						{
							const float align = (toAvoid.x * rayDir.x + toAvoid.y * rayDir.y) / aDist;
							if (align > 0.28f)
								dng += align * (1.0f - aDist / 340.0f) * 0.95f;
						}
					}
					for (int gz = 0; gz < kMaxGlobalStuckZones; ++gz)
					{
						const GlobalStuckZone_t& z = m_globalStuckZones[gz];
						if (!z.active || curTime >= z.expireTime)
							continue;
						const Vector3D toZ = z.pos - origin;
						const float zDist = toZ.Length2D();
						if (zDist > 1.0f && zDist < z.radius + 180.0f && fabsf(toZ.z) < 140.0f)
						{
							const float align = (toZ.x * rayDir.x + toZ.y * rayDir.y) / zDist;
							if (align > 0.35f)
								dng += align * (1.0f - zDist / (z.radius + 180.0f)) * 0.70f;
						}
					}
					rawDanger[i] = Clamp(dng, 0.0f, 3.0f);

					state.debugFeelers[i].start = probeOrigin + Vector3D(0.0f, 0.0f, 52.0f);
					state.debugFeelers[i].end = hitPt;
					state.debugFeelers[i].status = cliffDrop ? 3 : (rayHitDoor ? 2 : ((clearDist < 75.0f || steepRock) ? 1 : 0));
				}

				// Danger bleed into angularly adjacent slots (<= 36 deg) + temporal smoothing
				float smoothDanger[kMaxDebugFeelers] = {};
				for (int i = 0; i < kMaxDebugFeelers; ++i)
				{
					float bled = rawDanger[i];
					for (int j = 0; j < kMaxDebugFeelers; ++j)
					{
						if (j == i) continue;
						const float angDiff = fabsf(NormalizeAngle(kRayAngles[j] - kRayAngles[i]));
						if (angDiff <= 36.0f && rawDanger[j] > 0.45f)
							bled = (std::max)(bled, rawDanger[j] * 0.34f);
					}
					if (state.hasPrevSteerDanger)
						smoothDanger[i] = state.prevSteerDanger[i] * 0.35f + bled * 0.65f;
					else
						smoothDanger[i] = bled;
					state.prevSteerDanger[i] = smoothDanger[i];
				}
				state.hasPrevSteerDanger = true;

				// Evaluate combined Context Steering score + continuous weighted sub-slot interpolation
				float netScores[kMaxDebugFeelers] = {};
				float bestScore = -1e9f;
				int bestRayIdx = 0;
				for (int i = 0; i < kMaxDebugFeelers; ++i)
				{
					netScores[i] = interestMap[i] - smoothDanger[i] * 1.85f;
					if (netScores[i] > bestScore)
					{
						bestScore = netScores[i];
						bestRayIdx = i;
					}
				}

				float bestOffsetDeg = kRayAngles[bestRayIdx];
				// Smoothly blend toward strong adjacent clear slots within 36 deg so cornering is fluid
				float wSum = 1.0f;
				float degAccum = bestOffsetDeg;
				for (int j = 0; j < kMaxDebugFeelers; ++j)
				{
					if (j == bestRayIdx) continue;
					const float angDiff = fabsf(NormalizeAngle(kRayAngles[j] - bestOffsetDeg));
					if (angDiff <= 36.0f && smoothDanger[j] < 0.65f && netScores[j] > bestScore - 0.38f)
					{
						const float w = Clamp(0.35f * (1.0f - (bestScore - netScores[j]) / 0.38f), 0.0f, 0.35f);
						degAccum += NormalizeAngle(kRayAngles[j] - bestOffsetDeg) * w;
						wSum += w;
					}
				}
				bestOffsetDeg = NormalizeAngle(bestOffsetDeg + (degAccum - bestOffsetDeg) / wSum);

				// Proactive Google-Maps Reroute: if ALL forward rays (±65°) are dead-ended < 98u outdoors,
				// trigger an immediate fresh Detour/Graph replan BEFORE colliding with the wall!
				if (maxForwardClear < 98.0f && !facingDoor && !closeToFinalGoal && !state.cachedIndoors &&
					curTime >= state.nextRepathTime - 1.5f)
				{
					m_sharedGraph.PenalizeNear(corridorHitPos, 220.0f, 450.0f, curTime, 35.0f);
					state.nextRepathTime = curTime;
					++m_metrics.proactiveReroutes;
				}

				state.debugFeelers[bestRayIdx].status = 4;
				state.geoSteerOffsetDeg = bestOffsetDeg;

				if (fabsf(bestOffsetDeg) >= 22.0f)
				{
					state.geoSteerCommitDir = (bestOffsetDeg > 0.0f) ? 1.0f : -1.0f;
					state.geoSteerCommitUntil = curTime + 0.72f;
				}
				else if (curTime >= state.geoSteerCommitUntil)
				{
					state.geoSteerCommitDir = 0.0f;
				}

				// Anti-Ping-Pong Steering-Conflict Detector:
				// If the 3D obstacle steering fan has to fight our active NavMesh waypoint by >= 52 deg
				// for more than 0.75s, that waypoint/rock ledge is genuinely impassable — ban it inside
				// Detour A* and force an immediate alternate route around the ridge!
				if (!state.inStuckEscape && !facingDoor && state.navMeshActive && state.waypointCount > 0 &&
					state.currentWaypoint < state.waypointCount && fabsf(bestOffsetDeg) >= 52.0f)
				{
					if (state.steerDeflectSince < 0.0f)
						state.steerDeflectSince = curTime;
					else if ((curTime - state.steerDeflectSince) > 0.75f)
					{
						const Vector3D blockedWp = state.waypoints[state.currentWaypoint];
						RecordGlobalStuckZone(blockedWp, curTime);
						RecordGlobalStuckZone(corridorHitPos, curTime);
						state.AddStuckAvoidPoint(blockedWp, curTime, 30.0f);
						state.AddStuckAvoidPoint(corridorHitPos, curTime, 30.0f);
						state.steerDeflectSince = -1.0f;
						state.nextRepathTime = curTime;
						++m_metrics.proactiveReroutes;
					}
				}
				else
				{
					state.steerDeflectSince = -1.0f;
				}
			}
		}

		// Execute validated Detour off-mesh jump / climb / drop-down traverse links smoothly
		const Vector3D moveDelta = moveTarget - origin;
		const float wpHoriz = sqrtf(moveDelta.x * moveDelta.x + moveDelta.y * moveDelta.y);
		if (curWpIsJump && wpHoriz < 135.0f && onGround)
		{
			if (moveDelta.z > 32.0f && moveDelta.z <= 170.0f)
			{
				float lh = 0.0f;
				float wYaw = VectorToAngles(moveDelta).y;
				if (ValidateClimbableLedge(pPlayer, origin, wYaw, lh, &wYaw))
				{
					const float climbDur = Clamp(0.55f + (lh / 110.0f) * 1.15f, 0.65f, 2.25f);
					state.climbWallYaw = wYaw;
					state.hasClimbWallYaw = true;
					state.climbTargetZ = origin.z + lh;
					state.climbUntilTime = (std::max)(state.climbUntilTime, curTime + climbDur);
					state.jumpUntilTime = (std::max)(state.jumpUntilTime, curTime + climbDur);
				}
			}
			else if (moveDelta.z >= -40.0f && moveDelta.z <= 48.0f)
			{
				// Horizontal gap jump (never jump on a drop-down link, or bots bonk ceiling lintels!)
				state.jumpUntilTime = (std::max)(state.jumpUntilTime, curTime + 0.24f);
			}
		}

		// Finish climb early the instant we land on top of the ledge so we don't keep jumping at the top
		if (curTime < state.climbUntilTime && onGround && !pPlayer->IsWallClimbing() &&
			state.hasClimbWallYaw && origin.z >= state.climbTargetZ - 8.0f)
		{
			state.climbUntilTime = 0.0f;
			state.jumpUntilTime = 0.0f;
			state.hasClimbWallYaw = false;
		}
		else if (curTime >= state.climbUntilTime && !pPlayer->IsWallClimbing())
		{
			state.hasClimbWallYaw = false;
		}

		const QAngle rawMoveAngles = VectorToAngles(moveDelta);
		const float targetSteerYaw = NormalizeAngle(rawMoveAngles.y + state.geoSteerOffsetDeg);

		// Continuous corner-steering smoothing (Game AI Pro Ch. 17)
		const float tRad = targetSteerYaw * kDegToRad;
		const Vector3D targetDir(cosf(tRad), sinf(tRad), 0.0f);
		float steeredYaw = targetSteerYaw;
		if (state.smoothedSteerDir.Length2D() > 0.1f)
		{
			const float dot = state.smoothedSteerDir.x * targetDir.x + state.smoothedSteerDir.y * targetDir.y;
			const float alpha = (dot < -0.42f || state.inStuckEscape) ? 1.0f : (state.cachedIndoors || state.wallFollowActive ? 0.58f : 0.42f);
			Vector3D blended(
				state.smoothedSteerDir.x + (targetDir.x - state.smoothedSteerDir.x) * alpha,
				state.smoothedSteerDir.y + (targetDir.y - state.smoothedSteerDir.y) * alpha,
				0.0f);
			const float bLen = blended.Length2D();
			if (bLen > 0.01f)
			{
				state.smoothedSteerDir = Vector3D(blended.x / bLen, blended.y / bLen, 0.0f);
				steeredYaw = atan2f(state.smoothedSteerDir.y, state.smoothedSteerDir.x) / kDegToRad;
			}
			else
			{
				state.smoothedSteerDir = targetDir;
			}
		}
		else
		{
			state.smoothedSteerDir = targetDir;
		}

		const bool isClimbing = (curTime < state.climbUntilTime) || pPlayer->IsWallClimbing();
		const float lookPitch = isClimbing
			? -16.0f
			: Clamp(rawMoveAngles.x * 0.30f, -18.0f, 20.0f);
		const float climbLookYaw = (isClimbing && state.hasClimbWallYaw) ? state.climbWallYaw : steeredYaw;
		outMoveLookAngles = QAngle(lookPitch, climbLookYaw, 0.0f);

		const float desiredYawRad = climbLookYaw * kDegToRad;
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
		// ---------------------------------------------------------------------
		const bool isSliding = (curTime < state.slideUntilTime);
		const bool isHeadroomCrouch = (curTime < state.crouchForCeilingUntil);

		if (isClimbing)
		{
			outForward = 1.0f;
			outSide = 0.0f;
			outButtons = (outButtons & ~BOT_IN_DUCK) | BOT_IN_FORWARD;
			// Hold IN_JUMP continuously while airborne/climbing; if still grounded against the wall,
			// release for 1 tick every 6 ticks so the engine gets a clean rising jump edge to start climbing!
			if (!onGround || pPlayer->IsWallClimbing() || (state.commandNumber % 6) != 0)
				outButtons |= BOT_IN_JUMP;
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
			const bool clearForSlide = (state.cachedCenterClear > 165.0f) && !state.cachedCliffAhead &&
				!state.lookaheadObstacleAhead && (fabsf(state.geoSteerOffsetDeg) < 16.0f) && !curWpIsJump;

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

		if (!onGround && !isClimbing && speed2D > 230.0f && allowSprint && finalDist2D > 200.0f)
		{
			outSide = Clamp(outSide + state.airStrafeDir * 0.28f, -1.0f, 1.0f);
			if (outSide > 0.25f) outButtons |= BOT_IN_MOVERIGHT;
			else if (outSide < -0.25f) outButtons |= BOT_IN_MOVELEFT;
		}

		// ---------------------------------------------------------------------
		// 6. StuckEscapeProcedure + Global Traffic Learning + Breadcrumb Backout
		// ---------------------------------------------------------------------
		const float progressDist = (origin - state.lastProgressPos).Length();
		const float stuckThresholdSec = (state.doorDetectedTime >= 0.0f) ? 1.35f : 0.95f;
		// Pause stuck tracking when the engine has locked/frozen player movement (TDM/BR intro cutscene
		// FL_FROZEN|FL_ATCONTROLS = 0xC0, Champion screen, Crypto drone, revive animation, finisher, or firing)
		const bool movementLocked = (pPlayer->GetMoveType() != MOVETYPE_WALK) ||
			((pPlayer->GetFlags() & ((1 << 6) | (1 << 7))) != 0);
		const bool busyWithAction = movementLocked || isClimbing || ((outButtons & BOT_IN_ATTACK) != 0);

		if (progressDist > 42.0f || busyWithAction)
		{
			state.lastProgressPos = origin;
			state.lastProgressTime = curTime;
			if (progressDist > 42.0f)
			{
				state.consecutiveStuckCount = 0;
				state.stuckEscapeRetries = 0;
			}
		}
		else if ((curTime - state.lastProgressTime) > stuckThresholdSec)
		{
			++state.consecutiveStuckCount;
			++m_metrics.stuckEvents;

			bool stuckHitDoor = false;
			const float lowDist  = TraceGeoForward(pPlayer, origin, steeredYaw, 68.0f, 22.0f);
			const float midDist  = TraceGeoForward(pPlayer, origin, steeredYaw, 68.0f, 54.0f, nullptr, nullptr, &stuckHitDoor);
			const float headDist = TraceGeoForward(pPlayer, origin, steeredYaw, 68.0f, 84.0f);

			float stuckLedgeH = 0.0f;
			const bool verifiedClimb = (!stuckHitDoor && midDist < 62.0f) && ValidateClimbableLedge(pPlayer, origin, steeredYaw, stuckLedgeH);

			if (stuckHitDoor && midDist < 66.0f)
			{
				// Kick down a stubborn door with Apex melee!
				outButtons |= BOT_IN_MELEE;
				state.doorUseUntil = curTime + 0.25f;
			}
			else if (state.consecutiveStuckCount == 1 && midDist > 60.0f && headDist < 54.0f)
			{
				state.crouchForCeilingUntil = curTime + 0.75f;
			}
			else if (state.consecutiveStuckCount == 1 && verifiedClimb)
			{
				state.climbUntilTime = curTime + 0.75f;
				state.jumpUntilTime = curTime + 0.75f;
			}
			else if (state.consecutiveStuckCount <= 2 && lowDist < 56.0f && midDist > 74.0f)
			{
				// Low planter/railing/curb snag (shins blocked, torso open) -> vault right over it!
				state.jumpUntilTime = curTime + 0.28f;
			}
			else
			{
				// Teach BOTH this bot AND the server ("Google Maps Live Traffic") on real persistent snags!
				state.AddStuckAvoidPoint(origin, curTime, 28.0f);
				if (state.consecutiveStuckCount >= 2)
				{
					RecordGlobalStuckZone(origin, curTime);
					m_sharedGraph.PenalizeNear(origin, 260.0f, 650.0f, curTime, 50.0f);
				}
				++state.stuckEscapeRetries;
				++m_metrics.stuckEscapes;

				float rayClear[12];
				bool rayDoor[12]{};
				for (int i = 0; i < 12; ++i)
				{
					const float ang = static_cast<float>(i) * 30.0f;
					bool hitDr = false;
					const float cl = TracePlayerCorridorForward(pPlayer, origin, ang, 240.0f, &hitDr);
					rayDoor[i] = hitDr;
					rayClear[i] = hitDr ? 240.0f : cl;
				}

				int bestGapIdx = -1;
				float bestGapScore = 50.0f;
				for (int i = 0; i < 12; ++i)
				{
					const int prevIdx = (i + 11) % 12;
					const int nextIdx = (i + 1) % 12;
					const float ang = static_cast<float>(i) * 30.0f;
					float gSlope = 0.0f, gNorm = 1.0f;
					if (!ProbeGroundAhead(pPlayer, origin, ang, (std::min)(rayClear[i], 100.0f), gSlope, &gNorm))
						continue;
					if (gNorm < 0.65f && gSlope > 30.0f)
						continue;

					const float gapScore = rayClear[i] + 0.45f * rayClear[prevIdx] + 0.45f * rayClear[nextIdx]
						+ (rayDoor[i] ? 260.0f : 0.0f);
					if (gapScore > bestGapScore)
					{
						bestGapScore = gapScore;
						bestGapIdx = i;
					}
				}

				Vector3D escapePt{};
				bool hasEscape = false;

				// On repeated stucks, pick a genuinely distant breadcrumb (>= 140u away) so we
				// actually back out of a dead-end room/pocket rather than oscillating in place!
				if (state.stuckEscapeRetries >= 2 && state.clearHistoryCount >= 2)
				{
					float bestBackDist = 140.0f;
					for (int k = 1; k <= state.clearHistoryCount; ++k)
					{
						const int idx = (state.clearHistoryHead + kMaxClearHistory - k) % kMaxClearHistory;
						const float bd = (state.clearHistory[idx] - origin).Length2D();
						if (bd >= bestBackDist && bd <= 950.0f)
						{
							bestBackDist = bd;
							escapePt = state.clearHistory[idx];
							hasEscape = true;
						}
					}
				}

				if (!hasEscape && bestGapIdx >= 0 && rayClear[bestGapIdx] > 85.0f)
				{
					const float rad = (static_cast<float>(bestGapIdx) * 30.0f) * kDegToRad;
					const float d = Clamp(rayClear[bestGapIdx] * 0.85f, 120.0f, 220.0f);
					escapePt = Vector3D(origin.x + cosf(rad) * d, origin.y + sinf(rad) * d, origin.z);
					hasEscape = true;
				}
				else if (!hasEscape && (FindRandomReachablePoint(origin, 220.0f, 520.0f, escapePt) || SnapToNearestNavPoint(origin, escapePt)))
				{
					hasEscape = true;
				}

				if (hasEscape)
				{
					state.inStuckEscape = true;
					state.stuckEscapeTarget = escapePt;
					state.stuckEscapeUntil = curTime + (state.stuckEscapeRetries >= 2 ? 2.6f : 1.7f);
				}

				state.wallFollowDir = -state.wallFollowDir;
				state.wallFollowActive = false;

				state.doorUseUntil = curTime + 0.25f;
				state.jumpUntilTime = curTime + 0.24f;
				state.unstuckStrafeDir = -state.unstuckStrafeDir;
				state.unstuckStrafeUntil = curTime + 0.45f;
				state.nextRepathTime = curTime;
				if (state.consecutiveStuckCount >= 3)
				{
					state.lastPathFailed = true;
					state.badGoalPos = goalPos;
					state.badGoalUntil = curTime + 20.0f;
					++m_metrics.unreachableAborts;

					if (state.consecutiveStuckCount == 3 && m_metrics.stuckDiagLogged < 8)
					{
						++m_metrics.stuckDiagLogged;
						Msg(eDLL_T::SERVER,
							"[BotNavStuck #%d] pos=(%.0f,%.0f,%.0f) goal=(%.0f,%.0f,%.0f) gDist=%.0f nm=%d grp=%d ind=%d clr=%.0f low=%.0f mid=%.0f spd=%.0f cliff=%d wf=%d fl=0x%x\n",
							pPlayer->GetEdict(), origin.x, origin.y, origin.z, effGoalPos.x, effGoalPos.y, effGoalPos.z,
							finalDist2D, state.navMeshActive ? 1 : 0, state.usingGraphPath ? 1 : 0,
							state.cachedIndoors ? 1 : 0, state.cachedCenterClear, lowDist, midDist,
							speed2D, state.cachedCliffAhead ? 1 : 0, state.wallFollowActive ? 1 : 0, pPlayer->GetFlags());
					}
				}
			}

			state.lastProgressTime = curTime;
			state.lastProgressPos = origin;
		}

		// Only jump upward if it's genuinely a small step/jumpable height (<= 56u); taller ledges require validated climb!
		if (moveDelta.z > 28.0f && moveDelta.z <= 56.0f && wpHoriz < 115.0f && onGround && !state.cachedCliffAhead)
			state.jumpUntilTime = (std::max)(state.jumpUntilTime, curTime + 0.24f);

		if (curTime < state.jumpUntilTime)
			outButtons |= BOT_IN_JUMP;

		if (curTime < state.doorUseUntil && ((state.commandNumber & 3) < 2))
			outButtons |= BOT_IN_USE;

		if (curTime < state.unstuckStrafeUntil)
		{
			outSide = state.unstuckStrafeDir;
			outButtons |= (state.unstuckStrafeDir > 0.0f) ? BOT_IN_MOVERIGHT : BOT_IN_MOVELEFT;
			if ((state.consecutiveStuckCount >= 2 && !state.inStuckEscape) || state.cachedCenterClear < 18.0f)
			{
				outForward = -0.75f;
				outButtons = (outButtons & ~BOT_IN_FORWARD) | BOT_IN_BACK;
			}
		}

		return false;
	}

	void CBotNavigator::PrintMetrics(float curTime, int activeBotCount) const
	{
		const float elapsedMin = (std::max)(0.01f, (curTime - m_metrics.startTime) / 60.0f);
		const float botMinutes = elapsedMin * static_cast<float>((std::max)(1, activeBotCount));
		const float avgSpd = (m_metrics.speedSamples > 0)
			? static_cast<float>(m_metrics.speedAccum / static_cast<double>(m_metrics.speedSamples)) : 0.0f;
		const float pctLowSpd = (m_metrics.speedSamples > 0)
			? (100.0f * static_cast<float>(m_metrics.lowSpeedSamples) / static_cast<float>(m_metrics.speedSamples)) : 0.0f;
		const float nmSuccessPct = (m_metrics.pathRequests > 0)
			? (100.0f * static_cast<float>(m_metrics.navMeshSuccess) / static_cast<float>(m_metrics.pathRequests)) : 0.0f;
		const float stuckPerBotMin = static_cast<float>(m_metrics.stuckEvents) / botMinutes;
		const float distPerBotMin = static_cast<float>(m_metrics.totalDistanceMoved) / botMinutes;

		int activeZones = 0;
		for (int i = 0; i < kMaxGlobalStuckZones; ++i)
		{
			if (m_globalStuckZones[i].active && curTime < m_globalStuckZones[i].expireTime)
				++activeZones;
		}

		Msg(eDLL_T::SERVER,
			"[BotNavMetrics] t=%.1fs bots=%d nm=%d graph=%dn/%de zones=%d | "
			"paths=%d (nmOk=%.1f%% part=%d graph=%d fail=%d[s:%d e:%d u:%d]) inflated=%d | "
			"lookDetour=%d proReroute=%d climbOk=%d climbRej=%d | "
			"stuck=%d (%.2f/bot-min) esc=%d abort=%d | avgSpd=%.0f lowSpd=%.1f%% dist/bot-min=%.0f\n",
			curTime - m_metrics.startTime, activeBotCount, m_attachedNavMesh ? 1 : 0,
			m_sharedGraph.GetNodeCount(), m_sharedGraph.GetEdgeCount(), activeZones,
			m_metrics.pathRequests, nmSuccessPct, m_metrics.navMeshPartial, m_metrics.graphPathSuccess,
			m_metrics.pathFailures, m_metrics.failStartSnap, m_metrics.failEndSnap, m_metrics.failUnreachable,
			m_metrics.waypointsInflated,
			m_metrics.lookaheadDetours, m_metrics.proactiveReroutes,
			m_metrics.climbsValidatedOk, m_metrics.climbsRejectedUnclimbable,
			m_metrics.stuckEvents, stuckPerBotMin, m_metrics.stuckEscapes, m_metrics.unreachableAborts,
			avgSpd, pctLowSpd, distPerBotMin);
	}

	void CBotNavigator::MaybeAutoPrintMetrics(float curTime, int activeBotCount)
	{
		const float interval = bot_nav_metrics_interval.GetFloat();
		if (interval <= 0.0f || activeBotCount <= 0)
			return;

		if (curTime - m_metrics.lastReportTime >= interval)
		{
			m_metrics.lastReportTime = curTime;
			PrintMetrics(curTime, activeBotCount);
		}
	}
}
