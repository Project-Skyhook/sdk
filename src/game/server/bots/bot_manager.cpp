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
		if (ConVar* pOv = g_pCVar ? g_pCVar->FindVar("enable_debug_overlays") : nullptr)
			pOv->SetValue(1);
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
		if (!g_pServer || !g_pServer->IsActive() || g_pServer->IsLoading() || !g_pHostState)
			return false;
		// Never run bot autofill/simulation while a level transition (e.g. Quick Match
		// mp_lobby -> survival) is pending — spawning bots mid-ChangeLevelMP queues
		// stale svc_UpdateStringTable packets on loopback ("String table container missing")!
		if (g_pHostState->m_iCurrentState != HostStates_t::HS_RUN ||
			g_pHostState->m_iNextState != HostStates_t::HS_RUN ||
			HostState_IsTransitioningToLoad())
			return false;

		// Check the server's ACTUAL currently loaded map (not m_levelName which gets
		// overwritten early when ChangeLevelMP is queued on mp_lobby!)
		const char* serverMap = g_pServer->GetMapName();
		if (!serverMap || !serverMap[0])
			return false;
		return V_stricmp(serverMap, "mp_lobby") != 0;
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
		m_activeMapName[0] = '\0';
	}

	void CBotManager::OnLevelInit()
	{
		if (m_activeMapName[0] && g_BotRLBridge.IsTrainingActive())
			m_navigator.SaveMapCache(m_activeMapName, gpGlobals ? gpGlobals->curTime : 0.0f);
		m_navigator.Reset();
		for (int i = 0; i < kMaxBotSlots; ++i)
			m_states[i] = BotState_t{};
		for (int i = 0; i < 64; ++i)
			m_squadBrains[i] = BotSquadBrain_t{};
		for (int i = 0; i < kMaxHazardZones; ++i)
			m_hazardZones[i] = BotHazardZone_t{};

		m_ring = BotRingState_t{};
		m_arena = BotArenaBounds_t{};
		m_infiniteAmmo = false;
		m_thinkCursor = 0;
		m_lastTickCount = -1;
		m_levelStartTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		// Give listen-server local loopback client 1.5s to finish SIGNONSTATE_FULL before autofill bursts bots
		const float initialDelay = (g_pServer && !g_pServer->IsDedicated()) ? 1.5f : 0.5f;
		m_nextAutofillTime = m_levelStartTime + initialDelay;
		if (g_pServer && g_pServer->GetMapName() && g_pServer->GetMapName()[0])
		{
			V_strncpy(m_activeMapName, g_pServer->GetMapName(), sizeof(m_activeMapName));
			m_navigator.LoadMapCache(m_activeMapName);
		}
		else
		{
			m_activeMapName[0] = '\0';
		}
		g_BotRLBridge.OnLevelInit();
	}

	void CBotManager::SaveNavCache()
	{
		const char* mapName = (g_pServer && g_pServer->GetMapName() && g_pServer->GetMapName()[0])
			? g_pServer->GetMapName() : m_activeMapName;
		if (mapName && mapName[0])
			m_navigator.SaveMapCache(mapName, gpGlobals ? gpGlobals->curTime : 0.0f);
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

	static int GetEffectivePlayerCap()
	{
		if (!g_pServer)
			return 0;

		int cap = g_pServer->GetMaxClients();
		if (g_ServerGlobalVariables && g_ServerGlobalVariables->maxClients > 0)
			cap = (std::min)(cap, g_ServerGlobalVariables->maxClients);
		if (g_pServer->GetMaxPlayers() > 0)
			cap = (std::min)(cap, g_pServer->GetMaxPlayers());
		return cap;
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
		const int maxClients = GetEffectivePlayerCap();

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
		const int playerCap = GetEffectivePlayerCap();
		if (playerCap <= 0)
			return false;

		const int autofillTarget = bot_autofill.GetInt();
		const int effectiveCap = (autofillTarget > 0) ? (std::min)(autofillTarget, playerCap) : playerCap;
		if (g_pServer->GetNumClients() < effectiveCap)
			return false;

		bool kickedAny = false;
		for (int attempt = 0; attempt < 4 && g_pServer->GetNumClients() >= effectiveCap; ++attempt)
		{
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
				break;

			const int edict = pVictim->GetHandle();
			if (edict > 0 && edict < kMaxBotSlots)
				m_states[edict].active = false;

			pVictim->Disconnect(REP_REMOVE_ONLY, "Making room for human player");
			kickedAny = true;
		}

		return kickedAny;
	}

	void CBotManager::OnServerFrame()
	{
		if (!IsLiveGameMap() || !gpGlobals || !g_ServerGlobalVariables)
			return;

		const float curTime = gpGlobals->curTime;
		const int targetTotal = bot_autofill.GetInt();

		g_BotRLBridge.OnServerFrame(curTime, gpGlobals->tickCount, m_ring, m_arena, m_states);

		if (m_nextAutofillTime > curTime + 5.0f)
			m_nextAutofillTime = curTime + 0.25f;

		const bool isStagingMap = g_pHostState && V_stricmp(g_pHostState->m_levelName, "mp_rr_canyonlands_staging") == 0;
		if (targetTotal > 0 && !isStagingMap && curTime >= m_nextAutofillTime)
		{
			const int cap = (std::min)(targetTotal, GetEffectivePlayerCap());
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

		// Periodic live navigation KPI telemetry; only auto-save map road graphs during RL training
		// (normal games load shipped navcache_<map>.bin read-only without mutating platform/cfg/)
		if (g_pServer)
		{
			if (bot_nav_metrics_interval.GetFloat() > 0.0f)
				m_navigator.MaybeAutoPrintMetrics(curTime, g_pServer->GetNumFakeClients());
			if (g_BotRLBridge.IsTrainingActive())
				m_navigator.MaybeAutoSaveMapCache(g_pServer->GetMapName(), curTime);
		}

		// Global ring, hazard, stuck-zone & shared road-graph debug visualization when bot_debug_draw >= 2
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

			// Draw active server-wide Dynamic Stuck Zones ("Live Traffic")
			const GlobalStuckZone_t* zones = m_navigator.GetGlobalStuckZones();
			for (int z = 0; z < kMaxGlobalStuckZones; ++z)
			{
				if (zones[z].active && curTime < zones[z].expireTime)
				{
					DrawDebugCircle3D(zones[z].pos + Vector3D(0, 0, 24), zones[z].radius, 16, 255, 95, 30, dur);
				}
			}

			// At level 3, draw verified CSharedNavGraph road edges near the camera/human
			if (bot_debug_draw.GetInt() >= 3)
			{
				const CSharedNavGraph& g = m_navigator.GetSharedGraph();
				const int nCount = g.GetNodeCount();
				for (int i = 0; i < nCount; ++i)
				{
					const SharedNavNode_t& node = g.GetNode(i);
					for (int e = 0; e < node.neighborCount; ++e)
					{
						const int nei = node.neighbors[e];
						if (nei <= i || nei >= nCount)
							continue;
						const bool penalized = (curTime < node.edgePenaltyExpire[e] && node.edgePenalty[e] > 50.0f);
						g_pDebugOverlay->AddLineOverlay(
							node.pos + Vector3D(0, 0, 14),
							g.GetNode(nei).pos + Vector3D(0, 0, 14),
							penalized ? 255 : 40, penalized ? 80 : 195, penalized ? 40 : 175, false, dur);
					}
				}
			}
		}
	}

	void CBotManager::ShareThreatWithSquad(CPlayer* pSpotter, CPlayer* pEnemy, float curTime)
	{
		if (!pSpotter || !pEnemy || !g_ServerGlobalVariables || !pSpotter->DoesShareRealms(*pEnemy))
			return;

		const int myTeam = pSpotter->GetTeamNum();
		if (myTeam <= 0)
			return;

		const int spotterEdict = pSpotter->GetEdict();
		const Vector3D spotterPos = pSpotter->GetAbsOrigin();
		const int maxClients = g_ServerGlobalVariables->maxClients;

		// Update Virtual Squad Leader Blackboard (focus-fire & cracked-shield 3-man swing coordination!)
		BotSquadBrain_t& sq = m_squadBrains[myTeam & 63];
		const int enemyEdict = pEnemy->GetEdict();
		const bool enemyCracked = (pEnemy->GetShieldHealth() <= 0 && pEnemy->GetShieldHealthMax() > 0 && !pEnemy->IsDowned());
		if (enemyCracked)
		{
			sq.crackedTargetEdict = enemyEdict;
			sq.crackedExpireTime = curTime + 4.5f;
			sq.focusTargetEdict = enemyEdict;
			sq.focusPos = pEnemy->GetAbsOrigin();
			sq.lastUpdateTime = curTime;
		}
		else if ((curTime - sq.lastUpdateTime) > 2.2f || sq.focusTargetEdict <= 0 || sq.focusTargetEdict == enemyEdict)
		{
			sq.focusTargetEdict = enemyEdict;
			sq.focusPos = pEnemy->GetAbsOrigin();
			sq.lastUpdateTime = curTime;
		}

		for (int i = 1; i <= maxClients; ++i)
		{
			if (i == spotterEdict)
				continue;
			CPlayer* pMate = UTIL_PlayerByIndex(i);
			if (!pMate || !pMate->IsConnected() || !pMate->IsAlive() || !pMate->IsBot())
				continue;
			if (pMate->GetTeamNum() != myTeam || !pMate->DoesShareRealms(*pSpotter) || !pMate->DoesShareRealms(*pEnemy))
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
		float curTime, Vector3D& outGoalPos, bool& outHasGoalPos,
		const SkyhookRL::BotActEntry_t* pRLAct)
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
			// Blacklist recently unreachable loot/roam spots (e.g. locked vault or blocked roof crate)
			if (hasPos && curTime < state.badGoalUntil && (g == BOT_GOAL_LOOT || g == BOT_GOAL_ROAM))
			{
				if ((pos - state.badGoalPos).LengthSqr() < (220.0f * 220.0f))
					score -= 60.0f;
			}
			if (g == state.currentGoal)
			{
				const bool isReactive = (g == BOT_GOAL_COMBAT || g == BOT_GOAL_HEAL || g == BOT_GOAL_REVIVE);
				if (curTime < state.goalCommitUntil)
					score += isReactive ? 14.0f : 24.0f;
				// Dave Mark IAUS Action Momentum: accumulate gentle inertia while actively executing a goal
				const float timeOnGoal = Clamp(curTime - state.goalActiveSince, 0.0f, 4.0f);
				score += timeOnGoal * (isReactive ? 2.0f : 3.5f);
			}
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
			{
				const bool hasGun = CBotCombat::HasAnyLoadedWeapon(pBot, m_infiniteAmmo);
				const bool hasArmor = (pBot->GetShieldHealthMax() >= 50);
				int loadedGuns = 0;
				for (int s = 0; s < 2; ++s)
				{
					CWeaponX* w = CBotCombat::GetPrimaryWeapon(pBot, s);
					if (CBotCombat::IsFirearmWeapon(w, pBot))
						++loadedGuns;
				}
				if (!hasGun)
					scriptScore = 108.0f; // Always grab a weapon before picking fights!
				else if (!hasArmor)
					scriptScore = 88.0f;  // Prioritize body armor before mid/long-range duels
				else if (loadedGuns < 2)
					scriptScore = 74.0f;
				else
					scriptScore = 58.0f;
				break;
			}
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

		bool outsideCurrentRing = false;
		bool ringClosingOutsideNext = false;
		bool ringEdgeUrgent = false;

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

			outsideCurrentRing = (distFromCenter > m_ring.currentRadius * 0.95f);
			ringClosingOutsideNext = m_ring.closing && (distFromNext > safeRadius * 0.94f);
			ringEdgeUrgent = ringClosingOutsideNext && ((m_ring.currentRadius - distFromCenter) < 1800.0f);

			if (outsideCurrentRing)
				consider(BOT_GOAL_RING_ROTATE, 118.0f, ringDest, true);
			else if (ringEdgeUrgent)
				consider(BOT_GOAL_RING_ROTATE, 112.0f, ringDest, true);
			else if (ringClosingOutsideNext)
				consider(BOT_GOAL_RING_ROTATE, 104.0f, ringDest, true);
			else if (m_ring.nextRadius > 50.0f && distFromNext > safeRadius + 2200.0f)
				consider(BOT_GOAL_RING_ROTATE, 86.0f, ringDest, true);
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

		// 4. Combat utility (weapon-range & gear-readiness aware: unarmed/no-armor bots gear up first!)
		const bool botHasLoadedGun = state.meleeOnly || CBotCombat::HasAnyLoadedWeapon(pBot, m_infiniteAmmo);
		const bool botHasArmor = (pBot->GetShieldHealthMax() >= 50);
		if (bot_allow_combat.GetBool() && !autoplayer_suppress_autocombat.GetBool() && pTarget && !pBot->IsDowned())
		{
			const float dist = (pTarget->GetAbsOrigin() - origin).Length();
			const bool armed = botHasLoadedGun;
			const float bestWepRange = state.meleeOnly ? 320.0f : CBotCombat::GetBestWeaponMaxRange(pBot, m_infiniteAmmo);
			const bool beingShotByTarget = (state.lastAttackerEdict == pTarget->GetEdict() && (curTime - state.lastDamagedTime) < 3.5f);

			float combatScore = 0.0f;
			if (state.hasTargetLOS)
				combatScore = armed ? 91.0f : ((dist < 165.0f) ? 62.0f : 12.0f);
			else
				combatScore = armed ? 72.0f : 8.0f;

			// If unarmored in BR, avoid initiating non-urgent mid/long-range fights until we loot a shield
			if (armed && !m_arena.valid && !state.meleeOnly && !botHasArmor && !beingShotByTarget && dist > 420.0f)
				combatScore -= 24.0f;

			// If target is well outside our best loaded weapon's effective range (e.g. shotgun at 1500u),
			// don't drop looting/ring rotation to take a bad fight unless the enemy is actively shooting us!
			if (armed && !state.meleeOnly && bestWepRange > 0.0f && dist > bestWepRange * 1.15f && !beingShotByTarget)
			{
				const float overRatio = Clamp((dist - bestWepRange) / (std::max)(400.0f, bestWepRange), 0.0f, 1.0f);
				combatScore -= 24.0f + overRatio * 26.0f;
			}

			if (dist < 460.0f && armed)
				combatScore += 14.0f;

			const int totalHP = pBot->GetHealth() + pBot->GetShieldHealth();
			if (totalHP < 65 && dist > 580.0f && !state.meleeOnly)
				combatScore -= 24.0f;

			// Ring-first discipline: when in the storm or outside an actively closing ring,
			// keep rotating to zone (bots still return fire on the move!) instead of stopping
			// to full-commit to a duel, unless an enemy is point-blank blocking our path.
			if (outsideCurrentRing)
				combatScore -= (dist < 320.0f && state.hasTargetLOS) ? 14.0f : 36.0f;
			else if (ringEdgeUrgent)
				combatScore -= (dist < 360.0f && state.hasTargetLOS) ? 12.0f : 30.0f;
			else if (ringClosingOutsideNext)
				combatScore -= (dist < 400.0f && state.hasTargetLOS) ? 8.0f : 22.0f;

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
			if (pMate->GetTeamNum() != myTeam || myTeam <= 0 || !pBot->DoesShareRealms(*pMate))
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

		bool hasLeaderFormTarget = false;
		Vector3D leaderFormTarget(0.0f, 0.0f, 0.0f);
		float cachedLeaderDist = 0.0f;

		if (pLeader)
		{
			const Vector3D leaderPos = pLeader->GetAbsOrigin();
			const float leaderDist = (leaderPos - origin).Length();
			cachedLeaderDist = leaderDist;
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

			hasLeaderFormTarget = true;
			leaderFormTarget = formTarget;

			if (leaderDist > maxLeaderDist)
				consider(BOT_GOAL_FOLLOW_LEADER, 85.0f, formTarget, true);
			else if (leaderDist > 580.0f)
				consider(BOT_GOAL_FOLLOW_LEADER, 42.0f, formTarget, true);
		}

		// 6. Default Roam / Patrol
		if (!state.hasRoamTarget || curTime >= state.nextRoamPickTime || (state.roamTarget - origin).Length() < 120.0f ||
			(state.lastPathFailed && state.currentGoal == BOT_GOAL_ROAM))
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

		// 7. Survival RL Policy Tactical Mode Guidance (MAPPO Actor Mode Head)
		if (pRLAct)
		{
			const bool rlArmedForCombat = state.meleeOnly || CBotCombat::HasAnyLoadedWeapon(pBot, m_infiniteAmmo);
			const float rlTargetDist = (pTarget && pTarget->IsAlive()) ? (pTarget->GetAbsOrigin() - origin).Length() : 99999.0f;
			const float rlBestRange = state.meleeOnly ? 320.0f : CBotCombat::GetBestWeaponMaxRange(pBot, m_infiniteAmmo);
			const bool rlBeingShot = (pTarget && state.lastAttackerEdict == pTarget->GetEdict() && (curTime - state.lastDamagedTime) < 3.5f);
			const bool rlRingUrgent = outsideCurrentRing || ringEdgeUrgent || ringClosingOutsideNext;
			const bool rlPointBlankSelfDefense = (pTarget && state.hasTargetLOS && rlTargetDist < (outsideCurrentRing ? 300.0f : 380.0f));
			const bool rlUndergearedForRange = (!m_arena.valid && !state.meleeOnly && !botHasArmor && !rlBeingShot && rlTargetDist > 420.0f);
			const bool rlCanFightTarget = (pTarget && pTarget->IsAlive()) &&
				(rlArmedForCombat ? (rlTargetDist <= rlBestRange * 1.15f || rlBeingShot) : (rlTargetDist < 155.0f)) &&
				(!rlRingUrgent || rlPointBlankSelfDefense) && !rlUndergearedForRange;

			switch (pRLAct->mode)
			{
			case SkyhookRL::RL_MODE_PUSH:
				if (rlCanFightTarget)
				{
					state.peekState = PEEK_NONE;
					state.seekingCover = false;
					const float boost = rlRingUrgent ? 10.0f : 30.0f;
					consider(BOT_GOAL_COMBAT, state.lastGoalScores[BOT_GOAL_COMBAT] + boost, pTarget->GetAbsOrigin(), true);
				}
				else if (!rlArmedForCombat && !rlRingUrgent && hasScriptOrder && state.scriptOrder.goalType == BOT_GOAL_LOOT)
				{
					consider(BOT_GOAL_LOOT, state.lastGoalScores[BOT_GOAL_LOOT] + 24.0f, state.scriptOrder.targetPos, true);
				}
				break;
			case SkyhookRL::RL_MODE_COVER_PEEK:
				if (rlCanFightTarget)
				{
					if (state.peekState == PEEK_NONE && curTime >= state.nextCoverSearchTime)
					{
						state.nextCoverSearchTime = curTime + 1.0f;
						CoverPeekCandidate_t cand{};
						if (CBotCombat::FindCoverAndPeekPair(pBot, pTarget->GetAbsOrigin(), 900.0f, cand))
						{
							state.coverPos = cand.coverPos;
							state.peekPos = cand.peekPos;
							state.altPeekPos = cand.altPeekPos;
							state.hasAltPeek = cand.hasAltPeek;
							state.isHeadglitchCover = cand.isHeadglitch;
							state.peekState = PEEK_MOVE_TO_COVER;
							state.seekingCover = true;
							state.coverUntilTime = curTime + 4.5f;
						}
					}
					const float boost = rlRingUrgent ? 8.0f : 28.0f;
					consider(BOT_GOAL_COMBAT, state.lastGoalScores[BOT_GOAL_COMBAT] + boost, pTarget->GetAbsOrigin(), true);
				}
				else if (!rlArmedForCombat && !rlRingUrgent && hasScriptOrder && state.scriptOrder.goalType == BOT_GOAL_LOOT)
				{
					consider(BOT_GOAL_LOOT, state.lastGoalScores[BOT_GOAL_LOOT] + 24.0f, state.scriptOrder.targetPos, true);
				}
				break;
			case SkyhookRL::RL_MODE_STRAFE_DUEL:
				if (rlCanFightTarget)
				{
					const float boost = rlRingUrgent ? 8.0f : 26.0f;
					consider(BOT_GOAL_COMBAT, state.lastGoalScores[BOT_GOAL_COMBAT] + boost, pTarget->GetAbsOrigin(), true);
				}
				else if (!rlArmedForCombat && !rlRingUrgent && hasScriptOrder && state.scriptOrder.goalType == BOT_GOAL_LOOT)
				{
					consider(BOT_GOAL_LOOT, state.lastGoalScores[BOT_GOAL_LOOT] + 24.0f, state.scriptOrder.targetPos, true);
				}
				break;
			case SkyhookRL::RL_MODE_RETREAT_HEAL:
				if (hasScriptOrder && state.scriptOrder.goalType == BOT_GOAL_HEAL)
				{
					consider(BOT_GOAL_HEAL, 96.0f, state.scriptOrder.targetPos, true);
				}
				else if (pBot->GetHealth() < 85 || (pBot->GetShieldHealthMax() > 0 && pBot->GetShieldHealth() < pBot->GetShieldHealthMax()))
				{
					// Disengage smoothly toward cover or ring without crouching motionless when no heal consumable is active!
					Vector3D retreatPos{};
					if (pTarget && CBotCombat::FindNearbyCoverPoint(pBot, pTarget->GetAbsOrigin(), retreatPos) &&
						(retreatPos - origin).Length2D() > 140.0f)
					{
						consider(BOT_GOAL_OBJECTIVE, 86.0f, retreatPos, true);
					}
					else if (m_ring.valid && m_ring.currentRadius > 100.0f)
					{
						const Vector3D safeCenter = (m_ring.nextRadius > 50.0f) ? m_ring.nextCenter : m_ring.center;
						consider(BOT_GOAL_RING_ROTATE, 78.0f, safeCenter, true);
					}
				}
				break;
			case SkyhookRL::RL_MODE_LOOT:
				if (hasScriptOrder && state.scriptOrder.goalType == BOT_GOAL_LOOT)
					consider(BOT_GOAL_LOOT, state.lastGoalScores[BOT_GOAL_LOOT] + 28.0f, state.scriptOrder.targetPos, true);
				break;
			case SkyhookRL::RL_MODE_RING_ROTATE:
				if (m_ring.valid && m_ring.currentRadius > 100.0f)
				{
					const Vector3D safeCenter = (m_ring.nextRadius > 50.0f) ? m_ring.nextCenter : m_ring.center;
					const Vector3D rotTarget = (hasScriptOrder && state.scriptOrder.goalType == BOT_GOAL_RING_ROTATE)
						? state.scriptOrder.targetPos : safeCenter;
					const float floorScore = rlRingUrgent ? 114.0f : 86.0f;
					consider(BOT_GOAL_RING_ROTATE, (std::max)(floorScore, state.lastGoalScores[BOT_GOAL_RING_ROTATE] + 28.0f), rotTarget, true);
				}
				break;
			case SkyhookRL::RL_MODE_ROAM_HUNT:
				if (hasScriptOrder && (state.scriptOrder.goalType == BOT_GOAL_OBJECTIVE || state.scriptOrder.goalType == BOT_GOAL_ROAM))
					consider(state.scriptOrder.goalType, state.lastGoalScores[state.scriptOrder.goalType] + 26.0f, state.scriptOrder.targetPos, true);
				else if (state.hasRoamTarget)
					consider(BOT_GOAL_ROAM, 48.0f, state.roamTarget, true);
				break;
			case SkyhookRL::RL_MODE_THIRD_PARTY:
			{
				const BotRLState_t* rlSt = g_BotRLBridge.GetRLState(pBot->GetEdict());
				if (!rlRingUrgent && rlArmedForCombat && botHasArmor && rlSt && rlSt->ctx.hasThirdParty && curTime <= rlSt->ctx.thirdPartyExpire)
					consider(BOT_GOAL_OBJECTIVE, (std::max)(82.0f, state.lastGoalScores[BOT_GOAL_OBJECTIVE] + 30.0f), rlSt->ctx.thirdPartyPos, true);
				else if (rlCanFightTarget)
					consider(BOT_GOAL_COMBAT, state.lastGoalScores[BOT_GOAL_COMBAT] + (rlRingUrgent ? 8.0f : 24.0f), pTarget->GetAbsOrigin(), true);
				break;
			}
			case SkyhookRL::RL_MODE_REGROUP:
				if (hasScriptOrder && state.scriptOrder.goalType == BOT_GOAL_REVIVE)
					consider(BOT_GOAL_REVIVE, 96.0f, state.scriptOrder.targetPos, true);
				else if (hasLeaderFormTarget && cachedLeaderDist > 340.0f)
					consider(BOT_GOAL_FOLLOW_LEADER, (std::max)(74.0f, state.lastGoalScores[BOT_GOAL_FOLLOW_LEADER] + 28.0f), leaderFormTarget, true);
				break;
			case SkyhookRL::RL_MODE_REVIVE:
			{
				const BotRLState_t* rlSt = g_BotRLBridge.GetRLState(pBot->GetEdict());
				if (rlSt && rlSt->ctx.allyDowned)
				{
					// Neural policy explicitly chose to stick a combat/tactical revive!
					const float revScore = rlSt->ctx.downedAllySafe ? 108.0f : 96.0f;
					consider(BOT_GOAL_REVIVE, revScore, rlSt->ctx.downedAllyPos, true);
				}
				else if (hasScriptOrder && state.scriptOrder.goalType == BOT_GOAL_REVIVE)
				{
					consider(BOT_GOAL_REVIVE, 96.0f, state.scriptOrder.targetPos, true);
				}
				break;
			}
			case SkyhookRL::RL_MODE_USE_MOBILITY:
			{
				const BotRLState_t* rlSt = g_BotRLBridge.GetRLState(pBot->GetEdict());
				const bool mobAllowed = (curTime >= state.ziplineCooldownUntil) &&
					rlSt && (rlSt->ctx.mobilityType != SkyhookRL::MOBILITY_NONE) &&
					(curTime <= rlSt->ctx.mobilityExpire) && (rlSt->ctx.mobilityGoalGain >= 0.22f);
				if (mobAllowed)
				{
					consider(BOT_GOAL_OBJECTIVE, 92.0f, rlSt->ctx.mobilityEntryPos, true);
				}
				else if (m_ring.valid && m_ring.currentRadius > 100.0f)
				{
					const Vector3D safeCenter = (m_ring.nextRadius > 50.0f) ? m_ring.nextCenter : m_ring.center;
					consider(BOT_GOAL_RING_ROTATE, 82.0f, safeCenter, true);
				}
				break;
			}
			default:
				break;
			}
		}

		if (bestGoal != state.currentGoal)
		{
			state.currentGoal = bestGoal;
			state.goalActiveSince = curTime;
			const bool isReactiveGoal = (bestGoal == BOT_GOAL_COMBAT || bestGoal == BOT_GOAL_HEAL ||
				bestGoal == BOT_GOAL_REVIVE || bestGoal == BOT_GOAL_SKYDIVE);
			state.goalCommitUntil = curTime + (isReactiveGoal ? 1.50f : 4.50f);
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

		// Perception: find best enemy target (with Virtual Squad Leader focus-fire) & share with squad
		CPlayer* pTarget = nullptr;
		const bool inSkydiveOrPlane = pPlayer->IsSkydiving() || pPlayer->GetMoveParentHandle().IsValid();
		const int botTeamIdx = pPlayer->GetTeamNum() & 63;
		const BotSquadBrain_t& sqBrain = m_squadBrains[botTeamIdx];
		const int squadFocus = ((curTime - sqBrain.lastUpdateTime) < 5.0f) ? sqBrain.focusTargetEdict : -1;
		if (bot_allow_combat.GetBool() && !autoplayer_suppress_autocombat.GetBool() &&
			!pPlayer->IsDowned() && !inSkydiveOrPlane)
		{
			pTarget = CBotCombat::UpdateTargetSelection(pPlayer, state, canSpendBudget, curTime, m_arena.valid, squadFocus);
			if (pTarget && state.hasTargetLOS && canSpendBudget)
				ShareThreatWithSquad(pPlayer, pTarget, curTime);
		}

		float forwardMove = 0.0f;
		float sideMove = 0.0f;
		int buttons = 0;
		QAngle desiredAngles = state.viewAngles;
		WeaponInventorySlot_t weaponSelect = WEAPON_INVENTORY_SLOT_INVALID;

		// Track zipline mount/dismount transitions so bots NEVER hop back & forth or spam a zipline!
		const bool isZipNow = pPlayer->IsZiplining();
		if (isZipNow && !state.wasZiplining)
		{
			state.ziplineStartTime = curTime;
			state.mobMountStartTime = -1.0f;
		}
		else if (!isZipNow && state.wasZiplining)
		{
			state.ziplineCooldownUntil = curTime + 22.0f;
			state.mobMountStartTime = -1.0f;
			state.nextRepathTime = curTime;
		}
		state.wasZiplining = isZipNow;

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
			// Query Survival RL policy (local MLP or live PPO trainer) at 10 Hz
			SkyhookRL::BotActEntry_t rlAct{};
			const bool hasRLAct = g_BotRLBridge.StepAndGetAction(pPlayer, state, pTarget, m_ring, m_infiniteAmmo, curTime, rlAct);

			Vector3D goalPos(0.0f, 0.0f, 0.0f);
			bool hasGoalPos = false;
			const BotGoalType_e goal = EvaluateUtilityGoal(pPlayer, state, pTarget, curTime, goalPos, hasGoalPos, hasRLAct ? &rlAct : nullptr);
			state.goalPos = goalPos;
			state.hasGoalPos = hasGoalPos;

			if (goal != BOT_GOAL_COMBAT || !state.hasTargetLOS)
				state.isADSLocked = false;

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
					const float spd = pPlayer->GetSkydiveSpeed();

					// Authentic Apex Wave-Dive & Glide Steering:
					// - Far from POI: level glide (10°) while fast (>1340), brief speed dip (48°) if <1260
					// - Mid approach: match glide slope directly onto the POI
					// - Directly overhead (<950u): steep dive straight onto the POI loot!
					float pitch = 14.0f;
					if (horiz < 950.0f)
					{
						pitch = Clamp(directPitch + 8.0f, 58.0f, 84.0f);
					}
					else if (horiz > heightAbove * 1.05f)
					{
						if (spd > 1340.0f)      pitch = 10.0f;
						else if (spd < 1260.0f) pitch = 48.0f;
						else                    pitch = 22.0f;
					}
					else
					{
						pitch = Clamp(directPitch, 16.0f, 62.0f);
					}

					const float yaw = (horiz > 220.0f)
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

				// Expire cover-peek state if enemy rushed point-blank, timer expired, dry on ammo,
				// or target moved outside active weapon range!
				CWeaponX* pPeekWep = CBotCombat::GetActiveWeapon(pPlayer);
				const bool peekOutOfRange = (!state.meleeOnly && CBotCombat::IsFirearmWeapon(pPeekWep, pPlayer) &&
					targetDist > CBotCombat::ClassifyWeapon(CBotCombat::GetWeaponNameSafe(pPlayer, pPeekWep)).maxDist * 1.05f);
				const bool peekUnarmed = (!state.meleeOnly && !CBotCombat::HasAnyLoadedWeapon(pPlayer, m_infiniteAmmo));
				if (state.meleeOnly || targetDist < 260.0f || peekOutOfRange || peekUnarmed ||
					(state.peekState != PEEK_NONE && curTime >= state.coverUntilTime))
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
							desiredAngles = VectorToAngles(CBotCombat::ComputeCornerPreAimPoint(state, curTime) - CBotCombat::GetEyePosition(pPlayer));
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
						desiredAngles = VectorToAngles(CBotCombat::ComputeCornerPreAimPoint(state, curTime) - CBotCombat::GetEyePosition(pPlayer));

						// Top off clip safely while tucked behind cover!
						if (pAct && CBotCombat::IsFirearmWeapon(pAct, pPlayer) && !reloading &&
							pAct->GetAmmoInClip() < 10 && curTime >= state.reloadCooldownUntil)
						{
							buttons |= BOT_IN_RELOAD;
							state.reloadCooldownUntil = curTime + 1.4f;
						}

						// Ready to peek out once reloaded & brief cover pause done (unless critically low).
						// If emptyClip persists past peekPhaseUntil with no active reload (0 reserve ammo),
						// abort cover-peek instead of deadlocking crouched forever!
						if (!reloading && curTime >= state.peekPhaseUntil)
						{
							if (emptyClip)
							{
								state.peekState = PEEK_NONE;
								state.seekingCover = false;
							}
							else if (lowOnShield && (curTime - state.lastDamagedTime) < 1.5f)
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
							desiredAngles = VectorToAngles(CBotCombat::ComputeCornerPreAimPoint(state, curTime) - CBotCombat::GetEyePosition(pPlayer));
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
						// Check if target is outside our active weapon's effective range (e.g. shotgun-only bot closing in):
						// instead of standing in the open strafing uselessly, push in via NavMesh & cover until in range!
						CWeaponX* pActWep = CBotCombat::GetActiveWeapon(pPlayer);
						const WeaponCombatRange_t actWc = CBotCombat::ClassifyWeapon(CBotCombat::GetWeaponNameSafe(pPlayer, pActWep));
						const bool outOfWeaponRange = !state.meleeOnly && CBotCombat::IsFirearmWeapon(pActWep, pPlayer) &&
							(targetDist > actWc.maxDist * 1.05f);

						if (state.climbingHighGround)
						{
							const Vector3D myOrg = pPlayer->GetAbsOrigin();
							const bool hgOnGround = (pPlayer->GetFlags() & BOT_FL_ONGROUND) != 0;
							const bool hgCracked = (pPlayer->GetShieldHealth() <= 0 && pPlayer->GetHealth() < 75);
							if (hgCracked || curTime >= state.highGroundCommitUntil ||
								(hgOnGround && myOrg.z >= state.highGroundGoalPos.z - 12.0f && (myOrg - state.highGroundGoalPos).Length2D() < 110.0f))
							{
								state.climbingHighGround = false;
							}
							else
							{
								state.SetSubState("CLIMB_HIGHGROUND");
								QAngle moveLook{};
								m_navigator.UpdateLocomotion(pPlayer, state, state.highGroundGoalPos, 52.0f, true,
									canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook);
								desiredAngles = moveLook;
							}
						}

						if (!state.climbingHighGround && outOfWeaponRange)
						{
							state.SetSubState("CLOSE_RANGE");
							QAngle moveLook{};
							m_navigator.UpdateLocomotion(pPlayer, state, threatPos, actWc.optimalDist, true,
								canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook);
							// Still run UpdateCombatInputs so the bot immediately swaps to a longer-range secondary if it has one!
							float dummyFwd = 0.0f, dummySide = 0.0f;
							CBotCombat::UpdateCombatInputs(pPlayer, pTarget, state, diff, curTime, dt,
								desiredAngles, dummyFwd, dummySide, buttons, weaponSelect, m_infiniteAmmo);
							state.isADSLocked = false;
							buttons &= ~BOT_IN_ZOOM;
							desiredAngles = moveLook;
						}
						else if (!state.climbingHighGround)
						{
							// EQS Tactical High-Ground Climbing in Combat:
							// When fighting on low ground while healthy at mid-range, proactively scan for nearby
							// climbable shipping containers, crates, or 1-story roofs (+42..+168u) with firing LOS!
							const Vector3D myOrg = pPlayer->GetAbsOrigin();
							const int totalHP = pPlayer->GetHealth() + pPlayer->GetShieldHealth();
							if (!state.meleeOnly && canSpendBudget && curTime >= state.nextHighGroundScanTime &&
								totalHP >= 110 && targetDist > 340.0f && targetDist < 1450.0f &&
								myOrg.z < threatPos.z + 36.0f && (pPlayer->GetFlags() & BOT_FL_ONGROUND))
							{
								state.nextHighGroundScanTime = curTime + 5.5f;
								Vector3D hgApproach{}, hgTop{};
								float hgWallYaw = 0.0f;
								if (m_navigator.FindCombatHighGroundLedge(pPlayer, threatPos, hgApproach, hgTop, hgWallYaw))
								{
									state.climbingHighGround = true;
									state.highGroundGoalPos = hgTop;
									state.highGroundCommitUntil = curTime + 3.8f;
									state.climbWallYaw = hgWallYaw;
									state.hasClimbWallYaw = true;
									state.climbTargetZ = hgTop.z;
									state.nextHighGroundScanTime = curTime + 10.0f;
								}
							}

							state.SetSubState(hasRLAct ? SkyhookRL::RLModeName(rlAct.mode) : (state.meleeOnly ? "MELEE_RUSH" : "DUEL_LOS"));
							CBotCombat::UpdateCombatInputs(pPlayer, pTarget, state, diff, curTime, dt,
								desiredAngles, forwardMove, sideMove, buttons, weaponSelect, m_infiniteAmmo);

							// Apply Survival RL Micro-Combat controls (strafe, push/pull, crouch-weave, jump, ADS, ordnance, tactical, ultimate)
							if (hasRLAct && !state.meleeOnly)
							{
								sideMove = Clamp(rlAct.micro[0], -1.0f, 1.0f);
								forwardMove = Clamp(forwardMove * 0.35f + rlAct.micro[1] * 0.75f, -1.0f, 1.0f);
								// Never stand completely frozen like a statue during an open duel!
								if (fabsf(sideMove) < 0.22f && fabsf(forwardMove) < 0.22f)
								{
									sideMove = state.strafeDir * 0.65f;
									buttons |= (sideMove > 0.0f) ? BOT_IN_MOVERIGHT : BOT_IN_MOVELEFT;
								}

								// Convert RL crouch output into crisp human Apex crouch-weaving (brief 0.16-0.26s dips
								// with mandatory standing AD-strafe recovery) so bots never crab-walk crouched in fights!
								if (rlAct.micro[2] > 0.65f && curTime >= state.nextCrouchCheckTime)
								{
									const Vector3D bVel = pPlayer->GetAbsVelocity();
									const float bSpd = sqrtf(bVel.x * bVel.x + bVel.y * bVel.y);
									const float dipDur = (bSpd > 205.0f)
										? state.NextRandRange(0.24f, 0.34f) // Fast momentum slide
										: state.NextRandRange(0.16f, 0.25f); // Crisp standing crouch-weave dip
									state.crouchUntilTime = curTime + dipDur;
									state.nextCrouchCheckTime = state.crouchUntilTime + state.NextRandRange(0.60f, 1.15f);
								}
								if (curTime < state.crouchUntilTime)
									buttons |= BOT_IN_DUCK;
								else
									buttons &= ~BOT_IN_DUCK;

								// Rate-limit RL evasive jumps to occasional close-quarters hipfire hops
								// (never while ADSing at mid/long range, and never pogo-sticking on every landing!)
								if (rlAct.micro[3] > 0.80f &&
									(pPlayer->GetFlags() & BOT_FL_ONGROUND) &&
									!state.isADSLocked &&
									targetDist < 680.0f &&
									curTime >= state.nextRLJumpTime)
								{
									state.evasiveJumpUntil = (std::max)(state.evasiveJumpUntil, curTime + 0.14f);
									state.nextRLJumpTime = curTime + state.NextRandRange(2.2f, 3.8f);
									buttons |= BOT_IN_JUMP;
								}

								// Route RL ADS intent through Schmitt-trigger hysteresis + 0.75s minimum hold
								// and NEVER lock ADS on an empty or out-of-range weapon!
								const bool wepReloading = (pActWep && pActWep->IsInReload());
								const bool wepCanFireNow = CBotCombat::IsFirearmWeapon(pActWep, pPlayer) && !wepReloading &&
									(pActWep->GetAmmoInClip() > 0 || (actWc.overheatNoClip && (m_infiniteAmmo || pActWep->GetAmmoInStockpile() > 0))) &&
									(targetDist <= actWc.maxDist * 1.15f);
								if (!wepCanFireNow || targetDist < 175.0f || curTime < state.evasiveJumpUntil)
								{
									state.isADSLocked = false;
								}
								else if (!state.isADSLocked && rlAct.micro[4] > 0.56f && targetDist > 235.0f)
								{
									state.isADSLocked = true;
									state.adsLockUntil = curTime + 0.75f;
								}
								else if (state.isADSLocked && curTime >= state.adsLockUntil &&
									rlAct.micro[4] < 0.30f && targetDist < actWc.optimalDist)
								{
									state.isADSLocked = false;
								}
								if (state.isADSLocked)
									buttons |= BOT_IN_ZOOM;
								else
									buttons &= ~BOT_IN_ZOOM;

								// Ordnance throw (Frag/Arc/Thermite) when enemy at mid-range or behind cover
								const BotRLState_t* rlSt = g_BotRLBridge.GetRLState(pPlayer->GetEdict());
								if (rlAct.micro[6] > 0.78f && rlSt && rlSt->ctx.hasOrdnance &&
									curTime >= state.nextOrdnanceTime && targetDist > 340.0f && targetDist < 2200.0f)
								{
									buttons |= BOT_IN_OFFHAND0;
									state.nextOrdnanceTime = curTime + 5.5f;
									g_BotRLBridge.OnBotUsedAbilityOrOrdnance(pPlayer->GetEdict(), true, true, curTime);
								}
								if (rlAct.micro[7] > 0.78f && !autoplayer_disable_abilities.GetBool() &&
									rlSt && rlSt->ctx.tacticalReady && (curTime - rlSt->lastAbilityUseTime) > 3.0f)
								{
									buttons |= BOT_IN_OFFHAND1;
									g_BotRLBridge.OnBotUsedAbilityOrOrdnance(pPlayer->GetEdict(), false, true, curTime);
								}
								if (rlAct.micro[8] > 0.85f && !autoplayer_disable_abilities.GetBool() &&
									rlSt && rlSt->ctx.ultimateReady && (curTime - rlSt->lastAbilityUseTime) > 5.0f)
								{
									buttons |= BOT_IN_OFFHAND4;
									g_BotRLBridge.OnBotUsedAbilityOrOrdnance(pPlayer->GetEdict(), false, true, curTime);
								}
							}
						}
					}
					else if (CBotCombat::UpdateSuppressiveFire(pPlayer, pTarget, state, diff, curTime, dt,
						desiredAngles, forwardMove, sideMove, buttons, m_infiniteAmmo))
					{
						state.SetSubState("SUPPRESS_FIRE");
					}
					else
					{
						const bool swingCracked = (sqBrain.crackedTargetEdict == pTarget->GetEdict() &&
							curTime < sqBrain.crackedExpireTime && (pPlayer->GetHealth() + pPlayer->GetShieldHealth()) >= 110);
						const float lastKnownDist = (state.lastKnownTargetPos - pPlayer->GetAbsOrigin()).Length2D();
						const bool useFlankRoute = !swingCracked && !state.meleeOnly && (state.squadRole == 1 || state.squadRole == 2) &&
							lastKnownDist > 340.0f && lastKnownDist < 1500.0f;

						state.SetSubState(state.inStuckEscape ? "CHASE:STUCK_ESC"
							: (swingCracked ? "SQUAD:SWING_CRACKED" : (useFlankRoute ? "SQUAD:FLANK" : "CHASE_TARGET")));
						QAngle moveLook{};
						const Vector3D* pFlankAvoid = useFlankRoute ? &state.lastKnownTargetPos : nullptr;
						m_navigator.UpdateLocomotion(pPlayer, state, state.lastKnownTargetPos, 85.0f, true,
							canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook, pFlankAvoid);

						// Corner Pre-Aim: look along corridor corner while far, hold peek corner when close!
						if (lastKnownDist < 520.0f)
							desiredAngles = VectorToAngles(CBotCombat::ComputeCornerPreAimPoint(state, curTime) - CBotCombat::GetEyePosition(pPlayer));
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
			else if (pPlayer->IsZiplining())
			{
				state.SetSubState("RIDING_ZIPLINE");
				const BotRLState_t* rlSt = g_BotRLBridge.GetRLState(pPlayer->GetEdict());
				const bool isZipTower = (rlSt && rlSt->ctx.mobilityType == SkyhookRL::MOBILITY_ZIP_TOWER);
				Vector3D lookPt = pPlayer->GetAbsOrigin() + Vector3D(0.0f, 0.0f, isZipTower ? 300.0f : 40.0f);
				if (rlSt && rlSt->ctx.mobilityType != SkyhookRL::MOBILITY_NONE)
					lookPt = rlSt->ctx.mobilityExitPos + Vector3D(0.0f, 0.0f, 36.0f);
				else if (hasGoalPos)
					lookPt = goalPos + Vector3D(0.0f, 0.0f, 36.0f);

				desiredAngles = VectorToAngles(lookPt - CBotCombat::GetEyePosition(pPlayer));
				forwardMove = 1.0f;
				sideMove = 0.0f;
				buttons |= BOT_IN_FORWARD;

				// On horizontal ziplines, require at least 1.4s of riding before allowing a tactical
				// zip-jump (unless actively taking damage) so bots never spam-hop at the entry!
				// On Zip Towers, stay attached all the way to the balloon for full redeploy skydive!
				if (!isZipTower)
				{
					const float rideTime = (state.ziplineStartTime > 0.0f) ? (curTime - state.ziplineStartTime) : 0.0f;
					const bool recentlyShot = ((curTime - state.lastDamagedTime) < 0.6f);
					if ((rideTime > 1.4f || recentlyShot) && hasRLAct && rlAct.micro[3] > 0.92f)
						buttons |= BOT_IN_JUMP;
					if (pTarget && state.hasTargetLOS && (state.meleeOnly || CBotCombat::HasAnyLoadedWeapon(pPlayer, m_infiniteAmmo)))
					{
						float dummyFwd = 0.0f, dummySide = 0.0f;
						CBotCombat::UpdateCombatInputs(pPlayer, pTarget, state, diff, curTime, dt,
							desiredAngles, dummyFwd, dummySide, buttons, weaponSelect, m_infiniteAmmo);
					}
				}
			}
			else if (goal == BOT_GOAL_REVIVE)
			{
				state.SetSubState("REVIVE_ALLY");
				if (hasGoalPos)
				{
					QAngle moveLook{};
					const bool arrived = m_navigator.UpdateLocomotion(pPlayer, state, goalPos, 92.0f, true,
						canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook);
					desiredAngles = VectorToAngles((goalPos + Vector3D(0, 0, 20)) - CBotCombat::GetEyePosition(pPlayer));

					// Allow tactical cover/smoke/dome/drone right as we arrive for a combat revive!
					const BotRLState_t* rlSt = g_BotRLBridge.GetRLState(pPlayer->GetEdict());
					if (hasRLAct && rlAct.micro[7] > 0.72f && !autoplayer_disable_abilities.GetBool() &&
						rlSt && rlSt->ctx.tacticalReady && (curTime - rlSt->lastAbilityUseTime) > 4.0f &&
						(goalPos - pPlayer->GetAbsOrigin()).Length2D() < 260.0f)
					{
						buttons |= BOT_IN_OFFHAND1;
						g_BotRLBridge.OnBotUsedAbilityOrOrdnance(pPlayer->GetEdict(), false, pTarget != nullptr, curTime);
					}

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
				// LOOT, RING_ROTATE, OBJECTIVE, FOLLOW_LEADER, ROAM (+ World Mobility: Zipline/Tower/JumpPad/Portal)
				const BotRLState_t* mobRlSt = g_BotRLBridge.GetRLState(pPlayer->GetEdict());
				const bool activeMobilityMove = hasRLAct && (rlAct.mode == SkyhookRL::RL_MODE_USE_MOBILITY) &&
					(curTime >= state.ziplineCooldownUntil) &&
					mobRlSt && (mobRlSt->ctx.mobilityType != SkyhookRL::MOBILITY_NONE) &&
					(curTime <= mobRlSt->ctx.mobilityExpire) && (mobRlSt->ctx.mobilityGoalGain >= 0.22f);

				if (activeMobilityMove)
					state.SetSubState("RL:MOBL");
				else if (state.inStuckEscape)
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
					float arriveDist = (goal == BOT_GOAL_LOOT) ? 68.0f : 105.0f;
					if (activeMobilityMove)
					{
						if (mobRlSt->ctx.mobilityType == SkyhookRL::MOBILITY_JUMPPAD || mobRlSt->ctx.mobilityType == SkyhookRL::MOBILITY_PORTAL)
							arriveDist = 22.0f;
						else
							arriveDist = 72.0f;
					}

					QAngle moveLook{};
					const Vector3D* pAvoid = (pTarget && !activeMobilityMove && (goal == BOT_GOAL_RING_ROTATE || goal == BOT_GOAL_OBJECTIVE))
						? &state.lastKnownTargetPos : nullptr;
					const bool arrived = m_navigator.UpdateLocomotion(pPlayer, state, goalPos, arriveDist, true,
						canSpendBudget, curTime, dt, forwardMove, sideMove, buttons, moveLook, pAvoid);
					desiredAngles = moveLook;

					// World Mobility Mount & Launch Execution (Ziplines, Zip Towers, Jump Pads, Geysers, Portals)
					if (activeMobilityMove)
					{
						const Vector3D myPos = pPlayer->GetAbsOrigin();
						const float distMob2D = (mobRlSt->ctx.mobilityEntryPos - myPos).Length2D();
						const float distMobZ  = fabsf(mobRlSt->ctx.mobilityEntryPos.z - myPos.z);
						const uint8_t mobType = mobRlSt->ctx.mobilityType;
						if (mobType == SkyhookRL::MOBILITY_ZIPLINE || mobType == SkyhookRL::MOBILITY_ZIP_TOWER)
						{
							if (distMob2D <= 165.0f && distMobZ <= 115.0f)
							{
								if (state.mobMountStartTime < 0.0f)
									state.mobMountStartTime = curTime;

								// Strict 2.5s mount timeout: if a doorframe/obstruction prevents grabbing
								// the zipline, immediately abandon it for 25s and walk normally!
								if ((curTime - state.mobMountStartTime) > 2.5f)
								{
									state.ziplineCooldownUntil = curTime + 25.0f;
									state.mobMountStartTime = -1.0f;
									state.nextRepathTime = curTime;
								}
								else
								{
									// Aim slightly along the rope from the floor entry (not up into doorway lintels!)
									const Vector3D ropeAim = (mobType == SkyhookRL::MOBILITY_ZIP_TOWER)
										? (mobRlSt->ctx.mobilityEntryPos + Vector3D(0.0f, 0.0f, 110.0f))
										: (mobRlSt->ctx.mobilityEntryPos * 0.78f + mobRlSt->ctx.mobilityExitPos * 0.22f + Vector3D(0.0f, 0.0f, 52.0f));
									desiredAngles = VectorToAngles(ropeAim - CBotCombat::GetEyePosition(pPlayer));
									// Clean 5 Hz rising-edge USE pulse (not manic spamming)
									if ((state.commandNumber & 7) == 0)
										buttons |= BOT_IN_USE;
								}
							}
							else
							{
								state.mobMountStartTime = -1.0f;
							}
						}
						else if (mobType == SkyhookRL::MOBILITY_JUMPPAD)
						{
							state.mobMountStartTime = -1.0f;
							if (distMob2D <= 170.0f && rlAct.micro[2] > 0.55f && (pPlayer->GetFlags() & BOT_FL_ONGROUND))
								buttons |= BOT_IN_DUCK;
						}
					}
					else
					{
						state.mobMountStartTime = -1.0f;
					}

					// Mid-air Octane Jump Pad Double-Jump assist when launched at high speed!
					{
						const Vector3D airVel = pPlayer->GetAbsVelocity();
						const float airHoriz = sqrtf(airVel.x * airVel.x + airVel.y * airVel.y);
						if (!(pPlayer->GetFlags() & BOT_FL_ONGROUND) && airHoriz > 380.0f &&
							airVel.z < 180.0f && airVel.z > -220.0f &&
							hasRLAct && rlAct.micro[3] > 0.52f && (state.commandNumber & 3) == 0)
						{
							buttons |= BOT_IN_JUMP;
						}
					}

					// Survival RL Traversal Micro-Assist: obstacle/doorway steering, slide-jump tech, vaulting, door interaction & traversal abilities!
					if (hasRLAct && !arrived)
					{
						state.SetSubState(SkyhookRL::RLModeName(rlAct.mode));

						// Only apply subtle lateral RL bias when off-mesh near obstacles; NEVER fight a healthy
						// Detour NavMesh / Shared Road Graph corridor (prevents bots from veering into circles!)
						if (!state.navMeshActive && !state.usingGraphPath && state.cachedCenterClear < 140.0f)
							sideMove = Clamp(sideMove + rlAct.micro[0] * 0.16f, -1.0f, 1.0f);

						// Learned sprint->slide-jump movement tech on flat/downhill traversal
						// Match slideUntilTime == slideJumpAtTime (0.26s) so bots jump at peak slide speed instead of dragging into a crouch!
						const Vector3D curVel = pPlayer->GetAbsVelocity();
						const float curSpd = sqrtf(curVel.x * curVel.x + curVel.y * curVel.y);
						const bool onGround = (pPlayer->GetFlags() & BOT_FL_ONGROUND) != 0;
						if (onGround && rlAct.micro[2] > 0.62f && curSpd > 225.0f && curTime >= state.nextSlideTime && !state.cachedCliffAhead)
						{
							state.slideUntilTime = curTime + 0.26f;
							state.slideJumpAtTime = curTime + 0.26f;
							state.nextSlideTime = curTime + 1.85f;
						}
						// Rate-limit RL traversal hops (only when moving fast or clearing a nearby obstacle;
						// slide-jumps and navigator obstacle vaults already handle purposeful jumps!)
						if (onGround && !activeMobilityMove && !state.cachedCliffAhead &&
							rlAct.micro[3] > 0.84f && curTime >= state.nextRLJumpTime &&
							(curSpd > 210.0f || state.cachedCenterClear < 110.0f))
						{
							state.nextRLJumpTime = curTime + state.NextRandRange(2.6f, 4.5f);
							buttons |= BOT_IN_JUMP;
						}

						// Learned door open / kick interaction
						const bool doorRecent = (state.doorDetectedTime > 0.0f && (curTime - state.doorDetectedTime) < 0.75f);
						if (doorRecent && rlAct.micro[5] > 0.58f)
						{
							if ((state.commandNumber & 3) < 2)
								buttons |= BOT_IN_USE;
							if (state.consecutiveStuckCount >= 2 && curSpd < 40.0f)
								buttons |= BOT_IN_MELEE;
						}

						// Only fire RL tactical/ultimate triggers during traversal when an actual nearby threat exists
						// (prevents random RL exploration from freezing Crypto in his drone or pulling defensive abilities mid-sprint!)
						const BotRLState_t* rlSt = g_BotRLBridge.GetRLState(pPlayer->GetEdict());
						const bool hasNearbyThreat = (pTarget != nullptr) || (rlSt && rlSt->ctx.hasThirdParty && curTime <= rlSt->ctx.thirdPartyExpire);
						if (hasNearbyThreat && rlAct.micro[7] > 0.86f && !autoplayer_disable_abilities.GetBool() &&
							rlSt && rlSt->ctx.tacticalReady && (curTime - rlSt->lastAbilityUseTime) > 5.0f)
						{
							buttons |= BOT_IN_OFFHAND1;
							g_BotRLBridge.OnBotUsedAbilityOrOrdnance(pPlayer->GetEdict(), false, true, curTime);
						}
						if (hasNearbyThreat && rlAct.micro[8] > 0.90f && !autoplayer_disable_abilities.GetBool() &&
							rlSt && rlSt->ctx.ultimateReady && (curTime - rlSt->lastAbilityUseTime) > 10.0f)
						{
							buttons |= BOT_IN_OFFHAND4;
							g_BotRLBridge.OnBotUsedAbilityOrOrdnance(pPlayer->GetEdict(), false, true, curTime);
						}
					}

					if (arrived)
					{
						if (goal == BOT_GOAL_LOOT)
						{
							desiredAngles = VectorToAngles((goalPos + Vector3D(0, 0, 18)) - CBotCombat::GetEyePosition(pPlayer));
							buttons |= BOT_IN_USE;
						}
						else
						{
							// Immediately release arrived nav orders (OBJECTIVE / RING_ROTATE / ROAM / FOLLOW_LEADER)
							// so the bot smoothly transitions to its next waypoint instead of pausing 1-3s in place!
							if (state.scriptOrder.goalType == goal && curTime < state.scriptOrder.expireTime)
								state.scriptOrder.expireTime = curTime;
							if (goal == BOT_GOAL_ROAM)
								state.hasRoamTarget = false;
						}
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
				// (don't twist view away mid-wallclimb, or Apex cancels the mantle!)
				const bool activelyClimbing = pPlayer->IsWallClimbing() || (curTime < state.climbUntilTime);
				if (!activelyClimbing && pTarget && state.hasTargetLOS &&
					(state.meleeOnly || CBotCombat::HasAnyLoadedWeapon(pPlayer, m_infiniteAmmo)))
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

			// Ballistic ordnance arc when flushing an enemy hidden behind cover:
			// pitch slightly upward based on distance so Frags/Arc Stars/Thermites clear low cover!
			if ((buttons & BOT_IN_OFFHAND0) != 0 && pTarget && !state.hasTargetLOS)
			{
				const Vector3D flushPt = CBotCombat::ComputeCornerPreAimPoint(state, curTime);
				const Vector3D eye = CBotCombat::GetEyePosition(pPlayer);
				const float d = (flushPt - eye).Length2D();
				desiredAngles = VectorToAngles(flushPt - eye);
				desiredAngles.x = Clamp(desiredAngles.x - Clamp(d * 0.011f, 5.0f, 16.0f), -55.0f, 45.0f);
			}

			if (curTime < state.pendingWeaponUntil && state.pendingWeaponSlot != WEAPON_INVENTORY_SLOT_INVALID)
				weaponSelect = state.pendingWeaponSlot;

			// Protect active Apex wall-climbs across all states (combat push, cover, loot, rotate):
			// Apex cancels mantling if view yaw turns away from the wall or IN_JUMP/IN_FORWARD drops.
			if (pPlayer->IsWallClimbing() || (curTime < state.climbUntilTime && state.hasClimbWallYaw))
			{
				if (state.hasClimbWallYaw)
					desiredAngles = QAngle(-16.0f, state.climbWallYaw, 0.0f);
				forwardMove = 1.0f;
				sideMove = 0.0f;
				buttons = (buttons & ~(BOT_IN_DUCK | BOT_IN_ZOOM | BOT_IN_ATTACK)) | BOT_IN_FORWARD;
				if (!(pPlayer->GetFlags() & BOT_FL_ONGROUND) || pPlayer->IsWallClimbing() || (state.commandNumber % 6) != 0)
					buttons |= BOT_IN_JUMP;
			}
		}

		if (buttons & BOT_IN_ATTACK)
			buttons &= ~BOT_IN_SPEED;

		const float aimSpeedOverride = autoplayer_aimspeed.GetFloat();
		float turnSpeed = (aimSpeedOverride > 0.0f) ? aimSpeedOverride : diff.aimTurnSpeedDeg;
		if (inSkydiveOrPlane)
			turnSpeed = 260.0f;
		const float maxStep = turnSpeed * dt;
		state.viewAngles.x = ApproachAngle(state.viewAngles.x, Clamp(desiredAngles.x, -85.0f, 85.0f), maxStep);
		state.viewAngles.y = ApproachAngle(state.viewAngles.y, desiredAngles.y, maxStep);
		state.viewAngles.z = 0.0f;
		if (!std::isfinite(state.viewAngles.x)) state.viewAngles.x = 0.0f;
		if (!std::isfinite(state.viewAngles.y)) state.viewAngles.y = 0.0f;
		if (!std::isfinite(forwardMove)) forwardMove = 0.0f;
		if (!std::isfinite(sideMove)) sideMove = 0.0f;

		// Human-like Difficulty-Scaled Weapon Recoil Compensation:
		// Counter-pull active weapon viewpunch (pitch + yaw kick) smoothly based on diff.recoilControl
		// (32% on Easy up to 90% on Master) so full-auto sprays track targets instead of climbing skyward!
		QAngle finalCmdAngles = state.viewAngles;
		if (!inSkydiveOrPlane)
		{
			const Vector3D rawPunch = pPlayer->GetWeaponPunchAngles();
			const float punchX = std::isfinite(rawPunch.x) ? Clamp(rawPunch.x, -25.0f, 25.0f) : 0.0f;
			const float punchY = std::isfinite(rawPunch.y) ? Clamp(rawPunch.y, -25.0f, 25.0f) : 0.0f;
			const bool activeRecoil = (state.currentGoal == BOT_GOAL_COMBAT) && (fabsf(punchX) > 0.01f || fabsf(punchY) > 0.01f);
			const float targetCompX = activeRecoil ? (punchX * diff.recoilControl) : 0.0f;
			const float targetCompY = activeRecoil ? (punchY * diff.recoilControl * 0.85f) : 0.0f;
			const float compBlend = activeRecoil ? (0.42f + 0.36f * diff.difficulty) : 0.55f;
			state.recoilComp.x += (targetCompX - state.recoilComp.x) * compBlend;
			state.recoilComp.y += (targetCompY - state.recoilComp.y) * compBlend;
			state.recoilComp.z = 0.0f;

			finalCmdAngles.x = Clamp(state.viewAngles.x - state.recoilComp.x, -85.0f, 85.0f);
			finalCmdAngles.y = NormalizeAngle(state.viewAngles.y - state.recoilComp.y);
			finalCmdAngles.z = 0.0f;
		}
		else
		{
			state.recoilComp = Vector3D(0.0f, 0.0f, 0.0f);
		}

		cmd.viewangles = finalCmdAngles;
		cmd.viewState.cameraPos = CBotCombat::GetEyePosition(pPlayer);
		cmd.viewState.cameraAngles = finalCmdAngles;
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

			// Pure-Pursuit Lookahead Carrot + Proactive Obstacle Warning Marker
			if (state.hasLookaheadCarrot)
			{
				g_pDebugOverlay->AddSphereOverlay(state.lookaheadCarrotPos + Vector3D(0, 0, 22),
					10.0f, 8, 8, 40, 245, 255, 220, false, dur);
				g_pDebugOverlay->AddLineOverlay(origin + Vector3D(0, 0, 22),
					state.lookaheadCarrotPos + Vector3D(0, 0, 22), 40, 245, 255, false, dur);
			}
			if (state.lookaheadObstacleAhead)
			{
				g_pDebugOverlay->AddBoxOverlay(state.lookaheadObstaclePos,
					Vector3D(-8, -8, -8), Vector3D(8, 8, 8), 255, 130, 20, 220, true, dur);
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
				spd, state.usingGraphPath ? "GRAPH" : (state.navMeshActive ? "NM" : "GEO"),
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
		// A script can move a player between realms before the next bot command.
		if (!st || !gpGlobals || st->targetEdict <= 0 || st->targetEdict > gpGlobals->maxClients)
			return -1;
		return CBotCombat::IsValidEnemy(pPlayer, UTIL_PlayerByIndex(st->targetEdict)) ? st->targetEdict : -1;
	}

	bool CBotManager::HasTargetLOS(const CPlayer* pPlayer) const
	{
		const BotState_t* st = GetState(pPlayer);
		return st && st->hasTargetLOS && GetTargetEntIndex(pPlayer) > 0;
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
		if (!st || !pAttacker || pAttacker == pBot || !pBot->DoesShareRealms(*pAttacker))
			return;

		CBotCombat::RecordDamageFrom(*st, pAttacker, damage, curTime);
		g_BotRLBridge.OnBotTookDamage(pBot->GetEdict(), damage);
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

	void CBotManager::PrintNavMetrics() const
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		const int botCount = g_pServer ? g_pServer->GetNumFakeClients() : 0;
		m_navigator.PrintMetrics(curTime, botCount);
	}

	void CBotManager::ResetNavMetrics()
	{
		const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
		m_navigator.ResetMetrics(curTime);
		Msg(eDLL_T::SERVER, "[BotNavMetrics] Counters reset at t=%.1fs\n", curTime);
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

static void CC_BotNavMetrics_f(const CCommand& /*args*/)
{
	g_BotManager.PrintNavMetrics();
}

static void CC_BotNavMetricsReset_f(const CCommand& /*args*/)
{
	g_BotManager.ResetNavMetrics();
}

static void CC_BotNavSaveCache_f(const CCommand& /*args*/)
{
	g_BotManager.SaveNavCache();
}

static ConCommand bot_add("bot_add", CC_BotAdd_f, "Spawn N Skyhook AI bots: bot_add <count> [team]", FCVAR_RELEASE);
static ConCommand bot_fill("bot_fill", CC_BotFill_f, "Set automatic bot lobby fill target (0..60)", FCVAR_RELEASE);
static ConCommand kick_all_bots("kick_all_bots", CC_KickAllBots_f, "Remove all AI bots from the server", FCVAR_RELEASE);
static ConCommand bot_kick_all("bot_kick_all", CC_KickAllBots_f, "Remove all AI bots from the server", FCVAR_RELEASE);
static ConCommand bot_debug("bot_debug", CC_BotDebug_f, "Toggle/set bot AI debug overlay level (0..3)", FCVAR_RELEASE);
static ConCommand bot_debug_focus("bot_debug_focus", CC_BotDebugFocus_f, "Focus bot AI inspector on nearest bot (0), all (-1), or specific edict", FCVAR_RELEASE);
static ConCommand bot_nav_metrics("bot_nav_metrics", CC_BotNavMetrics_f, "Print live bot navigation KPI telemetry (NavMesh hit %, stuck/bot-min, lookahead detours, climbs)", FCVAR_RELEASE);
static ConCommand bot_nav_metrics_reset("bot_nav_metrics_reset", CC_BotNavMetricsReset_f, "Reset bot navigation KPI counters", FCVAR_RELEASE);
static ConCommand bot_nav_save_cache("bot_nav_save_cache", CC_BotNavSaveCache_f, "Persist the learned map road graph and bad-geo blacklist to platform/cfg/", FCVAR_RELEASE);
