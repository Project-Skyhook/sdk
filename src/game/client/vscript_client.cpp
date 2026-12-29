//=============================================================================//
// 
// Purpose: Expose native code to VScript API
// 
//-----------------------------------------------------------------------------
// 
// Read the documentation in 'game/shared/vscript_shared.cpp' before modifying
// existing code or adding new code!
// 
// To create client script bindings:
// - use the DEFINE_CLIENT_SCRIPTFUNC_NAMED() macro.
// - prefix your function with "ClientScript_" i.e.: "ClientScript_GetVersion".
// 
// To create ui script bindings:
// - use the DEFINE_UI_SCRIPTFUNC_NAMED() macro.
// - prefix your function with "UIScript_" i.e.: "UIScript_GetVersion".
// 
//=============================================================================//

#include "core/stdafx.h"
#include "tier0/frametask.h"
#include "tier1/keyvalues.h"
#include "engine/cmodel_bsp.h"
#include "engine/host_state.h"
#include "engine/debugoverlay.h"
#include "pluginsystem/pluginsystem.h"
#include "networksystem/pylon.h"
#include "networksystem/listmanager.h"
#include "networksystem/hostmanager.h"
#include "networksystem/statsclient.h"
#include "networksystem/hostmigration.h"
#include "rtech/playlists/playlists.h"
#include "steamsdk/steamplatform.h"
#include "ebisusdk/EbisuSDK.h"

#include "vscript/vscript.h"
#include "vscript/languages/squirrel_re/include/sqvm.h"

#include "game/shared/vscript_gamedll_defs.h"

#include "game/shared/vscript_shared.h"
#include "game/shared/vscript_debug_overlay_shared.h"

#include "vscript_client.h"
#include "arenas/cl_arenas.h"
#include "game/shared/arenas/akimbo/akimbo.h"
#include "chain_heal.h"

/*
=====================
SQVM_ClientScript_f

  Executes input on the
  VM in CLIENT context.
=====================
*/
static void SQVM_ClientScript_f(const CCommand& args)
{
    if (args.ArgC() >= 2)
    {
        Script_Execute(args.ArgS(), SQCONTEXT::CLIENT);
    }
}

/*
=====================
SQVM_UIScript_f

  Executes input on the
  VM in UI context.
=====================
*/
static void SQVM_UIScript_f(const CCommand& args)
{
    if (args.ArgC() >= 2)
    {
        Script_Execute(args.ArgS(), SQCONTEXT::UI);
    }
}

static ConCommand script_client("script_client", SQVM_ClientScript_f, "Run input code as CLIENT script on the VM", FCVAR_DEVELOPMENTONLY | FCVAR_CLIENTDLL | FCVAR_CHEAT);
static ConCommand script_ui("script_ui", SQVM_UIScript_f, "Run input code as UI script on the VM", FCVAR_DEVELOPMENTONLY | FCVAR_CLIENTDLL | FCVAR_CHEAT);

static std::vector<SteamPlatform::FriendInfo_t> s_uiFriends;
static bool s_usingTestFriends = false;

static bool Script_FriendMatchesServer(const SteamPlatform::FriendInfo_t& f, const NetGameServer_t& s)
{
    if (!f.inServer)
        return false;

    if (!f.serverId.empty() && !s.serverId.empty() && f.serverId == s.serverId)
        return true;

    if (f.lobbyId != 0 && !s.serverId.empty())
    {
        char lobbyKey[48];
        V_snprintf(lobbyKey, sizeof(lobbyKey), "steam_lobby:%llu", static_cast<unsigned long long>(f.lobbyId));
        if (s.serverId == lobbyKey)
            return true;
    }

    if (!f.hostSteamId.empty() && !s.steamId.empty() && f.hostSteamId == s.steamId)
        return true;

    if (!f.address.empty() && f.port > 0 && !s.address.empty() && s.port == f.port && f.address == s.address)
        return true;

    return false;
}

/*
=====================
SB_FillTestServers_f

  Populates the server browser with realistic test servers
  for UI testing (pagination, filtering, selection, details).
  Usage: sb_fill_test [count]   (default 28; 0 clears list)
=====================
*/
static void SB_FillTestServers_f(const CCommand& args)
{
    int count = 28;
    if (args.ArgC() >= 2)
    {
        count = atoi(args.Arg(1));
        if (count < 0) count = 0;
        if (count > 200) count = 200;
    }

    struct TestServerTemplate_t
    {
        const char* name;
        const char* map;
        const char* playlist;
        const char* desc;
        int curPlayers;
        int maxPlayers;
        int ping;
        const char* region;
        int tickRate;
    };

    static const TestServerTemplate_t kTemplates[] = {
        { "[NA-EAST] SKYHOOK S3 | MELTDOWN 24/7",     "mp_rr_desertlands_64k_x_64k",    "survival",            "Classic Season 3 World's Edge Trios. Fast rings, 60Hz tick, active moderation.", 58, 60,  18, "NA-EAST", 60 },
        { "[EU-WEST] APEX LEGENDS RANKED SERIES 2",  "mp_rr_desertlands_64k_x_64k",    "ranked",              "Competitive Ranked Series 2 on World's Edge. Full squads recommended.",          54, 60,  84, "EU-WEST", 60 },
        { "[NA-WEST] KINGS CANYON S2 CLASSIC",       "mp_rr_canyonlands_mu1",          "survival",            "Return to Season 2 Kings Canyon! Repulsor destroyed, Leviathans on the island.", 47, 60,  46, "NA-WEST", 60 },
        { "[NA-EAST] SHADOWFALL AFTER DARK",         "mp_rr_canyonlands_mu1_night",    "FallLTM",             "Fight or Fright Shadowfall LTM! Outlast the shadows and reach the evac ship.",   32, 35,  22, "NA-EAST", 20 },
        { "[EU-CENT] DUOS // MIRAGE VOYAGE",         "mp_rr_desertlands_64k_x_64k_tt", "duos",                "Season 3 Holo-Day Bash Mirage Voyage! Party boat active, Duos ruleset.",         42, 60,  96, "EU-CENT", 60 },
        { "[NA-CENT] SOLOS IRON CROWN",              "mp_rr_canyonlands_64k_x_64k",    "survival_solos",      "Pure 1v59 Solos on OG Season 1 Kings Canyon. No teaming, fast loot pools.",      49, 60,  31, "NA-CENT", 60 },
        { "[NA-EAST] SHOTGUNS & SNIPERS LTM",        "mp_rr_desertlands_64k_x_64k",    "armed_and_dangerous", "Armed & Dangerous: Peacekeeper, Mastiff, Kraber & Longbow only. Low armor.",     36, 60,  19, "NA-EAST", 20 },
        { "[AP-EAST] TOKYO SKYHOOK TRIOS",           "mp_rr_desertlands_64k_x_64k",    "survival",            "Low-latency Tokyo server running Season 3 Meltdown Trios. Welcome all players!", 60, 60, 148, "AP-EAST", 60 },
        { "[EU-WEST] WORLD'S EDGE AFTER DARK",       "mp_rr_desertlands_64k_x_64k_nx", "wead",                "Nighttime World's Edge with glowing lava fissures and boosted digital threats.", 29, 60,  88, "EU-WEST", 20 },
        { "[NA-WEST] FIRING RANGE 1V1 HUB",          "mp_rr_canyonlands_staging",      "survival_firingrange","Open Firing Range for 1v1 duels, movement practice, and weapon testing.",        14, 20,  42, "NA-WEST", 60 },
        { "[EU-NORTH] ELITE QUEUE // HIGH STAKES",   "mp_rr_canyonlands_mu1",          "elite",               "Apex Elite queue: high ring damage, intense late-game end zones.",               51, 60, 108, "EU-NORTH",60 },
        { "[NA-EAST] OVERFLOW ARENAS WARMUP",        "mp_rr_aqueduct",                 "custom_tdm",          "Fast-paced Overflow Arenas scrims. Instant respawn warmup between rounds.",      12, 16,  15, "NA-EAST", 60 },
        { "[SA-EAST] SAO PAULO SEASON 3 BR",         "mp_rr_desertlands_64k_x_64k",    "survival",            "Servidor brasileiro Season 3 Meltdown. Ping baixo e partidas rapidas!",          38, 60, 132, "SA-EAST", 20 },
        { "[NA-WEST] ENCORE MOVEMENT GYM",           "mp_rr_arena_skygarden",          "survival_firingrange","Tap-strafe, superglide, and wallbounce practice lobby on Encore.",                9, 20,  49, "NA-WEST", 60 },
        { "[EU-WEST] PARTY CRASHER SCRIMS",          "mp_rr_party_crasher",            "custom_tdm",          "Tight close-quarters TDM skirmishes around the Mirage Voyage crash site.",       18, 24,  79, "EU-WEST", 60 },
        { "[NA-EAST] DROP OFF TOURNAMENT #4",        "mp_rr_arena_composite",          "ranked",              "Community tournament server. Spectators welcome, check Discord for bracket.",    22, 30,  21, "NA-EAST", 60 },
        { "[AU-SYD]  OCEANIA KINGS CANYON OG",       "mp_rr_canyonlands_64k_x_64k",    "survival",            "Original Cascades & Bridges Kings Canyon for OCE players. Chill lobby.",         19, 60, 185, "OCE",     20 },
        { "[NA-CENT] HARDCORE NO-HUD SURVIVAL",      "mp_rr_desertlands_64k_x_64k",    "survival_hardcore",   "Limited HUD, white shields only, heightened ring damage. True survival mode.",   44, 60,  34, "NA-CENT", 60 },
        { "[EU-EAST] IRON CROWN COLLECTION LTM",     "mp_rr_canyonlands_mu1",          "iron_crown",          "Octane's Gauntlet active! High-tier loot zones and fast circle closures.",       27, 60, 114, "EU-CENT", 20 },
        { "[NA-WEST] OVERFLOW NIGHT DUELS",          "mp_rr_aqueduct_night",           "custom_tdm",          "After-dark Overflow solo bracket. First to 25 eliminations takes the crown.",     7, 16,  52, "NA-WEST", 60 },
        { "[NA-EAST] CHILL DUOS // NEW PLAYERS OK",  "mp_rr_desertlands_64k_x_64k",    "duos",                "Relaxed Duos lobby for newcomers and returning Season 3 legends.",                4, 60,  24, "NA-EAST", 20 },
        { "[EU-WEST] OLYMPUS CUSTOM ARENAS",         "mp_rr_olympus",                  "custom_tdm",          "Custom ported Olympus POI rotations running fast TDM rounds.",                   16, 30,  82, "EU-WEST", 60 },
        { "[NA-EAST] EMPTY TEST SERVER (0/60)",      "mp_rr_desertlands_64k_x_64k",    "survival",            "Empty dedicated server waiting for players to seed the match.",                   0, 60,  16, "NA-EAST", 60 },
        { "[EU-CENT] FULL SCRIM LOBBY (60/60)",      "mp_rr_canyonlands_mu1",          "ranked",              "Match currently in progress (Round 3). Next queue opens in ~6 minutes.",         60, 60,  94, "EU-CENT", 60 },
    };
    const int numTemplates = static_cast<int>(SDK_ARRAYSIZE(kTemplates));

    {
        AUTO_LOCK(g_ServerListManager.m_Mutex);
        g_ServerListManager.m_vServerList.clear();

        for (int i = 0; i < count; ++i)
        {
            const TestServerTemplate_t& t = kTemplates[i % numTemplates];
            NetGameServer_t srv;
            if (i < numTemplates)
            {
                srv.name = t.name;
            }
            else
            {
                char buf[128];
                snprintf(buf, sizeof(buf), "%s #%d", t.name, (i / numTemplates) + 1);
                srv.name = buf;
            }
            srv.map = t.map;
            srv.playlist = t.playlist;
            srv.description = t.desc;
            srv.numPlayers = t.curPlayers;
            srv.maxPlayers = t.maxPlayers;
            srv.ping = t.ping;
            srv.region = t.region;
            srv.tickRate = t.tickRate;
            srv.hidden = false;
            srv.transport = "steam";
            srv.address = "127.0.0.1";
            srv.port = 37015 + i;
            srv.serverId = "test_server_" + std::to_string(i);
            g_ServerListManager.m_vServerList.push_back(std::move(srv));
        }

        s_uiFriends.clear();
        s_usingTestFriends = (count > 0);
        if (count > 0)
        {
            auto addMockFriend = [&](uint64_t sid, const char* name, int srvIdx, const char* status)
            {
                SteamPlatform::FriendInfo_t f;
                f.steamId = sid;
                f.personaName = name;
                f.personaState = 1;
                f.inSkyhook = true;
                f.statusText = status;
                if (srvIdx >= 0 && srvIdx < count)
                {
                    const TestServerTemplate_t& t = kTemplates[srvIdx % numTemplates];
                    f.inServer = true;
                    f.canJoin = true;
                    f.serverId = "test_server_" + std::to_string(srvIdx);
                    f.serverName = t.name;
                    f.map = t.map;
                    f.playlist = t.playlist;
                    f.transport = "steam";
                }
                else
                {
                    f.inServer = false;
                    f.canJoin = false;
                    f.map = "mp_lobby";
                }
                s_uiFriends.push_back(std::move(f));
            };

            addMockFriend(76561198000000001ULL, "WraithMain_TTV",  0, "In Match");
            addMockFriend(76561198000000002ULL, "PathyGrapple",    0, "In Match");
            addMockFriend(76561198000000003ULL, "OctaneStim99",    1, "In Match");
            addMockFriend(76561198000000004ULL, "ShadowHunter",    3, "In Match");
            addMockFriend(76561198000000005ULL, "WattsonFence",   -1, "In Lobby");
            addMockFriend(76561198000000006ULL, "CryptoDrone",    -1, "In Lobby");
        }
    }

    Msg(eDLL_T::UI, "sb_fill_test: populated %d test server(s).\n", count);

    g_TaskQueue.Dispatch([count]
        {
            if (!g_pUIScript)
                return;

            HSCRIPT onRequestComplete = g_pUIScript->FindFunction("UICodeCallback_OnServerListRequestCompleted",
                "void functionref( bool success, string errorMsg, int serverCount )", nullptr);

            if (!onRequestComplete)
                return;

            ScriptVariant_t cbArgs[3] = { true, "", count };
            g_pUIScript->ExecuteFunction(onRequestComplete, cbArgs, SDK_ARRAYSIZE(cbArgs), nullptr, 0);
            free(onRequestComplete);
        }, 0);
}

