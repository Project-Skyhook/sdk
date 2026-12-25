//=============================================================================//
//
// Purpose: Skyhook Bot Manager — Utility AI brain, lifecycle, autofill, & API
//
//=============================================================================//
#include "core/stdafx.h"
#include "bot_manager.h"
#include "bot_combat.h"

#include "tier1/cvar.h"
#include "tier1/cmd.h"
#include "engine/server/server.h"
#include "engine/host_state.h"
#include "engine/debugoverlay.h"
#include "game/shared/shareddefs.h"
#include "game/shared/usercmd.h"
#include "game/server/player.h"
#include "game/server/movehelper_server.h"
#include "game/server/gameinterface.h"
#include "game/server/util_server.h"
#include "game/server/r1/weapon_x.h"

#include <cmath>
#include <cstdlib>

ConVar bot_ai_enable("bot_ai_enable", "1", FCVAR_RELEASE, "Enable Skyhook C++ AI brain for fake-client bots (0=null cmds, 1=active AI).");
ConVar bot_difficulty("bot_difficulty", "0.5", FCVAR_RELEASE, "Bot combat skill difficulty (0.0=Easy, 0.5=Medium, 0.75=Hard, 1.0=Master).", true, 0.0f, true, 1.0f);
ConVar bot_autofill("bot_autofill", "0", FCVAR_RELEASE, "Target total player count (humans + bots) to maintain automatically on live maps (0=off).", true, 0.0f, true, 60.0f);
ConVar bot_backfill_kick("bot_backfill_kick", "1", FCVAR_RELEASE, "Automatically kick a bot to free a slot when a real player connects to a full server.");
ConVar bot_name_prefix("bot_name_prefix", "", FCVAR_RELEASE, "Optional prefix prepended to generated bot names (e.g. 'Bot_').");
ConVar bot_allow_combat("bot_allow_combat", "1", FCVAR_RELEASE, "Allow bots to acquire targets and fire weapons.");
ConVar bot_debug_draw("bot_debug_draw", "0", FCVAR_RELEASE, "Draw 3D NavMesh paths, aim lines, and Utility AI state for bots.");
static ConVar bot_think_budget("bot_think_budget", "6", FCVAR_RELEASE, "Max bots running expensive NavMesh/LOS scans per server tick.", true, 1.0f, true, 60.0f);

namespace
{
	static const char* const kBotNamePool[] =
	{
		"ApexStrider", "Kestrel", "Valkyr99", "DriftKing", "NyxShadow", "Maverick",
		"Solstice", "CobaltFox", "Ironclad", "Zephyr", "Specter42", "RiftRunner",
		"Vanguard", "Outlaw_7", "Kodiak", "CrimsonAce", "PulseWave", "NovaStrike",
		"Hyperion", "Tempest", "Atlas_X", "Cipher", "Helios", "OnyxWolf",
		"Sovereign", "Vector", "Raptor", "Equinox", "Phantom", "Sentinel",
		"Vortex", "Catalyst", "Aegis", "MirageFan", "Stratos", "Mercenary",
		"TitanfallVet", "WingmanMain", "KraberGod", "DropShock", "HotDropper", "RingChaser",
		"ArcStar", "ShieldCell", "EvoGrinder", "JumpPad", "PhaseShift", "StimPilot",
		"SkyhookPro", "Frontier", "IMC_Scout", "Militia01", "Cooper7274", "BT_Bravo",
		"ApexPred", "SkullTown", "BunkerKing", "Airbase", "Repulsor", "Thunderdome"
	};

	const char* GoalTypeToString(SkyhookBots::BotGoalType_e g)
	{
		switch (g)
		{
		case SkyhookBots::BOT_GOAL_ROAM:          return "ROAM";
		case SkyhookBots::BOT_GOAL_COMBAT:        return "COMBAT";
		case SkyhookBots::BOT_GOAL_LOOT:          return "LOOT";
		case SkyhookBots::BOT_GOAL_HEAL:          return "HEAL";
		case SkyhookBots::BOT_GOAL_RING_ROTATE:   return "RING";
		case SkyhookBots::BOT_GOAL_REVIVE:        return "REVIVE";
		case SkyhookBots::BOT_GOAL_SKYDIVE:       return "SKYDIVE";
		case SkyhookBots::BOT_GOAL_FOLLOW_LEADER: return "FOLLOW";
		case SkyhookBots::BOT_GOAL_OBJECTIVE:     return "OBJ";
		default:                                  return "IDLE";
		}
	}

	bool IsLiveGameMap()
	{
		if (!g_pServer || !g_pServer->IsActive() || !g_pHostState)
			return false;
		if (!g_pHostState->m_levelName[0])
			return false;
		return V_stricmp(g_pHostState->m_levelName, "mp_lobby") != 0;
	}
}

