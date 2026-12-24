#pragma once

#include <cstdint>
#include <functional>
#include <string>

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

	struct Callbacks_t
	{
		std::function<void(const std::string& newName)> onPersonaNameChanged;
		std::function<void(bool active)> onOverlayToggled;
		std::function<void(const std::string& msg)> onTransportLog;
	};

	struct TransportStats_t
	{
		uint64_t packetsSent = 0;
		uint64_t packetsReceived = 0;
		uint64_t bytesSent = 0;
		uint64_t bytesReceived = 0;
		uint64_t sendFailures = 0;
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
	std::string GetPersonaName();
	std::string GetGameLanguage();

	// Dedicated server SteamGameServer API lifecycle (anonymous logon, no Steam client required).
	bool InitGameServer(uint16_t gamePort, uint32_t appId, const std::function<void(const std::string&)>& onLog, std::string& outError);
	void ShutdownGameServer();
	void RunGameServerCallbacks();

	bool IsGameServerInitialized();
	bool IsGameServerLoggedOn();
	uint64_t GetGameServerSteamID();

	// Returns the active host SteamID64 for Steam SDR transport (GameServer ID on dedicated,
	// or logged-in User ID on listen server), or 0 if not ready.
	uint64_t GetHostTransportSteamID(bool isDedicated);

	// Controls whether incoming Steam P2P sessions from arbitrary clients are auto-accepted
	// (should be enabled while hosting a listen or dedicated server with sv_steam_transport=1).
	void SetAcceptIncomingSessions(bool accept);

	// Sends an unreliable-no-nagle game datagram over ISteamNetworkingMessages (ICE + Valve SDR).
	bool SendP2PMessage(uint64_t remoteSteamId, int channel, const void* data, int length, bool useGameServer);

	// Non-blocking poll for one incoming game datagram on `channel`.
	// Returns true if a message was copied into `outBuf` (`outLen` bytes) from `outRemoteSteamId`.
	bool ReceiveP2PMessage(int channel, bool useGameServer, uint64_t& outRemoteSteamId, void* outBuf, int maxLen, int& outLen);

	// Human-readable Steam Datagram Relay availability status.
	std::string GetRelayNetworkStatusString(bool useGameServer);
	TransportStats_t GetTransportStats();

	// Virtual IPv6 address encoding/decoding helpers.
	void EncodeSteamVirtualIPv6(uint64_t steamId, uint8_t outAddr16[16]);
	bool TryDecodeSteamVirtualIPv6(const uint8_t addr16[16], uint64_t& outSteamId);
	std::string FormatSteamVirtualIPv6(uint64_t steamId);

	// Requests a Web API auth ticket via ISteamUser::GetAuthTicketForWebApi(identity)
	// and blocks until GetTicketForWebApiResponse_t arrives (on the main thread callback pump)
	// or timeoutMs elapses. Returns uppercase hex-encoded ticket in outHexTicket.
	bool RequestWebApiAuthTicketHex(const char* identity, std::string& outHexTicket, uint32_t timeoutMs = 5000);

	// Cancels the currently active Steam auth ticket, if any.
	void CancelAuthTicket();

	// position: 0 = top-left, 1 = top-right, 2 = bottom-left, 3 = bottom-right
	void SetOverlayNotificationPosition(int position);

	bool SetRichPresence(const char* key, const char* value);
	void ClearRichPresence();
}
