#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

enum class HostMigrationState_e : int
{
	HM_IDLE = 0,
	HM_PREPARING,         // Host drop detected; pinning BSP/RPaks and electing new host
	HM_PROMOTING_HOST,    // Local client won lowest-ping election; hot-booting CServer
	HM_WAITING_NEW_HOST,  // Another peer won; waiting for HM_MSG_NEW_HOST_READY
	HM_RECONNECTING,      // Reconnecting over Steam SDR to new host without map reload
	HM_RESTORING,         // Connected to new host; awaiting full spawn & state restore
};

struct HostMigrationOverlayInfo_t
{
	bool active = false;
	HostMigrationState_e state = HostMigrationState_e::HM_IDLE;
	std::string headline;
	std::string detail;
	std::string mapName;
	std::string playlistName;
	std::string electedHostName;
	float elapsedSeconds = 0.0f;
	float progress = 0.0f;
	int attempt = 1;
	bool canCancel = false;
};

class CHostMigrationManager
{
public:
	CHostMigrationManager();

	// Called every frame from CHostState::FrameUpdate (main thread).
	void RunFrame(double flCurrentTime);

	// Registered by server-capable builds (gamesdk.dll) so networksystem.lib
	// stays cleanly linkable into client.dll without referencing g_pServer.
	void SetServerHooks(
		std::function<bool()> isServerActiveFn,
		std::function<void(std::vector<uint64_t>&)> getRemoteHumanPeersFn,
		std::function<void()> flushCheckpointFn);

	// Registered by client-capable builds (gamesdk.dll / client.dll) so
	// networksystem.lib stays cleanly linkable into dedicated.dll without referencing g_pClientState.
	void SetClientMatchStateHook(std::function<bool()> isClientInRealMatchFn);

	// -------------------------------------------------------------------------
	// Zero-Reload Engine Hooks Queries
	// -------------------------------------------------------------------------
	bool IsMigrating() const;
	bool IsZeroReloadActive() const;
	bool ShouldPinWorldBSP(const char* modelPath) const;
	bool ShouldSuppressLoadingPlaque() const;
	bool ShouldSuppressLobbyFallback() const;
	bool IsRestoringAsNewHost() const;
	bool IsClientInActiveMatchForCapture() const;

	// -------------------------------------------------------------------------
	// Active Match Tracking (called from client/server connection hooks)
	// -------------------------------------------------------------------------
	void OnClientJoinedMatch(const std::string& map, const std::string& playlist, uint64_t hostSteamId, uint64_t matchLobbyId, const std::string& netKey, const std::string& serverName, bool isDedicated);
	void OnClientReachedSignonFull(const std::string& map, const std::string& playlist);
	void OnUserRequestedDisconnect();
	void OnHostConnectionLost(const char* reason);
	void OnMatchLobbyHostLeft(uint64_t lobbyId, uint64_t departedSteamId);
	void OnNewHostReadyReceived(uint64_t newHostSteamId, uint64_t newMatchLobbyId, uint32_t migrationSeq, const std::string& netKey, const std::string& map, const std::string& playlist, const std::string& serverName);

	// Called on listen server when match is active or shutting down gracefully.
	void OnListenServerActive(const std::string& map, const std::string& playlist, uint64_t hostedLobbyId, const std::string& netKey);
	void OnListenServerShuttingDownGracefully();
	void OnReturnedToLobby();

	// -------------------------------------------------------------------------
	// Squirrel Checkpoint Storage & Broadcast (over Steam SDR Channel 2)
	// -------------------------------------------------------------------------
	// Called by server Squirrel script every ~2s (and right before graceful leave)
	void BroadcastCheckpointJson(const std::string& json);
	// Called by server Squirrel script when a player joins (sends match lobby metadata)
	void SendSessionMetaToPeer(uint64_t peerSteamId);
	// Latest checkpoint JSON received from the previous host (used by elected new host)
	std::string GetRestoreCheckpointJson() const;
	bool HasRestoreCheckpoint() const;
	void ClearRestoreCheckpoint();
	void NotifyRestoreComplete();
	uint32_t GetMigrationSequence() const;
	bool IsEnabled() const;

	// Manual solo/local test trigger (console command: hm_test_migrate)
	bool TriggerLocalSelfMigrationTest();

	// Abort migration and return cleanly to mp_lobby
	void AbortToLobby(const char* reason);

	// ImGui overlay state (rendered by CImguiSystem::SampleFrame on client builds)
	HostMigrationOverlayInfo_t GetOverlayInfo() const;

private:
	void PollIncomingMigrationMessages();
	void BeginElectionLocked(uint64_t departedHostSteamId, const char* reason);
	void StartPromotingLocalHostLocked();
	void BroadcastNewHostReadyToLobbyMembers(uint64_t newMatchLobbyId, const std::string& netKey);
	void BeginReconnectToNewHostLocked(uint64_t newHostSteamId, const std::string& netKey);
	void FinishMigrationLocked();
	void ResetMatchSessionLocked();

	mutable std::mutex m_Mutex;

	std::atomic<int> m_State{ static_cast<int>(HostMigrationState_e::HM_IDLE) };
	std::atomic<bool> m_bRestoringAsNewHost{ false };
	std::atomic<bool> m_bUserRequestedDisconnect{ false };
	std::atomic<bool> m_bSelfTestMode{ false };
	std::atomic<bool> m_bClientInActiveMatch{ false };
	std::atomic<bool> m_bCaptureEligible{ false };

	// Current match session info (populated while playing on a Steam listen server)
	bool m_bInMigratableMatch = false;
	bool m_bIsDedicatedMatch = false;
	std::string m_CurrentMap;
	std::string m_CurrentPlaylist;
	std::string m_CurrentServerName;
	std::string m_CurrentNetKey;
	uint64_t m_CurrentHostSteamId = 0;
	uint64_t m_ActiveMatchLobbyId = 0;
	uint32_t m_MigrationSeq = 0;
	int m_DesiredVisibility = 2;

	// Election & handoff state
	uint64_t m_ElectedHostSteamId = 0;
	std::string m_ElectedHostName;
	std::unordered_set<uint64_t> m_ExcludedHosts;
	std::vector<uint64_t> m_SnapshotPeersToNotify;
	int m_ElectionAttempt = 0;
	bool m_bLocalHostBootIssued = false;
	bool m_bNewHostAnnounced = false;
	bool m_bReconnectIssued = false;
	std::string m_StatusDetail;

	std::chrono::steady_clock::time_point m_MigrationStartTime{};
	std::chrono::steady_clock::time_point m_StageStartTime{};
	double m_flLastMetaBroadcast = 0.0;

	// Match-state checkpoint JSON (compressed on the wire with LZ4)
	std::string m_LatestCheckpointJson;
	uint32_t m_LatestCheckpointSeq = 0;
	bool m_bHasValidCheckpoint = false;

	// Server-side hooks (set on gamesdk.dll; null on client.dll / dedicated.dll)
	std::function<bool()> m_fnIsServerActive;
	std::function<void(std::vector<uint64_t>&)> m_fnGetRemoteHumanPeers;
	std::function<void()> m_fnFlushCheckpoint;

	// Client-side hook (set on gamesdk.dll / client.dll; null on dedicated.dll)
	std::function<bool()> m_fnIsClientInRealMatch;
	bool IsClientActivelyInMatch() const;
};

extern CHostMigrationManager g_HostMigration;
