//=============================================================================//
//
// Purpose: Zero-Reload Live Host Migration Manager (Steam SDR + Match Lobby)
//
//=============================================================================//

#include "core/stdafx.h"
#include "tier0/frametask.h"
#include "tier1/cvar.h"
#include "engine/cmd.h"
#include "engine/net.h"
#include "engine/host_state.h"
#include "rtech/playlists/playlists.h"
#include "steamsdk/steamplatform.h"
#include "ebisusdk/EbisuSDK.h"
#include "networksystem/hostmanager.h"
#include "networksystem/hostmigration.h"
#include "networksystem/listmanager.h"
#include "networksystem/pylon.h"
#include "vscript/vscript.h"
#include "lz4/lz4.h"

static ConVar sv_host_migration_enable("sv_host_migration_enable", "1", FCVAR_RELEASE | FCVAR_ARCHIVE,
	"Enable zero-reload live host migration for Steam listen-hosted matches.");

static ConVar hm_keep_bsp_same_map("hm_keep_bsp_same_map", "1", FCVAR_RELEASE,
	"Keep world BSP and GPU static vertex buffers resident during zero-reload host migration.");

namespace
{
	constexpr uint32_t kMigrationWireMagic = 0x53484D31u; // "SHM1"

	enum MigrationMsgType_e : uint8_t
	{
		HM_MSG_SESSION_META = 1,
		HM_MSG_CHECKPOINT = 2,
		HM_MSG_HOST_DEPARTING = 3,
		HM_MSG_NEW_HOST_READY = 4,
	};

	static void WriteU8(std::vector<uint8_t>& buf, uint8_t v)
	{
		buf.push_back(v);
	}

	static void WriteU32(std::vector<uint8_t>& buf, uint32_t v)
	{
		buf.push_back(static_cast<uint8_t>(v & 0xFF));
		buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
		buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
		buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
	}

	static void WriteU64(std::vector<uint8_t>& buf, uint64_t v)
	{
		WriteU32(buf, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
		WriteU32(buf, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
	}

	static void WriteShortStr(std::vector<uint8_t>& buf, const std::string& s)
	{
		const size_t len = (std::min)(s.size(), static_cast<size_t>(255));
		WriteU8(buf, static_cast<uint8_t>(len));
		if (len > 0)
			buf.insert(buf.end(), reinterpret_cast<const uint8_t*>(s.data()), reinterpret_cast<const uint8_t*>(s.data()) + len);
	}

	static bool ReadU8(const std::vector<uint8_t>& buf, size_t& off, uint8_t& out)
	{
		if (off + 1 > buf.size()) return false;
		out = buf[off++];
		return true;
	}

	static bool ReadU32(const std::vector<uint8_t>& buf, size_t& off, uint32_t& out)
	{
		if (off + 4 > buf.size()) return false;
		out = static_cast<uint32_t>(buf[off]) |
			(static_cast<uint32_t>(buf[off + 1]) << 8) |
			(static_cast<uint32_t>(buf[off + 2]) << 16) |
			(static_cast<uint32_t>(buf[off + 3]) << 24);
		off += 4;
		return true;
	}

	static bool ReadU64(const std::vector<uint8_t>& buf, size_t& off, uint64_t& out)
	{
		uint32_t lo = 0, hi = 0;
		if (!ReadU32(buf, off, lo) || !ReadU32(buf, off, hi)) return false;
		out = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
		return true;
	}

	static bool ReadShortStr(const std::vector<uint8_t>& buf, size_t& off, std::string& out)
	{
		uint8_t len = 0;
		if (!ReadU8(buf, off, len)) return false;
		if (off + len > buf.size()) return false;
		out.assign(reinterpret_cast<const char*>(buf.data() + off), len);
		off += len;
		return true;
	}

	static bool IsRealMatchMap(const std::string& mapName)
	{
		return !mapName.empty() &&
			V_stricmp(mapName.c_str(), "mp_lobby") != 0 &&
			V_stricmp(mapName.c_str(), "no_map") != 0;
	}

	static void Cmd_TestHostMigration_f(const CCommand& /*args*/)
	{
		if (!g_HostMigration.TriggerLocalSelfMigrationTest())
		{
			Warning(eDLL_T::ENGINE, "[HostMigration] Cannot run hm_test_migrate right now (must be on a live non-lobby listen server).\n");
		}
	}

	static void Cmd_AbortHostMigration_f(const CCommand& /*args*/)
	{
		g_HostMigration.AbortToLobby("Aborted via hm_abort");
	}

	static ConCommand hm_test_migrate("hm_test_migrate", Cmd_TestHostMigration_f,
		"Tests full zero-reload host migration locally (checkpoint -> pinned BSP hot-boot -> state restore).", FCVAR_RELEASE);
	static ConCommand hm_abort("hm_abort", Cmd_AbortHostMigration_f,
		"Aborts an active host migration and returns cleanly to lobby.", FCVAR_RELEASE);
}

CHostMigrationManager g_HostMigration;

CHostMigrationManager::CHostMigrationManager()
{
}

void CHostMigrationManager::SetServerHooks(
	std::function<bool()> isServerActiveFn,
	std::function<void(std::vector<uint64_t>&)> getRemoteHumanPeersFn,
	std::function<void()> flushCheckpointFn)
{
	m_fnIsServerActive = std::move(isServerActiveFn);
	m_fnGetRemoteHumanPeers = std::move(getRemoteHumanPeersFn);
	m_fnFlushCheckpoint = std::move(flushCheckpointFn);
}

void CHostMigrationManager::SetClientMatchStateHook(std::function<bool()> isClientInRealMatchFn)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_fnIsClientInRealMatch = std::move(isClientInRealMatchFn);
}

bool CHostMigrationManager::IsClientActivelyInMatch() const
{
	return m_fnIsClientInRealMatch ? m_fnIsClientInRealMatch() : false;
}

bool CHostMigrationManager::IsEnabled() const
{
	return sv_host_migration_enable.GetBool();
}

bool CHostMigrationManager::IsMigrating() const
{
	return static_cast<HostMigrationState_e>(m_State.load(std::memory_order_acquire)) != HostMigrationState_e::HM_IDLE;
}

bool CHostMigrationManager::IsZeroReloadActive() const
{
	return hm_keep_bsp_same_map.GetBool() && IsMigrating();
}

bool CHostMigrationManager::ShouldPinWorldBSP(const char* modelPath) const
{
	if (!IsZeroReloadActive() || !modelPath || !modelPath[0])
		return false;

	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!IsRealMatchMap(m_CurrentMap))
		return false;

