#include "steamplatform.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_set>

#ifdef USE_STEAMWORKS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <steam/steam_api.h>
#include <steam/steam_gameserver.h>
#include <steam/isteamnetworkingmessages.h>
#include <steam/isteamnetworkingutils.h>
#endif

namespace SteamPlatform
{
	namespace
	{
		std::atomic<bool> s_bInitialized{ false };
		std::atomic<bool> s_bShuttingDown{ false };
		std::atomic<bool> s_bOverlayActive{ false };

		std::atomic<bool> s_bGameServerInit{ false };
		std::atomic<bool> s_bGameServerLoggedOn{ false };
		std::atomic<uint64_t> s_uGameServerSteamId{ 0 };

		std::atomic<bool> s_bAcceptIncomingSessions{ false };

		std::atomic<uint64_t> s_uPacketsSent{ 0 };
		std::atomic<uint64_t> s_uPacketsReceived{ 0 };
		std::atomic<uint64_t> s_uBytesSent{ 0 };
		std::atomic<uint64_t> s_uBytesReceived{ 0 };
		std::atomic<uint64_t> s_uSendFailures{ 0 };

		Callbacks_t s_Callbacks;
		std::function<void(const std::string&)> s_GameServerLogCb;

		std::mutex s_PeerMutex;
		std::unordered_set<uint64_t> s_KnownOutboundPeers;

#ifdef USE_STEAMWORKS
		std::mutex s_TicketMutex;
		std::condition_variable s_TicketCv;
		HAuthTicket s_hActiveTicket = k_HAuthTicketInvalid;
		HAuthTicket s_hPendingTicket = k_HAuthTicketInvalid;
		bool s_bTicketReady = false;
		bool s_bTicketSuccess = false;
		std::string s_PendingTicketHex;

		static bool EnsureSteamApiDllLoaded()
		{
			HMODULE hSteamDll = GetModuleHandleA("steam_api64.dll");
			if (!hSteamDll)
			{
				hSteamDll = LoadLibraryA("steam_api64.dll");
			}
			return hSteamDll != nullptr;
		}

		static std::string BytesToHexUpper(const uint8* data, int length)
		{
			static constexpr char kHexChars[] = "0123456789ABCDEF";
			std::string result;
			result.resize(static_cast<size_t>(length) * 2);

			for (int i = 0; i < length; ++i)
			{
				const uint8 b = data[i];
				result[static_cast<size_t>(i) * 2] = kHexChars[(b >> 4) & 0x0F];
				result[static_cast<size_t>(i) * 2 + 1] = kHexChars[b & 0x0F];
			}

			return result;
		}

		static const char* RelayAvailToString(ESteamNetworkingAvailability avail)
		{
			switch (avail)
			{
			case k_ESteamNetworkingAvailability_CannotTry:      return "CannotTry";
			case k_ESteamNetworkingAvailability_Failed:         return "Failed";
			case k_ESteamNetworkingAvailability_Previously:     return "Previously";
			case k_ESteamNetworkingAvailability_Retrying:       return "Retrying";
			case k_ESteamNetworkingAvailability_NeverTried:     return "NeverTried";
			case k_ESteamNetworkingAvailability_Waiting:        return "Waiting";
			case k_ESteamNetworkingAvailability_Attempting:     return "Attempting";
			case k_ESteamNetworkingAvailability_Current:        return "Available";
			default:                                            return "Unknown";
			}
		}

		static void LogClientTransport(const std::string& msg)
		{
			if (s_Callbacks.onTransportLog)
			{
				s_Callbacks.onTransportLog(msg);
			}
		}

		static void LogServerTransport(const std::string& msg)
		{
			if (s_GameServerLogCb)
			{
				s_GameServerLogCb(msg);
			}
		}

		class CSteamCallbackHandler
		{
		public:
			STEAM_CALLBACK(CSteamCallbackHandler, OnPersonaStateChange, PersonaStateChange_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnGameOverlayActivated, GameOverlayActivated_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnGetTicketForWebApiResponse, GetTicketForWebApiResponse_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnMessagesSessionRequest, SteamNetworkingMessagesSessionRequest_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnMessagesSessionFailed, SteamNetworkingMessagesSessionFailed_t);
		};

