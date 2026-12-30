//=============================================================================//
//
// Purpose: AutoPlayer Target Tracker, Polar Aim-Offset Controller, Hit-Gate,
//          3D Cover & Peeking System, Ballistic Lead, Suppressive Fire,
//          Weapon Brackets, and Apex Evasive Maneuvers
//
//=============================================================================//
#ifndef SKYHOOK_BOT_COMBAT_H
#define SKYHOOK_BOT_COMBAT_H
#pragma once

#include "bot_defs.h"

class CPlayer;
class CWeaponX;

// AutoPlayer Combat, Aim & Peeking ConVars
extern ConVar autoplayer_aim_offset_distance;
extern ConVar autoplayer_aim_outer_dist_factor;
extern ConVar autoplayer_aim_approach_factor;
extern ConVar autoplayer_aim_backoff_factor;
extern ConVar autoplayer_aim_far_factor;
extern ConVar autoplayer_aim_lateral_offset;
extern ConVar autoplayer_aim_new_angle_time;
extern ConVar autoplayer_aim_overhead_bounce_strength;
extern ConVar autoplayer_aim_overhead_bounce_width;
extern ConVar autoplayer_aimspeed;
extern ConVar autoplayer_bot_target_acquisition_time;
extern ConVar autoplayer_bot_target_acquisition_accuracy;
extern ConVar autoplayer_bot_target_acquired_stationary_accuracy;
extern ConVar autoplayer_bot_target_acquired_moving_accuracy;
extern ConVar autoplayer_bot_target_acquired_reacquisition_accuracy;
extern ConVar autoplayer_suppressive_fire_mode;
extern ConVar autoplayer_suppressive_fire_time_threshold;
extern ConVar autoplayer_suppressive_fire_timeout;
extern ConVar autoplayer_target_chase_duration;
extern ConVar autoplayer_min_strafe_press_time;
extern ConVar autoplayer_max_strafe_press_time;
extern ConVar autoplayer_use_cover_system;
extern ConVar autoplayer_use_peeking_system;
extern ConVar autoplayer_cover_refresh_time;
extern ConVar autoplayer_peeking_time_before_seeking_cover_min;
extern ConVar autoplayer_peeking_time_before_seeking_cover_max;
extern ConVar autoplayer_peeking_time_before_switching_cover_min;
extern ConVar autoplayer_peeking_time_before_switching_cover_max;
extern ConVar autoplayer_peek_for_lost_enemy_target_probability;
extern ConVar autoplayer_ignore_downed_players;
extern ConVar autoplayer_no_bot_combat_length;
extern ConVar autoplayer_bot_on_bot_difficulty;

namespace SkyhookBots
{
	struct WeaponCombatRange_t
	{
		float minDist;
		float optimalDist;
		float maxDist;
		float projectileSpeed;
		float gravityScale;
		bool  semiAuto;
		bool  prefersADS;
		bool  overheatNoClip;
	};

	struct CoverPeekCandidate_t
	{
		Vector3D coverPos;
		Vector3D peekPos;
		Vector3D altPeekPos;
		bool hasPeek;
		bool hasAltPeek;
		bool isHeadglitch;
		float score;
	};

	class CBotCombat
	{
	public:
		static Vector3D GetEyePosition(const CPlayer* pPlayer);
		static Vector3D GetAimPoint(const CPlayer* pTarget, float headBias);
		static bool HasLineOfSight(const Vector3D& fromPos, const Vector3D& toPos);
		static bool IsValidEnemy(const CPlayer* pBot, const CPlayer* pOther);
		static bool HasClearCombatLOS(const CPlayer* pBot, const CPlayer* pTarget, bool allowTightPeek = false);

		static CWeaponX* GetActiveWeapon(const CPlayer* pPlayer);
		static CWeaponX* GetPrimaryWeapon(const CPlayer* pPlayer, int slotIndex);
		static const char* GetWeaponNameSafe(const CPlayer* pPlayer, const CWeaponX* pWeapon);
		static bool IsFirearmWeapon(const CWeaponX* pWeapon, const CPlayer* pOwner = nullptr);
		static bool HasAnyLoadedWeapon(const CPlayer* pPlayer, bool infiniteAmmo = false);
		static float GetBestWeaponMaxRange(const CPlayer* pPlayer, bool infiniteAmmo = false);
		static WeaponCombatRange_t ClassifyWeapon(const char* weaponName);

		// Multi-target tracker with threat memory, attacker priority, squad focus-fire, anti-thirst & pacing rules
		static CPlayer* UpdateTargetSelection(CPlayer* pBot, BotState_t& state, bool canScanThisTick, float curTime,
			bool arenaMode = false, int squadFocusEdict = -1);

		// Compute natural human corner pre-aim point where target recently broke LOS
		static Vector3D ComputeCornerPreAimPoint(const BotState_t& state, float curTime);

		// Computes effective hit/miss gate + 2D polar aim offset + ballistic lead + Apex evasive maneuvers + trigger discipline
		static void UpdateCombatInputs(CPlayer* pBot, CPlayer* pTarget, BotState_t& state,
			const BotDifficultyProfile_t& diff, float curTime, float dt,
			QAngle& outDesiredAngles, float& outForward, float& outSide, int& outButtons,
			WeaponInventorySlot_t& outWeaponSlot, bool infiniteAmmo = false);

		// Suppressive fire against a target that recently ducked behind cover
		static bool UpdateSuppressiveFire(CPlayer* pBot, CPlayer* pTarget, BotState_t& state,
			const BotDifficultyProfile_t& diff, float curTime, float dt,
			QAngle& outDesiredAngles, float& outForward, float& outSide, int& outButtons,
			bool infiniteAmmo = false);

		// 3D Cover + Peek Pair Finder (headglitch + left/right peek spots + high-ground scoring)
		static bool FindCoverAndPeekPair(const CPlayer* pBot, const Vector3D& threatPos,
			float optimalRange, CoverPeekCandidate_t& outResult);

		// Simple cover point wrapper (used for healing/retreat/script queries)
		static bool FindNearbyCoverPoint(const CPlayer* pBot, const Vector3D& threatPos, Vector3D& outCoverPos);

		// Record damage from an attacker in the bot's target tracker
		static void RecordDamageFrom(BotState_t& state, const CPlayer* pAttacker, float damage, float curTime);

		// Inject a squadmate-spotted enemy into this bot's target tracker
		static void RecordSharedThreat(BotState_t& state, const CPlayer* pEnemy, float curTime);
	};
}

#endif // SKYHOOK_BOT_COMBAT_H
