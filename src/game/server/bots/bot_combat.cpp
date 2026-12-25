//=============================================================================//
//
// Purpose: AutoPlayer Target Tracker, Polar Aim-Offset Controller, Hit-Gate,
//          Suppressive Fire, Weapon Brackets, and Apex Evasive Maneuvers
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
#include "tier1/cvar.h"

#include <cmath>
#include <cstring>

// AutoPlayer Aim & Polar Miss-Arc ConVars
ConVar autoplayer_aim_offset_distance("autoplayer_aim_offset_distance", "29.52757263", FCVAR_RELEASE,
	"Inner aim offset radius in units (~0.75m) driving natural miss arcs.");
ConVar autoplayer_aim_outer_dist_factor("autoplayer_aim_outer_dist_factor", "4.0", FCVAR_RELEASE,
	"Multiplies inner aim offset distance to form the outer miss arc radius.");
ConVar autoplayer_aim_approach_factor("autoplayer_aim_approach_factor", "0.2", FCVAR_RELEASE,
	"Rate at which aim error converges toward the inner aim arc (0..1).");
ConVar autoplayer_aim_backoff_factor("autoplayer_aim_backoff_factor", "0.4", FCVAR_RELEASE,
	"Rate at which aim error backs away from the inner aim arc relative to approach (0..1).");
ConVar autoplayer_aim_far_factor("autoplayer_aim_far_factor", "0.7", FCVAR_RELEASE,
	"Accuracy falloff factor when engaging targets near max weapon range (0..1).");
ConVar autoplayer_aim_lateral_offset("autoplayer_aim_lateral_offset", "20.0", FCVAR_RELEASE,
	"Lateral angular variation in degrees around the aim miss arc.");
ConVar autoplayer_aim_new_angle_time("autoplayer_aim_new_angle_time", "4.0", FCVAR_RELEASE,
	"Seconds before picking a fresh starting polar angle around the aim arc.");
ConVar autoplayer_aim_overhead_bounce_strength("autoplayer_aim_overhead_bounce_strength", "0.5", FCVAR_RELEASE,
	"Strength of exponential bounce pushing aim away from directly overhead (90 deg).");
ConVar autoplayer_aim_overhead_bounce_width("autoplayer_aim_overhead_bounce_width", "0.5", FCVAR_RELEASE,
	"Angular width (rad) of overhead bounce falloff.");
ConVar autoplayer_aimspeed("autoplayer_aimspeed", "-1.0", FCVAR_RELEASE,
	"Optional override for AutoPlayer aim speed (deg/s when > 0; -1 uses difficulty curve).");

// AutoPlayer Target Acquisition & Hit-Probability ConVars
ConVar autoplayer_bot_target_acquisition_time("autoplayer_bot_target_acquisition_time", "2.0", FCVAR_RELEASE,
	"Seconds to ramp from initial target acquisition accuracy to locked-on accuracy.");
ConVar autoplayer_bot_target_acquisition_accuracy("autoplayer_bot_target_acquisition_accuracy", "10.0", FCVAR_RELEASE,
	"Base hit chance (%) while initially acquiring a newly spotted target.");
ConVar autoplayer_bot_target_acquired_stationary_accuracy("autoplayer_bot_target_acquired_stationary_accuracy", "20.0", FCVAR_RELEASE,
	"Base hit chance (%) against a stationary target once acquired.");
ConVar autoplayer_bot_target_acquired_moving_accuracy("autoplayer_bot_target_acquired_moving_accuracy", "15.0", FCVAR_RELEASE,
	"Base hit chance (%) against a moving target once acquired.");
ConVar autoplayer_bot_target_acquired_reacquisition_accuracy("autoplayer_bot_target_acquired_reacquisition_accuracy", "10.0", FCVAR_RELEASE,
	"Base hit chance (%) briefly after a target sharply changes velocity.");

// AutoPlayer Combat Tactics, Suppressive Fire, and Pacing ConVars
ConVar autoplayer_suppressive_fire_mode("autoplayer_suppressive_fire_mode", "1", FCVAR_RELEASE,
	"Enable suppressive fire bursts on targets that recently broke line of sight.");
ConVar autoplayer_suppressive_fire_time_threshold("autoplayer_suppressive_fire_time_threshold", "3.0", FCVAR_RELEASE,
	"Seconds to suppress a target's last-seen angle before resuming chase.");
ConVar autoplayer_suppressive_fire_timeout("autoplayer_suppressive_fire_timeout", "8.0", FCVAR_RELEASE,
	"Max seconds to spend in suppressive fire during one engagement.");
ConVar autoplayer_target_chase_duration("autoplayer_target_chase_duration", "6.0", FCVAR_RELEASE,
	"Seconds to remember and pursue a recently occluded enemy target.");
ConVar autoplayer_min_strafe_press_time("autoplayer_min_strafe_press_time", "0.28", FCVAR_RELEASE,
	"Minimum strafe leg duration in seconds during combat.");
ConVar autoplayer_max_strafe_press_time("autoplayer_max_strafe_press_time", "0.95", FCVAR_RELEASE,
	"Maximum strafe leg duration in seconds during combat.");
ConVar autoplayer_use_cover_system("autoplayer_use_cover_system", "1", FCVAR_RELEASE,
	"Allow bots to seek nearby geometry cover when shields crack or while reloading under fire.");
ConVar autoplayer_ignore_downed_players("autoplayer_ignore_downed_players", "0", FCVAR_RELEASE,
	"When 1, bots ignore downed enemies instead of finishing them.");
ConVar autoplayer_no_bot_combat_length("autoplayer_no_bot_combat_length", "-1.0", FCVAR_RELEASE,
	"Seconds after landing before bots engage other bots (-1 = disabled).");
ConVar autoplayer_bot_on_bot_difficulty("autoplayer_bot_on_bot_difficulty", "0.55", FCVAR_RELEASE,
	"Difficulty multiplier applied during bot-vs-bot firefights.", true, 0.05f, true, 1.0f);

