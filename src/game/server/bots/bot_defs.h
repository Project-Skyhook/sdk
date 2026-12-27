//=============================================================================//
//
// Purpose: Skyhook AutoPlayer definitions, input masks, predictive navigation
//          state, cover-peek state machine, utility scores, and debug telemetry
//
//=============================================================================//
#ifndef SKYHOOK_BOT_DEFS_H
#define SKYHOOK_BOT_DEFS_H
#pragma once

#include "mathlib/vector.h"
#include "game/shared/predictioncopy.h"
#include "game/shared/r1/weapon_inventory.h"
#include <cstring>

namespace SkyhookBots
{
	constexpr int BOT_FL_ONGROUND = (1 << 0);

	// Verified Season 3 CUserCmd::buttons bitmasks
	constexpr int BOT_IN_ATTACK                = (1 << 0);  // 0x00000001
	constexpr int BOT_IN_JUMP                  = (1 << 1);  // 0x00000002
	constexpr int BOT_IN_DUCK                  = (1 << 2);  // 0x00000004
	constexpr int BOT_IN_FORWARD               = (1 << 3);  // 0x00000008
	constexpr int BOT_IN_BACK                  = (1 << 4);  // 0x00000010
	constexpr int BOT_IN_USE                   = (1 << 5);  // 0x00000020
	constexpr int BOT_IN_PAUSEMENU             = (1 << 6);  // 0x00000040
	constexpr int BOT_IN_LEFT                  = (1 << 7);  // 0x00000080
	constexpr int BOT_IN_RIGHT                 = (1 << 8);  // 0x00000100
	constexpr int BOT_IN_MOVELEFT              = (1 << 9);  // 0x00000200
	constexpr int BOT_IN_MOVERIGHT             = (1 << 10); // 0x00000400
	constexpr int BOT_IN_WALK                  = (1 << 11); // 0x00000800
	constexpr int BOT_IN_RELOAD                = (1 << 12); // 0x00001000
	constexpr int BOT_IN_USE_LONG              = (1 << 13); // 0x00002000
	constexpr int BOT_IN_WEAPON_DISCARD        = (1 << 14); // 0x00004000
	constexpr int BOT_IN_SPEED                 = (1 << 15); // 0x00008000 (Sprint)
	constexpr int BOT_IN_ZOOM                  = (1 << 16); // 0x00010000 (ADS)
	constexpr int BOT_IN_ZOOM_TOGGLE           = (1 << 17); // 0x00020000
	constexpr int BOT_IN_MELEE                 = (1 << 18); // 0x00040000
	constexpr int BOT_IN_WEAPON_CYCLE          = (1 << 19); // 0x00080000
	constexpr int BOT_IN_OFFHAND0              = (1 << 20); // 0x00100000 (Ordnance)
	constexpr int BOT_IN_OFFHAND1              = (1 << 21); // 0x00200000 (Tactical)
	constexpr int BOT_IN_OFFHAND2              = (1 << 22); // 0x00400000
	constexpr int BOT_IN_OFFHAND3              = (1 << 23); // 0x00800000
	constexpr int BOT_IN_OFFHAND4              = (1 << 24); // 0x01000000 (Ultimate)
	constexpr int BOT_IN_OFFHAND_QUICK         = (1 << 25); // 0x02000000
	constexpr int BOT_IN_DUCKTOGGLE            = (1 << 26); // 0x04000000
	constexpr int BOT_IN_USE_AND_RELOAD        = (1 << 27); // 0x08000000
	constexpr int BOT_IN_DODGE                 = (1 << 28); // 0x10000000
	constexpr int BOT_IN_VARIABLE_SCOPE_TOGGLE = (1 << 29); // 0x20000000
	constexpr int BOT_IN_PING                  = (1 << 30); // 0x40000000
	constexpr int BOT_IN_USE_ALT               = (1 << 31); // 0x80000000