	// Pin inline brush submodels (*1, *2, ...) belonging to the current world BSP.
	if (modelPath[0] == '*')
		return true;

	// Pin the main world BSP ("maps/<currentMap>.bsp").
	char expected[MAX_OSPATH];
	V_snprintf(expected, sizeof(expected), "maps/%s.bsp", m_CurrentMap.c_str());
	return V_stricmp(modelPath, expected) == 0;
}

bool CHostMigrationManager::ShouldSuppressLoadingPlaque() const
{
	return IsMigrating();
}

bool CHostMigrationManager::ShouldSuppressLobbyFallback() const
{
	return IsMigrating();
}

bool CHostMigrationManager::IsRestoringAsNewHost() const
{
	return m_bRestoringAsNewHost.load(std::memory_order_acquire);
}

bool CHostMigrationManager::IsClientInActiveMatchForCapture() const
{
	return !IsMigrating() &&
		m_bClientInActiveMatch.load(std::memory_order_acquire) &&
		m_bCaptureEligible.load(std::memory_order_acquire);
}

uint32_t CHostMigrationManager::GetMigrationSequence() const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return m_MigrationSeq;
}

std::string CHostMigrationManager::GetRestoreCheckpointJson() const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return m_bHasValidCheckpoint ? m_LatestCheckpointJson : std::string();
}

bool CHostMigrationManager::HasRestoreCheckpoint() const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return m_bHasValidCheckpoint && !m_LatestCheckpointJson.empty();
}

void CHostMigrationManager::ClearRestoreCheckpoint()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_LatestCheckpointJson.clear();
	m_bHasValidCheckpoint = false;
	m_bRestoringAsNewHost.store(false, std::memory_order_release);
}

void CHostMigrationManager::NotifyRestoreComplete()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	const HostMigrationState_e st = static_cast<HostMigrationState_e>(m_State.load(std::memory_order_acquire));
	if (st == HostMigrationState_e::HM_RESTORING || st == HostMigrationState_e::HM_PROMOTING_HOST)
	{
		Msg(eDLL_T::ENGINE, "[HostMigration] Match & player state restored cleanly!\n");
		FinishMigrationLocked();
	}
}

void CHostMigrationManager::OnUserRequestedDisconnect()
{
	m_bUserRequestedDisconnect.store(true, std::memory_order_release);
	m_bClientInActiveMatch.store(false, std::memory_order_release);

	bool wasMigrating = false;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		wasMigrating = (static_cast<HostMigrationState_e>(m_State.load(std::memory_order_acquire)) != HostMigrationState_e::HM_IDLE);
		m_State.store(static_cast<int>(HostMigrationState_e::HM_IDLE), std::memory_order_release);
		m_bRestoringAsNewHost.store(false, std::memory_order_release);
		m_bSelfTestMode.store(false, std::memory_order_release);
		m_bClientInActiveMatch.store(false, std::memory_order_release);
		ResetMatchSessionLocked();
	}

	if (IsSteamInitialized())
		SteamPlatform::LeaveMatchLobby();

	if (wasMigrating)
	{
		Msg(eDLL_T::ENGINE, "[HostMigration] Cancelled by user disconnect.\n");
	}
}

void CHostMigrationManager::OnReturnedToLobby()
{
	m_bUserRequestedDisconnect.store(false, std::memory_order_release);
	m_bClientInActiveMatch.store(false, std::memory_order_release);

	if (IsMigrating())
		return;

	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		ResetMatchSessionLocked();
	}

	if (IsSteamInitialized())
		SteamPlatform::LeaveMatchLobby();
}

void CHostMigrationManager::ResetMatchSessionLocked()
{
	m_bInMigratableMatch = false;
	m_bIsDedicatedMatch = false;
	m_bCaptureEligible.store(false, std::memory_order_release);
	m_CurrentMap.clear();
	m_CurrentPlaylist.clear();
	m_CurrentServerName.clear();
	m_CurrentNetKey.clear();
	m_CurrentHostSteamId = 0;
	m_ActiveMatchLobbyId = 0;
	m_ElectedHostSteamId = 0;
	m_ElectedHostName.clear();
	m_ExcludedHosts.clear();
	m_SnapshotPeersToNotify.clear();
	m_ElectionAttempt = 0;
	m_bLocalHostBootIssued = false;
	m_bNewHostAnnounced = false;
	m_bReconnectIssued = false;
	m_LatestCheckpointJson.clear();
	m_LatestCheckpointSeq = 0;
	m_bHasValidCheckpoint = false;
	m_StatusDetail.clear();
}

void CHostMigrationManager::OnClientJoinedMatch(
	const std::string& map,
	const std::string& playlist,
	uint64_t hostSteamId,
	uint64_t matchLobbyId,
	const std::string& netKey,
	const std::string& serverName,
	bool isDedicated)
{
	m_bUserRequestedDisconnect.store(false, std::memory_order_release);

	uint64_t joinLobbyId = 0;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_bIsDedicatedMatch = isDedicated;
		if (!map.empty()) m_CurrentMap = map;
		if (!playlist.empty()) m_CurrentPlaylist = playlist;
		if (!serverName.empty()) m_CurrentServerName = serverName;
		if (!netKey.empty()) m_CurrentNetKey = netKey;
		if (hostSteamId != 0) m_CurrentHostSteamId = hostSteamId;
		if (matchLobbyId != 0)
		{
			m_ActiveMatchLobbyId = matchLobbyId;
			joinLobbyId = matchLobbyId;
		}
		m_bInMigratableMatch = (!isDedicated && hostSteamId != 0 && IsRealMatchMap(m_CurrentMap));
		const bool isLocalHost = (m_fnIsServerActive && m_fnIsServerActive()) ||
			(hostSteamId != 0 && SteamPlatform::GetSteamID() != 0 && hostSteamId == SteamPlatform::GetSteamID());
		m_bCaptureEligible.store(m_bInMigratableMatch && !isLocalHost, std::memory_order_release);
	}

	if (!isDedicated && joinLobbyId != 0 && IsSteamInitialized())
	{
		SteamPlatform::JoinMatchLobby(joinLobbyId);
	}
}

