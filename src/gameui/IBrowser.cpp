/******************************************************************************
-------------------------------------------------------------------------------
File   : IBrowser.cpp
Purpose: Modern Steam-native Server Browser & Match Host front-end for Skyhook
-------------------------------------------------------------------------------
******************************************************************************/

#include "core/stdafx.h"
#include "core/init.h"
#include "core/resource.h"
#include "tier0/fasttimer.h"
#include "tier0/frametask.h"
#include "tier0/commandline.h"
#include "windows/id3dx.h"
#include "windows/console.h"
#include "windows/resource.h"
#include "engine/net.h"
#include "engine/cmd.h"
#include "engine/cmodel_bsp.h"
#include "engine/host.h"
#include "engine/host_state.h"
#ifndef CLIENT_DLL
#include "engine/server/server.h"
#endif // CLIENT_DLL
#include "engine/client/clientstate.h"
#include "networksystem/serverlisting.h"
#include "networksystem/pylon.h"
#include "networksystem/hostmanager.h"
#include "networksystem/listmanager.h"
#include "steamsdk/steamplatform.h"
#include "ebisusdk/EbisuSDK.h"
#include "rtech/playlists/playlists.h"
#include "common/callback.h"
#include "gameui/IBrowser.h"
#include "gameui/IConsole.h"
#include "gameui/imgui_system.h"
#include "imgui/misc/fonts/codicons.h"
#include "imgui/misc/ImGuiNotify.hpp"
#include "public/edict.h"
#include "game/shared/vscript_shared.h"
#include "game/server/gameinterface.h"

static ConCommand togglebrowser("togglebrowser", CBrowser::ToggleBrowser_f, "Show/hide the server browser", FCVAR_CLIENTDLL | FCVAR_RELEASE);

static bool IsPureDigits(const char* s)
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

static void PushPrimaryButtonColors()
{
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.188f, 0.200f, 0.239f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.247f, 0.263f, 0.314f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.302f, 0.322f, 0.380f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.330f, 0.350f, 0.415f, 0.90f));
}

#ifndef CLIENT_DLL
static void PushDangerButtonColors()
{
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.560f, 0.165f, 0.185f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.700f, 0.215f, 0.235f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.480f, 0.135f, 0.155f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.820f, 0.320f, 0.340f, 0.80f));
}

static void PushSuccessButtonColors()
{
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.125f, 0.440f, 0.290f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.165f, 0.560f, 0.370f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.100f, 0.360f, 0.240f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.240f, 0.780f, 0.510f, 0.75f));
}
#endif // !CLIENT_DLL

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
CBrowser::CBrowser(void)
    : m_reclaimFocusOnTokenField(false)
    , m_queryNewListNonRecursive(false)
    , m_queryGlobalBanList(false)
    , m_lockedIconShaderResource(nullptr)
    , m_hostMessageColor(0.55f, 0.60f, 0.68f, 1.00f)
    , m_hiddenServerMessageColor(0.24f, 0.84f, 0.55f, 1.00f)
{
    m_surfaceLabel = ICON_CI_GLOBE "  Server Browser###Server Browser";

    memset(m_serverTokenTextBuf, '\0', sizeof(m_serverTokenTextBuf));
    memset(m_serverAddressTextBuf, '\0', sizeof(m_serverAddressTextBuf));
    memset(m_serverNetKeyTextBuf, '\0', sizeof(m_serverNetKeyTextBuf));

    m_levelName = "mp_rr_canyonlands_mu1";
    m_modeName = "survival";
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
CBrowser::~CBrowser(void)
{
    Shutdown();
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
bool CBrowser::Init(void)
{
    SetStyleVar();

    HMODULE sdkModule = reinterpret_cast<HMODULE>(g_SDKDll.GetModuleBase());
    m_lockedIconDataResource = GetModuleResource(sdkModule, IDB_PNG2);

    const bool ret = LoadTextureBuffer(reinterpret_cast<unsigned char*>(m_lockedIconDataResource.m_pData), int(m_lockedIconDataResource.m_nSize),
        &m_lockedIconShaderResource, &m_lockedIconDataResource.m_nWidth, &m_lockedIconDataResource.m_nHeight);

    IM_ASSERT(ret && m_lockedIconShaderResource);
    return ret;
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void CBrowser::Shutdown(void)
{
    if (m_lockedIconShaderResource)
    {
        m_lockedIconShaderResource->Release();
        m_lockedIconShaderResource = nullptr;
    }
}

//-----------------------------------------------------------------------------
// Purpose: draws the main browser front-end
//-----------------------------------------------------------------------------
void CBrowser::RunFrame(void)
{
    if (!m_initialized)
    {
        Init();
        m_initialized = true;
    }

    Animate();
    RunTask();

    int baseWindowStyleVars = 0;
    ImVec2 minBaseWindowRect;

    if (m_surfaceStyle == ImGuiStyle_t::LEGACY)
    {
        minBaseWindowRect = ImVec2(619.f, 526.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ 6.f, 6.f }); baseWindowStyleVars++;
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);              baseWindowStyleVars++;
    }
    else
    {
        minBaseWindowRect = ImVec2(760.f, 480.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ 14.f, 12.f }); baseWindowStyleVars++;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, m_fadeAlpha);                 baseWindowStyleVars++;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, minBaseWindowRect);   baseWindowStyleVars++;

    if (m_activated && m_reclaimFocus)
    {
        ImGui::SetNextWindowFocus();
        m_reclaimFocus = false;
    }

    DrawSurface();
    ImGui::PopStyleVar(baseWindowStyleVars);
}