		void CSteamCallbackHandler::OnPersonaStateChange(PersonaStateChange_t* pParam)
		{
			if (!pParam || !SteamUser() || !SteamFriends())
				return;

			if ((pParam->m_nChangeFlags & k_EPersonaChangeName) == 0)
				return;

			if (pParam->m_ulSteamID != SteamUser()->GetSteamID().ConvertToUint64())
				return;

			if (s_Callbacks.onPersonaNameChanged)
			{
				const char* pszName = SteamFriends()->GetPersonaName();
				if (pszName && pszName[0])
				{
					s_Callbacks.onPersonaNameChanged(pszName);
				}
			}
		}

		void CSteamCallbackHandler::OnGameOverlayActivated(GameOverlayActivated_t* pParam)
		{
			if (!pParam)
				return;

			const bool bActive = (pParam->m_bActive != 0);
			s_bOverlayActive.store(bActive, std::memory_order_release);

			if (s_Callbacks.onOverlayToggled)
			{
				s_Callbacks.onOverlayToggled(bActive);
			}
		}

		void CSteamCallbackHandler::OnGetTicketForWebApiResponse(GetTicketForWebApiResponse_t* pParam)
		{
			if (!pParam)
				return;

			std::lock_guard<std::mutex> lock(s_TicketMutex);

			if (s_hPendingTicket == k_HAuthTicketInvalid || pParam->m_hAuthTicket != s_hPendingTicket)
				return;

			if (pParam->m_eResult == k_EResultOK && pParam->m_cubTicket > 0 &&
				pParam->m_cubTicket <= GetTicketForWebApiResponse_t::k_nCubTicketMaxLength)
			{
				s_PendingTicketHex = BytesToHexUpper(pParam->m_rgubTicket, pParam->m_cubTicket);
				s_bTicketSuccess = true;
			}
			else
			{
				s_PendingTicketHex.clear();
				s_bTicketSuccess = false;
			}

			s_bTicketReady = true;
			s_TicketCv.notify_all();
		}

		void CSteamCallbackHandler::OnMessagesSessionRequest(SteamNetworkingMessagesSessionRequest_t* pParam)
		{
			if (!pParam || !SteamNetworkingMessages())
				return;

			const uint64_t remoteId = pParam->m_identityRemote.GetSteamID64();
			bool allow = s_bAcceptIncomingSessions.load(std::memory_order_acquire);

			if (!allow && remoteId != 0)
			{
				std::lock_guard<std::mutex> lock(s_PeerMutex);
				allow = (s_KnownOutboundPeers.find(remoteId) != s_KnownOutboundPeers.end());
			}

			if (allow)
			{
				SteamNetworkingMessages()->AcceptSessionWithUser(pParam->m_identityRemote);
				char buf[128];
				std::snprintf(buf, sizeof(buf), "Accepted Steam P2P session from %llu", static_cast<unsigned long long>(remoteId));
				LogClientTransport(buf);
			}
		}

		void CSteamCallbackHandler::OnMessagesSessionFailed(SteamNetworkingMessagesSessionFailed_t* pParam)
		{
			if (!pParam || !SteamNetworkingMessages())
				return;

			const uint64_t remoteId = pParam->m_info.m_identityRemote.GetSteamID64();
			SteamNetworkingMessages()->CloseSessionWithUser(pParam->m_info.m_identityRemote);

			char buf[256];
			std::snprintf(buf, sizeof(buf), "Steam P2P session failed with %llu (reason %d: %s)",
				static_cast<unsigned long long>(remoteId),
				static_cast<int>(pParam->m_info.m_eEndReason),
				pParam->m_info.m_szEndDebug);
			LogClientTransport(buf);
		}