namespace SkyhookBots
{
	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;
		constexpr float kHalfPi = 1.57079632679489661923f;
		constexpr float kTwoPi = 6.28318530717958647692f;
		constexpr float kDegToRad = kPi / 180.0f;
		constexpr float kMaxAwarenessRange = 4600.0f; // ~117m

		// Authoritative server CGlobalEntityList lookup (48-byte CEntInfo)
		CWeaponX* LookupServerWeapon(const EHANDLE& handle)
		{
			if (!g_serverEntityList || !handle.IsValid())
				return nullptr;

			return reinterpret_cast<CWeaponX*>(g_serverEntityList->LookupEntity(handle));
		}

		const char* ReadWeaponName(const CWeaponX* pWeapon)
		{
			if (!pWeapon)
				return "";
			const char* wName = pWeapon->GetWeaponName();
			if (wName && wName[0])
				return wName;
			// Fallback: CBaseEntity::m_iClassname at offset 0x78
			const char* cls = *reinterpret_cast<const char* const*>(
				reinterpret_cast<const uint8_t*>(pWeapon) + 0x78);
			return (cls && cls[0]) ? cls : "";
		}

		bool IsMeleeOrHolsterName(const char* name)
		{
			if (!name || !name[0])
				return true;
			return (V_stristr(name, "melee") != nullptr) ||
				(V_stristr(name, "ability") != nullptr) ||
				(V_stristr(name, "consumable") != nullptr) ||
				(V_stristr(name, "holster") != nullptr);
		}

		// Build orthonormal Right & Up vectors perpendicular to LOS direction
		void BuildAimBasis(const Vector3D& dir, Vector3D& outRight, Vector3D& outUp)
		{
			Vector3D fwd = dir;
			const float len = fwd.Length();
			if (len > 0.001f)
				fwd /= len;
			else
				fwd = Vector3D(1.0f, 0.0f, 0.0f);

			const Vector3D worldUp(0.0f, 0.0f, 1.0f);
			outRight = Vector3D(
				fwd.y * worldUp.z - fwd.z * worldUp.y,
				fwd.z * worldUp.x - fwd.x * worldUp.z,
				fwd.x * worldUp.y - fwd.y * worldUp.x);
			const float rLen = outRight.Length();
			if (rLen > 0.001f)
				outRight /= rLen;
			else
				outRight = Vector3D(0.0f, 1.0f, 0.0f);

			outUp = Vector3D(
				outRight.y * fwd.z - outRight.z * fwd.y,
				outRight.z * fwd.x - outRight.x * fwd.z,
				outRight.x * fwd.y - outRight.y * fwd.x);
		}

		// Compute retail AutoPlayer hit probability & roll hit/miss gate
		bool EvaluateShouldHit(BotState_t& state, const CPlayer* pTarget, const BotDifficultyProfile_t& diff,
			float dist, float maxRange, float curTime)
		{
			BotAimState_t& aim = state.aim;

			// Detect sharp target velocity change -> trigger brief reacquisition window
			const Vector3D curVel = pTarget->GetAbsVelocity();
			const float velDelta = (curVel - aim.prevTargetVel).Length();
			aim.prevTargetVel = curVel;
			if (velDelta > 135.0f)
			{
				aim.reacquireUntilTime = curTime + 0.45f;
			}

			if (curTime < aim.nextHitRollTime)
				return aim.shouldHit;

			// Re-roll every ~0.18-0.28s so bursts hit/miss in organic streaks
			aim.nextHitRollTime = curTime + state.NextRandRange(0.18f, 0.28f);

			const float acqTime = (std::max)(0.1f, autoplayer_bot_target_acquisition_time.GetFloat());
			const float elapsed = Clamp(curTime - state.targetAcquiredTime, 0.0f, acqTime);
			const float acqAlpha = elapsed / acqTime;

			const float acqPct = autoplayer_bot_target_acquisition_accuracy.GetFloat();
			const float statPct = autoplayer_bot_target_acquired_stationary_accuracy.GetFloat();
			const float movePct = autoplayer_bot_target_acquired_moving_accuracy.GetFloat();
			const float reacqPct = autoplayer_bot_target_acquired_reacquisition_accuracy.GetFloat();

			const float speed = curVel.Length();
			const float moveBlend = Clamp(speed / 240.0f, 0.0f, 1.0f);
			float acquiredPct = statPct + (movePct - statPct) * moveBlend;
			if (curTime < aim.reacquireUntilTime)
				acquiredPct = (std::min)(acquiredPct, reacqPct);

			// Blend acquisition -> acquired accuracy
			float hitProb = (acqPct + (acquiredPct - acqPct) * acqAlpha) * 0.01f;

			// Scale by bot difficulty and bot-vs-bot multiplier
			float skillMult = diff.hitChanceScale;
			if (pTarget->IsBot())
				skillMult *= Clamp(autoplayer_bot_on_bot_difficulty.GetFloat() * 1.65f, 0.4f, 1.5f);

			hitProb *= skillMult;

			// Retail far-distance accuracy falloff
			const float farFactor = Clamp(autoplayer_aim_far_factor.GetFloat(), 0.0f, 0.95f);
			const float distNorm = Clamp(dist / (std::max)(400.0f, maxRange), 0.0f, 1.0f);
			const float distScale = 1.0f - farFactor * distNorm * (1.0f - diff.difficulty * 0.65f);
			hitProb *= Clamp(distScale, 0.20f, 1.0f);

			// Close-range point-blank reliability boost
			if (dist < 260.0f)
				hitProb = (std::max)(hitProb, 0.55f + 0.35f * diff.difficulty);

			hitProb = Clamp(hitProb, 0.06f, 0.92f);
			aim.shouldHit = (state.NextRand01() < hitProb);
			return aim.shouldHit;
		}