//-----------------------------------------------------------------------------
// Purpose: runs periodic browser tasks
//-----------------------------------------------------------------------------
void CBrowser::RunTask()
{
    static bool bInitialized = false;
    static CFastTimer timer;

    if (!bInitialized)
    {
        timer.Start();
        bInitialized = true;
    }

    if (timer.GetDurationInProgress().GetSeconds() > 1.5)
    {
        UpdateHostingStatus();
        timer.Start();
    }

    if (m_activated)
    {
        if (m_queryNewListNonRecursive)
        {
            m_queryNewListNonRecursive = false;
            RefreshServerList();
        }
    }
    else
    {
        m_reclaimFocusOnTokenField = true;
        m_queryNewListNonRecursive = true;
    }
}

//-----------------------------------------------------------------------------
// Purpose: draws the server browser's main surface
//-----------------------------------------------------------------------------
bool CBrowser::DrawSurface(void)
{
    if (!IsVisible())
        return false;

    if (!ImGui::Begin(m_surfaceLabel, &m_activated, ImGuiWindowFlags_None, &ResetInput))
    {
        ImGui::End();
        return false;
    }

    SetRect(1020.f, 580.f, 80.f, 44.f);

    if (ImGui::BeginTabBar("SkyhookBrowserTabs##ServerBrowser_DrawSurface", ImGuiTabBarFlags_None))
    {
        if (ImGui::BeginTabItem(ICON_CI_GLOBE "  Browse Servers##ServerBrowser_DrawSurface"))
        {
            ImGui::Spacing();
            DrawBrowserPanel();
            ImGui::EndTabItem();
        }
#ifndef CLIENT_DLL
        if (ImGui::BeginTabItem(ICON_CI_SERVER_ENVIRONMENT "  Host Match##ServerBrowser_DrawSurface"))
        {
            ImGui::Spacing();
            DrawHostPanel();
            ImGui::EndTabItem();
        }
#endif // !CLIENT_DLL

        if (ImGui::TabItemButton(ICON_CI_TERMINAL "##ServerBrowser_OpenConsole", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip))
        {
            g_Console.ToggleActive();
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Toggle Console");
        }

        ImGui::EndTabBar();
    }

    ImGui::End();
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: draws the Steam server browser tab
//-----------------------------------------------------------------------------
void CBrowser::DrawBrowserPanel(void)
{
    const ImGuiStyle& style = ImGui::GetStyle();

    // Top search & refresh bar
    size_t totalCount = 0;
    {
        AUTO_LOCK(g_ServerListManager.m_Mutex);
        totalCount = g_ServerListManager.m_vServerList.size();
    }

    char countBuf[48];
    V_snprintf(countBuf, sizeof(countBuf), "%zu %s", totalCount, totalCount == 1 ? "server" : "servers");
    const float countW = ImGui::CalcTextSize(countBuf).x + 12.0f;
    const float refreshW = ImGui::CalcTextSize(ICON_CI_REFRESH " Refresh").x + style.FramePadding.x * 2.0f + 4.0f;
    const float searchW = ImMax(180.0f, ImGui::GetContentRegionAvail().x - countW - refreshW - style.ItemSpacing.x * 2.0f);

    ImGui::SetNextItemWidth(searchW);
    if (ImGui::InputTextWithHint("##ServerSearch", ICON_CI_SEARCH "  Filter by server name, map, or playlist...",
        m_serverBrowserTextFilter.InputBuf, IM_ARRAYSIZE(m_serverBrowserTextFilter.InputBuf)))
    {
        m_serverBrowserTextFilter.Build();
    }

    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.60f, 0.68f, 1.00f));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(countBuf);
    ImGui::PopStyleColor();

    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - refreshW);
    PushPrimaryButtonColors();
    if (ImGui::Button(ICON_CI_REFRESH " Refresh##ServerBrowser_DrawBrowserPanel", ImVec2(refreshW, 0.0f)))
    {
        m_serverListMessage.clear();
        RefreshServerList();
    }
    ImGui::PopStyleColor(4);

    if (!m_serverListMessage.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.00f));
        ImGui::TextWrapped("%s", m_serverListMessage.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::Spacing();

    // Server list table
    const float footerHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() + 14.0f;
    const ImGuiTableFlags tableFlags =
        ImGuiTableFlags_RowBg |
        ImGuiTableFlags_BordersInnerH |
        ImGuiTableFlags_BordersOuter |
        ImGuiTableFlags_Resizable |
        ImGuiTableFlags_ScrollY;

    bool wasEmpty = false;
    if (ImGui::BeginTable("##ServerBrowser_DrawBrowserPanel_ServerListTable", 6, tableFlags, ImVec2(0.0f, -footerHeight)))
    {
        ImGui::TableSetupColumn("Server", ImGuiTableColumnFlags_WidthStretch, 30.0f);
        ImGui::TableSetupColumn("Relay", ImGuiTableColumnFlags_WidthFixed, 76.0f);
        ImGui::TableSetupColumn("Map", ImGuiTableColumnFlags_WidthStretch, 22.0f);
        ImGui::TableSetupColumn("Playlist", ImGuiTableColumnFlags_WidthStretch, 14.0f);
        ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 78.0f);

        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        g_ServerListManager.m_Mutex.Lock();
        vector<const NetGameServer_t*> filteredServers;

        for (size_t i = 0; i < g_ServerListManager.m_vServerList.size(); i++)
        {
            const NetGameServer_t& server = g_ServerListManager.m_vServerList[i];
            const char* pszHostName = server.name.c_str();
            const char* pszHostMap = server.map.c_str();
            const char* pszPlaylist = server.playlist.c_str();

            if (m_serverBrowserTextFilter.PassFilter(pszHostName, &pszHostName[server.name.length()])
                || m_serverBrowserTextFilter.PassFilter(pszHostMap, &pszHostMap[server.map.length()])
                || m_serverBrowserTextFilter.PassFilter(pszPlaylist, &pszPlaylist[server.playlist.length()]))
            {
                filteredServers.push_back(&server);
            }
        }

        wasEmpty = filteredServers.empty();
        if (!wasEmpty)
        {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(filteredServers.size()));

            while (clipper.Step())
            {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
                {
                    const NetGameServer_t* const server = filteredServers[i];
                    const ImGuiTextFlags textFlags = ImGuiTextFlags_NoWidthForLargeClippedText;

                    ImGui::TableNextRow();

                    // Server Name
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    const char* const pszHostName = server->name.c_str();
                    ImGui::TextEx(pszHostName, &pszHostName[server->name.length()], textFlags);
                    if (!server->description.empty() && ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("%s", server->description.c_str());
                    }

                    // Transport / Relay badge
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    const bool isSdr = (server->transport == "steam" || server->transport.empty());
                    if (isSdr)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.24f, 0.84f, 0.55f, 1.00f));
                        ImGui::TextUnformatted(ICON_CI_SHIELD " SDR");
                        ImGui::PopStyleColor();
                    }
                    else
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.66f, 0.69f, 0.76f, 1.00f));
                        ImGui::TextUnformatted(ICON_CI_PLUG " UDP");
                        ImGui::PopStyleColor();
                    }

                    // Map
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.78f, 0.82f, 0.89f, 1.00f));
                    const char* const pszHostMap = server->map.c_str();
                    ImGui::TextEx(pszHostMap, &pszHostMap[server->map.length()], textFlags);
                    ImGui::PopStyleColor();

                    // Playlist
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.68f, 0.74f, 0.84f, 1.00f));
                    const char* const pszPlaylist = server->playlist.c_str();
                    ImGui::TextEx(pszPlaylist, &pszPlaylist[server->playlist.length()], textFlags);
                    ImGui::PopStyleColor();

                    // Players
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    const std::string playerNums = Format("%d / %d", server->numPlayers, server->maxPlayers);
                    ImGui::TextUnformatted(playerNums.c_str());

                    // Connect Action
                    ImGui::TableNextColumn();
                    ImGui::PushID(i);
                    PushPrimaryButtonColors();
                    if (ImGui::Button("Join", ImVec2(-FLT_MIN, 0.0f)))
                    {
                        g_ServerListManager.ConnectToServerById(server->serverId);
                    }
                    ImGui::PopStyleColor(4);
                    ImGui::PopID();
                }
            }
        }

        filteredServers.clear();
        g_ServerListManager.m_Mutex.Unlock();
        ImGui::EndTable();

        if (wasEmpty)
        {
            const ImVec2 tblMin = ImGui::GetItemRectMin();
            const ImVec2 tblMax = ImGui::GetItemRectMax();
            const char* const emptyMsg = IsSteamInitialized()
                ? "No Steam lobbies or dedicated servers found. Host a match or click Refresh."
                : "Steam is offline. Start Steam to discover servers, or use Direct Connect below.";
            const ImVec2 msgSz = ImGui::CalcTextSize(emptyMsg);
            const ImVec2 msgPos(
                tblMin.x + ImMax(12.0f, (tblMax.x - tblMin.x - msgSz.x) * 0.5f),
                tblMin.y + 34.0f + ImMax(12.0f, (tblMax.y - tblMin.y - 34.0f - msgSz.y) * 0.5f));
            ImGui::GetWindowDrawList()->AddText(
                msgPos,
                ImGui::ColorConvertFloat4ToU32(ImVec4(0.47f, 0.49f, 0.55f, m_fadeAlpha)),
                emptyMsg);
        }
    }

    // Bottom Direct / SteamID Connect Footer
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.60f, 0.68f, 1.00f));
    ImGui::TextUnformatted(ICON_CI_LINK "  Direct Connect (SteamID64 over SDR, or IP:Port over UDP)");
    ImGui::PopStyleColor();

    const float availW = ImGui::GetContentRegionAvail().x;
    const float connectBtnW = 112.0f;
    const float keyW = ImMax(150.0f, (availW - connectBtnW - style.ItemSpacing.x * 2.0f) * 0.36f);
    const float addrW = ImMax(180.0f, availW - keyW - connectBtnW - style.ItemSpacing.x * 2.0f);

    ImGui::SetNextItemWidth(addrW);
    ImGui::InputTextWithHint("##ServerBrowser_DirectTarget", "SteamID64 (SDR) or IP:Port (UDP)", m_serverAddressTextBuf, sizeof(m_serverAddressTextBuf));

    ImGui::SameLine();
    ImGui::SetNextItemWidth(keyW);
    ImGui::InputTextWithHint("##ServerBrowser_DirectKey", "NetKey (optional)", m_serverNetKeyTextBuf, sizeof(m_serverNetKeyTextBuf));

    ImGui::SameLine();
    PushPrimaryButtonColors();
    if (ImGui::Button(ICON_CI_PLAY " Connect##ServerBrowser_DirectConnect", ImVec2(connectBtnW, 0.0f)))
    {
        if (m_serverAddressTextBuf[0])
        {
            if (IsPureDigits(m_serverAddressTextBuf))
            {
                const uint64_t targetSteamId = strtoull(m_serverAddressTextBuf, nullptr, 10);
                if (targetSteamId != 0 && IsSteamInitialized())
                {
                    ServerList_SetSteamSessionTicketCVars(targetSteamId);
                    const std::string virtualIp = SteamPlatform::FormatSteamVirtualIPv6(targetSteamId);
                    g_ServerListManager.ConnectToServer(virtualIp, SteamPlatform::kSteamVirtualServerPort, m_serverNetKeyTextBuf);
                }
                else
                {
                    ImGui::InsertNotification({ ImGuiToastType::Error, 4000, "Steam must be running to connect by SteamID64." });
                }
            }
            else
            {
                if (IsSteamInitialized())
                    ServerList_SetSteamSessionTicketCVars(0);
                g_ServerListManager.ConnectToServer(m_serverAddressTextBuf, m_serverNetKeyTextBuf);
            }
        }
    }
    ImGui::PopStyleColor(4);
}