namespace SkyhookBots
{
	CBotManager::CBotManager()
		: m_thinkCursor(0)
		, m_thinkBudgetRemaining(6)
		, m_lastTickCount(-1)
		, m_nameCursor(0)
		, m_nextAutofillTime(0.0f)
		, m_levelStartTime(0.0f)
	{
	}

	void CBotManager::OnLevelInit()
	{
		m_navigator.Reset();
		for (int i = 0; i < kMaxBotSlots; ++i)
			m_states[i] = BotState_t{};

		m_ring = BotRingState_t{};
		m_thinkCursor = 0;
		m_lastTickCount = -1;
		m_levelStartTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		m_nextAutofillTime = m_levelStartTime + 3.0f;
	}

	BotState_t* CBotManager::GetOrCreateState(const CPlayer* pPlayer, float curTime)
	{
		if (!pPlayer)
			return nullptr;

		const int edict = pPlayer->GetEdict();
		if (edict <= 0 || edict >= kMaxBotSlots)
			return nullptr;

		BotState_t& st = m_states[edict];
		if (!st.active || st.edict != edict)
		{
			st.Reset(edict, curTime);
			st.lastProgressPos = pPlayer->GetAbsOrigin();
		}
		return &st;
	}

	const BotState_t* CBotManager::GetState(const CPlayer* pPlayer) const
	{
		if (!pPlayer)
			return nullptr;

		const int edict = pPlayer->GetEdict();
		if (edict <= 0 || edict >= kMaxBotSlots)
			return nullptr;

		const BotState_t& st = m_states[edict];
		return (st.active && st.edict == edict) ? &st : nullptr;
	}

	int CBotManager::PickNextBotTeam() const
	{
		if (!g_pServer || !gpGlobals)
			return 2;

		const int maxTeams = static_cast<int>(g_pServer->GetMaxTeams());
		const int maxClients = gpGlobals->maxClients;

		// For team modes (2..30 teams), pick the team with the fewest players starting from team 2
		const int numTeams = (maxTeams >= 2 && maxTeams <= 30) ? maxTeams : 20;
		int teamCounts[64] = {};
		const int firstTeam = 2;
		const int lastTeam = firstTeam + numTeams - 1;

		for (int i = 1; i <= maxClients; ++i)
		{
			CPlayer* p = UTIL_PlayerByIndex(i);
			if (p && p->IsConnected())
			{
				const int t = p->GetTeamNum();
				if (t >= firstTeam && t <= lastTeam && t < 64)
					teamCounts[t]++;
			}
		}

		// Prefer filling partial squads (< maxPerTeam) before opening new teams, or lowest team count
		const int squadCap = (numTeams > 0) ? (std::max)(1, maxClients / numTeams) : 3;
		int bestTeam = firstTeam;
		int bestCount = 9999;

		for (int t = firstTeam; t <= lastTeam && t < 64; ++t)
		{
			if (teamCounts[t] < squadCap && teamCounts[t] < bestCount)
			{
				bestCount = teamCounts[t];
				bestTeam = t;
			}
		}

		if (bestCount == 9999)
		{
			// All teams at cap — pick absolute minimum
			for (int t = firstTeam; t <= lastTeam && t < 64; ++t)
			{
				if (teamCounts[t] < bestCount)
				{
					bestCount = teamCounts[t];
					bestTeam = t;
				}
			}
		}

		return bestTeam;
	}

	void CBotManager::GenerateBotName(char* outBuf, size_t bufSize)
	{
		const int poolCount = static_cast<int>(sizeof(kBotNamePool) / sizeof(kBotNamePool[0]));
		const int idx = m_nameCursor++;
		const char* baseName = kBotNamePool[idx % poolCount];
		const char* prefix = bot_name_prefix.GetString();

		if (idx >= poolCount)
		{
			if (prefix && prefix[0])
				V_snprintf(outBuf, bufSize, "%s%s_%d", prefix, baseName, (idx / poolCount) + 1);
			else
				V_snprintf(outBuf, bufSize, "%s_%d", baseName, (idx / poolCount) + 1);
		}
		else
		{
			if (prefix && prefix[0])
				V_snprintf(outBuf, bufSize, "%s%s", prefix, baseName);
			else
				V_snprintf(outBuf, bufSize, "%s", baseName);
		}
	}

