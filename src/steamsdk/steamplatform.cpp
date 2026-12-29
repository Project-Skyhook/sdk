#include "steamplatform.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#ifdef USE_STEAMWORKS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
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
		std::atomic<uint64_t> s_uJoinedMatchLobbyId{ 0 };
		uint32_t s_LastMatchLobbyMigrationSeq = 0;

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
		int s_LastLobbyJoinable = -1;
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

		// =====================================================================
		// Pre-Game Party Lobby State (separate from hosted match lobby!)
		// =====================================================================
		std::mutex s_PartyMutex;
		std::atomic<uint64_t> s_uPartyLobbyId{ 0 };
		bool s_bCreatingParty = false;
		bool s_bPartyFriendsOnly = true;
		int s_PartyMaxMembers = 3;
		uint64_t s_PendingPartyInviteFriend = 0;
		bool s_bOpenPartyOverlayOnCreate = false;
		std::string s_LocalPartyLegend = "character_wraith";
		std::string s_LocalPartySkin;
		bool s_LocalPartyReady = false;
		int s_LocalPartyLevel = 1;
		int s_LocalPartyXP = 0;
		int s_LocalPartyKills = 0;
		int s_LocalPartyDeaths = 0;
		int s_LocalPartyWins = 0;
		int s_LocalPartyDamage = 0;
		int s_LocalPartyMatches = 0;
		bool s_LocalPartyInMatch = false;
		std::string s_PartyDesiredPlaylist = "survival";
		std::string s_PartyDesiredMap = "mp_rr_desertlands_64k_x_64k";
		uint64_t s_LastPartyTargetSeq = 0;
		std::vector<PartyChatMessage_t> s_PartyChatLog;

		// =====================================================================
		// Quick Match + Lowest-Ping Listen-Host Election State
		// =====================================================================
		struct QuickMatchInternal_t
		{
			std::mutex mutex;
			bool active = false;
			uint64_t sessionToken = 0;
			std::string stage = "idle";
			std::string statusText;
			std::string playlist;
			std::string defaultMap;
			bool canHost = true;
			int minPlayers = 1;
			int maxPlayers = 60;
			int waitSeconds = 5;
			uint64_t queueLobbyId = 0;
			bool searchingExistingServers = false;
			bool needQueueSearchMainThread = false;
			bool searchingQueueLobbies = false;
			bool creatingQueueLobby = false;
			bool hasPendingDirectConnect = false;
			ServerListing_t pendingDirectConnect{};
			bool readyReached = false;
			std::chrono::steady_clock::time_point stageStartTime;
			std::chrono::steady_clock::time_point readyStartTime;
			std::chrono::steady_clock::time_point lastLiveRescanTime;
			uint64_t electedHostSteamId = 0;
			bool weAreElectedHost = false;
			bool hostCallbackFired = false;
			std::unordered_set<uint64_t> excludedHosts;
			std::string lastQueueTarget;
			uint64_t pendingLeaveQueueLobbyId = 0;
			std::chrono::steady_clock::time_point pendingLeaveQueueAt;
		};
		QuickMatchInternal_t s_QuickMatch;

		static std::string SerializeTargetServer(const ServerListing_t& s, uint64_t seq)
		{
			auto clean = [](std::string v)
			{
				for (char& c : v)
					if (c == '|') c = '/';
				return v;
			};
			return std::to_string(seq) + "|" +
				clean(s.steamId) + "|" +
				clean(s.address) + "|" +
				std::to_string(s.port) + "|" +
				clean(s.netKey) + "|" +
				clean(s.map) + "|" +
				clean(s.playlist) + "|" +
				clean(s.name) + "|" +
				clean(s.transport.empty() ? std::string("steam") : s.transport) + "|" +
				clean(s.serverId);
		}

		static bool ParseTargetServer(const std::string& raw, ServerListing_t& out, uint64_t& outSeq)
		{
			if (raw.empty())
				return false;

			std::vector<std::string> parts;
			size_t pos = 0;
			while (pos <= raw.size())
			{
				const size_t sep = raw.find('|', pos);
				if (sep == std::string::npos)
				{
					parts.push_back(raw.substr(pos));
					break;
				}
				parts.push_back(raw.substr(pos, sep - pos));
				pos = sep + 1;
			}
			if (parts.size() < 9)
				return false;

			outSeq = std::strtoull(parts[0].c_str(), nullptr, 10);
			out = {};
			out.steamId = parts[1];
			out.address = parts[2];
			out.port = std::atoi(parts[3].c_str());
			out.netKey = parts[4];
			out.map = parts[5];
			out.playlist = parts[6];
			out.name = parts[7];
			out.transport = parts[8].empty() ? std::string("steam") : parts[8];
			if (parts.size() >= 10)
				out.serverId = parts[9];
			if (out.serverId.empty() && !out.steamId.empty())
				out.serverId = "steam_gs:" + out.steamId;

			return !out.steamId.empty() || (!out.address.empty() && out.port > 0);
		}

		static bool TryReadQuickMatchTarget(CSteamID lobbySid, ServerListing_t& outTarget, std::string& outRaw)
		{
			ISteamMatchmaking* pMM = SteamMatchmaking();
			if (!pMM || !lobbySid.IsValid())
				return false;

			auto tryParse = [&](const char* raw) -> bool
			{
				if (!raw || !raw[0])
					return false;
				uint64_t seq = 0;
				if (!ParseTargetServer(raw, outTarget, seq))
					return false;
				outRaw = raw;
				return true;
			};

			// 1. Check lobby-wide data (set when the elected host is also the lobby owner).
			if (tryParse(pMM->GetLobbyData(lobbySid, "qm_target")))
				return true;

			// 2. Check per-member data (works even when the elected lowest-ping host is NOT the lobby owner!).
			const int n = pMM->GetNumLobbyMembers(lobbySid);
			for (int i = 0; i < n; ++i)
			{
				const CSteamID mid = pMM->GetLobbyMemberByIndex(lobbySid, i);
				if (!mid.IsValid())
					continue;
				if (tryParse(pMM->GetLobbyMemberData(lobbySid, mid, "qm_target")))
					return true;
			}

			return false;
		}

		static void PushLocalPartyMemberDataLocked(CSteamID lobbyId)
		{
			ISteamMatchmaking* pMM = SteamMatchmaking();
			if (!pMM || !lobbyId.IsValid())
				return;

			pMM->SetLobbyMemberData(lobbyId, "sh_legend", s_LocalPartyLegend.c_str());
			pMM->SetLobbyMemberData(lobbyId, "sh_skin", s_LocalPartySkin.c_str());
			pMM->SetLobbyMemberData(lobbyId, "sh_ready", s_LocalPartyReady ? "1" : "0");
			pMM->SetLobbyMemberData(lobbyId, "sh_level", std::to_string(s_LocalPartyLevel).c_str());
			pMM->SetLobbyMemberData(lobbyId, "sh_xp", std::to_string(s_LocalPartyXP).c_str());
			pMM->SetLobbyMemberData(lobbyId, "sh_kills", std::to_string(s_LocalPartyKills).c_str());
			pMM->SetLobbyMemberData(lobbyId, "sh_deaths", std::to_string(s_LocalPartyDeaths).c_str());
			pMM->SetLobbyMemberData(lobbyId, "sh_wins", std::to_string(s_LocalPartyWins).c_str());
			pMM->SetLobbyMemberData(lobbyId, "sh_damage", std::to_string(s_LocalPartyDamage).c_str());
			pMM->SetLobbyMemberData(lobbyId, "sh_matches", std::to_string(s_LocalPartyMatches).c_str());
			pMM->SetLobbyMemberData(lobbyId, "sh_in_match", s_LocalPartyInMatch ? "1" : "0");
			const std::string pingLoc = GetLocalPingLocationString();
			if (!pingLoc.empty())
				pMM->SetLobbyMemberData(lobbyId, "sh_ping", pingLoc.c_str());
		}

		static PartyState_t BuildPartyStateSnapshot()
		{
			PartyState_t out;
			const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
			if (lid == 0 || !SteamMatchmaking())
				return out;

			ISteamMatchmaking* pMM = SteamMatchmaking();
			ISteamFriends* pFriends = SteamFriends();
			const CSteamID lobbyId(lid);
			const uint64_t myId = GetSteamID();
			const CSteamID owner = pMM->GetLobbyOwner(lobbyId);

			auto getKey = [&](const char* k) -> std::string
			{
				const char* v = pMM->GetLobbyData(lobbyId, k);
				return (v && v[0]) ? std::string(v) : std::string();
			};

			out.inParty = true;
			out.lobbyId = lid;
			out.leaderSteamId = owner.IsValid() ? owner.ConvertToUint64() : 0;
			out.isLeader = (myId != 0 && out.leaderSteamId == myId);
			out.partyId = getKey("party_id");
			if (out.partyId.empty())
				out.partyId = std::to_string(lid);
			out.playlist = getKey("party_playlist");
			out.map = getKey("party_map");
			out.state = getKey("party_state");
			if (out.state.empty())
				out.state = "idle";
			out.maxMembers = pMM->GetLobbyMemberLimit(lobbyId);
			if (out.maxMembers <= 0)
				out.maxMembers = 3;
			out.friendsOnly = (getKey("party_privacy") != "public");

			const int numMembers = pMM->GetNumLobbyMembers(lobbyId);
			out.members.reserve(static_cast<size_t>(numMembers));
			for (int i = 0; i < numMembers; ++i)
			{
				const CSteamID mid = pMM->GetLobbyMemberByIndex(lobbyId, i);
				if (!mid.IsValid())
					continue;

				auto getMemKey = [&](const char* k) -> std::string
				{
					const char* v = pMM->GetLobbyMemberData(lobbyId, mid, k);
					return (v && v[0]) ? std::string(v) : std::string();
				};

				PartyMember_t m;
				m.steamId = mid.ConvertToUint64();
				if (pFriends)
				{
					const char* pn = (m.steamId == myId) ? pFriends->GetPersonaName() : pFriends->GetFriendPersonaName(mid);
					if (pn && pn[0])
						m.personaName = pn;
				}
				if (m.personaName.empty())
					m.personaName = std::to_string(m.steamId);
				m.legend = getMemKey("sh_legend");
				m.skin = getMemKey("sh_skin");
				m.ready = (getMemKey("sh_ready") == "1");
				m.inMatch = (getMemKey("sh_in_match") == "1");
				m.isLeader = (m.steamId == out.leaderSteamId);
				const std::string lvl = getMemKey("sh_level");
				m.level = lvl.empty() ? 1 : std::atoi(lvl.c_str());
				m.xp = std::atoi(getMemKey("sh_xp").c_str());
				m.kills = std::atoi(getMemKey("sh_kills").c_str());
				m.deaths = std::atoi(getMemKey("sh_deaths").c_str());
				m.wins = std::atoi(getMemKey("sh_wins").c_str());
				m.damage = std::atoi(getMemKey("sh_damage").c_str());
				m.matches = std::atoi(getMemKey("sh_matches").c_str());
				m.pingLocation = getMemKey("sh_ping");
				out.members.push_back(std::move(m));
			}

			{
				std::lock_guard<std::mutex> lock(s_PartyMutex);
				out.chat = s_PartyChatLog;
			}
			return out;
		}

		static void EmitPartyUpdated()
		{
			if (s_Callbacks.onPartyUpdated)
			{
				s_Callbacks.onPartyUpdated(BuildPartyStateSnapshot());
			}
		}

		static bool PackFavoriteKey(const ServerListing_t& server, uint32& outIP, uint16& outConnPort, uint16& outQueryPort)
		{
			outIP = 0;
			outConnPort = 0;
			outQueryPort = 0;

			// Prefer lossless 64-bit SteamID packing for Steam SDR servers.
			uint64_t sid = 0;
			if (!server.steamId.empty())
				sid = std::strtoull(server.steamId.c_str(), nullptr, 10);

			if (sid != 0 && (server.transport == "steam" || server.transport.empty() || server.address.empty()))
			{
				outIP = static_cast<uint32>(sid & 0xFFFFFFFFULL);
				outConnPort = static_cast<uint16>((sid >> 32) & 0xFFFFULL);
				outQueryPort = static_cast<uint16>((sid >> 48) & 0xFFFFULL);
				return true;
			}

			// Fallback: direct IPv4 + port
			if (!server.address.empty() && server.port > 0)
			{
				unsigned a = 0, b = 0, c = 0, d = 0;
				if (std::sscanf(server.address.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4 &&
					a <= 255 && b <= 255 && c <= 255 && d <= 255)
				{
					outIP = (a << 24) | (b << 16) | (c << 8) | d;
					outConnPort = static_cast<uint16>(server.port);
					outQueryPort = static_cast<uint16>(server.port);
					return true;
				}
			}

			return false;
		}

		static bool UnpackSteamIdFromFavorite(uint32 ip, uint16 connPort, uint16 queryPort, uint64_t& outSteamId)
		{
			// Public SteamID64 high 16 bits are 0x0110 (Individual), 0x0130 (GameServer), 0x0140 (AnonGameServer).
			if (queryPort == 0x0110u || queryPort == 0x0130u || queryPort == 0x0140u)
			{
				outSteamId = (static_cast<uint64_t>(queryPort) << 48) |
					(static_cast<uint64_t>(connPort) << 32) |
					static_cast<uint64_t>(ip);
				return outSteamId != 0;
			}
			return false;
		}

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

			// Hide lobbies whose host has departed and hasn't been adopted by a new host yet.
			if (!getKey("hm_departing").empty())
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
			out.numBots = std::atoi(getKey("bots").c_str());
			out.maxPlayers = std::atoi(getKey("maxPlayers").c_str());
			out.pingLocation = getKey("pingLoc");
			out.region = getKey("region");
			if (out.region.empty() && !out.pingLocation.empty())
				out.region = RegionFromPingLocationString(out.pingLocation);
			out.tickRate = std::atoi(getKey("tickRate").c_str());
			out.ping = EstimatePingFromLocationString(out.pingLocation);
			out.joinLocked = (getKey("joinLocked") == "1");
			out.hidden = (getKey("hidden") == "1");
			out.isDedicated = false;

			if (out.name.empty() || out.map.empty())
				return false;

			if (out.transport == "steam" && out.steamId.empty())
			{
				const CSteamID owner = pMM->GetLobbyOwner(lobbyId);
				if (owner.IsValid() && owner.ConvertToUint64() != 0)
					out.steamId = std::to_string(owner.ConvertToUint64());
			}

			// Do not return an incomplete Steam SDR lobby before hostSteamId metadata has arrived,
			// otherwise PumpBrowserQuery caches it with an empty steamId and clients fall back to UDP.
			if (out.transport == "steam" && out.steamId.empty())
				return false;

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
			setIfChanged("hm_departing", "");
			setIfChanged("ver", info.version);
			setIfChanged("name", info.name);
			setIfChanged("desc", info.description);
			setIfChanged("map", info.map);
			setIfChanged("playlist", info.playlist);
			setIfChanged("checksum", std::to_string(info.checksum));
			setIfChanged("players", std::to_string(info.numPlayers));
			setIfChanged("bots", std::to_string(info.numBots));
			setIfChanged("maxPlayers", std::to_string(info.maxPlayers));
			setIfChanged("transport", info.transport.empty() ? std::string("steam") : info.transport);
			if (hostId != 0)
				setIfChanged("hostSteamId", std::to_string(hostId));
			setIfChanged("netKey", info.netKey);
			setIfChanged("ip", info.ip);
			setIfChanged("port", std::to_string(info.port));
			setIfChanged("hidden", info.visibility == 1 ? "1" : "0");
			setIfChanged("joinLocked", info.joinLocked ? "1" : "0");
			const std::string pingLoc = info.pingLocation.empty() ? GetLocalPingLocationString() : info.pingLocation;
			const std::string region = info.region.empty() ? (!pingLoc.empty() ? RegionFromPingLocationString(pingLoc) : GetLocalRegionTag()) : info.region;
			if (!pingLoc.empty())
				setIfChanged("pingLoc", pingLoc);
			if (!region.empty())
				setIfChanged("region", region);
			if (info.tickRate > 0)
				setIfChanged("tickRate", std::to_string(info.tickRate));

			const int desiredJoinable = info.joinLocked ? 0 : 1;
			if (info.visibility != s_LastLobbyVisibility)
			{
				const ELobbyType type = (info.visibility == 2) ? k_ELobbyTypePublic : k_ELobbyTypeFriendsOnly;
				pMM->SetLobbyType(lobbyId, type);
				pMM->SetLobbyJoinable(lobbyId, desiredJoinable != 0);
				s_LastLobbyVisibility = info.visibility;
				s_LastLobbyJoinable = desiredJoinable;
			}
			else if (desiredJoinable != s_LastLobbyJoinable)
			{
				pMM->SetLobbyJoinable(lobbyId, desiredJoinable != 0);
				s_LastLobbyJoinable = desiredJoinable;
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
			STEAM_CALLBACK(CSteamCallbackHandler, OnLobbyChatUpdate, LobbyChatUpdate_t);
			STEAM_CALLBACK(CSteamCallbackHandler, OnLobbyChatMsg, LobbyChatMsg_t);

			CCallResult<CSteamCallbackHandler, LobbyCreated_t> m_CallResultLobbyCreated;
			CCallResult<CSteamCallbackHandler, LobbyMatchList_t> m_CallResultLobbyMatchList;
			CCallResult<CSteamCallbackHandler, LobbyCreated_t> m_CallResultPartyCreated;
			CCallResult<CSteamCallbackHandler, LobbyEnter_t> m_CallResultPartyEntered;
			CCallResult<CSteamCallbackHandler, LobbyMatchList_t> m_CallResultQuickMatchQueues;
			CCallResult<CSteamCallbackHandler, LobbyCreated_t> m_CallResultQuickMatchQueueCreated;
			CCallResult<CSteamCallbackHandler, LobbyEnter_t> m_CallResultQuickMatchQueueEntered;
			CCallResult<CSteamCallbackHandler, LobbyEnter_t> m_CallResultMatchLobbyEntered;

			void OnLobbyCreated(LobbyCreated_t* pParam, bool bIOFailure);
			void OnLobbyMatchList(LobbyMatchList_t* pParam, bool bIOFailure);
			void OnPartyCreated(LobbyCreated_t* pParam, bool bIOFailure);
			void OnPartyEntered(LobbyEnter_t* pParam, bool bIOFailure);
			void OnQuickMatchQueuesFound(LobbyMatchList_t* pParam, bool bIOFailure);
			void OnQuickMatchQueueCreated(LobbyCreated_t* pParam, bool bIOFailure);
			void OnQuickMatchQueueEntered(LobbyEnter_t* pParam, bool bIOFailure);
			void OnMatchLobbyEntered(LobbyEnter_t* pParam, bool bIOFailure);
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

			// Also allow direct P2P migration messages from peers in our active Match Lobby.
			if (!allow && remoteId != 0 && SteamMatchmaking())
			{
				const uint64_t mlid = s_uJoinedMatchLobbyId.load(std::memory_order_acquire);
				const uint64_t hlid = s_uHostedLobbyId.load(std::memory_order_acquire);
				const uint64_t activeLid = mlid ? mlid : hlid;
				if (activeLid != 0)
				{
					const CSteamID sid(activeLid);
					const int n = SteamMatchmaking()->GetNumLobbyMembers(sid);
					for (int i = 0; i < n; ++i)
					{
						if (SteamMatchmaking()->GetLobbyMemberByIndex(sid, i).ConvertToUint64() == remoteId)
						{
							allow = true;
							break;
						}
					}
				}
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
			if (!pParam || !pParam->m_bSuccess || !SteamMatchmaking())
				return;

			const uint64_t lid = pParam->m_ulSteamIDLobby;
			const CSteamID lobbySid(lid);

			// 1. Pending invite / "Join Game" resolution (could be Party Lobby OR Match Lobby!)
			if (s_PendingJoinLobbyId != 0 && lid == s_PendingJoinLobbyId)
			{
				s_PendingJoinLobbyId = 0;
				const char* isParty = SteamMatchmaking()->GetLobbyData(lobbySid, "skyhook_party");
				if (isParty && std::strcmp(isParty, "1") == 0)
				{
					JoinPartyLobby(lid);
					return;
				}

				ServerListing_t listing;
				if (ReadLobbyListing(lobbySid, listing) && s_Callbacks.onLobbyJoinRequested)
				{
					s_Callbacks.onLobbyJoinRequested(listing);
				}
				return;
			}

			// 2. Active Party Lobby metadata or member update
			if (lid == s_uPartyLobbyId.load(std::memory_order_acquire))
			{
				EmitPartyUpdated();

				// Check if Party Leader published a new match target to pull everyone in together!
				const uint64_t myId = GetSteamID();
				const CSteamID owner = SteamMatchmaking()->GetLobbyOwner(lobbySid);
				if (owner.IsValid() && owner.ConvertToUint64() != myId)
				{
					const char* rawTarget = SteamMatchmaking()->GetLobbyData(lobbySid, "party_target");
					if (rawTarget && rawTarget[0])
					{
						ServerListing_t target;
						uint64_t seq = 0;
						if (ParseTargetServer(rawTarget, target, seq) && seq > s_LastPartyTargetSeq)
						{
							s_LastPartyTargetSeq = seq;
							const char* pid = SteamMatchmaking()->GetLobbyData(lobbySid, "party_id");
							const std::string partyId = (pid && pid[0]) ? std::string(pid) : std::to_string(lid);
							LogClientTransport("Party leader launched match '" + target.name + "' — joining with squad!");
							if (s_Callbacks.onPartyMatchTarget)
								s_Callbacks.onPartyMatchTarget(target, partyId);
						}
					}
				}
				return;
			}

			// 3. Active Quick Match Queue Lobby update (elected host published server target!)
			{
				ServerListing_t qmTarget;
				bool shouldConnect = false;
				{
					std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);
					if (s_QuickMatch.active && s_QuickMatch.queueLobbyId == lid && !s_QuickMatch.weAreElectedHost)
					{
						std::string rawTarget;
						if (TryReadQuickMatchTarget(lobbySid, qmTarget, rawTarget) && s_QuickMatch.lastQueueTarget != rawTarget)
						{
							s_QuickMatch.lastQueueTarget = rawTarget;
							s_QuickMatch.stage = "connecting";
							s_QuickMatch.statusText = "Joining elected host (" + qmTarget.name + ")...";
							s_QuickMatch.active = false;
							shouldConnect = true;
						}
					}
				}
				if (shouldConnect)
				{
					if (SteamMatchmaking())
						SteamMatchmaking()->LeaveLobby(lobbySid);
					{
						std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);
						s_QuickMatch.queueLobbyId = 0;
					}
					if (s_Callbacks.onQuickMatchConnectTarget)
						s_Callbacks.onQuickMatchConnectTarget(qmTarget);
				}
			}

			// 4. Active Match Lobby updates (graceful host departure / migrated host announcement)
			const uint64_t joinedMatchLid = s_uJoinedMatchLobbyId.load(std::memory_order_acquire);
			if (joinedMatchLid != 0 && lid == joinedMatchLid)
			{
				const char* departing = SteamMatchmaking()->GetLobbyData(lobbySid, "hm_departing");
				if (departing && departing[0])
				{
					const uint64_t depId = std::strtoull(departing, nullptr, 10);
					if (depId != 0 && depId != GetSteamID() && s_Callbacks.onMatchLobbyHostLeft)
					{
						s_Callbacks.onMatchLobbyHostLeft(lid, depId);
					}
				}

				const char* newHostStr = SteamMatchmaking()->GetLobbyData(lobbySid, "hm_new_host");
				const char* seqStr = SteamMatchmaking()->GetLobbyData(lobbySid, "hm_seq");
				if (newHostStr && newHostStr[0] && seqStr && seqStr[0])
				{
					const uint64_t newHostId = std::strtoull(newHostStr, nullptr, 10);
					const uint32_t seq = static_cast<uint32_t>(std::strtoul(seqStr, nullptr, 10));
					if (newHostId != 0 && seq > s_LastMatchLobbyMigrationSeq)
					{
						s_LastMatchLobbyMigrationSeq = seq;
						const char* nk = SteamMatchmaking()->GetLobbyData(lobbySid, "hm_netkey");
						const char* mp = SteamMatchmaking()->GetLobbyData(lobbySid, "map");
						const char* pl = SteamMatchmaking()->GetLobbyData(lobbySid, "playlist");
						const char* nm = SteamMatchmaking()->GetLobbyData(lobbySid, "name");
						if (s_Callbacks.onMatchLobbyMigratedHost)
						{
							s_Callbacks.onMatchLobbyMigratedHost(
								newHostId,
								lid,
								seq,
								nk ? std::string(nk) : std::string(),
								mp ? std::string(mp) : std::string(),
								pl ? std::string(pl) : std::string(),
								nm ? std::string(nm) : std::string());
						}
					}
				}
			}
		}

		void CSteamCallbackHandler::OnLobbyChatUpdate(LobbyChatUpdate_t* pParam)
		{
			if (!pParam)
				return;

			const uint64_t lid = pParam->m_ulSteamIDLobby;
			if (lid == s_uPartyLobbyId.load(std::memory_order_acquire))
			{
				EmitPartyUpdated();
			}

			const uint64_t joinedMatchLid = s_uJoinedMatchLobbyId.load(std::memory_order_acquire);
			if (joinedMatchLid != 0 && lid == joinedMatchLid)
			{
				const uint32 change = pParam->m_rgfChatMemberStateChange;
				const bool left = (change & (k_EChatMemberStateChangeLeft | k_EChatMemberStateChangeDisconnected | k_EChatMemberStateChangeKicked | k_EChatMemberStateChangeBanned)) != 0;
				if (left && pParam->m_ulSteamIDUserChanged != 0 && s_Callbacks.onMatchLobbyHostLeft)
				{
					s_Callbacks.onMatchLobbyHostLeft(lid, pParam->m_ulSteamIDUserChanged);
				}
			}
		}

		void CSteamCallbackHandler::OnLobbyChatMsg(LobbyChatMsg_t* pParam)
		{
			if (!pParam || !SteamMatchmaking())
				return;

			const uint64_t lid = pParam->m_ulSteamIDLobby;
			if (lid != s_uPartyLobbyId.load(std::memory_order_acquire))
				return;

			char buf[512]{};
			CSteamID sender;
			EChatEntryType entryType = k_EChatEntryTypeInvalid;
			const int len = SteamMatchmaking()->GetLobbyChatEntry(
				CSteamID(lid),
				static_cast<int>(pParam->m_iChatID),
				&sender,
				buf,
				sizeof(buf) - 1,
				&entryType);

			if (len <= 0)
				return;
			buf[std::min(len, static_cast<int>(sizeof(buf) - 1))] = '\0';

			PartyChatMessage_t msg;
			msg.senderSteamId = sender.IsValid() ? sender.ConvertToUint64() : pParam->m_ulSteamIDUser;
			if (SteamFriends() && sender.IsValid())
			{
				const char* pn = (msg.senderSteamId == GetSteamID())
					? SteamFriends()->GetPersonaName()
					: SteamFriends()->GetFriendPersonaName(sender);
				if (pn && pn[0])
					msg.senderName = pn;
			}
			if (msg.senderName.empty())
				msg.senderName = std::to_string(msg.senderSteamId);
			msg.message = buf;
			msg.timestamp = static_cast<uint32_t>(std::time(nullptr));

			{
				std::lock_guard<std::mutex> lock(s_PartyMutex);
				s_PartyChatLog.push_back(msg);
				if (s_PartyChatLog.size() > 64)
					s_PartyChatLog.erase(s_PartyChatLog.begin());
			}

			if (s_Callbacks.onPartyChatMessage)
				s_Callbacks.onPartyChatMessage(msg);
			EmitPartyUpdated();
		}

		void CSteamCallbackHandler::OnPartyCreated(LobbyCreated_t* pParam, bool bIOFailure)
		{
			s_bCreatingParty = false;
			if (bIOFailure || !pParam || pParam->m_eResult != k_EResultOK || !SteamMatchmaking())
			{
				LogClientTransport("Failed to create Skyhook Party Lobby");
				return;
			}

			const CSteamID lobbyId(pParam->m_ulSteamIDLobby);
			s_uPartyLobbyId.store(pParam->m_ulSteamIDLobby, std::memory_order_release);
			s_LastPartyTargetSeq = 0;

			{
				std::lock_guard<std::mutex> lock(s_PartyMutex);
				s_PartyChatLog.clear();
				SteamMatchmaking()->SetLobbyData(lobbyId, "skyhook_party", "1");
				SteamMatchmaking()->SetLobbyData(lobbyId, "party_id", std::to_string(pParam->m_ulSteamIDLobby).c_str());
				SteamMatchmaking()->SetLobbyData(lobbyId, "party_playlist", s_PartyDesiredPlaylist.c_str());
				SteamMatchmaking()->SetLobbyData(lobbyId, "party_map", s_PartyDesiredMap.c_str());
				SteamMatchmaking()->SetLobbyData(lobbyId, "party_state", "idle");
				SteamMatchmaking()->SetLobbyData(lobbyId, "party_privacy", s_bPartyFriendsOnly ? "friends" : "public");
				SteamMatchmaking()->SetLobbyJoinable(lobbyId, true);
				PushLocalPartyMemberDataLocked(lobbyId);
			}

			LogClientTransport("Created Skyhook Party Lobby " + std::to_string(pParam->m_ulSteamIDLobby));

			if (s_PendingPartyInviteFriend != 0)
			{
				SteamMatchmaking()->InviteUserToLobby(lobbyId, CSteamID(s_PendingPartyInviteFriend));
				s_PendingPartyInviteFriend = 0;
			}
			if (s_bOpenPartyOverlayOnCreate && SteamFriends())
			{
				s_bOpenPartyOverlayOnCreate = false;
				SteamFriends()->ActivateGameOverlayInviteDialog(lobbyId);
			}

			EmitPartyUpdated();
		}

		void CSteamCallbackHandler::OnPartyEntered(LobbyEnter_t* pParam, bool bIOFailure)
		{
			if (bIOFailure || !pParam || pParam->m_EChatRoomEnterResponse != k_EChatRoomEnterResponseSuccess || !SteamMatchmaking())
			{
				LogClientTransport("Failed to join Skyhook Party Lobby");
				return;
			}

			const CSteamID lobbyId(pParam->m_ulSteamIDLobby);
			s_uPartyLobbyId.store(pParam->m_ulSteamIDLobby, std::memory_order_release);
			s_LastPartyTargetSeq = 0;
			{
				std::lock_guard<std::mutex> lock(s_PartyMutex);
				s_PartyChatLog.clear();
				PushLocalPartyMemberDataLocked(lobbyId);
			}

			LogClientTransport("Joined Skyhook Party Lobby " + std::to_string(pParam->m_ulSteamIDLobby));
			EmitPartyUpdated();
		}

		void CSteamCallbackHandler::OnQuickMatchQueuesFound(LobbyMatchList_t* pParam, bool bIOFailure)
		{
			ISteamMatchmaking* pMM = SteamMatchmaking();
			bool needCreate = false;
			uint64_t joinLobbyId = 0;
			int createMaxMembers = 60;

			{
				std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);
				s_QuickMatch.searchingQueueLobbies = false;
				if (!s_QuickMatch.active)
					return;

				createMaxMembers = std::clamp(s_QuickMatch.maxPlayers, 2, 250);

				if (!bIOFailure && pParam && pMM && pParam->m_nLobbiesMatching > 0)
				{
					// Prefer the most populated non-full, non-launched queue lobby so players consolidate.
					int bestMembers = -1;
					for (uint32 i = 0; i < pParam->m_nLobbiesMatching; ++i)
					{
						const CSteamID lid = pMM->GetLobbyByIndex(static_cast<int>(i));
						const char* existingTarget = pMM->GetLobbyData(lid, "qm_target");
						if (existingTarget && existingTarget[0])
							continue; // already launched
						const int numMem = pMM->GetNumLobbyMembers(lid);
						const int lim = pMM->GetLobbyMemberLimit(lid);
						if (numMem < lim && numMem > bestMembers)
						{
							bestMembers = numMem;
							joinLobbyId = lid.ConvertToUint64();
						}
					}
				}

				if (joinLobbyId == 0)
				{
					needCreate = true;
					s_QuickMatch.creatingQueueLobby = true;
					s_QuickMatch.statusText = "Creating matchmaking queue...";
				}
				else
				{
					s_QuickMatch.statusText = "Joining matchmaking queue...";
				}
			}

			if (joinLobbyId != 0 && pMM)
			{
				const SteamAPICall_t hCall = pMM->JoinLobby(CSteamID(joinLobbyId));
				if (hCall != k_uAPICallInvalid)
					m_CallResultQuickMatchQueueEntered.Set(hCall, this, &CSteamCallbackHandler::OnQuickMatchQueueEntered);
			}
			else if (needCreate && pMM)
			{
				const SteamAPICall_t hCall = pMM->CreateLobby(k_ELobbyTypePublic, createMaxMembers);
				if (hCall != k_uAPICallInvalid)
					m_CallResultQuickMatchQueueCreated.Set(hCall, this, &CSteamCallbackHandler::OnQuickMatchQueueCreated);
			}
		}

		void CSteamCallbackHandler::OnQuickMatchQueueCreated(LobbyCreated_t* pParam, bool bIOFailure)
		{
			ISteamMatchmaking* pMM = SteamMatchmaking();
			std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);
			s_QuickMatch.creatingQueueLobby = false;

			if (!s_QuickMatch.active || bIOFailure || !pParam || pParam->m_eResult != k_EResultOK || !pMM)
			{
				if (pParam && pParam->m_eResult == k_EResultOK && pMM)
					pMM->LeaveLobby(CSteamID(pParam->m_ulSteamIDLobby));
				return;
			}

			const CSteamID lid(pParam->m_ulSteamIDLobby);
			s_QuickMatch.queueLobbyId = pParam->m_ulSteamIDLobby;
			s_QuickMatch.stage = "queuing";
			s_QuickMatch.readyReached = false;
			s_QuickMatch.stageStartTime = std::chrono::steady_clock::now();
			s_QuickMatch.lastLiveRescanTime = s_QuickMatch.stageStartTime;
			s_QuickMatch.statusText = "In queue (1/" + std::to_string(s_QuickMatch.minPlayers) + " players) - waiting for players...";

			pMM->SetLobbyData(lid, "skyhook_queue", "1");
			pMM->SetLobbyData(lid, "qm_playlist", s_QuickMatch.playlist.c_str());
			pMM->SetLobbyData(lid, "qm_map", s_QuickMatch.defaultMap.c_str());
			pMM->SetLobbyData(lid, "qm_min_players", std::to_string(s_QuickMatch.minPlayers).c_str());
			pMM->SetLobbyMemberData(lid, "qm_can_host", s_QuickMatch.canHost ? "1" : "0");
			const std::string pingLoc = GetLocalPingLocationString();
			if (!pingLoc.empty())
				pMM->SetLobbyMemberData(lid, "qm_ping_loc", pingLoc.c_str());

			LogClientTransport("Created Quick Match queue lobby " + std::to_string(s_QuickMatch.queueLobbyId) +
				" (playlist=" + s_QuickMatch.playlist + ", minPlayers=" + std::to_string(s_QuickMatch.minPlayers) + ")");
		}

		void CSteamCallbackHandler::OnQuickMatchQueueEntered(LobbyEnter_t* pParam, bool bIOFailure)
		{
			ISteamMatchmaking* pMM = SteamMatchmaking();
			std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);

			if (!s_QuickMatch.active || bIOFailure || !pParam || pParam->m_EChatRoomEnterResponse != k_EChatRoomEnterResponseSuccess || !pMM)
			{
				// Fallback to creating our own queue lobby
				s_QuickMatch.creatingQueueLobby = true;
				if (pMM)
				{
					const int createMax = std::clamp(s_QuickMatch.maxPlayers, 2, 250);
					const SteamAPICall_t hCall = pMM->CreateLobby(k_ELobbyTypePublic, createMax);
					if (hCall != k_uAPICallInvalid)
						m_CallResultQuickMatchQueueCreated.Set(hCall, this, &CSteamCallbackHandler::OnQuickMatchQueueCreated);
				}
				return;
			}

			const CSteamID lid(pParam->m_ulSteamIDLobby);
			s_QuickMatch.queueLobbyId = pParam->m_ulSteamIDLobby;
			s_QuickMatch.stage = "queuing";
			s_QuickMatch.readyReached = false;
			s_QuickMatch.stageStartTime = std::chrono::steady_clock::now();
			s_QuickMatch.lastLiveRescanTime = s_QuickMatch.stageStartTime;
			const int count = pMM->GetNumLobbyMembers(lid);
			s_QuickMatch.statusText = "In queue (" + std::to_string(count) + "/" + std::to_string(s_QuickMatch.minPlayers) + " players)...";

			// Adopt queue lobby's chosen map if present so all queued players agree on the map.
			const char* lobbyMap = pMM->GetLobbyData(lid, "qm_map");
			if (lobbyMap && lobbyMap[0])
				s_QuickMatch.defaultMap = lobbyMap;

			pMM->SetLobbyMemberData(lid, "qm_can_host", s_QuickMatch.canHost ? "1" : "0");
			const std::string pingLoc = GetLocalPingLocationString();
			if (!pingLoc.empty())
				pMM->SetLobbyMemberData(lid, "qm_ping_loc", pingLoc.c_str());

			LogClientTransport("Joined Quick Match queue lobby " + std::to_string(s_QuickMatch.queueLobbyId) +
				" (" + std::to_string(count) + "/" + std::to_string(s_QuickMatch.minPlayers) + " players)");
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
			s_LastLobbyJoinable = -1;
			ApplyLobbyData(lobbyId, s_DesiredLobbyInfo);
			if (SteamMatchmaking())
			{
				SteamMatchmaking()->SetLobbyMemberData(lobbyId, "hm_can_host", "1");
				const std::string loc = GetLocalPingLocationString();
				if (!loc.empty())
					SteamMatchmaking()->SetLobbyMemberData(lobbyId, "hm_ping_loc", loc.c_str());

				// Leave any previous joined Match Lobby so we never hold two public server lobbies at once.
				const uint64_t oldMatchLobby = s_uJoinedMatchLobbyId.exchange(0, std::memory_order_acq_rel);
				if (oldMatchLobby != 0 && oldMatchLobby != pParam->m_ulSteamIDLobby)
				{
					const CSteamID oldSid(oldMatchLobby);
					if (SteamMatchmaking()->GetLobbyOwner(oldSid).ConvertToUint64() == GetSteamID())
					{
						SteamMatchmaking()->SetLobbyData(oldSid, "skyhook", "0");
					}
					SteamMatchmaking()->LeaveLobby(oldSid);
					LogClientTransport("Left previous Steam Match Lobby " + std::to_string(oldMatchLobby) + " after creating hosted lobby");
				}
			}

			LogClientTransport("Created Steam Lobby " + std::to_string(pParam->m_ulSteamIDLobby) +
				" for listen server '" + s_DesiredLobbyInfo.name + "'");
		}

		void CSteamCallbackHandler::OnMatchLobbyEntered(LobbyEnter_t* pParam, bool bIOFailure)
		{
			if (bIOFailure || !pParam || pParam->m_EChatRoomEnterResponse != k_EChatRoomEnterResponseSuccess || !SteamMatchmaking())
			{
				LogClientTransport("Failed to join Steam Match Lobby for host migration");
				return;
			}

			const CSteamID lobbyId(pParam->m_ulSteamIDLobby);
			s_uJoinedMatchLobbyId.store(pParam->m_ulSteamIDLobby, std::memory_order_release);
			SteamMatchmaking()->SetLobbyMemberData(lobbyId, "hm_can_host", "1");
			const std::string loc = GetLocalPingLocationString();
			if (!loc.empty())
				SteamMatchmaking()->SetLobbyMemberData(lobbyId, "hm_ping_loc", loc.c_str());

			LogClientTransport("Joined Steam Match Lobby " + std::to_string(pParam->m_ulSteamIDLobby) + " (host migration ready)");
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

		// Lowest-ping host election across all queued players using Valve SDR ping coordinates.
		static uint64_t ElectLowestPingHost(CSteamID queueLobbyId, const std::unordered_set<uint64_t>& excluded)
		{
			ISteamMatchmaking* pMM = SteamMatchmaking();
			ISteamNetworkingUtils* pNetUtils = SteamNetworkingUtils();
			if (!pMM || !queueLobbyId.IsValid())
				return 0;

			struct Candidate_t
			{
				uint64_t steamId = 0;
				bool canHost = true;
				bool hasLoc = false;
				SteamNetworkPingLocation_t loc{};
			};

			const int n = pMM->GetNumLobbyMembers(queueLobbyId);
			std::vector<Candidate_t> members;
			members.reserve(static_cast<size_t>(n));

			for (int i = 0; i < n; ++i)
			{
				const CSteamID mid = pMM->GetLobbyMemberByIndex(queueLobbyId, i);
				if (!mid.IsValid())
					continue;
				Candidate_t c;
				c.steamId = mid.ConvertToUint64();
				if (excluded.count(c.steamId) > 0)
					continue;
				const char* canHostStr = pMM->GetLobbyMemberData(queueLobbyId, mid, "qm_can_host");
				c.canHost = (!canHostStr || !canHostStr[0] || std::strcmp(canHostStr, "0") != 0);
				const char* locStr = pMM->GetLobbyMemberData(queueLobbyId, mid, "qm_ping_loc");
				if (pNetUtils && locStr && locStr[0])
					c.hasLoc = pNetUtils->ParsePingLocationString(locStr, c.loc);
				members.push_back(c);
			}

			uint64_t bestId = 0;
			double bestAvgPing = 1e9;

			for (const auto& cand : members)
			{
				if (!cand.canHost)
					continue;

				double totalPing = 0.0;
				int samples = 0;
				if (cand.hasLoc && pNetUtils)
				{
					for (const auto& peer : members)
					{
						if (peer.steamId == cand.steamId)
							continue;
						if (peer.hasLoc)
						{
							const int rtt = pNetUtils->EstimatePingTimeBetweenTwoLocations(cand.loc, peer.loc);
							totalPing += (rtt >= 0) ? static_cast<double>(rtt) : 120.0;
						}
						else
						{
							totalPing += 100.0;
						}
						samples++;
					}
				}
				else
				{
					totalPing = 200.0;
					samples = 1;
				}

				const double avgPing = (samples > 0) ? (totalPing / static_cast<double>(samples)) : 0.0;
				if (bestId == 0 || avgPing < bestAvgPing - 0.5 ||
					(std::abs(avgPing - bestAvgPing) <= 0.5 && cand.steamId < bestId))
				{
					bestAvgPing = avgPing;
					bestId = cand.steamId;
				}
			}

			return bestId;
		}

		static void LaunchQuickMatchLiveServerScan(uint64_t token, const std::string& targetPlaylist, int partySize, bool enterQueueIfNone)
		{
			std::thread([token, targetPlaylist, partySize, enterQueueIfNone]()
			{
				std::vector<ServerListing_t> servers;
				std::string err;
				QuerySteamServerList(GetAppID(), "", servers, err, 3500);

				// Score candidate live servers: matching playlist + open human slots >= partySize + lowest SDR ping + best fill
				const ServerListing_t* best = nullptr;
				double bestScore = 1e9;
				for (const auto& s : servers)
				{
					if (s.hidden || s.joinLocked)
						continue;
					if (!s.playlist.empty() && _stricmp(s.playlist.c_str(), targetPlaylist.c_str()) != 0)
						continue;
					const int maxP = (s.maxPlayers > 0) ? s.maxPlayers : 60;
					const int humanCount = std::max(0, s.numPlayers - std::max(0, s.numBots));
					if (humanCount + partySize > maxP)
						continue;

					const double ping = (s.ping >= 0) ? static_cast<double>(s.ping) : 110.0;
					// Strongly prefer consolidating real humans into existing matches (bots get kicked to make room)
					const double fillBonus = std::min(humanCount, 40) * 3.0 + std::min(s.numPlayers, 40) * 0.5;
					const double score = ping - fillBonus;
					if (!best || score < bestScore)
					{
						best = &s;
						bestScore = score;
					}
				}

				std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);
				if (!s_QuickMatch.active || s_QuickMatch.sessionToken != token)
					return;

				s_QuickMatch.searchingExistingServers = false;

				if (best)
				{
					s_QuickMatch.pendingDirectConnect = *best;
					s_QuickMatch.hasPendingDirectConnect = true;
					s_QuickMatch.active = false;
					s_QuickMatch.stage = "connecting";
					s_QuickMatch.statusText = "Match found: " + best->name;
					return;
				}

				if (enterQueueIfNone && s_QuickMatch.queueLobbyId == 0)
				{
					s_QuickMatch.stage = "queuing";
					s_QuickMatch.needQueueSearchMainThread = true;
					s_QuickMatch.statusText = "Finding matchmaking queue...";
					s_QuickMatch.stageStartTime = std::chrono::steady_clock::now();
				}
			}).detach();
		}

		static void PumpQuickMatchMainThread()
		{
			ISteamMatchmaking* pMM = SteamMatchmaking();
			if (!pMM)
				return;

			const auto now = std::chrono::steady_clock::now();

			// Deferred cleanup of a queue lobby after the elected host published qm_target
			// (gives waiting peers 3s to receive our member data before we leave the queue lobby).
			uint64_t leaveOldQueueId = 0;
			{
				std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);
				if (s_QuickMatch.pendingLeaveQueueLobbyId != 0 && now >= s_QuickMatch.pendingLeaveQueueAt)
				{
					leaveOldQueueId = s_QuickMatch.pendingLeaveQueueLobbyId;
					s_QuickMatch.pendingLeaveQueueLobbyId = 0;
				}
			}
			if (leaveOldQueueId != 0)
			{
				pMM->LeaveLobby(CSteamID(leaveOldQueueId));
				LogClientTransport("Left Quick Match queue lobby " + std::to_string(leaveOldQueueId) + " after host handoff");
			}

			bool fireHostElected = false;
			std::string electPlaylist;
			std::string electMap;
			bool needSearchQueues = false;
			std::string queueSearchPlaylist;
			bool fireConnectTarget = false;
			ServerListing_t connectTarget{};
			uint64_t leaveQueueOnConnect = 0;
			bool triggerLiveRescan = false;
			uint64_t rescanToken = 0;
			std::string rescanPlaylist;

			{
				std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);

				if (s_QuickMatch.hasPendingDirectConnect)
				{
					s_QuickMatch.hasPendingDirectConnect = false;
					connectTarget = s_QuickMatch.pendingDirectConnect;
					leaveQueueOnConnect = s_QuickMatch.queueLobbyId;
					s_QuickMatch.queueLobbyId = 0;
					fireConnectTarget = true;
				}
				else if (s_QuickMatch.active)
				{
					if (s_QuickMatch.needQueueSearchMainThread && !s_QuickMatch.searchingQueueLobbies)
					{
						s_QuickMatch.needQueueSearchMainThread = false;
						s_QuickMatch.searchingQueueLobbies = true;
						needSearchQueues = true;
						queueSearchPlaylist = s_QuickMatch.playlist;
					}
					else if (s_QuickMatch.queueLobbyId != 0)
					{
						const CSteamID lid(s_QuickMatch.queueLobbyId);

						// Always poll for qm_target (both lobby data AND member data) so peers connect even if a callback fired early.
						if (!s_QuickMatch.weAreElectedHost)
						{
							ServerListing_t foundTarget;
							std::string rawTarget;
							if (TryReadQuickMatchTarget(lid, foundTarget, rawTarget) && s_QuickMatch.lastQueueTarget != rawTarget)
							{
								s_QuickMatch.lastQueueTarget = rawTarget;
								s_QuickMatch.stage = "connecting";
								s_QuickMatch.statusText = "Joining elected host (" + foundTarget.name + ")...";
								s_QuickMatch.active = false;
								connectTarget = foundTarget;
								leaveQueueOnConnect = s_QuickMatch.queueLobbyId;
								s_QuickMatch.queueLobbyId = 0;
								fireConnectTarget = true;
							}
						}

						if (!fireConnectTarget && s_QuickMatch.stage == "queuing")
						{
							const int memberCount = pMM->GetNumLobbyMembers(lid);
							const int minReq = std::max(1, s_QuickMatch.minPlayers);

							if (memberCount < minReq)
							{
								// Enforce playlist min_players: stay in queue until enough players join!
								s_QuickMatch.readyReached = false;
								s_QuickMatch.statusText = "In queue (" + std::to_string(memberCount) + "/" +
									std::to_string(minReq) + " players) - waiting for players...";

								// Periodically re-check if a live public server for this playlist opened up.
								const int sinceRescan = static_cast<int>(
									std::chrono::duration_cast<std::chrono::seconds>(now - s_QuickMatch.lastLiveRescanTime).count());
								if (sinceRescan >= 12 && !s_QuickMatch.searchingExistingServers)
								{
									s_QuickMatch.lastLiveRescanTime = now;
									s_QuickMatch.searchingExistingServers = true;
									triggerLiveRescan = true;
									rescanToken = s_QuickMatch.sessionToken;
									rescanPlaylist = s_QuickMatch.playlist;
								}
							}
							else
							{
								if (!s_QuickMatch.readyReached)
								{
									s_QuickMatch.readyReached = true;
									s_QuickMatch.readyStartTime = now;
								}

								const int countdownTotal = (minReq == 1 && memberCount == 1) ? 2 : s_QuickMatch.waitSeconds;
								const int readyElapsed = static_cast<int>(
									std::chrono::duration_cast<std::chrono::seconds>(now - s_QuickMatch.readyStartTime).count());
								const int remaining = std::max(0, countdownTotal - readyElapsed);

								if (remaining > 0)
								{
									s_QuickMatch.statusText = "Match ready (" + std::to_string(memberCount) + "/" +
										std::to_string(minReq) + ") - selecting host in " + std::to_string(remaining) + "s";
								}
								else
								{
									const uint64_t winner = ElectLowestPingHost(lid, s_QuickMatch.excludedHosts);
									const uint64_t myId = GetSteamID();
									s_QuickMatch.electedHostSteamId = winner;
									s_QuickMatch.weAreElectedHost = (winner != 0 && winner == myId);
									s_QuickMatch.stageStartTime = now;

									if (s_QuickMatch.weAreElectedHost)
									{
										s_QuickMatch.stage = "hosting";
										s_QuickMatch.statusText = "Elected lowest-ping host - launching " + s_QuickMatch.defaultMap + "...";
										if (!s_QuickMatch.hostCallbackFired)
										{
											s_QuickMatch.hostCallbackFired = true;
											fireHostElected = true;
											electPlaylist = s_QuickMatch.playlist;
											electMap = s_QuickMatch.defaultMap;
										}
									}
									else if (winner != 0)
									{
										s_QuickMatch.stage = "electing";
										const std::string hostName = GetUserPersonaNameById(winner);
										s_QuickMatch.statusText = "Host selected (" + hostName + ") - waiting for server...";
									}
									else
									{
										s_QuickMatch.active = false;
										s_QuickMatch.stage = "idle";
										s_QuickMatch.statusText = "No eligible host in queue.";
									}
								}
							}
						}
						else if (!fireConnectTarget && s_QuickMatch.stage == "electing")
						{
							const int elapsed = static_cast<int>(
								std::chrono::duration_cast<std::chrono::seconds>(now - s_QuickMatch.stageStartTime).count());

							// Check if elected host left the queue lobby or timed out after 25s
							bool hostStillPresent = false;
							const int n = pMM->GetNumLobbyMembers(lid);
							for (int i = 0; i < n; ++i)
							{
								if (pMM->GetLobbyMemberByIndex(lid, i).ConvertToUint64() == s_QuickMatch.electedHostSteamId)
								{
									hostStillPresent = true;
									break;
								}
							}

							if (!hostStillPresent || elapsed > 25)
							{
								if (s_QuickMatch.electedHostSteamId != 0)
									s_QuickMatch.excludedHosts.insert(s_QuickMatch.electedHostSteamId);
								s_QuickMatch.electedHostSteamId = 0;
								s_QuickMatch.stage = "queuing";
								s_QuickMatch.readyReached = false;
								s_QuickMatch.stageStartTime = now;
								s_QuickMatch.statusText = "Elected host unavailable - re-selecting host...";
							}
						}
					}
				}
			}

			if (leaveQueueOnConnect != 0)
				pMM->LeaveLobby(CSteamID(leaveQueueOnConnect));

			if (fireConnectTarget && s_Callbacks.onQuickMatchConnectTarget)
			{
				s_Callbacks.onQuickMatchConnectTarget(connectTarget);
				return;
			}

			if (triggerLiveRescan)
			{
				const int partySize = std::max(1, static_cast<int>(BuildPartyStateSnapshot().members.size()));
				LaunchQuickMatchLiveServerScan(rescanToken, rescanPlaylist, partySize, false);
			}

			if (needSearchQueues && s_pCallbackHandler)
			{
				pMM->AddRequestLobbyListStringFilter("skyhook_queue", "1", k_ELobbyComparisonEqual);
				pMM->AddRequestLobbyListStringFilter("qm_playlist", queueSearchPlaylist.c_str(), k_ELobbyComparisonEqual);
				pMM->AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide);
				pMM->AddRequestLobbyListResultCountFilter(20);
				const SteamAPICall_t hCall = pMM->RequestLobbyList();
				if (hCall != k_uAPICallInvalid)
					s_pCallbackHandler->m_CallResultQuickMatchQueues.Set(hCall, s_pCallbackHandler.get(), &CSteamCallbackHandler::OnQuickMatchQueuesFound);
			}

			if (fireHostElected && s_Callbacks.onQuickMatchHostElected)
			{
				LogClientTransport("Quick Match elected local client as lowest-ping host for " + electPlaylist + " on " + electMap);
				s_Callbacks.onQuickMatchHostElected(electPlaylist, electMap);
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
		LeaveMatchLobby();
		LeaveParty();
		CancelQuickMatch();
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
		PumpQuickMatchMainThread();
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

		// If we are promoting after a host migration and already own the active Steam Match Lobby,
		// adopt it in-place instead of creating a second duplicate lobby in the server browser!
		const uint64_t joinedMatchId = s_uJoinedMatchLobbyId.load(std::memory_order_acquire);
		if (joinedMatchId != 0)
		{
			const CSteamID joinedSid(joinedMatchId);
			if (SteamMatchmaking()->GetLobbyOwner(joinedSid).ConvertToUint64() == GetSteamID())
			{
				s_uJoinedMatchLobbyId.store(0, std::memory_order_release);
				s_uHostedLobbyId.store(joinedMatchId, std::memory_order_release);
				s_CachedLobbyData.clear();
				s_LastLobbyVisibility = -1;
				s_LastLobbyJoinable = -1;
				ApplyLobbyData(joinedSid, info);
				SteamMatchmaking()->SetLobbyMemberData(joinedSid, "hm_can_host", "1");
				const std::string loc = GetLocalPingLocationString();
				if (!loc.empty())
					SteamMatchmaking()->SetLobbyMemberData(joinedSid, "hm_ping_loc", loc.c_str());
				LogClientTransport("Adopted existing Steam Match Lobby " + std::to_string(joinedMatchId) +
					" as hosted lobby for '" + info.name + "' (no duplicate listing)");
				return;
			}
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
		s_LastLobbyJoinable = -1;

		const uint64_t lobbyId = s_uHostedLobbyId.exchange(0, std::memory_order_acq_rel);
		if (lobbyId != 0 && SteamMatchmaking())
		{
			const CSteamID lobbySid(lobbyId);
			const uint64_t myId = GetSteamID();
			if (myId != 0 && SteamMatchmaking()->GetLobbyOwner(lobbySid).ConvertToUint64() == myId)
			{
				// Immediately hide the lobby from the server browser so it never lingers as a ghost
				// while remaining members transition or migrate. If a new host adopts this lobby,
				// ApplyLobbyData() flips "skyhook" back to "1" and clears "hm_departing".
				SteamMatchmaking()->SetLobbyData(lobbySid, "skyhook", "0");
				SteamMatchmaking()->SetLobbyData(lobbySid, "hm_departing", std::to_string(myId).c_str());
			}
			SteamMatchmaking()->LeaveLobby(lobbySid);
			LogClientTransport("Left hosted Steam Lobby " + std::to_string(lobbyId));
		}
#endif
	}

	uint64_t GetHostedLobbyID()
	{
		return s_uHostedLobbyId.load(std::memory_order_acquire);
	}

	bool JoinMatchLobby(uint64_t lobbyId)
	{
#ifndef USE_STEAMWORKS
		(void)lobbyId;
		return false;
#else
		if (!IsInitialized() || !SteamMatchmaking() || !s_pCallbackHandler || lobbyId == 0)
			return false;

		if (s_uHostedLobbyId.load(std::memory_order_acquire) == lobbyId)
			return true;

		const uint64_t cur = s_uJoinedMatchLobbyId.load(std::memory_order_acquire);
		if (cur == lobbyId)
			return true;

		if (cur != 0)
		{
			SteamMatchmaking()->LeaveLobby(CSteamID(cur));
			s_uJoinedMatchLobbyId.store(0, std::memory_order_release);
		}

		const SteamAPICall_t hCall = SteamMatchmaking()->JoinLobby(CSteamID(lobbyId));
		if (hCall == k_uAPICallInvalid)
			return false;

		s_pCallbackHandler->m_CallResultMatchLobbyEntered.Set(hCall, s_pCallbackHandler.get(), &CSteamCallbackHandler::OnMatchLobbyEntered);
		return true;
#endif
	}

	void LeaveMatchLobby()
	{
#ifdef USE_STEAMWORKS
		s_LastMatchLobbyMigrationSeq = 0;
		const uint64_t lid = s_uJoinedMatchLobbyId.exchange(0, std::memory_order_acq_rel);
		if (lid != 0 && lid != s_uHostedLobbyId.load(std::memory_order_acquire) && SteamMatchmaking())
		{
			const CSteamID lobbySid(lid);
			const uint64_t myId = GetSteamID();
			if (myId != 0 && SteamMatchmaking()->GetLobbyOwner(lobbySid).ConvertToUint64() == myId)
			{
				SteamMatchmaking()->SetLobbyData(lobbySid, "skyhook", "0");
			}
			SteamMatchmaking()->LeaveLobby(lobbySid);
			LogClientTransport("Left Steam Match Lobby " + std::to_string(lid));
		}
#endif
	}

	uint64_t GetJoinedMatchLobbyID()
	{
		const uint64_t joined = s_uJoinedMatchLobbyId.load(std::memory_order_acquire);
		return joined ? joined : s_uHostedLobbyId.load(std::memory_order_acquire);
	}

	void GetMatchLobbyMembers(std::vector<uint64_t>& outMembers)
	{
		outMembers.clear();
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamMatchmaking())
			return;

		const uint64_t lid = GetJoinedMatchLobbyID();
		if (lid == 0)
			return;

		const CSteamID sid(lid);
		const int count = SteamMatchmaking()->GetNumLobbyMembers(sid);
		outMembers.reserve(static_cast<size_t>(std::max(0, count)));
		for (int i = 0; i < count; ++i)
		{
			const CSteamID m = SteamMatchmaking()->GetLobbyMemberByIndex(sid, i);
			if (m.IsValid())
				outMembers.push_back(m.ConvertToUint64());
		}
#endif
	}

	std::string GetUserPersonaNameById(uint64_t steamId)
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamFriends() || steamId == 0)
			return std::to_string(steamId);

		if (steamId == GetSteamID())
			return GetPersonaName();

		const char* nm = SteamFriends()->GetFriendPersonaName(CSteamID(steamId));
		if (nm && nm[0] && std::strcmp(nm, "[unknown]") != 0)
			return std::string(nm);