//-----------------------------------------------------------------------------
// Purpose: refreshes the Steam server list asynchronously
//-----------------------------------------------------------------------------
void CBrowser::RefreshServerList(void)
{
    Msg(eDLL_T::CLIENT, "Refreshing Steam server list...\n");

    std::thread request([&]
        {
            std::string serverListMessage;
            size_t numServers;
            g_ServerListManager.RefreshServerList(serverListMessage, numServers);

            g_TaskQueue.Dispatch([&, serverListMessage]
                {
                    SetServerListMessage(serverListMessage.c_str());
                }, 0);
        }
    );

    request.detach();
}

//-----------------------------------------------------------------------------
// Purpose: kept for header compatibility (unused in Steam-native browser)
//-----------------------------------------------------------------------------
void CBrowser::HiddenServersModal(void)
{
}

void CBrowser::HandleInvalidFields(const bool offline)
{
    if (!offline && m_serverName.empty())
    {
        m_hostMessage = "Server name is required for Friends/Public lobbies.";
        m_hostMessageColor = ImVec4(0.95f, 0.42f, 0.42f, 1.00f);
    }
    else if (m_levelName.empty())
    {
        m_hostMessage = "Please choose a map.";
        m_hostMessageColor = ImVec4(0.95f, 0.42f, 0.42f, 1.00f);
    }
    else if (m_modeName.empty())
    {
        m_hostMessage = "Please choose a playlist / mode.";
        m_hostMessageColor = ImVec4(0.95f, 0.42f, 0.42f, 1.00f);
    }
}

