//=============================================================================//
//
// Purpose: Google-Maps Predictive Detour NavMesh + Corridor Margin Inflation,
//          True 3D Climbability Validation, Multi-Segment Lookahead Rerouting,
//          Shared Dynamic Road Graph (for NavMesh-less & 64k Maps), and
//          Pure-Pursuit Apex Locomotion Controller
//
//=============================================================================//
#ifndef SKYHOOK_BOT_NAVIGATOR_H
#define SKYHOOK_BOT_NAVIGATOR_H
#pragma once

#include "bot_defs.h"
#include "game/server/detour_impl.h"

class CPlayer;

extern ConVar autoplayer_pathfinding_make_safe_paths_probability;
extern ConVar bot_nav_metrics_interval;

namespace SkyhookBots
{
	// Live server-wide navigation telemetry for quantitative verification & tuning
	struct NavMetrics_t
	{
		float startTime = 0.0f;
		float lastReportTime = 0.0f;
		int   pathRequests = 0;
		int   navMeshSuccess = 0;
		int   navMeshPartial = 0;
		int   graphPathSuccess = 0;
		int   pathFailures = 0;
		int   failStartSnap = 0;
		int   failEndSnap = 0;
		int   failUnreachable = 0;
		int   waypointsInflated = 0;
		int   lookaheadDetours = 0;
		int   proactiveReroutes = 0;
		int   climbsValidatedOk = 0;
		int   climbsRejectedUnclimbable = 0;
		int   stuckEvents = 0;
		int   stuckEscapes = 0;
		int   unreachableAborts = 0;
		int   stuckDiagLogged = 0;
		double totalDistanceMoved = 0.0;
		double speedAccum = 0.0;
		int   speedSamples = 0;
		int   lowSpeedSamples = 0; // moving goal active but speed2D < 35u/s

		void Reset(float curTime = 0.0f)
		{
			*this = NavMetrics_t{};
			startTime = curTime;
			lastReportTime = curTime;
		}
	};

	// Server-wide dynamic stuck/hazard congestion zone ("Google Maps Live Traffic")
	struct GlobalStuckZone_t
	{
		bool     active = false;
		Vector3D pos = Vector3D(0.0f, 0.0f, 0.0f);
		float    radius = 120.0f;
		float    expireTime = 0.0f;
		int      hitCount = 1;
	};

	constexpr int kMaxGlobalStuckZones = 32;
	constexpr int kMaxSharedGraphNodes = 1024;
	constexpr int kMaxSharedGraphEdges = 8;

	struct SharedNavNode_t
	{
		Vector3D pos = Vector3D(0.0f, 0.0f, 0.0f);
		int      neighbors[kMaxSharedGraphEdges];
		float    edgeDist[kMaxSharedGraphEdges];
		float    edgePenalty[kMaxSharedGraphEdges];
		float    edgePenaltyExpire[kMaxSharedGraphEdges];
		int      neighborCount = 0;
		bool     isPortal = false; // doorway / POI entry / verified junction
	};

	// Self-building server-wide 3D Road & Map-Entry Graph:
	// - Provides true A* multi-hop routing on NavMesh-less maps (Olympus, WE mv/tt)
	// - Provides global macro-highway portal routing across 64k maps when goals
	//   exceed single-query Detour range or need dynamic traffic rerouting
	class CSharedNavGraph
	{
	public:
		CSharedNavGraph();
		void Reset();

		int  GetNodeCount() const { return m_nodeCount; }
		int  GetEdgeCount() const { return m_totalEdges; }
		const SharedNavNode_t& GetNode(int idx) const { return m_nodes[idx]; }

		// Record a verified walkable position (and optionally link from prevNodeIdx)
		int  RecordWalkablePosition(const CPlayer* pBot, const Vector3D& pos, int prevNodeIdx, bool isPortal, float curTime);

		// Penalize edges near a stuck location so all bots dynamically route around it
		void PenalizeNear(const Vector3D& pos, float radius, float penaltyCost, float curTime, float ttlSec = 50.0f);

		// Find an A* route over verified 3D road nodes
		bool FindGraphPath(const Vector3D& start, const Vector3D& end, float curTime,
			Vector3D* outWaypoints, int maxWaypoints, int& outCount) const;

		// Find the best intermediate reachable macro portal along the graph toward end
		bool FindNextMacroPortal(const Vector3D& start, const Vector3D& end, float curTime,
			float minPortalDist, float maxPortalDist, Vector3D& outPortal) const;

		// Persist verified road graph across matches (gives Olympus & sparse 64k regions instant memory!)
		bool SaveToFile(const char* path) const;
		bool LoadFromFile(const char* path);

