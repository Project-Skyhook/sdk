//=============================================================================//
//
// Purpose: Target perception, human-like aiming, recoil/lead, and duel movement
//
//=============================================================================//
#ifndef SKYHOOK_BOT_COMBAT_H
#define SKYHOOK_BOT_COMBAT_H
#pragma once

#include "bot_defs.h"

class CPlayer;
class CWeaponX;

namespace SkyhookBots
{
	class CBotCombat
	{
	public:
		static Vector3D GetEyePosition(const CPlayer* pPlayer);
		static Vector3D GetAimPoint(const CPlayer* pTarget, float headBias);
		static bool HasLineOfSight(const Vector3D& fromPos, const Vector3D& toPos);

		static CWeaponX* GetActiveWeapon(const CPlayer* pPlayer);
		static CWeaponX* GetPrimaryWeapon(const CPlayer* pPlayer, int slotIndex);
		static bool HasAnyLoadedWeapon(const CPlayer* pPlayer);

		// Scans for best enemy target; updates state.targetEdict, hasTargetLOS, lastKnownTargetPos
		static CPlayer* UpdateTargetSelection(CPlayer* pBot, BotState_t& state, bool canScanThisTick, float curTime);

		// Generates aim angles, combat strafing/crouching, firing/ADS/reload/weapon-swap inputs
		static void UpdateCombatInputs(CPlayer* pBot, CPlayer* pTarget, BotState_t& state,
			const BotDifficultyProfile_t& diff, float curTime, float dt,
			QAngle& outDesiredAngles, float& outForward, float& outSide, int& outButtons,
			WeaponInventorySlot_t& outWeaponSlot);
	};
}

#endif // SKYHOOK_BOT_COMBAT_H