void CHostMigrationManager::OnClientReachedSignonFull(const std::string& map, const std::string& playlist)
{
	m_bUserRequestedDisconnect.store(false, std::memory_order_release);

	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (!IsRealMatchMap(map))
		{
			m_bClientInActiveMatch.store(false, std::memory_order_release);
			if (!IsMigrating())
				ResetMatchSessionLocked();
			return;
		}

		m_bClientInActiveMatch.store(true, std::memory_order_release);
		const bool isLocalHost = (m_fnIsServerActive && m_fnIsServerActive()) ||
			(m_CurrentHostSteamId != 0 && SteamPlatform::GetSteamID() != 0 && m_CurrentHostSteamId == SteamPlatform::GetSteamID());
		m_bCaptureEligible.store(m_bInMigratableMatch && !m_bIsDedicatedMatch && !isLocalHost, std::memory_order_release);

		m_CurrentMap = map;
		if (!playlist.empty())
			m_CurrentPlaylist = playlist;

		const HostMigrationState_e st = static_cast<HostMigrationState_e>(m_State.load(std::memory_order_acquire));
		if (st == HostMigrationState_e::HM_RECONNECTING)
		{
			m_State.store(static_cast<int>(HostMigrationState_e::HM_RESTORING), std::memory_order_release);
			m_StageStartTime = std::chrono::steady_clock::now();
			m_StatusDetail = "Connected to new host — restoring match state...";
			Msg(eDLL_T::CLIENT, "[HostMigration] Client reached SIGNONSTATE_FULL on migrated host (%s).\n", map.c_str());
		}
		else if (st == HostMigrationState_e::HM_PROMOTING_HOST)
		{
			m_State.store(static_cast<int>(HostMigrationState_e::HM_RESTORING), std::memory_order_release);
			m_StageStartTime = std::chrono::steady_clock::now();
			m_StatusDetail = "Local server online — syncing players & restoring state...";
			Msg(eDLL_T::SERVER, "[HostMigration] Elected host reached SIGNONSTATE_FULL on '%s'!\n", map.c_str());
		}
	}
}

void CHostMigrationManager::OnListenServerActive(
	const std::string& map,
	const std::string& playlist,
	uint64_t hostedLobbyId,
	const std::string& netKey)
{
	if (!IsRealMatchMap(map))
		return;

	bool shouldAnnounceNewHost = false;
	std::string announceNetKey;
	uint64_t announceLobbyId = hostedLobbyId;

	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_CurrentMap = map;
		if (!playlist.empty())
			m_CurrentPlaylist = playlist;
		if (!netKey.empty())
			m_CurrentNetKey = netKey;
		if (hostedLobbyId != 0)
			m_ActiveMatchLobbyId = hostedLobbyId;
		m_CurrentHostSteamId = SteamPlatform::GetSteamID();
		m_bIsDedicatedMatch = false;
		m_bInMigratableMatch = true;
		m_bCaptureEligible.store(false, std::memory_order_release);

		const HostMigrationState_e st = static_cast<HostMigrationState_e>(m_State.load(std::memory_order_acquire));
		if ((st == HostMigrationState_e::HM_PROMOTING_HOST || st == HostMigrationState_e::HM_RESTORING) &&
			!m_bNewHostAnnounced && !m_bSelfTestMode.load(std::memory_order_acquire))
		{
			m_bNewHostAnnounced = true;
			shouldAnnounceNewHost = true;
			announceNetKey = !netKey.empty() ? netKey : m_CurrentNetKey;
			if (announceLobbyId == 0)
				announceLobbyId = SteamPlatform::GetJoinedMatchLobbyID();
		}
	}

	if (shouldAnnounceNewHost)
	{
		BroadcastNewHostReadyToLobbyMembers(announceLobbyId, announceNetKey);
	}
}

void CHostMigrationManager::OnListenServerShuttingDownGracefully()
{
	if (!IsEnabled() || IsMigrating() || !IsSteamInitialized())
		return;

	if (!m_fnIsServerActive || !m_fnIsServerActive() || !m_fnGetRemoteHumanPeers || !g_pHostState || !IsRealMatchMap(g_pHostState->m_levelName))
		return;

	const uint64_t mySteamId = SteamPlatform::GetSteamID();
	if (mySteamId == 0)
		return;

	std::vector<uint64_t> remotePeers;
	m_fnGetRemoteHumanPeers(remotePeers);
	if (remotePeers.empty())
		return;

	Msg(eDLL_T::SERVER, "[HostMigration] Listen host departing gracefully — flushing final checkpoint to %zu remote player(s)...\n",
		remotePeers.size());

	// 1. Flush a fresh final checkpoint synchronously from Server Squirrel VM.
	if (m_fnFlushCheckpoint)
		m_fnFlushCheckpoint();

	// 2. Notify Steam Match Lobby & send HM_MSG_HOST_DEPARTING directly to every remote peer over SDR Channel 2.
	SteamPlatform::NotifyMatchLobbyHostDeparting(mySteamId);

	uint32_t seq = 0;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		seq = m_MigrationSeq;
	}

	std::vector<uint8_t> pkt;
	pkt.reserve(20);
	WriteU32(pkt, kMigrationWireMagic);
	WriteU8(pkt, HM_MSG_HOST_DEPARTING);
	WriteU64(pkt, mySteamId);
	WriteU32(pkt, seq);

	for (uint64_t peerId : remotePeers)
	{
		SteamPlatform::SendReliableP2PMessage(peerId, SteamPlatform::kSteamChannelMigration, pkt.data(), static_cast<int>(pkt.size()));
	}

	// Give SteamNetworkingMessages a brief pump so reliable packets leave the socket before teardown.
	SteamPlatform::RunCallbacks();
}

