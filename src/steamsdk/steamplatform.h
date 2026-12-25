#pragma once

#include <cstdint>
#include <functional>
#include <string>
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
		int maxPlayers = 60;
		int visibility = 2;      // 0 = Offline, 1 = Hidden/Friends, 2 = Public
		std::string pingLocation;
		std::string region;
		int tickRate = 0;
	};

	struct Callbacks_t
	{
		std::function<void(const std::string& newName)> onPersonaNameChanged;
		std::function<void(bool active)> onOverlayToggled;
		std::function<void(const std::string& msg)> onTransportLog;
		std::function<void(uint64_t steamId, const std::string& reason)> onAuthInvalidated;
		std::function<void(const ServerListing_t& server)> onLobbyJoinRequested;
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
		bool canJoin = false;      // true when lobbyId, hostSteamId, or address:port is available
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

	bool SetRichPresence(const char* key, const char* value);
	void ClearRichPresence();

	// High-level Skyhook Rich Presence + Steam Friends discovery.
	void UpdateClientRichPresence(const RichPresenceState_t& state);
	void RequestFriendsRichPresence();
	std::vector<FriendInfo_t> GetSkyhookFriends();
	bool JoinLobbyById(uint64_t lobbyId);
}