		class CSteamGameServerCallbackHandler
		{
		public:
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnSteamServersConnected, SteamServersConnected_t);
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnSteamServerConnectFailure, SteamServerConnectFailure_t);
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnSteamServersDisconnected, SteamServersDisconnected_t);
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnMessagesSessionRequest, SteamNetworkingMessagesSessionRequest_t);
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnMessagesSessionFailed, SteamNetworkingMessagesSessionFailed_t);
		};

		void CSteamGameServerCallbackHandler::OnSteamServersConnected(SteamServersConnected_t* /*pParam*/)
		{
			const uint64_t sid = SteamGameServer() ? SteamGameServer()->GetSteamID().ConvertToUint64() : 0;
			s_uGameServerSteamId.store(sid, std::memory_order_release);
			s_bGameServerLoggedOn.store(sid != 0, std::memory_order_release);

			char buf[160];
			std::snprintf(buf, sizeof(buf), "Steam GameServer connected: SteamID=%llu virtual=[%s]:%u",
				static_cast<unsigned long long>(sid),
				FormatSteamVirtualIPv6(sid).c_str(),
				static_cast<unsigned>(kSteamVirtualServerPort));
			LogServerTransport(buf);
		}

		void CSteamGameServerCallbackHandler::OnSteamServerConnectFailure(SteamServerConnectFailure_t* pParam)
		{
			s_bGameServerLoggedOn.store(false, std::memory_order_release);
			char buf[128];
			std::snprintf(buf, sizeof(buf), "Steam GameServer connect failure (EResult=%d)",
				pParam ? static_cast<int>(pParam->m_eResult) : -1);
			LogServerTransport(buf);
		}

		void CSteamGameServerCallbackHandler::OnSteamServersDisconnected(SteamServersDisconnected_t* pParam)
		{
			s_bGameServerLoggedOn.store(false, std::memory_order_release);
			char buf[128];
			std::snprintf(buf, sizeof(buf), "Steam GameServer disconnected (EResult=%d)",
				pParam ? static_cast<int>(pParam->m_eResult) : -1);
			LogServerTransport(buf);
		}

		void CSteamGameServerCallbackHandler::OnMessagesSessionRequest(SteamNetworkingMessagesSessionRequest_t* pParam)
		{
			if (!pParam || !SteamGameServerNetworkingMessages())
				return;

			if (!s_bAcceptIncomingSessions.load(std::memory_order_acquire))
				return;

			SteamGameServerNetworkingMessages()->AcceptSessionWithUser(pParam->m_identityRemote);
			const uint64_t remoteId = pParam->m_identityRemote.GetSteamID64();
			char buf[128];
			std::snprintf(buf, sizeof(buf), "Accepted Steam SDR client session from %llu",
				static_cast<unsigned long long>(remoteId));
			LogServerTransport(buf);
		}

		void CSteamGameServerCallbackHandler::OnMessagesSessionFailed(SteamNetworkingMessagesSessionFailed_t* pParam)
		{
			if (!pParam || !SteamGameServerNetworkingMessages())
				return;

			const uint64_t remoteId = pParam->m_info.m_identityRemote.GetSteamID64();
			SteamGameServerNetworkingMessages()->CloseSessionWithUser(pParam->m_info.m_identityRemote);

			char buf[256];
			std::snprintf(buf, sizeof(buf), "Steam SDR client session failed with %llu (reason %d: %s)",
				static_cast<unsigned long long>(remoteId),
				static_cast<int>(pParam->m_info.m_eEndReason),
				pParam->m_info.m_szEndDebug);
			LogServerTransport(buf);
		}

		std::unique_ptr<CSteamCallbackHandler> s_pCallbackHandler;
		std::unique_ptr<CSteamGameServerCallbackHandler> s_pGameServerCallbackHandler;