#endif
		return std::to_string(steamId);
	}

	bool ElectMigrationHost(const std::unordered_set<uint64_t>& excludeIds, uint64_t& outWinnerId, std::string& outWinnerName)
	{
		outWinnerId = 0;
		outWinnerName.clear();
#ifndef USE_STEAMWORKS
		(void)excludeIds;
		return false;
#else
		ISteamMatchmaking* pMM = SteamMatchmaking();
		ISteamNetworkingUtils* pNetUtils = SteamNetworkingUtils();
		if (!IsInitialized() || !pMM)
			return false;

		const uint64_t lid = GetJoinedMatchLobbyID();
		if (lid == 0)
			return false;

		const CSteamID lobbySid(lid);
		const int n = pMM->GetNumLobbyMembers(lobbySid);
		if (n <= 0)
			return false;

		struct Candidate_t
		{
			uint64_t steamId = 0;
			bool canHost = true;
			bool hasLoc = false;
			SteamNetworkPingLocation_t loc{};
		};

		std::vector<Candidate_t> members;
		members.reserve(static_cast<size_t>(n));

		for (int i = 0; i < n; ++i)
		{
			const CSteamID mid = pMM->GetLobbyMemberByIndex(lobbySid, i);
			if (!mid.IsValid())
				continue;
			const uint64_t sid64 = mid.ConvertToUint64();
			if (excludeIds.find(sid64) != excludeIds.end())
				continue;

			Candidate_t c;
			c.steamId = sid64;
			const char* canHostStr = pMM->GetLobbyMemberData(lobbySid, mid, "hm_can_host");
			c.canHost = (!canHostStr || !canHostStr[0] || std::strcmp(canHostStr, "0") != 0);
			const char* locStr = pMM->GetLobbyMemberData(lobbySid, mid, "hm_ping_loc");
			if (pNetUtils && locStr && locStr[0])
				c.hasLoc = pNetUtils->ParsePingLocationString(locStr, c.loc);
			members.push_back(c);
		}

		if (members.empty())
			return false;

		uint64_t bestId = 0;
		double bestAvgPing = 1e9;

		for (const auto& cand : members)
		{
			if (!cand.canHost)
				continue;

			double totalPing = 0.0;
			int samples = 0;
			if (cand.hasLoc && pNetUtils)
			{
				for (const auto& peer : members)
				{
					if (peer.steamId == cand.steamId)
						continue;
					if (peer.hasLoc)
					{
						const int rtt = pNetUtils->EstimatePingTimeBetweenTwoLocations(cand.loc, peer.loc);
						totalPing += (rtt >= 0) ? static_cast<double>(rtt) : 120.0;
					}
					else
					{
						totalPing += 100.0;
					}
					samples++;
				}
			}
			else
			{
				totalPing = 200.0;
				samples = 1;
			}

			const double avgPing = (samples > 0) ? (totalPing / static_cast<double>(samples)) : 0.0;
			if (bestId == 0 || avgPing < bestAvgPing - 0.5 ||
				(std::abs(avgPing - bestAvgPing) <= 0.5 && cand.steamId < bestId))
			{
				bestAvgPing = avgPing;
				bestId = cand.steamId;
			}
		}

		if (bestId == 0)
			bestId = members.front().steamId;

		outWinnerId = bestId;
		outWinnerName = GetUserPersonaNameById(bestId);
		return outWinnerId != 0;
#endif
	}

	void NotifyMatchLobbyHostDeparting(uint64_t oldHostSteamId)
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamMatchmaking() || oldHostSteamId == 0)
			return;

		const uint64_t lid = s_uHostedLobbyId.load(std::memory_order_acquire);
		if (lid == 0)
			return;

		const CSteamID lobbySid(lid);
		if (SteamMatchmaking()->GetLobbyOwner(lobbySid).ConvertToUint64() == GetSteamID())
		{
			SteamMatchmaking()->SetLobbyData(lobbySid, "hm_departing", std::to_string(oldHostSteamId).c_str());
		}
