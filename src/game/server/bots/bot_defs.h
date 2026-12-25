//=============================================================================//
//
// Purpose: Skyhook Bot definitions, input masks, difficulty curves, and state
//
//=============================================================================//
#ifndef SKYHOOK_BOT_DEFS_H
#define SKYHOOK_BOT_DEFS_H
#pragma once

#include "mathlib/vector.h"
#include "game/shared/predictioncopy.h"
#include "game/shared/r1/weapon_inventory.h"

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
	};

	struct BotDifficultyProfile_t
	{
		float reactionTimeSec;     // Delay before opening fire on new target
		float aimTurnSpeedDeg;     // Max degrees/sec angular slew
		float stationarySpreadDeg; // Aim jitter vs stationary target
		float movingSpreadDeg;     // Aim jitter vs moving target
		float leadAccuracy;        // 0..1 projectile velocity lead accuracy
		float fireToleranceDeg;    // Max angular error allowed to pull trigger
		float strafeAgility;       // 0..1 frequency & crispness of strafe changes
		float crouchDodgeChance;   // 0..1 chance to crouch-weave during duel
		float headAimBias;         // 0..1 blend from chest toward head
		float burstOnDuration;     // Long-range burst fire window
		float burstOffDuration;    // Pause between bursts at long range
	};

	inline BotDifficultyProfile_t BuildDifficultyProfile(float d)
	{
		if (d < 0.0f) d = 0.0f;
		if (d > 1.0f) d = 1.0f;

		auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };

		BotDifficultyProfile_t p{};
		p.reactionTimeSec     = lerp(0.55f, 0.12f, d);
		p.aimTurnSpeedDeg     = lerp(155.0f, 520.0f, d);
		p.stationarySpreadDeg = lerp(4.8f, 0.65f, d);
		p.movingSpreadDeg     = lerp(7.2f, 1.35f, d);
		p.leadAccuracy        = lerp(0.15f, 0.92f, d);
		p.fireToleranceDeg    = lerp(12.0f, 5.5f, d);
		p.strafeAgility       = lerp(0.28f, 1.0f, d);
		p.crouchDodgeChance   = lerp(0.04f, 0.42f, d);
		p.headAimBias         = lerp(0.05f, 0.48f, d);
		p.burstOnDuration     = lerp(0.25f, 0.55f, d);
		p.burstOffDuration    = lerp(0.45f, 0.14f, d);
		return p;
	}

	constexpr int kMaxBotWaypoints = 64;
	constexpr int kMaxBotSlots = 128;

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

	struct BotState_t
	{
		bool active = false;
		int edict = 0;
		int commandNumber = 1;
		float personalityOffset = 0.0f; // Per-bot variance in [-0.12, +0.12]
		float rngSeed = 0.0f;

		// Current Utility AI goal
		BotGoalType_e currentGoal = BOT_GOAL_ROAM;
		float goalCommitUntil = 0.0f;
		Vector3D goalPos = Vector3D(0.0f, 0.0f, 0.0f);
		bool hasGoalPos = false;

		// Smooth eye angles maintained across ticks
		QAngle viewAngles = QAngle(0.0f, 0.0f, 0.0f);
		bool anglesInitialized = false;

		// NavMesh path state
		Vector3D waypoints[kMaxBotWaypoints];
		int waypointCount = 0;
		int currentWaypoint = 0;
		Vector3D pathGoal = Vector3D(0.0f, 0.0f, 0.0f);
		float nextRepathTime = 0.0f;

		// Stuck recovery & movement flourishes
		Vector3D lastProgressPos = Vector3D(0.0f, 0.0f, 0.0f);
		float lastProgressTime = 0.0f;
		float jumpUntilTime = 0.0f;
		float slideUntilTime = 0.0f;
		float nextSlideTime = 0.0f;
		float unstuckStrafeUntil = 0.0f;
		float unstuckStrafeDir = 1.0f;
		float doorUseUntil = 0.0f;

		// Roaming state
		Vector3D roamTarget = Vector3D(0.0f, 0.0f, 0.0f);
		bool hasRoamTarget = false;
		float nextRoamPickTime = 0.0f;

		// Combat & perception state
		int targetEdict = -1;
		bool hasTargetLOS = false;
		Vector3D lastKnownTargetPos = Vector3D(0.0f, 0.0f, 0.0f);
		Vector3D lastKnownTargetVel = Vector3D(0.0f, 0.0f, 0.0f);
		float targetAcquiredTime = 0.0f;
		float targetLastSeenTime = 0.0f;
		float nextTargetScanTime = 0.0f;

		// Revenge / damage reaction
		int lastAttackerEdict = -1;
		float lastDamagedTime = 0.0f;

		// Combat movement & weapon timers
		float strafeDir = 1.0f;
		float nextStrafeFlipTime = 0.0f;
		float crouchUntilTime = 0.0f;
		float nextCrouchCheckTime = 0.0f;
		float reloadCooldownUntil = 0.0f;
		float weaponSwapCooldownUntil = 0.0f;
		float firePulsePhase = 0.0f;

		// Script-driven overrides (Survival looting, healing, revives, abilities, modes)
		BotScriptOrder_t scriptOrder;
		int forcedButtonMask = 0;
		float forcedButtonUntil = 0.0f;
		WeaponInventorySlot_t pendingWeaponSlot = WEAPON_INVENTORY_SLOT_INVALID;
		float pendingWeaponUntil = 0.0f;

		// Think scheduling
		float nextBrainEvalTime = 0.0f;

		void Reset(int slotEdict, float curTime)
		{
			*this = BotState_t{};
			active = true;
			edict = slotEdict;
			commandNumber = 1;
			rngSeed = static_cast<float>((slotEdict * 2654435761u) & 0xFFFFu) / 65535.0f;
			personalityOffset = (rngSeed - 0.5f) * 0.20f;
			lastProgressTime = curTime;
			nextRoamPickTime = curTime + 0.5f + rngSeed;
			nextStrafeFlipTime = curTime + 0.6f;
		}
	};

	// Angle math helpers
	inline float NormalizeAngle(float deg)
	{
		while (deg > 180.0f) deg -= 360.0f;
		while (deg < -180.0f) deg += 360.0f;
		return deg;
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
