#include "steamplatform.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#ifdef USE_STEAMWORKS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <steam/steam_api.h>
#include <steam/steam_gameserver.h>
#include <steam/isteammatchmaking.h>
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
		std::atomic<uint64_t> s_uHostedLobbyId{ 0 };

		std::atomic<bool> s_bAcceptIncomingSessions{ false };

		std::atomic<uint64_t> s_uPacketsSent{ 0 };
		std::atomic<uint64_t> s_uPacketsReceived{ 0 };
		std::atomic<uint64_t> s_uBytesSent{ 0 };
		std::atomic<uint64_t> s_uBytesReceived{ 0 };
		std::atomic<uint64_t> s_uSendFailures{ 0 };

		Callbacks_t s_Callbacks;
		std::function<void(const std::string&)> s_GameServerLogCb;
		std::function<void(uint64_t, const std::string&)> s_GameServerAuthInvalidCb;

		std::mutex s_PeerMutex;
		std::unordered_set<uint64_t> s_KnownOutboundPeers;

#ifdef USE_STEAMWORKS
		// Web API auth ticket state (optional Pylon mode)
		std::mutex s_TicketMutex;
		std::condition_variable s_TicketCv;
		HAuthTicket s_hActiveTicket = k_HAuthTicketInvalid;
		HAuthTicket s_hPendingTicket = k_HAuthTicketInvalid;
		bool s_bTicketReady = false;
		bool s_bTicketSuccess = false;
		std::string s_PendingTicketHex;

		// Native Steam session auth ticket state
		HAuthTicket s_hSessionTicket = k_HAuthTicketInvalid;

		// Listen server lobby hosting state (main thread)
		bool s_bCreatingLobby = false;
		int s_LastLobbyVisibility = 0;
		HostAdvertise_t s_DesiredLobbyInfo;
		bool s_bHasDesiredLobby = false;
		std::unordered_map<std::string, std::string> s_CachedLobbyData;

		// Dedicated server advertisement cache (main thread)
		bool s_bGsAdvertising = false;
		std::string s_LastGsName;
		std::string s_LastGsDesc;
		std::string s_LastGsMap;
		std::string s_LastGsTags;
		int s_LastGsMaxPlayers = -1;

		// Pending Friend "Join Game" lobby join
		uint64_t s_PendingJoinLobbyId = 0;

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

		static const char* BeginAuthResultToString(EBeginAuthSessionResult r)
		{
			switch (r)
			{
			case k_EBeginAuthSessionResultOK:               return "OK";
			case k_EBeginAuthSessionResultInvalidTicket:    return "Invalid Steam auth ticket";
			case k_EBeginAuthSessionResultDuplicateRequest: return "Duplicate Steam auth session";
			case k_EBeginAuthSessionResultInvalidVersion:   return "Invalid Steam ticket version";
			case k_EBeginAuthSessionResultGameMismatch:     return "Steam ticket app mismatch";
			case k_EBeginAuthSessionResultExpiredTicket:    return "Expired Steam auth ticket";
			default:                                        return "Steam auth failed";
			}
		}

		static const char* AuthResponseToString(EAuthSessionResponse r)
		{
			switch (r)
			{
			case k_EAuthSessionResponseOK:                                 return "OK";
			case k_EAuthSessionResponseUserNotConnectedToSteam:            return "Not connected to Steam";
			case k_EAuthSessionResponseNoLicenseOrExpired:                 return "No Steam license";
			case k_EAuthSessionResponseVACBanned:                          return "VAC banned";
			case k_EAuthSessionResponseLoggedInElseWhere:                  return "Steam account logged in elsewhere";
			case k_EAuthSessionResponseVACCheckTimedOut:                   return "VAC check timed out";
			case k_EAuthSessionResponseAuthTicketCanceled:                 return "Steam auth ticket canceled";
			case k_EAuthSessionResponseAuthTicketInvalidAlreadyUsed:       return "Steam auth ticket already used";
			case k_EAuthSessionResponseAuthTicketInvalid:                  return "Invalid Steam auth ticket";
			case k_EAuthSessionResponsePublisherIssuedBan:                 return "Game banned";
			default:                                                       return "Steam authentication invalidated";
			}
		}

		static void ConfigureHighTickNetworking(ISteamNetworkingUtils* pNetUtils)
		{
			if (!pNetUtils)
				return;

			// Raise Valve SDR default 256 KB/s cap so 60-120 Hz snapshots never choke over relay.
			pNetUtils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_SendRateMin, 256 * 1024);
			pNetUtils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_SendRateMax, 2 * 1024 * 1024);
			pNetUtils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_SendBufferSize, 2 * 1024 * 1024);
			pNetUtils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_RecvBufferSize, 2 * 1024 * 1024);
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

		static std::string PopCodeToRegionTag(const std::string& pop)
		{
			if (pop.empty()) return std::string();
			// North America
			if (pop == "iad" || pop == "ewr" || pop == "jfk" || pop == "atl" || pop == "mia" || pop == "bos" || pop == "yyz") return "NA-EAST";
			if (pop == "ord" || pop == "dfw" || pop == "iah" || pop == "den" || pop == "slc") return "NA-CENT";
			if (pop == "sea" || pop == "lax" || pop == "sjc" || pop == "phx" || pop == "yvr") return "NA-WEST";
			// Europe
			if (pop == "lhr" || pop == "ams" || pop == "par" || pop == "cdg" || pop == "mad" || pop == "dub") return "EU-WEST";
			if (pop == "fra" || pop == "vie" || pop == "waw" || pop == "lux" || pop == "prg" || pop == "zrh") return "EU-CENT";
			if (pop == "sto" || pop == "hel" || pop == "osl" || pop == "cph") return "EU-NORTH";
			// Asia / Oceania / South America / Middle East / Africa
			if (pop == "tyo" || pop == "seo" || pop == "icn" || pop == "hkg" || pop == "tpe" || pop == "sgp") return "AP-EAST";
			if (pop == "bom" || pop == "maa" || pop == "del" || pop == "dxb") return "AP-SOUTH";
			if (pop == "syd" || pop == "mel" || pop == "akl") return "OCE";
			if (pop == "gru" || pop == "scl" || pop == "lim" || pop == "eze" || pop == "bog") return "SA-EAST";
			if (pop == "jnb" || pop == "cpt") return "AF-SOUTH";
			std::string up = pop;
			for (char& c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
			return up;
		}

		static std::string RegionFromPingLocationString(const std::string& pingLoc)
		{
			// Valve ping location string format begins with closest POP, e.g. "iad=12+1,ord=28+2/..."
			if (pingLoc.empty()) return std::string();
			size_t eq = pingLoc.find('=');
			if (eq == std::string::npos || eq < 2 || eq > 4) return std::string();
			std::string pop = pingLoc.substr(0, eq);
			for (char& c : pop) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return PopCodeToRegionTag(pop);
		}

		static std::string BuildGameTags(const HostAdvertise_t& info)
		{
			// Format: skyhook,v:<ver>,p:<playlist>,c:<checksum>,t:<transport>,r:<region>,h:<tick>,k:<netKey>
			// Fits well within Steam's 128-byte k_cbMaxGameServerTags limit.
			std::string tags = "skyhook";
			if (!info.version.empty())
				tags += ",v:" + info.version;
			if (!info.playlist.empty())
				tags += ",p:" + info.playlist;
			tags += ",c:" + std::to_string(info.checksum);
			tags += ",t:" + (info.transport.empty() ? std::string("steam") : info.transport);
			if (!info.region.empty())
				tags += ",r:" + info.region;
			if (info.tickRate > 0)
				tags += ",h:" + std::to_string(info.tickRate);
			if (!info.netKey.empty())
				tags += ",k:" + info.netKey;

			if (tags.size() >= k_cbMaxGameServerTags)
				tags.resize(k_cbMaxGameServerTags - 1);
			return tags;
		}

		static bool ParseGameTags(const char* rawTags, ServerListing_t& out)
		{
			if (!rawTags || !rawTags[0])
				return false;

			std::string s(rawTags);
			bool isSkyhook = false;
			size_t pos = 0;

			while (pos <= s.size())
			{
				size_t comma = s.find(',', pos);
				std::string tok = (comma == std::string::npos) ? s.substr(pos) : s.substr(pos, comma - pos);

				if (tok == "skyhook")
				{
					isSkyhook = true;
				}
				else if (tok.size() > 2 && tok[1] == ':')
				{
					const char key = tok[0];
					const std::string val = tok.substr(2);
					switch (key)
					{
					case 'v': out.version = val; break;
					case 'p': out.playlist = val; break;
					case 'c': out.checksum = static_cast<uint32_t>(std::strtoul(val.c_str(), nullptr, 10)); break;
					case 't': out.transport = val; break;
					case 'r': out.region = val; break;
					case 'h': out.tickRate = std::atoi(val.c_str()); break;
					case 'k': out.netKey = val; break;
					default: break;
					}
				}

				if (comma == std::string::npos)
					break;
				pos = comma + 1;
			}

			return isSkyhook;
		}

		static bool ReadLobbyListing(CSteamID lobbyId, ServerListing_t& out)
		{
			ISteamMatchmaking* pMM = SteamMatchmaking();
			if (!pMM || !lobbyId.IsValid())
				return false;

			auto getKey = [&](const char* key) -> std::string
			{
				const char* v = pMM->GetLobbyData(lobbyId, key);
				return v ? std::string(v) : std::string();
			};

			if (getKey("skyhook") != "1")
				return false;

			out = {};
			out.serverId = "steam_lobby:" + std::to_string(lobbyId.ConvertToUint64());
			out.name = getKey("name");
			out.description = getKey("desc");
			out.map = getKey("map");
			out.playlist = getKey("playlist");
			out.version = getKey("ver");
			out.transport = getKey("transport");
			if (out.transport.empty())
				out.transport = "steam";
			out.steamId = getKey("hostSteamId");
			out.address = getKey("ip");
			out.port = std::atoi(getKey("port").c_str());
			out.netKey = getKey("netKey");
			out.checksum = static_cast<uint32_t>(std::strtoul(getKey("checksum").c_str(), nullptr, 10));
			out.numPlayers = std::atoi(getKey("players").c_str());
			out.maxPlayers = std::atoi(getKey("maxPlayers").c_str());
			out.pingLocation = getKey("pingLoc");
			out.region = getKey("region");
			if (out.region.empty() && !out.pingLocation.empty())
				out.region = RegionFromPingLocationString(out.pingLocation);
			out.tickRate = std::atoi(getKey("tickRate").c_str());
			out.ping = EstimatePingFromLocationString(out.pingLocation);
			out.hidden = (getKey("hidden") == "1");
			out.isDedicated = false;

			if (out.name.empty() || out.map.empty())
				return false;

			if (out.transport == "steam" && out.steamId.empty())
			{
				const CSteamID owner = pMM->GetLobbyOwner(lobbyId);
				if (owner.IsValid())
					out.steamId = std::to_string(owner.ConvertToUint64());
			}

			return true;
		}

		static void ApplyLobbyData(CSteamID lobbyId, const HostAdvertise_t& info)
		{
			ISteamMatchmaking* pMM = SteamMatchmaking();
			if (!pMM || !lobbyId.IsValid())
				return;

			auto setIfChanged = [&](const char* key, const std::string& val)
			{
				auto it = s_CachedLobbyData.find(key);
				if (it != s_CachedLobbyData.end() && it->second == val)
					return;
				pMM->SetLobbyData(lobbyId, key, val.c_str());
				s_CachedLobbyData[key] = val;
			};

			const uint64_t hostId = SteamUser() ? SteamUser()->GetSteamID().ConvertToUint64() : 0;

			setIfChanged("skyhook", "1");
			setIfChanged("ver", info.version);
			setIfChanged("name", info.name);
			setIfChanged("desc", info.description);
			setIfChanged("map", info.map);
			setIfChanged("playlist", info.playlist);
			setIfChanged("checksum", std::to_string(info.checksum));
			setIfChanged("players", std::to_string(info.numPlayers));
			setIfChanged("maxPlayers", std::to_string(info.maxPlayers));
			setIfChanged("transport", info.transport.empty() ? std::string("steam") : info.transport);
			setIfChanged("hostSteamId", hostId ? std::to_string(hostId) : std::string());
			setIfChanged("netKey", info.netKey);
			setIfChanged("ip", info.ip);
			setIfChanged("port", std::to_string(info.port));
			setIfChanged("hidden", info.visibility == 1 ? "1" : "0");
			const std::string pingLoc = info.pingLocation.empty() ? GetLocalPingLocationString() : info.pingLocation;
			const std::string region = info.region.empty() ? (!pingLoc.empty() ? RegionFromPingLocationString(pingLoc) : GetLocalRegionTag()) : info.region;
			if (!pingLoc.empty())
				setIfChanged("pingLoc", pingLoc);
			if (!region.empty())
				setIfChanged("region", region);
			if (info.tickRate > 0)
				setIfChanged("tickRate", std::to_string(info.tickRate));

			if (info.visibility != s_LastLobbyVisibility)
			{
				const ELobbyType type = (info.visibility == 2) ? k_ELobbyTypePublic : k_ELobbyTypeFriendsOnly;
				pMM->SetLobbyType(lobbyId, type);
				pMM->SetLobbyJoinable(lobbyId, true);
				s_LastLobbyVisibility = info.visibility;
			}
		}

		// Server Browser Query State (coordinated between background caller thread and main thread pump)
		struct ServerListQueryState_t
		{
			std::mutex mutex;
			std::condition_variable cv;

			bool startRequested = false;
			bool cancelRequested = false;
			bool inProgress = false;
			uint32_t appId = 1172470;
			std::string sdkVersion;

			bool lobbiesDone = true;
			bool internetDone = true;
			bool lanDone = true;

			HServerListRequest hInternetReq = nullptr;
			HServerListRequest hLanReq = nullptr;

			std::vector<ServerListing_t> results;
			std::unordered_set<std::string> seenKeys;
			std::string error;

			bool AllDoneLocked() const
			{
				return lobbiesDone && internetDone && lanDone;
			}
		};

		ServerListQueryState_t s_BrowserQuery;

		static std::string FormatIPv4HostOrder(uint32 unIP)
		{
			char buf[32];
			std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
				(unIP >> 24) & 0xFFu,
				(unIP >> 16) & 0xFFu,
				(unIP >> 8) & 0xFFu,
				unIP & 0xFFu);
			return std::string(buf);
		}

		class CSteamServerListResponse final : public ISteamMatchmakingServerListResponse
		{
		public:
			void ServerResponded(HServerListRequest hRequest, int iServer) override
			{
				ISteamMatchmakingServers* pServers = SteamMatchmakingServers();
				if (!pServers)
					return;

				gameserveritem_t* pItem = pServers->GetServerDetails(hRequest, iServer);
				if (!pItem)
					return;

				ServerListing_t listing;
				if (!ParseGameTags(pItem->m_szGameTags, listing))
					return;

				std::lock_guard<std::mutex> lock(s_BrowserQuery.mutex);
				if (!s_BrowserQuery.inProgress)
					return;

				if (!s_BrowserQuery.sdkVersion.empty() && !listing.version.empty() &&
					listing.version != s_BrowserQuery.sdkVersion)
				{
					return;
				}

				const uint64_t gsSteamId = pItem->m_steamID.IsValid() ? pItem->m_steamID.ConvertToUint64() : 0;
				const std::string ipStr = FormatIPv4HostOrder(pItem->m_NetAdr.GetIP());
				const int connPort = static_cast<int>(pItem->m_NetAdr.GetConnectionPort());

				if (listing.transport.empty())
					listing.transport = (gsSteamId != 0) ? "steam" : "udp";

				if (gsSteamId != 0)
					listing.steamId = std::to_string(gsSteamId);

				listing.address = ipStr;
				listing.port = connPort;
				listing.name = pItem->GetName();
				listing.description = pItem->m_szGameDescription;
				listing.map = pItem->m_szMap;
				listing.numPlayers = pItem->m_nPlayers;
				listing.maxPlayers = pItem->m_nMaxPlayers;
				listing.ping = pItem->m_nPing;
				listing.isDedicated = true;

				const std::string dedupKey = (gsSteamId != 0)
					? ("gs:" + listing.steamId)
					: ("udp:" + ipStr + ":" + std::to_string(connPort));

				if (!s_BrowserQuery.seenKeys.insert(dedupKey).second)
					return;

				listing.serverId = (gsSteamId != 0)
					? ("steam_gs:" + listing.steamId)
					: ("steam_udp:" + ipStr + ":" + std::to_string(connPort));

				s_BrowserQuery.results.push_back(std::move(listing));
			}

			void ServerFailedToRespond(HServerListRequest /*hRequest*/, int /*iServer*/) override {}

			void RefreshComplete(HServerListRequest hRequest, EMatchMakingServerResponse /*response*/) override
			{
				std::lock_guard<std::mutex> lock(s_BrowserQuery.mutex);
				if (hRequest == s_BrowserQuery.hInternetReq)
				{
					s_BrowserQuery.internetDone = true;
				}
				else if (hRequest == s_BrowserQuery.hLanReq)
				{
					s_BrowserQuery.lanDone = true;
				}

				if (s_BrowserQuery.AllDoneLocked())
				{
					s_BrowserQuery.cv.notify_all();
				}
			}
		};

		CSteamServerListResponse s_ServerListResponse;

		class CSteamCallbackHandler
		{
		public:
			STEAM_CALLBACK(CSteamCallbackHandler, OnPersonaStateChange, PersonaStateChange_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnGameOverlayActivated, GameOverlayActivated_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnGetTicketForWebApiResponse, GetTicketForWebApiResponse_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnMessagesSessionRequest, SteamNetworkingMessagesSessionRequest_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnMessagesSessionFailed, SteamNetworkingMessagesSessionFailed_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnValidateAuthTicketResponse, ValidateAuthTicketResponse_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnGameLobbyJoinRequested, GameLobbyJoinRequested_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnLobbyDataUpdate, LobbyDataUpdate_t);

			CCallResult<CSteamCallbackHandler, LobbyCreated_t> m_CallResultLobbyCreated;
			CCallResult<CSteamCallbackHandler, LobbyMatchList_t> m_CallResultLobbyMatchList;

			void OnLobbyCreated(LobbyCreated_t* pParam, bool bIOFailure);
			void OnLobbyMatchList(LobbyMatchList_t* pParam, bool bIOFailure);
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

		void CSteamCallbackHandler::OnValidateAuthTicketResponse(ValidateAuthTicketResponse_t* pParam)
		{
			if (!pParam)
				return;

			if (pParam->m_eAuthSessionResponse != k_EAuthSessionResponseOK)
			{
				const uint64_t sid = pParam->m_SteamID.ConvertToUint64();
				const char* reason = AuthResponseToString(pParam->m_eAuthSessionResponse);
				if (s_Callbacks.onAuthInvalidated)
				{
					s_Callbacks.onAuthInvalidated(sid, reason);
				}
			}
		}

		void CSteamCallbackHandler::OnGameLobbyJoinRequested(GameLobbyJoinRequested_t* pParam)
		{
			if (!pParam || !SteamMatchmaking())
				return;

			const uint64_t lobbyId = pParam->m_steamIDLobby.ConvertToUint64();
			s_PendingJoinLobbyId = lobbyId;
			SteamMatchmaking()->RequestLobbyData(pParam->m_steamIDLobby);
			LogClientTransport("Steam friend lobby join requested: " + std::to_string(lobbyId));
		}

		void CSteamCallbackHandler::OnLobbyDataUpdate(LobbyDataUpdate_t* pParam)
		{
			if (!pParam || !pParam->m_bSuccess || s_PendingJoinLobbyId == 0)
				return;

			if (pParam->m_ulSteamIDLobby != s_PendingJoinLobbyId)
				return;

			s_PendingJoinLobbyId = 0;

			ServerListing_t listing;
			if (ReadLobbyListing(CSteamID(pParam->m_ulSteamIDLobby), listing) && s_Callbacks.onLobbyJoinRequested)
			{
				s_Callbacks.onLobbyJoinRequested(listing);
			}
		}

		void CSteamCallbackHandler::OnLobbyCreated(LobbyCreated_t* pParam, bool bIOFailure)
		{
			s_bCreatingLobby = false;

			if (bIOFailure || !pParam || pParam->m_eResult != k_EResultOK)
			{
				LogClientTransport("Failed to create Steam Lobby (EResult=" +
					std::to_string(pParam ? static_cast<int>(pParam->m_eResult) : -1) + ")");
				return;
			}

			const CSteamID lobbyId(pParam->m_ulSteamIDLobby);
			if (!s_bHasDesiredLobby || s_DesiredLobbyInfo.visibility == 0)
			{
				if (SteamMatchmaking())
					SteamMatchmaking()->LeaveLobby(lobbyId);
				return;
			}

			s_uHostedLobbyId.store(pParam->m_ulSteamIDLobby, std::memory_order_release);
			s_CachedLobbyData.clear();
			s_LastLobbyVisibility = -1;
			ApplyLobbyData(lobbyId, s_DesiredLobbyInfo);

			LogClientTransport("Created Steam Lobby " + std::to_string(pParam->m_ulSteamIDLobby) +
				" for listen server '" + s_DesiredLobbyInfo.name + "'");
		}

		void CSteamCallbackHandler::OnLobbyMatchList(LobbyMatchList_t* pParam, bool bIOFailure)
		{
			std::lock_guard<std::mutex> lock(s_BrowserQuery.mutex);
			if (!bIOFailure && pParam && SteamMatchmaking())
			{
				const uint32 count = pParam->m_nLobbiesMatching;
				for (uint32 i = 0; i < count; ++i)
				{
					const CSteamID lobbyId = SteamMatchmaking()->GetLobbyByIndex(static_cast<int>(i));
					ServerListing_t listing;
					if (ReadLobbyListing(lobbyId, listing))
					{
						if (s_BrowserQuery.seenKeys.insert("lobby:" + std::to_string(lobbyId.ConvertToUint64())).second)
						{
							s_BrowserQuery.results.push_back(std::move(listing));
						}
					}
				}
			}

			s_BrowserQuery.lobbiesDone = true;
			if (s_BrowserQuery.AllDoneLocked())
			{
				s_BrowserQuery.cv.notify_all();
			}
		}

		class CSteamGameServerCallbackHandler
		{
		public:
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnSteamServersConnected, SteamServersConnected_t);
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnSteamServerConnectFailure, SteamServerConnectFailure_t);
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnSteamServersDisconnected, SteamServersDisconnected_t);
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnMessagesSessionRequest, SteamNetworkingMessagesSessionRequest_t);
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnMessagesSessionFailed, SteamNetworkingMessagesSessionFailed_t);
			STEAM_GAMESERVER_CALLBACK(CSteamGameServerCallbackHandler, OnValidateAuthTicketResponse, ValidateAuthTicketResponse_t);
		};

		void CSteamGameServerCallbackHandler::OnSteamServersConnected(SteamServersConnected_t* /*pParam*/)
		{
			const uint64_t sid = SteamGameServer() ? SteamGameServer()->GetSteamID().ConvertToUint64() : 0;
			s_uGameServerSteamId.store(sid, std::memory_order_release);
			s_bGameServerLoggedOn.store(sid != 0, std::memory_order_release);

			char buf[192];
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

		void CSteamGameServerCallbackHandler::OnValidateAuthTicketResponse(ValidateAuthTicketResponse_t* pParam)
		{
			if (!pParam)
				return;

			const uint64_t sid = pParam->m_SteamID.ConvertToUint64();
			if (pParam->m_eAuthSessionResponse == k_EAuthSessionResponseOK)
			{
				LogServerTransport("Steam validated client ticket for " + std::to_string(sid));
			}
			else
			{
				const char* reason = AuthResponseToString(pParam->m_eAuthSessionResponse);
				LogServerTransport("Steam invalidated client ticket for " + std::to_string(sid) + ": " + reason);
				if (s_GameServerAuthInvalidCb)
				{
					s_GameServerAuthInvalidCb(sid, reason);
				}
			}
		}

		std::unique_ptr<CSteamCallbackHandler> s_pCallbackHandler;
		std::unique_ptr<CSteamGameServerCallbackHandler> s_pGameServerCallbackHandler;

		static void PumpBrowserQueryMainThread()
		{
			std::lock_guard<std::mutex> lock(s_BrowserQuery.mutex);

			if (s_BrowserQuery.cancelRequested)
			{
				s_BrowserQuery.cancelRequested = false;
				if (ISteamMatchmakingServers* pServers = SteamMatchmakingServers())
				{
					if (s_BrowserQuery.hInternetReq)
					{
						pServers->ReleaseRequest(s_BrowserQuery.hInternetReq);
						s_BrowserQuery.hInternetReq = nullptr;
					}
					if (s_BrowserQuery.hLanReq)
					{
						pServers->ReleaseRequest(s_BrowserQuery.hLanReq);
						s_BrowserQuery.hLanReq = nullptr;
					}
				}
				if (s_pCallbackHandler)
				{
					s_pCallbackHandler->m_CallResultLobbyMatchList.Cancel();
				}
				s_BrowserQuery.inProgress = false;
				s_BrowserQuery.lobbiesDone = true;
				s_BrowserQuery.internetDone = true;
				s_BrowserQuery.lanDone = true;
				s_BrowserQuery.cv.notify_all();
			}

			if (!s_BrowserQuery.startRequested)
				return;

			s_BrowserQuery.startRequested = false;
			s_BrowserQuery.results.clear();
			s_BrowserQuery.seenKeys.clear();
			s_BrowserQuery.error.clear();
			s_BrowserQuery.inProgress = true;
			s_BrowserQuery.lobbiesDone = true;
			s_BrowserQuery.internetDone = true;
			s_BrowserQuery.lanDone = true;

			// 0. Include Friends-Only Steam Lobbies (RequestLobbyList only returns Public lobbies)
			if (ISteamFriends* pFriends = SteamFriends(); pFriends && SteamMatchmaking())
			{
				const uint32 myAppId = GetAppID();
				const int friendCount = pFriends->GetFriendCount(k_EFriendFlagImmediate);
				for (int i = 0; i < friendCount; ++i)
				{
					const CSteamID friendId = pFriends->GetFriendByIndex(i, k_EFriendFlagImmediate);
					if (!friendId.IsValid())
						continue;

					FriendGameInfo_t gameInfo{};
					if (!pFriends->GetFriendGamePlayed(friendId, &gameInfo))
						continue;

					if (myAppId != 0 && gameInfo.m_gameID.AppID() != myAppId)
						continue;

					pFriends->RequestFriendRichPresence(friendId);

					if (gameInfo.m_steamIDLobby.IsValid())
					{
						ServerListing_t listing;
						if (ReadLobbyListing(gameInfo.m_steamIDLobby, listing))
						{
							if (s_BrowserQuery.sdkVersion.empty() || listing.version.empty() ||
								listing.version == s_BrowserQuery.sdkVersion)
							{
								const std::string key = "lobby:" + std::to_string(gameInfo.m_steamIDLobby.ConvertToUint64());
								if (s_BrowserQuery.seenKeys.insert(key).second)
								{
									s_BrowserQuery.results.push_back(std::move(listing));
								}
							}
						}
						else
						{
							SteamMatchmaking()->RequestLobbyData(gameInfo.m_steamIDLobby);
						}
					}
				}
			}

			// 1. Query Steam Lobbies (Listen Servers)
			if (ISteamMatchmaking* pMM = SteamMatchmaking(); pMM && s_pCallbackHandler)
			{
				pMM->AddRequestLobbyListStringFilter("skyhook", "1", k_ELobbyComparisonEqual);
				if (!s_BrowserQuery.sdkVersion.empty())
				{
					pMM->AddRequestLobbyListStringFilter("ver", s_BrowserQuery.sdkVersion.c_str(), k_ELobbyComparisonEqual);
				}
				pMM->AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide);
				pMM->AddRequestLobbyListResultCountFilter(100);

				const SteamAPICall_t hCall = pMM->RequestLobbyList();
				if (hCall != k_uAPICallInvalid)
				{
					s_BrowserQuery.lobbiesDone = false;
					s_pCallbackHandler->m_CallResultLobbyMatchList.Set(hCall, s_pCallbackHandler.get(), &CSteamCallbackHandler::OnLobbyMatchList);
				}
			}

			// 2. Query Steam Dedicated Servers (Internet + LAN)
			if (ISteamMatchmakingServers* pServers = SteamMatchmakingServers())
			{
				if (s_BrowserQuery.hInternetReq)
				{
					pServers->ReleaseRequest(s_BrowserQuery.hInternetReq);
					s_BrowserQuery.hInternetReq = nullptr;
				}
				if (s_BrowserQuery.hLanReq)
				{
					pServers->ReleaseRequest(s_BrowserQuery.hLanReq);
					s_BrowserQuery.hLanReq = nullptr;
				}

				MatchMakingKeyValuePair_t filterTags("gametagsand", "skyhook");
				MatchMakingKeyValuePair_t* pFilters[1] = { &filterTags };

				s_BrowserQuery.hInternetReq = pServers->RequestInternetServerList(
					s_BrowserQuery.appId,
					pFilters,
					1,
					&s_ServerListResponse);
				if (s_BrowserQuery.hInternetReq)
				{
					s_BrowserQuery.internetDone = false;
				}

				s_BrowserQuery.hLanReq = pServers->RequestLANServerList(
					s_BrowserQuery.appId,
					&s_ServerListResponse);
				if (s_BrowserQuery.hLanReq)
				{
					s_BrowserQuery.lanDone = false;
				}
			}

			if (s_BrowserQuery.AllDoneLocked())
			{
				s_BrowserQuery.inProgress = false;
				s_BrowserQuery.cv.notify_all();
			}
		}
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
			ConfigureHighTickNetworking(pNetUtils);
			pNetUtils->InitRelayNetworkAccess();
		}

		// Advertise Skyhook presence immediately and warm friends' Rich Presence cache.
		RichPresenceState_t initialRp;
		initialRp.inServer = false;
		UpdateClientRichPresence(initialRp);
		RequestFriendsRichPresence();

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

		LeaveHostedLobby();
		ClearRichPresence();

		{
			std::lock_guard<std::mutex> lock(s_BrowserQuery.mutex);
			if (ISteamMatchmakingServers* pServers = SteamMatchmakingServers())
			{
				if (s_BrowserQuery.hInternetReq)
				{
					pServers->ReleaseRequest(s_BrowserQuery.hInternetReq);
					s_BrowserQuery.hInternetReq = nullptr;
				}
				if (s_BrowserQuery.hLanReq)
				{
					pServers->ReleaseRequest(s_BrowserQuery.hLanReq);
					s_BrowserQuery.hLanReq = nullptr;
				}
			}
			s_BrowserQuery.inProgress = false;
			s_BrowserQuery.lobbiesDone = true;
			s_BrowserQuery.internetDone = true;
			s_BrowserQuery.lanDone = true;
		}
		s_BrowserQuery.cv.notify_all();

		{
			std::lock_guard<std::mutex> lock(s_TicketMutex);
			if (s_hActiveTicket != k_HAuthTicketInvalid && SteamUser())
			{
				SteamUser()->CancelAuthTicket(s_hActiveTicket);
				s_hActiveTicket = k_HAuthTicketInvalid;
			}
			if (s_hSessionTicket != k_HAuthTicketInvalid && SteamUser())
			{
				SteamUser()->CancelAuthTicket(s_hSessionTicket);
				s_hSessionTicket = k_HAuthTicketInvalid;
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

		PumpBrowserQueryMainThread();
		SteamAPI_RunCallbacks();
#endif
	}

	bool InitGameServer(
		uint16_t gamePort,
		uint16_t queryPort,
		uint32_t appId,
		const std::function<void(const std::string&)>& onLog,
		const std::function<void(uint64_t, const std::string&)>& onAuthInvalidated,
		std::string& outError)
	{
		outError.clear();
#ifndef USE_STEAMWORKS
		(void)gamePort; (void)queryPort; (void)appId; (void)onLog; (void)onAuthInvalidated;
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

		if (appId != 0 && GetEnvironmentVariableA("SteamAppId", nullptr, 0) == 0)
		{
			char appBuf[32];
			std::snprintf(appBuf, sizeof(appBuf), "%u", appId);
			SetEnvironmentVariableA("SteamAppId", appBuf);
			SetEnvironmentVariableA("SteamGameId", appBuf);
		}

		const uint16_t resolvedQueryPort = (queryPort != 0) ? queryPort : STEAMGAMESERVER_QUERY_PORT_SHARED;

		SteamErrMsg errMsg{};
		const ESteamAPIInitResult res = SteamGameServer_InitEx(
			0,
			gamePort,
			resolvedQueryPort,
			eServerModeAuthentication,
			"1.0.0.0",
			&errMsg);

		if (res != k_ESteamAPIInitResult_OK)
		{
			outError = errMsg[0] ? std::string(errMsg) : ("SteamGameServer_InitEx failed (code " + std::to_string(static_cast<int>(res)) + ")");
			return false;
		}

		s_GameServerLogCb = onLog;
		s_GameServerAuthInvalidCb = onAuthInvalidated;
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
			ConfigureHighTickNetworking(pNetUtils);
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

		if (ISteamGameServer* pGS = SteamGameServer())
		{
			pGS->SetAdvertiseServerActive(false);
			pGS->LogOff();
		}

		s_bGsAdvertising = false;
		s_bGameServerLoggedOn.store(false, std::memory_order_release);
		s_uGameServerSteamId.store(0, std::memory_order_release);
		s_pGameServerCallbackHandler.reset();
		s_GameServerLogCb = {};
		s_GameServerAuthInvalidCb = {};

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

	void UpdateHostedLobby(const HostAdvertise_t& info)
	{
#ifndef USE_STEAMWORKS
		(void)info;
#else
		if (!IsInitialized() || !SteamMatchmaking() || !s_pCallbackHandler)
			return;

		if (info.visibility <= 0 || info.map.empty())
		{
			LeaveHostedLobby();
			return;
		}

		s_DesiredLobbyInfo = info;
		s_bHasDesiredLobby = true;

		const uint64_t existingId = s_uHostedLobbyId.load(std::memory_order_acquire);
		if (existingId != 0)
		{
			ApplyLobbyData(CSteamID(existingId), info);
			return;
		}

		if (s_bCreatingLobby)
			return;

		const ELobbyType type = (info.visibility == 2) ? k_ELobbyTypePublic : k_ELobbyTypeFriendsOnly;
		const int maxMembers = std::clamp(info.maxPlayers > 0 ? info.maxPlayers : 60, 2, 250);
		const SteamAPICall_t hCall = SteamMatchmaking()->CreateLobby(type, maxMembers);
		if (hCall != k_uAPICallInvalid)
		{
			s_bCreatingLobby = true;
			s_pCallbackHandler->m_CallResultLobbyCreated.Set(hCall, s_pCallbackHandler.get(), &CSteamCallbackHandler::OnLobbyCreated);
		}
#endif
	}

	void LeaveHostedLobby()
	{
#ifdef USE_STEAMWORKS
		s_bHasDesiredLobby = false;
		s_CachedLobbyData.clear();
		s_LastLobbyVisibility = 0;

		const uint64_t lobbyId = s_uHostedLobbyId.exchange(0, std::memory_order_acq_rel);
		if (lobbyId != 0 && SteamMatchmaking())
		{
			SteamMatchmaking()->LeaveLobby(CSteamID(lobbyId));
			LogClientTransport("Left hosted Steam Lobby " + std::to_string(lobbyId));
		}
#endif
	}

	uint64_t GetHostedLobbyID()
	{
		return s_uHostedLobbyId.load(std::memory_order_acquire);
	}

	bool OpenLobbyInviteDialog()
	{
#ifdef USE_STEAMWORKS
		const uint64_t lobbyId = s_uHostedLobbyId.load(std::memory_order_acquire);
		if (lobbyId == 0 || !IsInitialized() || !SteamFriends())
			return false;

		SteamFriends()->ActivateGameOverlayInviteDialog(CSteamID(lobbyId));
		return true;
#else
		return false;
#endif
	}

	void UpdateGameServerListing(const HostAdvertise_t& info)
	{
#ifndef USE_STEAMWORKS
		(void)info;
#else
		if (!IsGameServerInitialized() || !SteamGameServer())
			return;

		ISteamGameServer* pGS = SteamGameServer();
		const bool wantAdvertise = (info.visibility == 2 && !info.map.empty());

		if (!wantAdvertise)
		{
			if (s_bGsAdvertising)
			{
				pGS->SetAdvertiseServerActive(false);
				s_bGsAdvertising = false;
			}
			return;
		}

		const std::string name = info.name.empty() ? std::string("Skyhook Server") : info.name;
		const std::string desc = info.description.empty() ? std::string("Skyhook") : info.description;
		const std::string tags = BuildGameTags(info);

		if (name != s_LastGsName)
		{
			pGS->SetServerName(name.c_str());
			s_LastGsName = name;
		}
		if (desc != s_LastGsDesc)
		{
			pGS->SetGameDescription(desc.c_str());
			s_LastGsDesc = desc;
		}
		if (info.map != s_LastGsMap)
		{
			pGS->SetMapName(info.map.c_str());
			s_LastGsMap = info.map;
		}
		if (info.maxPlayers != s_LastGsMaxPlayers && info.maxPlayers > 0)
		{
			pGS->SetMaxPlayerCount(info.maxPlayers);
			s_LastGsMaxPlayers = info.maxPlayers;
		}
		if (tags != s_LastGsTags)
		{
			pGS->SetGameTags(tags.c_str());
			pGS->SetKeyValue("skyhook_ver", info.version.c_str());
			pGS->SetKeyValue("skyhook_playlist", info.playlist.c_str());
			pGS->SetKeyValue("skyhook_transport", info.transport.c_str());
			if (!info.region.empty())
				pGS->SetKeyValue("skyhook_region", info.region.c_str());
			if (info.tickRate > 0)
				pGS->SetKeyValue("skyhook_tickrate", std::to_string(info.tickRate).c_str());
			if (!info.pingLocation.empty())
				pGS->SetKeyValue("skyhook_pingloc", info.pingLocation.c_str());
			s_LastGsTags = tags;
		}

		if (!s_bGsAdvertising)
		{
			pGS->SetAdvertiseServerActive(true);
			s_bGsAdvertising = true;
			LogServerTransport("Advertising dedicated server on Steam Server Browser (tags: " + tags + ")");
		}
#endif
	}

	bool QuerySteamServerList(
		uint32_t appId,
		const char* sdkVersion,
		std::vector<ServerListing_t>& outServers,
		std::string& outError,
		uint32_t timeoutMs)
	{
		outServers.clear();
		outError.clear();

#ifndef USE_STEAMWORKS
		(void)appId; (void)sdkVersion; (void)timeoutMs;
		outError = "Steamworks not compiled in";
		return false;
#else
		if (!IsInitialized() || s_bShuttingDown.load(std::memory_order_acquire))
		{
			outError = "Steam is not initialized";
			return false;
		}

		std::unique_lock<std::mutex> lock(s_BrowserQuery.mutex);
		s_BrowserQuery.appId = (appId != 0) ? appId : GetAppID();
		s_BrowserQuery.sdkVersion = (sdkVersion && sdkVersion[0]) ? std::string(sdkVersion) : std::string();
		s_BrowserQuery.cancelRequested = true;
		s_BrowserQuery.startRequested = true;
		s_BrowserQuery.inProgress = true;
		s_BrowserQuery.lobbiesDone = false;
		s_BrowserQuery.internetDone = false;
		s_BrowserQuery.lanDone = false;

		s_BrowserQuery.cv.wait_for(
			lock,
			std::chrono::milliseconds(timeoutMs),
			[]()
			{
				return s_bShuttingDown.load(std::memory_order_acquire) ||
					(!s_BrowserQuery.startRequested && s_BrowserQuery.AllDoneLocked());
			});

		outServers = s_BrowserQuery.results;

		// Ensure any timed-out server list handles get released on the next main-thread pump.
		if (!s_BrowserQuery.AllDoneLocked())
		{
			s_BrowserQuery.cancelRequested = true;
		}
		s_BrowserQuery.inProgress = false;

		return true;
#endif
	}

	bool GetAuthSessionTicketBytes(uint64_t targetSteamId, std::vector<uint8_t>& outTicket)
	{
		outTicket.clear();
#ifndef USE_STEAMWORKS
		(void)targetSteamId;
		return false;
#else
		if (!IsInitialized() || !SteamUser())
			return false;

		std::lock_guard<std::mutex> lock(s_TicketMutex);

		if (s_hSessionTicket != k_HAuthTicketInvalid)
		{
			SteamUser()->CancelAuthTicket(s_hSessionTicket);
			s_hSessionTicket = k_HAuthTicketInvalid;
		}

		uint8_t buf[1024]{};
		uint32 cbTicket = 0;

		SteamNetworkingIdentity identity;
		const SteamNetworkingIdentity* pIdentity = nullptr;
		if (targetSteamId != 0)
		{
			identity.Clear();
			identity.SetSteamID64(targetSteamId);
			pIdentity = &identity;
		}

		const HAuthTicket hTicket = SteamUser()->GetAuthSessionTicket(buf, sizeof(buf), &cbTicket, pIdentity);
		if (hTicket == k_HAuthTicketInvalid || cbTicket == 0 || cbTicket > sizeof(buf))
			return false;

		s_hSessionTicket = hTicket;
		outTicket.assign(buf, buf + cbTicket);
		return true;
#endif
	}

	bool BeginAuthSession(const uint8_t* ticket, int ticketLen, uint64_t clientSteamId, bool useGameServer, std::string& outError)
	{
		outError.clear();
#ifndef USE_STEAMWORKS
		(void)ticket; (void)ticketLen; (void)clientSteamId; (void)useGameServer;
		outError = "Steamworks not compiled in";
		return false;
#else
		if (!ticket || ticketLen <= 0 || clientSteamId == 0)
		{
			outError = "Empty Steam auth ticket or SteamID";
			return false;
		}

		const CSteamID steamId(clientSteamId);
		EBeginAuthSessionResult res = k_EBeginAuthSessionResultInvalidTicket;

		if (useGameServer)
		{
			if (!IsGameServerInitialized() || !SteamGameServer())
			{
				outError = "Steam GameServer not initialized";
				return false;
			}
			SteamGameServer()->EndAuthSession(steamId);
			res = SteamGameServer()->BeginAuthSession(ticket, ticketLen, steamId);
		}
		else
		{
			if (!IsInitialized() || !SteamUser())
			{
				outError = "Steam client not initialized";
				return false;
			}
			SteamUser()->EndAuthSession(steamId);
			res = SteamUser()->BeginAuthSession(ticket, ticketLen, steamId);
		}

		if (res != k_EBeginAuthSessionResultOK)
		{
			outError = BeginAuthResultToString(res);
			return false;
		}

		return true;
#endif
	}

	void EndAuthSession(uint64_t clientSteamId, bool useGameServer)
	{
#ifndef USE_STEAMWORKS
		(void)clientSteamId; (void)useGameServer;
#else
		if (clientSteamId == 0)
			return;

		const CSteamID steamId(clientSteamId);
		if (useGameServer)
		{
			if (IsGameServerInitialized() && SteamGameServer())
				SteamGameServer()->EndAuthSession(steamId);
		}
		else
		{
			if (IsInitialized() && SteamUser())
				SteamUser()->EndAuthSession(steamId);
		}
#endif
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

	void SetClientAuthInvalidatedCallback(const std::function<void(uint64_t, const std::string&)>& cb)
	{
		s_Callbacks.onAuthInvalidated = cb;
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

	std::string GetLocalPingLocationString()
	{
#ifndef USE_STEAMWORKS
		return std::string();
#else
		if (!s_bInitialized.load(std::memory_order_acquire) && !s_bGameServerInit.load(std::memory_order_acquire))
			return std::string();

		ISteamNetworkingUtils* pNetUtils = SteamNetworkingUtils();
		if (!pNetUtils)
			return std::string();

		SteamNetworkPingLocation_t loc{};
		if (pNetUtils->GetLocalPingLocation(loc) < 0.0f)
			return std::string();

		char buf[k_cchMaxSteamNetworkingPingLocationString]{};
		pNetUtils->ConvertPingLocationToString(loc, buf, sizeof(buf));
		return std::string(buf);
#endif
	}

	std::string GetLocalRegionTag()
	{
		const std::string locStr = GetLocalPingLocationString();
		return RegionFromPingLocationString(locStr);
	}

	int EstimatePingFromLocationString(const std::string& remotePingLocation)
	{
#ifndef USE_STEAMWORKS
		(void)remotePingLocation;
		return -1;
#else
		if (remotePingLocation.empty())
			return -1;
		if (!s_bInitialized.load(std::memory_order_acquire) && !s_bGameServerInit.load(std::memory_order_acquire))
			return -1;

		ISteamNetworkingUtils* pNetUtils = SteamNetworkingUtils();
		if (!pNetUtils)
			return -1;

		SteamNetworkPingLocation_t remoteLoc{};
		if (!pNetUtils->ParsePingLocationString(remotePingLocation.c_str(), remoteLoc))
			return -1;

		const int pingMs = pNetUtils->EstimatePingTimeFromLocalHost(remoteLoc);
		return (pingMs >= 0) ? pingMs : -1;
#endif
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

	uint32_t GetAppID()
	{
#ifdef USE_STEAMWORKS
		if (IsInitialized() && SteamUtils())
			return SteamUtils()->GetAppID();
		if (IsGameServerInitialized() && SteamGameServerUtils())
			return SteamGameServerUtils()->GetAppID();
#endif
		return 1172470;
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
		if (s_hSessionTicket != k_HAuthTicketInvalid)
		{
			SteamUser()->CancelAuthTicket(s_hSessionTicket);
			s_hSessionTicket = k_HAuthTicketInvalid;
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

	namespace
	{
		std::unordered_map<std::string, std::string> s_CachedRichPresence;
		std::mutex s_RichPresenceMutex;
	}

	void ClearRichPresence()
	{
#ifdef USE_STEAMWORKS
		{
			std::lock_guard<std::mutex> lock(s_RichPresenceMutex);
			s_CachedRichPresence.clear();
		}
		if (!IsInitialized() || !SteamFriends())
			return;

		SteamFriends()->ClearRichPresence();
#endif
	}

	void UpdateClientRichPresence(const RichPresenceState_t& state)
	{
#ifndef USE_STEAMWORKS
		(void)state;
#else
		if (!IsInitialized() || !SteamFriends())
			return;

		std::lock_guard<std::mutex> lock(s_RichPresenceMutex);

		auto setRpIfChanged = [](const char* key, const std::string& val)
		{
			auto it = s_CachedRichPresence.find(key);
			if (it != s_CachedRichPresence.end() && it->second == val)
				return;
			SteamFriends()->SetRichPresence(key, val.empty() ? nullptr : val.c_str());
			s_CachedRichPresence[key] = val;
		};

		setRpIfChanged("skyhook", "1");

		if (state.inServer)
		{
			std::string status = "Playing Skyhook";
			if (!state.playlist.empty() && !state.map.empty())
				status = "Playing " + state.playlist + " on " + state.map;
			else if (!state.map.empty())
				status = "Playing on " + state.map;
			else if (!state.serverName.empty())
				status = "In " + state.serverName;

			setRpIfChanged("status", status);
			setRpIfChanged("sh_in_server", "1");
			setRpIfChanged("sh_server_id", state.serverId);
			setRpIfChanged("sh_server_name", state.serverName);
			setRpIfChanged("sh_map", state.map);
			setRpIfChanged("sh_playlist", state.playlist);
			setRpIfChanged("sh_host_steamid", state.hostSteamId);
			setRpIfChanged("sh_address", state.address);
			setRpIfChanged("sh_port", state.port > 0 ? std::to_string(state.port) : std::string());
			setRpIfChanged("sh_netkey", state.netKey);
			setRpIfChanged("sh_transport", state.transport);
			setRpIfChanged("sh_lobby_id", state.lobbyId != 0 ? std::to_string(state.lobbyId) : std::string());
		}
		else
		{
			setRpIfChanged("status", "In Lobby");
			setRpIfChanged("sh_in_server", "0");
			setRpIfChanged("sh_server_id", "");
			setRpIfChanged("sh_server_name", "");
			setRpIfChanged("sh_map", "");
			setRpIfChanged("sh_playlist", "");
			setRpIfChanged("sh_host_steamid", "");
			setRpIfChanged("sh_address", "");
			setRpIfChanged("sh_port", "");
			setRpIfChanged("sh_netkey", "");
			setRpIfChanged("sh_transport", "");
			setRpIfChanged("sh_lobby_id", "");
		}
#endif
	}

	void RequestFriendsRichPresence()
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamFriends())
			return;

		ISteamFriends* pFriends = SteamFriends();
		ISteamMatchmaking* pMM = SteamMatchmaking();
		const uint32 myAppId = GetAppID();
		const int count = pFriends->GetFriendCount(k_EFriendFlagImmediate);

		for (int i = 0; i < count; ++i)
		{
			const CSteamID friendId = pFriends->GetFriendByIndex(i, k_EFriendFlagImmediate);
			if (!friendId.IsValid())
				continue;

			FriendGameInfo_t gameInfo{};
			if (!pFriends->GetFriendGamePlayed(friendId, &gameInfo))
				continue;

			if (myAppId != 0 && gameInfo.m_gameID.AppID() != myAppId)
				continue;

			pFriends->RequestFriendRichPresence(friendId);
			if (pMM && gameInfo.m_steamIDLobby.IsValid())
			{
				pMM->RequestLobbyData(gameInfo.m_steamIDLobby);
			}
		}
#endif
	}

	std::vector<FriendInfo_t> GetSkyhookFriends()
	{
		std::vector<FriendInfo_t> out;
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamFriends())
			return out;

		ISteamFriends* pFriends = SteamFriends();
		const uint32 myAppId = GetAppID();
		const int count = pFriends->GetFriendCount(k_EFriendFlagImmediate);

		auto getRp = [pFriends](CSteamID id, const char* key) -> std::string
		{
			const char* v = pFriends->GetFriendRichPresence(id, key);
			return (v && v[0]) ? std::string(v) : std::string();
		};

		for (int i = 0; i < count; ++i)
		{
			const CSteamID friendId = pFriends->GetFriendByIndex(i, k_EFriendFlagImmediate);
			if (!friendId.IsValid())
				continue;

			FriendGameInfo_t gameInfo{};
			if (!pFriends->GetFriendGamePlayed(friendId, &gameInfo))
				continue;

			if (myAppId != 0 && gameInfo.m_gameID.AppID() != myAppId)
				continue;

			const std::string rpSkyhook = getRp(friendId, "skyhook");
			ServerListing_t lobbyListing;
			const bool hasSkyhookLobby = gameInfo.m_steamIDLobby.IsValid() &&
				ReadLobbyListing(gameInfo.m_steamIDLobby, lobbyListing);

			// Only include friends confirmed running Skyhook (via Rich Presence or a Skyhook lobby).
			if (rpSkyhook != "1" && !hasSkyhookLobby)
				continue;

			FriendInfo_t info;
			info.steamId = friendId.ConvertToUint64();
			const char* pName = pFriends->GetFriendPersonaName(friendId);
			info.personaName = (pName && pName[0]) ? std::string(pName) : std::to_string(info.steamId);
			info.personaState = static_cast<int>(pFriends->GetFriendPersonaState(friendId));
			info.inSkyhook = true;

			if (gameInfo.m_steamIDLobby.IsValid())
				info.lobbyId = gameInfo.m_steamIDLobby.ConvertToUint64();

			info.inServer = (getRp(friendId, "sh_in_server") == "1");
			info.serverId = getRp(friendId, "sh_server_id");
			info.serverName = getRp(friendId, "sh_server_name");
			info.map = getRp(friendId, "sh_map");
			info.playlist = getRp(friendId, "sh_playlist");
			info.hostSteamId = getRp(friendId, "sh_host_steamid");
			info.address = getRp(friendId, "sh_address");
			const std::string portStr = getRp(friendId, "sh_port");
			info.port = portStr.empty() ? 0 : std::atoi(portStr.c_str());
			info.netKey = getRp(friendId, "sh_netkey");
			info.transport = getRp(friendId, "sh_transport");

			const std::string rpLobby = getRp(friendId, "sh_lobby_id");
			if (info.lobbyId == 0 && !rpLobby.empty())
				info.lobbyId = std::strtoull(rpLobby.c_str(), nullptr, 10);

			// Enrich from Steam Lobby metadata if available (works immediately for Friends-only lobbies).
			if (hasSkyhookLobby)
			{
				info.inServer = true;
				if (info.serverId.empty()) info.serverId = lobbyListing.serverId;
				if (info.serverName.empty()) info.serverName = lobbyListing.name;
				if (info.map.empty()) info.map = lobbyListing.map;
				if (info.playlist.empty()) info.playlist = lobbyListing.playlist;
				if (info.hostSteamId.empty()) info.hostSteamId = lobbyListing.steamId;
				if (info.address.empty()) info.address = lobbyListing.address;
				if (info.port == 0) info.port = lobbyListing.port;
				if (info.netKey.empty()) info.netKey = lobbyListing.netKey;
				if (info.transport.empty()) info.transport = lobbyListing.transport;
			}

			if (info.transport.empty() && !info.hostSteamId.empty())
				info.transport = "steam";

			info.canJoin = info.inServer && (info.lobbyId != 0 || !info.hostSteamId.empty() || (!info.address.empty() && info.port > 0));

			if (info.inServer)
			{
				if (!info.playlist.empty() && !info.map.empty())
					info.statusText = info.playlist + " · " + info.map;
				else if (!info.map.empty())
					info.statusText = info.map;
				else if (!info.serverName.empty())
					info.statusText = info.serverName;
				else
					info.statusText = "In Match";
			}
			else
			{
				const std::string rpStatus = getRp(friendId, "status");
				info.statusText = rpStatus.empty() ? "In Lobby" : rpStatus;
			}

			out.push_back(std::move(info));
		}

		std::sort(out.begin(), out.end(), [](const FriendInfo_t& a, const FriendInfo_t& b)
		{
			const int rankA = a.inServer ? (a.canJoin ? 0 : 1) : 2;
			const int rankB = b.inServer ? (b.canJoin ? 0 : 1) : 2;
			if (rankA != rankB)
				return rankA < rankB;
			return _stricmp(a.personaName.c_str(), b.personaName.c_str()) < 0;
		});
#endif
		return out;
	}

	bool JoinLobbyById(uint64_t lobbyId)
	{
#ifndef USE_STEAMWORKS
		(void)lobbyId;
		return false;
#else
		if (!IsInitialized() || !SteamMatchmaking() || lobbyId == 0)
			return false;

		const CSteamID sid(lobbyId);
		ServerListing_t listing;
		if (ReadLobbyListing(sid, listing))
		{
			if (s_Callbacks.onLobbyJoinRequested)
				s_Callbacks.onLobbyJoinRequested(listing);
			return true;
		}

		s_PendingJoinLobbyId = lobbyId;
		SteamMatchmaking()->RequestLobbyData(sid);
		return true;
#endif
	}
}
