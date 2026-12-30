//=============================================================================//
//
// Purpose: Skyhook Survival RL Bridge & Local Policy Inference Implementation (v2)
//
//=============================================================================//
#include "core/stdafx.h"
#include "bot_rl.h"
#include "bot_combat.h"
#include "bot_manager.h"
#include "game/server/player.h"
#include "game/server/util_server.h"
#include "game/server/r1/weapon_x.h"
#include "game/shared/r1/weapon_playerdata.h"
#include "engine/server/server.h"
#include "tier1/cvar.h"
#include <sys/stat.h>
#include <algorithm>
#include <chrono>
#include <cmath>

ConVar bot_rl_policy("bot_rl_policy", "1", FCVAR_RELEASE,
	"Use trained Survival RL neural policy (platform/cfg/bot_policy.bin) when present (0=scripted only, 1=RL hybrid).");
ConVar bot_rl_train("bot_rl_train", "0", FCVAR_RELEASE,
	"Stream Survival RL observations/rewards to external PPO trainer over localhost UDP (0=off, 1=training).");
ConVar bot_rl_port("bot_rl_port", "27950", FCVAR_RELEASE,
	"Localhost UDP port of the external Skyhook Survival RL PPO trainer.");
ConVar bot_rl_server_id("bot_rl_server_id", "0", FCVAR_RELEASE,
	"Instance ID (0..15) sent to the RL trainer when running multiple headless servers in parallel.");
ConVar bot_rl_temp("bot_rl_temp", "0.35", FCVAR_RELEASE,
	"Sampling temperature for local RL policy inference (0=deterministic argmax, 0.35=varied human-like).", true, 0.0f, true, 2.0f);
ConVar bot_rl_league_frac("bot_rl_league_frac", "0.35", FCVAR_RELEASE,
	"During RL training, fraction of teams running frozen opponent checkpoint/baseline for League Self-Play.", true, 0.0f, true, 0.75f);
ConVar bot_rl_radar_ms("bot_rl_radar_ms", "33", FCVAR_RELEASE,
	"Real-time interval in ms between live radar UDP snapshots sent to Skyhook RL Studio (33ms = 30 Hz).", true, 16.0f, true, 500.0f);
ConVar bot_rl_scenario("bot_rl_scenario", "0", FCVAR_RELEASE,
	"Survival RL curriculum scenario (0=Full Dropship BR, 1=Hot-Zone Geared Combat & Fast End-Ring).", true, 0.0f, true, 1.0f);

SkyhookBots::CBotRLBridge g_BotRLBridge;

namespace SkyhookBots
{
	static constexpr float kRLPi = 3.14159265358979323846f;
	static constexpr float kRLDegToRad = kRLPi / 180.0f;
	static constexpr float kRLDecisionInterval = 0.10f; // 10 Hz tactical + traversal + combat decisions
	static constexpr const char* kMainPolicyPath     = "platform/cfg/bot_policy.bin";
	static constexpr const char* kOpponentPolicyPath = "platform/cfg/bot_policy_opponent.bin";

	static inline float ClampRL(float v, float lo, float hi)
	{
		return (v < lo) ? lo : ((v > hi) ? hi : v);
	}

	static uint64_t GetFileMtime(const char* path)
	{
		struct _stat64 st{};
		if (_stat64(path, &st) == 0)
			return static_cast<uint64_t>(st.st_mtime);
		return 0;
	}

	static bool IsDeathmatchGamemode()
	{
		if (!g_pCVar) return false;
		ConVar* pGm = g_pCVar->FindVar("mp_gamemode");
		if (!pGm || !pGm->GetString()) return false;
		const char* gm = pGm->GetString();
		return (std::strstr(gm, "tdm") != nullptr ||
			std::strstr(gm, "gungame") != nullptr ||
			std::strstr(gm, "freedm") != nullptr ||
			std::strstr(gm, "fs_dm") != nullptr ||
			std::strstr(gm, "ffa") != nullptr);
	}

	static const char* ResolveModePolicyPath()
	{
		const char* modeSpecific = nullptr;
		if (g_pCVar)
		{
			ConVar* pGm = g_pCVar->FindVar("mp_gamemode");
			if (pGm && pGm->GetString() && pGm->GetString()[0] != '\0')
			{
				const char* gm = pGm->GetString();
				if (std::strstr(gm, "arena") != nullptr)
					modeSpecific = "platform/cfg/bot_policy_arenas.bin";
				else if (std::strstr(gm, "tdm") != nullptr || std::strstr(gm, "gungame") != nullptr ||
					std::strstr(gm, "freedm") != nullptr || std::strstr(gm, "fs_dm") != nullptr ||
					std::strstr(gm, "ffa") != nullptr)
					modeSpecific = "platform/cfg/bot_policy_dm.bin";
				else if (std::strstr(gm, "control") != nullptr || std::strstr(gm, "ctf") != nullptr ||
					std::strstr(gm, "winterexpress") != nullptr || std::strstr(gm, "hardpoint") != nullptr)
					modeSpecific = "platform/cfg/bot_policy_objective.bin";
				else if (std::strstr(gm, "survival") != nullptr)
					modeSpecific = "platform/cfg/bot_policy_survival.bin";
			}
		}
		if (modeSpecific && GetFileMtime(modeSpecific) != 0)
			return modeSpecific;
		return kMainPolicyPath;
	}

	CBotRLBridge::CBotRLBridge()
		: m_socket(static_cast<uintptr_t>(INVALID_SOCKET))
		, m_boundPort(0)
		, m_matchId(1)
		, m_nextReloadCheckTime(0.0f)
		, m_lastPolicyMtime(0)
		, m_lastRadarSendUs(0)
		, m_pendingObsCount(0)
	{
	}

	CBotRLBridge::~CBotRLBridge()
	{
		CloseSocket();
	}

	bool CBotRLBridge::IsTrainingActive() const
	{
		return bot_rl_train.GetBool();
	}

	const BotRLState_t* CBotRLBridge::GetRLState(int edict) const
	{
		if (edict <= 0 || edict >= kMaxBotSlots)
			return nullptr;
		return m_botRL[edict].active ? &m_botRL[edict] : nullptr;
	}

	void CBotRLBridge::OnLevelInit()
	{
		++m_matchId;
		m_pendingObsCount = 0;
		for (int i = 0; i < kMaxBotSlots; ++i)
			m_botRL[i] = BotRLState_t{};

		ReloadPolicies(true);
		if (bot_rl_train.GetBool())
			EnsureSocketOpen();
	}

	bool CBotRLBridge::ReloadPolicies(bool logResult)
	{
		const char* policyPath = ResolveModePolicyPath();
		const uint64_t mt = GetFileMtime(policyPath);
		bool loadedMain = false;
		if (mt != 0)
		{
			SkyhookRL::PolicyWeights_t tmp;
			if (tmp.LoadFromFile(policyPath))
			{
				m_mainPolicy = tmp;
				m_lastPolicyMtime = mt;
				loadedMain = true;
				if (logResult)
				{
					Msg(eDLL_T::SERVER, "[SkyhookRL] Loaded v%u policy '%s' (steps=%llu, updates=%u, meanRew=%.2f)\n",
						m_mainPolicy.header.version,
						policyPath,
						static_cast<unsigned long long>(m_mainPolicy.header.totalSteps),
						m_mainPolicy.header.totalUpdates,
						m_mainPolicy.header.meanEpisodeReward);
				}
			}
		}

		if (GetFileMtime(kOpponentPolicyPath) != 0)
		{
			SkyhookRL::PolicyWeights_t opp;
			if (opp.LoadFromFile(kOpponentPolicyPath))
				m_opponentPolicy = opp;
		}
		return loadedMain;
	}