#else
		(void)oldHostSteamId;
#endif
	}

	void PublishMatchLobbyMigratedHost(uint64_t newHostSteamId, const std::string& netKey, uint32_t seq, const std::string& map, const std::string& playlist, const std::string& serverName)
	{
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamMatchmaking() || newHostSteamId == 0)
			return;

		const uint64_t lid = GetJoinedMatchLobbyID();
		if (lid == 0)
			return;

		const CSteamID lobbySid(lid);
		if (SteamMatchmaking()->GetLobbyOwner(lobbySid).ConvertToUint64() == GetSteamID())
		{
			SteamMatchmaking()->SetLobbyData(lobbySid, "hm_departing", "");
			SteamMatchmaking()->SetLobbyData(lobbySid, "hm_new_host", std::to_string(newHostSteamId).c_str());
			SteamMatchmaking()->SetLobbyData(lobbySid, "hm_netkey", netKey.c_str());
			SteamMatchmaking()->SetLobbyData(lobbySid, "hm_seq", std::to_string(seq).c_str());
			SteamMatchmaking()->SetLobbyData(lobbySid, "hostSteamId", std::to_string(newHostSteamId).c_str());
			SteamMatchmaking()->SetLobbyData(lobbySid, "netKey", netKey.c_str());
			if (!map.empty()) SteamMatchmaking()->SetLobbyData(lobbySid, "map", map.c_str());
			if (!playlist.empty()) SteamMatchmaking()->SetLobbyData(lobbySid, "playlist", playlist.c_str());
			if (!serverName.empty()) SteamMatchmaking()->SetLobbyData(lobbySid, "name", serverName.c_str());
			s_LastMatchLobbyMigrationSeq = seq;
		}
