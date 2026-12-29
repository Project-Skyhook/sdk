//=============================================================================//
// 
// Purpose: Steam server list manager (Steam Lobbies + Steam Server Browser)
// 
//-----------------------------------------------------------------------------
//
//=============================================================================//

#include "core/stdafx.h"
#include "tier0/threadtools.h"
#include "tier0/frametask.h"
#include "tier1/cvar.h"
#include "tier2/cryptutils.h"
#include "engine/cmd.h"
#include "engine/net.h"
#include "engine/host_state.h"
#include "engine/cmodel_bsp.h"
#include "engine/server/server.h"
#include "rtech/playlists/playlists.h"
#include "listmanager.h"
#include "hostmigration.h"
#include <ebisusdk/EbisuSDK.h>
#include <steamsdk/steamplatform.h>
#include <misc/ImGuiNotify.hpp>

static ConVar cl_onlineAuthEnable("cl_onlineAuthEnable", "1", FCVAR_RELEASE, "Enables the client-side Steam authentication system");

static ConVar cl_onlineAuthToken("cl_onlineAuthToken", "", FCVAR_USERINFO | FCVAR_DONTRECORD | FCVAR_SERVER_CANNOT_QUERY | FCVAR_PLATFORM_SYSTEM, "The client's Steam authentication ticket (part 1)");
static ConVar cl_onlineAuthTokenSignature1("cl_onlineAuthTokenSignature1", "", FCVAR_USERINFO | FCVAR_DONTRECORD | FCVAR_SERVER_CANNOT_QUERY | FCVAR_PLATFORM_SYSTEM, "The client's Steam authentication ticket (part 2)", false, 0.f, false, 0.f, "Primary");
static ConVar cl_onlineAuthTokenSignature2("cl_onlineAuthTokenSignature2", "", FCVAR_USERINFO | FCVAR_DONTRECORD | FCVAR_SERVER_CANNOT_QUERY | FCVAR_PLATFORM_SYSTEM, "The client's Steam authentication ticket (part 3)", false, 0.f, false, 0.f, "Secondary");
static ConVar cl_party_id("cl_party_id", "", FCVAR_USERINFO | FCVAR_DONTRECORD | FCVAR_RELEASE, "Active Steam Party Lobby ID so servers place squadmates on the same team");

static SteamPlatform::ServerListing_t ToSteamListing(const NetGameServer_t& s)
{
    SteamPlatform::ServerListing_t out;
    out.serverId = s.serverId;
    out.name = s.name;
    out.description = s.description;
    out.map = s.map;
    out.playlist = s.playlist;
    out.version = s.versionId;
    out.transport = s.transport;
    out.steamId = s.steamId;
    out.address = s.address;
    out.port = s.port;
    out.netKey = s.netKey;
    out.checksum = s.checksum;
    out.numPlayers = s.numPlayers;
    out.maxPlayers = s.maxPlayers;
    out.ping = s.ping;
    out.pingLocation = s.pingLocation;
    out.region = s.region;
    out.tickRate = s.tickRate;
    out.hidden = s.hidden;
    return out;
}

