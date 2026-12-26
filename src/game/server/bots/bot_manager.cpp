//=============================================================================//
//
// Purpose: Skyhook Bot Manager — Utility AI brain, Cover-Peek controller,
//          Squad Threat Sharing, Lifecycle, Autofill, Rich Debug Overlays, & API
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
#include <algorithm>

static void OnBotDebugDrawChanged_f(IConVar* var, const char* /*pOldValue*/, float /*flOldValue*/, ChangeUserData_t /*pUserData*/)
{
	const ConVar* const pCvar = g_pCVar ? g_pCVar->FindVar(var->GetName()) : nullptr;
	if (pCvar && pCvar->GetInt() > 0)
	{
		if (ConVar* pTextOv = g_pCVar ? g_pCVar->FindVar("enable_debug_text_overlays") : nullptr)
			pTextOv->SetValue(1);
	}
}

ConVar bot_ai_enable("bot_ai_enable", "1", FCVAR_RELEASE, "Enable Skyhook C++ AI brain for fake-client bots (0=null cmds, 1=active AI).");
ConVar bot_difficulty("bot_difficulty", "0.55", FCVAR_RELEASE, "Bot combat skill difficulty (0.0=Easy, 0.5=Medium, 0.75=Hard, 1.0=Master).", true, 0.0f, true, 1.0f);
ConVar bot_autofill("bot_autofill", "0", FCVAR_RELEASE, "Target total player count (humans + bots) to maintain automatically on live maps (0=off).", true, 0.0f, true, 60.0f);
ConVar bot_backfill_kick("bot_backfill_kick", "1", FCVAR_RELEASE, "Automatically kick a bot to free a slot when a real player connects to a full server.");
ConVar bot_name_prefix("bot_name_prefix", "", FCVAR_RELEASE, "Optional prefix prepended to generated bot names (e.g. 'Bot_').");
ConVar bot_allow_combat("bot_allow_combat", "1", FCVAR_RELEASE, "Allow bots to acquire targets and fire weapons.");
ConVar bot_debug_draw("bot_debug_draw", "0", FCVAR_RELEASE, "Bot debug overlay level (0=off, 1=HUD+paths+LOS, 2=full feelers+cover+aim-arcs+scores, 3=level2+screen HUD+console).", true, 0.0f, true, 3.0f, OnBotDebugDrawChanged_f);
ConVar bot_debug_filter_id("bot_debug_filter_id", "-1", FCVAR_RELEASE, "Filter bot debug overlays (-1=all nearby bots, 0=auto-focus nearest bot to player, >0=specific edict).");
ConVar bot_debug_draw_nav("bot_debug_draw_nav", "1", FCVAR_RELEASE, "Draw bot NavMesh paths, jump links, steering feelers, and stuck breadcrumbs.");
ConVar bot_debug_draw_combat("bot_debug_draw_combat", "1", FCVAR_RELEASE, "Draw bot target LOS, lead prediction, polar aim-arc ring, and cover/peek markers.");
ConVar bot_debug_draw_brain("bot_debug_draw_brain", "1", FCVAR_RELEASE, "Draw floating overhead brain state, task, weapon, and utility scores.");
static ConVar bot_think_budget("bot_think_budget", "16", FCVAR_RELEASE, "Max bots running expensive NavMesh/LOS scans per server tick.", true, 1.0f, true, 60.0f);
static ConVar bot_autofill_batch("bot_autofill_batch", "8", FCVAR_RELEASE, "Max bots spawned per autofill burst.", true, 1.0f, true, 60.0f);
static ConVar bot_autofill_interval("bot_autofill_interval", "0.05", FCVAR_RELEASE, "Seconds between autofill spawn bursts.", true, 0.0f, true, 5.0f);

// AutoPlayer Brain, Difficulty, Squad, & Toggle ConVars (retail r5-270)
ConVar autoplayer_difficulty_min("autoplayer_difficulty_min", "0.001", FCVAR_RELEASE, "Minimum effective difficulty for AutoPlayer bots (0..1).", true, 0.0f, true, 1.0f);
ConVar autoplayer_difficulty_max("autoplayer_difficulty_max", "1.0", FCVAR_RELEASE, "Maximum effective difficulty for AutoPlayer bots (0..1).", true, 0.0f, true, 1.0f);
ConVar autoplayer_difficulty_offset("autoplayer_difficulty_offset", "0.0", FCVAR_RELEASE, "Global offset applied to AutoPlayer difficulty (-1..1).", true, -1.0f, true, 1.0f);
ConVar autoplayer_max_distance_from_leader("autoplayer_max_distance_from_leader", "4724.41", FCVAR_RELEASE, "Max distance (units, ~120m) a bot drifts from its squad leader before regrouping.");
ConVar autoplayer_teammate_regroup_offset_angle("autoplayer_teammate_regroup_offset_angle", "55.0", FCVAR_RELEASE, "Formation flank angle (degrees) around squad leader when regrouping.");
ConVar autoplayer_teammate_regroup_offset_dist("autoplayer_teammate_regroup_offset_dist", "210.0", FCVAR_RELEASE, "Formation offset distance (units) around squad leader when regrouping.");
ConVar autoplayer_safe_revival_dist("autoplayer_safe_revival_dist", "100.0", FCVAR_RELEASE, "Safe enemy distance in meters before attempting a teammate revive.");
ConVar autoplayer_human_revive_urgent("autoplayer_human_revive_urgent", "1", FCVAR_RELEASE, "Prioritize reviving downed human squadmates over normal combat/looting.");
ConVar autoplayer_pings("autoplayer_pings", "1", FCVAR_RELEASE, "Allow AutoPlayer bots to send tactical enemy/downed pings.");
ConVar autoplayer_suppress_autocombat("autoplayer_suppress_autocombat", "0", FCVAR_RELEASE, "Suppress autonomous AutoPlayer combat when set to 1.");
ConVar autoplayer_suppress_autohealing("autoplayer_suppress_autohealing", "0", FCVAR_RELEASE, "Suppress autonomous AutoPlayer healing when set to 1.");
ConVar autoplayer_disable_abilities("autoplayer_disable_abilities", "0", FCVAR_RELEASE, "Disable AutoPlayer tactical/ultimate ability usage when set to 1.");

namespace
{
	constexpr float kPi = 3.14159265358979323846f;
	constexpr float kDegToRad = kPi / 180.0f;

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

	const char* PeekStateToString(SkyhookBots::BotPeekState_e p)
	{
		switch (p)
		{
		case SkyhookBots::PEEK_MOVE_TO_COVER: return "TO_COVER";
		case SkyhookBots::PEEK_HOLDING_COVER: return "IN_COVER";
		case SkyhookBots::PEEK_PEEKING_OUT:   return "PEEK_OUT";
		default:                              return "OPEN";
		}
	}

	void GetGoalColorRGB(SkyhookBots::BotGoalType_e g, int& r, int& gOut, int& b)
	{
		switch (g)
		{
		case SkyhookBots::BOT_GOAL_COMBAT:        r = 255; gOut = 75;  b = 75;  break;
		case SkyhookBots::BOT_GOAL_LOOT:          r = 255; gOut = 215; b = 60;  break;
		case SkyhookBots::BOT_GOAL_HEAL:          r = 80;  gOut = 245; b = 130; break;
		case SkyhookBots::BOT_GOAL_REVIVE:        r = 80;  gOut = 235; b = 255; break;
		case SkyhookBots::BOT_GOAL_RING_ROTATE:   r = 255; gOut = 140; b = 40;  break;
		case SkyhookBots::BOT_GOAL_OBJECTIVE:     r = 195; gOut = 120; b = 255; break;
		case SkyhookBots::BOT_GOAL_FOLLOW_LEADER: r = 120; gOut = 195; b = 255; break;
		case SkyhookBots::BOT_GOAL_SKYDIVE:       r = 180; gOut = 230; b = 255; break;
		default:                                  r = 210; gOut = 220; b = 230; break;
		}
	}

	void DrawDebugCircle3D(const Vector3D& center, float radius, int segments, int r, int g, int b, float dur)
	{
		if (!g_pDebugOverlay || radius < 1.0f || segments < 6)
			return;
		const float step = (2.0f * kPi) / static_cast<float>(segments);
		Vector3D prev(center.x + radius, center.y, center.z);
		for (int i = 1; i <= segments; ++i)
		{
			const float a = static_cast<float>(i) * step;
			const Vector3D cur(center.x + cosf(a) * radius, center.y + sinf(a) * radius, center.z);
			g_pDebugOverlay->AddLineOverlay(prev, cur, r, g, b, false, dur);
			prev = cur;
		}
	}