	int CBotManager::SpawnBots(int count, int forcedTeam, bool fromConsoleThread)
	{
		if (!g_pServer || !g_pServer->IsActive() || !g_pEngineServer || !g_pServerGameClients || !g_ServerGlobalVariables)
			return 0;

		if (count <= 0)
			return 0;

		if (fromConsoleThread)
			ThreadJoinServerJob();

		int spawned = 0;
		const int maxClients = g_ServerGlobalVariables->maxClients;

		for (int i = 0; i < count; ++i)
		{
			if (g_pServer->GetNumClients() >= maxClients)
				break;

			char botName[64];
			GenerateBotName(botName, sizeof(botName));
			const int team = (forcedTeam > 0) ? forcedTeam : PickNextBotTeam();

			const edict_t handle = g_pEngineServer->CreateFakeClient(botName, team);
			if (handle <= 0)
				break;

			g_pServerGameClients->ClientFullyConnect(handle, false);
			if (handle < kMaxBotSlots)
				m_states[handle].Reset(handle, gpGlobals ? gpGlobals->curTime : 0.0f);

			++spawned;
		}

		if (spawned > 0)
		{
			Msg(eDLL_T::SERVER, "[SkyhookBots] Spawned %d bot(s) (total bots: %d, players: %d/%d)\n",
				spawned, g_pServer->GetNumFakeClients(), g_pServer->GetNumClients(), maxClients);
		}

		return spawned;
	}

	void CBotManager::KickAllBots()
	{
		if (!g_pServer || !g_pServer->IsActive())
			return;

		int kicked = 0;
		const int maxClients = g_pServer->GetMaxClients();
		for (int i = 0; i < maxClients; ++i)
		{
			CClient* const pClient = g_pServer->GetClient(i);
			if (pClient && pClient->IsConnected() && pClient->IsFakeClient())
			{
				const int edict = pClient->GetHandle();
				if (edict > 0 && edict < kMaxBotSlots)
					m_states[edict].active = false;

				pClient->Disconnect(REP_REMOVE_ONLY, "Kicked all bots");
				++kicked;
			}
		}

		if (kicked > 0)
			Msg(eDLL_T::SERVER, "[SkyhookBots] Kicked %d bot(s)\n", kicked);
	}

	bool CBotManager::KickOneBotForHuman()
	{
		if (!bot_backfill_kick.GetBool() || !g_pServer || !g_pServer->IsActive())
			return false;

		const int maxClients = g_pServer->GetMaxClients();
		if (g_pServer->GetNumClients() < maxClients)
			return false;

		// Prefer kicking a dead or roaming bot first so active duels aren't interrupted
		CClient* pVictim = nullptr;
		int bestPriority = -1;

		for (int i = 0; i < maxClients; ++i)
		{
			CClient* const pClient = g_pServer->GetClient(i);
			if (!pClient || !pClient->IsConnected() || !pClient->IsFakeClient())
				continue;

			int priority = 1;
			CPlayer* pPlayer = UTIL_PlayerByIndex(pClient->GetHandle());
			if (!pPlayer || !pPlayer->IsAlive())
				priority = 3;
			else if (const BotState_t* st = GetState(pPlayer); st && st->currentGoal != BOT_GOAL_COMBAT)
				priority = 2;

			if (priority > bestPriority)
			{
				bestPriority = priority;
				pVictim = pClient;
				if (priority == 3)
					break;
			}
		}

		if (!pVictim)
			return false;

		const int edict = pVictim->GetHandle();
		if (edict > 0 && edict < kMaxBotSlots)
			m_states[edict].active = false;

		pVictim->Disconnect(REP_REMOVE_ONLY, "Making room for human player");
		return true;
	}

	void CBotManager::OnServerFrame()
	{
		if (!IsLiveGameMap() || !gpGlobals || !g_ServerGlobalVariables)
			return;

		const float curTime = gpGlobals->curTime;
		const int targetTotal = bot_autofill.GetInt();

		// Staggered autofill: spawn 1 bot every 0.20s after initial 3s grace window
		if (targetTotal > 0 && curTime >= m_nextAutofillTime)
		{
			const int cap = (std::min)(targetTotal, g_ServerGlobalVariables->maxClients);
			const int currentClients = g_pServer->GetNumClients();
			const int currentHumans = g_pServer->GetNumHumanPlayers();

			// Only autofill once at least 1 human is in (or on dedicated server immediately)
			const bool shouldFill = g_pServer->IsDedicated() || (currentHumans > 0);
			if (shouldFill && currentClients < cap)
			{
				SpawnBots(1, 0, false);
				m_nextAutofillTime = curTime + 0.20f;
			}
			else if (currentClients > cap && g_pServer->GetNumFakeClients() > 0)
			{
				// Trim excess bots if bot_autofill was lowered dynamically
				for (int i = 0; i < g_pServer->GetMaxClients(); ++i)
				{
					CClient* pClient = g_pServer->GetClient(i);
					if (pClient && pClient->IsConnected() && pClient->IsFakeClient())
					{
						pClient->Disconnect(REP_REMOVE_ONLY, "Bot autofill trimmed");
						break;
					}
				}
				m_nextAutofillTime = curTime + 0.25f;
			}
			else
			{
				m_nextAutofillTime = curTime + 1.0f;
			}
		}
	}