#else
		(void)newHostSteamId; (void)netKey; (void)seq; (void)map; (void)playlist; (void)serverName;
#endif
	}

	bool OpenLobbyInviteDialog()
	{
#ifdef USE_STEAMWORKS
		const uint64_t partyId = s_uPartyLobbyId.load(std::memory_order_acquire);
		const uint64_t lobbyId = (partyId != 0) ? partyId : s_uHostedLobbyId.load(std::memory_order_acquire);
		if (lobbyId == 0 || !IsInitialized() || !SteamFriends())
			return false;

		SteamFriends()->ActivateGameOverlayInviteDialog(CSteamID(lobbyId));
		return true;
#else
		return false;
#endif
	}

	// =========================================================================
	// Pre-Game Party / Squad System (ISteamMatchmaking)
	// =========================================================================
	bool CreateParty(int maxMembers, bool friendsOnly)
	{
#ifndef USE_STEAMWORKS
		(void)maxMembers; (void)friendsOnly;
		return false;
#else
		if (!IsInitialized() || !SteamMatchmaking() || !s_pCallbackHandler)
			return false;

		if (s_uPartyLobbyId.load(std::memory_order_acquire) != 0)
			return true;

		if (s_bCreatingParty)
			return true;

		s_PartyMaxMembers = std::clamp(maxMembers, 2, 60);
		s_bPartyFriendsOnly = friendsOnly;
		const ELobbyType type = friendsOnly ? k_ELobbyTypeFriendsOnly : k_ELobbyTypePublic;
		const SteamAPICall_t hCall = SteamMatchmaking()->CreateLobby(type, s_PartyMaxMembers);
		if (hCall == k_uAPICallInvalid)
			return false;

		s_bCreatingParty = true;
		s_pCallbackHandler->m_CallResultPartyCreated.Set(hCall, s_pCallbackHandler.get(), &CSteamCallbackHandler::OnPartyCreated);
		return true;
#endif
	}

	bool JoinPartyLobby(uint64_t lobbyId)
	{
#ifndef USE_STEAMWORKS
		(void)lobbyId;
		return false;
#else
		if (!IsInitialized() || !SteamMatchmaking() || !s_pCallbackHandler || lobbyId == 0)
			return false;

		const uint64_t cur = s_uPartyLobbyId.load(std::memory_order_acquire);
		if (cur == lobbyId)
			return true;
		if (cur != 0)
			LeaveParty();

		const SteamAPICall_t hCall = SteamMatchmaking()->JoinLobby(CSteamID(lobbyId));
		if (hCall == k_uAPICallInvalid)
			return false;

		s_pCallbackHandler->m_CallResultPartyEntered.Set(hCall, s_pCallbackHandler.get(), &CSteamCallbackHandler::OnPartyEntered);
		return true;
#endif
	}

	void LeaveParty()
	{
#ifdef USE_STEAMWORKS
		const uint64_t lid = s_uPartyLobbyId.exchange(0, std::memory_order_acq_rel);
		s_bCreatingParty = false;
		s_LastPartyTargetSeq = 0;
		{
			std::lock_guard<std::mutex> lock(s_PartyMutex);
			s_PartyChatLog.clear();
		}
		if (lid != 0 && SteamMatchmaking())
		{
			SteamMatchmaking()->LeaveLobby(CSteamID(lid));
			LogClientTransport("Left Skyhook Party Lobby " + std::to_string(lid));
			EmitPartyUpdated();
		}
#endif
	}

	bool InviteFriendToParty(uint64_t friendSteamId)
	{
#ifndef USE_STEAMWORKS
		(void)friendSteamId;
		return false;
#else
		if (!IsInitialized() || !SteamMatchmaking() || friendSteamId == 0)
			return false;

		const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
		if (lid != 0)
		{
			return SteamMatchmaking()->InviteUserToLobby(CSteamID(lid), CSteamID(friendSteamId));
		}

		// Auto-create party lobby and send invite once created!
		s_PendingPartyInviteFriend = friendSteamId;
		return CreateParty(3, true);
#endif
	}

	bool OpenPartyInviteDialog()
	{
#ifndef USE_STEAMWORKS
		return false;
#else
		if (!IsInitialized() || !SteamFriends())
			return false;

		const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
		if (lid != 0)
		{
			SteamFriends()->ActivateGameOverlayInviteDialog(CSteamID(lid));
			return true;
		}

		s_bOpenPartyOverlayOnCreate = true;
		return CreateParty(3, true);
#endif
	}

	bool OpenUserProfileOverlay(uint64_t steamId)
	{
#ifndef USE_STEAMWORKS
		(void)steamId;
		return false;
#else
		if (!IsInitialized() || !SteamFriends() || steamId == 0)
			return false;
		SteamFriends()->ActivateGameOverlayToUser("steamid", CSteamID(steamId));
		return true;
#endif
	}

	bool OpenAddFriendOverlay(uint64_t steamId)
	{
#ifndef USE_STEAMWORKS
		(void)steamId;
		return false;
#else
		if (!IsInitialized() || !SteamFriends() || steamId == 0)
			return false;
		SteamFriends()->ActivateGameOverlayToUser("friendadd", CSteamID(steamId));
		return true;
#endif
	}

	void SetPartyMemberState(const std::string& legend, const std::string& skin, bool ready, int level, int kills, int wins, bool inMatch)
	{
#ifndef USE_STEAMWORKS
		(void)legend; (void)skin; (void)ready; (void)level; (void)kills; (void)wins; (void)inMatch;
#else
		{
			std::lock_guard<std::mutex> lock(s_PartyMutex);
			if (!legend.empty()) s_LocalPartyLegend = legend;
			if (!skin.empty()) s_LocalPartySkin = skin;
			s_LocalPartyReady = ready;
			if (level > 0) s_LocalPartyLevel = level;
			if (kills >= 0) s_LocalPartyKills = kills;
			if (wins >= 0) s_LocalPartyWins = wins;
			s_LocalPartyInMatch = inMatch;

			const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
			if (lid != 0)
				PushLocalPartyMemberDataLocked(CSteamID(lid));
		}
		EmitPartyUpdated();
#endif
	}

	void SetPartyMemberCosmetics(const std::string& legend, const std::string& skin)
	{
#ifndef USE_STEAMWORKS
		(void)legend; (void)skin;
#else
		bool changed = false;
		{
			std::lock_guard<std::mutex> lock(s_PartyMutex);
			if (!legend.empty() && s_LocalPartyLegend != legend)
			{
				s_LocalPartyLegend = legend;
				changed = true;
			}
			if (!skin.empty() && s_LocalPartySkin != skin)
			{
				s_LocalPartySkin = skin;
				changed = true;
			}

			if (changed)
			{
				const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
				if (lid != 0)
					PushLocalPartyMemberDataLocked(CSteamID(lid));
			}
		}
		if (changed)
			EmitPartyUpdated();
#endif
	}

	void SetPartyMemberStats(int level, int xp, int kills, int deaths, int wins, int damage, int matches)
	{
#ifndef USE_STEAMWORKS
		(void)level; (void)xp; (void)kills; (void)deaths; (void)wins; (void)damage; (void)matches;
#else
		bool changed = false;
		{
			std::lock_guard<std::mutex> lock(s_PartyMutex);
			if (level > 0 && s_LocalPartyLevel != level) { s_LocalPartyLevel = level; changed = true; }
			if (xp >= 0 && s_LocalPartyXP != xp) { s_LocalPartyXP = xp; changed = true; }
			if (kills >= 0 && s_LocalPartyKills != kills) { s_LocalPartyKills = kills; changed = true; }
			if (deaths >= 0 && s_LocalPartyDeaths != deaths) { s_LocalPartyDeaths = deaths; changed = true; }
			if (wins >= 0 && s_LocalPartyWins != wins) { s_LocalPartyWins = wins; changed = true; }
			if (damage >= 0 && s_LocalPartyDamage != damage) { s_LocalPartyDamage = damage; changed = true; }
			if (matches >= 0 && s_LocalPartyMatches != matches) { s_LocalPartyMatches = matches; changed = true; }

			if (changed)
			{
				const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
				if (lid != 0)
					PushLocalPartyMemberDataLocked(CSteamID(lid));
			}
		}
		if (changed)
			EmitPartyUpdated();
#endif
	}

	void SetPartyPlaylist(const std::string& playlist, const std::string& map)
	{
#ifndef USE_STEAMWORKS
		(void)playlist; (void)map;
#else
		{
			std::lock_guard<std::mutex> lock(s_PartyMutex);
			if (!playlist.empty()) s_PartyDesiredPlaylist = playlist;
			if (!map.empty()) s_PartyDesiredMap = map;
		}

		const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
		if (lid == 0 || !SteamMatchmaking())
			return;

		const CSteamID sid(lid);
		if (SteamMatchmaking()->GetLobbyOwner(sid).ConvertToUint64() != GetSteamID())
			return;

		if (!playlist.empty())
			SteamMatchmaking()->SetLobbyData(sid, "party_playlist", playlist.c_str());
		if (!map.empty())
			SteamMatchmaking()->SetLobbyData(sid, "party_map", map.c_str());
		EmitPartyUpdated();
#endif
	}

	void SetPartyStateString(const std::string& state)
	{
#ifndef USE_STEAMWORKS
		(void)state;
#else
		const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
		if (lid == 0 || !SteamMatchmaking())
			return;

		const CSteamID sid(lid);
		if (SteamMatchmaking()->GetLobbyOwner(sid).ConvertToUint64() != GetSteamID())
			return;

		SteamMatchmaking()->SetLobbyData(sid, "party_state", state.c_str());
		EmitPartyUpdated();
#endif
	}

	void SetPartyPrivacy(bool friendsOnly)
	{
#ifndef USE_STEAMWORKS
		(void)friendsOnly;
#else
		s_bPartyFriendsOnly = friendsOnly;
		const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
		if (lid == 0 || !SteamMatchmaking())
			return;

		const CSteamID sid(lid);
		if (SteamMatchmaking()->GetLobbyOwner(sid).ConvertToUint64() != GetSteamID())
			return;

		SteamMatchmaking()->SetLobbyType(sid, friendsOnly ? k_ELobbyTypeFriendsOnly : k_ELobbyTypePublic);
		SteamMatchmaking()->SetLobbyData(sid, "party_privacy", friendsOnly ? "friends" : "public");
		EmitPartyUpdated();
#endif
	}

	void SetPartyTargetMatch(const ServerListing_t& target)
	{
#ifndef USE_STEAMWORKS
		(void)target;
#else
		const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
		if (lid == 0 || !SteamMatchmaking())
			return;

		const CSteamID sid(lid);
		if (SteamMatchmaking()->GetLobbyOwner(sid).ConvertToUint64() != GetSteamID())
			return;

		const uint64_t seq = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
		s_LastPartyTargetSeq = seq;
		const std::string encoded = SerializeTargetServer(target, seq);
		SteamMatchmaking()->SetLobbyData(sid, "party_state", "launching");
		SteamMatchmaking()->SetLobbyData(sid, "party_target", encoded.c_str());
#endif
	}

	bool SendPartyChat(const std::string& message)
	{
#ifndef USE_STEAMWORKS
		(void)message;
		return false;
#else
		const uint64_t lid = s_uPartyLobbyId.load(std::memory_order_acquire);
		if (lid == 0 || !SteamMatchmaking() || message.empty())
			return false;

		return SteamMatchmaking()->SendLobbyChatMsg(CSteamID(lid), message.c_str(), static_cast<int>(message.size() + 1));
#endif
	}

	PartyState_t GetPartyState()
	{
#ifndef USE_STEAMWORKS
		return {};
#else
		return BuildPartyStateSnapshot();
#endif
	}

	// =========================================================================
	// Quick Match + Lowest-Ping Listen-Host Election
	// =========================================================================
	bool StartQuickMatch(const std::string& playlist, const std::string& defaultMap, bool canHost, int minPlayers, int maxPlayers, int waitSeconds)
	{
#ifndef USE_STEAMWORKS
		(void)playlist; (void)defaultMap; (void)canHost; (void)minPlayers; (void)maxPlayers; (void)waitSeconds;
		return false;
#else
		if (!IsInitialized() || !SteamMatchmaking() || !s_pCallbackHandler)
			return false;

		CancelQuickMatch();

		const std::string targetPlaylist = playlist.empty() ? std::string("survival") : playlist;
		const std::string targetMap = defaultMap.empty() ? std::string("mp_rr_desertlands_64k_x_64k") : defaultMap;
		const int partySize = std::max(1, static_cast<int>(BuildPartyStateSnapshot().members.size()));
		const int clampedMax = std::clamp(maxPlayers > 0 ? maxPlayers : 60, 1, 250);
		const int clampedMin = std::clamp(minPlayers > 0 ? minPlayers : 1, 1, clampedMax);

		uint64_t token = 0;
		{
			std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);
			s_QuickMatch.sessionToken++;
			token = s_QuickMatch.sessionToken;
			s_QuickMatch.active = true;
			s_QuickMatch.stage = "searching";
			s_QuickMatch.statusText = "Searching for " + targetPlaylist + " servers...";
			s_QuickMatch.playlist = targetPlaylist;
			s_QuickMatch.defaultMap = targetMap;
			s_QuickMatch.canHost = canHost;
			s_QuickMatch.minPlayers = clampedMin;
			s_QuickMatch.maxPlayers = clampedMax;
			s_QuickMatch.waitSeconds = std::clamp(waitSeconds, 2, 30);
			s_QuickMatch.queueLobbyId = 0;
			s_QuickMatch.searchingExistingServers = true;
			s_QuickMatch.needQueueSearchMainThread = false;
			s_QuickMatch.searchingQueueLobbies = false;
			s_QuickMatch.creatingQueueLobby = false;
			s_QuickMatch.hasPendingDirectConnect = false;
			s_QuickMatch.readyReached = false;
			s_QuickMatch.electedHostSteamId = 0;
			s_QuickMatch.weAreElectedHost = false;
			s_QuickMatch.hostCallbackFired = false;
			s_QuickMatch.excludedHosts.clear();
			s_QuickMatch.lastQueueTarget.clear();
			s_QuickMatch.stageStartTime = std::chrono::steady_clock::now();
			s_QuickMatch.lastLiveRescanTime = s_QuickMatch.stageStartTime;
		}

		SetPartyStateString("searching");

		// Search existing live Steam servers first; if none are open, PumpQuickMatchMainThread
		// safely enters/creates a shared Steam Queue Lobby on the main thread.
		LaunchQuickMatchLiveServerScan(token, targetPlaylist, partySize, true);
		return true;