void CHostMigrationManager::SendSessionMetaToPeer(uint64_t peerSteamId)
{
#if !defined(CLIENT_DLL) && !defined(DEDICATED)
	if (!IsEnabled() || !IsSteamInitialized() || peerSteamId == 0)
		return;

	const uint64_t mySteamId = SteamPlatform::GetSteamID();
	if (peerSteamId == mySteamId)
		return;

	uint64_t lobbyId = SteamPlatform::GetHostedLobbyID();
	if (lobbyId == 0)
		lobbyId = SteamPlatform::GetJoinedMatchLobbyID();

	std::string mapName;
	std::string playlistName;
	std::string serverName;
	uint32_t seq = 0;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		mapName = (g_pHostState && g_pHostState->m_levelName[0]) ? std::string(g_pHostState->m_levelName) : m_CurrentMap;
		const char* pl = v_Playlists_GetCurrent();
		playlistName = (pl && pl[0]) ? std::string(pl) : m_CurrentPlaylist;
		serverName = (hostname && hostname->GetString()[0]) ? std::string(hostname->GetString()) : m_CurrentServerName;
		seq = m_MigrationSeq;
	}

	if (!IsRealMatchMap(mapName))
		return;

	std::vector<uint8_t> pkt;
	pkt.reserve(256);
	WriteU32(pkt, kMigrationWireMagic);
	WriteU8(pkt, HM_MSG_SESSION_META);
	WriteU64(pkt, lobbyId);
	WriteU32(pkt, seq);
	WriteShortStr(pkt, mapName);
	WriteShortStr(pkt, playlistName);
	WriteShortStr(pkt, serverName);

	SteamPlatform::SendReliableP2PMessage(peerSteamId, SteamPlatform::kSteamChannelMigration, pkt.data(), static_cast<int>(pkt.size()));
#else
	(void)peerSteamId;
#endif
}

void CHostMigrationManager::BroadcastCheckpointJson(const std::string& json)
{
	if (!IsEnabled() || json.empty() || json.size() > 450 * 1024)
		return;

	uint32_t seq = 0;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_LatestCheckpointJson = json;
		m_LatestCheckpointSeq++;
		m_bHasValidCheckpoint = true;
		seq = m_LatestCheckpointSeq;
	}

	if (!IsSteamInitialized() || !m_fnIsServerActive || !m_fnIsServerActive() || !m_fnGetRemoteHumanPeers)
		return;

	std::vector<uint64_t> remotePeers;
	m_fnGetRemoteHumanPeers(remotePeers);
	if (remotePeers.empty())
		return;

	// Compress checkpoint with LZ4 when beneficial.
	const int rawLen = static_cast<int>(json.size());
	const int maxComp = LZ4_compressBound(rawLen);
	std::vector<uint8_t> compBuf(static_cast<size_t>(maxComp));
	const int compLen = LZ4_compress_default(json.data(), reinterpret_cast<char*>(compBuf.data()), rawLen, maxComp);

	const bool useCompressed = (compLen > 0 && compLen < rawLen);
	const uint8_t* payloadPtr = useCompressed ? compBuf.data() : reinterpret_cast<const uint8_t*>(json.data());
	const uint32_t payloadLen = useCompressed ? static_cast<uint32_t>(compLen) : static_cast<uint32_t>(rawLen);

	std::vector<uint8_t> pkt;
	pkt.reserve(18 + payloadLen);
	WriteU32(pkt, kMigrationWireMagic);
	WriteU8(pkt, HM_MSG_CHECKPOINT);
	WriteU32(pkt, seq);
	WriteU32(pkt, static_cast<uint32_t>(rawLen));
	WriteU32(pkt, payloadLen);
	WriteU8(pkt, useCompressed ? 1 : 0);
	pkt.insert(pkt.end(), payloadPtr, payloadPtr + payloadLen);

	for (uint64_t peerId : remotePeers)
	{
		SteamPlatform::SendReliableP2PMessage(peerId, SteamPlatform::kSteamChannelMigration, pkt.data(), static_cast<int>(pkt.size()));
	}
}

void CHostMigrationManager::OnHostConnectionLost(const char* reason)
{
#ifndef DEDICATED
	if (!IsEnabled() || !IsSteamInitialized())
		return;

	if (m_bUserRequestedDisconnect.load(std::memory_order_acquire))
		return;

	// Never trigger client-side host migration if we are already the listen host
	// (unless self-test mode is explicitly running).
	if (m_fnIsServerActive && m_fnIsServerActive() && !m_bSelfTestMode.load(std::memory_order_acquire))
		return;

	// Ignore explicit ban/kick/auth errors so we don't try to migrate away from a kick.
	if (reason && reason[0])
	{
		if (V_stristr(reason, "ban") || V_stristr(reason, "kick") || V_stristr(reason, "auth") ||
			V_stristr(reason, "Disconnect by user"))
		{
			return;
		}
	}

	if (!IsClientActivelyInMatch())
		return;

	std::lock_guard<std::mutex> lock(m_Mutex);
	if (IsMigrating())
		return;

	if (!m_bInMigratableMatch || m_bIsDedicatedMatch || !IsRealMatchMap(m_CurrentMap) || m_CurrentHostSteamId == 0)
		return;

	BeginElectionLocked(m_CurrentHostSteamId, reason ? reason : "Host connection lost");
#else
	(void)reason;
#endif
}

void CHostMigrationManager::OnMatchLobbyHostLeft(uint64_t lobbyId, uint64_t departedSteamId)
{
#ifndef DEDICATED
	if (!IsEnabled() || !IsSteamInitialized() || departedSteamId == 0)
		return;

	if (m_bUserRequestedDisconnect.load(std::memory_order_acquire))
		return;

	if (m_fnIsServerActive && m_fnIsServerActive())
		return;

	// Never start a brand-new host migration if the player is on the main menu,
	// server browser, or mp_lobby (not actively connected to a real match!).
	if (!IsMigrating() && !IsClientActivelyInMatch())
	{
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			ResetMatchSessionLocked();
		}
		SteamPlatform::LeaveMatchLobby();
		return;
	}

	std::lock_guard<std::mutex> lock(m_Mutex);
	if (m_ActiveMatchLobbyId != 0 && lobbyId != m_ActiveMatchLobbyId)
		return;

	if (!m_bInMigratableMatch || m_bIsDedicatedMatch || !IsRealMatchMap(m_CurrentMap))
		return;

	if (departedSteamId == m_CurrentHostSteamId && !IsMigrating())
	{
		BeginElectionLocked(departedSteamId, "Host left the match");
	}
	else if (IsMigrating() && departedSteamId == m_ElectedHostSteamId &&
		static_cast<HostMigrationState_e>(m_State.load(std::memory_order_acquire)) == HostMigrationState_e::HM_WAITING_NEW_HOST)
	{
		// Elected successor also dropped — immediately re-elect!
		BeginElectionLocked(departedSteamId, "Elected host disconnected — re-electing");
	}
