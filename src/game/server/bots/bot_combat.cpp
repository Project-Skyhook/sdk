//=============================================================================//
//
// Purpose: Target perception, human-like aiming, recoil/lead, and duel movement
//
//=============================================================================//
#include "core/stdafx.h"
#include "bot_combat.h"
#include "game/server/player.h"
#include "game/server/util_server.h"
#include "game/server/entitylist.h"
#include "game/server/r1/weapon_x.h"
#include "engine/server/server.h"
#include "engine/enginetrace.h"
#include "public/bspflags.h"

#include <cmath>
#include <cstring>

namespace SkyhookBots
{
	namespace
	{
		constexpr float kMaxAwarenessRange = 4200.0f; // ~106m
		constexpr float kDefaultProjectileSpeed = 24000.0f;

		bool IsMeleeOrHolsterName(const char* name)
		{
			if (!name || !name[0])
				return true;
			return (V_stristr(name, "melee") != nullptr) ||
				(V_stristr(name, "ability") != nullptr) ||
				(V_stristr(name, "consumable") != nullptr);
		}

		float GetIdealCombatDistance(const char* weaponName)
		{
			if (!weaponName || !weaponName[0])
				return 550.0f;
			if (V_stristr(weaponName, "shotgun") || V_stristr(weaponName, "mastiff") ||
				V_stristr(weaponName, "peacekeeper") || V_stristr(weaponName, "eva") ||
				V_stristr(weaponName, "mozambique"))
				return 280.0f;
			if (V_stristr(weaponName, "sniper") || V_stristr(weaponName, "kraber") ||
				V_stristr(weaponName, "longbow") || V_stristr(weaponName, "g2") ||
				V_stristr(weaponName, "charge_rifle") || V_stristr(weaponName, "doubletake"))
				return 1450.0f;
			if (V_stristr(weaponName, "r97") || V_stristr(weaponName, "alternator") ||
				V_stristr(weaponName, "pdw") || V_stristr(weaponName, "pistol"))
				return 440.0f;
			return 780.0f;
		}
	}

	Vector3D CBotCombat::GetEyePosition(const CPlayer* pPlayer)
	{
		const Vector3D origin = pPlayer->GetAbsOrigin();
		const Vector3D viewOff = pPlayer->GetViewOffset();
		if (viewOff.z > 5.0f)
			return origin + viewOff;
		return Vector3D(origin.x, origin.y, origin.z + 60.0f);
	}

	Vector3D CBotCombat::GetAimPoint(const CPlayer* pTarget, float headBias)
	{
		const Vector3D origin = pTarget->GetAbsOrigin();
		const Vector3D eye = GetEyePosition(pTarget);
		if (pTarget->IsDowned())
			return Vector3D(origin.x, origin.y, origin.z + 20.0f);

		const float chestZ = origin.z + (eye.z - origin.z) * 0.72f;
		const float headZ = eye.z - 2.0f;
		const float z = chestZ + (headZ - chestZ) * Clamp(headBias, 0.0f, 1.0f);
		return Vector3D(origin.x, origin.y, z);
	}

	bool CBotCombat::HasLineOfSight(const Vector3D& fromPos, const Vector3D& toPos)
	{
		if (!g_pEngineTraceServer)
			return true;

		Ray_t ray(fromPos, toPos);
		trace_t tr{};
		g_pEngineTraceServer->TraceRay(ray, TRACE_MASK_SHOT_BRUSHONLY, &tr);
		return tr.fraction >= 0.96f;
	}

	CWeaponX* CBotCombat::GetActiveWeapon(const CPlayer* pPlayer)
	{
		if (!pPlayer || !g_serverEntityList)
			return nullptr;

		const EHANDLE& hActive = pPlayer->GetWeaponInventory().activeWeapons[0];
		if (!hActive.IsValid())
			return nullptr;

		return reinterpret_cast<CWeaponX*>(g_serverEntityList->LookupEntity(hActive));
	}

	CWeaponX* CBotCombat::GetPrimaryWeapon(const CPlayer* pPlayer, int slotIndex)
	{
		if (!pPlayer || !g_serverEntityList || slotIndex < 0 || slotIndex >= MAX_INVENTORY_WEAPONS)
			return nullptr;

		const EHANDLE& hWep = pPlayer->GetWeaponInventory().weapons[slotIndex];
		if (!hWep.IsValid())
			return nullptr;

		return reinterpret_cast<CWeaponX*>(g_serverEntityList->LookupEntity(hWep));
	}