#endif
	}

	void CancelQuickMatch()
	{
#ifdef USE_STEAMWORKS
		uint64_t leaveLid = 0;
		uint64_t pendingLeave = 0;
		{
			std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);
			s_QuickMatch.sessionToken++;
			leaveLid = s_QuickMatch.queueLobbyId;
			pendingLeave = s_QuickMatch.pendingLeaveQueueLobbyId;
			s_QuickMatch.active = false;
			s_QuickMatch.stage = "idle";
			s_QuickMatch.statusText.clear();
			s_QuickMatch.queueLobbyId = 0;
			s_QuickMatch.pendingLeaveQueueLobbyId = 0;
			s_QuickMatch.searchingExistingServers = false;
			s_QuickMatch.needQueueSearchMainThread = false;
			s_QuickMatch.searchingQueueLobbies = false;
			s_QuickMatch.creatingQueueLobby = false;
			s_QuickMatch.hasPendingDirectConnect = false;
			s_QuickMatch.readyReached = false;
			s_QuickMatch.electedHostSteamId = 0;
			s_QuickMatch.weAreElectedHost = false;
			s_QuickMatch.hostCallbackFired = false;
			s_QuickMatch.excludedHosts.clear();
		}
		if (leaveLid != 0 && SteamMatchmaking())
			SteamMatchmaking()->LeaveLobby(CSteamID(leaveLid));
		if (pendingLeave != 0 && pendingLeave != leaveLid && SteamMatchmaking())
			SteamMatchmaking()->LeaveLobby(CSteamID(pendingLeave));
		SetPartyStateString("idle");