#else
	(void)lobbyId; (void)departedSteamId;
#endif
}

void CHostMigrationManager::OnNewHostReadyReceived(
	uint64_t newHostSteamId,
	uint64_t newMatchLobbyId,
	uint32_t migrationSeq,
	const std::string& netKey,
	const std::string& map,
	const std::string& playlist,
	const std::string& serverName)
{
#ifndef DEDICATED
	if (!IsEnabled() || newHostSteamId == 0 || m_bUserRequestedDisconnect.load(std::memory_order_acquire))
		return;

	const uint64_t mySteamId = SteamPlatform::GetSteamID();
	if (newHostSteamId == mySteamId)
		return;

	uint64_t lobbyToJoin = 0;
	bool shouldConnect = false;
	std::string connectNetKey;

	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (migrationSeq < m_MigrationSeq)
			return;

		const HostMigrationState_e st = static_cast<HostMigrationState_e>(m_State.load(std::memory_order_acquire));
		if (st == HostMigrationState_e::HM_IDLE && (!m_bInMigratableMatch || !IsClientActivelyInMatch()))
			return;

		if (!map.empty()) m_CurrentMap = map;
		if (!playlist.empty()) m_CurrentPlaylist = playlist;
		if (!serverName.empty()) m_CurrentServerName = serverName;
		if (!netKey.empty()) m_CurrentNetKey = netKey;
		m_MigrationSeq = migrationSeq;
		m_CurrentHostSteamId = newHostSteamId;
		m_ElectedHostSteamId = newHostSteamId;
		m_ElectedHostName = SteamPlatform::GetUserPersonaNameById(newHostSteamId);

		if (newMatchLobbyId != 0 && newMatchLobbyId != m_ActiveMatchLobbyId)
		{
			m_ActiveMatchLobbyId = newMatchLobbyId;
			lobbyToJoin = newMatchLobbyId;
		}

		if (st != HostMigrationState_e::HM_RECONNECTING && st != HostMigrationState_e::HM_RESTORING)
		{
			connectNetKey = m_CurrentNetKey;
			BeginReconnectToNewHostLocked(newHostSteamId, connectNetKey);
			shouldConnect = true;
		}
	}

	if (lobbyToJoin != 0 && IsSteamInitialized())
	{
		SteamPlatform::JoinMatchLobby(lobbyToJoin);
	}

	if (shouldConnect)
	{
		Msg(eDLL_T::CLIENT, "[HostMigration] Received new host ready (%llu) — zero-reload reconnecting via Steam SDR...\n",
			static_cast<unsigned long long>(newHostSteamId));

		ServerList_SetSteamSessionTicketCVars(newHostSteamId);
		const std::string virtualIp = SteamPlatform::FormatSteamVirtualIPv6(newHostSteamId);
		g_ServerListManager.ConnectToServer(virtualIp, SteamPlatform::kSteamVirtualServerPort, connectNetKey);
	}
#else
	(void)newHostSteamId; (void)newMatchLobbyId; (void)migrationSeq; (void)netKey; (void)map; (void)playlist; (void)serverName;
#endif
}

void CHostMigrationManager::BeginElectionLocked(uint64_t departedHostSteamId, const char* reason)
{
	const auto now = std::chrono::steady_clock::now();
	if (static_cast<HostMigrationState_e>(m_State.load(std::memory_order_acquire)) == HostMigrationState_e::HM_IDLE)
	{
		m_MigrationStartTime = now;
		m_ExcludedHosts.clear();
		m_ElectionAttempt = 0;
	}

	if (departedHostSteamId != 0)
		m_ExcludedHosts.insert(departedHostSteamId);

	m_ElectionAttempt++;
	m_StageStartTime = now;
	m_bLocalHostBootIssued = false;
	m_bNewHostAnnounced = false;
	m_bReconnectIssued = false;
	m_bSelfTestMode.store(false, std::memory_order_release);

	m_State.store(static_cast<int>(HostMigrationState_e::HM_PREPARING), std::memory_order_release);
	m_bClientInActiveMatch.store(false, std::memory_order_release);
	m_StatusDetail = std::string(reason ? reason : "Host disconnected") + " — electing lowest-ping host...";

	// Snapshot current match lobby members for direct P2P broadcast if we win.
	SteamPlatform::GetMatchLobbyMembers(m_SnapshotPeersToNotify);

	uint64_t winnerId = 0;
	std::string winnerName;
	if (!SteamPlatform::ElectMigrationHost(m_ExcludedHosts, winnerId, winnerName) || winnerId == 0)
	{
		// Fallback: if Steam lobby isn't populated yet, promote ourselves so the local player can keep playing.
		winnerId = SteamPlatform::GetSteamID();
		winnerName = SteamPlatform::GetPersonaName();
	}

	const uint64_t mySteamId = SteamPlatform::GetSteamID();
	m_ElectedHostSteamId = winnerId;
	m_ElectedHostName = winnerName.empty() ? std::to_string(winnerId) : winnerName;

	Msg(eDLL_T::ENGINE, "[HostMigration] Election attempt #%d (excluded %zu): winner=%s (%llu), local=%llu, map=%s, playlist=%s\n",
		m_ElectionAttempt,
		m_ExcludedHosts.size(),
		m_ElectedHostName.c_str(),
		static_cast<unsigned long long>(winnerId),
		static_cast<unsigned long long>(mySteamId),
		m_CurrentMap.c_str(),
		m_CurrentPlaylist.c_str());

	if (winnerId != 0 && winnerId == mySteamId)
	{
		StartPromotingLocalHostLocked();
	}
	else if (winnerId != 0)
	{
		m_State.store(static_cast<int>(HostMigrationState_e::HM_WAITING_NEW_HOST), std::memory_order_release);
		m_StageStartTime = now;
		m_StatusDetail = "Waiting for " + m_ElectedHostName + " to take over as host...";
	}
}