	void CBotRLBridge::EnsureSocketOpen()
	{
		if (m_socket != static_cast<uintptr_t>(INVALID_SOCKET))
			return;

		SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		if (s == INVALID_SOCKET)
			return;

		u_long nonBlock = 1;
		ioctlsocket(s, FIONBIO, &nonBlock);

		int bufSize = 1024 * 1024;
		setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
		setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));

		sockaddr_in localAddr{};
		localAddr.sin_family = AF_INET;
		localAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		localAddr.sin_port = htons(0);
		if (bind(s, reinterpret_cast<sockaddr*>(&localAddr), sizeof(localAddr)) == SOCKET_ERROR)
		{
			closesocket(s);
			return;
		}

		m_socket = static_cast<uintptr_t>(s);
		m_boundPort = static_cast<uint16_t>(bot_rl_port.GetInt());
	}

	void CBotRLBridge::CloseSocket()
	{
		if (m_socket != static_cast<uintptr_t>(INVALID_SOCKET))
		{
			closesocket(static_cast<SOCKET>(m_socket));
			m_socket = static_cast<uintptr_t>(INVALID_SOCKET);
		}
	}

	void CBotRLBridge::OnBotReset(int edict, int team, float curTime)
	{
		if (edict <= 0 || edict >= kMaxBotSlots)
			return;

		const float leagueFrac = bot_rl_train.GetBool() ? bot_rl_league_frac.GetFloat() : 0.0f;
		const float teamHash = static_cast<float>((team * 2654435761u) & 0xFFFFu) / 65536.0f;
		const bool isOpp = (leagueFrac > 0.001f) && (teamHash < leagueFrac);
		m_botRL[edict].Reset(isOpp, curTime);
	}

	void CBotRLBridge::SyncScriptContext(int edict, float ammoFrac, float gearQuality,
		bool hasMeds, bool hasOrdnance, bool tacticalReady, bool ultimateReady,
		bool allyDowned, bool hasThirdParty, const Vector3D& thirdPartyPos, float curTime)
	{
		if (edict <= 0 || edict >= kMaxBotSlots)
			return;

		BotRLState_t& rl = m_botRL[edict];
		rl.ctx.ammoFrac       = ClampRL(ammoFrac, 0.0f, 1.0f);
		rl.ctx.gearQuality    = ClampRL(gearQuality, 0.0f, 1.0f);
		rl.ctx.hasMeds        = hasMeds;
		rl.ctx.hasOrdnance    = hasOrdnance;
		rl.ctx.tacticalReady  = tacticalReady;
		rl.ctx.ultimateReady  = ultimateReady;
		rl.ctx.allyDowned     = allyDowned;
		rl.ctx.hasThirdParty  = hasThirdParty;
		rl.ctx.thirdPartyPos  = thirdPartyPos;
		if (hasThirdParty)
			rl.ctx.thirdPartyExpire = curTime + 8.0f;
	}

	void CBotRLBridge::SyncWorldTacticsContext(int edict, bool allyDowned, const Vector3D& downedAllyPos,
		bool downedAllySafe, float downedAllyBleedFrac, bool isRevivingNow,
		int mobilityType, const Vector3D& mobilityEntryPos, const Vector3D& mobilityExitPos,
		float mobilityGoalGain, float curTime)
	{
		if (edict <= 0 || edict >= kMaxBotSlots)
			return;

		BotRLState_t& rl = m_botRL[edict];
		rl.ctx.allyDowned          = allyDowned;
		rl.ctx.downedAllyPos       = downedAllyPos;
		rl.ctx.downedAllySafe      = downedAllySafe;
		rl.ctx.downedAllyBleedFrac = ClampRL(downedAllyBleedFrac, 0.0f, 1.0f);
		rl.ctx.isRevivingNow       = isRevivingNow;

		const int clampedMob = (mobilityType >= 0 && mobilityType <= SkyhookRL::MOBILITY_PORTAL) ? mobilityType : 0;
		rl.ctx.mobilityType     = static_cast<uint8_t>(clampedMob);
		rl.ctx.mobilityEntryPos = mobilityEntryPos;
		rl.ctx.mobilityExitPos  = mobilityExitPos;
		rl.ctx.mobilityGoalGain = ClampRL(mobilityGoalGain, -1.0f, 1.0f);
		rl.ctx.mobilityExpire   = (clampedMob != SkyhookRL::MOBILITY_NONE) ? (curTime + 3.0f) : 0.0f;
	}

	void CBotRLBridge::OnBotTacticalEvent(int edict, float rewardDelta)
	{
		if (edict <= 0 || edict >= kMaxBotSlots || !m_botRL[edict].active)
			return;

		m_botRL[edict].pendingReward += rewardDelta;
		m_botRL[edict].episodeReward += rewardDelta;
	}

	void CBotRLBridge::OnBotDealtDamage(int attackerEdict, float damage, bool crackedShield, bool knocked, bool killed)
	{
		if (attackerEdict <= 0 || attackerEdict >= kMaxBotSlots || !m_botRL[attackerEdict].active)
			return;

		BotRLState_t& rl = m_botRL[attackerEdict];
		const bool isDM = IsDeathmatchGamemode();
		float rew = damage * (isDM ? 0.042f : 0.035f);
		if (crackedShield) rew += isDM ? 1.60f : 1.40f;
		if (knocked)       rew += 4.50f;
		if (killed)        rew += isDM ? 8.50f : 7.50f;

		// Extra credit for successful third-party plays or timely ordnance/ability damage
		if (rl.mode == SkyhookRL::RL_MODE_THIRD_PARTY && (knocked || killed || crackedShield))
			rew += 1.80f;

		rl.pendingReward += rew;
		rl.episodeReward += rew;
	}

	void CBotRLBridge::OnBotTookDamage(int victimEdict, float damage)
	{
		if (victimEdict <= 0 || victimEdict >= kMaxBotSlots || !m_botRL[victimEdict].active)
			return;

		const float rew = -damage * 0.025f;
		m_botRL[victimEdict].pendingReward += rew;
		m_botRL[victimEdict].episodeReward += rew;
	}

	void CBotRLBridge::OnBotLootEvent(int edict, float rewardBonus)
	{
		if (edict <= 0 || edict >= kMaxBotSlots || !m_botRL[edict].active)
			return;

		m_botRL[edict].pendingReward += rewardBonus;
		m_botRL[edict].episodeReward += rewardBonus;
	}

	void CBotRLBridge::OnBotWaypointCompleted(int edict, bool isFinalGoal, float curTime)
	{
		if (edict <= 0 || edict >= kMaxBotSlots || !m_botRL[edict].active)
			return;

		BotRLState_t& rl = m_botRL[edict];
		if (isFinalGoal)
		{
			if ((curTime - rl.lastGoalRewTime) >= 2.2f)
			{
				rl.pendingReward += 0.45f;
				rl.episodeReward += 0.45f;
				rl.lastGoalRewTime = curTime;
			}
			// Goal completed cleanly: release mode commit so bot can pick its next objective smoothly
			rl.modeCommitUntil = curTime;
		}
		else
		{
			if ((curTime - rl.lastWaypointRewTime) >= 0.35f)
			{
				rl.pendingReward += 0.12f;
				rl.episodeReward += 0.12f;
				rl.lastWaypointRewTime = curTime;
			}
		}
	}

	void CBotRLBridge::OnBotUsedAbilityOrOrdnance(int edict, bool isOrdnance, bool hasEnemyNearby, float curTime)
	{
		if (edict <= 0 || edict >= kMaxBotSlots || !m_botRL[edict].active)
			return;

		BotRLState_t& rl = m_botRL[edict];
		if (isOrdnance)
			rl.lastOrdnanceUseTime = curTime;
		else
			rl.lastAbilityUseTime = curTime;

		// Slight penalty for wasting ordnance/ability with no threats nearby; small positive for tactical use in fights
		const float rew = hasEnemyNearby ? 0.12f : -0.08f;
		rl.pendingReward += rew;
		rl.episodeReward += rew;
	}

	void CBotRLBridge::OnBotDied(int victimEdict, int placement, int totalSquads, float curTime)
	{
		if (victimEdict <= 0 || victimEdict >= kMaxBotSlots || !m_botRL[victimEdict].active)
			return;

		BotRLState_t& rl = m_botRL[victimEdict];
		const bool isDM = IsDeathmatchGamemode();
		float termRew = isDM ? -4.2f : -7.5f;
		// Extra penalty if killed while greedily reviving in the open during a fight
		if (rl.ctx.isRevivingNow)
			termRew -= 2.0f;
		if (!isDM && totalSquads > 2 && placement > 0)
		{
			if (placement <= 1)      termRew += 20.0f;
			else if (placement <= 3) termRew += 7.0f;
			else if (placement <= 5) termRew += 3.5f;
			else
			{
				const float outlastFrac = ClampRL(1.0f - static_cast<float>(placement - 1) / static_cast<float>(totalSquads), 0.0f, 1.0f);
				termRew += outlastFrac * 2.5f;
			}
		}

		rl.pendingReward += termRew;
		rl.episodeReward += termRew;

		if (bot_rl_train.GetBool() && !rl.isOpponentLeague)
		{
			SkyhookRL::BotObsEntry_t entry{};
			entry.edict  = static_cast<uint16_t>(victimEdict);
			entry.team   = 0;
			entry.flags  = 1u;
			entry.stepId = ++rl.stepId;
			entry.reward = rl.pendingReward;
			std::memcpy(entry.obs, rl.lastObs, sizeof(entry.obs));
			QueueTransition(entry);
		}
		rl.pendingReward = 0.0f;
		rl.active = false;
	}

	void CBotRLBridge::OnBotMatchWin(int edict, float curTime)
	{
		if (edict <= 0 || edict >= kMaxBotSlots || !m_botRL[edict].active)
			return;

		BotRLState_t& rl = m_botRL[edict];
		rl.pendingReward += 20.0f;
		rl.episodeReward += 20.0f;

		if (bot_rl_train.GetBool() && !rl.isOpponentLeague)
		{
			SkyhookRL::BotObsEntry_t entry{};
			entry.edict  = static_cast<uint16_t>(edict);
			entry.team   = 0;
			entry.flags  = 1u;
			entry.stepId = ++rl.stepId;
			entry.reward = rl.pendingReward;
			std::memcpy(entry.obs, rl.lastObs, sizeof(entry.obs));
			QueueTransition(entry);
		}
		rl.pendingReward = 0.0f;
	}

	void CBotRLBridge::OnMatchEnded(float curTime)
	{
		if (!bot_rl_train.GetBool())
			return;

		for (int i = 1; i < kMaxBotSlots; ++i)
		{
			BotRLState_t& rl = m_botRL[i];
			if (!rl.active)
				continue;

			if (!rl.isOpponentLeague)
			{
				SkyhookRL::BotObsEntry_t entry{};
				entry.edict  = static_cast<uint16_t>(i);
				entry.team   = 0;
				entry.flags  = 3u; // done | truncated
				entry.stepId = ++rl.stepId;
				entry.reward = rl.pendingReward;
				std::memcpy(entry.obs, rl.lastObs, sizeof(entry.obs));
				QueueTransition(entry);
			}
			rl.pendingReward = 0.0f;
			rl.active = false;
		}
		FlushObsBatch(curTime, 0);
	}

	void CBotRLBridge::QueueTransition(const SkyhookRL::BotObsEntry_t& entry)
	{
		if (m_pendingObsCount >= SkyhookRL::kMaxBotsPerPacket)
			FlushObsBatch(0.0f, 0);
		m_pendingObs[m_pendingObsCount++] = entry;
	}

	void CBotRLBridge::FlushObsBatch(float curTime, int tickCount)
	{
		if (m_pendingObsCount <= 0 || !bot_rl_train.GetBool())
		{
			m_pendingObsCount = 0;
			return;
		}

		EnsureSocketOpen();
		if (m_socket == static_cast<uintptr_t>(INVALID_SOCKET))
		{
			m_pendingObsCount = 0;
			return;
		}

		constexpr int kMaxPerDatagram = 12; // ~4 KB per datagram (well under UDP MTU/buffers)
		int offset = 0;
		sockaddr_in dst{};
		dst.sin_family = AF_INET;
		dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		dst.sin_port = htons(static_cast<uint16_t>(bot_rl_port.GetInt()));

		uint8_t buf[sizeof(SkyhookRL::ObsBatchHeader_t) + kMaxPerDatagram * sizeof(SkyhookRL::BotObsEntry_t)];

		while (offset < m_pendingObsCount)
		{
			const int n = (std::min)(kMaxPerDatagram, m_pendingObsCount - offset);
			SkyhookRL::ObsBatchHeader_t hdr{};
			hdr.magic    = SkyhookRL::kPacketMagic;
			hdr.type     = SkyhookRL::PKT_OBS_BATCH;
			hdr.serverId = static_cast<uint8_t>(bot_rl_server_id.GetInt() & 0xFF);
			hdr.count    = static_cast<uint16_t>(n);
			hdr.matchId  = m_matchId;
			hdr.tick     = static_cast<uint32_t>(tickCount);

			std::memcpy(buf, &hdr, sizeof(hdr));
			std::memcpy(buf + sizeof(hdr), &m_pendingObs[offset], n * sizeof(SkyhookRL::BotObsEntry_t));
			const int pktLen = static_cast<int>(sizeof(hdr) + n * sizeof(SkyhookRL::BotObsEntry_t));
			sendto(static_cast<SOCKET>(m_socket), reinterpret_cast<const char*>(buf), pktLen, 0,
				reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));

			offset += n;
		}

		m_pendingObsCount = 0;
	}

	void CBotRLBridge::PollIncomingPackets(float curTime)
	{
		if (m_socket == static_cast<uintptr_t>(INVALID_SOCKET))
			return;

		uint8_t buf[4096];
		for (int iter = 0; iter < 32; ++iter)
		{
			sockaddr_in from{};
			int fromLen = sizeof(from);
			const int len = recvfrom(static_cast<SOCKET>(m_socket), reinterpret_cast<char*>(buf), sizeof(buf), 0,
				reinterpret_cast<sockaddr*>(&from), &fromLen);
			if (len < static_cast<int>(sizeof(SkyhookRL::ActBatchHeader_t)))
				break;

			SkyhookRL::ActBatchHeader_t hdr{};
			std::memcpy(&hdr, buf, sizeof(hdr));
			if (hdr.magic != SkyhookRL::kPacketMagic)
				continue;

			if (hdr.type == SkyhookRL::PKT_RELOAD_POLICY)
			{
				ReloadPolicies(true);
				continue;
			}

			if (hdr.type == SkyhookRL::PKT_ACT_BATCH)
			{
				const int maxCount = (len - static_cast<int>(sizeof(hdr))) / static_cast<int>(sizeof(SkyhookRL::BotActEntry_t));
				const int count = (std::min)(static_cast<int>(hdr.count), maxCount);
				const SkyhookRL::BotActEntry_t* entries = reinterpret_cast<const SkyhookRL::BotActEntry_t*>(buf + sizeof(hdr));
				for (int i = 0; i < count; ++i)
				{
					const uint16_t e = entries[i].edict;
					if (e == 0 || e >= kMaxBotSlots || !m_botRL[e].active)
						continue;

					BotRLState_t& rl = m_botRL[e];
					rl.prevMode = rl.mode;
					rl.mode = entries[i].mode % SkyhookRL::kNumModes;
					std::memcpy(rl.micro, entries[i].micro, sizeof(rl.micro));
					rl.hasAction = true;
					rl.actionExpireTime = curTime + 0.65f;
				}
			}
		}
	}

	void CBotRLBridge::SendWorldSnapshot(float curTime, int tickCount, const BotRingState_t& ring, const BotArenaBounds_t& arena, const BotState_t* botStates)
	{
		if (m_socket == static_cast<uintptr_t>(INVALID_SOCKET) || !g_pServer)
			return;

		const auto nowSteady = std::chrono::steady_clock::now().time_since_epoch();
		const int64_t nowUs = std::chrono::duration_cast<std::chrono::microseconds>(nowSteady).count();
		const int64_t minIntervalUs = static_cast<int64_t>(std::clamp(bot_rl_radar_ms.GetInt(), 16, 500)) * 1000ll;
		if (m_lastRadarSendUs != 0 && (nowUs - m_lastRadarSendUs) < minIntervalUs)
			return;
		m_lastRadarSendUs = nowUs;

		// In TDM / Arena modes without a BR storm, stream the active Bubble Arena bounds as the visual ring
		// so the 2D Tactical Radar & 3D Arena automatically zoom straight onto the active 6v6 fight!
		const bool useArenaBounds = !ring.valid && arena.valid && arena.radius > 100.0f;

		SkyhookRL::WorldSnapshotHeader_t hdr{};
		hdr.magic          = SkyhookRL::kPacketMagic;
		hdr.type           = SkyhookRL::PKT_WORLD_SNAPSHOT;
		hdr.serverId       = static_cast<uint8_t>(bot_rl_server_id.GetInt() & 0xFF);
		hdr.matchId        = m_matchId;
		hdr.tick           = static_cast<uint32_t>(tickCount);
		hdr.matchTime      = curTime;
		hdr.ringX          = ring.valid ? ring.center.x : (useArenaBounds ? arena.center.x : 0.0f);
		hdr.ringY          = ring.valid ? ring.center.y : (useArenaBounds ? arena.center.y : 0.0f);
		hdr.ringRadius     = ring.valid ? ring.currentRadius : (useArenaBounds ? arena.radius : 0.0f);
		hdr.nextRingX      = ring.valid ? ring.nextCenter.x : 0.0f;
		hdr.nextRingY      = ring.valid ? ring.nextCenter.y : 0.0f;
		hdr.nextRingRadius = ring.valid ? ring.nextRadius : 0.0f;
		hdr.ringClosing    = (ring.valid && ring.closing) ? 1u : 0u;

		const char* mapStr = g_pServer->GetMapName();
		if (mapStr)
		{
			std::strncpy(hdr.mapName, mapStr, sizeof(hdr.mapName) - 1);
			hdr.mapName[sizeof(hdr.mapName) - 1] = '\0';
		}

		SkyhookRL::BotRadarDot_t dots[SkyhookRL::kMaxBotsPerPacket]{};
		uint16_t count = 0;
		bool seenTeam[128]{};
		uint8_t teamsAlive = 0;

		const int maxClients = g_pServer->GetMaxClients();
		for (int i = 0; i < maxClients && count < SkyhookRL::kMaxBotsPerPacket; ++i)
		{
			CClient* pCl = g_pServer->GetClient(i);
			if (!pCl || !pCl->IsActive() || !pCl->IsFakeClient())
				continue;
			CPlayer* pPl = UTIL_PlayerByIndex(pCl->GetHandle());
			if (!pPl || !pPl->IsAlive())
				continue;

			const int edict = pPl->GetEdict();
			if (edict <= 0 || edict >= kMaxBotSlots)
				continue;

			const int team = pPl->GetTeamNum();
			if (team > 0 && team < 128 && !seenTeam[team])
			{
				seenTeam[team] = true;
				++teamsAlive;
			}

			const BotRLState_t& rl = m_botRL[edict];
			const Vector3D pos = pPl->GetAbsOrigin();

			uint8_t flags = 0;
			if (botStates && botStates[edict].hasTargetLOS) flags |= (1u << 0);
			if (pPl->IsDowned())                            flags |= (1u << 1);
			if (pPl->IsZiplining())                         flags |= (1u << 2);
			if (pPl->IsSkydiving())                         flags |= (1u << 3);
			if (rl.ctx.isRevivingNow)                       flags |= (1u << 4);
			if (rl.isOpponentLeague)                        flags |= (1u << 5);

			SkyhookRL::BotRadarDot_t& d = dots[count++];
			d.edict       = static_cast<uint16_t>(edict);
			d.team        = static_cast<uint8_t>(team & 0xFF);
			d.mode        = rl.active ? rl.mode : static_cast<uint8_t>(SkyhookRL::RL_MODE_ROAM_HUNT);
			d.hp          = static_cast<uint8_t>(ClampRL(static_cast<float>(pPl->GetHealth()), 0.0f, 100.0f));
			d.shield      = static_cast<uint8_t>(ClampRL(static_cast<float>(pPl->GetShieldHealth()), 0.0f, 125.0f));
			d.flags       = flags;
			d.weaponCount = static_cast<uint8_t>(rl.prevWeaponCount & 0xFF);
			d.x           = pos.x;
			d.y           = pos.y;
			d.z           = pos.z;
			d.yaw         = botStates ? botStates[edict].viewAngles.y : 0.0f;
		}

		hdr.botCount  = count;
		hdr.teamsAlive = teamsAlive;
		hdr.aliveBots = static_cast<uint8_t>(count);

		uint8_t buf[sizeof(hdr) + sizeof(dots)];
		std::memcpy(buf, &hdr, sizeof(hdr));
		if (count > 0)
			std::memcpy(buf + sizeof(hdr), dots, count * sizeof(SkyhookRL::BotRadarDot_t));

		sockaddr_in dst{};
		dst.sin_family = AF_INET;
		dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		dst.sin_port = htons(static_cast<uint16_t>(bot_rl_port.GetInt()));

		const int pktLen = static_cast<int>(sizeof(hdr) + count * sizeof(SkyhookRL::BotRadarDot_t));
		sendto(static_cast<SOCKET>(m_socket), reinterpret_cast<const char*>(buf), pktLen, 0,
			reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
	}

	void CBotRLBridge::OnServerFrame(float curTime, int tickCount, const BotRingState_t& ring, const BotArenaBounds_t& arena, const BotState_t* botStates)
	{
		if (bot_rl_train.GetBool())
		{
			EnsureSocketOpen();
			FlushObsBatch(curTime, tickCount);
			SendWorldSnapshot(curTime, tickCount, ring, arena, botStates);
			PollIncomingPackets(curTime);
		}
		else if (m_socket != static_cast<uintptr_t>(INVALID_SOCKET))
		{
			CloseSocket();
		}

		if (bot_rl_policy.GetBool() && curTime >= m_nextReloadCheckTime)
		{
			m_nextReloadCheckTime = curTime + 5.0f;
			const uint64_t mt = GetFileMtime(ResolveModePolicyPath());
			if (mt != 0 && mt != m_lastPolicyMtime)
				ReloadPolicies(true);
		}
	}

	void CBotRLBridge::BuildObservation(CPlayer* pBot, const BotState_t& state, CPlayer* pTarget,
		const BotRingState_t& ring, bool infiniteAmmo, float curTime,
		const BotRLState_t& rlState, float obs[SkyhookRL::kObsDim]) const
	{
		std::memset(obs, 0, sizeof(float) * SkyhookRL::kObsDim);

		const Vector3D myPos = pBot->GetAbsOrigin();
		const Vector3D myVel = pBot->GetAbsVelocity();
		const float myYawRad = state.viewAngles.y * kRLDegToRad;
		const float cosY = cosf(myYawRad);
		const float sinY = sinf(myYawRad);

		auto relDirSinCos = [&](const Vector3D& targetPos, float& outSin, float& outCos) {
			const float dx = targetPos.x - myPos.x;
			const float dy = targetPos.y - myPos.y;
			const float d = sqrtf(dx * dx + dy * dy);
			if (d < 1.0f) { outSin = 0.0f; outCos = 1.0f; return; }
			const float nx = dx / d;
			const float ny = dy / d;
			outCos = nx * cosY + ny * sinY;
			outSin = -nx * sinY + ny * cosY;
		};

		// --- [0..17] Self & Full Loadout State ---
		const float hpFrac = ClampRL(static_cast<float>(pBot->GetHealth()) / (std::max)(1.0f, static_cast<float>(pBot->GetMaxHealth())), 0.0f, 1.0f);
		const int maxSh = pBot->GetShieldHealthMax();
		const float shFrac = (maxSh > 0) ? ClampRL(static_cast<float>(pBot->GetShieldHealth()) / static_cast<float>(maxSh), 0.0f, 1.0f) : 0.0f;

		int gunCount = 0;
		for (int s = 0; s < 2; ++s)
		{
			CWeaponX* w = CBotCombat::GetPrimaryWeapon(pBot, s);
			if (w && CBotCombat::IsFirearmWeapon(w, pBot))
				++gunCount;
		}

		CWeaponX* pAct = CBotCombat::GetActiveWeapon(pBot);
		float clipFrac = 0.0f;
		float isReloading = 0.0f;
		float rangeClass = 0.0f;
		if (pAct && CBotCombat::IsFirearmWeapon(pAct, pBot))
		{
			clipFrac = ClampRL(static_cast<float>(pAct->GetAmmoInClip()) / 30.0f, 0.0f, 1.0f);
			isReloading = pAct->IsInReload() ? 1.0f : 0.0f;
			const WeaponCombatRange_t wc = CBotCombat::ClassifyWeapon(CBotCombat::GetWeaponNameSafe(pBot, pAct));
			rangeClass = ClampRL(wc.optimalDist / 2400.0f, 0.0f, 1.0f);
		}

		const float horizSpd = sqrtf(myVel.x * myVel.x + myVel.y * myVel.y);
		const BotRLScriptContext_t& ctx = rlState.ctx;

		obs[0]  = hpFrac;
		obs[1]  = shFrac;
		obs[2]  = ClampRL(static_cast<float>(maxSh) / 100.0f, 0.0f, 1.25f);
		obs[3]  = static_cast<float>(gunCount) * 0.5f;
		obs[4]  = clipFrac;
		obs[5]  = isReloading;
		obs[6]  = rangeClass;
		obs[7]  = infiniteAmmo ? 1.0f : ctx.ammoFrac;
		obs[8]  = ctx.gearQuality;
		obs[9]  = ctx.hasMeds ? 1.0f : 0.0f;
		obs[10] = ctx.hasOrdnance ? 1.0f : 0.0f;
		obs[11] = ctx.tacticalReady ? 1.0f : 0.0f;
		obs[12] = ctx.ultimateReady ? 1.0f : 0.0f;
		obs[13] = (pBot->GetFlags() & BOT_FL_ONGROUND) ? 1.0f : 0.0f;
		obs[14] = (pBot->GetDuckState() > 0) ? 1.0f : 0.0f;
		obs[15] = ClampRL(horizSpd / 350.0f, 0.0f, 1.5f);
		obs[16] = ClampRL(static_cast<float>(state.consecutiveStuckCount) / 4.0f, 0.0f, 1.0f);
		obs[17] = (state.peekState == PEEK_HOLDING_COVER || state.seekingCover) ? 1.0f : 0.0f;

		// --- [18..36] Combat, Fight-Picking & Third-Party State ---
		if (pTarget && pTarget->IsAlive())
		{
			const Vector3D tPos = pTarget->GetAbsOrigin();
			const Vector3D tVel = pTarget->GetAbsVelocity();
			const float tDist = (tPos - myPos).Length();
			float tSin = 0.0f, tCos = 1.0f;
			relDirSinCos(tPos, tSin, tCos);

			const QAngle toT = VectorToAngles(tPos - myPos);
			const float tHpTot = static_cast<float>(pTarget->GetHealth() + pTarget->GetShieldHealth());
			const float tMaxTot = (std::max)(1.0f, static_cast<float>(pTarget->GetMaxHealth() + pTarget->GetShieldHealthMax()));

			QAngle tAng{};
			pTarget->EyeAngles(&tAng);
			const float tYawRad = tAng.y * kRLDegToRad;
			const Vector3D tToMe = myPos - tPos;
			const float tToMeLen = (std::max)(1.0f, sqrtf(tToMe.x * tToMe.x + tToMe.y * tToMe.y));
			const float facingMeDot = (cosf(tYawRad) * tToMe.x + sinf(tYawRad) * tToMe.y) / tToMeLen;

			obs[18] = 1.0f;
			obs[19] = state.hasTargetLOS ? 1.0f : 0.0f;
			obs[20] = ClampRL(tDist / 3000.0f, 0.0f, 2.0f);
			obs[21] = tSin;
			obs[22] = tCos;
			obs[23] = ClampRL(NormalizeAngle(toT.x - state.viewAngles.x) / 45.0f, -1.0f, 1.0f);
			obs[24] = ClampRL((tPos.z - myPos.z) / 500.0f, -1.0f, 1.0f);
			obs[25] = ClampRL(tHpTot / tMaxTot, 0.0f, 1.0f);
			obs[26] = ClampRL(facingMeDot, -1.0f, 1.0f);
			obs[27] = ClampRL(sqrtf(tVel.x * tVel.x + tVel.y * tVel.y) / 350.0f, 0.0f, 1.5f);
		}

		const float dmgDt = (state.lastDamagedTime > 0.0f) ? (std::max)(0.0f, curTime - state.lastDamagedTime) : 99.0f;
		obs[28] = expf(-dmgDt / 3.0f);
		obs[29] = ClampRL(state.recentDamageAccum / 100.0f, 0.0f, 2.0f);
		if (state.lastAttackerEdict > 0 && state.lastAttackerEdict < kMaxBotSlots && dmgDt < 6.0f)
		{
			CPlayer* pAttPl = UTIL_PlayerByIndex(state.lastAttackerEdict);
			if (pAttPl && pBot->DoesShareRealms(*pAttPl))
				relDirSinCos(pAttPl->GetAbsOrigin(), obs[30], obs[31]);
		}

		int visibleThreats = 0;
		for (int t = 0; t < kMaxTrackedTargets; ++t)
		{
			if (state.trackedTargets[t].edict > 0 && (curTime - state.trackedTargets[t].lastSeenTime) < 4.0f)
				++visibleThreats;
		}
		obs[32] = ClampRL(static_cast<float>(visibleThreats) / 3.0f, 0.0f, 1.0f);

		const bool active3P = ctx.hasThirdParty && (curTime <= ctx.thirdPartyExpire);
		if (active3P)
		{
			obs[33] = 1.0f;
			obs[34] = ClampRL((ctx.thirdPartyPos - myPos).Length2D() / 8000.0f, 0.0f, 2.0f);
			relDirSinCos(ctx.thirdPartyPos, obs[35], obs[36]);
		}

		// --- [37..51] Ring, Script Order & Squad State ---
		if (ring.valid && ring.currentRadius > 100.0f)
		{
			const float curDx = myPos.x - ring.center.x;
			const float curDy = myPos.y - ring.center.y;
			const float distCur = sqrtf(curDx * curDx + curDy * curDy);

			const Vector3D safeCenter = (ring.nextRadius > 50.0f) ? ring.nextCenter : ring.center;
			const float safeRadius = (ring.nextRadius > 50.0f) ? ring.nextRadius : ring.currentRadius;
			const float nxDx = myPos.x - safeCenter.x;
			const float nxDy = myPos.y - safeCenter.y;
			const float distNext = sqrtf(nxDx * nxDx + nxDy * nxDy);

			obs[37] = 1.0f;
			obs[38] = ClampRL((distCur - ring.currentRadius) / 4000.0f, -2.0f, 2.0f);
			obs[39] = ClampRL((distNext - safeRadius) / 4000.0f, -2.0f, 2.0f);
			obs[40] = ring.closing ? 1.0f : 0.0f;
			relDirSinCos(safeCenter, obs[41], obs[42]);
			obs[43] = ClampRL(ring.currentRadius / 32000.0f, 0.0f, 1.0f);
		}

		const bool hasScript = (state.scriptOrder.goalType != BOT_GOAL_NONE && curTime < state.scriptOrder.expireTime);
		if (hasScript)
		{
			obs[44] = 1.0f;
			obs[45] = static_cast<float>(state.scriptOrder.goalType) / static_cast<float>(BOT_GOAL_COUNT);
			obs[46] = ClampRL((state.scriptOrder.targetPos - myPos).Length() / 4000.0f, 0.0f, 2.0f);
			relDirSinCos(state.scriptOrder.targetPos, obs[47], obs[48]);
		}

		float nearestAllyDist = 6000.0f;
		int aliveMates = 0;
		const int myTeam = pBot->GetTeamNum();
		const int maxClients = g_pServer->GetMaxClients();
		for (int i = 0; i < maxClients; ++i)
		{
			CClient* pCl = g_pServer->GetClient(i);
			if (!pCl || !pCl->IsActive()) continue;
			CPlayer* pOther = UTIL_PlayerByIndex(pCl->GetHandle());
			if (!pOther || pOther == pBot || !pOther->IsAlive() || pOther->GetTeamNum() != myTeam ||
				myTeam <= 0 || !pBot->DoesShareRealms(*pOther))
				continue;
			++aliveMates;
			const float d = (pOther->GetAbsOrigin() - myPos).Length();
			if (d < nearestAllyDist) nearestAllyDist = d;
		}
		obs[49] = ClampRL(static_cast<float>(aliveMates) / 2.0f, 0.0f, 1.0f);
		obs[50] = ClampRL(nearestAllyDist / 3000.0f, 0.0f, 2.0f);
		obs[51] = ctx.allyDowned ? 1.0f : 0.0f;

		// --- [52..69] 3D Traversal, Doors, Buildings & Waypoint Geometry ---
		for (int f = 0; f < 12; ++f)
		{
			if (f < state.debugFeelerCount)
			{
				const float d = (state.debugFeelers[f].end - state.debugFeelers[f].start).Length();
				obs[52 + f] = ClampRL(d / 260.0f, 0.0f, 1.0f);
			}
			else
			{
				obs[52 + f] = 1.0f;
			}
		}
		obs[64] = ClampRL(state.cachedSlopeZ, -1.0f, 1.0f);
		obs[65] = state.cachedCliffAhead ? 1.0f : 0.0f;
		obs[66] = (state.doorDetectedTime > 0.0f && (curTime - state.doorDetectedTime) < 0.75f) ? 1.0f : 0.0f;

		if (state.waypointCount > 0 && state.currentWaypoint < state.waypointCount)
		{
			const Vector3D& wp = state.waypoints[state.currentWaypoint];
			obs[67] = ClampRL((wp - myPos).Length2D() / 800.0f, 0.0f, 2.0f);
			relDirSinCos(wp, obs[68], obs[69]);
		}
		else if (state.hasGoalPos)
		{
			obs[67] = ClampRL((state.goalPos - myPos).Length2D() / 800.0f, 0.0f, 2.0f);
			relDirSinCos(state.goalPos, obs[68], obs[69]);
		}

		// --- [70..75] Combat Revive Awareness (Safe vs Risky Mid-Fight Rez) ---
		if (ctx.allyDowned)
		{
			obs[70] = ClampRL((ctx.downedAllyPos - myPos).Length() / 2400.0f, 0.0f, 2.0f);
			relDirSinCos(ctx.downedAllyPos, obs[71], obs[72]);
			obs[73] = ctx.downedAllySafe ? 1.0f : 0.0f;
			obs[74] = ctx.downedAllyBleedFrac;
		}
		obs[75] = ctx.isRevivingNow ? 1.0f : 0.0f;

		// --- [76..82] World Mobility Awareness (Ziplines, Zip Towers, Jump Pads, Geysers, Portals) ---
		const bool hasMob = (ctx.mobilityType != SkyhookRL::MOBILITY_NONE) && (curTime <= ctx.mobilityExpire);
		if (hasMob)
		{
			obs[76] = 1.0f;
			obs[77] = static_cast<float>(ctx.mobilityType) / 4.0f;
			obs[78] = ClampRL((ctx.mobilityEntryPos - myPos).Length() / 2200.0f, 0.0f, 2.0f);
			relDirSinCos(ctx.mobilityEntryPos, obs[79], obs[80]);
			obs[81] = ctx.mobilityGoalGain;
		}
		obs[82] = pBot->IsZiplining() ? 1.0f : 0.0f;

		// --- [83..95] Combat Readiness, Action History (11 Modes) & Under-Fire State ---
		const bool combatReady = (gunCount >= 1) && (infiniteAmmo || ctx.ammoFrac >= 0.30f) && (maxSh >= 50 || gunCount >= 2);
		obs[83] = combatReady ? 1.0f : 0.0f;

		if (rlState.mode < SkyhookRL::kNumModes)
			obs[84 + rlState.mode] = 1.0f;

		obs[95] = (pTarget && (state.hasTargetLOS || dmgDt < 2.5f)) ? 1.0f : 0.0f;
	}

	float CBotRLBridge::ComputeStepShapingReward(CPlayer* pBot, const BotState_t& state, CPlayer* pTarget,
		const BotRingState_t& ring, float curTime, BotRLState_t& rl) const
	{
		float rew = 0.0f;
		const Vector3D myPos = pBot->GetAbsOrigin();

		// 1. Traversal Progress + ARC-RL Velocity-Alignment Tracking Reward
		//    (teaches smooth steering, buildings, doors, ziplines, jump pads & sustained slide-jump momentum!)
		const Vector3D vel = pBot->GetAbsVelocity();
		const float spd = sqrtf(vel.x * vel.x + vel.y * vel.y);
		if (state.hasGoalPos && state.currentGoal != BOT_GOAL_HEAL && state.currentGoal != BOT_GOAL_REVIVE)
		{
			const Vector3D toGoal = state.goalPos - myPos;
			const float curGoalDist = toGoal.Length2D();
			if (rl.lastGoalDist >= 0.0f && fabsf(rl.lastGoalDist - curGoalDist) < 950.0f)
			{
				const float progress = rl.lastGoalDist - curGoalDist;
				if (progress > 4.0f)
					rew += ClampRL(progress / 45.0f, 0.0f, 2.2f) * 0.045f;
			}
			// Velocity projection onto goal direction (rewards clean sustained momentum, not stutter-stepping)
			if (curGoalDist > 120.0f && spd > 40.0f)
			{
				const float velAlign = (vel.x * toGoal.x + vel.y * toGoal.y) / (curGoalDist * 260.0f);
				if (velAlign > 0.15f)
					rew += ClampRL(velAlign, 0.0f, 1.35f) * 0.022f;
			}
			rl.lastGoalDist = curGoalDist;
		}
		else
		{
			rl.lastGoalDist = -1.0f;
		}

		// Reward productive zipline / zip-tower traversal ONLY when actively moving fast toward goal
		const bool zippingNow = pBot->IsZiplining();
		if (zippingNow && spd > 320.0f && rl.ctx.mobilityGoalGain > 0.22f)
			rew += 0.025f;
		rl.wasZiplining = zippingNow;

		// Door traversal bonus: approached a door and cleared past it smoothly without stalling
		const bool doorNow = (state.doorDetectedTime > 0.0f && (curTime - state.doorDetectedTime) < 0.5f);
		if (rl.hadDoorAhead && !doorNow && rl.hasPrevPos && (myPos - rl.prevPos).Length2D() > 14.0f)
			rew += 0.30f;
		rl.hadDoorAhead = doorNow;
		rl.prevPos = myPos;
		rl.hasPrevPos = true;

		// Combat strafe discipline + high-ground & crossfire tactical shaping:
		// Reward grounded AD-strafing, fighting from elevated high ground (+55u), and crossfire angles;
		// gently penalize slow crouched crab-walking or mid/long-range jump spamming!
		if (pTarget && state.hasTargetLOS && state.peekState != PEEK_HOLDING_COVER)
		{
			const bool grounded = (pBot->GetFlags() & BOT_FL_ONGROUND) != 0;
			const Vector3D tgtOrg = pTarget->GetAbsOrigin();
			if (pBot->GetDuckState() > 0 && spd < 105.0f)
				rew -= 0.025f;
			else if (grounded && pBot->GetDuckState() == 0 && spd > 135.0f)
				rew += 0.015f;
			else if (!grounded && spd < 255.0f && (tgtOrg - myPos).Length2D() > 420.0f)
				rew -= 0.018f;

			// High-ground combat advantage bonus (+55u elevation over target with active LOS)
			if ((myPos.z - tgtOrg.z) > 55.0f)
				rew += 0.020f;

			// Crossfire coordination bonus when flanking a target an ally is also engaging
			const int myTeam = pBot->GetTeamNum();
			if (myTeam > 0 && g_ServerGlobalVariables)
			{
				Vector3D myDir = tgtOrg - myPos;
				myDir.z = 0.0f;
				const float myLen = myDir.Length2D();
				if (myLen > 60.0f)
				{
					myDir.x /= myLen; myDir.y /= myLen;
					const int maxC = g_ServerGlobalVariables->maxClients;
					for (int m = 1; m <= maxC; ++m)
					{
						if (m == pBot->GetEdict()) continue;
						CPlayer* pMate = UTIL_PlayerByIndex(m);
						if (!pMate || !pMate->IsConnected() || !pMate->IsAlive() ||
							pMate->GetTeamNum() != myTeam || !pBot->DoesShareRealms(*pMate))
							continue;
						Vector3D mateDir = tgtOrg - pMate->GetAbsOrigin();
						mateDir.z = 0.0f;
						const float mLen = mateDir.Length2D();
						if (mLen > 60.0f && mLen < 1800.0f)
						{
							mateDir.x /= mLen; mateDir.y /= mLen;
							const float dot = myDir.x * mateDir.x + myDir.y * mateDir.y;
							if (fabsf(dot) < 0.65f)
							{
								rew += 0.015f;
								break;
							}
						}
					}
				}
			}
		}

		// 2. Ring Awareness & Safe Rotation Reward
		bool outsideCur = false;
		if (ring.valid && ring.currentRadius > 100.0f)
		{
			const float dx = myPos.x - ring.center.x;
			const float dy = myPos.y - ring.center.y;
			const float distCur = sqrtf(dx * dx + dy * dy);
			outsideCur = (distCur > ring.currentRadius);

			const Vector3D safeCenter = (ring.nextRadius > 50.0f) ? ring.nextCenter : ring.center;
			const float safeRadius = (ring.nextRadius > 50.0f) ? ring.nextRadius : ring.currentRadius;
			const float ndx = myPos.x - safeCenter.x;
			const float ndy = myPos.y - safeCenter.y;
			const float distNext = sqrtf(ndx * ndx + ndy * ndy);
			const bool outsideNextWhileClosing = ring.closing && (distNext > safeRadius);

			if (outsideCur)
			{
				rew -= 0.20f;
			}
			else
			{
				// Higher survival reward in smaller late-game rings
				const float lateScale = 1.0f + (1.0f - ClampRL(ring.currentRadius / 24000.0f, 0.0f, 1.0f)) * 1.2f;
				rew += 0.016f * lateScale;
				if (rl.wasOutsideRing)
					rew += 1.20f;
			}

			// Strongly encourage rotating to safe zone when the ring is closing (instead of stopping to duel!)
			if (outsideCur || outsideNextWhileClosing)
			{
				if (outsideNextWhileClosing && !outsideCur)
					rew -= 0.06f;

				// Reward moving toward safe zone; penalize picking stationary/duel modes outside a closing ring
				if (distNext > 60.0f && spd > 60.0f)
				{
					const float toSafeX = (safeCenter.x - myPos.x) / distNext;
					const float toSafeY = (safeCenter.y - myPos.y) / distNext;
					const float safeVelAlign = (vel.x * toSafeX + vel.y * toSafeY) / 260.0f;
					if (safeVelAlign > 0.20f)
						rew += ClampRL(safeVelAlign, 0.0f, 1.3f) * 0.055f;
				}
				const bool choseFightMode = (rl.mode == SkyhookRL::RL_MODE_PUSH ||
					rl.mode == SkyhookRL::RL_MODE_COVER_PEEK ||
					rl.mode == SkyhookRL::RL_MODE_STRAFE_DUEL ||
					rl.mode == SkyhookRL::RL_MODE_THIRD_PARTY);
				if (choseFightMode && state.currentGoal == BOT_GOAL_COMBAT)
					rew -= outsideCur ? 0.12f : 0.075f;
			}
		}
		else
		{
			rew += 0.012f;
		}
		rl.wasOutsideRing = outsideCur;

		// 3. Healing / Shield Recharge Reward (bigger bonus when safely out of enemy LOS)
		const int hpPlusSh = pBot->GetHealth() + pBot->GetShieldHealth();
		if (rl.stepId > 0 && hpPlusSh >= rl.prevHealthPlusShield + 15)
			rew += state.hasTargetLOS ? 0.25f : 0.75f;
		rl.prevHealthPlusShield = hpPlusSh;

		// 4. Looting, Better Armor, Better Attachments, Meds & Ordnance Upgrades
		const int maxSh = pBot->GetShieldHealthMax();
		if (rl.stepId > 0 && maxSh > rl.prevMaxShield)
			rew += 0.65f;
		rl.prevMaxShield = maxSh;

		int wepCount = 0;
		for (int s = 0; s < 2; ++s)
		{
			CWeaponX* w = CBotCombat::GetPrimaryWeapon(pBot, s);
			if (w && CBotCombat::IsFirearmWeapon(w, pBot))
				++wepCount;
		}
		if (rl.stepId > 0 && wepCount > rl.prevWeaponCount && wepCount <= 2)
			rew += 0.75f;
		rl.prevWeaponCount = wepCount;

		if (rl.stepId > 0 && rl.ctx.gearQuality > rl.prevGearQuality + 0.04f)
			rew += 0.50f; // Upgraded weapon attachments / optics / mags!
		rl.prevGearQuality = rl.ctx.gearQuality;

		if (rl.stepId > 0 && rl.ctx.hasMeds && !rl.prevHadMeds)
			rew += 0.25f;
		rl.prevHadMeds = rl.ctx.hasMeds;

		if (rl.stepId > 0 && rl.ctx.hasOrdnance && !rl.prevHadOrdnance)
			rew += 0.25f;
		rl.prevHadOrdnance = rl.ctx.hasOrdnance;

		// Discourage over-looting once fully geared, AND discourage picking fights with no gun or no armor!
		const bool combatReady = (wepCount >= 1) && (rl.ctx.ammoFrac >= 0.30f) && (maxSh >= 50) && (wepCount >= 2 || maxSh >= 75);
		if (combatReady && rl.mode == SkyhookRL::RL_MODE_LOOT && (outsideCur || state.hasTargetLOS))
			rew -= 0.05f;
		if (ring.valid && state.currentGoal == BOT_GOAL_COMBAT)
		{
			if (wepCount == 0)
				rew -= 0.10f; // Don't fist-fight when unarmed — loot a weapon first!
			else if (maxSh < 50 && pTarget && (pTarget->GetAbsOrigin() - myPos).Length2D() > 420.0f)
				rew -= 0.04f; // Loot body armor before picking ranged duels!
		}

		// 5. Anti-Stuck, Anti-Camping, Mode Stability & ARC-RL Action-Smoothness Regularizer
		const bool isDM = IsDeathmatchGamemode();
		if (spd < 28.0f && !state.hasTargetLOS && state.currentGoal != BOT_GOAL_HEAL && state.currentGoal != BOT_GOAL_REVIVE)
			rew -= isDM ? 0.045f : 0.03f;

		// In TDM/DM, gently reward actively engaging / holding LOS in fights instead of hiding
		if (isDM && pTarget && state.hasTargetLOS)
			rew += 0.018f;

		if (state.consecutiveStuckCount >= 1)
			rew -= 0.06f * (std::min)(state.consecutiveStuckCount, 3);

		// Decision-stability shaping: strongly penalize premature flip-flopping mid-route
		// (< 2.8s macro / < 1.1s combat) unless reacting to real LOS/damage/revive danger,
		// and gently reward steadily executing a committed decision!
		if (rl.hasAction)
		{
			auto isCombatReactive = [](uint8_t m) -> bool
			{
				return (m == SkyhookRL::RL_MODE_PUSH ||
					m == SkyhookRL::RL_MODE_COVER_PEEK ||
					m == SkyhookRL::RL_MODE_STRAFE_DUEL ||
					m == SkyhookRL::RL_MODE_RETREAT_HEAL ||
					m == SkyhookRL::RL_MODE_REVIVE);
			};

			if (rl.mode != rl.prevMode)
			{
				const bool realEmergency = (pTarget && state.hasTargetLOS) ||
					((curTime - state.lastDamagedTime) < 1.0f) ||
					(rl.mode == SkyhookRL::RL_MODE_REVIVE && rl.ctx.allyDowned);
				if (realEmergency && isCombatReactive(rl.mode))
					rew -= 0.015f;
				else if (curTime < rl.modeCommitUntil)
					rew -= 0.14f; // Premature decision thrashing penalty!
				else
					rew -= 0.025f;

				if (bot_rl_train.GetBool())
					rl.modeCommitUntil = curTime + (isCombatReactive(rl.mode) ? 1.1f : 2.8f);
			}
			else if (spd > 90.0f && state.consecutiveStuckCount == 0)
			{
				rew += 0.008f; // Smooth committed execution bonus
			}
		}

		// Quadratic micro-action smoothness penalty (arXiv:2605.19503): discourages 10 Hz jitter in
		// strafe/push-pull/crouch/jump/ADS so movement & peeking feel natural and deliberate.
		if (rl.hasAction)
		{
			if (rl.hasPrevMicro)
			{
				float diffSq = 0.0f;
				for (int k = 0; k < 5; ++k)
				{
					const float d = rl.micro[k] - rl.prevMicro[k];
					diffSq += d * d;
				}
				rew -= (std::min)(0.05f, diffSq * 0.014f);
			}
			std::memcpy(rl.prevMicro, rl.micro, sizeof(rl.prevMicro));
			rl.hasPrevMicro = true;
		}

		return rew;
	}

	bool CBotRLBridge::StepAndGetAction(CPlayer* pBot, BotState_t& state, CPlayer* pTarget,
		const BotRingState_t& ring, bool infiniteAmmo, float curTime,
		SkyhookRL::BotActEntry_t& outAction)
	{
		if (!pBot || !pBot->IsAlive())
			return false;

		const bool training = bot_rl_train.GetBool();
		const bool useLocalPolicy = bot_rl_policy.GetBool() && m_mainPolicy.valid;
		if (!training && !useLocalPolicy)
			return false;

		if (pBot->IsSkydiving() || pBot->GetMoveParentHandle().IsValid() || pBot->IsDowned())
			return false;

		const int edict = pBot->GetEdict();
		if (edict <= 0 || edict >= kMaxBotSlots)
			return false;

		BotRLState_t& rl = m_botRL[edict];
		if (!rl.active)
			OnBotReset(edict, pBot->GetTeamNum(), curTime);

		if (curTime >= rl.nextDecisionTime)
		{
			rl.nextDecisionTime = curTime + kRLDecisionInterval;

			float obs[SkyhookRL::kObsDim];
			BuildObservation(pBot, state, pTarget, ring, infiniteAmmo, curTime, rl, obs);
			const float stepRew = ComputeStepShapingReward(pBot, state, pTarget, ring, curTime, rl);
			const float totalRew = rl.pendingReward + stepRew;
			rl.pendingReward = 0.0f;
			rl.episodeReward += stepRew;
			std::memcpy(rl.lastObs, obs, sizeof(obs));
			++rl.stepId;

			if (training && !rl.isOpponentLeague)
			{
				SkyhookRL::BotObsEntry_t entry{};
				entry.edict  = static_cast<uint16_t>(edict);
				entry.team   = static_cast<uint8_t>(pBot->GetTeamNum() & 0xFF);
				entry.flags  = 0u;
				entry.stepId = rl.stepId;
				entry.reward = totalRew;
				std::memcpy(entry.obs, obs, sizeof(obs));
				QueueTransition(entry);

				if (!rl.hasAction && m_mainPolicy.valid)
				{
					SkyhookRL::BotActEntry_t act = m_mainPolicy.InferAction(static_cast<uint16_t>(edict), obs, bot_rl_temp.GetFloat(), state.rngState);
					rl.prevMode = rl.mode;
					rl.mode = act.mode;
					std::memcpy(rl.micro, act.micro, sizeof(rl.micro));
					rl.hasAction = true;
					rl.actionExpireTime = curTime + 0.35f;
				}
			}
			else if (training && rl.isOpponentLeague)
			{
				if (m_opponentPolicy.valid)
				{
					SkyhookRL::BotActEntry_t act = m_opponentPolicy.InferAction(static_cast<uint16_t>(edict), obs, 0.35f, state.rngState);
					rl.prevMode = rl.mode;
					rl.mode = act.mode;
					std::memcpy(rl.micro, act.micro, sizeof(rl.micro));
					rl.hasAction = true;
					rl.actionExpireTime = curTime + 0.35f;
				}
				else
				{
					return false;
				}
			}
			else if (useLocalPolicy)
			{
				// Live gameplay inference: low temperature (<= 0.15) + firm mode-commit hysteresis
				// (4.0s macro, 1.5s combat) so bots commit cleanly to routes & fights instead of
				// dithering every 1-2 seconds. Only genuine combat danger / emergencies preempt early!
				const float liveTemp = (std::min)(bot_rl_temp.GetFloat(), 0.15f);
				SkyhookRL::BotActEntry_t act = m_mainPolicy.InferAction(static_cast<uint16_t>(edict), obs, liveTemp, state.rngState);

				auto isCombatMode = [](uint8_t m) -> bool
				{
					return (m == SkyhookRL::RL_MODE_PUSH ||
						m == SkyhookRL::RL_MODE_COVER_PEEK ||
						m == SkyhookRL::RL_MODE_STRAFE_DUEL ||
						m == SkyhookRL::RL_MODE_RETREAT_HEAL ||
						m == SkyhookRL::RL_MODE_REVIVE);
				};

				bool urgentRingRotate = false;
				if (ring.valid && ring.currentRadius > 100.0f)
				{
					const Vector3D myPos = pBot->GetAbsOrigin();
					const float dCur = (myPos - ring.center).Length2D();
					const Vector3D safeCenter = (ring.nextRadius > 50.0f) ? ring.nextCenter : ring.center;
					const float safeRadius = (ring.nextRadius > 50.0f) ? ring.nextRadius : ring.currentRadius;
					const float dNext = (myPos - safeCenter).Length2D();
					urgentRingRotate = (dCur > ring.currentRadius * 0.95f) || (ring.closing && dNext > safeRadius * 0.94f);
				}

				const bool inImmediateDanger = (pTarget && state.hasTargetLOS) ||
					((curTime - state.lastDamagedTime) < 1.2f);
				const bool emergencyHeal = (act.mode == SkyhookRL::RL_MODE_RETREAT_HEAL) &&
					((pBot->GetHealth() + pBot->GetShieldHealth()) < 75);
				const bool urgentRevive = (act.mode == SkyhookRL::RL_MODE_REVIVE) && rl.ctx.allyDowned;
				const bool combatTargetGone = isCombatMode(rl.mode) && !pTarget && !rl.ctx.allyDowned &&
					(rl.mode != SkyhookRL::RL_MODE_RETREAT_HEAL);
				const bool ringPreempt = urgentRingRotate && (act.mode == SkyhookRL::RL_MODE_RING_ROTATE) &&
					(rl.mode != SkyhookRL::RL_MODE_RING_ROTATE);

				const bool allowPreempt = combatTargetGone || emergencyHeal || urgentRevive || ringPreempt ||
					(!urgentRingRotate && !isCombatMode(rl.mode) && isCombatMode(act.mode) && inImmediateDanger);

				uint8_t chosenMode = act.mode;
				if (rl.hasAction && curTime < rl.modeCommitUntil && !allowPreempt)
				{
					chosenMode = rl.mode; // Hold committed decision decisively
				}
				else if (!rl.hasAction || chosenMode != rl.mode)
				{
					rl.modeCommitUntil = isCombatMode(chosenMode) ? (curTime + 1.5f) : (curTime + 4.0f);
				}

				rl.prevMode = rl.mode;
				rl.mode = chosenMode;
				std::memcpy(rl.micro, act.micro, sizeof(rl.micro));
				rl.hasAction = true;
				rl.actionExpireTime = curTime + 0.35f;
			}
		}

		if (!rl.hasAction || curTime > rl.actionExpireTime)
			return false;

		outAction.edict = static_cast<uint16_t>(edict);
		outAction.mode  = rl.mode;
		std::memcpy(outAction.micro, rl.micro, sizeof(outAction.micro));
		return true;
	}
}

static void CC_BotRLReload_f(const CCommand&)
{
	if (!g_BotRLBridge.ReloadPolicies(true))
		Warning(eDLL_T::SERVER, "[SkyhookRL] No valid v%u policy found at platform/cfg/bot_policy.bin\n", SkyhookRL::kPolicyVersion);
}

static ConCommand bot_rl_reload("bot_rl_reload", CC_BotRLReload_f,
	"Hot-reload trained Survival RL neural policy from platform/cfg/bot_policy.bin", FCVAR_RELEASE);