//-----------------------------------------------------------------------------
// Purpose: draws the Steam Lobby & Match Host panel
//-----------------------------------------------------------------------------
void CBrowser::DrawHostPanel(void)
{
#ifndef CLIENT_DLL
    const ImGuiStyle& style = ImGui::GetStyle();
    const bool serverActive = g_pServer->IsActive();
    const bool clientActive = g_pClientState->IsActive();
    const bool isOffline = pylon_host_visibility.GetInt() == (int)ServerVisibility_e::OFFLINE;
    const bool hasName = isOffline ? true : !m_serverName.empty();

    if (ImGui::BeginTable("##HostSplitLayout", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody))
    {
        ImGui::TableSetupColumn("Config", ImGuiTableColumnFlags_WidthStretch, 56.0f);
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch, 44.0f);
        ImGui::TableNextRow();

        // -----------------------------------------------------------------
        // Left Column: Match & Steam Lobby Configuration
        // -----------------------------------------------------------------
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.059f, 0.075f, 0.98f));
        if (ImGui::BeginChild("##HostConfigCard", ImVec2(0.0f, 272.0f), ImGuiChildFlags_Borders))
        {
            ImGui::PushFont(ImguiSystem()->GetBoldFont());
            ImGui::TextUnformatted(ICON_CI_SETTINGS_GEAR "  Match Configuration");
            ImGui::PopFont();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputTextWithHint("##HostServerName", "Match name (shown in Steam browser)", &m_serverName))
            {
                hostname->SetValue(m_serverName.c_str());
            }

            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputTextWithHint("##HostServerDesc", "Description (optional)", &m_serverDescription))
            {
                hostdesc.SetValue(m_serverDescription.c_str());
            }

            ImGui::Spacing();

            const float comboW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) * 0.5f;
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));

            ImGui::BeginGroup();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.58f, 0.64f, 0.72f, 1.00f));
            ImGui::TextUnformatted("Map");
            ImGui::PopStyleColor();
            ImGui::SetNextItemWidth(comboW);
            if (ImGui::BeginCombo("##HostMapCombo", m_levelName.c_str()))
            {
                g_InstalledMapsMutex.Lock();
                for (const CUtlString& mapName : g_InstalledMaps)
                {
                    const char* const cachedMapName = mapName.String();
                    if (ImGui::Selectable(cachedMapName, mapName.IsEqual_CaseInsensitive(m_levelName.c_str())))
                        m_levelName = cachedMapName;
                }
                g_InstalledMapsMutex.Unlock();
                ImGui::EndCombo();
            }
            ImGui::EndGroup();

            ImGui::SameLine();

            ImGui::BeginGroup();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.58f, 0.64f, 0.72f, 1.00f));
            ImGui::TextUnformatted("Playlist / Mode");
            ImGui::PopStyleColor();
            ImGui::SetNextItemWidth(comboW);
            if (ImGui::BeginCombo("##HostModeCombo", m_modeName.c_str()))
            {
                for (const CUtlString& playlist : g_vecAllPlaylists)
                {
                    const char* const cachedPlaylists = playlist.String();
                    if (ImGui::Selectable(cachedPlaylists, playlist.IsEqual_CaseInsensitive(m_modeName.c_str())))
                        m_modeName = cachedPlaylists;
                }
                ImGui::EndCombo();
            }
            ImGui::EndGroup();
            ImGui::PopStyleVar();

            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.58f, 0.64f, 0.72f, 1.00f));
            ImGui::TextUnformatted("Steam Lobby Visibility");
            ImGui::PopStyleColor();

            const int curVis = pylon_host_visibility.GetInt();
            const float segW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x * 2.0f) / 3.0f;

            auto drawVisButton = [&](const char* label, int visVal)
            {
                const bool active = (curVis == visVal);
                if (active) PushPrimaryButtonColors();
                if (ImGui::Button(label, ImVec2(segW, 0.0f)))
                    pylon_host_visibility.SetValue(visVal);
                if (active) ImGui::PopStyleColor(4);
            };

            drawVisButton(ICON_CI_LOCK " Offline##VisOff", ServerVisibility_e::OFFLINE);
            ImGui::SameLine();
            drawVisButton(ICON_CI_PERSON " Friends##VisFriends", ServerVisibility_e::HIDDEN);
            ImGui::SameLine();
            drawVisButton(ICON_CI_GLOBE " Public##VisPublic", ServerVisibility_e::PUBLIC);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // -----------------------------------------------------------------
        // Right Column: Live Steam SDR / Lobby Status & Primary Controls
        // -----------------------------------------------------------------
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.059f, 0.075f, 0.98f));
        if (ImGui::BeginChild("##HostStatusCard", ImVec2(0.0f, 272.0f), ImGuiChildFlags_Borders))
        {
            ImGui::PushFont(ImguiSystem()->GetBoldFont());
            ImGui::TextUnformatted(ICON_CI_RADIO_TOWER "  Steam Network & Controls");
            ImGui::PopFont();
            ImGui::Separator();
            ImGui::Spacing();

            const bool steamReady = SteamPlatform::IsInitialized();
            const uint64_t mySteamId = SteamPlatform::GetSteamID();
            const uint64_t lobbyId = SteamPlatform::GetHostedLobbyID();
            const std::string sdrStatus = SteamPlatform::GetRelayNetworkStatusString(false);

            // Live status pill
            if (lobbyId != 0)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.24f, 0.84f, 0.55f, 1.00f));
                ImGui::TextUnformatted(ICON_CI_CHECK "  Steam Lobby Live");
                ImGui::PopStyleColor();
            }
            else if (steamReady)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.84f, 0.86f, 0.90f, 1.00f));
                ImGui::TextUnformatted(ICON_CI_SHIELD "  Steam Ready");
                ImGui::PopStyleColor();
            }
            else
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.72f, 0.26f, 1.00f));
                ImGui::TextUnformatted(ICON_CI_WARNING "  Steam Offline");
                ImGui::PopStyleColor();
            }

            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.65f, 0.70f, 0.78f, 1.00f));
            ImGui::TextWrapped("Relay: %s", sdrStatus.c_str());
            if (mySteamId != 0)
            {
                ImGui::PushFont(ImguiSystem()->GetMonoFont());
                ImGui::Text("SteamID: %llu", static_cast<unsigned long long>(mySteamId));
                if (lobbyId != 0)
                    ImGui::Text("LobbyID: %llu", static_cast<unsigned long long>(lobbyId));
                ImGui::PopFont();
            }
            ImGui::PopStyleColor();

            if (!m_hostMessage.empty())
            {
                ImGui::Spacing();
                ImGui::TextColored(m_hostMessageColor, "%s", m_hostMessage.c_str());
            }

            // Invite & Copy quick actions
            if (steamReady && mySteamId != 0)
            {
                ImGui::Spacing();
                const float halfW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) * 0.5f;

                if (lobbyId != 0)
                {
                    PushSuccessButtonColors();
                    if (ImGui::Button(ICON_CI_PERSON " Invite Friends", ImVec2(halfW, 0.0f)))
                    {
                        SteamPlatform::OpenLobbyInviteDialog();
                    }
                    ImGui::PopStyleColor(4);
                    ImGui::SameLine();
                }

                if (ImGui::Button(ICON_CI_COPY " Copy SteamID", ImVec2(lobbyId != 0 ? halfW : -FLT_MIN, 0.0f)))
                {
                    char idBuf[32];
                    V_snprintf(idBuf, sizeof(idBuf), "%llu", static_cast<unsigned long long>(mySteamId));
                    ImGui::SetClipboardText(idBuf);
                    ImGui::InsertNotification({ ImGuiToastType::Success, 2500, "Copied SteamID (%s) to clipboard", idBuf });
                }
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Primary Start / Stop / Change Level buttons
            if (!g_pHostState->m_bActiveGame)
            {
                PushPrimaryButtonColors();
                if (ImGui::Button(ICON_CI_PLAY "  Start Match##ServerBrowser_Start", ImVec2(-FLT_MIN, 38.0f)))
                {
                    m_hostMessage.clear();
                    if (hasName && !m_levelName.empty() && !m_modeName.empty())
                    {
                        g_ServerHostManager.LaunchServer(m_levelName.c_str(), m_modeName.c_str());
                    }
                    else
                    {
                        HandleInvalidFields(isOffline);
                    }
                }
                ImGui::PopStyleColor(4);
            }
            else
            {
                PushDangerButtonColors();
                if (ImGui::Button(ICON_CI_DEBUG_STOP "  Stop Server##ServerBrowser_Stop", ImVec2(-FLT_MIN, 36.0f)))
                {
                    ProcessCommand("LeaveMatch");
                    g_pHostState->m_iNextState = HostStates_t::HS_GAME_SHUTDOWN;
                }
                ImGui::PopStyleColor(4);

                ImGui::Spacing();
                PushPrimaryButtonColors();
                if (ImGui::Button(ICON_CI_REFRESH "  Change Level##ServerBrowser_ChangeLevel", ImVec2(-FLT_MIN, 34.0f)))
                {
                    if (!m_levelName.empty() && !m_modeName.empty())
                    {
                        g_ServerHostManager.ChangeLevel(m_levelName.c_str(), m_modeName.c_str());
                    }
                    else
                    {
                        HandleInvalidFields(isOffline);
                    }
                }
                ImGui::PopStyleColor(4);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        ImGui::EndTable();
    }

    // Collapsible Developer & Server Maintenance Tools
    ImGui::Spacing();
    if (ImGui::CollapsingHeader(ICON_CI_TOOLS "  Developer & Server Tools"))
    {
        ImGui::Spacing();
        const float colW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x * 2.0f) / 3.0f;

        if (ImGui::Button("Reparse Scripts", ImVec2(colW, 30.0f)))
        {
            Msg(eDLL_T::ENGINE, "Reparsing all scripts on %s\n", serverActive ? "server and client" : "client");
            Host_ReparseAllScripts();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload Playlists", ImVec2(colW, 30.0f)))
        {
            v_Playlists_Download_f();
            Playlists_SDKInit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload Banlist", ImVec2(colW, 30.0f)))
        {
            g_BanSystem.Clear();
            g_BanSystem.LoadList();
        }

        if (serverActive)
        {
            if (ImGui::Button("Reparse Weapons", ImVec2(colW, 30.0f)))
            {
                Msg(eDLL_T::ENGINE, "Reparsing weapon data on %s\n", clientActive ? "server and client" : "server");
                ProcessCommand("weapon_reparse");
            }
            ImGui::SameLine();
            if (ImGui::Button("Reparse AI", ImVec2(colW, 30.0f)))
            {
                ProcessCommand("aisettings_reparse");
                if (g_pClientState->IsActive())
                    ProcessCommand("aisettings_reparse_client");
            }
            ImGui::SameLine();
            if (ImGui::Button("Reload NavMesh", ImVec2(colW, 30.0f)))
            {
                ProcessCommand("navmesh_hotswap");
            }

            if (ImGui::Button("Rebuild AI Network", ImVec2(colW, 30.0f)))
            {
                ProcessCommand("BuildAINFile");
            }
        }
    }
#endif // !CLIENT_DLL
}