	BotGoalType_e CBotManager::EvaluateUtilityGoal(CPlayer* pBot, BotState_t& state, CPlayer* pTarget,
		float curTime, Vector3D& outGoalPos, bool& outHasGoalPos)
	{
		outHasGoalPos = false;
		const Vector3D origin = pBot->GetAbsOrigin();

		// 1. Skydiving always takes top priority
		if (pBot->IsSkydiving())
		{
			if (state.scriptOrder.goalType == BOT_GOAL_SKYDIVE && curTime < state.scriptOrder.expireTime)
			{
				outGoalPos = state.scriptOrder.targetPos;
				outHasGoalPos = true;
			}
			return BOT_GOAL_SKYDIVE;
		}

		// Score competing utility actions
		BotGoalType_e bestGoal = BOT_GOAL_ROAM;
		float bestScore = 10.0f;
		Vector3D bestPos = origin;
		bool bestHasPos = false;

		auto consider = [&](BotGoalType_e g, float score, const Vector3D& pos, bool hasPos)
		{
			// Small hysteresis bonus for keeping current goal to prevent thrashing
			if (g == state.currentGoal && curTime < state.goalCommitUntil)
				score += 8.0f;
			if (score > bestScore)
			{
				bestScore = score;
				bestGoal = g;
				bestPos = pos;
				bestHasPos = hasPos;
			}
		};

		// 2. Script-driven Survival / Mode orders (Heal, Revive, Loot, Objective, Ring, Skydive)
		const bool hasScriptOrder = (state.scriptOrder.goalType != BOT_GOAL_NONE && curTime < state.scriptOrder.expireTime);
		if (hasScriptOrder)
		{
			float scriptScore = 50.0f;
			switch (state.scriptOrder.goalType)
			{
			case BOT_GOAL_HEAL:
				scriptScore = (pBot->GetHealth() < 55) ? 92.0f : 72.0f;
				break;
			case BOT_GOAL_REVIVE:
				scriptScore = state.hasTargetLOS ? 40.0f : 86.0f;
				break;
			case BOT_GOAL_RING_ROTATE:
				scriptScore = 82.0f;
				break;
			case BOT_GOAL_LOOT:
				scriptScore = CBotCombat::HasAnyLoadedWeapon(pBot) ? 58.0f : 88.0f;
				break;
			case BOT_GOAL_OBJECTIVE:
				scriptScore = 66.0f;
				break;
			case BOT_GOAL_FOLLOW_LEADER:
				scriptScore = 44.0f;
				break;
			default:
				scriptScore = 55.0f;
				break;
			}
			consider(state.scriptOrder.goalType, scriptScore, state.scriptOrder.targetPos, true);
		}

		// 3. Built-in C++ Ring safety awareness (even if script hasn't pushed a rotate order yet)
		if (m_ring.valid && m_ring.currentRadius > 100.0f)
		{
			const float dx = origin.x - m_ring.center.x;
			const float dy = origin.y - m_ring.center.y;
			const float distFromCenter = sqrtf(dx * dx + dy * dy);
			const float safeRadius = (m_ring.nextRadius > 50.0f) ? m_ring.nextRadius : m_ring.currentRadius;
			const Vector3D safeCenter = (m_ring.nextRadius > 50.0f) ? m_ring.nextCenter : m_ring.center;

			const float ndx = origin.x - safeCenter.x;
			const float ndy = origin.y - safeCenter.y;
			const float distFromNext = sqrtf(ndx * ndx + ndy * ndy);

			if (distFromCenter > m_ring.currentRadius * 0.96f)
			{
				consider(BOT_GOAL_RING_ROTATE, 95.0f, safeCenter, true);
			}
			else if (m_ring.closing && distFromNext > safeRadius * 0.90f)
			{
				consider(BOT_GOAL_RING_ROTATE, 78.0f, safeCenter, true);
			}
		}

		// 4. Combat utility
		if (bot_allow_combat.GetBool() && pTarget && !pBot->IsDowned())
		{
			const float dist = (pTarget->GetAbsOrigin() - origin).Length();
			const bool armed = CBotCombat::HasAnyLoadedWeapon(pBot);
			float combatScore = 0.0f;

			if (state.hasTargetLOS)
				combatScore = armed ? 90.0f : ((dist < 220.0f) ? 75.0f : 35.0f);
			else
				combatScore = armed ? 68.0f : 20.0f;

			// Close threats override looting/roaming
			if (dist < 450.0f && armed)
				combatScore += 15.0f;

			// If badly hurt and we have a heal order, allow retreat/heal to beat distant fights
			const int totalHP = pBot->GetHealth() + pBot->GetShieldHealth();
			if (totalHP < 60 && dist > 600.0f)
				combatScore -= 25.0f;

			consider(BOT_GOAL_COMBAT, combatScore, state.lastKnownTargetPos, true);
		}

		// 5. Squad Cohesion: follow closest living human teammate (or squad leader) when idle
		CPlayer* pLeader = nullptr;
		float bestLeaderDist = 1e9f;
		const int myTeam = pBot->GetTeamNum();
		const int maxClients = g_ServerGlobalVariables ? g_ServerGlobalVariables->maxClients : 0;

		for (int i = 1; i <= maxClients; ++i)
		{
			CPlayer* pMate = UTIL_PlayerByIndex(i);
			if (!pMate || pMate == pBot || !pMate->IsConnected() || !pMate->IsAlive() || pMate->IsDowned())
				continue;
			if (pMate->GetTeamNum() != myTeam || myTeam <= 0)
				continue;
			if (pMate->IsSkydiving())
				continue;

			// Prefer human teammates as squad leader
			const float d = (pMate->GetAbsOrigin() - origin).Length();
			const float effectiveDist = pMate->IsBot() ? (d + 4000.0f) : d;
			if (effectiveDist < bestLeaderDist)
			{
				bestLeaderDist = effectiveDist;
				pLeader = pMate;
			}
		}

		if (pLeader)
		{
			const float leaderDist = (pLeader->GetAbsOrigin() - origin).Length();
			if (leaderDist > 520.0f && leaderDist < 6500.0f)
			{
				consider(BOT_GOAL_FOLLOW_LEADER, 42.0f, pLeader->GetAbsOrigin(), true);
			}
		}

		// 6. Default Roam / Patrol
		if (!state.hasRoamTarget || curTime >= state.nextRoamPickTime || (state.roamTarget - origin).Length() < 120.0f)
		{
			Vector3D newPt{};
			if (m_navigator.FindRandomReachablePoint(origin, 450.0f, 1800.0f, newPt))
			{
				state.roamTarget = newPt;
				state.hasRoamTarget = true;
			}
			else if (m_ring.valid && m_ring.currentRadius > 100.0f)
			{
				state.roamTarget = m_ring.center;
				state.hasRoamTarget = true;
			}
			state.nextRoamPickTime = curTime + 8.0f + state.rngSeed * 5.0f;
		}
		if (state.hasRoamTarget)
		{
			consider(BOT_GOAL_ROAM, 15.0f, state.roamTarget, true);
		}

		if (bestGoal != state.currentGoal)
		{
			state.currentGoal = bestGoal;
			state.goalCommitUntil = curTime + 0.65f;
		}

		outGoalPos = bestPos;
		outHasGoalPos = bestHasPos;
		return bestGoal;
	}

