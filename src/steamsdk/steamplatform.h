#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace SteamPlatform
{
	// Virtual IPv6 prefix (RFC 4193 ULA: fd53:5445:414d:0001::/64, spells "STEAM\0\1")
	// Lower 64 bits store the big-endian uint64_t SteamID64 losslessly.
	inline constexpr uint8_t kSteamVirtualIPv6Prefix[8] = {
		0xFD, 0x53, 0x54, 0x45, 0x41, 0x4D, 0x00, 0x01
	};

	inline constexpr uint16_t kSteamVirtualServerPort = 37015;
	inline constexpr uint16_t kSteamVirtualClientPort = 37016;

	inline constexpr int kSteamChannelToServer = 0;
	inline constexpr int kSteamChannelToClient = 1;
	inline constexpr int kSteamChannelMigration = 2;

	struct ServerListing_t
	{
		std::string serverId;    // "steam_lobby:<id>", "steam_gs:<steamId>", or "steam_udp:<ip>:<port>"
		std::string name;
		std::string description;
		std::string map;
		std::string playlist;
		std::string version;
		std::string transport;   // "steam" or "udp"
		std::string steamId;     // host or GameServer SteamID64
		std::string address;     // direct IP (if available)
		int port = 0;            // direct game port
		std::string netKey;      // base64 AES net key
		uint32_t checksum = 0;
		int numPlayers = 0;
		int maxPlayers = 0;
		int ping = -1;
		std::string pingLocation;
		std::string region;
		int tickRate = 0;
		int numBots = 0;
		bool joinLocked = false;
		bool hidden = false;
		bool isDedicated = false;
	};

	struct HostAdvertise_t
	{
		std::string name;
		std::string description;
		std::string map;
		std::string playlist;
		std::string version;
		std::string transport;   // "steam" or "udp"
		std::string netKey;
		std::string ip;
		uint16_t port = 37015;
		uint32_t checksum = 0;
		int numPlayers = 0;
		int numBots = 0;
		int maxPlayers = 60;
		int visibility = 2;      // 0 = Offline, 1 = Hidden/Friends, 2 = Public
		bool joinLocked = false;
		std::string pingLocation;
		std::string region;
		int tickRate = 0;
	};

	struct PartyMember_t
	{
		uint64_t steamId = 0;
		std::string personaName;
		std::string legend;
		std::string skin;
		bool ready = false;
		bool isLeader = false;
		bool inMatch = false;
		int level = 1;
		int xp = 0;
		int kills = 0;
		int deaths = 0;
		int wins = 0;
		int damage = 0;
		int matches = 0;
		std::string pingLocation;
	};

	struct PartyChatMessage_t
	{
		uint64_t senderSteamId = 0;
		std::string senderName;
		std::string message;
		uint32_t timestamp = 0;
	};

	struct PartyState_t
	{
		bool inParty = false;
		uint64_t lobbyId = 0;
		uint64_t leaderSteamId = 0;
		bool isLeader = false;
		std::string partyId;
		std::string playlist;
		std::string map;
		std::string state;       // "idle", "searching", "launching"
		int maxMembers = 3;
		bool friendsOnly = true;
		std::vector<PartyMember_t> members;
		std::vector<PartyChatMessage_t> chat;
	};

	struct QuickMatchState_t
	{
		bool active = false;
		std::string stage;       // "idle", "searching", "queuing", "electing", "hosting", "connecting"
		std::string statusText;
		std::string playlist;
		std::string map;
		uint64_t queueLobbyId = 0;
		int queuedPlayers = 0;
		int minPlayers = 1;
		int maxPlayers = 60;
		int waitSecondsLeft = 0;
		uint64_t electedHostSteamId = 0;
		bool weAreElectedHost = false;
	};

	struct FavoriteServer_t
	{
		bool isFavorite = false;
		bool isHistory = false;
		bool isSteamId = false;
		uint64_t steamId = 0;
		std::string address;
		uint16_t port = 0;
		uint16_t queryPort = 0;
		uint32_t lastPlayedTimestamp = 0;
	};

	struct Callbacks_t
	{
		std::function<void(const std::string& newName)> onPersonaNameChanged;
		std::function<void(bool active)> onOverlayToggled;
		std::function<void(const std::string& msg)> onTransportLog;
		std::function<void(uint64_t steamId, const std::string& reason)> onAuthInvalidated;
		std::function<void(const ServerListing_t& server)> onLobbyJoinRequested;
		std::function<void(const PartyState_t& party)> onPartyUpdated;
		std::function<void(const ServerListing_t& server, const std::string& partyId)> onPartyMatchTarget;
		std::function<void(const PartyChatMessage_t& msg)> onPartyChatMessage;
		std::function<void(const std::string& playlist, const std::string& map)> onQuickMatchHostElected;
		std::function<void(const ServerListing_t& server)> onQuickMatchConnectTarget;
		std::function<void(uint64_t lobbyId, uint64_t departedSteamId)> onMatchLobbyHostLeft;
		std::function<void(uint64_t newHostSteamId, uint64_t lobbyId, uint32_t seq, const std::string& netKey, const std::string& map, const std::string& playlist, const std::string& serverName)> onMatchLobbyMigratedHost;
	};

	struct TransportStats_t
	{
		uint64_t packetsSent = 0;
		uint64_t packetsReceived = 0;
		uint64_t bytesSent = 0;
		uint64_t bytesReceived = 0;
		uint64_t sendFailures = 0;
	};

	struct FriendInfo_t
	{
		uint64_t steamId = 0;
		std::string personaName;
		int personaState = 0;      // EPersonaState (1=Online, 2=Busy, 3=Away, 4=Snooze, etc.)
		bool inSkyhook = false;
		bool inServer = false;     // true when playing on a match server (not mp_lobby)
		bool canJoin = false;      // true when match server or joinable party lobby is available
		bool inParty = false;      // true when friend is in a Skyhook pre-game Party Lobby
		bool canJoinParty = false; // true when friend's party lobby has open slots
		uint64_t partyLobbyId = 0;
		int partySize = 0;
		int partyMax = 3;
		uint64_t lobbyId = 0;
		std::string serverId;
		std::string serverName;
		std::string map;
		std::string playlist;
		std::string hostSteamId;
		std::string address;
		int port = 0;
		std::string netKey;
		std::string transport;     // "steam" or "udp"
		std::string statusText;
	};

	struct RichPresenceState_t
	{
		bool inServer = false;
		uint64_t lobbyId = 0;
		uint64_t partyLobbyId = 0;
		int partySize = 1;
		int partyMax = 3;
		std::string partyGroupId;
		std::string serverId;
		std::string serverName;
		std::string map;
		std::string playlist;
		std::string hostSteamId;
		std::string address;
		int port = 0;
		std::string netKey;
		std::string transport;
	};

	// Returns true if Steamworks support was compiled into this binary.
	bool IsCompiledIn();

	// Client Steamworks API lifecycle (requires steam_api64.dll and running Steam client).
	bool Init(const Callbacks_t& callbacks = {});
	void Shutdown();
	void RunCallbacks();

	bool IsInitialized();
	bool IsOverlayEnabled();
	bool IsOverlayActive();
	uint32_t GetServerRealTime();

	uint64_t GetSteamID();
	uint32_t GetAppID();
	std::string GetPersonaName();
	std::string GetGameLanguage();

	// Dedicated server SteamGameServer API lifecycle (anonymous logon, no Steam client required).
	bool InitGameServer(
		uint16_t gamePort,
		uint16_t queryPort,
		uint32_t appId,
		const std::function<void(const std::string&)>& onLog,
		const std::function<void(uint64_t, const std::string&)>& onAuthInvalidated,
		std::string& outError);
	void ShutdownGameServer();
	void RunGameServerCallbacks();

	bool IsGameServerInitialized();
	bool IsGameServerLoggedOn();
	uint64_t GetGameServerSteamID();

	// Listen server Steam Lobby advertisement (ISteamMatchmaking).
	void UpdateHostedLobby(const HostAdvertise_t& info);
	void LeaveHostedLobby();
	uint64_t GetHostedLobbyID();
	bool OpenLobbyInviteDialog();

	// Active Match Lobby membership & Live Host Migration election (ISteamMatchmaking).
	bool JoinMatchLobby(uint64_t lobbyId);
	void LeaveMatchLobby();
	uint64_t GetJoinedMatchLobbyID();
	void GetMatchLobbyMembers(std::vector<uint64_t>& outMembers);
	std::string GetUserPersonaNameById(uint64_t steamId);
	bool ElectMigrationHost(const std::unordered_set<uint64_t>& excludeIds, uint64_t& outWinnerId, std::string& outWinnerName);
	void NotifyMatchLobbyHostDeparting(uint64_t oldHostSteamId);
	void PublishMatchLobbyMigratedHost(uint64_t newHostSteamId, const std::string& netKey, uint32_t seq, const std::string& map, const std::string& playlist, const std::string& serverName);

	// Pre-Game Party / Squad System (ISteamMatchmaking 3-slot Party Lobby).
	bool CreateParty(int maxMembers = 3, bool friendsOnly = true);
	bool JoinPartyLobby(uint64_t lobbyId);
	void LeaveParty();
	bool InviteFriendToParty(uint64_t friendSteamId);
	bool OpenPartyInviteDialog();
	void SetPartyMemberState(const std::string& legend, const std::string& skin, bool ready, int level, int kills, int wins, bool inMatch = false);
	void SetPartyMemberCosmetics(const std::string& legend, const std::string& skin);
	void SetPartyMemberStats(int level, int xp, int kills, int deaths, int wins, int damage, int matches);
	void SetPartyPlaylist(const std::string& playlist, const std::string& map);
	void SetPartyStateString(const std::string& state);
	void SetPartyPrivacy(bool friendsOnly);
	void SetPartyTargetMatch(const ServerListing_t& target);
	bool SendPartyChat(const std::string& message);
	PartyState_t GetPartyState();

	// Quick Match / Auto-Queue with playlist min_players & Lowest-Ping Listen-Host Election.
	bool StartQuickMatch(const std::string& playlist, const std::string& defaultMap, bool canHost = true, int minPlayers = 1, int maxPlayers = 60, int waitSeconds = 5);
	void CancelQuickMatch();
	void NotifyQuickMatchHostReady(const ServerListing_t& hostedListing);
	QuickMatchState_t GetQuickMatchState();

	// Account-Synced Favorites & Server History (ISteamMatchmaking).
	bool SetServerFavorite(const ServerListing_t& server, bool favorite);
	bool RecordServerHistory(const ServerListing_t& server);
	std::vector<FavoriteServer_t> GetAccountFavoritesAndHistory();
	bool IsServerFavorite(const ServerListing_t& server);
	bool IsServerInHistory(const ServerListing_t& server);
	uint32_t GetServerLastPlayed(const ServerListing_t& server);

	// Dedicated server Steam Master Server advertisement (ISteamGameServer).
	void UpdateGameServerListing(const HostAdvertise_t& info);

	// Client Steam Server Browser query (Steam Lobbies + Steam Internet & LAN Dedicated Servers).
	// Safe to call from a background worker thread; executes Steam API calls on the main thread pump.
	bool QuerySteamServerList(
		uint32_t appId,
		const char* sdkVersion,
		std::vector<ServerListing_t>& outServers,
		std::string& outError,
		uint32_t timeoutMs = 4500);

	// Native Steam session ticket authentication (no external master server required).
	bool GetAuthSessionTicketBytes(uint64_t targetSteamId, std::vector<uint8_t>& outTicket);
	bool BeginAuthSession(const uint8_t* ticket, int ticketLen, uint64_t clientSteamId, bool useGameServer, std::string& outError);
	void EndAuthSession(uint64_t clientSteamId, bool useGameServer);

	// Returns the active host SteamID64 for Steam SDR transport (GameServer ID on dedicated,
	// or logged-in User ID on listen server), or 0 if not ready.
	uint64_t GetHostTransportSteamID(bool isDedicated);

	// Controls whether incoming Steam P2P sessions from arbitrary clients are auto-accepted.
	void SetAcceptIncomingSessions(bool accept);

	// Registers/updates the client/listen-server callback invoked when Steam invalidates a peer's auth ticket.
	void SetClientAuthInvalidatedCallback(const std::function<void(uint64_t, const std::string&)>& cb);

	// Sends an unreliable-no-nagle game datagram over ISteamNetworkingMessages (ICE + Valve SDR).
	bool SendP2PMessage(uint64_t remoteSteamId, int channel, const void* data, int length, bool useGameServer);

	// Non-blocking poll for one incoming game datagram on `channel`.
	bool ReceiveP2PMessage(int channel, bool useGameServer, uint64_t& outRemoteSteamId, void* outBuf, int maxLen, int& outLen);

	// Reliable Steam SDR channel helpers (used for Host Migration checkpoints & handoff control).
	bool SendReliableP2PMessage(uint64_t remoteSteamId, int channel, const void* data, int length);
	bool ReceiveReliableP2PMessage(int channel, uint64_t& outRemoteSteamId, std::vector<uint8_t>& outBuf);

	// Human-readable Steam Datagram Relay availability status.
	std::string GetRelayNetworkStatusString(bool useGameServer);
	TransportStats_t GetTransportStats();

	// Steam SDR ping location, auto-detected region tag, and zero-packet RTT estimation.
	std::string GetLocalPingLocationString();
	std::string GetLocalRegionTag();
	int EstimatePingFromLocationString(const std::string& remotePingLocation);

	// Virtual IPv6 address encoding/decoding helpers.
	void EncodeSteamVirtualIPv6(uint64_t steamId, uint8_t outAddr16[16]);
	bool TryDecodeSteamVirtualIPv6(const uint8_t addr16[16], uint64_t& outSteamId);
	std::string FormatSteamVirtualIPv6(uint64_t steamId);

	// Optional Web API ticket (only used when connecting via a custom Pylon master server).
	bool RequestWebApiAuthTicketHex(const char* identity, std::string& outHexTicket, uint32_t timeoutMs = 5000);
	void CancelAuthTicket();

	// position: 0 = top-left, 1 = top-right, 2 = bottom-left, 3 = bottom-right
	void SetOverlayNotificationPosition(int position);
	bool OpenUserProfileOverlay(uint64_t steamId);
	bool OpenAddFriendOverlay(uint64_t steamId);

	bool SetRichPresence(const char* key, const char* value);
	void ClearRichPresence();

	// High-level Skyhook Rich Presence + Steam Friends discovery.
	void UpdateClientRichPresence(const RichPresenceState_t& state);
	void RequestFriendsRichPresence();
	std::vector<FriendInfo_t> GetSkyhookFriends();
	bool JoinLobbyById(uint64_t lobbyId);
}
