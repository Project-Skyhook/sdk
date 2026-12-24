/******************************************************************************
-------------------------------------------------------------------------------
File   : IBrowser.cpp
Purpose: Skyhook Source 2 / Apex Crimson Server Browser, Match Host & Live Mode Settings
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

// =============================================================================
// Skyhook Apex Crimson Color Helpers & Custom Widgets
// =============================================================================
namespace
{
    const ImVec4 kCardBg        (0.078f, 0.090f, 0.114f, 0.99f);
    const ImVec4 kInputBg       (0.055f, 0.063f, 0.082f, 1.00f);
    const ImVec4 kLabelCol      (0.545f, 0.580f, 0.647f, 1.00f);
    const ImVec4 kDimCol        (0.365f, 0.396f, 0.459f, 1.00f);
    const ImVec4 kCrimson       (0.882f, 0.255f, 0.255f, 1.00f); // #e14141
    const ImVec4 kCrimsonHover  (0.949f, 0.329f, 0.329f, 1.00f); // #f25454
    const ImVec4 kCrimsonSoft   (0.882f, 0.255f, 0.255f, 0.17f);
    const ImVec4 kCrimsonBorder (0.882f, 0.255f, 0.255f, 0.50f);
    const ImVec4 kGreen         (0.196f, 0.835f, 0.514f, 1.00f); // #32d583
    const ImVec4 kAmber         (0.961f, 0.725f, 0.259f, 1.00f); // #f5b942

    bool IsPureDigits(const char* s)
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

    bool ContainsCaseInsensitive(const std::string& haystack, const char* needle)
    {
        if (!needle || !needle[0])
            return true;
        return V_stristr(haystack.c_str(), needle) != nullptr;
    }

    void PushNeutralButtonColors()
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.106f, 0.122f, 0.157f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.145f, 0.169f, 0.216f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.184f, 0.212f, 0.271f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.00f, 1.00f, 1.00f, 0.11f));
    }

    void PushCrimsonButtonColors()
    {
        ImGui::PushStyleColor(ImGuiCol_Button, kCrimson);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kCrimsonHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.750f, 0.196f, 0.196f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.00f, 1.00f, 1.00f, 0.12f));
    }

    void PushCrimsonChipColors()
    {
        ImGui::PushStyleColor(ImGuiCol_Button, kCrimsonSoft);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.882f, 0.255f, 0.255f, 0.26f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.882f, 0.255f, 0.255f, 0.34f));
        ImGui::PushStyleColor(ImGuiCol_Border, kCrimsonBorder);
    }

    void PushDangerButtonColors()
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.725f, 0.169f, 0.153f, 0.96f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.835f, 0.212f, 0.196f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.580f, 0.130f, 0.120f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.00f, 1.00f, 1.00f, 0.14f));
    }

    void PushSuccessSoftButtonColors()
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.196f, 0.835f, 0.514f, 0.14f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.196f, 0.835f, 0.514f, 0.24f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.196f, 0.835f, 0.514f, 0.32f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.196f, 0.835f, 0.514f, 0.42f));
    }

    // Sleek full-row pill toggle switch matching the Skyhook Apex Crimson mockup
    bool DrawToggleSwitchRow(const char* id, const char* label, const char* sublabel, bool* value, float alpha)
    {
        const float w = ImGui::GetContentRegionAvail().x;
        constexpr float h = 34.0f;
        const ImVec2 pos = ImGui::GetCursorScreenPos();

        bool changed = false;
        if (ImGui::InvisibleButton(id, ImVec2(w, h)))
        {
            *value = !(*value);
            changed = true;
        }

        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* const dl = ImGui::GetWindowDrawList();

        const ImU32 bgCol = ImGui::ColorConvertFloat4ToU32(ImVec4(
            kInputBg.x, kInputBg.y, kInputBg.z, alpha));
        const ImU32 bdCol = hovered
            ? ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.20f * alpha))
            : ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.08f * alpha));

        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), bgCol, 4.0f);
        dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), bdCol, 4.0f);

        // Label + optional dim sublabel
        const ImVec2 lblSz = ImGui::CalcTextSize(label);
        const float textY = pos.y + (h - lblSz.y) * 0.5f;
        dl->AddText(ImVec2(pos.x + 10.0f, textY),
            ImGui::ColorConvertFloat4ToU32(ImVec4(0.93f, 0.94f, 0.97f, alpha)), label);

        if (sublabel && sublabel[0])
        {
            dl->AddText(ImVec2(pos.x + 10.0f + lblSz.x + 5.0f, textY),
                ImGui::ColorConvertFloat4ToU32(ImVec4(kDimCol.x, kDimCol.y, kDimCol.z, alpha)), sublabel);
        }

        // Right-aligned 32x18 pill switch
        constexpr float swW = 32.0f;
        constexpr float swH = 18.0f;
        const ImVec2 swMin(pos.x + w - swW - 10.0f, pos.y + (h - swH) * 0.5f);
        const ImVec2 swMax(swMin.x + swW, swMin.y + swH);

        const ImU32 trackCol = *value
            ? ImGui::ColorConvertFloat4ToU32(ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, 0.22f * alpha))
            : ImGui::ColorConvertFloat4ToU32(ImVec4(0.149f, 0.173f, 0.220f, alpha));
        const ImU32 trackBorder = *value
            ? ImGui::ColorConvertFloat4ToU32(ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, 0.55f * alpha))
            : ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.10f * alpha));

        dl->AddRectFilled(swMin, swMax, trackCol, swH * 0.5f);
        dl->AddRect(swMin, swMax, trackBorder, swH * 0.5f);

        const float knobR = 6.0f;
        const float knobX = *value ? (swMax.x - 3.0f - knobR) : (swMin.x + 3.0f + knobR);
        const float knobY = swMin.y + swH * 0.5f;
        const ImU32 knobCol = *value
            ? ImGui::ColorConvertFloat4ToU32(ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, alpha))
            : ImGui::ColorConvertFloat4ToU32(ImVec4(0.604f, 0.639f, 0.698f, alpha));

        dl->AddCircleFilled(ImVec2(knobX, knobY), knobR, knobCol);
        return changed;
    }

    // Draws a compact rounded capacity bar
    void DrawCapacityBar(const ImVec2& pos, float width, float height, int cur, int maxVal, float alpha)
    {
        const float frac = (maxVal > 0) ? ImClamp(static_cast<float>(cur) / static_cast<float>(maxVal), 0.0f, 1.0f) : 0.0f;
        const bool isFull = (maxVal > 0 && cur >= maxVal);
        ImDrawList* const dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height),
            ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.08f * alpha)), height * 0.5f);
        if (frac > 0.0f)
        {
            const ImVec4 fill = isFull ? ImVec4(0.941f, 0.267f, 0.220f, alpha) : ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, alpha);
            dl->AddRectFilled(pos, ImVec2(pos.x + ImMax(height, width * frac), pos.y + height),
                ImGui::ColorConvertFloat4ToU32(fill), height * 0.5f);
        }
    }

    bool MatchesModeFilter(const std::string& playlist, const std::string& map, int modeFilter)
    {
        switch (modeFilter)
        {
        case 1: // Battle Royale
            return ContainsCaseInsensitive(playlist, "survival") && !ContainsCaseInsensitive(playlist, "firingrange");
        case 2: // TDM / CTF
            return ContainsCaseInsensitive(playlist, "tdm") || ContainsCaseInsensitive(playlist, "ctf");
        case 3: // Arenas
            return ContainsCaseInsensitive(playlist, "arena") || ContainsCaseInsensitive(map, "arena") || ContainsCaseInsensitive(map, "aqueduct");
        case 4: // Firing Range
            return ContainsCaseInsensitive(playlist, "firingrange") || ContainsCaseInsensitive(map, "staging");
        default:
            return true;
        }
    }
}

//-----------------------------------------------------------------------------
// Purpose:
//-----------------------------------------------------------------------------
CBrowser::CBrowser(void)
    : m_reclaimFocusOnTokenField(false)
    , m_queryNewListNonRecursive(false)
    , m_queryGlobalBanList(false)
    , m_lockedIconShaderResource(nullptr)
    , m_modeFilter(0)
    , m_hostMessageColor(kLabelCol)
    , m_hiddenServerMessageColor(kGreen)
    , m_maxPlayers(60)
    , m_squadSize(0)
    , m_botCount(6)
    , m_showServerTools(false)
    , m_frCombatDummies(false)
    , m_frThirdPerson(false)
    , m_frFriendlyFire(false)
{
    m_surfaceLabel = ICON_CI_GLOBE "  Skyhook Server Browser###Server Browser";

    memset(m_serverTokenTextBuf, '\0', sizeof(m_serverTokenTextBuf));
    memset(m_serverAddressTextBuf, '\0', sizeof(m_serverAddressTextBuf));
    memset(m_serverNetKeyTextBuf, '\0', sizeof(m_serverNetKeyTextBuf));
    memset(m_playlistVarFilter, '\0', sizeof(m_playlistVarFilter));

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
        minBaseWindowRect = ImVec2(880.f, 540.f);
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

    if (!ImGui::Begin(m_surfaceLabel, &m_activated, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse, &ResetInput))
    {
        ImGui::End();
        return false;
    }

    SetRect(1080.f, 600.f, 70.f, 44.f);

    size_t serverCount = 0;
    {
        AUTO_LOCK(g_ServerListManager.m_Mutex);
        serverCount = g_ServerListManager.m_vServerList.size();
    }

    char browseTabLabel[64];
    V_snprintf(browseTabLabel, sizeof(browseTabLabel), ICON_CI_GLOBE "  Browse Servers (%zu)###TabBrowse", serverCount);

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 7.0f));
    if (ImGui::BeginTabBar("SkyhookBrowserTabs##ServerBrowser_DrawSurface", ImGuiTabBarFlags_None))
    {
        if (ImGui::BeginTabItem(browseTabLabel))
        {
            ImGui::PopStyleVar();
            ImGui::Spacing();
            DrawBrowserPanel();
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 7.0f));
            ImGui::EndTabItem();
        }

#ifndef CLIENT_DLL
        if (ImGui::BeginTabItem(ICON_CI_SERVER_ENVIRONMENT "  Host Match###TabHost"))
        {
            ImGui::PopStyleVar();
            ImGui::Spacing();
            DrawHostPanel();
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 7.0f));
            ImGui::EndTabItem();
        }

        // Dynamic live Match Settings tab — only shown when you are the host inside an active game/match!
        const bool isLiveHostMatch = g_pServer && g_pServer->IsActive()
            && g_pHostState && g_pHostState->m_levelName[0]
            && V_stricmp(g_pHostState->m_levelName, "mp_lobby") != 0;

        if (isLiveHostMatch)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.96f, 0.98f, 1.00f));
            const bool openModeTab = ImGui::BeginTabItem(ICON_CI_SETTINGS "  Match Settings###TabLiveSettings");
            ImGui::PopStyleColor();
            if (openModeTab)
            {
                ImGui::PopStyleVar();
                ImGui::Spacing();
                DrawLiveMatchSettingsPanel();
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 7.0f));
                ImGui::EndTabItem();
            }
        }
#endif // !CLIENT_DLL

        if (ImGui::TabItemButton(ICON_CI_TERMINAL "  Console##ServerBrowser_OpenConsole", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip))
        {
            g_Console.ToggleActive();
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Toggle Developer Console");
        }

        ImGui::EndTabBar();
    }
    ImGui::PopStyleVar();

    ImGui::End();
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: draws the Steam server browser tab (Master-Detail with Inspector)
//-----------------------------------------------------------------------------
void CBrowser::DrawBrowserPanel(void)
{
    const ImGuiStyle& style = ImGui::GetStyle();

    // =========================================================================
    // 1. Search + Mode Filter Chips + Inline Direct Join + Refresh Toolbar
    // =========================================================================
    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::InputTextWithHint("##ServerSearch", ICON_CI_SEARCH "  Search servers, maps...",
        m_serverBrowserTextFilter.InputBuf, IM_ARRAYSIZE(m_serverBrowserTextFilter.InputBuf)))
    {
        m_serverBrowserTextFilter.Build();
    }

    static const char* kFilterLabels[] = { "All##F0", "BR##F1", "TDM##F2", "Arenas##F3", "Range##F4" };
    for (int i = 0; i < 5; ++i)
    {
        ImGui::SameLine(0.0f, i == 0 ? 10.0f : 4.0f);
        const bool active = (m_modeFilter == i);
        if (active) PushCrimsonChipColors();
        else PushNeutralButtonColors();

        if (ImGui::Button(kFilterLabels[i]))
            m_modeFilter = i;

        ImGui::PopStyleColor(4);
    }

    // Right-aligned Direct SteamID/IP Join + Refresh
    const float directInputW = 166.0f;
    const float joinBtnW = 54.0f;
    const float refreshBtnW = 86.0f;
    const float rightClusterW = directInputW + joinBtnW + refreshBtnW + style.ItemSpacing.x * 2.0f;
    const float targetRightX = ImGui::GetWindowContentRegionMax().x - rightClusterW;

    if (targetRightX > ImGui::GetCursorPosX() + 10.0f)
        ImGui::SameLine(targetRightX);
    else
        ImGui::SameLine();

    ImGui::SetNextItemWidth(directInputW);
    const bool directSubmitted = ImGui::InputTextWithHint("##DirectJoinQuick", "SteamID64 or IP:Port",
        m_serverAddressTextBuf, sizeof(m_serverAddressTextBuf), ImGuiInputTextFlags_EnterReturnsTrue);

    ImGui::SameLine();
    PushNeutralButtonColors();
    const bool joinClicked = ImGui::Button("Join##DirectJoinBtn", ImVec2(joinBtnW, 0.0f));
    ImGui::PopStyleColor(4);

    if ((directSubmitted || joinClicked) && m_serverAddressTextBuf[0])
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

    ImGui::SameLine();
    PushNeutralButtonColors();
    if (ImGui::Button(ICON_CI_REFRESH " Refresh##BrowserRefresh", ImVec2(refreshBtnW, 0.0f)))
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

    // =========================================================================
    // 2. Snapshot Filtered Server List (safe copy so inspector & table stay synced)
    // =========================================================================
    std::vector<NetGameServer_t> filteredServers;
    int totalPlayersOnline = 0;
    {
        AUTO_LOCK(g_ServerListManager.m_Mutex);
        for (size_t i = 0; i < g_ServerListManager.m_vServerList.size(); ++i)
        {
            const NetGameServer_t& s = g_ServerListManager.m_vServerList[i];
            if (!MatchesModeFilter(s.playlist, s.map, m_modeFilter))
                continue;

            const char* pszName = s.name.c_str();
            const char* pszMap = s.map.c_str();
            const char* pszPl = s.playlist.c_str();
            if (m_serverBrowserTextFilter.PassFilter(pszName, pszName + s.name.length())
                || m_serverBrowserTextFilter.PassFilter(pszMap, pszMap + s.map.length())
                || m_serverBrowserTextFilter.PassFilter(pszPl, pszPl + s.playlist.length()))
            {
                filteredServers.push_back(s);
                totalPlayersOnline += s.numPlayers;
            }
        }
    }

    // Keep selection valid
    const NetGameServer_t* selectedServer = nullptr;
    for (const auto& s : filteredServers)
    {
        if (s.serverId == m_selectedServerId)
        {
            selectedServer = &s;
            break;
        }
    }
    if (!selectedServer && !filteredServers.empty())
    {
        selectedServer = &filteredServers[0];
        m_selectedServerId = selectedServer->serverId;
    }

    // =========================================================================
    // 3. Master-Detail Split Layout (Server Table 66% | Inspector Card 34%)
    // =========================================================================
    constexpr float kFooterH = 34.0f;
    const float bodyH = ImMax(260.0f, ImGui::GetContentRegionAvail().y - kFooterH - 6.0f);

    if (ImGui::BeginTable("##BrowserMasterDetail", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody, ImVec2(0.0f, bodyH)))
    {
        ImGui::TableSetupColumn("List", ImGuiTableColumnFlags_WidthStretch, 66.0f);
        ImGui::TableSetupColumn("Inspector", ImGuiTableColumnFlags_WidthStretch, 34.0f);
        ImGui::TableNextRow();

        // -----------------------------------------------------------------
        // Left: Server Table
        // -----------------------------------------------------------------
        ImGui::TableNextColumn();
        const ImGuiTableFlags tblFlags =
            ImGuiTableFlags_RowBg |
            ImGuiTableFlags_BordersInnerH |
            ImGuiTableFlags_BordersOuter |
            ImGuiTableFlags_Resizable |
            ImGuiTableFlags_ScrollY;

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.063f, 0.082f, 0.99f));
        if (ImGui::BeginTable("##ServerListTable", 5, tblFlags, ImVec2(0.0f, bodyH)))
        {
            ImGui::TableSetupColumn("Server Name", ImGuiTableColumnFlags_WidthStretch, 36.0f);
            ImGui::TableSetupColumn("Map", ImGuiTableColumnFlags_WidthStretch, 22.0f);
            ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthStretch, 16.0f);
            ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthFixed, 118.0f);
            ImGui::TableSetupColumn("Relay", ImGuiTableColumnFlags_WidthFixed, 62.0f);
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();

            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(filteredServers.size()));
            while (clipper.Step())
            {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    const NetGameServer_t& s = filteredServers[i];
                    const bool isSelected = (selectedServer && s.serverId == selectedServer->serverId);

                    ImGui::TableNextRow(ImGuiTableRowFlags_None, 30.0f);
                    ImGui::TableNextColumn();

                    ImGui::PushID(i);
                    const ImVec2 rowStart = ImGui::GetCursorScreenPos();
                    char rowId[32];
                    V_snprintf(rowId, sizeof(rowId), "##Row_%d", i);
                    if (ImGui::Selectable(rowId, isSelected, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0.0f, 24.0f)))
                    {
                        m_selectedServerId = s.serverId;
                        selectedServer = &s;
                        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                        {
                            g_ServerListManager.ConnectToServerById(s.serverId);
                        }
                    }

                    // Left crimson accent bar on selected row
                    if (isSelected)
                    {
                        ImGui::GetWindowDrawList()->AddRectFilled(
                            ImVec2(rowStart.x - style.CellPadding.x, rowStart.y - 2.0f),
                            ImVec2(rowStart.x - style.CellPadding.x + 2.5f, rowStart.y + 24.0f),
                            ImGui::ColorConvertFloat4ToU32(ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, m_fadeAlpha)));
                    }

                    ImGui::SameLine(0.0f, 0.0f);
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() - 4.0f);
                    ImGui::AlignTextToFramePadding();
                    const char* pszName = s.name.c_str();
                    ImGui::TextEx(pszName, pszName + s.name.length(), ImGuiTextFlags_NoWidthForLargeClippedText);

                    // Map
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::PushStyleColor(ImGuiCol_Text, kLabelCol);
                    const char* pszMap = s.map.c_str();
                    ImGui::TextEx(pszMap, pszMap + s.map.length(), ImGuiTextFlags_NoWidthForLargeClippedText);
                    ImGui::PopStyleColor();

                    // Mode / Playlist
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.79f, 0.86f, 1.00f));
                    const char* pszPl = s.playlist.c_str();
                    ImGui::TextEx(pszPl, pszPl + s.playlist.length(), ImGuiTextFlags_NoWidthForLargeClippedText);
                    ImGui::PopStyleColor();

                    // Players + slim crimson capacity bar
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    char pBuf[24];
                    V_snprintf(pBuf, sizeof(pBuf), "%d/%d", s.numPlayers, s.maxPlayers);
                    ImGui::TextUnformatted(pBuf);
                    ImGui::SameLine();
                    const ImVec2 barPos = ImGui::GetCursorScreenPos();
                    const float barW = ImMax(28.0f, ImGui::GetContentRegionAvail().x - 4.0f);
                    DrawCapacityBar(ImVec2(barPos.x, barPos.y + 9.0f), barW, 5.0f, s.numPlayers, s.maxPlayers, m_fadeAlpha);

                    // Relay
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    const bool isSdr = (s.transport == "steam" || s.transport.empty());
                    if (isSdr)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
                        ImGui::TextUnformatted(ICON_CI_SHIELD " SDR");
                        ImGui::PopStyleColor();
                    }
                    else
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, kLabelCol);
                        ImGui::TextUnformatted(ICON_CI_PLUG " UDP");
                        ImGui::PopStyleColor();
                    }

                    ImGui::PopID();
                }
            }

            ImGui::EndTable();

            if (filteredServers.empty())
            {
                const ImVec2 tblMin = ImGui::GetItemRectMin();
                const ImVec2 tblMax = ImGui::GetItemRectMax();
                const char* const emptyMsg = IsSteamInitialized()
                    ? "No matching Steam servers found. Host a match or click Refresh."
                    : "Steam is offline. Start Steam to browse servers, or use Direct Join above.";
                const ImVec2 msgSz = ImGui::CalcTextSize(emptyMsg);
                const ImVec2 msgPos(
                    tblMin.x + ImMax(12.0f, (tblMax.x - tblMin.x - msgSz.x) * 0.5f),
                    tblMin.y + 34.0f + ImMax(12.0f, (tblMax.y - tblMin.y - 34.0f - msgSz.y) * 0.5f));
                ImGui::GetWindowDrawList()->AddText(
                    msgPos,
                    ImGui::ColorConvertFloat4ToU32(ImVec4(kLabelCol.x, kLabelCol.y, kLabelCol.z, m_fadeAlpha)),
                    emptyMsg);
            }
        }
        ImGui::PopStyleColor();

        // -----------------------------------------------------------------
        // Right: Selected Server Inspector Card
        // -----------------------------------------------------------------
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, kCardBg);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
        if (ImGui::BeginChild("##ServerInspectorCard", ImVec2(0.0f, bodyH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            if (selectedServer)
            {
                const bool isSdr = (selectedServer->transport == "steam" || selectedServer->transport.empty());
                const bool isFull = (selectedServer->maxPlayers > 0 && selectedServer->numPlayers >= selectedServer->maxPlayers);

                // Stylized Header Card
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.098f, 0.114f, 0.145f, 1.00f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 10.0f));
                if (ImGui::BeginChild("##InspectorBanner", ImVec2(0.0f, 88.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
                {
                    // Mode badge pill + Transport indicator
                    ImGui::PushStyleColor(ImGuiCol_Button, kCrimsonSoft);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kCrimsonSoft);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, kCrimsonSoft);
                    ImGui::PushStyleColor(ImGuiCol_Border, kCrimsonBorder);
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(7.0f, 2.0f));
                    ImGui::Button(selectedServer->playlist.empty() ? "survival" : selectedServer->playlist.c_str());
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor(4);

                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Text, isSdr ? kGreen : kLabelCol);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(isSdr ? ICON_CI_SHIELD " Steam SDR" : ICON_CI_PLUG " Direct UDP");
                    ImGui::PopStyleColor();

                    ImGui::PushFont(ImguiSystem()->GetBoldFont());
                    ImGui::TextWrapped("%s", selectedServer->name.c_str());
                    ImGui::PopFont();

                    ImGui::PushFont(ImguiSystem()->GetMonoFont());
                    ImGui::TextColored(kLabelCol, "%s", selectedServer->map.c_str());
                    ImGui::PopFont();
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();

                ImGui::Spacing();

                // Description
                if (!selectedServer->description.empty())
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, kLabelCol);
                    ImGui::TextWrapped("%s", selectedServer->description.c_str());
                    ImGui::PopStyleColor();
                    ImGui::Spacing();
                }

                // Telemetry mini-boxes
                if (ImGui::BeginTable("##InspectorTelemetry", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoBordersInBody))
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, kInputBg);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
                    if (ImGui::BeginChild("##TelHost", ImVec2(0.0f, 44.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar))
                    {
                        ImGui::TextColored(kDimCol, "Host ID");
                        const char* idDisplay = !selectedServer->steamId.empty() ? selectedServer->steamId.c_str() : selectedServer->address.c_str();
                        ImGui::PushFont(ImguiSystem()->GetMonoFont());
                        ImGui::TextUnformatted(idDisplay[0] ? idDisplay : "Steam Lobby");
                        ImGui::PopFont();
                    }
                    ImGui::EndChild();
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor();

                    ImGui::TableNextColumn();
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, kInputBg);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
                    if (ImGui::BeginChild("##TelRelay", ImVec2(0.0f, 44.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar))
                    {
                        ImGui::TextColored(kDimCol, "Transport");
                        ImGui::TextColored(isSdr ? kGreen : kLabelCol, "%s", isSdr ? "Steam SDR Relay" : "Direct UDP");
                    }
                    ImGui::EndChild();
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor();
                    ImGui::EndTable();
                }

                ImGui::Spacing();

                // Capacity Bar
                ImGui::TextColored(kLabelCol, "Capacity");
                char capTxt[32];
                V_snprintf(capTxt, sizeof(capTxt), "%d / %d Players", selectedServer->numPlayers, selectedServer->maxPlayers);
                ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(capTxt).x);
                ImGui::TextUnformatted(capTxt);

                const ImVec2 capBarPos = ImGui::GetCursorScreenPos();
                DrawCapacityBar(capBarPos, ImGui::GetContentRegionAvail().x, 6.0f, selectedServer->numPlayers, selectedServer->maxPlayers, m_fadeAlpha);
                ImGui::Dummy(ImVec2(0.0f, 10.0f));

                // Push action buttons neatly to bottom of inspector card
                const float bottomButtonsH = 68.0f;
                const float spacer = ImGui::GetContentRegionAvail().y - bottomButtonsH;
                if (spacer > 4.0f)
                    ImGui::Dummy(ImVec2(0.0f, spacer));

                ImGui::Separator();
                ImGui::Spacing();

                if (isFull) PushNeutralButtonColors();
                else PushCrimsonButtonColors();

                const char* joinLbl = isFull
                    ? "Server Full##InspectorJoin"
                    : (isSdr ? ICON_CI_PLAY "  Join Match via Steam SDR##InspectorJoin" : ICON_CI_PLAY "  Join Match##InspectorJoin");
                if (ImGui::Button(joinLbl, ImVec2(-FLT_MIN, 32.0f)) && !isFull)
                {
                    g_ServerListManager.ConnectToServerById(selectedServer->serverId);
                }
                ImGui::PopStyleColor(4);

                PushNeutralButtonColors();
                if (ImGui::Button(ICON_CI_COPY "  Copy Host ID##InspectorCopyId", ImVec2(-FLT_MIN, 26.0f)))
                {
                    const std::string& copyVal = !selectedServer->steamId.empty() ? selectedServer->steamId : selectedServer->address;
                    if (!copyVal.empty())
                    {
                        ImGui::SetClipboardText(copyVal.c_str());
                        ImGui::InsertNotification({ ImGuiToastType::Success, 2500, "Copied Host ID (%s)", copyVal.c_str() });
                    }
                }
                ImGui::PopStyleColor(4);
            }
            else
            {
                ImGui::PushFont(ImguiSystem()->GetBoldFont());
                ImGui::TextUnformatted("Server Inspector");
                ImGui::PopFont();
                ImGui::Separator();
                ImGui::Spacing();
                ImGui::TextColored(kLabelCol, "Select a server from the list to view map, capacity, and Steam SDR details.");
                ImGui::Spacing();
                ImGui::TextColored(kDimCol, "Tip: You can also paste any SteamID64 or IP:Port into the Direct Join box above.");
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::EndTable();
    }

    // =========================================================================
    // 4. Clean Browser Footer Bar
    // =========================================================================
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.047f, 0.055f, 0.071f, 0.98f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 6.0f));
    if (ImGui::BeginChild("##BrowserFooter", ImVec2(0.0f, kFooterH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kLabelCol, "%zu %s  |  %d players online  |  Source: Steam Matchmaking + SDR",
            filteredServers.size(), filteredServers.size() == 1 ? "server" : "servers", totalPlayersOnline);

        const uint64_t myId = SteamPlatform::GetSteamID();
        if (SteamPlatform::IsInitialized() && myId != 0)
        {
            char idBuf[48];
            V_snprintf(idBuf, sizeof(idBuf), "My SteamID: %llu", static_cast<unsigned long long>(myId));
            const float copyW = 56.0f;
            const float rightW = ImGui::CalcTextSize(idBuf).x + copyW + style.ItemSpacing.x;
            const float tx = ImGui::GetWindowContentRegionMax().x - rightW;
            if (tx > ImGui::GetCursorPosX() + 10.0f)
            {
                ImGui::SameLine(tx);
                ImGui::TextColored(kDimCol, "%s", idBuf);
                ImGui::SameLine();
                PushNeutralButtonColors();
                if (ImGui::Button("Copy##CopyFooterSteamId", ImVec2(copyW, 0.0f)))
                {
                    char raw[32];
                    V_snprintf(raw, sizeof(raw), "%llu", static_cast<unsigned long long>(myId));
                    ImGui::SetClipboardText(raw);
                    ImGui::InsertNotification({ ImGuiToastType::Success, 2500, "Copied SteamID (%s)", raw });
                }
                ImGui::PopStyleColor(4);
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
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
// Purpose: kept for header compatibility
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
// Purpose: reads default max_players when switching playlists
//-----------------------------------------------------------------------------
void CBrowser::SyncPlaylistDefaults(const char* pszPlaylist)
{
#ifndef CLIENT_DLL
    if (!pszPlaylist || !pszPlaylist[0] || !g_pPlaylistKeyValues || !*g_pPlaylistKeyValues)
        return;

    KeyValues* pPlaylists = (*g_pPlaylistKeyValues)->FindKey("Playlists");
    if (!pPlaylists)
        return;

    KeyValues* pMode = pPlaylists->FindKey(pszPlaylist);
    if (!pMode)
        return;

    KeyValues* pVars = pMode->FindKey("vars");
    if (!pVars)
        return;

    const int playlistMaxPlayers = pVars->GetInt("max_players", 60);
    m_maxPlayers = clamp(playlistMaxPlayers, 1, 60);
#endif // !CLIENT_DLL
}

//-----------------------------------------------------------------------------
// Purpose: pushes host match settings onto the selected playlist & server cvars
//-----------------------------------------------------------------------------
void CBrowser::ApplyHostMatchSettings(void)
{
#ifndef CLIENT_DLL
    m_maxPlayers = clamp(m_maxPlayers, 1, 60);

    if (hostname && !m_serverName.empty())
        hostname->SetValue(m_serverName.c_str());

    hostdesc.SetValue(m_serverDescription.c_str());

    if (g_pPlaylistKeyValues && *g_pPlaylistKeyValues && !m_modeName.empty())
    {
        KeyValues* pPlaylists = (*g_pPlaylistKeyValues)->FindKey("Playlists");
        if (pPlaylists)
        {
            KeyValues* pMode = pPlaylists->FindKey(m_modeName.c_str());
            if (pMode)
            {
                KeyValues* pVars = pMode->FindKey("vars", true);
                if (pVars)
                {
                    pVars->SetInt("max_players", m_maxPlayers);

                    if (m_squadSize > 0)
                    {
                        const int maxTeams = ImMax(1, (m_maxPlayers + m_squadSize - 1) / m_squadSize);
                        pVars->SetInt("max_teams", maxTeams);
                    }
                }
            }
        }
    }
#endif // !CLIENT_DLL
}

//-----------------------------------------------------------------------------
// Purpose: draws the Steam Lobby & Match Host panel (Apex Crimson)
//-----------------------------------------------------------------------------
void CBrowser::DrawHostPanel(void)
{
#ifndef CLIENT_DLL
    const ImGuiStyle& style = ImGui::GetStyle();
    const bool serverActive = g_pServer->IsActive();
    const bool clientActive = g_pClientState->IsActive();
    const bool activeMatch = g_pHostState->m_bActiveGame;
    const bool isOffline = pylon_host_visibility.GetInt() == (int)ServerVisibility_e::OFFLINE;
    const bool hasName = isOffline ? true : !m_serverName.empty();

    const bool steamReady = SteamPlatform::IsInitialized();
    const uint64_t mySteamId = SteamPlatform::GetSteamID();
    const uint64_t lobbyId = SteamPlatform::GetHostedLobbyID();
    const std::string sdrStatus = SteamPlatform::GetRelayNetworkStatusString(false);
    const bool isLiveMap = serverActive && g_pHostState->m_levelName[0] && V_stricmp(g_pHostState->m_levelName, "mp_lobby") != 0;

    // =========================================================================
    // 1. Compact Live Session Banner
    // =========================================================================
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kCardBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 8.0f));
    if (ImGui::BeginChild("##HostStatusBanner", ImVec2(0.0f, 42.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        ImGui::AlignTextToFramePadding();

        ImVec4 dotColor = kAmber;
        const char* statusText = "Steam Offline";
        if (isLiveMap)
        {
            dotColor = kGreen;
            statusText = (lobbyId != 0) ? "LIVE  -  Steam Lobby" : "LIVE  -  Local Session";
        }
        else if (steamReady)
        {
            dotColor = kGreen;
            statusText = "Steam SDR Ready";
        }

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 curPos = ImGui::GetCursorScreenPos();
        const float dotY = curPos.y + ImGui::GetFrameHeight() * 0.5f;
        dl->AddCircleFilled(ImVec2(curPos.x + 5.0f, dotY), 4.5f, ImGui::ColorConvertFloat4ToU32(dotColor));
        ImGui::Dummy(ImVec2(14.0f, 0.0f));
        ImGui::SameLine(0.0f, 4.0f);

        ImGui::PushFont(ImguiSystem()->GetBoldFont());
        ImGui::TextColored(dotColor, "%s", statusText);
        ImGui::PopFont();
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted("Steam Datagram Relay");
            ImGui::Separator();
            ImGui::TextUnformatted(sdrStatus.c_str());
            if (lobbyId != 0)
                ImGui::Text("Lobby ID: %llu", static_cast<unsigned long long>(lobbyId));
            ImGui::EndTooltip();
        }

        if (isLiveMap)
        {
            const int curPlayers = g_pServer->GetNumClients();
            const int maxPlayers = gpGlobals ? gpGlobals->maxClients : m_maxPlayers;
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::PushFont(ImguiSystem()->GetMonoFont());
            ImGui::TextColored(kLabelCol, "|  %s  |  %d / %d Players", g_pHostState->m_levelName, curPlayers, maxPlayers);
            ImGui::PopFont();
        }

        if (steamReady && mySteamId != 0)
        {
            char idText[48];
            V_snprintf(idText, sizeof(idText), "ID: %llu", static_cast<unsigned long long>(mySteamId));

            const float copyBtnW = 72.0f;
            const float inviteBtnW = (lobbyId != 0) ? 114.0f : 0.0f;
            const float idTextW = ImGui::CalcTextSize(idText).x;
            float rightBlockW = idTextW + style.ItemSpacing.x + copyBtnW;
            if (lobbyId != 0)
                rightBlockW += style.ItemSpacing.x + inviteBtnW;

            const float targetX = ImGui::GetWindowContentRegionMax().x - rightBlockW;
            if (targetX > ImGui::GetCursorPosX() + 12.0f)
            {
                ImGui::SameLine(targetX);
                ImGui::TextColored(kLabelCol, "%s", idText);

                ImGui::SameLine();
                PushNeutralButtonColors();
                if (ImGui::Button(ICON_CI_COPY " Copy##CopyMySteamId", ImVec2(copyBtnW, 0.0f)))
                {
                    char rawId[32];
                    V_snprintf(rawId, sizeof(rawId), "%llu", static_cast<unsigned long long>(mySteamId));
                    ImGui::SetClipboardText(rawId);
                    ImGui::InsertNotification({ ImGuiToastType::Success, 2500, "Copied SteamID (%s)", rawId });
                }
                ImGui::PopStyleColor(4);

                if (lobbyId != 0)
                {
                    ImGui::SameLine();
                    PushSuccessSoftButtonColors();
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.424f, 0.914f, 0.651f, 1.00f));
                    if (ImGui::Button(ICON_CI_PERSON " Invite##InviteSteamFriends", ImVec2(inviteBtnW, 0.0f)))
                    {
                        SteamPlatform::OpenLobbyInviteDialog();
                    }
                    ImGui::PopStyleColor(5);
                }
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::Spacing();

    // =========================================================================
    // 2. Balanced Two-Column Cards (Match Setup | Players & Lobby Rules)
    // =========================================================================
    const float footerReserve = m_showServerTools ? (serverActive ? 132.0f : 98.0f) : 52.0f;
    const float cardHeight = ImMax(280.0f, ImGui::GetContentRegionAvail().y - footerReserve);

    if (ImGui::BeginTable("##HostSplitLayout", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody))
    {
        ImGui::TableSetupColumn("Setup", ImGuiTableColumnFlags_WidthStretch, 50.0f);
        ImGui::TableSetupColumn("Rules", ImGuiTableColumnFlags_WidthStretch, 50.0f);
        ImGui::TableNextRow();

        // -----------------------------------------------------------------
        // Left Card: Match Setup
        // -----------------------------------------------------------------
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, kCardBg);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 14.0f));
        if (ImGui::BeginChild("##HostSetupCard", ImVec2(0.0f, cardHeight), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            ImGui::PushFont(ImguiSystem()->GetBoldFont());
            ImGui::TextColored(kCrimson, ICON_CI_SETTINGS_GEAR);
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::TextUnformatted("Match Setup");
            ImGui::PopFont();
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize("Steam Matchmaking").x);
            ImGui::TextColored(kDimCol, "Steam Matchmaking");
            ImGui::Separator();
            ImGui::Spacing();

            // Match Name
            ImGui::TextColored(kLabelCol, "Match Name");
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputTextWithHint("##HostServerName", "Shown in Steam Server Browser", &m_serverName))
            {
                hostname->SetValue(m_serverName.c_str());
            }

            ImGui::Spacing();

            // Description
            ImGui::TextColored(kLabelCol, "Description (optional)");
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputTextWithHint("##HostServerDesc", "Server rules, region, or notes", &m_serverDescription))
            {
                hostdesc.SetValue(m_serverDescription.c_str());
            }

            ImGui::Spacing();

            // Map & Playlist 2-col grid
            if (ImGui::BeginTable("##MapModeGrid", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoBordersInBody))
            {
                ImGui::TableNextRow();

                ImGui::TableNextColumn();
                ImGui::TextColored(kLabelCol, "Map");
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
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
                ImGui::PopStyleVar();

                ImGui::TableNextColumn();
                ImGui::TextColored(kLabelCol, "Playlist / Mode");
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
                if (ImGui::BeginCombo("##HostModeCombo", m_modeName.c_str()))
                {
                    for (const CUtlString& playlist : g_vecAllPlaylists)
                    {
                        const char* const cachedPlaylist = playlist.String();
                        if (ImGui::Selectable(cachedPlaylist, playlist.IsEqual_CaseInsensitive(m_modeName.c_str())))
                        {
                            m_modeName = cachedPlaylist;
                            SyncPlaylistDefaults(cachedPlaylist);
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::PopStyleVar();

                ImGui::EndTable();
            }

            ImGui::Spacing();

            // Lobby Visibility Segmented Control + helper hint
            const int curVis = pylon_host_visibility.GetInt();
            const char* visHint = "Listed publicly in Steam Server Browser";
            if (curVis == ServerVisibility_e::OFFLINE) visHint = "Local solo session";
            else if (curVis == ServerVisibility_e::HIDDEN) visHint = "Steam Friends & direct SteamID only";

            ImGui::TextColored(kLabelCol, "Lobby Visibility");
            const float hintW = ImGui::CalcTextSize(visHint).x;
            if (ImGui::GetWindowContentRegionMax().x - hintW > ImGui::GetCursorPosX() + 100.0f)
            {
                ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - hintW);
                ImGui::TextColored(kDimCol, "%s", visHint);
            }

            const float segW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x * 2.0f) / 3.0f;
            auto drawVisButton = [&](const char* label, int visVal)
            {
                const bool active = (curVis == visVal);
                if (active) PushCrimsonChipColors();
                else PushNeutralButtonColors();
                if (ImGui::Button(label, ImVec2(segW, 30.0f)))
                    pylon_host_visibility.SetValue(visVal);
                ImGui::PopStyleColor(4);
            };

            drawVisButton(ICON_CI_LOCK " Offline##VisOff", ServerVisibility_e::OFFLINE);
            ImGui::SameLine();
            drawVisButton(ICON_CI_PERSON " Friends##VisFriends", ServerVisibility_e::HIDDEN);
            ImGui::SameLine();
            drawVisButton(ICON_CI_GLOBE " Public##VisPublic", ServerVisibility_e::PUBLIC);
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        // -----------------------------------------------------------------
        // Right Card: Players & Lobby Rules
        // -----------------------------------------------------------------
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, kCardBg);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 14.0f));
        if (ImGui::BeginChild("##HostRulesCard", ImVec2(0.0f, cardHeight), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            ImGui::PushFont(ImguiSystem()->GetBoldFont());
            ImGui::TextColored(kCrimson, ICON_CI_ORGANIZATION);
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::TextUnformatted("Players & Lobby Rules");
            ImGui::PopFont();
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize("Applied on launch").x);
            ImGui::TextColored(kDimCol, "Applied on launch");
            ImGui::Separator();
            ImGui::Spacing();

            // Max Players Slider + Quick Preset Chips
            ImGui::TextColored(kLabelCol, "Max Players");
            char mpTxt[24];
            V_snprintf(mpTxt, sizeof(mpTxt), "%d / 60", m_maxPlayers);
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(mpTxt).x);
            ImGui::PushFont(ImguiSystem()->GetBoldFont());
            ImGui::TextUnformatted(mpTxt);
            ImGui::PopFont();

            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::SliderInt("##HostMaxPlayersSlider", &m_maxPlayers, 1, 60, "%d players");

            static const int kPlayerPresets[] = { 2, 6, 12, 20, 30, 60 };
            const float presetW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x * 5.0f) / 6.0f;
            for (int i = 0; i < 6; ++i)
            {
                if (i > 0) ImGui::SameLine();
                const int val = kPlayerPresets[i];
                const bool selected = (m_maxPlayers == val);
                if (selected) PushCrimsonChipColors();
                else PushNeutralButtonColors();

                char btnLabel[24];
                V_snprintf(btnLabel, sizeof(btnLabel), "%d##PresetP%d", val, val);
                if (ImGui::Button(btnLabel, ImVec2(presetW, 24.0f)))
                    m_maxPlayers = val;
                ImGui::PopStyleColor(4);
            }

            ImGui::Spacing();

            // Squad Size Selector
            ImGui::TextColored(kLabelCol, "Squad Size");
            char sqInfo[48];
            if (m_squadSize == 0)
                V_snprintf(sqInfo, sizeof(sqInfo), "Playlist Default");
            else
            {
                static const char* kSqNames[] = { "Auto", "Solo", "Duo", "Trio", "Quad" };
                const int maxTeams = ImMax(1, (m_maxPlayers + m_squadSize - 1) / m_squadSize);
                V_snprintf(sqInfo, sizeof(sqInfo), "%d %s (%s)", maxTeams, maxTeams == 1 ? "squad" : "squads", kSqNames[m_squadSize]);
            }
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(sqInfo).x);
            ImGui::TextColored(kDimCol, "%s", sqInfo);

            static const char* kSquadLabels[] = { "Auto##Sq0", "Solo##Sq1", "Duo##Sq2", "Trio##Sq3", "Quad##Sq4" };
            const float sqW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x * 4.0f) / 5.0f;
            for (int i = 0; i < 5; ++i)
            {
                if (i > 0) ImGui::SameLine();
                const bool selected = (m_squadSize == i);
                if (selected) PushCrimsonChipColors();
                else PushNeutralButtonColors();

                if (ImGui::Button(kSquadLabels[i], ImVec2(sqW, 26.0f)))
                    m_squadSize = i;
                ImGui::PopStyleColor(4);
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Core Lobby Switches (no Infinite Ammo / Double-Jump here)
            bool cheatsOn = sv_cheats ? sv_cheats->GetBool() : false;
            if (DrawToggleSwitchRow("##HostCheatsSwitch", "Cheats", "(sv_cheats)", &cheatsOn, m_fadeAlpha) && sv_cheats)
                sv_cheats->SetValue(cheatsOn);

            bool allTalkOn = sv_alltalk ? sv_alltalk->GetBool() : false;
            if (DrawToggleSwitchRow("##HostAllTalkSwitch", "All-Talk Voice", "(sv_alltalk)", &allTalkOn, m_fadeAlpha) && sv_alltalk)
                sv_alltalk->SetValue(allTalkOn);

            if (isLiveMap)
            {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.196f, 0.835f, 0.514f, 0.08f));
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.196f, 0.835f, 0.514f, 0.28f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 7.0f));
                if (ImGui::BeginChild("##HostLiveHint", ImVec2(0.0f, 32.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
                {
                    ImGui::TextColored(ImVec4(0.424f, 0.914f, 0.651f, 1.00f),
                        ICON_CI_SETTINGS "  Match is live - open the Match Settings tab for mode controls & bots.");
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(2);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::EndTable();
    }

    // =========================================================================
    // 3. Collapsible Dark Server Tools Drawer
    // =========================================================================
    if (m_showServerTools)
    {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, kCardBg);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 8.0f));
        if (ImGui::BeginChild("##HostServerToolsDrawer", ImVec2(0.0f, serverActive ? 74.0f : 42.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar))
        {
            const float btnW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x * 3.0f) / 4.0f;
            PushNeutralButtonColors();

            if (ImGui::Button("Reparse Scripts", ImVec2(btnW, 24.0f)))
            {
                Msg(eDLL_T::ENGINE, "Reparsing all scripts on %s\n", serverActive ? "server and client" : "client");
                Host_ReparseAllScripts();
            }
            ImGui::SameLine();
            if (ImGui::Button("Reload Playlists", ImVec2(btnW, 24.0f)))
            {
                v_Playlists_Download_f();
                Playlists_SDKInit();
            }
            ImGui::SameLine();
            if (ImGui::Button("Reload Banlist", ImVec2(btnW, 24.0f)))
            {
                g_BanSystem.Clear();
                g_BanSystem.LoadList();
            }
            ImGui::SameLine();
            if (ImGui::Button("Open Console", ImVec2(btnW, 24.0f)))
            {
                g_Console.ToggleActive();
            }

            if (serverActive)
            {
                if (ImGui::Button("Reparse Weapons", ImVec2(btnW, 24.0f)))
                    ProcessCommand("weapon_reparse\n");
                ImGui::SameLine();
                if (ImGui::Button("Reparse AI", ImVec2(btnW, 24.0f)))
                {
                    ProcessCommand("aisettings_reparse\n");
                    if (clientActive)
                        ProcessCommand("aisettings_reparse_client\n");
                }
                ImGui::SameLine();
                if (ImGui::Button("Reload NavMesh", ImVec2(btnW, 24.0f)))
                    ProcessCommand("navmesh_hotswap\n");
                ImGui::SameLine();
                if (ImGui::Button("Rebuild AIN", ImVec2(btnW, 24.0f)))
                    ProcessCommand("BuildAINFile\n");
            }

            ImGui::PopStyleColor(4);
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }

    // =========================================================================
    // 4. Clean Action Footer Bar
    // =========================================================================
    ImGui::Spacing();

    const char* toolsLabel = m_showServerTools
        ? (ICON_CI_TOOLS " Server Tools " ICON_CI_CHEVRON_UP)
        : (ICON_CI_TOOLS " Server Tools " ICON_CI_CHEVRON_DOWN);

    if (m_showServerTools) PushCrimsonChipColors();
    else PushNeutralButtonColors();
    if (ImGui::Button(toolsLabel, ImVec2(142.0f, 34.0f)))
    {
        m_showServerTools = !m_showServerTools;
    }
    ImGui::PopStyleColor(4);

    if (!m_hostMessage.empty())
    {
        ImGui::SameLine(0.0f, 14.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(m_hostMessageColor, "%s", m_hostMessage.c_str());
    }

    if (!activeMatch)
    {
        const float startW = 168.0f;
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - startW);
        PushCrimsonButtonColors();
        if (ImGui::Button(ICON_CI_PLAY "  Launch Match##ServerBrowser_Start", ImVec2(startW, 34.0f)))
        {
            m_hostMessage.clear();
            if (hasName && !m_levelName.empty() && !m_modeName.empty())
            {
                ApplyHostMatchSettings();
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
        const float changeW = 148.0f;
        const float stopW = 136.0f;
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - changeW - stopW - style.ItemSpacing.x);

        PushNeutralButtonColors();
        if (ImGui::Button(ICON_CI_REFRESH "  Change Level##ServerBrowser_ChangeLevel", ImVec2(changeW, 34.0f)))
        {
            if (!m_levelName.empty() && !m_modeName.empty())
            {
                ApplyHostMatchSettings();
                g_ServerHostManager.ChangeLevel(m_levelName.c_str(), m_modeName.c_str());
            }
            else
            {
                HandleInvalidFields(isOffline);
            }
        }
        ImGui::PopStyleColor(4);

        ImGui::SameLine();

        PushDangerButtonColors();
        if (ImGui::Button(ICON_CI_DEBUG_STOP "  Stop Server##ServerBrowser_Stop", ImVec2(stopW, 34.0f)))
        {
            ProcessCommand("LeaveMatch\n");
            g_pHostState->m_iNextState = HostStates_t::HS_GAME_SHUTDOWN;
        }
        ImGui::PopStyleColor(4);
    }
#endif // !CLIENT_DLL
}

//-----------------------------------------------------------------------------
// Purpose: draws the dynamic live Match Settings tab (shown only while hosting a match)
//-----------------------------------------------------------------------------
void CBrowser::DrawLiveMatchSettingsPanel(void)
{
#ifndef CLIENT_DLL
    const ImGuiStyle& style = ImGui::GetStyle();
    const char* curMap = g_pHostState->m_levelName;
    const char* curPlaylist = (v_Playlists_GetCurrent && v_Playlists_GetCurrent()) ? v_Playlists_GetCurrent() : m_modeName.c_str();
    const std::string plStr = curPlaylist ? curPlaylist : "";
    const std::string mapStr = curMap ? curMap : "";

    const bool isFiringRange = ContainsCaseInsensitive(plStr, "firingrange") || ContainsCaseInsensitive(mapStr, "staging");
    const bool isTdm = ContainsCaseInsensitive(plStr, "tdm");
    const bool isCtf = ContainsCaseInsensitive(plStr, "ctf");
    const bool isArena = ContainsCaseInsensitive(plStr, "arena") || ContainsCaseInsensitive(mapStr, "arena") || ContainsCaseInsensitive(mapStr, "aqueduct");
    const bool isBR = ContainsCaseInsensitive(plStr, "survival") && !isFiringRange;

    const char* modeBadge = "Custom Mode";
    if (isFiringRange) modeBadge = "Firing Range";
    else if (isTdm) modeBadge = "Team Deathmatch";
    else if (isCtf) modeBadge = "Capture the Flag";
    else if (isArena) modeBadge = "Arenas";
    else if (isBR) modeBadge = "Battle Royale";

    const int curPlayers = g_pServer->GetNumClients();
    const int maxPlayers = gpGlobals ? gpGlobals->maxClients : m_maxPlayers;
    const uint64_t lobbyId = SteamPlatform::GetHostedLobbyID();

    // =========================================================================
    // 1. Live Mode Telemetry Header Strip
    // =========================================================================
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kCardBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 8.0f));
    if (ImGui::BeginChild("##LiveModeHeader", ImVec2(0.0f, 42.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        ImGui::AlignTextToFramePadding();

        // Mode Badge Pill
        PushCrimsonChipColors();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 3.0f));
        ImGui::Button(modeBadge);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);

        ImGui::SameLine(0.0f, 10.0f);
        ImGui::PushFont(ImguiSystem()->GetMonoFont());
        ImGui::TextColored(kLabelCol, "%s  |  %s  |  %d / %d Players", curMap, plStr.c_str(), curPlayers, maxPlayers);
        ImGui::PopFont();

        // Right-aligned Restart & Stop quick actions
        const float restartW = 112.0f;
        const float stopW = 104.0f;
        const float rightW = restartW + stopW + style.ItemSpacing.x;
        const float tx = ImGui::GetWindowContentRegionMax().x - rightW;
        if (tx > ImGui::GetCursorPosX() + 10.0f)
        {
            ImGui::SameLine(tx);
            PushNeutralButtonColors();
            if (ImGui::Button(ICON_CI_REFRESH " Restart##LiveRestartMap", ImVec2(restartW, 0.0f)))
            {
                g_ServerHostManager.ChangeLevel(curMap, plStr.c_str());
            }
            ImGui::PopStyleColor(4);

            ImGui::SameLine();
            PushDangerButtonColors();
            if (ImGui::Button(ICON_CI_DEBUG_STOP " Stop##LiveStopServer", ImVec2(stopW, 0.0f)))
            {
                ProcessCommand("LeaveMatch\n");
                g_pHostState->m_iNextState = HostStates_t::HS_GAME_SHUTDOWN;
            }
            ImGui::PopStyleColor(4);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::Spacing();

    // =========================================================================
    // 2. Two-Column Live Mode Settings (Mode Controls | Session & Bots)
    // =========================================================================
    const float bodyH = ImMax(300.0f, ImGui::GetContentRegionAvail().y - 4.0f);

    if (ImGui::BeginTable("##LiveMatchSplit", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody))
    {
        ImGui::TableSetupColumn("ModeSettings", ImGuiTableColumnFlags_WidthStretch, 54.0f);
        ImGui::TableSetupColumn("SessionControls", ImGuiTableColumnFlags_WidthStretch, 46.0f);
        ImGui::TableNextRow();

        // -----------------------------------------------------------------
        // Left Card: Context-Aware Current Mode Settings
        // -----------------------------------------------------------------
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, kCardBg);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
        if (ImGui::BeginChild("##ModeSpecificCard", ImVec2(0.0f, bodyH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            ImGui::PushFont(ImguiSystem()->GetBoldFont());
            ImGui::TextColored(kCrimson, ICON_CI_SETTINGS);
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::Text("%s Settings", modeBadge);
            ImGui::PopFont();
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize("Active mode controls").x);
            ImGui::TextColored(kDimCol, "Active mode controls");
            ImGui::Separator();
            ImGui::Spacing();

            if (isFiringRange)
            {
                // Firing Range QoL live switches (dispatches straight to our _staging_area.gnut commands!)
                if (DrawToggleSwitchRow("##FRCombatDummies", "Combat AI Dummies", "(armed & moving)", &m_frCombatDummies, m_fadeAlpha))
                    ProcessCommand("ToggleCombatDummies\n");

                if (DrawToggleSwitchRow("##FRThirdPerson", "Third-Person Camera", "(toggle 3P)", &m_frThirdPerson, m_fadeAlpha))
                    ProcessCommand("ToggleThirdPerson\n");

                if (DrawToggleSwitchRow("##FRFriendlyFire", "Friendly Fire", "(1v1 duels)", &m_frFriendlyFire, m_fadeAlpha))
                    ProcessCommand("ToggleFriendlyFire\n");

                ImGui::Spacing();

                const float halfW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) * 0.5f;
                PushNeutralButtonColors();
                if (ImGui::Button(ICON_CI_SHIELD "  Cycle Dummy Armor##FRShields", ImVec2(halfW, 30.0f)))
                    ProcessCommand("CycleDummyShields\n");
                ImGui::SameLine();
                if (ImGui::Button(ICON_CI_ZAP "  Refill Abilities##FRRefill", ImVec2(halfW, 30.0f)))
                    ProcessCommand("RefillAbilities\n");
                ImGui::PopStyleColor(4);

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
            }

            // Active Playlist Vars Live Editor (works for BR, TDM, CTF, Arenas, Firing Range & custom playlists!)
            ImGui::TextColored(kLabelCol, "Active Playlist Overrides (%s)", plStr.c_str());
            const float applyW = 136.0f;
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - applyW);
            PushCrimsonChipColors();
            if (ImGui::Button(ICON_CI_REFRESH " Apply & Reload##ApplyPlaylistVars", ImVec2(applyW, 22.0f)))
            {
                g_ServerHostManager.ChangeLevel(curMap, plStr.c_str());
            }
            ImGui::PopStyleColor(4);

            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputTextWithHint("##PlaylistVarFilter", ICON_CI_SEARCH "  Filter playlist vars (e.g. ring, loot, score, time, team)...",
                m_playlistVarFilter, sizeof(m_playlistVarFilter));

            ImGui::Spacing();

            KeyValues* pActiveVars = nullptr;
            if (g_pPlaylistKeyValues && *g_pPlaylistKeyValues && !plStr.empty())
            {
                if (KeyValues* pPlaylists = (*g_pPlaylistKeyValues)->FindKey("Playlists"))
                {
                    if (KeyValues* pMode = pPlaylists->FindKey(plStr.c_str()))
                        pActiveVars = pMode->FindKey("vars");
                }
            }

            const float varsListH = ImMax(100.0f, ImGui::GetContentRegionAvail().y);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, kInputBg);
            if (ImGui::BeginTable("##LivePlaylistVarsTable", 2,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_ScrollY,
                ImVec2(0.0f, varsListH)))
            {
                ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthStretch, 62.0f);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 38.0f);
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableHeadersRow();

                if (pActiveVars)
                {
                    int varIdx = 0;
                    for (KeyValues* kv = pActiveVars->GetFirstValue(); kv != nullptr; kv = kv->GetNextValue())
                    {
                        const char* kName = kv->GetName();
                        if (!kName || !kName[0])
                            continue;
                        // Skip localization/UI-only strings when no filter is typed
                        if (!m_playlistVarFilter[0] && (V_stristr(kName, "name") || V_stristr(kName, "desc") || V_stristr(kName, "image") || V_stristr(kName, "pin_")))
                            continue;
                        if (m_playlistVarFilter[0] && !V_stristr(kName, m_playlistVarFilter))
                            continue;

                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        ImGui::PushFont(ImguiSystem()->GetMonoFont());
                        ImGui::TextUnformatted(kName);
                        ImGui::PopFont();

                        ImGui::TableNextColumn();
                        ImGui::PushID(varIdx++);
                        const char* curVal = kv->GetString();
                        char valBuf[128];
                        V_strncpy(valBuf, curVal ? curVal : "", sizeof(valBuf));
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        if (ImGui::InputText("##VarEdit", valBuf, sizeof(valBuf), ImGuiInputTextFlags_EnterReturnsTrue))
                        {
                            kv->SetString(nullptr, valBuf);
                            ImGui::InsertNotification({ ImGuiToastType::Info, 2500, "Updated %s = %s (click Apply & Reload)", kName, valBuf });
                        }
                        ImGui::PopID();
                    }
                }
                else
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextColored(kDimCol, "No playlist vars loaded for '%s'.", plStr.c_str());
                }

                ImGui::EndTable();
            }
            ImGui::PopStyleColor();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        // -----------------------------------------------------------------
        // Right Card: Live Session Controls & Practice Bots
        // -----------------------------------------------------------------
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, kCardBg);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
        if (ImGui::BeginChild("##LiveSessionCard", ImVec2(0.0f, bodyH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            ImGui::PushFont(ImguiSystem()->GetBoldFont());
            ImGui::TextColored(kCrimson, ICON_CI_ORGANIZATION);
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::TextUnformatted("Session & Practice Bots");
            ImGui::PopFont();
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize("Instant apply").x);
            ImGui::TextColored(kDimCol, "Instant apply");
            ImGui::Separator();
            ImGui::Spacing();

            // Live Switches
            bool cheatsOn = sv_cheats ? sv_cheats->GetBool() : false;
            if (DrawToggleSwitchRow("##LiveCheatsSwitch", "Cheats", "(sv_cheats)", &cheatsOn, m_fadeAlpha) && sv_cheats)
                sv_cheats->SetValue(cheatsOn);

            bool allTalkOn = sv_alltalk ? sv_alltalk->GetBool() : false;
            if (DrawToggleSwitchRow("##LiveAllTalkSwitch", "All-Talk Voice", "(sv_alltalk)", &allTalkOn, m_fadeAlpha) && sv_alltalk)
                sv_alltalk->SetValue(allTalkOn);

            ImGui::Spacing();

            // Gravity Slider (sv_gravity)
            ConVar* pGravity = g_pCVar ? g_pCVar->FindVar("sv_gravity") : nullptr;
            if (pGravity)
            {
                float grav = pGravity->GetFloat();
                ImGui::TextColored(kLabelCol, "Gravity");
                ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 98.0f);
                ImGui::Text("%.0f", grav);
                ImGui::SameLine();
                PushNeutralButtonColors();
                if (ImGui::SmallButton("Reset##GravReset"))
                {
                    pGravity->SetValue(750.0f);
                    grav = 750.0f;
                }
                ImGui::PopStyleColor(4);

                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::SliderFloat("##LiveGravitySlider", &grav, 150.0f, 1500.0f, "%.0f"))
                    pGravity->SetValue(grav);
            }

            // Host Timescale Slider (host_timescale)
            ConVar* pTimescale = g_pCVar ? g_pCVar->FindVar("host_timescale") : nullptr;
            if (pTimescale)
            {
                float ts = pTimescale->GetFloat();
                ImGui::TextColored(kLabelCol, "Game Speed");
                ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 98.0f);
                ImGui::Text("%.2fx", ts);
                ImGui::SameLine();
                PushNeutralButtonColors();
                if (ImGui::SmallButton("1.0x##TsReset"))
                {
                    pTimescale->SetValue(1.0f);
                    ts = 1.0f;
                }
                ImGui::PopStyleColor(4);

                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::SliderFloat("##LiveTimescaleSlider", &ts, 0.25f, 2.0f, "%.2fx"))
                    pTimescale->SetValue(ts);
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Practice Bots Stepper & Actions
            ImGui::TextColored(kLabelCol, "Practice Bots");
            const int maxBots = ImMax(1, maxPlayers - 1);
            m_botCount = clamp(m_botCount, 1, maxBots);

            PushNeutralButtonColors();
            if (ImGui::Button("-##BotMinus", ImVec2(28.0f, 28.0f)))
                m_botCount = ImMax(1, m_botCount - 1);
            ImGui::SameLine(0.0f, 4.0f);

            ImGui::SetNextItemWidth(54.0f);
            ImGui::InputInt("##LiveBotCount", &m_botCount, 0, 0);
            m_botCount = clamp(m_botCount, 1, maxBots);

            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::Button("+##BotPlus", ImVec2(28.0f, 28.0f)))
                m_botCount = ImMin(maxBots, m_botCount + 1);
            ImGui::PopStyleColor(4);

            ImGui::SameLine(0.0f, 8.0f);
            const float kickW = 86.0f;
            const float spawnW = ImMax(72.0f, ImGui::GetContentRegionAvail().x - kickW - style.ItemSpacing.x);

            PushCrimsonChipColors();
            if (ImGui::Button("Spawn Bots##LiveSpawnBots", ImVec2(spawnW, 28.0f)))
            {
                char botCmd[48];
                V_snprintf(botCmd, sizeof(botCmd), "bot_add %d\n", m_botCount);
                ProcessCommand(botCmd);
            }
            ImGui::PopStyleColor(4);

            ImGui::SameLine();
            PushNeutralButtonColors();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.992f, 0.635f, 0.608f, 1.00f));
            if (ImGui::Button("Kick All##LiveKickBots", ImVec2(kickW, 28.0f)))
            {
                ProcessCommand("kick_all_bots\n");
            }
            ImGui::PopStyleColor(5);

            // Bottom Steam Invite Action (when lobby active)
            if (lobbyId != 0)
            {
                const float spacer = ImGui::GetContentRegionAvail().y - 36.0f;
                if (spacer > 4.0f)
                    ImGui::Dummy(ImVec2(0.0f, spacer));

                PushSuccessSoftButtonColors();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.424f, 0.914f, 0.651f, 1.00f));
                if (ImGui::Button(ICON_CI_PERSON "  Invite Steam Friends to Match##LiveInviteBtn", ImVec2(-FLT_MIN, 30.0f)))
                {
                    SteamPlatform::OpenLobbyInviteDialog();
                }
                ImGui::PopStyleColor(5);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::EndTable();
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
        m_hostMessageColor = kGreen;
    }
    else if (SteamPlatform::IsInitialized())
    {
        m_hostMessage = "Publishing Steam Lobby...";
        m_hostMessageColor = kAmber;
    }
    else
    {
        m_hostMessage = "Steam offline (hosting local UDP only).";
        m_hostMessageColor = kAmber;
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
// Purpose: toggle browser command callback
//-----------------------------------------------------------------------------
void CBrowser::ToggleBrowser_f()
{
    g_Browser.ToggleActive();
}

CBrowser g_Browser;