#endif // USE_STEAMWORKS
	}

	bool IsCompiledIn()
	{
#ifdef USE_STEAMWORKS
		return true;
#else
		return false;
#endif
	}

	bool Init(const Callbacks_t& callbacks)
	{
#ifndef USE_STEAMWORKS
		(void)callbacks;
		return false;
#else
		if (s_bShuttingDown.load(std::memory_order_acquire))
			return false;

		if (s_bInitialized.load(std::memory_order_acquire))
			return true;

		if (!EnsureSteamApiDllLoaded())
			return false;

		if (!SteamAPI_Init())
			return false;

		s_Callbacks = callbacks;
		s_pCallbackHandler = std::make_unique<CSteamCallbackHandler>();
		s_bOverlayActive.store(false, std::memory_order_release);
		s_bInitialized.store(true, std::memory_order_release);

		// Pre-initialize Valve's Steam Datagram Relay (SDR) network so P2P/SDR
		// connections establish immediately with zero port forwarding.
		if (ISteamNetworkingUtils* pNetUtils = SteamNetworkingUtils())
		{
			pNetUtils->InitRelayNetworkAccess();
		}

		return true;
#endif
	}

	void Shutdown()
	{
		s_bShuttingDown.store(true, std::memory_order_release);
		s_bAcceptIncomingSessions.store(false, std::memory_order_release);

#ifdef USE_STEAMWORKS
		if (!s_bInitialized.exchange(false, std::memory_order_acq_rel))
			return;

		{
			std::lock_guard<std::mutex> lock(s_TicketMutex);
			if (s_hActiveTicket != k_HAuthTicketInvalid && SteamUser())
			{
				SteamUser()->CancelAuthTicket(s_hActiveTicket);
				s_hActiveTicket = k_HAuthTicketInvalid;
			}
			s_hPendingTicket = k_HAuthTicketInvalid;
			s_bTicketReady = true;
			s_bTicketSuccess = false;
			s_PendingTicketHex.clear();
		}
		s_TicketCv.notify_all();

		s_pCallbackHandler.reset();
		s_Callbacks = {};
		s_bOverlayActive.store(false, std::memory_order_release);

		SteamAPI_Shutdown();
#endif
	}

	void RunCallbacks()
	{
#ifdef USE_STEAMWORKS
		if (!s_bInitialized.load(std::memory_order_acquire) || s_bShuttingDown.load(std::memory_order_acquire))
			return;

		SteamAPI_RunCallbacks();
#endif
	}

	bool InitGameServer(uint16_t gamePort, uint32_t appId, const std::function<void(const std::string&)>& onLog, std::string& outError)
	{
		outError.clear();
#ifndef USE_STEAMWORKS
		(void)gamePort;
		(void)appId;
		(void)onLog;
		outError = "Steamworks not compiled in";
		return false;
#else
		if (s_bShuttingDown.load(std::memory_order_acquire))
		{
			outError = "Shutting down";
			return false;
		}

		if (s_bGameServerInit.load(std::memory_order_acquire))
			return true;

		if (!EnsureSteamApiDllLoaded())
		{
			outError = "steam_api64.dll not found";
			return false;
		}

		// Ensure SteamAppId is set in environment so dedicated servers work even
		// when started from a working directory without steam_appid.txt.
		if (appId != 0 && GetEnvironmentVariableA("SteamAppId", nullptr, 0) == 0)
		{
			char appBuf[32];
			std::snprintf(appBuf, sizeof(appBuf), "%u", appId);
			SetEnvironmentVariableA("SteamAppId", appBuf);
			SetEnvironmentVariableA("SteamGameId", appBuf);
		}

		SteamErrMsg errMsg{};
		const ESteamAPIInitResult res = SteamGameServer_InitEx(
			0,
			gamePort,
			STEAMGAMESERVER_QUERY_PORT_SHARED,
			eServerModeNoAuthentication,
			"1.0.0.0",
			&errMsg);

		if (res != k_ESteamAPIInitResult_OK)
		{
			outError = errMsg[0] ? std::string(errMsg) : ("SteamGameServer_InitEx failed (code " + std::to_string(static_cast<int>(res)) + ")");
			return false;
		}

		s_GameServerLogCb = onLog;
		s_pGameServerCallbackHandler = std::make_unique<CSteamGameServerCallbackHandler>();

		if (ISteamGameServer* pGS = SteamGameServer())
		{
			pGS->SetProduct("skyhook");
			pGS->SetModDir("skyhook");
			pGS->SetGameDescription("Skyhook");
			pGS->SetDedicatedServer(true);
			pGS->LogOnAnonymous();
		}

		if (ISteamNetworkingUtils* pNetUtils = SteamNetworkingUtils())
		{
			pNetUtils->InitRelayNetworkAccess();
		}

		s_bAcceptIncomingSessions.store(true, std::memory_order_release);
		s_bGameServerInit.store(true, std::memory_order_release);
		return true;
#endif
	}

	void ShutdownGameServer()
	{
		s_bShuttingDown.store(true, std::memory_order_release);
		s_bAcceptIncomingSessions.store(false, std::memory_order_release);

#ifdef USE_STEAMWORKS
		if (!s_bGameServerInit.exchange(false, std::memory_order_acq_rel))
			return;

		s_bGameServerLoggedOn.store(false, std::memory_order_release);
		s_uGameServerSteamId.store(0, std::memory_order_release);
		s_pGameServerCallbackHandler.reset();
		s_GameServerLogCb = {};

		SteamGameServer_Shutdown();
#endif
	}

	void RunGameServerCallbacks()
	{
#ifdef USE_STEAMWORKS
		if (!s_bGameServerInit.load(std::memory_order_acquire) || s_bShuttingDown.load(std::memory_order_acquire))
			return;

		SteamGameServer_RunCallbacks();
#endif
	}

	bool IsGameServerInitialized()
	{
		return s_bGameServerInit.load(std::memory_order_acquire);
	}

	bool IsGameServerLoggedOn()
	{
		return s_bGameServerLoggedOn.load(std::memory_order_acquire);
	}

	uint64_t GetGameServerSteamID()
	{
		return s_uGameServerSteamId.load(std::memory_order_acquire);
	}

	uint64_t GetHostTransportSteamID(bool isDedicated)
	{
		if (isDedicated)
		{
			return IsGameServerLoggedOn() ? GetGameServerSteamID() : 0;
		}
		return IsInitialized() ? GetSteamID() : 0;
	}

	void SetAcceptIncomingSessions(bool accept)
	{
		s_bAcceptIncomingSessions.store(accept, std::memory_order_release);
	}

	bool SendP2PMessage(uint64_t remoteSteamId, int channel, const void* data, int length, bool useGameServer)
	{
#ifndef USE_STEAMWORKS
		(void)remoteSteamId; (void)channel; (void)data; (void)length; (void)useGameServer;
		return false;
#else
		if (!data || length <= 0 || remoteSteamId == 0)
			return false;

		ISteamNetworkingMessages* pMessages = useGameServer
			? (s_bGameServerInit.load(std::memory_order_acquire) ? SteamGameServerNetworkingMessages() : nullptr)
			: (s_bInitialized.load(std::memory_order_acquire) ? SteamNetworkingMessages() : nullptr);

		if (!pMessages)
		{
			s_uSendFailures.fetch_add(1, std::memory_order_relaxed);
			return false;
		}

		if (!useGameServer)
		{
			std::lock_guard<std::mutex> lock(s_PeerMutex);
			s_KnownOutboundPeers.insert(remoteSteamId);
		}

		SteamNetworkingIdentity identity;
		identity.Clear();
		identity.SetSteamID64(remoteSteamId);

		const int flags = k_nSteamNetworkingSend_UnreliableNoNagle | k_nSteamNetworkingSend_AutoRestartBrokenSession;
		const EResult res = pMessages->SendMessageToUser(identity, data, static_cast<uint32>(length), flags, channel);

		if (res == k_EResultOK)
		{
			s_uPacketsSent.fetch_add(1, std::memory_order_relaxed);
			s_uBytesSent.fetch_add(static_cast<uint64_t>(length), std::memory_order_relaxed);
			return true;
		}

		s_uSendFailures.fetch_add(1, std::memory_order_relaxed);
		return false;
#endif
	}

	bool ReceiveP2PMessage(int channel, bool useGameServer, uint64_t& outRemoteSteamId, void* outBuf, int maxLen, int& outLen)
	{
		outRemoteSteamId = 0;
		outLen = 0;
#ifndef USE_STEAMWORKS
		(void)channel; (void)useGameServer; (void)outBuf; (void)maxLen;
		return false;
#else
		if (!outBuf || maxLen <= 0)
			return false;

		ISteamNetworkingMessages* pMessages = useGameServer
			? (s_bGameServerInit.load(std::memory_order_acquire) ? SteamGameServerNetworkingMessages() : nullptr)
			: (s_bInitialized.load(std::memory_order_acquire) ? SteamNetworkingMessages() : nullptr);

		if (!pMessages)
			return false;

		SteamNetworkingMessage_t* pMsg = nullptr;
		const int count = pMessages->ReceiveMessagesOnChannel(channel, &pMsg, 1);
		if (count <= 0 || !pMsg)
			return false;

		const uint64_t senderId = pMsg->m_identityPeer.GetSteamID64();
		const int size = pMsg->m_cbSize;
		bool ok = false;

		if (senderId != 0 && size > 0 && size <= maxLen && pMsg->m_pData)
		{
			std::memcpy(outBuf, pMsg->m_pData, static_cast<size_t>(size));
			outRemoteSteamId = senderId;
			outLen = size;
			ok = true;

			s_uPacketsReceived.fetch_add(1, std::memory_order_relaxed);
			s_uBytesReceived.fetch_add(static_cast<uint64_t>(size), std::memory_order_relaxed);
		}

		pMsg->Release();
		return ok;
#endif
	}

	std::string GetRelayNetworkStatusString(bool useGameServer)
	{
#ifndef USE_STEAMWORKS
		(void)useGameServer;
		return "Unavailable (not compiled)";
#else
		const bool ready = useGameServer
			? s_bGameServerInit.load(std::memory_order_acquire)
			: s_bInitialized.load(std::memory_order_acquire);

		if (!ready)
			return "Not initialized";

		ISteamNetworkingUtils* pNetUtils = SteamNetworkingUtils();
		if (!pNetUtils)
			return "No SteamNetworkingUtils";

		SteamRelayNetworkStatus_t status{};
		const ESteamNetworkingAvailability avail = pNetUtils->GetRelayNetworkStatus(&status);
		std::string result = RelayAvailToString(avail);
		if (status.m_debugMsg[0])
		{
			result += " (";
			result += status.m_debugMsg;
			result += ")";
		}
		return result;
#endif
	}

	TransportStats_t GetTransportStats()
	{
		TransportStats_t stats;
		stats.packetsSent = s_uPacketsSent.load(std::memory_order_relaxed);
		stats.packetsReceived = s_uPacketsReceived.load(std::memory_order_relaxed);
		stats.bytesSent = s_uBytesSent.load(std::memory_order_relaxed);
		stats.bytesReceived = s_uBytesReceived.load(std::memory_order_relaxed);
		stats.sendFailures = s_uSendFailures.load(std::memory_order_relaxed);
		return stats;
	}

	void EncodeSteamVirtualIPv6(uint64_t steamId, uint8_t outAddr16[16])
	{
		std::memcpy(outAddr16, kSteamVirtualIPv6Prefix, 8);
		for (int i = 0; i < 8; ++i)
		{
			outAddr16[8 + i] = static_cast<uint8_t>((steamId >> (56 - i * 8)) & 0xFFu);
		}
	}

	bool TryDecodeSteamVirtualIPv6(const uint8_t addr16[16], uint64_t& outSteamId)
	{
		if (std::memcmp(addr16, kSteamVirtualIPv6Prefix, 8) != 0)
			return false;

		uint64_t id = 0;
		for (int i = 0; i < 8; ++i)
		{
			id = (id << 8) | static_cast<uint64_t>(addr16[8 + i]);
		}

		if (id == 0)
			return false;

		outSteamId = id;
		return true;
	}

	std::string FormatSteamVirtualIPv6(uint64_t steamId)
	{
		uint8_t b[16];
		EncodeSteamVirtualIPv6(steamId, b);

		// Format 8 16-bit groups in lowercase hex without leading zeros per group.
		// Note: none of the upper 4 groups are zero (fd53:5445:414d:1), and valid
		// 64-bit SteamIDs have non-zero universe/account-type bits so zero-compression
		// is rare, and inet_pton/CNetAdr accepts full expanded lowercase hex cleanly.
		char buf[64];
		std::snprintf(buf, sizeof(buf), "%x:%x:%x:%x:%x:%x:%x:%x",
			(static_cast<unsigned>(b[0]) << 8) | b[1],
			(static_cast<unsigned>(b[2]) << 8) | b[3],
			(static_cast<unsigned>(b[4]) << 8) | b[5],
			(static_cast<unsigned>(b[6]) << 8) | b[7],
			(static_cast<unsigned>(b[8]) << 8) | b[9],
			(static_cast<unsigned>(b[10]) << 8) | b[11],
			(static_cast<unsigned>(b[12]) << 8) | b[13],
			(static_cast<unsigned>(b[14]) << 8) | b[15]);
		return std::string(buf);
	}

	bool IsInitialized()
	{
		return s_bInitialized.load(std::memory_order_acquire);
	}

	bool IsOverlayEnabled()
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamUtils())
			return false;

		return SteamUtils()->IsOverlayEnabled();