	void CBotManager::RunBotCommand(CPlayer* pPlayer)
	{
		if (!pPlayer || !gpGlobals)
			return;

		if (!bot_ai_enable.GetBool() || !IsLiveGameMap())
		{
			pPlayer->RunNullCommand();
			return;
		}

		const float curTime = gpGlobals->curTime;
		const float dt = (gpGlobals->frameTime > 0.0001f) ? gpGlobals->frameTime : TICK_INTERVAL;

		// Reset per-tick expensive scan budget once each server tick
		if (gpGlobals->tickCount != m_lastTickCount)
		{
			m_lastTickCount = gpGlobals->tickCount;
			m_thinkBudgetRemaining = bot_think_budget.GetInt();
		}

		BotState_t* const pState = GetOrCreateState(pPlayer, curTime);
		if (!pState)
		{
			pPlayer->RunNullCommand();
			return;
		}
		BotState_t& state = *pState;

		if (!state.anglesInitialized)
		{
			pPlayer->EyeAngles(&state.viewAngles);
			state.anglesInitialized = true;
		}

		CUserCmd cmd;
		cmd.command_number = state.commandNumber++;
		cmd.tick_count = gpGlobals->tickCount;
		cmd.frametime = dt;
		cmd.command_time = curTime;

		// Dead / spectating bots send idle commands
		if (!pPlayer->IsAlive())
		{
			cmd.viewangles = state.viewAngles;
			pPlayer->SetTimeBase(curTime);
			MoveHelperServer()->SetHost(pPlayer);
			pPlayer->PlayerRunCommand(&cmd, MoveHelperServer());
			pPlayer->SetLastUserCommand(&cmd);
			MoveHelperServer()->SetHost(nullptr);
			return;
		}

		const float effectiveDiff = Clamp(bot_difficulty.GetFloat() + state.personalityOffset, 0.0f, 1.0f);
		const BotDifficultyProfile_t diff = BuildDifficultyProfile(effectiveDiff);

		bool canSpendBudget = false;
		if (m_thinkBudgetRemaining > 0 && curTime >= state.nextBrainEvalTime)
		{
			canSpendBudget = true;
			--m_thinkBudgetRemaining;
			state.nextBrainEvalTime = curTime + 0.12f;
		}

		// Perception: find best enemy target
		CPlayer* pTarget = nullptr;
		if (bot_allow_combat.GetBool() && !pPlayer->IsDowned() && !pPlayer->IsSkydiving())
		{
			pTarget = CBotCombat::UpdateTargetSelection(pPlayer, state, canSpendBudget, curTime);
		}

		// Downed bots crawl toward nearest living teammate and hold knockdown shield (ADS)
		float forwardMove = 0.0f;
		float sideMove = 0.0f;
		int buttons = 0;
		QAngle desiredAngles = state.viewAngles;
		WeaponInventorySlot_t weaponSelect = WEAPON_INVENTORY_SLOT_INVALID;

		if (pPlayer->IsDowned())
		{
			if (pTarget)
			{
				desiredAngles = VectorToAngles(CBotCombat::GetEyePosition(pTarget) - CBotCombat::GetEyePosition(pPlayer));
				buttons |= BOT_IN_ZOOM; // Raise knockdown shield toward enemy
			}
			forwardMove = -0.6f;
			buttons |= BOT_IN_BACK;
		}
		else
		{
			Vector3D goalPos(0.0f, 0.0f, 0.0f);
			bool hasGoalPos = false;
			const BotGoalType_e goal = EvaluateUtilityGoal(pPlayer, state, pTarget, curTime, goalPos, hasGoalPos);
			state.goalPos = goalPos;
			state.hasGoalPos = hasGoalPos;

			if (goal == BOT_GOAL_SKYDIVE)
			{
				// Steer smoothly toward drop target during skydive
				if (hasGoalPos)
				{
					const Vector3D delta = goalPos - pPlayer->GetAbsOrigin();
					const float horiz = sqrtf(delta.x * delta.x + delta.y * delta.y);
					const float pitch = (horiz > 2200.0f) ? 18.0f : ((horiz > 600.0f) ? 38.0f : 65.0f);
					const float yaw = atan2f(delta.y, delta.x) * (180.0f / 3.14159265f);
					desiredAngles = QAngle(pitch, NormalizeAngle(yaw), 0.0f);
					forwardMove = 1.0f;
					buttons |= BOT_IN_FORWARD;
				}
			}
			else if (goal == BOT_GOAL_COMBAT && pTarget)
			{
				if (state.hasTargetLOS)
				{
					// Active firefight: aim, strafe, shoot, reload, ADS
					CBotCombat::UpdateCombatInputs(pPlayer, pTarget, state, diff, curTime, dt,
						desiredAngles, forwardMove, sideMove, buttons, weaponSelect);
				}
				else
				{
					// Pursue enemy along NavMesh toward last known position while keeping crosshair ready
					QAngle moveLook{};
					m_navigator.UpdateLocomotion(pPlayer, state, state.lastKnownTargetPos, 90.0f, true,
						canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook);
					desiredAngles = VectorToAngles((state.lastKnownTargetPos + Vector3D(0.0f, 0.0f, 48.0f)) - CBotCombat::GetEyePosition(pPlayer));
				}
			}
			else if (goal == BOT_GOAL_HEAL)
			{
				// Duck/move gently behind cover while consumable runs
				if (hasGoalPos)
				{
					QAngle moveLook{};
					const bool arrived = m_navigator.UpdateLocomotion(pPlayer, state, goalPos, 85.0f, true,
						canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook);
					desiredAngles = moveLook;
					if (arrived)
						buttons |= BOT_IN_DUCK;
				}
				else
				{
					buttons |= BOT_IN_DUCK;
				}
			}
			else if (goal == BOT_GOAL_REVIVE)
			{
				if (hasGoalPos)
				{
					QAngle moveLook{};
					const bool arrived = m_navigator.UpdateLocomotion(pPlayer, state, goalPos, 85.0f, true,
						canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook);
					desiredAngles = VectorToAngles((goalPos + Vector3D(0.0f, 0.0f, 20.0f)) - CBotCombat::GetEyePosition(pPlayer));
					if (arrived)
					{
						forwardMove = 0.0f;
						sideMove = 0.0f;
						buttons |= BOT_IN_USE | BOT_IN_DUCK;
					}
				}
			}
			else
			{
				// LOOT, RING_ROTATE, OBJECTIVE, FOLLOW_LEADER, ROAM
				if (hasGoalPos)
				{
					const float arriveDist = (goal == BOT_GOAL_LOOT) ? 72.0f : 110.0f;
					QAngle moveLook{};
					const bool arrived = m_navigator.UpdateLocomotion(pPlayer, state, goalPos, arriveDist, true,
						canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook);
					desiredAngles = moveLook;

					if (arrived && goal == BOT_GOAL_LOOT)
					{
						desiredAngles = VectorToAngles((goalPos + Vector3D(0.0f, 0.0f, 18.0f)) - CBotCombat::GetEyePosition(pPlayer));
						buttons |= BOT_IN_USE;
					}
				}

				// While rotating/looting, still shoot back if an enemy steps directly into LOS
				if (pTarget && state.hasTargetLOS && CBotCombat::HasAnyLoadedWeapon(pPlayer))
				{
					float dummyFwd = 0.0f, dummySide = 0.0f;
					CBotCombat::UpdateCombatInputs(pPlayer, pTarget, state, diff, curTime, dt,
						desiredAngles, dummyFwd, dummySide, buttons, weaponSelect);
				}
			}
		}

		// Apply script-injected extra buttons & look/weapon overrides (abilities, doors, heals, loot interact)
		if (curTime < state.scriptOrder.expireTime)
		{
			buttons |= state.scriptOrder.extraButtons;
			if (state.scriptOrder.hasLookTarget)
				desiredAngles = VectorToAngles(state.scriptOrder.lookTarget - CBotCombat::GetEyePosition(pPlayer));
		}

		if (curTime < state.forcedButtonUntil)
			buttons |= state.forcedButtonMask;

		if (curTime < state.pendingWeaponUntil && state.pendingWeaponSlot != WEAPON_INVENTORY_SLOT_INVALID)
			weaponSelect = state.pendingWeaponSlot;

		// Smooth angular turn toward desired view angles (tickrate-independent degrees/sec)
		const float maxStep = diff.aimTurnSpeedDeg * dt;
		state.viewAngles.x = ApproachAngle(state.viewAngles.x, Clamp(desiredAngles.x, -85.0f, 85.0f), maxStep);
		state.viewAngles.y = ApproachAngle(state.viewAngles.y, desiredAngles.y, maxStep);
		state.viewAngles.z = 0.0f;

		// Populate synthetic CUserCmd
		cmd.viewangles = state.viewAngles;
		cmd.forwardmove = Clamp(forwardMove, -1.0f, 1.0f);
		cmd.sidemove = Clamp(sideMove, -1.0f, 1.0f);
		cmd.upmove = 0.0f;
		cmd.buttons = buttons;
		cmd.weaponSelect = weaponSelect;

		const float flOldFrameTime = gpGlobals->frameTime;
		const float flOldCurTime = gpGlobals->curTime;

		pPlayer->SetTimeBase(flOldCurTime);
		MoveHelperServer()->SetHost(pPlayer);

		pPlayer->PlayerRunCommand(&cmd, MoveHelperServer());
		pPlayer->SetLastUserCommand(&cmd);

		gpGlobals->frameTime = flOldFrameTime;
		gpGlobals->curTime = flOldCurTime;

		MoveHelperServer()->SetHost(nullptr);

		if (bot_debug_draw.GetBool())
			DrawDebugOverlay(pPlayer, state, pTarget);
	}