#endif
	}

	void NotifyQuickMatchHostReady(const ServerListing_t& hostedListing)
	{
#ifndef USE_STEAMWORKS
		(void)hostedListing;
#else
		uint64_t qLid = 0;
		{
			std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);
			if (!s_QuickMatch.active || !s_QuickMatch.weAreElectedHost || s_QuickMatch.queueLobbyId == 0)
				return;
			qLid = s_QuickMatch.queueLobbyId;
			s_QuickMatch.active = false;
			s_QuickMatch.stage = "idle";
			s_QuickMatch.statusText = "Hosting match!";
			s_QuickMatch.queueLobbyId = 0;
			// Keep the queue lobby open for 3s so every waiting peer receives our member qm_target before we leave.
			s_QuickMatch.pendingLeaveQueueLobbyId = qLid;
			s_QuickMatch.pendingLeaveQueueAt = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		}

		if (qLid != 0 && SteamMatchmaking())
		{
			const CSteamID sid(qLid);
			const uint64_t seq = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
			const std::string encoded = SerializeTargetServer(hostedListing, seq);

			// ALWAYS publish via member data (works whether we are the Steam Lobby owner OR not!).
			SteamMatchmaking()->SetLobbyMemberData(sid, "qm_target", encoded.c_str());

			// If we also own the queue lobby, mark lobby-wide qm_target so new searchers skip this launched queue.
			if (SteamMatchmaking()->GetLobbyOwner(sid).ConvertToUint64() == GetSteamID())
			{
				SteamMatchmaking()->SetLobbyData(sid, "qm_target", encoded.c_str());
			}

			LogClientTransport("Published elected host target to Quick Match queue lobby " + std::to_string(qLid));
		}

		// Also notify our pre-game party members to follow us into the match!
		SetPartyTargetMatch(hostedListing);