#else
		return false;
#endif
	}

	bool IsOverlayActive()
	{
		return s_bOverlayActive.load(std::memory_order_acquire);
	}

	uint64_t GetSteamID()
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamUser())
			return 0;

		return SteamUser()->GetSteamID().ConvertToUint64();
#else
		return 0;
#endif
	}

	std::string GetPersonaName()
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamFriends())
			return {};

		const char* pszName = SteamFriends()->GetPersonaName();
		return pszName ? std::string(pszName) : std::string();
#else
		return {};
#endif
	}

	std::string GetGameLanguage()
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamApps())
			return {};

		const char* pszLang = SteamApps()->GetCurrentGameLanguage();
		return pszLang ? std::string(pszLang) : std::string();
#else
		return {};
#endif
	}

	bool RequestWebApiAuthTicketHex(const char* identity, std::string& outHexTicket, uint32_t timeoutMs)
	{
		outHexTicket.clear();

#ifndef USE_STEAMWORKS
		(void)identity;
		(void)timeoutMs;
		return false;
#else
		if (!IsInitialized() || s_bShuttingDown.load(std::memory_order_acquire) || !SteamUser())
			return false;

		std::unique_lock<std::mutex> lock(s_TicketMutex);

		if (s_hActiveTicket != k_HAuthTicketInvalid)
		{
			SteamUser()->CancelAuthTicket(s_hActiveTicket);
			s_hActiveTicket = k_HAuthTicketInvalid;
		}

		s_bTicketReady = false;
		s_bTicketSuccess = false;
		s_PendingTicketHex.clear();

		const char* pchIdentity = (identity && identity[0]) ? identity : nullptr;
		const HAuthTicket hTicket = SteamUser()->GetAuthTicketForWebApi(pchIdentity);
		if (hTicket == k_HAuthTicketInvalid)
			return false;

		s_hActiveTicket = hTicket;
		s_hPendingTicket = hTicket;

		const bool completed = s_TicketCv.wait_for(
			lock,
			std::chrono::milliseconds(timeoutMs),
			[]() { return s_bTicketReady || s_bShuttingDown.load(std::memory_order_acquire); });

		s_hPendingTicket = k_HAuthTicketInvalid;

		if (!completed || !s_bTicketSuccess || s_PendingTicketHex.empty())
		{
			if (s_hActiveTicket != k_HAuthTicketInvalid && SteamUser())
			{
				SteamUser()->CancelAuthTicket(s_hActiveTicket);
				s_hActiveTicket = k_HAuthTicketInvalid;
			}
			return false;
		}

		outHexTicket = s_PendingTicketHex;
		return true;
#endif
	}

	void CancelAuthTicket()
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamUser())
			return;

		std::lock_guard<std::mutex> lock(s_TicketMutex);
		if (s_hActiveTicket != k_HAuthTicketInvalid)
		{
			SteamUser()->CancelAuthTicket(s_hActiveTicket);
			s_hActiveTicket = k_HAuthTicketInvalid;
		}
#endif
	}

	void SetOverlayNotificationPosition(int position)
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamUtils())
			return;

		ENotificationPosition pos = k_EPositionTopRight;
		switch (position)
		{
		case 0: pos = k_EPositionTopLeft; break;
		case 1: pos = k_EPositionTopRight; break;
		case 2: pos = k_EPositionBottomLeft; break;
		case 3: pos = k_EPositionBottomRight; break;
		default: break;
		}

		SteamUtils()->SetOverlayNotificationPosition(pos);
#else
		(void)position;
#endif
	}

	bool SetRichPresence(const char* key, const char* value)
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamFriends() || !key)
			return false;

		return SteamFriends()->SetRichPresence(key, value);
#else
		(void)key;
		(void)value;
		return false;
#endif
	}

	void ClearRichPresence()
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamFriends())
			return;

		SteamFriends()->ClearRichPresence();
#endif
	}
}