	void CBotManager::DrawDebugOverlay(CPlayer* pBot, const BotState_t& state, CPlayer* pTarget) const
	{
		if (!g_pDebugOverlay || !pBot)
			return;

		const float dur = (gpGlobals && gpGlobals->frameTime > 0.01f) ? (gpGlobals->frameTime * 1.5f) : 0.06f;
		const Vector3D eye = CBotCombat::GetEyePosition(pBot);

		// Draw active NavMesh path in cyan
		for (int i = state.currentWaypoint; i + 1 < state.waypointCount; ++i)
		{
			g_pDebugOverlay->AddLineOverlay(
				state.waypoints[i] + Vector3D(0, 0, 16),
				state.waypoints[i + 1] + Vector3D(0, 0, 16),
				40, 220, 255, false, dur);
		}

		// Draw target line (red = LOS, amber = last known)
		if (pTarget)
		{
			g_pDebugOverlay->AddLineOverlay(eye, CBotCombat::GetEyePosition(pTarget),
				state.hasTargetLOS ? 255 : 255, state.hasTargetLOS ? 40 : 180, 40, false, dur);
		}
	}

	//-------------------------------------------------------------------------
	// Squirrel Bridge API
	//-------------------------------------------------------------------------
	int CBotManager::GetBotGoal(const CPlayer* pPlayer) const
	{
		const BotState_t* st = GetState(pPlayer);
		return st ? static_cast<int>(st->currentGoal) : static_cast<int>(BOT_GOAL_NONE);
	}