	private:
		int  FindNearestNode(const Vector3D& pos, float maxDist2D, float maxDistZ) const;
		void AddBidirectionalEdge(int a, int b, float dist);

		SharedNavNode_t m_nodes[kMaxSharedGraphNodes];
		int             m_nodeCount;
		int             m_totalEdges;
	};

	class CBotNavigator
	{
	public:
		CBotNavigator();
		~CBotNavigator();

		void Reset();
		bool EnsureNavMeshReady();

		// Persistent per-map road graph + permanent bad-geo stuck blacklist (platform/cfg/navcache_<map>.bin)
		void LoadMapCache(const char* mapName);
		void SaveMapCache(const char* mapName, float curTime);
		void MaybeAutoSaveMapCache(const char* mapName, float curTime);

		bool FindPath(const Vector3D& start, const Vector3D& end,
			Vector3D* outWaypoints, bool* outIsJump, int maxWaypoints, int& outCount,
			bool* outPartial = nullptr, const CPlayer* pBot = nullptr, float curTime = 0.0f,
			const BotState_t* pState = nullptr, const Vector3D* pThreatPos = nullptr);

		bool FindSafePath(const Vector3D& start, const Vector3D& end,
			const Vector3D* pAvoidThreatPos,
			Vector3D* outWaypoints, bool* outIsJump, int maxWaypoints, int& outCount,
			bool* outPartial = nullptr, const CPlayer* pBot = nullptr, float curTime = 0.0f,
			const BotState_t* pState = nullptr);

		// EQS Tactical High-Ground Climb Finder: scans nearby climbable containers/ledges/roofs (+42..+168u)
		// that grant verified LOS onto threatPos so bots actively take high ground during fights!
		bool FindCombatHighGroundLedge(const CPlayer* pBot, const Vector3D& threatPos,
			Vector3D& outApproachPos, Vector3D& outLedgeTop, float& outWallYaw) const;

		bool FindRandomReachablePoint(const Vector3D& origin, float minDist, float maxDist, Vector3D& outPoint);
		bool SnapToNearestNavPoint(const Vector3D& origin, Vector3D& outPoint);

		// Advances bot along path toward goalPos using Detour NavMesh + Corridor Margin Inflation +
		// Continuous Multi-Segment Lookahead + Pure-Pursuit Carrot + True 3D Climbability Validator +
		// Shared Dynamic Road Graph + StuckEscapeProcedure + Apex movement tech.
		// Returns true if within arrivalDist of goalPos.
		bool UpdateLocomotion(CPlayer* pPlayer, BotState_t& state, const Vector3D& goalPos,
			float arrivalDist, bool allowSprint, bool canRepathThisTick, float curTime, float dt,
			float& outForward, float& outSide, int& outButtons, QAngle& outMoveLookAngles,
			const Vector3D* pAvoidThreatPos = nullptr);

		// Telemetry & debug inspection
		const NavMetrics_t&    GetMetrics() const { return m_metrics; }
		void                   ResetMetrics(float curTime) { m_metrics.Reset(curTime); }
		void                   PrintMetrics(float curTime, int activeBotCount) const;
		void                   MaybeAutoPrintMetrics(float curTime, int activeBotCount);
		const CSharedNavGraph& GetSharedGraph() const { return m_sharedGraph; }
		const GlobalStuckZone_t* GetGlobalStuckZones() const { return m_globalStuckZones; }

		// Persist verified road graph across matches (gives Olympus & sparse 64k regions instant memory!)
		bool SaveToFile(const char* path) const;
		bool LoadFromFile(const char* path);

	private:
		void RecordGlobalStuckZone(const Vector3D& pos, float curTime);
		bool SegmentHitsGlobalStuckZone(const Vector3D& a, const Vector3D& b, float curTime, Vector3D& outZonePos) const;
		void InflateStraightPathWaypoints(const CPlayer* pBot,
			Vector3D* waypoints, const dtPolyRef* polyRefs, const bool* isJump, int count);

		dtNavMeshQuery    m_navQuery;
		dtQueryFilter     m_navFilter;
		const dtNavMesh*  m_attachedNavMesh;
		bool              m_queryInitialized;

		CSharedNavGraph   m_sharedGraph;
		GlobalStuckZone_t m_globalStuckZones[kMaxGlobalStuckZones];
		int               m_globalStuckCursor;
		NavMetrics_t      m_metrics;
		float             m_nextMapCacheSaveTime;
		int               m_lastSavedGraphNodes;
		int               m_lastSavedStuckZones;
	};
}

#endif // SKYHOOK_BOT_NAVIGATOR_H