static ConCommand sb_fill_test("sb_fill_test", SB_FillTestServers_f, "Fill the server browser with test servers (usage: sb_fill_test [count], 0 to clear)", FCVAR_CLIENTDLL | FCVAR_RELEASE);

//-----------------------------------------------------------------------------
// Purpose: client NDebugOverlay proxies
//-----------------------------------------------------------------------------
static SQRESULT ClientScript_DebugDrawSolidBox(HSQUIRRELVM v)
{
    return SharedScript_DebugDrawSolidBox(v);
}
static SQRESULT ClientScript_DebugDrawSweptBox(HSQUIRRELVM v)
{
    return SharedScript_DebugDrawSweptBox(v);
}
static SQRESULT ClientScript_DebugDrawTriangle(HSQUIRRELVM v)
{
    return SharedScript_DebugDrawTriangle(v);
}
static SQRESULT ClientScript_DebugDrawSolidSphere(HSQUIRRELVM v)
{
    return SharedScript_DebugDrawSolidSphere(v);
}
static SQRESULT ClientScript_DebugDrawCapsule(HSQUIRRELVM v)
{
    return SharedScript_DebugDrawCapsule(v);
}

//-----------------------------------------------------------------------------
// Purpose: internal handler for adding debug texts on screen through scripts
//-----------------------------------------------------------------------------
static void ClientScript_Internal_DebugScreenTextWithColor(HSQUIRRELVM v, const float posX, const float posY, const Color color, const char* const text)
{
    g_pDebugOverlay->AddScreenTextOverlay(posX, posY, NDEBUG_PERSIST_TILL_NEXT_CLIENT, color.r(), color.g(), color.b(), color.a(), text);
}