		// Retail AutoPlayer 2D Polar Aim-Offset walk with overhead bounce & approach/backoff
		Vector3D ComputePolarMissOffset(BotState_t& state, const Vector3D& aimDir,
			const BotDifficultyProfile_t& diff, float dist, float maxRange, float curTime)
		{
			BotAimState_t& aim = state.aim;

			const float innerRadius = (std::max)(4.0f, autoplayer_aim_offset_distance.GetFloat()) * (1.15f - 0.55f * diff.difficulty);
			const float farFactor = Clamp(autoplayer_aim_far_factor.GetFloat(), 0.0f, 1.0f);
			const float invDiff = 1.0f - diff.difficulty;
			const float distRatio = Clamp(dist / (std::max)(400.0f, maxRange), 0.0f, 1.0f);
			const float rangeBlend = Clamp(1.0f - distRatio * invDiff, 0.0f, 1.0f);
			const float farInterp = farFactor * invDiff + (1.0f - farFactor * invDiff) * rangeBlend;
			const float farScale = 1.0f + farFactor - (std::min)(1.0f, farInterp);

			const float outerFactor = (std::max)(1.0f, autoplayer_aim_outer_dist_factor.GetFloat() * farScale);
			const float outerRadius = innerRadius * outerFactor;
			const float latStepRad = autoplayer_aim_lateral_offset.GetFloat() * kDegToRad * farScale;

			if (!aim.polarInitialized || curTime >= aim.nextNewAngleTime)
			{
				aim.polarAngleRad = state.NextRandRange(-kPi, kPi);
				if (!aim.polarInitialized)
					aim.polarRadius = innerRadius + (outerRadius - innerRadius) * 0.5f;
				aim.polarInitialized = true;
				aim.nextNewAngleTime = curTime + (std::max)(0.5f, autoplayer_aim_new_angle_time.GetFloat());
			}

			if (curTime >= aim.nextOffsetStepTime)
			{
				aim.nextOffsetStepTime = curTime + 0.08f;

				// Lateral random walk around arc
				float angle = aim.polarAngleRad + state.NextRandRange(-latStepRad, latStepRad);

				// Retail overhead bounce: push aim away from +90 deg directly above head
				const float deltaFromOverhead = angle - kHalfPi;
				const float bounceWidth = (std::max)(0.05f, autoplayer_aim_overhead_bounce_width.GetFloat());
				const float bounceStr = autoplayer_aim_overhead_bounce_strength.GetFloat();
				const float bounceMag = expf(-fabsf(deltaFromOverhead) / bounceWidth) * bounceStr * latStepRad;
				if (deltaFromOverhead >= 0.0f)
					angle += state.NextRandRange(0.0f, bounceMag);
				else
					angle -= state.NextRandRange(0.0f, bounceMag);

				while (angle > kPi) angle -= kTwoPi;
				while (angle < -kPi) angle += kTwoPi;
				aim.polarAngleRad = angle;

				// Retail approach/backoff radial walk between innerRadius and outerRadius
				const float span = (std::max)(1.0f, outerRadius - innerRadius);
				const float normR = Clamp((aim.polarRadius - innerRadius) / span, 0.0f, 1.0f);
				const float approachStep = span * Clamp(autoplayer_aim_approach_factor.GetFloat(), 0.02f, 1.0f);
				const float backoffStep = approachStep * Clamp(autoplayer_aim_backoff_factor.GetFloat(), 0.02f, 1.0f);

				// Bias inward as we approach outer edge, allow slight backoff near inner edge
				const float inwardWeight = 0.5f + 0.5f * normR;
				const float minDelta = -approachStep * inwardWeight;
				const float maxDelta = backoffStep * (1.0f - inwardWeight);
				aim.polarRadius = Clamp(aim.polarRadius + state.NextRandRange(minDelta, maxDelta), innerRadius, outerRadius);
			}

			Vector3D right{}, up{};
			BuildAimBasis(aimDir, right, up);
			return right * (cosf(aim.polarAngleRad) * aim.polarRadius) +
				up * (sinf(aim.polarAngleRad) * aim.polarRadius);
		}
	}

	WeaponCombatRange_t CBotCombat::ClassifyWeapon(const char* weaponName)
	{
		WeaponCombatRange_t r{};
		r.minDist = 180.0f;
		r.optimalDist = 760.0f;
		r.maxDist = 2800.0f;
		r.projectileSpeed = 26000.0f;
		r.semiAuto = false;
		r.prefersADS = true;
		r.overheatNoClip = false;

		if (!weaponName || !weaponName[0])
			return r;

		if (V_stristr(weaponName, "lstar"))
		{
			r.minDist = 140.0f;
			r.optimalDist = 580.0f;
			r.maxDist = 2100.0f;
			r.projectileSpeed = 19500.0f;
			r.overheatNoClip = true;
			return r;
		}

		// Shotguns
		if (V_stristr(weaponName, "shotgun") || V_stristr(weaponName, "mastiff") ||
			V_stristr(weaponName, "peacekeeper") || V_stristr(weaponName, "eva") ||
			V_stristr(weaponName, "mozambique"))
		{
			r.minDist = 90.0f;
			r.optimalDist = 260.0f;
			r.maxDist = 900.0f;
			r.projectileSpeed = 18000.0f;
			r.semiAuto = (V_stristr(weaponName, "eva") == nullptr);
			r.prefersADS = (V_stristr(weaponName, "mastiff") != nullptr || V_stristr(weaponName, "peacekeeper") != nullptr);
			return r;
		}

		// Snipers / Marksman
		if (V_stristr(weaponName, "kraber") || V_stristr(weaponName, "sniper") ||
			V_stristr(weaponName, "longbow") || V_stristr(weaponName, "dmr") ||
			V_stristr(weaponName, "doubletake") || V_stristr(weaponName, "charge_rifle") ||
			V_stristr(weaponName, "sentinel"))
		{
			r.minDist = 520.0f;
			r.optimalDist = 1650.0f;
			r.maxDist = 4400.0f;
			r.projectileSpeed = 30500.0f;
			r.semiAuto = (V_stristr(weaponName, "charge_rifle") == nullptr);
			r.prefersADS = true;
			return r;
		}

		// G7 Scout / Wingman / P2020 / Hemlok
		if (V_stristr(weaponName, "g2") || V_stristr(weaponName, "wingman") ||
			V_stristr(weaponName, "p2011") || V_stristr(weaponName, "semipistol") ||
			V_stristr(weaponName, "hemlok"))
		{
			r.minDist = 220.0f;
			r.optimalDist = V_stristr(weaponName, "g2") ? 1150.0f : 620.0f;
			r.maxDist = V_stristr(weaponName, "g2") ? 3200.0f : 2200.0f;
			r.projectileSpeed = 24000.0f;
			r.semiAuto = true;
			r.prefersADS = true;
			return r;
		}

		// SMGs & Auto Pistols
		if (V_stristr(weaponName, "r97") || V_stristr(weaponName, "alternator") ||
			V_stristr(weaponName, "pdw") || V_stristr(weaponName, "volt") ||
			V_stristr(weaponName, "re45") || V_stristr(weaponName, "autopistol"))
		{
			r.minDist = 130.0f;
			r.optimalDist = 440.0f;
			r.maxDist = 1950.0f;
			r.projectileSpeed = 21500.0f;
			r.semiAuto = false;
			r.prefersADS = false;
			return r;
		}

		// LMGs (Spitfire, Devotion, Rampage)
		if (V_stristr(weaponName, "lmg") || V_stristr(weaponName, "esaw") ||
			V_stristr(weaponName, "spitfire") || V_stristr(weaponName, "devotion"))
		{
			r.minDist = 240.0f;
			r.optimalDist = 880.0f;
			r.maxDist = 3000.0f;
			r.projectileSpeed = 27500.0f;
			r.semiAuto = false;
			r.prefersADS = true;
			return r;
		}

		// Assault Rifles (R-301, Flatline, Havoc, etc.)
		return r;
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
		if (!pPlayer)
			return nullptr;

		return LookupServerWeapon(pPlayer->GetWeaponInventory().activeWeapons[0]);
	}

	CWeaponX* CBotCombat::GetPrimaryWeapon(const CPlayer* pPlayer, int slotIndex)
	{
		if (!pPlayer || slotIndex < 0 || slotIndex >= MAX_INVENTORY_WEAPONS)
			return nullptr;

		return LookupServerWeapon(pPlayer->GetWeaponInventory().weapons[slotIndex]);
	}

	const char* CBotCombat::GetWeaponNameSafe(const CPlayer* /*pPlayer*/, const CWeaponX* pWeapon)
	{
		return ReadWeaponName(pWeapon);
	}

	bool CBotCombat::IsFirearmWeapon(const CWeaponX* pWeapon, const CPlayer* pOwner)
	{
		if (!pWeapon)
			return false;
		const char* name = GetWeaponNameSafe(pOwner, pWeapon);
		return !IsMeleeOrHolsterName(name);
	}

	bool CBotCombat::HasAnyLoadedWeapon(const CPlayer* pPlayer, bool infiniteAmmo)
	{
		for (int s = 0; s < 2; ++s)
		{
			CWeaponX* pWep = GetPrimaryWeapon(pPlayer, s);
			if (IsFirearmWeapon(pWep, pPlayer))
			{
				const WeaponCombatRange_t wc = ClassifyWeapon(GetWeaponNameSafe(pPlayer, pWep));
				if (infiniteAmmo || pWep->GetAmmoInClip() > 0 || pWep->GetAmmoInStockpile() > 0 ||
					pWep->IsInReload() || wc.overheatNoClip)
					return true;
			}
		}
		CWeaponX* pAct = GetActiveWeapon(pPlayer);
		if (IsFirearmWeapon(pAct, pPlayer))
		{
			const WeaponCombatRange_t wc = ClassifyWeapon(GetWeaponNameSafe(pPlayer, pAct));
			if (infiniteAmmo || pAct->GetAmmoInClip() > 0 || pAct->GetAmmoInStockpile() > 0 ||
				pAct->IsInReload() || wc.overheatNoClip)
				return true;
		}
		return false;
	}

	void CBotCombat::RecordDamageFrom(BotState_t& state, const CPlayer* pAttacker, float damage, float curTime)
	{
		if (!pAttacker)
			return;

		const int attackerEdict = pAttacker->GetEdict();
		if (attackerEdict <= 0)
			return;

		state.lastAttackerEdict = attackerEdict;
		state.lastDamagedTime = curTime;
		state.recentDamageAccum += damage;

		// Upsert into tracked targets table
		int emptySlot = -1;
		int oldestSlot = 0;
		float oldestSeen = 1e9f;

		for (int i = 0; i < kMaxTrackedTargets; ++i)
		{
			BotTrackedTarget_t& slot = state.trackedTargets[i];
			if (slot.edict == attackerEdict)
			{
				slot.damageReceived += damage;
				slot.lastDamageTime = curTime;
				slot.lastSeenPos = pAttacker->GetAbsOrigin();
				slot.lastSeenVel = pAttacker->GetAbsVelocity();
				slot.lastSeenTime = curTime;
				return;
			}
			if (slot.edict <= 0 && emptySlot < 0)
				emptySlot = i;
			if (slot.lastSeenTime < oldestSeen)
			{
				oldestSeen = slot.lastSeenTime;
				oldestSlot = i;
			}
		}

		const int useSlot = (emptySlot >= 0) ? emptySlot : oldestSlot;
		BotTrackedTarget_t& dst = state.trackedTargets[useSlot];
		dst = BotTrackedTarget_t{};
		dst.edict = attackerEdict;
		dst.firstSpottedTime = curTime;
		dst.lastSeenTime = curTime;
		dst.lastSeenPos = pAttacker->GetAbsOrigin();
		dst.lastSeenVel = pAttacker->GetAbsVelocity();
		dst.damageReceived = damage;
		dst.lastDamageTime = curTime;
		dst.hasLOS = false;
	}

	bool CBotCombat::FindNearbyCoverPoint(const CPlayer* pBot, const Vector3D& threatPos, Vector3D& outCoverPos)
	{
		if (!pBot || !g_pEngineTraceServer)
			return false;

		const Vector3D origin = pBot->GetAbsOrigin();
		const Vector3D threatEye = threatPos + Vector3D(0.0f, 0.0f, 56.0f);
		Vector3D away = origin - threatPos;
		away.z = 0.0f;
		const float len = away.Length();
		if (len < 1.0f)
			away = Vector3D(1.0f, 0.0f, 0.0f);
		else
			away /= len;

		const Vector3D right(-away.y, away.x, 0.0f);

		// Probe 6 candidate lateral / retreat cover offsets
		static const float kLateralWeights[6] = { 1.0f, -1.0f, 0.7f, -0.7f, 0.25f, -0.25f };
		static const float kAwayWeights[6]    = { 0.35f, 0.35f, 0.85f, 0.85f, 1.0f, 1.0f };
		static const float kProbeDists[6]     = { 240.0f, 240.0f, 320.0f, 320.0f, 360.0f, 360.0f };

		for (int i = 0; i < 6; ++i)
		{
			Vector3D dir = right * kLateralWeights[i] + away * kAwayWeights[i];
			const float dLen = dir.Length();
			if (dLen > 0.001f)
				dir /= dLen;

			const Vector3D cand = origin + dir * kProbeDists[i];
			const Vector3D moveStart = origin + Vector3D(0.0f, 0.0f, 36.0f);
			const Vector3D moveEnd = cand + Vector3D(0.0f, 0.0f, 36.0f);

			// Candidate must be reachable without walking straight into a wall
			Ray_t moveRay(moveStart, moveEnd);
			trace_t moveTr{};
			g_pEngineTraceServer->TraceRay(moveRay, TRACE_MASK_PLAYERSOLID_BRUSHONLY, &moveTr);
			const Vector3D actualCand = (moveTr.fraction < 0.9f)
				? (origin + dir * (kProbeDists[i] * moveTr.fraction * 0.8f))
				: cand;

			if ((actualCand - origin).Length() < 90.0f)
				continue;

			// Candidate breaks LOS from threat at crouched eye height (~38u)
			if (!HasLineOfSight(threatEye, actualCand + Vector3D(0.0f, 0.0f, 38.0f)))
			{
				outCoverPos = actualCand;
				return true;
			}
		}

		return false;
	}

	CPlayer* CBotCombat::UpdateTargetSelection(CPlayer* pBot, BotState_t& state, bool canScanThisTick, float curTime, bool arenaMode)
	{
		if (!pBot || !g_pServer || !g_ServerGlobalVariables)
			return nullptr;

		const int botEdict = pBot->GetEdict();
		const int botTeam = pBot->GetTeamNum();
		const Vector3D botEye = GetEyePosition(pBot);
		const float chaseDuration = (std::max)(1.5f, autoplayer_target_chase_duration.GetFloat());
		const bool ignoreDowned = autoplayer_ignore_downed_players.GetBool();
		const float noBotCombatLen = autoplayer_no_bot_combat_length.GetFloat();
		const bool suppressBotVsBot = (!arenaMode && noBotCombatLen > 0.0f && state.landedTime >= 0.0f &&
			(curTime - state.landedTime) < noBotCombatLen);

		// Expire stale entries in target tracker
		for (int i = 0; i < kMaxTrackedTargets; ++i)
		{
			BotTrackedTarget_t& slot = state.trackedTargets[i];
			if (slot.edict <= 0)
				continue;

			CPlayer* pCand = UTIL_PlayerByIndex(slot.edict);
			if (!pCand || pCand == pBot || !pCand->IsConnected() || !pCand->IsAlive() ||
				pCand->GetTeamNum() == botTeam || (curTime - slot.lastSeenTime) > chaseDuration)
			{
				slot.edict = -1;
			}
			else if ((curTime - slot.lastDamageTime) > 5.0f)
			{
				slot.damageReceived *= 0.85f;
			}
		}

		// Validate current target first
		CPlayer* pCurrentTarget = nullptr;
		if (state.targetEdict > 0 && state.targetEdict <= g_ServerGlobalVariables->maxClients)
		{
			CPlayer* pCand = UTIL_PlayerByIndex(state.targetEdict);
			if (pCand && pCand != pBot && pCand->IsConnected() && pCand->IsAlive() && pCand->GetTeamNum() != botTeam)
			{
				if (!(ignoreDowned && pCand->IsDowned()))
				{
					const float dist = (pCand->GetAbsOrigin() - pBot->GetAbsOrigin()).Length();
					if (dist <= kMaxAwarenessRange * 1.15f)
						pCurrentTarget = pCand;
				}
			}
		}

		if (!pCurrentTarget)
		{
			state.targetEdict = -1;
			state.hasTargetLOS = false;
			state.suppressStartTime = -1.0f;
		}

		// Throttled full enemy scan (respects server tick budget)
		if (canScanThisTick && curTime >= state.nextTargetScanTime)
		{
			state.nextTargetScanTime = curTime + 0.14f + state.rngSeed * 0.06f;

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
				if (ignoreDowned && pOther->IsDowned())
					continue;
				if (suppressBotVsBot && pOther->IsBot())
					continue;

				const Vector3D otherPos = pOther->GetAbsOrigin();
				const float dist = (otherPos - pBot->GetAbsOrigin()).Length();
				if (dist > kMaxAwarenessRange)
					continue;

				const Vector3D aimPt = GetAimPoint(pOther, 0.25f);
				const QAngle toAngles = VectorToAngles(aimPt - botEye);
				const float fovDelta = AngleDiffDeg(state.viewAngles, toAngles);

				// Check target tracker history for this enemy
				BotTrackedTarget_t* pTracked = nullptr;
				for (int t = 0; t < kMaxTrackedTargets; ++t)
				{
					if (state.trackedTargets[t].edict == i)
					{
						pTracked = &state.trackedTargets[t];
						break;
					}
				}

				const bool isRecentAttacker = (state.lastAttackerEdict == i && (curTime - state.lastDamagedTime) < 5.0f) ||
					(pTracked && pTracked->damageReceived > 5.0f && (curTime - pTracked->lastDamageTime) < 5.0f);
				const bool isCurrent = (state.targetEdict == i);

				// Rear awareness radius: wider in Arena/TDM or when damaged
				const float rearAwareDist = arenaMode ? 1300.0f : 720.0f;
				if (!isRecentAttacker && !isCurrent && dist > rearAwareDist && fovDelta > 110.0f)
					continue;

				const bool los = HasLineOfSight(botEye, aimPt);
				const bool closeAudioSense = arenaMode ? (dist < 950.0f) : (dist < 520.0f);
				if (!los && !isRecentAttacker && !isCurrent && !closeAudioSense && !pTracked)
					continue;

				// Update target tracker entry on visual contact
				if (los)
				{
					if (!pTracked)
					{
						int dstIdx = 0;
						float oldest = 1e9f;
						for (int t = 0; t < kMaxTrackedTargets; ++t)
						{
							if (state.trackedTargets[t].edict <= 0)
							{
								dstIdx = t;
								break;
							}
							if (state.trackedTargets[t].lastSeenTime < oldest)
							{
								oldest = state.trackedTargets[t].lastSeenTime;
								dstIdx = t;
							}
						}
						pTracked = &state.trackedTargets[dstIdx];
						*pTracked = BotTrackedTarget_t{};
						pTracked->edict = i;
						pTracked->firstSpottedTime = curTime;
					}
					pTracked->lastSeenPos = otherPos;
					pTracked->lastSeenVel = pOther->GetAbsVelocity();
					pTracked->lastSeenTime = curTime;
					pTracked->hasLOS = true;
				}
				else if (pTracked && pTracked->hasLOS)
				{
					pTracked->hasLOS = false;
					pTracked->lastLostLosTime = curTime;
				}

				// Retail-inspired multi-factor threat scoring
				float score = 5200.0f - dist;
				if (los) score += 2600.0f;
				if (isRecentAttacker)
				{
					score += 1700.0f;
					if (pTracked)
						score += (std::min)(1200.0f, pTracked->damageReceived * 10.0f);
				}
				if (isCurrent) score += 550.0f;
				if (pOther->IsDowned()) score -= 1900.0f;
				if (dist < 420.0f && los) score += 850.0f; // Immediate CQB threat
				score -= fovDelta * 5.5f;

				// Bonus for wounded targets (finish low-HP opponents)
				const int otherHP = pOther->GetHealth() + pOther->GetShieldHealth();
				if (otherHP > 0 && otherHP < 80)
					score += (80 - otherHP) * 8.0f;

				if (score > bestScore)
				{
					bestScore = score;
					pBest = pOther;
					bestLOS = los;
				}
			}

			if (pBest)
			{
				const bool targetChanged = (state.targetEdict != pBest->GetEdict());
				if (targetChanged)
				{
					state.targetEdict = pBest->GetEdict();
					state.targetAcquiredTime = curTime;
					state.aim.polarInitialized = false;
					state.aim.prevTargetVel = pBest->GetAbsVelocity();
					state.suppressStartTime = -1.0f;
				}

				if (state.hasTargetLOS && !bestLOS)
				{
					state.targetLostLosTime = curTime;
				}

				state.hasTargetLOS = bestLOS;
				if (bestLOS)
				{
					state.lastKnownTargetPos = pBest->GetAbsOrigin();
					state.lastKnownTargetVel = pBest->GetAbsVelocity();
					state.targetLastSeenTime = curTime;
					state.suppressStartTime = -1.0f;
				}
				pCurrentTarget = pBest;
			}
			else if (pCurrentTarget)
			{
				const bool los = HasLineOfSight(botEye, GetAimPoint(pCurrentTarget, 0.25f));
				if (state.hasTargetLOS && !los)
					state.targetLostLosTime = curTime;

				state.hasTargetLOS = los;
				if (los)
				{
					state.lastKnownTargetPos = pCurrentTarget->GetAbsOrigin();
					state.lastKnownTargetVel = pCurrentTarget->GetAbsVelocity();
					state.targetLastSeenTime = curTime;
					state.suppressStartTime = -1.0f;
				}
				else if ((curTime - state.targetLastSeenTime) > chaseDuration)
				{
					state.targetEdict = -1;
					state.suppressStartTime = -1.0f;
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

	bool CBotCombat::UpdateSuppressiveFire(CPlayer* pBot, CPlayer* pTarget, BotState_t& state,
		const BotDifficultyProfile_t& diff, float curTime, float dt,
		QAngle& outDesiredAngles, float& outForward, float& outSide, int& outButtons,
		bool infiniteAmmo)
	{
		if (!autoplayer_suppressive_fire_mode.GetBool() || !pBot || !pTarget)
			return false;

		if (state.hasTargetLOS || state.targetLostLosTime <= 0.0f)
			return false;

		const float sinceLost = curTime - state.targetLostLosTime;
		const float threshold = (std::max)(0.5f, autoplayer_suppressive_fire_time_threshold.GetFloat());
		const float timeout = (std::max)(threshold, autoplayer_suppressive_fire_timeout.GetFloat());

		if (sinceLost > threshold)
			return false;

		if (state.suppressStartTime < 0.0f)
			state.suppressStartTime = curTime;

		if ((curTime - state.suppressStartTime) > timeout)
			return false;

		CWeaponX* pActive = GetActiveWeapon(pBot);
		if (!IsFirearmWeapon(pActive, pBot) || pActive->IsInReload())
			return false;

		const char* activeName = GetWeaponNameSafe(pBot, pActive);
		const WeaponCombatRange_t wc = ClassifyWeapon(activeName);
		const int clip = pActive->GetAmmoInClip();
		if (!wc.overheatNoClip && clip <= 4)
			return false;

		const Vector3D botEye = GetEyePosition(pBot);
		// Aim at the last-known corner where the enemy ducked out of sight
		const Vector3D suppressPt = state.lastKnownTargetPos + Vector3D(0.0f, 0.0f, 44.0f) +
			state.lastKnownTargetVel * 0.15f;
		const float dist = (suppressPt - botEye).Length();
		if (dist > wc.maxDist * 0.9f || dist < 160.0f)
			return false;

		const QAngle exactAngles = VectorToAngles(suppressPt - botEye);
		const Vector3D missOffset = ComputePolarMissOffset(state, suppressPt - botEye, diff, dist, wc.maxDist, curTime);
		outDesiredAngles = VectorToAngles((suppressPt + missOffset * 0.65f) - botEye);

		// Gentle strafe while holding suppressive angle
		if (curTime >= state.nextStrafeFlipTime)
		{
			state.strafeDir = -state.strafeDir;
			state.nextStrafeFlipTime = curTime + state.NextRandRange(0.45f, 0.9f);
		}
		outForward = 0.0f;
		outSide = state.strafeDir * 0.7f;
		outButtons |= (state.strafeDir > 0.0f) ? BOT_IN_MOVERIGHT : BOT_IN_MOVELEFT;
		if (dist > 450.0f)
			outButtons |= BOT_IN_ZOOM;

		// Short controlled suppressive bursts
		state.firePulsePhase += dt;
		const float cycle = 0.75f;
		if (state.firePulsePhase >= cycle)
			state.firePulsePhase -= cycle;

		const float aimErr = AngleDiffDeg(state.viewAngles, exactAngles);
		if (aimErr <= diff.fireToleranceDeg * 1.4f && state.firePulsePhase <= 0.30f)
		{
			if (!wc.semiAuto || ((state.commandNumber & 3) == 0))
				outButtons |= BOT_IN_ATTACK;
		}

		return true;
	}

	void CBotCombat::UpdateCombatInputs(CPlayer* pBot, CPlayer* pTarget, BotState_t& state,
		const BotDifficultyProfile_t& diff, float curTime, float dt,
		QAngle& outDesiredAngles, float& outForward, float& outSide, int& outButtons,
		WeaponInventorySlot_t& outWeaponSlot, bool infiniteAmmo)
	{
		outForward = 0.0f;
		outSide = 0.0f;
		outWeaponSlot = WEAPON_INVENTORY_SLOT_INVALID;

		if (!pBot || !pTarget)
			return;

		CWeaponX* pActive = GetActiveWeapon(pBot);
		const char* activeName = GetWeaponNameSafe(pBot, pActive);
		const bool activeIsFirearm = IsFirearmWeapon(pActive, pBot);
		const WeaponCombatRange_t wc = ClassifyWeapon(activeName);

		const Vector3D botEye = GetEyePosition(pBot);
		Vector3D aimPoint = GetAimPoint(pTarget, diff.headAimBias);
		const Vector3D targetVel = pTarget->GetAbsVelocity();
		const float dist = (aimPoint - botEye).Length();

		// Projectile travel-time lead scaled by difficulty & weapon velocity
		const float travelTime = (dist / (std::max)(8000.0f, wc.projectileSpeed)) * diff.leadAccuracy;
		aimPoint += targetVel * travelTime;

		// Retail Hit/Miss Gate + 2D Polar Aim-Offset Controller
		const Vector3D aimDir = aimPoint - botEye;
		const bool shouldHit = EvaluateShouldHit(state, pTarget, diff, dist, wc.maxDist, curTime);
		Vector3D finalAimTarget = aimPoint;
		if (!shouldHit)
		{
			finalAimTarget += ComputePolarMissOffset(state, aimDir, diff, dist, wc.maxDist, curTime);
		}
		else
		{
			// Tight inner micro-sway even on hit ticks so tracking feels human
			const Vector3D micro = ComputePolarMissOffset(state, aimDir, diff, dist, wc.maxDist, curTime);
			finalAimTarget += micro * 0.14f;
		}

		const QAngle exactAngles = VectorToAngles(aimDir);
		outDesiredAngles = VectorToAngles(finalAimTarget - botEye);

		// Weapon management: draw firearm if holstered, swap to loaded secondary when empty, reload when dry
		const bool activeHasClip = activeIsFirearm && (pActive->GetAmmoInClip() > 0 ||
			(wc.overheatNoClip && (infiniteAmmo || pActive->GetAmmoInStockpile() > 0)));
		const bool activeEmpty = !activeIsFirearm || (!activeHasClip && !pActive->IsInReload());

		if (!activeIsFirearm && curTime >= state.weaponSwapCooldownUntil)
		{
			for (int s = 0; s < 2; ++s)
			{
				CWeaponX* pPrim = GetPrimaryWeapon(pBot, s);
				const WeaponCombatRange_t pwc = ClassifyWeapon(GetWeaponNameSafe(pBot, pPrim));
				if (IsFirearmWeapon(pPrim, pBot) &&
					(infiniteAmmo || pPrim->GetAmmoInClip() > 0 || pPrim->GetAmmoInStockpile() > 0 || pwc.overheatNoClip))
				{
					outWeaponSlot = static_cast<WeaponInventorySlot_t>(s);
					state.weaponSwapCooldownUntil = curTime + 0.65f;
					break;
				}
			}
		}
		else if (activeEmpty && pActive && !pActive->IsInReload())
		{
			// Swap to loaded backup firearm mid-duel if available
			bool swapped = false;
			if (curTime >= state.weaponSwapCooldownUntil)
			{
				for (int s = 0; s < 2; ++s)
				{
					CWeaponX* pPrim = GetPrimaryWeapon(pBot, s);
					const WeaponCombatRange_t pwc = ClassifyWeapon(GetWeaponNameSafe(pBot, pPrim));
					if (pPrim && pPrim != pActive && IsFirearmWeapon(pPrim, pBot) &&
						(pPrim->GetAmmoInClip() > 0 || (pwc.overheatNoClip && infiniteAmmo)))
					{
						outWeaponSlot = static_cast<WeaponInventorySlot_t>(s);
						state.weaponSwapCooldownUntil = curTime + 1.0f;
						swapped = true;
						break;
					}
				}
			}

			// Always attempt reload when empty (works with survival_infinite_ammo=1 and backpack ammo pools)
			if (!swapped && !wc.overheatNoClip && curTime >= state.reloadCooldownUntil)
			{
				outButtons |= BOT_IN_RELOAD;
				state.reloadCooldownUntil = curTime + (infiniteAmmo || pActive->GetAmmoInStockpile() > 0 ? 0.9f : 1.5f);
			}
		}

		// Close-quarters melee fallback if completely out of guns/ammo
		if (!HasAnyLoadedWeapon(pBot, infiniteAmmo) && dist < 135.0f)
		{
			outButtons |= BOT_IN_MELEE;
			outForward = 1.0f;
			outButtons |= BOT_IN_FORWARD;
			return;
		}

		// Shield-crack / rapid-damage detection for Apex evasive maneuvers & cover-seeking
		const int curShield = pBot->GetShieldHealth();
		const bool shieldJustCracked = (state.prevShieldHealth > 0 && curShield <= 0);
		state.prevShieldHealth = curShield;

		const bool underHeavyFire = shieldJustCracked ||
			((curTime - state.lastDamagedTime) < 1.2f && state.recentDamageAccum >= 35.0f);
		if ((curTime - state.lastDamagedTime) > 1.8f)
			state.recentDamageAccum = 0.0f;

		const bool reloading = pActive && pActive->IsInReload();

		// Trigger cover-seeking when cracked or reloading under fire
		if (autoplayer_use_cover_system.GetBool() && (reloading || (curShield <= 0 && pBot->GetHealth() < 75)) &&
			underHeavyFire && curTime >= state.nextCoverSearchTime)
		{
			state.nextCoverSearchTime = curTime + 1.4f;
			Vector3D coverPt{};
			if (FindNearbyCoverPoint(pBot, pTarget->GetAbsOrigin(), coverPt))
			{
				state.seekingCover = true;
				state.coverPos = coverPt;
				state.coverUntilTime = curTime + (reloading ? 1.8f : 2.5f);
			}
		}

		// Retail Apex Evasive Maneuvers: strafe cadence, range spacing, crouch-weave, jump-strafe
		const float minStrafe = (std::max)(0.12f, autoplayer_min_strafe_press_time.GetFloat());
		const float maxStrafe = (std::max)(minStrafe + 0.05f, autoplayer_max_strafe_press_time.GetFloat());

		if (curTime >= state.nextStrafeFlipTime || shieldJustCracked)
		{
			state.strafeDir = -state.strafeDir;
			const float agileSpan = minStrafe + (maxStrafe - minStrafe) * (1.0f - 0.55f * diff.strafeAgility);
			state.nextStrafeFlipTime = curTime + state.NextRandRange(minStrafe, agileSpan);
		}

		// Range spacing based on active weapon bracket
		if (reloading || (curShield <= 0 && pBot->GetHealth() < 55))
		{
			// Backpedal evasively while reloading or cracked
			outForward = -0.90f;
			outButtons |= BOT_IN_BACK;
		}
		else if (dist > wc.optimalDist * 1.25f)
		{
			outForward = 0.90f;
			outButtons |= BOT_IN_FORWARD;
		}
		else if (dist < wc.minDist)
		{
			outForward = -0.85f;
			outButtons |= BOT_IN_BACK;
		}

		outSide = state.strafeDir;
		outButtons |= (state.strafeDir > 0.0f) ? BOT_IN_MOVERIGHT : BOT_IN_MOVELEFT;

		// Crouch-weaving and jump-strafe evasion during close/mid duels
		if (dist < 1200.0f && curTime >= state.nextCrouchCheckTime)
		{
			state.nextCrouchCheckTime = curTime + 0.45f;
			const float crouchBonus = underHeavyFire ? 0.22f : 0.0f;
			if (state.NextRand01() < (diff.crouchDodgeChance + crouchBonus))
				state.crouchUntilTime = curTime + state.NextRandRange(0.20f, 0.34f);
		}
		if (curTime < state.crouchUntilTime)
			outButtons |= BOT_IN_DUCK;

		if (dist < 750.0f && underHeavyFire && curTime >= state.nextEvasiveCheckTime &&
			(pBot->GetFlags() & BOT_FL_ONGROUND))
		{
			state.nextEvasiveCheckTime = curTime + 1.35f;
			if (state.NextRand01() < diff.jumpStrafeChance)
				state.evasiveJumpUntil = curTime + 0.16f;
		}
		if (curTime < state.evasiveJumpUntil)
			outButtons |= BOT_IN_JUMP;

		// ADS discipline based on weapon class & engagement distance
		const float adsThreshold = wc.prefersADS ? 320.0f : 560.0f;
		if (state.hasTargetLOS && !reloading && dist > adsThreshold && curTime >= state.evasiveJumpUntil)
		{
			outButtons |= BOT_IN_ZOOM;
		}

		// Trigger discipline: wait for reaction time, LOS, loaded clip, and aim alignment
		if (state.hasTargetLOS && activeIsFirearm && !reloading && activeHasClip)
		{
			const bool reactionElapsed = (curTime - state.targetAcquiredTime) >= diff.reactionTimeSec;
			const float aimErr = AngleDiffDeg(state.viewAngles, exactAngles);
			const float allowedErr = shouldHit ? diff.fireToleranceDeg : (diff.fireToleranceDeg * 1.85f);

			if (reactionElapsed && aimErr <= allowedErr)
			{
				// Burst control at longer ranges so recoil resets cleanly
				bool burstAllow = true;
				if (dist > wc.optimalDist * 1.45f)
				{
					state.firePulsePhase += dt;
					const float cycle = diff.burstOnDuration + diff.burstOffDuration;
					if (state.firePulsePhase >= cycle)
						state.firePulsePhase -= cycle;
					burstAllow = (state.firePulsePhase <= diff.burstOnDuration);
				}

				if (burstAllow)
				{
					if (!wc.semiAuto || ((state.commandNumber & 1) == 0))
						outButtons |= BOT_IN_ATTACK;
				}
			}
		}
	}
}