//-----------------------------------------------------------------------------
// Purpose: updates the Steam lobby hosting status shown in the UI
//-----------------------------------------------------------------------------
void CBrowser::UpdateHostingStatus(void)
{
#ifndef CLIENT_DLL
    assert(g_pHostState && g_pCVar);

    const bool isRealMap = g_pServer->IsActive() && g_pHostState->m_levelName[0] && V_stricmp(g_pHostState->m_levelName, "mp_lobby") != 0;
    const HostStatus_e hostStatus = (pylon_host_visibility.GetInt() != ServerVisibility_e::OFFLINE && isRealMap)
        ? HostStatus_e::HOSTING
        : HostStatus_e::NOT_HOSTING;

    g_ServerHostManager.SetHostStatus(hostStatus);

    if (hostStatus == HostStatus_e::NOT_HOSTING)
    {
        m_hostToken.clear();
        if (m_hostMessage.rfind("Steam Lobby", 0) == 0 || m_hostMessage.rfind("Publishing", 0) == 0)
        {
            m_hostMessage.clear();
        }
        return;
    }

    const uint64_t lobbyId = SteamPlatform::GetHostedLobbyID();
    if (lobbyId != 0)
    {
        m_hostToken = std::to_string(lobbyId);
        m_hostMessage = "Steam Lobby active (visible to players).";
        m_hostMessageColor = ImVec4(0.24f, 0.84f, 0.55f, 1.00f);
    }
    else if (SteamPlatform::IsInitialized())
    {
        m_hostMessage = "Publishing Steam Lobby...";
        m_hostMessageColor = ImVec4(0.95f, 0.78f, 0.28f, 1.00f);
    }
    else
    {
        m_hostMessage = "Steam offline (hosting local UDP only).";
        m_hostMessageColor = ImVec4(0.95f, 0.56f, 0.24f, 1.00f);
    }
#endif // !CLIENT_DLL
}

void CBrowser::SendHostingPostRequest(NetGameServer_t& /*gameServer*/)
{
}

void CBrowser::InstallHostingDetails(const bool /*postFailed*/, const string& /*hostMessage*/, const string& /*hostToken*/, const CNetAdr& /*hostIp*/)
{
}

//-----------------------------------------------------------------------------
// Purpose: processes submitted commands for the main thread
//-----------------------------------------------------------------------------
void CBrowser::ProcessCommand(const char* pszCommand) const
{
    Cbuf_AddText(Cbuf_GetCurrentPlayer(), pszCommand, cmd_source_t::kCommandSrcCode);
}

//-----------------------------------------------------------------------------
// Purpose: toggles the server browser
//-----------------------------------------------------------------------------
void CBrowser::ToggleBrowser_f()
{
    g_Browser.ToggleActive();
}

///////////////////////////////////////////////////////////////////////////////
CBrowser g_Browser;