	enum BotGoalType_e : int
	{
		BOT_GOAL_NONE = 0,
		BOT_GOAL_ROAM = 1,
		BOT_GOAL_COMBAT = 2,
		BOT_GOAL_LOOT = 3,
		BOT_GOAL_HEAL = 4,
		BOT_GOAL_RING_ROTATE = 5,
		BOT_GOAL_REVIVE = 6,
		BOT_GOAL_SKYDIVE = 7,
		BOT_GOAL_FOLLOW_LEADER = 8,
		BOT_GOAL_OBJECTIVE = 9,
		BOT_GOAL_COUNT = 10,
	};

	enum BotPeekState_e : int
	{
		PEEK_NONE = 0,
		PEEK_MOVE_TO_COVER = 1,
		PEEK_HOLDING_COVER = 2,
		PEEK_PEEKING_OUT = 3,
	};

	struct BotDifficultyProfile_t
	{
		float difficulty;          // Clamped [0..1] effective skill
		float reactionTimeSec;     // Delay before opening fire on new target
		float aimTurnSpeedDeg;     // Max degrees/sec angular slew
		float leadAccuracy;        // 0..1 projectile velocity & gravity lead accuracy
		float fireToleranceDeg;    // Max angular error allowed to pull trigger
		float strafeAgility;       // 0..1 frequency & crispness of strafe changes
		float crouchDodgeChance;   // 0..1 chance to crouch-weave during duel
		float jumpStrafeChance;    // 0..1 chance to jump/slide-strafe under fire
		float headAimBias;         // 0..1 blend from chest toward head
		float burstOnDuration;     // Long-range burst fire window
		float burstOffDuration;    // Pause between bursts at long range
		float hitChanceScale;      // Scales base retail hit probability by difficulty
		float coverUsageBias;      // 0..1 willingness to use cover & peeking
		float recoilControl;       // 0..1 fraction of weapon viewpunch actively counter-pulled
	};

	inline BotDifficultyProfile_t BuildDifficultyProfile(float d)
	{
		if (d < 0.0f) d = 0.0f;
		if (d > 1.0f) d = 1.0f;

		auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };

		BotDifficultyProfile_t p{};
		p.difficulty        = d;
		p.reactionTimeSec   = lerp(0.45f, 0.09f, d);
		p.aimTurnSpeedDeg   = lerp(245.0f, 620.0f, d);
		p.leadAccuracy      = lerp(0.25f, 0.95f, d);
		p.fireToleranceDeg  = lerp(13.5f, 5.5f, d);
		p.strafeAgility     = lerp(0.35f, 1.0f, d);
		p.crouchDodgeChance = lerp(0.08f, 0.48f, d);
		p.jumpStrafeChance  = lerp(0.05f, 0.30f, d);
		p.headAimBias       = lerp(0.08f, 0.52f, d);
		p.burstOnDuration   = lerp(0.28f, 0.65f, d);
		p.burstOffDuration  = lerp(0.40f, 0.11f, d);
		p.hitChanceScale    = lerp(0.70f, 2.35f, d);
		p.coverUsageBias    = lerp(0.35f, 0.95f, d);
		p.recoilControl     = lerp(0.32f, 0.90f, d);
		return p;
	}

	constexpr int kMaxBotWaypoints = 64;
	constexpr int kMaxBotSlots = 128;
	constexpr int kMaxHazardZones = 16;
	constexpr int kMaxTrackedTargets = 8;
	constexpr int kMaxClearHistory = 16;
	constexpr int kMaxStuckAvoidPoints = 8;
	constexpr int kMaxDebugFeelers = 12;

	struct BotDebugFeeler_t
	{
		Vector3D start = Vector3D(0.0f, 0.0f, 0.0f);
		Vector3D end = Vector3D(0.0f, 0.0f, 0.0f);
		int status = 0; // 0=clear, 1=blocked, 2=vault/climb, 3=cliff, 4=chosen
	};

	struct BotHazardZone_t
	{
		bool active = false;
		Vector3D center = Vector3D(0.0f, 0.0f, 0.0f);
		float radius = 0.0f;
		float expireTime = 0.0f;
	};

	struct BotArenaBounds_t
	{
		bool valid = false;
		Vector3D center = Vector3D(0.0f, 0.0f, 0.0f);
		float radius = 0.0f;
	};

	struct BotRingState_t
	{
		bool valid = false;
		bool closing = false;
		Vector3D center = Vector3D(0.0f, 0.0f, 0.0f);
		float currentRadius = 0.0f;
		Vector3D nextCenter = Vector3D(0.0f, 0.0f, 0.0f);
		float nextRadius = 0.0f;
		float lastUpdateTime = 0.0f;
	};

	struct BotScriptOrder_t
	{
		BotGoalType_e goalType = BOT_GOAL_NONE;
		Vector3D targetPos = Vector3D(0.0f, 0.0f, 0.0f);
		float expireTime = 0.0f;
		int extraButtons = 0;
		bool hasLookTarget = false;
		Vector3D lookTarget = Vector3D(0.0f, 0.0f, 0.0f);
	};

	// AutoPlayer Target Tracker slot: remembers recently seen threats & damage dealt
	struct BotTrackedTarget_t
	{
		int edict = -1;
		Vector3D lastSeenPos = Vector3D(0.0f, 0.0f, 0.0f);
		Vector3D lastSeenVel = Vector3D(0.0f, 0.0f, 0.0f);
		float firstSpottedTime = 0.0f;
		float lastSeenTime = 0.0f;
		float lastLostLosTime = 0.0f;
		float damageReceived = 0.0f;
		float lastDamageTime = 0.0f;
		bool hasLOS = false;
	};

	// AutoPlayer Polar Aim-Offset & Hit-Gate state (models natural human miss arcs)
	struct BotAimState_t
	{
		float polarAngleRad = 0.0f;
		float polarRadius = 32.0f;
		bool  polarInitialized = false;
		float nextNewAngleTime = 0.0f;
		float nextOffsetStepTime = 0.0f;

		bool  shouldHit = false;
		float nextHitRollTime = 0.0f;

		// Target velocity change tracking for reacquisition penalty
		Vector3D prevTargetVel = Vector3D(0.0f, 0.0f, 0.0f);
		float reacquireUntilTime = 0.0f;

		// Debug telemetry
		Vector3D lastLeadPos = Vector3D(0.0f, 0.0f, 0.0f);
		Vector3D lastFinalAimPos = Vector3D(0.0f, 0.0f, 0.0f);
		float lastAimRadius = 0.0f;
	};

	struct BotState_t
	{
		bool active = false;
		int edict = 0;
		int commandNumber = 1;
		float personalityOffset = 0.0f; // Per-bot variance in [-0.12, +0.12]
		float rngSeed = 0.0f;
		uint32_t rngState = 1u;
		float landedTime = -1.0f;       // Timestamp when bot left skydive/spawned grounded
		int squadRole = 0;              // 0=point, 1=left flank, 2=right flank
		bool meleeOnly = false;         // Shadow Royale shadow / Gun Game knife tier

		// Current Utility AI goal & score breakdown
		BotGoalType_e currentGoal = BOT_GOAL_ROAM;
		float goalCommitUntil = 0.0f;
		float goalActiveSince = 0.0f; // Dave Mark IAUS momentum timer
		Vector3D goalPos = Vector3D(0.0f, 0.0f, 0.0f);
		bool hasGoalPos = false;
		float lastGoalScores[BOT_GOAL_COUNT] = {};
		float lastEffectiveDiff = 0.5f;

		// Smooth eye angles maintained across ticks
		QAngle viewAngles = QAngle(0.0f, 0.0f, 0.0f);
		bool anglesInitialized = false;

		// NavMesh path & corridor state (retail r5-270 updateWaypointProgress)
		Vector3D waypoints[kMaxBotWaypoints];
		bool waypointIsJump[kMaxBotWaypoints];
		int waypointCount = 0;
		int currentWaypoint = 0;
		Vector3D prevWaypointPos = Vector3D(0.0f, 0.0f, 0.0f);
		Vector3D pathGoal = Vector3D(0.0f, 0.0f, 0.0f);
		float nextRepathTime = 0.0f;
		float outsideCorridorSince = -1.0f;
		float lastWpDist2D = 99999.0f;
		float wpNoProgressSince = -1.0f;
		bool lastPathFailed = false;
		bool lastPathPartial = false;
		bool navMeshActive = false;

		// Retail StuckEscapeProcedure, Breadcrumbs & Local Obstacle Repulsion
		Vector3D clearHistory[kMaxClearHistory];
		int clearHistoryHead = 0;
		int clearHistoryCount = 0;
		Vector3D stuckAvoidPoints[kMaxStuckAvoidPoints];
		float stuckAvoidExpires[kMaxStuckAvoidPoints] = {};
		int stuckAvoidCursor = 0;
		bool inStuckEscape = false;
		Vector3D stuckEscapeTarget = Vector3D(0.0f, 0.0f, 0.0f);
		float stuckEscapeUntil = 0.0f;
		int stuckEscapeRetries = 0;

		// Predictive geometry steering, headroom crouch, door handling & Apex movement tech
		Vector3D lastProgressPos = Vector3D(0.0f, 0.0f, 0.0f);
		float lastProgressTime = 0.0f;
		int consecutiveStuckCount = 0;
		float jumpUntilTime = 0.0f;
		float nextRLJumpTime = 0.0f;
		float climbUntilTime = 0.0f;
		float climbWallYaw = 0.0f;
		float climbTargetZ = 0.0f;
		bool  hasClimbWallYaw = false;
		// Tactical high-ground climbing in combat (EQS elevation + LOS)
		float nextHighGroundScanTime = 0.0f;
		bool  climbingHighGround = false;
		Vector3D highGroundGoalPos = Vector3D(0.0f, 0.0f, 0.0f);
		float highGroundCommitUntil = 0.0f;
		// Andrew Fray Context Steering temporal danger map (prevents frame-to-frame corner twitching)
		float prevSteerDanger[kMaxDebugFeelers] = {};
		bool  hasPrevSteerDanger = false;
		float slideUntilTime = 0.0f;
		float slideJumpAtTime = 0.0f;
		float nextSlideTime = 0.0f;
		float airStrafeDir = 1.0f;
		float unstuckStrafeUntil = 0.0f;
		float unstuckStrafeDir = 1.0f;
		float doorUseUntil = 0.0f;
		float doorDetectedTime = -1.0f;
		float crouchForCeilingUntil = 0.0f;
		float geoSteerOffsetDeg = 0.0f;
		float geoSteerCommitUntil = 0.0f;
		float geoSteerCommitDir = 0.0f;
		float steerDeflectSince = -1.0f;
		float nextGeoScanTime = 0.0f;
		float cachedSlopeZ = 0.0f;
		float cachedCenterClear = 240.0f;
		bool  cachedCliffAhead = false;
		bool  cachedIndoors = false;
		bool  sprintPulseToggle = false;
		Vector3D smoothedSteerDir = Vector3D(1.0f, 0.0f, 0.0f);

		// Google-Maps Predictive Lookahead, Pure-Pursuit Carrot & Shared Road Graph tracking
		Vector3D lookaheadCarrotPos = Vector3D(0.0f, 0.0f, 0.0f);
		bool  hasLookaheadCarrot = false;
		bool  lookaheadObstacleAhead = false;
		Vector3D lookaheadObstaclePos = Vector3D(0.0f, 0.0f, 0.0f);
		int   lastGraphNodeIdx = -1;
		float lastGraphRecordTime = 0.0f;
		float lastLocomotionCallTime = -1.0f;
		Vector3D lastMetricPos = Vector3D(0.0f, 0.0f, 0.0f);
		bool  hasMetricPos = false;
		bool  usingGraphPath = false;

		// Bug2 stateful wall-following & multi-room building exit state (Olympus + off-mesh)
		bool  wallFollowActive = false;
		float wallFollowDir = 1.0f;            // +1 = wall on left (turn right around dead ends), -1 = wall on right
		float wallFollowUntil = 0.0f;
		float wallFollowStartGoalDist = 0.0f;
		float wallFollowHeadingYaw = 0.0f;
		Vector3D badGoalPos = Vector3D(0.0f, 0.0f, 0.0f);
		float badGoalUntil = 0.0f;

		// Debug feelers captured on latest predictive steering scan
		BotDebugFeeler_t debugFeelers[kMaxDebugFeelers];
		int debugFeelerCount = 0;

		// Roaming state
		Vector3D roamTarget = Vector3D(0.0f, 0.0f, 0.0f);
		bool hasRoamTarget = false;
		float nextRoamPickTime = 0.0f;

		// Target Tracker & primary combat target
		BotTrackedTarget_t trackedTargets[kMaxTrackedTargets];
		int targetEdict = -1;
		bool hasTargetLOS = false;
		Vector3D lastKnownTargetPos = Vector3D(0.0f, 0.0f, 0.0f);
		Vector3D lastKnownTargetVel = Vector3D(0.0f, 0.0f, 0.0f);
		Vector3D lastLosCornerPos = Vector3D(0.0f, 0.0f, 0.0f);
		float targetAcquiredTime = 0.0f;
		float targetLastSeenTime = 0.0f;
		float targetLostLosTime = 0.0f;
		float lastLosBreakTime = -10.0f;
		float nextTargetScanTime = 0.0f;

		// Polar aim-offset & hit-chance controller
		BotAimState_t aim;

		// Suppressive fire & Retail Cover-Peek Tactical State Machine
		float suppressStartTime = -1.0f;
		float suppressUntilTime = 0.0f;
		bool  seekingCover = false;
		BotPeekState_e peekState = PEEK_NONE;
		Vector3D coverPos = Vector3D(0.0f, 0.0f, 0.0f);
		Vector3D peekPos = Vector3D(0.0f, 0.0f, 0.0f);
		Vector3D altPeekPos = Vector3D(0.0f, 0.0f, 0.0f);
		bool  hasAltPeek = false;
		bool  usingAltPeek = false;
		bool  isHeadglitchCover = false;
		float coverUntilTime = 0.0f;
		float peekPhaseUntil = 0.0f;
		float coverRefreshAt = 0.0f;
		float nextCoverSearchTime = 0.0f;
		float nextOrdnanceTime = 0.0f;

		// Revenge / damage reaction & shield-crack detection
		int lastAttackerEdict = -1;
		float lastDamagedTime = 0.0f;
		float recentDamageAccum = 0.0f;
		int prevShieldHealth = 0;

		// Combat movement & weapon timers
		float strafeDir = 1.0f;
		float nextStrafeFlipTime = 0.0f;
		float crouchUntilTime = 0.0f;
		float nextCrouchCheckTime = 0.0f;
		float evasiveJumpUntil = 0.0f;
		float nextEvasiveCheckTime = 0.0f;
		float reloadCooldownUntil = 0.0f;
		float weaponSwapCooldownUntil = 0.0f;
		float firePulsePhase = 0.0f;
		bool  isADSLocked = false;
		float adsLockUntil = 0.0f;
		Vector3D recoilComp = Vector3D(0.0f, 0.0f, 0.0f);

		// Zipline & world mobility anti-spam / mount-timeout state
		bool  wasZiplining = false;
		float ziplineStartTime = -1.0f;
		float ziplineCooldownUntil = 0.0f;
		float mobMountStartTime = -1.0f;

		// Script-driven overrides (Survival looting, healing, revives, abilities, modes)
		BotScriptOrder_t scriptOrder;
		int forcedButtonMask = 0;
		float forcedButtonUntil = 0.0f;
		WeaponInventorySlot_t pendingWeaponSlot = WEAPON_INVENTORY_SLOT_INVALID;
		float pendingWeaponUntil = 0.0f;

		// Live debug strings (mode objective + C++ sub-action)
		char debugScriptLabel[64] = {};
		char debugSubState[48] = {};

		// Think scheduling
		float nextBrainEvalTime = 0.0f;

		// Fast deterministic per-bot PRNG in [0, 1)
		float NextRand01()
		{
			rngState = rngState * 1664525u + 1013904223u;
			return static_cast<float>((rngState >> 8) & 0x00FFFFFFu) / 16777216.0f;
		}

		float NextRandRange(float lo, float hi)
		{
			return lo + (hi - lo) * NextRand01();
		}

		void SetSubState(const char* txt)
		{
			if (!txt)
			{
				debugSubState[0] = '\0';
				return;
			}
			std::strncpy(debugSubState, txt, sizeof(debugSubState) - 1);
			debugSubState[sizeof(debugSubState) - 1] = '\0';
		}

		void SetScriptLabel(const char* txt)
		{
			if (!txt)
			{
				debugScriptLabel[0] = '\0';
				return;
			}
			std::strncpy(debugScriptLabel, txt, sizeof(debugScriptLabel) - 1);
			debugScriptLabel[sizeof(debugScriptLabel) - 1] = '\0';
		}

		void RecordClearPosition(const Vector3D& pos)
		{
			if (clearHistoryCount > 0)
			{
				const int lastIdx = (clearHistoryHead + kMaxClearHistory - 1) % kMaxClearHistory;
				if ((clearHistory[lastIdx] - pos).LengthSqr() < (96.0f * 96.0f))
					return;
			}
			clearHistory[clearHistoryHead] = pos;
			clearHistoryHead = (clearHistoryHead + 1) % kMaxClearHistory;
			if (clearHistoryCount < kMaxClearHistory)
				++clearHistoryCount;
		}

		void AddStuckAvoidPoint(const Vector3D& pos, float curTime, float ttlSec = 14.0f)
		{
			stuckAvoidPoints[stuckAvoidCursor] = pos;
			stuckAvoidExpires[stuckAvoidCursor] = curTime + ttlSec;
			stuckAvoidCursor = (stuckAvoidCursor + 1) % kMaxStuckAvoidPoints;
		}

		void Reset(int slotEdict, float curTime)
		{
			*this = BotState_t{};
			active = true;
			edict = slotEdict;
			commandNumber = 1;
			rngState = static_cast<uint32_t>(slotEdict * 2654435761u) ^ 0x9E3779B9u;
			if (rngState == 0) rngState = 1u;
			rngSeed = NextRand01();
			personalityOffset = (rngSeed - 0.5f) * 0.20f;
			squadRole = slotEdict % 3;
			landedTime = curTime;
			lastProgressTime = curTime;
			nextRoamPickTime = curTime + 0.5f + rngSeed;
			nextStrafeFlipTime = curTime + 0.5f + rngSeed * 0.4f;
			strafeDir = (slotEdict & 1) ? 1.0f : -1.0f;
			SetSubState("INIT");
		}
	};

	// Angle math helpers
	inline float NormalizeAngle(float deg)
	{
		if (!std::isfinite(deg))
			return 0.0f;
		deg = fmodf(deg + 180.0f, 360.0f);
		if (deg < 0.0f) deg += 360.0f;
		return deg - 180.0f;
	}

	inline QAngle VectorToAngles(const Vector3D& delta)
	{
		const float horiz = sqrtf(delta.x * delta.x + delta.y * delta.y);
		float pitch = 0.0f;
		float yaw = 0.0f;
		if (horiz > 0.001f || fabsf(delta.z) > 0.001f)
		{
			pitch = -atan2f(delta.z, horiz) * (180.0f / 3.14159265f);
			yaw = atan2f(delta.y, delta.x) * (180.0f / 3.14159265f);
		}
		if (pitch > 85.0f) pitch = 85.0f;
		if (pitch < -85.0f) pitch = -85.0f;
		return QAngle(pitch, NormalizeAngle(yaw), 0.0f);
	}

	inline float ApproachAngle(float current, float target, float maxDelta)
	{
		const float diff = NormalizeAngle(target - current);
		if (diff > maxDelta)
			return NormalizeAngle(current + maxDelta);
		if (diff < -maxDelta)
			return NormalizeAngle(current - maxDelta);
		return NormalizeAngle(target);
	}

	inline float AngleDiffDeg(const QAngle& a, const QAngle& b)
	{
		const float dp = NormalizeAngle(a.x - b.x);
		const float dy = NormalizeAngle(a.y - b.y);
		return sqrtf(dp * dp + dy * dy);
	}
}

#endif // SKYHOOK_BOT_DEFS_H