void CHostMigrationManager::StartPromotingLocalHostLocked()
{
	m_MigrationSeq++;
	m_State.store(static_cast<int>(HostMigrationState_e::HM_PROMOTING_HOST), std::memory_order_release);
	m_StageStartTime = std::chrono::steady_clock::now();
	m_bRestoringAsNewHost.store(true, std::memory_order_release);
	m_bLocalHostBootIssued = false;
	m_bNewHostAnnounced = false;
	m_StatusDetail = "Elected lowest-ping host — promoting local server (zero-reload)...";
}

void CHostMigrationManager::BeginReconnectToNewHostLocked(uint64_t newHostSteamId, const std::string& netKey)
{
	m_State.store(static_cast<int>(HostMigrationState_e::HM_RECONNECTING), std::memory_order_release);
	m_StageStartTime = std::chrono::steady_clock::now();
	m_bRestoringAsNewHost.store(false, std::memory_order_release);
	m_bReconnectIssued = true;
	m_CurrentHostSteamId = newHostSteamId;
	if (!netKey.empty())
		m_CurrentNetKey = netKey;
	m_StatusDetail = "Reconnecting to " + m_ElectedHostName + " (keeping map assets loaded)...";
}

void CHostMigrationManager::BroadcastNewHostReadyToLobbyMembers(uint64_t newMatchLobbyId, const std::string& netKey)
{
	const uint64_t mySteamId = SteamPlatform::GetSteamID();
	if (mySteamId == 0 || !IsSteamInitialized())
		return;

	std::string mapName;
	std::string playlistName;
	std::string serverName;
	uint32_t seq = 0;
	std::vector<uint64_t> peers;

	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		mapName = m_CurrentMap;
		playlistName = m_CurrentPlaylist;
		serverName = m_CurrentServerName;
		seq = m_MigrationSeq;
		peers = m_SnapshotPeersToNotify;
	}

	// Merge live Match Lobby members with the pre-election snapshot so nobody is missed.
	std::vector<uint64_t> liveMembers;
	SteamPlatform::GetMatchLobbyMembers(liveMembers);
	std::unordered_set<uint64_t> uniquePeers(peers.begin(), peers.end());
	for (uint64_t m : liveMembers)
		uniquePeers.insert(m);
	uniquePeers.erase(mySteamId);

	// 1. Update Steam Match Lobby metadata if we hold ownership.
	SteamPlatform::PublishMatchLobbyMigratedHost(mySteamId, netKey, seq, mapName, playlistName, serverName);

	// 2. Directly send HM_MSG_NEW_HOST_READY over Steam SDR Channel 2 to every surviving peer.
	std::vector<uint8_t> pkt;
	pkt.reserve(256);
	WriteU32(pkt, kMigrationWireMagic);
	WriteU8(pkt, HM_MSG_NEW_HOST_READY);
	WriteU64(pkt, mySteamId);
	WriteU64(pkt, newMatchLobbyId);
	WriteU32(pkt, seq);
	WriteShortStr(pkt, netKey);
	WriteShortStr(pkt, mapName);
	WriteShortStr(pkt, playlistName);
	WriteShortStr(pkt, serverName);

	for (uint64_t peerId : uniquePeers)
	{
		if (peerId != 0)
		{
			SteamPlatform::SendReliableP2PMessage(peerId, SteamPlatform::kSteamChannelMigration, pkt.data(), static_cast<int>(pkt.size()));
		}
	}

	Msg(eDLL_T::SERVER, "[HostMigration] Announced migrated host %llu (seq=%u, lobby=%llu) to %zu surviving peer(s).\n",
		static_cast<unsigned long long>(mySteamId),
		seq,
		static_cast<unsigned long long>(newMatchLobbyId),
		uniquePeers.size());
}

void CHostMigrationManager::FinishMigrationLocked()
{
	m_State.store(static_cast<int>(HostMigrationState_e::HM_IDLE), std::memory_order_release);
	m_bSelfTestMode.store(false, std::memory_order_release);
	m_bLocalHostBootIssued = false;
	m_bNewHostAnnounced = false;
	m_bReconnectIssued = false;
	m_ExcludedHosts.clear();
	m_StatusDetail.clear();
}

bool CHostMigrationManager::TriggerLocalSelfMigrationTest()
{
	if (!m_fnIsServerActive || !m_fnIsServerActive() || !g_pHostState || !IsRealMatchMap(g_pHostState->m_levelName))
		return false;

	if (IsMigrating())
		return false;

	// Flush a live checkpoint synchronously from the running Server Squirrel VM.
	if (m_fnFlushCheckpoint)
		m_fnFlushCheckpoint();

	const char* pl = v_Playlists_GetCurrent();
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_CurrentMap = g_pHostState->m_levelName;
		m_CurrentPlaylist = (pl && pl[0]) ? std::string(pl) : std::string("survival");
		m_CurrentServerName = (hostname && hostname->GetString()[0]) ? std::string(hostname->GetString()) : std::string("Skyhook Match");
		m_CurrentNetKey = g_pNetKey ? g_pNetKey->GetBase64NetKey() : std::string();
		m_MigrationStartTime = std::chrono::steady_clock::now();
		m_ElectionAttempt = 1;
		m_ElectedHostSteamId = SteamPlatform::GetSteamID();
		m_ElectedHostName = SteamPlatform::GetPersonaName();
		if (m_ElectedHostName.empty())
			m_ElectedHostName = "Local Host";
		m_bSelfTestMode.store(true, std::memory_order_release);
		m_bClientInActiveMatch.store(false, std::memory_order_release);
		m_bInMigratableMatch = true;
		m_bIsDedicatedMatch = false;
		StartPromotingLocalHostLocked();
		m_StatusDetail = "Self-test: hot-migrating local server without reloading BSP/RPaks...";
	}

	Msg(eDLL_T::ENGINE, "[HostMigration] Triggered local zero-reload self-migration test on '%s' (%s).\n",
		g_pHostState->m_levelName, pl ? pl : "");
	return true;
}