//-----------------------------------------------------------------------------
// Purpose: adds a debug text on the screen at given position
//-----------------------------------------------------------------------------
static SQRESULT ClientScript_DebugScreenText(HSQUIRRELVM v)
{
    if (g_pDebugOverlay)
    {
        SQFloat posX;
        SQFloat posY;
        const SQChar* text = nullptr;

        sq_getfloat(v, 2, &posX);
        sq_getfloat(v, 3, &posY);
        sq_getstring(v, 4, &text);

        const Color color(255, 255, 255, 255);

        ClientScript_Internal_DebugScreenTextWithColor(v, posX, posY, color, text);
    }

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: adds a debug text on the screen at given position with color
//-----------------------------------------------------------------------------
static SQRESULT ClientScript_DebugScreenTextWithColor(HSQUIRRELVM v)
{
    if (g_pDebugOverlay)
    {
        SQFloat posX;
        SQFloat posY;
        const SQChar* text = nullptr;
        const SQVector3D* colorVec = nullptr;

        sq_getfloat(v, 2, &posX);
        sq_getfloat(v, 3, &posY);
        sq_getstring(v, 4, &text);
        sq_getvector(v, 5, &colorVec);

        const Color color = Script_VectorToColor(colorVec, 1.0f);
        ClientScript_Internal_DebugScreenTextWithColor(v, posX, posY, color, text);
    }

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: gets the most recent server id
//-----------------------------------------------------------------------------
static SQRESULT ClientScript_GetServerID(HSQUIRRELVM v)
{
    sq_pushstring(v, Host_GetSessionID(), -1);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: checks if the server index is valid, raises an error if not
//-----------------------------------------------------------------------------
static SQBool Script_CheckServerIndexAndFailure(HSQUIRRELVM v, SQInteger iServer)
{
    SQInteger iCount = static_cast<SQInteger>(g_ServerListManager.m_vServerList.size());

    if (iServer >= iCount)
    {
        v_SQVM_RaiseError(v, "Index must be less than %i.\n", iCount);
        return false;
    }
    else if (iServer == -1) // If its still -1, then 'sq_getinteger' failed
    {
        v_SQVM_RaiseError(v, "Invalid argument type provided.\n");
        return false;
    }

    return true;
}

static void Internal_UIScript_RequestForServerBrowserListThreaded()
{
    string responseMsg;
    size_t serverCount;

    const bool success = g_ServerListManager.RefreshServerList(responseMsg, serverCount);

    g_TaskQueue.Dispatch([success, errorMsg = std::move(responseMsg), serverCount]
        {
            if (!g_pUIScript)
                return;

            HSCRIPT onRequestComplete = g_pUIScript->FindFunction("UICodeCallback_OnServerListRequestCompleted",
                "void functionref( bool success, string errorMsg, int serverCount )", nullptr);

            if (!onRequestComplete)
                return;

            ScriptVariant_t args[3] = { success, errorMsg.c_str(), (int)serverCount };
            g_pUIScript->ExecuteFunction(onRequestComplete, args, SDK_ARRAYSIZE(args), nullptr, 0);

            free(onRequestComplete);
        }, 0);
}

//-----------------------------------------------------------------------------
// Purpose: refreshes the server list
//-----------------------------------------------------------------------------
static SQRESULT UIScript_RequestServerList(HSQUIRRELVM v)
{
    s_usingTestFriends = false;
    std::thread(Internal_UIScript_RequestForServerBrowserListThreaded).detach();
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static bool Script_IsPureDigits(const char* s)
{
    if (!s || !s[0])
        return false;
    for (const char* p = s; *p; ++p)
    {
        if (*p < '0' || *p > '9')
            return false;
    }
    return true;
}

static bool Script_ConnectToSteamID64(const char* steamIdStr, const char* optionalNetKey)
{
    if (!Script_IsPureDigits(steamIdStr))
        return false;

    const uint64_t targetSteamId = strtoull(steamIdStr, nullptr, 10);
    if (targetSteamId == 0)
        return false;

    if (!SteamPlatform::IsInitialized())
    {
        Warning(eDLL_T::UI, "Cannot connect to SteamID '%s': Steam is not initialized.\n", steamIdStr);
        return false;
    }

    ServerList_SetSteamSessionTicketCVars(targetSteamId);
    const std::string virtualIp = SteamPlatform::FormatSteamVirtualIPv6(targetSteamId);
    const string netKey = VALID_CHARSTAR(optionalNetKey) ? string(optionalNetKey) : string();
    g_ServerListManager.ConnectToServer(virtualIp, SteamPlatform::kSteamVirtualServerPort, netKey);
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: get current server count from Steam server list
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerCount(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    const size_t iCount = g_ServerListManager.m_vServerList.size();
    sq_pushinteger(v, static_cast<SQInteger>(iCount));

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: look up a Steam server name by SteamID64 or Steam server listing ID
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetHiddenServerName(HSQUIRRELVM v)
{
    const SQChar* targetId = nullptr;

    if (SQ_FAILED(sq_getstring(v, 2, &targetId)) || !VALID_CHARSTAR(targetId))
    {
        v_SQVM_ScriptError("Empty or null SteamID / server ID");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    {
        AUTO_LOCK(g_ServerListManager.m_Mutex);
        for (const auto& s : g_ServerListManager.m_vServerList)
        {
            if (s.steamId == targetId || s.serverId == targetId)
            {
                const string msg = Format("Found server: %s", s.name.c_str());
                sq_pushstring(v, msg.c_str(), (SQInteger)msg.length());
                SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
            }
        }
    }

    if (Script_IsPureDigits(targetId))
    {
        const string msg = Format("Steam Host: %s", targetId);
        sq_pushstring(v, msg.c_str(), (SQInteger)msg.length());
    }
    else
    {
        sq_pushstring(v, "Server not found", -1);
    }

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's current name from server list index
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerName(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const string& serverName = g_ServerListManager.m_vServerList[iServer].name;
    sq_pushstring(v, serverName.c_str(), (SQInteger)serverName.length());

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's current description from server list index
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerDescription(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const string& serverDescription = g_ServerListManager.m_vServerList[iServer].description;
    sq_pushstring(v, serverDescription.c_str(), (SQInteger)serverDescription.length());

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's current map via server list index
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerMap(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const string& serverMapName = g_ServerListManager.m_vServerList[iServer].map;
    sq_pushstring(v, serverMapName.c_str(), (SQInteger)serverMapName.length());

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's current playlist via server list index
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerPlaylist(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const string& serverPlaylist = g_ServerListManager.m_vServerList[iServer].playlist;
    sq_pushstring(v, serverPlaylist.c_str(), (SQInteger)serverPlaylist.length());

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's current player count via server list index
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerCurrentPlayers(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const SQInteger playerCount = g_ServerListManager.m_vServerList[iServer].numPlayers;
    sq_pushinteger(v, playerCount);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's max player count via server list index
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerMaxPlayers(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const SQInteger maxPlayers = g_ServerListManager.m_vServerList[iServer].maxPlayers;
    sq_pushinteger(v, maxPlayers);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's host/GameServer SteamID64 via server list index
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerSteamID(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const string& steamId = g_ServerListManager.m_vServerList[iServer].steamId;
    sq_pushstring(v, steamId.c_str(), (SQInteger)steamId.length());

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's transport mode ("steam" or "udp") via server list index
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerTransport(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const string& transport = g_ServerListManager.m_vServerList[iServer].transport;
    const char* pszOut = transport.empty() ? "steam" : transport.c_str();
    sq_pushstring(v, pszOut, -1);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's estimated Steam SDR ping in ms (-1 if unknown)
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerPing(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const NetGameServer_t& s = g_ServerListManager.m_vServerList[iServer];
    int pingMs = s.ping;
    if (pingMs < 0 && !s.pingLocation.empty())
        pingMs = SteamPlatform::EstimatePingFromLocationString(s.pingLocation);

    sq_pushinteger(v, pingMs);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's auto-detected Steam SDR region tag (e.g. "NA-EAST")
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerRegion(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const string& region = g_ServerListManager.m_vServerList[iServer].region;
    sq_pushstring(v, region.c_str(), (SQInteger)region.length());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's advertised tickrate in Hz (0 if unknown)
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerTickRate(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    sq_pushinteger(v, g_ServerListManager.m_vServerList[iServer].tickRate);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get server's unique Steam listing ID via server list index
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerListID(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const string& serverId = g_ServerListManager.m_vServerList[iServer].serverId;
    sq_pushstring(v, serverId.c_str(), (SQInteger)serverId.length());

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: refresh cached Steam Friends running Skyhook
//-----------------------------------------------------------------------------
static SQRESULT UIScript_RefreshFriends(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    if (!s_usingTestFriends)
    {
        if (SteamPlatform::IsInitialized())
        {
            SteamPlatform::RequestFriendsRichPresence();
            s_uiFriends = SteamPlatform::GetSkyhookFriends();
        }
        else
        {
            s_uiFriends.clear();
        }
    }
    sq_pushinteger(v, static_cast<SQInteger>(s_uiFriends.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetFriendCount(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    sq_pushinteger(v, static_cast<SQInteger>(s_uiFriends.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetFriendName(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    if (idx < 0 || static_cast<size_t>(idx) >= s_uiFriends.size())
    {
        sq_pushstring(v, "", 0);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    const std::string& s = s_uiFriends[idx].personaName;
    sq_pushstring(v, s.c_str(), (SQInteger)s.length());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetFriendSteamID(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    if (idx < 0 || static_cast<size_t>(idx) >= s_uiFriends.size())
    {
        sq_pushstring(v, "", 0);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    const std::string s = std::to_string(s_uiFriends[static_cast<size_t>(idx)].steamId);
    sq_pushstring(v, s.c_str(), static_cast<SQInteger>(s.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetFriendInServer(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    bool val = (idx >= 0 && static_cast<size_t>(idx) < s_uiFriends.size()) ? s_uiFriends[idx].inServer : false;
    sq_pushbool(v, val);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetFriendCanJoin(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    bool val = (idx >= 0 && static_cast<size_t>(idx) < s_uiFriends.size()) ? (s_uiFriends[idx].inServer && s_uiFriends[idx].canJoin) : false;
    sq_pushbool(v, val);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetFriendServerName(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    if (idx < 0 || static_cast<size_t>(idx) >= s_uiFriends.size())
    {
        sq_pushstring(v, "", 0);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    const std::string& s = s_uiFriends[idx].serverName;
    sq_pushstring(v, s.c_str(), (SQInteger)s.length());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetFriendMap(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    if (idx < 0 || static_cast<size_t>(idx) >= s_uiFriends.size())
    {
        sq_pushstring(v, "", 0);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    const std::string& s = s_uiFriends[idx].map;
    sq_pushstring(v, s.c_str(), (SQInteger)s.length());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetFriendPlaylist(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    if (idx < 0 || static_cast<size_t>(idx) >= s_uiFriends.size())
    {
        sq_pushstring(v, "", 0);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    const std::string& s = s_uiFriends[idx].playlist;
    sq_pushstring(v, s.c_str(), (SQInteger)s.length());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetFriendStatus(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    if (idx < 0 || static_cast<size_t>(idx) >= s_uiFriends.size())
    {
        sq_pushstring(v, "", 0);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    const std::string& s = s_uiFriends[idx].statusText;
    sq_pushstring(v, s.c_str(), (SQInteger)s.length());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_ConnectToFriend(HSQUIRRELVM v)
{
    SteamPlatform::FriendInfo_t target;
    {
        AUTO_LOCK(g_ServerListManager.m_Mutex);
        SQInteger idx = -1;
        sq_getinteger(v, 2, &idx);
        if (idx < 0 || static_cast<size_t>(idx) >= s_uiFriends.size())
            SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
        target = s_uiFriends[idx];
    }

    if (target.inServer && target.canJoin)
        g_ServerListManager.ConnectToFriend(target);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetServerFriendCount(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const NetGameServer_t& s = g_ServerListManager.m_vServerList[iServer];
    int count = 0;
    for (const auto& f : s_uiFriends)
    {
        if (Script_FriendMatchesServer(f, s))
            ++count;
    }
    sq_pushinteger(v, count);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetServerFriendNames(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    const NetGameServer_t& s = g_ServerListManager.m_vServerList[iServer];
    std::string out;
    for (const auto& f : s_uiFriends)
    {
        if (Script_FriendMatchesServer(f, s))
        {
            if (!out.empty())
                out += ", ";
            out += f.personaName;
        }
    }
    sq_pushstring(v, out.c_str(), (SQInteger)out.length());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: returns whether Steamworks client API is initialized
//-----------------------------------------------------------------------------
static SQRESULT UIScript_IsSteamReady(HSQUIRRELVM v)
{
    sq_pushbool(v, SteamPlatform::IsInitialized());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: returns local user's SteamID64 string (or empty if offline)
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetLocalSteamID(HSQUIRRELVM v)
{
    const uint64_t steamId = SteamPlatform::IsInitialized() ? SteamPlatform::GetSteamID() : 0;
    if (steamId != 0)
    {
        char buf[32];
        V_snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(steamId));
        sq_pushstring(v, buf, -1);
    }
    else
    {
        sq_pushstring(v, "", 0);
    }

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: returns currently hosted Steam Lobby ID string (or empty if none)
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetHostedLobbyID(HSQUIRRELVM v)
{
    const uint64_t lobbyId = SteamPlatform::IsInitialized() ? SteamPlatform::GetHostedLobbyID() : 0;
    if (lobbyId != 0)
    {
        char buf[32];
        V_snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(lobbyId));
        sq_pushstring(v, buf, -1);
    }
    else
    {
        sq_pushstring(v, "", 0);
    }

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: opens the Steam Friends invite dialog for the active hosted lobby
//-----------------------------------------------------------------------------
static SQRESULT UIScript_OpenSteamLobbyInviteDialog(HSQUIRRELVM v)
{
    const bool opened = SteamPlatform::IsInitialized() && SteamPlatform::OpenLobbyInviteDialog();
    sq_pushbool(v, opened);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: gets the most recent server id
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetServerID(HSQUIRRELVM v)
{
    sq_pushstring(v, Host_GetSessionID(), -1);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: get promo data for server browser panels
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetPromoData(HSQUIRRELVM v)
{
    enum class R5RPromoData : SQInteger
    {
        PromoLargeTitle,
        PromoLargeDesc,
        PromoLeftTitle,
        PromoLeftDesc,
        PromoRightTitle,
        PromoRightDesc
    };

    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);

    R5RPromoData ePromoIndex = static_cast<R5RPromoData>(idx);
    const char* pszPromoKey;

    switch (ePromoIndex)
    {
    case R5RPromoData::PromoLargeTitle:
    {
        pszPromoKey = "#PROMO_LARGE_TITLE";
        break;
    }
    case R5RPromoData::PromoLargeDesc:
    {
        pszPromoKey = "#PROMO_LARGE_DESCRIPTION";
        break;
    }
    case R5RPromoData::PromoLeftTitle:
    {
        pszPromoKey = "#PROMO_LEFT_TITLE";
        break;
    }
    case R5RPromoData::PromoLeftDesc:
    {
        pszPromoKey = "#PROMO_LEFT_DESCRIPTION";
        break;
    }
    case R5RPromoData::PromoRightTitle:
    {
        pszPromoKey = "#PROMO_RIGHT_TITLE";
        break;
    }
    case R5RPromoData::PromoRightDesc:
    {
        pszPromoKey = "#PROMO_RIGHT_DESCRIPTION";
        break;
    }
    default:
    {
        pszPromoKey = "#PROMO_SDK_ERROR";
        break;
    }
    }

    sq_pushstring(v, pszPromoKey, -1);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static void Internal_UIScript_RequestEULAThreaded()
{
    MSEulaData_t eulaDataMs;
    string responseMsg;

    const bool success = g_MasterServer.GetEULA(eulaDataMs, responseMsg);

    g_TaskQueue.Dispatch([success, errorMsg = std::move(responseMsg), eulaData = std::move(eulaDataMs)]
        {
            if (success)
            {
                // set EULA version cvar to the newly fetched EULA version
                eula_version->SetValue(eulaData.version);
            }

            if (!g_pUIScript)
                return;

            HSCRIPT onRequestComplete = g_pUIScript->FindFunction("UICodeCallback_OnEULARequestCompleted",
                "void functionref( bool success, string errorMsg, string language, string eulaData )", nullptr);

            if (!onRequestComplete)
                return;

            ScriptVariant_t args[4] = { success, errorMsg.c_str(), eulaData.language.c_str(), eulaData.contents.c_str() };
            g_pUIScript->ExecuteFunction(onRequestComplete, args, SDK_ARRAYSIZE(args), nullptr, 0);

            free(onRequestComplete);
        }, 0);
}

static SQRESULT UIScript_RequestEULAContents(HSQUIRRELVM v)
{
    std::thread(Internal_UIScript_RequestEULAThreaded).detach();
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: connect to server by SteamID64 (Steam SDR) or direct IP:Port
//-----------------------------------------------------------------------------
static SQRESULT UIScript_ConnectToServer(HSQUIRRELVM v)
{
    const SQChar* ipAddress = nullptr;
    if (SQ_FAILED(sq_getstring(v, 2, &ipAddress)) || !VALID_CHARSTAR(ipAddress))
    {
        v_SQVM_ScriptError("Missing server address or SteamID64");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    const SQChar* cryptoKey = nullptr;
    if (SQ_FAILED(sq_getstring(v, 3, &cryptoKey)))
    {
        v_SQVM_ScriptError("Missing encryption key");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    if (Script_IsPureDigits(ipAddress))
    {
        Msg(eDLL_T::UI, "Connecting to Steam host '%s' via Steam SDR\n", ipAddress);
        Script_ConnectToSteamID64(ipAddress, cryptoKey);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }

    if (SteamPlatform::IsInitialized())
        ServerList_SetSteamSessionTicketCVars(0);

    Msg(eDLL_T::UI, "Connecting to server with ip address '%s' and encryption key '%s'\n", ipAddress, cryptoKey);
    g_ServerListManager.ConnectToServer(ipAddress, cryptoKey);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: connect directly to a Steam host/server via SteamID64 over Steam SDR
//-----------------------------------------------------------------------------
static SQRESULT UIScript_ConnectToSteamID(HSQUIRRELVM v)
{
    const SQChar* steamIdStr = nullptr;
    if (SQ_FAILED(sq_getstring(v, 2, &steamIdStr)) || !VALID_CHARSTAR(steamIdStr))
    {
        v_SQVM_ScriptError("Empty or null SteamID64");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    if (!Script_ConnectToSteamID64(steamIdStr, nullptr))
    {
        Warning(eDLL_T::UI, "ConnectToSteamID: Invalid SteamID64 '%s' or Steam offline\n", steamIdStr);
    }

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: set netchannel encryption key and connect to server
//-----------------------------------------------------------------------------
static SQRESULT UIScript_ConnectToListedServer(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);

    SQInteger iServer = -1;
    sq_getinteger(v, 2, &iServer);

    if (!Script_CheckServerIndexAndFailure(v, iServer))
    {
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    const NetGameServer_t& gameServer = g_ServerListManager.m_vServerList[iServer];

    g_ServerListManager.ConnectToServerById(gameServer.serverId);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: connect to a private/unlisted Steam server by SteamID64 or listing ID
//-----------------------------------------------------------------------------
static SQRESULT UIScript_ConnectToHiddenServer(HSQUIRRELVM v)
{
    const SQChar* targetId = nullptr;
    const SQRESULT strRet = sq_getstring(v, 2, &targetId);

    if (SQ_FAILED(strRet) || !VALID_CHARSTAR(targetId))
    {
        v_SQVM_ScriptError("Empty or null SteamID / server ID");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    if (Script_IsPureDigits(targetId))
    {
        Script_ConnectToSteamID64(targetId, nullptr);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }

    g_ServerListManager.ConnectToServerById(string(targetId));

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: create server via native server browser entries
// TODO: return a boolean on failure instead of raising an error, so we could
// determine from scripts whether or not to spin a local server, or connect
// to a dedicated server (for disconnecting and loading the lobby, for example)
//-----------------------------------------------------------------------------
static SQRESULT UIScript_CreateServer(HSQUIRRELVM v)
{
    const SQChar* serverName = nullptr;
    const SQChar* serverDescription = nullptr;
    const SQChar* serverMapName = nullptr;
    const SQChar* serverPlaylist = nullptr;

    sq_getstring(v, 2, &serverName);
    sq_getstring(v, 3, &serverDescription);
    sq_getstring(v, 4, &serverMapName);
    sq_getstring(v, 5, &serverPlaylist);

    SQInteger serverVisibility = 0;
    sq_getinteger(v, 6, &serverVisibility);

    if (!VALID_CHARSTAR(serverName) ||
        !VALID_CHARSTAR(serverMapName) ||
        !VALID_CHARSTAR(serverPlaylist))
    {
        v_SQVM_ScriptError("Empty or null server criteria");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    hostname->SetValue(serverName);
    hostdesc.SetValue(serverDescription);

    pylon_host_visibility.SetValue((int)serverVisibility);

    // Ensure Steam SDR/P2P transport is active whenever hosting a joinable listen server over Steam,
    // so an archived sv_steam_transport 0 in config never forces remote clients onto unroutable UDP.
    if (serverVisibility > 0 && IsSteamInitialized())
    {
        if (ConVar* pSteamTransport = g_pCVar ? g_pCVar->FindVar("sv_steam_transport") : nullptr)
            pSteamTransport->SetValue(1);
    }

    // Launch server.
    g_ServerHostManager.LaunchServer(serverMapName, serverPlaylist);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: shuts the server down and disconnects all clients
//-----------------------------------------------------------------------------
static SQRESULT UIScript_DestroyServer(HSQUIRRELVM v)
{
    if (g_pHostState->m_bActiveGame)
        g_pHostState->m_iNextState = HostStates_t::HS_GAME_SHUTDOWN;

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: Steam Account-Synced Favorites & Server History UI natives
//-----------------------------------------------------------------------------
static SteamPlatform::ServerListing_t Script_BuildSteamListingFromNetServer(const NetGameServer_t& s)
{
    SteamPlatform::ServerListing_t out;
    out.serverId = s.serverId;
    out.name = s.name;
    out.map = s.map;
    out.playlist = s.playlist;
    out.transport = s.transport;
    out.steamId = s.steamId;
    out.address = s.address;
    out.port = s.port;
    return out;
}

static SQRESULT UIScript_IsServerFavorite(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    if (idx < 0 || static_cast<size_t>(idx) >= g_ServerListManager.m_vServerList.size())
    {
        sq_pushbool(v, false);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    const auto sl = Script_BuildSteamListingFromNetServer(g_ServerListManager.m_vServerList[static_cast<size_t>(idx)]);
    sq_pushbool(v, SteamPlatform::IsServerFavorite(sl));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SetServerFavorite(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    SQBool fav = false;
    sq_getinteger(v, 2, &idx);
    sq_getbool(v, 3, &fav);
    if (idx < 0 || static_cast<size_t>(idx) >= g_ServerListManager.m_vServerList.size())
    {
        sq_pushbool(v, false);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    const auto sl = Script_BuildSteamListingFromNetServer(g_ServerListManager.m_vServerList[static_cast<size_t>(idx)]);
    sq_pushbool(v, SteamPlatform::SetServerFavorite(sl, fav != 0));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_IsServerInHistory(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    if (idx < 0 || static_cast<size_t>(idx) >= g_ServerListManager.m_vServerList.size())
    {
        sq_pushbool(v, false);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    const auto sl = Script_BuildSteamListingFromNetServer(g_ServerListManager.m_vServerList[static_cast<size_t>(idx)]);
    sq_pushbool(v, SteamPlatform::IsServerInHistory(sl));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetServerLastPlayed(HSQUIRRELVM v)
{
    AUTO_LOCK(g_ServerListManager.m_Mutex);
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    if (idx < 0 || static_cast<size_t>(idx) >= g_ServerListManager.m_vServerList.size())
    {
        sq_pushinteger(v, 0);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    const auto sl = Script_BuildSteamListingFromNetServer(g_ServerListManager.m_vServerList[static_cast<size_t>(idx)]);
    sq_pushinteger(v, static_cast<SQInteger>(SteamPlatform::GetServerLastPlayed(sl)));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: Steam Pre-Game Party UI natives
//-----------------------------------------------------------------------------
static SQRESULT UIScript_SteamParty_Create(HSQUIRRELVM v)
{
    SQInteger maxMembers = 3;
    SQBool friendsOnly = true;
    sq_getinteger(v, 2, &maxMembers);
    sq_getbool(v, 3, &friendsOnly);
    sq_pushbool(v, SteamPlatform::CreateParty(static_cast<int>(maxMembers), friendsOnly != 0));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_Leave(HSQUIRRELVM v)
{
    SteamPlatform::LeaveParty();
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_IsInParty(HSQUIRRELVM v)
{
    sq_pushbool(v, SteamPlatform::GetPartyState().inParty);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_IsLeader(HSQUIRRELVM v)
{
    const auto p = SteamPlatform::GetPartyState();
    sq_pushbool(v, !p.inParty || p.isLeader);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberCount(HSQUIRRELVM v)
{
    sq_pushinteger(v, static_cast<SQInteger>(SteamPlatform::GetPartyState().members.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberName(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    if (idx >= 0 && static_cast<size_t>(idx) < p.members.size())
        sq_pushstring(v, p.members[static_cast<size_t>(idx)].personaName.c_str(), -1);
    else
        sq_pushstring(v, "", 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberSteamID(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    if (idx >= 0 && static_cast<size_t>(idx) < p.members.size())
    {
        const std::string s = std::to_string(p.members[static_cast<size_t>(idx)].steamId);
        sq_pushstring(v, s.c_str(), static_cast<SQInteger>(s.size()));
    }
    else
    {
        sq_pushstring(v, "", 0);
    }
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberLegend(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    if (idx >= 0 && static_cast<size_t>(idx) < p.members.size())
        sq_pushstring(v, p.members[static_cast<size_t>(idx)].legend.c_str(), -1);
    else
        sq_pushstring(v, "", 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberSkin(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    if (idx >= 0 && static_cast<size_t>(idx) < p.members.size())
        sq_pushstring(v, p.members[static_cast<size_t>(idx)].skin.c_str(), -1);
    else
        sq_pushstring(v, "", 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberReady(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    sq_pushbool(v, idx >= 0 && static_cast<size_t>(idx) < p.members.size() && p.members[static_cast<size_t>(idx)].ready);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberInMatch(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    sq_pushbool(v, idx >= 0 && static_cast<size_t>(idx) < p.members.size() && p.members[static_cast<size_t>(idx)].inMatch);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberLevel(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    sq_pushinteger(v, (idx >= 0 && static_cast<size_t>(idx) < p.members.size()) ? p.members[static_cast<size_t>(idx)].level : 1);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberXP(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    sq_pushinteger(v, (idx >= 0 && static_cast<size_t>(idx) < p.members.size()) ? p.members[static_cast<size_t>(idx)].xp : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberKills(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    sq_pushinteger(v, (idx >= 0 && static_cast<size_t>(idx) < p.members.size()) ? p.members[static_cast<size_t>(idx)].kills : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberDeaths(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    sq_pushinteger(v, (idx >= 0 && static_cast<size_t>(idx) < p.members.size()) ? p.members[static_cast<size_t>(idx)].deaths : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberWins(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    sq_pushinteger(v, (idx >= 0 && static_cast<size_t>(idx) < p.members.size()) ? p.members[static_cast<size_t>(idx)].wins : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberDamage(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    sq_pushinteger(v, (idx >= 0 && static_cast<size_t>(idx) < p.members.size()) ? p.members[static_cast<size_t>(idx)].damage : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberMatches(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    sq_pushinteger(v, (idx >= 0 && static_cast<size_t>(idx) < p.members.size()) ? p.members[static_cast<size_t>(idx)].matches : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetMemberIsLeader(HSQUIRRELVM v)
{
    SQInteger idx = 0;
    sq_getinteger(v, 2, &idx);
    const auto p = SteamPlatform::GetPartyState();
    sq_pushbool(v, idx >= 0 && static_cast<size_t>(idx) < p.members.size() && p.members[static_cast<size_t>(idx)].isLeader);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_SetLocalCosmetics(HSQUIRRELVM v)
{
    const SQChar* legend = "";
    const SQChar* skin = "";
    sq_getstring(v, 2, &legend);
    sq_getstring(v, 3, &skin);
    SteamPlatform::SetPartyMemberCosmetics(legend ? legend : "", skin ? skin : "");
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_SetLocalState(HSQUIRRELVM v)
{
    const SQChar* legend = "";
    const SQChar* skin = "";
    SQBool ready = false;
    sq_getstring(v, 2, &legend);
    sq_getstring(v, 3, &skin);
    sq_getbool(v, 4, &ready);

    PlayerStatsProfile_t prof;
    const uint64_t myId = SteamPlatform::GetSteamID();
    const bool hasProf = (myId != 0 && g_StatsClient.GetCachedProfile(myId, prof));
    if (hasProf)
    {
        SteamPlatform::SetPartyMemberStats(prof.level, prof.xp, prof.kills, prof.deaths, prof.wins, prof.damage, prof.matches);
    }
    SteamPlatform::SetPartyMemberState(
        legend ? legend : "",
        skin ? skin : "",
        ready != 0,
        hasProf ? prof.level : -1,
        hasProf ? prof.kills : -1,
        hasProf ? prof.wins : -1,
        false);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_SetPlaylist(HSQUIRRELVM v)
{
    const SQChar* playlist = "";
    const SQChar* map = "";
    sq_getstring(v, 2, &playlist);
    sq_getstring(v, 3, &map);
    SteamPlatform::SetPartyPlaylist(playlist ? playlist : "", map ? map : "");
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_GetPlaylist(HSQUIRRELVM v)
{
    const std::string pl = SteamPlatform::GetPartyState().playlist;
    sq_pushstring(v, pl.c_str(), static_cast<SQInteger>(pl.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_SendChat(HSQUIRRELVM v)
{
    const SQChar* msg = "";
    sq_getstring(v, 2, &msg);
    sq_pushbool(v, msg && msg[0] && SteamPlatform::SendPartyChat(msg));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_InviteFriend(HSQUIRRELVM v)
{
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    if (idx < 0 || static_cast<size_t>(idx) >= s_uiFriends.size())
    {
        sq_pushbool(v, false);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    sq_pushbool(v, SteamPlatform::InviteFriendToParty(s_uiFriends[static_cast<size_t>(idx)].steamId));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_OpenInviteDialog(HSQUIRRELVM v)
{
    sq_pushbool(v, SteamPlatform::OpenPartyInviteDialog());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_InviteSteamID(HSQUIRRELVM v)
{
    const SQChar* rawId = "";
    sq_getstring(v, 2, &rawId);
    const uint64_t sid = (rawId && rawId[0]) ? std::strtoull(rawId, nullptr, 10) : 0;
    sq_pushbool(v, sid != 0 && SteamPlatform::InviteFriendToParty(sid));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SteamParty_SetPrivacy(HSQUIRRELVM v)
{
    SQBool friendsOnly = true;
    sq_getbool(v, 2, &friendsOnly);
    SteamPlatform::SetPartyPrivacy(friendsOnly != 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_Steam_IsOverlayAvailable(HSQUIRRELVM v)
{
    sq_pushbool(v, SteamPlatform::IsInitialized() && SteamPlatform::IsOverlayEnabled());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_Steam_GetServerTime(HSQUIRRELVM v)
{
    sq_pushinteger(v, static_cast<SQInteger>(SteamPlatform::GetServerRealTime()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_Steam_OpenUserProfileOverlay(HSQUIRRELVM v)
{
    const SQChar* rawId = "";
    sq_getstring(v, 2, &rawId);
    const uint64_t sid = (rawId && rawId[0]) ? std::strtoull(rawId, nullptr, 10) : 0;
    sq_pushbool(v, sid != 0 && SteamPlatform::OpenUserProfileOverlay(sid));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_Steam_OpenAddFriendOverlay(HSQUIRRELVM v)
{
    const SQChar* rawId = "";
    sq_getstring(v, 2, &rawId);
    const uint64_t sid = (rawId && rawId[0]) ? std::strtoull(rawId, nullptr, 10) : 0;
    sq_pushbool(v, sid != 0 && SteamPlatform::OpenAddFriendOverlay(sid));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: Quick Match UI natives (auto-match + lowest-ping listen-host election)
//-----------------------------------------------------------------------------
static SQRESULT UIScript_QuickMatch_Start(HSQUIRRELVM v)
{
    const SQChar* playlist = "";
    const SQChar* defaultMap = "";
    sq_getstring(v, 2, &playlist);
    sq_getstring(v, 3, &defaultMap);

    // Skyhook gamesdk.dll is a client + listen-server hybrid, so every UI client can be elected listen host.
    constexpr bool kCanHost = true;

    const char* pl = (playlist && playlist[0]) ? playlist : "survival";
    int minPlayers = 1;
    int maxPlayers = 60;
    std::string playlistMap;
    Playlists_GetQuickMatchRules(pl, minPlayers, maxPlayers, playlistMap);

    // When Bot Fill is enabled, allow solo/small queues to launch and backfill remaining slots with AI bots.
    if (qm_bot_fill.GetBool())
        minPlayers = 1;

    std::string targetMap = (defaultMap && defaultMap[0]) ? std::string(defaultMap) : playlistMap;
    if (targetMap.empty())
        targetMap = "mp_rr_desertlands_64k_x_64k";

    sq_pushbool(v, SteamPlatform::StartQuickMatch(pl, targetMap, kCanHost, minPlayers, maxPlayers, 5));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_QuickMatch_GetBotFill(HSQUIRRELVM v)
{
    sq_pushbool(v, qm_bot_fill.GetBool());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_QuickMatch_SetBotFill(HSQUIRRELVM v)
{
    SQBool enabled = SQTrue;
    sq_getbool(v, 2, &enabled);
    qm_bot_fill.SetValue(enabled ? 1 : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_QuickMatch_Cancel(HSQUIRRELVM v)
{
    SteamPlatform::CancelQuickMatch();
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_QuickMatch_IsActive(HSQUIRRELVM v)
{
    sq_pushbool(v, SteamPlatform::GetQuickMatchState().active);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_QuickMatch_GetStatus(HSQUIRRELVM v)
{
    const std::string s = SteamPlatform::GetQuickMatchState().statusText;
    sq_pushstring(v, s.c_str(), static_cast<SQInteger>(s.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_QuickMatch_GetStage(HSQUIRRELVM v)
{
    const std::string s = SteamPlatform::GetQuickMatchState().stage;
    sq_pushstring(v, s.c_str(), static_cast<SQInteger>(s.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: Extended Steam Friends party helpers
//-----------------------------------------------------------------------------
static SQRESULT UIScript_GetFriendInParty(HSQUIRRELVM v)
{
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    sq_pushbool(v, idx >= 0 && static_cast<size_t>(idx) < s_uiFriends.size() && s_uiFriends[static_cast<size_t>(idx)].inParty);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_GetFriendCanJoinParty(HSQUIRRELVM v)
{
    SQInteger idx = -1;
    sq_getinteger(v, 2, &idx);
    sq_pushbool(v, idx >= 0 && static_cast<size_t>(idx) < s_uiFriends.size() && s_uiFriends[static_cast<size_t>(idx)].canJoinParty);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: Cloudflare D1 Stats & Local Loadout UI natives
//-----------------------------------------------------------------------------
static SQRESULT UIScript_SkyhookStats_Refresh(HSQUIRRELVM v)
{
    const uint64_t sid = SteamPlatform::GetSteamID();
    if (sid != 0)
    {
        g_StatsClient.FetchPlayerProfileAsync(sid, [](const PlayerStatsProfile_t& prof)
        {
            g_TaskQueue.Dispatch([prof]()
            {
                SteamPlatform::SetPartyMemberStats(prof.level, prof.xp, prof.kills, prof.deaths, prof.wins, prof.damage, prof.matches);
                if (g_pUIScript)
                {
                    if (HSCRIPT fn = g_pUIScript->FindFunction("UICodeCallback_OnStatsProfileUpdated", "void functionref()", nullptr))
                    {
                        g_pUIScript->ExecuteFunction(fn, nullptr, 0, nullptr, 0);
                        free(fn);
                    }
                }
            }, 0);
        });
    }
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_IsLoaded(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushbool(v, sid != 0 && g_StatsClient.GetCachedProfile(sid, p) && p.loaded);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetLevel(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.level : 1);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetXP(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.xp : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetKills(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.kills : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetDeaths(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.deaths : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetWins(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.wins : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetDamage(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.damage : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetMatches(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.matches : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetRankedRP(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.rankedRP : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetRankedRPPeak(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.rankedRPPeak : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetRankedMatches(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.rankedMatches : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetRankedWins(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.rankedWins : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetRankedKills(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.rankedKills : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetRankedDeaths(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.rankedDeaths : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetRankedDamage(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.rankedDamage : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetRankedLadderPos(HSQUIRRELVM v)
{
    PlayerStatsProfile_t p;
    const uint64_t sid = SteamPlatform::GetSteamID();
    sq_pushinteger(v, (sid != 0 && g_StatsClient.GetCachedProfile(sid, p)) ? p.rankedLadderPos : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetLoadoutJson(HSQUIRRELVM v)
{
    const uint64_t sid = SteamPlatform::GetSteamID();
    PlayerStatsProfile_t p;
    std::string out;
    if (sid != 0 && g_StatsClient.GetCachedProfile(sid, p) && !p.loadoutJson.empty())
        out = p.loadoutJson;
    else if (sid != 0)
        out = g_StatsClient.LoadLocalLoadout(sid);
    sq_pushstring(v, out.c_str(), static_cast<SQInteger>(out.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_SkyhookStats_GetLoadoutSlot(HSQUIRRELVM v)
{
    const SQChar* key = "";
    sq_getstring(v, 2, &key);
    const std::string value = g_StatsClient.GetPlayerLoadoutSlot(SteamPlatform::GetSteamID(), key ? key : "");
    sq_pushstring(v, value.c_str(), static_cast<SQInteger>(value.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookStats_GetLoadoutSlot(HSQUIRRELVM v) { return ClientScript_SkyhookStats_GetLoadoutSlot(v); }

static SQRESULT UIScript_SkyhookStats_SaveLoadoutJson(HSQUIRRELVM v)
{
    const SQChar* json = "";
    sq_getstring(v, 2, &json);
    const uint64_t sid = SteamPlatform::GetSteamID();
    if (sid == 0 || !json || !json[0])
    {
        sq_pushbool(v, false);
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    g_StatsClient.SavePlayerLoadoutAsync(sid, json);
    sq_pushbool(v, true);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_SkyhookStats_RecordLastMatchJson(HSQUIRRELVM v)
{
    const SQChar* jsonBody = nullptr;
    sq_getstring(v, 2, &jsonBody);
    if (VALID_CHARSTAR(jsonBody))
    {
        g_StatsClient.SetLastMatchSummaryFromJson(jsonBody);
    }
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_SkyhookStats_GetLocalSteamID(HSQUIRRELVM v)
{
    const uint64_t sid = SteamPlatform::GetSteamID();
    const std::string out = sid != 0 ? std::to_string(sid) : std::string();
    sq_pushstring(v, out.c_str(), static_cast<SQInteger>(out.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_SkyhookMigration_NotifyUserLeaveMatch(HSQUIRRELVM v)
{
    g_HostMigration.OnUserRequestedDisconnect();
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_SkyhookMigration_IsMigrating(HSQUIRRELVM v)
{
    sq_pushbool(v, g_HostMigration.IsMigrating());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_GetLocalSteamID(HSQUIRRELVM v) { return ClientScript_SkyhookStats_GetLocalSteamID(v); }
static SQRESULT ClientScript_SteamParty_IsInParty(HSQUIRRELVM v) { return UIScript_SteamParty_IsInParty(v); }
static SQRESULT ClientScript_SteamParty_GetMemberCount(HSQUIRRELVM v) { return UIScript_SteamParty_GetMemberCount(v); }
static SQRESULT ClientScript_SteamParty_GetMemberName(HSQUIRRELVM v) { return UIScript_SteamParty_GetMemberName(v); }
static SQRESULT ClientScript_SteamParty_GetMemberSteamID(HSQUIRRELVM v) { return UIScript_SteamParty_GetMemberSteamID(v); }
static SQRESULT ClientScript_SteamParty_GetMemberLegend(HSQUIRRELVM v) { return UIScript_SteamParty_GetMemberLegend(v); }
static SQRESULT ClientScript_SteamParty_GetMemberSkin(HSQUIRRELVM v) { return UIScript_SteamParty_GetMemberSkin(v); }
static SQRESULT ClientScript_SteamParty_GetMemberReady(HSQUIRRELVM v) { return UIScript_SteamParty_GetMemberReady(v); }
static SQRESULT ClientScript_SteamParty_GetMemberInMatch(HSQUIRRELVM v) { return UIScript_SteamParty_GetMemberInMatch(v); }
static SQRESULT ClientScript_SteamParty_GetMemberLevel(HSQUIRRELVM v) { return UIScript_SteamParty_GetMemberLevel(v); }
static SQRESULT ClientScript_SteamParty_GetMemberXP(HSQUIRRELVM v) { return UIScript_SteamParty_GetMemberXP(v); }
static SQRESULT ClientScript_SteamParty_GetMemberIsLeader(HSQUIRRELVM v) { return UIScript_SteamParty_GetMemberIsLeader(v); }
static SQRESULT ClientScript_SteamParty_SetLocalCosmetics(HSQUIRRELVM v) { return UIScript_SteamParty_SetLocalCosmetics(v); }
static SQRESULT ClientScript_SteamParty_InviteSteamID(HSQUIRRELVM v) { return UIScript_SteamParty_InviteSteamID(v); }
static SQRESULT ClientScript_Steam_OpenUserProfileOverlay(HSQUIRRELVM v) { return UIScript_Steam_OpenUserProfileOverlay(v); }

static SQRESULT UIScript_SkyhookMigration_NotifyUserLeaveMatch(HSQUIRRELVM v)
{
    g_HostMigration.OnUserRequestedDisconnect();
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT UIScript_SkyhookMigration_IsMigrating(HSQUIRRELVM v)
{
    sq_pushbool(v, g_HostMigration.IsMigrating());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//---------------------------------------------------------------------------------
// Purpose: registers script functions in CLIENT context
// Input  : *s - client Squirrel VM
//---------------------------------------------------------------------------------
void Script_RegisterClientFunctions(CSquirrelVM* s)
{
    Script_RegisterCommonAbstractions(s);
    Script_RegisterCoreClientFunctions(s);
    Arenas_RegisterClientFunctions(s);
    ArenasAkimbo_RegisterClientFunctions(s);

    // NOTE: plugin functions must always come after SDK functions!
    for (auto& callback : !PluginSystem()->GetRegisterClientScriptFuncsCallbacks())
    {
        // Register script functions inside plugins.
        callback.Function()(s);
    }
}

//---------------------------------------------------------------------------------
// Purpose: core client script functions
// Input  : *s - 
//---------------------------------------------------------------------------------
void Script_RegisterCoreClientFunctions(CSquirrelVM* s)
{
    ChainHeal_RegisterClientFunctions(s);

    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, DebugDrawSolidBox, "Draw a debug overlay solid box", "void", "vector origin, vector mins, vector maxs, vector color, float alpha, bool drawThroughWorld, float duration", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, DebugDrawSweptBox, "Draw a debug overlay swept box", "void", "vector start, vector end, vector mins, vector maxs, vector angles, vector color, float alpha, bool drawThroughWorld, float duration", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, DebugDrawTriangle, "Draw a debug overlay triangle", "void", "vector p1, vector p2, vector p3, vector color, float alpha, bool drawThroughWorld, float duration", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, DebugDrawSolidSphere, "Draw a debug overlay solid sphere", "void", "vector origin, float radius, int theta, int phi, vector color, float alpha, bool drawThroughWorld, float duration", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, DebugDrawCapsule, "Draw a debug overlay capsule", "void", "vector start, vector end, float radius, vector color, float alpha, bool drawThroughWorld, float duration", false);

    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, GetServerID, "Gets the ID of the most recent server", "string", "", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SkyhookStats_RecordLastMatchJson, "Records the local player's last-match summary JSON on the client for PostGameMenu", "void", "string jsonBody", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SkyhookStats_GetLocalSteamID, "Gets the local player's 17-digit SteamID64", "string", "", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SkyhookStats_GetLoadoutSlot, "Gets one saved loadout value for the local player", "string", "string slotKey", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SkyhookMigration_NotifyUserLeaveMatch, "Marks an intentional user disconnect so client-side host migration does not trigger", "void", "", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SkyhookMigration_IsMigrating, "Returns true while zero-reload live host migration is in progress", "bool", "", false);

    // Steam Pre-Game Party bindings for Client VM (3D lobby teammate models & live cosmetic sync)
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, GetLocalSteamID, "Gets the local player's SteamID64 string (empty if offline)", "string", "", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_IsInParty, "Returns whether the local client is currently in a Steam party", "bool", "", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberCount, "Gets the number of members in the active Steam party", "int", "", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberName, "Gets the persona name of the Steam party member at index", "string", "int index", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberSteamID, "Gets the SteamID64 of the Steam party member at index", "string", "int index", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberLegend, "Gets the selected Legend GUID or ref of the Steam party member at index", "string", "int index", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberSkin, "Gets the selected Skin GUID or ref of the Steam party member at index", "string", "int index", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberReady, "Gets whether the Steam party member at index is ready", "bool", "int index", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberInMatch, "Gets whether the Steam party member at index is in a match", "bool", "int index", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberLevel, "Gets the D1 account level of the Steam party member at index", "int", "int index", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberXP, "Gets the D1 account XP of the Steam party member at index", "int", "int index", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberIsLeader, "Returns whether the Steam party member at index is party leader", "bool", "int index", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_SetLocalCosmetics, "Broadcasts local player Legend and Skin GUIDs to the Steam party without changing ready state", "void", "string legend, string skin", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SteamParty_InviteSteamID, "Invites a Steam user by SteamID64 string to the active Steam party", "bool", "string steamId", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, Steam_OpenUserProfileOverlay, "Opens the Steam Overlay profile for the given SteamID64", "bool", "string steamId", false);
}

//---------------------------------------------------------------------------------
// Purpose: registers script functions in UI context
// Input  : *s - UI Squirrel VM
//---------------------------------------------------------------------------------
void Script_RegisterUIFunctions(CSquirrelVM* s)
{
    Script_RegisterCommonAbstractions(s);

    DEFINE_UI_SCRIPTFUNC_NAMED(s, RequestServerList, "Requests the latest public server list, calls UICodeCallback_OnServerListRequestCompleted on completion", "void", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerCount, "Gets the number of public servers", "int", "", false);

    // Functions for retrieving server browser data
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetHiddenServerName, "Gets hidden server name by token", "string", "string token", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerName, "Gets the name of the server at the specified index of the server list", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerDescription, "Gets the description of the server at the specified index of the server list", "string", "int index", false);

    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerMap, "Gets the map of the server at the specified index of the server list", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerPlaylist, "Gets the playlist of the server at the specified index of the server list", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerCurrentPlayers, "Gets the current player count of the server at the specified index of the server list", "int", "int index", false);

    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerMaxPlayers, "Gets the max player count of the server at the specified index of the server list", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerSteamID, "Gets the host or GameServer SteamID64 of the server at the specified index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerTransport, "Gets the transport type ('steam' or 'udp') of the server at the specified index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerPing, "Gets the estimated Steam SDR ping in ms (-1 if unknown) of the server at the specified index", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerRegion, "Gets the auto-detected Steam SDR region tag of the server at the specified index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerTickRate, "Gets the advertised server tickrate in Hz (0 if unknown) at the specified index", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerListID, "Gets the unique Steam listing ID of the server at the specified index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerFriendCount, "Gets the number of online Steam friends playing on the server at the specified index", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerFriendNames, "Gets a comma-separated list of Steam friends playing on the server at the specified index", "string", "int index", false);

    // Steam Friends discovery & 1-click join
    DEFINE_UI_SCRIPTFUNC_NAMED(s, RefreshFriends, "Refreshes online Steam friends and returns the count", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendCount, "Gets the cached count of online Steam friends", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendName, "Gets the persona name of the Steam friend at index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendSteamID, "Gets the SteamID64 string of the Steam friend at index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendInServer, "Returns true if the Steam friend at index is currently in a match server", "bool", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendCanJoin, "Returns true if the Steam friend at index is in a joinable match", "bool", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendServerName, "Gets the server name the Steam friend at index is playing on", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendMap, "Gets the map the Steam friend at index is on", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendPlaylist, "Gets the playlist the Steam friend at index is playing", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendStatus, "Gets the status text of the Steam friend at index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, ConnectToFriend, "Joins the match server or party the Steam friend at index is in", "void", "int index", false);

    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerID, "Gets the ID of the most recent server", "string", "", false);

    // Steam session / lobby helpers
    DEFINE_UI_SCRIPTFUNC_NAMED(s, IsSteamReady, "Returns whether the Steamworks client API is initialized", "bool", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetLocalSteamID, "Gets the local player's SteamID64 string (empty if offline)", "string", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetHostedLobbyID, "Gets the active hosted Steam Lobby ID string (empty if none)", "string", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, OpenSteamLobbyInviteDialog, "Opens the Steam Friends invite dialog for the active hosted lobby", "bool", "", false);

    // Misc main menu functions
    DEFINE_UI_SCRIPTFUNC_NAMED(s, RequestEULAContents, "Requests the latest online EULA contents, calls UICodeCallback_OnEULARequestCompleted on completion", "void", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetPromoData, "Gets promo data for specified slot type", "string", "int slotType", false);

    // Functions for connecting to servers
    DEFINE_UI_SCRIPTFUNC_NAMED(s, ConnectToServer, "Joins server by SteamID64 (Steam SDR) or ip address and encryption key", "void", "string address, string key", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, ConnectToSteamID, "Joins a Steam host or GameServer directly by SteamID64 over Steam SDR", "void", "string steamId", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, ConnectToListedServer, "Joins listed server by index", "void", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, ConnectToHiddenServer, "Joins a Steam server directly by SteamID64 or listing ID", "void", "string targetId", false);

    Arenas_RegisterUIFunctions(s);

    // Steam Account-Synced Favorites & Server History
    DEFINE_UI_SCRIPTFUNC_NAMED(s, IsServerFavorite, "Returns whether the listed server at index is in the user's Steam account favorites", "bool", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SetServerFavorite, "Adds or removes the listed server at index in the user's Steam account favorites", "bool", "int index, bool favorite", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, IsServerInHistory, "Returns whether the listed server at index is in the user's Steam account play history", "bool", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetServerLastPlayed, "Gets the Unix timestamp when the user last played on the listed server at index", "int", "int index", false);

    // Steam Pre-Game Party / Squad System
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_Create, "Creates a Steam pre-game party lobby", "bool", "int maxMembers, bool friendsOnly", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_Leave, "Leaves the active Steam pre-game party lobby", "void", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_IsInParty, "Returns whether the local client is currently in a Steam party", "bool", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_IsLeader, "Returns whether the local client is the Steam party leader (or solo)", "bool", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberCount, "Gets the number of members in the active Steam party", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberName, "Gets the persona name of the Steam party member at index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberSteamID, "Gets the SteamID64 of the Steam party member at index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberLegend, "Gets the selected Legend ref or GUID of the Steam party member at index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberSkin, "Gets the selected Skin ref or GUID of the Steam party member at index", "string", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberReady, "Gets whether the Steam party member at index is ready", "bool", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberInMatch, "Gets whether the Steam party member at index is in a match", "bool", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberLevel, "Gets the D1 account level of the Steam party member at index", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberXP, "Gets the D1 account XP of the Steam party member at index", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberKills, "Gets the D1 career kills of the Steam party member at index", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberDeaths, "Gets the D1 career deaths of the Steam party member at index", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberWins, "Gets the D1 career wins of the Steam party member at index", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberDamage, "Gets the D1 career damage of the Steam party member at index", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberMatches, "Gets the D1 career matches played of the Steam party member at index", "int", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetMemberIsLeader, "Returns whether the Steam party member at index is party leader", "bool", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_SetLocalCosmetics, "Broadcasts local player Legend and Skin GUIDs to the Steam party without changing ready state", "void", "string legend, string skin", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_SetLocalState, "Broadcasts local player Legend, skin, and ready state to the Steam party", "void", "string legend, string skin, bool ready", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_SetPlaylist, "Sets the party target playlist and map (leader only)", "void", "string playlist, string map", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_GetPlaylist, "Gets the party leader's selected playlist", "string", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_SendChat, "Sends a text chat message to the active Steam party lobby", "bool", "string message", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_InviteFriend, "Invites the cached Skyhook friend at index into the Steam party", "bool", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_OpenInviteDialog, "Opens the Steam Friends invite overlay for the pre-game party", "bool", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_InviteSteamID, "Invites a Steam user by SteamID64 string to the active Steam party", "bool", "string steamId", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SteamParty_SetPrivacy, "Sets Steam pre-game party privacy (true = friends-only, false = public)", "void", "bool friendsOnly", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, Steam_IsOverlayAvailable, "Returns whether the Steam Overlay is initialized and enabled", "bool", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, Steam_GetServerTime, "Returns globally synced Steam UTC Unix timestamp in seconds for map rotations", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, Steam_OpenUserProfileOverlay, "Opens the Steam Overlay profile for the given SteamID64", "bool", "string steamId", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, Steam_OpenAddFriendOverlay, "Opens the Steam Overlay add-friend prompt for the given SteamID64", "bool", "string steamId", false);

    // Quick Match with Lowest-Ping Listen-Host Election
    DEFINE_UI_SCRIPTFUNC_NAMED(s, QuickMatch_Start, "Starts Steam Quick Match for playlist/map with lowest-ping listen-host election", "bool", "string playlist, string defaultMap", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, QuickMatch_Cancel, "Cancels active Steam Quick Match search or queue", "void", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, QuickMatch_IsActive, "Returns whether Steam Quick Match is currently searching or queuing", "bool", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, QuickMatch_GetStatus, "Gets the current human-readable Steam Quick Match status text", "string", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, QuickMatch_GetStage, "Gets the current Quick Match stage ('idle', 'searching', 'queuing', 'electing', 'hosting', 'connecting')", "string", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, QuickMatch_GetBotFill, "Returns whether Quick Match Bot Fill is enabled", "bool", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, QuickMatch_SetBotFill, "Enables or disables Quick Match Bot Fill when not enough humans are in queue", "void", "bool enabled", false);

    // Extended Steam Friends Party Helpers
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendInParty, "Returns true if the cached Steam friend at index is in a pre-game party", "bool", "int index", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, GetFriendCanJoinParty, "Returns true if the cached Steam friend at index has an open party slot", "bool", "int index", false);

    // Cloudflare D1 Stats & Loadout Persistence
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_Refresh, "Asynchronously refreshes the local player's D1 career stats & loadout", "void", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_IsLoaded, "Returns whether the local player's D1 stats profile has loaded", "bool", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetLevel, "Gets the local player's D1 career account level", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetXP, "Gets the local player's D1 career XP", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetKills, "Gets the local player's D1 career kills", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetDeaths, "Gets the local player's D1 career deaths", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetWins, "Gets the local player's D1 career wins", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetDamage, "Gets the local player's D1 career damage", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetMatches, "Gets the local player's D1 career matches played", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetRankedRP, "Gets the local player's D1 current Ranked RP", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetRankedRPPeak, "Gets the local player's D1 peak Ranked RP", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetRankedMatches, "Gets the local player's D1 Ranked matches played", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetRankedWins, "Gets the local player's D1 Ranked wins", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetRankedKills, "Gets the local player's D1 Ranked kills", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetRankedDeaths, "Gets the local player's D1 Ranked deaths", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetRankedDamage, "Gets the local player's D1 Ranked damage", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetRankedLadderPos, "Gets the local player's D1 global Ranked ladder position", "int", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetLoadoutJson, "Gets the local player's persisted cosmetic loadout JSON", "string", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_GetLoadoutSlot, "Gets one saved loadout value for the local player", "string", "string slotKey", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookStats_SaveLoadoutJson, "Saves the local player's cosmetic loadout JSON locally and to D1 when authorized", "bool", "string json", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookMigration_NotifyUserLeaveMatch, "Marks an intentional user disconnect so client-side host migration does not trigger", "void", "", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, SkyhookMigration_IsMigrating, "Returns true while zero-reload live host migration is in progress", "bool", "", false);

    // NOTE: plugin functions must always come after SDK functions!
    for (auto& callback : !PluginSystem()->GetRegisterUIScriptFuncsCallbacks())
    {
        // Register script functions inside plugins.
        callback.Function()(s);
    }
}

void Script_RegisterUIServerFunctions(CSquirrelVM* s)
{
    DEFINE_UI_SCRIPTFUNC_NAMED(s, CreateServer, "Starts server with the specified settings", "void", "string name, string description, string levelName, string playlistName, int visibilityMode", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, DestroyServer, "Shuts the local server down", "void", "", false);
}

//---------------------------------------------------------------------------------
// Purpose: console variables for scripts, these should not be used in engine/sdk code !!!
//---------------------------------------------------------------------------------
static ConVar settings_reflex("settings_reflex", "1", FCVAR_RELEASE, "Selected NVIDIA Reflex mode.", "0 = Off. 1 = On. 2 = On + Boost.");
static ConVar settings_antilag("settings_antilag", "1", FCVAR_RELEASE, "Selected AMD Anti-Lag mode.", "0 = Off. 1 = On.");

// NOTE: if we want to make a certain promo only show once, add the playerprofile flag to the cvar below. Current behavior = always show after game restart.
static ConVar promo_version_accepted("promo_version_accepted", "0", FCVAR_RELEASE, "The accepted promo version.");

//---------------------------------------------------------------------------------
// Purpose: script code class function registration
//---------------------------------------------------------------------------------
static void Script_RegisterClientEntityClassFuncs()
{
    v_Script_RegisterClientEntityClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterClientPlayerClassFuncs()
{
    v_Script_RegisterClientPlayerClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterClientAIClassFuncs()
{
    v_Script_RegisterClientAIClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterClientWeaponClassFuncs()
{
    v_Script_RegisterClientWeaponClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
    WeaponSpread_RegisterClientFunctions(g_clientScriptWeaponStruct);
    PluginSystem()->WeaponClassReady(g_clientScriptWeaponStruct, false);
}
//---------------------------------------------------------------------------------
static void Script_RegisterClientProjectileClassFuncs()
{
    v_Script_RegisterClientProjectileClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterClientTitanSoulClassFuncs()
{
    v_Script_RegisterClientTitanSoulClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterClientPlayerDecoyClassFuncs()
{
    v_Script_RegisterClientPlayerDecoyClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterClientFirstPersonProxyClassFuncs()
{
    v_Script_RegisterClientFirstPersonProxyClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}

void VScriptClient::Detour(const bool bAttach) const
{
    DetourSetup(&v_ClientScript_DebugScreenText, &ClientScript_DebugScreenText, bAttach);
    DetourSetup(&v_ClientScript_DebugScreenTextWithColor, &ClientScript_DebugScreenTextWithColor, bAttach);

    DetourSetup(&v_Script_RegisterClientEntityClassFuncs, &Script_RegisterClientEntityClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterClientPlayerClassFuncs, &Script_RegisterClientPlayerClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterClientAIClassFuncs, &Script_RegisterClientAIClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterClientWeaponClassFuncs, &Script_RegisterClientWeaponClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterClientProjectileClassFuncs, &Script_RegisterClientProjectileClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterClientTitanSoulClassFuncs, &Script_RegisterClientTitanSoulClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterClientPlayerDecoyClassFuncs, &Script_RegisterClientPlayerDecoyClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterClientFirstPersonProxyClassFuncs, &Script_RegisterClientFirstPersonProxyClassFuncs, bAttach);
}
