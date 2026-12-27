//=============================================================================//
//
// Purpose: Skyhook Bot Manager — Utility AI brain, Cover-Peek controller,
//          Squad Threat Sharing, Lifecycle, Autofill, Rich Debug Overlays, & API
//
//=============================================================================//
#ifndef SKYHOOK_BOT_MANAGER_H
#define SKYHOOK_BOT_MANAGER_H
#pragma once

#include "bot_defs.h"
#include "bot_navigator.h"
#include "bot_rl.h"

class CPlayer;

extern ConVar bot_ai_enable;
extern ConVar bot_difficulty;
extern ConVar bot_autofill;
extern ConVar bot_backfill_kick;
extern ConVar bot_name_prefix;
extern ConVar bot_allow_combat;
extern ConVar bot_debug_draw;
extern ConVar bot_debug_filter_id;
extern ConVar bot_debug_draw_nav;
extern ConVar bot_debug_draw_combat;
extern ConVar bot_debug_draw_brain;

namespace SkyhookBots
{
	// Virtual Squad Leader Blackboard (Killzone / Halo GDC architecture):
	// Coordinates focus-fire, cracked-shield 3-man swings, and crossfire roles per squad!
	struct BotSquadBrain_t
	{
		int      focusTargetEdict   = -1;
		int      crackedTargetEdict = -1;
		float    crackedExpireTime  = 0.0f;
		Vector3D focusPos           = Vector3D(0.0f, 0.0f, 0.0f);
		float    lastUpdateTime     = -10.0f;
	};

	class CBotManager
	{
	public:
		CBotManager();

		// Server lifecycle hooks
		void OnLevelInit();
		void OnServerFrame();

		// Per-tick CUserCmd synthesis for a single bot (called from Physics_RunBotSimulation)
		void RunBotCommand(CPlayer* pPlayer);

		// Spawning & backfill management
		int  SpawnBots(int count, int forcedTeam, bool fromConsoleThread);
		void KickAllBots();
		bool KickOneBotForHuman();
		void TriggerImmediateAutofill() { m_nextAutofillTime = 0.0f; }

		// Navigation KPI telemetry & persistent map road-graph cache
		void PrintNavMetrics() const;
		void ResetNavMetrics();
		void SaveNavCache();

		// Squirrel bridge API
		int  GetBotGoal(const CPlayer* pPlayer) const;
		int  GetTargetEntIndex(const CPlayer* pPlayer) const;
		bool HasTargetLOS(const CPlayer* pPlayer) const;
		bool DidLastPathFail(const CPlayer* pPlayer) const;
		bool IsInCover(const CPlayer* pPlayer) const;
		bool FindCoverPointForScript(const CPlayer* pPlayer, const Vector3D& threatPos, Vector3D& outCoverPos) const;
		void SetDebugLabel(const CPlayer* pPlayer, const char* label);
		void SetSquadRole(const CPlayer* pPlayer, int roleIndex);
		void SetMeleeOnly(const CPlayer* pPlayer, bool meleeOnly);
		void SetScriptOrder(const CPlayer* pPlayer, BotGoalType_e goalType, const Vector3D& targetPos,
			float durationSec, int extraButtons, bool hasLookTarget = false, const Vector3D& lookTarget = Vector3D(0, 0, 0));
		void ClearScriptOrder(const CPlayer* pPlayer);
		void NotifyDamaged(const CPlayer* pBot, const CPlayer* pAttacker, float damage);
		void PressButton(const CPlayer* pPlayer, int buttonMask, float durationSec);
		void SelectWeaponSlot(const CPlayer* pPlayer, WeaponInventorySlot_t slot, float durationSec = 0.25f);
		void SetRingState(const Vector3D& center, float currentRadius, const Vector3D& nextCenter, float nextRadius, bool closing);
		void SetInfiniteAmmo(bool enabled);
		void SetArenaBounds(bool enabled, const Vector3D& center, float radius);
		void AddPathExclusionZone(const Vector3D& center, float radius, float durationSec = 15.0f);
		void RemovePathExclusionZone(const Vector3D& center, float radius);

	private:
		BotState_t* GetOrCreateState(const CPlayer* pPlayer, float curTime);
		const BotState_t* GetState(const CPlayer* pPlayer) const;

		BotGoalType_e EvaluateUtilityGoal(CPlayer* pBot, BotState_t& state, CPlayer* pTarget,
			float curTime, Vector3D& outGoalPos, bool& outHasGoalPos,
			const SkyhookRL::BotActEntry_t* pRLAct = nullptr);

		void ShareThreatWithSquad(CPlayer* pSpotter, CPlayer* pEnemy, float curTime);
		void DrawDebugOverlay(CPlayer* pBot, const BotState_t& state, CPlayer* pTarget, int dbgLevel, bool isFocusedBot) const;
		int  ResolveFocusedDebugBotEdict() const;
		int  PickNextBotTeam() const;
		void GenerateBotName(char* outBuf, size_t bufSize);

	private:
		CBotNavigator    m_navigator;
		BotState_t       m_states[kMaxBotSlots];
		BotSquadBrain_t  m_squadBrains[64];
		BotRingState_t   m_ring;
		BotArenaBounds_t m_arena;
		BotHazardZone_t  m_hazardZones[kMaxHazardZones];
		bool             m_infiniteAmmo;

		int   m_thinkCursor;
		int   m_thinkBudgetRemaining;
		int   m_lastTickCount;
		int   m_nameCursor;
		float m_nextAutofillTime;
		float m_levelStartTime;
		char  m_activeMapName[64];
	};
}

extern SkyhookBots::CBotManager g_BotManager;

#endif // SKYHOOK_BOT_MANAGER_H
