//=============================================================================//
//
// Purpose: AutoPlayer Target Tracker, Polar Aim-Offset Controller, Hit-Gate,
//          3D Cover & Peeking System, Ballistic Lead, Suppressive Fire,
//          Weapon Brackets, and Apex Evasive Maneuvers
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
#include <algorithm>

// AutoPlayer Aim & Polar Miss-Arc ConVars
ConVar autoplayer_aim_offset_distance("autoplayer_aim_offset_distance", "19.5", FCVAR_RELEASE,
	"Inner aim offset radius in units (~0.50m) driving natural miss arcs.");
ConVar autoplayer_aim_outer_dist_factor("autoplayer_aim_outer_dist_factor", "2.6", FCVAR_RELEASE,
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
ConVar autoplayer_bot_target_acquisition_time("autoplayer_bot_target_acquisition_time", "1.8", FCVAR_RELEASE,
	"Seconds to ramp from initial target acquisition accuracy to locked-on accuracy.");
ConVar autoplayer_bot_target_acquisition_accuracy("autoplayer_bot_target_acquisition_accuracy", "12.0", FCVAR_RELEASE,
	"Base hit chance (%) while initially acquiring a newly spotted target.");
ConVar autoplayer_bot_target_acquired_stationary_accuracy("autoplayer_bot_target_acquired_stationary_accuracy", "24.0", FCVAR_RELEASE,
	"Base hit chance (%) against a stationary target once acquired.");
ConVar autoplayer_bot_target_acquired_moving_accuracy("autoplayer_bot_target_acquired_moving_accuracy", "17.0", FCVAR_RELEASE,
	"Base hit chance (%) against a moving target once acquired.");
ConVar autoplayer_bot_target_acquired_reacquisition_accuracy("autoplayer_bot_target_acquired_reacquisition_accuracy", "11.0", FCVAR_RELEASE,
	"Base hit chance (%) briefly after a target sharply changes velocity.");

// AutoPlayer Combat Tactics, Cover/Peeking & Suppressive Fire ConVars (retail r5-270)
ConVar autoplayer_suppressive_fire_mode("autoplayer_suppressive_fire_mode", "1", FCVAR_RELEASE,
	"Enable suppressive fire bursts on targets that recently broke line of sight.");
ConVar autoplayer_suppressive_fire_time_threshold("autoplayer_suppressive_fire_time_threshold", "2.6", FCVAR_RELEASE,
	"Seconds to suppress a target's last-seen angle before resuming chase.");
ConVar autoplayer_suppressive_fire_timeout("autoplayer_suppressive_fire_timeout", "6.5", FCVAR_RELEASE,
	"Max seconds to spend in suppressive fire during one engagement.");
ConVar autoplayer_target_chase_duration("autoplayer_target_chase_duration", "7.0", FCVAR_RELEASE,
	"Seconds to remember and pursue a recently occluded enemy target.");
ConVar autoplayer_min_strafe_press_time("autoplayer_min_strafe_press_time", "0.26", FCVAR_RELEASE,
	"Minimum strafe leg duration in seconds during combat.");
ConVar autoplayer_max_strafe_press_time("autoplayer_max_strafe_press_time", "0.88", FCVAR_RELEASE,
	"Maximum strafe leg duration in seconds during combat.");
ConVar autoplayer_use_cover_system("autoplayer_use_cover_system", "1", FCVAR_RELEASE,
	"Allow bots to seek nearby geometry cover when fighting, reloading, or shields crack.");
ConVar autoplayer_use_peeking_system("autoplayer_use_peeking_system", "1", FCVAR_RELEASE,
	"Enable retail AutoPlayer cover-peek combat cycling (peek out -> fire -> dip to cover -> switch angle).");
ConVar autoplayer_cover_refresh_time("autoplayer_cover_refresh_time", "4.5", FCVAR_RELEASE,
	"Seconds before re-evaluating cover position during a mid/long-range firefight.");
ConVar autoplayer_peeking_time_before_seeking_cover_min("autoplayer_peeking_time_before_seeking_cover_min", "1.2", FCVAR_RELEASE,
	"Minimum seconds to peek out and shoot before dipping behind cover.");
ConVar autoplayer_peeking_time_before_seeking_cover_max("autoplayer_peeking_time_before_seeking_cover_max", "2.5", FCVAR_RELEASE,
	"Maximum seconds to peek out and shoot before dipping behind cover.");
ConVar autoplayer_peeking_time_before_switching_cover_min("autoplayer_peeking_time_before_switching_cover_min", "4.5", FCVAR_RELEASE,
	"Minimum seconds before switching to a fresh cover position while peeking.");
ConVar autoplayer_peeking_time_before_switching_cover_max("autoplayer_peeking_time_before_switching_cover_max", "8.0", FCVAR_RELEASE,
	"Maximum seconds before switching to a fresh cover position while peeking.");
ConVar autoplayer_peek_for_lost_enemy_target_probability("autoplayer_peek_for_lost_enemy_target_probability", "0.65", FCVAR_RELEASE,
	"Probability that the bot will peek around cover for a recently lost enemy before pushing.");
ConVar autoplayer_ignore_downed_players("autoplayer_ignore_downed_players", "0", FCVAR_RELEASE,
	"When 1, bots ignore downed enemies instead of finishing them.");
ConVar autoplayer_no_bot_combat_length("autoplayer_no_bot_combat_length", "-1.0", FCVAR_RELEASE,
	"Seconds after landing before bots engage other bots (-1 = disabled).");
ConVar autoplayer_bot_on_bot_difficulty("autoplayer_bot_on_bot_difficulty", "0.60", FCVAR_RELEASE,
	"Difficulty multiplier applied during bot-vs-bot firefights.", true, 0.05f, true, 1.0f);

namespace SkyhookBots
{
	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;
		constexpr float kHalfPi = 1.57079632679489661923f;
		constexpr float kTwoPi = 6.28318530717958647692f;
		constexpr float kDegToRad = kPi / 180.0f;
		constexpr float kMaxAwarenessRange = 6400.0f; // ~162m BR mid/long sightlines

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
				(V_stristr(name, "holster") != nullptr) ||
				(V_stristr(name, "throwingknife") != nullptr && false); // Throwing knife IS ranged
		}

		bool SnapPointToGround(const Vector3D& pt, Vector3D& outGrounded)
		{
			if (!g_pEngineTraceServer)
			{
				outGrounded = pt;
				return true;
			}
			const Vector3D top(pt.x, pt.y, pt.z + 64.0f);
			const Vector3D bot(pt.x, pt.y, pt.z - 160.0f);
			Ray_t ray(top, bot);
			trace_t tr{};
			g_pEngineTraceServer->TraceRay(ray, TRACE_MASK_PLAYERSOLID_BRUSHONLY, &tr);
			if (tr.fraction >= 0.99f || tr.startsolid)
				return false;
			outGrounded = Vector3D(pt.x, pt.y, top.z + (bot.z - top.z) * tr.fraction);
			return true;
		}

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

		bool EvaluateShouldHit(BotState_t& state, const CPlayer* pTarget, const BotDifficultyProfile_t& diff,
			float dist, float maxRange, float curTime)
		{
			BotAimState_t& aim = state.aim;

			const Vector3D curVel = pTarget->GetAbsVelocity();
			const float velDelta = (curVel - aim.prevTargetVel).Length();
			aim.prevTargetVel = curVel;
			if (velDelta > 135.0f)
			{
				aim.reacquireUntilTime = curTime + 0.42f;
			}

			if (curTime < aim.nextHitRollTime)
				return aim.shouldHit;

			aim.nextHitRollTime = curTime + state.NextRandRange(0.16f, 0.26f);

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

			float hitProb = (acqPct + (acquiredPct - acqPct) * acqAlpha) * 0.01f;

			float skillMult = diff.hitChanceScale;
			if (pTarget->IsBot())
				skillMult *= Clamp(autoplayer_bot_on_bot_difficulty.GetFloat() * 1.65f, 0.4f, 1.5f);

			hitProb *= skillMult;

			const float farFactor = Clamp(autoplayer_aim_far_factor.GetFloat(), 0.0f, 0.95f);
			const float distNorm = Clamp(dist / (std::max)(400.0f, maxRange), 0.0f, 1.0f);
			const float distScale = 1.0f - farFactor * distNorm * (1.0f - diff.difficulty * 0.65f);
			hitProb *= Clamp(distScale, 0.22f, 1.0f);

			if (dist < 260.0f)
				hitProb = (std::max)(hitProb, 0.58f + 0.34f * diff.difficulty);

			hitProb = Clamp(hitProb, 0.07f, 0.93f);
			aim.shouldHit = (state.NextRand01() < hitProb);
			return aim.shouldHit;
		}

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

				float angle = aim.polarAngleRad + state.NextRandRange(-latStepRad, latStepRad);

				const float deltaFromOverhead = angle - kHalfPi;
				const float bounceWidth = (std::max)(0.05f, autoplayer_aim_overhead_bounce_width.GetFloat());
				const float bounceStr = autoplayer_aim_overhead_bounce_strength.GetFloat();
				const float bounceMag = expf(-fabsf(deltaFromOverhead) / bounceWidth) * bounceStr * latStepRad;
				if (deltaFromOverhead >= 0.0f)
					angle += state.NextRandRange(0.0f, bounceMag);
				else
					angle -= state.NextRandRange(0.0f, bounceMag);

				if (!std::isfinite(angle))
					angle = 0.0f;
				else
				{
					angle = fmodf(angle + kPi, kTwoPi);
					if (angle < 0.0f)
						angle += kTwoPi;
					angle -= kPi;
				}
				aim.polarAngleRad = angle;

				const float span = (std::max)(1.0f, outerRadius - innerRadius);
				const float normR = Clamp((aim.polarRadius - innerRadius) / span, 0.0f, 1.0f);
				const float approachStep = span * Clamp(autoplayer_aim_approach_factor.GetFloat(), 0.02f, 1.0f);
				const float backoffStep = approachStep * Clamp(autoplayer_aim_backoff_factor.GetFloat(), 0.02f, 1.0f);

				const float inwardWeight = 0.5f + 0.5f * normR;
				const float minDelta = -approachStep * inwardWeight;
				const float maxDelta = backoffStep * (1.0f - inwardWeight);
				aim.polarRadius = Clamp(aim.polarRadius + state.NextRandRange(minDelta, maxDelta), innerRadius, outerRadius);
			}

			aim.lastAimRadius = aim.polarRadius;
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
		r.gravityScale = 0.75f;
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
			r.gravityScale = 0.0f;
			r.overheatNoClip = true;
			return r;
		}

		// Shotguns
		if (V_stristr(weaponName, "shotgun") || V_stristr(weaponName, "mastiff") ||
			V_stristr(weaponName, "peacekeeper") || V_stristr(weaponName, "eva") ||
			V_stristr(weaponName, "mozambique"))
		{
			const bool tightSpread = (V_stristr(weaponName, "mastiff") != nullptr || V_stristr(weaponName, "peacekeeper") != nullptr);
			r.minDist = 80.0f;
			r.optimalDist = tightSpread ? 230.0f : 185.0f;
			r.maxDist = tightSpread ? 780.0f : 580.0f; // Realistic Apex shotgun reach (~14.5m EVA/Mozam, ~19.5m PK/Mastiff)
			r.projectileSpeed = 18000.0f;
			r.gravityScale = 0.25f;
			r.semiAuto = (V_stristr(weaponName, "eva") == nullptr);
			r.prefersADS = tightSpread;
			return r;
		}

		// Snipers / Marksman
		if (V_stristr(weaponName, "kraber") || V_stristr(weaponName, "sniper") ||
			V_stristr(weaponName, "longbow") || V_stristr(weaponName, "dmr") ||
			V_stristr(weaponName, "doubletake") || V_stristr(weaponName, "charge_rifle") ||
			V_stristr(weaponName, "sentinel"))
		{
			r.minDist = 520.0f;
			r.optimalDist = 1700.0f;
			r.maxDist = 4800.0f;
			r.projectileSpeed = V_stristr(weaponName, "charge_rifle") ? 90000.0f : 30500.0f;
			r.gravityScale = V_stristr(weaponName, "charge_rifle") ? 0.0f : 1.0f;
			r.semiAuto = (V_stristr(weaponName, "charge_rifle") == nullptr);
			r.prefersADS = true;
			return r;
		}

		// G7 Scout / Wingman / P2020 / Hemlok
		if (V_stristr(weaponName, "g2") || V_stristr(weaponName, "wingman") ||
			V_stristr(weaponName, "p2011") || V_stristr(weaponName, "semipistol") ||
			V_stristr(weaponName, "hemlok"))
		{
			r.minDist = 200.0f;
			r.optimalDist = V_stristr(weaponName, "g2") ? 1150.0f : 620.0f;
			r.maxDist = V_stristr(weaponName, "g2") ? 3300.0f : 2300.0f;
			r.projectileSpeed = 24000.0f;
			r.gravityScale = 0.85f;
			r.semiAuto = true;
			r.prefersADS = true;
			return r;
		}

		// SMGs & Auto Pistols
		if (V_stristr(weaponName, "r97") || V_stristr(weaponName, "alternator") ||
			V_stristr(weaponName, "pdw") || V_stristr(weaponName, "volt") ||
			V_stristr(weaponName, "re45") || V_stristr(weaponName, "autopistol"))
		{
			r.minDist = 125.0f;
			r.optimalDist = 420.0f;
			r.maxDist = 1750.0f;
			r.projectileSpeed = 21500.0f;
			r.gravityScale = 0.65f;
			r.semiAuto = false;
			r.prefersADS = false;
			return r;
		}

		// LMGs (Spitfire, Devotion, Rampage)
		if (V_stristr(weaponName, "lmg") || V_stristr(weaponName, "esaw") ||
			V_stristr(weaponName, "spitfire") || V_stristr(weaponName, "devotion"))
		{
			r.minDist = 220.0f;
			r.optimalDist = 880.0f;
			r.maxDist = 3000.0f;
			r.projectileSpeed = 27500.0f;
			r.gravityScale = 0.75f;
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

		// Pass 1: Static BSP world + static props ONLY (CM_BoxTrace).
		// Fast-rejects ~90% of occluded combat LOS checks without touching SpatialPartition BVH!
		class CLosWorldOnlyFilter : public CTraceFilter
		{
		public:
			bool ShouldHitEntity(IHandleEntity* const, const int) override { return false; }
			TraceType_t GetTraceType() const override { return TRACE_WORLD_ONLY; }
			bool ShouldBlockTrace(trace_t* const) override { return true; }
		};
		CLosWorldOnlyFilter worldFilter;
		g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_SHOT, &worldFilter, &tr);
		if (tr.fraction < 0.96f)
			return false;

		// Pass 2: Static world is clear — test dynamic entities ONLY (skips CM_BoxTrace;
		// checks closed doors, supply bins & dynamic cover props while ignoring players).
		class CLosEntitiesOnlyPlayerIgnoreFilter : public CTraceFilter
		{
		public:
			bool ShouldHitEntity(IHandleEntity* const pEntity, const int /*contentsMask*/) override
			{
				if (!pEntity || !g_ServerGlobalVariables)
					return false;
				const int idx = reinterpret_cast<const CBaseEntity*>(pEntity)->GetEntIndex();
				return !(idx >= 1 && idx <= g_ServerGlobalVariables->maxClients);
			}
			TraceType_t GetTraceType() const override { return TRACE_ENTITIES_ONLY; }
			bool ShouldBlockTrace(trace_t* const /*pTrace*/) override { return true; }
		};
		CLosEntitiesOnlyPlayerIgnoreFilter entFilter;
		trace_t trEnt{};
		g_pEngineTraceServer->TraceRayFiltered(ray, TRACE_MASK_SHOT, &entFilter, &trEnt);
		return trEnt.fraction >= 0.96f;
	}

	// Clear-shot LOS verifier:
	//   1. Checks weapon muzzle/barrel clearance (prevents mag-dumping into rock lips/railings right in front of chest)
	//   2. Beyond 950u (unless returning fire on a recent attacker), requires at least 2 of 3 target body
	//      points (chest, head, shoulder) clearly visible so bots don't pick pointless pixel-gap fights!
	bool CBotCombat::IsValidEnemy(const CPlayer* pBot, const CPlayer* pOther)
	{
		return pOther && pOther != pBot && pOther->IsConnected() && pOther->IsAlive() &&
			pOther->GetTeamNum() > 0 && pOther->GetTeamNum() != pBot->GetTeamNum() &&
			pBot->DoesShareRealms(*pOther);
	}

	bool CBotCombat::HasClearCombatLOS(const CPlayer* pBot, const CPlayer* pTarget, bool allowTightPeek)
	{
		if (!pBot || !pTarget || !pBot->DoesShareRealms(*pTarget))
			return false;
		if (!g_pEngineTraceServer)
			return true;

		const Vector3D botEye = GetEyePosition(pBot);
		const Vector3D tgtOrg = pTarget->GetAbsOrigin();
		const Vector3D tgtEye = GetEyePosition(pTarget);
		const Vector3D chestPt = pTarget->IsDowned()
			? (tgtOrg + Vector3D(0.0f, 0.0f, 20.0f))
			: Vector3D(tgtOrg.x, tgtOrg.y, tgtOrg.z + (tgtEye.z - tgtOrg.z) * 0.70f);
		const Vector3D headPt = pTarget->IsDowned()
			? (tgtOrg + Vector3D(0.0f, 0.0f, 24.0f))
			: (tgtEye - Vector3D(0.0f, 0.0f, 3.0f));

		const Vector3D delta = chestPt - botEye;
		const float dist = delta.Length();

		// Fast primary reject: must see either chest or head
		const bool chestOk = HasLineOfSight(botEye, chestPt);
		const bool headOk  = chestOk ? true : HasLineOfSight(botEye, headPt);
		if (!chestOk && !headOk)
			return false;

		// Build lateral right vector for muzzle & shoulder checks
		Vector3D right{}, up{};
		BuildAimBasis(delta, right, up);

		// Verify actual weapon muzzle/barrel clearance (offset slightly down & right of eyes)
		const Vector3D muzzlePt = botEye + right * 7.0f - up * 6.0f;
		const Vector3D primaryAim = chestOk ? chestPt : headPt;
		const bool muzzleClear = HasLineOfSight(muzzlePt, primaryAim);
		if (!muzzleClear && dist > 260.0f)
			return false;

		// Close-quarters or actively returning fire: 1 clean point + clear barrel is enough
		if (dist < 950.0f || allowTightPeek || pTarget->IsDowned())
			return true;

		// Mid/long-range engagement quality gate: require at least 2 of 3 body points clearly exposed
		// (stops bots from opening fire through tiny fence slats, tree branches, or rock cracks!)
		int visiblePts = (chestOk ? 1 : 0);
		if (chestOk && HasLineOfSight(botEye, headPt))
			++visiblePts;
		else if (!chestOk && headOk)
			++visiblePts;

		if (visiblePts >= 2)
			return true;

		const Vector3D shoulderL = chestPt - right * 11.0f;
		const Vector3D shoulderR = chestPt + right * 11.0f;
		if (HasLineOfSight(botEye, shoulderL) || HasLineOfSight(botEye, shoulderR))
			++visiblePts;

		return (visiblePts >= 2);
	}

	float CBotCombat::GetBestWeaponMaxRange(const CPlayer* pPlayer, bool infiniteAmmo)
	{
		if (!pPlayer)
			return 0.0f;

		float bestMax = 0.0f;
		for (int s = 0; s < 2; ++s)
		{
			CWeaponX* pWep = GetPrimaryWeapon(pPlayer, s);
			if (!IsFirearmWeapon(pWep, pPlayer))
				continue;
			const WeaponCombatRange_t wc = ClassifyWeapon(GetWeaponNameSafe(pPlayer, pWep));
			const bool hasAmmo = infiniteAmmo || pWep->GetAmmoInClip() > 0 ||
				pWep->GetAmmoInStockpile() > 0 || pWep->IsInReload() || wc.overheatNoClip;
			if (hasAmmo && wc.maxDist > bestMax)
				bestMax = wc.maxDist;
		}
		if (bestMax <= 0.0f)
		{
			CWeaponX* pAct = GetActiveWeapon(pPlayer);
			if (IsFirearmWeapon(pAct, pPlayer))
			{
				const WeaponCombatRange_t wc = ClassifyWeapon(GetWeaponNameSafe(pPlayer, pAct));
				if (infiniteAmmo || pAct->GetAmmoInClip() > 0 || pAct->GetAmmoInStockpile() > 0 ||
					pAct->IsInReload() || wc.overheatNoClip)
					bestMax = wc.maxDist;
			}
		}
		return bestMax;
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

	void CBotCombat::RecordSharedThreat(BotState_t& state, const CPlayer* pEnemy, float curTime)
	{
		if (!pEnemy)
			return;

		const int enemyEdict = pEnemy->GetEdict();
		if (enemyEdict <= 0)
			return;

		int emptySlot = -1;
		int oldestSlot = 0;
		float oldestSeen = 1e9f;

		for (int i = 0; i < kMaxTrackedTargets; ++i)
		{
			BotTrackedTarget_t& slot = state.trackedTargets[i];
			if (slot.edict == enemyEdict)
			{
				if (!slot.hasLOS)
				{
					slot.lastSeenPos = pEnemy->GetAbsOrigin();
					slot.lastSeenVel = pEnemy->GetAbsVelocity();
					slot.lastSeenTime = curTime;
				}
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
		dst.edict = enemyEdict;
		dst.firstSpottedTime = curTime;
		dst.lastSeenTime = curTime;
		dst.lastSeenPos = pEnemy->GetAbsOrigin();
		dst.lastSeenVel = pEnemy->GetAbsVelocity();
		dst.hasLOS = false;
	}

	bool CBotCombat::FindCoverAndPeekPair(const CPlayer* pBot, const Vector3D& threatPos,
		float optimalRange, CoverPeekCandidate_t& outResult)
	{
		outResult = CoverPeekCandidate_t{};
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

		// 12 radial cover probes (close lateral, mid lateral, diagonal retreat, high-ground arcs)
		static const float kLatW[12]   = {  1.0f, -1.0f,  0.85f, -0.85f,  0.55f, -0.55f,  1.0f, -1.0f,  0.30f, -0.30f,  0.70f, -0.70f };
		static const float kAwayW[12]  = {  0.15f, 0.15f, 0.55f,  0.55f,  0.85f,  0.85f, -0.20f,-0.20f, 0.95f,  0.95f,  0.35f,  0.35f };
		static const float kDists[12]  = { 170.0f,170.0f,250.0f, 250.0f, 340.0f, 340.0f, 220.0f,220.0f,420.0f, 420.0f, 390.0f, 390.0f };

		const int myTeam = pBot->GetTeamNum();
		const int myEdict = pBot->GetEdict();
		const int maxClients = g_ServerGlobalVariables ? g_ServerGlobalVariables->maxClients : 0;

		bool foundAny = false;
		CoverPeekCandidate_t best{};
		best.score = -1e9f;

		for (int i = 0; i < 12; ++i)
		{
			Vector3D dir = right * kLatW[i] + away * kAwayW[i];
			const float dLen = dir.Length();
			if (dLen > 0.001f)
				dir /= dLen;

			const Vector3D rawCand = origin + dir * kDists[i];
			const Vector3D moveStart = origin + Vector3D(0.0f, 0.0f, 38.0f);
			const Vector3D moveEnd = rawCand + Vector3D(0.0f, 0.0f, 38.0f);

			Ray_t moveRay(moveStart, moveEnd);
			trace_t moveTr{};
			g_pEngineTraceServer->TraceRay(moveRay, TRACE_MASK_PLAYERSOLID_BRUSHONLY, &moveTr);

			const Vector3D reached = (moveTr.fraction < 0.92f)
				? (origin + dir * (kDists[i] * moveTr.fraction * 0.78f))
				: rawCand;

			if ((reached - origin).Length2D() < 78.0f)
				continue;

			Vector3D cand{};
			if (!SnapPointToGround(reached, cand))
				continue;
			if (fabsf(cand.z - origin.z) > 128.0f)
				continue;

			// Must actually break LOS from threat at crouched height (z + 38u)
			if (HasLineOfSight(threatEye, cand + Vector3D(0.0f, 0.0f, 38.0f)))
				continue;

			// Check peek positions around this cover spot:
			// (a) Standing headglitch (crouch = hidden, stand = clear shot!)
			const bool standLOS = HasLineOfSight(threatEye, cand + Vector3D(0.0f, 0.0f, 64.0f));

			// (b) Left & Right lateral step-out peeks (±78u perpendicular to threat)
			Vector3D toThreat = threatPos - cand;
			toThreat.z = 0.0f;
			const float tLen = toThreat.Length();
			Vector3D peekRight = right;
			if (tLen > 1.0f)
				peekRight = Vector3D(-toThreat.y / tLen, toThreat.x / tLen, 0.0f);

			Vector3D rightPeek{}, leftPeek{};
			bool hasRightPeek = false;
			bool hasLeftPeek = false;

			auto probeSidePeek = [&](const Vector3D& sideDir, Vector3D& outPeek) -> bool
			{
				const Vector3D rawP = cand + sideDir * 78.0f;
				Ray_t stepRay(cand + Vector3D(0.0f, 0.0f, 44.0f), rawP + Vector3D(0.0f, 0.0f, 44.0f));
				trace_t stepTr{};
				g_pEngineTraceServer->TraceRay(stepRay, TRACE_MASK_PLAYERSOLID_BRUSHONLY, &stepTr);
				if (stepTr.fraction < 0.85f)
					return false;
				Vector3D groundedP{};
				if (!SnapPointToGround(rawP, groundedP) || fabsf(groundedP.z - cand.z) > 48.0f)
					return false;
				if (!HasLineOfSight(threatEye, groundedP + Vector3D(0.0f, 0.0f, 58.0f)))
					return false;
				outPeek = groundedP;
				return true;
			};

			hasRightPeek = probeSidePeek(peekRight, rightPeek);
			hasLeftPeek  = probeSidePeek(Vector3D(-peekRight.x, -peekRight.y, 0.0f), leftPeek);

			// Score candidate
			float score = 100.0f;
			const float travelDist = (cand - origin).Length2D();
			score -= travelDist * 0.14f;

			// High-ground bonus
			const float heightAdv = Clamp((cand.z - threatPos.z) * 0.35f, -40.0f, 70.0f);
			score += heightAdv;

			// Range proximity to optimal weapon bracket
			const float threatDist = (cand - threatPos).Length2D();
			score -= fabsf(threatDist - optimalRange) * 0.03f;

			// Peek versatility bonus
			CoverPeekCandidate_t cur{};
			cur.coverPos = cand;
			cur.isHeadglitch = standLOS;
			if (standLOS)
			{
				score += 45.0f;
				cur.hasPeek = true;
				cur.peekPos = cand;
				if (hasRightPeek)
				{
					cur.hasAltPeek = true;
					cur.altPeekPos = rightPeek;
					score += 20.0f;
				}
				else if (hasLeftPeek)
				{
					cur.hasAltPeek = true;
					cur.altPeekPos = leftPeek;
					score += 20.0f;
				}
			}
			else if (hasRightPeek && hasLeftPeek)
			{
				score += 85.0f;
				cur.hasPeek = true;
				cur.peekPos = rightPeek;
				cur.hasAltPeek = true;
				cur.altPeekPos = leftPeek;
			}
			else if (hasRightPeek)
			{
				score += 60.0f;
				cur.hasPeek = true;
				cur.peekPos = rightPeek;
			}
			else if (hasLeftPeek)
			{
				score += 60.0f;
				cur.hasPeek = true;
				cur.peekPos = leftPeek;
			}

			// EQS Crossfire Geometry + Teammate Anti-Stacking (Halo / Killzone / Unreal EQS):
			// Reward 60°-90° orthogonal crossfire angles relative to engaged squadmates so squads
			// pinch enemies from divergent angles instead of lining up behind the same crate!
			if (myTeam > 0)
			{
				Vector3D candToThreat = threatPos - cand;
				candToThreat.z = 0.0f;
				const float cLen = candToThreat.Length2D();
				if (cLen > 1.0f) { candToThreat.x /= cLen; candToThreat.y /= cLen; }

				float bestCrossfireBonus = 0.0f;
				for (int m = 1; m <= maxClients; ++m)
				{
					if (m == myEdict) continue;
					CPlayer* pMate = UTIL_PlayerByIndex(m);
					if (!pMate || !pMate->IsConnected() || !pMate->IsAlive() ||
						pMate->GetTeamNum() != myTeam || !pBot->DoesShareRealms(*pMate))
						continue;
					const Vector3D mateOrg = pMate->GetAbsOrigin();
					if ((mateOrg - cand).Length2D() < 115.0f)
						score -= 70.0f;

					Vector3D mateToThreat = threatPos - mateOrg;
					mateToThreat.z = 0.0f;
					const float mLen = mateToThreat.Length2D();
					if (cLen > 1.0f && mLen > 40.0f && mLen < 2000.0f)
					{
						mateToThreat.x /= mLen;
						mateToThreat.y /= mLen;
						const float dot = candToThreat.x * mateToThreat.x + candToThreat.y * mateToThreat.y;
						if (dot > 0.88f)
							score -= 28.0f; // Same firing lane as teammate (bad!)
						else if (fabsf(dot) < 0.60f)
							bestCrossfireBonus = (std::max)(bestCrossfireBonus, (1.0f - fabsf(dot)) * 44.0f);
					}
				}
				score += bestCrossfireBonus;
			}

			cur.score = score;
			if (score > best.score)
			{
				best = cur;
				foundAny = true;
			}
		}

		if (foundAny)
		{
			outResult = best;
			return true;
		}
		return false;
	}

	bool CBotCombat::FindNearbyCoverPoint(const CPlayer* pBot, const Vector3D& threatPos, Vector3D& outCoverPos)
	{
		CoverPeekCandidate_t res{};
		if (FindCoverAndPeekPair(pBot, threatPos, 650.0f, res))
		{
			outCoverPos = res.coverPos;
			return true;
		}
		return false;
	}

	Vector3D CBotCombat::ComputeCornerPreAimPoint(const BotState_t& state, float curTime)
	{
		if (state.lastLosBreakTime > 0.0f && (curTime - state.lastLosBreakTime) < 6.5f)
			return state.lastLosCornerPos + Vector3D(0.0f, 0.0f, 50.0f);
		return state.lastKnownTargetPos + Vector3D(0.0f, 0.0f, 48.0f);
	}

	CPlayer* CBotCombat::UpdateTargetSelection(CPlayer* pBot, BotState_t& state, bool canScanThisTick, float curTime,
		bool arenaMode, int squadFocusEdict)
	{
		if (!pBot || !g_pServer || !g_ServerGlobalVariables)
			return nullptr;

		const int botEdict = pBot->GetEdict();
		const Vector3D botEye = GetEyePosition(pBot);
		const float chaseDuration = (std::max)(1.5f, autoplayer_target_chase_duration.GetFloat());
		const bool ignoreDowned = autoplayer_ignore_downed_players.GetBool();
		const float noBotCombatLen = autoplayer_no_bot_combat_length.GetFloat();
		const bool suppressBotVsBot = (!arenaMode && noBotCombatLen > 0.0f && state.landedTime >= 0.0f &&
			(curTime - state.landedTime) < noBotCombatLen);

		// Recheck even on ticks without a scan. A realm change invalidates threat memory.
		if (state.lastAttackerEdict > 0)
		{
			const CPlayer* attacker = state.lastAttackerEdict <= g_ServerGlobalVariables->maxClients
				? UTIL_PlayerByIndex(state.lastAttackerEdict) : nullptr;
			if (!attacker || !pBot->DoesShareRealms(*attacker) || curTime - state.lastDamagedTime >= 6.0f)
				state.lastAttackerEdict = -1;
		}

		for (int i = 0; i < kMaxTrackedTargets; ++i)
		{
			BotTrackedTarget_t& slot = state.trackedTargets[i];
			if (slot.edict <= 0)
				continue;

			CPlayer* pCand = UTIL_PlayerByIndex(slot.edict);
			if (!IsValidEnemy(pBot, pCand) || (curTime - slot.lastSeenTime) > chaseDuration)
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
			if (IsValidEnemy(pBot, pCand))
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
			state.peekState = PEEK_NONE;
			state.seekingCover = false;
		}

		if (canScanThisTick && curTime >= state.nextTargetScanTime)
		{
			state.nextTargetScanTime = curTime + 0.13f + state.rngSeed * 0.05f;
			const Vector3D botPos = pBot->GetAbsOrigin();
			constexpr float kMaxAwarenessRangeSq = kMaxAwarenessRange * kMaxAwarenessRange;
			constexpr float kStandingThreatRangeSq = 1600.0f * 1600.0f;

			// First pass: check if ANY standing enemy is an immediate threat (prevents thirsting downed foes mid-fight!)
			bool hasStandingThreatNearby = false;
			const int maxClients = g_ServerGlobalVariables->maxClients;
			for (int i = 1; i <= maxClients; ++i)
			{
				if (i == botEdict) continue;
				CPlayer* pOther = UTIL_PlayerByIndex(i);
				if (!IsValidEnemy(pBot, pOther) || pOther->IsDowned() || pOther->IsSkydiving())
					continue;
				if ((pOther->GetAbsOrigin() - botPos).LengthSqr() < kStandingThreatRangeSq)
				{
					hasStandingThreatNearby = true;
					break;
				}
			}

			CPlayer* pBest = nullptr;
			float bestScore = -1e9f;
			bool bestLOS = false;
			BotTrackedTarget_t bestObservation;

			for (int i = 1; i <= maxClients; ++i)
			{
				if (i == botEdict)
					continue;

				CPlayer* pOther = UTIL_PlayerByIndex(i);
				if (!IsValidEnemy(pBot, pOther) || pOther->IsSkydiving())
					continue;
				if (ignoreDowned && pOther->IsDowned())
					continue;
				if (suppressBotVsBot && pOther->IsBot())
					continue;

				const Vector3D otherPos = pOther->GetAbsOrigin();
				const float distSq = (otherPos - botPos).LengthSqr();
				if (distSq > kMaxAwarenessRangeSq)
					continue;
				const float dist = sqrtf(distSq);

				const Vector3D aimPt = GetAimPoint(pOther, 0.25f);
				const QAngle toAngles = VectorToAngles(aimPt - botEye);
				const float fovDelta = AngleDiffDeg(state.viewAngles, toAngles);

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

				const float rearAwareDist = arenaMode ? 1400.0f : 960.0f;
				if (!isRecentAttacker && !isCurrent && !pTracked && dist > rearAwareDist && fovDelta > 118.0f)
					continue;

				const bool los = HasClearCombatLOS(pBot, pOther, isRecentAttacker);
				const bool closeAudioSense = arenaMode ? (dist < 1050.0f) : (dist < 900.0f);
				if (!los && !isRecentAttacker && !isCurrent && !closeAudioSense && !pTracked)
					continue;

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

				float score = 5400.0f - dist;
				if (los) score += 2700.0f;
				if (isRecentAttacker)
				{
					score += 1800.0f;
					if (pTracked)
						score += (std::min)(1200.0f, pTracked->damageReceived * 10.0f);
				}
				if (isCurrent) score += 550.0f;
				if (pOther->IsDowned())
					score -= hasStandingThreatNearby ? 3400.0f : 1400.0f;
				if (dist < 440.0f && los) score += 900.0f;
				score -= fovDelta * 5.0f;

				const int otherHP = pOther->GetHealth() + pOther->GetShieldHealth();
				if (otherHP > 0 && otherHP < 85 && !pOther->IsDowned())
					score += (85 - otherHP) * 9.0f;
				// Virtual Squad Leader focus-fire coordination (bonus for focusing squad's primary/cracked target!)
				if (squadFocusEdict > 0 && pOther->GetEdict() == squadFocusEdict && !pOther->IsDowned())
					score += (pOther->GetShieldHealth() <= 0) ? 950.0f : 580.0f;

				if (score > bestScore)
				{
					bestScore = score;
					pBest = pOther;
					bestLOS = los;
					if (!los && !isCurrent)
					{
						// A later candidate can reuse this tracker slot during the same scan.
						bestObservation.lastSeenPos = pTracked ? pTracked->lastSeenPos : otherPos;
						bestObservation.lastSeenVel = pTracked ? pTracked->lastSeenVel : pOther->GetAbsVelocity();
						bestObservation.lastSeenTime = pTracked ? pTracked->lastSeenTime : curTime;
					}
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
					state.aim.prevTargetVel = bestLOS ? pBest->GetAbsVelocity() : bestObservation.lastSeenVel;
					state.suppressStartTime = -1.0f;
					state.targetLostLosTime = 0.0f;
					state.lastLosBreakTime = -10.0f;
					if (!bestLOS)
					{
						state.lastKnownTargetPos = bestObservation.lastSeenPos;
						state.lastKnownTargetVel = bestObservation.lastSeenVel;
						state.targetLastSeenTime = bestObservation.lastSeenTime;
					}
				}
				else if (state.hasTargetLOS && !bestLOS)
				{
					state.targetLostLosTime = curTime;
					state.lastLosBreakTime = curTime;
					Vector3D cornerLead = state.lastKnownTargetVel * 0.25f;
					cornerLead.z = 0.0f;
					const float clLen = cornerLead.Length2D();
					if (clLen > 85.0f) { cornerLead.x *= (85.0f / clLen); cornerLead.y *= (85.0f / clLen); }
					state.lastLosCornerPos = state.lastKnownTargetPos + cornerLead;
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
				const bool isRecentAtt = (state.lastAttackerEdict == pCurrentTarget->GetEdict() && (curTime - state.lastDamagedTime) < 5.0f);
				const bool los = HasClearCombatLOS(pBot, pCurrentTarget, isRecentAtt);
				if (state.hasTargetLOS && !los)
				{
					state.targetLostLosTime = curTime;
					state.lastLosBreakTime = curTime;
					Vector3D cornerLead = state.lastKnownTargetVel * 0.25f;
					cornerLead.z = 0.0f;
					const float clLen = cornerLead.Length2D();
					if (clLen > 85.0f) { cornerLead.x *= (85.0f / clLen); cornerLead.y *= (85.0f / clLen); }
					state.lastLosCornerPos = state.lastKnownTargetPos + cornerLead;
				}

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
					state.peekState = PEEK_NONE;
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
		if (state.meleeOnly || !autoplayer_suppressive_fire_mode.GetBool() || !pBot || !pTarget)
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
		const Vector3D suppressPt = state.lastKnownTargetPos + Vector3D(0.0f, 0.0f, 44.0f) +
			state.lastKnownTargetVel * 0.16f;
		const float dist = (suppressPt - botEye).Length();
		if (dist > wc.maxDist * 0.9f || dist < 170.0f)
			return false;

		const QAngle exactAngles = VectorToAngles(suppressPt - botEye);
		const Vector3D missOffset = ComputePolarMissOffset(state, suppressPt - botEye, diff, dist, wc.maxDist, curTime);
		state.aim.lastLeadPos = suppressPt;
		state.aim.lastFinalAimPos = suppressPt + missOffset * 0.65f;
		outDesiredAngles = VectorToAngles(state.aim.lastFinalAimPos - botEye);

		if (curTime >= state.nextStrafeFlipTime)
		{
			state.strafeDir = -state.strafeDir;
			state.nextStrafeFlipTime = curTime + state.NextRandRange(0.42f, 0.88f);
		}
		outForward = 0.0f;
		outSide = state.strafeDir * 0.7f;
		outButtons |= (state.strafeDir > 0.0f) ? BOT_IN_MOVERIGHT : BOT_IN_MOVELEFT;
		if (dist > 450.0f)
			outButtons |= BOT_IN_ZOOM;

		state.firePulsePhase += dt;
		const float cycle = 0.72f;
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

		const Vector3D botEye = GetEyePosition(pBot);
		Vector3D aimPoint = GetAimPoint(pTarget, diff.headAimBias);
		const Vector3D targetVel = pTarget->GetAbsVelocity();
		const float dist = (aimPoint - botEye).Length();

		// Dedicated melee-only rush mode (Shadow Royale shadows / Gun Game final knife tier)
		if (state.meleeOnly)
		{
			state.aim.lastLeadPos = aimPoint;
			state.aim.lastFinalAimPos = aimPoint;
			outDesiredAngles = VectorToAngles(aimPoint - botEye);
			outForward = 1.0f;
			outButtons |= BOT_IN_FORWARD | BOT_IN_SPEED;
			if (dist < 145.0f)
				outButtons |= BOT_IN_MELEE;
			return;
		}

		CWeaponX* pActive = GetActiveWeapon(pBot);
		const char* activeName = GetWeaponNameSafe(pBot, pActive);
		const bool activeIsFirearm = IsFirearmWeapon(pActive, pBot);
		const WeaponCombatRange_t wc = ClassifyWeapon(activeName);

		// Ballistic travel-time velocity lead + projectile gravity drop compensation
		const float travelTime = (dist / (std::max)(8000.0f, wc.projectileSpeed)) * diff.leadAccuracy;
		aimPoint += targetVel * travelTime;
		if (dist > 650.0f && wc.gravityScale > 0.01f)
		{
			// Gravity drop compensation (approx 0.5 * g * t^2)
			const float dropComp = 0.5f * 386.0f * wc.gravityScale * travelTime * travelTime * diff.leadAccuracy;
			aimPoint.z += Clamp(dropComp, 0.0f, 140.0f);
		}
		state.aim.lastLeadPos = aimPoint;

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
			const Vector3D micro = ComputePolarMissOffset(state, aimDir, diff, dist, wc.maxDist, curTime);
			finalAimTarget += micro * 0.13f;
		}
		state.aim.lastFinalAimPos = finalAimTarget;

		const QAngle exactAngles = VectorToAngles(aimDir);
		outDesiredAngles = VectorToAngles(finalAimTarget - botEye);

		// Weapon management: draw best range-matched firearm, swap when out-of-range or empty, reload when dry
		const bool activeHasClip = activeIsFirearm && (pActive->GetAmmoInClip() > 0 ||
			(wc.overheatNoClip && (infiniteAmmo || pActive->GetAmmoInStockpile() > 0)));
		const bool activeEmpty = !activeIsFirearm || (!activeHasClip && !pActive->IsInReload());

		auto scoreWeaponForDist = [&](CWeaponX* pWep, float d) -> float
		{
			if (!IsFirearmWeapon(pWep, pBot))
				return -1e9f;
			const WeaponCombatRange_t w = ClassifyWeapon(GetWeaponNameSafe(pBot, pWep));
			const bool hasClip = (pWep->GetAmmoInClip() > 0) || (w.overheatNoClip && (infiniteAmmo || pWep->GetAmmoInStockpile() > 0));
			const bool hasReserve = infiniteAmmo || pWep->GetAmmoInStockpile() > 0 || w.overheatNoClip;
			if (!hasClip && !hasReserve && !pWep->IsInReload())
				return -1e9f;

			float sc = hasClip ? 100.0f : 35.0f;
			if (d <= w.maxDist)
			{
				// Prefer weapons whose optimal bracket matches the engagement distance
				const float err = fabsf(d - w.optimalDist) / (std::max)(200.0f, w.maxDist);
				sc += (1.0f - Clamp(err, 0.0f, 1.0f)) * 80.0f;
				if (d < w.minDist)
					sc -= 35.0f;
			}
			else
			{
				// Heavily penalize weapons completely out of effective range (e.g. shotgun at 1500u!)
				sc -= 140.0f + (d - w.maxDist) * 0.05f;
			}
			return sc;
		};

		if (!activeIsFirearm && curTime >= state.weaponSwapCooldownUntil)
		{
			int bestSlot = -1;
			float bestSc = -1e8f;
			for (int s = 0; s < 2; ++s)
			{
				const float sc = scoreWeaponForDist(GetPrimaryWeapon(pBot, s), dist);
				if (sc > bestSc) { bestSc = sc; bestSlot = s; }
			}
			if (bestSlot >= 0)
			{
				outWeaponSlot = static_cast<WeaponInventorySlot_t>(bestSlot);
				state.weaponSwapCooldownUntil = curTime + 0.65f;
			}
		}
		else if (activeEmpty && pActive && !pActive->IsInReload())
		{
			bool swapped = false;
			if (curTime >= state.weaponSwapCooldownUntil)
			{
				int bestSlot = -1;
				float bestSc = -1e8f;
				for (int s = 0; s < 2; ++s)
				{
					CWeaponX* pPrim = GetPrimaryWeapon(pBot, s);
					if (!pPrim || pPrim == pActive) continue;
					const WeaponCombatRange_t pwc = ClassifyWeapon(GetWeaponNameSafe(pBot, pPrim));
					if (pPrim->GetAmmoInClip() > 0 || (pwc.overheatNoClip && infiniteAmmo))
					{
						const float sc = scoreWeaponForDist(pPrim, dist);
						if (sc > bestSc) { bestSc = sc; bestSlot = s; }
					}
				}
				if (bestSlot >= 0)
				{
					outWeaponSlot = static_cast<WeaponInventorySlot_t>(bestSlot);
					state.weaponSwapCooldownUntil = curTime + 0.95f;
					swapped = true;
				}
			}

			if (!swapped && !wc.overheatNoClip && curTime >= state.reloadCooldownUntil)
			{
				outButtons |= BOT_IN_RELOAD;
				state.reloadCooldownUntil = curTime + (infiniteAmmo || pActive->GetAmmoInStockpile() > 0 ? 0.9f : 1.5f);
			}
		}
		else if (activeIsFirearm && !pActive->IsInReload() && curTime >= state.weaponSwapCooldownUntil)
		{
			// Proactive Range-Matched Swap: e.g. holding Shotgun at 1400u with an R-301 in slot 2,
			// or holding a Sniper at 220u with an SMG/Shotgun in slot 2!
			const float curSc = scoreWeaponForDist(pActive, dist);
			for (int s = 0; s < 2; ++s)
			{
				CWeaponX* pPrim = GetPrimaryWeapon(pBot, s);
				if (!pPrim || pPrim == pActive) continue;
				const float altSc = scoreWeaponForDist(pPrim, dist);
				if (altSc > curSc + 45.0f)
				{
					outWeaponSlot = static_cast<WeaponInventorySlot_t>(s);
					state.weaponSwapCooldownUntil = curTime + 1.35f;
					break;
				}
			}
		}

		// Close-quarters melee finisher (unarmed OR empty mid-duel against low-HP enemy)
		const int targetTotalHP = pTarget->GetHealth() + pTarget->GetShieldHealth();
		if (dist < 135.0f && (!HasAnyLoadedWeapon(pBot, infiniteAmmo) || (activeEmpty && targetTotalHP <= 35)))
		{
			outButtons |= BOT_IN_MELEE;
			outForward = 1.0f;
			outButtons |= BOT_IN_FORWARD;
			return;
		}

		// Shield-crack / rapid-damage detection
		const int curShield = pBot->GetShieldHealth();
		const bool shieldJustCracked = (state.prevShieldHealth > 0 && curShield <= 0);
		state.prevShieldHealth = curShield;

		const bool underHeavyFire = shieldJustCracked ||
			((curTime - state.lastDamagedTime) < 1.2f && state.recentDamageAccum >= 32.0f);
		if ((curTime - state.lastDamagedTime) > 1.8f)
			state.recentDamageAccum = 0.0f;

		const bool reloading = pActive && pActive->IsInReload();

		// Trigger cover / peeking system:
		// 1. Always seek cover immediately if cracked or reloading under fire
		// 2. At mid/long range (> 360u), proactively acquire a 3D Cover + Peek pair!
		const bool wantDefensiveCover = (reloading || (curShield <= 0 && pBot->GetHealth() < 78)) && underHeavyFire;
		const bool wantTacticalPeek = autoplayer_use_peeking_system.GetBool() &&
			state.peekState == PEEK_NONE && dist > 360.0f && dist < wc.maxDist &&
			(state.NextRand01() < diff.coverUsageBias);

		if (autoplayer_use_cover_system.GetBool() && (wantDefensiveCover || wantTacticalPeek) &&
			curTime >= state.nextCoverSearchTime)
		{
			state.nextCoverSearchTime = curTime + (wantDefensiveCover ? 1.1f : 2.6f);
			CoverPeekCandidate_t cp{};
			if (FindCoverAndPeekPair(pBot, pTarget->GetAbsOrigin(), wc.optimalDist, cp))
			{
				state.seekingCover = true;
				state.coverPos = cp.coverPos;
				state.peekPos = cp.hasPeek ? cp.peekPos : cp.coverPos;
				state.altPeekPos = cp.hasAltPeek ? cp.altPeekPos : state.peekPos;
				state.hasAltPeek = cp.hasAltPeek;
				state.usingAltPeek = false;
				state.isHeadglitchCover = cp.isHeadglitch;
				state.peekState = PEEK_MOVE_TO_COVER;
				state.coverUntilTime = curTime + (wantDefensiveCover ? 2.4f : state.NextRandRange(
					autoplayer_peeking_time_before_switching_cover_min.GetFloat(),
					autoplayer_peeking_time_before_switching_cover_max.GetFloat()));
				state.coverRefreshAt = curTime + (std::max)(2.0f, autoplayer_cover_refresh_time.GetFloat());
			}
		}

		// Retail Apex Evasive Maneuvers: crisp AD strafe cadence, range spacing, crouch-weave, jump-strafe
		const float minStrafe = (std::max)(0.12f, autoplayer_min_strafe_press_time.GetFloat());
		const float maxStrafe = (std::max)(minStrafe + 0.05f, autoplayer_max_strafe_press_time.GetFloat());

		if (curTime >= state.nextStrafeFlipTime || shieldJustCracked)
		{
			state.strafeDir = -state.strafeDir;
			const float agileSpan = minStrafe + (maxStrafe - minStrafe) * (1.0f - 0.58f * diff.strafeAgility);
			state.nextStrafeFlipTime = curTime + state.NextRandRange(minStrafe, agileSpan);
		}

		const bool onGround = (pBot->GetFlags() & BOT_FL_ONGROUND) != 0;
		const Vector3D botVel = pBot->GetAbsVelocity();
		const float speed2D = sqrtf(botVel.x * botVel.x + botVel.y * botVel.y);

		if (reloading || (curShield <= 0 && pBot->GetHealth() < 55))
		{
			outForward = -0.90f;
			outButtons |= BOT_IN_BACK;
		}
		else if (dist > wc.optimalDist * 1.25f)
		{
			outForward = 0.95f;
			outButtons |= BOT_IN_FORWARD;

			if (!reloading && dist > 380.0f && dist < 1150.0f && onGround && curTime >= state.nextSlideTime)
			{
				if (!pBot->IsSprinting())
				{
					state.sprintPulseToggle = !state.sprintPulseToggle;
					if (state.sprintPulseToggle)
						outButtons |= BOT_IN_SPEED;
				}
				if (speed2D > 205.0f)
				{
					state.slideUntilTime = curTime + 0.30f;
					state.slideJumpAtTime = curTime + 0.30f;
					state.nextSlideTime = curTime + state.NextRandRange(2.4f, 3.8f);
				}
			}
		}
		else if (dist < wc.minDist)
		{
			outForward = -0.85f;
			outButtons |= BOT_IN_BACK;
		}

		outSide = state.strafeDir;
		outButtons |= (state.strafeDir > 0.0f) ? BOT_IN_MOVERIGHT : BOT_IN_MOVELEFT;

		if (curTime < state.slideUntilTime)
		{
			outButtons |= BOT_IN_DUCK;
		}
		else if (state.slideJumpAtTime > 0.0f && curTime >= state.slideJumpAtTime)
		{
			if (onGround && speed2D > 190.0f)
				state.evasiveJumpUntil = (std::max)(state.evasiveJumpUntil, curTime + 0.16f);
			state.slideJumpAtTime = 0.0f;
		}

		if (dist < 1200.0f && curTime >= state.nextCrouchCheckTime)
		{
			const float crouchBonus = underHeavyFire ? 0.14f : 0.0f;
			if (state.NextRand01() < (diff.crouchDodgeChance * 0.75f + crouchBonus))
			{
				const float dipDur = state.NextRandRange(0.16f, 0.25f);
				state.crouchUntilTime = curTime + dipDur;
				// Mandatory standing AD-strafe window between dips so bots never stay crouched
				state.nextCrouchCheckTime = state.crouchUntilTime + state.NextRandRange(0.68f, 1.30f);
			}
			else
			{
				state.nextCrouchCheckTime = curTime + 0.45f;
			}
		}
		if (curTime < state.crouchUntilTime)
			outButtons |= BOT_IN_DUCK;

		if (dist < 750.0f && underHeavyFire && curTime >= state.nextEvasiveCheckTime && onGround)
		{
			state.nextEvasiveCheckTime = curTime + 1.15f;
			if (state.NextRand01() < diff.jumpStrafeChance)
				state.evasiveJumpUntil = curTime + 0.16f;
		}
		if (curTime < state.evasiveJumpUntil)
			outButtons |= BOT_IN_JUMP;

		// Effective-Range Trigger & ADS Discipline:
		// NEVER ADS or fire an empty gun, or fire shotguns/SMGs across the map outside their effective range!
		const float effectiveFireMax = wc.maxDist * (underHeavyFire ? 1.15f : 1.0f);
		const bool canFireActive = activeIsFirearm && !reloading && activeHasClip && (dist <= effectiveFireMax);

		// ADS discipline with Schmitt-trigger hysteresis + 0.75s minimum hold so bots NEVER spam ADS/hipfire
		// and NEVER stare down the sights of an empty or out-of-range weapon!
		const float adsEnterDist = wc.prefersADS ? 290.0f : 520.0f;
		const float adsExitDist  = wc.prefersADS ? 210.0f : 380.0f;
		if (!state.hasTargetLOS || !canFireActive || curTime < state.evasiveJumpUntil || dist < 175.0f)
		{
			state.isADSLocked = false;
		}
		else if (!state.isADSLocked && dist > adsEnterDist)
		{
			state.isADSLocked = true;
			state.adsLockUntil = curTime + 0.75f;
		}
		else if (state.isADSLocked && curTime >= state.adsLockUntil && dist < adsExitDist)
		{
			state.isADSLocked = false;
		}

		if (state.isADSLocked)
			outButtons |= BOT_IN_ZOOM;

		if (state.hasTargetLOS && canFireActive)
		{
			const bool reactionElapsed = (curTime - state.targetAcquiredTime) >= diff.reactionTimeSec;
			const float aimErr = (std::min)(
				AngleDiffDeg(state.viewAngles, exactAngles),
				AngleDiffDeg(state.viewAngles, outDesiredAngles));
			const float allowedErr = shouldHit ? diff.fireToleranceDeg : (diff.fireToleranceDeg * 1.85f);

			if (reactionElapsed && aimErr <= allowedErr)
			{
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
					if (!wc.semiAuto || ((state.commandNumber & 3) < 2))
						outButtons |= BOT_IN_ATTACK;
				}
			}
		}
	}
}