void CHostMigrationManager::AbortToLobby(const char* reason)
{
	const bool wasMigrating = IsMigrating();
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_State.store(static_cast<int>(HostMigrationState_e::HM_IDLE), std::memory_order_release);
		m_bRestoringAsNewHost.store(false, std::memory_order_release);
		m_bSelfTestMode.store(false, std::memory_order_release);
		m_bClientInActiveMatch.store(false, std::memory_order_release);
		ResetMatchSessionLocked();
	}

	if (IsSteamInitialized())
		SteamPlatform::LeaveMatchLobby();

	if (wasMigrating)
	{
		Warning(eDLL_T::ENGINE, "[HostMigration] Aborted (%s) — returning to lobby.\n", reason ? reason : "unknown");
#ifndef DEDICATED
		Cbuf_AddText(Cbuf_GetCurrentPlayer(), "disconnect\n", cmd_source_t::kCommandSrcCode);
#endif
	}
}

void CHostMigrationManager::PollIncomingMigrationMessages()
{
#ifndef DEDICATED
	if (!IsSteamInitialized())
		return;

	uint64_t senderId = 0;
	std::vector<uint8_t> buf;
	int budget = 16;

	while (budget-- > 0 && SteamPlatform::ReceiveReliableP2PMessage(SteamPlatform::kSteamChannelMigration, senderId, buf))
	{
		size_t off = 0;
		uint32_t magic = 0;
		uint8_t msgType = 0;
		if (!ReadU32(buf, off, magic) || magic != kMigrationWireMagic || !ReadU8(buf, off, msgType))
			continue;

		switch (msgType)
		{
		case HM_MSG_SESSION_META:
		{
			if (!IsClientActivelyInMatch() && !IsMigrating())
				break;

			uint64_t matchLobbyId = 0;
			uint32_t seq = 0;
			std::string mapName, playlistName, serverName;
			if (ReadU64(buf, off, matchLobbyId) && ReadU32(buf, off, seq) &&
				ReadShortStr(buf, off, mapName) && ReadShortStr(buf, off, playlistName) && ReadShortStr(buf, off, serverName))
			{
				uint64_t lobbyToJoin = 0;
				{
					std::lock_guard<std::mutex> lock(m_Mutex);
					if (seq >= m_MigrationSeq)
						m_MigrationSeq = seq;
					if (!mapName.empty()) m_CurrentMap = mapName;
					if (!playlistName.empty()) m_CurrentPlaylist = playlistName;
					if (!serverName.empty()) m_CurrentServerName = serverName;
					if (senderId != 0) m_CurrentHostSteamId = senderId;
					if (matchLobbyId != 0 && matchLobbyId != m_ActiveMatchLobbyId)
					{
						m_ActiveMatchLobbyId = matchLobbyId;
						lobbyToJoin = matchLobbyId;
					}
					m_bIsDedicatedMatch = false;
					m_bInMigratableMatch = IsRealMatchMap(m_CurrentMap);
					const bool isLocalHost = (m_fnIsServerActive && m_fnIsServerActive());
					m_bCaptureEligible.store(m_bInMigratableMatch && !isLocalHost, std::memory_order_release);
				}
				if (lobbyToJoin != 0)
					SteamPlatform::JoinMatchLobby(lobbyToJoin);
			}
			break;
		}
		case HM_MSG_CHECKPOINT:
		{
			if (!IsClientActivelyInMatch() && !IsMigrating())
				break;

			uint32_t seq = 0, rawLen = 0, payloadLen = 0;
			uint8_t compressed = 0;
			if (!ReadU32(buf, off, seq) || !ReadU32(buf, off, rawLen) ||
				!ReadU32(buf, off, payloadLen) || !ReadU8(buf, off, compressed))
				break;
			if (rawLen == 0 || rawLen > 512 * 1024 || off + payloadLen > buf.size())
				break;

			std::string json;
			if (compressed == 1)
			{
				json.resize(rawLen);
				const int dec = LZ4_decompress_safe(
					reinterpret_cast<const char*>(buf.data() + off),
					json.data(),
					static_cast<int>(payloadLen),
					static_cast<int>(rawLen));
				if (dec != static_cast<int>(rawLen))
					break;
			}
			else
			{
				json.assign(reinterpret_cast<const char*>(buf.data() + off), payloadLen);
			}

			std::lock_guard<std::mutex> lock(m_Mutex);
			if (seq >= m_LatestCheckpointSeq || !m_bHasValidCheckpoint)
			{
				m_LatestCheckpointJson = std::move(json);
				m_LatestCheckpointSeq = seq;
				m_bHasValidCheckpoint = true;
			}
			break;
		}
		case HM_MSG_HOST_DEPARTING:
		{
			uint64_t depHostId = 0;
			uint32_t seq = 0;
			if (ReadU64(buf, off, depHostId) && ReadU32(buf, off, seq))
			{
				if (depHostId == 0) depHostId = senderId;
				OnMatchLobbyHostLeft(0, depHostId);
			}
			break;
		}
		case HM_MSG_NEW_HOST_READY:
		{
			uint64_t newHostId = 0, newLobbyId = 0;
			uint32_t seq = 0;
			std::string netKey, mapName, playlistName, serverName;
			if (ReadU64(buf, off, newHostId) && ReadU64(buf, off, newLobbyId) && ReadU32(buf, off, seq) &&
				ReadShortStr(buf, off, netKey) && ReadShortStr(buf, off, mapName) &&
				ReadShortStr(buf, off, playlistName) && ReadShortStr(buf, off, serverName))
			{
				OnNewHostReadyReceived(newHostId, newLobbyId, seq, netKey, mapName, playlistName, serverName);
			}
			break;
		}
		default:
			break;
		}
	}
#endif
}