static NetGameServer_t ConvertSteamListing(const SteamPlatform::ServerListing_t& s)
{
    NetGameServer_t out;
    out.name = s.name;
    out.description = s.description;
    out.hidden = s.hidden;
    out.map = s.map;
    out.playlist = s.playlist;
    out.address = s.address;
    out.port = s.port;
    out.netKey = s.netKey;
    out.serverId = s.serverId;
    out.checksum = s.checksum;
    out.versionId = s.version;
    out.numPlayers = s.numPlayers;
    out.maxPlayers = s.maxPlayers;
    out.transport = s.transport;
    out.steamId = s.steamId;
    out.pingLocation = s.pingLocation;
    out.region = s.region;
    out.tickRate = s.tickRate;
    out.ping = (s.ping >= 0) ? s.ping : SteamPlatform::EstimatePingFromLocationString(s.pingLocation);
    return out;
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
CServerListManager::CServerListManager(void)
    : m_bHasJoinedServer(false)
{
}

void CServerListManager::SetJoinedServerPresence(const NetGameServer_t& server) const
{
    AUTO_LOCK(m_Mutex);
    m_JoinedServer = server;
    m_bHasJoinedServer = true;
}

void CServerListManager::ClearJoinedServerPresence(void) const
{
    AUTO_LOCK(m_Mutex);
    m_bHasJoinedServer = false;
    m_JoinedServer = {};
}

bool CServerListManager::GetJoinedServerPresence(NetGameServer_t& outServer) const
{
    AUTO_LOCK(m_Mutex);
    if (!m_bHasJoinedServer)
        return false;
    outServer = m_JoinedServer;
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: get server list directly from Steam (Lobbies + Dedicated Servers)
// Input  : &outMessage - 
//          &numServers - 
// Output : true on success, false otherwise
//-----------------------------------------------------------------------------
bool CServerListManager::RefreshServerList(string& outMessage, size_t& numServers)
{
    ClearServerList();
    outMessage.clear();
    numServers = 0;

    if (!IsSteamInitialized())
    {
        outMessage = "Steam is not initialized (start Steam to browse servers)";
        return false;
    }

    std::vector<SteamPlatform::ServerListing_t> steamServers;
    std::string steamErr;
    if (!SteamPlatform::QuerySteamServerList(SteamPlatform::GetAppID(), SDK_VERSION, steamServers, steamErr))
    {
        outMessage = steamErr.empty() ? "Steam server list query failed" : steamErr;
        return false;
    }

    vector<NetGameServer_t> serverList;
    serverList.reserve(steamServers.size());
    for (const auto& s : steamServers)
    {
        serverList.push_back(ConvertSteamListing(s));
    }

    AUTO_LOCK(m_Mutex);
    m_vServerList = std::move(serverList);

    numServers = m_vServerList.size();
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: clears the server list
//-----------------------------------------------------------------------------
void CServerListManager::ClearServerList(void)
{
    AUTO_LOCK(m_Mutex);
    m_vServerList.clear();
}

//-----------------------------------------------------------------------------
// Purpose: connects to specified server
// Input  : &svIp - 
//          nPort - 
//          &svNetKey - 
//-----------------------------------------------------------------------------
void CServerListManager::ConnectToServer(const string& svIp, const int nPort, const string& svNetKey) const
{
    if (!ThreadInMainThread())
    {
        g_TaskQueue.Dispatch([this, svIp, nPort, svNetKey]()
            {
                this->ConnectToServer(svIp, nPort, svNetKey);
            }, 0);
        return;
    }

    if (!svNetKey.empty())
    {
        NET_SetKey(svNetKey);
    }

    const string command = Format("%s \"[%s]:%i\"", "connect", svIp.c_str(), nPort);
    Cbuf_AddText(Cbuf_GetCurrentPlayer(), command.c_str(), cmd_source_t::kCommandSrcCode);
}

//-----------------------------------------------------------------------------
// Purpose: connects to specified server
// Input  : &svServer - 
//          &svNetKey - 
//-----------------------------------------------------------------------------
void CServerListManager::ConnectToServer(const string& svServer, const string& svNetKey) const
{
    if (!ThreadInMainThread())
    {
        g_TaskQueue.Dispatch([this, svServer, svNetKey]()
            {
                this->ConnectToServer(svServer, svNetKey);
            }, 0);
        return;
    }

    if (!svNetKey.empty())
    {
        NET_SetKey(svNetKey);
    }

    const string command = Format("%s \"%s\"", "connect", svServer.c_str()).c_str();
    Cbuf_AddText(Cbuf_GetCurrentPlayer(), command.c_str(), cmd_source_t::kCommandSrcCode);
}

//-----------------------------------------------------------------------------
// Purpose: obtains a native Steam session ticket (GetAuthSessionTicket) and
//          packs it with a "STEAM:" prefix into the userinfo auth ConVars
//-----------------------------------------------------------------------------
bool ServerList_SetSteamSessionTicketCVars(uint64_t targetSteamId)
{
    if (!cl_onlineAuthEnable.GetBool())
    {
        cl_onlineAuthToken.SetValue("");
        cl_onlineAuthTokenSignature1.SetValue("");
        cl_onlineAuthTokenSignature2.SetValue("");
        return true;
    }

    if (!IsSteamInitialized())
    {
        Warning(eDLL_T::CLIENT, "ServerList_SetSteamSessionTicketCVars: Steam is not initialized\n");
        return false;
    }

    std::vector<uint8_t> ticketBytes;
    if (!SteamPlatform::GetAuthSessionTicketBytes(targetSteamId, ticketBytes) || ticketBytes.empty())
    {
        Warning(eDLL_T::CLIENT, "ServerList_SetSteamSessionTicketCVars: GetAuthSessionTicket failed\n");
        return false;
    }

    const string rawStr(reinterpret_cast<const char*>(ticketBytes.data()), ticketBytes.size());
    const string payload = "STEAM:" + Base64Encode(rawStr);

    // Each Source userinfo ConVar is capped at 255 chars; split cleanly across 3 slots (<= 744 chars).
    constexpr size_t kChunkLen = 248;
    const string part0 = payload.substr(0, Min(kChunkLen, payload.size()));
    const string part1 = (payload.size() > kChunkLen)
        ? payload.substr(kChunkLen, Min(kChunkLen, payload.size() - kChunkLen))
        : "";
    const string part2 = (payload.size() > kChunkLen * 2)
        ? payload.substr(kChunkLen * 2, Min(kChunkLen, payload.size() - kChunkLen * 2))
        : "";

    cl_onlineAuthToken.SetValue(part0.c_str());
    cl_onlineAuthTokenSignature1.SetValue(part1.c_str());
    cl_onlineAuthTokenSignature2.SetValue(part2.c_str());
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: connects to a Steam-discovered server (Lobby or Dedicated) directly
//-----------------------------------------------------------------------------
static bool IsUnroutableDirectAddress(const string& rawAddr)
{
    if (rawAddr.empty())
        return true;

    string ip = rawAddr;
    while (!ip.empty() && (ip.front() == '[' || ip.front() == ' '))
        ip.erase(ip.begin());
    while (!ip.empty() && (ip.back() == ']' || ip.back() == ' '))
        ip.pop_back();

    if (ip.empty())
        return true;

    return V_strnicmp(ip.c_str(), "fe80:", 5) == 0 ||
        V_strnicmp(ip.c_str(), "169.254.", 8) == 0 ||
        V_stricmp(ip.c_str(), "0.0.0.0") == 0 ||
        V_stricmp(ip.c_str(), "::") == 0;
}

static void ConnectToResolvedSteamListing(const CServerListManager* self, const NetGameServer_t& server)
{
    if (!server.map.empty()
        && V_stricmp(server.map.c_str(), "mp_lobby") != 0
        && !Mod_IsMapInstalled(server.map.c_str()))
    {
        Warning(eDLL_T::CLIENT, "ConnectToServer: Blocked joining '%s' because map '%s' is not installed.\n",
            server.name.c_str(), server.map.c_str());
        ImGui::InsertNotification({ ImGuiToastType::Error, 6000,
            "Cannot join '%s' — missing map '%s'.\nEnable it in Skyhook Launcher -> Settings -> Game Files -> Optional Maps.",
            server.name.c_str(), server.map.c_str() });
        return;
    }

    uint64_t matchLobbyId = 0;
    if (server.serverId.rfind("steam_lobby:", 0) == 0)
    {
        matchLobbyId = strtoull(server.serverId.c_str() + 12, nullptr, 10);
    }

    uint64_t targetSteamId = 0;
    if (!server.steamId.empty())
    {
        targetSteamId = strtoull(server.steamId.c_str(), nullptr, 10);
    }

    const bool hasRoutableDirectAddr = !IsUnroutableDirectAddress(server.address) && server.port > 0;

    // If this is a Steam Match Lobby whose hostSteamId wasn't resolved yet, fetch fresh lobby metadata
    // instead of falling back to an unroutable direct UDP address.
    if (targetSteamId == 0 && matchLobbyId != 0 && cl_steam_transport.GetBool() && IsSteamInitialized() && !hasRoutableDirectAddr)
    {
        Msg(eDLL_T::CLIENT, "ConnectToServer: Resolving Steam Match Lobby %llu metadata before connecting...\n",
            static_cast<unsigned long long>(matchLobbyId));
        SteamPlatform::JoinLobbyById(matchLobbyId);
        return;
    }

    const bool preferSteamForUnroutableLobby = (matchLobbyId != 0 && !hasRoutableDirectAddr);
    const bool useSteamTransport =
        (server.transport == "steam" || server.transport.empty() || preferSteamForUnroutableLobby) &&
        cl_steam_transport.GetBool() &&
        targetSteamId != 0;

    string targetAddr;
    int targetPort = 0;

    if (useSteamTransport)
    {
        if (!IsSteamInitialized())
        {
            Error(eDLL_T::CLIENT, NO_ERROR, "ConnectToServer: Steam must be running to connect over Steam SDR\n");
            ImGui::InsertNotification({ ImGuiToastType::Error, 5000, "Failed to connect!\nSteam is not running." });
            return;
        }
        targetAddr = SteamPlatform::FormatSteamVirtualIPv6(targetSteamId);
        targetPort = SteamPlatform::kSteamVirtualServerPort;
    }
    else if (hasRoutableDirectAddr)
    {
        targetAddr = server.address;
        targetPort = server.port;
    }
    else
    {
        Error(eDLL_T::CLIENT, NO_ERROR, "ConnectToServer: Server '%s' has no reachable address (transport='%s', steamId='%s', addr='%s:%i')\n",
            server.name.c_str(), server.transport.c_str(), server.steamId.c_str(), server.address.c_str(), server.port);
        ImGui::InsertNotification({ ImGuiToastType::Error, 5000, "Failed to connect!\nHost has no reachable Steam SDR or public IP address." });
        return;
    }

    if (cl_onlineAuthEnable.GetBool() && IsSteamInitialized())
    {
        ServerList_SetSteamSessionTicketCVars(targetSteamId);
    }

    // Record into Steam account-synced Server History and pull party members if we are leader.
    if (IsSteamInitialized())
    {
        const SteamPlatform::ServerListing_t steamEntry = ToSteamListing(server);
        SteamPlatform::RecordServerHistory(steamEntry);

        const SteamPlatform::PartyState_t party = SteamPlatform::GetPartyState();
        if (party.inParty)
        {
            cl_party_id.SetValue(party.partyId.c_str());
            if (party.isLeader && party.members.size() > 1)
            {
                SteamPlatform::SetPartyTargetMatch(steamEntry);
            }
        }
    }

    if (useSteamTransport)
    {
        Msg(eDLL_T::CLIENT, "Connecting to '%s' via Steam SDR ([%s]:%i)...\n",
            server.name.c_str(),
            targetAddr.c_str(),
            targetPort);
    }
    else
    {
        Msg(eDLL_T::CLIENT, "Connecting to '%s' via Direct UDP ([%s]:%i, transport='%s', steamId='%s')...\n",
            server.name.c_str(),
            targetAddr.c_str(),
            targetPort,
            server.transport.c_str(),
            server.steamId.c_str());
    }

    self->SetJoinedServerPresence(server);

    // Track listen-hosted Steam matches & auto-join the Match Lobby for Live Host Migration.
    const bool isDedicated = (server.serverId.rfind("steam_gs:", 0) == 0) || (server.serverId.rfind("steam_udp:", 0) == 0);
    g_HostMigration.OnClientJoinedMatch(server.map, server.playlist, targetSteamId, matchLobbyId, server.netKey, server.name, isDedicated);

    self->ConnectToServer(targetAddr, targetPort, server.netKey);
}

void CServerListManager::ConnectToSteamServer(const SteamPlatform::ServerListing_t& server) const
{
    const NetGameServer_t converted = ConvertSteamListing(server);
    if (!ThreadInMainThread())
    {
        g_TaskQueue.Dispatch([this, converted]()
            {
                ConnectToResolvedSteamListing(this, converted);
            }, 0);
        return;
    }
    ConnectToResolvedSteamListing(this, converted);
}

void CServerListManager::ConnectToServerById(string svId) const
{
    NetGameServer_t found;
    bool hasFound = false;
    {
        AUTO_LOCK(m_Mutex);
        for (const auto& s : m_vServerList)
        {
            if (s.serverId == svId)
            {
                found = s;
                hasFound = true;
                break;
            }
        }
    }

    if (!hasFound)
    {
        Error(eDLL_T::CLIENT, NO_ERROR, "ConnectToServerById: Steam server '%s' no longer in list\n", svId.c_str());
        ImGui::InsertNotification({ ImGuiToastType::Error, 5000, "Server not found; refresh the server list." });
        return;
    }

    if (!found.map.empty()
        && V_stricmp(found.map.c_str(), "mp_lobby") != 0
        && !Mod_IsMapInstalled(found.map.c_str()))
    {
        ImGui::InsertNotification({ ImGuiToastType::Error, 6000,
            "Cannot join '%s' — missing map '%s'.\nEnable it in Skyhook Launcher -> Settings -> Game Files -> Optional Maps.",
            found.name.c_str(), found.map.c_str() });
        return;
    }

    ImGui::InsertNotification({ ImGuiToastType::Info, 3000, "Connecting..." });

    if (!ThreadInMainThread())
    {
        g_TaskQueue.Dispatch([this, found = std::move(found)]()
            {
                ConnectToResolvedSteamListing(this, found);
            }, 0);
    }
    else
    {
        ConnectToResolvedSteamListing(this, found);
    }
}

void CServerListManager::ConnectToFriend(const SteamPlatform::FriendInfo_t& friendInfo) const
{
    // If friend is in mp_lobby with a joinable Steam Party, join their pre-game squad!
    if (!friendInfo.inServer && friendInfo.canJoinParty && friendInfo.partyLobbyId != 0)
    {
        ImGui::InsertNotification({ ImGuiToastType::Info, 3000, "Joining %s's party...", friendInfo.personaName.c_str() });
        SteamPlatform::JoinPartyLobby(friendInfo.partyLobbyId);
        return;
    }

    if (!friendInfo.inServer || !friendInfo.canJoin)
    {
        ImGui::InsertNotification({ ImGuiToastType::Warning, 3500, "%s is not currently in a joinable server or party.", friendInfo.personaName.c_str() });
        return;
    }

    ImGui::InsertNotification({ ImGuiToastType::Info, 3000, "Joining %s...", friendInfo.personaName.c_str() });

    // 1. Prefer matching server from the active server list (has complete metadata & netKey).
    NetGameServer_t resolved;
    bool foundInList = false;
    {
        AUTO_LOCK(m_Mutex);
        const std::string friendLobbyServerId = friendInfo.lobbyId != 0
            ? ("steam_lobby:" + std::to_string(friendInfo.lobbyId))
            : std::string();

        for (const auto& s : m_vServerList)
        {
            const bool matchId = !friendInfo.serverId.empty() && s.serverId == friendInfo.serverId;
            const bool matchLobby = !friendLobbyServerId.empty() && s.serverId == friendLobbyServerId;
            const bool matchHost = !friendInfo.hostSteamId.empty() && s.steamId == friendInfo.hostSteamId;
            const bool matchAddr = !friendInfo.address.empty() && friendInfo.port > 0 &&
                s.address == friendInfo.address && s.port == friendInfo.port;

            if (matchId || matchLobby || matchHost || matchAddr)
            {
                resolved = s;
                foundInList = true;
                break;
            }
        }
    }

    // 2. Otherwise build directly from the friend's Steam Rich Presence / Lobby metadata.
    if (!foundInList)
    {
        if (friendInfo.hostSteamId.empty() && friendInfo.address.empty() && friendInfo.lobbyId != 0)
        {
            SteamPlatform::JoinLobbyById(friendInfo.lobbyId);
            return;
        }

        resolved.serverId = !friendInfo.serverId.empty()
            ? friendInfo.serverId
            : (friendInfo.lobbyId != 0
                ? ("steam_lobby:" + std::to_string(friendInfo.lobbyId))
                : ("steam_gs:" + friendInfo.hostSteamId));
        resolved.name = !friendInfo.serverName.empty() ? friendInfo.serverName : (friendInfo.personaName + "'s Match");
        resolved.map = friendInfo.map;
        resolved.playlist = friendInfo.playlist;
        resolved.steamId = friendInfo.hostSteamId;
        resolved.address = friendInfo.address;
        resolved.port = friendInfo.port;
        resolved.netKey = friendInfo.netKey;
        resolved.transport = !friendInfo.transport.empty() ? friendInfo.transport : (!friendInfo.hostSteamId.empty() ? "steam" : "udp");
    }

    if (!ThreadInMainThread())
    {
        g_TaskQueue.Dispatch([this, resolved = std::move(resolved)]()
            {
                ConnectToResolvedSteamListing(this, resolved);
            }, 0);
    }
    else
    {
        ConnectToResolvedSteamListing(this, resolved);
    }
}

CServerListManager g_ServerListManager;