	void DrawDebugAimRing(const Vector3D& center, const Vector3D& viewFrom, float radius, int r, int g, int b, float dur)
	{
		if (!g_pDebugOverlay || radius < 2.0f)
			return;
		Vector3D fwd = center - viewFrom;
		const float fLen = fwd.Length();
		if (fLen < 1.0f) return;
		fwd /= fLen;

		Vector3D right(fwd.y, -fwd.x, 0.0f);
		const float rLen = right.Length();
		if (rLen > 0.001f) right /= rLen;
		else right = Vector3D(1.0f, 0.0f, 0.0f);

		const Vector3D up(
			right.y * fwd.z - right.z * fwd.y,
			right.z * fwd.x - right.x * fwd.z,
			right.x * fwd.y - right.y * fwd.x);

		constexpr int kSegs = 12;
		const float step = (2.0f * kPi) / static_cast<float>(kSegs);
		Vector3D prev = center + right * radius;
		for (int i = 1; i <= kSegs; ++i)
		{
			const float a = static_cast<float>(i) * step;
			const Vector3D cur = center + right * (cosf(a) * radius) + up * (sinf(a) * radius);
			g_pDebugOverlay->AddLineOverlay(prev, cur, r, g, b, true, dur);
			prev = cur;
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
		: m_infiniteAmmo(false)
		, m_thinkCursor(0)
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
		for (int i = 0; i < kMaxHazardZones; ++i)
			m_hazardZones[i] = BotHazardZone_t{};

		m_ring = BotRingState_t{};
		m_arena = BotArenaBounds_t{};
		m_infiniteAmmo = false;
		m_thinkCursor = 0;
		m_lastTickCount = -1;
		m_levelStartTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		m_nextAutofillTime = m_levelStartTime + 0.5f;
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

		// Support all playlist team counts: TDM/CTF (2), Winter Express (3), Trios (20), Duos (30), Solos (60), up to 120
		const int numTeams = (maxTeams >= 2 && maxTeams <= 120) ? maxTeams : 20;
		int teamCounts[128] = {};
		const int firstTeam = 2;
		const int lastTeam = (std::min)(127, firstTeam + numTeams - 1);

		for (int i = 1; i <= maxClients; ++i)
		{
			CPlayer* p = UTIL_PlayerByIndex(i);
			if (p && p->IsConnected())
			{
				const int t = p->GetTeamNum();
				if (t >= firstTeam && t <= lastTeam)
					teamCounts[t]++;
			}
		}

		const int squadCap = (numTeams > 0) ? (std::max)(1, maxClients / numTeams) : 3;
		int bestTeam = firstTeam;
		int bestCount = 9999;

		for (int t = firstTeam; t <= lastTeam; ++t)
		{
			if (teamCounts[t] < squadCap && teamCounts[t] < bestCount)
			{
				bestCount = teamCounts[t];
				bestTeam = t;
			}
		}

		if (bestCount == 9999)
		{
			for (int t = firstTeam; t <= lastTeam; ++t)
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
		const int autofillTarget = bot_autofill.GetInt();
		const int effectiveCap = (autofillTarget > 0) ? (std::min)(autofillTarget, maxClients) : maxClients;
		if (g_pServer->GetNumClients() < effectiveCap)
			return false;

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

		if (m_nextAutofillTime > curTime + 5.0f)
			m_nextAutofillTime = curTime + 0.25f;

		const bool isStagingMap = g_pHostState && V_stricmp(g_pHostState->m_levelName, "mp_rr_canyonlands_staging") == 0;
		if (targetTotal > 0 && !isStagingMap && curTime >= m_nextAutofillTime)
		{
			const int cap = (std::min)(targetTotal, g_ServerGlobalVariables->maxClients);
			const int currentClients = g_pServer->GetNumClients();
			const int currentHumans = g_pServer->GetNumHumanPlayers();

			const bool shouldFill = !sv_match_join_locked.GetBool() && (g_pServer->IsDedicated() || (currentHumans > 0));
			const int batchMax = (std::max)(1, bot_autofill_batch.GetInt());
			const float interval = (std::max)(0.0f, bot_autofill_interval.GetFloat());

			if (shouldFill && currentClients < cap)
			{
				const int toSpawn = (std::min)(cap - currentClients, batchMax);
				SpawnBots(toSpawn, 0, false);
				m_nextAutofillTime = curTime + interval;
			}
			else if (currentClients > cap && g_pServer->GetNumFakeClients() > 0)
			{
				int toKick = (std::min)(currentClients - cap, batchMax);
				for (int i = 0; i < g_pServer->GetMaxClients() && toKick > 0; ++i)
				{
					CClient* pClient = g_pServer->GetClient(i);
					if (pClient && pClient->IsConnected() && pClient->IsFakeClient())
					{
						const int edict = pClient->GetHandle();
						if (edict > 0 && edict < kMaxBotSlots)
							m_states[edict].active = false;

						pClient->Disconnect(REP_REMOVE_ONLY, "Bot autofill trimmed");
						--toKick;
					}
				}
				m_nextAutofillTime = curTime + interval;
			}
			else
			{
				m_nextAutofillTime = curTime + 0.25f;
			}
		}

		// Global ring & hazard debug visualization when bot_debug_draw >= 2
		if (bot_debug_draw.GetInt() >= 2 && g_pDebugOverlay)
		{
			const float dur = (gpGlobals->frameTime > 0.01f) ? (gpGlobals->frameTime * 1.5f) : 0.06f;
			for (int h = 0; h < kMaxHazardZones; ++h)
			{
				const BotHazardZone_t& hz = m_hazardZones[h];
				if (hz.active && curTime < hz.expireTime && hz.radius > 10.0f)
				{
					DrawDebugCircle3D(hz.center + Vector3D(0, 0, 32), hz.radius, 20, 255, 60, 20, dur);
				}
			}
		}
	}

	void CBotManager::ShareThreatWithSquad(CPlayer* pSpotter, CPlayer* pEnemy, float curTime)
	{
		if (!pSpotter || !pEnemy || !g_ServerGlobalVariables)
			return;

		const int myTeam = pSpotter->GetTeamNum();
		if (myTeam <= 0)
			return;

		const int spotterEdict = pSpotter->GetEdict();
		const Vector3D spotterPos = pSpotter->GetAbsOrigin();
		const int maxClients = g_ServerGlobalVariables->maxClients;

		for (int i = 1; i <= maxClients; ++i)
		{
			if (i == spotterEdict)
				continue;
			CPlayer* pMate = UTIL_PlayerByIndex(i);
			if (!pMate || !pMate->IsConnected() || !pMate->IsAlive() || !pMate->IsBot())
				continue;
			if (pMate->GetTeamNum() != myTeam)
				continue;
			if ((pMate->GetAbsOrigin() - spotterPos).Length() > 2400.0f)
				continue;

			BotState_t* pMateState = GetOrCreateState(pMate, curTime);
			if (pMateState)
			{
				CBotCombat::RecordSharedThreat(*pMateState, pEnemy, curTime);
				if (pMateState->targetEdict <= 0)
					pMateState->nextTargetScanTime = curTime; // Wake squadmate immediately!
			}
		}
	}

	BotGoalType_e CBotManager::EvaluateUtilityGoal(CPlayer* pBot, BotState_t& state, CPlayer* pTarget,
		float curTime, Vector3D& outGoalPos, bool& outHasGoalPos)
	{
		outHasGoalPos = false;
		const Vector3D origin = pBot->GetAbsOrigin();

		for (int i = 0; i < BOT_GOAL_COUNT; ++i)
			state.lastGoalScores[i] = 0.0f;

		// 1. Skydiving (or riding dropship parented) always takes top priority
		if (pBot->IsSkydiving() || pBot->GetMoveParentHandle().IsValid())
		{
			state.landedTime = -1.0f;
			state.lastGoalScores[BOT_GOAL_SKYDIVE] = 100.0f;
			if (state.scriptOrder.goalType == BOT_GOAL_SKYDIVE && curTime < state.scriptOrder.expireTime)
			{
				outGoalPos = state.scriptOrder.targetPos;
				outHasGoalPos = true;
			}
			return BOT_GOAL_SKYDIVE;
		}
		else
		{
			if (state.landedTime < 0.0f)
				state.landedTime = curTime;

			// Immediately discard any lingering skydive order upon touchdown so ground bots
			// can never deadlock in WAVE_DIVE instead of looting/roaming.
			if (state.scriptOrder.goalType == BOT_GOAL_SKYDIVE)
			{
				state.scriptOrder.goalType = BOT_GOAL_NONE;
				state.scriptOrder.expireTime = 0.0f;
			}
		}

		BotGoalType_e bestGoal = BOT_GOAL_ROAM;
		float bestScore = 10.0f;
		Vector3D bestPos = origin;
		bool bestHasPos = false;

		auto consider = [&](BotGoalType_e g, float score, const Vector3D& pos, bool hasPos)
		{
			if (g == state.currentGoal && curTime < state.goalCommitUntil)
				score += 7.5f;
			if (g >= 0 && g < BOT_GOAL_COUNT && score > state.lastGoalScores[g])
				state.lastGoalScores[g] = score;
			if (score > bestScore)
			{
				bestScore = score;
				bestGoal = g;
				bestPos = pos;
				bestHasPos = hasPos;
			}
		};

		// 2. Script-driven Survival / Gamemode orders (Heal, Revive, Loot, CTF Flag, Train, Ring)
		const bool hasScriptOrder = (state.scriptOrder.goalType != BOT_GOAL_NONE &&
			state.scriptOrder.goalType != BOT_GOAL_SKYDIVE &&
			curTime < state.scriptOrder.expireTime);
		if (hasScriptOrder)
		{
			float scriptScore = 50.0f;
			switch (state.scriptOrder.goalType)
			{
			case BOT_GOAL_HEAL:
				scriptScore = (pBot->GetHealth() < 55 || pBot->GetShieldHealth() <= 0) ? 94.0f : 76.0f;
				break;
			case BOT_GOAL_REVIVE:
			{
				const float safeReviveUnits = (std::max)(200.0f, autoplayer_safe_revival_dist.GetFloat() * 39.3701f);
				const float threatDist = pTarget ? (pTarget->GetAbsOrigin() - origin).Length() : 99999.0f;
				const bool safeToRevive = (!state.hasTargetLOS) || (threatDist >= safeReviveUnits);
				scriptScore = safeToRevive ? (autoplayer_human_revive_urgent.GetBool() ? 94.0f : 86.0f) : 38.0f;
				break;
			}
			case BOT_GOAL_RING_ROTATE:
				scriptScore = 84.0f;
				break;
			case BOT_GOAL_LOOT:
				scriptScore = CBotCombat::HasAnyLoadedWeapon(pBot, m_infiniteAmmo) ? 58.0f : 90.0f;
				break;
			case BOT_GOAL_OBJECTIVE:
				scriptScore = 76.0f;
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

		// 3. Built-in C++ Ring / Arena boundary safety awareness
		if (m_arena.valid && m_arena.radius > 100.0f)
		{
			const float adx = origin.x - m_arena.center.x;
			const float ady = origin.y - m_arena.center.y;
			const float distFromArena = sqrtf(adx * adx + ady * ady);
			if (distFromArena > m_arena.radius * 0.88f)
				consider(BOT_GOAL_RING_ROTATE, 96.0f, m_arena.center, true);
		}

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

			// Prefer the script-chosen safe-zone compound over dead ring center when available
			const Vector3D ringDest = (hasScriptOrder && state.scriptOrder.goalType == BOT_GOAL_RING_ROTATE)
				? state.scriptOrder.targetPos
				: safeCenter;

			if (distFromCenter > m_ring.currentRadius * 0.92f)
				consider(BOT_GOAL_RING_ROTATE, 97.0f, ringDest, true);
			else if (m_ring.closing && distFromNext > safeRadius * 0.92f)
				consider(BOT_GOAL_RING_ROTATE, 88.0f, ringDest, true);
			else if (m_ring.nextRadius > 50.0f && distFromNext > safeRadius + 2200.0f)
				consider(BOT_GOAL_RING_ROTATE, 82.0f, ringDest, true);
		}

		// 3b. Active Bombardment / Airstrike Path Exclusion Zones
		for (int h = 0; h < kMaxHazardZones; ++h)
		{
			const BotHazardZone_t& hz = m_hazardZones[h];
			if (!hz.active || curTime >= hz.expireTime || hz.radius <= 10.0f)
				continue;

			const float hdx = origin.x - hz.center.x;
			const float hdy = origin.y - hz.center.y;
			const float hDist = sqrtf(hdx * hdx + hdy * hdy);
			if (hDist < hz.radius + 128.0f)
			{
				float ex = hdx;
				float ey = hdy;
				if (hDist < 1.0f)
				{
					const float ang = state.rngSeed * 6.2831853f;
					ex = cosf(ang);
					ey = sinf(ang);
				}
				else
				{
					ex /= hDist;
					ey /= hDist;
				}
				const Vector3D evadePos(
					hz.center.x + ex * (hz.radius + 320.0f),
					hz.center.y + ey * (hz.radius + 320.0f),
					origin.z);
				consider(BOT_GOAL_RING_ROTATE, 92.0f, evadePos, true);
				break;
			}
		}

		// 4. Combat utility
		if (bot_allow_combat.GetBool() && !autoplayer_suppress_autocombat.GetBool() && pTarget && !pBot->IsDowned())
		{
			const float dist = (pTarget->GetAbsOrigin() - origin).Length();
			const bool armed = state.meleeOnly || CBotCombat::HasAnyLoadedWeapon(pBot, m_infiniteAmmo);
			float combatScore = 0.0f;

			if (state.hasTargetLOS)
				combatScore = armed ? 91.0f : ((dist < 220.0f) ? 75.0f : 35.0f);
			else
				combatScore = armed ? 72.0f : 20.0f;

			if (dist < 460.0f && armed)
				combatScore += 14.0f;

			const int totalHP = pBot->GetHealth() + pBot->GetShieldHealth();
			if (totalHP < 65 && dist > 580.0f && !state.meleeOnly)
				combatScore -= 24.0f;

			consider(BOT_GOAL_COMBAT, combatScore, state.lastKnownTargetPos, true);
		}

		// 5. Squad Cohesion with Retail Formation Offset Angle & Distance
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
			const Vector3D leaderPos = pLeader->GetAbsOrigin();
			const float leaderDist = (leaderPos - origin).Length();
			const float maxLeaderDist = (std::max)(900.0f, autoplayer_max_distance_from_leader.GetFloat());

			// Compute unique flank offset around leader so squadmates fan out instead of clumping
			QAngle leaderAng{};
			pLeader->EyeAngles(&leaderAng);
			const float roleSign = (state.squadRole == 1) ? 1.0f : ((state.squadRole == 2) ? -1.0f : 0.0f);
			const float formYawRad = (leaderAng.y + 180.0f + roleSign * autoplayer_teammate_regroup_offset_angle.GetFloat()) * kDegToRad;
			const float formDist = (roleSign == 0.0f) ? 140.0f : autoplayer_teammate_regroup_offset_dist.GetFloat();
			const Vector3D formTarget(
				leaderPos.x + cosf(formYawRad) * formDist,
				leaderPos.y + sinf(formYawRad) * formDist,
				leaderPos.z);

			if (leaderDist > maxLeaderDist)
				consider(BOT_GOAL_FOLLOW_LEADER, 85.0f, formTarget, true);
			else if (leaderDist > 580.0f)
				consider(BOT_GOAL_FOLLOW_LEADER, 42.0f, formTarget, true);
		}

		// 6. Default Roam / Patrol
		if (!state.hasRoamTarget || curTime >= state.nextRoamPickTime || (state.roamTarget - origin).Length() < 120.0f)
		{
			Vector3D newPt{};
			if (m_navigator.FindRandomReachablePoint(origin, 480.0f, 1900.0f, newPt))
			{
				if (m_arena.valid && m_arena.radius > 100.0f)
				{
					const float adx = newPt.x - m_arena.center.x;
					const float ady = newPt.y - m_arena.center.y;
					if (sqrtf(adx * adx + ady * ady) > m_arena.radius * 0.85f)
						newPt = m_arena.center;
				}
				state.roamTarget = newPt;
				state.hasRoamTarget = true;
			}
			else if (m_arena.valid && m_arena.radius > 100.0f)
			{
				const float ang = state.NextRandRange(0.0f, 2.0f * kPi);
				const float r = state.NextRandRange(0.15f, 0.70f) * m_arena.radius;
				state.roamTarget = Vector3D(m_arena.center.x + cosf(ang) * r, m_arena.center.y + sinf(ang) * r, origin.z);
				state.hasRoamTarget = true;
			}
			else if (m_ring.valid && m_ring.currentRadius > 100.0f)
			{
				state.roamTarget = m_ring.center;
				state.hasRoamTarget = true;
			}
			else
			{
				const float ang = state.NextRandRange(0.0f, 2.0f * kPi);
				const float dist = state.NextRandRange(380.0f, 1050.0f);
				state.roamTarget = Vector3D(origin.x + cosf(ang) * dist, origin.y + sinf(ang) * dist, origin.z);
				state.hasRoamTarget = true;
			}
			state.nextRoamPickTime = curTime + (m_arena.valid ? 4.2f : 7.5f) + state.rngSeed * 3.0f;
		}
		if (state.hasRoamTarget)
			consider(BOT_GOAL_ROAM, 15.0f, state.roamTarget, true);

		if (bestGoal != state.currentGoal)
		{
			state.currentGoal = bestGoal;
			state.goalCommitUntil = curTime + 0.65f;
		}

		outGoalPos = bestPos;
		outHasGoalPos = bestHasPos;
		return bestGoal;
	}

	int CBotManager::ResolveFocusedDebugBotEdict() const
	{
		const int filter = bot_debug_filter_id.GetInt();
		if (filter > 0)
			return filter;

		// Auto-focus nearest living bot to the first connected human player
		if (!g_ServerGlobalVariables)
			return -1;

		CPlayer* pHuman = nullptr;
		const int maxClients = g_ServerGlobalVariables->maxClients;
		for (int i = 1; i <= maxClients; ++i)
		{
			CPlayer* p = UTIL_PlayerByIndex(i);
			if (p && p->IsConnected() && !p->IsBot())
			{
				pHuman = p;
				break;
			}
		}
		if (!pHuman)
			return -1;

		const Vector3D hPos = pHuman->GetAbsOrigin();
		int bestEdict = -1;
		float bestDist = 1e9f;
		for (int i = 1; i <= maxClients; ++i)
		{
			CPlayer* p = UTIL_PlayerByIndex(i);
			if (!p || !p->IsConnected() || !p->IsAlive() || !p->IsBot())
				continue;
			const float d = (p->GetAbsOrigin() - hPos).Length();
			if (d < bestDist)
			{
				bestDist = d;
				bestEdict = i;
			}
		}
		return bestEdict;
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

		if (gpGlobals->tickCount != m_lastTickCount)
		{
			m_lastTickCount = gpGlobals->tickCount;
			m_thinkBudgetRemaining = bot_think_budget.GetInt();
			const int maxC = (g_ServerGlobalVariables && g_ServerGlobalVariables->maxClients > 0)
				? g_ServerGlobalVariables->maxClients : 60;
			m_thinkCursor = (m_thinkCursor + m_thinkBudgetRemaining) % maxC;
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

		const float diffMin = Clamp(autoplayer_difficulty_min.GetFloat(), 0.0f, 1.0f);
		const float diffMax = Clamp(autoplayer_difficulty_max.GetFloat(), diffMin, 1.0f);
		const float rawDiff = bot_difficulty.GetFloat() + autoplayer_difficulty_offset.GetFloat() + state.personalityOffset;
		const float effectiveDiff = Clamp(rawDiff, diffMin, diffMax);
		state.lastEffectiveDiff = effectiveDiff;
		const BotDifficultyProfile_t diff = BuildDifficultyProfile(effectiveDiff);

		bool canSpendBudget = false;
		if (curTime >= state.nextBrainEvalTime)
		{
			const int maxC = (g_ServerGlobalVariables && g_ServerGlobalVariables->maxClients > 0)
				? g_ServerGlobalVariables->maxClients : 60;
			const int slotIdx = (pPlayer->GetEdict() > 0) ? (pPlayer->GetEdict() - 1) : 0;
			const int distFromCursor = (slotIdx - m_thinkCursor + maxC) % maxC;
			const bool inRotatingWindow = (distFromCursor < m_thinkBudgetRemaining);

			if (state.waypointCount == 0 || inRotatingWindow || (curTime - state.nextBrainEvalTime) > 0.32f)
			{
				canSpendBudget = true;
				if (m_thinkBudgetRemaining > 0)
					--m_thinkBudgetRemaining;
				state.nextBrainEvalTime = curTime + 0.15f + state.rngSeed * 0.05f;
			}
		}

		// Perception: find best enemy target & propagate to squadmates when spotted with LOS
		CPlayer* pTarget = nullptr;
		const bool inSkydiveOrPlane = pPlayer->IsSkydiving() || pPlayer->GetMoveParentHandle().IsValid();
		if (bot_allow_combat.GetBool() && !autoplayer_suppress_autocombat.GetBool() &&
			!pPlayer->IsDowned() && !inSkydiveOrPlane)
		{
			pTarget = CBotCombat::UpdateTargetSelection(pPlayer, state, canSpendBudget, curTime, m_arena.valid);
			if (pTarget && state.hasTargetLOS && canSpendBudget)
				ShareThreatWithSquad(pPlayer, pTarget, curTime);
		}

		float forwardMove = 0.0f;
		float sideMove = 0.0f;
		int buttons = 0;
		QAngle desiredAngles = state.viewAngles;
		WeaponInventorySlot_t weaponSelect = WEAPON_INVENTORY_SLOT_INVALID;

		if (pPlayer->IsDowned())
		{
			state.SetSubState("DOWNED_SHIELD");
			if (pTarget)
			{
				desiredAngles = VectorToAngles(CBotCombat::GetEyePosition(pTarget) - CBotCombat::GetEyePosition(pPlayer));
				buttons |= BOT_IN_ZOOM;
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
				const bool isParentedOrFollowing = pPlayer->IsSkydiveFollowing() || pPlayer->GetMoveParentHandle().IsValid();
				if (isParentedOrFollowing)
				{
					state.SetSubState("DROPSHIP/FOLLOW");
					forwardMove = 0.0f;
					sideMove = 0.0f;
					buttons = 0;
					desiredAngles = state.viewAngles;
				}
				else if (hasGoalPos)
				{
					state.SetSubState("WAVE_DIVE");
					const Vector3D origin = pPlayer->GetAbsOrigin();
					const Vector3D delta = goalPos - origin;
					const float horiz = sqrtf(delta.x * delta.x + delta.y * delta.y);
					const float heightAbove = (std::max)(0.0f, origin.z - goalPos.z);
					const float directPitch = atan2f(heightAbove, (std::max)(horiz, 1.0f)) * (180.0f / kPi);

					float pitch = Clamp(directPitch + 14.0f, 52.0f, 82.0f);
					if (horiz > 3200.0f && directPitch < 42.0f)
					{
						const float spd = pPlayer->GetSkydiveSpeed();
						pitch = (spd > 1280.0f) ? 18.0f : 62.0f;
					}

					const float yaw = (horiz > 300.0f)
						? NormalizeAngle(atan2f(delta.y, delta.x) * (180.0f / kPi))
						: state.viewAngles.y;

					desiredAngles = QAngle(pitch, yaw, 0.0f);
					forwardMove = 1.0f;
					sideMove = 0.0f;
					buttons = BOT_IN_FORWARD;
				}
			}
			else if (goal == BOT_GOAL_COMBAT && pTarget)
			{
				const Vector3D threatPos = pTarget->GetAbsOrigin();
				const float targetDist = (threatPos - pPlayer->GetAbsOrigin()).Length();

				// Expire cover-peek state if enemy rushed point-blank, timer expired, or melee-only
				if (state.meleeOnly || targetDist < 260.0f || (state.peekState != PEEK_NONE && curTime >= state.coverUntilTime))
				{
					state.peekState = PEEK_NONE;
					state.seekingCover = false;
				}

				if (state.peekState != PEEK_NONE)
				{
					CWeaponX* pAct = CBotCombat::GetActiveWeapon(pPlayer);
					const bool reloading = pAct && pAct->IsInReload();
					const bool emptyClip = pAct && CBotCombat::IsFirearmWeapon(pAct, pPlayer) && pAct->GetAmmoInClip() <= 0;
					const bool lowOnShield = (pPlayer->GetShieldHealth() <= 0 && pPlayer->GetHealth() < 65);

					if (state.peekState == PEEK_MOVE_TO_COVER)
					{
						state.SetSubState("PEEK:MOVE_COVER");
						QAngle moveLook{};
						const bool inCover = m_navigator.UpdateLocomotion(pPlayer, state, state.coverPos, 56.0f, true,
							canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook, &threatPos);

						if (state.hasTargetLOS)
						{
							float dummyFwd = 0.0f, dummySide = 0.0f;
							CBotCombat::UpdateCombatInputs(pPlayer, pTarget, state, diff, curTime, dt,
								desiredAngles, dummyFwd, dummySide, buttons, weaponSelect, m_infiniteAmmo);
						}
						else
						{
							desiredAngles = VectorToAngles((state.lastKnownTargetPos + Vector3D(0, 0, 46)) - CBotCombat::GetEyePosition(pPlayer));
						}

						if (inCover)
						{
							state.peekState = PEEK_HOLDING_COVER;
							state.peekPhaseUntil = curTime + (reloading ? 1.5f : state.NextRandRange(0.65f, 1.35f));
						}
					}
					else if (state.peekState == PEEK_HOLDING_COVER)
					{
						state.SetSubState(reloading ? "PEEK:COVER_RELOAD" : "PEEK:HOLD_COVER");
						forwardMove = 0.0f;
						sideMove = 0.0f;
						buttons |= BOT_IN_DUCK;
						desiredAngles = VectorToAngles((state.lastKnownTargetPos + Vector3D(0, 0, 48)) - CBotCombat::GetEyePosition(pPlayer));

						// Top off clip safely while tucked behind cover!
						if (pAct && CBotCombat::IsFirearmWeapon(pAct, pPlayer) && !reloading &&
							pAct->GetAmmoInClip() < 10 && curTime >= state.reloadCooldownUntil)
						{
							buttons |= BOT_IN_RELOAD;
							state.reloadCooldownUntil = curTime + 1.4f;
						}

						// Ready to peek out once reloaded & brief cover pause done (unless critically low)
						if (!reloading && !emptyClip && curTime >= state.peekPhaseUntil)
						{
							if (lowOnShield && (curTime - state.lastDamagedTime) < 1.5f)
							{
								state.peekPhaseUntil = curTime + 0.8f; // Stay tucked briefly while under fire
							}
							else
							{
								state.peekState = PEEK_PEEKING_OUT;
								const float pMin = (std::max)(0.6f, autoplayer_peeking_time_before_seeking_cover_min.GetFloat());
								const float pMax = (std::max)(pMin + 0.2f, autoplayer_peeking_time_before_seeking_cover_max.GetFloat());
								state.peekPhaseUntil = curTime + state.NextRandRange(pMin, pMax);
							}
						}
					}
					else // PEEK_PEEKING_OUT
					{
						state.SetSubState(state.isHeadglitchCover ? "PEEK:HEADGLITCH" : (state.usingAltPeek ? "PEEK:ALT_ANGLE" : "PEEK:FIRE_OUT"));
						const Vector3D activePeek = (state.hasAltPeek && state.usingAltPeek) ? state.altPeekPos : state.peekPos;

						if (!state.isHeadglitchCover && (activePeek - pPlayer->GetAbsOrigin()).Length2D() > 38.0f)
						{
							QAngle moveLook{};
							m_navigator.UpdateLocomotion(pPlayer, state, activePeek, 36.0f, false,
								canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook);
						}

						if (state.hasTargetLOS)
						{
							float combatFwd = 0.0f, combatSide = 0.0f;
							CBotCombat::UpdateCombatInputs(pPlayer, pTarget, state, diff, curTime, dt,
								desiredAngles, combatFwd, combatSide, buttons, weaponSelect, m_infiniteAmmo);
							if (state.isHeadglitchCover)
							{
								buttons &= ~BOT_IN_DUCK; // Stand tall over headglitch cover to shoot!
								sideMove = combatSide * 0.55f;
							}
						}
						else
						{
							desiredAngles = VectorToAngles((state.lastKnownTargetPos + Vector3D(0, 0, 48)) - CBotCombat::GetEyePosition(pPlayer));
							CBotCombat::UpdateSuppressiveFire(pPlayer, pTarget, state, diff, curTime, dt,
								desiredAngles, forwardMove, sideMove, buttons, m_infiniteAmmo);
						}

						// Dip back into cover when burst expires, clip empties, or burst-damaged!
						const bool tookBurst = ((curTime - state.lastDamagedTime) < 0.8f && state.recentDamageAccum >= 32.0f);
						if (curTime >= state.peekPhaseUntil || reloading || emptyClip || tookBurst)
						{
							state.peekState = PEEK_MOVE_TO_COVER;
							if (state.hasAltPeek)
								state.usingAltPeek = !state.usingAltPeek; // Alternate left/right peek angle!
						}
					}
				}
				else
				{
					if (state.hasTargetLOS)
					{
						state.SetSubState(state.meleeOnly ? "MELEE_RUSH" : "DUEL_LOS");
						CBotCombat::UpdateCombatInputs(pPlayer, pTarget, state, diff, curTime, dt,
							desiredAngles, forwardMove, sideMove, buttons, weaponSelect, m_infiniteAmmo);
					}
					else if (CBotCombat::UpdateSuppressiveFire(pPlayer, pTarget, state, diff, curTime, dt,
						desiredAngles, forwardMove, sideMove, buttons, m_infiniteAmmo))
					{
						state.SetSubState("SUPPRESS_FIRE");
					}
					else
					{
						state.SetSubState(state.inStuckEscape ? "CHASE:STUCK_ESC" : "CHASE_TARGET");
						QAngle moveLook{};
						m_navigator.UpdateLocomotion(pPlayer, state, state.lastKnownTargetPos, 85.0f, true,
							canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook);

						// Corner Pre-Aim: look along corridor corner while far, pre-aim target corner when close!
						const float lastKnownDist = (state.lastKnownTargetPos - pPlayer->GetAbsOrigin()).Length2D();
						if (lastKnownDist < 420.0f)
							desiredAngles = VectorToAngles((state.lastKnownTargetPos + Vector3D(0, 0, 48)) - CBotCombat::GetEyePosition(pPlayer));
						else
							desiredAngles = moveLook;

						if (!state.meleeOnly)
						{
							CWeaponX* pAct = CBotCombat::GetActiveWeapon(pPlayer);
							if (!CBotCombat::IsFirearmWeapon(pAct, pPlayer) && curTime >= state.weaponSwapCooldownUntil)
							{
								for (int s = 0; s < 2; ++s)
								{
									CWeaponX* pPrim = CBotCombat::GetPrimaryWeapon(pPlayer, s);
									if (CBotCombat::IsFirearmWeapon(pPrim, pPlayer))
									{
										weaponSelect = static_cast<WeaponInventorySlot_t>(s);
										state.weaponSwapCooldownUntil = curTime + 0.7f;
										break;
									}
								}
							}
							else if (pAct && CBotCombat::IsFirearmWeapon(pAct, pPlayer) && pAct->GetAmmoInClip() <= 0 &&
								!pAct->IsInReload() && curTime >= state.reloadCooldownUntil)
							{
								buttons |= BOT_IN_RELOAD;
								state.reloadCooldownUntil = curTime + 1.2f;
							}
						}
					}
				}
			}
			else if (goal == BOT_GOAL_HEAL)
			{
				state.SetSubState("HEAL_IN_COVER");
				if (hasGoalPos)
				{
					QAngle moveLook{};
					const Vector3D* pAvoid = pTarget ? &state.lastKnownTargetPos : nullptr;
					const bool arrived = m_navigator.UpdateLocomotion(pPlayer, state, goalPos, 68.0f, true,
						canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook, pAvoid);
					desiredAngles = pTarget
						? VectorToAngles((state.lastKnownTargetPos + Vector3D(0, 0, 46)) - CBotCombat::GetEyePosition(pPlayer))
						: moveLook;
					if (arrived)
					{
						forwardMove = 0.0f;
						sideMove = 0.0f;
						buttons |= BOT_IN_DUCK;
					}
				}
				else
				{
					buttons |= BOT_IN_DUCK;
				}
			}
			else if (goal == BOT_GOAL_REVIVE)
			{
				state.SetSubState("REVIVE_ALLY");
				if (hasGoalPos)
				{
					QAngle moveLook{};
					const bool arrived = m_navigator.UpdateLocomotion(pPlayer, state, goalPos, 85.0f, true,
						canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook);
					desiredAngles = VectorToAngles((goalPos + Vector3D(0, 0, 20)) - CBotCombat::GetEyePosition(pPlayer));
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
				if (state.inStuckEscape)
					state.SetSubState("STUCK_ESCAPE");
				else if (curTime < state.climbUntilTime)
					state.SetSubState("CLIMB_LEDGE");
				else if (curTime < state.slideUntilTime)
					state.SetSubState("SLIDE_JUMP");
				else if (curTime < state.crouchForCeilingUntil)
					state.SetSubState("CROUCH_DUCT");
				else
					state.SetSubState(GoalTypeToString(goal));

				if (hasGoalPos)
				{
					const float arriveDist = (goal == BOT_GOAL_LOOT) ? 68.0f : 105.0f;
					QAngle moveLook{};
					const Vector3D* pAvoid = (pTarget && (goal == BOT_GOAL_RING_ROTATE || goal == BOT_GOAL_OBJECTIVE))
						? &state.lastKnownTargetPos : nullptr;
					const bool arrived = m_navigator.UpdateLocomotion(pPlayer, state, goalPos, arriveDist, true,
						canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook, pAvoid);
					desiredAngles = moveLook;

					if (arrived && goal == BOT_GOAL_LOOT)
					{
						desiredAngles = VectorToAngles((goalPos + Vector3D(0, 0, 18)) - CBotCombat::GetEyePosition(pPlayer));
						buttons |= BOT_IN_USE;
					}
				}

				if (!state.meleeOnly && curTime >= state.weaponSwapCooldownUntil)
				{
					CWeaponX* pAct = CBotCombat::GetActiveWeapon(pPlayer);
					const float distToGoal2D = hasGoalPos ? (goalPos - pPlayer->GetAbsOrigin()).Length2D() : 0.0f;
					const bool longOutOfCombatRun = !m_arena.valid && !pTarget && !state.hasTargetLOS &&
						(goal == BOT_GOAL_RING_ROTATE || goal == BOT_GOAL_OBJECTIVE || goal == BOT_GOAL_FOLLOW_LEADER || goal == BOT_GOAL_ROAM) &&
						distToGoal2D > 560.0f && (curTime - state.lastDamagedTime) > 5.0f;

					if (longOutOfCombatRun && CBotCombat::IsFirearmWeapon(pAct, pPlayer))
					{
						weaponSelect = WEAPON_INVENTORY_SLOT_PRIMARY_2;
						state.weaponSwapCooldownUntil = curTime + 1.4f;
					}
					else if (!longOutOfCombatRun && !CBotCombat::IsFirearmWeapon(pAct, pPlayer))
					{
						for (int s = 0; s < 2; ++s)
						{
							CWeaponX* pPrim = CBotCombat::GetPrimaryWeapon(pPlayer, s);
							if (CBotCombat::IsFirearmWeapon(pPrim, pPlayer))
							{
								weaponSelect = static_cast<WeaponInventorySlot_t>(s);
								state.weaponSwapCooldownUntil = curTime + 0.8f;
								break;
							}
						}
					}
					else if (pAct && CBotCombat::IsFirearmWeapon(pAct, pPlayer) && pAct->GetAmmoInClip() <= 0 &&
						!pAct->IsInReload() && curTime >= state.reloadCooldownUntil)
					{
						buttons |= BOT_IN_RELOAD;
						state.reloadCooldownUntil = curTime + 1.2f;
					}
				}

				// Return fire while moving if an enemy steps directly into LOS
				if (pTarget && state.hasTargetLOS && (state.meleeOnly || CBotCombat::HasAnyLoadedWeapon(pPlayer, m_infiniteAmmo)))
				{
					float dummyFwd = 0.0f, dummySide = 0.0f;
					CBotCombat::UpdateCombatInputs(pPlayer, pTarget, state, diff, curTime, dt,
						desiredAngles, dummyFwd, dummySide, buttons, weaponSelect, m_infiniteAmmo);
				}
			}
		}

		if (!inSkydiveOrPlane)
		{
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
		}

		if (buttons & BOT_IN_ATTACK)
			buttons &= ~BOT_IN_SPEED;

		const float aimSpeedOverride = autoplayer_aimspeed.GetFloat();
		float turnSpeed = (aimSpeedOverride > 0.0f) ? aimSpeedOverride : diff.aimTurnSpeedDeg;
		if (inSkydiveOrPlane)
			turnSpeed = 140.0f;
		const float maxStep = turnSpeed * dt;
		state.viewAngles.x = ApproachAngle(state.viewAngles.x, Clamp(desiredAngles.x, -85.0f, 85.0f), maxStep);
		state.viewAngles.y = ApproachAngle(state.viewAngles.y, desiredAngles.y, maxStep);
		state.viewAngles.z = 0.0f;

		cmd.viewangles = state.viewAngles;
		cmd.viewState.cameraPos = CBotCombat::GetEyePosition(pPlayer);
		cmd.viewState.cameraAngles = state.viewAngles;
		cmd.randomseed = state.commandNumber;
		cmd.forwardmove = Clamp(forwardMove, -1.0f, 1.0f);
		cmd.sidemove = Clamp(sideMove, -1.0f, 1.0f);
		cmd.upmove = 0.0f;
		cmd.buttons = buttons;
		cmd.weaponSelect = weaponSelect;
		if (weaponSelect != WEAPON_INVENTORY_SLOT_INVALID)
			cmd.weaponSelectType = 0;

		const float flOldFrameTime = gpGlobals->frameTime;
		const float flOldCurTime = gpGlobals->curTime;

		pPlayer->SetTimeBase(flOldCurTime);
		MoveHelperServer()->SetHost(pPlayer);

		pPlayer->PlayerRunCommand(&cmd, MoveHelperServer());
		pPlayer->SetLastUserCommand(&cmd);

		gpGlobals->frameTime = flOldFrameTime;
		gpGlobals->curTime = flOldCurTime;

		MoveHelperServer()->SetHost(nullptr);

		const int dbgLevel = bot_debug_draw.GetInt();
		if (dbgLevel > 0)
		{
			const int filter = bot_debug_filter_id.GetInt();
			const int focusEdict = (filter >= 0) ? ResolveFocusedDebugBotEdict() : -1;
			const bool shouldDraw = (filter < 0) || (pPlayer->GetEdict() == focusEdict);
			if (shouldDraw)
			{
				DrawDebugOverlay(pPlayer, state, pTarget, dbgLevel, pPlayer->GetEdict() == focusEdict);
			}

			if (dbgLevel >= 3)
			{
				static float s_nextDiagPrint[kMaxBotSlots] = {};
				const int slot = pPlayer->GetEdict();
				if (slot > 0 && slot < kMaxBotSlots && curTime >= s_nextDiagPrint[slot] && shouldDraw)
				{
					s_nextDiagPrint[slot] = curTime + 1.5f;
					CWeaponX* pAct = CBotCombat::GetActiveWeapon(pPlayer);
					const Vector3D bVel = pPlayer->GetAbsVelocity();
					const float bSpd = sqrtf(bVel.x * bVel.x + bVel.y * bVel.y);
					const float gDist = state.hasGoalPos ? (state.goalPos - pPlayer->GetAbsOrigin()).Length2D() : -1.0f;
					Msg(eDLL_T::SERVER,
						"[BotDbg #%d] goal=%s(%s) task='%s' gdist=%.0f spd=%.0f nav=%d wp=%d/%d stk=%d esc=%d peek=%s tgt=%d los=%d act='%s'(%d/%d)\n",
						slot, GoalTypeToString(state.currentGoal), state.debugSubState, state.debugScriptLabel,
						gDist, bSpd, state.navMeshActive ? 1 : 0,
						state.currentWaypoint, state.waypointCount, state.consecutiveStuckCount, state.inStuckEscape ? 1 : 0,
						PeekStateToString(state.peekState),
						state.targetEdict, state.hasTargetLOS ? 1 : 0,
						CBotCombat::GetWeaponNameSafe(pPlayer, pAct),
						pAct ? pAct->GetAmmoInClip() : -1, pAct ? pAct->GetAmmoInStockpile() : -1);
				}
			}
		}
	}

	void CBotManager::DrawDebugOverlay(CPlayer* pBot, const BotState_t& state, CPlayer* pTarget, int dbgLevel, bool isFocusedBot) const
	{
		if (!g_pDebugOverlay || !pBot)
			return;

		const float dur = (gpGlobals && gpGlobals->frameTime > 0.01f) ? (gpGlobals->frameTime * 1.5f) : 0.06f;
		const Vector3D origin = pBot->GetAbsOrigin();
		const Vector3D eye = CBotCombat::GetEyePosition(pBot);
		const Vector3D vel = pBot->GetAbsVelocity();
		const float spd = sqrtf(vel.x * vel.x + vel.y * vel.y);

		int gr = 200, gg = 220, gb = 255;
		GetGoalColorRGB(state.currentGoal, gr, gg, gb);

		// 1. Navigation Overlays (Corridor, Jump Links, Stuck Escape, 12-Ray Feelers, Breadcrumbs)
		if (bot_debug_draw_nav.GetBool())
		{
			if (state.inStuckEscape)
			{
				g_pDebugOverlay->AddLineOverlay(origin + Vector3D(0, 0, 24), state.stuckEscapeTarget + Vector3D(0, 0, 24),
					255, 120, 20, true, dur);
				g_pDebugOverlay->AddSphereOverlay(state.stuckEscapeTarget + Vector3D(0, 0, 24), 16.0f, 8, 8,
					255, 120, 20, 180, true, dur);
			}
			else if (state.waypointCount > 0 && state.currentWaypoint < state.waypointCount)
			{
				// Line from bot to active waypoint
				g_pDebugOverlay->AddLineOverlay(origin + Vector3D(0, 0, 18),
					state.waypoints[state.currentWaypoint] + Vector3D(0, 0, 18),
					gr, gg, gb, false, dur);

				// Remaining corridor segments
				for (int i = state.currentWaypoint; i < state.waypointCount; ++i)
				{
					const Vector3D wp = state.waypoints[i] + Vector3D(0, 0, 18);
					if (state.waypointIsJump[i])
					{
						g_pDebugOverlay->AddSphereOverlay(wp, 14.0f, 8, 8, 255, 220, 40, 200, false, dur);
					}
					if (i + 1 < state.waypointCount)
					{
						const bool isJumpSeg = state.waypointIsJump[i + 1];
						g_pDebugOverlay->AddLineOverlay(wp, state.waypoints[i + 1] + Vector3D(0, 0, 18),
							isJumpSeg ? 255 : 40, isJumpSeg ? 215 : 220, isJumpSeg ? 40 : 255, false, dur);
					}
				}
			}

			// Final goal beacon
			if (state.hasGoalPos)
			{
				g_pDebugOverlay->AddBoxOverlay(state.goalPos + Vector3D(0, 0, 16),
					Vector3D(-10, -10, -10), Vector3D(10, 10, 10), gr, gg, gb, 140, false, dur);
			}

			// Level 2+: 12-Ray Predictive Steering Feelers + Breadcrumbs + Stuck Avoid Spheres
			if (dbgLevel >= 2)
			{
				for (int i = 0; i < state.debugFeelerCount && i < kMaxDebugFeelers; ++i)
				{
					const BotDebugFeeler_t& f = state.debugFeelers[i];
					int fr = 60, fg = 220, fb = 90;
					if (f.status == 1)      { fr = 240; fg = 55;  fb = 55;  } // Blocked
					else if (f.status == 2) { fr = 255; fg = 215; fb = 40;  } // Vault/Climb
					else if (f.status == 3) { fr = 200; fg = 60;  fb = 255; } // Cliff
					else if (f.status == 4) { fr = 255; fg = 255; fb = 255; } // Chosen heading
					g_pDebugOverlay->AddLineOverlay(f.start, f.end, fr, fg, fb, false, dur);
				}

				const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
				for (int s = 0; s < kMaxStuckAvoidPoints; ++s)
				{
					if (curTime < state.stuckAvoidExpires[s])
					{
						g_pDebugOverlay->AddSphereOverlay(state.stuckAvoidPoints[s] + Vector3D(0, 0, 20),
							18.0f, 8, 8, 255, 45, 45, 160, false, dur);
					}
				}
			}
		}

		// 2. Combat, Cover-Peek & Aim-Arc Overlays
		if (bot_debug_draw_combat.GetBool())
		{
			if (pTarget)
			{
				const Vector3D tgtEye = CBotCombat::GetEyePosition(pTarget);
				g_pDebugOverlay->AddLineOverlay(eye, tgtEye,
					state.hasTargetLOS ? 255 : 255, state.hasTargetLOS ? 45 : 175, 45, false, dur);

				if (dbgLevel >= 2 && state.hasTargetLOS)
				{
					// Ballistic lead prediction marker (magenta)
					g_pDebugOverlay->AddBoxOverlay(state.aim.lastLeadPos,
						Vector3D(-6, -6, -6), Vector3D(6, 6, 6), 255, 70, 255, 220, true, dur);

					// Actual aim point + retail Polar Miss-Arc ring
					const int ar = state.aim.shouldHit ? 70 : 255;
					const int ag = state.aim.shouldHit ? 255 : 165;
					const int ab = state.aim.shouldHit ? 100 : 40;
					g_pDebugOverlay->AddLineOverlay(eye, state.aim.lastFinalAimPos, ar, ag, ab, false, dur);
					if (state.aim.lastAimRadius > 2.0f)
						DrawDebugAimRing(state.aim.lastLeadPos, eye, state.aim.lastAimRadius, ar, ag, ab, dur);
				}
			}

			// Cover & Peek 3D Markers (Level 2+)
			if (dbgLevel >= 2 && state.peekState != PEEK_NONE)
			{
				// Blue box = Cover spot
				g_pDebugOverlay->AddBoxOverlay(state.coverPos + Vector3D(0, 0, 28),
					Vector3D(-14, -14, -24), Vector3D(14, 14, 24), 50, 160, 255, 180, false, dur);
				// Lime sphere = Primary peek spot
				g_pDebugOverlay->AddSphereOverlay(state.peekPos + Vector3D(0, 0, 48),
					12.0f, 8, 8, 80, 255, 110, 200, false, dur);
				g_pDebugOverlay->AddLineOverlay(state.coverPos + Vector3D(0, 0, 36),
					state.peekPos + Vector3D(0, 0, 48), 80, 255, 180, false, dur);
				if (state.hasAltPeek)
				{
					g_pDebugOverlay->AddSphereOverlay(state.altPeekPos + Vector3D(0, 0, 48),
						10.0f, 8, 8, 60, 220, 220, 180, false, dur);
					g_pDebugOverlay->AddLineOverlay(state.coverPos + Vector3D(0, 0, 36),
						state.altPeekPos + Vector3D(0, 0, 48), 60, 220, 220, false, dur);
				}
			}
		}

		// 3. Floating Overhead Brain Telemetry Text
		if (bot_debug_draw_brain.GetBool())
		{
			CWeaponX* pAct = CBotCombat::GetActiveWeapon(pBot);
			const char* wName = CBotCombat::GetWeaponNameSafe(pBot, pAct);
			if (wName && V_strnicmp(wName, "mp_weapon_", 10) == 0)
				wName += 10;

			const Vector3D textPos = eye + Vector3D(0.0f, 0.0f, 22.0f);
			const char* taskStr = state.debugScriptLabel[0] ? state.debugScriptLabel : "-";

			CIVDebugOverlay::AddTextOverlayRGBu32(g_pDebugOverlay, textPos, 0, dur, gr, gg, gb, 255,
				"[#%d T%d] %s (%s) | Task: %s",
				pBot->GetEdict(), pBot->GetTeamNum(),
				GoalTypeToString(state.currentGoal), state.debugSubState, taskStr);

			CIVDebugOverlay::AddTextOverlayRGBu32(g_pDebugOverlay, textPos, 1, dur, 230, 240, 255, 235,
				"HP %d SH %d | %s (%d/%d) | Spd %.0f Nav:%s Wp:%d/%d",
				pBot->GetHealth(), pBot->GetShieldHealth(),
				(wName && wName[0]) ? wName : "none",
				pAct ? pAct->GetAmmoInClip() : 0,
				pAct ? pAct->GetAmmoInStockpile() : 0,
				spd, state.navMeshActive ? "NM" : "GEO",
				state.currentWaypoint, state.waypointCount);

			if (dbgLevel >= 2)
			{
				CIVDebugOverlay::AddTextOverlayRGBu32(g_pDebugOverlay, textPos, 2, dur, 200, 220, 160, 225,
					"Diff:%.2f Peek:%s Stk:%d | CMB:%.0f LOT:%.0f HEL:%.0f RNG:%.0f OBJ:%.0f",
					state.lastEffectiveDiff, PeekStateToString(state.peekState), state.consecutiveStuckCount,
					state.lastGoalScores[BOT_GOAL_COMBAT], state.lastGoalScores[BOT_GOAL_LOOT],
					state.lastGoalScores[BOT_GOAL_HEAL], state.lastGoalScores[BOT_GOAL_RING_ROTATE],
					state.lastGoalScores[BOT_GOAL_OBJECTIVE]);
			}

			// Level 3: Pinned Top-Left Screen HUD Inspector for focused/nearest bot
			if (dbgLevel >= 3 && isFocusedBot)
			{
				char line0[160], line1[160], line2[160], line3[160];
				V_snprintf(line0, sizeof(line0), "=== BOT INSPECTOR [#%d Team %d | Role %d | Diff %.2f] ===",
					pBot->GetEdict(), pBot->GetTeamNum(), state.squadRole, state.lastEffectiveDiff);
				V_snprintf(line1, sizeof(line1), "Goal: %s (%s) | Script Task: %s | Peek: %s",
					GoalTypeToString(state.currentGoal), state.debugSubState, taskStr, PeekStateToString(state.peekState));
				V_snprintf(line2, sizeof(line2), "HP:%d SH:%d | Wep:%s (%d/%d) | Tgt:#%d LOS:%d Hit:%d",
					pBot->GetHealth(), pBot->GetShieldHealth(),
					(wName && wName[0]) ? wName : "none",
					pAct ? pAct->GetAmmoInClip() : 0, pAct ? pAct->GetAmmoInStockpile() : 0,
					state.targetEdict, state.hasTargetLOS ? 1 : 0, state.aim.shouldHit ? 1 : 0);
				V_snprintf(line3, sizeof(line3), "Nav:%s Wp:%d/%d Spd:%.0f Stk:%d Esc:%d | Scores CMB:%.0f LOT:%.0f HEL:%.0f REV:%.0f RNG:%.0f OBJ:%.0f",
					state.navMeshActive ? "NavMesh" : "ContextGeo",
					state.currentWaypoint, state.waypointCount, spd, state.consecutiveStuckCount, state.inStuckEscape ? 1 : 0,
					state.lastGoalScores[BOT_GOAL_COMBAT], state.lastGoalScores[BOT_GOAL_LOOT],
					state.lastGoalScores[BOT_GOAL_HEAL], state.lastGoalScores[BOT_GOAL_REVIVE],
					state.lastGoalScores[BOT_GOAL_RING_ROTATE], state.lastGoalScores[BOT_GOAL_OBJECTIVE]);

				CIVDebugOverlay::AddScreenTextOverlayAtOffsetInternal(g_pDebugOverlay, 0.02f, 0.14f, 0, dur, 255, 220, 80, 255, line0);
				CIVDebugOverlay::AddScreenTextOverlayAtOffsetInternal(g_pDebugOverlay, 0.02f, 0.14f, 1, dur, gr, gg, gb, 255, line1);
				CIVDebugOverlay::AddScreenTextOverlayAtOffsetInternal(g_pDebugOverlay, 0.02f, 0.14f, 2, dur, 235, 240, 255, 255, line2);
				CIVDebugOverlay::AddScreenTextOverlayAtOffsetInternal(g_pDebugOverlay, 0.02f, 0.14f, 3, dur, 180, 235, 190, 255, line3);
			}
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

	int CBotManager::GetTargetEntIndex(const CPlayer* pPlayer) const
	{
		const BotState_t* st = GetState(pPlayer);
		return st ? st->targetEdict : -1;
	}

	bool CBotManager::HasTargetLOS(const CPlayer* pPlayer) const
	{
		const BotState_t* st = GetState(pPlayer);
		return st ? (st->targetEdict > 0 && st->hasTargetLOS) : false;
	}

	bool CBotManager::DidLastPathFail(const CPlayer* pPlayer) const
	{
		const BotState_t* st = GetState(pPlayer);
		return st ? (st->lastPathFailed || st->consecutiveStuckCount >= 4) : false;
	}

	bool CBotManager::IsInCover(const CPlayer* pPlayer) const
	{
		const BotState_t* st = GetState(pPlayer);
		return st ? (st->peekState == PEEK_HOLDING_COVER) : false;
	}

	bool CBotManager::FindCoverPointForScript(const CPlayer* pPlayer, const Vector3D& threatPos, Vector3D& outCoverPos) const
	{
		return CBotCombat::FindNearbyCoverPoint(pPlayer, threatPos, outCoverPos);
	}

	void CBotManager::SetDebugLabel(const CPlayer* pPlayer, const char* label)
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		BotState_t* st = GetOrCreateState(pPlayer, curTime);
		if (st)
			st->SetScriptLabel(label);
	}

	void CBotManager::SetSquadRole(const CPlayer* pPlayer, int roleIndex)
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		BotState_t* st = GetOrCreateState(pPlayer, curTime);
		if (st)
			st->squadRole = roleIndex % 3;
	}

	void CBotManager::SetMeleeOnly(const CPlayer* pPlayer, bool meleeOnly)
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		BotState_t* st = GetOrCreateState(pPlayer, curTime);
		if (st)
			st->meleeOnly = meleeOnly;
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

	void CBotManager::NotifyDamaged(const CPlayer* pBot, const CPlayer* pAttacker, float damage)
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		BotState_t* st = GetOrCreateState(pBot, curTime);
		if (!st || !pAttacker || pAttacker == pBot)
			return;

		CBotCombat::RecordDamageFrom(*st, pAttacker, damage, curTime);
		st->lastKnownTargetPos = pAttacker->GetAbsOrigin();
		st->nextTargetScanTime = curTime;
		ShareThreatWithSquad(const_cast<CPlayer*>(pBot), const_cast<CPlayer*>(pAttacker), curTime);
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

	void CBotManager::SetInfiniteAmmo(bool enabled)
	{
		m_infiniteAmmo = enabled;
	}

	void CBotManager::SetArenaBounds(bool enabled, const Vector3D& center, float radius)
	{
		m_arena.valid = enabled && (radius > 50.0f);
		m_arena.center = center;
		m_arena.radius = radius;
	}

	void CBotManager::AddPathExclusionZone(const Vector3D& center, float radius, float durationSec)
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		int slot = -1;
		for (int i = 0; i < kMaxHazardZones; ++i)
		{
			if (!m_hazardZones[i].active || curTime >= m_hazardZones[i].expireTime)
			{
				slot = i;
				break;
			}
		}
		if (slot < 0)
			slot = 0;

		m_hazardZones[slot].active = true;
		m_hazardZones[slot].center = center;
		m_hazardZones[slot].radius = (std::max)(64.0f, radius);
		m_hazardZones[slot].expireTime = curTime + (std::max)(1.0f, durationSec);
	}

	void CBotManager::RemovePathExclusionZone(const Vector3D& center, float radius)
	{
		for (int i = 0; i < kMaxHazardZones; ++i)
		{
			if (!m_hazardZones[i].active)
				continue;
			const float dx = m_hazardZones[i].center.x - center.x;
			const float dy = m_hazardZones[i].center.y - center.y;
			if ((dx * dx + dy * dy) <= (128.0f * 128.0f) && fabsf(m_hazardZones[i].radius - radius) <= 256.0f)
			{
				m_hazardZones[i].active = false;
			}
		}
	}
}

SkyhookBots::CBotManager g_BotManager;

//-----------------------------------------------------------------------------
// Console Commands: bot_add, bot_fill, kick_all_bots, bot_debug, bot_debug_focus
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
	g_BotManager.TriggerImmediateAutofill();
	Msg(eDLL_T::SERVER, "[SkyhookBots] bot_autofill set to %d\n", target);
}

static void CC_KickAllBots_f(const CCommand& /*args*/)
{
	bot_autofill.SetValue(0);
	g_BotManager.KickAllBots();
}

static void CC_BotDebug_f(const CCommand& args)
{
	const int lvl = (args.ArgC() >= 2) ? clamp(atoi(args.Arg(1)), 0, 3) : (bot_debug_draw.GetInt() > 0 ? 0 : 2);
	bot_debug_draw.SetValue(lvl);
	Msg(eDLL_T::SERVER, "[SkyhookBots] bot_debug_draw = %d (0=off, 1=HUD+paths, 2=full feelers+cover+aim-arcs, 3=level2+screen HUD+logs)\n", lvl);
}

static void CC_BotDebugFocus_f(const CCommand& args)
{
	const int id = (args.ArgC() >= 2) ? atoi(args.Arg(1)) : 0;
	bot_debug_filter_id.SetValue(id);
	if (bot_debug_draw.GetInt() <= 0)
		bot_debug_draw.SetValue(3);
	Msg(eDLL_T::SERVER, "[SkyhookBots] bot_debug_filter_id = %d (-1=all, 0=nearest bot, >0=edict)\n", id);
}

static ConCommand bot_add("bot_add", CC_BotAdd_f, "Spawn N Skyhook AI bots: bot_add <count> [team]", FCVAR_RELEASE);
static ConCommand bot_fill("bot_fill", CC_BotFill_f, "Set automatic bot lobby fill target (0..60)", FCVAR_RELEASE);
static ConCommand kick_all_bots("kick_all_bots", CC_KickAllBots_f, "Remove all AI bots from the server", FCVAR_RELEASE);
static ConCommand bot_kick_all("bot_kick_all", CC_KickAllBots_f, "Remove all AI bots from the server", FCVAR_RELEASE);
static ConCommand bot_debug("bot_debug", CC_BotDebug_f, "Toggle/set bot AI debug overlay level (0..3)", FCVAR_RELEASE);
static ConCommand bot_debug_focus("bot_debug_focus", CC_BotDebugFocus_f, "Focus bot AI inspector on nearest bot (0), all (-1), or specific edict", FCVAR_RELEASE);