void CHostMigrationManager::RunFrame(double flCurrentTime)
{
#ifndef DEDICATED
	PollIncomingMigrationMessages();

	// Periodically send session metadata (including Steam Match Lobby ID) from active listen server to clients
	// so even players who joined via direct connect / SteamID join the Match Lobby for host migration!
	if (IsEnabled() && !IsMigrating() && IsSteamInitialized() && m_fnIsServerActive && m_fnIsServerActive() &&
		m_fnGetRemoteHumanPeers && g_pHostState && IsRealMatchMap(g_pHostState->m_levelName) && (flCurrentTime - m_flLastMetaBroadcast >= 5.0))
	{
		m_flLastMetaBroadcast = flCurrentTime;
		std::vector<uint64_t> peers;
		m_fnGetRemoteHumanPeers(peers);
		for (uint64_t sid : peers)
			SendSessionMetaToPeer(sid);
	}

	const HostMigrationState_e st = static_cast<HostMigrationState_e>(m_State.load(std::memory_order_acquire));
	if (st == HostMigrationState_e::HM_IDLE)
		return;

	const auto now = std::chrono::steady_clock::now();
	float totalElapsed = 0.0f;
	float stageElapsed = 0.0f;
	bool shouldIssueHostBoot = false;
	std::string bootTitle;
	std::string bootMap;
	std::string bootPlaylist;
	int bootVisibility = 2;
	bool shouldReelect = false;
	bool shouldFinishRestore = false;
	bool shouldTimeoutAbort = false;
	std::string abortReason;
	uint64_t reelectExcludeId = 0;

	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		totalElapsed = std::chrono::duration<float>(now - m_MigrationStartTime).count();
		stageElapsed = std::chrono::duration<float>(now - m_StageStartTime).count();

		if (totalElapsed > 25.0f)
		{
			shouldTimeoutAbort = true;
			abortReason = "Host migration timed out after 25s";
		}
		else if (st == HostMigrationState_e::HM_PROMOTING_HOST)
		{
			// Brief 0.15s delay so the frozen-frame overlay renders before SpawnServer runs.
			if (!m_bLocalHostBootIssued && stageElapsed >= 0.15f)
			{
				m_bLocalHostBootIssued = true;
				shouldIssueHostBoot = true;

				const std::string persona = SteamPlatform::GetPersonaName();
				bootTitle = !m_CurrentServerName.empty()
					? m_CurrentServerName
					: ((persona.empty() ? std::string("Skyhook") : persona) + "'s Match");
				bootMap = m_CurrentMap;
				bootPlaylist = m_CurrentPlaylist;
				bootVisibility = m_DesiredVisibility;
			}
		}
		else if (st == HostMigrationState_e::HM_WAITING_NEW_HOST)
		{
			if (stageElapsed > 10.0f)
			{
				if (m_ElectionAttempt < 3)
				{
					shouldReelect = true;
					reelectExcludeId = m_ElectedHostSteamId;
				}
				else
				{
					shouldTimeoutAbort = true;
					abortReason = "No elected host responded";
				}
			}
		}
		else if (st == HostMigrationState_e::HM_RECONNECTING)
		{
			if (stageElapsed > 12.0f)
			{
				if (m_ElectionAttempt < 3)
				{
					shouldReelect = true;
					reelectExcludeId = m_ElectedHostSteamId;
				}
				else
				{
					shouldTimeoutAbort = true;
					abortReason = "Failed to reconnect to migrated host";
				}
			}
		}
		else if (st == HostMigrationState_e::HM_RESTORING)
		{
			// Safety auto-dismiss if Squirrel restore finishes or 2.0s passes after SIGNONSTATE_FULL.
			if (stageElapsed >= 2.0f)
			{
				shouldFinishRestore = true;
			}
		}
	}

	if (shouldTimeoutAbort)
	{
		AbortToLobby(abortReason.c_str());
		return;
	}

	if (shouldIssueHostBoot && !bootMap.empty() && !bootPlaylist.empty())
	{
		Msg(eDLL_T::ENGINE, "[HostMigration] Hot-booting local listen server (BSP/RPaks pinned): name=\"%s\" map=\"%s\" playlist=\"%s\"\n",
			bootTitle.c_str(), bootMap.c_str(), bootPlaylist.c_str());

		pylon_host_visibility.SetValue(bootVisibility);
		if (hostname)
			hostname->SetValue(bootTitle.c_str());
		Cbuf_AddText(Cbuf_GetCurrentPlayer(), "sv_steam_transport 1\n", cmd_source_t::kCommandSrcCode);

		// Clear any stale playlist-default map so LaunchServer always boots the exact migrated map
		// (using `launchplaylist` overrides m_levelName with the playlist's default map!).
		if (g_pPlaylistMapToLoad)
			*g_pPlaylistMapToLoad = '\0';

		g_ServerHostManager.LaunchServer(bootMap.c_str(), bootPlaylist.c_str());
	}

	if (shouldReelect)
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		BeginElectionLocked(reelectExcludeId, "Elected host timed out — electing next best host");
	}

	if (shouldFinishRestore)
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		FinishMigrationLocked();
	}
#else
	(void)flCurrentTime;
#endif
}

HostMigrationOverlayInfo_t CHostMigrationManager::GetOverlayInfo() const
{
	HostMigrationOverlayInfo_t info;
	const HostMigrationState_e st = static_cast<HostMigrationState_e>(m_State.load(std::memory_order_acquire));
	info.state = st;
	info.active = (st != HostMigrationState_e::HM_IDLE);
	if (!info.active)
		return info;

	std::lock_guard<std::mutex> lock(m_Mutex);
	info.mapName = m_CurrentMap;
	info.playlistName = m_CurrentPlaylist;
	info.electedHostName = m_ElectedHostName;
	info.attempt = m_ElectionAttempt;
	info.elapsedSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_MigrationStartTime).count();
	info.detail = m_StatusDetail;
	info.canCancel = (info.elapsedSeconds >= 1.5f);

	switch (st)
	{
	case HostMigrationState_e::HM_PREPARING:
		info.headline = "MIGRATING HOST";
		info.progress = 0.20f;
		break;
	case HostMigrationState_e::HM_PROMOTING_HOST:
		info.headline = m_bSelfTestMode.load(std::memory_order_acquire) ? "HOT-MIGRATING MATCH" : "PROMOTING LOCAL HOST";
		info.progress = 0.52f;
		break;
	case HostMigrationState_e::HM_WAITING_NEW_HOST:
		info.headline = "MIGRATING HOST";
		info.progress = 0.45f;
		break;
	case HostMigrationState_e::HM_RECONNECTING:
		info.headline = "RECONNECTING TO NEW HOST";
		info.progress = 0.78f;
		break;
	case HostMigrationState_e::HM_RESTORING:
		info.headline = "RESTORING MATCH STATE";
		info.progress = 0.94f;
		break;
	default:
		break;
	}

	return info;
}