#endif
	}

	QuickMatchState_t GetQuickMatchState()
	{
		QuickMatchState_t out;
#ifdef USE_STEAMWORKS
		std::lock_guard<std::mutex> lock(s_QuickMatch.mutex);
		out.active = s_QuickMatch.active;
		out.stage = s_QuickMatch.stage;
		out.statusText = s_QuickMatch.statusText;
		out.playlist = s_QuickMatch.playlist;
		out.map = s_QuickMatch.defaultMap;
		out.queueLobbyId = s_QuickMatch.queueLobbyId;
		out.minPlayers = s_QuickMatch.minPlayers;
		out.maxPlayers = s_QuickMatch.maxPlayers;
		out.electedHostSteamId = s_QuickMatch.electedHostSteamId;
		out.weAreElectedHost = s_QuickMatch.weAreElectedHost;
		if (s_QuickMatch.queueLobbyId != 0 && SteamMatchmaking())
		{
			out.queuedPlayers = SteamMatchmaking()->GetNumLobbyMembers(CSteamID(s_QuickMatch.queueLobbyId));
		}
		if (s_QuickMatch.stage == "queuing" && s_QuickMatch.readyReached)
		{
			const int countdownTotal = (s_QuickMatch.minPlayers == 1 && out.queuedPlayers == 1) ? 2 : s_QuickMatch.waitSeconds;
			const int elapsed = static_cast<int>(
				std::chrono::duration_cast<std::chrono::seconds>(
					std::chrono::steady_clock::now() - s_QuickMatch.readyStartTime).count());
			out.waitSecondsLeft = std::max(0, countdownTotal - elapsed);
		}
#endif
		return out;
	}

	// =========================================================================
	// Account-Synced Favorites & Server History (ISteamMatchmaking)
	// =========================================================================
	bool SetServerFavorite(const ServerListing_t& server, bool favorite)
	{
#ifndef USE_STEAMWORKS
		(void)server; (void)favorite;
		return false;
#else
		if (!IsInitialized() || !SteamMatchmaking())
			return false;

		uint32 ip = 0;
		uint16 connPort = 0;
		uint16 queryPort = 0;
		if (!PackFavoriteKey(server, ip, connPort, queryPort))
			return false;

		const uint32 appId = GetAppID();
		if (favorite)
		{
			const uint32 now = static_cast<uint32>(std::time(nullptr));
			SteamMatchmaking()->AddFavoriteGame(appId, ip, connPort, queryPort, k_unFavoriteFlagFavorite, now);
			return true;
		}
		return SteamMatchmaking()->RemoveFavoriteGame(appId, ip, connPort, queryPort, k_unFavoriteFlagFavorite);
#endif
	}

	bool RecordServerHistory(const ServerListing_t& server)
	{
#ifndef USE_STEAMWORKS
		(void)server;
		return false;
#else
		if (!IsInitialized() || !SteamMatchmaking())
			return false;

		uint32 ip = 0;
		uint16 connPort = 0;
		uint16 queryPort = 0;
		if (!PackFavoriteKey(server, ip, connPort, queryPort))
			return false;

		const uint32 now = static_cast<uint32>(std::time(nullptr));
		SteamMatchmaking()->AddFavoriteGame(GetAppID(), ip, connPort, queryPort, k_unFavoriteFlagHistory, now);
		return true;
#endif
	}

	std::vector<FavoriteServer_t> GetAccountFavoritesAndHistory()
	{
		std::vector<FavoriteServer_t> out;
#ifdef USE_STEAMWORKS
		if (!IsInitialized() || !SteamMatchmaking())
			return out;

		ISteamMatchmaking* pMM = SteamMatchmaking();
		const uint32 myAppId = GetAppID();
		const int count = pMM->GetFavoriteGameCount();
		out.reserve(static_cast<size_t>(std::max(0, count)));

		for (int i = 0; i < count; ++i)
		{
			AppId_t app = 0;
			uint32 ip = 0;
			uint16 connPort = 0;
			uint16 queryPort = 0;
			uint32 flags = 0;
			uint32 lastPlayed = 0;

			if (!pMM->GetFavoriteGame(i, &app, &ip, &connPort, &queryPort, &flags, &lastPlayed))
				continue;
			if (myAppId != 0 && app != myAppId)
				continue;

			FavoriteServer_t f;
			f.isFavorite = (flags & k_unFavoriteFlagFavorite) != 0;
			f.isHistory = (flags & k_unFavoriteFlagHistory) != 0;
			f.lastPlayedTimestamp = lastPlayed;

			uint64_t sid = 0;
			if (UnpackSteamIdFromFavorite(ip, connPort, queryPort, sid))
			{
				f.isSteamId = true;
				f.steamId = sid;
			}
			else
			{
				f.isSteamId = false;
				f.address = FormatIPv4HostOrder(ip);
				f.port = connPort;
				f.queryPort = queryPort;
			}
			out.push_back(std::move(f));
		}
#endif
		return out;
	}

	bool IsServerFavorite(const ServerListing_t& server)
	{
#ifndef USE_STEAMWORKS
		(void)server;
		return false;
#else
		if (!IsInitialized() || !SteamMatchmaking())
			return false;
		uint32 ip = 0; uint16 cp = 0; uint16 qp = 0;
		if (!PackFavoriteKey(server, ip, cp, qp))
			return false;
		const uint32 myAppId = GetAppID();
		const int count = SteamMatchmaking()->GetFavoriteGameCount();
		for (int i = 0; i < count; ++i)
		{
			AppId_t app = 0; uint32 eip = 0; uint16 ecp = 0; uint16 eqp = 0; uint32 flags = 0; uint32 ts = 0;
			if (SteamMatchmaking()->GetFavoriteGame(i, &app, &eip, &ecp, &eqp, &flags, &ts) &&
				(myAppId == 0 || app == myAppId) &&
				eip == ip && ecp == cp && eqp == qp &&
				(flags & k_unFavoriteFlagFavorite) != 0)
			{
				return true;
			}
		}
		return false;
#endif
	}

	bool IsServerInHistory(const ServerListing_t& server)
	{
		return GetServerLastPlayed(server) != 0;
	}

	uint32_t GetServerLastPlayed(const ServerListing_t& server)
	{
#ifndef USE_STEAMWORKS
		(void)server;
		return 0;
#else
		if (!IsInitialized() || !SteamMatchmaking())
			return 0;
		uint32 ip = 0; uint16 cp = 0; uint16 qp = 0;
		if (!PackFavoriteKey(server, ip, cp, qp))
			return 0;
		const uint32 myAppId = GetAppID();
		const int count = SteamMatchmaking()->GetFavoriteGameCount();
		for (int i = 0; i < count; ++i)
		{
			AppId_t app = 0; uint32 eip = 0; uint16 ecp = 0; uint16 eqp = 0; uint32 flags = 0; uint32 ts = 0;
			if (SteamMatchmaking()->GetFavoriteGame(i, &app, &eip, &ecp, &eqp, &flags, &ts) &&
				(myAppId == 0 || app == myAppId) &&
				eip == ip && ecp == cp && eqp == qp &&
				(flags & k_unFavoriteFlagHistory) != 0)
			{
				return ts;
			}
		}
		return 0;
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

	bool SendReliableP2PMessage(uint64_t remoteSteamId, int channel, const void* data, int length)
	{
#ifndef USE_STEAMWORKS
		(void)remoteSteamId; (void)channel; (void)data; (void)length;
		return false;
#else
		if (!data || length <= 0 || remoteSteamId == 0)
			return false;

		if (!s_bInitialized.load(std::memory_order_acquire) || !SteamNetworkingMessages())
			return false;

		{
			std::lock_guard<std::mutex> lock(s_PeerMutex);
			s_KnownOutboundPeers.insert(remoteSteamId);
		}

		SteamNetworkingIdentity identity;
		identity.Clear();
		identity.SetSteamID64(remoteSteamId);

		const int flags = k_nSteamNetworkingSend_Reliable | k_nSteamNetworkingSend_AutoRestartBrokenSession;
		const EResult res = SteamNetworkingMessages()->SendMessageToUser(identity, data, static_cast<uint32>(length), flags, channel);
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

	bool ReceiveReliableP2PMessage(int channel, uint64_t& outRemoteSteamId, std::vector<uint8_t>& outBuf)
	{
		outRemoteSteamId = 0;
		outBuf.clear();
#ifndef USE_STEAMWORKS
		(void)channel;
		return false;
#else
		if (!s_bInitialized.load(std::memory_order_acquire) || !SteamNetworkingMessages())
			return false;

		SteamNetworkingMessage_t* pMsg = nullptr;
		const int count = SteamNetworkingMessages()->ReceiveMessagesOnChannel(channel, &pMsg, 1);
		if (count <= 0 || !pMsg)
			return false;

		const uint64_t senderId = pMsg->m_identityPeer.GetSteamID64();
		const int size = pMsg->m_cbSize;
		bool ok = false;

		if (senderId != 0 && size > 0 && size <= 512 * 1024 && pMsg->m_pData)
		{
			outBuf.resize(static_cast<size_t>(size));
			std::memcpy(outBuf.data(), pMsg->m_pData, static_cast<size_t>(size));
			outRemoteSteamId = senderId;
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

	uint32_t GetServerRealTime()
	{
#ifdef USE_STEAMWORKS
		if (IsInitialized() && SteamUtils())
		{
			const uint32_t t = SteamUtils()->GetServerRealTime();
			if (t > 0)
				return t;
		}
#endif
		return static_cast<uint32_t>(std::time(nullptr));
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

		// Steam official party grouping keys so friends appear grouped in Steam overlay
		const uint64_t activePartyId = state.partyLobbyId != 0
			? state.partyLobbyId
			: s_uPartyLobbyId.load(std::memory_order_acquire);
		const PartyState_t partySnap = (activePartyId != 0) ? BuildPartyStateSnapshot() : PartyState_t{};
		const int pSize = partySnap.inParty ? static_cast<int>(partySnap.members.size()) : state.partySize;
		const int pMax = partySnap.inParty ? partySnap.maxMembers : state.partyMax;

		setRpIfChanged("sh_party_lobby", activePartyId != 0 ? std::to_string(activePartyId) : std::string());
		setRpIfChanged("sh_party_size", activePartyId != 0 ? std::to_string(pSize) : std::string());
		setRpIfChanged("sh_party_max", activePartyId != 0 ? std::to_string(pMax) : std::string());
		setRpIfChanged("steam_player_group", activePartyId != 0 ? ("skyhook_party_" + std::to_string(activePartyId)) : std::string());
		setRpIfChanged("steam_player_group_size", activePartyId != 0 ? std::to_string(pSize) : std::string());

		if (state.inServer)
		{
			std::string status = "Playing Skyhook";
			if (!state.playlist.empty() && !state.map.empty())
				status = "Playing " + state.playlist + " on " + state.map;
			else if (!state.map.empty())
				status = "Playing on " + state.map;
			else if (!state.serverName.empty())
				status = "In " + state.serverName;

			if (activePartyId != 0 && pSize > 1)
				status += " (" + std::to_string(pSize) + "/" + std::to_string(pMax) + ")";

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
			setRpIfChanged("connect", state.lobbyId != 0
				? ("+connect_lobby " + std::to_string(state.lobbyId))
				: (activePartyId != 0 ? ("+connect_lobby " + std::to_string(activePartyId)) : std::string()));
		}
		else
		{
			std::string status = "In Lobby";
			if (activePartyId != 0)
				status = "In Lobby · Squad (" + std::to_string(pSize) + "/" + std::to_string(pMax) + ")";
			setRpIfChanged("status", status);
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
			setRpIfChanged("connect", activePartyId != 0 ? ("+connect_lobby " + std::to_string(activePartyId)) : std::string());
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

			const std::string rpPartyLobby = getRp(friendId, "sh_party_lobby");
			if (!rpPartyLobby.empty())
			{
				info.partyLobbyId = std::strtoull(rpPartyLobby.c_str(), nullptr, 10);
				info.inParty = (info.partyLobbyId != 0);
				const std::string pSz = getRp(friendId, "sh_party_size");
				const std::string pMx = getRp(friendId, "sh_party_max");
				info.partySize = pSz.empty() ? 1 : std::atoi(pSz.c_str());
				info.partyMax = pMx.empty() ? 3 : std::atoi(pMx.c_str());
				info.canJoinParty = info.inParty && (info.partySize < info.partyMax);
			}
			else if (gameInfo.m_steamIDLobby.IsValid() && SteamMatchmaking())
			{
				const char* isPartyFlag = SteamMatchmaking()->GetLobbyData(gameInfo.m_steamIDLobby, "skyhook_party");
				if (isPartyFlag && std::strcmp(isPartyFlag, "1") == 0)
				{
					info.partyLobbyId = gameInfo.m_steamIDLobby.ConvertToUint64();
					info.inParty = true;
					info.partySize = SteamMatchmaking()->GetNumLobbyMembers(gameInfo.m_steamIDLobby);
					info.partyMax = std::max(3, SteamMatchmaking()->GetLobbyMemberLimit(gameInfo.m_steamIDLobby));
					info.canJoinParty = (info.partySize < info.partyMax);
				}
			}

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

			info.canJoin = (info.inServer && (info.lobbyId != 0 || !info.hostSteamId.empty() || (!info.address.empty() && info.port > 0)))
				|| info.canJoinParty;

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
		const char* isParty = SteamMatchmaking()->GetLobbyData(sid, "skyhook_party");
		if (isParty && std::strcmp(isParty, "1") == 0)
		{
			return JoinPartyLobby(lobbyId);
		}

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
