/******************************************************************************
-------------------------------------------------------------------------------
File   : IBrowser.cpp
Purpose: Skyhook Custom Borderless UI — Server Browser, Host Match & Live Mode Settings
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
#include "networksystem/statsclient.h"
#include "steamsdk/steamplatform.h"
#include "ebisusdk/EbisuSDK.h"
#include "rtech/playlists/playlists.h"
#include "common/callback.h"
#include "gameui/IBrowser.h"
#include "gameui/IConsole.h"
#include "gameui/skyhook_ui.h"
#include "gameui/imgui_system.h"
#include "imgui/misc/fonts/codicons.h"
#include "imgui/misc/ImGuiNotify.hpp"
#include "public/edict.h"
#include "game/shared/vscript_shared.h"
#include "game/server/gameinterface.h"
#ifndef CLIENT_DLL
#include "game/server/bots/bot_manager.h"
#endif // !CLIENT_DLL

static ConCommand togglebrowser("togglebrowser", CBrowser::ToggleBrowser_f, "Show/hide the server browser", FCVAR_CLIENTDLL | FCVAR_RELEASE);

namespace
{
#ifndef CLIENT_DLL
    constexpr int kTickRatePresets[] = { 20, 30, 60, 120 };
    const char* const kTickRateLabels[] = { "20 Hz", "30 Hz", "60 Hz", "120 Hz" };

    constexpr float kBotDiffValues[] = { 0.20f, 0.50f, 0.75f, 0.95f };
    const char* const kBotDiffLabels[] = { "Easy", "Med", "Hard", "Max" };
    const char* const kBotFillLabels[] = { "Off", "12", "30", "Full" };

    int TickRateToPresetIndex(int tickRate)
    {
        if (tickRate >= 90) return 3;
        if (tickRate >= 45) return 2;
        if (tickRate >= 25) return 1;
        return 0;
    }

    int BotDiffToIndex(float d)
    {
        if (d >= 0.85f) return 3;
        if (d >= 0.62f) return 2;
        if (d >= 0.35f) return 1;
        return 0;
    }
#endif // !CLIENT_DLL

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

    bool MatchesModeFilter(const std::string& playlist, const std::string& map, int modeFilter)
    {
        switch (modeFilter)
        {
        case 1: // BR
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

    bool FriendMatchesServer(const SteamPlatform::FriendInfo_t& f, const NetGameServer_t& s)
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

    std::vector<std::string> GetFriendsOnServer(const NetGameServer_t& s, const std::vector<SteamPlatform::FriendInfo_t>& friends)
    {
        std::vector<std::string> names;
        for (const auto& f : friends)
        {
            if (FriendMatchesServer(f, s))
                names.push_back(f.personaName);
        }
        return names;
    }

    void DrawSectionTitle(const char* icon, const char* title, const char* rightHint)
    {
        ImGui::PushFont(ImguiSystem()->GetBoldFont());
        ImGui::TextColored(SkyhookUI::kTextMuted, "%s", icon);
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::TextColored(SkyhookUI::kTextPrimary, "%s", title);
        ImGui::PopFont();

        if (rightHint && rightHint[0])
        {
            const float hw = ImGui::CalcTextSize(rightHint).x;
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - hw);
            ImGui::TextColored(SkyhookUI::kTextDim, "%s", rightHint);
        }

        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y + 2.0f), ImVec2(p.x + w, p.y + 2.0f),
            SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.06f)), 1.0f);
        ImGui::Dummy(ImVec2(0.0f, 6.0f));
    }

    bool DrawCompactInput(const char* id, const char* hint, char* buf, size_t bufSize, float width, float alpha, ImGuiInputTextFlags flags = 0)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 5.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, SkyhookUI::kRecessedBg);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, SkyhookUI::kRecessedHover);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, SkyhookUI::kRecessedHover);

        ImGui::SetNextItemWidth(width);
        const bool res = ImGui::InputTextWithHint(id, hint, buf, bufSize, flags);

        const float fT = SkyhookUI::AnimFloat(ImGui::GetItemID() ^ 0x51A7F0C5u, ImGui::IsItemActive() ? 1.0f : 0.0f, 18.0f);
        if (fT > 0.01f)
        {
            const ImVec2 rMin = ImGui::GetItemRectMin();
            const ImVec2 rMax = ImGui::GetItemRectMax();
            const float midX = (rMin.x + rMax.x) * 0.5f;
            const float halfW = ((rMax.x - rMin.x) * 0.5f) * fT;
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(midX - halfW, rMax.y - 1.5f),
                ImVec2(midX + halfW, rMax.y),
                SkyhookUI::ToU32(SkyhookUI::kAccent, 0.85f * fT * alpha), 0.0f);
        }

        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(3);
        return res;
    }

    void DrawMicroTag(const char* text, const ImVec4& bg, const ImVec4& fg, float alpha)
    {
        const ImVec2 sz = ImGui::CalcTextSize(text);
        const float w = sz.x + 12.0f;
        constexpr float h = 18.0f;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImDrawList* const dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), SkyhookUI::ToU32(bg, alpha), 2.0f);
        dl->AddText(ImVec2(floorf(pos.x + 6.0f), floorf(pos.y + (h - sz.y) * 0.5f)), SkyhookUI::ToU32(fg, alpha), text);
        ImGui::Dummy(ImVec2(w, h));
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
    , m_activeTab(0)
    , m_modeFilter(0)
    , m_quickMatchPlaylistIdx(0)
    , m_partyLocalReady(false)
    , m_statsLeaderboardMetric(0)
    , m_statsLeaderboardFetched(false)
    , m_friendsFilter(0)
    , m_hostMessageColor(SkyhookUI::kTextMuted)
    , m_hiddenServerMessageColor(SkyhookUI::kGreen)
    , m_maxPlayers(60)
    , m_squadSize(0)
    , m_tickRateIndex(0)
    , m_botFillMode(0)
    , m_botDiffIndex(1)
    , m_botCount(6)
    , m_showServerTools(false)
    , m_frCombatDummies(false)
    , m_frThirdPerson(false)
    , m_frFriendlyFire(false)
{
    m_surfaceLabel = "Skyhook Server Browser###Server Browser";

    memset(m_serverTokenTextBuf, '\0', sizeof(m_serverTokenTextBuf));
    memset(m_serverAddressTextBuf, '\0', sizeof(m_serverAddressTextBuf));
    memset(m_serverNetKeyTextBuf, '\0', sizeof(m_serverNetKeyTextBuf));
    memset(m_playlistVarFilter, '\0', sizeof(m_playlistVarFilter));
    memset(m_partyChatInputBuf, '\0', sizeof(m_partyChatInputBuf));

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

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, m_fadeAlpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(900.0f, 510.0f));

    if (m_activated && m_reclaimFocus)
    {
        ImGui::SetNextWindowFocus();
        m_reclaimFocus = false;
    }

    DrawSurface();
    ImGui::PopStyleVar(3);
}

//-----------------------------------------------------------------------------
// Purpose: runs periodic browser tasks
//-----------------------------------------------------------------------------
void CBrowser::RunTask()
{
    static bool bInitialized = false;
    static CFastTimer timer;
    static CFastTimer friendsTimer;

    if (!bInitialized)
    {
        timer.Start();
        friendsTimer.Start();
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
            RefreshFriendsList();
            RefreshServerList();
            friendsTimer.Start();
        }
        else if (friendsTimer.GetDurationInProgress().GetSeconds() > 3.0)
        {
            RefreshFriendsList();
            friendsTimer.Start();
        }
    }
    else
    {
        m_reclaimFocusOnTokenField = true;
        m_queryNewListNonRecursive = true;
    }
}

//-----------------------------------------------------------------------------
// Purpose: draws the bespoke borderless Skyhook window with integrated header + tabs
//-----------------------------------------------------------------------------
bool CBrowser::DrawSurface(void)
{
    if (!IsVisible())
        return false;

    const ImGuiWindowFlags winFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, SkyhookUI::kWindowBg);
    const bool opened = ImGui::Begin(m_surfaceLabel, &m_activated, winFlags, &ResetInput);
    ImGui::PopStyleColor(1);

    if (!opened)
    {
        ImGui::End();
        return false;
    }

    // Tight, balanced proportions
    SetRect(1040.0f, 560.0f, 80.0f, 54.0f);

    size_t serverCount = 0;
    int totalPlayersOnline = 0;
    {
        AUTO_LOCK(g_ServerListManager.m_Mutex);
        serverCount = g_ServerListManager.m_vServerList.size();
        for (const auto& s : g_ServerListManager.m_vServerList)
            totalPlayersOnline += s.numPlayers;
    }

    int totalFriendsInMatch = 0;
    for (const auto& f : m_cachedFriends)
    {
        if (f.inServer)
            ++totalFriendsInMatch;
    }

#ifndef CLIENT_DLL
    const bool isLiveHostMatch = g_pServer && g_pServer->IsActive()
        && g_pHostState && g_pHostState->m_levelName[0]
        && V_stricmp(g_pHostState->m_levelName, "mp_lobby") != 0;
#endif

    // Clamp active tab if live match ended (0=Browse, 1=Friends, 2=Party, 3=Stats, 4=Host, 5=Match)
    const int maxTab =
#ifdef CLIENT_DLL
        3;
#else
        isLiveHostMatch ? 5 : 4;
#endif
    if (m_activeTab > maxTab)
        m_activeTab = maxTab;

    constexpr float kHeaderH = 38.0f;
    constexpr float kStatusBarH = 30.0f;
    const float winRounding = ImGui::GetStyle().WindowRounding;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));

    // =========================================================================
    // 1. Sleek Unified Matte Top Bar (Matches Console's 38px Chrome)
    // =========================================================================
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

    if (ImGui::BeginChild("##SkyhookBrowserHeader", ImVec2(0.0f, kHeaderH), ImGuiChildFlags_None,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        const ImVec2 hMin = ImGui::GetWindowPos();
        const float hW = ImGui::GetWindowWidth();
        const ImVec2 hMax(hMin.x + hW, hMin.y + kHeaderH);
        const float midY = hMin.y + kHeaderH * 0.5f;
        ImDrawList* const dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(hMin, hMax, SkyhookUI::ToU32(SkyhookUI::kToolbarBg, m_fadeAlpha), winRounding, ImDrawFlags_RoundCornersTop);
        dl->AddLine(ImVec2(hMin.x, hMax.y - 1.0f), ImVec2(hMax.x, hMax.y - 1.0f),
            SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.07f), m_fadeAlpha), 1.0f);

        bool anyHeaderHovered = false;

        // Compact understated uppercase brand title (same grammar as Console)
        ImGui::PushFont(ImguiSystem()->GetBoldFont());
        const char* brandTxt = "SKYHOOK";
        const ImVec2 brandSz = ImGui::CalcTextSize(brandTxt);
        dl->AddText(ImVec2(hMin.x + 12.0f, floorf(midY - brandSz.y * 0.5f)),
            SkyhookUI::ToU32(SkyhookUI::kTextPrimary, 0.90f * m_fadeAlpha), brandTxt);
        ImGui::PopFont();

        // Subtle vertical hairline divider after title
        const float brandSepX = hMin.x + 12.0f + brandSz.x + 10.0f;
        dl->AddLine(ImVec2(brandSepX, midY - 7.0f), ImVec2(brandSepX, midY + 7.0f),
            SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.10f), m_fadeAlpha), 1.0f);

        // Integrated Sliding Underline TabStrip
        char browseLbl[48];
        V_snprintf(browseLbl, sizeof(browseLbl), "BROWSE (%zu)", serverCount);

        char friendsLbl[48];
        V_snprintf(friendsLbl, sizeof(friendsLbl), "FRIENDS (%zu)", m_cachedFriends.size());

        const SteamPlatform::PartyState_t hdrParty = SteamPlatform::GetPartyState();
        char partyLbl[48];
        if (hdrParty.inParty)
            V_snprintf(partyLbl, sizeof(partyLbl), "PARTY (%zu/%d)", hdrParty.members.size(), hdrParty.maxMembers);
        else
            V_snprintf(partyLbl, sizeof(partyLbl), "PARTY");

        const char* tabLabels[6];
        int tabCount = 0;
        int liveDotIdx = -1;
        tabLabels[tabCount++] = browseLbl;
        tabLabels[tabCount++] = friendsLbl;
        tabLabels[tabCount++] = partyLbl;
        tabLabels[tabCount++] = "STATS";
#ifndef CLIENT_DLL
        tabLabels[tabCount++] = "HOST";
        if (isLiveHostMatch)
        {
            liveDotIdx = tabCount;
            tabLabels[tabCount++] = "MATCH";
        }
#endif

        const float tabsStartX = (brandSepX - hMin.x) + 8.0f;
        ImGui::SetCursorPos(ImVec2(tabsStartX, 0.0f));
        SkyhookUI::TabStrip("##MainHeaderTabs", tabLabels, tabCount, &m_activeTab, kHeaderH, m_fadeAlpha, liveDotIdx);
        const float tabsMaxX = tabsStartX + ((tabCount >= 6) ? 620.0f : 540.0f);
        if (ImGui::IsMouseHoveringRect(ImVec2(hMin.x + tabsStartX, hMin.y), ImVec2(hMin.x + tabsMaxX, hMax.y)))
            anyHeaderHovered = true;

        // Right cluster: subtle SDR dot+status + Console icon + vertical hairline + Close
        const bool steamReady = SteamPlatform::IsInitialized();
        const char* sdrLabel = steamReady ? "SDR Ready" : "Offline";
        const ImVec4 sdrDotCol = steamReady ? SkyhookUI::kGreen : SkyhookUI::kAmber;
        const ImVec2 sdrTextSz = ImGui::CalcTextSize(sdrLabel);
        const float sdrW = sdrTextSz.x + 14.0f;
        constexpr float iconSz = 26.0f;
        constexpr float sepW = 13.0f;

        const float rightEnd = hW - 10.0f;
        const float closeX = rightEnd - iconSz;
        const float sepX = hMin.x + closeX - 7.0f;
        const float consoleX = closeX - sepW - iconSz;
        const float sdrX = consoleX - 12.0f - sdrW;

        if (sdrX > tabsMaxX + 10.0f)
        {
            dl->AddCircleFilled(ImVec2(hMin.x + sdrX + 4.0f, midY), 2.8f, SkyhookUI::ToU32(sdrDotCol, m_fadeAlpha));
            dl->AddText(ImVec2(hMin.x + sdrX + 12.0f, floorf(midY - sdrTextSz.y * 0.5f)),
                SkyhookUI::ToU32(SkyhookUI::kTextMuted, 0.85f * m_fadeAlpha), sdrLabel);

            ImGui::SetCursorPos(ImVec2(sdrX, 6.0f));
            ImGui::InvisibleButton("##HeaderSDRTooltip", ImVec2(sdrW, iconSz));
            if (ImGui::IsItemHovered())
            {
                anyHeaderHovered = true;
                ImGui::BeginTooltip();
                ImGui::TextUnformatted("Steam Datagram Relay");
                ImGui::TextColored(SkyhookUI::kTextMuted, "%s", SteamPlatform::GetRelayNetworkStatusString(false).c_str());
                ImGui::EndTooltip();
            }
        }

        ImGui::SetCursorPos(ImVec2(consoleX, 6.0f));
        if (SkyhookUI::Button(ICON_CI_TERMINAL "##HdrConsole", ImVec2(iconSz, iconSz),
            g_Console.IsActivated() ? SkyhookUI::ButtonStyle::CrimsonSoft : SkyhookUI::ButtonStyle::Ghost, m_fadeAlpha, 2.0f))
        {
            g_Console.ToggleActive();
        }
        if (ImGui::IsItemHovered())
        {
            anyHeaderHovered = true;
            ImGui::SetTooltip("Toggle Developer Console");
        }

        dl->AddLine(ImVec2(sepX, midY - 7.0f), ImVec2(sepX, midY + 7.0f),
            SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.10f), m_fadeAlpha), 1.0f);

        ImGui::SetCursorPos(ImVec2(closeX, 6.0f));
        if (SkyhookUI::CloseButton("##BrowserClose", iconSz, m_fadeAlpha))
            m_activated = false;
        if (ImGui::IsItemHovered()) anyHeaderHovered = true;

        SkyhookUI::HandleWindowHeaderDrag(hMin, hMax, anyHeaderHovered);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(3);

    // =========================================================================
    // 2. Tight Matte Content Canvas
    // =========================================================================
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

    if (ImGui::BeginChild("##SkyhookBrowserBody", ImVec2(0.0f, -kStatusBarH), ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 6.0f));
        if (m_activeTab == 0)
            DrawBrowserPanel();
        else if (m_activeTab == 1)
            DrawFriendsPanel();
        else if (m_activeTab == 2)
            DrawPartyPanel();
        else if (m_activeTab == 3)
            DrawStatsPanel();
#ifndef CLIENT_DLL
        else if (m_activeTab == 4)
            DrawHostPanel();
        else if (m_activeTab == 5 && isLiveHostMatch)
            DrawLiveMatchSettingsPanel();
#endif
        ImGui::PopStyleVar(1);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(3);

    // =========================================================================
    // 3. Sleek Integrated Recessed Bottom Status Bar (Matches Console Footer)
    // =========================================================================
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

    if (ImGui::BeginChild("##SkyhookBrowserFooter", ImVec2(0.0f, kStatusBarH), ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        const ImVec2 fMin = ImGui::GetWindowPos();
        const float fW = ImGui::GetWindowWidth();
        const ImVec2 fMax(fMin.x + fW, fMin.y + kStatusBarH);
        const float midY = fMin.y + kStatusBarH * 0.5f;
        ImDrawList* const dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(fMin, fMax, SkyhookUI::ToU32(SkyhookUI::kRecessedBg, m_fadeAlpha), winRounding, ImDrawFlags_RoundCornersBottom);
        dl->AddLine(ImVec2(fMin.x, fMin.y), ImVec2(fMax.x, fMin.y),
            SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.07f), m_fadeAlpha), 1.0f);

        char leftSummary[160];
        if (m_activeTab == 1)
        {
            V_snprintf(leftSummary, sizeof(leftSummary), "%zu %s online in Skyhook  |  %d in match",
                m_cachedFriends.size(), m_cachedFriends.size() == 1 ? "friend" : "friends", totalFriendsInMatch);
        }
        else
        {
            V_snprintf(leftSummary, sizeof(leftSummary), "%zu %s  |  %d players online  |  Steam Matchmaking + SDR",
                serverCount, serverCount == 1 ? "server" : "servers", totalPlayersOnline);
        }

        const ImVec2 sumSz = ImGui::CalcTextSize(leftSummary);
        dl->AddText(ImVec2(fMin.x + 12.0f, floorf(midY - sumSz.y * 0.5f)),
            SkyhookUI::ToU32(SkyhookUI::kTextDim, 0.95f * m_fadeAlpha), leftSummary);

        const uint64_t myId = SteamPlatform::GetSteamID();
        if (SteamPlatform::IsInitialized() && myId != 0)
        {
            char idBuf[48];
            V_snprintf(idBuf, sizeof(idBuf), "SteamID: %llu", static_cast<unsigned long long>(myId));
            const ImVec2 idSz = ImGui::CalcTextSize(idBuf);
            constexpr float copyBtnW = 48.0f;
            constexpr float copyBtnH = 20.0f;
            const float copyX = fW - 10.0f - copyBtnW;
            const float idX = copyX - 8.0f - idSz.x;

            if (idX > 12.0f + sumSz.x + 16.0f)
            {
                dl->AddText(ImVec2(fMin.x + idX, floorf(midY - idSz.y * 0.5f)),
                    SkyhookUI::ToU32(SkyhookUI::kTextDim, 0.85f * m_fadeAlpha), idBuf);

                ImGui::SetCursorPos(ImVec2(copyX, floorf((kStatusBarH - copyBtnH) * 0.5f)));
                if (SkyhookUI::Button("Copy##CopyFooterSteamId", ImVec2(copyBtnW, copyBtnH), SkyhookUI::ButtonStyle::Ghost, m_fadeAlpha, 2.0f))
                {
                    char raw[32];
                    V_snprintf(raw, sizeof(raw), "%llu", static_cast<unsigned long long>(myId));
                    ImGui::SetClipboardText(raw);
                    ImGui::InsertNotification({ ImGuiToastType::Success, 2500, "Copied SteamID (%s)", raw });
                }
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(3);

    ImGui::PopStyleVar(1); // Restore outer ItemSpacing

    ImGui::End();
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: draws the Steam server browser tab (Borderless Master-Detail)
//-----------------------------------------------------------------------------
void CBrowser::DrawBrowserPanel(void)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    constexpr float kCtrlH = 26.0f;

    // 0. Quick Match Strip (Auto-Match + Lowest-Ping Listen-Host Election)
    {
        static const char* kQmLabels[] = { "Trios (World's Edge)", "Duos", "Solos (Kings Canyon)", "TDM (Overflow)", "Firing Range" };
        static const char* kQmPlaylists[] = { "survival", "duos", "survival_solos", "custom_tdm", "survival_firingrange" };
        static const char* kQmMaps[] = { "mp_rr_desertlands_64k_x_64k", "mp_rr_desertlands_64k_x_64k", "mp_rr_canyonlands_mu1", "mp_rr_aqueduct", "mp_rr_canyonlands_staging" };

        const SteamPlatform::QuickMatchState_t qm = SteamPlatform::GetQuickMatchState();

        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.0f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, SkyhookUI::kRecessedBg);
        ImGui::SetNextItemWidth(190.0f);
        if (ImGui::Combo("##QuickMatchMode", &m_quickMatchPlaylistIdx, kQmLabels, IM_ARRAYSIZE(kQmLabels)))
        {
            SteamPlatform::SetPartyPlaylist(kQmPlaylists[m_quickMatchPlaylistIdx], kQmMaps[m_quickMatchPlaylistIdx]);
        }
        ImGui::PopStyleColor(1);
        ImGui::PopStyleVar(1);

        ImGui::SameLine(0.0f, 6.0f);
        if (qm.active)
        {
            if (SkyhookUI::Button(ICON_CI_CLOSE "  Cancel Queue##QmCancel", ImVec2(124.0f, kCtrlH), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                SteamPlatform::CancelQuickMatch();
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(SkyhookUI::kGreenSoftText, "%s", qm.statusText.c_str());
        }
        else
        {
            if (SkyhookUI::Button(ICON_CI_PLAY "  Quick Match##QmStart", ImVec2(124.0f, kCtrlH), SkyhookUI::ButtonStyle::Crimson, m_fadeAlpha, 2.0f))
            {
#ifdef CLIENT_DLL
                constexpr bool kCanHost = false;
#else
                constexpr bool kCanHost = true;
#endif
                const char* pl = kQmPlaylists[m_quickMatchPlaylistIdx];
                int minPlayers = 1;
                int maxPlayers = 60;
                std::string playlistMap;
                Playlists_GetQuickMatchRules(pl, minPlayers, maxPlayers, playlistMap);
                const std::string targetMap = !playlistMap.empty() ? playlistMap : std::string(kQmMaps[m_quickMatchPlaylistIdx]);
                SteamPlatform::StartQuickMatch(pl, targetMap, kCanHost, minPlayers, maxPlayers, 5);
            }
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(SkyhookUI::kTextDim, "Auto-joins lowest-ping match or elects a listen host if none exists");
        }
        ImGui::Dummy(ImVec2(0.0f, 2.0f));
    }

    // 1. Sleek Single-Row Toolbar: Search + Sliding Mode/Favorites/History Filter + Direct Join + Refresh
    if (DrawCompactInput("##ServerSearch", ICON_CI_SEARCH "  Search servers, maps, friends...",
        m_serverBrowserTextFilter.InputBuf, IM_ARRAYSIZE(m_serverBrowserTextFilter.InputBuf), 185.0f, m_fadeAlpha))
    {
        m_serverBrowserTextFilter.Build();
    }

    ImGui::SameLine(0.0f, 6.0f);
    static const char* kFilterLabels[] = { "All", "BR", "TDM", "Arenas", "Range", "Friends", "Fav", "History" };
    SkyhookUI::SegmentedControl("##BrowserModeSeg", kFilterLabels, 8, &m_modeFilter, 412.0f, kCtrlH, m_fadeAlpha, false);

    // Right-aligned Direct SteamID/IP Join + Refresh
    const float directW = 166.0f;
    const float joinW = 54.0f;
    const float refreshW = 28.0f;
    const float rightW = directW + joinW + refreshW + style.ItemSpacing.x * 2.0f;
    const float tx = ImGui::GetWindowContentRegionMax().x - rightW;

    if (tx > ImGui::GetCursorPosX() + 10.0f)
        ImGui::SameLine(tx);
    else
        ImGui::SameLine();

    const bool directSubmitted = DrawCompactInput("##DirectJoinQuick", "SteamID64 / IP:Port",
        m_serverAddressTextBuf, sizeof(m_serverAddressTextBuf), directW, m_fadeAlpha, ImGuiInputTextFlags_EnterReturnsTrue);

    ImGui::SameLine();
    const bool joinClicked = SkyhookUI::Button("Join##DirectJoinBtn", ImVec2(joinW, kCtrlH), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f);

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
    if (SkyhookUI::Button(ICON_CI_REFRESH "##BrowserRefresh", ImVec2(refreshW, kCtrlH), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
    {
        m_serverListMessage.clear();
        RefreshFriendsList();
        RefreshServerList();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Refresh servers & friends");

    if (!m_serverListMessage.empty())
    {
        ImGui::TextColored(SkyhookUI::kRoseText, "%s", m_serverListMessage.c_str());
    }

    ImGui::Dummy(ImVec2(0.0f, 4.0f));

    // 2. Snapshot Filtered Server List
    struct FilteredServerEntry_t
    {
        NetGameServer_t server;
        std::vector<std::string> friendNames;
    };
    std::vector<FilteredServerEntry_t> filteredServers;
    {
        AUTO_LOCK(g_ServerListManager.m_Mutex);
        for (size_t i = 0; i < g_ServerListManager.m_vServerList.size(); ++i)
        {
            const NetGameServer_t& s = g_ServerListManager.m_vServerList[i];
            std::vector<std::string> friendsHere = GetFriendsOnServer(s, m_cachedFriends);

            auto toSteamKey = [](const NetGameServer_t& sv)
            {
                SteamPlatform::ServerListing_t sl;
                sl.serverId = sv.serverId; sl.steamId = sv.steamId;
                sl.address = sv.address; sl.port = sv.port; sl.transport = sv.transport;
                return sl;
            };

            if (m_modeFilter == 5)
            {
                if (friendsHere.empty())
                    continue;
            }
            else if (m_modeFilter == 6)
            {
                if (!SteamPlatform::IsServerFavorite(toSteamKey(s)))
                    continue;
            }
            else if (m_modeFilter == 7)
            {
                if (!SteamPlatform::IsServerInHistory(toSteamKey(s)))
                    continue;
            }
            else if (!MatchesModeFilter(s.playlist, s.map, m_modeFilter))
            {
                continue;
            }

            const char* pszName = s.name.c_str();
            const char* pszMap = s.map.c_str();
            const char* pszPl = s.playlist.c_str();
            bool textMatch = m_serverBrowserTextFilter.PassFilter(pszName, pszName + s.name.length())
                || m_serverBrowserTextFilter.PassFilter(pszMap, pszMap + s.map.length())
                || m_serverBrowserTextFilter.PassFilter(pszPl, pszPl + s.playlist.length());

            if (!textMatch && !friendsHere.empty())
            {
                for (const auto& fn : friendsHere)
                {
                    if (m_serverBrowserTextFilter.PassFilter(fn.c_str(), fn.c_str() + fn.length()))
                    {
                        textMatch = true;
                        break;
                    }
                }
            }

            if (textMatch)
                filteredServers.push_back({ s, std::move(friendsHere) });
        }
    }

    const FilteredServerEntry_t* selectedEntry = nullptr;
    for (const auto& entry : filteredServers)
    {
        if (entry.server.serverId == m_selectedServerId)
        {
            selectedEntry = &entry;
            break;
        }
    }
    if (!selectedEntry && !filteredServers.empty())
    {
        selectedEntry = &filteredServers[0];
        m_selectedServerId = selectedEntry->server.serverId;
    }
    const NetGameServer_t* selectedServer = selectedEntry ? &selectedEntry->server : nullptr;

    // 3. Master-Detail Split Layout (Full Available Height Above Bottom Status Bar)
    const float bodyH = ImMax(220.0f, ImGui::GetContentRegionAvail().y);

    if (ImGui::BeginTable("##BrowserSplit", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody, ImVec2(0.0f, bodyH)))
    {
        ImGui::TableSetupColumn("List", ImGuiTableColumnFlags_WidthStretch, 68.0f);
        ImGui::TableSetupColumn("Inspector", ImGuiTableColumnFlags_WidthStretch, 32.0f);
        ImGui::TableNextRow();

        // Left: Crisp Matte Server List Panel
        ImGui::TableNextColumn();
        if (SkyhookUI::BeginCard("##ServerListCard", ImVec2(0.0f, bodyH), m_fadeAlpha, ImVec2(0.0f, 0.0f), ImVec4(0.106f, 0.114f, 0.122f, 1.00f)))
        {
            const ImGuiTableFlags tblFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_PadOuterX;
            if (ImGui::BeginTable("##ServerListTable", 6, tblFlags, ImVec2(0.0f, bodyH)))
            {
                ImGui::TableSetupColumn("Server Name", ImGuiTableColumnFlags_WidthStretch, 36.0f);
                ImGui::TableSetupColumn("Map", ImGuiTableColumnFlags_WidthStretch, 22.0f);
                ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthStretch, 14.0f);
                ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthFixed, 108.0f);
                ImGui::TableSetupColumn("Tick", ImGuiTableColumnFlags_WidthFixed, 50.0f);
                ImGui::TableSetupColumn("Relay", ImGuiTableColumnFlags_WidthFixed, 54.0f);
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableHeadersRow();

                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(filteredServers.size()));
                while (clipper.Step())
                {
                    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                    {
                        const FilteredServerEntry_t& entry = filteredServers[i];
                        const NetGameServer_t& s = entry.server;
                        const bool isSelected = (selectedServer && s.serverId == selectedServer->serverId);

                        ImGui::TableNextRow(ImGuiTableRowFlags_None, 30.0f);
                        ImGui::TableNextColumn();
                        ImGui::PushID(i);

                        const ImVec2 rowStart = ImGui::GetCursorScreenPos();
                        char rowId[32];
                        V_snprintf(rowId, sizeof(rowId), "##Row_%d", i);
                        const bool hasMap = s.map.empty() || V_stricmp(s.map.c_str(), "mp_lobby") == 0 || Mod_IsMapInstalled(s.map.c_str());
                        if (ImGui::Selectable(rowId, isSelected, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0.0f, 24.0f)))
                        {
                            m_selectedServerId = s.serverId;
                            selectedEntry = &entry;
                            selectedServer = &entry.server;
                            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                            {
                                if (hasMap)
                                    g_ServerListManager.ConnectToServerById(s.serverId);
                                else
                                    ImGui::InsertNotification({ ImGuiToastType::Error, 5500,
                                        "Map '%s' is not installed.\nEnable it in Skyhook Launcher -> Settings -> Game Files -> Optional Maps.",
                                        s.map.c_str() });
                            }
                        }

                        if ((!entry.friendNames.empty() || !hasMap) && ImGui::IsItemHovered())
                        {
                            ImGui::BeginTooltip();
                            if (!hasMap)
                            {
                                ImGui::TextColored(SkyhookUI::kAmber, ICON_CI_WARNING "  Map '%s' is not installed", s.map.c_str());
                                ImGui::TextColored(SkyhookUI::kTextMuted, "Enable it in Skyhook Launcher -> Settings -> Game Files -> Optional Maps");
                                if (!entry.friendNames.empty())
                                    ImGui::Separator();
                            }
                            if (!entry.friendNames.empty())
                            {
                                ImGui::TextColored(SkyhookUI::kGreen, ICON_CI_ORGANIZATION "  Friends on this server (%zu)", entry.friendNames.size());
                                for (const auto& fn : entry.friendNames)
                                    ImGui::TextUnformatted(fn.c_str());
                            }
                            ImGui::EndTooltip();
                        }

                        if (isSelected)
                        {
                            ImGui::GetWindowDrawList()->AddRectFilled(
                                ImVec2(rowStart.x - style.CellPadding.x, rowStart.y - 1.0f),
                                ImVec2(rowStart.x - style.CellPadding.x + 2.0f, rowStart.y + 24.0f),
                                SkyhookUI::ToU32(SkyhookUI::kAccent, m_fadeAlpha), 0.0f);
                        }

                        ImGui::SameLine(0.0f, 0.0f);
                        ImGui::SetCursorPosX(ImGui::GetCursorPosX() - 4.0f);
                        if (!entry.friendNames.empty())
                        {
                            char frBadge[24];
                            V_snprintf(frBadge, sizeof(frBadge), ICON_CI_ORGANIZATION " %zu", entry.friendNames.size());
                            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3.0f);
                            DrawMicroTag(frBadge, ImVec4(0.32f, 0.72f, 0.47f, 0.20f), SkyhookUI::kGreenSoftText, m_fadeAlpha);
                            ImGui::SameLine(0.0f, 6.0f);
                        }
                        ImGui::AlignTextToFramePadding();
                        const char* pszName = s.name.c_str();
                        ImGui::TextEx(pszName, pszName + s.name.length(), ImGuiTextFlags_NoWidthForLargeClippedText);

                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        if (!hasMap)
                        {
                            ImGui::TextColored(SkyhookUI::kAmber, "%s", s.map.c_str());
                            ImGui::SameLine(0.0f, 6.0f);
                            DrawMicroTag("MISSING", ImVec4(0.88f, 0.56f, 0.16f, 0.22f), SkyhookUI::kAmber, m_fadeAlpha);
                        }
                        else
                        {
                            ImGui::TextColored(SkyhookUI::kTextMuted, "%s", s.map.c_str());
                        }

                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextColored(ImVec4(0.75f, 0.79f, 0.86f, 1.00f), "%s", s.playlist.c_str());

                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        char pBuf[24];
                        V_snprintf(pBuf, sizeof(pBuf), "%d/%d", s.numPlayers, s.maxPlayers);
                        ImGui::TextUnformatted(pBuf);
                        ImGui::SameLine();
                        const ImVec2 barPos = ImGui::GetCursorScreenPos();
                        SkyhookUI::DrawCapacityBar(ImVec2(barPos.x, barPos.y + 9.0f), ImMax(28.0f, ImGui::GetContentRegionAvail().x - 6.0f), 4.0f, s.numPlayers, s.maxPlayers, m_fadeAlpha);

                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        if (s.tickRate > 0)
                        {
                            ImGui::TextColored(s.tickRate >= 60 ? SkyhookUI::kGreenSoftText : SkyhookUI::kTextMuted, "%dHz", s.tickRate);
                        }
                        else
                        {
                            ImGui::TextColored(SkyhookUI::kTextDim, "-");
                        }

                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        const bool isSdr = (s.transport == "steam" || s.transport.empty());
                        ImGui::TextColored(isSdr ? SkyhookUI::kGreen : SkyhookUI::kTextMuted, "%s", isSdr ? "SDR" : "UDP");

                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();

                if (filteredServers.empty())
                {
                    const ImVec2 tblMin = ImGui::GetItemRectMin();
                    const ImVec2 tblMax = ImGui::GetItemRectMax();
                    const char* const emptyMsg = (m_modeFilter == 5)
                        ? "None of your Steam friends are currently on a Skyhook server."
                        : (IsSteamInitialized()
                            ? "No matching Steam servers found. Host a match or click Refresh."
                            : "Steam is offline. Start Steam to browse servers, or use Direct Join above.");
                    const ImVec2 msgSz = ImGui::CalcTextSize(emptyMsg);
                    ImGui::GetWindowDrawList()->AddText(
                        ImVec2(tblMin.x + ImMax(16.0f, (tblMax.x - tblMin.x - msgSz.x) * 0.5f),
                               tblMin.y + 36.0f + ImMax(16.0f, (tblMax.y - tblMin.y - 36.0f - msgSz.y) * 0.5f)),
                        SkyhookUI::ToU32(SkyhookUI::kTextDim, m_fadeAlpha), emptyMsg);
                }
            }
        }
        SkyhookUI::EndCard();

        // Right: Sleek Flat Server Inspector (No Heavy Nested Cards)
        ImGui::TableNextColumn();
        if (SkyhookUI::BeginCard("##ServerInspectorCard", ImVec2(0.0f, bodyH), m_fadeAlpha, ImVec2(14.0f, 12.0f)))
        {
            if (selectedServer)
            {
                const bool isSdr = (selectedServer->transport == "steam" || selectedServer->transport.empty());
                const bool isFull = (selectedServer->maxPlayers > 0 && selectedServer->numPlayers >= selectedServer->maxPlayers);
                const bool hasSelectedMap = selectedServer->map.empty() || V_stricmp(selectedServer->map.c_str(), "mp_lobby") == 0 || Mod_IsMapInstalled(selectedServer->map.c_str());
                ImDrawList* const dl = ImGui::GetWindowDrawList();

                // Top metadata line: crisp Mode micro-tag + Transport dot
                DrawMicroTag(selectedServer->playlist.empty() ? "survival" : selectedServer->playlist.c_str(),
                    SkyhookUI::kAccentFill, SkyhookUI::kTextPrimary, m_fadeAlpha);
                ImGui::SameLine(0.0f, 8.0f);
                const ImVec2 tPos = ImGui::GetCursorScreenPos();
                dl->AddCircleFilled(ImVec2(tPos.x + 3.0f, tPos.y + 9.0f), 2.8f,
                    SkyhookUI::ToU32(isSdr ? SkyhookUI::kGreen : SkyhookUI::kTextMuted, m_fadeAlpha));
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 11.0f);
                ImGui::TextColored(isSdr ? SkyhookUI::kGreenSoftText : SkyhookUI::kTextMuted, "%s",
                    isSdr ? "Steam SDR" : "Direct UDP");

                ImGui::Dummy(ImVec2(0.0f, 2.0f));
                ImGui::PushFont(ImguiSystem()->GetBoldFont());
                ImGui::TextWrapped("%s", selectedServer->name.c_str());
                ImGui::PopFont();

                ImGui::PushFont(ImguiSystem()->GetMonoFont());
                ImGui::TextColored(hasSelectedMap ? SkyhookUI::kTextMuted : SkyhookUI::kAmber, "%s%s",
                    selectedServer->map.c_str(), hasSelectedMap ? "" : "  [NOT INSTALLED]");
                ImGui::PopFont();

                if (!selectedServer->description.empty())
                {
                    ImGui::Dummy(ImVec2(0.0f, 2.0f));
                    ImGui::TextColored(SkyhookUI::kTextDim, "%s", selectedServer->description.c_str());
                }

                // Subtle hairline divider
                ImGui::Dummy(ImVec2(0.0f, 4.0f));
                const ImVec2 divPos = ImGui::GetCursorScreenPos();
                dl->AddLine(divPos, ImVec2(divPos.x + ImGui::GetContentRegionAvail().x, divPos.y),
                    SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.07f), m_fadeAlpha), 1.0f);
                ImGui::Dummy(ImVec2(0.0f, 6.0f));

                // Clean key-value telemetry rows
                const char* idDisp = !selectedServer->steamId.empty() ? selectedServer->steamId.c_str() : selectedServer->address.c_str();
                ImGui::TextColored(SkyhookUI::kTextDim, "Host ID");
                ImGui::PushFont(ImguiSystem()->GetMonoFont());
                const ImVec2 idSz = ImGui::CalcTextSize(idDisp[0] ? idDisp : "Steam Lobby");
                ImGui::SameLine(ImMax(ImGui::GetCursorPosX() + 60.0f, ImGui::GetWindowContentRegionMax().x - idSz.x));
                ImGui::TextColored(SkyhookUI::kTextMuted, "%s", idDisp[0] ? idDisp : "Steam Lobby");
                ImGui::PopFont();

                ImGui::TextColored(SkyhookUI::kTextDim, "Transport");
                const char* trTxt = isSdr ? "Steam SDR Relay" : "Direct UDP";
                ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(trTxt).x);
                ImGui::TextColored(isSdr ? SkyhookUI::kGreenSoftText : SkyhookUI::kTextMuted, "%s", trTxt);

                ImGui::TextColored(SkyhookUI::kTextDim, "Tickrate");
                char tickTxt[24];
                if (selectedServer->tickRate > 0)
                    V_snprintf(tickTxt, sizeof(tickTxt), "%d Hz", selectedServer->tickRate);
                else
                    V_snprintf(tickTxt, sizeof(tickTxt), "20 Hz");
                ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(tickTxt).x);
                ImGui::TextColored(selectedServer->tickRate >= 60 ? SkyhookUI::kGreenSoftText : SkyhookUI::kTextMuted, "%s", tickTxt);

                ImGui::Dummy(ImVec2(0.0f, 4.0f));

                ImGui::TextColored(SkyhookUI::kTextDim, "Players");
                char capTxt[32];
                V_snprintf(capTxt, sizeof(capTxt), "%d / %d", selectedServer->numPlayers, selectedServer->maxPlayers);
                ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(capTxt).x);
                ImGui::TextColored(SkyhookUI::kTextPrimary, "%s", capTxt);

                SkyhookUI::DrawCapacityBar(ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail().x, 4.0f, selectedServer->numPlayers, selectedServer->maxPlayers, m_fadeAlpha);
                ImGui::Dummy(ImVec2(0.0f, 8.0f));

                if (selectedEntry && !selectedEntry->friendNames.empty())
                {
                    std::string friendListStr;
                    for (size_t fi = 0; fi < selectedEntry->friendNames.size(); ++fi)
                    {
                        if (fi > 0) friendListStr += ", ";
                        friendListStr += selectedEntry->friendNames[fi];
                    }

                    if (SkyhookUI::BeginCard("##InspFriends", ImVec2(0.0f, 48.0f), m_fadeAlpha, ImVec2(10.0f, 6.0f), SkyhookUI::kRecessedBg))
                    {
                        ImGui::TextColored(SkyhookUI::kGreenSoftText, ICON_CI_ORGANIZATION "  Friends Playing (%zu)", selectedEntry->friendNames.size());
                        ImGui::TextColored(SkyhookUI::kTextPrimary, "%s", friendListStr.c_str());
                    }
                    SkyhookUI::EndCard();
                    ImGui::Dummy(ImVec2(0.0f, 6.0f));
                }

                if (!hasSelectedMap)
                {
                    if (SkyhookUI::BeginCard("##InspMissingMap", ImVec2(0.0f, 52.0f), m_fadeAlpha, ImVec2(10.0f, 6.0f), ImVec4(0.24f, 0.15f, 0.08f, 0.90f)))
                    {
                        ImGui::TextColored(SkyhookUI::kAmber, ICON_CI_WARNING "  Map Not Installed");
                        ImGui::TextColored(SkyhookUI::kTextMuted, "Enable '%s' in Skyhook Launcher -> Game Files.", selectedServer->map.c_str());
                    }
                    SkyhookUI::EndCard();
                    ImGui::Dummy(ImVec2(0.0f, 6.0f));
                }

                const float spacer = ImGui::GetContentRegionAvail().y - 98.0f;
                if (spacer > 4.0f)
                    ImGui::Dummy(ImVec2(0.0f, spacer));

                const bool canJoinSelected = !isFull && hasSelectedMap;
                const char* joinLbl = !hasSelectedMap
                    ? ICON_CI_WARNING "  Missing Map##InspectorJoin"
                    : (isFull
                        ? "Server Full##InspectorJoin"
                        : (isSdr ? ICON_CI_PLAY "  Join via Steam SDR##InspectorJoin" : ICON_CI_PLAY "  Join Match##InspectorJoin"));
                if (SkyhookUI::Button(joinLbl, ImVec2(-1.0f, 32.0f), canJoinSelected ? SkyhookUI::ButtonStyle::Crimson : SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f) && canJoinSelected)
                {
                    g_ServerListManager.ConnectToServerById(selectedServer->serverId);
                }

                // Account-Synced Steam Favorite Toggle
                {
                    SteamPlatform::ServerListing_t favKey;
                    favKey.serverId = selectedServer->serverId;
                    favKey.steamId = selectedServer->steamId;
                    favKey.address = selectedServer->address;
                    favKey.port = selectedServer->port;
                    favKey.transport = selectedServer->transport;
                    const bool isFav = SteamPlatform::IsServerFavorite(favKey);
                    const char* favLbl = isFav
                        ? ICON_CI_STAR_FULL "  Remove Favorite (Steam)##InspectorFav"
                        : ICON_CI_STAR_EMPTY "  Add to Steam Favorites##InspectorFav";
                    if (SkyhookUI::Button(favLbl, ImVec2(-1.0f, 26.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                    {
                        SteamPlatform::SetServerFavorite(favKey, !isFav);
                        ImGui::InsertNotification({ ImGuiToastType::Success, 2200,
                            !isFav ? "Saved to Steam Account Favorites" : "Removed from Steam Favorites" });
                    }
                }

                if (SkyhookUI::Button(ICON_CI_COPY "  Copy Host ID##InspectorCopyId", ImVec2(-1.0f, 26.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                {
                    const std::string& copyVal = !selectedServer->steamId.empty() ? selectedServer->steamId : selectedServer->address;
                    if (!copyVal.empty())
                    {
                        ImGui::SetClipboardText(copyVal.c_str());
                        ImGui::InsertNotification({ ImGuiToastType::Success, 2500, "Copied Host ID (%s)", copyVal.c_str() });
                    }
                }
            }
            else
            {
                DrawSectionTitle(ICON_CI_INFO, "Server Inspector", nullptr);
                ImGui::PushStyleColor(ImGuiCol_Text, SkyhookUI::kTextMuted);
                ImGui::TextWrapped("Select a server from the list to inspect its map, capacity, and relay details.");
                ImGui::PopStyleColor();
                ImGui::Dummy(ImVec2(0.0f, 6.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, SkyhookUI::kTextDim);
                ImGui::TextWrapped("Tip: Paste a friend's SteamID64 into Direct Join above to connect immediately.");
                ImGui::PopStyleColor();
            }
        }
        SkyhookUI::EndCard();

        ImGui::EndTable();
    }
}

//-----------------------------------------------------------------------------
// Purpose: draws the Steam Friends playing Skyhook tab (with 1-click Join)
//-----------------------------------------------------------------------------
void CBrowser::DrawFriendsPanel(void)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    constexpr float kCtrlH = 26.0f;

    // 1. Sleek Top Toolbar: Search + Status Filter + Invite + Refresh
    if (DrawCompactInput("##FriendsSearch", ICON_CI_SEARCH "  Search friends, servers, maps...",
        m_friendsTextFilter.InputBuf, IM_ARRAYSIZE(m_friendsTextFilter.InputBuf), 235.0f, m_fadeAlpha))
    {
        m_friendsTextFilter.Build();
    }

    ImGui::SameLine(0.0f, 6.0f);
    static const char* kFriendFilters[] = { "All", "In Match", "In Lobby" };
    SkyhookUI::SegmentedControl("##FriendsStatusSeg", kFriendFilters, 3, &m_friendsFilter, 200.0f, kCtrlH, m_fadeAlpha, false);

    const bool hasHostedLobby = (SteamPlatform::GetHostedLobbyID() != 0);
    const float inviteW = hasHostedLobby ? 96.0f : 0.0f;
    const float refreshW = 28.0f;
    const float rightW = refreshW + (hasHostedLobby ? (inviteW + style.ItemSpacing.x) : 0.0f);
    const float tx = ImGui::GetWindowContentRegionMax().x - rightW;
    if (tx > ImGui::GetCursorPosX() + 10.0f)
        ImGui::SameLine(tx);
    else
        ImGui::SameLine();

    if (hasHostedLobby)
    {
        if (SkyhookUI::Button(ICON_CI_PERSON_ADD " Invite##FriendsInvite", ImVec2(inviteW, kCtrlH), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
        {
            SteamPlatform::OpenLobbyInviteDialog();
        }
        ImGui::SameLine();
    }

    if (SkyhookUI::Button(ICON_CI_REFRESH "##FriendsRefresh", ImVec2(refreshW, kCtrlH), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
    {
        RefreshFriendsList();
        RefreshServerList();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Refresh friends & servers");

    ImGui::Dummy(ImVec2(0.0f, 4.0f));

    // 2. Filter friends list
    std::vector<SteamPlatform::FriendInfo_t> filteredFriends;
    for (const auto& f : m_cachedFriends)
    {
        if (m_friendsFilter == 1 && !f.inServer)
            continue;
        if (m_friendsFilter == 2 && f.inServer)
            continue;

        const bool match =
            m_friendsTextFilter.PassFilter(f.personaName.c_str(), f.personaName.c_str() + f.personaName.length()) ||
            m_friendsTextFilter.PassFilter(f.serverName.c_str(), f.serverName.c_str() + f.serverName.length()) ||
            m_friendsTextFilter.PassFilter(f.map.c_str(), f.map.c_str() + f.map.length()) ||
            m_friendsTextFilter.PassFilter(f.playlist.c_str(), f.playlist.c_str() + f.playlist.length());

        if (match)
            filteredFriends.push_back(f);
    }

    // 3. Neutral Charcoal Friends Table Card (Full Available Height)
    const float bodyH = ImMax(220.0f, ImGui::GetContentRegionAvail().y);

    if (SkyhookUI::BeginCard("##FriendsListCard", ImVec2(0.0f, bodyH), m_fadeAlpha, ImVec2(0.0f, 0.0f), ImVec4(0.106f, 0.114f, 0.122f, 1.00f)))
    {
        const ImGuiTableFlags tblFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_PadOuterX;
        if (ImGui::BeginTable("##FriendsTable", 4, tblFlags, ImVec2(0.0f, bodyH)))
        {
            ImGui::TableSetupColumn("Friend", ImGuiTableColumnFlags_WidthStretch, 26.0f);
            ImGui::TableSetupColumn("Server / Status", ImGuiTableColumnFlags_WidthStretch, 32.0f);
            ImGui::TableSetupColumn("Map & Mode", ImGuiTableColumnFlags_WidthStretch, 22.0f);
            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 170.0f);
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();

            ImDrawList* const dl = ImGui::GetWindowDrawList();
            for (int i = 0; i < static_cast<int>(filteredFriends.size()); ++i)
            {
                const SteamPlatform::FriendInfo_t& f = filteredFriends[i];

                ImGui::TableNextRow(ImGuiTableRowFlags_None, 34.0f);
                ImGui::TableNextColumn();
                ImGui::PushID(i);

                // Online status dot + Friend Name
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const ImVec4 dotCol = f.inServer ? SkyhookUI::kGreen : SkyhookUI::kTextDim;
                dl->AddCircleFilled(ImVec2(p.x + 6.0f, p.y + 12.0f), 3.0f, SkyhookUI::ToU32(dotCol, m_fadeAlpha));
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 16.0f);
                ImGui::AlignTextToFramePadding();
                ImGui::PushFont(ImguiSystem()->GetBoldFont());
                ImGui::TextColored(SkyhookUI::kTextPrimary, "%s", f.personaName.c_str());
                ImGui::PopFont();

                // Server Name / Status
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                if (f.inServer)
                {
                    const char* srvDisp = !f.serverName.empty() ? f.serverName.c_str() : "Skyhook Match";
                    ImGui::TextColored(SkyhookUI::kTextPrimary, "%s", srvDisp);
                }
                else
                {
                    ImGui::TextColored(SkyhookUI::kTextMuted, "%s", f.statusText.c_str());
                }

                // Map & Mode
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                if (f.inServer && (!f.playlist.empty() || !f.map.empty()))
                {
                    if (!f.playlist.empty() && !f.map.empty())
                        ImGui::TextColored(SkyhookUI::kTextMuted, "%s  |  %s", f.playlist.c_str(), f.map.c_str());
                    else if (!f.map.empty())
                        ImGui::TextColored(SkyhookUI::kTextMuted, "%s", f.map.c_str());
                    else
                        ImGui::TextColored(SkyhookUI::kTextMuted, "%s", f.playlist.c_str());
                }
                else
                {
                    ImGui::TextColored(SkyhookUI::kTextDim, "-");
                }

                // Join Match / Join Party + Invite Action Buttons
                ImGui::TableNextColumn();
                if (f.inServer && f.canJoin)
                {
                    const bool hasFriendMap = f.map.empty() || V_stricmp(f.map.c_str(), "mp_lobby") == 0 || Mod_IsMapInstalled(f.map.c_str());
                    if (hasFriendMap)
                    {
                        if (SkyhookUI::Button(ICON_CI_PLAY " Join##JoinFriend", ImVec2(76.0f, 24.0f), SkyhookUI::ButtonStyle::Crimson, m_fadeAlpha, 2.0f))
                        {
                            g_ServerListManager.ConnectToFriend(f);
                        }
                    }
                    else
                    {
                        if (SkyhookUI::Button(ICON_CI_WARNING " No Map##JoinFriend", ImVec2(76.0f, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                        {
                            ImGui::InsertNotification({ ImGuiToastType::Error, 5500,
                                "Cannot join %s — map '%s' is not installed.\nEnable it in Skyhook Launcher -> Settings -> Game Files -> Optional Maps.",
                                f.personaName.c_str(), f.map.c_str() });
                        }
                        if (ImGui::IsItemHovered())
                        {
                            ImGui::BeginTooltip();
                            ImGui::TextColored(SkyhookUI::kAmber, "Map '%s' is not installed", f.map.c_str());
                            ImGui::TextColored(SkyhookUI::kTextMuted, "Enable it in Skyhook Launcher -> Game Files -> Optional Maps");
                            ImGui::EndTooltip();
                        }
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                }
                else if (f.canJoinParty && f.partyLobbyId != 0)
                {
                    if (SkyhookUI::Button(ICON_CI_ORGANIZATION " Party##JoinPartyFriend", ImVec2(76.0f, 24.0f), SkyhookUI::ButtonStyle::Crimson, m_fadeAlpha, 2.0f))
                    {
                        g_ServerListManager.ConnectToFriend(f);
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                }

                if (SkyhookUI::Button(ICON_CI_PERSON_ADD " Invite##InviteFriendParty", ImVec2(78.0f, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                {
                    if (SteamPlatform::InviteFriendToParty(f.steamId))
                        ImGui::InsertNotification({ ImGuiToastType::Success, 2500, "Invited %s to your Steam Party", f.personaName.c_str() });
                }

                ImGui::PopID();
            }

            ImGui::EndTable();

            if (filteredFriends.empty())
            {
                const ImVec2 tblMin = ImGui::GetItemRectMin();
                const ImVec2 tblMax = ImGui::GetItemRectMax();
                const char* const emptyMsg = !IsSteamInitialized()
                    ? "Steam is offline. Start Steam to see friends playing Skyhook."
                    : (m_cachedFriends.empty()
                        ? "No Steam friends are currently online in Skyhook."
                        : "No friends match the current filter.");
                const ImVec2 msgSz = ImGui::CalcTextSize(emptyMsg);
                ImGui::GetWindowDrawList()->AddText(
                    ImVec2(tblMin.x + ImMax(16.0f, (tblMax.x - tblMin.x - msgSz.x) * 0.5f),
                           tblMin.y + 36.0f + ImMax(16.0f, (tblMax.y - tblMin.y - 36.0f - msgSz.y) * 0.5f)),
                    SkyhookUI::ToU32(SkyhookUI::kTextDim, m_fadeAlpha), emptyMsg);
            }
        }
    }
    SkyhookUI::EndCard();
}

//-----------------------------------------------------------------------------
// Purpose: draws the Steam Pre-Game Party / Squad panel (with Chat & Ready)
//-----------------------------------------------------------------------------
void CBrowser::DrawPartyPanel(void)
{
    const SteamPlatform::PartyState_t party = SteamPlatform::GetPartyState();
    const float bodyH = ImMax(220.0f, ImGui::GetContentRegionAvail().y);

    if (!IsSteamInitialized())
    {
        ImGui::TextColored(SkyhookUI::kAmber, "Steam is offline. Start Steam to form squads and invite friends.");
        return;
    }

    if (ImGui::BeginTable("##PartySplit", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody, ImVec2(0.0f, bodyH)))
    {
        ImGui::TableSetupColumn("Squad", ImGuiTableColumnFlags_WidthStretch, 55.0f);
        ImGui::TableSetupColumn("Chat", ImGuiTableColumnFlags_WidthStretch, 45.0f);
        ImGui::TableNextRow();

        // Left: Squad Roster & Controls
        ImGui::TableNextColumn();
        if (SkyhookUI::BeginCard("##PartyRosterCard", ImVec2(0.0f, bodyH), m_fadeAlpha, ImVec2(14.0f, 12.0f)))
        {
            DrawSectionTitle(ICON_CI_ORGANIZATION, "Pre-Game Squad (Steam Party)",
                party.inParty ? (party.friendsOnly ? "Friends Only" : "Public") : "Solo");

            if (!party.inParty)
            {
                ImGui::TextColored(SkyhookUI::kTextMuted, "Create a Steam Party to invite up to 2 friends, chat before launch, and enter matches together on the same squad.");
                ImGui::Dummy(ImVec2(0.0f, 10.0f));
                if (SkyhookUI::Button(ICON_CI_PERSON_ADD "  Create Squad & Invite Friends##PartyCreate", ImVec2(240.0f, 32.0f), SkyhookUI::ButtonStyle::Crimson, m_fadeAlpha, 2.0f))
                {
                    SteamPlatform::OpenPartyInviteDialog();
                }
            }
            else
            {
                if (SkyhookUI::Button(ICON_CI_PERSON_ADD "  Invite Friends##PartyInv", ImVec2(130.0f, 26.0f), SkyhookUI::ButtonStyle::Crimson, m_fadeAlpha, 2.0f))
                    SteamPlatform::OpenPartyInviteDialog();
                ImGui::SameLine();
                if (SkyhookUI::Button(m_partyLocalReady ? ICON_CI_CHECK "  Ready##PartyRdy" : "Ready Up##PartyRdy",
                    ImVec2(100.0f, 26.0f), m_partyLocalReady ? SkyhookUI::ButtonStyle::CrimsonSoft : SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                {
                    m_partyLocalReady = !m_partyLocalReady;
                    SteamPlatform::SetPartyMemberState("", "", m_partyLocalReady, -1, -1, -1, false);
                }
                if (party.isLeader)
                {
                    ImGui::SameLine();
                    if (SkyhookUI::Button(party.friendsOnly ? "Privacy: Friends##PartyPriv" : "Privacy: Public##PartyPriv",
                        ImVec2(126.0f, 26.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                    {
                        SteamPlatform::SetPartyPrivacy(!party.friendsOnly);
                    }
                }
                ImGui::SameLine();
                if (SkyhookUI::Button("Leave##PartyLeave", ImVec2(64.0f, 26.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                {
                    m_partyLocalReady = false;
                    SteamPlatform::LeaveParty();
                }

                ImGui::Dummy(ImVec2(0.0f, 8.0f));
                for (size_t i = 0; i < party.members.size(); ++i)
                {
                    const auto& m = party.members[i];
                    ImGui::PushID(static_cast<int>(i));
                    if (SkyhookUI::BeginCard("##PartySlot", ImVec2(0.0f, 52.0f), m_fadeAlpha, ImVec2(10.0f, 8.0f), SkyhookUI::kRecessedBg))
                    {
                        ImGui::PushFont(ImguiSystem()->GetBoldFont());
                        ImGui::TextColored(SkyhookUI::kTextPrimary, "%s%s", m.personaName.c_str(), m.isLeader ? "  [LEADER]" : "");
                        ImGui::PopFont();
                        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 70.0f);
                        ImGui::TextColored(m.ready ? SkyhookUI::kGreen : SkyhookUI::kTextDim, "%s", m.ready ? "READY" : "NOT READY");
                        ImGui::TextColored(SkyhookUI::kTextMuted, "Lvl %d  |  %d Kills  |  %d Wins  |  %s",
                            m.level, m.kills, m.wins, m.legend.empty() ? "Legend" : m.legend.c_str());
                    }
                    SkyhookUI::EndCard();
                    ImGui::Dummy(ImVec2(0.0f, 4.0f));
                    ImGui::PopID();
                }
            }
        }
        SkyhookUI::EndCard();

        // Right: Live Steam Lobby Party Chat
        ImGui::TableNextColumn();
        if (SkyhookUI::BeginCard("##PartyChatCard", ImVec2(0.0f, bodyH), m_fadeAlpha, ImVec2(14.0f, 12.0f)))
        {
            DrawSectionTitle(ICON_CI_COMMENT_DISCUSSION, "Party Chat", nullptr);

            const float chatH = ImMax(100.0f, ImGui::GetContentRegionAvail().y - 34.0f);
            if (ImGui::BeginChild("##PartyChatScroll", ImVec2(0.0f, chatH), false))
            {
                if (party.chat.empty())
                {
                    ImGui::TextColored(SkyhookUI::kTextDim, party.inParty ? "No messages yet." : "Join or create a party to chat.");
                }
                else
                {
                    for (const auto& cm : party.chat)
                    {
                        ImGui::TextColored(SkyhookUI::kGreenSoftText, "%s:", cm.senderName.c_str());
                        ImGui::SameLine();
                        ImGui::TextWrapped("%s", cm.message.c_str());
                    }
                }
            }
            ImGui::EndChild();

            const float sendW = 60.0f;
            const bool enterSent = DrawCompactInput("##PartyChatInp", "Message squad...", m_partyChatInputBuf,
                sizeof(m_partyChatInputBuf), ImMax(120.0f, ImGui::GetContentRegionAvail().x - sendW - 8.0f),
                m_fadeAlpha, ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            const bool btnSent = SkyhookUI::Button("Send##PartyChatSend", ImVec2(sendW, 26.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f);
            if ((enterSent || btnSent) && m_partyChatInputBuf[0] && party.inParty)
            {
                SteamPlatform::SendPartyChat(m_partyChatInputBuf);
                m_partyChatInputBuf[0] = '\0';
            }
        }
        SkyhookUI::EndCard();
        ImGui::EndTable();
    }
}

//-----------------------------------------------------------------------------
// Purpose: draws the Cloudflare D1 Career Stats & Global Leaderboard panel
//-----------------------------------------------------------------------------
void CBrowser::DrawStatsPanel(void)
{
    static const char* kMetrics[] = { "kills", "wins", "damage", "xp" };
    static const char* kMetricLabels[] = { "Kills", "Wins", "Damage", "XP" };

    if (!m_statsLeaderboardFetched)
    {
        m_statsLeaderboardFetched = true;
        g_StatsClient.FetchLeaderboardAsync(kMetrics[m_statsLeaderboardMetric], "", 25);
        const uint64_t myId = SteamPlatform::GetSteamID();
        if (myId != 0)
            g_StatsClient.FetchPlayerProfileAsync(myId);
    }

    const float bodyH = ImMax(220.0f, ImGui::GetContentRegionAvail().y);
    if (ImGui::BeginTable("##StatsSplit", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody, ImVec2(0.0f, bodyH)))
    {
        ImGui::TableSetupColumn("Career", ImGuiTableColumnFlags_WidthStretch, 38.0f);
        ImGui::TableSetupColumn("Leaderboard", ImGuiTableColumnFlags_WidthStretch, 62.0f);
        ImGui::TableNextRow();

        // Left: Local Player Career Stats
        ImGui::TableNextColumn();
        if (SkyhookUI::BeginCard("##MyStatsCard", ImVec2(0.0f, bodyH), m_fadeAlpha, ImVec2(14.0f, 12.0f)))
        {
            DrawSectionTitle(ICON_CI_ACCOUNT, "Career Stats (Cloudflare D1)", nullptr);
            PlayerStatsProfile_t prof;
            const uint64_t myId = SteamPlatform::GetSteamID();
            const bool hasProf = (myId != 0 && g_StatsClient.GetCachedProfile(myId, prof));

            if (hasProf)
            {
                const float kd = (prof.deaths > 0) ? (static_cast<float>(prof.kills) / static_cast<float>(prof.deaths)) : static_cast<float>(prof.kills);
                ImGui::PushFont(ImguiSystem()->GetBoldFont());
                ImGui::TextColored(SkyhookUI::kTextPrimary, "%s  —  Level %d",
                    prof.personaName.empty() ? SteamPlatform::GetPersonaName().c_str() : prof.personaName.c_str(), prof.level);
                ImGui::PopFont();
                ImGui::TextColored(SkyhookUI::kTextMuted, "XP: %d  |  Matches: %d", prof.xp, prof.matches);
                ImGui::Dummy(ImVec2(0.0f, 8.0f));

                auto statRow = [](const char* k, const char* v)
                {
                    ImGui::TextColored(SkyhookUI::kTextDim, "%s", k);
                    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(v).x);
                    ImGui::TextColored(SkyhookUI::kTextPrimary, "%s", v);
                };

                char buf[32];
                V_snprintf(buf, sizeof(buf), "%d", prof.kills); statRow("Kills", buf);
                V_snprintf(buf, sizeof(buf), "%d", prof.deaths); statRow("Deaths", buf);
                V_snprintf(buf, sizeof(buf), "%.2f", kd); statRow("K/D Ratio", buf);
                V_snprintf(buf, sizeof(buf), "%d", prof.wins); statRow("Wins", buf);
                V_snprintf(buf, sizeof(buf), "%d", prof.top3); statRow("Top 3 Finishes", buf);
                V_snprintf(buf, sizeof(buf), "%d", prof.damage); statRow("Total Damage", buf);
                V_snprintf(buf, sizeof(buf), "%d", prof.headshots); statRow("Headshots", buf);
                V_snprintf(buf, sizeof(buf), "%d", prof.revives); statRow("Revives", buf);
            }
            else
            {
                ImGui::TextColored(SkyhookUI::kTextDim, "No stats recorded yet. Play on a Skyhook server to track career stats.");
            }

            ImGui::Dummy(ImVec2(0.0f, 10.0f));
            if (SkyhookUI::Button(ICON_CI_REFRESH "  Refresh Stats##StatsRefresh", ImVec2(-1.0f, 26.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
            {
                if (myId != 0) g_StatsClient.FetchPlayerProfileAsync(myId);
                g_StatsClient.FetchLeaderboardAsync(kMetrics[m_statsLeaderboardMetric], "", 25);
            }
        }
        SkyhookUI::EndCard();

        // Right: Global Leaderboard
        ImGui::TableNextColumn();
        if (SkyhookUI::BeginCard("##LeaderboardCard", ImVec2(0.0f, bodyH), m_fadeAlpha, ImVec2(14.0f, 12.0f)))
        {
            DrawSectionTitle(ICON_CI_GRAPH, "Global Leaderboard", "skyhook-stats");

            const int prevMetric = m_statsLeaderboardMetric;
            SkyhookUI::SegmentedControl("##LbMetricSeg", kMetricLabels, 4, &m_statsLeaderboardMetric, 260.0f, 24.0f, m_fadeAlpha, false);
            if (m_statsLeaderboardMetric != prevMetric)
                g_StatsClient.FetchLeaderboardAsync(kMetrics[m_statsLeaderboardMetric], "", 25);

            ImGui::Dummy(ImVec2(0.0f, 6.0f));

            const auto lb = g_StatsClient.GetCachedLeaderboard();
            const float tblH = ImMax(120.0f, ImGui::GetContentRegionAvail().y);
            if (ImGui::BeginTable("##LbTable", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0.0f, tblH)))
            {
                ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 32.0f);
                ImGui::TableSetupColumn("Player", ImGuiTableColumnFlags_WidthStretch, 38.0f);
                ImGui::TableSetupColumn("Lvl", ImGuiTableColumnFlags_WidthFixed, 42.0f);
                ImGui::TableSetupColumn("Kills", ImGuiTableColumnFlags_WidthFixed, 58.0f);
                ImGui::TableSetupColumn("Wins", ImGuiTableColumnFlags_WidthFixed, 52.0f);
                ImGui::TableSetupColumn("Damage", ImGuiTableColumnFlags_WidthFixed, 76.0f);
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableHeadersRow();

                for (size_t i = 0; i < lb.size(); ++i)
                {
                    const auto& e = lb[i];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn(); ImGui::TextColored(SkyhookUI::kTextDim, "%zu", i + 1);
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(e.personaName.c_str());
                    ImGui::TableNextColumn(); ImGui::Text("%d", e.level);
                    ImGui::TableNextColumn(); ImGui::Text("%d", e.kills);
                    ImGui::TableNextColumn(); ImGui::Text("%d", e.wins);
                    ImGui::TableNextColumn(); ImGui::Text("%d", e.damage);
                }
                ImGui::EndTable();
            }
        }
        SkyhookUI::EndCard();
        ImGui::EndTable();
    }
}

//-----------------------------------------------------------------------------
// Purpose: refreshes Steam friends currently playing Skyhook
//-----------------------------------------------------------------------------
void CBrowser::RefreshFriendsList(void)
{
    if (!IsSteamInitialized())
    {
        m_cachedFriends.clear();
        return;
    }

    SteamPlatform::RequestFriendsRichPresence();
    m_cachedFriends = SteamPlatform::GetSkyhookFriends();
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

void CBrowser::HiddenServersModal(void)
{
}

void CBrowser::HandleInvalidFields(const bool offline)
{
    if (!offline && m_serverName.empty())
    {
        m_hostMessage = "Server name is required for Friends/Public lobbies.";
        m_hostMessageColor = SkyhookUI::kRoseText;
    }
    else if (m_levelName.empty())
    {
        m_hostMessage = "Please choose a map.";
        m_hostMessageColor = SkyhookUI::kRoseText;
    }
    else if (m_modeName.empty())
    {
        m_hostMessage = "Please choose a playlist / mode.";
        m_hostMessageColor = SkyhookUI::kRoseText;
    }
}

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

    m_maxPlayers = clamp(pVars->GetInt("max_players", 60), 1, 60);
#endif // !CLIENT_DLL
}

void CBrowser::ApplyHostMatchSettings(void)
{
#ifndef CLIENT_DLL
    m_maxPlayers = clamp(m_maxPlayers, 1, 60);
    m_tickRateIndex = clamp(m_tickRateIndex, 0, 3);
    sv_tickrate.SetValue(kTickRatePresets[m_tickRateIndex]);

    m_botDiffIndex = clamp(m_botDiffIndex, 0, 3);
    bot_difficulty.SetValue(kBotDiffValues[m_botDiffIndex]);

    int targetFill = 0;
    if (m_botFillMode == 1) targetFill = ImMin(12, m_maxPlayers);
    else if (m_botFillMode == 2) targetFill = ImMin(30, m_maxPlayers);
    else if (m_botFillMode == 3) targetFill = m_maxPlayers;
    bot_autofill.SetValue(targetFill);

    if (hostname && !m_serverName.empty())
        hostname->SetValue(m_serverName.c_str());

    // Ensure Steam SDR/P2P transport is active for public/friends Steam listen servers.
    if (pylon_host_visibility.GetInt() > 0 && IsSteamInitialized())
        sv_steam_transport.SetValue(1);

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
// Purpose: draws the borderless modern Host Match panel (Zero Hard Lines)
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
    const bool isLiveMap = serverActive && g_pHostState->m_levelName[0] && V_stricmp(g_pHostState->m_levelName, "mp_lobby") != 0;

    // 1. Compact Sleek Live Session Strip
    if (SkyhookUI::BeginCard("##HostStatusStrip", ImVec2(0.0f, 36.0f), m_fadeAlpha, ImVec2(12.0f, 6.0f)))
    {
        ImGui::AlignTextToFramePadding();

        const ImVec4 dotCol = (isLiveMap || steamReady) ? SkyhookUI::kGreen : SkyhookUI::kAmber;
        const char* statusTxt = isLiveMap
            ? ((lobbyId != 0) ? "LIVE  |  Steam Lobby" : "LIVE  |  Local Session")
            : (steamReady ? "Steam SDR Ready" : "Steam Offline");

        ImDrawList* const dl = ImGui::GetWindowDrawList();
        const ImVec2 cpos = ImGui::GetCursorScreenPos();
        const float cy = cpos.y + ImGui::GetFrameHeight() * 0.5f;
        dl->AddCircleFilled(ImVec2(cpos.x + 4.0f, cy), 3.0f, SkyhookUI::ToU32(dotCol, m_fadeAlpha));
        ImGui::Dummy(ImVec2(10.0f, 0.0f));
        ImGui::SameLine(0.0f, 6.0f);

        ImGui::PushFont(ImguiSystem()->GetBoldFont());
        ImGui::TextColored(dotCol, "%s", statusTxt);
        ImGui::PopFont();

        if (isLiveMap)
        {
            const int curPlayers = g_pServer->GetNumClients();
            const int maxPlayers = gpGlobals ? gpGlobals->maxClients : m_maxPlayers;
            const int liveTick = (g_pCommonHostState && g_pCommonHostState->interval_per_tick > 0.0001f)
                ? static_cast<int>(std::lround(1.0f / g_pCommonHostState->interval_per_tick))
                : kTickRatePresets[clamp(m_tickRateIndex, 0, 3)];
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::PushFont(ImguiSystem()->GetMonoFont());
            ImGui::TextColored(SkyhookUI::kTextMuted, "%s  |  %d Hz  |  %d / %d Players", g_pHostState->m_levelName, liveTick, curPlayers, maxPlayers);
            ImGui::PopFont();
        }

        if (steamReady && mySteamId != 0 && lobbyId != 0)
        {
            const float inviteW = 104.0f;
            const float tx = ImGui::GetWindowContentRegionMax().x - inviteW;
            if (tx > ImGui::GetCursorPosX() + 12.0f)
            {
                ImGui::SameLine(tx);
                if (SkyhookUI::Button(ICON_CI_PERSON " Invite##HostInvite", ImVec2(inviteW, 24.0f), SkyhookUI::ButtonStyle::SuccessSoft, m_fadeAlpha, 2.0f))
                {
                    SteamPlatform::OpenLobbyInviteDialog();
                }
            }
        }
    }
    SkyhookUI::EndCard();

    ImGui::Dummy(ImVec2(0.0f, 4.0f));

    // 2. Balanced Two-Column Borderless Cards (Tight, Zero Dead Space!)
    const float footerReserve = m_showServerTools ? (serverActive ? 116.0f : 82.0f) : 42.0f;
    const float cardH = ImClamp(ImGui::GetContentRegionAvail().y - footerReserve, 376.0f, 440.0f);

    if (ImGui::BeginTable("##HostSplitLayout", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody))
    {
        ImGui::TableSetupColumn("Setup", ImGuiTableColumnFlags_WidthStretch, 50.0f);
        ImGui::TableSetupColumn("Rules", ImGuiTableColumnFlags_WidthStretch, 50.0f);
        ImGui::TableNextRow();

        // Left Card: Match Setup
        ImGui::TableNextColumn();
        if (SkyhookUI::BeginCard("##HostSetupCard", ImVec2(0.0f, cardH), m_fadeAlpha, ImVec2(14.0f, 12.0f)))
        {
            DrawSectionTitle(ICON_CI_SETTINGS_GEAR, "Match Setup", "Steam Matchmaking");

            ImGui::TextColored(SkyhookUI::kTextMuted, "Match Name");
            if (SkyhookUI::InputTextWithHint("##HostServerName", "Shown in Steam Server Browser", &m_serverName, -FLT_MIN, m_fadeAlpha))
            {
                hostname->SetValue(m_serverName.c_str());
            }

            ImGui::Dummy(ImVec2(0.0f, 4.0f));

            ImGui::TextColored(SkyhookUI::kTextMuted, "Description");
            if (SkyhookUI::InputTextWithHint("##HostServerDesc", "Optional rules, region, or notes", &m_serverDescription, -FLT_MIN, m_fadeAlpha))
            {
                hostdesc.SetValue(m_serverDescription.c_str());
            }

            ImGui::Dummy(ImVec2(0.0f, 4.0f));

            // Keep default host map/playlist valid if the user uninstalled optional map depots
            if (m_levelName.empty() || !Mod_IsMapInstalled(m_levelName.c_str()))
            {
                g_InstalledMapsMutex.Lock();
                std::string fallbackMap;
                for (const CUtlString& mapName : g_InstalledMaps)
                {
                    if (!mapName.IsEqual_CaseInsensitive("mp_lobby"))
                    {
                        fallbackMap = mapName.String();
                        break;
                    }
                    if (fallbackMap.empty())
                        fallbackMap = mapName.String();
                }
                g_InstalledMapsMutex.Unlock();
                if (!fallbackMap.empty())
                    m_levelName = fallbackMap;
            }
            if (!g_vecAllPlaylists.IsEmpty())
            {
                bool modeValid = false;
                for (const CUtlString& pl : g_vecAllPlaylists)
                {
                    if (pl.IsEqual_CaseInsensitive(m_modeName.c_str()))
                    {
                        modeValid = true;
                        break;
                    }
                }
                if (!modeValid)
                {
                    m_modeName = g_vecAllPlaylists[0].String();
                    SyncPlaylistDefaults(m_modeName.c_str());
                }
            }

            // Map & Playlist custom borderless combos (no boxy white triangles!)
            if (ImGui::BeginTable("##MapModeGrid", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoBordersInBody))
            {
                ImGui::TableNextRow();

                ImGui::TableNextColumn();
                ImGui::TextColored(SkyhookUI::kTextMuted, "Map");
                if (SkyhookUI::BeginCombo("##HostMapCombo", m_levelName.c_str(), 0.0f, m_fadeAlpha))
                {
                    g_InstalledMapsMutex.Lock();
                    for (const CUtlString& mapName : g_InstalledMaps)
                    {
                        const char* const cached = mapName.String();
                        if (SkyhookUI::ComboItem(cached, mapName.IsEqual_CaseInsensitive(m_levelName.c_str()), m_fadeAlpha))
                            m_levelName = cached;
                    }
                    g_InstalledMapsMutex.Unlock();
                    SkyhookUI::EndCombo();
                }

                ImGui::TableNextColumn();
                ImGui::TextColored(SkyhookUI::kTextMuted, "Playlist / Mode");
                if (SkyhookUI::BeginCombo("##HostModeCombo", m_modeName.c_str(), 0.0f, m_fadeAlpha))
                {
                    for (const CUtlString& playlist : g_vecAllPlaylists)
                    {
                        const char* const cached = playlist.String();
                        if (SkyhookUI::ComboItem(cached, playlist.IsEqual_CaseInsensitive(m_modeName.c_str()), m_fadeAlpha))
                        {
                            m_modeName = cached;
                            SyncPlaylistDefaults(cached);
                        }
                    }
                    SkyhookUI::EndCombo();
                }

                ImGui::EndTable();
            }

            ImGui::Dummy(ImVec2(0.0f, 6.0f));

            // Lobby Visibility Sliding Segmented Control
            int curVis = clamp(pylon_host_visibility.GetInt(), 0, 2);
            static const char* kVisHints[] = { "Local solo session", "Steam Friends & SteamID only", "Public in Steam Server Browser" };
            ImGui::TextColored(SkyhookUI::kTextMuted, "Lobby Visibility");
            const float hw = ImGui::CalcTextSize(kVisHints[curVis]).x;
            if (ImGui::GetWindowContentRegionMax().x - hw > ImGui::GetCursorPosX() + 90.0f)
            {
                ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - hw);
                ImGui::TextColored(SkyhookUI::kTextDim, "%s", kVisHints[curVis]);
            }

            static const char* kVisLabels[] = { ICON_CI_LOCK " Offline", ICON_CI_PERSON " Friends", ICON_CI_GLOBE " Public" };
            if (SkyhookUI::SegmentedControl("##HostVisSeg", kVisLabels, 3, &curVis, 0.0f, 36.0f, m_fadeAlpha, true))
            {
                pylon_host_visibility.SetValue(curVis);
            }
        }
        SkyhookUI::EndCard();

        // Right Card: Players & Lobby Rules
        ImGui::TableNextColumn();
        if (SkyhookUI::BeginCard("##HostRulesCard", ImVec2(0.0f, cardH), m_fadeAlpha, ImVec2(14.0f, 12.0f)))
        {
            DrawSectionTitle(ICON_CI_ORGANIZATION, "Players & Lobby Rules", "Applied on launch");

            // Custom Slim Crimson Slider + Recessed Preset Bar
            ImGui::TextColored(SkyhookUI::kTextMuted, "Max Players");
            char mpTxt[24];
            V_snprintf(mpTxt, sizeof(mpTxt), "%d / 60", m_maxPlayers);
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(mpTxt).x);
            ImGui::PushFont(ImguiSystem()->GetBoldFont());
            ImGui::TextColored(SkyhookUI::kTextPrimary, "%s", mpTxt);
            ImGui::PopFont();

            SkyhookUI::SliderInt("##HostMaxPlayersSlider", &m_maxPlayers, 1, 60, 0.0f, m_fadeAlpha);

            static const int kPresets[] = { 2, 6, 12, 20, 30, 60 };
            static const char* kPresetLbls[] = { "2", "6", "12", "20", "30", "60" };
            int presetIdx = -1;
            for (int i = 0; i < 6; ++i)
                if (m_maxPlayers == kPresets[i]) presetIdx = i;

            // Recessed preset strip (highlights matching preset without individual borders)
            {
                const float pw = ImGui::GetContentRegionAvail().x;
                constexpr float ph = 28.0f;
                const ImVec2 ppos = ImGui::GetCursorScreenPos();
                ImDrawList* const dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(ppos, ImVec2(ppos.x + pw, ppos.y + ph), SkyhookUI::ToU32(SkyhookUI::kRecessedBg, m_fadeAlpha), 2.0f);

                const float segW = (pw - 4.0f) / 6.0f;
                for (int i = 0; i < 6; ++i)
                {
                    const ImVec2 sMin(ppos.x + 2.0f + i * segW, ppos.y + 2.0f);
                    const ImVec2 sMax(sMin.x + segW, ppos.y + ph - 2.0f);
                    ImGui::SetCursorScreenPos(sMin);
                    char pid[24];
                    V_snprintf(pid, sizeof(pid), "##PP_%d", i);
                    if (ImGui::InvisibleButton(pid, ImVec2(segW, ph - 4.0f)))
                        m_maxPlayers = kPresets[i];

                    const bool sel = (i == presetIdx);
                    const float hT = SkyhookUI::AnimFloat(ImGui::GetItemID(), ImGui::IsItemHovered() ? 1.0f : 0.0f, 16.0f);
                    if (sel)
                        dl->AddRectFilled(sMin, sMax, SkyhookUI::ToU32(SkyhookUI::kAccentFill, m_fadeAlpha), 2.0f);
                    else if (hT > 0.01f)
                        dl->AddRectFilled(sMin, sMax, SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.07f * hT), m_fadeAlpha), 2.0f);

                    const ImVec2 tsz = ImGui::CalcTextSize(kPresetLbls[i]);
                    dl->AddText(
                        ImVec2(floorf(sMin.x + (segW - tsz.x) * 0.5f), floorf(sMin.y + (ph - 4.0f - tsz.y) * 0.5f)),
                        SkyhookUI::ToU32(sel ? SkyhookUI::kTextPrimary : SkyhookUI::LerpCol(SkyhookUI::kTextMuted, SkyhookUI::kTextPrimary, hT), m_fadeAlpha),
                        kPresetLbls[i]);
                }
                ImGui::SetCursorScreenPos(ppos);
                ImGui::Dummy(ImVec2(pw, ph));
            }

            ImGui::Dummy(ImVec2(0.0f, 4.0f));

            // Squad Size Sliding Segmented Control
            ImGui::TextColored(SkyhookUI::kTextMuted, "Squad Size");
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
            ImGui::TextColored(SkyhookUI::kTextDim, "%s", sqInfo);

            static const char* kSquadLabels[] = { "Auto", "Solo", "Duo", "Trio", "Quad" };
            SkyhookUI::SegmentedControl("##HostSquadSeg", kSquadLabels, 5, &m_squadSize, 0.0f, 28.0f, m_fadeAlpha, false);

            ImGui::Dummy(ImVec2(0.0f, 4.0f));

            // Server Tickrate Sliding Segmented Control (20 / 30 / 60 / 120 Hz)
            m_tickRateIndex = TickRateToPresetIndex(sv_tickrate.GetInt());
            static const char* kTickHints[] = { "Standard (20 Hz)", "Balanced (30 Hz)", "Competitive (60 Hz)", "Max (120 Hz, High CPU)" };
            ImGui::TextColored(SkyhookUI::kTextMuted, "Server Tickrate");
            const char* tickHint = kTickHints[clamp(m_tickRateIndex, 0, 3)];
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(tickHint).x);
            ImGui::TextColored(m_tickRateIndex >= 2 ? SkyhookUI::kGreenSoftText : SkyhookUI::kTextDim, "%s", tickHint);

            if (SkyhookUI::SegmentedControl("##HostTickrateSeg", kTickRateLabels, 4, &m_tickRateIndex, 0.0f, 28.0f, m_fadeAlpha, false))
            {
                sv_tickrate.SetValue(kTickRatePresets[clamp(m_tickRateIndex, 0, 3)]);
            }

            ImGui::Dummy(ImVec2(0.0f, 4.0f));

            // AI Bots: Fill Mode & Difficulty side-by-side
            if (ImGui::BeginTable("##HostBotsGrid", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoBordersInBody))
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextColored(SkyhookUI::kTextMuted, "AI Bot Fill");
                if (SkyhookUI::SegmentedControl("##HostBotFillSeg", kBotFillLabels, 4, &m_botFillMode, 0.0f, 26.0f, m_fadeAlpha, false))
                {
                    int tf = 0;
                    if (m_botFillMode == 1) tf = ImMin(12, m_maxPlayers);
                    else if (m_botFillMode == 2) tf = ImMin(30, m_maxPlayers);
                    else if (m_botFillMode == 3) tf = m_maxPlayers;
                    bot_autofill.SetValue(tf);
                }

                ImGui::TableNextColumn();
                m_botDiffIndex = BotDiffToIndex(bot_difficulty.GetFloat());
                ImGui::TextColored(SkyhookUI::kTextMuted, "Bot Difficulty");
                if (SkyhookUI::SegmentedControl("##HostBotDiffSeg", kBotDiffLabels, 4, &m_botDiffIndex, 0.0f, 26.0f, m_fadeAlpha, false))
                {
                    bot_difficulty.SetValue(kBotDiffValues[clamp(m_botDiffIndex, 0, 3)]);
                }
                ImGui::EndTable();
            }

            ImGui::Dummy(ImVec2(0.0f, 4.0f));

            // Smooth Animated Pill Switches (No Infinite Ammo / Double-Jump)
            bool cheatsOn = sv_cheats ? sv_cheats->GetBool() : false;
            if (SkyhookUI::ToggleSwitchRow("##HostCheatsSw", "Cheats", "(sv_cheats)", &cheatsOn, m_fadeAlpha) && sv_cheats)
                sv_cheats->SetValue(cheatsOn);

            bool allTalkOn = sv_alltalk ? sv_alltalk->GetBool() : false;
            if (SkyhookUI::ToggleSwitchRow("##HostAllTalkSw", "All-Talk Voice", "(sv_alltalk)", &allTalkOn, m_fadeAlpha) && sv_alltalk)
                sv_alltalk->SetValue(allTalkOn);

            if (isLiveMap)
            {
                ImGui::Dummy(ImVec2(0.0f, 2.0f));
                if (SkyhookUI::Button(ICON_CI_SETTINGS "  Open Live Match Settings Tab##GotoLiveTab", ImVec2(-1.0f, 26.0f), SkyhookUI::ButtonStyle::SuccessSoft, m_fadeAlpha, 2.0f))
                    m_activeTab = 3;
            }
        }
        SkyhookUI::EndCard();

        ImGui::EndTable();
    }

    // 3. Collapsible Borderless Dark Server Tools Drawer
    if (m_showServerTools)
    {
        ImGui::Dummy(ImVec2(0.0f, 2.0f));
        if (SkyhookUI::BeginCard("##HostToolsDrawer", ImVec2(0.0f, serverActive ? 68.0f : 38.0f), m_fadeAlpha, ImVec2(10.0f, 6.0f)))
        {
            const float btnW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x * 3.0f) / 4.0f;

            if (SkyhookUI::Button("Reparse Scripts", ImVec2(btnW, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                ProcessCommand("reparse_scripts\n");
            ImGui::SameLine();
            if (SkyhookUI::Button("Reload Playlists", ImVec2(btnW, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
            {
                v_Playlists_Download_f();
                Playlists_SDKInit();
            }
            ImGui::SameLine();
            if (SkyhookUI::Button("Reload Banlist", ImVec2(btnW, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
            {
                g_BanSystem.Clear();
                g_BanSystem.LoadList();
            }
            ImGui::SameLine();
            if (SkyhookUI::Button("Open Console", ImVec2(btnW, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                g_Console.ToggleActive();

            if (serverActive)
            {
                if (SkyhookUI::Button("Reparse Weapons", ImVec2(btnW, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                    ProcessCommand("weapon_reparse\n");
                ImGui::SameLine();
                if (SkyhookUI::Button("Reparse AI", ImVec2(btnW, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                {
                    ProcessCommand("aisettings_reparse\n");
                    if (clientActive)
                        ProcessCommand("aisettings_reparse_client\n");
                }
                ImGui::SameLine();
                if (SkyhookUI::Button("Reload NavMesh", ImVec2(btnW, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                    ProcessCommand("navmesh_hotswap\n");
                ImGui::SameLine();
                if (SkyhookUI::Button("Rebuild AIN", ImVec2(btnW, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                    ProcessCommand("BuildAINFile\n");
            }
        }
        SkyhookUI::EndCard();
    }

    // 4. Clean Action Footer Bar
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    const char* toolsLbl = m_showServerTools
        ? (ICON_CI_TOOLS "  Server Tools  " ICON_CI_CHEVRON_UP)
        : (ICON_CI_TOOLS "  Server Tools  " ICON_CI_CHEVRON_DOWN);

    if (SkyhookUI::Button(toolsLbl, ImVec2(142.0f, 32.0f),
        m_showServerTools ? SkyhookUI::ButtonStyle::CrimsonSoft : SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
    {
        m_showServerTools = !m_showServerTools;
    }

    if (!m_hostMessage.empty())
    {
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(m_hostMessageColor, "%s", m_hostMessage.c_str());
    }

    if (!activeMatch)
    {
        const float startW = 164.0f;
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - startW);
        if (SkyhookUI::Button(ICON_CI_PLAY "  Launch Match##StartMatchBtn", ImVec2(startW, 32.0f), SkyhookUI::ButtonStyle::Crimson, m_fadeAlpha, 2.0f))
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
    }
    else
    {
        const float changeW = 142.0f;
        const float stopW = 128.0f;
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - changeW - stopW - style.ItemSpacing.x);

        if (SkyhookUI::Button(ICON_CI_REFRESH "  Change Level##ChangeLvlBtn", ImVec2(changeW, 32.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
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

        ImGui::SameLine();
        if (SkyhookUI::Button(ICON_CI_DEBUG_STOP "  Stop Server##StopSrvBtn", ImVec2(stopW, 32.0f), SkyhookUI::ButtonStyle::Danger, m_fadeAlpha, 2.0f))
        {
            ProcessCommand("LeaveMatch\n");
            g_pHostState->m_iNextState = HostStates_t::HS_GAME_SHUTDOWN;
        }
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

    // 1. Live Mode Telemetry Strip
    if (SkyhookUI::BeginCard("##LiveModeStrip", ImVec2(0.0f, 36.0f), m_fadeAlpha, ImVec2(12.0f, 6.0f)))
    {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3.0f);
        DrawMicroTag(modeBadge, SkyhookUI::kAccentFill, SkyhookUI::kTextPrimary, m_fadeAlpha);
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::AlignTextToFramePadding();
        const int liveTick = (g_pCommonHostState && g_pCommonHostState->interval_per_tick > 0.0001f)
            ? static_cast<int>(std::lround(1.0f / g_pCommonHostState->interval_per_tick))
            : 20;
        ImGui::PushFont(ImguiSystem()->GetMonoFont());
        ImGui::TextColored(SkyhookUI::kTextMuted, "%s  |  %s  |  %d Hz  |  %d / %d Players", curMap, plStr.c_str(), liveTick, curPlayers, maxPlayers);
        ImGui::PopFont();

        const float restartW = 98.0f;
        const float stopW = 86.0f;
        const float tx = ImGui::GetWindowContentRegionMax().x - restartW - stopW - style.ItemSpacing.x;
        if (tx > ImGui::GetCursorPosX() + 10.0f)
        {
            ImGui::SameLine(tx);
            if (SkyhookUI::Button(ICON_CI_REFRESH " Restart##LiveRestart", ImVec2(restartW, 24.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
                g_ServerHostManager.ChangeLevel(curMap, plStr.c_str());

            ImGui::SameLine();
            if (SkyhookUI::Button(ICON_CI_DEBUG_STOP " Stop##LiveStop", ImVec2(stopW, 24.0f), SkyhookUI::ButtonStyle::Danger, m_fadeAlpha, 2.0f))
            {
                ProcessCommand("LeaveMatch\n");
                g_pHostState->m_iNextState = HostStates_t::HS_GAME_SHUTDOWN;
            }
        }
    }
    SkyhookUI::EndCard();

    ImGui::Dummy(ImVec2(0.0f, 4.0f));

    // 2. Two-Column Live Controls (Mode Settings | Session & Bots)
    const float bodyH = ImMax(280.0f, ImGui::GetContentRegionAvail().y);

    if (ImGui::BeginTable("##LiveMatchSplit", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody))
    {
        ImGui::TableSetupColumn("ModeSettings", ImGuiTableColumnFlags_WidthStretch, 54.0f);
        ImGui::TableSetupColumn("SessionControls", ImGuiTableColumnFlags_WidthStretch, 46.0f);
        ImGui::TableNextRow();

        // Left Card: Context-Aware Mode Settings
        ImGui::TableNextColumn();
        if (SkyhookUI::BeginCard("##ModeSpecificCard", ImVec2(0.0f, bodyH), m_fadeAlpha, ImVec2(14.0f, 12.0f)))
        {
            char modeTitle[64];
            V_snprintf(modeTitle, sizeof(modeTitle), "%s Settings", modeBadge);
            DrawSectionTitle(ICON_CI_SETTINGS, modeTitle, "Active mode controls");

            if (isFiringRange)
            {
                if (SkyhookUI::ToggleSwitchRow("##FRCombatDummies", "Combat AI Dummies", "(armed & moving)", &m_frCombatDummies, m_fadeAlpha))
                    ProcessCommand("ToggleCombatDummies\n");

                if (SkyhookUI::ToggleSwitchRow("##FRThirdPerson", "Third-Person Camera", "(toggle 3P)", &m_frThirdPerson, m_fadeAlpha))
                    ProcessCommand("ToggleThirdPerson\n");

                if (SkyhookUI::ToggleSwitchRow("##FRFriendlyFire", "Friendly Fire", "(1v1 duels)", &m_frFriendlyFire, m_fadeAlpha))
                    ProcessCommand("ToggleFriendlyFire\n");

                ImGui::Dummy(ImVec2(0.0f, 4.0f));

                const float halfW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) * 0.5f;
                if (SkyhookUI::Button(ICON_CI_SHIELD "  Cycle Dummy Armor##FRShields", ImVec2(halfW, 32.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha))
                    ProcessCommand("CycleDummyShields\n");
                ImGui::SameLine();
                if (SkyhookUI::Button(ICON_CI_ZAP "  Refill Abilities##FRRefill", ImVec2(halfW, 32.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha))
                    ProcessCommand("RefillAbilities\n");

                ImGui::Dummy(ImVec2(0.0f, 8.0f));
            }

            // Active Playlist Overrides
            ImGui::TextColored(SkyhookUI::kTextMuted, "Active Playlist Overrides (%s)", plStr.c_str());
            const float applyW = 128.0f;
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - applyW);
            if (SkyhookUI::Button(ICON_CI_REFRESH " Apply & Reload##ApplyPlVars", ImVec2(applyW, 22.0f), SkyhookUI::ButtonStyle::CrimsonSoft, m_fadeAlpha, 2.0f))
                g_ServerHostManager.ChangeLevel(curMap, plStr.c_str());

            DrawCompactInput("##PlVarFilter", ICON_CI_SEARCH "  Filter playlist vars (ring, loot, score, time, team)...",
                m_playlistVarFilter, sizeof(m_playlistVarFilter), -FLT_MIN, m_fadeAlpha);

            ImGui::Dummy(ImVec2(0.0f, 4.0f));

            KeyValues* pActiveVars = nullptr;
            if (g_pPlaylistKeyValues && *g_pPlaylistKeyValues && !plStr.empty())
            {
                if (KeyValues* pPlaylists = (*g_pPlaylistKeyValues)->FindKey("Playlists"))
                {
                    if (KeyValues* pMode = pPlaylists->FindKey(plStr.c_str()))
                        pActiveVars = pMode->FindKey("vars");
                }
            }

            const float varsH = ImMax(96.0f, ImGui::GetContentRegionAvail().y);
            if (SkyhookUI::BeginCard("##PlVarsWrap", ImVec2(0.0f, varsH), m_fadeAlpha, ImVec2(0.0f, 0.0f), SkyhookUI::kRecessedBg))
            {
                if (ImGui::BeginTable("##LivePlaylistVarsTable", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0.0f, varsH)))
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
                            if (!m_playlistVarFilter[0] && (V_stristr(kName, "name") || V_stristr(kName, "desc") || V_stristr(kName, "image") || V_stristr(kName, "pin_")))
                                continue;
                            if (m_playlistVarFilter[0] && !V_stristr(kName, m_playlistVarFilter))
                                continue;

                            ImGui::TableNextRow();
                            ImGui::TableNextColumn();
                            ImGui::AlignTextToFramePadding();
                            ImGui::PushFont(ImguiSystem()->GetMonoFont());
                            ImGui::TextColored(SkyhookUI::kTextMuted, "%s", kName);
                            ImGui::PopFont();

                            ImGui::TableNextColumn();
                            ImGui::PushID(varIdx++);
                            const char* curVal = kv->GetString();
                            char valBuf[128];
                            V_strncpy(valBuf, curVal ? curVal : "", sizeof(valBuf));
                            if (SkyhookUI::InputTextWithHint("##VarEdit", "", valBuf, sizeof(valBuf), -FLT_MIN, m_fadeAlpha, ImGuiInputTextFlags_EnterReturnsTrue))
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
                        ImGui::TextColored(SkyhookUI::kTextDim, "No playlist vars loaded for '%s'.", plStr.c_str());
                    }

                    ImGui::EndTable();
                }
            }
            SkyhookUI::EndCard();
        }
        SkyhookUI::EndCard();

        // Right Card: Live Session & Practice Bots
        ImGui::TableNextColumn();
        if (SkyhookUI::BeginCard("##LiveSessionCard", ImVec2(0.0f, bodyH), m_fadeAlpha, ImVec2(14.0f, 12.0f)))
        {
            DrawSectionTitle(ICON_CI_ORGANIZATION, "Session & Practice Bots", "Instant apply");

            bool cheatsOn = sv_cheats ? sv_cheats->GetBool() : false;
            if (SkyhookUI::ToggleSwitchRow("##LiveCheatsSw", "Cheats", "(sv_cheats)", &cheatsOn, m_fadeAlpha) && sv_cheats)
                sv_cheats->SetValue(cheatsOn);

            bool allTalkOn = sv_alltalk ? sv_alltalk->GetBool() : false;
            if (SkyhookUI::ToggleSwitchRow("##LiveAllTalkSw", "All-Talk Voice", "(sv_alltalk)", &allTalkOn, m_fadeAlpha) && sv_alltalk)
                sv_alltalk->SetValue(allTalkOn);

            ImGui::Dummy(ImVec2(0.0f, 6.0f));

            // Gravity custom slim slider
            ConVar* pGravity = g_pCVar ? g_pCVar->FindVar("sv_gravity") : nullptr;
            if (pGravity)
            {
                float grav = pGravity->GetFloat();
                ImGui::TextColored(SkyhookUI::kTextMuted, "Player gravity (default %s)", pGravity->GetDefault());
                char gBuf[24];
                V_snprintf(gBuf, sizeof(gBuf), "%.0f", grav);
                const float rstW = 54.0f;
                ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(gBuf).x - rstW - 8.0f);
                ImGui::TextUnformatted(gBuf);
                ImGui::SameLine(0.0f, 8.0f);
                if (SkyhookUI::Button("Reset##GravRst", ImVec2(rstW, 20.0f), SkyhookUI::ButtonStyle::Ghost, m_fadeAlpha, 4.0f))
                {
                    pGravity->Revert();
                    grav = pGravity->GetFloat();
                }
                if (SkyhookUI::SliderFloat("##LiveGravSlider", &grav, 150.0f, 1500.0f, 0.0f, m_fadeAlpha))
                    pGravity->SetValue(grav);
            }

            // Game Speed custom slim slider
            ConVar* pTimescale = g_pCVar ? g_pCVar->FindVar("host_timescale") : nullptr;
            if (pTimescale)
            {
                float ts = pTimescale->GetFloat();
                ImGui::TextColored(SkyhookUI::kTextMuted, "Game Speed");
                char tsBuf[24];
                V_snprintf(tsBuf, sizeof(tsBuf), "%.2fx", ts);
                const float rstW = 46.0f;
                ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(tsBuf).x - rstW - 8.0f);
                ImGui::TextUnformatted(tsBuf);
                ImGui::SameLine(0.0f, 8.0f);
                if (SkyhookUI::Button("1.0x##TsRst", ImVec2(rstW, 20.0f), SkyhookUI::ButtonStyle::Ghost, m_fadeAlpha, 4.0f))
                {
                    pTimescale->SetValue(1.0f);
                    ts = 1.0f;
                }
                if (SkyhookUI::SliderFloat("##LiveTsSlider", &ts, 0.25f, 2.0f, 0.0f, m_fadeAlpha))
                    pTimescale->SetValue(ts);
            }

            ImGui::Dummy(ImVec2(0.0f, 6.0f));

            // AI Bot Brain & Difficulty
            bool botAiOn = bot_ai_enable.GetBool();
            if (SkyhookUI::ToggleSwitchRow("##LiveBotAiSw", "AI Bot Brain", "(bot_ai_enable)", &botAiOn, m_fadeAlpha))
                bot_ai_enable.SetValue(botAiOn);

            m_botDiffIndex = BotDiffToIndex(bot_difficulty.GetFloat());
            ImGui::TextColored(SkyhookUI::kTextMuted, "Bot Difficulty");
            if (SkyhookUI::SegmentedControl("##LiveBotDiffSeg", kBotDiffLabels, 4, &m_botDiffIndex, 0.0f, 26.0f, m_fadeAlpha, false))
                bot_difficulty.SetValue(kBotDiffValues[clamp(m_botDiffIndex, 0, 3)]);

            ImGui::Dummy(ImVec2(0.0f, 4.0f));

            // Practice Bots Stepper
            ImGui::TextColored(SkyhookUI::kTextMuted, "Practice Bots");
            const int maxBots = ImMax(1, maxPlayers - 1);
            m_botCount = clamp(m_botCount, 1, maxBots);

            if (SkyhookUI::Button("-##BotMinus", ImVec2(32.0f, 32.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha))
                m_botCount = ImMax(1, m_botCount - 1);
            ImGui::SameLine(0.0f, 4.0f);

            char botNum[16];
            V_snprintf(botNum, sizeof(botNum), "%d", m_botCount);
            SkyhookUI::Button(botNum, ImVec2(46.0f, 32.0f), SkyhookUI::ButtonStyle::Ghost, m_fadeAlpha);
            ImGui::SameLine(0.0f, 4.0f);

            if (SkyhookUI::Button("+##BotPlus", ImVec2(32.0f, 32.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha))
                m_botCount = ImMin(maxBots, m_botCount + 1);

            ImGui::SameLine(0.0f, 10.0f);
            const float kickW = 86.0f;
            const float spawnW = ImMax(80.0f, ImGui::GetContentRegionAvail().x - kickW - style.ItemSpacing.x);

            if (SkyhookUI::Button("Spawn Bots##LiveSpawn", ImVec2(spawnW, 32.0f), SkyhookUI::ButtonStyle::CrimsonSoft, m_fadeAlpha))
            {
                char botCmd[48];
                V_snprintf(botCmd, sizeof(botCmd), "bot_add %d\n", m_botCount);
                ProcessCommand(botCmd);
            }
            ImGui::SameLine();
            if (SkyhookUI::Button("Kick All##LiveKick", ImVec2(kickW, 32.0f), SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha))
            {
                ProcessCommand("kick_all_bots\n");
            }

            if (lobbyId != 0)
            {
                const float spacer = ImGui::GetContentRegionAvail().y - 36.0f;
                if (spacer > 4.0f)
                    ImGui::Dummy(ImVec2(0.0f, spacer));

                if (SkyhookUI::Button(ICON_CI_PERSON "  Invite Steam Friends to Match##LiveInvite", ImVec2(-1.0f, 34.0f), SkyhookUI::ButtonStyle::SuccessSoft, m_fadeAlpha))
                {
                    SteamPlatform::OpenLobbyInviteDialog();
                }
            }
        }
        SkyhookUI::EndCard();

        ImGui::EndTable();
    }
#endif // !CLIENT_DLL
}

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
            m_hostMessage.clear();
        return;
    }

    const uint64_t lobbyId = SteamPlatform::GetHostedLobbyID();
    if (lobbyId != 0)
    {
        m_hostToken = std::to_string(lobbyId);
        m_hostMessage = "Steam Lobby active (visible to players).";
        m_hostMessageColor = SkyhookUI::kGreen;
    }
    else if (SteamPlatform::IsInitialized())
    {
        m_hostMessage = "Publishing Steam Lobby...";
        m_hostMessageColor = SkyhookUI::kAmber;
    }
    else
    {
        m_hostMessage = "Steam offline (hosting local UDP only).";
        m_hostMessageColor = SkyhookUI::kAmber;
    }
#endif // !CLIENT_DLL
}

void CBrowser::SendHostingPostRequest(NetGameServer_t& /*gameServer*/)
{
}

void CBrowser::InstallHostingDetails(const bool /*postFailed*/, const string& /*hostMessage*/, const string& /*hostToken*/, const CNetAdr& /*hostIp*/)
{
}

void CBrowser::ProcessCommand(const char* pszCommand) const
{
    Cbuf_AddText(Cbuf_GetCurrentPlayer(), pszCommand, cmd_source_t::kCommandSrcCode);
}

void CBrowser::ToggleBrowser_f()
{
    g_Browser.ToggleActive();
}

CBrowser g_Browser;