	bool CBotCombat::HasAnyLoadedWeapon(const CPlayer* pPlayer)
	{
		for (int s = 0; s < 2; ++s)
		{
			CWeaponX* pWep = GetPrimaryWeapon(pPlayer, s);
			if (pWep && !IsMeleeOrHolsterName(pWep->GetWeaponName()))
			{
				if (pWep->GetAmmoInClip() > 0 || pWep->GetAmmoInStockpile() > 0)
					return true;
			}
		}
		CWeaponX* pAct = GetActiveWeapon(pPlayer);
		if (pAct && !IsMeleeOrHolsterName(pAct->GetWeaponName()))
		{
			if (pAct->GetAmmoInClip() > 0 || pAct->GetAmmoInStockpile() > 0)
				return true;
		}
		return false;
	}

	CPlayer* CBotCombat::UpdateTargetSelection(CPlayer* pBot, BotState_t& state, bool canScanThisTick, float curTime)
	{
		if (!pBot || !g_pServer || !g_ServerGlobalVariables)
			return nullptr;

		const int botEdict = pBot->GetEdict();
		const int botTeam = pBot->GetTeamNum();
		const Vector3D botEye = GetEyePosition(pBot);

		// Validate current target first
		CPlayer* pCurrentTarget = nullptr;
		if (state.targetEdict > 0 && state.targetEdict <= g_ServerGlobalVariables->maxClients)
		{
			CPlayer* pCand = UTIL_PlayerByIndex(state.targetEdict);
			if (pCand && pCand != pBot && pCand->IsConnected() && pCand->IsAlive() && pCand->GetTeamNum() != botTeam)
			{
				const float dist = (pCand->GetAbsOrigin() - pBot->GetAbsOrigin()).Length();
				if (dist <= kMaxAwarenessRange * 1.15f)
					pCurrentTarget = pCand;
			}
		}

		if (!pCurrentTarget)
		{
			state.targetEdict = -1;
			state.hasTargetLOS = false;
		}

		// Throttled full enemy scan (respects server tick budget)
		if (canScanThisTick && curTime >= state.nextTargetScanTime)
		{
			state.nextTargetScanTime = curTime + 0.16f + state.rngSeed * 0.08f;

			CPlayer* pBest = nullptr;
			float bestScore = -1e9f;
			bool bestLOS = false;

			const int maxClients = g_ServerGlobalVariables->maxClients;
			for (int i = 1; i <= maxClients; ++i)
			{
				if (i == botEdict)
					continue;

				CPlayer* pOther = UTIL_PlayerByIndex(i);
				if (!pOther || !pOther->IsConnected() || !pOther->IsAlive())
					continue;
				if (pOther->GetTeamNum() == botTeam || pOther->GetTeamNum() <= 0)
					continue;
				if (pOther->IsSkydiving())
					continue;

				const Vector3D otherPos = pOther->GetAbsOrigin();
				const float dist = (otherPos - pBot->GetAbsOrigin()).Length();
				if (dist > kMaxAwarenessRange)
					continue;

				const Vector3D aimPt = GetAimPoint(pOther, 0.2f);
				const QAngle toAngles = VectorToAngles(aimPt - botEye);
				const float fovDelta = AngleDiffDeg(state.viewAngles, toAngles);

				const bool isRecentAttacker = (state.lastAttackerEdict == i && (curTime - state.lastDamagedTime) < 4.5f);
				const bool isCurrent = (state.targetEdict == i);

				// Ignore distant targets behind us unless they just shot us or are close
				if (!isRecentAttacker && !isCurrent && dist > 650.0f && fovDelta > 105.0f)
					continue;

				const bool los = HasLineOfSight(botEye, aimPt);
				if (!los && !isRecentAttacker && !isCurrent)
					continue;

				float score = 5000.0f - dist;
				if (los) score += 2500.0f;
				if (isRecentAttacker) score += 1600.0f;
				if (isCurrent) score += 500.0f;
				if (pOther->IsDowned()) score -= 1800.0f; // Prioritize standing threats over downed players
				score -= fovDelta * 6.0f;

				if (score > bestScore)
				{
					bestScore = score;
					pBest = pOther;
					bestLOS = los;
				}
			}

			if (pBest)
			{
				if (state.targetEdict != pBest->GetEdict())
				{
					state.targetEdict = pBest->GetEdict();
					state.targetAcquiredTime = curTime;
				}
				state.hasTargetLOS = bestLOS;
				if (bestLOS)
				{
					state.lastKnownTargetPos = pBest->GetAbsOrigin();
					state.lastKnownTargetVel = pBest->GetAbsVelocity();
					state.targetLastSeenTime = curTime;
				}
				pCurrentTarget = pBest;
			}
			else if (pCurrentTarget)
			{
				// Keep pursuing recently seen target for up to 3.5 seconds before dropping
				const bool los = HasLineOfSight(botEye, GetAimPoint(pCurrentTarget, 0.2f));
				state.hasTargetLOS = los;
				if (los)
				{
					state.lastKnownTargetPos = pCurrentTarget->GetAbsOrigin();
					state.lastKnownTargetVel = pCurrentTarget->GetAbsVelocity();
					state.targetLastSeenTime = curTime;
				}
				else if ((curTime - state.targetLastSeenTime) > 3.5f)
				{
					state.targetEdict = -1;
					pCurrentTarget = nullptr;
				}
			}
		}
		else if (pCurrentTarget && state.hasTargetLOS)
		{
			state.lastKnownTargetPos = pCurrentTarget->GetAbsOrigin();
			state.lastKnownTargetVel = pCurrentTarget->GetAbsVelocity();
		}

		return pCurrentTarget;
	}