	void CBotManager::SetScriptOrder(const CPlayer* pPlayer, BotGoalType_e goalType, const Vector3D& targetPos,
		float durationSec, int extraButtons, bool hasLookTarget, const Vector3D& lookTarget)
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		BotState_t* st = GetOrCreateState(pPlayer, curTime);
		if (!st)
			return;

		st->scriptOrder.goalType = goalType;
		st->scriptOrder.targetPos = targetPos;
		st->scriptOrder.expireTime = curTime + (std::max)(0.1f, durationSec);
		st->scriptOrder.extraButtons = extraButtons;
		st->scriptOrder.hasLookTarget = hasLookTarget;
		st->scriptOrder.lookTarget = lookTarget;
	}

	void CBotManager::ClearScriptOrder(const CPlayer* pPlayer)
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		BotState_t* st = GetOrCreateState(pPlayer, curTime);
		if (!st)
			return;
		st->scriptOrder = BotScriptOrder_t{};
	}

	void CBotManager::NotifyDamaged(const CPlayer* pBot, const CPlayer* pAttacker, float /*damage*/)
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		BotState_t* st = GetOrCreateState(pBot, curTime);
		if (!st || !pAttacker || pAttacker == pBot)
			return;

		st->lastAttackerEdict = pAttacker->GetEdict();
		st->lastDamagedTime = curTime;
		st->lastKnownTargetPos = pAttacker->GetAbsOrigin();
		st->nextTargetScanTime = curTime; // React immediately on next tick
	}

	void CBotManager::PressButton(const CPlayer* pPlayer, int buttonMask, float durationSec)
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		BotState_t* st = GetOrCreateState(pPlayer, curTime);
		if (!st)
			return;

		st->forcedButtonMask |= buttonMask;
		st->forcedButtonUntil = (std::max)(st->forcedButtonUntil, curTime + (std::max)(0.05f, durationSec));
	}

	void CBotManager::SelectWeaponSlot(const CPlayer* pPlayer, WeaponInventorySlot_t slot, float durationSec)
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		BotState_t* st = GetOrCreateState(pPlayer, curTime);
		if (!st)
			return;

		st->pendingWeaponSlot = slot;
		st->pendingWeaponUntil = curTime + (std::max)(0.05f, durationSec);
	}

	void CBotManager::SetRingState(const Vector3D& center, float currentRadius,
		const Vector3D& nextCenter, float nextRadius, bool closing)
	{
		m_ring.valid = (currentRadius > 0.0f);
		m_ring.center = center;
		m_ring.currentRadius = currentRadius;
		m_ring.nextCenter = nextCenter;
		m_ring.nextRadius = nextRadius;
		m_ring.closing = closing;
		m_ring.lastUpdateTime = gpGlobals ? gpGlobals->curTime : 0.0f;
	}
}

