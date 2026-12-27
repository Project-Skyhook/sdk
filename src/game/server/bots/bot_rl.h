//=============================================================================//
//
// Purpose: Skyhook Survival RL Bridge & Local Policy Inference Manager (v2)
//          Full-spectrum observations, traversal/loot/ordnance/ability/3rd-party
//          rewards, non-blocking UDP trainer bridge, and pure-C++ MLP inference.
//
//=============================================================================//
#ifndef SKYHOOK_BOT_RL_H
#define SKYHOOK_BOT_RL_H
#pragma once

#include "bot_defs.h"
#include "bot_rl_protocol.h"

class CPlayer;

extern ConVar bot_rl_policy;
extern ConVar bot_rl_train;
extern ConVar bot_rl_port;
extern ConVar bot_rl_server_id;
extern ConVar bot_rl_temp;
extern ConVar bot_rl_league_frac;

namespace SkyhookBots
{
	// Rich Survival loadout, combat-revive & world-mobility context pushed from Squirrel every ~0.35s per bot
	struct BotRLScriptContext_t
	{
		float ammoFrac          = 0.0f;  // [0..1] reserve ammo adequacy
		float gearQuality       = 0.0f;  // [0..1] weapon tier + attachment quality (optic/mag/barrel/stock)
		bool  hasMeds           = false; // Has syringe/medkit/cell/battery
		bool  hasOrdnance       = false; // Has frag/arc/thermite
		bool  tacticalReady     = false;
		bool  ultimateReady     = false;
		bool  allyDowned        = false;
		bool  hasThirdParty     = false; // Active firefight between two other squads nearby!
		Vector3D thirdPartyPos  = Vector3D(0.0f, 0.0f, 0.0f);
		float thirdPartyExpire  = 0.0f;

		// Combat revive awareness (safe vs risky rez during fights)
		Vector3D downedAllyPos      = Vector3D(0.0f, 0.0f, 0.0f);
		bool     downedAllySafe     = false; // True when enemy has no LOS or is far from downed ally
		float    downedAllyBleedFrac = 0.0f; // [0..1] bleedout urgency
		bool     isRevivingNow      = false;

		// World mobility awareness (ziplines, zip towers, jump pads, geysers, portals)
		uint8_t  mobilityType       = SkyhookRL::MOBILITY_NONE;
		Vector3D mobilityEntryPos   = Vector3D(0.0f, 0.0f, 0.0f);
		Vector3D mobilityExitPos    = Vector3D(0.0f, 0.0f, 0.0f);
		float    mobilityGoalGain   = 0.0f;  // [-1..+1] how much closer to goal/ring this mobility gets us
		float    mobilityExpire     = 0.0f;
	};

	struct BotRLState_t
	{
		bool  active = false;
		bool  isOpponentLeague = false;
		bool  hasAction = false;
		uint32_t stepId = 0;
		float nextDecisionTime = 0.0f;

		uint8_t mode = SkyhookRL::RL_MODE_ROAM_HUNT;
		uint8_t prevMode = SkyhookRL::RL_MODE_ROAM_HUNT;
		float   micro[SkyhookRL::kNumMicro] = {};
		float   prevMicro[SkyhookRL::kNumMicro] = {};
		bool    hasPrevMicro = false;
		float   actionExpireTime = 0.0f;

		// Squirrel-synced rich Survival context
		BotRLScriptContext_t ctx;

		// Reward shaping & event accumulators
		float pendingReward = 0.0f;
		float episodeReward = 0.0f;
		int   prevHealthPlusShield = 100;
		int   prevMaxShield = 0;
		int   prevWeaponCount = 0;
		float prevGearQuality = 0.0f;
		bool  prevHadMeds = false;
		bool  prevHadOrdnance = false;
		bool  wasOutsideRing = false;
		bool  hadDoorAhead = false;
		bool  wasZiplining = false;
		Vector3D prevPos = Vector3D(0.0f, 0.0f, 0.0f);
		bool  hasPrevPos = false;
		float lastGoalDist = -1.0f;
		float lastAbilityUseTime = -10.0f;
		float lastOrdnanceUseTime = -10.0f;
		float modeCommitUntil = 0.0f;
		float lastWaypointRewTime = -10.0f;
		float lastGoalRewTime = -10.0f;
		float lastObs[SkyhookRL::kObsDim] = {};