	void CBotCombat::UpdateCombatInputs(CPlayer* pBot, CPlayer* pTarget, BotState_t& state,
		const BotDifficultyProfile_t& diff, float curTime, float dt,
		QAngle& outDesiredAngles, float& outForward, float& outSide, int& outButtons,
		WeaponInventorySlot_t& outWeaponSlot)
	{
		outForward = 0.0f;
		outSide = 0.0f;
		outWeaponSlot = WEAPON_INVENTORY_SLOT_INVALID;

		if (!pBot || !pTarget)
			return;

		const Vector3D botEye = GetEyePosition(pBot);
		Vector3D aimPoint = GetAimPoint(pTarget, diff.headAimBias);
		const Vector3D targetVel = pTarget->GetAbsVelocity();
		const float dist = (aimPoint - botEye).Length();

		// Projectile travel time lead scaled by difficulty
		const float travelTime = (dist / kDefaultProjectileSpeed) * diff.leadAccuracy;
		aimPoint += targetVel * travelTime;

		// Organic human aim sway + moving target tracking error
		const float targetSpeed = targetVel.Length();
		const float speedBlend = Clamp(targetSpeed / 260.0f, 0.0f, 1.0f);
		const float baseSpread = diff.stationarySpreadDeg + (diff.movingSpreadDeg - diff.stationarySpreadDeg) * speedBlend;

		// Tighten aim slightly after tracking target for >0.6s
		const float trackTime = curTime - state.targetAcquiredTime;
		const float settleScale = (trackTime < 0.6f) ? (1.35f - 0.35f * (trackTime / 0.6f)) : 1.0f;
		const float spread = baseSpread * settleScale;

		const float t = curTime * 3.7f + state.rngSeed * 31.415f;
		const float jitterPitch = sinf(t * 1.13f) * spread * 0.65f;
		const float jitterYaw = cosf(t * 0.87f) * spread;

		const QAngle exactAngles = VectorToAngles(aimPoint - botEye);
		outDesiredAngles = QAngle(
			Clamp(exactAngles.x + jitterPitch, -85.0f, 85.0f),
			NormalizeAngle(exactAngles.y + jitterYaw),
			0.0f);

		// Weapon management: draw firearm if holstered, swap to backup if empty, reload if dry
		CWeaponX* pActive = GetActiveWeapon(pBot);
		const char* activeName = pActive ? pActive->GetWeaponName() : "";
		const bool activeIsFirearm = pActive && !IsMeleeOrHolsterName(activeName);
		const bool activeEmpty = !activeIsFirearm || (pActive->GetAmmoInClip() <= 0 && !pActive->IsInReload());

		if (!activeIsFirearm && curTime >= state.weaponSwapCooldownUntil)
		{
			for (int s = 0; s < 2; ++s)
			{
				CWeaponX* pPrim = GetPrimaryWeapon(pBot, s);
				if (pPrim && !IsMeleeOrHolsterName(pPrim->GetWeaponName()) &&
					(pPrim->GetAmmoInClip() > 0 || pPrim->GetAmmoInStockpile() > 0))
				{
					outWeaponSlot = static_cast<WeaponInventorySlot_t>(s);
					state.weaponSwapCooldownUntil = curTime + 0.85f;
					break;
				}
			}
		}
		else if (activeEmpty && pActive && !pActive->IsInReload())
		{
			// Try swapping to loaded secondary weapon before reloading mid-duel
			bool swapped = false;
			if (curTime >= state.weaponSwapCooldownUntil)
			{
				for (int s = 0; s < 2; ++s)
				{
					CWeaponX* pPrim = GetPrimaryWeapon(pBot, s);
					if (pPrim && pPrim != pActive && !IsMeleeOrHolsterName(pPrim->GetWeaponName()) &&
						pPrim->GetAmmoInClip() > 0)
					{
						outWeaponSlot = static_cast<WeaponInventorySlot_t>(s);
						state.weaponSwapCooldownUntil = curTime + 1.0f;
						swapped = true;
						break;
					}
				}
			}

			if (!swapped && pActive->GetAmmoInStockpile() > 0 && curTime >= state.reloadCooldownUntil)
			{
				outButtons |= BOT_IN_RELOAD;
				state.reloadCooldownUntil = curTime + 1.2f;
			}
		}

		// Close-quarters melee fallback if completely out of guns/ammo
		if (!HasAnyLoadedWeapon(pBot) && dist < 130.0f)
		{
			outButtons |= BOT_IN_MELEE;
			outForward = 1.0f;
			outButtons |= BOT_IN_FORWARD;
			return;
		}

		// Combat strafe & spacing movement
		if (curTime >= state.nextStrafeFlipTime)
		{
			state.strafeDir = -state.strafeDir;
			const float baseDur = 0.95f - 0.55f * diff.strafeAgility;
			state.nextStrafeFlipTime = curTime + baseDur + state.rngSeed * 0.35f;
		}

		const float idealDist = GetIdealCombatDistance(activeName);
		if (dist > idealDist * 1.25f)
		{
			outForward = 0.85f;
			outButtons |= BOT_IN_FORWARD;
		}
		else if (dist < idealDist * 0.55f)
		{
			outForward = -0.85f;
			outButtons |= BOT_IN_BACK;
		}

		outSide = state.strafeDir;
		outButtons |= (state.strafeDir > 0.0f) ? BOT_IN_MOVERIGHT : BOT_IN_MOVELEFT;

		// Occasional crouch-weaving during close/mid duels
		if (dist < 1100.0f && curTime >= state.nextCrouchCheckTime)
		{
			state.nextCrouchCheckTime = curTime + 0.55f;
			const float roll = static_cast<float>(rand()) / static_cast<float>(RAND_MAX);
			if (roll < diff.crouchDodgeChance)
				state.crouchUntilTime = curTime + 0.28f;
		}
		if (curTime < state.crouchUntilTime)
			outButtons |= BOT_IN_DUCK;

		// ADS at medium/long range
		const bool reloading = pActive && pActive->IsInReload();
		if (state.hasTargetLOS && !reloading && dist > 380.0f)
		{
			outButtons |= BOT_IN_ZOOM;
		}

		// Trigger discipline: wait for reaction time, LOS, loaded clip, and aim alignment
		if (state.hasTargetLOS && activeIsFirearm && !reloading && pActive->GetAmmoInClip() > 0)
		{
			const bool reactionElapsed = (curTime - state.targetAcquiredTime) >= diff.reactionTimeSec;
			const float aimErr = AngleDiffDeg(state.viewAngles, exactAngles);

			if (reactionElapsed && aimErr <= diff.fireToleranceDeg)
			{
				// Burst control at longer ranges so recoil resets cleanly
				bool burstAllow = true;
				if (dist > 1100.0f)
				{
					state.firePulsePhase += dt;
					const float cycle = diff.burstOnDuration + diff.burstOffDuration;
					if (state.firePulsePhase >= cycle)
						state.firePulsePhase -= cycle;
					burstAllow = (state.firePulsePhase <= diff.burstOnDuration);
				}

				// Tap-fire semi-auto / sniper / shotgun weapons so trigger releases between shots
				const bool semiAuto = (V_stristr(activeName, "p2011") || V_stristr(activeName, "wingman") ||
					V_stristr(activeName, "g2") || V_stristr(activeName, "hemlok") ||
					V_stristr(activeName, "longbow") || V_stristr(activeName, "kraber") ||
					V_stristr(activeName, "peacekeeper") || V_stristr(activeName, "mastiff") ||
					V_stristr(activeName, "mozambique") || V_stristr(activeName, "doubletake"));

				if (burstAllow)
				{
					if (!semiAuto || ((state.commandNumber & 1) == 0))
						outButtons |= BOT_IN_ATTACK;
				}
			}
		}
	}
}