SkyhookBots::CBotManager g_BotManager;

//-----------------------------------------------------------------------------
// Console Commands: bot_add, bot_fill, kick_all_bots / bot_kick_all
//-----------------------------------------------------------------------------
static void CC_BotAdd_f(const CCommand& args)
{
	const int count = (args.ArgC() >= 2) ? clamp(atoi(args.Arg(1)), 1, 60) : 1;
	const int team = (args.ArgC() >= 3) ? atoi(args.Arg(2)) : 0;
	g_BotManager.SpawnBots(count, team, true);
}

static void CC_BotFill_f(const CCommand& args)
{
	if (args.ArgC() < 2)
	{
		Msg(eDLL_T::SERVER, "usage: bot_fill <target_total_players 0..60> (current: %d)\n", bot_autofill.GetInt());
		return;
	}
	const int target = clamp(atoi(args.Arg(1)), 0, 60);
	bot_autofill.SetValue(target);
	Msg(eDLL_T::SERVER, "[SkyhookBots] bot_autofill set to %d\n", target);
}

static void CC_KickAllBots_f(const CCommand& /*args*/)
{
	bot_autofill.SetValue(0);
	g_BotManager.KickAllBots();
}

static ConCommand bot_add("bot_add", CC_BotAdd_f, "Spawn N Skyhook AI bots: bot_add <count> [team]", FCVAR_RELEASE);
static ConCommand bot_fill("bot_fill", CC_BotFill_f, "Set automatic bot lobby fill target (0..60)", FCVAR_RELEASE);
static ConCommand kick_all_bots("kick_all_bots", CC_KickAllBots_f, "Remove all AI bots from the server", FCVAR_RELEASE);
static ConCommand bot_kick_all("bot_kick_all", CC_KickAllBots_f, "Remove all AI bots from the server", FCVAR_RELEASE);