		void Reset(bool opponentLeague, float curTime)
		{
			*this = BotRLState_t{};
			active = true;
			isOpponentLeague = opponentLeague;
			nextDecisionTime = curTime + 0.1f;
		}
	};

	class CBotRLBridge
	{
	public:
		CBotRLBridge();
		~CBotRLBridge();

		void OnLevelInit();
		void OnServerFrame(float curTime, int tickCount, const BotRingState_t& ring, const BotArenaBounds_t& arena, const BotState_t* botStates);

		bool ReloadPolicies(bool logResult = true);
		void OnBotReset(int edict, int team, float curTime);

		// Squirrel context sync (ammo, attachment/gear quality, meds, ordnance, abilities, 3rd-party fights)
		void SyncScriptContext(int edict, float ammoFrac, float gearQuality,
			bool hasMeds, bool hasOrdnance, bool tacticalReady, bool ultimateReady,
			bool allyDowned, bool hasThirdParty, const Vector3D& thirdPartyPos, float curTime);

		// Squirrel world-tactics sync (combat revive safety + nearby zipline/zip-tower/jumppad/portal)
		void SyncWorldTacticsContext(int edict, bool allyDowned, const Vector3D& downedAllyPos,
			bool downedAllySafe, float downedAllyBleedFrac, bool isRevivingNow,
			int mobilityType, const Vector3D& mobilityEntryPos, const Vector3D& mobilityExitPos,
			float mobilityGoalGain, float curTime);

		// Event-driven Survival reward hooks
		void OnBotDealtDamage(int attackerEdict, float damage, bool crackedShield, bool knocked, bool killed);
		void OnBotTookDamage(int victimEdict, float damage);
		void OnBotLootEvent(int edict, float rewardBonus);
		void OnBotTacticalEvent(int edict, float rewardDelta);
		void OnBotWaypointCompleted(int edict, bool isFinalGoal, float curTime);
		void OnBotUsedAbilityOrOrdnance(int edict, bool isOrdnance, bool hasEnemyNearby, float curTime);
		void OnBotDied(int victimEdict, int placement, int totalSquads, float curTime);
		void OnBotMatchWin(int edict, float curTime);
		void OnMatchEnded(float curTime);

		bool StepAndGetAction(CPlayer* pBot, BotState_t& state, CPlayer* pTarget,
			const BotRingState_t& ring, bool infiniteAmmo, float curTime,
			SkyhookRL::BotActEntry_t& outAction);

		bool IsPolicyLoaded() const { return m_mainPolicy.valid; }
		bool IsTrainingActive() const;
		const BotRLState_t* GetRLState(int edict) const;

	private:
		void EnsureSocketOpen();
		void CloseSocket();
		void PollIncomingPackets(float curTime);
		void FlushObsBatch(float curTime, int tickCount);
		void SendWorldSnapshot(float curTime, int tickCount, const BotRingState_t& ring, const BotArenaBounds_t& arena, const BotState_t* botStates);
		void QueueTransition(const SkyhookRL::BotObsEntry_t& entry);

		void BuildObservation(CPlayer* pBot, const BotState_t& state, CPlayer* pTarget,
			const BotRingState_t& ring, bool infiniteAmmo, float curTime,
			const BotRLState_t& rlState, float outObs[SkyhookRL::kObsDim]) const;

		float ComputeStepShapingReward(CPlayer* pBot, const BotState_t& state, CPlayer* pTarget,
			const BotRingState_t& ring, float curTime, BotRLState_t& rlState) const;

	private:
		BotRLState_t               m_botRL[kMaxBotSlots];
		SkyhookRL::PolicyWeights_t m_mainPolicy;
		SkyhookRL::PolicyWeights_t m_opponentPolicy;

		uintptr_t m_socket;
		uint16_t  m_boundPort;
		uint32_t  m_matchId;
		float     m_nextReloadCheckTime;
		uint64_t  m_lastPolicyMtime;
		int64_t   m_lastRadarSendUs;

		SkyhookRL::BotObsEntry_t m_pendingObs[SkyhookRL::kMaxBotsPerPacket];
		int                      m_pendingObsCount;
	};
}

extern SkyhookBots::CBotRLBridge g_BotRLBridge;

#endif // SKYHOOK_BOT_RL_H
